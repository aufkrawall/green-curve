// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Offers over a curve that carries offsets, assertion codes 14780-14799: the
// planner input rebuilt over the GUI's stock-base estimate
// (curve_plan_estimate.h, vf_stock_base_policy.h), its estimate-only
// evidence, the clear-miss rule and extra headroom (curve_plan_suggestion.h,
// vf_stock_drift_policy.h), the wording, and the hover text that rests on the
// same estimate.
//
// The live curve is the RTX 5070 820 mV fixture after an earlier flat tail at
// 2410 MHz: the anchor carries +985 MHz, every tail point -2500 MHz held at
// the plateau (the driver lowers only 1005 MHz), the points below none.

#include <stdio.h>
#include <string.h>

#include "curve_plan_estimate.h"
#include "curve_plan_fixtures.h"

namespace {

// The readback after a flat tail at `lockKHz` on ci 59 over `stock`.
void shaped_after_flatten(const Table& stock, unsigned int lockKHz, Table* live) {
    *live = stock;
    live->curve[59].freq_kHz = lockKHz;
    live->offsets[59] = (int)lockKHz - (int)stock.curve[59].freq_kHz;
    for (int i = 60; i < 127; ++i) {
        long long v = (long long)stock.curve[i].freq_kHz - 1005000;
        if (v < (long long)lockKHz) v = lockKHz;
        live->curve[i].freq_kHz = (unsigned int)v;
        live->offsets[i] = -2500000;
    }
}

struct EstimateCase {
    Table stock;
    Table live;
    VfStockCurveCache cache;
    VfStockBaseEstimate est;
    CurvePlanStockEstimate built;
};

void estimate_case(EstimateCase* c, bool withSnapshot, int scalarKHz = 0) {
    point_limit_fixture(&c->stock);
    shaped_after_flatten(c->stock, 2410000u, &c->live);
    c->cache = VfStockCurveCache{};
    const VfFloorTopology floor =
        vf_floor_topology_compute(c->stock.curve, c->stock.offsets, VF_NUM_POINTS);
    if (withSnapshot)
        vf_stock_curve_cache_observe(&c->cache, c->stock.curve, c->stock.offsets, floor, 0, false);
    c->est = vf_estimate_stock_base(c->live.curve, c->live.offsets, floor, &c->cache, 0);
    curve_plan_stock_estimate_build(c->est, c->live.curve, floor.graphicsEnd, scalarKHz,
                                    &c->built);
}

CurvePlanResult plan_estimate(const EstimateCase& c, const DesiredSettings& d) {
    CurvePlanInput live = plan_input_windows(c.live, d, CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE,
                                             nvml_range(-2500, 1000));
    live.tailFloorKHz = -1005000;
    return curve_plan_evaluate(curve_plan_estimate_input(live, c.built));
}

CurvePlanResult replan_estimate(const EstimateCase& c, const DesiredSettings& d,
                                const CurvePlanSuggestion& s) {
    CurvePlanInput live = plan_input_windows(c.live, d, CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE,
                                             nvml_range(-2500, 1000));
    live.tailFloorKHz = -1005000;
    static DesiredSettings scratch;
    return curve_plan_suggestion_replan(curve_plan_estimate_input(live, c.built), s, &scratch);
}

int estimate_cases() {
    static EstimateCase c;
    estimate_case(&c, true);
    // 14780-14781: the snapshot restores every stock clock, the clamped tail
    // included, so nothing is guessed.
    if (!c.est.shaped || !c.est.thermalAligned || c.built.status != CURVE_PLAN_ESTIMATE_USABLE)
        return 14780;
    for (int i = 45; i < 127; ++i)
        if (c.built.curve[i].freq_kHz != c.stock.curve[i].freq_kHz || c.built.offsetsKHz[i] != 0)
            return 14781;
    // 14782-14785: the shaped curve proves nothing; the estimate finds the
    // same failures, names them as estimated, and the offer keeps 45 MHz.
    const DesiredSettings d = point_limit_request();
    CurvePlanInput liveIn = plan_input_windows(c.live, d, CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE,
                                               nvml_range(-2500, 1000));
    liveIn.tailFloorKHz = -1005000;
    CurvePlanResult r = curve_plan_evaluate(liveIn);
    if (r.disposition == CURVE_PLAN_REFUSED ||
        curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14782;
    r = plan_estimate(c, d);
    if (r.disposition != CURVE_PLAN_NEEDS_FRESH_BASELINE ||
        r.evidence != CURVE_PLAN_EVIDENCE_STOCK_ESTIMATE || curve_plan_hold_margin_mhz(r) != 45)
        return 14783;
    char message[1024];
    curve_plan_format_message(r, false, message, sizeof(message));
    if (strcmp(message, "2600 MHz at 820 mV requires a +1175 MHz point adjustment. The current"
                        " permitted maximum is +1000 MHz (driver graphics offset range). At 820 mV"
                        " a flat tail holds from 2227 to 2380 MHz (45 MHz inside its estimated"
                        " 2182..2425 MHz limits, for temperature drift and estimate error). Also,"
                        " 2540 MHz at 810 mV (at most 2200 MHz holds) and 2570 MHz at 815 mV (at"
                        " most 2290 MHz holds) exceed the +1000 MHz maximum. These limits are"
                        " estimated from this GPU's stock curve, since the current curve carries"
                        " offsets; Apply checks them exactly after its reset.") != 0)
        return 14784;
    CurvePlanSuggestion s = curve_plan_suggest_fix(r);
    char fixes[256];
    curve_plan_format_fixes(s, "flat tail", fixes, sizeof(fixes));
    if (!s.setClock || s.clockMHz != 2380 || s.usePin || s.pointFixCount != 2 ||
        strcmp(fixes, "the flat tail to 2380 MHz and the points at 810 and 815 mV to 2200 and"
                      " 2290 MHz") != 0) return 14785;
    // 14786: taken, the estimate has nothing left to say.
    if (replan_estimate(c, d, s).disposition != CURVE_PLAN_REPRESENTABLE) return 14786;
    // 14787-14789: only clear misses.  2440 MHz misses the 2425 MHz estimate
    // by 15 MHz (the estimate may be that far off): no offer; 2460 MHz does.
    r = plan_estimate(c, flatten_request(59, 2440));
    if (r.disposition != CURVE_PLAN_NEEDS_FRESH_BASELINE ||
        curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14787;
    r = plan_estimate(c, flatten_request(59, 2460));
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2380 || s.pointFixCount != 0) return 14788;
    // A clear lock miss beside a borderline point: the service decides.
    DesiredSettings nearPoint = flatten_request(59, 2600);
    nearPoint.hasCurvePoint[57] = true;
    nearPoint.curvePointMHz[57] = 2260;  // 15 MHz over its 2245 MHz estimate
    if (curve_plan_suggestion_any(curve_plan_suggest_fix(plan_estimate(c, nearPoint)))) return 14789;
    // 14790: a clock the estimate accepts gets no offer.
    if (plan_estimate(c, flatten_request(59, 2380)).disposition != CURVE_PLAN_REPRESENTABLE)
        return 14790;
    // 14791: a typed point above the lock is no clock problem: no offer.
    DesiredSettings above = flatten_request(59, 2600);
    above.hasCurvePoint[58] = true;
    above.curvePointMHz[58] = 2700;
    if (curve_plan_suggestion_any(curve_plan_suggest_fix(plan_estimate(c, above)))) return 14791;
    // 14792-14794: no snapshot, a separate clock offset, or an unshaped curve:
    // no estimate to offer from.
    static EstimateCase g;
    estimate_case(&g, false);
    if (g.built.status != CURVE_PLAN_ESTIMATE_GUESSED || g.built.guessedCi != 60 ||
        !g.est.guessed[60] || g.est.guessed[59]) return 14792;
    static EstimateCase sc;
    estimate_case(&sc, true, 100000);
    if (sc.built.status != CURVE_PLAN_ESTIMATE_SCALAR) return 14793;
    const VfFloorTopology floor =
        vf_floor_topology_compute(c.stock.curve, c.stock.offsets, VF_NUM_POINTS);
    static CurvePlanStockEstimate plain;
    curve_plan_stock_estimate_build(
        vf_estimate_stock_base(c.stock.curve, c.stock.offsets, floor, &c.cache, 0),
        c.stock.curve, floor.graphicsEnd, 0, &plain);
    if (plain.status != CURVE_PLAN_ESTIMATE_UNSHAPED) return 14794;
    // 14795-14796: the hover text over the same estimate names it and keeps
    // the same 45 MHz, and still fits its buffer.
    long long base[VF_NUM_POINTS] = {};
    for (int i = 0; i < VF_NUM_POINTS; ++i) base[i] = c.est.baseKHz[i];
    CurveAnchorWindow w = curve_anchor_window_khz(base, c.live.curve, 127, 59, -2500000, 1000000,
                                                  -1005000);
    w.estimated = true;
    char text[384] = {};
    curve_anchor_window_describe(w, c.live.curve[59].volt_uV, text, sizeof(text));
    if (!strstr(text, "At 820 mV a flat tail holds from 2227 to 2380 MHz (measured driver"
                      " limit).") ||
        !strstr(text, " Estimated from this GPU's stock curve, since the curve carries offsets;"
                      " these clocks keep 45 MHz inside the limits, for temperature drift and"
                      " estimate error.")) return 14795;
    w = curve_anchor_window_khz(base, c.live.curve, 127, 56, -2500000, 1000000, -1005000);
    w.estimated = true;
    curve_anchor_window_describe(w, c.live.curve[56].volt_uV, text, sizeof(text));
    if (strlen(text) + 1 >= sizeof(text) || !strstr(text, "no flat tail is possible"))
        return 14796;
    // 14797: in a service-sized buffer the further issue is counted instead,
    // and the estimate sentence still ends the message whole.
    char small[512];
    curve_plan_format_message(plan_estimate(c, d), false, small, sizeof(small));
    const char* tail = "1 further constraint also fails. These limits are estimated from this"
                       " GPU's stock curve, since the current curve carries offsets; Apply checks"
                       " them exactly after its reset.";
    const size_t n = strlen(small);
    if (n < strlen(tail) || strcmp(small + n - strlen(tail), tail) != 0) return 14797;
    // 14805-14809: Pin over a stock estimate when no flat-tail clock holds at
    // that voltage (800 mV ci=56: tail floor 2182 > anchor max 2162).
    r = plan_estimate(c, flatten_request(56, 1162));
    s = curve_plan_suggest_fix(r);
    curve_plan_format_message(r, false, message, sizeof(message));
    if (s.setClock || !s.usePin || s.pinMHz != 1162 || s.pointFixCount != 0 ||
        !strstr(message, "Pin (hard lock) can hold 1162 MHz at 800 mV")) return 14805;
    // 14806: when a flat-tail clock holds (820 mV ci=59: 2227..2380 MHz), the
    // estimate offer keeps the 3-button clock choice and does not add Pin.
    r = plan_estimate(c, flatten_request(59, 1725));
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2227 || s.usePin) return 14806;
    // 14807: over a stock estimate pinHolds keeps the full 45 MHz headroom
    // (15 drift + 30 estimate): 2130 MHz at 800 mV (32 MHz below 2162) fits
    // but does not hold; 2110 MHz (52 MHz below 2162) holds and offers Pin.
    r = plan_estimate(c, flatten_request(56, 2130));
    if (!r.pinFits || r.pinHolds || curve_plan_suggestion_any(curve_plan_suggest_fix(r)))
        return 14807;
    r = plan_estimate(c, flatten_request(56, 2110));
    s = curve_plan_suggest_fix(r);
    if (!r.pinHolds || s.setClock || !s.usePin || s.pinMHz != 2110) return 14807;
    // 14808: an out-of-range typed point below the lock alongside an impossible
    // flat tail gets no Pin offer (Pin would leave that point failing).
    DesiredSettings badPt = flatten_request(56, 2110);
    badPt.hasCurvePoint[50] = true;
    badPt.curvePointMHz[50] = 1900;  // stock ~638 MHz: clear +1000 MHz miss, below 2110 lock
    if (curve_plan_suggestion_any(curve_plan_suggest_fix(plan_estimate(c, badPt)))) return 14808;
    // 14809: at 810 mV (ci=57, window 2182..2245 MHz, too narrow for 45 MHz
    // headroom), 2160 MHz has pinHolds=1 but misses the 2182 MHz tail estimate
    // by only 22 MHz (inside 30 MHz) -> no offer; 2140 MHz misses by 42 MHz -> Pin.
    r = plan_estimate(c, flatten_request(57, 2160));
    if (!r.pinHolds || curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14809;
    s = curve_plan_suggest_fix(plan_estimate(c, flatten_request(57, 2140)));
    if (s.setClock || !s.usePin || s.pinMHz != 2140) return 14809;
    // 14810-14815: post-refusal prompt formatting preserves the service's
    // outcome/recovery wording and picks the right button layout without an
    // "apply as asked" option.
    char prompt[1024] = {};
    const char* svc = "Service refusal. Nothing was changed.";
    // 14810: exact unshaped refusal with both clock and Pin -> Yes/No/Cancel.
    const DesiredSettings exactReq = flatten_request(59, 1725);
    CurvePlanInput exactIn = plan_input_windows(c.stock, exactReq,
        CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE, nvml_range(-2500, 1000));
    exactIn.tailFloorKHz = -1005000;
    CurvePlanResult exact = curve_plan_evaluate(exactIn);
    CurvePlanSuggestion exactS = curve_plan_suggest_fix(exact);
    if (curve_plan_post_refusal_format_prompt(exact, exactS, svc, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC ||
        strncmp(prompt, svc, strlen(svc)) != 0 ||
        !strstr(prompt, "Yes: set the flat tail to 2197 MHz in the editor.") ||
        !strstr(prompt, "No: pin 1725 MHz instead") ||
        strstr(prompt, "estimated") || strstr(prompt, "apply as asked"))
        return 14810;
    // 14811: exact refusal with clock + point fixes -> Fix Yes/No, no Pin.
    const DesiredSettings ptReq = point_limit_request();
    CurvePlanInput ptIn = plan_input_windows(c.stock, ptReq,
        CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE, nvml_range(-2500, 1000));
    ptIn.tailFloorKHz = -1005000;
    CurvePlanResult ptR = curve_plan_evaluate(ptIn);
    CurvePlanSuggestion ptS = curve_plan_suggest_fix(ptR);
    if (curve_plan_post_refusal_format_prompt(ptR, ptS, svc, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_FIX_YESNO ||
        !strstr(prompt, "Set the flat tail to 2410 MHz and the points at 810 and 815 mV to 2230"
                        " and 2320 MHz in the editor?"))
        return 14811;
    // 14812: exact refusal with Pin only (800 mV) -> Pin Yes/No.
    const DesiredSettings pinReq = flatten_request(56, 1162);
    CurvePlanInput pinIn = plan_input_windows(c.stock, pinReq,
        CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE, nvml_range(-2500, 1000));
    pinIn.tailFloorKHz = -1005000;
    CurvePlanResult pinR = curve_plan_evaluate(pinIn);
    CurvePlanSuggestion pinS = curve_plan_suggest_fix(pinR);
    if (curve_plan_post_refusal_format_prompt(pinR, pinS, svc, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_PIN_YESNO ||
        !strstr(prompt, "Switch this lock to Pin (hard lock) at 1162 MHz in the editor?"))
        return 14812;
    // 14813: shaped-recovery estimate refusal with clock -> Fix Yes/No with estimate note.
    const char* restored = "Tail refused. Previous settings were restored.";
    r = plan_estimate(c, flatten_request(59, 1725));
    s = curve_plan_suggest_fix(r);
    if (curve_plan_post_refusal_format_prompt(r, s, restored, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_FIX_YESNO ||
        strncmp(prompt, restored, strlen(restored)) != 0 ||
        !strstr(prompt, "Set the flat tail to 2227 MHz in the editor (estimated from this GPU's"
                        " stock curve)?"))
        return 14813;
    // 14814: shaped-recovery estimate refusal with Pin only -> Pin Yes/No, no estimate note.
    r = plan_estimate(c, flatten_request(56, 1162));
    s = curve_plan_suggest_fix(r);
    if (curve_plan_post_refusal_format_prompt(r, s, restored, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_PIN_YESNO ||
        !strstr(prompt, "Switch this lock to Pin (hard lock) at 1162 MHz in the editor?") ||
        strstr(prompt, "(estimated from"))
        return 14814;
    // 14815: empty suggestion returns NONE; empty serviceMessage falls back to planner text.
    CurvePlanSuggestion emptyS = {};
    if (curve_plan_post_refusal_format_prompt(exact, emptyS, svc, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_NONE || prompt[0] != '\0')
        return 14815;
    if (curve_plan_post_refusal_format_prompt(exact, exactS, "", prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC ||
        !strstr(prompt, "A flat tail at 820 mV cannot hold 1725 MHz"))
        return 14815;
    // 14820-14822: post-refusal lock matcher handles exact non-tracking locks,
    // tracking drift, GPU offset edits, and the reset-to-stock jump where
    // appliedGpuOffset drops to 0 while the untouched anchor stays at desired.
    if (!curve_plan_post_refusal_lock_matches(false, 2400u, 2400u, 2400u, false) ||
        curve_plan_post_refusal_lock_matches(false, 2405u, 2405u, 2400u, false) ||
        curve_plan_post_refusal_lock_matches(false, 0u, 0u, 0u, false))
        return 14820;
    if (!curve_plan_post_refusal_lock_matches(true, 1740u, 1440u, 1725u, false) ||
        curve_plan_post_refusal_lock_matches(true, 1725u, 1425u, 1725u, true))
        return 14821;
    // GPU dropped +300 -> 0 on failed Apply: resolved target jumped 1725 -> 2025,
    // untouched anchor stays at 1725, offset controls unchanged -> still matches.
    if (!curve_plan_post_refusal_lock_matches(true, 2025u, 1725u, 1725u, false) ||
        curve_plan_post_refusal_lock_matches(true, 2025u, 1725u, 1725u, true) ||
        curve_plan_post_refusal_lock_matches(true, 2025u, 1600u, 1725u, false))
        return 14822;
    // 14823: interpolated/scalar-shifted tooltip estimate does not claim an
    // aligned stock-snapshot reading and still fits its 384-byte buffer.
    w = curve_anchor_window_khz(base, c.live.curve, 127, 59, -2500000, 1000000, -1005000);
    w.estimated = true;
    w.interpolated = true;
    curve_anchor_window_describe(w, c.live.curve[59].volt_uV, text, sizeof(text));
    if (strlen(text) + 1 >= sizeof(text) ||
        !strstr(text, "Estimated from the current shaped curve (no aligned stock reading for this"
                      " point)") ||
        !strstr(text, "45 MHz inside the limits") ||
        strstr(text, "from this GPU's stock curve"))
        return 14823;
    // 14824: point-only request without a lock still produces a point-fix
    // suggestion and a valid post-refusal Fix Yes/No prompt.
    DesiredSettings ptOnly = {};
    ptOnly.resetOcBeforeApply = 1;
    ptOnly.hasCurvePoint[57] = 1;
    ptOnly.curvePointMHz[57] = 2540;
    CurvePlanInput ptOnlyIn = plan_input_windows(c.stock, ptOnly,
        CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE, nvml_range(-2500, 1000));
    ptOnlyIn.tailFloorKHz = -1005000;
    const CurvePlanResult ptOnlyR = curve_plan_evaluate(ptOnlyIn);
    const CurvePlanSuggestion ptOnlyS = curve_plan_suggest_fix(ptOnlyR);
    if (ptOnlyS.setClock || ptOnlyS.usePin || ptOnlyS.pointFixCount != 1 ||
        ptOnlyS.pointFixes[0].ci != 57 || ptOnlyS.pointFixes[0].toMHz != 2230 ||
        curve_plan_post_refusal_format_prompt(ptOnlyR, ptOnlyS, svc, prompt, sizeof(prompt)) !=
            CURVE_PLAN_POST_REFUSAL_FIX_YESNO ||
        !strstr(prompt, "Set the point at 810 mV to 2230 MHz in the editor?"))
        return 14824;
    return 0;
}

}  // namespace

int run_curve_plan_estimate_tests() {
    return estimate_cases();
}
