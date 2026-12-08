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
// anchor range) or a typed point outside the offset range: with anything else
// failing too, changing the clocks would only trade one refusal for another.
// Typed points move to the clock that holds there, together with the lock's
// clock; the GUI re-plans that request (curve_plan_suggestion_replan()) and
// offers it only when the planner no longer refuses it.  Over a stock
// estimate (curve_plan_estimate.h) only clear misses get an offer, its clocks
// keep the estimate's error as extra headroom, and a pin is offered only when
// no flat-tail clock holds at that voltage.  An accepted lock
// closer to a window limit than the stock clock drifts gets an edge offer
// instead (curve_plan_edge_offer()); the user may still apply it as asked.

#include "curve_feasibility_message.h"

struct CurvePlanPointFix {
    int ci;
    unsigned int voltUv;
    unsigned int fromMHz;
    unsigned int toMHz;
};

struct CurvePlanSuggestion {
    bool setClock;           // a flatten/pin at `clockMHz` fits the window
    unsigned int clockMHz;
    bool usePin;             // pinning the requested clock would hold it
    unsigned int pinMHz;
    // Typed points outside the range, each to the clock that holds there.
    // Taken with the clock; never with the pin, which leaves them failing.
    int pointFixCount;
    CurvePlanPointFix pointFixes[CURVE_PLAN_MAX_POINT_LIMITS];
};

static inline bool curve_plan_suggestion_any(const CurvePlanSuggestion& s) {
    return s.setClock || s.usePin || s.pointFixCount > 0;
}

// Every point outside the range, moved to the clock that holds there.  False
// when one cannot be: a captured or offset-intent point (typing a clock would
// replace that intent), an unproven one, one without a holding clock, or more
// than the plan kept.
static inline bool curve_plan_suggest_point_fixes(const CurvePlanResult& r,
                                                  CurvePlanSuggestion* s) {
    if (r.pointLimitOmitted > 0) return false;
    const bool estimated = curve_plan_estimated(r);
    for (int k = 0; k < r.pointLimitCount; ++k) {
        const CurvePlanPointLimit& p = r.pointLimits[k];
        const unsigned int hold = curve_plan_point_hold_mhz(r, p);
        if (p.kind != CURVE_PLAN_POINT_ABSOLUTE || (!p.proven && !estimated) || hold == 0)
            return false;
        CurvePlanPointFix& f = s->pointFixes[s->pointFixCount++];
        f.ci = p.ci;
        f.voltUv = p.voltUv;
        f.fromMHz = p.targetMHz;
        f.toMHz = hold;
    }
    return true;
}

// Over a stock estimate (CURVE_PLAN_EVIDENCE_STOCK_ESTIMATE): the issue
// misses its estimated limit by more than the estimate's error, so the
// request fails whichever way the estimate errs.
static inline bool curve_plan_estimate_clear_miss(const CurvePlanResult& r,
                                                  const CurvePlanIssue& i) {
    const long long errHz = (long long)VF_STOCK_ESTIMATE_MARGIN_KHZ * 1000LL;
    switch (i.reason) {
        case CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE:
            return i.adjustmentHz - i.limitHz > errHz;
        case CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE:
            return i.limitHz - i.adjustmentHz > errHz;
        case CURVE_PLAN_REASON_TAIL_UNREACHABLE:
            return r.windowValid && r.windowLowShown && r.windowLowHz - r.lockHz > errHz;
        case CURVE_PLAN_REASON_POINT_OUT_OF_RANGE:
            if (r.pointLimitCount == 0 || r.pointLimitOmitted > 0) return false;
            for (int k = 0; k < r.pointLimitCount; ++k) {
                const CurvePlanPointLimit& p = r.pointLimits[k];
                const long long reachHz = p.baseHz + p.limitHz;
                const long long targetHz = (long long)p.targetMHz * 1000000LL;
                const long long missHz = p.above ? targetHz - reachHz : reachHz - targetHz;
                if (missHz <= errHz) return false;
            }
            return true;
        default:
            return false;
    }
}

