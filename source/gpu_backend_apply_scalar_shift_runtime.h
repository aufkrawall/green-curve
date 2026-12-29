// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_GPU_BACKEND_APPLY_SCALAR_SHIFT_RUNTIME_H
#define GREEN_CURVE_GPU_BACKEND_APPLY_SCALAR_SHIFT_RUNTIME_H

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
