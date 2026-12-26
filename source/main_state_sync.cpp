static bool hardware_initialize(char* detail, size_t detailSize) {
    if (g_app.gpuHandle && g_app.loaded && g_app.vfBackend) return true;
    set_last_apply_phase("hardware initialize: begin");
    debug_log("hardware_initialize: (re)initializing GPU backend\n");
    g_app.lastApplyUsedGpuOffset = true;
    if (!nvapi_init()) {
        set_message(detail, detailSize, "Failed to initialize NvAPI");
        set_last_apply_phase("hardware initialize: NvAPI init failed");
        return false;
    }
    set_last_apply_phase("hardware initialize: enumerate GPU");
    if (!nvapi_enum_gpu()) {
        set_message(detail, detailSize, "No NVIDIA GPU found");
        set_last_apply_phase("hardware initialize: no GPU found");
        return false;
    }
    nvapi_get_name();
    nvapi_read_gpu_metadata();
    bool offsetsOk = false;
    set_last_apply_phase("hardware initialize: VF curve readback");
    if (!read_live_curve_snapshot_settled(4, 40, &offsetsOk)) {
        set_message(detail, detailSize, "Failed to read VF curve from GPU");
        set_last_apply_phase("hardware initialize: VF curve read failed");
        return false;
    }
    (void)offsetsOk;
    // Skip refresh_global_state() while recovering from a recent NVML crash
    // (GPU device reconnect / driver restart).
    // refresh_global_state() issues NVML reads (power limit, clock offsets,
    // fans) that can access-violate while the GPU kernel driver is still in a
    // transitional state after the reconnect — even though NVAPI (used for the
    // VF curve readback above) has already recovered.  A crash here kills
    // whichever thread called hardware_initialize(): the fan runtime recovery
    // thread OR the pipe server thread answering a GUI snapshot, breaking the
    // GUI connection.
    //
    // nvml_crash_recovery_active() is true only while the VEH has flagged a
    // recent stale-handle crash and the driver has not yet settled (the fan
    // runtime thread clears g_nvmlCrashCount the instant a recovery reapply
    // succeeds).  On normal startup it is false and the refresh runs as usual.
    // NOTE: an earlier version checked `g_app.gpuHandle == nullptr` here, but
    // nvapi_enum_gpu() above always sets gpuHandle non-null first, so the skip
    // was dead code and refresh_global_state() always ran — that was the NVML
    // access-violation the recovery loop kept hitting.
    if (nvml_crash_recovery_active()) {
        debug_log("hardware_initialize: skipping global state refresh during NVML crash recovery (crashCount=%ld)\n",
            (long)g_nvmlCrashCount);
    } else {
        set_last_apply_phase("hardware initialize: global state refresh");
        refresh_global_state(detail, detailSize);
    }
    initialize_gui_fan_settings_from_live_state(false);
    // Preserve the service active desired state across reinitializations
    // (e.g. after a driver TDR) so the GUI does not lose track of what
    // the service had applied.
    if (g_serviceHasActiveDesired) {
        debug_log("hardware_initialize: preserving existing service active desired state\n");
    } else {
        g_serviceActiveDesired = {};
        g_serviceActiveDesiredGpu = {};
        g_serviceHasActiveDesired = false;
    }
    // Initialization, telemetry and lifecycle readiness probes are strictly
    // read-only.  A stale/non-effective NVML memory-offset register may be
    // diagnosed and displayed conservatively, but uncertainty is never
    // "corrected" with a hardware write.  Only APPLY/RESET or an authorized
    // lifecycle restoration may mutate GPU state.
    if (!g_serviceHasActiveDesired && g_app.memClockOffsetkHz != 0
        && (g_app.nvmlMemMaxMHz == 0 || g_app.pstateMemMaxMHz == 0))
    {
        debug_log("hardware_initialize: stale mem VF offset %d kHz detected"
            " (nvmlMax=%u pstate=%u); diagnostic only, no write\n",
            g_app.memClockOffsetkHz, g_app.nvmlMemMaxMHz, g_app.pstateMemMaxMHz);
    }
    // Read-only per-domain control-surface probe.  Runs last so the VF mask is
    // already populated; it never writes GPU state and, on hardware where every
    // domain answers, leaves g_app.gpuCapability reporting a full surface —
    // i.e. no behavior change on validated discrete GPUs.
    set_last_apply_phase("hardware initialize: capability probe");
    gpu_probe_control_surface();
#ifdef GREEN_CURVE_SERVICE_BINARY
    trim_working_set();
#endif
    set_last_apply_phase("hardware initialize: complete");
    return true;
}

