// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Measured flatten-tail depth, assertion codes 14630-14689 and 14740-14779:
// the measurement from a flatten readback and its persisted record
// (vf_tail_floor_policy.h), the v41 wire record (service_vf_tail_floor.h), the
// planner's clock window, its stock-drift headroom (vf_stock_drift_policy.h)
// and the messages and offers built from it (curve_feasibility_plan.h,
// curve_feasibility_message.h, curve_plan_suggestion.h) -- typed points beyond
// the range included -- and the post-write mismatch text
// (curve_target_mismatch_message.h).
//
// The RTX 5070 fixture carries the 2026-12-08 readback: stock 1162 MHz at
// 800 mV (ci 56), 2205 at 875 mV (ci 68), 2452 at 920 mV (ci 75) and 3187 at
// 1240 mV (ci 126).  The driver accepted a uniform -2500 MHz tail and read it
// back, but every tail point landed 1005 MHz below stock, so no flatten at
// 800 mV could hold below ~2182 MHz.

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "gpu_core.h"
#include "service_protocol.h"
#include "apply_recovery_text.h"
#include "curve_plan_suggestion.h"
#include "curve_target_mismatch_message.h"
#include "curve_plan_fixtures.h"

namespace {

// The readback after the uniform tail write at `lockCi`: every tail point
// `depthKHz` below stock, never below the plateau (the driver's monotonic rule).
void after_flatten(const Table& stock, int lockCi, unsigned int lockKHz, long long depthKHz,
                   unsigned int* live, int* programmed) {
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        live[i] = stock.curve[i].freq_kHz;
        programmed[i] = 0;
    }
    live[lockCi] = lockKHz;
    for (int i = lockCi + 1; i < 127; ++i) {
        long long v = (long long)stock.curve[i].freq_kHz + depthKHz;
        if (v < (long long)lockKHz) v = lockKHz;
        live[i] = (unsigned int)v;
        programmed[i] = -2500000;
    }
}

struct Readback {
    int stock[VF_NUM_POINTS];
    unsigned int live[VF_NUM_POINTS];
    int programmed[VF_NUM_POINTS];
    bool tail[VF_NUM_POINTS];
};

void readback_for(const Table& t, int lockCi, unsigned int lockKHz, long long depthKHz,
                  Readback* rb) {
    memset(rb, 0, sizeof(*rb));
    after_flatten(t, lockCi, lockKHz, depthKHz, rb->live, rb->programmed);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        rb->stock[i] = (int)t.curve[i].freq_kHz;
        rb->tail[i] = i >= lockCi && i < 127;
    }
}

CurvePlanResult plan_rtx(const Table& t, const DesiredSettings& d, int tailFloorKHz) {
    CurvePlanInput in = plan_input_windows(t, d, CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE,
                                           nvml_range(-2500, 1000));
    in.tailFloorKHz = tailFloorKHz;
    return curve_plan_evaluate(in);
}

VfTailFloorMeasurement measure_log_case() {
    static Table t;
    rtx5070_stock(&t);
    static Readback rb;
    readback_for(t, 56, 1162000u, -1005000, &rb);
    return vf_tail_floor_measure(rb.stock, rb.live, rb.programmed, rb.tail, VF_NUM_POINTS, 56,
                                 1162000, -2500000);
}

int measurement_cases() {
    static Table t;
    rtx5070_stock(&t);
    if (t.curve[56].volt_uV != 800000u || t.curve[68].volt_uV != 875000u ||
        t.curve[75].volt_uV != 920000u || t.curve[126].volt_uV != 1240000u ||
        t.curve[56].freq_kHz != 1162000u || t.curve[68].freq_kHz != 2205000u ||
        t.curve[126].freq_kHz != 3187000u) return 14630;
    const VfTailFloorMeasurement m = measure_log_case();
    if (!m.measured || !m.driverLimited || m.effectiveMinKHz != -1005000 ||
        m.writtenKHz != -2500000) return 14631;
    // The highest tail point decides how low the plateau can go; points the
    // monotonic rule pulled onto the plateau carry no depth evidence.
    if (m.reachedCi != 126 || m.reachedKHz != 2182000 || m.collapsedOnPlateau == 0 ||
        m.skippedNotWritten != 0 || m.firstSampleCi <= 56) return 14632;
    // Points that do not carry the written offset are not evidence.
    static Readback rb;
    readback_for(t, 56, 1162000u, -1005000, &rb);
    for (int i = 57; i < 127; i += 2) rb.programmed[i] = -2400000;
    VfTailFloorMeasurement partial = vf_tail_floor_measure(rb.stock, rb.live, rb.programmed,
        rb.tail, VF_NUM_POINTS, 56, 1162000, -2500000);
    if (!partial.measured || partial.skippedNotWritten == 0 || partial.samples >= m.samples ||
        partial.effectiveMinKHz != -1005000) return 14633;
    // Pascal-like: the written depth took effect.  Measured, not a limit.
    readback_for(t, 56, 300000u, -2500000, &rb);
    VfTailFloorMeasurement full = vf_tail_floor_measure(rb.stock, rb.live, rb.programmed,
        rb.tail, VF_NUM_POINTS, 56, 300000, -2500000);
    if (!full.measured || full.driverLimited || full.effectiveMinKHz != -2500000) return 14634;
    // Two unclamped points are not a measurement.
    readback_for(t, 124, 3100000u, -1005000, &rb);
    rb.live[125] = 3100000u + 50000u;
    rb.live[126] = 3100000u + 60000u;
    rb.stock[125] = (int)rb.live[125] + 1005000;
    rb.stock[126] = (int)rb.live[126] + 1005000;
    if (vf_tail_floor_measure(rb.stock, rb.live, rb.programmed, rb.tail, VF_NUM_POINTS, 124,
            3100000, -2500000).measured) return 14635;
    // A non-negative written offset never lowers anything: nothing to learn.
    readback_for(t, 56, 1162000u, -1005000, &rb);
    if (vf_tail_floor_measure(rb.stock, rb.live, rb.programmed, rb.tail, VF_NUM_POINTS, 56,
            1162000, 0).measured) return 14636;
    return 0;
}

