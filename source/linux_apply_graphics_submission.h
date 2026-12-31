// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
// Included after the transaction context and baseline helpers.
static bool linux_apply_graphics_baseline(LinuxApplyTransactionContext* context) {
    if (!context || !context->gpu || !context->desired || !context->ceiling) {
        lb_log("linux_apply: graphics baseline refused without a ceiling transaction\n");
        return false;
    }
    auto* g = context->gpu;
    auto& review = context->scalarReview;
    if (!linux_release_graphics_handoff(g, context->desired, review, context->ceiling->armed)) return false;
    DesiredSettings baseline = *context->desired;
    if (review.outgoingSurface && !desired_named_graphics_surface(baseline)) {
        // Reset the known owned API; a preferred getter is not authority to
        // mutate another API that this transaction did not prepare.
        baseline.hasGpuOffset = 1; baseline.gpuOffsetMHz = 0;
        baseline.authoring.graphicsPrecise = 1; baseline.authoring.graphicsOffsetHz = 0;
        baseline.authoring.graphicsSurface = review.outgoingSurface == CLOCK_OFFSET_SURFACE_P0
            ? DESIRED_GRAPHICS_P0 : DESIRED_GRAPHICS_GLOBAL;
    }
    if (!linux_apply_reset_baseline(g, *context->ceiling, &baseline)) return false;
    const gc_u32 incoming = desired_named_graphics_surface(*context->desired);
    if (incoming && review.beforeValid) {
        // This is an authorized zero from the baseline, not a new drift sample.
        if (!linux_named_graphics_matches(g, incoming, 0)) return false;
        review.beforeHz = 0;
    }
    return true;
}
// Clear positive live VF curve offsets before writing a non-resetting NVML
// graphics scalar on split scalar/VF backends (any incoming sign: clearing
// positive offsets only lowers clocks). Negative offsets stay untouched before
// the scalar write so protective UV points and FLATTEN tails are never raised
// early; superseded negative components are cleared AFTER the scalar lands.
static bool linux_clear_positive_vf_before_scalar(LinuxApplyTransactionContext* context) {
    LinuxGpuState* g = context->gpu;
    const DesiredSettings* d = context->desired;
    if (!d || d->resetOcBeforeApply || !d->hasGpuOffset ||
        context->composedGpuOffset || desired_named_graphics_surface(*d) != 0) {
        return true;
    }
    if (!context->snapshot || !context->snapshot->curveValid) {
        const bool outgoingSelective = context->previousIntent &&
            context->previousIntent->hasGpuOffset &&
            context->previousIntent->gpuOffsetExcludeLowCount > 0;
        if (outgoingSelective) {
            lb_log("apply: refusing %+d MHz scalar over selective VF offset; curve snapshot unavailable\n",
                   d->gpuOffsetMHz);
            return false;
        }
        return true;
    }
    int zeroTargets[VF_NUM_POINTS] = {};
    gc_i64 zeroHz[VF_NUM_POINTS] = {};
    bool posMask[VF_NUM_POINTS] = {};
    int posCount = 0;
    int negCount = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!g->curve[ci].freq_kHz) continue;
        if (g->freqOffsets[ci] < 0) {
            ++negCount;
        } else if (g->freqOffsets[ci] > 0) {
            if ((g->vfMask[ci / 8] & (1u << (ci % 8))) != 0) {
                posMask[ci] = true;
                ++posCount;
            }
        }
    }
    if (posCount == 0) return true;
    lb_log("apply: clearing %d positive VF offset(s) before %+d MHz NVML scalar"
           " to avoid stacking (preserving %d negative point(s))\n",
           posCount, d->gpuOffsetMHz, negCount);
    context->vfBaselineResetAttempted = true;
    if (!apply_curve_offsets_verified(g, zeroTargets, posMask, 2, zeroHz, posMask)) {
        lb_log("apply: failed to clear positive VF offsets before scalar write\n");
        return false;
    }
    char why[160] = {};
    if (!nvapi_read_vf_snapshot(g, why, sizeof(why))) {
        lb_log("apply: VF re-read after clearing positive offsets failed (%s)\n", why);
        return false;
    }
    return true;
}

