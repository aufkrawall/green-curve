// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_CURVE_FEASIBILITY_MESSAGE_H
#define GREEN_CURVE_CURVE_FEASIBILITY_MESSAGE_H

// User text and the `curve-plan:` diagnostic for a CurvePlanResult
// (curve_feasibility_plan.h).  Generated from the structured result only, so
// the words cannot drift from the decision: physical voltage and clock lead,
// point indices follow, and the range always names its source.  "Nothing was
// changed." is appended only when the caller says no setter ran.

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "curve_feasibility_plan.h"

static inline int curve_plan_signed_mhz(long long kHz) {
    const long long r = kHz >= 0 ? (kHz + 500) / 1000 : -((-kHz + 500) / 1000);
    if (r > INT_MAX) return INT_MAX;
    if (r < INT_MIN) return INT_MIN;
    return (int)r;
}

// Floor an upper-bound kHz figure so an integer-MHz ceiling estimate never
// rounds up past what the offset range can actually express.
static inline unsigned int curve_plan_floor_mhz(long long kHz) {
    if (kHz <= 0) return 0;
    const long long mhz = kHz / 1000;
    if (mhz > INT_MAX) return (unsigned int)INT_MAX;
    return (unsigned int)mhz;
}

[[gnu::format(printf, 3, 4)]]
static inline void curve_plan_appendf(char* out, size_t outSize, const char* fmt, ...) {
    if (!out || outSize == 0) return;
    const size_t used = strlen(out);
    if (used + 1 >= outSize) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + used, outSize - used, fmt, ap);
    va_end(ap);
}

static inline const char* curve_plan_lock_word(LockMode mode) {
    return mode == LOCK_MODE_HARD ? "pin" : "flatten";
}

// Window bounds in whole MHz that stay inside the window: the low end rounds
// up, the high end down.
static inline unsigned int curve_plan_window_low_mhz(const CurvePlanResult& r) {
    const long long hz = r.windowLowHz > 0 ? r.windowLowHz : 0;
    const long long mhz = (hz + 999999) / 1000000;
    return mhz > INT_MAX ? (unsigned int)INT_MAX : (unsigned int)mhz;
}

static inline unsigned int curve_plan_window_high_mhz(const CurvePlanResult& r) {
    return curve_plan_floor_mhz(r.windowHighHz / 1000);
}

static inline bool curve_plan_window_empty(const CurvePlanResult& r) {
    return r.windowValid && r.windowLowShown &&
        curve_plan_window_low_mhz(r) > curve_plan_window_high_mhz(r);
}

// The window as the user is shown and offered it: each limit is a stock clock
// plus an offset limit, and the stock clock drifts between the read and the
// write (vf_stock_drift_policy.h), so a clock that close to a limit can miss
// it and undo the Apply.  `holds` is false when nothing is left once both
// limits keep that headroom; `valid` is false when the window itself is empty.
struct CurvePlanHoldWindow {
    bool valid;
    bool lowShown;
    bool holds;
    unsigned int lowMHz;
    unsigned int highMHz;
};

static inline bool curve_plan_estimated(const CurvePlanResult& r) {
    return r.evidence == CURVE_PLAN_EVIDENCE_STOCK_ESTIMATE;
}

// Headroom kept inside every limit shown or offered: the stock drift, plus
// the estimate's own error when the limits rest on a stock estimate.
static inline unsigned int curve_plan_hold_margin_mhz(const CurvePlanResult& r) {
    return (unsigned int)((VF_STOCK_DRIFT_MARGIN_KHZ +
        (curve_plan_estimated(r) ? VF_STOCK_ESTIMATE_MARGIN_KHZ : 0)) / 1000);
}

// "temperature drift" or "temperature drift and estimate error", and the
// matching "estimated " before "limit".
static inline const char* curve_plan_hold_reason(const CurvePlanResult& r) {
    return curve_plan_estimated(r) ? "temperature drift and estimate error" : "temperature drift";
}

static inline const char* curve_plan_limit_word(const CurvePlanResult& r) {
    return curve_plan_estimated(r) ? "estimated " : "";
}

