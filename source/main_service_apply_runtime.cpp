// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// Service-owned settings apply/reset and authoritative in-memory intent.

#include "gpu_backend_xbar.h"
#include "desired_advanced_domains_policy.h"
#include "service_scoped_apply_policy.h"
#include "reset_live_readback_policy.h"
#include "main_service_reset_fan.h"

// Ownership marker + once-per-crash handback, defined later in
// main_service_ownership_handback.cpp (ownership_handback_policy.h).
static bool service_ownership_marker_ensure_before_write(bool forReset = false);
static bool service_ownership_marker_clear(const char* reason);
static bool service_ownership_handback_before_write_locked(const char* origin,
    char* result, size_t resultSize);
static bool service_ownership_handback_superseded_by_reset_locked();

static bool service_desired_has_owned_intent(const DesiredSettings* desired) {
    if (!desired) return false;
    if (desired->hasLock || desired->hasGpuOffset || desired->hasMemOffset ||
        desired->hasPowerLimit || desired->hasFan ||
        desired_claims_advanced_clock_domain(desired)) return true;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (desired_curve_point_present(desired, ci)) return true;
    }
    return false;
}
static bool service_apply_desired_settings(const DesiredSettings* desired, bool interactive,
    char* result, size_t resultSize, bool* writeAttemptedOut,
    bool replaceActiveIntent,
    const DesiredSettings* replacementIntent,
    gc_u32* outcomeSeverityOut,
    bool standbyStashReplay, bool fanHoldKept) {
    if (writeAttemptedOut) *writeAttemptedOut = false;
    // Same rule as the backend: every early return here is a refusal.
    if (outcomeSeverityOut)
        *outcomeSeverityOut = (gc_u32)SERVICE_OUTCOME_SEVERITY_ERROR;
    if (!desired) {
        set_message(result, resultSize, "No desired settings provided");
        return false;
    }
    if (desired->applicationScope == DESIRED_SCOPE_LEGACY &&
        !service_desired_has_owned_intent(desired)) {
        set_message(result, resultSize,
            "No Green Curve-owned settings were requested");
        return false;
    }
    g_app.lastApplyRefusedAsImpossible = false;
    const gc_u32 unverifiedBefore = service_unverified_domains_locked();
    char detail[256] = {};
    // Watched by the service wedge watchdog (service_wedge_watchdog_policy.h).
    ServiceHardwareWorkScope hardwareWork("apply");
    set_last_apply_phase("service apply: hardware initialize");
    if (!hardware_initialize(detail, sizeof(detail))) {
        set_message(result, resultSize, "%s", detail[0] ? detail : "Hardware initialization failed");
        set_last_apply_phase("service apply: hardware initialize failed");
        return false;
    }
    service_read_controls_after_loss("before an Apply");
    // A held fan is not part of what this request changes.  Ownership of its
    // emergency duty is put back once the write is done.
    DesiredSettings withoutHeldFan = {};
    const DesiredSettings* basis = service_intent_without_held_fan(fanHoldKept, &withoutHeldFan);
    // After initialization, so the probe bits describe this GPU: a cold
    // service must not drop a field its surface is about to offer.
    DesiredSettings sanitizedRequest = *desired;
    const unsigned int strippedAdvanced = desired_strip_unavailable_advanced_fields(
        &sanitizedRequest, g_app.xbarProbeValid, g_app.sysClkProbeValid,
        g_app.videoClkProbeValid);
    if (strippedAdvanced) {
        if (desired->applicationScope != DESIRED_SCOPE_LEGACY) {
            set_message(result, resultSize, "Requested advanced controls are unavailable; review the profile before Apply");
            return false;
        }
        debug_log("service apply: ignored portable advanced fields; surface unavailable"
                  " stripped=0x%X xbarFreq=%d xbarMsvdd=%d sys=%d video=%d"
                  " probes xbar=%d sys=%d video=%d\n",
                  strippedAdvanced, desired->xbarOffsetKhz,
                  desired->xbarMsvddOffsetUv, desired->sysClkOffsetKhz,
                  desired->videoClkOffsetKhz, g_app.xbarProbeValid ? 1 : 0,
                  g_app.sysClkProbeValid ? 1 : 0, g_app.videoClkProbeValid ? 1 : 0);
        desired = &sanitizedRequest;
        if (!service_desired_has_owned_intent(desired)) {
            set_message(result, resultSize,
                "The requested advanced clock controls are unavailable on this GPU."
                " Nothing was changed.");
            set_last_apply_phase("service apply: only unavailable advanced fields");
            return false;
        }
    }
    sanitizedRequest = *desired;
    const gc_u32 legacyRequestScope = sanitizedRequest.applicationScope;
    const gc_u32 legacyKept = service_upgrade_legacy_scalar_scope(basis,
        &sanitizedRequest, replaceActiveIntent);
    if (legacyRequestScope != sanitizedRequest.applicationScope) {
        debug_log("apply-scope: legacy request upgraded to scope=%lu replacement=%d kept mem=%d power=%d fan=%d"
                  " (omitted domains a legacy reset-before-apply never releases; fanMode=%d)\n",
            (unsigned long)sanitizedRequest.applicationScope, replaceActiveIntent ? 1 : 0,
            (legacyKept & SERVICE_LEGACY_UPGRADE_KEPT_MEM) ? 1 : 0,
            (legacyKept & SERVICE_LEGACY_UPGRADE_KEPT_POWER) ? 1 : 0,
            (legacyKept & SERVICE_LEGACY_UPGRADE_KEPT_FAN) ? 1 : 0,
            sanitizedRequest.hasFan ? sanitizedRequest.fanMode : -1);
    }
    if (!replaceActiveIntent && service_legacy_reset_keeps_offset(basis,
            &sanitizedRequest, vf_curve_global_gpu_offset_supported(),
            legacyRequestScope == DESIRED_SCOPE_LEGACY &&
                sanitizedRequest.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE)) {
        debug_log("service apply: baseline reset puts the owned GPU offset back (%d MHz excludeLow=%d)\n",
            sanitizedRequest.gpuOffsetMHz, sanitizedRequest.gpuOffsetExcludeLowCount);
    }
    desired = &sanitizedRequest;
    // Without a reset the apply only writes an offset that differs from the
    // current one, so "current" has to be what the GPU has now. After a suspend,
    // a driver restart or another program the last reading is not that.
    if ((desired->hasGpuOffset && !desired->resetOcBeforeApply) || unverifiedBefore) {
        const int lastReadingKHz = g_app.gpuClockOffsetkHz;
        char readDetail[128] = {};
        nvml_read_clock_offsets(readDetail, sizeof(readDetail));
        nvapi_read_pstates();
        const bool offsetsRead = nvapi_read_offsets();
        detect_clock_offsets(g_app.readback.memOffset);
        if (nvapi_read_curve()) rebuild_visible_map();
        if (lastReadingKHz != g_app.gpuClockOffsetkHz)
            debug_log("service apply: GPU offset reading was out of date (%d -> %d kHz, vfRead=%d)\n",
                lastReadingKHz, g_app.gpuClockOffsetkHz, offsetsRead ? 1 : 0);
    }
    ServiceScopedApplyPlan scopedPlan{};
    if (desired->applicationScope != DESIRED_SCOPE_LEGACY) {
        const bool curveWork = service_scoped_graphics_work(basis,
            *desired, vf_curve_global_gpu_offset_supported());
        if (curveWork && (!nvapi_read_curve() || !nvapi_read_offsets())) {
            set_message(result, resultSize, "Fresh VF controls are required for scoped Apply");
            return false;
        }
        if (curveWork) vf_floor_binding_update(&g_app.vfFloorBinding,
            g_app.curve, g_app.freqOffsets, VF_NUM_POINTS, 0);
        if (!service_build_scoped_apply_plan(basis,
                *desired, g_app.curve, g_app.vfFloorBinding.floor,
                vf_curve_global_gpu_offset_supported(), &scopedPlan, result, resultSize)) {
            g_app.lastApplyRefusedAsImpossible = true;
            return false;
        }
        if (scopedPlan.hardware.memOffsetPrecise) {
            nvml_read_clock_offsets(result, resultSize);
            if (!g_app.readback.memOffset || !service_bind_scoped_memory_surface(
                    &scopedPlan, g_app.memOffsetSurface, result, resultSize)) return false;
        }
        debug_log("apply-scope: scope=%lu cleanupPoints=%d retainedLock=%d remapped=%d domains=0x%lX\n",
            desired->applicationScope, scopedPlan.cleanupPoints, scopedPlan.retainedLock ? 1 : 0, scopedPlan.remappedPoints,
            service_desired_mutation_domains(&scopedPlan.hardware));
        desired = &scopedPlan.hardware;
        replaceActiveIntent = true;
        replacementIntent = &scopedPlan.owned;
        if (!service_desired_has_owned_intent(desired)) {
            set_message(result, resultSize, "The scoped operation has no settings to change");
            return false;
        }
    }
    // A previous instance that died owning GPU state gets it handed back
    // before anything is layered over it (ownership_handback_policy.h).
    set_last_apply_phase("service apply: ownership handback");
    if (!service_ownership_handback_before_write_locked("before apply",
            result, resultSize)) {
        if (writeAttemptedOut) *writeAttemptedOut = true;
        set_last_apply_phase("service apply: ownership handback failed");
        return false;
    }
    // The owned settings below follow the request itself; only the write differs.
    const DesiredSettings* hardwareRequest = desired;
    DesiredSettings legacyHardware = {};
    bool releasedPoints[VF_NUM_POINTS] = {};
    int released = 0;
    bool curveDoubtSettled = desired->resetOcBeforeApply != 0;
    if ((g_serviceCurveInDoubt || (g_serviceHasActiveDesired && desired->applicationScope == DESIRED_SCOPE_LEGACY)) &&
        !desired->resetOcBeforeApply && desired_updates_curve_or_gpu_offset_state(desired) &&
        nvapi_read_curve() && nvapi_read_offsets()) {
        vf_floor_binding_update(&g_app.vfFloorBinding, g_app.curve, g_app.freqOffsets, VF_NUM_POINTS, 0);
        legacyHardware = *desired;
        released = service_release_dropped_points(
            g_serviceHasActiveDesired ? &g_serviceActiveDesired : nullptr, *desired, !replaceActiveIntent,
            g_app.curve, g_app.vfFloorBinding.floor, vf_curve_global_gpu_offset_supported(), &legacyHardware,
            g_serviceCurveInDoubt ? g_app.freqOffsets : nullptr, g_app.vfMask, releasedPoints);
        curveDoubtSettled |= service_request_names_every_point(*desired);
        if (released) {
            debug_log("service apply: %d own curve point(s) the request leaves out are released on the GPU\n", released);
            hardwareRequest = &legacyHardware;
        }
    }
    int requestedCurvePoints = 0;
    if (desired) {
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            if (desired_curve_point_present(desired, ci)) requestedCurvePoints++;
        }
    }
    debug_log("service_apply_desired_settings: interactive=%d gpu=%d exclude=%d mem=%d power=%d fanMode=%d lockCi=%d lockMHz=%u curvePoints=%d\n",
        interactive ? 1 : 0,
        desired && desired->hasGpuOffset ? desired->gpuOffsetMHz : 0,
        desired && desired->hasGpuOffset ? desired->gpuOffsetExcludeLowCount : 0,
        desired && desired->hasMemOffset ? desired->memOffsetMHz : 0,
        desired && desired->hasPowerLimit ? desired->powerLimitPct : 0,
        desired && desired->hasFan ? desired->fanMode : -1,
        desired && desired->hasLock ? desired->lockCi : -1,
        desired && desired->hasLock ? desired->lockMHz : 0u,
        requestedCurvePoints);
    set_last_apply_phase("service apply: apply desired settings");
    bool hardwareWriteAttempted = false;
    g_app.fanMutationAttempted = false;
    g_app.lastRollbackFanHandbackAutoVerified = false;
    g_app.lastRollbackFanHandbackIncomplete = false;
    g_app.lastRollbackFanHandbackOutcome = 0;
    g_app.lastRollbackFanHandbackSummary[0] = 0;
    gc_u32 backendSeverity = (gc_u32)SERVICE_OUTCOME_SEVERITY_ERROR;
    const bool outgoingOwnedFlatten = g_serviceHasActiveDesired &&
        g_serviceActiveDesired.hasLock && g_serviceActiveDesired.lockMode == LOCK_MODE_FLATTEN;
    const bool outgoingOwnedLock = g_serviceHasActiveDesired &&
        g_serviceActiveDesired.hasLock &&
        (g_serviceActiveDesired.lockMode == LOCK_MODE_FLATTEN ||
         g_serviceActiveDesired.lockMode == LOCK_MODE_HARD);
    const int outgoingOwnedFlattenCi = outgoingOwnedLock ? g_serviceActiveDesired.lockCi : -1;
    bool ok = apply_desired_settings_service(hardwareRequest, interactive,
        result, resultSize, &hardwareWriteAttempted, &backendSeverity,
        scopedPlan.releasesCurveCeiling, outgoingOwnedFlatten, outgoingOwnedFlattenCi,
        released > 0 ? releasedPoints : nullptr);
    if (writeAttemptedOut) *writeAttemptedOut = hardwareWriteAttempted;
    if (!ok) g_serviceCurveInDoubt |= hardwareWriteAttempted;
    else if (g_serviceCurveInDoubt) {
        // Only settings that say something about every point end it; memory, power or
        // the fan leave the curve as unknown as it was.
        g_serviceCurveInDoubt = !curveDoubtSettled;
        debug_log("service apply: curve offsets left by a failed Apply are %s\n",
            curveDoubtSettled ? "accounted for" : "still unknown; this request did not cover the curve");
    }
    if (outcomeSeverityOut) *outcomeSeverityOut = backendSeverity;
    if (ok) {
        set_last_apply_phase("service apply: capture authoritative state");
        // Update the active desired state BEFORE capturing the control state
        // so that current_applied_gpu_offset_mhz() (called by populate_control_state)
        // sees the new desired values rather than stale previous-profile values.
        // Otherwise a profile 2 with hasGpuOffset=true/gpuOffsetMHz=0 would fall
        // back to the previous profile's selective offset (e.g. 475/60) because
        // g_serviceActiveDesired had not been updated yet and tail points with
        // non-zero flatten offsets satisfied live_curve_has_any_nonzero_offsets().
        DesiredSettings mergedActiveDesired = {};
        bool hadActiveDesired = g_serviceHasActiveDesired;
        if (replaceActiveIntent) {
            // A named profile is a complete Green Curve ownership declaration,
            // even when it intentionally owns only fan or only curve fields.
            // Never inherit omitted controls from another profile/account.
            mergedActiveDesired = replacementIntent
                ? *replacementIntent : *desired;
            debug_log("service apply: replacing active ownership with named/lifecycle intent\n");
        } else if (hadActiveDesired) {
            mergedActiveDesired = g_serviceActiveDesired;
        } else {
            initialize_desired_settings_defaults(&mergedActiveDesired);
        }
        bool replaceOcCurveIntent = !replaceActiveIntent &&
            desired_updates_curve_or_gpu_offset_state(desired);
        if (replaceOcCurveIntent) {
            for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                mergedActiveDesired.hasCurvePoint[ci] = false;
                mergedActiveDesired.curvePointMHz[ci] = 0;
                mergedActiveDesired.curvePointFromGpuOffset[ci] = 0;
                mergedActiveDesired.curvePointCaptured[ci] = 0;
                mergedActiveDesired.curvePointCapturedOffsetHz[ci] = 0;
            }
            mergedActiveDesired.hasLock = false;
            mergedActiveDesired.lockCi = -1;
            mergedActiveDesired.lockMHz = 0;
            mergedActiveDesired.lockTracksAnchor = true;
        }
        if (!replaceActiveIntent) {
            merge_desired_settings(&mergedActiveDesired, desired);
        }
        if (replaceOcCurveIntent && desired->hasLock) {
            mergedActiveDesired.hasLock = true;
            mergedActiveDesired.lockCi = desired->lockCi;
            mergedActiveDesired.lockMHz = desired->lockMHz;
            mergedActiveDesired.lockMode = desired->lockMode;
            mergedActiveDesired.lockTracksAnchor = desired->lockTracksAnchor;
        }
        if (!replaceActiveIntent &&
            desired_is_fan_only_apply_request(desired) &&
            g_serviceHasActiveDesired) {
            debug_log("service apply: merged fan-only request into active desired, preserving lockCi=%d lockMHz=%u curvePoints=%d\n",
                mergedActiveDesired.hasLock ? mergedActiveDesired.lockCi : -1,
                mergedActiveDesired.hasLock ? mergedActiveDesired.lockMHz : 0u,
                desired_curve_point_count(&mergedActiveDesired));
        }
        if (!g_app.xbarProbeValid) {
            mergedActiveDesired.hasXbarOffsetKhz = false;
            mergedActiveDesired.xbarOffsetKhz = 0;
            mergedActiveDesired.hasXbarMsvddOffsetUv = false;
            mergedActiveDesired.xbarMsvddOffsetUv = 0;
        }
        if (!g_app.sysClkProbeValid) {
            mergedActiveDesired.hasSysClkOffsetKhz = false;
            mergedActiveDesired.sysClkOffsetKhz = 0;
        }
        if (!g_app.videoClkProbeValid) {
            mergedActiveDesired.hasVideoClkOffsetKhz = false;
            mergedActiveDesired.videoClkOffsetKhz = 0;
        }
        mergedActiveDesired.resetOcBeforeApply = false;
        if (fanHoldKept) fan_intent_hold_emergency(&mergedActiveDesired, FAN_RUNTIME_EMERGENCY_PERCENT);
        GpuAdapterInfo nextActiveGpu = {};
        if (g_app.selectedGpu.valid) {
            nextActiveGpu = g_app.selectedGpu;
        } else if (g_app.selectedGpuIndex < g_app.adapterCount && g_app.adapters[g_app.selectedGpuIndex].valid) {
            nextActiveGpu = g_app.adapters[g_app.selectedGpuIndex];
        }
        // Missing fields remain missing. Never adopt live settings as Green
        // Curve intent: another tuning tool may own them, and standby/driver
        // restoration must replay only settings we actually wrote.
        const bool nextHasActiveDesired = service_scoped_has_owned_intent(mergedActiveDesired);
        EnterCriticalSection(&g_appLock);
        g_serviceActiveDesired = mergedActiveDesired;
        g_serviceActiveDesiredGpu = nextActiveGpu;
        g_serviceHasActiveDesired = nextHasActiveDesired;
        const bool lockMarkersRestored = service_restore_owned_lock_markers(&g_app, mergedActiveDesired);
        LeaveCriticalSection(&g_appLock);
        if (lockMarkersRestored)
            debug_log("service apply: lock markers name the retained lock again ci=%d mhz=%u mode=%d\n",
                mergedActiveDesired.lockCi, mergedActiveDesired.lockMHz, (int)mergedActiveDesired.lockMode);
        if (!nextHasActiveDesired && !service_ownership_marker_clear("scoped intent fully released")) {
            set_message(result, resultSize, "Settings were released, but the ownership record could not be retired");
            if (outcomeSeverityOut) *outcomeSeverityOut = SERVICE_OUTCOME_SEVERITY_ERROR;
            return false;
        }
        service_settle_unverified_after_apply(unverifiedBefore, *desired, result, resultSize);
        InterlockedExchange(&g_serviceReapplyInProgress, 0);
        service_clear_restart_reapply_snapshot();
        // The runtime must now drive exactly what the published intent owns
        // (main_service_fan_intent.cpp); a divergence is repaired and reported.
        // A held fan has no runtime: its duty was written once, by the handback.
        char fanInvariantNote[384] = {};
        const ServiceFanIntentEnforcement fanInvariant = fanHoldKept ? SERVICE_FAN_INTENT_HELD :
            service_enforce_fan_runtime_matches_intent("apply", fanInvariantNote,
                sizeof(fanInvariantNote));
        if (fanInvariant != SERVICE_FAN_INTENT_HELD) {
            const gc_u32 floorSeverity = fanInvariant == SERVICE_FAN_INTENT_REPAIRED
                ? (gc_u32)SERVICE_OUTCOME_SEVERITY_WARNING : (gc_u32)SERVICE_OUTCOME_SEVERITY_ERROR;
            if (outcomeSeverityOut && *outcomeSeverityOut < floorSeverity)
                *outcomeSeverityOut = floorSeverity;
            if (result && resultSize && fanInvariantNote[0]) {
                if (result[0]) StringCchCatA(result, resultSize, " ");
                StringCchCatA(result, resultSize, fanInvariantNote);
            }
        }
        // A successful Apply that wrote the fan re-established it on purpose:
        // a previous runtime handback is history unless post-Apply invariant
        // repair failed (main_service_fan_fault.cpp).
        if (fanHoldKept) {
            debug_log("fan fault: hold kept; this Apply did not choose a fan setting\n");
        } else if (fan_fault_should_clear_after_apply(desired && desired->hasFan,
                fanInvariant == SERVICE_FAN_INTENT_REPAIR_FAILED)) {
            if (standbyStashReplay) {
                service_fan_fault_clear("the standby restore's fan stash replay", false);
            } else {
                service_fan_fault_clear("an Apply that set the fan");
            }
        } else if (desired && desired->hasFan) {
            debug_log("fan fault: preserving active fan fault record because"
                      " post-apply fan invariant repair failed\n");
        }
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
        mark_service_telemetry_cache_updated("service apply");
        if (g_serviceActiveDesired.hasLock) {
            debug_log("service apply: preserving requested lock intent ci=%d mhz=%u after live readback\n",
                g_serviceActiveDesired.lockCi,
                g_serviceActiveDesired.lockMHz);
        }
        if (g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive) {
            ensure_service_fan_runtime_thread();
        } else {
            stop_service_fan_runtime_thread();
        }
    } else {
        clear_service_authoritative_state();
        set_last_apply_phase("service apply: capture partial state");
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
        mark_service_telemetry_cache_updated("service apply partial");
        // The previous intent is NOT cleared here, because this function cannot
        // tell a refusal that wrote nothing (the previous profile is still in
        // force) from a failed write.  Its callers can: every one of them
        // (pipe APPLY, lifecycle logon/standby/driver restore) calls
        // service_disable_automatic_restore() when `hardwareWriteAttempted`
        // is set, which retires this intent, its profile identity and the
        // restart snapshot written below -- the rollback has returned the GPU
        // to safe defaults, so the previous profile is no longer what runs.
        // (The earlier "RC3" rationale here, keeping the intent so a later
        // recovery could replay it, no longer holds: a failed write latches
        // the automatic-restore lockout, and nothing replays past it.)
        debug_log("service apply: apply FAILED, preserving active desired (hasLock=%d lockCi=%d)\n",
            g_serviceActiveDesired.hasLock ? 1 : 0,
            g_serviceActiveDesired.hasLock ? g_serviceActiveDesired.lockCi : -1);
        service_write_restart_reapply_snapshot();
    }
    set_last_apply_phase(ok ? "service apply: complete" : "service apply: failed");
    return ok;
}

