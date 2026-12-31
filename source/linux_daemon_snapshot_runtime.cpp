// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Included daemon shard: atomic Linux snapshot/control publication,
// selected-GPU generation tracking, and mutation precondition validation.

#include "linux_daemon_live_sensors.h"

// Centralized daemon-level refresh: any loss of write identity, session UUID
// expiry, or loss/change of the selected GPU's physical UUID advances
// gpuGeneration so no previously reviewed request carries across a changed or
// unverified handle.
static LinuxBackendRefreshResult daemon_refresh_gpu(LinuxGpuController& ctl) {
    const bool wasResolved = ctl.gpu.writeIdentityResolved;
    const bool expired = linux_controller_sync_identity_generation(ctl);
    const LinuxGpuUuid* prePtr = linux_backend_selected_uuid(&ctl.gpu);
    const LinuxGpuUuid preUuid = prePtr ? *prePtr : LinuxGpuUuid{};
    const GpuAdapterInfo preGpu = ctl.gpu.selectedGpu;
    const LinuxBackendRefreshResult result = linux_backend_refresh(&ctl.gpu);
    const bool backendChanged = linux_controller_sync_identity_generation(ctl);
    const LinuxGpuUuid* postUuid = linux_backend_selected_uuid(&ctl.gpu);
    const bool uuidLostOrChanged = linux_gpu_uuid_valid(&preUuid) &&
        (!postUuid || !linux_gpu_uuid_valid(postUuid) || strcmp(preUuid.text, postUuid->text) != 0);
    const bool gpuChanged = preGpu.valid && ctl.gpu.selectedGpu.valid &&
        !linux_gpu_identity_matches(&preGpu, &ctl.gpu.selectedGpu);
    if (!expired && !backendChanged &&
        ((wasResolved && !ctl.gpu.writeIdentityResolved) || uuidLostOrChanged || gpuChanged)) {
        ++ctl.gpuGeneration;
        dlog("daemon state: refresh invalidated selected GPU identity; generation=%llu\n",
             (unsigned long long)ctl.gpuGeneration);
    }
    if (ctl.hasActiveDesired && !ctl.stateUncertain &&
        daemon_desired_takes_manual_fan(&ctl.activeDesired) &&
        !daemon_active_intent_on_served(ctl))
        wake_fan_runtime(ctl);
    return result;
}

// Explicit interactive Refresh retries incomplete adapter inventory reads
// (e.g. a sibling's one-shot UUID failure during earlier same-PCI recovery)
// under g_lock using the same identity/generation invalidation checks.
static bool daemon_refresh_incomplete_inventory(LinuxGpuController& ctl) {
    if (!ctl.gpuReady) return false;
    const bool wasResolved = ctl.gpu.writeIdentityResolved;
    const bool expired = linux_controller_sync_identity_generation(ctl);
    if (!linux_backend_inventory_incomplete(&ctl.gpu)) return false;
    const LinuxGpuUuid* prePtr = linux_backend_selected_uuid(&ctl.gpu);
    const LinuxGpuUuid preUuid = prePtr ? *prePtr : LinuxGpuUuid{};
    const GpuAdapterInfo preGpu = ctl.gpu.selectedGpu;
    char err[256] = {};
    const bool ok = linux_backend_refresh_inventory(&ctl.gpu, err, sizeof(err));
    const bool backendChanged = linux_controller_sync_identity_generation(ctl);
    const LinuxGpuUuid* postUuid = linux_backend_selected_uuid(&ctl.gpu);
    const bool uuidLostOrChanged = linux_gpu_uuid_valid(&preUuid) &&
        (!postUuid || !linux_gpu_uuid_valid(postUuid) || strcmp(preUuid.text, postUuid->text) != 0);
    const bool gpuChanged = preGpu.valid && ctl.gpu.selectedGpu.valid &&
        !linux_gpu_identity_matches(&preGpu, &ctl.gpu.selectedGpu);
    if (!expired && !backendChanged &&
        ((wasResolved && !ctl.gpu.writeIdentityResolved) || uuidLostOrChanged || gpuChanged)) {
        ++ctl.gpuGeneration;
        dlog("daemon state: inventory refresh invalidated selected GPU identity; generation=%llu\n",
             (unsigned long long)ctl.gpuGeneration);
    }
    dlog("daemon state: explicit inventory refresh ok=%d resolved=%d stale=%d adapters=%u/%u%s%s\n",
         ok ? 1 : 0, ctl.gpu.writeIdentityResolved ? 1 : 0,
         ctl.gpu.recoveryInventoryStale ? 1 : 0,
         ctl.gpu.adapterCount, ctl.gpu.adapterReportedCount,
         (!ok && err[0]) ? " detail=" : "", (!ok && err[0]) ? err : "");
    if (ctl.hasActiveDesired && !ctl.stateUncertain &&
        daemon_desired_takes_manual_fan(&ctl.activeDesired) &&
        !daemon_active_intent_on_served(ctl))
        wake_fan_runtime(ctl);
    return ok;
}

// Reconcile any backend-internal identity loss (e.g. inside Apply/Reset/rollback
// preflight or early error returns) into ctl.gpuGeneration before the reply exits.
static void daemon_sync_request_identity(LinuxGpuController& ctl, gc_u64 reqGen,
                                         bool reqResolved, const LinuxGpuUuid* reqUuid) {
    const bool synced = linux_controller_sync_identity_generation(ctl);
    const LinuxGpuUuid* postUuid = linux_backend_selected_uuid(&ctl.gpu);
    const bool lostOrChanged = reqUuid && linux_gpu_uuid_valid(reqUuid) &&
        (!postUuid || !linux_gpu_uuid_valid(postUuid) || strcmp(reqUuid->text, postUuid->text) != 0);
    if (!synced && ctl.gpuGeneration == reqGen &&
        ((reqResolved && !ctl.gpu.writeIdentityResolved) || lostOrChanged)) {
        ++ctl.gpuGeneration;
        dlog("daemon state: request lost or changed selected GPU identity; generation=%llu\n",
             (unsigned long long)ctl.gpuGeneration);
    }
}

