#include "gui_apply_shape_policy.h"
#include "gui_applied_curve_baseline_policy.h"

static void close_startup_sync_thread_handle() {
    if (g_app.hStartupSyncThread) {
        CloseHandle(g_app.hStartupSyncThread);
        g_app.hStartupSyncThread = nullptr;
    }
}

// Defined later in the GUI translation unit (ui_oc_hints.cpp); the service
// binary gets the no-op stub in main_shell.cpp instead.
static void refresh_oc_range_hints();

// Defined later in the translation unit (main_runtime_gpu.cpp). The VF grid step
// at a point: the apply verification already treats a difference within one step
// as on target, and the lock diff below has to agree.
static unsigned int curve_point_verify_tolerance_mhz(int pointIndex);
// Also in main_runtime_gpu.cpp: the stock base a zero-MHz projection of the
// applied intent resolves from.
static int curve_stock_base_khz_for_point(int pointIndex);

// The window half of populate_global_controls(): push the adopted values into
// the edit boxes and derive their enable gates.  Never reached by the service.
static void write_global_control_windows(const ControlState& control,
                                         bool haveControlState, bool serviceReady) {
    begin_programmatic_edit_update();
    if (g_app.hGpuOffsetEdit) {
        char buf[32];
        int gpuOffsetToShow = gui_state_dirty() ? g_app.guiGpuOffsetMHz : g_app.appliedGpuOffsetMHz;
        StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d", gpuOffsetToShow);
        SetWindowTextA(g_app.hGpuOffsetEdit, buf);
        EnableWindow(g_app.hGpuOffsetEdit, (serviceReady && g_app.gpuOffsetRangeKnown) ? TRUE : FALSE);
        debug_log_on_change("populate_global_controls: wrote gpu offset edit=%d enabled=%d\n",
            gpuOffsetToShow,
            (serviceReady && g_app.gpuOffsetRangeKnown) ? 1 : 0);
    }
    if (g_app.hGpuOffsetExcludeLowEdit) {
        int excludeToShow = gui_state_dirty() ? g_app.guiGpuOffsetExcludeLowCount : g_app.appliedGpuOffsetExcludeLowCount;
        char excludeBuf[16] = {};
        StringCchPrintfA(excludeBuf, ARRAY_COUNT(excludeBuf), "%d", excludeToShow);
        SetWindowTextA(g_app.hGpuOffsetExcludeLowEdit, excludeBuf);
        EnableWindow(g_app.hGpuOffsetExcludeLowEdit, (serviceReady && g_app.gpuOffsetRangeKnown) ? TRUE : FALSE);
        debug_log_on_change("populate_global_controls: wrote gpu exclude edit=%d enabled=%d\n",
            excludeToShow,
            (serviceReady && g_app.gpuOffsetRangeKnown) ? 1 : 0);
    }
    if (g_app.hMemOffsetEdit) {
        char buf[32];
        StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d",
            gui_state_dirty() ? g_app.guiMemOffsetMHz :
                (control.hasMemOffset ? control.memOffsetMHz :
                    mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz)));
        SetWindowTextA(g_app.hMemOffsetEdit, buf);
        EnableWindow(g_app.hMemOffsetEdit, (serviceReady && g_app.memOffsetRangeKnown) ? TRUE : FALSE);
    }
    if (g_app.hPowerLimitEdit) {
        char buf[32];
        StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d",
            gui_state_dirty() ? g_app.guiPowerLimitPct :
                (control.hasPowerLimit ? control.powerLimitPct :
                    g_app.powerLimitPct));
        SetWindowTextA(g_app.hPowerLimitEdit, buf);
        // Same gate the GPU/memory fields already use: a domain whose control
        // surface the driver refuses is greyed out rather than left editable
        // and silently inert.  Boards that never report a power target (some
        // notebook boards leave the TGP to the OEM/EC) land here.
        bool powerControlAvailable = power_limit_surface_available(
            haveControlState ? control.powerLimitReadbackValid != 0
                             : g_app.readback.powerLimit,
            g_app.powerLimitDefaultmW, g_app.powerLimitCurrentmW);
        EnableWindow(g_app.hPowerLimitEdit,
            (serviceReady && powerControlAvailable) ? TRUE : FALSE);
        debug_log_on_change("populate_global_controls: power edit enabled=%d"
            " (readbackValid=%d current=%d mW default=%d mW)\n",
            (serviceReady && powerControlAvailable) ? 1 : 0,
            haveControlState ? (control.powerLimitReadbackValid != 0)
                             : (g_app.readback.powerLimit ? 1 : 0),
            g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW);
    }
    bool mutationReady = serviceReady && g_app.loaded &&
        g_app.guiDraft.attached && !g_app.guiDraft.detached;
    if (g_app.hRefreshBtn) EnableWindow(g_app.hRefreshBtn, TRUE);
    if (g_app.hResetBtn) EnableWindow(g_app.hResetBtn, mutationReady ? TRUE : FALSE);
    end_programmatic_edit_update();
}