int record_cases() {
    const VfTailFloorMeasurement m = measure_log_case();
    VfTailFloor stored = {};
    if (vf_tail_floor_update(&stored, m, 0xABCD1234u, 0x20000u, 5u) != VF_TAIL_FLOOR_UPDATE_LEARNED ||
        !stored.valid || stored.effectiveMinKHz != -1005000 || stored.writtenKHz != -2500000 ||
        stored.samples != m.samples) return 14640;
    if (!vf_tail_floor_matches(stored, 0xABCD1234u, 0x20000u, 5u) ||
        vf_tail_floor_matches(stored, 0xABCD1235u, 0x20000u, 5u) ||
        vf_tail_floor_matches(stored, 0xABCD1234u, 0x20000u, 6u)) return 14641;
    // Never deeper than the range, never positive.
    if (vf_tail_floor_effective_khz(-2500000, -1005000) != -1005000 ||
        vf_tail_floor_effective_khz(-2500000, 0) != -2500000 ||
        vf_tail_floor_effective_khz(-1000000, -1005000) != -1000000 ||
        vf_tail_floor_effective_khz(-2500000, 5) != -2500000) return 14642;
    // The full depth measured on ANOTHER GPU leaves this record alone; on the
    // same GPU and driver it clears it.
    static Table t;
    rtx5070_stock(&t);
    static Readback rb;
    readback_for(t, 56, 300000u, -2500000, &rb);
    const VfTailFloorMeasurement full = vf_tail_floor_measure(rb.stock, rb.live, rb.programmed,
        rb.tail, VF_NUM_POINTS, 56, 300000, -2500000);
    if (vf_tail_floor_update(&stored, full, 0x1u, 0x20000u, 5u) != VF_TAIL_FLOOR_UPDATE_NONE ||
        !stored.valid) return 14643;
    VfTailFloor cleared = stored;
    if (vf_tail_floor_update(&cleared, full, 0xABCD1234u, 0x20000u, 5u) !=
            VF_TAIL_FLOOR_UPDATE_CLEARED || cleared.valid) return 14644;
    const VfTailFloorMeasurement none = {};
    if (vf_tail_floor_update(&stored, none, 0xABCD1234u, 0x20000u, 5u) !=
            VF_TAIL_FLOOR_UPDATE_NONE || !stored.valid) return 14645;
    // One config value, round-tripped exactly.
    char text[160] = {};
    char expected[160] = {};
    snprintf(expected, sizeof(expected), "1,abcd1234,131072,5,-1005000,-2500000,%d", m.samples);
    if (!vf_tail_floor_format(stored, text, sizeof(text)) || strcmp(text, expected) != 0)
        return 14646;
    VfTailFloor parsed = {};
    if (!vf_tail_floor_parse(text, &parsed) || !vf_tail_floor_matches(parsed, 0xABCD1234u,
            0x20000u, 5u) || parsed.effectiveMinKHz != -1005000 || parsed.samples != m.samples)
        return 14647;
    const char* rejected[] = {
        "",
        "2,abcd1234,1,1,-1005000,-2500000,10",          // unknown version
        "1,abcd1234,1,1,-1005000,-2500000",             // missing field
        "1,abcd1234,1,1,-1005000,-2500000,10 ",         // trailing text
        "1,abcd1234,1,1,-1005000,-2500000,10,7",        // extra field
        "1,abcd1234,1,1,-3000000,-2500000,10",          // deeper than written
        "1,abcd1234,1,1,-1005000,-2500000,2",           // too few samples
        "1,zz,1,1,-1005000,-2500000,10",                // not hex
        "1,abcd1234,1,1,-99999999999,-2500000,10",      // overflow
        "1, abcd1234,1,1,-1005000,-2500000,10",         // whitespace
        "1,abcd1234,1,1,+5,-2500000,10",                // sign / positive depth
        "1,abcd1234,4294967296,1,-1005000,-2500000,10", // driver word out of range
        "1,\tabcd1234,1,1,-1005000,-2500000,10",        // tab whitespace
        "1,abcd1234,1,1,-1005000,-10000001,10",         // written below wire bound
        "1,abcd1234,1,1,-1005000,-2500000,1025",        // samples above wire bound
    };
    for (const char* bad : rejected) {
        VfTailFloor f = {};
        f.valid = true;
        if (vf_tail_floor_parse(bad, &f) || f.valid) return 14648;
    }
    const VfTailFloor insane = {};
    if (vf_tail_floor_format(insane, text, sizeof(text)) || text[0]) return 14649;
    return 0;
}

int wire_cases() {
    if (sizeof(ServiceVfTailFloor) != 16 ||
        offsetof(ServiceSnapshot, liveSensors) + sizeof(ServiceLiveSensors) !=
            offsetof(ServiceSnapshot, vfTailFloor) ||
        offsetof(ServiceSnapshot, vfTailFloor) + sizeof(ServiceVfTailFloor) !=
            offsetof(ServiceSnapshot, adapterSummaries))
        return 14650;
    VfTailFloor stored = {};
    vf_tail_floor_update(&stored, measure_log_case(), 0xABCD1234u, 1u, 2u);
    const ServiceVfTailFloor published = service_vf_tail_floor_publish(stored, true);
    if (published.valid != 1 || !service_vf_tail_floor_wire_valid(&published) ||
        published.effectiveMinKHz != -1005000 || published.writtenKHz != -2500000 ||
        (int)published.samples != stored.samples) return 14651;
    const ServiceVfTailFloor withheld = service_vf_tail_floor_publish(stored, false);
    if (!service_vf_tail_floor_is_zero(withheld) || !service_vf_tail_floor_wire_valid(&withheld))
        return 14652;
    const VfTailFloor adopted = service_vf_tail_floor_adopt(published);
    if (!adopted.valid || adopted.effectiveMinKHz != -1005000 || adopted.topologyKey != 0 ||
        adopted.driverVersionMs != 0) return 14653;
    ServiceVfTailFloor bad = published;
    bad.reserved[1] = 1;
    if (service_vf_tail_floor_wire_valid(&bad)) return 14654;
    bad = published;
    bad.valid = 2;
    if (service_vf_tail_floor_wire_valid(&bad)) return 14654;
    bad = withheld;
    bad.effectiveMinKHz = -1005000;
    if (service_vf_tail_floor_wire_valid(&bad)) return 14654;
    bad = published;
    bad.effectiveMinKHz = -2600000;
    if (service_vf_tail_floor_wire_valid(&bad)) return 14654;
    bad = published;
    bad.writtenKHz = SERVICE_VF_TAIL_FLOOR_WIRE_MIN_KHZ - 1;
    if (service_vf_tail_floor_wire_valid(&bad)) return 14654;
    if (service_vf_tail_floor_adopt(bad).valid) return 14655;
    if (SERVICE_PROTOCOL_VERSION != 42) return 14656;
    return 0;
}