static void populate_snapshot(LinuxGpuController& ctl, ServiceSnapshot* s, ControlState* control) {
    linux_controller_expire_session_uuids(ctl);
    memset(s, 0, sizeof(*s));
    if (control) memset(control, 0, sizeof(*control));
    s->adapterCount = ctl.gpu.adapterCount;
    s->selectedAdapterIndex = ctl.gpu.selectedAdapterIndex;
    s->selectedAdapterOrdinalFallback = ctl.gpu.adapterCount == 1 &&
                                        !linux_gpu_bdf_valid(&ctl.gpu.selectedGpu);
    for (unsigned int i = 0; i < ctl.gpu.adapterCount && i < MAX_GPU_ADAPTERS; ++i)
        s->adapters[i] = ctl.gpu.adapters[i];
    // The guard is the authority here, not ctl.stateUncertain.  Deriving this
    // field from the uncertain flag alone published LOCKOUT_NONE for the whole
    // crash-loop arm -- three refused start-time replays latch the guard
    // without ever reaching a hardware write, so the daemon reported a healthy
    // GPU while having permanently stopped restoring settings at boot, with the
    // debug log as the only evidence.  Windows has always fed the same field
    // from its real lockout state (service_auto_restore_is_locked_out).
    s->autoRestoreLockoutReason = linux_auto_restore_published_lockout_reason(
        &ctl.autoRestoreGuard, ctl.stateUncertain);
    // Published only with the lockout it explains (protocol v29).
    if (s->autoRestoreLockoutReason ==
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED)
        s->autoApplyFailure = ctl.autoApplyFailure;
    s->fanFault = ctl.fanFault;  // v39
    s->health = ctl.gpu.health;
    if (ctl.stateUncertain) {
        s->health.reason = SERVICE_GPU_HEALTH_STATE_UNCERTAIN;
        s->health.driverStatus = 0;
        daemon_describe_unverified(ctl, s->health.detail, sizeof(s->health.detail));
    }
    if (!ctl.gpuReady) return;
    s->initialized = true;
    s->loaded = ctl.gpu.vfSnapshotFresh && ctl.gpu.numPopulated > 0;
    s->gpuFamily = ctl.gpu.family;
    s->numPopulated = s->loaded ? ctl.gpu.numPopulated : 0;
    s->vfReadSupported = s->loaded && ctl.gpu.gpuHandle && ctl.gpu.backend &&
        ctl.gpu.backend->readSupported;
    s->vfWriteSupported = s->loaded && ctl.gpu.gpuHandle && ctl.gpu.backend &&
        ctl.gpu.backend->writeSupported;
    s->vfBestGuess = s->loaded && ctl.gpu.backend &&
        ctl.gpu.backend->bestGuessOnly;
    s->gpuClockOffsetMinMHz = ctl.gpu.gpuOffsetMinMHz;
    s->gpuClockOffsetMaxMHz = ctl.gpu.gpuOffsetMaxMHz;
    s->memOffsetMinMHz = ctl.gpu.memOffsetMinMHz;
    s->memOffsetMaxMHz = ctl.gpu.memOffsetMaxMHz;
    s->curveOffsetMinkHz = ctl.gpu.curveOffsetMinKHz;
    s->curveOffsetMaxkHz = ctl.gpu.curveOffsetMaxKHz;
    s->curveOffsetRangeKnown = ctl.gpu.curveOffsetRangeKnown;
    s->powerLimitMinmW = ctl.gpu.powerLimitMinmW;
    s->powerLimitMaxmW = ctl.gpu.powerLimitMaxmW;
    s->powerLimitDefaultmW = ctl.gpu.powerLimitDefaultmW;
    if (s->loaded) {
        for (int i = 0; i < VF_NUM_POINTS; i++) {
            s->curve[i] = ctl.gpu.curve[i];
            s->freqOffsets[i] = ctl.gpu.freqOffsets[i];
        }
    }
    gc_strlcpy(s->gpuName, sizeof(s->gpuName), ctl.gpu.gpuName[0] ? ctl.gpu.gpuName : "NVIDIA GPU");

    // Preserve the backend's complete adapter list and exact selected index.
    // The old Linux snapshot replaced it with one fabricated name-only entry,
    // which made multi-GPU selection and reconnect-safe identity checks
    // impossible even though enumeration had succeeded.
    if (s->selectedAdapterIndex < s->adapterCount) {
        s->adapters[s->selectedAdapterIndex] = ctl.gpu.selectedGpu;
        if (!s->adapters[s->selectedAdapterIndex].name[0])
            gc_strlcpy(s->adapters[s->selectedAdapterIndex].name,
                       sizeof(s->adapters[s->selectedAdapterIndex].name),
                       s->gpuName);
    }

    LinuxHardwareSnapshot hardware = {};
    char hardwareErr[160] = {};
    bool hardwareAvailable = linux_backend_capture_snapshot(
        &ctl.gpu, &hardware, hardwareErr, sizeof(hardwareErr));
    // capture_snapshot performs the fresh shared ClkDomains read; publish only
    // after it so this envelope never lags its own availability proof.
    s->xbarSupported = ctl.gpu.xbarProbeValid;
    s->xbarOffsetReadbackValid = ctl.gpu.xbarFreqReadbackValid;
    s->xbarOffsetKhz = ctl.gpu.xbarFreqOffsetKhz;
    s->xbarMsvddOffsetReadbackValid = ctl.gpu.xbarMsvddReadbackValid;
    s->xbarMsvddOffsetUv = ctl.gpu.xbarMsvddOffsetUv;
    s->xbarMeasuredClockKhz = ctl.gpu.xbarMeasuredClockKhz;
    s->xbarMeasuredVoltageUv = ctl.gpu.xbarMeasuredVoltageUv;
    s->sysClkSupported = ctl.gpu.sysClkProbeValid;
    s->sysClkOffsetReadbackValid = ctl.gpu.sysClkFreqReadbackValid;
    s->sysClkOffsetKhz = ctl.gpu.sysClkFreqOffsetKhz;
    s->sysClkMeasuredClockKhz = ctl.gpu.sysClkMeasuredClockKhz;
    s->videoClkSupported = ctl.gpu.videoClkProbeValid;
    s->videoClkOffsetReadbackValid = ctl.gpu.videoClkFreqReadbackValid;
    s->videoClkOffsetKhz = ctl.gpu.videoClkFreqOffsetKhz;
    s->videoClkMeasuredClockKhz = ctl.gpu.videoClkMeasuredClockKhz;
    s->health = ctl.gpu.health;
    if (ctl.stateUncertain) {
        s->health.reason = SERVICE_GPU_HEALTH_STATE_UNCERTAIN;
        s->health.driverStatus = 0;
        daemon_describe_unverified(ctl, s->health.detail, sizeof(s->health.detail));
    }
    // Backend health transition logging already records the first loss/recovery
    // of control domains. Do not repeat the same failure on every telemetry read.
    if (hardware.gpuOffsetValid) {
        s->gpuClockOffsetkHz = hardware.gpuOffsetMHz * 1000;
        s->gpuOffsetRangeKnown = true;
    }
    if (hardware.memOffsetValid) {
        // Hardware snapshot is display MHz, so this is display kHz, matching
        // Windows (main_state_sync.cpp: memClockOffsetkHz from halved NVML).
        s->memClockOffsetkHz = hardware.memOffsetMHz * 1000;
        s->memOffsetRangeKnown = true;
    }
    if (hardware.powerValid) {
        s->powerLimitCurrentmW = (int)hardware.powerLimitmW;
        if (s->powerLimitDefaultmW > 0) {
            s->powerLimitPct = (int)(((long long)hardware.powerLimitmW * 100LL +
                                      s->powerLimitDefaultmW / 2) /
                                     s->powerLimitDefaultmW);
        }
    }
    if (ctl.gpu.nvml.getTemperature) {
        unsigned int t = 0;
        if (ctl.gpu.nvml.getTemperature(ctl.gpu.nvmlDevice, NVML_TEMPERATURE_GPU, &t) == NVML_SUCCESS) {
            s->gpuTemperatureC = (int)t;
            s->gpuTemperatureValid = true;
        }
    }
    linux_daemon_read_live_sensors(ctl, s);  // v40
    if (ctl.gpu.nvml.getPowerLimit) {
        unsigned int p = 0;
        if (ctl.gpu.nvml.getPowerLimit(ctl.gpu.nvmlDevice, &p) == NVML_SUCCESS) s->powerLimitCurrentmW = (int)p;
    }
    if (ctl.gpu.nvml.getNumFans) {
        unsigned int fans = 0;
        if (ctl.gpu.nvml.getNumFans(ctl.gpu.nvmlDevice, &fans) == NVML_SUCCESS) {
            s->fanCount = fans;
            s->fanSupported = (fans > 0);
            // Publish the range the driver actually honors.  This used to be
            // hardcoded 0..100, which let the UI offer duties the driver
            // silently clamped (an RTX 5070 floors manual control at 30%).
            // Still gate only on fan presence: fanRangeKnown enables the fan
            // controls, and a driver without the range getter can still be
            // driven manually over the full 0..100 span.
            s->fanRangeKnown = (fans > 0);
            s->fanMinPct = ctl.gpu.fanRangeKnown ? (unsigned int)ctl.gpu.fanMinPct : 0u;
            s->fanMaxPct = ctl.gpu.fanRangeKnown ? (unsigned int)ctl.gpu.fanMaxPct : 100u;
            for (unsigned int f = 0; f < fans && f < MAX_GPU_FANS; f++) {
                // fanPercent is measured telemetry; fanTargetPercent is intent.
                unsigned int pct = 0;
                if (ctl.gpu.nvml.getFanSpeed && ctl.gpu.nvml.getFanSpeed(ctl.gpu.nvmlDevice, f, &pct) == NVML_SUCCESS) {
                    s->fanPercent[f] = pct;
                    s->liveSensors.fanPercentValidMask |= 1u << f;
                }
                linux_daemon_read_fan_rpm(ctl, s, f);
                if (f < hardware.fanCount) {
                    s->fanPolicy[f] = hardware.fanPolicy[f];
                    s->fanTargetPercent[f] = hardware.fanTargetPercent[f];
                }
            }
        }
    }

    const bool intentMatchesSelected = daemon_active_intent_on_served(ctl);
    const bool fanHold = linux_daemon_fan_in_emergency_hold(ctl);
    const bool fanRuntimeActive = linux_daemon_fan_runtime_active(ctl.gpuReady,
        ctl.hasActiveDesired, ctl.stateUncertain || fanHold, intentMatchesSelected,
        ctl.activeDesired.hasFan != 0, ctl.activeDesired.fanMode,
        ctl.activeDesired.fanAuto != 0);
    const bool intentOwnsSelectedFan = intentMatchesSelected &&
        !ctl.stateUncertain && !fanHold && ctl.activeDesired.hasFan != 0;
    const bool markerMatchesSelected = ctl.fanOwnershipMarkerCommitted &&
        (!ctl.fanOwnershipRecord.targetGpu.valid ||
         daemon_fan_marker_owner(ctl, ctl.fanOwnershipRecord) == LINUX_JOURNAL_OWNER_SERVED);
    const bool emergencyMarkerActive = markerMatchesSelected &&
        !intentOwnsSelectedFan && fanHold;
    if (intentMatchesSelected) {
        s->hasLock = ctl.activeDesired.hasLock;
        s->lockCi = ctl.activeDesired.lockCi;
        s->lockMHz = ctl.activeDesired.lockMHz;
        s->lockMode = ctl.activeDesired.lockMode;
        s->lockTracksAnchor = ctl.activeDesired.lockTracksAnchor;
        s->appliedGpuOffsetMHz = ctl.activeDesired.gpuOffsetMHz;
        s->appliedGpuOffsetExcludeLowCount =
            ctl.activeDesired.gpuOffsetExcludeLowCount;
        s->lastApplyUsedGpuOffset = ctl.activeDesired.hasGpuOffset;
        // An unclaimed, uncertain, or other-GPU fan is not driven by the
        // worker (fan_intent_policy.h); when emergency/unresolved manual
        // ownership holds the fan, never report unqualified AUTO.
        s->activeFanMode = fan_owned_intent_mode(intentOwnsSelectedFan,
            ctl.activeDesired.fanMode, ctl.activeDesired.fanAuto != 0);
        if (emergencyMarkerActive) s->activeFanMode = FAN_MODE_FIXED;
        s->activeFanFixedPercent = intentOwnsSelectedFan
            ? ctl.activeDesired.fanPercent
            : ((emergencyMarkerActive &&
                ctl.fanFault.handback == SERVICE_FAN_HANDBACK_EMERGENCY_MAX)
                ? (ctl.gpu.fanRangeKnown ? (int)ctl.gpu.fanMaxPct : FAN_RUNTIME_EMERGENCY_PERCENT)
                : 0);
        s->activeFanCurve = ctl.activeDesired.fanCurve;
        s->fanCurveRuntimeActive = fanRuntimeActive && !emergencyMarkerActive &&
                                   s->activeFanMode == FAN_MODE_CURVE;
        s->fanFixedRuntimeActive = fanRuntimeActive && !emergencyMarkerActive &&
                                   s->activeFanMode == FAN_MODE_FIXED;
    } else if (emergencyMarkerActive) {
        s->activeFanMode = FAN_MODE_FIXED;
        s->activeFanFixedPercent =
            ctl.fanFault.handback == SERVICE_FAN_HANDBACK_EMERGENCY_MAX
                ? (ctl.gpu.fanRangeKnown ? (int)ctl.gpu.fanMaxPct : FAN_RUNTIME_EMERGENCY_PERCENT)
                : 0;
        s->fanCurveRuntimeActive = false;
        s->fanFixedRuntimeActive = false;
    }

    if (!control) return;
    control->valid = hardwareAvailable || intentMatchesSelected;
    control->hasGpuOffset = hardware.gpuOffsetValid ||
                            (intentMatchesSelected && ctl.activeDesired.hasGpuOffset);
    control->gpuOffsetReadbackValid = hardware.gpuOffsetValid;
    control->gpuOffsetMHz = hardware.gpuOffsetValid
        ? hardware.gpuOffsetMHz
        : (intentMatchesSelected ? ctl.activeDesired.gpuOffsetMHz : 0);
    control->gpuOffsetExcludeLowCount = intentMatchesSelected
        ? ctl.activeDesired.gpuOffsetExcludeLowCount : 0;
    control->hasMemOffset = hardware.memOffsetValid ||
                            (intentMatchesSelected && ctl.activeDesired.hasMemOffset);
    control->memOffsetReadbackValid = hardware.memOffsetValid;
    control->memOffsetMHz = hardware.memOffsetValid
        ? hardware.memOffsetMHz
        : (intentMatchesSelected ? ctl.activeDesired.memOffsetMHz : 0);
    control->hasPowerLimit = hardware.powerValid ||
                             (intentMatchesSelected && ctl.activeDesired.hasPowerLimit);
    control->powerLimitReadbackValid = hardware.powerValid;
    control->powerLimitPct = s->powerLimitPct > 0
        ? s->powerLimitPct
        : (intentMatchesSelected ? ctl.activeDesired.powerLimitPct : 100);
    control->hasFan = s->fanSupported ||
                      (intentMatchesSelected && ctl.activeDesired.hasFan);
    control->fanPolicyReadbackValid = hardware.fanValid &&
        hardware.fanCount > 0;
    bool allFanTargetsKnown = hardware.fanValid && hardware.fanCount > 0;
    for (unsigned int i = 0; i < hardware.fanCount; ++i)
        if (!hardware.fanTargetKnown[i]) allFanTargetsKnown = false;
    control->fanTargetReadbackValid = allFanTargetsKnown;
    control->fanCurrentPercent = s->fanCount > 0 ? (int)s->fanPercent[0] : 0;
    control->fanCurrentTemperatureC = s->gpuTemperatureValid
        ? s->gpuTemperatureC : 0;
    if (intentOwnsSelectedFan) {
        control->fanMode = s->activeFanMode;
        control->fanFixedPercent = ctl.activeDesired.fanPercent;
        control->fanCurve = ctl.activeDesired.fanCurve;
    } else {
        bool automatic = hardware.fanValid && hardware.fanCount > 0;
        for (unsigned int i = 0; i < hardware.fanCount; ++i) {
            if (hardware.fanPolicy[i] !=
                NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) automatic = false;
        }
        control->fanMode = automatic ? FAN_MODE_AUTO : FAN_MODE_FIXED;
        control->fanFixedPercent = control->fanCurrentPercent;
        fan_curve_set_default(&control->fanCurve);
    }
    control->hasXbarOffset = hardware.xbarValid ||
        (intentMatchesSelected && ctl.activeDesired.hasXbarOffsetKhz);
    control->xbarOffsetReadbackValid = hardware.xbarValid;
    control->xbarOffsetKhz = hardware.xbarValid
        ? hardware.xbarOffsetKhz : (intentMatchesSelected ? ctl.activeDesired.xbarOffsetKhz : 0);
    control->hasXbarMsvddOffset = hardware.xbarValid ||
        (intentMatchesSelected && ctl.activeDesired.hasXbarMsvddOffsetUv);
    control->xbarMsvddOffsetReadbackValid = hardware.xbarValid;
    control->xbarMsvddOffsetUv = hardware.xbarValid
        ? hardware.xbarMsvddOffsetUv : (intentMatchesSelected ? ctl.activeDesired.xbarMsvddOffsetUv : 0);
    control->hasSysClkOffset = hardware.sysClkValid ||
        (intentMatchesSelected && ctl.activeDesired.hasSysClkOffsetKhz);
    control->sysClkOffsetReadbackValid = hardware.sysClkValid;
    control->sysClkOffsetKhz = hardware.sysClkValid
        ? hardware.sysClkOffsetKhz : (intentMatchesSelected ? ctl.activeDesired.sysClkOffsetKhz : 0);
    control->hasVideoClkOffset = hardware.videoClkValid ||
        (intentMatchesSelected && ctl.activeDesired.hasVideoClkOffsetKhz);
    control->videoClkOffsetReadbackValid = hardware.videoClkValid;
    control->videoClkOffsetKhz = hardware.videoClkValid
        ? hardware.videoClkOffsetKhz : (intentMatchesSelected ? ctl.activeDesired.videoClkOffsetKhz : 0);
}