static inline CurvePlanHoldWindow curve_plan_hold_window(const CurvePlanResult& r) {
    CurvePlanHoldWindow w = {};
    if (!r.windowValid || curve_plan_window_empty(r)) return w;
    const unsigned int margin = curve_plan_hold_margin_mhz(r);
    const unsigned int low = curve_plan_window_low_mhz(r);
    const unsigned int high = curve_plan_window_high_mhz(r);
    w.valid = high > 0;
    w.lowShown = r.windowLowShown && low > 0;
    w.lowMHz = w.lowShown ? low + margin : 0u;
    w.highMHz = high > margin ? high - margin : 0u;
    w.holds = w.valid && w.highMHz > 0 && (!w.lowShown || w.lowMHz <= w.highMHz);
    return w;
}

// Which edge of the window a lock at r.lockMHz sits closer to than the drift
// headroom: 1 the top, -1 the bottom, 0 neither (or no window).  In a window
// too narrow to hold, every clock is near an edge: the nearer limit counts.
static inline int curve_plan_lock_edge(const CurvePlanResult& r) {
    const CurvePlanHoldWindow w = curve_plan_hold_window(r);
    if (!w.valid || r.lockCi < 0 || r.lockMHz == 0) return 0;
    const bool nearHigh = r.lockMHz > w.highMHz;
    const bool nearLow = w.lowShown && r.lockMHz < w.lowMHz;
    if (nearHigh && nearLow) {
        const long long toHigh = (long long)curve_plan_window_high_mhz(r) - r.lockMHz;
        const long long toLow = (long long)r.lockMHz - curve_plan_window_low_mhz(r);
        return toHigh <= toLow ? 1 : -1;
    }
    return nearHigh ? 1 : nearLow ? -1 : 0;
}

// One sentence: which clocks this voltage can lock at under the plan's mode.
static inline void curve_plan_append_window(const CurvePlanResult& r, char* out,
                                            size_t outSize) {
    if (!r.windowValid) return;
    const unsigned int mv = r.lockVoltUv / 1000u;
    const unsigned int low = curve_plan_window_low_mhz(r);
    const unsigned int high = curve_plan_window_high_mhz(r);
    const char* what = r.lockMode == LOCK_MODE_FLATTEN ? "a flat tail"
        : r.lockMode == LOCK_MODE_HARD ? "a pin" : "a lock";
    const CurvePlanHoldWindow hold = curve_plan_hold_window(r);
    const unsigned int margin = curve_plan_hold_margin_mhz(r);
    if (curve_plan_window_empty(r)) {
        curve_plan_appendf(out, outSize,
            " No %s is possible at %u mV (it needs at least %u MHz, %u mV reaches at most %u MHz).",
            r.lockMode == LOCK_MODE_FLATTEN ? "flat tail" : "lock", mv, low, mv, high);
    } else if (!hold.holds) {
        curve_plan_appendf(out, outSize,
            " At %u mV %s fits only from %u to %u MHz, too narrow to hold when the stock clock"
            " drifts with temperature.", mv, what, low, high);
    } else if (hold.lowShown) {
        curve_plan_appendf(out, outSize,
            " At %u mV %s holds from %u to %u MHz (%u MHz inside its %s%u..%u MHz limits, for"
            " %s).", mv, what, hold.lowMHz, hold.highMHz, margin, curve_plan_limit_word(r), low,
            high, curve_plan_hold_reason(r));
    } else {
        curve_plan_appendf(out, outSize,
            " At %u mV %s holds up to %u MHz (%u MHz below its %s%u MHz limit, for %s).", mv,
            what, hold.highMHz, margin, curve_plan_limit_word(r), high, curve_plan_hold_reason(r));
    }
}

// A flatten whose tail cannot come down that far can still be pinned when the
// anchor alone reaches the clock with drift headroom: the pin holds it through
// NVML instead.
static inline bool curve_plan_pin_would_hold(const CurvePlanResult& r) {
    return r.lockMode == LOCK_MODE_FLATTEN && r.pinHolds && r.windowValid &&
        (curve_plan_window_empty(r) ||
         (r.windowLowShown && r.lockHz < r.windowLowHz));
}

