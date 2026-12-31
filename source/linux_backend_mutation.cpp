// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "control_readback_policy.h"
#include "service_scoped_apply_policy.h"
// F-APPLY-CEILING: the transition clock ceiling this transaction arms
// before anything that can raise a clock.
#include "linux_apply_ceiling.h"
#include "linux_graphics_offset_control.h"
#include "linux_vf_baseline_policy.h"

// ===========================================================================
// Apply / reset  (ports apply_desired_settings_service ordering)
// ===========================================================================

static bool desired_has_curve_write(const DesiredSettings* d) {
    if (!d) return false;
    for (int i = 0; i < VF_NUM_POINTS; ++i)
        if (desired_curve_point_present(d, i)) return true;
    return (d->hasLock && (d->lockMode == LOCK_MODE_FLATTEN ||
                           d->lockMode == LOCK_MODE_HARD)) ||
           (d->hasGpuOffset && d->gpuOffsetExcludeLowCount > 0);
}

static bool desired_gpu_offset_uses_curve(const DesiredSettings* d) {
    if (!d || !d->hasGpuOffset) return false;
    if (d->gpuOffsetExcludeLowCount > 0 || d->hasLock) return true;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (desired_curve_point_present(d, i)) return true;
    }
    return false;
}

// Green Curve's public power unit is percent of the board default, so a Linux
// power readback is only complete when NVML supplies BOTH the current target
// and the default denominator. Preserve whichever raw value answered for
// diagnostics, but never let one side fabricate the other or advertise a
// writable percentage surface by itself. This mirrors nvml_read_power_limit()
// on Windows and feeds the same shared surface predicate.
static bool linux_read_power_limit_pair(LinuxGpuState* g,
                                        unsigned int* currentmW,
                                        unsigned int* defaultmW) {
    if (currentmW) *currentmW = 0;
    if (defaultmW) *defaultmW = 0;
    if (!g) return false;
    unsigned int current = 0;
    unsigned int def = 0;
    bool currentRead = g->nvml.getPowerLimit &&
        g->nvml.getPowerLimit(g->nvmlDevice, &current) == NVML_SUCCESS &&
        current > 0;
    bool defaultRead = g->nvml.getPowerDefaultLimit &&
        g->nvml.getPowerDefaultLimit(g->nvmlDevice, &def) == NVML_SUCCESS &&
        def > 0;
    if (currentmW && currentRead) *currentmW = current;
    if (defaultmW && defaultRead) *defaultmW = def;
    return power_limit_surface_available(currentRead && defaultRead,
                                         (int)def, (int)current);
}

#include "linux_backend_snapshot_capture.h"

// Rollback: putting the captured hardware snapshot back, and deciding whether
// the clock restriction protecting it may be lifted.
static bool linux_rollback_refresh_vf(LinuxGpuState* g) {
    char why[192] = {};
    return g && g->backend && g->nvapiQi && nvapi_read_vf_snapshot(g, why, sizeof(why));
}
#include "linux_reset_memory.h"
#include "linux_vf_lower_first.h"
#include "linux_backend_rollback.h"

// Whether an owned power request asks for nothing this board could do anyway.
//
// Same rule the Windows reset baseline applies, and it exists for the same
// reported failure: a board whose driver refuses the power target (notebook
// boards whose TGP the OEM/EC owns) cannot have had that target moved by Green
// Curve, so a request for the board default is a no-op there rather than a
// refusal.  Refusing it fails the WHOLE apply -- VF curve included -- on
// hardware whose curve is perfectly writable, and a saved profile always
// carries the mandatory `power_limit_pct` key, so on such a board every
// profile apply was blocked by a domain the user never touched.
//
// Ownership is deliberately NOT dropped: the request still owns power for
// profile-equality and active-intent purposes, exactly as on Windows.  Only the
// write and the gates in front of it are skipped, and a request for anything
// other than the board default is still a real request that still fails loudly.
static bool linux_power_request_is_inert(const DesiredSettings* d,
                                         const LinuxHardwareSnapshot* snapshot,
                                         const LinuxGpuState* g) {
    if (!d || !d->hasPowerLimit || !snapshot || !g) return false;
    bool surfaceAvailable = power_limit_surface_available(
        snapshot->powerValid, g->powerLimitDefaultmW,
        (int)snapshot->powerLimitmW) &&
        g->nvml.setPowerLimit != nullptr;
    // The same board-default predicate the daemon and TUI gates apply to the
    // published snapshot (service_inert_request_domains.h).
    return !surfaceAvailable && desired_power_request_is_board_default(*d);
}

#include "linux_backend_preflight.h"
#include "linux_memory_curve_preservation.h"
#include "linux_backend_curve_build.h"

#include "linux_backend_apply_context.h"
#include "linux_backend_curve_correction_runtime.h"
#include "linux_apply_baseline.h"
// Read-only feasibility of the built targets, before the first setter.
#include "linux_backend_curve_plan.h"
#include "linux_apply_modeled_review.h"
#include "linux_apply_graphics_submission.h"