#include "linux_daemon_identity.cpp"

static bool daemon_fan_maintenance_authority_ok(LinuxGpuController& ctl,
                                                bool* liveUuidUnreadable) {
    char err[192] = {};
    return daemon_fan_confirm_live_identity(ctl, liveUuidUnreadable) &&
        daemon_active_intent_on_served(ctl) &&
        daemon_fan_ownership_allows_selected_write(ctl, err, sizeof(err));
}

#include "linux_fan_runtime.h"


// A one-shot read may safely retry backend discovery without selecting write
// authority. An automatic tick gets one attempt; an explicit user refresh asks
// for another through the existing interactive request flag.
static bool daemon_retry_backend_for_read(LinuxGpuController& ctl, bool explicitRefresh) {
    if (ctl.gpuReady) return true;
    if (!linux_backend_read_init_needed(
            ctl.gpuReady, ctl.backendReadInitAttempted, explicitRefresh))
        return false;
    ctl.backendReadInitAttempted = true;
    LinuxGpuState replacement = {};
    char err[256] = {};
    // Discovery runs inside this read's deadline, like a targeted GPU switch.
    // The timing makes a slow driver start visible against that budget.
    const unsigned long long initStartMs = monotonic_ms();
    const bool initOk = linux_backend_init(&replacement, &g_driver, nullptr, err, sizeof(err));
    const unsigned long long initMs = monotonic_ms() - initStartMs;
    if (initMs > GC_DAEMON_STATE_REFRESH_BUDGET_MS)
        dlog("daemon backend retry: discovery took %llu ms, over the %u ms state"
             " refresh budget; the client may time out this read\n",
             initMs, (unsigned int)GC_DAEMON_STATE_REFRESH_BUDGET_MS);
    if (!initOk) {
        linux_backend_shutdown(&replacement);
        dlog("daemon backend retry: untargeted discovery failed after %llu ms: %s\n",
             initMs, err[0] ? err : "unknown error");
        return false;
    }
    const GpuAdapterInfo previous = ctl.gpu.selectedGpu;
    linux_backend_preserve_same_gpu_log_state(&ctl.gpu, &replacement);
    linux_backend_shutdown(&ctl.gpu);
    ctl.gpu = replacement;
    ctl.gpuReady = true;
    if (previous.valid &&
        !linux_gpu_identity_matches(&previous, &ctl.gpu.selectedGpu))
        ++ctl.gpuGeneration;
    dlog("daemon backend retry: untargeted discovery online adapters=%u"
         " writeIdentityResolved=%d explicit=%d initMs=%llu\n",
         ctl.gpu.adapterCount, ctl.gpu.writeIdentityResolved ? 1 : 0,
         explicitRefresh ? 1 : 0, initMs);
    // The worker performs any deferred fan handback outside this read request.
    wake_fan_runtime(ctl);
    return true;
}

