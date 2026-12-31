// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// GUI half of the client/service GPU selection agreement
// (gpu_selection_sync_policy.h). Included by ui_main.cpp after the selector it
// repopulates; gui_service_state.cpp reaches gui_gpu_selection_after_read()
// through gui_mutation_forward.h.
//
// - A selector choice asks the service, through the next full state read, to
//   show that GPU. It is saved to [gpu] only once a READY snapshot shows it;
//   otherwise the selector returns to the shown GPU and says why.
// - After a READY full sync with no choice pending, a saved GPU that differs
//   from the shown one is requested once per GpuSelectionAttemptKey, so a
//   held intent cannot make every sync ask again.

static bool g_guiSelectionChoicePending = false;
static GpuAdapterInfo g_guiSelectionChoiceTarget = {};
static bool g_guiSharedSlotSelectPending = false;
static int g_guiSharedSlotSelectSlot = 0;
static bool g_guiSelectionReconcilePending = false;
static GpuSelectionAttemptKey g_guiSelectionLastRefused = {};

static const GpuAdapterInfo* gui_gpu_selection_shown() {
    const unsigned int shown = g_app.selectedGpuIndex;
    return shown < g_app.adapterCount && shown < MAX_GPU_ADAPTERS &&
            g_app.adapters[shown].valid
        ? &g_app.adapters[shown] : nullptr;
}

// The saved [gpu] selection as a live adapter index, when it resolves stably.
static bool gui_gpu_selection_resolve_saved(unsigned int* indexOut) {
    if (!indexOut || !g_app.configPath[0] || g_app.adapterCount == 0) return false;
    ConfiguredGpuSelection configured = {};
    char err[256] = {};
    if (!load_configured_gpu_selection(g_app.configPath, &configured, err,
            sizeof(err))) return false;
    unsigned int resolved = configured.legacyIndex;
    const ConfiguredGpuResolveResult result = resolve_configured_gpu_selection(
        &configured, g_app.adapters, g_app.adapterCount, &resolved);
    const bool usable = result == CONFIGURED_GPU_RESOLVE_STABLE ||
        (result == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL &&
         g_app.adapterCount == 1);
    if (!usable || resolved >= g_app.adapterCount ||
        resolved >= MAX_GPU_ADAPTERS || !g_app.adapters[resolved].valid)
        return false;
    *indexOut = resolved;
    return true;
}

static GpuSelectionAttemptKey gui_gpu_selection_attempt_key(
    unsigned int targetIndex) {
    GpuSelectionAttemptKey key = {};
    key.valid = true;
    key.serviceInstanceId = g_app.guiServiceModel.serviceInstanceId;
    key.gpuGeneration = g_app.guiServiceModel.gpuGeneration;
    key.serviceHoldsIntent = g_app.serviceActiveDesiredValid;
    key.targetIndex = targetIndex;
    return key;
}

// A refused request explains itself in the snapshot message. An older
// service that ignores the target answers with its ordinary status instead.
static const char* gui_gpu_selection_refusal_reason(
    const GuiServiceIoCompletion* completion) {
    const char* message = completion ? completion->response.message : nullptr;
    if (!message || !message[0] || strncmp(message, "snapshot ", 9) == 0)
        return "The background service kept its current GPU.";
    return message;
}

// Whether the shown GPU is about to change to a choice or the saved GPU, so a
// startup action that acts on the saved GPU waits instead of being refused
// one sync before the service shows it.
static bool gui_gpu_selection_switch_expected() {
    if (g_guiSelectionChoicePending || g_guiSharedSlotSelectPending ||
        g_guiSelectionReconcilePending)
        return true;
    // Do not auto-reconcile back to per-user [gpu] while a published shared
    // slot is loaded in the editor or while the shared-only policy restricts
    // non-admin GPU selection.
    if ((g_app.loadedSharedSlot >= 1 && !g_app.guiHasUserModifiedValues) ||
        (g_app.restrictPolicyActive && !g_app.currentUserIsLocalAdmin))
        return false;
    unsigned int saved = 0;
    const bool savedResolved = gui_gpu_selection_resolve_saved(&saved);
    const GpuSelectionAttemptKey key = gui_gpu_selection_attempt_key(saved);
    return gpu_selection_reconcile_decide(g_app.adapterCount, savedResolved,
        saved, g_app.selectedGpuIndex, &key, &g_guiSelectionLastRefused) ==
        GPU_SELECTION_RECONCILE_REQUEST;
}