static void populate_service_snapshot_locked(ServiceSnapshot* snapshot,
    DWORD snapshotLockoutReason) {
    if (!snapshot) return;
    memset(snapshot, 0, sizeof(*snapshot));
    int snapshotGpuOffsetMHz = g_app.appliedGpuOffsetMHz;
    int snapshotGpuOffsetExcludeLowCount = (g_app.appliedGpuOffsetExcludeLowCount > 0 && snapshotGpuOffsetMHz != 0) ? g_app.appliedGpuOffsetExcludeLowCount : 0;
    if (g_serviceControlStateValid && control_state_has_meaningful_gpu(&g_serviceControlState)) {
        snapshotGpuOffsetMHz = g_serviceControlState.gpuOffsetMHz;
        snapshotGpuOffsetExcludeLowCount = (g_serviceControlState.gpuOffsetExcludeLowCount > 0 && snapshotGpuOffsetMHz != 0) ? g_serviceControlState.gpuOffsetExcludeLowCount : 0;
    } else {
        int desiredServiceOffsetMHz = 0;
        int desiredServiceExcludeLowCount = 0;
        if (service_active_desired_gpu_offset_fallback(&desiredServiceOffsetMHz, &desiredServiceExcludeLowCount)) {
            snapshotGpuOffsetMHz = desiredServiceOffsetMHz;
            snapshotGpuOffsetExcludeLowCount = desiredServiceExcludeLowCount;
        }
    }
    snapshot->initialized = g_app.gpuHandle != nullptr;
    snapshot->loaded = g_app.loaded;
    snapshot->fanSupported = g_app.fanSupported;
    snapshot->fanRangeKnown = g_app.fanRangeKnown;
    snapshot->fanIsAuto = g_app.fanIsAuto;
    snapshot->fanCurveRuntimeActive = g_app.fanCurveRuntimeActive;
    snapshot->fanFixedRuntimeActive = g_app.fanFixedRuntimeActive;
    snapshot->gpuOffsetRangeKnown = g_app.gpuOffsetRangeKnown;
    snapshot->memOffsetRangeKnown = g_app.memOffsetRangeKnown;
    snapshot->curveOffsetRangeKnown = g_app.curveOffsetRangeKnown;
    snapshot->gpuTemperatureValid = g_app.gpuTemperatureValid;
    snapshot->vfReadSupported = g_app.vfBackend && g_app.vfBackend->readSupported;
    snapshot->vfWriteSupported = g_app.vfBackend && g_app.vfBackend->writeSupported;
    snapshot->vfBestGuess = vf_backend_is_best_guess(g_app.vfBackend);
    snapshot->adapterCount = g_app.adapterCount;
    snapshot->selectedAdapterIndex = g_app.selectedGpuIndex;
    snapshot->selectedAdapterOrdinalFallback = g_app.selectedGpuOrdinalFallback;
    memcpy(snapshot->adapters, g_app.adapters, sizeof(snapshot->adapters));
    snapshot->gpuFamily = g_app.gpuFamily;
    snapshot->numPopulated = g_app.numPopulated;
    snapshot->gpuClockOffsetkHz = g_app.gpuClockOffsetkHz;
    snapshot->memClockOffsetkHz = g_app.memClockOffsetkHz;
    snapshot->gpuClockOffsetMinMHz = g_app.gpuClockOffsetMinMHz;
    snapshot->gpuClockOffsetMaxMHz = g_app.gpuClockOffsetMaxMHz;
    snapshot->memOffsetMinMHz = g_app.memClockOffsetMinMHz;
    snapshot->memOffsetMaxMHz = g_app.memClockOffsetMaxMHz;
    snapshot->curveOffsetMinkHz = g_app.curveOffsetMinkHz;
    snapshot->curveOffsetMaxkHz = g_app.curveOffsetMaxkHz;
    snapshot->powerLimitPct = g_app.powerLimitPct;
    snapshot->powerLimitDefaultmW = g_app.powerLimitDefaultmW;
    snapshot->powerLimitCurrentmW = g_app.powerLimitCurrentmW;
    snapshot->powerLimitMinmW = g_app.powerLimitMinmW;
    snapshot->powerLimitMaxmW = g_app.powerLimitMaxmW;
    snapshot->appliedGpuOffsetMHz = snapshotGpuOffsetMHz;
    snapshot->appliedGpuOffsetExcludeLowCount = snapshotGpuOffsetExcludeLowCount;
    snapshot->lastApplyUsedGpuOffset = g_app.lastApplyUsedGpuOffset;
    // RC7 fix: only report the lock from active desired if the hardware
    // is actually loaded and the reapply has confirmed the settings stuck.
    // When hardware_initialize fails (e.g. nvapi_init FAILED after recovery),
    // g_app.loaded is false and there is no applied lock regardless of what
    // the stale active desired claims.  The hardware state is unknown/stock.
    // While g_serviceReapplyInProgress is set, the GPU was just reconnected
    // and the desired lock has NOT been reapplied — fall through to live
    // curve detection so the GUI does not falsely display a locked tail.
    bool reapplyPending = InterlockedExchangeAdd(&g_serviceReapplyInProgress, 0) != 0;
    bool snapshotLockFromActiveDesired = app_is_service_process()
        && g_app.loaded
        && g_app.gpuHandle
        && g_serviceHasActiveDesired
        && g_serviceActiveDesired.hasLock
        && g_serviceActiveDesired.lockCi >= 0
        && g_serviceActiveDesired.lockCi < VF_NUM_POINTS
        && g_serviceActiveDesired.lockMHz > 0
        && !reapplyPending;
    // Without an active desired lock the markers are the only source
    // (service_reset_lock_policy.h), so whatever clears intent must clear them.
    const ServiceSnapshotLockProjection lockProjection =
        service_snapshot_lock_projection(snapshotLockFromActiveDesired,
            g_serviceActiveDesired, g_app);
    snapshot->hasLock = lockProjection.hasLock;
    snapshot->lockCi = lockProjection.lockCi;
    snapshot->lockMHz = lockProjection.lockMHz;
    snapshot->lockMode = lockProjection.lockMode;
    snapshot->lockTracksAnchor = lockProjection.lockTracksAnchor;
    if (snapshotLockFromActiveDesired &&
        (snapshot->lockCi != g_app.lockedCi || snapshot->lockMHz != g_app.lockedFreq)) {
        debug_log("populate_service_snapshot: reporting active desired lock ci=%d mhz=%u mode=%s instead of live-detected ci=%d mhz=%u\n",
            snapshot->lockCi,
            snapshot->lockMHz,
            lock_mode_name(g_serviceActiveDesired.lockMode),
            g_app.lockedCi,
            g_app.lockedFreq);
    }
    if (app_is_service_process() && !snapshotLockFromActiveDesired &&
        snapshot->hasLock) {
        // A lock reported without owning intent is either a retained cap after
        // a failed Reset or a stale record; say which markers produced it.
        debug_log_on_change("populate_service_snapshot: reporting lock markers without active desired lock ci=%d mhz=%u mode=%s applied=ci%d/%u activeDesired=%d reapplyPending=%d loaded=%d\n",
            snapshot->lockCi, snapshot->lockMHz,
            lock_mode_name((LockMode)snapshot->lockMode),
            g_app.appliedLockCi, g_app.appliedLockFreq,
            g_serviceHasActiveDesired ? 1 : 0, reapplyPending ? 1 : 0,
            g_app.loaded ? 1 : 0);
    }
    int snapshotFanMode = current_green_curve_fan_intent_mode();
    int snapshotFanFixedPercent = current_green_curve_fan_intent_fixed_percent();
    const FanCurveConfig* snapshotFanCurve = current_green_curve_fan_intent_curve();
    if (snapshotFanMode == FAN_MODE_AUTO && !g_app.fanIsAuto && live_fan_policy_readback_complete()) {
        debug_log_on_change("fan intent: live fan policy reads manual while Green Curve intent is Auto (no fan runtime of ours); preserving Auto in service snapshot\n");
    }
    snapshot->activeFanMode = snapshotFanMode;
    snapshot->activeFanFixedPercent = snapshotFanFixedPercent;
    snapshot->gpuTemperatureC = g_app.gpuTemperatureC;
    snapshot->fanCount = g_app.fanCount;
    snapshot->fanMinPct = g_app.fanMinPct;
    snapshot->fanMaxPct = g_app.fanMaxPct;
    memcpy(snapshot->fanPercent, g_app.fanPercent, sizeof(snapshot->fanPercent));
    memcpy(snapshot->fanTargetPercent, g_app.fanTargetPercent, sizeof(snapshot->fanTargetPercent));
    memcpy(snapshot->fanRpm, g_app.fanRpm, sizeof(snapshot->fanRpm));
    memcpy(snapshot->fanPolicy, g_app.fanPolicy, sizeof(snapshot->fanPolicy));
    memcpy(snapshot->fanControlSignal, g_app.fanControlSignal, sizeof(snapshot->fanControlSignal));
    memcpy(snapshot->fanTargetMask, g_app.fanTargetMask, sizeof(snapshot->fanTargetMask));
    memcpy(snapshot->curve, g_app.curve, sizeof(snapshot->curve));
    memcpy(snapshot->freqOffsets, g_app.freqOffsets, sizeof(snapshot->freqOffsets));
    copy_fan_curve(&snapshot->activeFanCurve, snapshotFanCurve);
    StringCchCopyA(snapshot->gpuName, ARRAY_COUNT(snapshot->gpuName), g_app.gpuName);
    StringCchCopyA(snapshot->ownerUser, ARRAY_COUNT(snapshot->ownerUser), g_app.backgroundServiceOwnerUser);
    snapshot->ownerSessionId = g_app.backgroundServiceOwnerSessionId;
    snapshot->ownerUtcMs = g_app.backgroundServiceOwnerUtcMs;
    // Recovery is now a process-bound controlled continuation rather than an
    // in-process reload/thread.  Keep the legacy snapshot fields meaningful
    // without reviving the removed cooldown/timestamp state.
    bool reapplyInProgress =
        InterlockedExchangeAdd(&g_serviceReapplyInProgress, 0) != 0;
    snapshot->serviceInRecovery = reapplyInProgress ||
        g_serviceControlledRecoveryValidated ||
        InterlockedExchangeAdd(&g_serviceRestartPreparing, 0) != 0 ||
        InterlockedExchangeAdd(&g_serviceRestartRequested, 0) != 0;
    snapshot->lastRecoveryTickMs = 0;
    snapshot->serviceReapplyInProgress = reapplyInProgress;
    snapshot->activeProfileSource = (gc_u32)g_serviceActiveProfileSource;
    snapshot->activeProfileSlot = (gc_u32)g_serviceActiveProfileSlot;
    snapshot->lastLifecycleTrigger = (gc_u32)g_serviceLastLifecycleTrigger;
    snapshot->lastLifecycleResult = (gc_u32)g_serviceLastLifecycleResult;
    snapshot->autoRestoreLockoutReason = snapshotLockoutReason;
    snapshot->autoApplyFailure = service_auto_apply_failure_for_snapshot_locked(snapshotLockoutReason);
    snapshot->fanFault = service_fan_fault_for_snapshot_locked();
    snapshot->liveSensors = service_live_sensors_for_snapshot();  // v40
    snapshot->vfTailFloor = service_vf_tail_floor_publish(g_app.vfTailFloor, vf_tail_floor_current_khz() != 0);  // v41
    snapshot->health.availableMutationDomains = gpu_capability_available_domains(&g_app.gpuCapability);
    snapshot->health.capabilityMemoryTopology = (gc_u8)g_app.gpuCapability.memoryTopology;
    snapshot->health.capabilityDomainsPacked = gpu_capability_pack_domains(&g_app.gpuCapability);
    snapshot->xbarSupported = g_app.xbarProbeValid;
    snapshot->xbarOffsetReadbackValid = g_app.xbarFreqReadbackValid;
    snapshot->xbarOffsetKhz = g_app.xbarFreqOffsetKhz;
    snapshot->xbarMsvddOffsetReadbackValid = g_app.xbarMsvddReadbackValid;
    snapshot->xbarMsvddOffsetUv = g_app.xbarMsvddOffsetUv;
    snapshot->xbarMeasuredClockKhz = g_app.xbarMeasuredClockKhz;
    snapshot->xbarMeasuredVoltageUv = g_app.xbarMeasuredVoltageUv;
    snapshot->sysClkSupported = g_app.sysClkProbeValid;
    snapshot->sysClkOffsetReadbackValid = g_app.sysClkFreqReadbackValid;
    snapshot->sysClkOffsetKhz = g_app.sysClkFreqOffsetKhz;
    snapshot->sysClkMeasuredClockKhz = g_app.sysClkMeasuredClockKhz;
    snapshot->videoClkSupported = g_app.videoClkProbeValid;
    snapshot->videoClkOffsetReadbackValid = g_app.videoClkFreqReadbackValid;
    snapshot->videoClkOffsetKhz = g_app.videoClkFreqOffsetKhz;
    snapshot->videoClkMeasuredClockKhz = g_app.videoClkMeasuredClockKhz;
}