static bool select_request_gpu(LinuxGpuController& ctl, const ServiceRequest* req, char* err, size_t errSize) {
    if (req && req->expectedControlFingerprint) {
        const bool wasResolved = ctl.gpu.writeIdentityResolved;
        if (ctl.gpuReady && req->targetGpu.valid &&
            req->targetGpu.nvapiIndex == ctl.gpu.selectedGpu.nvapiIndex &&
            req->targetGpu.nvmlIndex == ctl.gpu.selectedGpu.nvmlIndex &&
            linux_gpu_identity_matches(&req->targetGpu, &ctl.gpu.selectedGpu) &&
            linux_backend_confirm_write_identity(&ctl.gpu, err, errSize)) return true;
        if (!linux_controller_sync_identity_generation(ctl) && wasResolved && !ctl.gpu.writeIdentityResolved)
            ++ctl.gpuGeneration;
        if (!err[0]) gc_strlcpy(err, errSize, "Reviewed GPU session changed; capture and review again before Apply");
        return false;
    }
    if (ctl.gpu.adapterCount == 1 && (!req || !req->targetGpu.valid)) {
        const bool wasResolved = ctl.gpu.writeIdentityResolved;
        if (!linux_backend_confirm_write_identity(&ctl.gpu, err, errSize)) {
            if (!linux_controller_sync_identity_generation(ctl) && wasResolved && !ctl.gpu.writeIdentityResolved)
                ++ctl.gpuGeneration;
            if (!err[0]) gc_strlcpy(err, errSize, "single GPU identity is not safe for writes");
            return false;
        }
        return true;
    }
    if (!req || !req->targetGpu.valid) {
        gc_strlcpy(err, errSize, "multiple GPUs detected; select an exact PCI BDF with --gpu");
        return false;
    }
    // A request built from a config.ini written before a PCI bus renumbering
    // names the right GPU at its old location. Compare live adapters, not the
    // stale location, or the active GPU looks like "another GPU" and the
    // request is refused with advice to reset it.
    GpuAdapterInfo requested = req->targetGpu;
    bool moved = false;
    int live = linux_resolve_stored_gpu_target(&req->targetGpu,
        GPU_LOCATION_ROLE_UNRECORDED, ctl.gpu.adapters, ctl.gpu.adapterCount,
        &moved);
    if (live >= 0) {
        requested = ctl.gpu.adapters[live];
        if (moved) {
            static unsigned long long movedRequests = 0;
            ++movedRequests;
            if (movedRequests == 1 || movedRequests % 100 == 0)
                dlog("daemon state: request target moved to %04x:%02x:%02x.%u "
                     "(count=%llu); the client's config names an old location\n",
                     requested.pciDomain, requested.pciBus,
                     requested.pciDevice, requested.pciFunction,
                     movedRequests);
        }
    }
    // The card reading the intent's UUID (after a renumbering) may be selected
    // to Reset it; any other card stays refused, and so does a model match.
    const bool keepsIntent = linux_gpu_switch_preserves_active_intent(
        ctl.hasActiveDesired, &ctl.activeTarget, &requested);
    const bool provenOwner = !keepsIntent && live >= 0 && ctl.hasActiveDesired &&
        daemon_intent_uuid_read_on(ctl, (unsigned int)live);
    if (!keepsIntent && !provenOwner) {
        char activeBdf[32] = {}, requestedBdf[32] = {};
        gc_snprintf(activeBdf, sizeof(activeBdf), "%04x:%02x:%02x.%u",
            ctl.activeTarget.pciDomain, ctl.activeTarget.pciBus,
            ctl.activeTarget.pciDevice, ctl.activeTarget.pciFunction);
        gc_snprintf(requestedBdf, sizeof(requestedBdf), "%04x:%02x:%02x.%u",
            req->targetGpu.pciDomain, req->targetGpu.pciBus,
            req->targetGpu.pciDevice, req->targetGpu.pciFunction);
        gc_snprintf(err, errSize,
            "GPU %s has active Green Curve settings; Reset it before selecting %s",
            activeBdf, requestedBdf);
        dlog("daemon state: rejected GPU switch active=%s requested=%s; "
             "single active-intent ownership preserved\n",
             activeBdf, requestedBdf);
        return false;
    }
    GpuAdapterInfo previous = ctl.gpu.selectedGpu;
    const LinuxGpuUuid previousUuid = ctl.gpu.selectedAdapterIndex < ctl.gpu.adapterCount &&
        ctl.gpu.selectedAdapterIndex < MAX_GPU_ADAPTERS
        ? ctl.gpu.adapterUuids[ctl.gpu.selectedAdapterIndex] : LinuxGpuUuid{};
    const bool previousResolved = ctl.gpu.writeIdentityResolved;
    if (!linux_backend_select_target(&ctl.gpu, &requested, err, errSize)) {
        const bool synced = linux_controller_sync_identity_generation(ctl);
        if (!synced && previousResolved && !ctl.gpu.writeIdentityResolved) {
            ++ctl.gpuGeneration;
            dlog("daemon state: selected GPU identity lost; generation=%llu\n",
                 (unsigned long long)ctl.gpuGeneration);
        }
        return false;
    }
    // The intent follows its card to its new location while the new binding
    // still reads its UUID, so every check by PCI identity -- the fan worker,
    // Reset's previous intent, the snapshot -- agrees with the proof; if it
    // does not, an owned manual fan is reported, never silently left.
    if (provenOwner) {
        // Never weaken an established PCI identity (e.g. adopting an adapter
        // whose PCI device ID was lost during recovery); doing so would let a
        // later fan poll bypass missing-metadata detection.
        const bool preservesPciMetadata = !ctl.activeTarget.pciInfoValid ||
            (ctl.gpu.selectedGpu.pciInfoValid &&
             linux_gpu_model_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu));
        if (ctl.gpu.writeIdentityResolved && preservesPciMetadata &&
            daemon_intent_uuid_read_on(ctl, ctl.gpu.selectedAdapterIndex))
            ctl.activeTarget = ctl.gpu.selectedGpu;
        else
            daemon_fan_report_unproven(ctl);
        wake_fan_runtime(ctl);
    }
    if (!ctl.gpuReady) {
        // This read-only request brought the backend up. Deferred fan recovery
        // runs in the fan worker, outside the state-read deadline.
        ctl.gpuReady = true;
        wake_fan_runtime(ctl);
    }
    const bool synced = linux_controller_sync_identity_generation(ctl);
    const LinuxGpuUuid* currentUuid = linux_backend_selected_uuid(&ctl.gpu);
    const bool uuidChanged = linux_gpu_uuid_valid(&previousUuid) &&
        (!currentUuid || !linux_gpu_uuid_valid(currentUuid) || strcmp(previousUuid.text, currentUuid->text) != 0);
    if (!synced && (!linux_gpu_identity_matches(&previous, &ctl.gpu.selectedGpu) || uuidChanged ||
        !previousResolved)) {
        ++ctl.gpuGeneration;
        dlog("daemon state: selected GPU changed; generation=%llu\n",
             (unsigned long long)ctl.gpuGeneration);
    }
    ctl.gpuReady = true;
    return true;
}