static void populate_global_controls() {
    ControlState control = {};
    bool haveControlState = get_effective_control_state(&control);
    if (haveControlState && !gui_state_dirty()) {
        apply_control_state_to_gui(&control);
    }

    bool serviceReady = app_is_service_process()
        ? g_app.loaded : gui_service_model_ready(&g_app.guiServiceModel);
#ifndef GREEN_CURVE_SERVICE_BINARY
    populate_gpu_selector();
#endif

    int liveGpuOffsetExcludeLowCount = haveControlState && control.hasGpuOffset
        ? control.gpuOffsetExcludeLowCount
        : g_app.appliedGpuOffsetExcludeLowCount;
    int liveGpuOffsetMHz = haveControlState && control.hasGpuOffset
        ? control.gpuOffsetMHz
        : g_app.appliedGpuOffsetMHz;
    g_app.appliedGpuOffsetExcludeLowCount = liveGpuOffsetExcludeLowCount;
    g_app.appliedGpuOffsetMHz = liveGpuOffsetMHz;
    bool preservePendingCurveEdits = gui_has_pending_curve_or_lock_edits();
    if (!gui_state_dirty()) {
        g_app.guiGpuOffsetExcludeLowCount = liveGpuOffsetExcludeLowCount;
        g_app.guiGpuOffsetMHz = liveGpuOffsetMHz;
        g_app.guiMemOffsetMHz = haveControlState && control.hasMemOffset
            ? control.memOffsetMHz
            : mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz);
        g_app.guiPowerLimitPct = haveControlState && control.hasPowerLimit
            ? control.powerLimitPct : g_app.powerLimitPct;
    }
    debug_log_on_change("populate_global_controls: dirty=%d haveControl=%d liveGpu=%d liveExclude=%d guiGpu=%d guiExclude=%d appliedGpu=%d appliedExclude=%d\n",
        gui_state_dirty() ? 1 : 0,
        haveControlState ? 1 : 0,
        liveGpuOffsetMHz,
        liveGpuOffsetExcludeLowCount,
        g_app.guiGpuOffsetMHz,
        g_app.guiGpuOffsetExcludeLowCount,
        g_app.appliedGpuOffsetMHz,
        g_app.appliedGpuOffsetExcludeLowCount);
    // Every control written here is a child of the main window.
    if (app_main_window()) {
        write_global_control_windows(control, haveControlState, serviceReady);
    }
    // The advertised ranges live in the same snapshot that just drove the
    // enable gates above, so refresh them from the same place.  The call is
    // change-gated inside and is a no-op in the service binary.
    refresh_oc_range_hints();
    if (!preservePendingCurveEdits && !gui_has_pending_global_edits()) {
        detect_locked_tail_from_curve();
    }
    update_fan_controls_enabled_state();
    // Last: this function adopts the applied baselines the pending diff compares
    // against, and detect_locked_tail_from_curve() above can still move the lock,
    // so evaluating any earlier would leave the mask a step behind. The refresh
    // owns the Apply enable -- greyed unless something differs (F-PENDING) -- and
    // is change-gated, so a stable telemetry tick repaints nothing.
    gui_pending_changes_refresh();
    if (!serviceReady || !g_app.loaded) {
        g_app.serviceSnapshotAuthoritative = false;
    }
}

static int displayed_curve_khz(unsigned int rawFreq_kHz) {
    long long v = (long long)rawFreq_kHz;
    if (v > INT_MAX) v = INT_MAX;
    return (int)v;
}

// Record the drift-free VF curve intent that Green Curve just applied (or that the
// service reports as active) into g_app.appliedCurveMHz. This baseline is the ONLY
// source used to display and compare owned VF points, so expected boost/temperature
// drift in the live curve (g_app.curve) can never leak into the editor, the graph,
// fan-only apply detection, or a saved profile. Populated exclusively from intent
// (the DesiredSettings), never from live readback. Call only for real curve applies
// (skip fan-only requests, which carry no curve intent).
//
// Zero-MHz projections and lock-tail points (absolute_with_origin records)
// resolve through gui_applied_curve_baseline_policy.h, the same way Load puts
// them into the editor, so the baseline never falls back to live readback.
static void capture_applied_curve_baseline(const DesiredSettings* desired) {
    if (!desired) return;
    int owned = 0;
    int counts[APPLIED_CURVE_BASELINE_UNRESOLVED + 1] = {};
    int firstUnresolvedCi = -1;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        const int offsetComp = desired->hasGpuOffset
            ? gpu_offset_component_mhz_for_point(i, desired->gpuOffsetMHz,
                  desired->gpuOffsetExcludeLowCount)
            : 0;
        const AppliedCurveBaselinePoint point = applied_curve_baseline_point(
            *desired, i, (long long)curve_stock_base_khz_for_point(i), offsetComp);
        counts[point.source]++;
        if (point.source == APPLIED_CURVE_BASELINE_UNRESOLVED && firstUnresolvedCi < 0)
            firstUnresolvedCi = i;
        applied_set_curve_point_origin(i, point.mhz, point.fromGpuOffset);
        if (point.mhz) owned++;
    }
    debug_log_on_change("capture_applied_curve_baseline: owned=%d explicit=%d lock=%d projection=%d unresolved=%d firstUnresolvedCi=%d point74=%u point75=%u point76=%u lockCi=%d lockMHz=%u\n",
        owned, counts[APPLIED_CURVE_BASELINE_EXPLICIT], counts[APPLIED_CURVE_BASELINE_LOCK],
        counts[APPLIED_CURVE_BASELINE_PROJECTION], counts[APPLIED_CURVE_BASELINE_UNRESOLVED],
        firstUnresolvedCi,
        g_app.appliedCurveMHz[74], g_app.appliedCurveMHz[75], g_app.appliedCurveMHz[76],
        desired->hasLock ? desired->lockCi : -1, desired->hasLock ? desired->lockMHz : 0u);
}