static void gui_apply_loaded_shared_slot_to_editor(int slot,
    const DesiredSettings* desired) {
    if (!desired || slot < 1 || slot > CONFIG_NUM_SLOTS) return;
    // Re-bind the editor draft cleanly to the newly shown READY GPU before
    // marking dirty, so switching from a dirty draft on another GPU never
    // leaves guiDraft.detached set and silently blocking Apply.
    const bool ready = gui_service_model_ready(&g_app.guiServiceModel);
    if (ready) {
        gui_draft_bind_current_ready_state();
        populate_edits();
        gui_draft_capture_clean_projection();
    }
    // Load into the editor and mark dirty so Apply is enabled. We intentionally
    // do NOT touch the user's selected_slot or per-user config — this is the
    // admin's read-only profile loaded on demand.
    populate_desired_into_gui(desired);
    // Mark the editor as holding this admin shared slot (cleared by populate_*
    // above, set here AFTER). A clean Apply sends it as an authoritative
    // "apply shared slot N" so it works under the shared-only policy.
    g_app.loadedSharedSlot = slot;
    set_gui_state_dirty(true);
    if (desired->hasFan) gui_fan_choice_made("shared profile");
    gui_draft_capture_desired(desired);
    gui_editor_base_attach(desired, 0, "shared load");
    populate_global_controls();
    gui_pending_changes_refresh();
    gui_set_editor_enabled(ready);
    set_profile_status_text(
        "Loaded shared profile %d into the editor. Click Apply to apply it; use Save to copy it into one of your own slots.",
        slot);
    invalidate_main_window();
}

static void gui_gpu_selection_request_shared_slot(int slot,
    const GpuAdapterInfo* expectedTarget) {
    if (slot < 1 || slot > CONFIG_NUM_SLOTS) return;
    g_guiSharedSlotSelectPending = true;
    g_guiSharedSlotSelectSlot = slot;
    g_guiSelectionChoicePending = false;
    g_guiSelectionReconcilePending = false;
    gui_service_io_set_full_sync_target(expectedTarget, slot);
    gui_mutation_advance_gpu_epoch("shared profile GPU selection", false);
    gui_service_begin_full_sync("shared profile GPU selection");
    set_profile_status_text("Selecting GPU for shared profile %d...", slot);
}