// The adapter a request route must address: the published selected adapter.
// The read-only telemetry fallback of a multi-GPU host is not served.
static int daemon_served_adapter_index(const LinuxGpuController& ctl) {
    return ctl.gpu.writeIdentityResolved &&
        ctl.gpu.selectedAdapterIndex < ctl.gpu.adapterCount
        ? (int)ctl.gpu.selectedAdapterIndex : -1;
}

// One route rule for every command (service_gpu_route.h): a routed command
// answers for the served GPU, a state read may move the daemon (guarded by
// select_request_gpu), and Apply/Reset bind their target through their
// preconditions. Anything else naming another GPU is refused, never answered
// for the wrong card.
static bool daemon_route_admits(LinuxGpuController& ctl, const ServiceRequest* req,
                                ServiceResponse* resp) {
    const int served = daemon_served_adapter_index(ctl);
    const ServiceGpuRouteDisposition disposition = service_gpu_route_disposition(
        req->command, req->targetGpu.valid != 0,
        service_gpu_route_addresses(req->targetGpu, ctl.gpu.adapters,
                                    ctl.gpu.adapterCount, served));
    if (disposition != SERVICE_GPU_ROUTE_NOT_SERVED) return true;
    resp->status = SERVICE_STATUS_STALE_STATE;
    gc_strlcpy(resp->message, sizeof(resp->message), SERVICE_GPU_ROUTE_NOT_SERVED_MESSAGE);
    dlog("daemon route: refused command=%u route=%s target=%04x:%02x:%02x.%u "
         "resolved=%d served=%d adapters=%u\n", (unsigned int)req->command,
         service_gpu_route_name(service_command_gpu_route(req->command)),
         req->targetGpu.pciDomain, req->targetGpu.pciBus, req->targetGpu.pciDevice,
         req->targetGpu.pciFunction,
         gpu_adapter_route_index(&req->targetGpu, ctl.gpu.adapters, ctl.gpu.adapterCount),
         served, ctl.gpu.adapterCount);
    return false;
}

