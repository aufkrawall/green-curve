// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
#include "service_own_offset_on_curve.h"
// Keep user-visible outcome reporting separate from clock submission ordering.
// A GPU-wide offset that lives in the VF table counts as applied once most of
// the curve carries it.  Points the driver kept lower are safe, but they are not
// what was asked for: say how many follow, and return how many do not.
static int apply_note_uniform_offset_shortfall(int offsetMHz, char* summary, size_t summarySize) {
    if (!vf_curve_global_gpu_offset_supported()) return 0;
    int followed = 0, short_ = 0, firstShortCi = -1, untouchable = 0;
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        const int ci = g_app.visibleMap[vi];
        if (g_app.curve[ci].freq_kHz == 0 || vf_point_in_flat_floor(g_app.vfFloorBinding.floor, g_app.curve, ci)) continue;
        if (abs(g_app.freqOffsets[ci] - offsetMHz * 1000) <= offset_reading_tolerance_khz(offsetMHz * 1000)) { ++followed; continue; }
        // Never written, or a placeholder without a clock of its own: nothing is missing.
        if (!(g_app.vfMask[ci / 8] & (1u << (ci % 8))) ||
            vf_offset_zero_readback_is_benign(offsetMHz * 1000, g_app.freqOffsets[ci], g_app.curve[ci].freq_kHz,
                VF_PLACEHOLDER_MAX_FREQ_MHz * 1000u)) {
            ++untouchable;
            continue;
        }
        ++short_;
        if (firstShortCi < 0) firstShortCi = ci;
    }
    if (untouchable) debug_log("uniform offset: %d point(s) the driver does not let anyone move are not counted\n", untouchable);
    if (short_ == 0) return 0;
    debug_log("uniform offset: %d of %d points follow %+d MHz; first other point %d has %d kHz\n",
        followed, followed + short_, offsetMHz, firstShortCi, g_app.freqOffsets[firstShortCi]);
    gc_appendf(summary, summarySize, strlen(summary), " %+d MHz offset: %d of %d curve points follow it.",
        offsetMHz, followed, followed + short_);
    return short_;
}

// A point without a clock of its own in the request is judged by its offset: its
// clock says nothing, and an offset of earlier settings would stay unnoticed.
static bool apply_untargeted_points_hold(const DesiredSettings& verified, const bool* mask,
    const int* targetKHz, char* why, size_t whySize, const bool* lockedTailMask = nullptr) {
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!mask[ci] || (lockedTailMask && lockedTailMask[ci]) ||
            g_app.curve[ci].freq_kHz == 0 || desired_curve_point_present(&verified, ci) ||
            abs(g_app.freqOffsets[ci] - targetKHz[ci]) <= 1000 ||
            vf_offset_zero_readback_is_benign(targetKHz[ci], g_app.freqOffsets[ci], g_app.curve[ci].freq_kHz,
                VF_PLACEHOLDER_MAX_FREQ_MHz * 1000u)) continue;
        set_message(why, whySize, "VF point %d kept an offset of %d MHz instead of %d MHz",
            ci, g_app.freqOffsets[ci] / 1000, targetKHz[ci] / 1000);
        debug_log("curve verification: %s\n", why);
        return false;
    }
    return true;
}

static bool apply_report_outcome(LockMode lockMode, int failCount, int successCount,
    int userBoostFailed, int flattenFailed, ULONGLONG applyStartTickMs, bool partialApplyRisk,
    const char* failureDetails, const char* curveVerifySummary, char* result, size_t resultSize,
    gc_u32* outcomeSeverityOut) {
    // The verify counters are the only place the difference between "did what
    // was asked" and "committed something close to it" exists; the summary text
    // below already reports it to a human, and this reports it to the client.
    gc_u32 outcomeSeverity = service_apply_outcome_severity_for_lock_mode(
        lockMode == LOCK_MODE_HARD, failCount, userBoostFailed, flattenFailed);
    if (outcomeSeverityOut) *outcomeSeverityOut = outcomeSeverity;
    const ULONGLONG applyElapsedMs = GetTickCount64() - applyStartTickMs;
    debug_log("apply outcome: severity=%s failCount=%d successCount=%d boostUnmatched=%d flattenUnmatched=%d elapsedMs=%llu budgetMs=%lu%s\n",
        service_outcome_severity_name(outcomeSeverity), failCount, successCount,
        userBoostFailed, flattenFailed, (unsigned long long)applyElapsedMs,
        (unsigned long)SERVICE_APPLY_HANDLER_BUDGET_MS,
        applyElapsedMs > SERVICE_APPLY_HANDLER_BUDGET_MS
            ? " OVER-BUDGET (the client has already timed out)" : "");
    if (successCount == 0 && failCount == 0) {
        set_message(result, resultSize, "No setting changes needed.");
    } else if (failCount == 0) {
        set_message(result, resultSize, "Applied %d setting changes successfully.%s", successCount, curveVerifySummary);
    } else {
        char logErr[256] = {};
        bool logWritten = write_error_report_log("Setting apply reported one or more failures", failureDetails, logErr, sizeof(logErr));
        if (failureDetails[0]) {
            set_message(result, resultSize, "%sApplied %d OK, %d failed: %s%s%s",
                partialApplyRisk ? "Live state may now be a mixed partial apply. " : "",
                successCount,
                failCount,
                failureDetails,
                logWritten ? " See " : "",
                logWritten ? error_log_path() : "");
        } else {
            set_message(result, resultSize, "%sApplied %d OK, %d failed.%s%s",
                partialApplyRisk ? "Live state may now be a mixed partial apply. " : "",
                successCount,
                failCount,
                logWritten ? " See " : "",
                logWritten ? error_log_path() : "");
        }
        if (!logWritten && logErr[0]) {
            debug_log("failed to write error report: %s\n", logErr);
        }
    }
    return failCount == 0;
}
