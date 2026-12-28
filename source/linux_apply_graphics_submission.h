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
// Clear positive live VF curve offsets before writing a positive non-resetting
// NVML graphics scalar on split scalar/VF backends. Negative offsets stay
// untouched so protective UV points and FLATTEN tails are never raised early.
static bool linux_clear_positive_vf_before_scalar(LinuxApplyTransactionContext* context) {
    LinuxGpuState* g = context->gpu;
    const DesiredSettings* d = context->desired;
    if (!d || d->resetOcBeforeApply || !d->hasGpuOffset || d->gpuOffsetMHz <= 0 ||
        context->composedGpuOffset || desired_named_graphics_surface(*d) != 0) {
        return true;
    }
    if (!context->snapshot || !context->snapshot->curveValid) {
        const bool outgoingSelective = context->previousIntent &&
            context->previousIntent->hasGpuOffset &&
            context->previousIntent->gpuOffsetExcludeLowCount > 0;
        if (outgoingSelective) {
            lb_log("apply: refusing +%d MHz scalar over selective VF offset; curve snapshot unavailable\n",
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
    lb_log("apply: clearing %d positive VF offset(s) before +%d MHz NVML scalar"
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
    scalar_curve_note_write(&review, true);
    return nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, context->composedGpuOffset ? 0 : d->gpuOffsetMHz);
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
