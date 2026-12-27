// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// Durable selected-GPU config I/O. Included by gpu_backend.cpp after the shared
// PCI identity helpers have been defined.

static bool load_selected_gpu_from_config(ConfiguredGpuSelection* configured,
    unsigned int* selectedIndex, bool* selectedExplicit, bool* unresolved) {
    if (!configured || !selectedIndex || !selectedExplicit || !unresolved) return false;
    memset(configured, 0, sizeof(*configured));
    if (*selectedExplicit) {
        configured->legacyIndex = *selectedIndex;
        return true;
    }
    char err[256] = {};
    if (!load_configured_gpu_selection(g_app.configPath, configured,
            err, sizeof(err))) {
        debug_log("gpu selection: config is incoherent: %s\n",
            err[0] ? err : "unknown error");
        *unresolved = true;
        return false;
    }
    *selectedIndex = configured->legacyIndex;
    *selectedExplicit = true;
    return true;
}

static bool save_configured_gpu_selection_atomic(unsigned int index,
    char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!g_app.configPath[0] || index >= g_app.adapterCount ||
        index >= MAX_GPU_ADAPTERS || !g_app.adapters[index].valid) {
        set_message(err, errSize, "Selected GPU is not available");
        return false;
    }
    const GpuAdapterInfo& target = g_app.adapters[index];
    const bool stableIdentity = target.pciInfoValid;
    const bool hasBdf = gpu_adapter_has_valid_pci_location(&target);
    if (g_app.adapterCount > 1 && !stableIdentity) {
        set_message(err, errSize,
            "Cannot persist a multi-GPU selection without stable PCI identity");
        return false;
    }
    if (g_app.adapterCount > 1 && stableIdentity && !hasBdf &&
        !gpu_adapter_pci_base_identity_is_unique(
            &target, g_app.adapters, g_app.adapterCount)) {
        set_message(err, errSize,
            "Cannot persist an ambiguous identical-GPU selection without PCI location");
        return false;
    }

    ConfiguredGpuSelection configured = {};
    configured.legacyIndex = index;
    configured.stableIdentityPresent = stableIdentity;
    if (stableIdentity) {
        configured.identity = target;
        configured.locationRole = configured_gpu_location_role_for_selection(
            &target, g_app.adapters, g_app.adapterCount);
    }
    debug_log("gpu selection: persisting nvapi=%u stable=%d bdf=%d location role=%s adapters=%u\n",
        index, stableIdentity ? 1 : 0, hasBdf ? 1 : 0,
        configured_gpu_location_role_name(configured.locationRole),
        g_app.adapterCount);
    char section[1024] = {};
    if (!format_configured_gpu_selection_section("gpu", &configured,
            section, ARRAY_COUNT(section), err, errSize)) {
        return false;
    }

    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        set_message(err, errSize,
            "Failed to acquire the config lock for GPU selection");
        return false;
    }
    const char* replaced[] = { "gpu" };
    bool ok = write_config_sections_atomic(g_app.configPath, section,
        replaced, ARRAY_COUNT(replaced), err, errSize);
    if (ok) {
        (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr,
            g_app.configPath);
        ConfiguredGpuSelection readback = {};
        char verifyErr[256] = {};
        unsigned int resolved = 0;
        ConfiguredGpuResolveResult verifyResult =
            CONFIGURED_GPU_RESOLVE_NOT_FOUND;
        bool loaded = load_configured_gpu_selection(g_app.configPath, &readback,
            verifyErr, sizeof(verifyErr));
        if (loaded) {
            verifyResult = resolve_configured_gpu_selection(&readback,
                g_app.adapters, g_app.adapterCount, &resolved);
        }
        ok = loaded && resolved == index &&
            (stableIdentity
                ? verifyResult == CONFIGURED_GPU_RESOLVE_STABLE
                : verifyResult == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL);
        if (!ok) {
            set_message(err, errSize,
                "GPU selection was written but failed locked identity readback: %s",
                verifyErr[0] ? verifyErr : "identity mismatch");
        }
    }
    leave_config_storage_lock(configMutex);
    if (ok) invalidate_tray_profile_cache();
    return ok;
}