static void populate_service_snapshot(ServiceSnapshot* snapshot) {
    if (!snapshot) return;
    DWORD snapshotLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    service_auto_restore_is_locked_out(&snapshotLockoutReason);
    EnterCriticalSection(&g_appLock);
    populate_service_snapshot_locked(snapshot, snapshotLockoutReason);
    LeaveCriticalSection(&g_appLock);
}

static void populate_control_state_locked(ControlState* state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->valid = true;
    bool gpuOffsetFromHardware = false;
    state->hasGpuOffset = true;
    state->gpuOffsetMHz = current_applied_gpu_offset_mhz(&gpuOffsetFromHardware);
    state->gpuOffsetExcludeLowCount = (current_applied_gpu_offset_excludes_low_points() && state->gpuOffsetMHz != 0) ? g_app.appliedGpuOffsetExcludeLowCount : 0;
    state->hasMemOffset = true;
    state->memOffsetMHz = mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz);
    state->hasPowerLimit = true;
    state->powerLimitPct = g_app.powerLimitPct;
    state->hasFan = true;
    state->fanMode = current_green_curve_fan_intent_mode();
    state->fanFixedPercent = current_green_curve_fan_intent_fixed_percent();
    state->fanCurrentPercent = current_displayed_fan_percent();
    state->fanCurrentTemperatureC = g_app.gpuTemperatureValid ? g_app.gpuTemperatureC : 0;
    copy_fan_curve(&state->fanCurve, current_green_curve_fan_intent_curve());
    ensure_valid_fan_curve_config(&state->fanCurve);
    state->hasXbarOffset = g_app.xbarProbeValid;
    state->xbarOffsetReadbackValid = g_app.xbarFreqReadbackValid;
    state->xbarOffsetKhz = g_app.xbarFreqOffsetKhz;
    state->hasXbarMsvddOffset = g_app.xbarProbeValid;
    state->xbarMsvddOffsetReadbackValid = g_app.xbarMsvddReadbackValid;
    state->xbarMsvddOffsetUv = g_app.xbarMsvddOffsetUv;
    state->hasSysClkOffset = g_app.sysClkProbeValid;
    state->sysClkOffsetReadbackValid = g_app.sysClkFreqReadbackValid;
    state->sysClkOffsetKhz = g_app.sysClkFreqOffsetKhz;
    state->hasVideoClkOffset = g_app.videoClkProbeValid;
    state->videoClkOffsetReadbackValid = g_app.videoClkFreqReadbackValid;
    state->videoClkOffsetKhz = g_app.videoClkFreqOffsetKhz;

    // Protocol v14: the values above intentionally keep a last-known or intent
    // fallback so a degraded read still leaves the editor populated.  These bits
    // are what stops that fallback from being mistaken for proof that the
    // hardware still holds Green Curve's settings.  Fan policy/target ride in
    // the snapshot, so their validity is published here alongside the scalars.
    ControlReadbackFacts facts = {};
    facts.gpuOffsetFromHardware = gpuOffsetFromHardware;
    facts.memOffsetRead = g_app.readback.memOffset;
    facts.powerRead = g_app.readback.powerLimit;
    facts.powerDefaultmW = g_app.powerLimitDefaultmW;
    facts.powerCurrentmW = g_app.powerLimitCurrentmW;
    facts.fanSupported = g_app.fanSupported;
    facts.fanCount = g_app.fanCount;
    facts.fanPolicyKnown = g_app.readback.fan.policy;
    facts.fanTargetKnown = g_app.readback.fan.target;
    apply_control_readback_validity(state, &facts);
    debug_log_on_change("control state readback validity: gpu=%d mem=%d power=%d fanPolicy=%d fanTarget=%d\n",
        state->gpuOffsetReadbackValid ? 1 : 0, state->memOffsetReadbackValid ? 1 : 0,
        state->powerLimitReadbackValid ? 1 : 0, state->fanPolicyReadbackValid ? 1 : 0,
        state->fanTargetReadbackValid ? 1 : 0);
}

static void populate_control_state(ControlState* state) {
    if (!state) return;
    EnterCriticalSection(&g_appLock);
    populate_control_state_locked(state);
    LeaveCriticalSection(&g_appLock);
}

#include "main_service_state_envelope.cpp"

#include "main_observed_lock.cpp"