// After writing a non-resetting dedicated NVML graphics scalar, clear any
// remaining superseded VF offsets owned by the outgoing GPU-offset component
// (all sign combinations: +->0, +->-, -->+, -->0, -->-), while preserving
// incoming/preserved lock tails and unrelated explicit curve edits on legacy
// updates.
static bool linux_clear_superseded_vf_after_scalar(LinuxApplyTransactionContext* context) {
    LinuxGpuState* g = context->gpu;
    const DesiredSettings* d = context->desired;
    const DesiredSettings* prev = context->previousIntent;
    if (!d || d->resetOcBeforeApply || !d->hasGpuOffset ||
        context->composedGpuOffset || desired_named_graphics_surface(*d) != 0) {
        return true;
    }
    if (!prev || !prev->hasGpuOffset) return true;
    const bool replaceProfile = (d->applicationScope == DESIRED_SCOPE_REPLACE_PROFILE);
    const int prevExcl = prev->gpuOffsetExcludeLowCount > 0 ? prev->gpuOffsetExcludeLowCount : 0;
    const int incomingLockCi = (d->hasLock && d->lockCi >= 0) ? d->lockCi : -1;
    const int preservedLockCi = (!d->hasLock && d->applicationScope == DESIRED_SCOPE_LEGACY &&
        prev->hasLock && prev->lockCi >= 0) ? prev->lockCi : -1;
    const int activeLockCi = incomingLockCi >= 0 ? incomingLockCi : preservedLockCi;
    int zeroTargets[VF_NUM_POINTS] = {};
    gc_i64 zeroHz[VF_NUM_POINTS] = {};
    bool clearMask[VF_NUM_POINTS] = {};
    int clearCount = 0;
    int ordinal = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!g->curve[ci].freq_kHz) continue;
        const int ord = ordinal++;
        if (g->freqOffsets[ci] == 0) continue;
        if (activeLockCi >= 0 && ci >= activeLockCi) continue;
        if (desired_curve_point_has_target(d, ci)) continue;
        if ((g->vfMask[ci / 8] & (1u << (ci % 8))) == 0) continue;
        const bool prevExplicit = desired_curve_point_has_target(prev, ci);
        if (!replaceProfile && prevExplicit) continue;
        if (prevExcl > 0 && ord < prevExcl && !(replaceProfile && prevExplicit)) continue;
        clearMask[ci] = true;
        ++clearCount;
    }
    if (clearCount == 0) return true;
    lb_log("apply: clearing %d superseded VF offset(s) after %+d MHz NVML scalar (prevOff=%+d prevExcl=%d)\n",
           clearCount, d->gpuOffsetMHz, prev->gpuOffsetMHz, prevExcl);
    context->vfBaselineResetAttempted = true;
    if (!apply_curve_offsets_verified(g, zeroTargets, clearMask, 2, zeroHz, clearMask)) {
        lb_log("apply: failed to clear superseded VF offsets after scalar write\n");
        return false;
    }
    char why[160] = {};
    if (!nvapi_read_vf_snapshot(g, why, sizeof(why))) {
        lb_log("apply: VF re-read after clearing superseded offsets failed (%s)\n", why);
        return false;
    }
    return true;
}

// The driver's own negative offset is taken back because the new one goes into the
// VF table.  Points the request sets itself come down first, or they would run
// above both settings until the curve is written.
static bool linux_lower_requested_points_before_scalar_release(LinuxApplyTransactionContext* context) {
    LinuxGpuState* g = context->gpu;
    if (!context->snapshot || !context->snapshot->gpuOffsetValid || context->snapshot->gpuOffsetMHz >= 0 ||
        !context->snapshot->curveValid) return true;
    int zeros[VF_NUM_POINTS] = {}, count = 0;
    bool raised[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        raised[ci] = g->curve[ci].freq_kHz != 0 && g->freqOffsets[ci] > 0 &&
            (g->vfMask[ci / 8] & (1u << (ci % 8))) != 0 &&
            context->desired->hasCurvePoint[ci] && !context->desired->curvePointFromGpuOffset[ci];
        count += raised[ci] ? 1 : 0;
    }
    if (!count) return true;
    context->vfBaselineResetAttempted = true;
    const bool ok = apply_curve_offsets_verified(g, zeros, raised, 25);
    char why[160] = {};
    const bool read = nvapi_read_vf_snapshot(g, why, sizeof(why));
    lb_log("apply: lowered %d requested point(s) before the %d MHz offset is taken back ok=%d read=%d\n",
           count, context->snapshot->gpuOffsetMHz, ok ? 1 : 0, read ? 1 : 0);
    return ok && read;
}

static bool linux_apply_graphics_submission(LinuxApplyTransactionContext* context) {
    if (!context || !context->gpu || !context->desired || !context->ceiling) {
        lb_log("linux_apply: graphics submission refused without a ceiling transaction\n");
        return false;
    }
    auto* g = context->gpu;
    const auto* d = context->desired;
    auto& review = context->scalarReview;
    if (!linux_release_graphics_handoff(g, d, review, context->ceiling->armed)) return false;
    if (desired_named_graphics_surface(*d)) return linux_apply_named_graphics_offset(g, d, &review);
    // The owned named control was released explicitly. A VF component must
    // not also zero an unrelated preferred scalar through legacy routing.
    if (review.outgoingSurface && context->composedGpuOffset) return true;
    if (!context->composedGpuOffset && !linux_clear_positive_vf_before_scalar(context)) return false;
    if (context->composedGpuOffset && !linux_lower_requested_points_before_scalar_release(context)) return false;
    scalar_curve_note_write(&review, true);
    if (!nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, context->composedGpuOffset ? 0 : d->gpuOffsetMHz))
        return false;
    if (!context->composedGpuOffset && !linux_clear_superseded_vf_after_scalar(context))
        return false;
    return true;
}
static bool linux_apply_graphics_finish(LinuxApplyTransactionContext* context) {
    if (!context || !context->gpu || !context->desired || !context->ceiling) {
        lb_log("linux_apply: graphics finish refused without a ceiling transaction\n");
        return false;
    }
    if (!linux_verify_graphics_handoff(context->gpu, context->desired, context->scalarReview)) return false;
    // A verification-only phase preserves an unrelated external pin.
    if (!context->desired->hasLock && !context->ceiling->armed) return true;
    return linux_apply_write_final_lock(context->gpu, *context->ceiling,
        context->committedIntent ? context->committedIntent : context->desired);
}