static inline CurvePlanSuggestion curve_plan_suggest_fix(const CurvePlanResult& r) {
    CurvePlanSuggestion s = {};
    // Over a stock estimate nothing is proven: every issue must be one the
    // offer fixes and a clear miss; a pin is offered only when no flat-tail
    // clock holds at that voltage (Apply as asked takes the third button).
    const bool estimated = curve_plan_estimated(r);
    if (estimated ? r.disposition != CURVE_PLAN_NEEDS_FRESH_BASELINE &&
                    r.disposition != CURVE_PLAN_REFUSED
                  : r.disposition != CURVE_PLAN_REFUSED) return s;
    if (r.omittedIssues > 0) return s;
    bool lockIssue = false;
    bool pointIssue = false;
    for (int k = 0; k < r.issueCount; ++k) {
        const CurvePlanIssue& i = r.issues[k];
        if (!i.proven && !estimated) continue;
        if (estimated && !curve_plan_estimate_clear_miss(r, i)) return s;
        if (i.reason == CURVE_PLAN_REASON_POINT_OUT_OF_RANGE) {
            pointIssue = true;
            continue;
        }
        if (!curve_plan_reason_is_lock(i.reason)) return s;
        lockIssue = true;
    }
    if (pointIssue && !curve_plan_suggest_point_fixes(r, &s)) return CurvePlanSuggestion{};
    if (!lockIssue) return s;
    if (r.lockCi < 0 || !r.windowValid) return CurvePlanSuggestion{};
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
    if (s.pointFixCount == 0 && (!estimated || !s.setClock) && curve_plan_pin_would_hold(r)) {
        s.usePin = true;
        s.pinMHz = r.lockMHz;
    }
    // The points alone would leave the lock failing.
    if (!s.setClock && !s.usePin) return CurvePlanSuggestion{};
    return s;
}

// The request with the clock and point fixes taken, as the user's typed
// edits would make it, planned again over the same observation.  `scratch`
// is caller storage that `in` must not alias; the pin is not modelled here
// (it changes the tail strategy, and pinFits already judged its anchor).
static inline CurvePlanResult curve_plan_suggestion_replan(const CurvePlanInput& in,
    const CurvePlanSuggestion& s, DesiredSettings* scratch) {
    *scratch = *in.desired;
    if (s.setClock) {
        scratch->lockMHz = s.clockMHz;
        if (scratch->authoring.lockPrecise)
            scratch->authoring.lockFrequencyHz = (long long)s.clockMHz * 1000000LL;
    }
    for (int k = 0; k < s.pointFixCount; ++k) {
        const int ci = s.pointFixes[k].ci;
        scratch->hasCurvePoint[ci] = true;
        scratch->curvePointMHz[ci] = s.pointFixes[k].toMHz;
        scratch->curvePointFromGpuOffset[ci] = 0;
        if (scratch->authoring.pointFrequencyPrecise[ci])
            scratch->authoring.pointFrequencyHz[ci] = (long long)s.pointFixes[k].toMHz * 1000000LL;
    }
    CurvePlanInput after = in;
    after.desired = scratch;
    return curve_plan_evaluate(after);
}

// "the point at 810 mV to 2230 MHz" / "the points at 810 and 815 mV to 2230
// and 2320 MHz", for the offer's question.
static inline void curve_plan_format_point_fixes(const CurvePlanSuggestion& s, char* out,
                                                 size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    const int n = s.pointFixCount;
    if (n <= 0) return;
    curve_plan_appendf(out, outSize, "the point%s at ", n > 1 ? "s" : "");
    for (int k = 0; k < n; ++k)
        curve_plan_appendf(out, outSize, "%s%u", k == 0 ? "" : k == n - 1 ? " and " : ", ",
            s.pointFixes[k].voltUv / 1000u);
    curve_plan_appendf(out, outSize, " mV to ");
    for (int k = 0; k < n; ++k)
        curve_plan_appendf(out, outSize, "%s%u", k == 0 ? "" : k == n - 1 ? " and " : ", ",
            s.pointFixes[k].toMHz);
    curve_plan_appendf(out, outSize, " MHz");
}

// "the flat tail to 2410 MHz and the points at 810 and 815 mV to 2230 and
// 2320 MHz": what taking the clock and point fixes sets (not the pin).
static inline void curve_plan_format_fixes(const CurvePlanSuggestion& s, const char* lockNoun,
                                           char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    char points[192] = {};
    curve_plan_format_point_fixes(s, points, sizeof(points));
    if (s.setClock)
        curve_plan_appendf(out, outSize, "the %s to %u MHz", lockNoun ? lockNoun : "lock",
            s.clockMHz);
    if (points[0]) curve_plan_appendf(out, outSize, "%s%s", s.setClock ? " and " : "", points);
}

// Choice layout of a post-refusal "Adjust Lock" dialog: the service already
// refused the Apply and returned its own outcome/recovery text, so there is
// no "apply as asked" button -- only updating the editor draft or keeping it.
enum CurvePlanPostRefusalButtons {
    CURVE_PLAN_POST_REFUSAL_NONE = 0,
    CURVE_PLAN_POST_REFUSAL_FIX_YESNO = 1,       // Yes: clock/point fix, No: keep draft
    CURVE_PLAN_POST_REFUSAL_PIN_YESNO = 2,       // Yes: switch to Pin, No: keep draft
    CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC = 3,  // Yes: clock/point fix, No: Pin, Cancel: keep draft
};