int planner_cases() {
    static Table t;
    rtx5070_stock(&t);
    char message[512];
    // Without a measurement the range model calls 1162 MHz at 800 mV fine:
    // the very request the apply then wrote, failed and rolled back.
    CurvePlanResult r = plan_rtx(t, flatten_request(56, 1162), 0);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || r.tailFloorMeasured ||
        r.tailLowerBoundKHz != 687000) return 14660;
    r = plan_rtx(t, flatten_request(56, 1162), -1005000);
    const CurvePlanIssue* tail = find_issue(r, CURVE_PLAN_REASON_TAIL_UNREACHABLE);
    if (r.disposition != CURVE_PLAN_REFUSED || !tail || !tail->proven ||
        !r.tailFloorMeasured || r.tailFloorKHz != -1005000 || r.tailLowerBoundKHz != 2182000)
        return 14661;
    if (tail->worstCi != 126 || tail->worstMHz != 2182) return 14662;
    if (!r.windowValid || !r.windowLowShown || !curve_plan_window_empty(r) ||
        curve_plan_window_low_mhz(r) != 2182 || curve_plan_window_high_mhz(r) != 2162 ||
        !r.pinFits) return 14663;
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, "A flat tail at 800 mV cannot hold 1162 MHz: this GPU lowers a VF point"
                         " at most 1005 MHz below stock (measured driver limit), so the tail"
                         " cannot drop below 2182 MHz (at 1240 mV).") ||
        !strstr(message, "No flat tail is possible at 800 mV (it needs at least 2182 MHz, 800 mV"
                         " reaches at most 2162 MHz).") ||
        !strstr(message, "Pin (hard lock) can hold 1162 MHz at 800 mV as a fixed clock.") ||
        !strstr(message, "Nothing was changed.") || strstr(message, "kHz") ||
        strstr(message, "Exact values")) return 14664;
    // The post-write variant leaves room for the recovery sentence in the
    // service's 512-byte response message.
    curve_plan_format_message(r, false, message, sizeof(message));
    if (strlen(message) + strlen(" " GC_APPLY_RECOVERY_VERIFIED_TEXT ".") >= 480) return 14665;
    CurvePlanSuggestion s = curve_plan_suggest_fix(r);
    if (s.setClock || !s.usePin || s.pinMHz != 1162) return 14666;
    // The second attempt (1230 MHz) fails for the same reason: raising the
    // clock cannot help at 800 mV.
    r = plan_rtx(t, flatten_request(56, 1230), -1005000);
    if (r.disposition != CURVE_PLAN_REFUSED || !curve_plan_window_empty(r)) return 14667;
    // 825 mV (ci 60, stock 1509.666 MHz): a flat tail fits from 2182 to
    // 2509 MHz and holds, with a temperature bin inside each limit, from 2197
    // to 2494 MHz.  Offer 2197 MHz or a pin.
    if (t.curve[60].volt_uV != 825000u) return 14668;
    r = plan_rtx(t, flatten_request(60, 1600), -1005000);
    if (r.disposition != CURVE_PLAN_REFUSED || curve_plan_window_empty(r) ||
        curve_plan_window_low_mhz(r) != 2182 || curve_plan_window_high_mhz(r) != 2509) return 14668;
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, "At 825 mV a flat tail holds from 2197 to 2494 MHz (15 MHz inside its"
                         " 2182..2509 MHz limits, for temperature drift).") ||
        !strstr(message, "Pin (hard lock) can hold 1600 MHz at 825 mV")) return 14669;
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2197 || !s.usePin || s.pinMHz != 1600) return 14670;
    // The offered clock applies.
    if (plan_rtx(t, flatten_request(60, 2197), -1005000).disposition != CURVE_PLAN_REPRESENTABLE)
        return 14671;
    // Anchor above range with no measurement: only the upper end is a fact.
    r = plan_rtx(t, flatten_request(56, 2400), 0);
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, "At 800 mV a flat tail holds up to 2147 MHz (15 MHz below its 2162 MHz"
                         " limit, for temperature drift).") ||
        strstr(message, " from ")) return 14672;
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2147 || s.usePin) return 14673;
    // A pin is judged on its anchor alone: 1162 MHz at 800 mV pins fine.
    DesiredSettings pin = flatten_request(56, 1162);
    pin.lockMode = LOCK_MODE_HARD;
    CurvePlanInput in = plan_input_windows(t, pin, CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE,
                                           nvml_range(-2500, 1000));
    in.tailStrategy = CURVE_PLAN_TAIL_ANCHOR_ONLY;
    in.tailFloorKHz = -1005000;
    r = curve_plan_evaluate(in);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || !r.windowValid || r.windowLowShown ||
        curve_plan_window_high_mhz(r) != 2162) return 14674;
    // Another proven constraint (a typed point above the plateau): a clock
    // change alone would not fix the request, so nothing is offered.
    DesiredSettings mixed = flatten_request(60, 1600);
    mixed.hasCurvePoint[58] = true;
    mixed.curvePointMHz[58] = 1700;
    r = plan_rtx(t, mixed, -1005000);
    if (r.disposition != CURVE_PLAN_REFUSED ||
        curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14675;
    return 0;
}

