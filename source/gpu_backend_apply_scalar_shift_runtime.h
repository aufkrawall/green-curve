// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_GPU_BACKEND_APPLY_SCALAR_SHIFT_RUNTIME_H
#define GREEN_CURVE_GPU_BACKEND_APPLY_SCALAR_SHIFT_RUNTIME_H

#include "curve_authoring_targets.h"

// The pre-write readback boundary for retained NVML-shift evidence. Kept out
// of the pure policy header so fixtures can execute its decisions without
// application state or GPU libraries.
static bool apply_scalar_shift_precheck_before_writes(const DesiredSettings* desired,
                                                      char* result, size_t resultSize) {
    if (!apply_scalar_shift_needs_precheck(desired, vf_curve_global_gpu_offset_supported()))
        return true;
    char scalarReadDetail[128] = {};
    nvml_read_clock_offsets(scalarReadDetail, sizeof(scalarReadDetail));
    bool offsetsOk = false;
    if (!read_live_curve_snapshot_settled(1, 0, &offsetsOk) || !offsetsOk) {
        set_message(result, resultSize,
            "Cannot read a fresh curve to validate the GPU-offset measurement. Nothing was changed.");
        debug_log("nvml shift: REFUSED before any write; fresh curve or offsets unavailable\n");
        return false;
    }
    return apply_provenance_scalar_shift_precheck(desired, g_app.readback.gpuOffset,
        g_app.gpuClockOffsetkHz, g_app.curve, result, resultSize);
}

// How many low points the outgoing offset leaves out is known when it is our own
// one.  Guessed from the curve it comes out wrong where points were set one by
// one, and the old offset would stay under the new one.
static int apply_outgoing_exclude_count(int outgoingMHz) {
    const int seen = current_applied_gpu_offset_excludes_low_points() ? g_app.appliedGpuOffsetExcludeLowCount : 0;
    int ownMHz = 0, ownExclude = 0;
    if (!service_active_desired_gpu_offset_fallback(&ownMHz, &ownExclude) || ownMHz != outgoingMHz ||
        seen <= 0 || seen == ownExclude) return seen;
    debug_log("outgoing offset %d MHz: leaves out %d low point(s), not %d as read from the curve\n",
        outgoingMHz, ownExclude, seen);
    return ownExclude;
}

// An offset that lives in the VF table also sits on the low points nobody can set
// one by one.  When the new settings bring none, those points go back to stock.
static void apply_release_own_floor_offsets(const DesiredSettings* desired, const bool* populated,
    const int* offsetsKHz, int* targetKHz, bool* mask) {
    const int ownMHz = service_own_gpu_offset_mhz();
    if (!vf_curve_global_gpu_offset_supported() || !desired->hasGpuOffset || desired->gpuOffsetMHz != 0 || ownMHz == 0) return;
    int released = 0;
    for (int ci = 0; ci < g_app.vfFloorBinding.floor.floorEnd && ci < VF_NUM_POINTS; ++ci) {
        // A memory change marks every point to keep what it has; only a new target counts.
        if ((mask[ci] && targetKHz[ci] != offsetsKHz[ci]) || !populated[ci] || offsetsKHz[ci] != ownMHz * 1000 ||
            !(g_app.vfMask[ci / 8] & (1u << (ci % 8)))) continue;
        mask[ci] = true;
        targetKHz[ci] = 0;
        ++released;
    }
    if (released) debug_log("apply: %d low VF point(s) still carry the outgoing %+d MHz offset; clearing them\n",
        released, ownMHz);
}

// The points the curve write after an offset change sets anew, whatever they have
// now.  Exact settings keep points nobody named as they are.
static void apply_points_set_after_offset(const DesiredSettings* desired, const bool* lockedTail,
    int excludeLowCount, bool* mask) {
    const bool exact = curve_authoring_needs_exact_targets(desired);
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
        mask[ci] = !exact || lockedTail[ci] || desired_curve_point_present(desired, ci) ||
            gpu_offset_component_mhz_for_point(ci, 1, excludeLowCount) != 0;
}