static inline CurvePlanPostRefusalButtons curve_plan_post_refusal_format_prompt(
    const CurvePlanResult& r, const CurvePlanSuggestion& s,
    const char* serviceMessage, char* out, size_t outSize) {
    if (!out || outSize == 0) return CURVE_PLAN_POST_REFUSAL_NONE;
    out[0] = 0;
    if (!curve_plan_suggestion_any(s)) return CURVE_PLAN_POST_REFUSAL_NONE;
    if (serviceMessage && serviceMessage[0])
        snprintf(out, outSize, "%s", serviceMessage);
    else
        curve_plan_format_message(r, false, out, outSize);
    const char* lockNoun = r.lockMode == LOCK_MODE_HARD ? "pin" : "flat tail";
    char fixes[256] = {};
    curve_plan_format_fixes(s, lockNoun, fixes, sizeof(fixes));
    const char* estNote = curve_plan_estimated(r)
        ? " (estimated from this GPU's stock curve)" : "";
    if (fixes[0] && s.usePin) {
        curve_plan_appendf(out, outSize,
            "\n\nYes: set %s in the editor%s.\nNo: pin %u MHz instead (Pin holds a fixed"
            " clock through NVML).\nCancel: keep the current draft.",
            fixes, estNote, s.pinMHz);
        return CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC;
    }
    if (fixes[0]) {
        curve_plan_appendf(out, outSize,
            "\n\nSet %s in the editor%s? Review it, then press Apply.", fixes, estNote);
        return CURVE_PLAN_POST_REFUSAL_FIX_YESNO;
    }
    curve_plan_appendf(out, outSize,
        "\n\nSwitch this lock to Pin (hard lock) at %u MHz in the editor? Review it, then"
        " press Apply.", s.pinMHz);
    return CURVE_PLAN_POST_REFUSAL_PIN_YESNO;
}

// Whether the editor's lock still matches a rejected Apply before presenting
// or applying a post-refusal offer (ui_curve_prepare.cpp).  A non-tracking
// lock must match exactly.  A tracking lock may shift by temperature drift
// (<= 30 MHz), OR its resolved target may jump by the outgoing GPU offset
// when a failed Apply left the GPU at stock defaults -- in that case the
// untouched anchor field itself still holds the rejected target while the
// pending GPU offset controls remain unchanged.
static inline bool curve_plan_post_refusal_lock_matches(
    bool lockTracksAnchor, unsigned int draftTargetMHz, unsigned int draftAnchorMHz,
    unsigned int desiredLockMHz, bool gpuOffsetControlsChanged) {
    if (desiredLockMHz == 0) return false;
    const unsigned int targetDiff = draftTargetMHz > desiredLockMHz
        ? draftTargetMHz - desiredLockMHz : desiredLockMHz - draftTargetMHz;
    if (!lockTracksAnchor) return targetDiff == 0;
    if (gpuOffsetControlsChanged) return false;
    if (targetDiff <= 30u) return true;
    if (draftAnchorMHz > 0) {
        const unsigned int anchorDiff = draftAnchorMHz > desiredLockMHz
            ? draftAnchorMHz - desiredLockMHz : desiredLockMHz - draftAnchorMHz;
        if (anchorDiff <= 30u) return true;
    }
    return false;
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
    // Set by the caller when the base is the estimate of a shaped curve: the
    // clocks then keep the estimate's error too, as Apply's offer does.
    bool estimated;
    // True when `estimated` does not rest on an aligned stock snapshot reading
    // (interpolated from neighbours or shifted by a separate scalar offset).
    bool interpolated;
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
    const unsigned int margin = (unsigned int)((VF_STOCK_DRIFT_MARGIN_KHZ +
        (w.estimated ? VF_STOCK_ESTIMATE_MARGIN_KHZ : 0)) / 1000);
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
    if (w.estimated && w.interpolated)
        curve_plan_appendf(out, outSize,
            " Estimated from the current shaped curve (no aligned stock reading for this point);"
            " these clocks keep %u MHz inside the limits, for temperature drift and estimate"
            " error.", margin);
    else if (w.estimated)
        curve_plan_appendf(out, outSize,
            " Estimated from this GPU's stock curve, since the curve carries offsets; these"
            " clocks keep %u MHz inside the limits, for temperature drift and estimate error.",
            margin);
    else
        curve_plan_appendf(out, outSize,
            " These clocks keep %u MHz inside the limits, since the stock clock drifts with"
            " temperature.", margin);
}

#endif  // GREEN_CURVE_CURVE_PLAN_SUGGESTION_H