static void apply_service_snapshot_to_app(const ServiceSnapshot* snapshot,
    bool activeDesiredValid, const DesiredSettings* activeDesired, bool fromFullSync) {
    (void)fromFullSync;
    if (!snapshot) return;
    EnterCriticalSection(&g_appLock);
#ifndef GREEN_CURVE_SERVICE_BINARY
    GpuAdapterInfo previousSelectedGpu = g_app.selectedGpu;
#endif
    g_app.serviceSnapshotAuthoritative = true;
    g_app.serviceActiveProfileSource = (ServiceProfileSource)snapshot->activeProfileSource;
    g_app.serviceActiveProfileSlot = snapshot->activeProfileSlot;
    // Identity and intent of ONE envelope, before the sync below judges them
    // (applied_profile_indicator_policy.h, "Projection order").
    g_app.serviceActiveDesiredValid = activeDesiredValid && activeDesired;
    if (!g_app.serviceActiveDesiredValid)
        memset(&g_app.serviceActiveDesired, 0, sizeof(g_app.serviceActiveDesired));
    else if (activeDesired != &g_app.serviceActiveDesired)
        g_app.serviceActiveDesired = *activeDesired;
    g_app.serviceLastLifecycleTrigger = (ServiceLifecycleTrigger)snapshot->lastLifecycleTrigger;
    g_app.serviceLastLifecycleResult = (ServiceLifecycleResult)snapshot->lastLifecycleResult;
    g_app.serviceAutoRestoreLockoutReason = (ServiceAutoRestoreLockoutReason)snapshot->autoRestoreLockoutReason;
    g_app.serviceAutoApplyFailure = snapshot->autoApplyFailure;
    g_app.serviceFanFault = snapshot->fanFault;
    g_app.liveSensors = snapshot->liveSensors;  // v40 (live_sensor_strip.h)
    vf_tail_floor_adopt_from_service(snapshot->vfTailFloor);  // v41 (vf_tail_floor_runtime.h)
    gc_u32 previousCapabilityPacked =
        gpu_capability_pack_domains(&g_app.gpuCapability);
    gc_u32 previousMemoryTopology = g_app.gpuCapability.memoryTopology;
    gpu_capability_unpack_domains(&g_app.gpuCapability,
        snapshot->health.capabilityDomainsPacked,
        snapshot->health.capabilityMemoryTopology);
    if (previousCapabilityPacked !=
            snapshot->health.capabilityDomainsPacked ||
        previousMemoryTopology != g_app.gpuCapability.memoryTopology) {
        debug_log("service snapshot capability: packed=0x%04lX topology=%s\n",
            (unsigned long)snapshot->health.capabilityDomainsPacked,
            gpu_memory_topology_name(g_app.gpuCapability.memoryTopology));
    }
    g_app.loaded = snapshot->loaded;
    g_app.fanSupported = snapshot->fanSupported;
    g_app.fanRangeKnown = snapshot->fanRangeKnown;
    g_app.fanIsAuto = snapshot->fanIsAuto;
    g_app.fanCurveRuntimeActive = snapshot->fanCurveRuntimeActive;
    g_app.fanFixedRuntimeActive = snapshot->fanFixedRuntimeActive;
    g_app.gpuOffsetRangeKnown = snapshot->gpuOffsetRangeKnown;
    g_app.memOffsetRangeKnown = snapshot->memOffsetRangeKnown;
    g_app.curveOffsetRangeKnown = snapshot->curveOffsetRangeKnown;
    g_app.gpuTemperatureValid = snapshot->gpuTemperatureValid;
    g_app.adapterCount = snapshot->adapterCount > MAX_GPU_ADAPTERS ? MAX_GPU_ADAPTERS : snapshot->adapterCount;
    g_app.selectedGpuIndex = snapshot->selectedAdapterIndex;
    g_app.selectedNvmlIndex = snapshot->selectedAdapterIndex;
    g_app.selectedGpuOrdinalFallback = snapshot->selectedAdapterOrdinalFallback;
    memcpy(g_app.adapters, snapshot->adapters, sizeof(g_app.adapters));
    if (g_app.selectedGpuIndex < g_app.adapterCount) {
        g_app.selectedGpu = g_app.adapters[g_app.selectedGpuIndex];
        g_app.selectedGpuIdentityValid = g_app.selectedGpu.valid;
    }
#ifndef GREEN_CURVE_SERVICE_BINARY
    bool selectedGpuChanged = previousSelectedGpu.valid != g_app.selectedGpu.valid ||
        previousSelectedGpu.deviceId != g_app.selectedGpu.deviceId ||
        previousSelectedGpu.subSystemId != g_app.selectedGpu.subSystemId ||
        previousSelectedGpu.pciRevisionId != g_app.selectedGpu.pciRevisionId ||
        previousSelectedGpu.extDeviceId != g_app.selectedGpu.extDeviceId ||
        previousSelectedGpu.pciDomain != g_app.selectedGpu.pciDomain ||
        previousSelectedGpu.pciBus != g_app.selectedGpu.pciBus ||
        previousSelectedGpu.pciDevice != g_app.selectedGpu.pciDevice ||
        previousSelectedGpu.pciFunction != g_app.selectedGpu.pciFunction;
#endif
    g_app.gpuFamily = snapshot->gpuFamily;
    g_app.xbarProbeValid = snapshot->xbarSupported;
    g_app.xbarFreqReadbackValid = snapshot->xbarOffsetReadbackValid;
    g_app.xbarMsvddReadbackValid = snapshot->xbarMsvddOffsetReadbackValid;
    g_app.xbarFreqOffsetKhz = snapshot->xbarOffsetKhz;
    g_app.xbarMsvddOffsetUv = snapshot->xbarMsvddOffsetUv;
    g_app.xbarMeasuredClockKhz = snapshot->xbarMeasuredClockKhz;
    g_app.xbarMeasuredVoltageUv = snapshot->xbarMeasuredVoltageUv;
    g_app.sysClkProbeValid = snapshot->sysClkSupported;
    g_app.sysClkFreqReadbackValid = snapshot->sysClkOffsetReadbackValid;
    g_app.sysClkFreqOffsetKhz = snapshot->sysClkOffsetKhz;
    g_app.sysClkMeasuredClockKhz = snapshot->sysClkMeasuredClockKhz;
    g_app.videoClkProbeValid = snapshot->videoClkSupported;
    g_app.videoClkFreqReadbackValid = snapshot->videoClkOffsetReadbackValid;
    g_app.videoClkFreqOffsetKhz = snapshot->videoClkOffsetKhz;
    g_app.videoClkMeasuredClockKhz = snapshot->videoClkMeasuredClockKhz;
    g_app.numPopulated = snapshot->numPopulated;
    g_app.gpuClockOffsetkHz = snapshot->gpuClockOffsetkHz; g_app.memClockOffsetkHz = snapshot->memClockOffsetkHz;
    g_app.gpuClockOffsetMinMHz = snapshot->gpuClockOffsetMinMHz;
    g_app.gpuClockOffsetMaxMHz = snapshot->gpuClockOffsetMaxMHz;
    g_app.memClockOffsetMinMHz = snapshot->memOffsetMinMHz; g_app.memClockOffsetMaxMHz = snapshot->memOffsetMaxMHz;
    g_app.curveOffsetMinkHz = snapshot->curveOffsetMinkHz;
    g_app.curveOffsetMaxkHz = snapshot->curveOffsetMaxkHz;
    g_app.powerLimitPct = snapshot->powerLimitPct;
    g_app.powerLimitDefaultmW = snapshot->powerLimitDefaultmW;
    g_app.powerLimitCurrentmW = snapshot->powerLimitCurrentmW;
    g_app.powerLimitMinmW = snapshot->powerLimitMinmW;
    g_app.powerLimitMaxmW = snapshot->powerLimitMaxmW;
    g_app.appliedGpuOffsetMHz = snapshot->appliedGpuOffsetMHz;
    g_app.appliedGpuOffsetExcludeLowCount =
        snapshot->appliedGpuOffsetMHz != 0
            ? snapshot->appliedGpuOffsetExcludeLowCount : 0;
    g_app.lastApplyUsedGpuOffset = snapshot->lastApplyUsedGpuOffset;
    g_app.activeFanMode = snapshot->activeFanMode;
    g_app.activeFanFixedPercent = snapshot->activeFanFixedPercent;
    g_app.gpuTemperatureC = snapshot->gpuTemperatureC;
    g_app.fanCount = snapshot->fanCount;
    g_app.fanMinPct = snapshot->fanMinPct;
    g_app.fanMaxPct = snapshot->fanMaxPct;
    memcpy(g_app.fanPercent, snapshot->fanPercent, sizeof(g_app.fanPercent));
    memcpy(g_app.fanTargetPercent, snapshot->fanTargetPercent, sizeof(g_app.fanTargetPercent));
    memcpy(g_app.fanRpm, snapshot->fanRpm, sizeof(g_app.fanRpm));
    memcpy(g_app.fanPolicy, snapshot->fanPolicy, sizeof(g_app.fanPolicy));
    memcpy(g_app.fanControlSignal, snapshot->fanControlSignal, sizeof(g_app.fanControlSignal));
    memcpy(g_app.fanTargetMask, snapshot->fanTargetMask, sizeof(g_app.fanTargetMask));
    memcpy(g_app.curve, snapshot->curve, sizeof(g_app.curve));
    g_app.vfFrequenciesHzValid = g_app.vfOffsetsHzValid = false;
    memcpy(g_app.freqOffsets, snapshot->freqOffsets, sizeof(g_app.freqOffsets));
    copy_fan_curve(&g_app.activeFanCurve, &snapshot->activeFanCurve);
    StringCchCopyA(g_app.gpuName, ARRAY_COUNT(g_app.gpuName), snapshot->gpuName);
    StringCchCopyA(g_app.backgroundServiceOwnerUser, ARRAY_COUNT(g_app.backgroundServiceOwnerUser), snapshot->ownerUser);
    g_app.backgroundServiceOwnerSessionId = snapshot->ownerSessionId;
    g_app.backgroundServiceOwnerUtcMs = snapshot->ownerUtcMs;
    rebuild_visible_map();
    update_gui_stock_base_estimate();
    // A flatten another tool set is shown as the editor lock; the stale-lock
    // clear below must not withdraw that projection every second.
    const bool editorShowsObservedLock = project_observed_external_lock(snapshot);
    // F-REL-2e: clear a stale ADOPTED GUI lock when the service has authoritatively
    // reset to no-lock (e.g. reset-to-defaults after an out-of-band restart) and the
    // user has no unsaved edits.  This runs OUTSIDE should_accept_service_curve_lock_
    // detection() — that gate returns false whenever lockedCi>=0, which would
    // otherwise pin the stale lock checkbox / point value / "Lock:" header forever
    // after a reset.  Narrow on purpose: only fires when the snapshot authoritatively
    // reports no lock (a real recovery still reports the active desired lock, so this
    // never fights an in-flight reapply), the user is NOT dirty-editing, and the
    // current GUI lock matches the last applied/adopted lock (never a fresh,
    // unapplied user edit).
    if (snapshot->loaded && !snapshot->hasLock && !gui_state_dirty()
        && !editorShowsObservedLock
        && g_app.lockedCi >= 0
        && g_app.lockedCi == g_app.appliedLockCi
        && g_app.lockedFreq == g_app.appliedLockFreq) {
        debug_log("apply_service_snapshot_to_app: service reports no lock and GUI is not dirty — "
            "clearing stale adopted GUI lock ci=%d mhz=%u and forcing a full GUI refresh to match the reset state\n",
            g_app.lockedCi, g_app.lockedFreq);
        g_app.lockedCi = -1;
        g_app.lockedFreq = 0;
        g_app.lockMode = LOCK_MODE_NONE;
        g_app.lockedVi = -1;
        g_app.appliedLockCi = -1;
        g_app.appliedLockFreq = 0;
        g_app.appliedLockVi = -1;
        g_app.appliedLockMode = LOCK_MODE_NONE;
        g_app.guiLockTracksAnchor = true;
        // The per-second telemetry poll deliberately does NOT resync the editable
        // curve/lock controls (so it never wipes in-progress edits).  Since we just
        // cleared an adopted lock to follow a service reset, request the same full
        // visual resync the Refresh button performs (graph, per-point fields, lock
        // checkboxes, "Lock:" header) so the WHOLE GUI reflects the default state —
        // not just internal state.  Without this only field state changes and the
        // graph/checkbox/header stay stale until the user presses Refresh.
        g_guiForceFullRefresh = true;
    }
    // Sync lockMode from snapshot when the lock point matches, even when
    // should_accept_service_curve_lock_detection() returns false (which it
    // does when the GUI already has a lock set).  Gate: NEVER while the GUI
    // holds divergent pending lock intent (lockMode != appliedLockMode, e.g.
    // a FLATTEN->HARD checkbox click or a loaded HARD profile at the same
    // point) or unsaved edits — the per-second telemetry snapshot still
    // carries the previously APPLIED mode and would silently revert the
    // user's pin before Apply ("No changes to apply") and corrupt saves.
    if (snapshot->loaded && snapshot->hasLock && snapshot->lockCi >= 0 && snapshot->lockMHz > 0
        && g_app.lockedCi == snapshot->lockCi && g_app.lockedFreq == snapshot->lockMHz
        && (g_app.lockMode != (LockMode)snapshot->lockMode || g_app.appliedLockMode != (LockMode)snapshot->lockMode)) {
        if (lock_mode_sync_allowed((int)g_app.lockMode, (int)g_app.appliedLockMode, gui_state_dirty())) {
            g_app.lockMode = (LockMode)snapshot->lockMode;
            g_app.appliedLockMode = (LockMode)snapshot->lockMode;
            debug_log("apply_service_snapshot_to_app: synced lockMode=%s from snapshot (same lock point ci=%d mhz=%u)\n",
                lock_mode_name(g_app.lockMode), g_app.lockedCi, g_app.lockedFreq);
        } else {
            // Per-second telemetry calls this; log only when the skipped
            // state changes so a pending pin doesn't spam the debug log.
            static int lastSkipLogged = -1;
            int skipState = ((int)g_app.lockMode << 8) | ((int)g_app.appliedLockMode << 4) | (snapshot->lockMode & 0xF);
            if (skipState != lastSkipLogged) {
                lastSkipLogged = skipState;
                debug_log("apply_service_snapshot_to_app: lockMode sync skipped (pending lock intent gui=%s applied=%s snapshot=%s dirty=%d ci=%d mhz=%u)\n",
                    lock_mode_name(g_app.lockMode),
                    lock_mode_name(g_app.appliedLockMode),
                    lock_mode_name((LockMode)snapshot->lockMode),
                    gui_state_dirty() ? 1 : 0,
                    g_app.lockedCi, g_app.lockedFreq);
            }
        }
    }
    if (snapshot->loaded && should_accept_service_curve_lock_detection()) {
        if (snapshot->hasLock && snapshot->lockCi >= 0 && snapshot->lockMHz > 0) {
            g_app.lockedCi = snapshot->lockCi;
            g_app.lockedFreq = snapshot->lockMHz;
            g_app.lockMode = (LockMode)snapshot->lockMode;
            g_app.lockedVi = -1;
            for (int vi = 0; vi < g_app.numVisible; vi++) {
                if (g_app.visibleMap[vi] == snapshot->lockCi) {
                    g_app.lockedVi = vi;
                    break;
                }
            }
            g_app.guiLockTracksAnchor = snapshot->lockTracksAnchor;
            g_app.appliedLockVi = g_app.lockedVi;
            g_app.appliedLockCi = g_app.lockedCi;
            g_app.appliedLockFreq = g_app.lockedFreq;
            g_app.appliedLockMode = (LockMode)snapshot->lockMode;
            debug_log("apply_service_snapshot_to_app: adopted service lock ci=%d mhz=%u mode=%s visible=%d\n",
                g_app.lockedCi, g_app.lockedFreq, lock_mode_name(g_app.lockMode), g_app.lockedVi);
        } else {
            // When the service authoritatively reports no lock, clear any stale
            // adopted lock state without adopting an unowned live flat tail
            // from g_app.curve (§5.3 / §8.5).
            g_app.lockedCi = -1;
            g_app.lockedFreq = 0;
            g_app.lockMode = LOCK_MODE_NONE;
            g_app.guiLockTracksAnchor = true;
            g_app.lockedVi = -1;
            g_app.appliedLockCi = -1;
            g_app.appliedLockFreq = 0;
            g_app.appliedLockVi = -1;
            g_app.appliedLockMode = LOCK_MODE_NONE;
        }
    }

    // Sync GUI fan mode to the service snapshot only when the user hasn't
    // explicitly changed it (e.g. after loading a profile but before applying).
    if (!gui_state_dirty()) {
        g_app.guiFanMode = snapshot->activeFanMode;
        if (snapshot->activeFanMode == FAN_MODE_FIXED) {
            g_app.guiFanFixedPercent = clamp_percent(snapshot->activeFanFixedPercent);
        } else {
            g_app.guiFanFixedPercent = clamp_percent(current_displayed_fan_percent());
        }
        ensure_valid_fan_curve_config(&g_app.guiFanCurve);
        if (snapshot->activeFanMode == FAN_MODE_CURVE) {
            copy_fan_curve(&g_app.guiFanCurve, &snapshot->activeFanCurve);
        }
    }
    memset(&g_app.serviceControlState, 0, sizeof(g_app.serviceControlState));
    // The memset deliberately leaves every protocol-v14 readback-valid bit
    // clear.  A snapshot cannot establish them: snapshot->appliedGpuOffsetMHz
    // itself falls back to active desired intent when detection is ambiguous.
    // The authoritative bits arrive with the response's ControlState, which
    // apply_control_state_to_gui() merges in immediately after this.
    g_app.serviceControlState.valid = true;
    g_app.serviceControlState.hasGpuOffset = true;
    g_app.serviceControlState.gpuOffsetMHz = snapshot->appliedGpuOffsetMHz;
    g_app.serviceControlState.gpuOffsetExcludeLowCount =
        (snapshot->appliedGpuOffsetExcludeLowCount > 0 &&
         snapshot->appliedGpuOffsetMHz != 0)
            ? snapshot->appliedGpuOffsetExcludeLowCount : 0;
    g_app.serviceControlState.hasMemOffset = true;
    int snapshotMemOffsetMHz = mem_display_mhz_from_driver_khz(snapshot->memClockOffsetkHz);
    g_app.serviceControlState.memOffsetMHz = snapshotMemOffsetMHz;
    g_app.serviceControlState.hasPowerLimit = true;
    g_app.serviceControlState.powerLimitPct = snapshot->powerLimitPct;
    g_app.serviceControlState.hasFan = true;
    g_app.serviceControlState.fanMode = snapshot->activeFanMode;
    g_app.serviceControlState.fanFixedPercent =
        clamp_percent(snapshot->activeFanFixedPercent);
    g_app.serviceControlState.fanCurrentPercent = current_displayed_fan_percent();
    g_app.serviceControlState.fanCurrentTemperatureC =
        snapshot->gpuTemperatureValid ? snapshot->gpuTemperatureC : 0;
    copy_fan_curve(&g_app.serviceControlState.fanCurve,
        &snapshot->activeFanCurve);
    ensure_valid_fan_curve_config(&g_app.serviceControlState.fanCurve);
    g_app.serviceControlState.hasXbarOffset = snapshot->xbarSupported;
    g_app.serviceControlState.xbarOffsetReadbackValid = snapshot->xbarOffsetReadbackValid;
    g_app.serviceControlState.xbarOffsetKhz = snapshot->xbarOffsetKhz;
    g_app.serviceControlState.hasXbarMsvddOffset = snapshot->xbarSupported;
    g_app.serviceControlState.xbarMsvddOffsetReadbackValid = snapshot->xbarMsvddOffsetReadbackValid;
    g_app.serviceControlState.xbarMsvddOffsetUv = snapshot->xbarMsvddOffsetUv;
    g_app.serviceControlState.hasSysClkOffset = snapshot->sysClkSupported;
    g_app.serviceControlState.sysClkOffsetReadbackValid = snapshot->sysClkOffsetReadbackValid;
    g_app.serviceControlState.sysClkOffsetKhz = snapshot->sysClkOffsetKhz;
    g_app.serviceControlState.hasVideoClkOffset = snapshot->videoClkSupported;
    g_app.serviceControlState.videoClkOffsetReadbackValid = snapshot->videoClkOffsetReadbackValid;
    g_app.serviceControlState.videoClkOffsetKhz = snapshot->videoClkOffsetKhz;
    log_locked_tail_drift_diagnostics();
    g_app.serviceControlStateValid = true;
    LeaveCriticalSection(&g_appLock);
#ifndef GREEN_CURVE_SERVICE_BINARY
    if (selectedGpuChanged)
        gui_mutation_advance_gpu_epoch("service snapshot GPU identity", !fromFullSync);
    { AppliedProfileSyncStampScope verifyDiskStamp(fromFullSync); sync_applied_profile_from_service_metadata(); }
    maintain_configured_gpu_selection_record(fromFullSync);
#endif
}