static bool mutation_preconditions_match(LinuxGpuController& ctl, const ServiceRequest* req,
                                         ServiceResponse* resp, bool refresh = true) {
    if (!req || !resp) return false;
    if (!req->expectedServiceInstanceId && !req->expectedGpuGeneration &&
        !req->expectedTopologySignature) return true;

    if (refresh && ctl.gpuReady && !req->expectedControlFingerprint)
        daemon_refresh_gpu(ctl);
    ServiceSnapshot current = {};
    ControlState controls = {};
    populate_snapshot(ctl, &current, &controls);
    gc_u64 topology = current.loaded && current.numPopulated > 0
        ? service_snapshot_topology_signature(&current) : 0;
    gc_u32 requestedDomains = service_requested_mutation_domains(
        req->command, &req->desired);
    // Reset restores every domain this Linux driver can prove and roll back.
    // Optional advanced domains must not make Reset impossible on a GPU whose
    // ClkDomains schema is unknown; when present, they are included and reset.
    if (req->command == SERVICE_CMD_RESET) {
        requestedDomains = (req->flags & SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY)
            ? (current.health.availableMutationDomains & ~(gc_u32)SERVICE_MUTATION_DOMAIN_VF_CURVE)
            : current.health.availableMutationDomains;
    }
    // service_inert_request_domains.h: an inert request (board-default power
    // on a board without a power surface, Auto fan without a controllable fan)
    // owns its domain without needing the surface.  The TUI's own gates use
    // the same helper on the same snapshot.
    gc_u32 unavailableDomains = req->command == SERVICE_CMD_APPLY
        ? service_snapshot_missing_mutation_domains(&req->desired, &current)
        : 0;
    const FanRequestDisposition fanDisposition =
        req->command == SERVICE_CMD_APPLY
            ? service_snapshot_fan_request_disposition(&req->desired, &current)
            : FAN_REQUEST_NOT_OWNED;
    const bool manualFanOwned = ctl.fanOwnershipMarkerCommitted || ctl.gpu.ownedFanCount > 0 ||
        (ctl.hasActiveDesired && ctl.activeDesired.hasFan && ctl.activeDesired.fanMode != FAN_MODE_AUTO);
    if (fanDisposition == FAN_REQUEST_INERT_NO_FAN && manualFanOwned) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_strlcpy(resp->message, sizeof(resp->message),
            "fan mode Auto cannot release manual fan ownership while no fans are reported");
        dlog("daemon mutation rejected before write: inert fan Auto refused while manual fan ownership is active\n");
        return false;
    }
    if (fanDisposition == FAN_REQUEST_INERT_NO_FAN) {
        dlog("daemon mutation gate: fan Auto on a GPU without a controllable fan"
             " (count=%u) is inert; fan domain not required\n", current.fanCount);
    }
    if (req->command == SERVICE_CMD_APPLY &&
        service_snapshot_power_request_is_inert(&req->desired, &current)) {
        dlog("daemon mutation gate: board-default power on a board without a power"
             " surface is inert; power domain not required\n");
    }
    if (fanDisposition == FAN_REQUEST_REFUSED_NO_FAN) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_snprintf(resp->message, sizeof(resp->message),
            "fan mode %s cannot be applied: %s",
            fan_request_mode_name(fan_request_effective_mode(
                req->desired.fanMode, req->desired.fanAuto != 0)),
            fan_request_refusal_text());
        dlog("daemon mutation rejected before write: fan mode %d on a GPU without a"
             " controllable fan (count=%u)\n", req->desired.fanMode, current.fanCount);
        return false;
    }
    if (unavailableDomains != 0) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_snprintf(resp->message, sizeof(resp->message),
            "requested GPU domains unavailable (requested=0x%02x available=0x%02x missing=0x%02x): %s",
            requestedDomains, current.health.availableMutationDomains,
            unavailableDomains,
            current.health.detail[0] ? current.health.detail :
            service_gpu_health_reason_name(current.health.reason));
        dlog("daemon mutation rejected before write: requested=0x%02x available=0x%02x missing=0x%02x reason=%u status=%d\n",
            requestedDomains, current.health.availableMutationDomains,
            unavailableDomains, current.health.reason,
            current.health.driverStatus);
        return false;
    }
    const GpuAdapterInfo* currentGpu = current.selectedAdapterIndex <
            current.adapterCount
        ? &current.adapters[current.selectedAdapterIndex] : nullptr;
    bool identityMatches = currentGpu && linux_gpu_identity_matches(
        &req->targetGpu, currentGpu);
    bool matches = ctl.gpu.writeIdentityResolved && linux_mutation_authority_matches(
        req, daemon_service_instance_id(), ctl.gpuGeneration,
        topology, currentGpu, requestedDomains);
    if (matches) return !refresh || daemon_control_revision_matches(ctl, req, resp);

    resp->status = SERVICE_STATUS_STALE_STATE;
    gc_snprintf(resp->message, sizeof(resp->message),
        "stale Linux GUI state; refresh before applying "
        "(instance=%llu generation=%llu topology=%llu)",
        (unsigned long long)daemon_service_instance_id(),
        (unsigned long long)ctl.gpuGeneration,
        (unsigned long long)topology);
    dlog("daemon mutation rejected: expected instance=%llu generation=%llu "
         "topology=%llu identity=%d; current instance=%llu generation=%llu "
         "topology=%llu\n",
         (unsigned long long)req->expectedServiceInstanceId,
         (unsigned long long)req->expectedGpuGeneration,
         (unsigned long long)req->expectedTopologySignature,
         identityMatches ? 1 : 0,
         (unsigned long long)daemon_service_instance_id(),
         (unsigned long long)ctl.gpuGeneration,
         (unsigned long long)topology);
    return false;
}

