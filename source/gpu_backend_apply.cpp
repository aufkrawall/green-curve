// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#include "service_apply_severity_policy.h"
#include "gpu_backend_apply_precise_scalar.h"
#include "gpu_backend_apply_power.h"
#include "gpu_backend_reset_baseline.cpp"

#include "gpu_backend_apply_ceiling.h"
#include "gpu_backend_apply_failure.h"
#include "gpu_backend_exact_curve.h"
// What the VF table actually looks like after the batch, for post-mortems.
#include "gpu_backend_apply_diagnostics.h"
// Intent plus a fresh live curve -> the per-point control offsets to write.
#include "gpu_backend_apply_targets.h"
#include "gpu_backend_apply_scalar_shift.h"
#include "gpu_backend_apply_scalar_shift_runtime.h"
#include "gpu_backend_apply_verify.h"
// The XBAR/SYS/VIDEO half of an apply, after the core clock transaction.
#include "gpu_backend_apply_advanced.h"
// How long VF correction may run inside the apply's own time budget.
#include "apply_correction_budget_policy.h"
// The correction loop's pure decisions (planning, classification, exit order).
#include "apply_correction_policy.h"
#include "gpu_backend_apply_correction.h"
// Lock below a pre-tail point: refused before the reset, not after it.
#include "gpu_backend_apply_lock_pretail.h"
#include "gpu_backend_apply_tail_floor.h"
#include "gpu_backend_apply_authoring.h"
#include "gpu_backend_graphics_offset.h"
#include "gpu_backend_graphics_handoff.h"
#include "gpu_backend_apply_outcome.h"