// The values a field shows for a domain the editor's request did not take from
// a profile: the applied control state, or the last read when it has none.
static GuiEditorCurrentScalars gui_editor_current_scalars(const DesiredSettings& editor) {
    ControlState control = {};
    const bool have = get_effective_control_state(&control);
    GuiEditorCurrentScalars c;
    const bool gpu = have && control_state_has_meaningful_gpu(&control);
    c.gpuOffsetMHz = gpu ? control.gpuOffsetMHz : current_applied_gpu_offset_mhz();
    c.gpuOffsetExcludeLowCount = gpu ? control.gpuOffsetExcludeLowCount :
        (current_applied_gpu_offset_excludes_low_points() ? g_app.appliedGpuOffsetExcludeLowCount : 0);
    c.memOffsetMHz = have && control_state_has_meaningful_mem(&control) ? control.memOffsetMHz :
        mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz);
    c.powerLimitPct = have && control_state_has_meaningful_power(&control) ? control.powerLimitPct : g_app.powerLimitPct;
    c.xbarOffsetKhz = have && control.hasXbarOffset ? control.xbarOffsetKhz : g_app.xbarFreqOffsetKhz;
    c.xbarMsvddOffsetUv = have && control.hasXbarMsvddOffset ? control.xbarMsvddOffsetUv : g_app.xbarMsvddOffsetUv;
    c.sysClkOffsetKhz = have && control.hasSysClkOffset ? control.sysClkOffsetKhz : g_app.sysClkFreqOffsetKhz;
    c.videoClkOffsetKhz = have && control.hasVideoClkOffset ? control.videoClkOffsetKhz : g_app.videoClkFreqOffsetKhz;
    c.xbarProjected = g_app.guiXbarOffsetFromProfileLoad;
    c.xbarMsvddProjected = g_app.guiXbarMsvddOffsetFromProfileLoad;
    c.sysClkProjected = g_app.guiSysClkOffsetFromProfileLoad;
    c.videoClkProjected = g_app.guiVideoClkOffsetFromProfileLoad;
    const bool fanChoiceConfirmsHold = g_app.guiFanChoice.chosen &&
        g_app.guiFanChoice.holdSerial != 0 &&
        fan_recovery_hold_published(g_app.serviceFanFault);
    c.fanChanged = editor.hasFan && (fanChoiceConfirmsHold ||
        !fan_setting_matches_current(editor.fanMode, editor.fanPercent, &editor.fanCurve));
    return c;
}

// An Apply whose field diff found nothing, with a personal slot loaded: is the
// slot exactly what the service runs (gui_apply_shape_policy.h)? The same
// drift-free read and predicate as the tray tick, so the two cannot disagree.
static GuiApplyNoChangeOutcome gui_apply_no_change_from_loaded_slot() {
    GuiApplyNoChangeInputs in = {};
    const bool sharedLoaded = g_app.loadedSharedSlot >= 1 &&
        g_app.loadedSharedSlot <= CONFIG_NUM_SLOTS;
    in.loadedSlot = sharedLoaded ? 0 : g_app.guiEditorBaseSlot;
    in.maxSlots = CONFIG_NUM_SLOTS;
    in.serviceAuthoritative = g_app.serviceSnapshotAuthoritative;
    in.activeIntentKnown = g_app.serviceActiveDesiredValid;
    char detail[192] = {};
    if (in.loadedSlot >= 1 && in.loadedSlot <= CONFIG_NUM_SLOTS) {
        auto saved = std::make_unique<DesiredSettings>();
        in.slotReadable = load_profile_from_config(g_app.configPath, in.loadedSlot,
            saved.get(), detail, sizeof(detail), PROFILE_READ_FOR_OWNERSHIP);
        if (in.slotReadable && in.activeIntentKnown) {
            detail[0] = 0;
            in.slotMatchesActive = desired_settings_match_active_service_intent(
                saved.get(), &g_app.serviceActiveDesired, detail, sizeof(detail), true);
        }
    }
    const GuiApplyNoChangeOutcome outcome = gui_apply_no_change_outcome(in);
    debug_log("capture_gui_apply_settings: no field change; loaded slot=%d shared=%d"
              " authoritative=%d activeIntent=%d readable=%d matches=%d -> %s (%s)\n",
        g_app.guiEditorBaseSlot, sharedLoaded ? 1 : 0, in.serviceAuthoritative ? 1 : 0,
        in.activeIntentKnown ? 1 : 0,
        in.slotReadable ? 1 : 0, in.slotMatchesActive ? 1 : 0,
        gui_apply_no_change_outcome_name(outcome), detail[0] ? detail : "-");
    return outcome;
}