static void apply_service_desired_to_gui(const DesiredSettings* desired) {
    if (!desired) return;
    if (desired->hasGpuOffset) {
        g_app.appliedGpuOffsetMHz = desired->gpuOffsetMHz;
        g_app.appliedGpuOffsetExcludeLowCount = (desired->gpuOffsetExcludeLowCount > 0 && desired->gpuOffsetMHz != 0) ? desired->gpuOffsetExcludeLowCount : 0;
        if (!gui_state_dirty()) {
            g_app.guiGpuOffsetMHz = desired->gpuOffsetMHz;
            g_app.guiGpuOffsetExcludeLowCount = (desired->gpuOffsetExcludeLowCount > 0 && desired->gpuOffsetMHz != 0) ? desired->gpuOffsetExcludeLowCount : 0;
        }
    }
    if (!gui_state_dirty()) {
        gui_clear_curve_point_origins();
        for (int vi = 0; vi < g_app.numVisible; vi++) {
            int ci = g_app.visibleMap[vi];
            if (ci < 0 || ci >= VF_NUM_POINTS) continue;
            gui_set_curve_point_origin(ci, desired->hasCurvePoint[ci], desired->curvePointFromGpuOffset[ci]);
            if (desired->hasCurvePoint[ci] && g_app.hEditsMhz[vi]) {
                set_edit_value(g_app.hEditsMhz[vi], desired->curvePointMHz[ci]);
            }
        }
        if (desired->hasLock && desired->lockCi >= 0 && desired->lockMHz > 0) {
            g_app.lockedCi = desired->lockCi;
            g_app.lockedFreq = desired->lockMHz;
            g_app.lockMode = desired->lockMode;
            g_app.lockedVi = -1;
            for (int vi = 0; vi < g_app.numVisible; vi++) {
                if (g_app.visibleMap[vi] == desired->lockCi) {
                    g_app.lockedVi = vi;
                    break;
                }
            }
            g_app.appliedLockVi = g_app.lockedVi;
            g_app.appliedLockCi = g_app.lockedCi;
            g_app.appliedLockFreq = g_app.lockedFreq;
            g_app.appliedLockMode = desired->lockMode;
            g_app.guiLockTracksAnchor = desired->lockTracksAnchor;
        } else if (g_app.lockedFreq == 0 && g_app.lockedCi < 0) {
            g_app.lockedVi = -1;
            g_app.lockedCi = -1;
            g_app.lockedFreq = 0;
            g_app.lockMode = LOCK_MODE_NONE;
            g_app.appliedLockVi = -1;
            g_app.appliedLockCi = -1;
            g_app.appliedLockFreq = 0;
            g_app.appliedLockMode = LOCK_MODE_NONE;
            g_app.guiLockTracksAnchor = true;
        }
    }
    if (desired->hasFan) {
        if (!gui_state_dirty()) {
            g_app.guiFanMode = desired->fanMode;
            if (desired->fanMode == FAN_MODE_FIXED) {
                g_app.guiFanFixedPercent = clamp_percent(desired->fanPercent);
            } else {
                g_app.guiFanFixedPercent = clamp_percent(current_displayed_fan_percent());
            }
            copy_fan_curve(&g_app.guiFanCurve, &desired->fanCurve);
            ensure_valid_fan_curve_config(&g_app.guiFanCurve);
        }
    }
    {
        bool updateGui = !gui_state_dirty();
        int adoptedXbarFreqKhz = desired->hasXbarOffsetKhz
            ? desired->xbarOffsetKhz : g_app.xbarFreqOffsetKhz;
        int adoptedXbarMsvddUv = desired->hasXbarMsvddOffsetUv
            ? desired->xbarMsvddOffsetUv : g_app.xbarMsvddOffsetUv;
        if (updateGui) {
            g_app.guiXbarOffsetKhz = adoptedXbarFreqKhz;
            g_app.guiXbarMsvddOffsetUv = adoptedXbarMsvddUv;
        }
        if (g_app.guiDraft.attached && updateGui) {
            char buf[32] = {};
            StringCchPrintfA(buf, 32, "%d", adoptedXbarFreqKhz / 1000);
            StringCchCopyA(g_app.guiDraft.xbarOffsetText, 32, buf);
            StringCchPrintfA(buf, 32, "%d", adoptedXbarMsvddUv / 1000);
            StringCchCopyA(g_app.guiDraft.xbarMsvddOffsetText, 32, buf);
        }
        // SYS clock adopts the same not-dirty rule as XBAR: the editor keeps
        // its pending text when dirty, otherwise tracks applied intent.
        int adoptedSysClkKhz = desired->hasSysClkOffsetKhz
            ? desired->sysClkOffsetKhz : g_app.sysClkFreqOffsetKhz;
        if (updateGui) {
            g_app.guiSysClkOffsetKhz = adoptedSysClkKhz;
        }
        if (g_app.guiDraft.attached && updateGui) {
            char buf[32] = {};
            StringCchPrintfA(buf, 32, "%d", adoptedSysClkKhz / 1000);
            StringCchCopyA(g_app.guiDraft.sysClkOffsetText, 32, buf);
        }
        // VIDEO clock adopts the same not-dirty rule.
        int adoptedVideoClkKhz = desired->hasVideoClkOffsetKhz
            ? desired->videoClkOffsetKhz : g_app.videoClkFreqOffsetKhz;
        if (updateGui) {
            g_app.guiVideoClkOffsetKhz = adoptedVideoClkKhz;
        }
        if (g_app.guiDraft.attached && updateGui) {
            char buf[32] = {};
            StringCchPrintfA(buf, 32, "%d", adoptedVideoClkKhz / 1000);
            StringCchCopyA(g_app.guiDraft.videoClkOffsetText, 32, buf);
        }
    }
    // Adopt the service's active curve intent as the drift-free baseline, regardless
    // of GUI dirty state (this is what the hardware is actually set to, not live
    // readback). Keeps fan-only detection and the editor/graph accurate across
    // reconnects and telemetry-driven refreshes without importing boost drift.
    capture_applied_curve_baseline(desired);
}