static void gui_gpu_selection_finish_shared_slot(
    const GuiServiceIoCompletion* completion) {
    const int slot = g_guiSharedSlotSelectSlot;
    g_guiSharedSlotSelectPending = false;
    g_guiSharedSlotSelectSlot = 0;
    gui_service_io_set_full_sync_target(nullptr, 0);
    const GpuAdapterInfo* shown = gui_gpu_selection_shown();
    const bool requestedValid = completion && completion->requestedTarget.valid;
    char bindErr[256] = {};
    const bool targetAccepted = shown != nullptr &&
        g_app.serviceSnapshotAuthoritative &&
        (!requestedValid || gpu_selection_sync_accepted(
            &completion->requestedTarget, shown, g_app.adapterCount)) &&
        validate_published_shared_slot_gpu_for_client(
            slot, bindErr, sizeof(bindErr));
    if (targetAccepted) {
        // Load the profile fresh against the newly shown GPU's live topology
        // so VF points project onto the target card and any recent admin
        // republish is picked up immediately.
        char machinePath[MAX_PATH] = {};
        char loadErr[256] = {};
        DesiredSettings desired = {};
        if (!resolve_machine_config_path(machinePath, sizeof(machinePath)) ||
            !load_profile_from_config(machinePath, slot, &desired,
                loadErr, sizeof(loadErr))) {
            const char* errText = loadErr[0] ? loadErr
                : "Failed to load the shared profile.";
            write_error_report_log_for_user_failure("Shared profile load failed", errText);
            set_profile_status_text("Shared profile %d could not be loaded: %s",
                slot, errText);
            gc_message_box(g_app.hMainWnd, errText, "Green Curve",
                MB_OK | MB_ICONERROR);
        } else {
            gui_apply_loaded_shared_slot_to_editor(slot, &desired);
            debug_log("gpu selection: shared slot %d selected nvapi=%u; loaded onto fresh READY snapshot\n",
                slot, g_app.selectedGpuIndex);
        }
    } else {
        const char* serviceReason = gui_gpu_selection_refusal_reason(completion);
        const char* reason = (completion && completion->response.message[0] &&
            strncmp(completion->response.message, "snapshot ", 9) != 0)
            ? serviceReason
            : (bindErr[0] ? bindErr : serviceReason);
        debug_log("gpu selection: shared slot %d GPU selection refused; service shows nvapi=%u: %s\n",
            slot, g_app.selectedGpuIndex, reason);
        set_profile_status_text("Shared profile %d GPU was not selected: %s",
            slot, reason);
        char text[640] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text),
            "Could not select the GPU bound to shared profile %d.\n\n%s",
            slot, reason);
        gc_message_box(g_app.hMainWnd, text, "Green Curve",
            MB_OK | MB_ICONINFORMATION);
    }
    populate_gpu_selector();
}

static void gui_gpu_selection_choose(unsigned int index) {
    const unsigned int shown = g_app.selectedGpuIndex;
    unsigned int saved = 0;
    const bool savedMatchesShown = !g_app.configuredGpuSelectionUnresolved &&
        gui_gpu_selection_resolve_saved(&saved) && saved == shown;
    const GpuSelectorChoiceVerdict verdict = gpu_selector_choice_verdict(index,
        shown, g_app.adapterCount, savedMatchesShown,
        g_app.serviceActiveDesiredValid);
    debug_log("gpu selection: selector chose nvapi=%u shown=%u adapters=%u savedMatchesShown=%d intentHeld=%d verdict=%u\n",
        index, shown, g_app.adapterCount, savedMatchesShown ? 1 : 0,
        g_app.serviceActiveDesiredValid ? 1 : 0, (unsigned int)verdict);
    if (verdict == GPU_SELECTOR_CHOICE_NO_CHANGE) return;
    if (verdict == GPU_SELECTOR_CHOICE_INVALID) {
        populate_gpu_selector();
        return;
    }
    if (verdict == GPU_SELECTOR_CHOICE_REFUSE_INTENT_HELD) {
        populate_gpu_selector();
        const GpuAdapterInfo* owner = gui_gpu_selection_shown();
        char text[320] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text),
            "GPU %u (%s) holds the active Green Curve settings. Reset it before selecting another GPU.",
            shown, owner && owner->name[0] ? owner->name : "NVIDIA GPU");
        set_profile_status_text("%s", text);
        gc_message_box(g_app.hMainWnd, text, "Green Curve",
            MB_OK | MB_ICONINFORMATION);
        return;
    }
    g_guiSelectionChoicePending = true;
    g_guiSelectionChoiceTarget = g_app.adapters[index];
    g_guiSharedSlotSelectPending = false;
    g_guiSharedSlotSelectSlot = 0;
    g_guiSelectionReconcilePending = false;
    gui_service_io_set_full_sync_target(&g_guiSelectionChoiceTarget);
    gui_mutation_advance_gpu_epoch("GPU selector", false);
    gui_service_begin_full_sync("GPU selection changed");
    set_profile_status_text("Selecting GPU %u...", index);
}