// Returns false with resultOut->noChange when there is nothing to send; `err`
// then holds an informational status, not an error. resultOut->loadedSlotApplied
// names the loaded slot when the request is that slot (gui_apply_shape_policy.h).
static bool capture_gui_apply_settings(DesiredSettings* desired, OcApplyBaseline* baselineOut, char* err, size_t errSize, GuiApplyCaptureResult* resultOut) {
    if (resultOut) *resultOut = GuiApplyCaptureResult{};
    if (!desired) return false;
    if (baselineOut) {
        OcApplyBaseline empty = {};
        *baselineOut = empty;
    }

    DesiredSettings full = {};
    if (!capture_gui_desired_settings(&full, false, true, err, errSize)) return false;
    // A held fan stays out of every request shape until it is chosen again.
    const auto leaveHeldFanOut = [](DesiredSettings* request) {
        return fan_recovery_prepare_request(g_app.guiFanChoice, g_app.serviceFanFault, request);
    };
    if (leaveHeldFanOut(&full))
        debug_log("capture_gui_apply_settings: fan left out; held at its emergency duty (serial=%u)\n",
            (unsigned int)g_app.serviceFanFault.serial);

    DesiredSettings fanOnly = {};
    initialize_desired_settings_defaults(&fanOnly);

    ControlState control = {};
    get_effective_control_state(&control);
    const GuiEditorCurrentScalars current = gui_editor_current_scalars(full);
    const int currentGpuOffsetMHz = current.gpuOffsetMHz;
    const int currentGpuOffsetExcludeLowCount = current.gpuOffsetExcludeLowCount;
    const int currentMemOffsetMHz = current.memOffsetMHz;
    const int currentPowerLimitPct = current.powerLimitPct;
    const int currentXbarOffsetKhz = current.xbarOffsetKhz;
    const int currentXbarMsvddUv = current.xbarMsvddOffsetUv;
    const int currentSysClkKhz = current.sysClkOffsetKhz;
    const int currentVideoClkKhz = current.videoClkOffsetKhz;
    if (baselineOut) {
        baselineOut->currentGpuOffsetMHz = currentGpuOffsetMHz;
        baselineOut->currentMemOffsetMHz = currentMemOffsetMHz;
        baselineOut->currentXbarMsvddOffsetUv = currentXbarMsvddUv;
    }

    bool gpuUnchanged = !full.hasGpuOffset || (full.gpuOffsetMHz == currentGpuOffsetMHz && full.gpuOffsetExcludeLowCount == currentGpuOffsetExcludeLowCount);
    bool memUnchanged = !full.hasMemOffset || (full.memOffsetMHz == currentMemOffsetMHz);
    bool powerUnchanged = !full.hasPowerLimit || (full.powerLimitPct == currentPowerLimitPct);
    bool xbarUnchanged =
        (!full.hasXbarOffsetKhz || full.xbarOffsetKhz == currentXbarOffsetKhz) &&
        (!full.hasXbarMsvddOffsetUv || full.xbarMsvddOffsetUv == currentXbarMsvddUv);
    bool sysClkUnchanged =
        !full.hasSysClkOffsetKhz || full.sysClkOffsetKhz == currentSysClkKhz;
    bool videoClkUnchanged =
        !full.hasVideoClkOffsetKhz || full.videoClkOffsetKhz == currentVideoClkKhz;
    debug_log("capture_gui_apply_settings: sys applied=(has=%d %d kHz)"
              " desired=(has=%d %d kHz) unchanged=%d\n",
        control.hasSysClkOffset ? 1 : 0, currentSysClkKhz,
        full.hasSysClkOffsetKhz ? 1 : 0, full.sysClkOffsetKhz,
        sysClkUnchanged ? 1 : 0);
    debug_log("capture_gui_apply_settings: xbar applied=(hasFreq=%d %d kHz hasVolt=%d %d uV)"
              " desired=(hasFreq=%d %d kHz hasVolt=%d %d uV) unchanged=%d\n",
        control.hasXbarOffset ? 1 : 0, currentXbarOffsetKhz,
        control.hasXbarMsvddOffset ? 1 : 0, currentXbarMsvddUv,
        full.hasXbarOffsetKhz ? 1 : 0, full.xbarOffsetKhz,
        full.hasXbarMsvddOffsetUv ? 1 : 0, full.xbarMsvddOffsetUv,
        xbarUnchanged ? 1 : 0);
    const bool fanChanged = current.fanChanged;

    // A fan-only apply must stay fan-only even when the live VF curve has drifted
    // under boost/temperature. Compare each captured point against the drift-free
    // applied-intent baseline (g_app.appliedCurveMHz), NEVER against live readback
    // (g_app.curve). Otherwise expected boost drift on a pre-tail point would make a
    // genuine fan-only change look like a curve edit, triggering a full
    // reset-and-reapply mid-game and reseeding the editor with the drifted value.
    // A point the editor owns that has no applied baseline (baseline == 0) is a real
    // change (e.g. a freshly loaded/typed point) and correctly forces a full apply.
    bool curveUnchanged = true;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (!full.hasCurvePoint[i]) continue;
        if (g_app.curve[i].freq_kHz == 0) continue;
        if (g_app.lockedVi >= 0 && g_app.lockedVi < g_app.numVisible) {
            bool inLockedTail = false;
            for (int vi = g_app.lockedVi; vi < g_app.numVisible; vi++) {
                if (g_app.visibleMap[vi] == i) {
                    inLockedTail = true;
                    break;
                }
            }
            if (inLockedTail) continue;  // lock/tail handled by lockChanged below
        }
        const unsigned int baselineMHz = g_app.appliedCurveMHz[i];
        const bool baselineProjected = g_app.appliedCurveFromGpuOffset[i];
        const bool editorProjected = full.curvePointFromGpuOffset[i] != 0;
        if (gui_apply_curve_point_changed(full.curvePointMHz[i], editorProjected,
                baselineMHz, baselineProjected)) {
            debug_log("capture_gui_apply_settings: curve change ci=%d editor=%u%s baseline=%u%s (drift-free)\n",
                i, full.curvePointMHz[i], editorProjected ? "(projected)" : "",
                baselineMHz, baselineProjected ? "(projected)" : "");
            curveUnchanged = false;
            break;
        }
    }

    bool lockWasApplied = g_app.appliedLockCi >= 0 && g_app.appliedLockFreq > 0;
    bool lockNowActive = full.hasLock && full.lockCi >= 0 && full.lockMHz > 0;
    // Compared through the same policy the editor's pending diff uses, so the
    // greyed Apply button and this verdict cannot disagree. The MHz comparison
    // allows one VF grid step: appliedLockFreq can hold the frequency the
    // hardware settled on rather than the one that was requested, and an exact
    // test made a re-applied profile look permanently changed because the GPU
    // cannot represent the requested value at all.
    GuiPendingLock lockState = {};
    lockState.draftActive = lockNowActive;
    lockState.draftCi = full.lockCi;
    lockState.draftMHz = full.lockMHz;
    lockState.draftMode = (int)full.lockMode;
    lockState.appliedActive = lockWasApplied;
    lockState.appliedCi = g_app.appliedLockCi;
    lockState.appliedMHz = g_app.appliedLockFreq;
    lockState.appliedMode = (int)g_app.appliedLockMode;
    lockState.toleranceMHz = curve_point_verify_tolerance_mhz(
        lockNowActive ? full.lockCi : g_app.appliedLockCi);
    bool lockChanged = gui_pending_lock_changed(lockState);
    debug_log("capture_gui_apply_settings: lockState applied=(ci=%d mhz=%u mode=%s) desired=(has=%d ci=%d mhz=%u mode=%s) changed=%d\n",
        g_app.appliedLockCi,
        g_app.appliedLockFreq,
        lock_mode_name(g_app.appliedLockMode),
        full.hasLock ? 1 : 0,
        full.hasLock ? full.lockCi : -1,
        full.hasLock ? full.lockMHz : 0u,
        lock_mode_name(full.lockMode),
        lockChanged ? 1 : 0);

    GuiApplyChangeSet changed = {};
    changed.gpuOffset = !gpuUnchanged;
    changed.memOffset = !memUnchanged;
    changed.powerLimit = !powerUnchanged;
    changed.advancedClocks = !xbarUnchanged || !sysClkUnchanged || !videoClkUnchanged;
    changed.curve = !curveUnchanged;
    changed.lock = lockChanged;
    changed.fan = fanChanged;
    // A loaded explicit record the service does not run yet is applied whole
    // (gui_apply_shape_policy.h): the field diff above cannot see its captured
    // points, exact values or scope.
    changed.loadedProfile = gui_editor_loaded_record_pending();
    GuiApplyShape shape = gui_apply_shape(changed);
    if (shape == GUI_APPLY_SHAPE_NO_CHANGE) {
        const GuiApplyNoChangeOutcome outcome = gui_apply_no_change_from_loaded_slot();
        if (outcome == GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT) {
            changed.loadedProfile = true;
            shape = gui_apply_shape(changed);
            if (resultOut) resultOut->loadedSlotApplied = g_app.guiEditorBaseSlot;
        } else {
            if (resultOut) resultOut->noChange = true;
            if (outcome == GUI_APPLY_NO_CHANGE_SLOT_ACTIVE)
                set_message(err, errSize, "Slot %d is already active; nothing to apply.",
                    g_app.guiEditorBaseSlot);
            else
                set_message(err, errSize, "No changes to apply.");
        }
    }
    debug_log("capture_gui_apply_settings: shape=%s changed gpu=%d mem=%d power=%d advanced=%d curve=%d lock=%d fan=%d loadedProfile=%d slot=%d\n",
        gui_apply_shape_name(shape), changed.gpuOffset ? 1 : 0,
        changed.memOffset ? 1 : 0, changed.powerLimit ? 1 : 0,
        changed.advancedClocks ? 1 : 0, changed.curve ? 1 : 0,
        changed.lock ? 1 : 0, changed.fan ? 1 : 0,
        changed.loadedProfile ? 1 : 0, g_app.guiEditorBaseSlot);

    if (shape == GUI_APPLY_SHAPE_NO_CHANGE) return false;
    if (shape == GUI_APPLY_SHAPE_FAN_ONLY || shape == GUI_APPLY_SHAPE_POWER_SPARSE) {
        // Sparse: no reset-before-apply, no curve, no lock.  The service merges
        // it into the intent it already owns (gui_apply_shape_policy.h).
        *desired = fanOnly;
        if (fanChanged) {
            desired->hasFan = true;
            desired->fanMode = full.fanMode;
            desired->fanAuto = full.fanAuto;
            desired->fanPercent = full.fanPercent;
            copy_fan_curve(&desired->fanCurve, &full.fanCurve);
        }
        if (shape == GUI_APPLY_SHAPE_POWER_SPARSE) {
            desired->hasPowerLimit = true;
            desired->powerLimitPct = full.powerLimitPct;
            debug_log("capture_gui_apply_settings: power-sparse apply shortcut taken"
                      " (power %d%% -> %d%%, fanChanged=%d); no reset-before-apply\n",
                currentPowerLimitPct, full.powerLimitPct, fanChanged ? 1 : 0);
        } else {
            debug_log("capture_gui_apply_settings: fan-only apply shortcut taken\n");
        }
        return true;
    }

    if (full.hasGpuOffset && full.gpuOffsetExcludeLowCount
        && !selective_gpu_offset_curve_shape_looks_safe(&full, full.gpuOffsetMHz, full.gpuOffsetExcludeLowCount)) {
        set_message(err, errSize,
            "Selective GPU offset with this curve shape is unsafe to apply. Reload or re-save the preset with this build, then verify the lock tail before applying.");
        return false;
    }

    bool fullHasExplicitCurve = false;
    for (int i = 0; i < VF_NUM_POINTS && !fullHasExplicitCurve; i++) {
        if (full.hasCurvePoint[i] || full.curvePointCaptured[i]) fullHasExplicitCurve = true;
    }

    DesiredSettings resetFull = {};
    if (!capture_gui_desired_settings(&resetFull, true, true, err, errSize)) return false;
    leaveHeldFanOut(&resetFull);

    // An explicit-scope base (a loaded imported/captured slot, or such an
    // active profile): send the base with only the edited domains replaced,
    // exactly as the tray would send the slot when nothing was edited.
    {
        bool onBase = false;
        if (!gui_editor_base_overlay_request(resetFull, current, desired, &onBase, "apply", err, errSize))
            return false;
        if (onBase) {
            leaveHeldFanOut(desired);
            desired_prepare_replacement_request(desired);
            return true;
        }
    }

    // Keep the VF curve request sparse. The reset-before-apply step zeros all
    // offsets and re-reads the stock curve; only user-explicit points and the
    // locked tail should be written back after that reset.
    if (!fullHasExplicitCurve) {
        for (int i = 0; i < VF_NUM_POINTS; i++) {
            resetFull.hasCurvePoint[i] = false;
            resetFull.curvePointMHz[i] = 0;
            resetFull.curvePointFromGpuOffset[i] = 0;
            resetFull.curvePointCaptured[i] = 0;
            resetFull.curvePointCapturedOffsetHz[i] = 0;
        }
    }
    const bool editorSelectsManualFan = resetFull.hasFan &&
        fan_request_effective_mode(resetFull.fanMode, resetFull.fanAuto != 0) != FAN_MODE_AUTO;
    const bool carriesFan = gui_full_apply_carries_fan(fanChanged, editorSelectsManualFan);
    if (!carriesFan) {
        resetFull.hasFan = false;
        resetFull.fanAuto = false;
        resetFull.fanMode = FAN_MODE_AUTO;
        resetFull.fanPercent = 0;
    }
    resetFull.resetOcBeforeApply = true;
    debug_log("capture_gui_apply_settings: OC reset-before-apply target gpu=%d exclude=%d mem=%d power=%d fanChanged=%d fanCarried=%d fanMode=%d\n",
        resetFull.gpuOffsetMHz,
        resetFull.gpuOffsetExcludeLowCount,
        resetFull.memOffsetMHz,
        resetFull.powerLimitPct,
        fanChanged ? 1 : 0,
        carriesFan ? 1 : 0,
        resetFull.hasFan ? resetFull.fanMode : -1);
    *desired = resetFull;
    return true;
}