static bool linux_apply_transaction_step(void* opaque, unsigned int phase) {
    LinuxApplyTransactionContext* context = (LinuxApplyTransactionContext*)opaque;
    if (!context || !context->gpu || !context->desired || !context->ceiling) return false;
    LinuxGpuState* g = context->gpu;
    const DesiredSettings* d = context->desired;
    switch (phase) {
        case LINUX_MUTATION_LOCK_CEILING:
            return linux_apply_arm_transition_ceiling(g, *context->ceiling, d, context->previousIntent, context->scalarReview.installedGuardRequired, &context->scalarReview.modeledCeiling);
        case LINUX_MUTATION_RESET_BASELINE:
            return linux_apply_graphics_baseline(context) && linux_apply_post_reset_modeled_review(context);
        case LINUX_MUTATION_GPU_OFFSET:
            if (!linux_apply_prepare_scoped_vf_before_scalar(context)) return false;
            return linux_apply_graphics_submission(context);
        case LINUX_MUTATION_MEM_OFFSET: {
            if (context->releaseMemorySurfaces != 0u) {
                const unsigned int targetMask = linux_reset_memory_valid_mask_for_surfaces(context->releaseMemorySurfaces);
                if (context->releaseMemoryVerifyOnly) {
                    const bool ok = context->snapshot && targetMask &&
                        (context->snapshot->verifyOnlyMemoryMask & targetMask) == targetMask &&
                        linux_reset_memory_matches(g, {targetMask, 0, 0});
                    if (!ok) context->memRefusedBeforeWrite = true;
                    return ok;
                }
                return linux_memory_release_preserving_curve(g, d, context->snapshot,
                    pl_monotonic_ms() + GC_DAEMON_HARDWARE_WRITE_BUDGET_MS, [&]() {
                        if (!context->snapshot || !targetMask ||
                            (context->snapshot->resetMemory.validMask & targetMask) != targetMask) {
                            context->memRefusedBeforeWrite = true;
                            return false;
                        }
                        g->memoryAttemptedSurfaces |= context->releaseMemorySurfaces;
                        g->memoryControlSurfaces |= context->releaseMemorySurfaces;
                        return linux_write_reset_memory(g, {targetMask, 0, 0});
                    }, [&]() {
                        return linux_reset_memory_matches(g, {targetMask, 0, 0});
                    }, &context->memRefusedBeforeWrite);
            }
            struct ScopedPermittedApplyMemMask {
                LinuxGpuState* gpu;
                ~ScopedPermittedApplyMemMask() { gpu->permittedApplyMemMask = 0u; }
            } memGuard{g};
            g->permittedApplyMemMask = context->snapshot->resetMemory.validMask;
            return linux_apply_memory_preserving_curve(g, d, context->snapshot,
                pl_monotonic_ms() + GC_DAEMON_HARDWARE_WRITE_BUDGET_MS, &context->memRefusedBeforeWrite);
        }
        case LINUX_MUTATION_POWER: {
            if (d->powerLimitRatio ? !nvml_set_power_limit_ratio(g, desired_power_ratio(*d), context->snapshot->powerDefaultmW)
                    : !nvml_set_power_limit_pct(g, d->powerLimitPct)) return false;
            unsigned int currentmW = 0;
            unsigned int defaultmW = 0;
            bool pairValid = linux_read_power_limit_pair(g, &currentmW, &defaultmW);
            g->powerLimitCurrentmW = currentmW > 0 ? (int)currentmW : 0;
            g->powerLimitDefaultmW = defaultmW > 0 ? (int)defaultmW : 0;
            if (d->powerLimitRatio) {
                const TuningPowerRatioResolution target = tuning_power_ratio_resolve(
                    desired_power_ratio(*d), context->snapshot->powerDefaultmW);
                pairValid = pairValid && defaultmW == context->snapshot->powerDefaultmW &&
                    target.exact && currentmW == (unsigned long long)target.resolvedMw;
            }
            return pairValid;
        }
        case LINUX_MUTATION_CURVE: {
            if (context->resetVfBaselineBeforeCurve && !d->resetOcBeforeApply &&
                !context->vfBaselineResetDone) {
                context->vfBaselineResetAttempted = true;
                bool baselineMask[VF_NUM_POINTS] = {};
                memcpy(baselineMask, context->plannedBuild.pointMask, sizeof(baselineMask));
                (void)linux_vf_add_own_floor_offsets(g, context->previousIntent, baselineMask);
                (void)linux_vf_add_points_in_doubt(g, baselineMask);
                if (!linux_apply_reset_baseline_vf_curve(g, baselineMask))
                    return false;
                context->vfBaselineResetDone = true;
                if ((context->scalarReview.deferredModeledCheck ||
                     context->modeledContext.multiStepCurve) &&
                    !linux_apply_post_reset_modeled_review(context))
                    return false;
            }
            if (!context->vfBaselineResetDone && d->hasGpuOffset && context->previousIntent) {
                bool leftover[VF_NUM_POINTS] = {};
                if (linux_vf_add_own_floor_offsets(g, context->previousIntent, leftover) &&
                    !linux_apply_reset_baseline_vf_curve(g, leftover))
                    return false;
            }
            if (!linux_apply_rebuild_curve_targets(context)) return false;
            if (context->plannedBuild.failed || context->plannedBuild.deferred) {
                lb_log("curve-authoring: refusing unresolved targets before VF write\n");
                return false;
            }
            gc_i64 targetsHz[VF_NUM_POINTS]{}; bool exactMask[VF_NUM_POINTS]{}; bool authoringReplay = false;
            for (int i = 0; i < VF_NUM_POINTS; ++i) {
                const auto& built = context->plannedBuild;
                exactMask[i] = built.pointExactOffset[i] || built.pointCapturedIntent[i];
                authoringReplay |= built.pointExactOffset[i] || built.pointCapturedIntent[i];
                targetsHz[i] = built.pointExactOffset[i] ? built.pointExactOffsetHz[i] : built.pointCapturedOffsetHz[i];
            }
            const auto policy = authoringReplay && !context->ceiling->armed
                ? VF_WRITE_SINGLE_BATCH : VF_WRITE_EXISTING_STRATEGY;
            const unsigned long long curveStartMs = pl_monotonic_ms();
            bool curveOk = apply_curve_offsets_verified(g, context->curveTargets,
                context->curveMask, 25, targetsHz, exactMask, policy);
            if (curveOk && !linux_apply_verify_curve_write(context)) {
                curveOk = linux_apply_correct_curve_write(context, policy, curveStartMs);
            }
            // The curve is now at its new (raised) shape and LINUX_MUTATION_LOCK
            // has not run: this is the instant that was uncapped before
            // F-APPLY-CEILING.
            linux_apply_log_clock_witness(g, *context->ceiling, d, "post-curve (pre-lock)");
            if (curveOk && context->releaseMemorySurfaces != 0u &&
                !linux_reset_memory_matches(g, {linux_reset_memory_valid_mask_for_surfaces(context->releaseMemorySurfaces), 0, 0})) {
                lb_log("curve: released memory surface drifted after VF write\n");
                return false;
            }
            return curveOk;
        }
        case LINUX_MUTATION_LOCK:
            if (context->releaseMemorySurfaces != 0u)
                return linux_apply_graphics_finish(context) &&
                    linux_reset_memory_matches(g, {linux_reset_memory_valid_mask_for_surfaces(context->releaseMemorySurfaces), 0, 0});
            return linux_apply_graphics_finish(context);
        case LINUX_MUTATION_FAN: {
            const unsigned int expectedFans = context->snapshot && context->snapshot->fanValid
                ? context->snapshot->fanCount : 0u;
            if (d->fanMode == FAN_MODE_CURVE && context->fanUseDriverAuto)
                return nvml_set_fan(g, FAN_MODE_AUTO, true, 0, expectedFans, &context->fanRefusedBeforeWrite);
            return nvml_set_fan(g, d->fanMode, d->fanAuto, context->fanTargetPercent, expectedFans, &context->fanRefusedBeforeWrite);
        }
        case LINUX_MUTATION_XBAR:
            return linux_xbar_write_owned(g, d->xbarOffsetKhz,
                d->xbarMsvddOffsetUv, d->hasXbarOffsetKhz,
                d->hasXbarMsvddOffsetUv);
        case LINUX_MUTATION_SYS_CLK:
            return linux_xbar_write_entry(g, XBAR_PINNED_SYS_ENTRY_INDEX,
                                          d->sysClkOffsetKhz);
        case LINUX_MUTATION_VIDEO_CLK:
            return linux_xbar_write_entry(g, XBAR_PINNED_VIDEO_ENTRY_INDEX,
                                          d->videoClkOffsetKhz);
        default:
            return false;
    }
}