static void gui_gpu_selection_finish_choice(
    const GuiServiceIoCompletion* completion) {
    g_guiSelectionChoicePending = false;
    gui_service_io_set_full_sync_target(nullptr);
    const GpuAdapterInfo* shown = gui_gpu_selection_shown();
    const unsigned int chosen = g_guiSelectionChoiceTarget.nvapiIndex;
    if (gpu_selection_sync_accepted(&completion->requestedTarget, shown,
            g_app.adapterCount)) {
        char err[256] = {};
        if (!save_configured_gpu_selection_atomic(g_app.selectedGpuIndex,
                err, sizeof(err))) {
            debug_log("gpu selection: service shows nvapi=%u but persisting it failed: %s\n",
                chosen, err[0] ? err : "unknown error");
            gc_message_box(g_app.hMainWnd,
                err[0] ? err : "Failed to save the selected GPU.",
                "Green Curve", MB_OK | MB_ICONERROR);
        } else {
            g_app.selectedGpuExplicit = true;
            g_app.configuredGpuSelectionUnresolved = false;
            g_guiSelectionLastRefused = {};
            set_profile_status_text("Selected GPU %u.", chosen);
            debug_log("gpu selection: service shows chosen nvapi=%u; saved\n",
                chosen);
        }
    } else {
        const char* reason = gui_gpu_selection_refusal_reason(completion);
        debug_log("gpu selection: chosen nvapi=%u refused; service shows nvapi=%u: %s\n",
            chosen, g_app.selectedGpuIndex, reason);
        set_profile_status_text("GPU %u was not selected: %s", chosen, reason);
        char text[640] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text),
            "GPU %u was not selected.\n\n%s", chosen, reason);
        gc_message_box(g_app.hMainWnd, text, "Green Curve",
            MB_OK | MB_ICONINFORMATION);
    }
    populate_gpu_selector();
}