// The furthest clock a point outside the range reaches: its stock clock plus
// the bound it crossed, in whole MHz on the reachable side; 0 when none.
static inline unsigned int curve_plan_point_reach_mhz(const CurvePlanPointLimit& p) {
    const long long hz = p.baseHz + p.limitHz;
    if (hz <= 0) return 0;
    const long long mhz = p.above ? hz / 1000000 : (hz + 999999) / 1000000;
    return mhz > INT_MAX ? (unsigned int)INT_MAX : (unsigned int)mhz;
}

// The clock nearest the request that keeps the plan's headroom from that
// bound (curve_plan_hold_margin_mhz()), as for a lock; 0 when none does.
static inline unsigned int curve_plan_point_hold_mhz(const CurvePlanResult& r,
                                                     const CurvePlanPointLimit& p) {
    const unsigned int margin = curve_plan_hold_margin_mhz(r);
    const unsigned int reach = curve_plan_point_reach_mhz(p);
    if (reach == 0) return 0;
    if (p.above) return reach > margin ? reach - margin : 0u;
    return reach + margin;
}

// Points named one by one in a message; more are summarised.
enum { CURVE_PLAN_MESSAGE_POINT_LIST_MAX = 3 };

// "2540 MHz at 810 mV (at most 2230 MHz holds) and 2570 MHz at 815 mV (at most
// 2320 MHz holds)".  False, with nothing written, when there are too many.
static inline bool curve_plan_append_point_list(const CurvePlanResult& r, char* out,
                                                size_t outSize) {
    const int n = r.pointLimitCount;
    if (n == 0 || r.pointLimitOmitted > 0 || n > CURVE_PLAN_MESSAGE_POINT_LIST_MAX) return false;
    for (int k = 0; k < n; ++k) {
        const CurvePlanPointLimit& p = r.pointLimits[k];
        const unsigned int hold = curve_plan_point_hold_mhz(r, p);
        curve_plan_appendf(out, outSize, "%s%u MHz at %u mV", k == 0 ? "" : k == n - 1 ? " and " : ", ",
            p.targetMHz, p.voltUv / 1000u);
        if (hold)
            curve_plan_appendf(out, outSize, " (at %s %u MHz holds)", p.above ? "most" : "least", hold);
        else
            curve_plan_appendf(out, outSize, " (reaches at %s %u MHz)", p.above ? "most" : "least",
                curve_plan_point_reach_mhz(p));
    }
    return true;
}

// " exceed the +1000 MHz maximum" / " go below ..." / " are outside ...".
static inline void curve_plan_append_point_bound(const CurvePlanResult& r,
    const CurvePlanIssue& i, bool plural, char* out, size_t outSize) {
    bool above = false, below = false;
    for (int k = 0; k < r.pointLimitCount; ++k) {
        if (r.pointLimits[k].above) above = true;
        else below = true;
    }
    if (!above && !below) {
        above = i.adjustmentHz > 0;
        below = !above;
    }
    if (above && below)
        curve_plan_appendf(out, outSize, " %s outside the %+d..%+d MHz range", plural ? "are" : "is",
            curve_plan_signed_mhz(r.range.minKHz), curve_plan_signed_mhz(r.range.maxKHz));
    else if (above)
        curve_plan_appendf(out, outSize, " exceed%s the %+d MHz maximum", plural ? "" : "s",
            curve_plan_signed_mhz(r.range.maxKHz));
    else
        curve_plan_appendf(out, outSize, " go%s below the %+d MHz minimum", plural ? "" : "es",
            curve_plan_signed_mhz(r.range.minKHz));
}

static inline bool curve_plan_reason_is_lock(CurvePlanReason reason) {
    return reason == CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE ||
        reason == CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE ||
        reason == CURVE_PLAN_REASON_TAIL_UNREACHABLE;
}

