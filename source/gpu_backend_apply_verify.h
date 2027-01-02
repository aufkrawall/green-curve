// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_GPU_BACKEND_APPLY_VERIFY_H
#define GREEN_CURVE_GPU_BACKEND_APPLY_VERIFY_H

#include "curve_point_offset_policy.h"

// Re-evaluate the latest readback on every call, including correction passes.
// Matching a generic selective offset never excuses violating an explicit point.
// Derived MHz values are only a preview: the driver can change the base curve
// after a batch even with an unchanged (including zero) point offset.
// `stockBaseKHz` (nullable) is the apply's post-reset stock curve; a failure
// message judges a missed point against it rather than live minus programmed.
static bool apply_verify_curve_targets(const DesiredSettings* desired,
    const bool* explicitMask, const int* targetOffsets,
    bool curveRequest, bool selective, bool hasLock,
    LockMode mode, const bool* tailMask, unsigned int lockMHz,
    char* detail, size_t detailSize, const int* stockBaseKHz = nullptr,
    const bool* cleanupMask = nullptr, const bool* releasedPoints = nullptr) {
    if (!curveRequest) return true;
    // A point the request marks offset-derived carries offset intent, not
    // absolute intent, whatever routing this apply uses for the offset itself.
    // Its absolute MHz was projected over the stock base the driver reported at
    // some earlier moment -- profile save, or the last editor refresh -- and
    // under load the driver reports a different base for the same point (one
    // whole VF bin on Blackwell), so holding the readback to that number fails
    // an apply that is doing exactly what was asked.
    bool sawPoint = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        bool tail = hasLock && tailMask[ci];
        if (!desired_curve_point_present(desired, ci) && !tail) continue;
        if (g_app.curve[ci].freq_kHz == 0) {
            set_message(detail, detailSize, "Requested VF point %d has no fresh readback", ci);
            return false;
        }
        sawPoint = true;
        if (desired->curvePointCaptured[ci] && (!releasedPoints || !releasedPoints[ci])) {
            long long expected = 0;
            if (!desired_curve_point_offset_hz(desired, ci, 0, 0, &expected) ||
                !g_app.vfOffsetsHzValid || g_app.freqOffsetsHz[ci] != expected) {
                set_message(detail, detailSize,
                    "Captured VF point %d did not retain its requested programmed offset", ci);
                debug_log("curve captured verification failed: ci=%d actual=%lld target=%lld Hz valid=%d\n",
                    ci, g_app.freqOffsetsHz[ci], expected, g_app.vfOffsetsHzValid ? 1 : 0);
                return false;
            }
            continue;
        }
        if (releasedPoints && releasedPoints[ci]) {
            const int expected = targetOffsets[ci];
            const int actual = g_app.freqOffsets[ci];
            if (abs(actual - expected) > 12000 &&
                !vf_offset_zero_readback_is_benign(expected, actual, g_app.curve[ci].freq_kHz,
                    VF_PLACEHOLDER_MAX_FREQ_MHz * 1000u)) {
                set_message(detail, detailSize,
                    "Released VF point %d kept an offset of %d kHz instead of %d kHz",
                    ci, actual, expected);
                debug_log("curve released verification failed: ci=%d actual=%d target=%d kHz\n",
                    ci, actual, expected);
                return false;
            }
            continue;
        }
        // A HARD pin owns the tail frequency. The explicit pre-tail points still
        // own their own voltage/frequency targets and are checked below.
        if (tail && mode == LOCK_MODE_HARD) continue;
        const bool fromOffset = desired->curvePointFromGpuOffset[ci];
        // Same predicate as the correction loop's plan (apply_correction_policy.h).
        if (!tail && curve_point_offset_is_intent(explicitMask[ci], fromOffset, selective)) {
            const int expected = targetOffsets[ci];
            const int actual = g_app.freqOffsets[ci];
            // Preserve delta intent, including excluded points and undervolts.
            // Lower driver-clamped offsets remain safe; a higher offset must
            // not be hidden by a temperature-dependent absolute MHz preview.
            if ((long long)actual > (long long)expected + 12000) {
                set_message(detail, detailSize,
                    "VF point %d offset verified at %d kHz above requested %d kHz",
                    ci, actual, expected);
                debug_log("curve offset verification failed: ci=%d actual=%d target=%d kHz reconstructed=%d selective=%d\n",
                    ci, actual, expected,
                    fromOffset ? 1 : 0, selective ? 1 : 0);
                return false;
            }
            if ((long long)actual < (long long)expected - 12000)
                debug_log("curve offset verification: ci=%d driver limited offset to %d kHz (requested %d kHz)\n",
                    ci, actual, expected);
            continue;
        }
        unsigned int target = tail ? lockMHz : desired->curvePointMHz[ci];
        unsigned int actual = displayed_curve_mhz(g_app.curve[ci].freq_kHz);
        unsigned int tolerance = curve_point_verify_tolerance_mhz(ci);
        unsigned int delta = actual > target ? actual - target : target - actual;
        if (delta > tolerance) {
            set_curve_target_mismatch_detail(ci, actual, target, tail, stockBaseKHz, detail, detailSize);
            debug_log("curve verification failed: ci=%d actual=%u target=%u explicit=%d tail=%d reconstructed=%d selective=%d delta=%u tol=%u\n",
                ci, actual, target, explicitMask[ci] ? 1 : 0, tail ? 1 : 0,
                fromOffset ? 1 : 0, selective ? 1 : 0, delta, tolerance);
            return false;
        }
    }
    if (!sawPoint && cleanupMask) {
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            if (!cleanupMask[ci]) continue;
            if (g_app.curve[ci].freq_kHz == 0) {
                set_message(detail, detailSize, "Cleared VF point %d has no fresh readback", ci);
                return false;
            }
            const int expected = targetOffsets[ci];
            const int actual = g_app.freqOffsets[ci];
            if ((long long)actual > (long long)expected + 12000 ||
                (long long)actual < (long long)expected - 12000) {
                set_message(detail, detailSize,
                    "Cleared VF point %d verified at %d kHz (expected %d kHz)",
                    ci, actual, expected);
                return false;
            }
            sawPoint = true;
        }
    }
    if (!sawPoint) set_message(detail, detailSize, "No requested VF points could be verified");
    return sawPoint;
}
#endif