static bool capture_gui_config_settings(DesiredSettings* desired, char* err, size_t errSize) {
    if (!desired) return false;

    DesiredSettings guiDesired = {};
    if (!capture_gui_desired_settings(&guiDesired, true, true, err, errSize)) return false;

    // An explicit-scope base keeps its own record in the slot; only what the
    // user edited replaces it (gui_editor_base_policy.h).
    {
        bool onBase = false;
        const GuiEditorCurrentScalars current = gui_editor_current_scalars(guiDesired);
        if (!gui_editor_base_overlay_request(guiDesired, current, desired, &onBase, "save", err, errSize))
            return false;
        if (onBase) return true;
    }

    DesiredSettings full = {};
    build_full_live_desired_settings(&full);

    merge_desired_settings(&full, &guiDesired);
    if (guiDesired.hasLock) {
        full.hasLock = true;
        full.lockCi = guiDesired.lockCi;
        full.lockMHz = guiDesired.lockMHz;
        full.lockMode = guiDesired.lockMode;
        full.lockTracksAnchor = guiDesired.lockTracksAnchor;
    } else if (g_app.lockedCi >= 0 && g_app.lockedFreq > 0) {
        full.hasLock = true;
        full.lockCi = g_app.lockedCi;
        full.lockMHz = g_app.lockedFreq;
        full.lockMode = g_app.lockMode;
        full.lockTracksAnchor = g_app.guiLockTracksAnchor;
    }
    debug_log("capture_gui_config_settings: resolved lock has=%d ci=%d mhz=%u mode=%s tracksAnchor=%d (source=%s)\n",
        full.hasLock ? 1 : 0,
        full.hasLock ? full.lockCi : -1,
        full.hasLock ? full.lockMHz : 0u,
        lock_mode_name(full.lockMode),
        full.lockTracksAnchor ? 1 : 0,
        guiDesired.hasLock ? "gui" : ((g_app.lockedCi >= 0 && g_app.lockedFreq > 0) ? "live" : "none"));
    *desired = full;
    return true;
}