// Select the mutation target and recheck authority before any journal or
// hardware write: stale-inventory rediscovery can swap in another physical GPU
// at the same PCI address and bump gpuGeneration, which must invalidate the
// already-reviewed request (and any same-slot UUID swap even without GUI
// preconditions).
static bool select_mutation_gpu(LinuxGpuController& ctl, const ServiceRequest* req,
                                ServiceResponse* resp) {
    const gc_u64 beforeGen = ctl.gpuGeneration;
    const GpuAdapterInfo beforeGpu = ctl.gpu.selectedGpu;
    const LinuxGpuUuid beforeUuid = ctl.gpu.selectedAdapterIndex < ctl.gpu.adapterCount &&
        ctl.gpu.selectedAdapterIndex < MAX_GPU_ADAPTERS
        ? ctl.gpu.adapterUuids[ctl.gpu.selectedAdapterIndex] : LinuxGpuUuid{};
    char targetErr[256] = {};
    if (!select_request_gpu(ctl, req, targetErr, sizeof(targetErr))) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_strlcpy(resp->message, sizeof(resp->message), targetErr);
        return false;
    }
    if (!mutation_preconditions_match(ctl, req, resp, false)) return false;
    const LinuxGpuUuid* afterUuid = linux_backend_selected_uuid(&ctl.gpu);
    if (ctl.gpuGeneration != beforeGen &&
        linux_gpu_identity_matches(&beforeGpu, &ctl.gpu.selectedGpu) &&
        linux_gpu_uuid_valid(&beforeUuid) &&
        (!afterUuid || !linux_gpu_uuid_valid(afterUuid) || strcmp(beforeUuid.text, afterUuid->text) != 0)) {
        resp->status = SERVICE_STATUS_STALE_STATE;
        gc_strlcpy(resp->message, sizeof(resp->message),
                   "selected GPU physical identity changed; refresh and retry");
        dlog("daemon mutation rejected: selected GPU UUID changed during target selection\n");
        return false;
    }
    return true;
}