int window_helper_cases() {
    static Table t;
    rtx5070_stock(&t);
    long long base[VF_NUM_POINTS] = {};
    for (int i = 0; i < VF_NUM_POINTS; ++i) base[i] = t.curve[i].freq_kHz;
    CurveAnchorWindow w = curve_anchor_window_khz(base, t.curve, 127, 56, -2500000, 1000000,
                                                  -1005000);
    if (!w.valid || !w.tailMeasured || !w.flattenLowKnown || w.flattenLowKHz != 2182000 ||
        w.highKHz != 2162000) return 14680;
    // The hover window and the planner's agree over the same stock curve.
    const CurvePlanResult r = plan_rtx(t, flatten_request(60, 1600), -1005000);
    const CurveAnchorWindow w60 = curve_anchor_window_khz(base, t.curve, 127, 60, -2500000,
                                                          1000000, -1005000);
    if (w60.flattenLowKHz * 1000 != r.windowLowHz || w60.highKHz * 1000 != r.windowHighHz)
        return 14681;
    // The tooltip's buffer (ui_lock_window_tooltip.cpp).
    char text[384] = {};
    curve_anchor_window_describe(w, t.curve[56].volt_uV, text, sizeof(text));
    if (strcmp(text, "At 800 mV no flat tail is possible on this GPU: the tail cannot drop below"
                     " 2182 MHz (measured driver limit), but this point reaches at most 2162 MHz."
                     " A pin holds up to 2147 MHz. These clocks keep 15 MHz inside the limits,"
                     " since the stock clock drifts with temperature.") != 0) return 14682;
    curve_anchor_window_describe(w60, t.curve[60].volt_uV, text, sizeof(text));
    if (strcmp(text, "At 825 mV a flat tail holds from 2197 to 2494 MHz (measured driver limit)."
                     " A pin holds up to 2494 MHz. These clocks keep 15 MHz inside the limits,"
                     " since the stock clock drifts with temperature.") != 0) return 14683;
    // Unmeasured: the tail bound is only a model and is not shown.
    w = curve_anchor_window_khz(base, t.curve, 127, 56, -2500000, 1000000, 0);
    curve_anchor_window_describe(w, t.curve[56].volt_uV, text, sizeof(text));
    if (w.tailMeasured || w.flattenLowKnown ||
        strcmp(text, "At 800 mV a flat tail or a pin holds up to 2147 MHz. These clocks keep"
                     " 15 MHz inside the limits, since the stock clock drifts with temperature.")
            != 0) return 14684;
    // Outside the populated graphics domain: no window, no text.
    w = curve_anchor_window_khz(base, t.curve, 127, 127, -2500000, 1000000, -1005000);
    curve_anchor_window_describe(w, 0, text, sizeof(text));
    if (w.valid || text[0]) return 14685;
    return 0;
}

int mismatch_cases() {
    char text[512] = {};
    // The 875 mV tail point from the log, judged against its post-reset stock.
    CurveTargetMismatch m = {};
    m.ci = 68;
    m.lockTail = true;
    m.voltMV = 875;
    m.actualMHz = 1200;
    m.targetMHz = 1162;
    m.stockKnown = true;
    m.stockKHz = 2205000;
    m.liveKHz = 1200000;
    m.programmedKHz = -2500000;
    m.rangeKnown = true;
    m.rangeMinKHz = -2500000;
    m.rangeMaxKHz = 1000000;
    curve_target_mismatch_format(m, text, sizeof(text));
    if (strcmp(text, "The flat tail point at 875 mV stays at 1200 MHz instead of 1162 MHz: the"
                     " driver lowers it only 1005 MHz below its stock 2205 MHz, although -2500 MHz"
                     " is programmed") != 0) return 14686;
    // Without the baseline the base is live minus programmed and is called a
    // base, never stock; and never a kHz range dump.
    m.stockKnown = false;
    curve_target_mismatch_format(m, text, sizeof(text));
    if (!strstr(text, "base 3700 MHz") || strstr(text, "stock") || strstr(text, "kHz")) return 14687;
    // A point that simply missed.
    CurveTargetMismatch missed = {};
    missed.ci = 70;
    missed.voltMV = 890;
    missed.actualMHz = 2790;
    missed.targetMHz = 2797;
    missed.stockKnown = true;
    missed.stockKHz = 2322000;
    missed.liveKHz = 2790000;
    missed.programmedKHz = 475000;
    missed.rangeKnown = true;
    missed.rangeMinKHz = -2500000;
    missed.rangeMaxKHz = 1000000;
    curve_target_mismatch_format(missed, text, sizeof(text));
    if (strcmp(text, "VF point 70 at 890 mV verified at 2790 MHz instead of the requested 2797 MHz")
        != 0) return 14688;
    // Beyond the maximum: physical numbers in MHz.
    CurveTargetMismatch high = missed;
    high.ci = 56;
    high.voltMV = 800;
    high.targetMHz = 2400;
    high.actualMHz = 2162;
    high.stockKHz = 1162000;
    high.liveKHz = 2162000;
    high.programmedKHz = 1000000;
    curve_target_mismatch_format(high, text, sizeof(text));
    if (!strstr(text, "VF point 56 at 800 mV cannot reach 2400 MHz: that is 1238 MHz above its"
                      " stock 1162 MHz, beyond the +1000 MHz maximum (it is at 2162 MHz)"))
        return 14689;
    return 0;
}