static bool service_reset_all(char* result, size_t resultSize,
    bool* hardwareWriteAttemptedOut) {
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = false;
    char detail[256] = {};
    // Watched by the service wedge watchdog (service_wedge_watchdog_policy.h).
    ServiceHardwareWorkScope hardwareWork("reset");
    set_last_apply_phase("service reset: hardware initialize");
    if (!hardware_initialize(detail, sizeof(detail))) {
        set_message(result, resultSize, "%s", detail[0] ? detail : "Hardware initialization failed");
        return false;
    }
    // A Reset returns everything a pending ownership handback would.
    if (!service_ownership_handback_superseded_by_reset_locked()) {
        set_message(result, resultSize, "Pending graphics recovery belongs to another or unresolved GPU. Nothing was reset.");
        return false;
    }
    if (!service_invalidate_oc_apply_proof_before_write()) {
        set_message(result, resultSize,
            "Could not invalidate the previous stability proof; no reset write was attempted");
        return false;
    }
    if (!service_ownership_marker_ensure_before_write(true)) {
        set_message(result, resultSize,
            "Could not record GPU ownership before the write; no reset write was attempted");
        return false;
    }
    if (!nvapi_read_curve()) {
        set_message(result, resultSize, "Cannot read the curve before Reset");
        return false;
    }
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
    int resetOffsets[VF_NUM_POINTS] = {};
    bool resetMask[VF_NUM_POINTS] = {};
    int successCount = 0;
    int failCount = 0;
    char failureDetails[1024] = {};
    auto append_failure = [&](const char* fmt, ...) {
        char part[256] = {};
        va_list ap;
        va_start(ap, fmt);
        StringCchVPrintfA(part, ARRAY_COUNT(part), fmt, ap);
        va_end(ap);
        if (!part[0]) return;
        if (failureDetails[0]) StringCchCatA(failureDetails, ARRAY_COUNT(failureDetails), "; ");
        StringCchCatA(failureDetails, ARRAY_COUNT(failureDetails), part);
    };
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (g_app.curve[ci].freq_kHz == 0) continue;
        resetMask[ci] = true;
    }
    ApplyRecoveryResult recovery = reset_core_clock_controls(
        vf_curve_global_gpu_offset_supported() && !g_app.gpuOffsetOwnedSurface && !g_app.gpuOffsetUncertainSurface && !g_app.gpuOffsetRecoverySurfaces, true,
        [&]() { return nvapi_reset_graphics_scalar_controls(false); },
        [&]() { return apply_curve_offsets_verified(resetOffsets, resetMask, 2); },
        [&]() { return nvapi_verify_graphics_scalar_recovery(true); });
    if (apply_recovery_permits_release(recovery)) {
        successCount++;
    } else {
        failCount++;
        append_failure("Core clock reset did not verify; clock protection retained");
    }
    // Decide the scalar domains from a readback taken now, not from the last
    // snapshot: another tool may have changed them since, and Reset promises
    // every setting back at default (reset_live_readback_policy.h).  The
    // memory read is the live state's own: the NVML getter plus the running
    // Pstates20 clock (memory_clock_evidence.h), because another tool's memory
    // offset can leave the NVML getter at 0.  XBAR/SYS/VIDEO below act on the
    // refreshed values; a failed ClkDomains read keeps their last-known ones.
    const bool cachedMemAtStock = g_app.memClockOffsetkHz == 0;
    const int cachedPowerCurrentMw = g_app.powerLimitCurrentmW;
    const int cachedPowerDefaultMw = g_app.powerLimitDefaultmW;
    char liveDetail[128] = {};
    nvml_read_clock_offsets(liveDetail, sizeof(liveDetail));
    nvapi_read_pstates();
    detect_clock_offsets(g_app.readback.memOffset);
    const bool memLiveOk = g_app.readback.memOffset;
    const bool powerLiveOk = nvml_read_power_limit();
    if (g_app.xbarProbeValid) xbar_refresh_live_state();
    const bool resetMemory = reset_scalar_domain_needs_write(
        g_app.memOffsetWriteUncertain, memLiveOk, g_app.memClockOffsetkHz == 0,
        cachedMemAtStock);
    const bool resetPower = reset_scalar_domain_needs_write(
        g_app.powerLimitWriteUncertain, powerLiveOk,
        !reset_power_target_differs(g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW),
        !reset_power_target_differs(cachedPowerCurrentMw, cachedPowerDefaultMw));
    debug_log("service_reset_all: scalar readback memory=%s live=%d kHz cached=%s write=%d;"
              " power=%s live=%d/%d mW cached=%d/%d mW write=%d\n",
        reset_scalar_decision_source(g_app.memOffsetWriteUncertain, memLiveOk),
        g_app.memClockOffsetkHz, cachedMemAtStock ? "stock" : "offset",
        resetMemory ? 1 : 0,
        reset_scalar_decision_source(g_app.powerLimitWriteUncertain, powerLiveOk),
        g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW,
        cachedPowerCurrentMw, cachedPowerDefaultMw, resetPower ? 1 : 0);
    if (resetMemory) {
        if (nvapi_set_mem_offset(0, true)) successCount++;
        else {
            failCount++;
            append_failure("Memory offset did not reset to default");
        }
    }
    if (resetPower) {
        if (nvapi_set_power_limit(POWER_LIMIT_DEFAULT_PCT, true) &&
            !reset_power_target_differs(g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW)) successCount++;
        else {
            g_app.powerLimitWriteUncertain = true;
            failCount++;
            append_failure("Power limit did not reset to default");
        }
    }

    // Explicit Reset owns the XBAR domain too.  Without this, a successful
    // "reset to stock" left the private Blackwell clock/voltage offsets active.
    if (g_app.xbarProbeValid &&
        (g_app.xbarFreqOffsetKhz != 0 || g_app.xbarMsvddOffsetUv != 0)) {
        auto xbarGet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_GET_CONTROL);
        auto xbarSet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_SET_CONTROL);
        auto xbarMeasure = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_MEASURE);
        if (xbarGet && xbarSet && xbarMeasure) {
            XbarControlSnapshot snap{};
            if (xbar_reset_to_stock(xbarGet, xbarSet, xbarMeasure,
                                    g_app.gpuHandle, &snap)) {
                g_app.xbarFreqReadbackValid = true;
                g_app.xbarMsvddReadbackValid = true;
                g_app.xbarFreqOffsetKhz = snap.freqOffsetKhz;
                g_app.xbarMsvddOffsetUv = snap.msvddOffsetUv;
                g_app.xbarMeasuredClockKhz = snap.measuredKhz;
                // Explicit Reset returns these domains to stock, so the
                // ownership flags the baseline reset consults go with them.
                g_app.appliedAdvancedOwnedXbar = false;
                g_app.appliedAdvancedOwnedMsvdd = false;
                successCount++;
                debug_log("service_reset_all: XBAR reset to %d kHz, %d uV,"
                          " measured %u kHz\n", snap.freqOffsetKhz,
                          snap.msvddOffsetUv, snap.measuredKhz);
            } else {
                failCount++;
                append_failure("XBAR offsets did not reset to stock");
            }
        } else {
            failCount++;
            append_failure("XBAR reset interface unavailable");
        }
    }
    // Explicit Reset owns the SYS clock domain too.
    if (g_app.sysClkProbeValid && g_app.sysClkFreqOffsetKhz != 0) {
        auto sysGet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_GET_CONTROL);
        auto sysSet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_SET_CONTROL);
        if (sysGet && sysSet) {
            XbarControlSnapshot snap{};
            if (xbar_write_entry_freq(sysGet, sysSet, g_app.gpuHandle, &snap,
                                      XBAR_PINNED_SYS_ENTRY_INDEX, 0)) {
                g_app.sysClkFreqReadbackValid = xbar_read_entry_freq(
                    &snap, XBAR_PINNED_SYS_ENTRY_INDEX, &g_app.sysClkFreqOffsetKhz);
                g_app.appliedAdvancedOwnedSysClk = false;
                successCount++;
                debug_log("service_reset_all: SYS clock reset to %d kHz\n",
                          g_app.sysClkFreqOffsetKhz);
            } else {
                failCount++;
                append_failure("SYS clock offset did not reset to stock");
            }
        } else {
            failCount++;
            append_failure("SYS clock reset interface unavailable");
        }
    }
    // Explicit Reset also zeroes the VIDEO clock knob.
    if (g_app.videoClkProbeValid && g_app.videoClkFreqOffsetKhz != 0) {
        auto vidGet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_GET_CONTROL);
        auto vidSet = (NvApiFunc)nvapi_qi(XBAR_NVAPI_CLK_DOMAINS_SET_CONTROL);
        if (vidGet && vidSet) {
            XbarControlSnapshot snap{};
            if (xbar_write_entry_freq(vidGet, vidSet, g_app.gpuHandle, &snap,
                                      (unsigned int)XBAR_PINNED_VIDEO_ENTRY_INDEX, 0)) {
                g_app.videoClkFreqReadbackValid = xbar_read_entry_freq(
                    &snap, XBAR_PINNED_VIDEO_ENTRY_INDEX, &g_app.videoClkFreqOffsetKhz);
                g_app.appliedAdvancedOwnedVideoClk = false;
                successCount++;
                debug_log("service_reset_all: VIDEO clock reset to %d kHz\n",
                          g_app.videoClkFreqOffsetKhz);
            } else {
                failCount++;
                append_failure("VIDEO clock offset did not reset to stock");
            }
        } else {
            // Same rule as XBAR and SYS: a domain that is offset but cannot be
            // reached is a failed Reset, not a silently skipped one.
            failCount++;
            append_failure("VIDEO clock reset interface unavailable");
            debug_log("service_reset_all: VIDEO clock offset %d kHz left in place;"
                      " ClkDomains get/set interface unavailable\n",
                g_app.videoClkFreqOffsetKhz);
        }
    }

    // Reset NVML locked clocks (hard lock, or a retained transition clamp).
    //
    // CT-04.  Two things were wrong here.  The release ran regardless of
    // whether the curve and offset resets above had succeeded -- so an
    // explicit Reset that failed to clear a raised curve still removed the cap
    // holding it down.  And a failed release was written off as "may be
    // benign", which is only true when no restriction was active; when one was,
    // that log line was the sole record of a cap the user could not see and the
    // UI went on to describe the GPU as stock.
    if (!apply_recovery_permits_release(recovery)) {
        append_failure("A reduced clock cap is still in force because the VF curve or"
                       " GPU offset could not be returned to stock");
        debug_log("service_reset_all: KEEPING the locked-clock restriction -- curve"
                  " attempted=%d verified=%d, gpuOffset attempted=%d verified=%d;"
                  " releasing it would uncap a curve that is still raised\n",
            recovery.curve.attempted ? 1 : 0, recovery.curve.verified ? 1 : 0,
            recovery.gpuOffset.attempted ? 1 : 0, recovery.gpuOffset.verified ? 1 : 0);
    } else if (apply_clock_control_proven_absent(
            g_app.gpuFamily == GPU_FAMILY_PASCAL,
            g_app.transitionClockCapActive,
            g_app.lockMode == LOCK_MODE_HARD ||
                g_app.appliedLockMode == LOCK_MODE_HARD)) {
        recovery.restrictionReleased = true;
        debug_log("service_reset_all: NVML locked-clock reset is inapplicable on Pascal;"
                  " no hard pin or retained cap exists\n");
    } else if (g_nvml_api.resetGpuLockedClocks) {
        const bool restrictionMayExist =
            g_app.lockMode != LOCK_MODE_NONE || g_app.appliedLockFreq > 0 ||
            g_app.transitionClockCapActive;
        if (!nvml_ensure_ready()) {
            // No release was attempted.  When Green Curve believes a pin or a
            // retained clamp is active, reporting "Reset applied." here would
            // describe a GPU as stock while its clocks are still held down.
            if (restrictionMayExist) {
                failCount++;
                append_failure("The clock lock could not be released because NVML is not ready");
                debug_log("service_reset_all: NVML not ready; locked-clock release NOT attempted"
                          " with lockMode=%s appliedLockFreq=%u transitionCap=%d\n",
                    lock_mode_name(g_app.lockMode), g_app.appliedLockFreq,
                    g_app.transitionClockCapActive ? 1 : 0);
            } else {
                recovery.restrictionReleased = true;
                debug_log("service_reset_all: NVML not ready; no lock was active or owned,"
                          " so no locked-clock release was needed\n");
            }
        } else {
            nvmlReturn_t r = g_nvml_api.resetGpuLockedClocks(g_app.nvmlDevice);
            if (r == NVML_SUCCESS) {
                successCount++;
                recovery.restrictionReleased = true;
                g_app.transitionClockCapActive = false;
                debug_log("service_reset_all: resetGpuLockedClocks ok\n");
            } else if (r == NVML_ERROR_NOT_SUPPORTED && apply_clock_control_proven_absent(true,
                           g_app.transitionClockCapActive,
                           g_app.lockMode == LOCK_MODE_HARD || g_app.appliedLockMode == LOCK_MODE_HARD)) {
                // The driver has no such control, so a flat curve is all that
                // could have been applied, and the curve reset undid it.
                recovery.restrictionReleased = true;
                debug_log("service_reset_all: resetGpuLockedClocks not supported by this GPU;"
                          " lockMode=%s needs no release\n", lock_mode_name(g_app.lockMode));
            } else if (restrictionMayExist) {
                // Green Curve believes a restriction was active, so a refused
                // release is a real failure of this Reset, not a no-op on a
                // GPU that never had one.
                failCount++;
                append_failure("The clock lock did not release: %s", nvml_err_name(r));
                debug_log("service_reset_all: resetGpuLockedClocks → %s with lockMode=%s"
                          " appliedLockFreq=%u; a restriction may still be active\n",
                    nvml_err_name(r), lock_mode_name(g_app.lockMode),
                    g_app.appliedLockFreq);
            } else {
                // No restriction was believed active and none of this session's
                // writes installed one, so nothing owned this domain.
                recovery.restrictionReleased = true;
                debug_log("service_reset_all: resetGpuLockedClocks → %s (no lock was"
                          " active and none was owned; benign)\n", nvml_err_name(r));
            }
        }
    } else {
        recovery.restrictionReleased = true;
    }

    const bool hadOwnedNonAutoFan = service_owned_fan_is_non_auto();
    const int priorOwnedFanMode = g_serviceActiveDesired.fanMode;
    const int priorOwnedFanPercent = g_serviceActiveDesired.fanPercent;
    const FanCurveConfig priorOwnedFanCurve = g_serviceActiveDesired.fanCurve;
    const bool fanHandoffNeeded = !app_fan_control_known_absent() &&
        (g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive ||
         hadOwnedNonAutoFan || !live_fan_policy_readback_complete() ||
         !g_app.fanIsAuto || g_app.activeFanMode != FAN_MODE_AUTO);
    char fanHandoffDetail[128] = {};
    const bool fanHandedBack = service_reset_fan_to_driver(fanHandoffDetail, sizeof(fanHandoffDetail));
    const bool retainFan = !fanHandedBack &&
        (g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive);
    const bool retainOwnedManualFan = !fanHandedBack && !retainFan && hadOwnedNonAutoFan;
    if (fanHandedBack && fanHandoffNeeded) successCount++;
    if (!fanHandedBack) {
        failCount++;
        append_failure("Fan control did not return to driver Auto%s%s%s",
            fanHandoffDetail[0] ? ": " : "", fanHandoffDetail,
            retainFan ? ". Custom cooling is still running" : "");
    }

    // Retire the old profile before refreshing live state. A failed handoff
    // keeps only the cooling runtime or emergency manual fan intent still held.
    EnterCriticalSection(&g_appLock);
    g_serviceHasActiveDesired = false;
    memset(&g_serviceActiveDesired, 0, sizeof(g_serviceActiveDesired));
    memset(&g_serviceActiveDesiredGpu, 0, sizeof(g_serviceActiveDesiredGpu));
    if (retainFan) service_reset_retain_running_fan();
    else if (retainOwnedManualFan)
        service_reset_retain_owned_fan(priorOwnedFanMode, priorOwnedFanPercent, &priorOwnedFanCurve);
    g_serviceActiveProfileSource = (retainFan || retainOwnedManualFan)
        ? SERVICE_PROFILE_SOURCE_AD_HOC : SERVICE_PROFILE_SOURCE_NONE;
    g_serviceActiveProfileSlot = 0;
    // Dropping the intent above does not drop the lock markers: live detection
    // no longer touches markers it does not own, and the snapshot reports them
    // whenever no active desired lock exists.  Without this the RESET envelope
    // carried the old lock and the GUI re-adopted it over a stock driver
    // (service_reset_lock_policy.h).  A retained cap keeps them on purpose.
    const bool lockMarkersClaimed = service_lock_markers_claim_lock(g_app);
    const bool releaseLockMarkers =
        service_reset_releases_lock_markers(recovery);
    if (releaseLockMarkers) service_clear_lock_markers(&g_app);
    debug_log("service_reset_all: lock markers %s (claimed=%d curveVerified=%d gpuOffsetVerified=%d restrictionReleased=%d transitionCap=%d)\n",
        releaseLockMarkers
            ? (lockMarkersClaimed ? "cleared" : "already clear")
            : (lockMarkersClaimed ? "RETAINED with the clock restriction" : "clear; restriction not proven released"),
        lockMarkersClaimed ? 1 : 0,
        recovery.curve.verified ? 1 : 0, recovery.gpuOffset.verified ? 1 : 0,
        recovery.restrictionReleased ? 1 : 0,
        g_app.transitionClockCapActive ? 1 : 0);
    LeaveCriticalSection(&g_appLock);

    // Clear persisted runtime state BEFORE refreshing so the refresh sees the
    // true post-reset hardware state rather than the old persisted request.
    if (failCount == 0) {
        clear_runtime_selective_gpu_offset_request();
    }

    if (!refresh_global_state(detail, sizeof(detail))) {
        append_failure("Failed to refresh live state after reset%s%s",
            detail[0] ? ": " : "",
            detail[0] ? detail : "");
        failCount++;
    }
    if (g_app.fanSupported) {
        char fanDetail[128] = {};
        nvml_read_fans(fanDetail, sizeof(fanDetail));
    }
    initialize_gui_fan_settings_from_live_state(false);
    if (!retainFan && !retainOwnedManualFan && (g_app.fanIsAuto || app_fan_control_known_absent())) {
        g_app.guiFanMode = FAN_MODE_AUTO;
        g_app.guiFanFixedPercent = 0;
        fan_curve_set_default(&g_app.guiFanCurve);
        fan_curve_set_default(&g_app.activeFanCurve);
    }
    // (active-desired intent was cleared above, before refresh_global_state, so the
    // post-reset lock/fan derivation and control-state snapshot reflect true stock)
    // A Reset that failed half way leaves offsets behind that no setting names.
    g_serviceCurveInDoubt = failCount != 0;
    if (failCount == 0) {
        g_app.appliedGpuOffsetMHz = 0;
        g_app.appliedGpuOffsetExcludeLowCount = 0;
        InterlockedExchange(&g_serviceReapplyInProgress, 0);
        service_clear_restart_reapply_snapshot();
        // The GPU is at stock and the fan is the driver's: nothing Green Curve
        // owns remains for a later start to hand back.
        service_ownership_marker_clear("reset to stock succeeded");
        service_fan_fault_clear("a successful Reset");
        // "Press Reset" has been answered.  Automatic restoration stays off
        // (only an explicit Apply re-arms it), but the GPU is no longer in an
        // unknown state, so the lockout stops saying that it is.
        DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        if (service_auto_restore_is_locked_out(&lockoutReason) &&
            lockoutReason == SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE) {
            service_latch_auto_restore_lockout(
                SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
                "a successful Reset returned the GPU after an incomplete handback");
        }
        clear_service_authoritative_state();
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
        set_message(result, resultSize, "Reset applied.");
        return true;
    }
    // A failed Reset must not replay the old profile on restart. The live
    // runtime, if retained, is tracked by the crash ownership marker.
    service_clear_restart_reapply_snapshot();
    populate_control_state(&g_serviceControlState);
    g_serviceControlStateValid = true;
    mark_service_telemetry_cache_updated("service reset");
    set_message(result, resultSize, "Reset applied %d OK, %d failed: %s", successCount, failCount, failureDetails[0] ? failureDetails : "one or more reset steps failed");
    return false;
}