// The same for an offset control the request names.  Settings bound to the curve were
// reviewed before the first write (scalar_curve_submission_plan()): there a rise over
// points to be lowered needs an installed clock limit.  Others come down here.
static bool apply_lower_points_before_named_rise(const DesiredSettings* desired, const bool* lockedTail,
    bool guarded, bool* wrote) {
    const gc_u32 surface = desired_named_graphics_surface(*desired);
    if (!surface || guarded || desired->authoring.topologyBound || desired->resetOcBeforeApply ||
        !nvapi_offset_rises_to((int)(desired_graphics_hz(*desired) / 1000000), graphics_scalar_recovery_bit(surface)))
        return true;
    bool writtenAgain[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
        writtenAgain[ci] = lockedTail[ci] || desired_curve_point_present(desired, ci);
    return nvapi_lower_raised_points(writtenAgain, wrote);
}

// A rise of the driver's offset also lifts the points the request sets to a clock of
// their own, up to the curve write that follows.  Without an installed clock limit
// they go down first, by what the rise would carry them above both the clock they
// have and the one they get.  Not further: a point pushed under its lower neighbours
// reads back their clock, and the curve write would start from a wrong base.
static bool apply_hold_own_points_before_rise(const DesiredSettings* desired, const bool* lockedTail,
    const bool* ownPoints, int targetkHz, bool guarded, bool* wrote) {
    const int livekHz = g_app.readback.gpuOffset ? g_app.gpuClockOffsetkHz : 0;
    const int risekHz = targetkHz - livekHz;
    if (guarded || risekHz <= 0 || vf_curve_global_gpu_offset_supported() || desired->authoring.topologyBound ||
        desired_named_graphics_surface(*desired)) return true;
    int targets[VF_NUM_POINTS] = {};
    bool mask[VF_NUM_POINTS] = {};
    int count = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!g_app.curve[ci].freq_kHz || !(lockedTail[ci] || ownPoints[ci]) ||
            !(g_app.vfMask[ci / 8] & (1u << (ci % 8)))) continue;
        if (lockedTail[ci] && desired->lockMode != LOCK_MODE_FLATTEN) continue;
        const long long livePoint = g_app.curve[ci].freq_kHz;
        const long long next = (lockedTail[ci] ? desired->lockMHz : desired->curvePointMHz[ci]) * 1000ll;
        const long long excess = livePoint + risekHz - (livePoint > next ? livePoint : next);
        if (excess <= 15000) continue;  // no more than the rounding to a clock step
        targets[ci] = clamp_freq_delta_khz((int)(g_app.freqOffsets[ci] - excess));
        mask[ci] = true;
        ++count;
    }
    if (!count) return true;
    *wrote = true;
    bool ok = false;
    for (int round = 0; !ok && round < 2; ++round) ok = apply_curve_offsets_verified(targets, mask, 2);
    debug_log("own points: held %d under the GPU offset's rise %d -> %d kHz ok=%d%s\n",
        count, livekHz, targetkHz, ok ? 1 : 0, ok ? "" : "; the offset stays as it is");
    return ok;
}

// Before writing a dedicated NVML scalar offset of ANY sign (+, 0, or -) on a
// non-resetting transition (including selective VF -> uniform scalar and
// mixed-sign curves on split backends), clear every positive live VF curve
// offset while leaving negative offsets (protective UV points and FLATTEN
// tails) untouched. A negative point elsewhere on the curve must never
// suppress cleanup of positive offsets, because clearing positive offsets only
// lowers clocks and leaving them in place lets the incoming scalar stack or
// turn a requested underclock into a net overclock.
static bool apply_clear_positive_vf_before_scalar(
    const DesiredSettings* desired, bool shouldApplyGpuOffset,
    int targetGpuOffsetkHz,
    const bool* originalCurvePopulated, const int* originalCurveOffsets,
    int* currentAppliedGpuOffsetMHz, int* currentActiveExcludeLowCount,
    bool* hardwareWriteAttemptedOut, bool* gpuAppliedOut,
    char* result, size_t resultSize) {
    if (!desired || desired->resetOcBeforeApply || !shouldApplyGpuOffset ||
        desired_named_graphics_surface(*desired) != 0) {
        return true;
    }
    int zeroOffsets[VF_NUM_POINTS] = {};
    bool posMask[VF_NUM_POINTS] = {};
    int posCount = 0;
    int negCount = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!originalCurvePopulated[ci]) continue;
        if (originalCurveOffsets[ci] < 0) {
            ++negCount;
        } else if (originalCurveOffsets[ci] > 0) {
            posMask[ci] = true;
            ++posCount;
        }
    }
    if (posCount == 0) return true;
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
    debug_log("apply: clearing %d positive VF offset(s) before +%d kHz dedicated scalar"
              " to avoid stacking (preserving %d negative point(s))\n",
              posCount, targetGpuOffsetkHz, negCount);
    if (!apply_curve_offsets_verified(zeroOffsets, posMask, 2)) {
        set_message(result, resultSize,
            "Failed to clear outgoing VF curve offsets before applying the GPU offset");
        return false;
    }
    if (currentActiveExcludeLowCount && *currentActiveExcludeLowCount > 0) {
        if (currentAppliedGpuOffsetMHz) *currentAppliedGpuOffsetMHz = 0;
        *currentActiveExcludeLowCount = 0;
        g_app.appliedGpuOffsetMHz = 0;
        g_app.appliedGpuOffsetExcludeLowCount = 0;
    }
    if (gpuAppliedOut) *gpuAppliedOut = true;
    return true;
}

// True when a non-resetting legacy uniform NVML scalar offset replaces the
// prior curve/points and must zero any remaining outgoing negative VF offsets
// (e.g. a protective explicit point or selective underclock) after the scalar
// write completes, so clocks never rise before the scalar lands and no stale
// negative VF delta remains afterwards.
static inline bool apply_legacy_scalar_replaces_curve_offsets(
    const DesiredSettings* desired, bool hasCurveEdits, bool hasLock,
    bool haveNonZeroCurveOffsets) {
    return desired && !desired->resetOcBeforeApply &&
        desired->applicationScope == DESIRED_SCOPE_LEGACY &&
        desired->hasGpuOffset && desired->gpuOffsetExcludeLowCount == 0 &&
        !hasCurveEdits && !hasLock && haveNonZeroCurveOffsets &&
        desired_named_graphics_surface(*desired) == 0;
}

#endif