// 14740-14759: the window keeps the stock-drift headroom inside each limit
// (vf_stock_drift_policy.h).  The 2026-12-08 log: 825 mV read 1507 MHz
// stock, the window offer set the flat tail to its top, 2507 MHz, and the
// point verified at 2497 MHz with the whole +1000 MHz programmed -- its stock
// clock had fallen to 1497 MHz during the Apply.
int drift_cases() {
    static Table t;
    rtx5070_stock(&t);
    t.curve[60].freq_kHz = 1507000u;
    char message[512];
    // The refusal now offers 15 MHz under the top, never the top itself.
    CurvePlanResult r = plan_rtx(t, flatten_request(60, 2600), -1005000);
    CurvePlanSuggestion s = curve_plan_suggest_fix(r);
    if (r.disposition != CURVE_PLAN_REFUSED || curve_plan_window_high_mhz(r) != 2507 ||
        !s.setClock || s.clockMHz != 2492 || s.usePin) return 14740;
    // 2507 MHz is inside the range, so the plan accepts it -- and the Apply
    // warns that it sits at the edge, offering 2492 MHz.
    r = plan_rtx(t, flatten_request(60, 2507), -1005000);
    CurvePlanEdgeOffer o = curve_plan_edge_offer(r);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || curve_plan_lock_edge(r) != 1 ||
        o.edge != 1 || o.limitMHz != 2507 || o.clockMHz != 2492) return 14741;
    curve_plan_format_edge_message(r, o, message, sizeof(message));
    if (strcmp(message, "2507 MHz at 825 mV is at the edge of what this lock can reach there"
                        " (2507 MHz). The stock clock moves by up to 15 MHz with temperature"
                        " between reading and applying, so the lock may verify lower than asked"
                        " and the Apply be undone. At 825 mV a flat tail holds from 2197 to"
                        " 2492 MHz (15 MHz inside its 2182..2507 MHz limits, for temperature"
                        " drift).") != 0)
        return 14742;
    // Boundaries: 2492 MHz keeps the headroom, 2493 MHz does not.
    if (curve_plan_edge_offer(plan_rtx(t, flatten_request(60, 2492), -1005000)).edge != 0 ||
        curve_plan_edge_offer(plan_rtx(t, flatten_request(60, 2493), -1005000)).edge != 1)
        return 14743;
    // The measured tail bound is a limit too: 2190 MHz is 8 MHz above it.
    r = plan_rtx(t, flatten_request(60, 2190), -1005000);
    o = curve_plan_edge_offer(r);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || o.edge != -1 || o.limitMHz != 2182 ||
        o.clockMHz != 2197) return 14744;
    curve_plan_format_edge_message(r, o, message, sizeof(message));
    if (!strstr(message, "2190 MHz at 825 mV is at the edge of how low this lock can go there"
                         " (2182 MHz).") || !strstr(message, "may verify higher than asked"))
        return 14745;
    if (curve_plan_edge_offer(plan_rtx(t, flatten_request(60, 2197), -1005000)).edge != 0)
        return 14746;
    // An unmeasured tail bound is a model: no low edge is claimed from it.
    if (curve_plan_edge_offer(plan_rtx(t, flatten_request(60, 2190), 0)).edge != 0) return 14747;
    // A shaped curve's base is an estimate: no 15 MHz warning from it.
    const DesiredSettings atTop = flatten_request(60, 2507);  // the input keeps a pointer
    CurvePlanInput shaped = plan_input_windows(t, atTop,
        CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE, nvml_range(-2500, 1000));
    shaped.tailFloorKHz = -1005000;
    r = curve_plan_evaluate(shaped);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || curve_plan_lock_edge(r) != 1 ||
        curve_plan_edge_offer(r).edge != 0) return 14748;
    // A pin at the top has no headroom either; a pin with headroom holds.
    DesiredSettings pin = flatten_request(60, 2500);
    pin.lockMode = LOCK_MODE_HARD;
    CurvePlanInput pinIn = plan_input_windows(t, pin, CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE,
                                              nvml_range(-2500, 1000));
    pinIn.tailStrategy = CURVE_PLAN_TAIL_ANCHOR_ONLY;
    pinIn.tailFloorKHz = -1005000;
    r = curve_plan_evaluate(pinIn);
    o = curve_plan_edge_offer(r);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || !r.pinFits || r.pinHolds ||
        o.edge != 1 || o.clockMHz != 2492) return 14749;
    pin.lockMHz = 2400;  // pinIn.desired points at `pin`
    r = curve_plan_evaluate(pinIn);
    if (!r.pinFits || !r.pinHolds || curve_plan_edge_offer(r).edge != 0) return 14750;
    // A window narrower than the headroom (ci 57 reaching 2190 MHz against a
    // 2182 MHz tail): no clock is offered, only a pin where it holds.
    static Table n;
    rtx5070_stock(&n);
    n.curve[57].freq_kHz = 1190000u;
    r = plan_rtx(n, flatten_request(57, 1500), -1005000);
    s = curve_plan_suggest_fix(r);
    curve_plan_format_message(r, true, message, sizeof(message));
    if (r.disposition != CURVE_PLAN_REFUSED || curve_plan_window_empty(r) ||
        curve_plan_hold_window(r).holds || s.setClock || !s.usePin) return 14751;
    char volt[96];
    snprintf(volt, sizeof(volt), "At %u mV a flat tail fits only from 2182 to 2190 MHz,",
             n.curve[57].volt_uV / 1000u);
    if (!strstr(message, volt) ||
        !strstr(message, "too narrow to hold when the stock clock drifts with temperature."))
        return 14752;
    // Inside it every clock is near a limit (the nearer one counts) and
    // nothing has headroom: the Apply only asks whether to go ahead.
    r = plan_rtx(n, flatten_request(57, 2183), -1005000);
    o = curve_plan_edge_offer(r);
    if (r.disposition != CURVE_PLAN_REPRESENTABLE || o.edge != -1 || o.limitMHz != 2182 ||
        o.clockMHz != 0 || r.pinHolds) return 14753;
    r = plan_rtx(n, flatten_request(57, 2189), -1005000);
    o = curve_plan_edge_offer(r);
    if (o.edge != 1 || o.limitMHz != 2190 || o.clockMHz != 0) return 14754;
    // The hover text agrees.
    long long base[VF_NUM_POINTS] = {};
    for (int i = 0; i < VF_NUM_POINTS; ++i) base[i] = n.curve[i].freq_kHz;
    char text[384] = {};
    curve_anchor_window_describe(curve_anchor_window_khz(base, n.curve, 127, 57, -2500000,
        1000000, -1005000), n.curve[57].volt_uV, text, sizeof(text));
    if (!strstr(text, "a flat tail fits only from 2182 to 2190 MHz (measured driver limit), too"
                      " narrow to hold through temperature drift. A pin holds up to 2175 MHz."))
        return 14755;
    // The refusal with the longer window sentence still leaves room for the
    // recovery sentence in the service's 512-byte response.
    r = plan_rtx(t, flatten_request(60, 1600), -1005000);
    curve_plan_format_message(r, false, message, sizeof(message));
    if (strlen(message) + strlen(" " GC_APPLY_RECOVERY_VERIFIED_TEXT ".") >= 480) return 14756;
    return 0;
}