static bool validate_configured_gpu_selection_for_client(
    char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    ConfiguredGpuSelection configured = {};
    if (!load_configured_gpu_selection(g_app.configPath, &configured,
            err, errSize)) {
        g_app.configuredGpuSelectionUnresolved = true;
        return false;
    }
    unsigned int resolved = configured.legacyIndex;
    ConfiguredGpuResolveResult resolution = resolve_configured_gpu_selection(
        &configured, g_app.adapters, g_app.adapterCount, &resolved);
    if ((resolution == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL &&
            g_app.adapterCount > 1) ||
        resolution == CONFIGURED_GPU_RESOLVE_NOT_FOUND ||
        resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS ||
        resolved >= g_app.adapterCount || resolved >= MAX_GPU_ADAPTERS ||
        !g_app.adapters[resolved].valid) {
        g_app.configuredGpuSelectionUnresolved = true;
        char resolutionDetail[256] = {};
        format_configured_gpu_resolution_detail(&configured, g_app.adapters,
            g_app.adapterCount, resolutionDetail, sizeof(resolutionDetail));
        debug_log("gpu selection: client validation failed result=%d (%s)\n",
            (int)resolution, resolutionDetail);
        set_message(err, errSize,
            resolution == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL
                ? "Legacy GPU ordinal is unsafe with multiple adapters; select the intended GPU again"
                : "The configured GPU identity is missing or ambiguous; select the intended GPU again");
        return false;
    }
    // The saved GPU must be the GPU whose live state the client shows: a
    // config-driven action would otherwise bind or apply values read from
    // another GPU (gpu_selection_sync_policy.h).
    if (!app_is_service_process() &&
        !gpu_selection_saved_matches_shown(g_app.serviceSnapshotAuthoritative,
            g_app.adapterCount, resolved, g_app.selectedGpuIndex)) {
        debug_log("gpu selection: client validation refused; saved nvapi=%u is not the shown nvapi=%u (adapters=%u)\n",
            resolved, g_app.selectedGpuIndex, g_app.adapterCount);
        set_message(err, errSize,
            "The saved GPU (GPU %u) is not the GPU Green Curve is showing (GPU %u). Select the GPU again.",
            resolved, g_app.selectedGpuIndex);
        return false;
    }
    const GpuAdapterInfo& target = g_app.adapters[resolved];
    g_app.selectedGpuIndex = target.nvapiIndex;
    g_app.selectedNvmlIndex = target.nvmlIndex;
    g_app.selectedGpu = target;
    g_app.selectedGpuIdentityValid = true;
    g_app.selectedGpuExplicit = true;
    g_app.selectedGpuOrdinalFallback =
        resolution == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL;
    g_app.configuredGpuSelectionUnresolved = false;
    return true;
}

#ifndef GREEN_CURVE_SERVICE_BINARY
// Validate that the GPU currently shown in the client matches the published
// GPU binding of an unmodified admin-shared slot before sending Apply, so
// restricted users do not get blocked by a personal [gpu] pointing elsewhere.
static bool validate_published_shared_slot_gpu_for_client(int slot,
    char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    char machinePath[MAX_PATH] = {};
    if (slot < 1 || slot > CONFIG_NUM_SLOTS ||
        !resolve_machine_config_path(machinePath, sizeof(machinePath)) ||
        !is_machine_profile_slot_saved(slot)) {
        set_message(err, errSize,
            "That shared profile is no longer available. Ask your administrator.");
        return false;
    }
    if (!g_app.serviceSnapshotAuthoritative ||
        g_app.selectedGpuIndex >= g_app.adapterCount ||
        g_app.selectedGpuIndex >= MAX_GPU_ADAPTERS ||
        !g_app.adapters[g_app.selectedGpuIndex].valid) {
        set_message(err, errSize,
            "Refresh the background service state before applying a shared profile.");
        return false;
    }
    char gpuSection[32] = {};
    StringCchPrintfA(gpuSection, ARRAY_COUNT(gpuSection), "profile%d_gpu", slot);
    if (!config_section_has_keys(machinePath, gpuSection)) {
        if (g_app.adapterCount != 1) {
            set_message(err, errSize,
                "This legacy shared profile has no safe GPU binding on a multi-adapter system; ask an administrator to republish it.");
            return false;
        }
        return true;
    }
    ConfiguredGpuSelection publishedBinding = {};
    if (!load_machine_profile_gpu_selection(slot, &publishedBinding, err, errSize))
        return false;
    unsigned int resolved = publishedBinding.legacyIndex;
    const ConfiguredGpuResolveResult res = resolve_configured_gpu_selection(
        &publishedBinding, g_app.adapters, g_app.adapterCount, &resolved);
    if ((res == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL && g_app.adapterCount > 1) ||
        res == CONFIGURED_GPU_RESOLVE_NOT_FOUND ||
        res == CONFIGURED_GPU_RESOLVE_AMBIGUOUS ||
        resolved >= g_app.adapterCount || resolved >= MAX_GPU_ADAPTERS ||
        !g_app.adapters[resolved].valid) {
        set_message(err, errSize,
            "The GPU bound to this shared profile is missing or ambiguous; ask an administrator to republish it.");
        return false;
    }
    if (resolved != g_app.selectedGpuIndex) {
        set_message(err, errSize,
            "Shared profile %d is bound to GPU %u, not the currently shown GPU %u. Reload the shared profile to switch GPUs before Apply.",
            slot, resolved, g_app.selectedGpuIndex);
        return false;
    }
    g_app.selectedGpu = g_app.adapters[resolved];
    g_app.selectedGpuIdentityValid = true;
    return true;
}