// One sentence group for one issue.
static inline void curve_plan_describe_issue(const CurvePlanResult& r,
                                             const CurvePlanIssue& i,
                                             char* out, size_t outSize) {
    const unsigned int mv = i.voltUv / 1000u;
    const unsigned int worstMv = i.worstVoltUv / 1000u;
    const char* source = curve_plan_range_source_name(r.range.source);
    switch (i.reason) {
        case CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU: {
            const char* how = i.kind == CURVE_PLAN_POINT_ABSOLUTE ? "is set to"
                : i.inferredFromProgrammed ? "keeps an offset programmed on the GPU and lands at"
                : i.kind == CURVE_PLAN_POINT_PROJECTED ? "lands at"
                : "stays at its stock";
            curve_plan_appendf(out, outSize,
                "The %u MHz %s at %u mV (point %d) is below point %d at %u mV, which %s %u MHz.",
                r.lockMHz, curve_plan_lock_word(r.lockMode), r.lockVoltUv / 1000u,
                r.lockCi, i.ci, mv, how, i.targetMHz);
            if (i.affectedCount > 1)
                curve_plan_appendf(out, outSize,
                    " %d earlier points are above the target; the highest is point %d at %u mV (%u MHz).",
                    i.affectedCount, i.worstCi, worstMv, i.worstMHz);
            if (i.belowVoltageRule)
                curve_plan_appendf(out, outSize,
                    " Points below %d mV are listed at the start of the curve.", MIN_VISIBLE_VOLT_mV);
            curve_plan_appendf(out, outSize,
                " Lower those points or raise the target.");
            break;
        }
        case CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE:
            curve_plan_appendf(out, outSize,
                "%u MHz at %u mV requires a %+d MHz point adjustment. The current permitted"
                " maximum is %+d MHz (%s).",
                i.targetMHz, mv, curve_plan_signed_mhz(i.adjustmentKHz),
                curve_plan_signed_mhz(i.limitKHz), source);
            curve_plan_append_window(r, out, outSize);
            break;
        case CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE:
            curve_plan_appendf(out, outSize,
                "%u MHz at %u mV requires a %+d MHz point adjustment. The current permitted"
                " minimum is %+d MHz (%s).",
                i.targetMHz, mv, curve_plan_signed_mhz(i.adjustmentKHz),
                curve_plan_signed_mhz(i.limitKHz), source);
            curve_plan_append_window(r, out, outSize);
            break;
        case CURVE_PLAN_REASON_TAIL_UNREACHABLE:
            if (r.lockMode == LOCK_MODE_FLATTEN && i.adjustmentKHz == i.limitKHz) {
                // Lead with the bound that decides it: the highest point the
                // tail can bring down, not the first one that misses.
                if (r.tailFloorMeasured) {
                    curve_plan_appendf(out, outSize,
                        "A flat tail at %u mV cannot hold %u MHz: this GPU lowers a VF point at"
                        " most %d MHz below stock (measured driver limit), so the tail cannot drop"
                        " below %u MHz (at %u mV).",
                        r.lockVoltUv / 1000u, r.lockMHz, -curve_plan_signed_mhz(i.limitKHz),
                        i.worstMHz, worstMv);
                } else {
                    curve_plan_appendf(out, outSize,
                        "A flat tail at %u mV cannot hold %u MHz: with the %+d MHz minimum (%s),"
                        " the tail cannot drop below %u MHz (at %u mV).",
                        r.lockVoltUv / 1000u, r.lockMHz, curve_plan_signed_mhz(i.limitKHz),
                        source, i.worstMHz, worstMv);
                }
                curve_plan_append_window(r, out, outSize);
                if (curve_plan_pin_would_hold(r))
                    curve_plan_appendf(out, outSize,
                        " Pin (hard lock) can hold %u MHz at %u mV as a fixed clock.",
                        r.lockMHz, r.lockVoltUv / 1000u);
            } else {
                curve_plan_appendf(out, outSize,
                    "Holding %u MHz on point %d at %u mV needs a %+d MHz adjustment, beyond the"
                    " permitted %+d MHz (%s).",
                    r.lockMHz, i.ci, mv, curve_plan_signed_mhz(i.adjustmentKHz),
                    curve_plan_signed_mhz(i.limitKHz), source);
                if (i.affectedCount > 1)
                    curve_plan_appendf(out, outSize, " %d tail points are affected.",
                        i.affectedCount);
            }
            break;
        case CURVE_PLAN_REASON_POINT_OUT_OF_RANGE:
            if (i.kind == CURVE_PLAN_POINT_CAPTURED) {
                curve_plan_appendf(out, outSize,
                    "Captured offset of %+lld Hz at %u mV (point %d) exceeds the permitted"
                    " %+lld Hz (%s).", i.adjustmentHz, mv, i.ci, i.limitKHz * 1000, source);
            } else {
            curve_plan_appendf(out, outSize,
                "%u MHz at %u mV (point %d) requires a %+d MHz point adjustment, beyond the"
                " permitted %+d MHz (%s).",
                i.targetMHz, mv, i.ci, curve_plan_signed_mhz(i.adjustmentKHz),
                curve_plan_signed_mhz(i.limitKHz), source);
            }
            if (i.affectedCount == 1 && r.pointLimitCount == 1 &&
                curve_plan_point_hold_mhz(r, r.pointLimits[0]) > 0) {
                const CurvePlanPointLimit& p = r.pointLimits[0];
                curve_plan_appendf(out, outSize,
                    " At %s %u MHz holds there (%u MHz %s its %s%u MHz limit, for %s).",
                    p.above ? "most" : "least", curve_plan_point_hold_mhz(r, p),
                    curve_plan_hold_margin_mhz(r), p.above ? "below" : "above",
                    curve_plan_limit_word(r), curve_plan_point_reach_mhz(p),
                    curve_plan_hold_reason(r));
            } else if (i.affectedCount > 1) {
                char list[256] = {};
                if (curve_plan_append_point_list(r, list, sizeof(list)))
                    curve_plan_appendf(out, outSize,
                        " %d points are affected: %s, each %u MHz inside its %slimit for %s.",
                        i.affectedCount, list, curve_plan_hold_margin_mhz(r),
                        curve_plan_limit_word(r), curve_plan_hold_reason(r));
                else
                    curve_plan_appendf(out, outSize,
                        " %d points are affected; the worst is point %d at %u mV.",
                        i.affectedCount, i.worstCi, worstMv);
            }
            break;
        case CURVE_PLAN_REASON_MISSING_POINT:
            curve_plan_appendf(out, outSize,
                "Point %d is not a populated graphics VF point on this GPU.", i.ci);
            break;
        case CURVE_PLAN_REASON_FOREIGN_DOMAIN:
            curve_plan_appendf(out, outSize,
                "Point %d belongs to another clock domain, not the graphics VF curve.", i.ci);
            break;
        case CURVE_PLAN_REASON_FLOOR_POINT:
            curve_plan_appendf(out, outSize,
                "Point %d at %u mV is inside the driver's flat low-voltage floor (%d MHz);"
                " writes there are clamped back to the floor.",
                i.ci, mv, curve_plan_signed_mhz(i.limitKHz));
            break;
        case CURVE_PLAN_REASON_FLATTEN_UNSUPPORTED:
            curve_plan_appendf(out, outSize,
                "This driver's VF offset range (%s) cannot flatten the curve.", source);
            break;
        case CURVE_PLAN_REASON_ARITHMETIC_OVERFLOW:
            curve_plan_appendf(out, outSize, "The curve request is out of numeric range.");
            break;
        case CURVE_PLAN_REASON_POINT_INTENT_CONFLICT:
            curve_plan_appendf(out, outSize,
                "VF point %d has contradictory tuning intent or overlaps the lock tail.", i.ci);
            break;
        case CURVE_PLAN_REASON_POINT_GRID:
            curve_plan_appendf(out, outSize,
                "VF point %d needs an explicit precision conversion for this write surface"
                " (adjustment %+lld Hz, grid %lld Hz).", i.ci, i.adjustmentHz, i.limitHz);
            break;
        case CURVE_PLAN_REASON_READ_FAILED:
        default:
            curve_plan_appendf(out, outSize, "The VF curve could not be read.");
            break;
    }
    const bool rangeDisplayCollides =
        (i.reason == CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE ||
         i.reason == CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE ||
         i.reason == CURVE_PLAN_REASON_POINT_OUT_OF_RANGE ||
         i.reason == CURVE_PLAN_REASON_TAIL_UNREACHABLE) &&
        i.adjustmentHz != i.limitHz &&
        curve_plan_signed_mhz(i.adjustmentKHz) == curve_plan_signed_mhz(i.limitKHz);
    // A uniform tail's "target" is the lowest clock it reaches, an estimate the
    // sentence already rounds; exact Hz would only add noise there.
    const bool uniformTail = i.reason == CURVE_PLAN_REASON_TAIL_UNREACHABLE &&
        r.lockMode == LOCK_MODE_FLATTEN && i.adjustmentHz == i.limitHz;
    if (!uniformTail &&
        (i.targetHz % 1000000 || i.adjustmentHz % 1000 || i.limitHz % 1000 || rangeDisplayCollides))
        curve_plan_appendf(out, outSize, " Exact values: target %lld Hz, adjustment %+lld Hz, bound/grid %lld Hz.",
            i.targetHz, i.adjustmentHz, i.limitHz);
}