// 14757-14759: the post-write text when a point carries a range limit and its
// stock clock moved during the Apply.
int drift_mismatch_cases() {
    char text[512] = {};
    CurveTargetMismatch m = {};
    m.ci = 60;
    m.lockTail = true;
    m.voltMV = 825;
    m.actualMHz = 2497;
    m.targetMHz = 2507;
    m.stockKnown = true;
    m.stockKHz = 1507000;
    m.liveKHz = 2497000;
    m.programmedKHz = 1000000;
    m.rangeKnown = true;
    m.rangeMinKHz = -2500000;
    m.rangeMaxKHz = 1000000;
    curve_target_mismatch_format(m, text, sizeof(text));
    if (strcmp(text, "The flat tail point at 825 mV reached only 2497 MHz instead of 2507 MHz:"
                     " it already carries the +1000 MHz maximum, and its stock clock fell from"
                     " 1507 to 1497 MHz during the Apply (it drifts with temperature). At most"
                     " 2482 MHz holds there") != 0) return 14757;
    // Without the baseline the target is simply beyond the maximum.
    m.stockKnown = false;
    curve_target_mismatch_format(m, text, sizeof(text));
    if (!strstr(text, "cannot reach 2507 MHz: that is 1010 MHz above its base 1497 MHz"))
        return 14758;
    // The mirror case at the minimum (a driver that honours the whole depth).
    CurveTargetMismatch low = {};
    low.ci = 30;
    low.voltMV = 700;
    low.actualMHz = 995;
    low.targetMHz = 980;
    low.stockKnown = true;
    low.stockKHz = 3480000;
    low.liveKHz = 995000;
    low.programmedKHz = -2500000;
    low.rangeKnown = true;
    low.rangeMinKHz = -2500000;
    low.rangeMaxKHz = 1000000;
    curve_target_mismatch_format(low, text, sizeof(text));
    if (strcmp(text, "VF point 30 at 700 mV stays at 995 MHz instead of 980 MHz: it already"
                     " carries the -2500 MHz minimum, and its stock clock rose from 3480 to"
                     " 3495 MHz during the Apply (it drifts with temperature). At least 1010 MHz"
                     " holds there") != 0) return 14759;
    return 0;
}

// The 2026-12-08 820 mV case (point_limit_fixture(), curve_plan_fixtures.h).
CurvePlanResult replan_rtx(const Table& t, const DesiredSettings& d, const CurvePlanSuggestion& s,
                           const int* componentKHz = nullptr) {
    CurvePlanInput in = plan_input_windows(t, d, CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE,
                                           nvml_range(-2500, 1000));
    in.tailFloorKHz = -1005000;
    in.gpuComponentKHz = componentKHz;
    static DesiredSettings scratch;
    return curve_plan_suggestion_replan(in, s, &scratch);
}

