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
// would only trade one refusal for another.  An accepted lock closer to a
// window limit than the stock clock drifts gets an edge offer instead
// (curve_plan_edge_offer()); the user may still apply it as asked.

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
    // Both limits move with the stock clock (vf_stock_drift_policy.h): offer a
    // clock that keeps the headroom from each, never a limit itself.  A window
    // too narrow for that gets no clock offer.
    const CurvePlanHoldWindow hold = curve_plan_hold_window(r);
    if (hold.holds) {
        unsigned int target = r.lockMHz;
        if (hold.lowShown && target < hold.lowMHz) target = hold.lowMHz;
        else if (target > hold.highMHz) target = hold.highMHz;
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

// A lock the plan accepts but that sits inside the drift headroom of one of
// its window's limits (curve_plan_lock_edge()): it may verify a bin short and
// the Apply be undone.  Judged only over an exact stock curve: a shaped
// curve's base is an estimate that can be off by more than the headroom.
struct CurvePlanEdgeOffer {
    int edge;                // 1 the top, -1 the bottom, 0 none
    unsigned int limitMHz;   // the window limit the lock is near
    // The nearest clock that keeps the headroom; 0 when the window is too
    // narrow for any (its top is the anchor's own, so a pin is no better).
    unsigned int clockMHz;
};

static inline CurvePlanEdgeOffer curve_plan_edge_offer(const CurvePlanResult& r) {
    CurvePlanEdgeOffer o = {};
    if (r.disposition != CURVE_PLAN_REPRESENTABLE) return o;
    if (r.evidence != CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE &&
        r.evidence != CURVE_PLAN_EVIDENCE_TRANSACTION_BASELINE) return o;
    const int edge = curve_plan_lock_edge(r);
    if (edge == 0) return o;
    const CurvePlanHoldWindow hold = curve_plan_hold_window(r);
    o.edge = edge;
    o.limitMHz = edge > 0 ? curve_plan_window_high_mhz(r) : curve_plan_window_low_mhz(r);
    if (hold.holds) o.clockMHz = edge > 0 ? hold.highMHz : hold.lowMHz;
    return o;
}

static inline void curve_plan_format_edge_message(const CurvePlanResult& r,
    const CurvePlanEdgeOffer& o, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    if (o.edge == 0) return;
    const unsigned int mv = r.lockVoltUv / 1000u;
    if (o.edge > 0) {
        curve_plan_appendf(out, outSize,
            "%u MHz at %u mV is at the edge of what this lock can reach there (%u MHz).",
            r.lockMHz, mv, o.limitMHz);
    } else {
        curve_plan_appendf(out, outSize,
            "%u MHz at %u mV is at the edge of how low this lock can go there (%u MHz).",
            r.lockMHz, mv, o.limitMHz);
    }
    curve_plan_appendf(out, outSize,
        " The stock clock moves by up to %u MHz with temperature between reading and applying,"
        " so the lock may verify %s than asked and the Apply be undone.",
        (unsigned int)(VF_STOCK_DRIFT_MARGIN_KHZ / 1000), o.edge > 0 ? "lower" : "higher");
    curve_plan_append_window(r, out, outSize);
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

// The clocks offered keep the stock-drift headroom inside every limit
// (vf_stock_drift_policy.h); "no flat tail is possible" is judged on the
// limits themselves.
static inline void curve_anchor_window_describe(const CurveAnchorWindow& w,
    unsigned int voltUv, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    if (!w.valid) return;
    const unsigned int margin = VF_STOCK_DRIFT_MARGIN_KHZ / 1000;
    const unsigned int mv = voltUv / 1000u;
    const unsigned int high = curve_plan_floor_mhz(w.highKHz);
    const unsigned int holdHigh = high > margin ? high - margin : 0u;
    const unsigned int flatLow = w.flattenLowKHz > 0
        ? (unsigned int)((w.flattenLowKHz + 999) / 1000) : 0u;
    const unsigned int pinLow = w.pinLowKHz > 0
        ? (unsigned int)((w.pinLowKHz + 999) / 1000) : 0u;
    const unsigned int holdPinLow = pinLow > 0 ? pinLow + margin : 0u;
    char pin[64] = {};
    if (holdPinLow > 0 && holdPinLow <= holdHigh)
        snprintf(pin, sizeof(pin), " A pin holds from %u to %u MHz.", holdPinLow, holdHigh);
    else if (holdHigh > 0 && holdPinLow == 0)
        snprintf(pin, sizeof(pin), " A pin holds up to %u MHz.", holdHigh);
    const char* measured = w.tailMeasured ? " (measured driver limit)" : "";
    if (w.flattenLowKnown && flatLow > high) {
        snprintf(out, outSize,
            "At %u mV no flat tail is possible on this GPU: the tail cannot drop below %u MHz%s,"
            " but this point reaches at most %u MHz.%s",
            mv, flatLow, measured, high, pin);
    } else if (w.flattenLowKnown && flatLow > 0 && flatLow + margin <= holdHigh) {
        snprintf(out, outSize, "At %u mV a flat tail holds from %u to %u MHz%s.%s",
            mv, flatLow + margin, holdHigh, measured, pin);
    } else if (w.flattenLowKnown && flatLow > 0) {
        snprintf(out, outSize,
            "At %u mV a flat tail fits only from %u to %u MHz%s, too narrow to hold through"
            " temperature drift.%s", mv, flatLow, high, measured, pin);
    } else if (holdHigh > 0) {
        snprintf(out, outSize, "At %u mV a flat tail or a pin holds up to %u MHz.", mv, holdHigh);
    } else {
        return;
    }
    curve_plan_appendf(out, outSize,
        " These clocks keep %u MHz inside the limits, since the stock clock drifts with"
        " temperature.", margin);
}

#endif  // GREEN_CURVE_CURVE_PLAN_SUGGESTION_H
