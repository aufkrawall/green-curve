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

// Before writing a positive dedicated NVML scalar offset on a non-resetting
// transition (including selective VF -> uniform scalar on split backends),
// clear any positive-only live VF curve offsets so the scalar does not
// temporarily stack on top of the outgoing VF curve (caught by the extended
// Turing random walk: +82 MHz VF + +66 MHz scalar spiked uncapped to 2175 MHz
// before the VF batch cleared the old delta). Negative offsets or an active
// FLATTEN are left untouched here because clearing them would raise clocks
// rather than lower them.
static bool apply_clear_positive_vf_before_scalar(
    const DesiredSettings* desired, bool shouldApplyGpuOffset,
    int targetGpuOffsetkHz,
    const bool* originalCurvePopulated, const int* originalCurveOffsets,
    int* currentAppliedGpuOffsetMHz, int* currentActiveExcludeLowCount,
    bool* hardwareWriteAttemptedOut, bool* gpuAppliedOut,
    char* result, size_t resultSize) {
    if (!desired || desired->resetOcBeforeApply || !shouldApplyGpuOffset ||
        targetGpuOffsetkHz <= 0 ||
        desired_named_graphics_surface(*desired) != 0 ||
        g_app.lockMode == LOCK_MODE_FLATTEN) {
        return true;
    }
    int zeroOffsets[VF_NUM_POINTS] = {};
    bool posMask[VF_NUM_POINTS] = {};
    int posCount = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!originalCurvePopulated[ci]) continue;
        if (originalCurveOffsets[ci] < 0) return true;
        if (originalCurveOffsets[ci] > 0) {
            posMask[ci] = true;
            ++posCount;
        }
    }
    if (posCount == 0) return true;
    if (hardwareWriteAttemptedOut) *hardwareWriteAttemptedOut = true;
    debug_log("apply: clearing %d positive VF offset(s) before +%d kHz dedicated scalar"
              " to avoid uncapped stacking\n", posCount, targetGpuOffsetkHz);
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

#endif