// 14760-14779: every typed point beyond the range is named with the clock
// that holds there, and the offer moves them together with the lock.
int point_limit_cases() {
    static Table t;
    point_limit_fixture(&t);
    const DesiredSettings d = point_limit_request();
    CurvePlanResult r = plan_rtx(t, d, -1005000);
    if (r.disposition != CURVE_PLAN_REFUSED || r.issueCount != 2 ||
        !find_issue(r, CURVE_PLAN_REASON_ANCHOR_ABOVE_RANGE) ||
        !find_issue(r, CURVE_PLAN_REASON_POINT_OUT_OF_RANGE)) return 14760;
    if (r.pointLimitCount != 2 || r.pointLimitOmitted != 0 || r.pointLimits[0].ci != 57 ||
        !r.pointLimits[0].above || curve_plan_point_reach_mhz(r.pointLimits[0]) != 2245 ||
        curve_plan_point_hold_mhz(r, r.pointLimits[0]) != 2230 ||
        curve_plan_point_hold_mhz(r, r.pointLimits[1]) != 2320) return 14761;
    // The message names both points instead of "1 further constraint", and
    // still ends with its outcome inside the service's 512-byte result.
    char message[512];
    curve_plan_format_message(r, true, message, sizeof(message));
    if (strcmp(message, "2600 MHz at 820 mV requires a +1175 MHz point adjustment. The current"
                        " permitted maximum is +1000 MHz (driver graphics offset range). At 820 mV"
                        " a flat tail holds from 2197 to 2410 MHz (15 MHz inside its 2182..2425 MHz"
                        " limits, for temperature drift). Also, 2540 MHz at 810 mV (at most"
                        " 2230 MHz holds) and 2570 MHz at 815 mV (at most 2320 MHz holds) exceed"
                        " the +1000 MHz maximum. Nothing was changed.") != 0) return 14762;
    curve_plan_format_message(r, false, message, sizeof(message));
    if (strlen(message) + CURVE_PLAN_MESSAGE_CALLER_RESERVE > sizeof(message)) return 14763;
    // One offer moves the lock and both points, and the planner accepts it.
    CurvePlanSuggestion s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2410 || s.usePin || s.pointFixCount != 2 ||
        s.pointFixes[0].ci != 57 || s.pointFixes[0].fromMHz != 2540 ||
        s.pointFixes[0].toMHz != 2230 || s.pointFixes[1].ci != 58 ||
        s.pointFixes[1].toMHz != 2320) return 14764;
    CurvePlanResult after = replan_rtx(t, d, s);
    if (after.disposition != CURVE_PLAN_REPRESENTABLE || after.lockMHz != 2410 ||
        curve_plan_edge_offer(after).edge != 0) return 14765;
    char text[192];
    curve_plan_format_point_fixes(s, text, sizeof(text));
    if (strcmp(text, "the points at 810 and 815 mV to 2230 and 2320 MHz") != 0) return 14766;
    // A global offset with "exclude first N" leaves typed points and the lock
    // alone: their limits are their own stock clocks plus the range.
    static int component[VF_NUM_POINTS];
    for (int i = 0; i < VF_NUM_POINTS; ++i) component[i] = i < 50 ? 0 : 150000;
    DesiredSettings withOffset = point_limit_request();
    withOffset.hasGpuOffset = true;
    withOffset.gpuOffsetMHz = 150;
    withOffset.gpuOffsetExcludeLowCount = 50;
    CurvePlanInput offsetIn = plan_input_windows(t, withOffset, CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE,
                                                 nvml_range(-2500, 1000));
    offsetIn.tailFloorKHz = -1005000;
    offsetIn.gpuComponentKHz = component;
    r = curve_plan_evaluate(offsetIn);
    s = curve_plan_suggest_fix(r);
    if (r.disposition != CURVE_PLAN_REFUSED || s.clockMHz != 2410 || s.pointFixCount != 2 ||
        s.pointFixes[0].toMHz != 2230 || s.pointFixes[1].toMHz != 2320) return 14767;
    if (replan_rtx(t, withOffset, s, component).disposition != CURVE_PLAN_REPRESENTABLE)
        return 14768;
    // Lock fine, one point beyond (and below the lock): named with its own
    // limit, offered alone.
    DesiredSettings one = flatten_request(59, 2300);
    one.hasCurvePoint[57] = true;
    one.curvePointMHz[57] = 2290;
    r = plan_rtx(t, one, -1005000);
    curve_plan_format_message(r, true, message, sizeof(message));
    if (strcmp(message, "2290 MHz at 810 mV (point 57) requires a +1045 MHz point adjustment,"
                        " beyond the permitted +1000 MHz (driver graphics offset range). At most"
                        " 2230 MHz holds there (15 MHz below its 2245 MHz limit, for temperature"
                        " drift). Nothing was changed.") != 0) return 14769;
    s = curve_plan_suggest_fix(r);
    curve_plan_format_point_fixes(s, text, sizeof(text));
    if (s.setClock || s.usePin || s.pointFixCount != 1 ||
        strcmp(text, "the point at 810 mV to 2230 MHz") != 0 ||
        replan_rtx(t, one, s).disposition != CURVE_PLAN_REPRESENTABLE) return 14770;
    // Several points leading: listed with their clocks, not "the worst is".
    DesiredSettings points = {};
    points.hasCurvePoint[57] = true;
    points.curvePointMHz[57] = 2540;
    points.hasCurvePoint[58] = true;
    points.curvePointMHz[58] = 2570;
    r = plan_rtx(t, points, -1005000);
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, " 2 points are affected: 2540 MHz at 810 mV (at most 2230 MHz holds) and"
                         " 2570 MHz at 815 mV (at most 2320 MHz holds), each 15 MHz inside its"
                         " limit for temperature drift.") || strstr(message, "the worst is"))
        return 14771;
    // Moving the lock under a typed point that still fits the range would
    // only trade the refusal: the re-plan catches it, so no clock is offered.
    static Table high;
    point_limit_fixture(&high);
    high.curve[58].freq_kHz = 1420000u;
    DesiredSettings under = flatten_request(59, 2600);
    under.hasCurvePoint[58] = true;
    under.curvePointMHz[58] = 2415;  // +995 MHz: inside the range, above 2410
    r = plan_rtx(high, under, -1005000);
    s = curve_plan_suggest_fix(r);
    after = replan_rtx(high, under, s);
    if (!s.setClock || s.clockMHz != 2410 || after.disposition != CURVE_PLAN_REFUSED ||
        !find_issue(after, CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU)) return 14772;
    // A captured offset is not retyped as a clock: nothing is offered.
    DesiredSettings captured = flatten_request(59, 2600);
    captured.curvePointCaptured[57] = 1;
    captured.curvePointCapturedOffsetHz[57] = 1295000000LL;
    r = plan_rtx(t, captured, -1005000);
    if (r.pointLimitCount != 1 || r.pointLimits[0].kind != CURVE_PLAN_POINT_CAPTURED ||
        curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14773;
    // More points than the plan keeps: summarised in the text, no offer.
    DesiredSettings many = flatten_request(59, 2600);
    for (int ci = 47; ci <= 56; ++ci) {
        many.hasCurvePoint[ci] = true;
        many.curvePointMHz[ci] = 2500;
    }
    r = plan_rtx(t, many, -1005000);
    curve_plan_format_message(r, true, message, sizeof(message));
    char summary[96];
    snprintf(summary, sizeof(summary), " Also, 10 points (the first at %u mV) exceed the +1000 MHz"
             " maximum. Nothing was changed.", t.curve[47].volt_uV / 1000u);
    if (r.pointLimitCount != CURVE_PLAN_MAX_POINT_LIMITS || r.pointLimitOmitted != 2 ||
        !strstr(message, summary) || curve_plan_suggestion_any(curve_plan_suggest_fix(r)))
        return 14774;
    // A shaped curve proves nothing: no refusal, so no offer before the reset.
    CurvePlanInput shaped = plan_input_windows(t, d, CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE,
                                               nvml_range(-2500, 1000));
    shaped.tailFloorKHz = -1005000;
    r = curve_plan_evaluate(shaped);
    if (r.disposition != CURVE_PLAN_NEEDS_FRESH_BASELINE ||
        curve_plan_suggestion_any(curve_plan_suggest_fix(r))) return 14775;
    // A short buffer counts a further issue instead of cutting the outcome.
    r = plan_rtx(t, d, -1005000);
    char tight[320];
    curve_plan_format_message(r, true, tight, sizeof(tight));
    if (!strstr(tight, " 1 further constraint also fails. Nothing was changed.") ||
        strstr(tight, "Also,")) return 14776;
    // The target builder's own refusal of a point names the clock too.
    if (!curve_plan_format_target_failure(CURVE_PLAN_REASON_POINT_OUT_OF_RANGE, 57, 810000u,
            2540u, 1245000LL, 1295000LL, 1295000000LL, CURVE_PLAN_POINT_ABSOLUTE,
            nvml_range(-2500, 1000), false, message, sizeof(message)) ||
        !strstr(message, "2540 MHz at 810 mV (point 57) requires a +1295 MHz point adjustment") ||
        !strstr(message, "At most 2230 MHz holds there (15 MHz below its 2245 MHz limit"))
        return 14777;
    return 0;
}