// Validate the target GPU before GUI Reset: restricted non-admin users (who
// cannot change personal [gpu]) and active shared-profile owners reset the
// authoritative currently shown service GPU; other resets validate personal [gpu].
static bool validate_reset_gpu_selection_for_client(char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!gpu_reset_uses_shown_shared_owner(g_app.restrictPolicyActive,
            g_app.currentUserIsLocalAdmin, g_app.serviceActiveDesiredValid,
            (unsigned int)g_app.serviceActiveProfileSource)) {
        return validate_configured_gpu_selection_for_client(err, errSize);
    }
    if (!g_app.serviceSnapshotAuthoritative ||
        g_app.selectedGpuIndex >= g_app.adapterCount ||
        g_app.selectedGpuIndex >= MAX_GPU_ADAPTERS ||
        !g_app.adapters[g_app.selectedGpuIndex].valid) {
        set_message(err, errSize,
            "Refresh the background service state before resetting settings.");
        return false;
    }
    g_app.selectedGpu = g_app.adapters[g_app.selectedGpuIndex];
    g_app.selectedGpuIdentityValid = true;
    return true;
}
#endif

#ifndef GREEN_CURVE_SERVICE_BINARY
// Keeps [gpu] in step with live enumeration; GUI only, because the account
// config belongs to the user and the service never writes it.
//  - A single adapter with no record gets one. The selector is disabled with
//    one adapter, so the user cannot save it, and share/unshare refuse to
//    publish without a GPU binding.
//  - A record that resolves but whose model moved to a new PCI location, or
//    whose location role predates the role, is rewritten from the adapter it
//    resolved to. That records the decision the resolver already made, with
//    the GPU's current location and whether that location now tells it apart
//    from an identical adapter. An older build reading the refreshed record
//    finds its exact location again.
// An unresolved record is never rewritten: it waits for an explicit selection.
// Runs on every service snapshot, but checks its settled adapter list BEFORE
// touching config.ini: locations change at boot or on a driver re-enumeration,
// never between two steady-state telemetry snapshots of the same adapters.  A
// full sync (startup, window activation, manual Refresh, reconnect) also
// re-checks if config.ini's file stamp changed externally.  A record whose
// auto-save or rewrite failed stays unsettled so the next snapshot retries;
// that failure is logged once per distinct reason.
static void maintain_configured_gpu_selection_record(bool fromFullSync) {
    if (!g_app.configPath[0] || g_app.adapterCount == 0) return;
    static bool settledValid = false;
    static char settledConfigPath[MAX_PATH] = {};
    static GcConfigFileStamp settledConfigStamp = {};
    static GpuAdapterInfo settledAdapters[MAX_GPU_ADAPTERS];
    static unsigned int settledAdapterCount = 0;

    const bool sameConfigPath = settledValid &&
        _stricmp(settledConfigPath, g_app.configPath) == 0;
    bool adaptersChanged = !settledValid || settledAdapterCount != g_app.adapterCount;
    for (unsigned int i = 0; !adaptersChanged && i < g_app.adapterCount &&
            i < MAX_GPU_ADAPTERS; ++i) {
        adaptersChanged = !gpu_adapter_info_equal(&settledAdapters[i],
            &g_app.adapters[i]);
    }
    bool stampChanged = false;
    if (settledValid && sameConfigPath && !adaptersChanged && fromFullSync) {
        const GcConfigFileStamp currentStamp = config_file_stamp_win32(g_app.configPath);
        stampChanged = !gc_config_file_stamp_equal(settledConfigStamp, currentStamp);
    }
    if (!gc_gui_gpu_selection_maintenance_should_check(
            settledValid, sameConfigPath, adaptersChanged,
            fromFullSync, stampChanged)) {
        return;
    }
    if (settledValid && sameConfigPath && !adaptersChanged && fromFullSync && stampChanged) {
        debug_log("gpu selection: re-checking [gpu] on full sync (config stamp changed)\n");
    }

    auto settle = [&]() {
        memcpy(settledAdapters, g_app.adapters, sizeof(settledAdapters));
        settledAdapterCount = g_app.adapterCount;
        StringCchCopyA(settledConfigPath, ARRAY_COUNT(settledConfigPath),
            g_app.configPath);
        settledConfigStamp = config_file_stamp_win32(g_app.configPath);
        settledValid = true;
    };

    char err[256] = {};
    const ConfigSectionPresence gpuSection =
        config_section_presence(g_app.configPath, "gpu");
    const GcGpuSectionMaintenanceAction sectionAction =
        gc_gui_gpu_selection_section_action(
            (int)gpuSection, g_app.adapterCount,
            g_app.adapterCount > 0 && g_app.adapters[0].valid);
    if (sectionAction == GC_GPU_MAINT_RETRY_LOCK) {
        debug_log_on_change("gpu selection: config lock unavailable while checking [gpu]; retried on the next snapshot\n");
        return;
    }
    if (sectionAction == GC_GPU_MAINT_AUTO_SAVE_SINGLE) {
        if (!save_configured_gpu_selection_atomic(0, err, sizeof(err))) {
            debug_log_on_change("gpu selection: auto-save failed for single adapter: %s\n",
                err[0] ? err : "unknown error");
            return;
        }
        settle();
        return;
    }
    if (sectionAction == GC_GPU_MAINT_SETTLE_ABSENT) {
        settle();
        return;
    }
    ConfiguredGpuSelection configured = {};
    unsigned int resolved = 0;
    bool loadLockFailed = false;
    if (!load_configured_gpu_selection(g_app.configPath, &configured,
            err, sizeof(err), &loadLockFailed)) {
        if (loadLockFailed) {
            debug_log_on_change("gpu selection: config lock unavailable while loading [gpu]; retried on the next snapshot\n");
            return;
        }
        // A malformed record waits for an explicit selection, like an
        // unresolved one; only a failed rewrite is worth repeating.
        settle();
        debug_log("gpu selection: record refresh skipped; the record is unreadable: %s\n",
            err[0] ? err : "unknown error");
        return;
    }
    if (!configured.stableIdentityPresent ||
        !configured_gpu_identity_has_bdf(&configured.identity) ||
        resolve_configured_gpu_selection(&configured, g_app.adapters,
            g_app.adapterCount, &resolved) != CONFIGURED_GPU_RESOLVE_STABLE ||
        resolved >= g_app.adapterCount || resolved >= MAX_GPU_ADAPTERS ||
        !configured_gpu_identity_has_bdf(&g_app.adapters[resolved])) {
        settle();
        return;
    }
    const bool moved = configured_gpu_selection_location_moved(
        &configured, &g_app.adapters[resolved]);
    if (!moved && configured.locationRole != GPU_LOCATION_ROLE_UNRECORDED) {
        settle();
        return;
    }
    char detail[256] = {};
    format_configured_gpu_resolution_detail(&configured, g_app.adapters,
        g_app.adapterCount, detail, sizeof(detail));
    if (!save_configured_gpu_selection_atomic(resolved, err, sizeof(err))) {
        debug_log_on_change("gpu selection: refreshing the durable record failed for nvapi=%u: %s (%s); retried on the next snapshot\n",
            resolved, err[0] ? err : "unknown error", detail);
        return;
    }
    settle();
    debug_log("gpu selection: refreshed the durable record for nvapi=%u moved=%d (was %s)\n",
        resolved, moved ? 1 : 0, detail);
}
#endif