static bool apply_desired_settings_service(const DesiredSettings* desired,
    bool interactive, char* result, size_t resultSize,
    bool* hardwareWriteAttemptedOut, gc_u32* outcomeSeverityOut, bool releasesCurveCeiling,
    bool outgoingOwnedFlatten, int outgoingOwnedFlattenCi, const bool* releasedPoints) {
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = false;
    // Any early return below is a refusal or a failure, so ERROR is the correct
    // starting value: a caller that forgets to look at the bool still cannot
    // read a failed apply as a clean one.  Only the tail lowers it.
    if (outcomeSeverityOut)
        *outcomeSeverityOut = (gc_u32)SERVICE_OUTCOME_SEVERITY_ERROR;
    if (!desired) {
        set_message(result, resultSize, "No desired settings");
        return false;
    }
    if (!desired_authoring_valid(desired) || !desired_authoring_runtime_ready(desired)) {
        set_message(result, resultSize, "Bound authoring replay requires destination review");
        debug_log("apply-authoring: refused before writes (destination review required)\n"); return false;
    }
    if (!apply_write_uncertainty_precheck(desired, result, resultSize)) return false;
    unsigned int precisePowerDefaultMw = 0;
    gc_u32 preciseMemSurface = 0;
    if (!apply_precise_scalar_precheck(desired, &precisePowerDefaultMw, &preciseMemSurface, result, resultSize)) return false;
    if (!apply_curve_preservation_precheck(desired, result, resultSize)) return false;
    // Every VF write below measures itself against this, so the apply cannot
    // outrun the budget its client deadline is derived from.
    const ULONGLONG applyStartTickMs = GetTickCount64();
    const ULONGLONG correctionDeadlineTickMs =
        applyStartTickMs + apply_correction_budget_ms();
    const bool inheritedFlatten = interactive && !app_is_service_process() &&
        !desired->hasLock && g_app.lockedVi >= 0 && g_app.lockedVi < g_app.numVisible &&
        (g_app.lockMode == LOCK_MODE_FLATTEN || g_app.lockMode == LOCK_MODE_NONE);
    if (!apply_clock_scalar_transition_precheck(desired, inheritedFlatten, result, resultSize))
        return false;
    if (!validate_desired_fan_settings_for_apply(desired, result, resultSize)) {
        debug_log("apply_desired_settings: fan prevalidation failed: %s\n", result && result[0] ? result : "unknown");
        return false;
    }
    // A GPU offset outside the driver-reported range must be refused before the
    // reset-before-apply path can run.  The later routing branch is far below
    // the reset, and a plan computed from invalid input could otherwise clear a
    // still-active uniform offset before the apply ultimately failed.
    if (!desired->authoring.graphicsPrecise && !curve_point_gpu_offset_request_in_range(
            desired->hasGpuOffset != 0, desired->gpuOffsetMHz,
            g_app.gpuOffsetRangeKnown, g_app.gpuClockOffsetMinMHz,
            g_app.gpuClockOffsetMaxMHz)) {
        set_message(result, resultSize,
            "GPU offset %d MHz is outside the supported range %d..%d MHz. Nothing was changed.",
            desired->gpuOffsetMHz, g_app.gpuClockOffsetMinMHz,
            g_app.gpuClockOffsetMaxMHz);
        debug_log("apply_desired_settings: REFUSED before any write -- GPU offset"
                  " %d MHz is outside the reported range %d..%d MHz\n",
            desired->gpuOffsetMHz, g_app.gpuClockOffsetMinMHz,
            g_app.gpuClockOffsetMaxMHz);
        set_last_apply_phase("apply: refused (GPU offset outside range)");
        return false;
    }
    if (!validate_advanced_clock_request(desired, result, resultSize)) return false;
    if (!apply_scalar_shift_precheck_before_writes(desired, result, resultSize)) {
        set_last_apply_phase("apply: refused (NVML shift evidence unavailable)");
        return false;
    }
    // CT-02, preflight half.  A request that EXPLICITLY names a lock point
    // this GPU's visible map cannot resolve used to have `hasLock` quietly
    // cleared halfway down this function -- after reset-to-stock had already
    // run -- and the rest of the profile was then applied as an unlocked one.
    // The user asked for a pinned or flattened profile and got an unpinned
    // overclock, reported as success.  Resolving it here, before anything is
    // written, turns that into an untouched refusal.
    //
    // Only an EXPLICIT request is validated: `hasLock` can also be inherited
    // from the stored interactive lock further down, and dropping an inherited
    // lock the current GPU cannot express is not a failure of this request.
    // The writable set is topology, not live state, so it is as valid here as
    // it is after the reset (vf_writable_point_policy.h).
    if (!apply_curve_plan_anchor_is_writable(desired, result, resultSize)) return apply_refused_as_impossible();
    // A curve request the planner can PROVE infeasible (a lock below a pre-tail
    // point, an anchor or tail beyond the offset range, a floor point) is
    // refused HERE, before the clamp or the reset-to-stock below write
    // anything (curve_feasibility_plan.h).
    if (!apply_curve_plan_precheck_before_writes(desired, result, resultSize)) {
        set_last_apply_phase("apply: refused (curve plan)");
        return apply_refused_as_impossible();
    }
    (void)nvml_ensure_ready();
    AuthoringModeledPrecheckContext modeledCtx{};
    modeledCtx.composition = CAPTURE_COMPOSITION_UNKNOWN;
    modeledCtx.pinMutationAuthorized = authoring_pin_mutation_authorized(*desired, releasesCurveCeiling);
    modeledCtx.pinAuthorityExplicit = true;
    modeledCtx.clampAvailable = g_nvml_api.setGpuLockedClocks != nullptr &&
        g_nvml_api.resetGpuLockedClocks != nullptr;
    modeledCtx.clampAvailabilityExplicit = true;
    modeledCtx.outgoingCeilingHz = (gc_i64)apply_outgoing_ceiling_mhz() * 1000000LL;
    const bool authoringComposeGraphics = desired->authoring.graphicsPrecise
        ? desired->authoring.graphicsSurface == DESIRED_GRAPHICS_VF_COMPONENT
        : apply_curve_plan_pre_write_route(desired).offsetInVfTable;
    ScalarCurveSubmissionReview scalarReview{};
    bool preWriteScalarKnownZero = false;
    if (!apply_authoring_precheck_before_writes(desired, authoringComposeGraphics,
            result, resultSize, &scalarReview, &modeledCtx, &preWriteScalarKnownZero)) return false;
#ifdef GREEN_CURVE_SERVICE_BINARY
    bool proofInvalidatedForWrite = false;
#endif
    // F-APPLY-CEILING.  Declared before the first hardware write and destroyed
    // on every exit; armed only once the OC stability proof has been
    // invalidated, because arming is itself a hardware write.
    if (desired->hasLock && desired->lockMode == LOCK_MODE_FLATTEN &&
        !vf_offset_range_supports_flatten(vf_offset_range_current())) {
        set_message(result, resultSize, "This driver's VF offset range cannot flatten the curve");
        return false;
    }
    const bool memoryMayDropFlatten = !desired->resetOcBeforeApply && !releasesCurveCeiling &&
        desired->hasMemOffset && (outgoingOwnedFlatten || g_app.lockMode == LOCK_MODE_FLATTEN) &&
        apply_plan_mem_offset_write(g_app, (int)(desired_memory_hz(*desired) / 1000));
    ApplyClockCeilingGuard clockCeiling(desired, releasesCurveCeiling,
        scalarReview.installedGuardRequired, &scalarReview.modeledCeiling, memoryMayDropFlatten);
    // Records the measured clock and the live load across the whole apply, and
    // ends with the one line the next under-load test needs: did the clamp hold.
    // Destroyed after the guard is declared, so the verdict is emitted before
    // the guard's own release/retain line -- the clamp is still whatever the
    // apply left it as while the verdict is written.
    ApplyClockWitnessScope clockWitness(clockCeiling.plan.ceilingMHz, false);
    apply_clock_witness_record("apply entry");
    bool powerTargetWrittenByReset = false;
    if (desired->resetOcBeforeApply) {
#ifdef GREEN_CURVE_SERVICE_BINARY
        if (!service_invalidate_oc_apply_proof_before_write()) {
            set_message(result, resultSize,
                "Could not invalidate the previous stability proof; no hardware write was attempted");
            return false;
        }
        // Same boundary: a crash after this write must be handed back.
        if (!service_ownership_marker_ensure_before_write()) {
            set_message(result, resultSize,
                "Could not record GPU ownership before the write; no hardware write was attempted");
            return false;
        }
        proofInvalidatedForWrite = true;
#endif
        // BEFORE the reset drops whatever was capping the clocks (a flatten
        // tail floor, an old pin) and before the settle runs the stock curve.
        clockCeiling.arm();
        // CT-01.  A required clamp that could not be installed stops the apply
        // HERE, ahead of reset_oc_before_gui_apply() -- which is the write that
        // removes the outgoing cap and hands the GPU a stock curve.  The
        // pre-fix code logged the refusal and then ran that reset anyway.
        if (clockCeiling.must_refuse_transition()) {
            clockCeiling.refusal_message(result, resultSize);
            debug_log("apply_desired_settings: REFUSED before reset-to-stock --"
                      " required transition clamp at %u MHz not installed"
                      " (armResult=%d)\n",
                clockCeiling.plan.ceilingMHz, (int)clockCeiling.armResult);
            if (clockCeiling.limitMayRemain && hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
            set_last_apply_phase("apply: refused (transition clamp unavailable)");
            return false;
        }
        if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
        if (!apply_release_graphics_handoff(*desired, scalarReview, clockCeiling, result, resultSize, hardwareWriteAttemptedOut)) return false;
        if (!reset_oc_before_gui_apply(desired, result, resultSize,
                                       &powerTargetWrittenByReset, scalarReview.outgoingSurface) ||
            !nvapi_graphics_baseline_review(*desired, scalarReview) ||
            !apply_authoring_post_reset_modeled_review(desired, authoringComposeGraphics,
                scalarReview, clockCeiling, &modeledCtx, result, resultSize))
            return apply_recover_clock_failure(clockCeiling, result, result, resultSize);
        // TDR settle after reset-to-stock: let VRM/memory controllers stabilize
        // before the new aggressive clocks (commit 4b225e1). The 1s default is
        // deliberately conservative; make it tunable so rapid profile-switching can
        // trade some of it back after GPU verification. Default preserves the exact
        // current behaviour; clamp to a sane ceiling. Lowering it is a TDR/speed
        // trade-off that MUST be validated on the real GPU under game load.
        int settleMs = g_app.configPath[0]
            ? get_config_int(g_app.configPath, "apply", "reset_settle_ms", 1000)
            : 1000;
        if (settleMs < 0) settleMs = 0;
        if (settleMs > 5000) settleMs = 5000;
        if (settleMs > 0) Sleep((DWORD)settleMs);
        debug_log("apply_desired_settings: %dms settle at stock baseline complete\n", settleMs);
        apply_clock_witness_record("post-reset settle");
    }
    clear_last_operation_details();
    build_operation_intent_summary(desired, interactive, g_lastOperationIntent, sizeof(g_lastOperationIntent));
    capture_last_operation_snapshot(g_lastOperationBeforeSnapshot, sizeof(g_lastOperationBeforeSnapshot));
    set_last_apply_phase("apply: build intent and snapshots");
    const VfBackendSpec* activeBackend = g_app.vfBackend;
    debug_log("apply_desired_settings: hasGpuOffset=%d gpuOffsetMHz=%d gpuOffsetExcludeLowCount=%d family=%s backend=%s bestGuess=%d read=%d write=%d\n",
        desired->hasGpuOffset ? 1 : 0,
        desired->gpuOffsetMHz,
        desired->gpuOffsetExcludeLowCount,
        gpu_family_name(g_app.gpuFamily),
        activeBackend && activeBackend->name ? activeBackend->name : "<none>",
        activeBackend && activeBackend->bestGuessOnly ? 1 : 0,
        activeBackend && activeBackend->readSupported ? 1 : 0,
        activeBackend && activeBackend->writeSupported ? 1 : 0);
    int successCount = 0;
    int failCount = 0;
    char failureDetails[1024] = {};
    char curveVerifySummary[512] = {};
    auto append_failure = [&](const char* fmt, ...) {
        char part[512] = {};
        va_list ap;
        va_start(ap, fmt);
        StringCchVPrintfA(part, ARRAY_COUNT(part), fmt, ap);
        va_end(ap);
        if (!part[0]) return;
        if (failureDetails[0]) {
            StringCchCatA(failureDetails, ARRAY_COUNT(failureDetails), "; ");
        }
        StringCchCatA(failureDetails, ARRAY_COUNT(failureDetails), part);
        debug_log("apply failure: %s\n", part);
    };
    bool requestHasLock = desired->hasLock && desired->lockCi >= 0 && desired->lockMHz > 0;
    bool allowInteractiveStoredLock = interactive && !app_is_service_process() && desired_authoring_is_zero(desired->authoring);
    bool hasLock = requestHasLock
        || (allowInteractiveStoredLock && g_app.lockedVi >= 0 && g_app.lockedVi < g_app.numVisible);
    LockMode lockMode = LOCK_MODE_NONE;
    if (hasLock) {
        if (desired->hasLock && desired->lockMode != LOCK_MODE_NONE) {
            lockMode = desired->lockMode;
        } else if (g_app.lockMode != LOCK_MODE_NONE) {
            lockMode = g_app.lockMode;
        } else {
            lockMode = LOCK_MODE_FLATTEN;
        }
    }
    bool hasCurveEdits = false;
    int lockCi = -1;
    int lockVi = -1;
    unsigned int lockMhz = 0;
    bool shouldApplyMemOffset = false;
    int targetMemkHz = 0;
    bool memApplied = false;
    bool powerChanged = false;
    int currentAppliedGpuOffsetMHz = current_applied_gpu_offset_mhz();
    int currentActiveGpuOffsetExcludeLowCount = current_applied_gpu_offset_excludes_low_points()
        ? g_app.appliedGpuOffsetExcludeLowCount : 0;  // the own offset's count: service_own_offset_is_on_curve()
    int targetGpuOffsetkHz = currentAppliedGpuOffsetMHz * 1000;
    bool gpuOffsetValid = true;
    bool shouldApplyGpuOffset = false;
    int desiredActiveGpuOffsetExcludeLowCount = 0;
    bool gpuPolicyViaCurveBatch = false;
    bool partialApplyRisk = false;
    int originalCurveOffsets[VF_NUM_POINTS] = {};
    gc_i64 originalCurveOffsetsHz[VF_NUM_POINTS] = {}, exactCurveTargetsHz[VF_NUM_POINTS] = {};
    bool originalCurveExact = g_app.vfOffsetsHzValid;
    int originalCurveFreqkHz[VF_NUM_POINTS] = {};
    gc_i64 originalCurveFreqHz[VF_NUM_POINTS] = {};
    bool originalCurveFrequencyExact = g_app.vfFrequenciesHzValid;
    unsigned int originalCurveVoltUv[VF_NUM_POINTS] = {};
    bool originalCurvePopulated[VF_NUM_POINTS] = {};
    int targetCurveOffsets[VF_NUM_POINTS] = {};
    bool targetCurveMask[VF_NUM_POINTS] = {};
    bool lockedTailMask[VF_NUM_POINTS] = {};
    bool explicitCurveMask[VF_NUM_POINTS] = {};
    bool haveNonZeroCurveOffsets = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        originalCurveOffsets[ci] = g_app.freqOffsets[ci];
        originalCurveOffsetsHz[ci] = g_app.freqOffsetsHz[ci];
        originalCurveExact = g_app.vfOffsetsHzValid;
        originalCurveFreqkHz[ci] = (int)g_app.curve[ci].freq_kHz;
        originalCurveFreqHz[ci] = g_app.curveFrequencyHz[ci];
        originalCurveFrequencyExact = g_app.vfFrequenciesHzValid;
        originalCurveVoltUv[ci] = g_app.curve[ci].volt_uV;
        originalCurvePopulated[ci] = g_app.curve[ci].freq_kHz > 0;
        if (originalCurvePopulated[ci] && curve_control_nonzero(originalCurveOffsets[ci], originalCurveExact, originalCurveOffsetsHz[ci])) haveNonZeroCurveOffsets = true;
        if (desired_curve_point_present(desired, ci)) {
            hasCurveEdits = true;
            // EXPLICIT means "the user typed this absolute MHz", which is what
            // earns a point the right to fail an apply on its absolute readback.
            // A point the request marks as offset-derived did not come from the
            // user in absolute form -- it is a stock base plus this request's own
            // offset component, and the base it was projected from is not the
            // base the driver reports now.  Those points keep offset authority
            // and are verified as offsets.  Per point: one request mixes both.
            explicitCurveMask[ci] = desired_curve_point_kind(desired, ci) == DESIRED_CURVE_ABSOLUTE;
        }
    }
    // After reset-before-apply, the live curve base frequencies may have shifted
    // (e.g. due to temperature-dependent boost). Refresh the originals so that
    // subsequent offset computations use post-reset base frequencies rather than
    // stale pre-reset values. Otherwise points that should stay at their base
    // frequency end up at the wrong MHz because the computed offset targets the
    // old base frequency.
    if (desired->resetOcBeforeApply) {
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            originalCurveOffsets[ci] = g_app.freqOffsets[ci];
            originalCurveOffsetsHz[ci] = g_app.freqOffsetsHz[ci];
            originalCurveExact = g_app.vfOffsetsHzValid;
            originalCurveFreqkHz[ci] = (int)g_app.curve[ci].freq_kHz;
            originalCurveFreqHz[ci] = g_app.curveFrequencyHz[ci];
            originalCurveFrequencyExact = g_app.vfFrequenciesHzValid;
            originalCurveVoltUv[ci] = g_app.curve[ci].volt_uV;
            originalCurvePopulated[ci] = g_app.curve[ci].freq_kHz > 0;
        }
        debug_log("refresh originals after reset-before-apply: point 75 freq=%d kHz offset=%d\n",
            originalCurveFreqkHz[75],
            originalCurveOffsets[75]);
    }
    if (hasLock) {
        if (desired->hasLock && desired->lockCi >= 0 && desired->lockCi < VF_NUM_POINTS && desired->lockMHz > 0) {
            lockCi = desired->lockCi;
            lockMhz = desired->lockMHz;
        } else if (g_app.lockedCi >= 0 && g_app.lockedCi < VF_NUM_POINTS && g_app.lockedFreq > 0) {
            lockCi = g_app.lockedCi;
        } else {
            lockCi = g_app.visibleMap[g_app.lockedVi];
        }
        for (int vi = 0; vi < g_app.numVisible; vi++) {
            if (g_app.visibleMap[vi] == lockCi) {
                lockVi = vi;
                break;
            }
        }
        if (lockVi < 0) {
            // CT-02.  Clearing `hasLock` alone left `lockMode` at FLATTEN or
            // HARD, and the release branch near the end of this function keys
            // off lockMode, not hasLock.  A FLATTEN whose anchor could not be
            // resolved therefore took the "release the locked-clock domain"
            // path and adopted the transition clamp as released -- over a
            // curve the selective offset had already raised -- while the
            // retain() fall-through that was supposed to catch exactly this
            // case became unreachable, because adopt() had already run.
            // The lock mode goes with the lock.
            debug_log("apply: requested lock point ci=%d is not in this GPU's"
                      " visible map; dropping the lock AND its mode (%s -> NONE)"
                      " so the release branch cannot claim a domain this apply"
                      " no longer owns\n",
                lockCi, lock_mode_name(lockMode));
            hasLock = false;
            lockMode = LOCK_MODE_NONE;
            lockMhz = 0;
        } else {
            if (lockMhz == 0) {
                // Interactive stored lock: resolve a provenance anchor over
                // today's base only on the VF-table GPU-offset route.
                const int anchorExclude = (desired->hasGpuOffset &&
                    desired->gpuOffsetExcludeLowCount > 0 && desired->gpuOffsetMHz != 0)
                    ? desired->gpuOffsetExcludeLowCount : 0;
                const bool anchorOffsetInVfTable = curve_point_apply_uses_vf_table_offset(
                    vf_curve_global_gpu_offset_supported(), desired->hasGpuOffset != 0,
                    desired->gpuOffsetMHz, anchorExclude, currentAppliedGpuOffsetMHz,
                    currentActiveGpuOffsetExcludeLowCount);
                const long long anchorComponentKHz = (long long)gpu_offset_component_mhz_for_point(
                    lockCi, desired->gpuOffsetMHz, anchorExclude) * 1000;
                long long anchorKHz = curve_point_stored_lock_anchor_khz(
                    desired->hasCurvePoint[lockCi] != 0,
                    desired->curvePointFromGpuOffset[lockCi] != 0,
                    desired->curvePointMHz[lockCi], g_app.curve[lockCi].freq_kHz,
                    g_app.freqOffsets[lockCi], anchorComponentKHz,
                    anchorOffsetInVfTable);
                if (anchorKHz > UINT_MAX) anchorKHz = UINT_MAX;
                lockMhz = displayed_curve_mhz((unsigned int)anchorKHz);
                debug_log("apply: stored lock anchor ci=%d -> %u MHz (requested=%d fromOffset=%d"
                          " storedMHz=%u live=%u kHz offset=%d kHz component=%lld kHz vfTableOffset=%d)\n",
                    lockCi, lockMhz, desired->hasCurvePoint[lockCi] ? 1 : 0,
                    desired->curvePointFromGpuOffset[lockCi] ? 1 : 0,
                    desired->curvePointMHz[lockCi], g_app.curve[lockCi].freq_kHz,
                    g_app.freqOffsets[lockCi], anchorComponentKHz,
                    anchorOffsetInVfTable ? 1 : 0);
            }
            // Topology, not the editor list: every populated graphics point
            // at or above the anchor (the listed set is a suffix of it, so the
            // two agree whenever the anchor itself is listed).
            for (int ci = lockCi; ci < VF_NUM_POINTS; ci++) {
                if (g_app.curve[ci].freq_kHz != 0) lockedTailMask[ci] = true;
            }
        }
    }
    if (desired->hasMemOffset) {
        targetMemkHz = desired->memOffsetPrecise ? (int)(desired->memOffsetHz / 1000)
            : mem_driver_khz_from_display_mhz(desired->memOffsetMHz);
        shouldApplyMemOffset = apply_plan_mem_offset_write(g_app, targetMemkHz);
        if (g_app.memOffsetRangeKnown &&
            (desired->memOffsetMHz < g_app.memClockOffsetMinMHz || desired->memOffsetMHz > g_app.memClockOffsetMaxMHz)) {
            // F-DOM-1: intentionally NOT gated. NVIDIA's reported memory-offset
            // range is frequently conservative and the driver itself clamps or
            // rejects values it cannot honor, so we apply outside the reported
            // range by design (already absolute-bounded to +/-3000 MHz at the IPC
            // boundary). Logged explicitly so an auditor sees this is deliberate.
            debug_log("mem offset %d MHz is outside the driver-reported range %d..%d MHz; applying anyway by design (reported memory range is often conservative; the driver clamps/rejects unsupported values)\n",
                desired->memOffsetMHz, g_app.memClockOffsetMinMHz, g_app.memClockOffsetMaxMHz);
        }
    }
    CurveOffsetRoutingPlan offsetRouting = curve_point_plan_gpu_offset_routing(
        vf_curve_global_gpu_offset_supported(), desired->hasGpuOffset != 0,
        desired->gpuOffsetMHz, desired->gpuOffsetExcludeLowCount,
        currentAppliedGpuOffsetMHz, currentActiveGpuOffsetExcludeLowCount);
    offsetRouting = windows_graphics_offset_route(*desired, offsetRouting);
    if (desired->hasGpuOffset) {
        if (desired->authoring.graphicsPrecise || curve_point_gpu_offset_request_in_range(
                true, desired->gpuOffsetMHz, g_app.gpuOffsetRangeKnown,
                g_app.gpuClockOffsetMinMHz, g_app.gpuClockOffsetMaxMHz)) {
            desiredActiveGpuOffsetExcludeLowCount = offsetRouting.activeDesiredExcludeLowCount;
            targetGpuOffsetkHz = desired->gpuOffsetMHz * 1000;
            shouldApplyGpuOffset = offsetRouting.shouldApplyGpuOffset;
            gpuPolicyViaCurveBatch = offsetRouting.gpuPolicyViaCurveBatch;
            debug_log("desired gpu offset mhz=%d current=%d shouldApply=%d viaCurve=%d desiredSelective=%d currentSelective=%d\n",
                desired->gpuOffsetMHz,
                currentAppliedGpuOffsetMHz,
                shouldApplyGpuOffset ? 1 : 0,
                gpuPolicyViaCurveBatch ? 1 : 0,
                desiredActiveGpuOffsetExcludeLowCount,
                currentActiveGpuOffsetExcludeLowCount);
        } else {
            // The preflight at the top of the apply normally makes this
            // unreachable.  Keep the defense and, crucially, make the routing
            // plan a no-op if live range state changed while the apply ran.
            gpuOffsetValid = false;
            offsetRouting = CurveOffsetRoutingPlan{};
            debug_log("desired gpu offset mhz=%d rejected by range %d..%d after preflight\n",
                desired->gpuOffsetMHz, g_app.gpuClockOffsetMinMHz, g_app.gpuClockOffsetMaxMHz);
        }
    }
    const bool offsetInVfTable = desired->authoring.graphicsPrecise
        ? desired->authoring.graphicsSurface == DESIRED_GRAPHICS_VF_COMPONENT : curve_point_apply_uses_vf_table_offset(
        vf_curve_global_gpu_offset_supported(), desired->hasGpuOffset != 0,
        desired->gpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount,
        currentAppliedGpuOffsetMHz, currentActiveGpuOffsetExcludeLowCount);
    if (!gpuOffsetValid) {
        failCount++;
        partialApplyRisk = true;
        append_failure("GPU offset %d MHz is outside the supported range %d..%d MHz",
            desired->gpuOffsetMHz, g_app.gpuClockOffsetMinMHz, g_app.gpuClockOffsetMaxMHz);
    }
    if (gpuOffsetValid && ((hasLock && lockMhz > 0) || hasCurveEdits)) {
        // Backstop for apply_curve_plan_precheck_before_writes(): the full plan
        // over the apply's own originals.  After a reset those are the stock
        // curve (a verified transaction baseline), so an estimate the precheck
        // had to leave open is decided here, and a stock base that moved a bin
        // between the two reads is caught.  Without a reset it is still ahead
        // of the first write; after one it is not, and the refusal must take
        // the recovery path instead of leaving the GPU on the stock curve under
        // the transition clamp.
        DesiredSettings resolved = *desired;
        resolved.hasLock = hasLock && lockMhz > 0;
        resolved.lockCi = resolved.hasLock ? lockCi : -1;
        resolved.lockMHz = resolved.hasLock ? lockMhz : 0;
        resolved.lockMode = resolved.hasLock ? lockMode : LOCK_MODE_NONE;
        // After a reset the originals are the stock curve; without one they
        // still carry the live profile's shape (see the precheck).
        const ApplyLockPretailProvenance pretailProvenance =
            apply_lock_pretail_provenance_mode(offsetInVfTable,
                                               desired->resetOcBeforeApply != 0);
        const CurvePlanResult plan = apply_curve_plan_backstop(&resolved,
            resolved.lockMode, originalCurvePopulated, originalCurveFreqkHz,
            originalCurveOffsets, originalCurveVoltUv, pretailProvenance,
            desired->hasGpuOffset ? desiredActiveGpuOffsetExcludeLowCount : 0,
            originalCurveFrequencyExact && originalCurveExact ? originalCurveFreqHz : nullptr,
            originalCurveFrequencyExact && originalCurveExact ? originalCurveOffsetsHz : nullptr,
            desired->hasGpuOffset ? currentAppliedGpuOffsetMHz - desired->gpuOffsetMHz : 0);
        if (plan.disposition == CURVE_PLAN_REFUSED) {
            char refusal[512] = {};
            curve_plan_format_message(plan, !desired->resetOcBeforeApply,
                refusal, sizeof(refusal));
            debug_log("curve-plan: refused %s: lockCi=%d lockMHz=%u desiredGpu=%d exclude=%d"
                      " provenance=%s\n",
                desired->resetOcBeforeApply ? "AFTER the reset-to-stock (recovering)"
                                            : "before writes",
                lockCi, lockMhz,
                desired->hasGpuOffset ? desired->gpuOffsetMHz : currentAppliedGpuOffsetMHz,
                desired->hasGpuOffset ? desiredActiveGpuOffsetExcludeLowCount : currentActiveGpuOffsetExcludeLowCount,
                apply_lock_pretail_provenance_name(pretailProvenance));
            if (desired->resetOcBeforeApply)
                return apply_recover_clock_failure(clockCeiling, refusal, result, resultSize);
            set_message(result, resultSize, "%s", refusal);
            return false;
        }
    }
    // All validation that can reject the request without touching hardware is
    // complete.  From this point, any failing result is conservatively treated
    // as a real write attempt so automatic restoration is latched off.