// A further issue after the lead, as its own sentence group.  Points outside
// the range get the short list form: the lead usually already explained the
// drift headroom, and the service's result has little room.
static inline void curve_plan_describe_further_issue(const CurvePlanResult& r,
    const CurvePlanIssue& i, char* out, size_t outSize) {
    out[0] = 0;
    if (i.reason != CURVE_PLAN_REASON_POINT_OUT_OF_RANGE) {
        curve_plan_appendf(out, outSize, " ");
        curve_plan_describe_issue(r, i, out, outSize);
        return;
    }
    const bool plural = i.affectedCount > 1;
    curve_plan_appendf(out, outSize, " Also, ");
    if (!curve_plan_append_point_list(r, out, outSize))
        curve_plan_appendf(out, outSize, "%d point%s (the first at %u mV)", i.affectedCount,
            plural ? "s" : "", i.voltUv / 1000u);
    curve_plan_append_point_bound(r, i, plural, out, outSize);
    curve_plan_appendf(out, outSize, ".");
}

// Kept free at the end of a message for the sentence a caller appends: the
// service's 512-byte apply result must still hold its longest recovery
// sentence (gpu_backend_apply_failure.h).  Further issues are described only
// while they fit; the rest are counted.
enum {
    CURVE_PLAN_MESSAGE_CALLER_RESERVE = 128,
    CURVE_PLAN_MESSAGE_COUNT_RESERVE = 34,  // " N further constraints also fail."
};