static bool save_desired_to_config_with_startup(const char* path, const DesiredSettings* desired, bool useCurrentForUnset, int startupState, char* err, size_t errSize) {
    if (!path || !*path) {
        set_message(err, errSize, "No config path");
        return false;
    }

    char buf[64];
    ControlState control = {};
    bool haveControlState = get_effective_control_state(&control);

    int gpuOffset = 0;
    int gpuOffsetExcludeLowCount = 0;
    if (desired && desired->hasGpuOffset) {
        gpuOffset = desired->gpuOffsetMHz;
        gpuOffsetExcludeLowCount = (desired->gpuOffsetExcludeLowCount > 0 && desired->gpuOffsetMHz != 0) ? desired->gpuOffsetExcludeLowCount : 0;
    } else if (haveControlState && control_state_has_meaningful_gpu(&control)) {
        gpuOffset = control.gpuOffsetMHz;
        gpuOffsetExcludeLowCount = (control.gpuOffsetExcludeLowCount > 0 && control.gpuOffsetMHz != 0) ? control.gpuOffsetExcludeLowCount : 0;
    } else {
        resolve_effective_gpu_offset_state_for_config_save(desired, &gpuOffset, &gpuOffsetExcludeLowCount);
    }
    int memOffset = desired && desired->hasMemOffset ? desired->memOffsetMHz : (haveControlState && control_state_has_meaningful_mem(&control) ? control.memOffsetMHz : mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz));
    int powerPct = desired && desired->hasPowerLimit ? desired->powerLimitPct : (haveControlState && control_state_has_meaningful_power(&control) ? control.powerLimitPct : g_app.powerLimitPct);
    int xbarFreqKhz = desired && desired->hasXbarOffsetKhz
        ? desired->xbarOffsetKhz
        : (haveControlState && control.hasXbarOffset
            ? control.xbarOffsetKhz : g_app.xbarFreqOffsetKhz);
    int xbarMsvddUv = desired && desired->hasXbarMsvddOffsetUv
        ? desired->xbarMsvddOffsetUv
        : (haveControlState && control.hasXbarMsvddOffset
            ? control.xbarMsvddOffsetUv : g_app.xbarMsvddOffsetUv);
    int fanMode = desired && desired->hasFan ? desired->fanMode : (haveControlState && control_state_has_meaningful_fan(&control) ? control.fanMode : g_app.activeFanMode);
    int fanPct = desired && desired->hasFan ? clamp_percent(desired->fanPercent) : (haveControlState && control_state_has_meaningful_fan(&control) ? clamp_percent(control.fanFixedPercent) : g_app.activeFanFixedPercent);
    const FanCurveConfig* fanCurve = desired && desired->hasFan ? &desired->fanCurve : (haveControlState && control_state_has_meaningful_fan(&control) ? &control.fanCurve : &g_app.activeFanCurve);
    debug_log("save_desired_to_config_with_startup: path=%s startupState=%d desired=%d controlState=%d gpu=%d exclude=%d mem=%d power=%d fanMode=%d fanPct=%d\n",
        gc_log_path(path),
        startupState,
        desired ? 1 : 0,
        haveControlState ? 1 : 0,
        gpuOffset,
        gpuOffsetExcludeLowCount,
        memOffset,
        powerPct,
        fanMode,
        fanPct);

    size_t cap = 65536;
    size_t used = 0;
    char* out = (char*)malloc(cap);
    if (!out) {
        set_message(err, errSize, "Out of memory building config");
        return false;
    }

    auto appendf = [&](const char* fmt, ...) -> bool {
        if (used + 256 > cap) {
            size_t newCap = cap * 2;
            char* tmp = (char*)realloc(out, newCap);
            if (!tmp) return false;
            out = tmp;
            cap = newCap;
        }
        va_list ap;
        va_start(ap, fmt);
        int n = _vsnprintf_s(out + used, cap - used, _TRUNCATE, fmt, ap);
        va_end(ap);
        if (n < 0) return false;
        used += (size_t)n;
        return true;
    };

    bool buildOk = true;
    if (startupState != CONFIG_STARTUP_PRESERVE) {
        buildOk = buildOk && appendf("[startup]\r\napply_on_launch=%s\r\n", startupState == CONFIG_STARTUP_ENABLE ? "1" : "0");
    }
    buildOk = buildOk && appendf("[debug]\r\nenabled=%s\r\n", g_debug_logging ? "1" : "0");

    const bool legacyScope = !desired || desired->applicationScope == DESIRED_SCOPE_LEGACY || useCurrentForUnset;
    auto writeCtrlKv = [&](const char* k, const char* v) { return appendf("%s=%s\r\n", k, v); };
    buildOk = buildOk && appendf("[controls]\r\n");
    if (legacyScope || (desired && desired->hasGpuOffset)) {
        buildOk = buildOk && appendf("gpu_offset_mhz=%d\r\n", gpuOffset);
        buildOk = buildOk && appendf("gpu_offset_exclude_low_count=%d\r\n", gpuOffsetExcludeLowCount);
    }
    if (legacyScope || (desired && desired->hasLock)) {
        const bool writeLock = (desired && desired->hasLock) || (g_app.lockedCi >= 0 && g_app.lockedFreq > 0);
        buildOk = buildOk && appendf("lock_ci=%d\r\n", desired && desired->hasLock ? desired->lockCi : (g_app.lockedCi >= 0 ? g_app.lockedCi : -1));
        buildOk = buildOk && appendf("lock_mhz=%u\r\n", desired && desired->hasLock ? desired->lockMHz : g_app.lockedFreq);
        buildOk = buildOk && appendf("lock_tracks_anchor=%d\r\n", writeLock ? (desired && desired->hasLock ? (desired->lockTracksAnchor ? 1 : 0) : (g_app.guiLockTracksAnchor ? 1 : 0)) : 0);
        if (desired && desired->hasLock)
            buildOk = buildOk && appendf("lock_mode=%d\r\n", (int)desired->lockMode);
    }
    if (legacyScope || (desired && desired->hasMemOffset))
        buildOk = buildOk && appendf("mem_offset_mhz=%d\r\n", memOffset);
    if (legacyScope || (desired && desired->hasPowerLimit))
        buildOk = buildOk && appendf("power_limit_pct=%d\r\n", powerPct);
    if ((legacyScope && g_app.xbarProbeValid) || (desired && desired->hasXbarOffsetKhz))
        buildOk = buildOk && appendf("xbar_offset_khz=%d\r\n", xbarFreqKhz);
    if ((legacyScope && g_app.xbarProbeValid) || (desired && desired->hasXbarMsvddOffsetUv))
        buildOk = buildOk && appendf("xbar_msvdd_offset_uv=%d\r\n", xbarMsvddUv);
    if (desired && desired->hasSysClkOffsetKhz)
        buildOk = buildOk && appendf("sys_clk_offset_khz=%d\r\n", desired->sysClkOffsetKhz);
    if (desired && desired->hasVideoClkOffsetKhz)
        buildOk = buildOk && appendf("video_clk_offset_khz=%d\r\n", desired->videoClkOffsetKhz);
    if (legacyScope || (desired && desired->hasFan)) {
        StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d", fanPct);
        buildOk = buildOk && appendf("fan_mode=%s\r\n", fan_mode_to_config_value(fanMode));
        buildOk = buildOk && appendf("fan_fixed_pct=%d\r\n", fanPct);
        buildOk = buildOk && appendf("fan=%s\r\n", fanMode == FAN_MODE_AUTO ? "auto" : buf);
    }
    buildOk = buildOk && desired_ini_append_controls_ext(writeCtrlKv, desired);

    buildOk = buildOk && appendf("[curve]\r\n");
    buildOk = buildOk && appendf("format=explicit_vf_points_v1\r\n");
    if (legacyScope || (desired && desired->hasGpuOffset)) {
        buildOk = buildOk && appendf("gpu_offset_mhz=%d\r\n", gpuOffset);
        buildOk = buildOk && appendf("gpu_offset_exclude_low_count=%d\r\n", gpuOffsetExcludeLowCount);
    }
    // The transfer export is a profile like any other, and a receiving install
    // decodes it with the same loader -- so it carries per-point provenance
    // too.  Flattening it here was the same defect as flattening a saved slot,
    // only harder to notice: the loss happened on a machine the user was in the
    // middle of upgrading.
    buildOk = buildOk && appendf("curve_semantics=%s\r\n",
        PROFILE_CURVE_SEMANTICS_ABSOLUTE_WITH_ORIGIN);
    int exportedProjectedPoints = 0;
    for (int i = 0; i < VF_NUM_POINTS && buildOk; i++) {
        ProfileCurvePointRecord point = {};
        if (!profile_curve_point_record_for_save(desired, i, useCurrentForUnset, &point)) continue;
        buildOk = buildOk && appendf("point%d_mhz=%u\r\n", i, point.mhz);
        buildOk = buildOk && appendf("point%d_mv=%u\r\n", i, point.voltMv);
        buildOk = buildOk && appendf("point%d_offset_khz=%d\r\n", i, point.offsetKHz);
        buildOk = buildOk && appendf("point%d_visible=%s\r\n", i,
            (point.visible || !legacyScope) ? "1" : "0");
        if (point.fromGpuOffset) {
            buildOk = buildOk && appendf("point%d_%s=1\r\n", i, PROFILE_CURVE_POINT_ORIGIN_SUFFIX);
            exportedProjectedPoints++;
        }
    }
    buildOk = buildOk && desired_ini_append_curve_ext(writeCtrlKv, desired);
    debug_log("settings transfer export: [curve] written as %s "
        "(gpuOffset=%d excludeLow=%d projectedPoints=%d useCurrentForUnset=%d)\n",
        PROFILE_CURVE_SEMANTICS_ABSOLUTE_WITH_ORIGIN, gpuOffset,
        gpuOffsetExcludeLowCount, exportedProjectedPoints,
        useCurrentForUnset ? 1 : 0);

    buildOk = buildOk && appendf("[fan_curve]\r\n");
    buildOk = buildOk && appendf("poll_interval_ms=%d\r\n", fanCurve->pollIntervalMs);
    buildOk = buildOk && appendf("hysteresis_c=%d\r\n", fanCurve->hysteresisC);
    buildOk = buildOk && appendf("zero_rpm_hysteresis_c=%u\r\n",
        (unsigned)fanCurve->zeroRpmHysteresisC);
    buildOk = buildOk && appendf("zero_rpm_enabled=%d\r\n",
        fanCurve->zeroRpmEnabled ? 1 : 0);
    for (int i = 0; i < FAN_CURVE_MAX_POINTS && buildOk; i++) {
        buildOk = buildOk && appendf("enabled%d=%s\r\n", i, fanCurve->points[i].enabled ? "1" : "0");
        buildOk = buildOk && appendf("temp%d=%d\r\n", i, fanCurve->points[i].temperatureC);
        buildOk = buildOk && appendf("pct%d=%d\r\n", i, fanCurve->points[i].fanPercent);
    }

    if (!buildOk) {
        free(out);
        set_message(err, errSize, "Failed to build config buffer");
        return false;
    }

    const char* replaceSections[] = { "debug", "controls", "curve", "fan_curve" };
    const char* replaceSectionsWithStartup[] = { "startup", "debug", "controls", "curve", "fan_curve" };
    const char* const* sectionsToReplace = (startupState != CONFIG_STARTUP_PRESERVE) ? replaceSectionsWithStartup : replaceSections;
    int sectionCount = (startupState != CONFIG_STARTUP_PRESERVE) ? ARRAY_COUNT(replaceSectionsWithStartup) : ARRAY_COUNT(replaceSections);
    bool ok = write_config_sections_atomic(path, out, sectionsToReplace, sectionCount, err, errSize);
    free(out);
    if (ok) invalidate_tray_profile_cache();
    return ok;
}