int load_gate_cases() {
    // 14800-14804: zero-I/O per-config-path load predicate.  An unloaded path
    // loads even when userPathsChanged is false; the same path skips; a user
    // switch reloads; an adopted GUI client and an empty path never read disk.
    if (!vf_tail_floor_should_load_from_config(false, "C:\\a\\config.ini", "")) return 14800;
    if (vf_tail_floor_should_load_from_config(false, "C:\\a\\config.ini", "C:\\a\\config.ini"))
        return 14801;
    if (!vf_tail_floor_should_load_from_config(false, "C:\\b\\config.ini", "C:\\a\\config.ini"))
        return 14802;
    if (vf_tail_floor_should_load_from_config(true, "C:\\a\\config.ini", "")) return 14803;
    if (vf_tail_floor_should_load_from_config(false, "", "") ||
        vf_tail_floor_should_load_from_config(false, nullptr, "")) return 14804;
    // 14816-14819: review follow-ups -- non-negative tail readback never clears
    // a stored limit; mismatch text with appliedKHz >= 0 has no double negative;
    // zero tailLowerBoundHz does not claim a visible lower window limit.
    {
        VfTailFloor stored = {};
        vf_tail_floor_update(&stored, measure_log_case(), 0xABCD1234u, 0x20000u, 5u);
        static Table t;
        rtx5070_stock(&t);
        static Readback rb;
        readback_for(t, 56, 1162000u, 0, &rb);  // live == stock (delta 0)
        const VfTailFloorMeasurement zeroDelta = vf_tail_floor_measure(
            rb.stock, rb.live, rb.programmed, rb.tail, VF_NUM_POINTS, 56, 1162000, -2500000);
        if (!zeroDelta.measured || zeroDelta.driverLimited || zeroDelta.effectiveMinKHz != 0 ||
            vf_tail_floor_update(&stored, zeroDelta, 0xABCD1234u, 0x20000u, 5u) !=
                VF_TAIL_FLOOR_UPDATE_NONE || !stored.valid) return 14816;
        readback_for(t, 56, 1162000u, 15000, &rb);  // live > stock (delta +15 MHz)
        const VfTailFloorMeasurement roseDelta = vf_tail_floor_measure(
            rb.stock, rb.live, rb.programmed, rb.tail, VF_NUM_POINTS, 56, 1162000, -2500000);
        if (!roseDelta.measured || roseDelta.driverLimited || roseDelta.effectiveMinKHz <= 0 ||
            vf_tail_floor_update(&stored, roseDelta, 0xABCD1234u, 0x20000u, 5u) !=
                VF_TAIL_FLOOR_UPDATE_NONE || !stored.valid) return 14817;
        // Mismatch wording when the driver did not lower below stock at all.
        CurveTargetMismatch mm = {};
        mm.ci = 68;
        mm.lockTail = true;
        mm.voltMV = 875;
        mm.actualMHz = 2220;
        mm.targetMHz = 1162;
        mm.stockKnown = true;
        mm.stockKHz = 2205000;
        mm.liveKHz = 2220000;
        mm.programmedKHz = -2500000;
        mm.rangeKnown = true;
        mm.rangeMinKHz = -2500000;
        mm.rangeMaxKHz = 1000000;
        char text[256] = {};
        curve_target_mismatch_format(mm, text, sizeof(text));
        if (!strstr(text, "the driver did not lower it below its stock 2205 MHz") ||
            strstr(text, "only -")) return 14818;
        // Zero tailLowerBoundHz with measured floor and anchor+min < 0 keeps
        // windowLowShown false.
        static Table low;
        rtx5070_stock(&low);
        for (int i = 56; i < 127; ++i) low.curve[i].freq_kHz = 900000u;
        const CurvePlanResult lowR = plan_rtx(low, flatten_request(56, 900), -1005000);
        if (!lowR.windowValid || lowR.windowLowHz != 0 || lowR.windowLowShown) return 14819;
    }
    return 0;
}

}  // namespace

int run_vf_tail_floor_tests() {
    if (int failure = measurement_cases()) return failure;
    if (int failure = record_cases()) return failure;
    if (int failure = wire_cases()) return failure;
    if (int failure = planner_cases()) return failure;
    if (int failure = window_helper_cases()) return failure;
    if (int failure = mismatch_cases()) return failure;
    if (int failure = drift_cases()) return failure;
    if (int failure = drift_mismatch_cases()) return failure;
    if (int failure = point_limit_cases()) return failure;
    if (int failure = load_gate_cases()) return failure;
    return 0;
}