// The whole message: the lead issue, every further proven issue that fits (a
// second constraint of the lock itself only repeats its window), a count of
// the rest, then the outcome.
static inline void curve_plan_format_message(const CurvePlanResult& r,
                                             bool nothingChanged,
                                             char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    const CurvePlanIssue* lead = curve_plan_lead_issue(r);
    if (!lead) {
        curve_plan_appendf(out, outSize, "The curve request passed its checks.");
        return;
    }
    curve_plan_describe_issue(r, *lead, out, outSize);
    const size_t budget = outSize > CURVE_PLAN_MESSAGE_CALLER_RESERVE
        ? outSize - CURVE_PLAN_MESSAGE_CALLER_RESERVE : 0;
    const int leadIndex = (int)(lead - r.issues);
    const bool leadLock = curve_plan_reason_is_lock(lead->reason);
    // Over a stock estimate nothing is proven; every issue is described.
    const bool estimated = curve_plan_estimated(r);
    int others = r.omittedIssues;
    char further[512];
    for (int k = 0; k < r.issueCount; ++k) {
        if (k == leadIndex) continue;
        const CurvePlanIssue& i = r.issues[k];
        further[0] = 0;
        if ((i.proven || estimated) && !(leadLock && curve_plan_reason_is_lock(i.reason)))
            curve_plan_describe_further_issue(r, i, further, sizeof(further));
        const int laterIssues = r.issueCount - 1 - k - (leadIndex > k ? 1 : 0);
        const size_t reserve = (others > 0 || laterIssues > 0 || r.omittedIssues > 0)
            ? CURVE_PLAN_MESSAGE_COUNT_RESERVE : 0;
        const size_t used = strlen(out);
        const size_t add = strlen(further);
        if (add > 0 && used + add + reserve <= budget) {
            curve_plan_appendf(out, outSize, "%s", further);
        } else {
            ++others;
        }
    }
    if (others > 0)
        curve_plan_appendf(out, outSize, " %d further constraint%s also fail%s.",
            others, others == 1 ? "" : "s", others == 1 ? "s" : "");
    if (estimated)
        curve_plan_appendf(out, outSize,
            " These limits are estimated from this GPU's stock curve, since the current curve"
            " carries offsets; Apply checks them exactly after its reset.");
    else if (r.disposition == CURVE_PLAN_NEEDS_FRESH_BASELINE)
        curve_plan_appendf(out, outSize,
            " This is an estimate from a curve that still carries programmed offsets;"
            " full validation requires the normal protected Apply.");
    if (nothingChanged) curve_plan_appendf(out, outSize, " Nothing was changed.");
}