static void apply_control_state_to_gui(const ControlState* state) {
    if (!state || !state->valid) return;
    if (!state->hasGpuOffset && !state->hasMemOffset &&
        !state->hasPowerLimit && !state->hasFan) {
        debug_log("apply_control_state_to_gui: ignoring empty service control update\n");
        return;
    }

    ControlState merged = {};
    if (g_app.serviceControlStateValid) merged = g_app.serviceControlState;
    merged.valid = true;
    // Each readback-valid bit travels with the value it describes.  Carrying a
    // stale "true" from the previous merge into a domain this update did not
    // refresh would be the exact failure protocol v14 exists to prevent.
    if (state->hasGpuOffset) {
        merged.hasGpuOffset = true;
        merged.gpuOffsetMHz = state->gpuOffsetMHz;
        merged.gpuOffsetReadbackValid = state->gpuOffsetReadbackValid;
        merged.gpuOffsetExcludeLowCount = (state->gpuOffsetExcludeLowCount > 0 && state->gpuOffsetMHz != 0) ? state->gpuOffsetExcludeLowCount : 0;
    }
    if (state->hasMemOffset) {
        merged.hasMemOffset = true;
        merged.memOffsetMHz = state->memOffsetMHz;
        merged.memOffsetReadbackValid = state->memOffsetReadbackValid;
    }
    if (state->hasPowerLimit) {
        merged.hasPowerLimit = true;
        merged.powerLimitPct = state->powerLimitPct;
        merged.powerLimitReadbackValid = state->powerLimitReadbackValid;
    }
    if (state->hasFan) {
        merged.hasFan = true;
        merged.fanMode = state->fanMode;
        merged.fanFixedPercent = state->fanFixedPercent;
        merged.fanCurrentPercent = state->fanCurrentPercent;
        merged.fanCurrentTemperatureC = state->fanCurrentTemperatureC;
        merged.fanPolicyReadbackValid = state->fanPolicyReadbackValid;
        merged.fanTargetReadbackValid = state->fanTargetReadbackValid;
        copy_fan_curve(&merged.fanCurve, &state->fanCurve);
        ensure_valid_fan_curve_config(&merged.fanCurve);
    }
    if (state->hasXbarOffset) {
        merged.hasXbarOffset = true;
        merged.xbarOffsetKhz = state->xbarOffsetKhz;
        merged.xbarOffsetReadbackValid = state->xbarOffsetReadbackValid;
    }
    if (state->hasXbarMsvddOffset) {
        merged.hasXbarMsvddOffset = true;
        merged.xbarMsvddOffsetUv = state->xbarMsvddOffsetUv;
        merged.xbarMsvddOffsetReadbackValid = state->xbarMsvddOffsetReadbackValid;
    }
    g_app.serviceControlStateValid = true;
    g_app.serviceControlState = merged;
    bool updateGui = !gui_state_dirty();
    if (state->hasGpuOffset) {
        g_app.appliedGpuOffsetMHz = state->gpuOffsetMHz;
        g_app.appliedGpuOffsetExcludeLowCount = (state->gpuOffsetExcludeLowCount > 0 && state->gpuOffsetMHz != 0) ? state->gpuOffsetExcludeLowCount : 0;
        if (updateGui) {
            g_app.guiGpuOffsetMHz = state->gpuOffsetMHz;
            g_app.guiGpuOffsetExcludeLowCount = (state->gpuOffsetExcludeLowCount > 0 && state->gpuOffsetMHz != 0) ? state->gpuOffsetExcludeLowCount : 0;
        }
    }
    if (state->hasMemOffset) {
        g_app.memClockOffsetkHz = mem_driver_khz_from_display_mhz(state->memOffsetMHz);
    }
    if (state->hasPowerLimit) {
        g_app.powerLimitPct = state->powerLimitPct;
    }
    // XBAR and fan are independent control domains.  In particular, a partial
    // ControlState may prove XBAR without carrying fan telemetry, so XBAR
    // adoption must not be nested inside the fan branch.
    if (state->hasXbarOffset) {
        g_app.xbarFreqOffsetKhz = state->xbarOffsetKhz;
        g_app.xbarFreqReadbackValid = state->xbarOffsetReadbackValid;
        if (updateGui) g_app.guiXbarOffsetKhz = state->xbarOffsetKhz;
    }
    if (state->hasXbarMsvddOffset) {
        g_app.xbarMsvddOffsetUv = state->xbarMsvddOffsetUv;
        g_app.xbarMsvddReadbackValid = state->xbarMsvddOffsetReadbackValid;
        if (updateGui) g_app.guiXbarMsvddOffsetUv = state->xbarMsvddOffsetUv;
    }
    if (state->hasFan) {
        g_app.activeFanMode = state->fanMode;
        if (updateGui) {
            g_app.guiFanMode = state->fanMode;
        }
        if (state->fanMode == FAN_MODE_FIXED) {
            g_app.activeFanFixedPercent = clamp_percent(state->fanFixedPercent);
            if (updateGui) g_app.guiFanFixedPercent = g_app.activeFanFixedPercent;
        } else {
            int currentPercent = state->fanCurrentPercent;
            g_app.activeFanFixedPercent = clamp_percent(currentPercent);
            if (updateGui) g_app.guiFanFixedPercent = clamp_percent(currentPercent);
        }
        copy_fan_curve(&g_app.activeFanCurve, &state->fanCurve);
        ensure_valid_fan_curve_config(&g_app.activeFanCurve);
        if (updateGui) {
            copy_fan_curve(&g_app.guiFanCurve, &state->fanCurve);
            ensure_valid_fan_curve_config(&g_app.guiFanCurve);
        }
        // state->fanMode is Green Curve intent, not necessarily the live driver
        // fan policy.  An external fan controller may make NVML
        // report manual while Green Curve intent remains Auto; keep fanIsAuto
        // sourced from live snapshots/telemetry.
        g_app.fanCurveRuntimeActive = state->fanMode == FAN_MODE_CURVE;
        g_app.fanFixedRuntimeActive = state->fanMode == FAN_MODE_FIXED;
    }
}