#ifdef GREEN_CURVE_SERVICE_BINARY
    if (!proofInvalidatedForWrite &&
        !service_invalidate_oc_apply_proof_before_write()) {
        set_message(result, resultSize,
            "Could not invalidate the previous stability proof; no hardware write was attempted");
        return false;
    }
    if (!proofInvalidatedForWrite &&
        !service_ownership_marker_ensure_before_write()) {
        set_message(result, resultSize,
            "Could not record GPU ownership before the write; no hardware write was attempted");
        return false;
    }
#endif
    // Second arm site: a request without reset-to-stock reaches its first
    // clock-affecting write here.  Idempotent when the reset path already armed.
    clockCeiling.arm();
    // Same CT-01 refusal as the reset path, for the request shapes that reach
    // their first clock write without a reset-to-stock.
    if (clockCeiling.must_refuse_transition()) {
        clockCeiling.refusal_message(result, resultSize);
        debug_log("apply_desired_settings: REFUSED before the first clock write --"
                  " required transition clamp at %u MHz not installed"
                  " (armResult=%d)\n",
            clockCeiling.plan.ceilingMHz, (int)clockCeiling.armResult);
        if (clockCeiling.limitMayRemain && hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
        set_last_apply_phase("apply: refused (transition clamp unavailable)");
        return false;
    }
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
    if (!apply_release_graphics_handoff(*desired, scalarReview, clockCeiling, result, resultSize, hardwareWriteAttemptedOut)) return false;
    if (!apply_handoff_curve_snapshot(scalarReview))
        return apply_recover_clock_failure(clockCeiling, "Fresh curve readback after graphics handoff failed", result, resultSize);
    bool gpuApplied = scalarReview.outgoingReleased;
    bool wroteIncomingGpuScalar = false;
    // The NVML-free sample for measuring what the NVML write below does to each
    // point (curve_point_scalar_shift_measurable()).  Trusted only right after
    // a reset that owned the GPU-offset domain: that reset forced the NVML
    // offset to 0 and re-read the curve settled, so these originals are stock.
    const auto preScalar = apply_scalar_shift_submission_snapshot(scalarReview.outgoingReleased,
        originalCurveFreqkHz, originalCurveOffsets, originalCurveVoltUv, g_app.curve, g_app.freqOffsets);
    const bool scalarBeforeKnownZero = desired->resetOcBeforeApply && desired->hasGpuOffset &&
        g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz == 0;
    // Clear positive-only live VF offsets before a positive scalar write.
    if (gpuOffsetValid && shouldApplyGpuOffset) {
        if (!apply_clear_positive_vf_before_scalar(desired, shouldApplyGpuOffset, targetGpuOffsetkHz, originalCurvePopulated, originalCurveOffsets, &currentAppliedGpuOffsetMHz, &currentActiveGpuOffsetExcludeLowCount, hardwareWriteAttemptedOut, &gpuApplied, result, resultSize)) return apply_recover_clock_failure(clockCeiling, result, result, resultSize);
        bool pointsLowered = false;
        bool ownHoldMask[VF_NUM_POINTS] = {};
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
            ownHoldMask[ci] = explicitCurveMask[ci] || desired->curvePointCaptured[ci] != 0;
        if (!apply_lower_points_before_named_rise(desired, lockedTailMask, clockCeiling.armed, &pointsLowered) ||
            !apply_hold_own_points_before_rise(desired, lockedTailMask, ownHoldMask, hasLock, lockMode, lockMhz,
                targetGpuOffsetkHz, clockCeiling.armed, &pointsLowered))
            return apply_recover_clock_failure(clockCeiling, "Curve points could not be taken down before the GPU offset", result, resultSize);
        bool heldForCurveBatch[VF_NUM_POINTS] = {};
        if (vf_curve_global_gpu_offset_supported()) {
            for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
                heldForCurveBatch[ci] = lockedTailMask[ci] || explicitCurveMask[ci] ||
                    desired_curve_point_present(desired, ci);
        }
        set_last_apply_phase("apply: dedicated GPU offset write");
        if (desired_named_graphics_surface(*desired)
            ? nvapi_set_gpu_offset_precise_checked(desired_graphics_hz(*desired), desired_named_graphics_surface(*desired),
                false, &scalarReview)
            : nvapi_set_gpu_offset(targetGpuOffsetkHz, false,
                vf_curve_global_gpu_offset_supported() ? heldForCurveBatch : nullptr)) {
            successCount++;
            gpuApplied = true;
            wroteIncomingGpuScalar = true;
            g_app.appliedGpuOffsetMHz = desired->gpuOffsetMHz;
            g_app.appliedGpuOffsetExcludeLowCount = 0;
            g_app.lastApplyUsedGpuOffset = true;
            bool settledOffsetsOk = false;
            if (!read_live_curve_snapshot_settled(6, 25, &settledOffsetsOk) || !settledOffsetsOk) {
                return apply_recover_clock_failure(clockCeiling, "Fresh curve readback failed", result, resultSize);
            }
        } else {
            if (scalarReview.refusedWithoutWrite && !desired->resetOcBeforeApply && !pointsLowered)
                return apply_authoring_scalar_review_refusal(clockCeiling, result, resultSize, hardwareWriteAttemptedOut);
            failCount++;
            partialApplyRisk = true;
            append_failure("GPU offset %d MHz was not accepted by the driver", desired->gpuOffsetMHz);
            return apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);
        }
    }
    // Refresh cached originals after GPU offset so subsequent curve computations
    // use the post-offset state
    if (gpuApplied) {
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            originalCurveOffsets[ci] = g_app.freqOffsets[ci];
            originalCurveOffsetsHz[ci] = g_app.freqOffsetsHz[ci];
            originalCurveExact = g_app.vfOffsetsHzValid;
            originalCurveFreqkHz[ci] = (int)g_app.curve[ci].freq_kHz;
            originalCurveFreqHz[ci] = g_app.curveFrequencyHz[ci];
            originalCurveFrequencyExact = g_app.vfFrequenciesHzValid;
            originalCurveVoltUv[ci] = g_app.curve[ci].volt_uV;
            originalCurvePopulated[ci] = g_app.curve[ci].freq_kHz > 0;
        }
    }
    // When transitioning from a uniform offset into a curve-batch offset
    // (Blackwell uniform<->selective, or pre-Blackwell uniform->selective),
    // zero the prior uniform offset first so the VF batch writes from a clean
    // baseline without compounding a live scalar offset.
    if (offsetRouting.zeroPriorScalarBeforeCurveBatch && !scalarReview.outgoingReleased) {
        set_last_apply_phase("apply: zero prior GPU offset");
        debug_log("selective offset: zeroing prior offset %d MHz before transition\n", currentAppliedGpuOffsetMHz);
        bool writtenAgain[VF_NUM_POINTS] = {};
        apply_points_set_after_offset(desired, lockedTailMask, desiredActiveGpuOffsetExcludeLowCount, writtenAgain);
        if (nvapi_set_gpu_offset(0, false, writtenAgain)) {
            currentAppliedGpuOffsetMHz = 0; currentActiveGpuOffsetExcludeLowCount = 0;
            g_app.appliedGpuOffsetMHz = 0;
            g_app.appliedGpuOffsetExcludeLowCount = 0;
            for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                originalCurveOffsets[ci] = g_app.freqOffsets[ci];
                originalCurveOffsetsHz[ci] = g_app.freqOffsetsHz[ci];
                originalCurveExact = g_app.vfOffsetsHzValid;
                originalCurveFreqkHz[ci] = (int)g_app.curve[ci].freq_kHz;
                originalCurveFreqHz[ci] = g_app.curveFrequencyHz[ci];
                originalCurveFrequencyExact = g_app.vfFrequenciesHzValid;
                originalCurveVoltUv[ci] = g_app.curve[ci].volt_uV;
            }
        } else {
            return apply_recover_clock_failure(clockCeiling,
                "Selective offset could not clear the previous offset", result, resultSize);
        }
    }
    bool preserveCurveAcrossMem = shouldApplyMemOffset && (haveNonZeroCurveOffsets || gpuApplied);
    bool userCurveRequest = hasCurveEdits || hasLock;
    const bool authoringCurveWrite = curve_authoring_needs_exact_targets(desired);
    const bool authoringComposed = desired->authoring.graphicsPrecise
        ? desired->authoring.graphicsSurface == DESIRED_GRAPHICS_VF_COMPONENT
        : gpuOffsetValid && offsetInVfTable;  // match precheck route; never double-apply scalar and curve
    if (apply_legacy_scalar_replaces_curve_offsets(desired, hasCurveEdits, hasLock, haveNonZeroCurveOffsets)) outgoingOwnedFlattenCi = 0; bool curveRequest = userCurveRequest || gpuPolicyViaCurveBatch || authoringCurveWrite || (outgoingOwnedFlattenCi >= 0 && !desired->resetOcBeforeApply && desired->hasGpuOffset && !desired_named_graphics_surface(*desired));
    apply_format_curve_request_plan(desired, currentAppliedGpuOffsetMHz, gpuOffsetValid,
        shouldApplyGpuOffset, gpuPolicyViaCurveBatch, desiredActiveGpuOffsetExcludeLowCount,
        currentActiveGpuOffsetExcludeLowCount, shouldApplyMemOffset, userCurveRequest, curveRequest,
        hasLock, lockCi, lockMhz, preserveCurveAcrossMem, explicitCurveMask, lockedTailMask);
    // NVML/VF composition is not assumed: on the separate NVML route a
    // provenance point's component is reduced by what this apply's NVML write
    // measurably did to that point (curve_point_offset_policy.h).
    int provenanceScalarShiftKHz[VF_NUM_POINTS] = {};
    bool provenanceShiftMeasured = false;
    if (!apply_resolve_provenance_scalar_shift(desired,
        offsetInVfTable, gpuApplied, scalarBeforeKnownZero, targetGpuOffsetkHz,
        preScalar.freqKHz, preScalar.offsetsKHz, preScalar.voltageUv,
        originalCurveFreqkHz, originalCurveOffsets, originalCurveVoltUv,
        lockedTailMask, provenanceScalarShiftKHz, &provenanceShiftMeasured))
        return apply_recover_clock_failure(clockCeiling,
            "The GPU-offset measurement no longer matches the curve", result, resultSize);
    debug_log("curve targets: offsetContract=%s vfTableOffset=%d gpuApplied=%d"
              " current=%d MHz requested=%d MHz exclude=%d viaCurve=%d\n",
        provenanceShiftMeasured ? "component-minus-measured-nvml-shift" : "full-component",
        offsetInVfTable ? 1 : 0,
        gpuApplied ? 1 : 0, currentAppliedGpuOffsetMHz,
        desired->hasGpuOffset ? desired->gpuOffsetMHz : 0,
        desiredActiveGpuOffsetExcludeLowCount, gpuPolicyViaCurveBatch ? 1 : 0);
    CurveAuthoringTargets authoringTargets;
    const VfControlWritePolicy authoringWritePolicy = clockCeiling.armed ? VF_WRITE_EXISTING_STRATEGY : VF_WRITE_SINGLE_BATCH;
    if (authoringCurveWrite) {
        VFCurvePoint originalCurve[VF_NUM_POINTS]{};
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
            originalCurve[ci] = {(unsigned int)originalCurveFreqkHz[ci], originalCurveVoltUv[ci]};
        char detail[256]{};
        if (!apply_build_authoring_curve_targets(*desired, lockMode, authoringComposed, preserveCurveAcrossMem,
                originalCurve, originalCurveOffsets,
                originalCurveFrequencyExact && originalCurveExact ? originalCurveFreqHz : nullptr,
                originalCurveFrequencyExact && originalCurveExact ? originalCurveOffsetsHz : nullptr,
                apply_authoring_curve_evidence(g_app.vfFloorBinding.floor,
                    desired->resetOcBeforeApply != 0, preWriteScalarKnownZero, gpuApplied,
                    wroteIncomingGpuScalar, originalCurve, originalCurveOffsets,
                    originalCurveExact ? originalCurveOffsetsHz : nullptr),
                nullptr, authoringTargets, detail, sizeof(detail)))
            return apply_recover_clock_failure(clockCeiling, detail, result, resultSize);
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            targetCurveMask[ci] = authoringTargets.mask[ci];
            targetCurveOffsets[ci] = (int)(authoringTargets.offsetHz[ci] / 1000);
            exactCurveTargetsHz[ci] = authoringTargets.offsetHz[ci];
        }
    } else {
        CurveTargetBuildFailure targetBuildFailure = {};
        if (!apply_build_curve_targets(desired, curveRequest, preserveCurveAcrossMem,
            hasLock, lockMode, lockCi, lockMhz, gpuPolicyViaCurveBatch,
            desiredActiveGpuOffsetExcludeLowCount, currentAppliedGpuOffsetMHz,
            currentActiveGpuOffsetExcludeLowCount, originalCurvePopulated,
            originalCurveOffsets, originalCurveFreqkHz, lockedTailMask,
            targetCurveOffsets, targetCurveMask, offsetRouting.curveBatchGpuOffsetMHz,
            provenanceShiftMeasured ? provenanceScalarShiftKHz : nullptr,
            &targetBuildFailure, outgoingOwnedFlattenCi)) {
            char targetDetail[512] = {};
            apply_format_curve_target_build_failure(targetBuildFailure, originalCurveVoltUv,
                targetDetail, sizeof(targetDetail));
            return apply_recover_clock_failure(clockCeiling, targetDetail, result, resultSize);
        }
    }
    if (!authoringCurveWrite && curveRequest) apply_release_own_floor_offsets(desired, originalCurvePopulated, originalCurveOffsets, targetCurveOffsets, targetCurveMask);
    bool exactCurveWrite = preserveCurveAcrossMem || authoringCurveWrite;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (desired->curvePointCaptured[ci] && (!releasedPoints || !releasedPoints[ci]))
            exactCurveWrite = true;
        if (preserveCurveAcrossMem && !(g_app.vfMask[ci / 8] & (1u << (ci % 8))) &&
            !desired_curve_point_present(desired, ci) && !lockedTailMask[ci]) targetCurveMask[ci] = false;
    }
    if (!authoringCurveWrite && exactCurveWrite && (!curve_preservation_targets(*desired, targetCurveMask, lockedTailMask,
        targetCurveOffsets, originalCurveOffsets, originalCurveOffsetsHz, originalCurveExact, exactCurveTargetsHz) ||
        !curve_exact_targets_representable(g_app.vfBackend, vf_offset_range_current(), targetCurveMask, exactCurveTargetsHz, nullptr)))
        return apply_recover_clock_failure(clockCeiling, "Exact VF preservation targets cannot be represented", result, resultSize);
    if (desired->hasMemOffset) {
        if (shouldApplyMemOffset) {
            set_last_apply_phase("apply: memory offset write");
            debug_log("apply mem offset: display=%d MHz driver_kHz=%d nvml_mhz=%d\n",
                desired->memOffsetMHz,
                targetMemkHz,
                targetMemkHz / 500);
            if (desired->memOffsetPrecise ? nvapi_set_mem_offset_precise(targetMemkHz, false, preciseMemSurface)
                    : nvapi_set_mem_offset(targetMemkHz)) {
                successCount++;
                memApplied = true;
                debug_log("apply mem offset: accepted by driver\n");
            } else {
                failCount++;
                partialApplyRisk = true;
                append_failure("Memory offset %d MHz was not accepted by the driver", desired->memOffsetMHz);
                return apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);
            }
        } else {
            debug_log("apply mem offset: skipped (current already matches target %d kHz)\n", targetMemkHz);
        }
    }
    bool curveBatchOk = true;
    bool curveBatchNeeded = false;
    bool curveTouched = gpuApplied;
    // CT-02.  Transaction state, not batch-local state.  This used to be
    // declared inside the curve-write block, so it had gone out of scope by
    // the time the locked-clock release ran -- which is a large part of why
    // that release could not consult it and instead keyed off the lock mode
    // alone.  It starts true because a request that writes no curve has no
    // unverified curve to worry about; `curveTouched` is what distinguishes
    // the two cases at the release site.
    bool curveRequestOk = true;
    int selectiveOffsetApplied = 0;
    int selectiveOffsetFailed = 0;
    int flattenApplied = 0;
    int flattenFailed = 0;
    int userBoostApplied = 0;
    int userBoostFailed = 0;
    // CT-06.  Points the hardware put ABOVE what the request asked for.  They
    // are counted separately from selectiveOffsetFailed because the shortcut
    // in verify_curve_request() -- "most points matched, call it verified" --
    // is a legitimate tolerance for points that came up SHORT and must never
    // apply to points that came up OVER.

    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (targetCurveMask[ci]) {
            curveBatchNeeded = true;
            break;
        }
    }
    if ((gpuPolicyViaCurveBatch || hasLock) && curveBatchNeeded) {
        int boostPoints = 0, flattenPoints = 0;
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            if (!targetCurveMask[ci]) continue;
            if (hasLock && lockedTailMask[ci]) flattenPoints++;
            else boostPoints++;
        }
        debug_log("curve strategy: selective=%+d MHz%s boostRegionPoints=%d flattenTarget=%u MHz flattenRegionPoints=%d lockCi=%d lockMode=%s%s\n",
            gpuPolicyViaCurveBatch ? desired->gpuOffsetMHz : 0,
            desiredActiveGpuOffsetExcludeLowCount > 0 ? " excl<N" : "",
            boostPoints,
            (hasLock && lockMhz > 0) ? lockMhz : 0,
            flattenPoints,
            hasLock ? lockCi : -1,
            lock_mode_name(lockMode),
            (gpuPolicyViaCurveBatch && hasLock) ? " boost-via-selective" : "");
    }
    if (curveBatchNeeded && (curveRequest || memApplied)) {
        set_last_apply_phase("apply: VF curve batch write");
        curveTouched = true;
        int batchedCount = 0;
        int batchedMinCi = -1;
        int batchedMaxCi = -1;
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            if (!targetCurveMask[ci]) continue;
            batchedCount++;
            if (batchedMinCi < 0) batchedMinCi = ci;
            batchedMaxCi = ci;
        }
        // Warn about unusually large offsets, but only refuse values beyond the
        // driver-reported VF offset range. The former fixed 600 MHz cutoff was
        // too conservative for cold-boot baselines where a valid locked profile
        // can need larger transition-point deltas.
        int highOffsetWarnings = 0;
        int hardLimitOffsets = 0;
        int maxAbsOffsetKHz = 0;
        int maxAbsOffsetCi = -1;
        int firstHighOffsetCi = -1;
        int firstHighOffsetKHz = 0;
        // CT-03.  ONE range, from vf_offset_range_policy.h, shared with the
        // FLATTEN tail floor above and the write clamp below.  This site used
        // to carry its own 500,000 kHz fallback while the floor used
        // -1,000,000 kHz, so on any board whose range could not be probed the
        // planner generated a floor that this check then refused.
        const VfOffsetRange offsetRange = vf_offset_range_current();
        const int rangeMinKHz = offsetRange.minKHz;
        const int rangeMaxKHz = offsetRange.maxKHz;
        const bool rangeKnown = offsetRange.known;
        const int hardLimitKHz = vf_offset_range_hard_limit_khz(offsetRange);
        for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
            if (!targetCurveMask[ci]) continue;
            int absOffsetKHz = abs(targetCurveOffsets[ci]);
            if (absOffsetKHz > maxAbsOffsetKHz) {
                maxAbsOffsetKHz = absOffsetKHz;
                maxAbsOffsetCi = ci;
            }
            if (absOffsetKHz > 600000) { // > 600 MHz
                highOffsetWarnings++;
                if (firstHighOffsetCi < 0) {
                    firstHighOffsetCi = ci;
                    firstHighOffsetKHz = targetCurveOffsets[ci];
                }
            }
            if (absOffsetKHz > hardLimitKHz) {
                hardLimitOffsets++;
                debug_log("apply curve batch: refusing point %d target offset %d kHz beyond hard range limit %d kHz\n",
                    ci,
                    targetCurveOffsets[ci],
                    hardLimitKHz);
            }
        }
        char curveVerifyDetail[512] = {};
        if (hardLimitOffsets > 0) {
            set_last_apply_phase("apply: VF curve batch refused out-of-range offsets");
            debug_log("apply curve batch: refused %d point(s) beyond hard range limit %d kHz"
                      " (range %d..%d known=%d)\n",
                hardLimitOffsets, hardLimitKHz, rangeMinKHz, rangeMaxKHz,
                rangeKnown ? 1 : 0);
            curveBatchOk = false;
            curveRequestOk = false;
            // CT-03.  This branch used to set the two flags and stop.  The
            // curve domain's only failCount++ / append_failure() lives in the
            // sibling branch below, so an apply that refused its ENTIRE VF
            // batch returned failCount == 0 -- success -- released the
            // transition clamp, and told the user a profile was applied that
            // had never reached the GPU.  A refused batch is a failed required
            // domain and is routed through exactly the same accounting as a
            // driver rejection.
            failCount++;
            partialApplyRisk = true;
            set_message(curveVerifyDetail, sizeof(curveVerifyDetail),
                "Refused VF curve batch because %d point(s) exceeded the driver VF offset range (%d..%d kHz)",
                hardLimitOffsets, rangeMinKHz, rangeMaxKHz);
            append_failure("%s", curveVerifyDetail);
        } else {
            if (highOffsetWarnings > 0) {
                debug_log("apply curve batch: high offset warning summary count=%d firstPoint=%d firstOffset=%d maxAbsPoint=%d maxAbs=%d driverRange=%d..%d known=%d\n",
                    highOffsetWarnings,
                    firstHighOffsetCi,
                    firstHighOffsetKHz,
                    maxAbsOffsetCi,
                    maxAbsOffsetKHz,
                    rangeMinKHz,
                    rangeMaxKHz,
                    rangeKnown ? 1 : 0);
            }
            debug_log("apply curve batch: points=%d range=%d..%d passes=%d offsetRange=%d..%d known=%d highWarnings=%d maxAbsPoint=%d maxAbs=%d\n",
                batchedCount,
                batchedMinCi,
                batchedMaxCi,
                hasLock ? 3 : 2,
                rangeMinKHz,
                rangeMaxKHz,
                rangeKnown ? 1 : 0,
                highOffsetWarnings,
                maxAbsOffsetCi,
                maxAbsOffsetKHz);
            if (exactCurveWrite) curveBatchOk = apply_curve_offsets_exact_hz(exactCurveTargetsHz, targetCurveMask,
                hasLock ? 3 : 2, correctionDeadlineTickMs, originalCurveVoltUv,
                authoringCurveWrite ? authoringWritePolicy : VF_WRITE_EXISTING_STRATEGY);
            else curveBatchOk = apply_curve_offsets_verified(targetCurveOffsets, targetCurveMask, hasLock ? 3 : 2,
                correctionDeadlineTickMs);
            // THE critical sample. The curve is now at its new (raised) shape and
            // the final lock step has not run; this is the exact instant that was
            // uncapped before F-APPLY-CEILING, and the 2026-09-13 TDR landed
            // roughly a second into it. The settle loop below samples the rest of
            // the window; this catches its leading edge.
            apply_clock_witness_record("post-curve-batch (pre-lock)");
            bool settledOffsetsOk = false;
            if (!read_live_curve_snapshot_settled(6, 25, &settledOffsetsOk) || !settledOffsetsOk) {
                return apply_recover_clock_failure(clockCeiling, "Fresh curve readback failed", result, resultSize);
            }
            apply_log_curve_peak_after_batch(clockCeiling, hasLock, lockMhz, lockMode);
            DesiredSettings verifyDesired = *desired;
            bool diagExplicitMask[VF_NUM_POINTS] = {};
            for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                diagExplicitMask[ci] = explicitCurveMask[ci];
                if (hasLock && lockedTailMask[ci]) continue;
                if (!desired_curve_point_present(desired, ci)) {
                    verifyDesired.hasCurvePoint[ci] = false;
                    verifyDesired.curvePointMHz[ci] = 0;
                    verifyDesired.curvePointFromGpuOffset[ci] = 0;
                }
            }
            if (authoringCurveWrite) {
                apply_authoring_prepare_verify_desired(authoringTargets, lockedTailMask,
                    hasLock, lockMode, lockCi, lockMhz, verifyDesired, diagExplicitMask,
                    flattenApplied, flattenFailed);
            } else if (gpuPolicyViaCurveBatch) {
                bool currentDetected = (currentAppliedGpuOffsetMHz != 0 || currentActiveGpuOffsetExcludeLowCount > 0);
                for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                    if (!originalCurvePopulated[ci] || desired_curve_point_present(&verifyDesired, ci)) continue;
                    long long currentPointGpuOffsetkHz;
                    if (currentDetected) {
                        currentPointGpuOffsetkHz = (long long)gpu_offset_component_mhz_for_point(ci, currentAppliedGpuOffsetMHz, currentActiveGpuOffsetExcludeLowCount) * 1000LL;
                    } else {
                        currentPointGpuOffsetkHz = originalCurveOffsets[ci];
                    }
                    long long targetFreqkHz = (long long)originalCurveFreqkHz[ci]
                        - currentPointGpuOffsetkHz
                        + (long long)gpu_offset_component_mhz_for_point(ci, offsetRouting.curveBatchGpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount) * 1000LL;
                    if (targetFreqkHz < 0) targetFreqkHz = 0;
                    verifyDesired.hasCurvePoint[ci] = true;
                    // Synthesized from the selective offset batch: an absolute
                    // preview, not a projection flag inherited from `desired`.
                    verifyDesired.curvePointFromGpuOffset[ci] = 0;
                    if (hasLock && lockedTailMask[ci]) {
                        verifyDesired.curvePointMHz[ci] = lockMhz;
                    } else {
                        verifyDesired.curvePointMHz[ci] = displayed_curve_mhz((unsigned int)targetFreqkHz);
                    }
                }
                // The boost tally is taken after correction (apply_correction_boost_tally()).
                apply_first_batch_flatten_tally(verifyDesired, hasLock, lockedTailMask, lockMhz,
                    &flattenApplied, &flattenFailed);
            }
            auto verify_curve_request = [&](char* detailOut, size_t detailOutSize) -> bool {
                if (authoringCurveWrite) return apply_verify_authoring_curve_targets(authoringTargets,
                    lockMode, lockCi, detailOut, detailOutSize);
                return apply_verify_curve_targets(&verifyDesired, explicitCurveMask, targetCurveOffsets,
                    curveRequest, gpuPolicyViaCurveBatch, hasLock, lockMode, lockedTailMask, lockMhz,
                    detailOut, detailOutSize, (desired->resetOcBeforeApply && !wroteIncomingGpuScalar) ? originalCurveFreqkHz : nullptr,
                    (!userCurveRequest && !gpuPolicyViaCurveBatch && curveRequest) ? targetCurveMask : nullptr,
                    releasedPoints);
            };
            // The correction loop, the post-correction monotonic check and the
            // boost tallies all read the request through this one struct.
            unsigned int rbFreqKHz[VF_NUM_POINTS] = {};
            int rbOffsetKHz[VF_NUM_POINTS] = {};
            const ApplyCorrectionReadback readback = {rbFreqKHz, rbOffsetKHz};
            auto snapshot_readback = [&]() {
                for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                    rbFreqKHz[ci] = g_app.curve[ci].freq_kHz;
                    rbOffsetKHz[ci] = g_app.freqOffsets[ci];
                }
            };
            ApplyCorrectionRequest correction = {};
            correction.pointCount = VF_NUM_POINTS;
            correction.hasLock = hasLock;
            correction.lockMHz = lockMhz;
            correction.lockCi = lockCi;
            correction.gpuPolicyViaCurveBatch = gpuPolicyViaCurveBatch;
            correction.offsetInVfTable = offsetInVfTable;
            correction.lockedTailMask = lockedTailMask;
            correction.explicitCurveMask = explicitCurveMask;
            correction.originalCurvePopulated = originalCurvePopulated;
            gc_bool8 correctionPresent[VF_NUM_POINTS] = {}, correctionOffset[VF_NUM_POINTS] = {};
            apply_bind_correction_curve_intent(&correction, &verifyDesired,
                correctionPresent, correctionOffset);
            correction.targetOffsetKHz = targetCurveOffsets;
            if (curveRequest) {
                curveRequestOk = verify_curve_request(curveVerifyDetail, sizeof(curveVerifyDetail));
                if (!curveRequestOk && authoringCurveWrite)
                    curveRequestOk = apply_correct_authoring_curve_targets(*desired, lockMode, authoringComposed,
                        preserveCurveAcrossMem, authoringTargets, applyStartTickMs, correctionDeadlineTickMs,
                        curveVerifyDetail, sizeof(curveVerifyDetail), authoringWritePolicy);
                if (!curveRequestOk && !authoringCurveWrite) {
                    // Use generous correction passes because writing large tail offsets
                    // can shift the base frequency of adjacent non-tail points (observed on
                    // Blackwell). Iterate until all points converge or the limit is reached.
                    // The decisions live in apply_correction_policy.h, where the
                    // regression harness drives them with simulated readbacks; this
                    // block supplies the readback, the write and the log lines.
                    int prevErrorKHz[VF_NUM_POINTS] = {};
                    apply_correction_reset_history(VF_NUM_POINTS, prevErrorKHz);
                    ApplyCorrectionPointReport pointReports[VF_NUM_POINTS] = {};
                    ULONGLONG passStartTickMs = 0;
                    ULONGLONG previousPassMs = 0;
                    ApplyCorrectionLoopOutcome loop = apply_run_correction_loop(
                        APPLY_CORRECTION_MAX_PASSES,
                        [&](int correctionPass) {
                            passStartTickMs = GetTickCount64();
                            if (apply_correction_pass_may_start(correctionPass,
                                    passStartTickMs - applyStartTickMs, previousPassMs))
                                return true;
                            debug_log("curve correction: NOT starting pass %d -- %llu ms since"
                                      " apply entry plus the previous pass's %llu ms would pass"
                                      " the %lu ms correction budget; verifying what landed\n",
                                correctionPass + 1,
                                (unsigned long long)(passStartTickMs - applyStartTickMs),
                                (unsigned long long)previousPassMs,
                                apply_correction_budget_ms());
                            return false;
                        },
                        [&](int correctionPass) {
                            int correctedCurveOffsets[VF_NUM_POINTS] = {};
                            bool correctedCurveMask[VF_NUM_POINTS] = {};
                            snapshot_readback();
                            // CT-03: the tail floor and the clamp come off the same
                            // range struct as the batch pre-check, so a correction
                            // pass cannot generate a floor the refusal check rejects.
                            const VfOffsetRange range = vf_offset_range_current();
                            ApplyCorrectionPlan plan = apply_correction_plan_pass(correction,
                                readback, range, correctedCurveOffsets, correctedCurveMask);
                            if (plan.clampedCount > 0) {
                                debug_log("correction pass %d: %d offset(s) clamped into range %d..%d kHz"
                                          " (known=%d); first point %d %d -> %d kHz\n",
                                    correctionPass + 1, plan.clampedCount, range.minKHz,
                                    range.maxKHz, range.known ? 1 : 0, plan.firstClampedCi,
                                    plan.firstClampedRequestKHz, plan.firstClampedResultKHz);
                            }
                            if (!plan.haveCorrections) {
                                debug_log("correction pass %d: no point left to correct\n",
                                    correctionPass + 1);
                                return false;
                            }
                            if (plan.tailFloorCount > 0) {
                                debug_log("correction pass %d: %d tail points use tail uniform floor offset=%d\n",
                                    correctionPass + 1, plan.tailFloorCount,
                                    vf_offset_range_flatten_floor_khz(range));
                            }
                            debug_log("correction pass %d plan: offsetIntent=%d absolute=%d settled=%d tailFloor=%d clamped=%d\n",
                                correctionPass + 1, plan.offsetIntentCount, plan.absoluteCount, plan.settledCount,
                                plan.tailFloorCount, plan.clampedCount);
                            debug_log("curve correction pass %d: target point 75 live=%u MHz offset=%d desiredOffset=%d\n",
                                correctionPass + 1,
                                displayed_curve_mhz(g_app.curve[75].freq_kHz),
                                g_app.freqOffsets[75],
                                correctedCurveOffsets[75]);
                            set_last_apply_phase("apply: VF curve correction write");
                            bool correctionOk = exactCurveWrite
                                ? apply_curve_correction_exact_hz(verifyDesired, correctedCurveOffsets,
                                    correctedCurveMask, lockedTailMask, originalCurveOffsets,
                                    originalCurveOffsetsHz, originalCurveExact, hasLock ? 3 : 2,
                                    correctionDeadlineTickMs, originalCurveVoltUv)
                                : apply_curve_offsets_verified(correctedCurveOffsets,
                                    correctedCurveMask, hasLock ? 3 : 2, correctionDeadlineTickMs);
                            previousPassMs = GetTickCount64() - passStartTickMs;
                            if (!correctionOk) {
                                debug_log("curve correction pass %d had an offset verification mismatch\n", correctionPass + 1);
                            }
                            debug_log("curve correction pass %d wrote in %llu ms (%llu ms since apply entry)\n",
                                correctionPass + 1, (unsigned long long)previousPassMs,
                                (unsigned long long)(GetTickCount64() - applyStartTickMs));
                            return true;
                        },
                        [&](int correctionPass) {
                            // After writing, a point whose required delta exceeds the
                            // hardware range (tail writes shift adjacent bases on
                            // Blackwell) is classified as diverged instead of being
                            // chased with ever larger offsets.
                            snapshot_readback();
                            const VfOffsetRange range = vf_offset_range_current();
                            ApplyCorrectionPassStats st = apply_correction_classify_pass(
                                correction, readback, range, correctionPass, prevErrorKHz,
                                pointReports);
                            for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
                                const ApplyCorrectionPointReport& r = pointReports[ci];
                                if (!r.events) continue;
                                const bool userExplicitPoint = explicitCurveMask[ci] && !lockedTailMask[ci];
                                const int prevForLog = r.prevErrorKHz == INT_MAX ? -1 : r.prevErrorKHz;
                                if (r.events & APPLY_CORRECTION_EVENT_TAIL_STUCK) {
                                    debug_log("correction pass %d: tail point %d stuck at actual=%u target=%u err=%dKHz requiredDelta=%dKHz range=[%d,%d]kHz known=%d\n",
                                        correctionPass + 1, ci, r.actualMHz, r.targetMHz, r.errorKHz,
                                        r.requiredDeltaKHz, range.minKHz, range.maxKHz, range.known ? 1 : 0);
                                }
                                if (r.events & APPLY_CORRECTION_EVENT_TAIL_OUT_OF_RANGE) {
                                    debug_log("correction pass %d: tail point %d out of range: actual=%u target=%u err=%dKHz requiredDelta=%dKHz range=[%d,%d]kHz\n",
                                        correctionPass + 1, ci, r.actualMHz, r.targetMHz, r.errorKHz,
                                        r.requiredDeltaKHz, range.minKHz, range.maxKHz);
                                }
                                if (r.events & APPLY_CORRECTION_EVENT_ACCEPTED_READBACK) {
                                    debug_log("correction pass %d: non-tail %s point %d actual %u MHz != target %u MHz (tol=%u); accepting verification-only actual %u MHz (prevErr=%dKHz curErr=%dKHz)%s\n",
                                        correctionPass + 1,
                                        userExplicitPoint ? "explicit" : "readback",
                                        ci, r.actualMHz, r.targetMHz,
                                        curve_point_verify_tolerance_mhz(ci), r.actualMHz,
                                        prevForLog, r.errorKHz,
                                        userExplicitPoint ? " (cross-talk near locked tail)" : "");
                                }
                                if (r.events & APPLY_CORRECTION_EVENT_STRICT_DIVERGED) {
                                    debug_log("correction pass %d: strict %s point %d actual %u MHz != target %u MHz (tol=%u); keeping requested target (prevErr=%dKHz curErr=%dKHz)\n",
                                        correctionPass + 1,
                                        lockedTailMask[ci] ? "tail" : (userExplicitPoint ? "explicit" : "derived"),
                                        ci, r.actualMHz, r.targetMHz,
                                        curve_point_verify_tolerance_mhz(ci),
                                        prevForLog, r.errorKHz);
                                }
                            }
                            debug_log("correction pass %d convergence: converging=%d worsening=%d stuck=%d outOfRange=%d acceptedNonTail=%d strictDiverged=%d unconverged=%d improved=%d\n",
                                correctionPass + 1, st.converging, st.worsening, st.stuck, st.outOfRange,
                                st.acceptedNonTail, st.strictDiverged, st.unconverged, st.improved);
                            if (st.offsetIntentOff > 0) {
                                debug_log("correction pass %d: %d offset-intent point(s) off their requested offset"
                                          " (first ci=%d programmed=%d target=%d kHz); holding the offset, not the projected MHz\n",
                                    correctionPass + 1, st.offsetIntentOff, st.firstOffsetIntentOffCi,
                                    st.firstOffsetIntentProgrammedKHz, st.firstOffsetIntentTargetKHz);
                            }
                            if (st.fixedPoint) {
                                debug_log("correction pass %d: no point improved and %d remain unconverged; the correction has reached a fixed point, stopping instead of rewriting identical offsets\n",
                                    correctionPass + 1, st.unconverged);
                            }
                            return st.fixedPoint;
                        },
                        [&](int correctionPass) {
                            // A pure read of the latest readback (no hardware write);
                            // running it before the fixed-point exit can only turn a
                            // spurious failure into the success it already was.
                            if (!verify_curve_request(curveVerifyDetail, sizeof(curveVerifyDetail)))
                                return false;
                            debug_log("curve correction pass %d converged to requested live MHz targets\n",
                                correctionPass + 1);
                            return true;
                        });
                    curveRequestOk = loop.verified;
                    debug_log("curve correction: passes=%d verified=%d fixedPoint=%d budgetExhausted=%d nothingToCorrect=%d\n",
                        loop.passesRun, loop.verified ? 1 : 0, loop.fixedPoint ? 1 : 0,
                        loop.budgetExhausted ? 1 : 0, loop.nothingToCorrect ? 1 : 0);
                    if (loop.verified && loop.fixedPoint) {
                        debug_log("curve correction: verified on the pass that reached a fixed point"
                                  " (within tolerance, though not exact)\n");
                    }
                    if (loop.budgetExhausted && !curveRequestOk) {
                        // The last verification detail says which point missed;
                        // say also why no further pass was tried.
                        char budgetDetail[512] = {};
                        set_message(budgetDetail, sizeof(budgetDetail),
                            "%s (correction stopped after %d pass(es) to stay within the apply time budget)",
                            curveVerifyDetail[0] ? curveVerifyDetail : "VF curve did not verify",
                            loop.passesRun);
                        StringCchCopyA(curveVerifyDetail, ARRAY_COUNT(curveVerifyDetail), budgetDetail);
                    }
                }
                // A flatten that did not verify: measure what the driver applied
                // and, when that explains it, state the clocks that would work.
                if (!curveRequestOk && hasLock && lockMode == LOCK_MODE_FLATTEN)
                    apply_tail_floor_after_flatten(desired, lockCi, lockMhz, lockedTailMask,
                        originalCurvePopulated, originalCurveFreqkHz, originalCurveOffsets, originalCurveVoltUv,
                        originalCurveFrequencyExact && originalCurveExact ? originalCurveFreqHz : nullptr,
                        originalCurveFrequencyExact && originalCurveExact ? originalCurveOffsetsHz : nullptr,
                        apply_lock_pretail_provenance_mode(offsetInVfTable, desired->resetOcBeforeApply != 0),
                        desired->hasGpuOffset ? desiredActiveGpuOffsetExcludeLowCount : 0, wroteIncomingGpuScalar,
                        curveVerifyDetail, sizeof(curveVerifyDetail));
                // After the correction loop, apply post-correction handling.
                // Log if the curve request converged but the batch verification
                // initially reported a mismatch (non-fatal).
                if (curveRequestOk && !curveBatchOk) {
                    curveRequestOk = apply_untargeted_points_hold(verifyDesired, targetCurveMask, targetCurveOffsets,
                        curveVerifyDetail, sizeof(curveVerifyDetail), hasLock ? lockedTailMask : nullptr);
                    if (curveRequestOk) debug_log("curve request matched live targets after offset verification mismatch\n");
                }
                // Check monotonicity after correction without raising the locked
                // tail target. If the driver cannot keep the user's flat tail, the
                // apply must fail rather than silently converting the lock into a
                // higher plateau.
                if (!authoringCurveWrite && curveRequestOk && hasLock && lockMhz > 0 && lockMode != LOCK_MODE_HARD) {
                    snapshot_readback();
                    unsigned int lastTargetMHz = 0;
                    int violationCi = apply_correction_tail_monotonic_violation(correction,
                        readback, &lastTargetMHz);
                    if (violationCi >= 0) {
                        curveRequestOk = false;
                        set_message(curveVerifyDetail, sizeof(curveVerifyDetail),
                            "Curve lock %u MHz at point %d would need to rise to %u MHz to stay monotonic; keeping the requested flat tail and failing apply",
                            lockMhz, violationCi, lastTargetMHz);
                        debug_log("monotonicity enforcement: strict tail violation ci=%d lockMhz=%u previousTarget=%u; not rewriting tail above lock\n",
                            violationCi, lockMhz, lastTargetMHz);
                        // Name the predecessor and how its target was judged.
                        for (int pi = violationCi - 1; pi >= 0; pi--) {
                            if (!rbFreqKHz[pi] || !verifyDesired.hasCurvePoint[pi]) continue;
                            debug_log("monotonicity enforcement: predecessor ci=%d live=%u MHz"
                                      " offset=%d kHz targetOffset=%d kHz storedMHz=%u offsetIntent=%d\n",
                                pi, apply_correction_display_mhz(rbFreqKHz[pi]), rbOffsetKHz[pi],
                                targetCurveOffsets[pi], verifyDesired.curvePointMHz[pi],
                                apply_correction_point_offset_is_intent(correction, pi) ? 1 : 0);
                            break;
                        }
                    }
                }
                // The boost tally the summary and the outcome severity report,
                // on the final readback: after correction, not the first batch.
                if (gpuPolicyViaCurveBatch) {
                    snapshot_readback();
                    const ApplyBoostTally boost = authoringCurveWrite
                        ? apply_authoring_curve_boost_tally(authoringTargets, lockMode, lockCi)
                        : apply_correction_boost_tally(correction, readback,
                            [](int ci) { return curve_point_verify_tolerance_mhz(ci); });
                    selectiveOffsetApplied = boost.applied;
                    selectiveOffsetFailed = boost.failed;
                    userBoostApplied = boost.userApplied;
                    userBoostFailed = boost.userFailed;
                    if (boost.applied == 0 && boost.failed > 0) curveRequestOk = false; // nothing of the offset arrived
                    debug_log("selective offset: final boost applied=%d failed=%d user=%d/%d\n",
                        selectiveOffsetApplied, selectiveOffsetFailed, userBoostApplied,
                        userBoostApplied + userBoostFailed);
                    if (boost.firstFailedCi >= 0) {
                        debug_log("selective offset: first unmatched point %d actual=%u MHz"
                                  " offset=%d kHz targetOffset=%d kHz targetMHz=%u offsetIntent=%d\n",
                            boost.firstFailedCi, boost.firstFailedActualMHz,
                            boost.firstFailedProgrammedKHz, boost.firstFailedTargetOffsetKHz,
                            boost.firstFailedTargetMHz, boost.firstFailedOffsetIntent ? 1 : 0);
                    }
                }
                if (authoringCurveWrite && hasLock) {
                    apply_authoring_flatten_tally(authoringTargets, lockMode, lockCi,
                        flattenApplied, flattenFailed);
                }
                apply_log_post_apply_curve_diagnostics(
                    &verifyDesired, originalCurvePopulated, originalCurveVoltUv,
                    lockedTailMask, hasLock, lockMhz, flattenApplied, flattenFailed,
                    gpuPolicyViaCurveBatch, diagExplicitMask, targetCurveOffsets,
                    authoringCurveWrite);
                apply_log_nvml_composition_evidence(desired, offsetInVfTable,
                    originalCurvePopulated, lockedTailMask, targetCurveOffsets);
                // Success/failure counting and state persistence
                if (curveRequestOk) {
                    successCount++;
                    g_app.lastApplyUsedGpuOffset = offsetRouting.lastApplyUsedGpuOffset;
                    if (gpuPolicyViaCurveBatch) {
                        g_app.appliedGpuOffsetMHz = desired->gpuOffsetMHz;
                        g_app.appliedGpuOffsetExcludeLowCount = desiredActiveGpuOffsetExcludeLowCount;
                        if (desiredActiveGpuOffsetExcludeLowCount > 0) {
                            persist_runtime_selective_gpu_offset_request(desired->gpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount);
                        } else {
                            clear_runtime_selective_gpu_offset_request();
                        }
                    } else if (!desired->hasGpuOffset || desiredActiveGpuOffsetExcludeLowCount <= 0) {
                        clear_runtime_selective_gpu_offset_request();
                    }
                } else {
                    failCount++;
                    partialApplyRisk = true;
                    if (curveVerifyDetail[0]) {
                        append_failure("%s", curveVerifyDetail);
                    } else if (hasLock && lockMhz > 0) {
                        append_failure("Curve lock to %u MHz did not verify after apply", lockMhz);
                    } else if (gpuPolicyViaCurveBatch) {
                        append_failure("GPU offset %d MHz did not verify after apply", desired->gpuOffsetMHz);
                    } else {
                        append_failure("VF curve update did not verify after apply");
                    }
                }
            }
        }
        // curveRequestOk is still true only when no branch above has already
        // counted this batch as failed; the out-of-range refusal both clears it
        // and counts, so without it that one refusal was reported twice.
        if (memApplied && preserveCurveAcrossMem && !curveRequest && !curveBatchOk &&
            curveRequestOk) {
            curveRequestOk = false;
            failCount++;
            partialApplyRisk = true;
            append_failure("Restoring the existing VF curve after the memory offset did not verify");
        }
        if (curveRequestOk) {
            size_t pos = 0;
            if (gpuPolicyViaCurveBatch) {
                if (userBoostFailed == 0) {
                    pos = gc_appendf(curveVerifySummary, sizeof(curveVerifySummary), pos,
                        " %+d MHz selective offset verified.", desired->gpuOffsetMHz);
                } else {
                    pos = gc_appendf(curveVerifySummary, sizeof(curveVerifySummary), pos,
                        " %+d MHz selective offset: %d of %d boost points matched.",
                        desired->gpuOffsetMHz, userBoostApplied, userBoostApplied + userBoostFailed);
                }
            }
            if (hasLock && lockMhz > 0 && lockMode == LOCK_MODE_FLATTEN) {
                if (flattenFailed == 0) {
                    pos = gc_appendf(curveVerifySummary, sizeof(curveVerifySummary), pos,
                        " Undervolt flatten to %u MHz verified (%d pts).", lockMhz, flattenApplied);
                } else {
                    pos = gc_appendf(curveVerifySummary, sizeof(curveVerifySummary), pos,
                        " Undervolt flatten to %u MHz: %d of %d pts matched.",
                        lockMhz, flattenApplied, flattenApplied + flattenFailed);
                }
            } else if (hasLock && lockMhz > 0 && lockMode == LOCK_MODE_HARD) {
                pos = gc_appendf(curveVerifySummary, sizeof(curveVerifySummary), pos,
                    " Hard lock pinned at %u MHz.", lockMhz);
            }
            (void)pos;
        }
    }
    if (failCount > 0)
        return apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);
    if (!nvapi_verify_graphics_handoff(*desired, scalarReview))
        return apply_recover_clock_failure(clockCeiling, "Named graphics controls changed before clock handover", result, resultSize);
    // Preserve unrelated pins. Release a temporary ceiling only after the
    // curve has verified, including a VF curve preserved across a VRAM write.
    bool replacesLockDomain =
        service_request_replaces_lock_domain(desired);
    const bool releasesTransitionCeiling =
        replacesLockDomain || clockCeiling.armed || g_app.transitionClockCapActive;
    if (lockMode != LOCK_MODE_HARD && releasesTransitionCeiling &&
        apply_clock_control_proven_absent(
            g_app.gpuFamily == GPU_FAMILY_PASCAL,
            clockCeiling.armed || g_app.transitionClockCapActive,
            g_app.lockMode == LOCK_MODE_HARD ||
                g_app.appliedLockMode == LOCK_MODE_HARD)) {
        debug_log("apply: no NVML locked-clock reset on Pascal; no hard pin or"
                  " retained transition cap exists\n");
    } else if (lockMode != LOCK_MODE_HARD && releasesTransitionCeiling &&
               g_nvml_api.resetGpuLockedClocks) {
        // CT-02.  The release used to be unconditional on anything except the
        // lock mode.  Its justifying comment -- "by now the flatten tail is the
        // ceiling" -- is only true when the flatten tail was actually written
        // AND verified.  When the curve failed, releasing handed the user the
        // partially-written raised curve with nothing capping it, which is the
        // precise shape of the 2026-09-13 incident.
        //
        // curveTouched is part of the test because a request that never wrote
        // the curve at all has no raised state to protect: releasing a stale
        // external pin there is correct and is long-standing behaviour.
        const bool curveStateProvenSafe = failCount == 0 && curveRequestOk;
        if (!curveStateProvenSafe) {
            clockCeiling.retain("the VF curve did not verify; releasing the clamp"
                                " would uncap a partially written curve");
            debug_log("apply: NOT releasing the locked-clock domain -- curve"
                      " verification failed (curveRequestOk=%d curveTouched=%d);"
                      " the transition clamp at %u MHz stays until recovery\n",
                curveRequestOk ? 1 : 0, curveTouched ? 1 : 0,
                clockCeiling.plan.ceilingMHz);
        } else {
            char resetDetail[128] = {};
            bool noSuchControl = false;
            if (nvml_reset_gpu_locked_clocks(resetDetail, sizeof(resetDetail), &noSuchControl)) {
                successCount++;
                // This IS the release of any F-APPLY-CEILING transition clamp:
                // by now the flatten tail (or the absence of a lock) is the
                // ceiling, and it has been verified.
                clockCeiling.adopt("released with the locked-clock domain");
                debug_log("apply: reset NVML locked clocks (not requesting HARD mode)\n");
            } else if (apply_clock_control_proven_absent(noSuchControl,
                           clockCeiling.armed || g_app.transitionClockCapActive,
                           g_app.lockMode == LOCK_MODE_HARD || g_app.appliedLockMode == LOCK_MODE_HARD)) {
                debug_log("apply: this driver has no NVML locked-clock control (%s); nothing to release\n",
                    resetDetail);
            } else {
                failCount++;
                partialApplyRisk = true;
                // The requested end state is unpinned and the release failed,
                // so a cap the user did not ask for is still in force.  Mark
                // the guard adopted-as-retained so the destructor does not try
                // the same failing release again and so recovery knows a
                // restriction may still exist.
                clockCeiling.retain("the locked-clock release was refused by NVML");
                append_failure("NVML locked clocks did not reset: %s",
                    resetDetail[0] ? resetDetail : "unknown error");
            }
        }
    }
    if (hasLock) {
        service_set_lock_markers(&g_app, lockVi, lockCi, lockMhz, lockMode, desired->lockTracksAnchor);
        if (lockMode == LOCK_MODE_HARD) {
            // CT-02.  The final pin is the request's own ceiling, but the
            // TRANSITION clamp may be lower than it -- when the outgoing
            // profile had a lower pin, the plan deliberately bounds the whole
            // transition at the lower of the two so the old pin keeps holding
            // until the new curve exists.  Writing the higher requested pin
            // over a curve that did NOT verify would relax that bound onto a
            // partially written curve, which is the failure mode this whole
            // guard exists to prevent.  A verified curve is the prerequisite
            // for raising the ceiling to what was asked for.
            const bool curveStateProvenSafeForPin = failCount == 0 && curveRequestOk;
            if (!curveStateProvenSafeForPin) {
                failCount++;
                partialApplyRisk = true;
                clockCeiling.retain("the VF curve did not verify; the final hard pin"
                                    " would relax the transition clamp over it");
                append_failure("Hard lock at %u MHz was not applied because the VF curve"
                               " did not verify; the transition clamp at %u MHz is still"
                               " in force", lockMhz, clockCeiling.plan.ceilingMHz);
                debug_log("apply: NOT asserting the final hard pin at %u MHz --"
                          " curveRequestOk=%d curveTouched=%d; keeping the transition"
                          " clamp at %u MHz\n",
                    lockMhz, curveRequestOk ? 1 : 0, curveTouched ? 1 : 0,
                    clockCeiling.plan.ceilingMHz);
            } else {
                char lockedClockDetail[128] = {};
                // With F-APPLY-CEILING armed this is a RE-assertion of the same
                // ceiling in its final symmetric form (or a raise from the
                // lower transition bound to the requested pin), not the first
                // time the clock is capped in this apply.
                if (nvml_set_gpu_locked_clocks(lockMhz, lockMhz, lockedClockDetail, sizeof(lockedClockDetail))) {
                    successCount++;
                    clockCeiling.adopt("re-asserted as the final hard pin");
                    debug_log("apply: hard lock pinned at %u MHz via NVML\n", lockMhz);
                } else {
                    failCount++;
                    partialApplyRisk = true;
                    clockCeiling.retain("final hard pin was refused by NVML");
                    append_failure("Hard lock at %u MHz failed: %s", lockMhz, lockedClockDetail);
                }
            }
        }
    }
    // The catch-all for any path that reaches here with the clamp still armed
    // after something was raised.  It is a net, not the primary mechanism: the
    // release and pin branches above each make their own explicit
    // retain()/adopt() decision based on whether the curve verified.
    //
    // This comment used to claim that every OTHER unadopted exit is ahead of
    // the first raising write.  That was false, and the two counterexamples
    // are now fixed at their sources: an unresolvable lock anchor is refused
    // before any write, and the non-HARD release is conditional on a verified
    // curve rather than on the lock mode alone.
    if (!clockCeiling.adopted && (curveTouched || gpuApplied))
        clockCeiling.retain("the apply raised the curve without establishing a final lock");
    if (curveTouched || gpuApplied || hasLock)
        apply_clock_witness_record("post-lock");
    if (desired->hasGpuOffset && !gpuPolicyViaCurveBatch) {
        if (desiredActiveGpuOffsetExcludeLowCount > 0) {
            persist_runtime_selective_gpu_offset_request(desired->gpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount);
        } else {
            clear_runtime_selective_gpu_offset_request();
        }
    } else if (!desired->hasGpuOffset && curveTouched && failCount == 0) {
        clear_runtime_selective_gpu_offset_request();
    }
    apply_power_settings(desired, powerTargetWrittenByReset, precisePowerDefaultMw,
        successCount, failCount, powerChanged, partialApplyRisk, append_failure);
    bool fanChanged = false;
    // Fan request validity was checked before any writes.  The helper is void:
    // attempted fan writes contribute only to the same core success/failure
    // counters as VF/lock/memory/power, then return here for one rollback decision.
    apply_fan_settings(desired, failureDetails, sizeof(failureDetails),
        successCount, failCount, result, resultSize, fanChanged);

    // Recover core failures before attempting advanced writes. Advanced failures
    // below recover both their requested fields and this same core transaction.
    const int coreSuccessCount = successCount;
    const int coreFailCount = failCount;
    // Failed setters can mutate before reporting failure; a first failed write
    // needs recovery even with zero successes. Clamp/reset attempts count too.
    // Legacy source gate: fan failure triggered rollback. The typed policy
    // includes fan and all other core failures before advanced writes begin.
    const bool anyCoreDomainAttempted = service_apply_core_was_attempted(
        coreSuccessCount, partialApplyRisk, curveTouched, gpuApplied,
        memApplied, powerChanged, fanChanged, clockCeiling.writeAttempted,
        desired->resetOcBeforeApply != 0);
    if (service_apply_core_requires_recovery(anyCoreDomainAttempted, coreFailCount))
        return apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);
    if (!apply_advanced_clock_transaction(desired, successCount, failCount,
            partialApplyRisk, failureDetails, ARRAY_COUNT(failureDetails), [&]() {
                apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);
            })) return false;
    char detail[128] = {};
    if (memApplied || powerChanged || fanChanged) {
        refresh_global_state(detail, sizeof(detail));
    } else if (!curveTouched) {
        detect_clock_offsets();
    }
    EnterCriticalSection(&g_appLock);
    // A post-apply global refresh may suppress live lock auto-detection (for example
    // on selective GPU offset profiles) and clear the GUI lock markers even though
    // this apply explicitly requested a lock. Restore the requested lock state only
    // after the entire transaction succeeds. Recovery returns above, so a failed
    // or rolled-back apply cannot resurrect requested lock markers.
    if (hasLock && coreFailCount == 0) {
        service_set_lock_markers(&g_app, lockVi, lockCi, lockMhz, lockMode, desired->lockTracksAnchor);
        debug_log("post-apply lock restore: ci=%d mhz=%u mode=%s trackAnchor=%d (preserving requested value)\n",
            lockCi, lockMhz, lock_mode_name(lockMode), desired->lockTracksAnchor ? 1 : 0);
    } else if (app_is_service_process() && coreFailCount == 0 && (curveTouched || desired->hasGpuOffset || hasCurveEdits)) {
        service_clear_lock_markers(&g_app);
        debug_log("post-apply lock clear: no lock requested; cleared stale service lock markers\n");
    }
    capture_last_operation_snapshot(g_lastOperationAfterSnapshot, sizeof(g_lastOperationAfterSnapshot));
    if (!app_is_service_process()) {
        populate_global_controls();
        if (interactive) {
            populate_edits();
            invalidate_main_window();
        }
    }
    if (failCount == 0) nvapi_retire_graphics_handoff(*desired, scalarReview);
    LeaveCriticalSection(&g_appLock);
    set_last_apply_phase(failCount == 0 ? "apply: complete" : "apply: failed");
    return apply_report_outcome(lockMode, failCount, successCount, userBoostFailed + (wroteIncomingGpuScalar && !hasLock && !hasCurveEdits ? apply_note_uniform_offset_shortfall(desired->gpuOffsetMHz, curveVerifySummary, sizeof(curveVerifySummary)) : 0), flattenFailed,
        applyStartTickMs, partialApplyRisk, failureDetails, curveVerifySummary, result, resultSize, outcomeSeverityOut);
}