static bool linux_apply_transaction_rollback(void* opaque, unsigned int phases) {
    LinuxApplyTransactionContext* context = (LinuxApplyTransactionContext*)opaque;
    if (!context || !context->gpu || !context->ceiling) return false;
    char rollback[256] = {};
    phases = scalar_curve_rollback_phases(context->scalarReview, phases, LINUX_MUTATION_GPU_OFFSET);
    if (context->fanRefusedBeforeWrite) phases &= ~(unsigned int)LINUX_MUTATION_FAN;
    if (context->memRefusedBeforeWrite || context->releaseMemoryVerifyOnly)
        phases &= ~(unsigned int)LINUX_MUTATION_MEM_OFFSET;
    if (context->vfBaselineResetAttempted) phases |= LINUX_MUTATION_CURVE;
    if (!phases) return true;
    return linux_backend_restore_snapshot(context->gpu, *context->ceiling, context->snapshot,
                                          phases, rollback, sizeof(rollback));
}

static int phase_count(unsigned int phases) {
    int count = 0;
    while (phases) { count += (int)(phases & 1u); phases >>= 1; }
    return count;
}

bool linux_backend_capture_apply_snapshot(LinuxGpuState* g, const DesiredSettings* d,
    LinuxHardwareSnapshot* snapshot, char* err, size_t errSize,
    const DesiredSettings* previous, const DesiredSettings* committed) {
    DesiredSettings upgraded{};
    if (d) { upgraded = *d; service_upgrade_legacy_scalar_scope(previous, &upgraded); d = &upgraded; }
    if (!linux_backend_capture_snapshot(g, snapshot, err, errSize)) return false;
    const DesiredSettings* plannedHw = d;
    gc_u32 releaseSurfaces = 0u;
    bool releaseVerifyOnly = false;
    ServiceScopedApplyPlan scopedPlan{};
    if (d && d->applicationScope != DESIRED_SCOPE_LEGACY) {
        if (!linux_apply_resolve_scoped_memory(g, d, previous, snapshot, &scopedPlan,
                &releaseSurfaces, err, errSize, &releaseVerifyOnly))
            return false;
        plannedHw = &scopedPlan.hardware;
        committed = &scopedPlan.owned;
    } else if (!linux_apply_resolve_legacy_memory_release(g, d, previous, committed,
            &releaseSurfaces, err, errSize, &releaseVerifyOnly)) {
        return false;
    }
    if (!linux_apply_prepare_memory_snapshot(g, plannedHw, snapshot, releaseSurfaces, releaseVerifyOnly, err, errSize))
        return false;
    const bool plansMem = (plannedHw && plannedHw->hasMemOffset) || releaseSurfaces != 0u;
    if (g->vfEverObserved && !snapshot->curveValid && plansMem && (!plannedHw || !plannedHw->resetOcBeforeApply)) {
        if (err && errSize) gc_strlcpy(err, errSize,
            "VF curve state became unavailable after snapshot capture; refusing memory write");
        return false;
    }
    return linux_bind_previous_graphics_snapshot(g, plannedHw, previous, committed, snapshot, err, errSize) &&
        linux_bind_graphics_snapshot(g, plannedHw, snapshot, err, errSize);
}