// What the synchronous path knows about the service state it last read, and
// therefore what any mutation it builds must name.  This is the non-window
// counterpart of GuiServiceModel: every CLI verb, the installer's settings
// restore, and --service-remove's reset stamp their APPLY/RESET from here.
// Empty means "this client has not seen a READY service", which fails the
// mutation closed instead of sending zeroed preconditions the service refuses.
static ServiceClientStateIdentity g_syncClientStateIdentity = {};

// Compatibility projection for synchronous CLI and pre-window startup paths.
// The transport layer returns the complete immutable envelope; this caller-side
// projection adopts its snapshot, intent and controls together, never through
// the former snapshot/active-desired request chain. Runtime window paths use
// GuiServiceModel instead.
static void apply_ready_service_envelope_to_app(
    const ServiceResponse* response) {
    if (!response || response->state.gpuPhase != SERVICE_GPU_PHASE_READY ||
        (response->state.validSections &
            SERVICE_STATE_SECTION_READY_REQUIRED) !=
                SERVICE_STATE_SECTION_READY_REQUIRED) {
        // Nothing was projected, so nothing may be stamped: a mutation built
        // after this must not keep naming the last state that was READY.
        if (service_client_identity_complete(&g_syncClientStateIdentity)) {
            debug_log("sync client state: dropping the stamped identity "
                "instance=%llu generation=%llu (envelope phase=%lu valid=0x%02lX is not usable)\n",
                (unsigned long long)g_syncClientStateIdentity.serviceInstanceId,
                (unsigned long long)g_syncClientStateIdentity.gpuGeneration,
                (unsigned long)(response ? response->state.gpuPhase : 0u),
                (unsigned long)(response ? response->state.validSections : 0u));
        }
        service_client_identity_clear(&g_syncClientStateIdentity);
        return;
    }
    if (service_client_identity_adopt(&g_syncClientStateIdentity,
            &response->state)) {
        debug_log_on_change("sync client state: stamping mutations with "
            "instance=%llu generation=%llu topology=%llu\n",
            (unsigned long long)g_syncClientStateIdentity.serviceInstanceId,
            (unsigned long long)g_syncClientStateIdentity.gpuGeneration,
            (unsigned long long)g_syncClientStateIdentity.topologySignature);
    } else {
        debug_log("sync client state: READY envelope carried no usable identity "
            "(instance=%llu generation=%llu topology=%llu); mutations stay refused\n",
            (unsigned long long)response->state.serviceInstanceId,
            (unsigned long long)response->state.gpuGeneration,
            (unsigned long long)response->state.topologySignature);
    }
    apply_service_snapshot_to_app(&response->snapshot,
        response->state.activeDesiredValid, &response->desired);
    if (response->state.activeDesiredValid)
        apply_service_desired_to_gui(&response->desired);
    else
        applied_clear_curve_point_origins();
    if ((response->state.validSections &
            SERVICE_STATE_SECTION_APPLIED_CONTROLS) != 0)
        apply_control_state_to_gui(&response->controlState);
}