static void gui_gpu_selection_after_read(
    const GuiServiceIoCompletion* completion, bool accepted) {
    if (!completion || completion->kind != GUI_SERVICE_IO_FULL_SYNC || !accepted)
        return;
    const GpuAdapterInfo* requested = completion->requestedTarget.valid
        ? &completion->requestedTarget : nullptr;
    if (!gui_service_model_ready(&g_app.guiServiceModel)) {
        const GuiServicePhase phase = g_app.guiServiceModel.phase;
        const bool terminalNonReady = phase == GUI_SERVICE_DEGRADED ||
            phase == GUI_SERVICE_DEVICE_MISSING;
        if (!terminalNonReady ||
            (!requested && completion->requestedSharedSlot <= 0)) return;
        const char* reason = gui_gpu_selection_refusal_reason(completion);
        if (g_guiSharedSlotSelectPending &&
            completion->requestedSharedSlot == g_guiSharedSlotSelectSlot) {
            const int slot = g_guiSharedSlotSelectSlot;
            g_guiSharedSlotSelectPending = false;
            g_guiSharedSlotSelectSlot = 0;
            gui_service_io_set_full_sync_target(nullptr, 0);
            debug_log("gpu selection: shared slot %d landed in non-READY phase=%u; clearing target (%s)\n",
                slot, (unsigned int)phase, reason);
            set_profile_status_text(
                "Shared profile %d GPU is unavailable (%s).", slot, reason);
            populate_gpu_selector();
        } else if (g_guiSelectionChoicePending && requested &&
            requested->nvapiIndex == g_guiSelectionChoiceTarget.nvapiIndex &&
            gui_gpu_identity_equal(requested, &g_guiSelectionChoiceTarget)) {
            g_guiSelectionChoicePending = false;
            gui_service_io_set_full_sync_target(nullptr);
            debug_log("gpu selection: chosen nvapi=%u landed in non-READY phase=%u; clearing target (%s)\n",
                requested->nvapiIndex, (unsigned int)phase, reason);
            set_profile_status_text(
                "GPU %u is unavailable (%s). Select another GPU to continue.",
                requested->nvapiIndex, reason);
            populate_gpu_selector();
        } else if (g_guiSelectionReconcilePending && requested) {
            g_guiSelectionReconcilePending = false;
            gui_service_io_set_full_sync_target(nullptr);
            if (!gpu_selection_refusal_is_transient(reason))
                g_guiSelectionLastRefused =
                    gui_gpu_selection_attempt_key(requested->nvapiIndex);
            debug_log("gpu selection: saved nvapi=%u landed in non-READY phase=%u; clearing target (%s)\n",
                requested->nvapiIndex, (unsigned int)phase, reason);
            set_profile_status_text(
                "Saved GPU %u is unavailable (%s). Select another GPU to continue.",
                requested->nvapiIndex, reason);
            populate_gpu_selector();
        }
        return;
    }
    if (g_guiSharedSlotSelectPending) {
        if (completion->requestedSharedSlot == g_guiSharedSlotSelectSlot)
            gui_gpu_selection_finish_shared_slot(completion);
        return;
    }
    if (g_guiSelectionChoicePending) {
        // Only the READY sync that carried this choice answers it.
        if (requested && requested->nvapiIndex ==
                g_guiSelectionChoiceTarget.nvapiIndex &&
            gui_gpu_identity_equal(requested, &g_guiSelectionChoiceTarget))
            gui_gpu_selection_finish_choice(completion);
        return;
    }
    if (g_guiSelectionReconcilePending && requested) {
        g_guiSelectionReconcilePending = false;
        gui_service_io_set_full_sync_target(nullptr);
        if (gpu_selection_sync_accepted(requested, gui_gpu_selection_shown(),
                g_app.adapterCount)) {
            debug_log("gpu selection: service now shows saved nvapi=%u\n",
                requested->nvapiIndex);
            set_profile_status_text("Showing the saved GPU %u.",
                requested->nvapiIndex);
        } else {
            const char* reason = gui_gpu_selection_refusal_reason(completion);
            const bool transient = gpu_selection_refusal_is_transient(reason);
            if (!transient) {
                g_guiSelectionLastRefused =
                    gui_gpu_selection_attempt_key(requested->nvapiIndex);
            }
            debug_log("gpu selection: saved nvapi=%u not selected (transient=%d); service shows nvapi=%u: %s\n",
                requested->nvapiIndex, transient ? 1 : 0,
                g_app.selectedGpuIndex, reason);
            set_profile_status_text(
                "Showing GPU %u, not the saved GPU %u: %s Select a GPU to use it.",
                g_app.selectedGpuIndex, requested->nvapiIndex, reason);
        }
        populate_gpu_selector();
        return;
    }
    // Do not auto-reconcile back to per-user [gpu] while a published shared
    // slot is loaded in the editor or while the shared-only policy restricts
    // non-admin GPU selection.
    if ((g_app.loadedSharedSlot >= 1 && !g_app.guiHasUserModifiedValues) ||
        (g_app.restrictPolicyActive && !g_app.currentUserIsLocalAdmin))
        return;
    unsigned int saved = 0;
    const bool savedResolved = gui_gpu_selection_resolve_saved(&saved);
    const GpuSelectionAttemptKey key = gui_gpu_selection_attempt_key(saved);
    const GpuSelectionReconcileAction action = gpu_selection_reconcile_decide(
        g_app.adapterCount, savedResolved, saved, g_app.selectedGpuIndex, &key,
        &g_guiSelectionLastRefused);
    if (action == GPU_SELECTION_RECONCILE_HELD) {
        debug_log_on_change("gpu selection: saved nvapi=%u stays unshown (shown=%u) until the service, GPU or active intent changes\n",
            saved, g_app.selectedGpuIndex);
        return;
    }
    if (action != GPU_SELECTION_RECONCILE_REQUEST) return;
    debug_log("gpu selection: saved nvapi=%u differs from shown nvapi=%u; asking the service to show it\n",
        saved, g_app.selectedGpuIndex);
    g_guiSelectionReconcilePending = true;
    gui_service_io_set_full_sync_target(&g_app.adapters[saved]);
    gui_mutation_advance_gpu_epoch("saved GPU selection", false);
    gui_service_begin_full_sync("saved GPU selection");
}