LinuxMutationResult linux_backend_apply(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* d,
                                        const DesiredSettings* previousIntent,
                                        const DesiredSettings* committedIntent,
                                        char* result, size_t resultSize,
                                        const LinuxHardwareSnapshot* rollbackSnapshot) {
    DesiredSettings upgraded{};
    if (d) {
        upgraded = *d;
        const gc_u32 kept = service_upgrade_legacy_scalar_scope(previousIntent, &upgraded);
        if (upgraded.applicationScope != d->applicationScope)
            lb_log("apply: legacy request upgraded to scope=%u kept mem=%d power=%d fan=%d\n",
                   (unsigned)upgraded.applicationScope, (kept & SERVICE_LEGACY_UPGRADE_KEPT_MEM) ? 1 : 0,
                   (kept & SERVICE_LEGACY_UPGRADE_KEPT_POWER) ? 1 : 0,
                   (kept & SERVICE_LEGACY_UPGRADE_KEPT_FAN) ? 1 : 0);
        d = &upgraded;
    }
    LinuxHardwareSnapshot snapshot = {};
    char preflight[256] = {};
    // Record what this transaction is LEAVING before any phase runs, so
    // rollback can tell "restoring an ordinary overclock" from "restoring a
    // curve whose safety came entirely from a pin" (CT-07).
    linux_apply_ceiling_begin(ceiling, previousIntent);
    g->memoryAttemptedSurfaces = 0u;
    g->permittedApplyMemMask = 0u;
    const bool hadCurveBeforeRefresh = g->vfSnapshotFresh || (rollbackSnapshot && rollbackSnapshot->curveValid);
    linux_backend_refresh(g);
    if (!linux_backend_capture_snapshot(g, &snapshot, preflight, sizeof(preflight))) {
        LinuxMutationResult mutation = {};
        if (result) gc_strlcpy(result, resultSize, preflight);
        return mutation;
    }
    gc_u32 releaseMemorySurfaces = 0u;
    bool releaseMemoryVerifyOnly = false;
    ServiceScopedApplyPlan scopedPlan{};
    if (d && d->applicationScope != DESIRED_SCOPE_LEGACY) {
        if (!linux_apply_resolve_scoped_memory(g, d, previousIntent, &snapshot, &scopedPlan,
                &releaseMemorySurfaces, preflight, sizeof(preflight), &releaseMemoryVerifyOnly)) {
            LinuxMutationResult mutation{}; if (result) gc_strlcpy(result, resultSize, preflight); return mutation;
        }
        d = &scopedPlan.hardware; committedIntent = &scopedPlan.owned;
        ceiling.scopedCurveTransition = scopedPlan.releasesCurveCeiling;
    } else if (!linux_apply_resolve_legacy_memory_release(g, d, previousIntent, committedIntent,
            &releaseMemorySurfaces, preflight, sizeof(preflight), &releaseMemoryVerifyOnly)) {
        LinuxMutationResult mutation{}; if (result) gc_strlcpy(result, resultSize, preflight); return mutation;
    }
    if (!linux_apply_prepare_memory_snapshot(g, d, &snapshot, releaseMemorySurfaces,
            releaseMemoryVerifyOnly, preflight, sizeof(preflight)) ||
        !linux_apply_pin_rollback_snapshot(g, &snapshot, rollbackSnapshot, d,
            releaseMemorySurfaces, hadCurveBeforeRefresh, preflight, sizeof(preflight), releaseMemoryVerifyOnly)) {
        LinuxMutationResult mutation{}; if (result) gc_strlcpy(result, resultSize, preflight); return mutation;
    }
    const int graphicsRouteOverride = d && d->applicationScope != DESIRED_SCOPE_LEGACY
        ? (scopedPlan.graphicsOffsetViaVf ? 2 : 1) : 0;
    DesiredSettings combinedGraphics{};
    const bool retainedCurveIntent =
        d && !d->resetOcBeforeApply &&
        d->applicationScope == DESIRED_SCOPE_LEGACY &&
        d->hasGpuOffset && desired_named_graphics_surface(*d) == 0 &&
        committedIntent &&
        ((committedIntent->hasLock && committedIntent->lockMode != LOCK_MODE_NONE &&
          committedIntent->lockMHz > 0) ||
         service_desired_has_curve_point(committedIntent));
    if (retainedCurveIntent) {
        // A legacy GPU-offset request that keeps a retained FLATTEN/HARD lock
        // or retained explicit curve edits must compose the scalar into the VF
        // curve alongside those retained constraints; routing it through the
        // dedicated NVML scalar erases positive edits/anchors and lets the
        // scalar lift retained lock ceilings or absolute point targets.
        combinedGraphics = *d;
        combinedGraphics.hasGpuOffset = committedIntent->hasGpuOffset;
        combinedGraphics.gpuOffsetMHz = committedIntent->gpuOffsetMHz;
        combinedGraphics.gpuOffsetExcludeLowCount = committedIntent->gpuOffsetExcludeLowCount;
        desired_graphics_precision_copy(&combinedGraphics, *committedIntent);
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
            desired_curve_point_copy(&combinedGraphics, committedIntent, ci);
        service_scoped_copy_lock(&combinedGraphics, *committedIntent);
        combinedGraphics.lockTracksAnchor = false;
        d = &combinedGraphics;
        lb_log("apply: composing legacy %+d MHz GPU offset into VF curve to preserve retained lock/explicit points\n",
               d->gpuOffsetMHz);
    }
    if (!linux_bind_previous_graphics_snapshot(g, d, previousIntent, committedIntent,
            &snapshot, preflight, sizeof(preflight)) ||
        !linux_bind_graphics_snapshot(g, d, &snapshot, preflight, sizeof(preflight))) {
        LinuxMutationResult mutation{};
        if (result) gc_strlcpy(result, resultSize, preflight);
        return mutation;
    }
    const bool liveCurveShaped = linux_curve_has_nonzero_offsets(
        g->curve, g->freqOffsets,
        g->vfOffsetsHzValid ? g->freqOffsetsHz : nullptr, g->vfOffsetsHzValid);
    const bool hasCurveWorkPre = desired_has_curve_write(d) ||
        (committedIntent && desired_has_curve_write(committedIntent));
    const bool vfBaselineReset = linux_apply_needs_vf_baseline_reset(
        d, hasCurveWorkPre, liveCurveShaped);
    if (vfBaselineReset) ceiling.scopedCurveTransition = true;
    ceiling.outgoingCeilingMHz = linux_outgoing_ceiling_mhz(g, previousIntent);
    AuthoringModeledPrecheckContext modeledCtx = linux_apply_build_modeled_context(
        g, d, snapshot, ceiling.outgoingCeilingMHz, ceiling.scopedCurveTransition);
    ScalarCurveSubmissionReview scalarReview{};
    const gc_u32 graphicsDomains = SERVICE_MUTATION_DOMAIN_GPU_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE |
        SERVICE_MUTATION_DOMAIN_LOCK | SERVICE_MUTATION_DOMAIN_RESET_BASELINE;
    if (!linux_authoring_scalar_transition_precheck(g, d, snapshot, scalarReview, preflight, sizeof(preflight), &modeledCtx, vfBaselineReset) ||
        !linux_graphics_apply_precheck(g, d, (service_desired_mutation_domains(d) & graphicsDomains) != 0,
            preflight, sizeof(preflight), scalarReview.outgoingSurface != 0)) {
        LinuxMutationResult mutation{};
        if (result) gc_strlcpy(result, resultSize, preflight);
        return mutation;
    }
    if (!linux_backend_preflight(g, ceiling, d, &snapshot, preflight, sizeof(preflight), graphicsRouteOverride)) {
        LinuxMutationResult mutation = {};
        if (result) gc_strlcpy(result, resultSize, preflight[0] ? preflight : "Apply preflight failed");
        return mutation;
    }
    bool hardLock = d->hasLock && d->lockMode == LOCK_MODE_HARD && d->lockMHz > 0;
    LinuxApplyTransactionContext context = {g, &ceiling, d, &snapshot, committedIntent,
        previousIntent, {}, {}, d->fanPercent, false, false, false, vfBaselineReset, false, false, false, graphicsRouteOverride, {}, {}, {}};
    context.scalarReview = scalarReview;
    context.modeledContext = modeledCtx;
    context.releaseMemoryVerifyOnly = releaseMemoryVerifyOnly;
    context.releaseMemorySurfaces = releaseMemorySurfaces;
    gc_u32 requestedDomains = service_desired_mutation_domains(d);
    int cleanupPointCount = 0;
    context.transitionBuild =
        d->applicationScope == DESIRED_SCOPE_LEGACY &&
        (requestedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) != 0 && committedIntent;
    LinuxCurveTargetBuildResult curveBuild =
        linux_apply_build_curve(&context, &cleanupPointCount);
    context.plannedBuild = curveBuild;
    if (curveBuild.failed) {
        LinuxMutationResult mutation{};
        const DesiredSettings* planned = context.transitionBuild ? committedIntent : d;
        const CurvePlanResult plan = linux_backend_curve_plan(g, planned,
            &snapshot, context.curveTargets, context.curveMask);
        if (result) {
            if (curve_plan_lead_issue(plan))
                curve_plan_format_message(plan, true, result, resultSize);
            else
                gc_strlcpy(result, resultSize, "Exact VF targets could not be resolved. Nothing was changed.");
        }
        return mutation;
    }
    // A curve request the shared planner PROVES infeasible (a flatten below a
    // pre-tail point, an anchor or tail beyond the range, a floor or foreign
    // point) is refused here, before any phase can write.
    {
        const DesiredSettings* planned =
            context.transitionBuild ? committedIntent : d;
        const bool curveWork = curveBuild.pointCount > 0 || service_desired_has_curve_point(planned) ||
            (planned->hasLock && planned->lockMHz > 0);
        if (curveWork) {
            const CurvePlanResult plan = linux_backend_curve_plan(g, planned,
                &snapshot, context.curveTargets, context.curveMask);
            if (plan.disposition == CURVE_PLAN_REFUSED) {
                LinuxMutationResult mutation = {};
                if (result) curve_plan_format_message(plan, true, result, resultSize);
                lb_log("apply: curve plan refused before any write (%s)\n",
                       curve_plan_reason_name(curve_plan_lead_issue(plan)->reason));
                return mutation;
            }
        }
    }
    context.composedGpuOffset = curveBuild.composedGpuOffset;
    const bool clearStaleGpuOffset = linux_composed_offset_must_clear_scalar(
        curveBuild.composedGpuOffset, snapshot.gpuOffsetValid,
        snapshot.gpuOffsetMHz, d->resetOcBeforeApply);
    // resetOcBeforeApply now always zeroes the VF curve too (parity with
    // Windows), not only when a nonzero NVML scalar was cleared, so any
    // curve/lock apply over a reset baseline must rebuild from that fresh
    // readback regardless of the scalar's prior value.
    // Any other change of the scalar offset moves every point as well.
    const int scalarAfterMHz = clearStaleGpuOffset ? 0
        : d->hasGpuOffset && !curveBuild.composedGpuOffset ? d->gpuOffsetMHz : snapshot.gpuOffsetMHz;
    // The live curve answers this in full only when no earlier phase moves it: an
    // outgoing offset would refuse what fits without it, or hide what does not.
    const bool scalarMovesUnread = scalarReview.outgoingSurface || desired_named_graphics_surface(*d) ||
        !snapshot.gpuOffsetValid;
    const bool curveMovesFirst = vfBaselineReset || scalarMovesUnread || scalarAfterMHz != snapshot.gpuOffsetMHz;
    char conflictMsg[256] = {};
    const bool curveConflict = curveBuild.pointCount > 0 && !d->resetOcBeforeApply && (curveMovesFirst
        ? !scalarMovesUnread && linux_curve_targets_conflict_whatever_moves(g->curve, g->freqOffsets,
            context.curveTargets, context.curveMask, curveBuild, snapshot.gpuOffsetMHz - scalarAfterMHz,
            vfBaselineReset, conflictMsg, sizeof(conflictMsg))
        : linux_curve_targets_conflict(g, g->curve, g->freqOffsets, context.curveTargets, context.curveMask,
            curveBuild, conflictMsg, sizeof(conflictMsg)));
    if (curveConflict) {
        LinuxMutationResult mutation = {};
        if (result) gc_strlcpy(result, resultSize, conflictMsg);
        lb_log("apply: refused pre-write target conflict: %s\n", conflictMsg);
        return mutation;
    }
    context.rebuildCurveTargets = curveBuild.pointCount > 0 &&
        (d->resetOcBeforeApply || vfBaselineReset || desired_named_graphics_surface(*d) || scalarReview.outgoingSurface ||
         linux_curve_targets_rebuild_after_scalar(snapshot.gpuOffsetValid,
            snapshot.gpuOffsetMHz, d->resetOcBeforeApply, scalarAfterMHz));
    lb_log("apply: gpu offset routing composed=%d nvmlOffset=%d MHz (known=%d)"
           " reset=%d vfBaselineReset=%d clearStale=%d rebuildCurve=%d\n",
           curveBuild.composedGpuOffset ? 1 : 0, snapshot.gpuOffsetMHz,
           snapshot.gpuOffsetValid ? 1 : 0, d->resetOcBeforeApply ? 1 : 0,
           vfBaselineReset ? 1 : 0,
           clearStaleGpuOffset ? 1 : 0, context.rebuildCurveTargets ? 1 : 0);
    if (clearStaleGpuOffset && !g->nvml.setGpcClkVfOffset && !g->nvml.setClockOffsets) {
        LinuxMutationResult mutation = {};
        if (result) gc_snprintf(result, resultSize,
            "A GPU offset of %d MHz is still set and cannot be cleared; it would"
            " add to the curve's own offset", snapshot.gpuOffsetMHz);
        return mutation;
    }
    // Pre-write refusal when a non-resetting scalar request would replace an
    // existing selective VF offset (any sign) whose curve cannot be read and
    // cleared safely.
    if (!d->resetOcBeforeApply && d->hasGpuOffset &&
        !curveBuild.composedGpuOffset && desired_named_graphics_surface(*d) == 0 &&
        previousIntent && previousIntent->hasGpuOffset &&
        previousIntent->gpuOffsetExcludeLowCount > 0 && !snapshot.curveValid) {
        LinuxMutationResult mutation = {};
        if (result) gc_snprintf(result, resultSize,
            "Cannot apply %+d MHz GPU offset over an active selective VF offset"
            " because the VF curve cannot be read and cleared safely. Nothing was changed.",
            d->gpuOffsetMHz);
        return mutation;
    }
    // Pre-write refusal when a non-resetting uniform scalar would shift or
    // erase ANY unowned live VF offset (post-crash missing intent OR points
    // inside a previous selective offset's excluded prefix).
    if (!d->resetOcBeforeApply && d->applicationScope != DESIRED_SCOPE_REPLACE_PROFILE &&
        d->hasGpuOffset && d->gpuOffsetExcludeLowCount == 0 &&
        !curveBuild.composedGpuOffset && desired_named_graphics_surface(*d) == 0 &&
        snapshot.curveValid && liveCurveShaped) {
        const int incomingLockCi = (d->hasLock && d->lockCi >= 0) ? d->lockCi : -1;
        const int preservedLockCi = (!d->hasLock && d->applicationScope == DESIRED_SCOPE_LEGACY &&
            previousIntent && previousIntent->hasLock && previousIntent->lockCi >= 0)
            ? previousIntent->lockCi : -1;
        int unownedOffKHz = 0;
        const int unownedCi = linux_find_unowned_vf_scalar_conflict(
            g->curve, g->freqOffsets, g->vfMask, d, previousIntent,
            incomingLockCi >= 0 ? incomingLockCi : preservedLockCi, &unownedOffKHz);
        if (unownedCi >= 0) {
            LinuxMutationResult mutation = {};
            if (result) gc_snprintf(result, resultSize,
                "Cannot apply %+d MHz GPU offset over unowned VF offset %+d MHz at point %d"
                " without resetting the OC baseline first; reset OC or use reset-before-Apply."
                " Nothing was changed.", d->gpuOffsetMHz, unownedOffKHz / 1000, unownedCi);
            lb_log("apply: refused non-resetting %+d MHz scalar over unowned VF ci=%d (%+d kHz)\n",
                   d->gpuOffsetMHz, unownedCi, unownedOffKHz);
            return mutation;
        }
    }
    // Pre-write refusal when trusted ownership is absent and a non-resetting
    // selective VF offset would have to zero a live unowned NVML graphics
    // scalar, silently changing excluded points.
    if (!d->resetOcBeforeApply && d->applicationScope != DESIRED_SCOPE_REPLACE_PROFILE &&
        d->hasGpuOffset && d->gpuOffsetExcludeLowCount > 0 &&
        curveBuild.composedGpuOffset && clearStaleGpuOffset &&
        (!previousIntent || !previousIntent->hasGpuOffset ||
         previousIntent->gpuOffsetExcludeLowCount > 0)) {
        LinuxMutationResult mutation = {};
        if (result) gc_snprintf(result, resultSize,
            "Cannot apply selective %+d MHz GPU offset (excluding %d low point(s)) over an"
            " unowned %+d MHz GPU offset without resetting the OC baseline first; reset OC"
            " or use reset-before-Apply. Nothing was changed.",
            d->gpuOffsetMHz, d->gpuOffsetExcludeLowCount, snapshot.gpuOffsetMHz);
        lb_log("apply: refused non-resetting selective %+d MHz (excl=%d) over unowned scalar %+d MHz\n",
               d->gpuOffsetMHz, d->gpuOffsetExcludeLowCount, snapshot.gpuOffsetMHz);
        return mutation;
    }
    if (cleanupPointCount > 0) {
        lb_log("apply: added %d zero-offset cleanup point(s) for replaced "
               "VF intent\n", cleanupPointCount);
    }
    if (d->hasFan && d->fanMode == FAN_MODE_CURVE) {
        FanCurveConfig normalized = d->fanCurve;
        fan_curve_normalize(&normalized);
        char fanErr[128] = {};
        unsigned int temperature = 0;
        if (!fan_curve_validate(&normalized, fanErr, sizeof(fanErr)) ||
            !g->nvml.getTemperature ||
            g->nvml.getTemperature(g->nvmlDevice, 0, &temperature) != NVML_SUCCESS) {
            LinuxMutationResult mutation = {};
            if (result) gc_snprintf(result, resultSize,
                "Fan curve initial target preflight failed: %s",
                fanErr[0] ? fanErr : "temperature unavailable");
            return mutation;
        }
        FanRuntimeState initialRuntime = {};
        FanRuntimeDecision initialDecision = fan_runtime_next_action(
            &initialRuntime, &normalized, (int)temperature, false);
        context.fanTargetPercent = initialDecision.targetPercent;
        context.fanUseDriverAuto = initialDecision.useDriverAuto;
        lb_log("apply: fan curve initial state temp=%uC control=%s target=%d%% "
               "curveDownshift=%dC zeroRpm=%d zeroRpmGap=%dC "
               "start=%dC stop=%dC\n",
               temperature,
               context.fanUseDriverAuto ? "driver-auto" : "manual",
               context.fanTargetPercent,
               normalized.hysteresisC,
               normalized.zeroRpmEnabled ? 1 : 0,
               fan_curve_zero_rpm_hysteresis(&normalized),
               fan_curve_first_enabled_temperature(&normalized),
               fan_curve_first_enabled_temperature(&normalized) -
                   fan_curve_zero_rpm_hysteresis(&normalized));
    }
    unsigned int requested = 0;
    // F-APPLY-CEILING first, so the clamp exists before the reset drops the old
    // ceiling and before the curve write installs the new (higher) one.
    //
    // CT-01.  The phase is requested when protection is REQUIRED, not only when
    // it can be armed.  Gating on `.arm` alone meant that a GPU with no usable
    // locked-clock control simply omitted the phase and ran the unprotected
    // transition -- the refusal inside the phase body could never execute
    // because the phase was never scheduled.
    {
        ApplyClockCeilingPlan ceilingPlan =
            linux_apply_clock_ceiling_plan(g, ceiling, d, previousIntent);
        if (ceilingPlan.arm || ceilingPlan.required || scalarReview.installedGuardRequired || scalarReview.modeledCeiling.required)
            requested |= LINUX_MUTATION_LOCK_CEILING;
    }
    if (d->resetOcBeforeApply) requested |= LINUX_MUTATION_RESET_BASELINE;
    if ((d->hasGpuOffset && !curveBuild.composedGpuOffset) || clearStaleGpuOffset || scalarReview.outgoingSurface)
        requested |= LINUX_MUTATION_GPU_OFFSET;
    if (d->hasMemOffset || releaseMemorySurfaces != 0u) requested |= LINUX_MUTATION_MEM_OFFSET;
    // An inert power request owns the domain but writes nothing; see
    // linux_power_request_is_inert().
    if (d->hasPowerLimit && !linux_power_request_is_inert(d, &snapshot, g))
        requested |= LINUX_MUTATION_POWER;
    if (curveBuild.pointCount > 0)
        requested |= LINUX_MUTATION_CURVE;
    if (d->hasLock || (requested & LINUX_MUTATION_LOCK_CEILING) || scalarReview.outgoingSurface || scalarReview.deferredModeledCheck)
        requested |= LINUX_MUTATION_LOCK;
    // An inert fan request (Auto on a GPU without a controllable fan) owns the
    // domain but writes nothing; see fan_request_policy.h.  Preflight already
    // refused every other request shape on such a GPU.
    const FanRequestDisposition fanDisposition =
        linux_fan_request_disposition(d, snapshot.fanCount, &g->capability);
    const bool hadManualFan = g->ownedFanCount > 0 || g->persistedOwnedFanCount > 0 ||
        g->fanOwnershipMarkerActive ||
        (previousIntent && previousIntent->hasFan && previousIntent->fanMode != FAN_MODE_AUTO);
    if (fanDisposition == FAN_REQUEST_INERT_NO_FAN && hadManualFan) {
        LinuxMutationResult mutation = {};
        if (result) gc_strlcpy(result, resultSize,
            "Apply refused: cannot release manual fan ownership while no fans are reported");
        lb_log("apply: refused inert fan Auto release while manual fan ownership is active "
               "(owned=%u persisted=%u)\n", g->ownedFanCount, g->persistedOwnedFanCount);
        return mutation;
    }
    if (fan_request_needs_fan_surface(fanDisposition)) requested |= LINUX_MUTATION_FAN;
    else if (fanDisposition == FAN_REQUEST_INERT_NO_FAN)
        lb_log("apply: fan Auto on a GPU without a controllable fan is inert; no fan phase\n");
    if (d->hasXbarOffsetKhz || d->hasXbarMsvddOffsetUv)
        requested |= LINUX_MUTATION_XBAR;
    if (d->hasSysClkOffsetKhz) requested |= LINUX_MUTATION_SYS_CLK;
    if (d->hasVideoClkOffsetKhz) requested |= LINUX_MUTATION_VIDEO_CLK;
    LinuxMutationResult mutation = linux_execute_transaction(
        requested, linux_apply_transaction_step, linux_apply_transaction_rollback, &context);
    scalar_curve_finalize_write_evidence(context.scalarReview, LINUX_MUTATION_GPU_OFFSET, mutation);
    if (context.scalarReview.refusedWithoutWrite)
        mutation.attemptedPhases &= ~LINUX_MUTATION_GPU_OFFSET;
    if (context.fanRefusedBeforeWrite)
        mutation.attemptedPhases &= ~LINUX_MUTATION_FAN;
    if (context.memRefusedBeforeWrite || context.releaseMemoryVerifyOnly)
        mutation.attemptedPhases &= ~LINUX_MUTATION_MEM_OFFSET;
    mutation.memoryReleased = mutation.success && context.releaseMemorySurfaces != 0u &&
        (mutation.completedPhases & LINUX_MUTATION_MEM_OFFSET) != 0;
    if (mutation.attemptedPhases == 0) {
        mutation.anyWrite = false;
        if (!mutation.success) {
            mutation.rollbackAttempted = false;
            mutation.rollbackSucceeded = false;
        }
    }
    if (mutation.success && committedIntent && (requested & (LINUX_MUTATION_GPU_OFFSET | LINUX_MUTATION_RESET_BASELINE))) {
        const gc_u32 surface = desired_named_graphics_surface(*committedIntent);
        g->graphicsRecovery.ownedSurface = surface;
        g->graphicsRecovery.covered = graphics_scalar_recovery_bit(surface);
    }
    char msg[512] = {};
    gc_snprintf(msg, sizeof(msg), "%s: %d phase(s), %d failed%s%s",
                mutation.success ? "Applied" : "Apply failed",
                phase_count(mutation.attemptedPhases), phase_count(mutation.failedPhases),
                (!mutation.success && mutation.rollbackSucceeded) ? " (rolled back)" :
                (!mutation.success && mutation.rollbackAttempted) ? " (rollback uncertain)" : "",
                hardLock ? " (hard clock pin)" : "");
    if (result) gc_strlcpy(result, resultSize, msg);
    lb_log("apply: %s\n", msg);
    linux_backend_refresh(g);
    return mutation;
}

#include "linux_backend_reset.h"

// Fan setters and maintenance probes used by the daemon fan worker.
#include "linux_backend_fan_control.h"