// Synthesize a single-issue CurvePlanResult when a target builder rejects a
// point after pre-write planning (e.g. a non-reset delta apply or after a
// separate scalar write refreshed the live curve) so the user still gets the
// same physical voltage/clock/range wording instead of a generic error.
static inline bool curve_plan_format_target_failure(
    CurvePlanReason reason, int ci, unsigned int voltUv, unsigned int targetMHz,
    long long baseKHz, long long adjustmentKHz, long long adjustmentHz,
    CurvePlanPointKind kind, CurvePlanRange range, bool nothingChanged,
    char* out, size_t outSize) {
    if (!out || outSize == 0 || reason == CURVE_PLAN_REASON_NONE) return false;
    CurvePlanResult r = {};
    r.disposition = CURVE_PLAN_REFUSED;
    r.evidence = CURVE_PLAN_EVIDENCE_TRANSACTION_BASELINE;
    r.range = range;
    r.lockCi = (reason == CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE ||
                reason == CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE) ? ci : -1;
    r.lockMHz = r.lockCi >= 0 ? targetMHz : 0u;
    r.lockVoltUv = r.lockCi >= 0 ? voltUv : 0u;
    if (reason == CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE) {
        r.anchorOnlyMaxKHz = baseKHz + (long long)range.maxKHz;
        r.anchorOnlyMaxHz = r.anchorOnlyMaxKHz * 1000LL;
    }
    // The lock mode is not known here, so the window is the anchor's own
    // range: what any lock at this voltage can ask for.
    if (r.lockCi >= 0 && baseKHz > 0) {
        r.windowValid = true;
        r.windowHighHz = (baseKHz + (long long)range.maxKHz) * 1000LL;
        const long long lowHz = (baseKHz + (long long)range.minKHz) * 1000LL;
        r.windowLowHz = lowHz > 0 ? lowHz : 0;
        r.windowLowShown = lowHz > 0;
    }
    CurvePlanIssue issue = {};
    issue.reason = reason;
    issue.proven = true;
    issue.ci = ci;
    issue.worstCi = ci;
    issue.voltUv = voltUv;
    issue.worstVoltUv = voltUv;
    issue.targetMHz = targetMHz;
    issue.worstMHz = targetMHz;
    issue.targetHz = (long long)targetMHz * 1000000LL;
    issue.worstHz = issue.targetHz;
    issue.baseKHz = baseKHz;
    issue.baseHz = baseKHz * 1000LL;
    issue.adjustmentKHz = adjustmentKHz;
    issue.adjustmentHz = adjustmentHz;
    if (reason == CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE ||
        (reason == CURVE_PLAN_REASON_POINT_OUT_OF_RANGE &&
         adjustmentHz > (long long)range.maxKHz * 1000LL)) {
        issue.limitKHz = range.maxKHz;
    } else if (reason == CURVE_PLAN_REASON_ANCHOR_BELOW_RANGE ||
               reason == CURVE_PLAN_REASON_POINT_OUT_OF_RANGE ||
               reason == CURVE_PLAN_REASON_FLATTEN_UNSUPPORTED) {
        issue.limitKHz = range.minKHz;
    }
    issue.limitHz = issue.limitKHz * 1000LL;
    issue.affectedCount = 1;
    issue.kind = kind;
    curve_plan_add_issue(&r, issue);
    // A point the builder found beyond the range: name the clock that holds.
    if (reason == CURVE_PLAN_REASON_POINT_OUT_OF_RANGE && baseKHz > 0) {
        CurvePlanPointLimit& p = r.pointLimits[r.pointLimitCount++];
        p.ci = ci;
        p.voltUv = voltUv;
        p.targetMHz = targetMHz;
        p.baseHz = baseKHz * 1000LL;
        p.limitHz = issue.limitHz;
        p.above = adjustmentHz > (long long)range.maxKHz * 1000LL;
        p.proven = true;
        p.kind = kind;
    }
    curve_plan_format_message(r, nothingChanged, out, outSize);
    return out[0] != 0;
}

