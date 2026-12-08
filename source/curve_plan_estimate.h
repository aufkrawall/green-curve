// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_CURVE_PLAN_ESTIMATE_H
#define GREEN_CURVE_CURVE_PLAN_ESTIMATE_H

// The planner input for a curve that carries offsets, rebuilt over the GUI's
// stock-base estimate (vf_stock_base_policy.h) so Apply can offer clocks that
// work before the service resets the curve.  Pure.
//
// Over a shaped curve the pre-write plan proves nothing (curve_feasibility_
// plan.h): live - offset is not the stock clock next to a large offset step or
// on a collapsed tail, so the service resets first and judges over the exact
// post-reset stock.  A request that cannot work then ends at stock defaults
// with no offer.  This plan stands in for that judgement only to OFFER:
//   - every graphics base must be measured -- a clean point's live - offset or
//     the aligned stock snapshot of this GPU -- never interpolated
//     (VfStockBaseEstimate.guessed);
//   - no separate graphics clock offset may be active (the readback then
//     carries a shift the VF offsets do not show);
//   - the plan's evidence is CURVE_PLAN_EVIDENCE_STOCK_ESTIMATE, which proves
//     nothing: curve_plan_suggest_fix() offers only for clear misses, with
//     the estimate's error as extra headroom, and the GUI always offers
//     "apply as asked" beside it.  The service still decides over the exact
//     stock curve after its reset.

#include "curve_plan_suggestion.h"
#include "vf_stock_base_policy.h"

enum CurvePlanEstimateStatus {
    CURVE_PLAN_ESTIMATE_USABLE = 0,
    CURVE_PLAN_ESTIMATE_NONE = 1,      // no valid estimate (or a base missing)
    CURVE_PLAN_ESTIMATE_SCALAR = 2,    // a separate graphics clock offset is active
    CURVE_PLAN_ESTIMATE_UNSHAPED = 3,  // nothing to estimate: the plain plan is exact
    CURVE_PLAN_ESTIMATE_GUESSED = 4,   // a graphics base is interpolated
};

static inline const char* curve_plan_estimate_status_name(CurvePlanEstimateStatus s) {
    switch (s) {
        case CURVE_PLAN_ESTIMATE_USABLE: return "usable";
        case CURVE_PLAN_ESTIMATE_NONE: return "none";
        case CURVE_PLAN_ESTIMATE_SCALAR: return "scalar-offset";
        case CURVE_PLAN_ESTIMATE_UNSHAPED: return "unshaped";
        case CURVE_PLAN_ESTIMATE_GUESSED: return "guessed-base";
        default: return "unknown";
    }
}

// The estimated stock curve with zero offsets, in the planner's arrays.
struct CurvePlanStockEstimate {
    CurvePlanEstimateStatus status;
    int guessedCi;  // GUESSED / NONE: the first point that decided it
    VFCurvePoint curve[VF_NUM_POINTS];
    int offsetsKHz[VF_NUM_POINTS];
    long long frequencyHz[VF_NUM_POINTS];
    long long offsetsHz[VF_NUM_POINTS];
};

static inline void curve_plan_stock_estimate_build(const VfStockBaseEstimate& est,
    const VFCurvePoint* live, int graphicsEnd, int scalarOffsetKHz,
    CurvePlanStockEstimate* out) {
    if (!out) return;
    *out = CurvePlanStockEstimate{};
    out->guessedCi = -1;
    if (!est.valid || !live) {
        out->status = CURVE_PLAN_ESTIMATE_NONE;
        return;
    }
    if (scalarOffsetKHz != 0) {
        out->status = CURVE_PLAN_ESTIMATE_SCALAR;
        return;
    }
    if (!est.shaped) {
        out->status = CURVE_PLAN_ESTIMATE_UNSHAPED;
        return;
    }
    const int end = graphicsEnd < VF_NUM_POINTS ? graphicsEnd : VF_NUM_POINTS;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        out->curve[ci].volt_uV = live[ci].volt_uV;
        if (live[ci].freq_kHz == 0) continue;
        const long long baseKHz = est.baseKHz[ci];
        if (ci < end && est.guessed[ci]) {
            out->status = CURVE_PLAN_ESTIMATE_GUESSED;
            out->guessedCi = ci;
            return;
        }
        if (baseKHz <= 0 || baseKHz > (long long)UINT_MAX) {
            out->status = CURVE_PLAN_ESTIMATE_NONE;
            out->guessedCi = ci;
            return;
        }
        out->curve[ci].freq_kHz = (unsigned int)baseKHz;
        out->frequencyHz[ci] = baseKHz * 1000LL;
    }
    out->status = CURVE_PLAN_ESTIMATE_USABLE;
}

// `live` with its curve replaced by the estimate; `e` must outlive the input.
static inline CurvePlanInput curve_plan_estimate_input(const CurvePlanInput& live,
                                                       const CurvePlanStockEstimate& e) {
    CurvePlanInput in = live;
    in.curve = e.curve;
    in.programmedOffsetsKHz = e.offsetsKHz;
    in.frequencyHz = e.frequencyHz;
    in.programmedOffsetsHz = e.offsetsHz;
    in.evidence = CURVE_PLAN_EVIDENCE_STOCK_ESTIMATE;
    return in;
}

#endif  // GREEN_CURVE_CURVE_PLAN_ESTIMATE_H
