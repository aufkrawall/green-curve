// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_CURVE_PLAN_SUGGESTION_H
#define GREEN_CURVE_CURVE_PLAN_SUGGESTION_H

// What a refused lock could be changed to so that it applies: a clock inside
// the anchor's window, or a pin when the flatten tail cannot come down to the
// requested clock.  Pure; the GUI offers these on Apply (ui_curve_prepare.cpp)
// and types an accepted one into the editor draft, never into hardware.
//
// Offered only when every proven constraint is the lock's own (tail reach or
// anchor range): with anything else failing too, changing the clock alone
// would only trade one refusal for another.

#include "curve_feasibility_message.h"

struct CurvePlanSuggestion {
    bool setClock;           // a flatten/pin at `clockMHz` fits the window
    unsigned int clockMHz;
    bool usePin;             // pinning the requested clock would hold it
    unsigned int pinMHz;
};

static inline bool curve_plan_suggestion_any(const CurvePlanSuggestion& s) {
    return s.setClock || s.usePin;
}

static inline CurvePlanSuggestion curve_plan_suggest_fix(const CurvePlanResult& r) {
    CurvePlanSuggestion s = {};
    if (r.disposition != CURVE_PLAN_REFUSED || r.lockCi < 0 || !r.windowValid ||
        r.omittedIssues > 0) return s;
    bool lockIssue = false;
    for (int k = 0; k < r.issueCount; ++k) {
        const CurvePlanIssue& i = r.issues[k];
        if (!i.proven) continue;
        if (i.reason != CURVE_PLAN_REASON_TAIL_UNREACHABLE &&
            i.reason != CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE &&
            i.reason != CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE) return s;
        lockIssue = true;
    }
    if (!lockIssue) return s;
    if (!curve_plan_window_empty(r)) {
        const unsigned int low = curve_plan_window_low_mhz(r);
        const unsigned int high = curve_plan_window_high_mhz(r);
        unsigned int target = r.lockMHz;
        if (r.windowLowShown && target < low) {
            target = low;
            // A tail bound moves with temperature by a bin between applies;
            // suggest a clock that still holds after such a step.
            if (r.windowLowFromTail) {
                const unsigned int margin = VF_TAIL_FLOOR_SUGGEST_MARGIN_KHZ / 1000;
                target = high - low > margin ? low + margin : high;
            }
        } else if (target > high) {
            target = high;
        }
        if (target != r.lockMHz && target > 0) {
            s.setClock = true;
            s.clockMHz = target;
        }
    }
    if (curve_plan_pin_would_hold(r)) {
        s.usePin = true;
        s.pinMHz = r.lockMHz;
    }
    return s;
}

// The clocks any one point could lock at, for the editor's hover text.  Same
// arithmetic as curve_plan_set_window(), over a caller-supplied stock base
// (the GUI's thermally aligned estimate, vf_stock_base_policy.h) instead of a
// request: base + range max on top, and below, the anchor range or -- only
// once the tail depth was measured -- the highest tail point the flatten can
// bring down.  An unmeasured tail bound is a model, never shown as a limit.
struct CurveAnchorWindow {
    bool valid;
    bool tailMeasured;
    bool flattenLowKnown;
    long long highKHz;
    long long flattenLowKHz;
    long long pinLowKHz;
};

static inline CurveAnchorWindow curve_anchor_window_khz(const long long* baseKHz,
    const VFCurvePoint* curve, int graphicsEnd, int anchorCi, int rangeMinKHz,
    int rangeMaxKHz, int measuredTailFloorKHz) {
    CurveAnchorWindow w = {};
    if (!baseKHz || !curve || anchorCi < 0 || anchorCi >= graphicsEnd ||
        anchorCi >= VF_NUM_POINTS || baseKHz[anchorCi] <= 0) return w;
    w.valid = true;
    w.highKHz = baseKHz[anchorCi] + rangeMaxKHz;
    w.pinLowKHz = baseKHz[anchorCi] + rangeMinKHz;
    const long long floorKHz = vf_tail_floor_effective_khz(rangeMinKHz, measuredTailFloorKHz);
    w.tailMeasured = floorKHz != rangeMinKHz;
    long long low = w.pinLowKHz;
    if (w.tailMeasured) {
        for (int ci = anchorCi + 1; ci < graphicsEnd && ci < VF_NUM_POINTS; ++ci) {
            if (!curve[ci].freq_kHz || baseKHz[ci] <= 0) continue;
            if (baseKHz[ci] + floorKHz > low) low = baseKHz[ci] + floorKHz;
        }
    }
    w.flattenLowKHz = low > 0 ? low : 0;
    w.flattenLowKnown = low > 0;
    return w;
}

static inline void curve_anchor_window_describe(const CurveAnchorWindow& w,
    unsigned int voltUv, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    if (!w.valid) return;
    const unsigned int mv = voltUv / 1000u;
    const unsigned int high = curve_plan_floor_mhz(w.highKHz);
    const unsigned int flatLow = w.flattenLowKHz > 0
        ? (unsigned int)((w.flattenLowKHz + 999) / 1000) : 0u;
    const unsigned int pinLow = w.pinLowKHz > 0
        ? (unsigned int)((w.pinLowKHz + 999) / 1000) : 0u;
    char pin[64] = {};
    if (pinLow > 0) snprintf(pin, sizeof(pin), "from %u to %u MHz", pinLow, high);
    else snprintf(pin, sizeof(pin), "up to %u MHz", high);
    const char* measured = w.tailMeasured ? " (measured driver limit)" : "";
    if (w.flattenLowKnown && flatLow > high) {
        snprintf(out, outSize,
            "At %u mV no flat tail is possible on this GPU: the tail cannot drop below %u MHz%s,"
            " but this point reaches at most %u MHz. A pin works %s.",
            mv, flatLow, measured, high, pin);
    } else if (w.flattenLowKnown && flatLow > 0) {
        snprintf(out, outSize,
            "At %u mV a flat tail works from %u to %u MHz%s. A pin works %s.",
            mv, flatLow, high, measured, pin);
    } else {
        snprintf(out, outSize, "At %u mV a flat tail or a pin works up to %u MHz.", mv, high);
    }
}

#endif  // GREEN_CURVE_CURVE_PLAN_SUGGESTION_H
