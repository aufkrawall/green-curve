// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_GPU_BACKEND_APPLY_TAIL_FLOOR_H
#define GREEN_CURVE_GPU_BACKEND_APPLY_TAIL_FLOOR_H

// The Windows apply's flatten-tail readback: the first-batch tally for the log,
// and, after a FLATTEN that did not verify, the measurement of how far the
// driver actually lowered the tail (vf_tail_floor_policy.h).  Included by
// gpu_backend_apply.cpp only, after gpu_backend_apply_lock_pretail.h.
//
// A measured limit does two things.  It is stored, so the next request is
// judged with it before anything is written (the pre-write planner, the
// post-reset backstop and the GUI's draft check all read
// vf_tail_floor_plan_khz()).  And it re-judges THIS request over the same
// post-reset stock baseline, so the failure names the clocks that would work
// instead of one point that missed.

// First-batch flatten tally, for the log only: the post-apply diagnostics
// recount the tail after correction.  One line for the first missed point and
// one summary; the correction passes log every point that stays off.
static void apply_first_batch_flatten_tally(const DesiredSettings& verifyDesired,
    bool hasLock, const bool* lockedTailMask, unsigned int lockMhz,
    int* flattenApplied, int* flattenFailed) {
    *flattenApplied = 0;
    *flattenFailed = 0;
    int firstFailedCi = -1;
    unsigned int firstFailedMHz = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (!verifyDesired.hasCurvePoint[ci] || g_app.curve[ci].freq_kHz == 0) continue;
        if (!hasLock || !lockedTailMask[ci]) continue;
        const unsigned int actualMHz = displayed_curve_mhz(g_app.curve[ci].freq_kHz);
        const unsigned int deltaMHz = actualMHz > lockMhz ? actualMHz - lockMhz : lockMhz - actualMHz;
        if (deltaMHz <= 8) {
            ++*flattenApplied;
            continue;
        }
        if (firstFailedCi < 0) {
            firstFailedCi = ci;
            firstFailedMHz = actualMHz;
        }
        ++*flattenFailed;
    }
    if (!hasLock) return;
    debug_log("flatten undervolt: target=%u MHz applied=%d failed=%d firstFailed=ci%d/%u MHz;"
              " keeping strict lock target\n",
        lockMhz, *flattenApplied, *flattenFailed, firstFailedCi, firstFailedMHz);
}

// After a FLATTEN that did not verify.  Needs an unshifted post-reset stock
// baseline: without a reset the originals carry the outgoing profile's shape,
// and after a dedicated scalar write they carry that scalar offset, not stock.
// Rewrites `detail` only when the measured depth explains the refusal.
static void apply_tail_floor_after_flatten(const DesiredSettings* desired, int lockCi,
    unsigned int lockMhz, const bool* lockedTailMask, const bool* originalCurvePopulated,
    const int* originalCurveFreqkHz, const int* originalCurveOffsets,
    const unsigned int* originalCurveVoltUv, const gc_i64* originalFreqHz,
    const gc_i64* originalOffsetsHz, ApplyLockPretailProvenance provenance,
    int excludeLow, bool wroteIncomingGpuScalar, char* detail, size_t detailSize) {
    if (!desired->resetOcBeforeApply) {
        debug_log("tail floor: not measured (no reset-to-stock baseline in this apply)\n");
        return;
    }
    if (wroteIncomingGpuScalar) {
        debug_log("tail floor: not measured (baseline carries a dedicated scalar GPU offset)\n");
        return;
    }
    int stockKHz[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ci++)
        if (originalCurvePopulated[ci]) stockKHz[ci] = originalCurveFreqkHz[ci];
    unsigned int liveKHz[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) liveKHz[ci] = g_app.curve[ci].freq_kHz;
    const int writtenKHz = vf_offset_range_flatten_floor_khz(vf_offset_range_current());
    const VfTailFloorMeasurement m = vf_tail_floor_measure(stockKHz, liveKHz,
        g_app.freqOffsets, lockedTailMask, VF_NUM_POINTS, lockCi, (long long)lockMhz * 1000,
        writtenKHz);
    debug_log("tail floor: measured=%d limited=%d samples=%d collapsed=%d notWritten=%d"
              " written=%lld effective=%lld kHz spread=%lld..%lld reached=ci%d/%lld kHz"
              " firstSample=ci%d lock=ci%d/%u MHz\n",
        m.measured ? 1 : 0, m.driverLimited ? 1 : 0, m.samples, m.collapsedOnPlateau,
        m.skippedNotWritten, m.writtenKHz, m.effectiveMinKHz, m.deepestKHz, m.shallowestKHz,
        m.reachedCi, m.reachedKHz, m.firstSampleCi, lockCi, lockMhz);
    vf_tail_floor_record_measurement(m);
    if (!m.driverLimited) return;
    // Re-judge with the depth just measured, over the same post-reset stock.
    DesiredSettings resolved = *desired;
    resolved.hasLock = true;
    resolved.lockCi = lockCi;
    resolved.lockMHz = lockMhz;
    resolved.lockMode = LOCK_MODE_FLATTEN;
    VFCurvePoint curve[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (!originalCurvePopulated[ci]) continue;
        curve[ci].freq_kHz = (unsigned int)originalCurveFreqkHz[ci];
        curve[ci].volt_uV = originalCurveVoltUv[ci];
    }
    const CurvePlanResult plan = apply_curve_plan_run(&resolved, LOCK_MODE_FLATTEN, curve,
        originalCurveOffsets, CURVE_PLAN_EVIDENCE_TRANSACTION_BASELINE, provenance, true,
        excludeLow, "post-write-measured", originalFreqHz, originalOffsetsHz);
    const CurvePlanIssue* lead = curve_plan_lead_issue(plan);
    if (plan.disposition != CURVE_PLAN_REFUSED || !lead ||
        lead->reason != CURVE_PLAN_REASON_TAIL_UNREACHABLE) {
        debug_log("tail floor: re-plan with the measured depth does not explain the failure"
                  " (disposition=%s lead=%s); keeping the verification detail\n",
            curve_plan_disposition_name(plan.disposition),
            lead ? curve_plan_reason_name(lead->reason) : "none");
        return;
    }
    curve_plan_format_message(plan, false, detail, detailSize);
}

#endif