static bool get_effective_control_state(ControlState* stateOut) {
    if (!stateOut) return false;
    memset(stateOut, 0, sizeof(*stateOut));
    if (g_app.usingBackgroundService && g_app.serviceControlStateValid &&
        g_app.serviceControlState.valid) {
        *stateOut = g_app.serviceControlState;
        debug_log_on_change("get_effective_control_state: using cached service state gpu=%d exclude=%d fanMode=%d\n",
            stateOut->gpuOffsetMHz,
            stateOut->gpuOffsetExcludeLowCount,
            stateOut->fanMode);
        return stateOut->valid;
    }
    if (app_is_service_process() && g_serviceControlStateValid &&
        g_serviceControlState.valid) {
        *stateOut = g_serviceControlState;
        debug_log("get_effective_control_state: using service-local state gpu=%d exclude=%d fanMode=%d\n",
            stateOut->gpuOffsetMHz,
            stateOut->gpuOffsetExcludeLowCount,
            stateOut->fanMode);
        return stateOut->valid;
    }
    populate_control_state(stateOut);
    debug_log("get_effective_control_state: using local state gpu=%d exclude=%d fanMode=%d\n",
        stateOut->gpuOffsetMHz,
        stateOut->gpuOffsetExcludeLowCount,
        stateOut->fanMode);
    return stateOut->valid;
}