// One bounded summary line plus one line per issue (at most
// CURVE_PLAN_MAX_ISSUES), for the platform's own logger.
typedef void (*CurvePlanLogFn)(const char* line);

static inline void curve_plan_log(const CurvePlanResult& r, const char* phase,
                                  CurvePlanLogFn log) {
    if (!log) return;
    const CurvePlanHoldWindow hold = curve_plan_hold_window(r);
    const int edge = curve_plan_lock_edge(r);
    char line[640];
    snprintf(line, sizeof(line),
        "curve-plan: phase=%s disposition=%s evidence=%s lock=%s ci=%d mhz=%u mv=%u"
        " range=%d..%d kHz source=%s issues=%d omitted=%d anchorOnlyMax=%lld kHz"
        " tailLowerBound=%lld kHz tailFloor=%lld kHz measured=%d window=%s%u..%u MHz"
        " hold=%s%u..%u MHz edge=%s pinFits=%d pinHolds=%d pointLimits=%d+%d\n",
        phase ? phase : "?", curve_plan_disposition_name(r.disposition),
        curve_plan_evidence_name(r.evidence), lock_mode_name(r.lockMode), r.lockCi,
        r.lockMHz, r.lockVoltUv / 1000u, r.range.minKHz, r.range.maxKHz,
        curve_plan_range_source_name(r.range.source), r.issueCount, r.omittedIssues,
        r.anchorOnlyMaxKHz, r.tailLowerBoundKHz, r.tailFloorKHz,
        r.tailFloorMeasured ? 1 : 0,
        !r.windowValid ? "none:" : r.windowLowShown ? "" : "model:",
        curve_plan_window_low_mhz(r), curve_plan_window_high_mhz(r),
        !hold.valid ? "none:" : !hold.holds ? "narrow:" : "", hold.lowMHz, hold.highMHz,
        edge > 0 ? "high" : edge < 0 ? "low" : "none", r.pinFits ? 1 : 0, r.pinHolds ? 1 : 0,
        r.pointLimitCount, r.pointLimitOmitted);
    log(line);
    for (int k = 0; k < r.issueCount; ++k) {
        const CurvePlanIssue& i = r.issues[k];
        snprintf(line, sizeof(line),
            "curve-plan: issue=%s proven=%d first=ci%d/%umV target=%u MHz base=%lld kHz"
            " adjust=%lld kHz limit=%lld kHz worst=ci%d/%umV/%u MHz count=%d kind=%d"
            " inferred=%d below700=%d exactHz(target/base/adjust/limit/worst)=%lld/%lld/%lld/%lld/%lld\n",
            curve_plan_reason_name(i.reason), i.proven ? 1 : 0, i.ci, i.voltUv / 1000u,
            i.targetMHz, i.baseKHz, i.adjustmentKHz, i.limitKHz, i.worstCi,
            i.worstVoltUv / 1000u, i.worstMHz, i.affectedCount, (int)i.kind,
            i.inferredFromProgrammed ? 1 : 0, i.belowVoltageRule ? 1 : 0,
            i.targetHz, i.baseHz, i.adjustmentHz, i.limitHz, i.worstHz);
        log(line);
    }
    for (int k = 0; k < r.pointLimitCount; ++k) {
        const CurvePlanPointLimit& p = r.pointLimits[k];
        snprintf(line, sizeof(line),
            "curve-plan: point-limit ci=%d/%umV target=%u MHz base=%lld Hz bound=%lld Hz"
            " reach=%u MHz hold=%u MHz side=%s kind=%d proven=%d%s\n",
            p.ci, p.voltUv / 1000u, p.targetMHz, p.baseHz, p.limitHz,
            curve_plan_point_reach_mhz(p), curve_plan_point_hold_mhz(r, p),
            p.above ? "max" : "min", (int)p.kind, p.proven ? 1 : 0,
            k + 1 == r.pointLimitCount && r.pointLimitOmitted > 0 ? " (more omitted)" : "");
        log(line);
    }
}

#endif  // GREEN_CURVE_CURVE_FEASIBILITY_MESSAGE_H
