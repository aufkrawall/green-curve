// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Measured flatten-tail depth, assertion codes 14630-14689: the measurement
// from a flatten readback and its persisted record (vf_tail_floor_policy.h),
// the v41 wire record (service_vf_tail_floor.h), the planner's clock window and
// the messages and offers built from it (curve_feasibility_plan.h,
// curve_feasibility_message.h, curve_plan_suggestion.h), and the post-write
// mismatch text (curve_target_mismatch_message.h).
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

void tail_floor_segment(Table* t, int a, int b, unsigned int fa, unsigned int fb) {
    for (int i = a; i <= b; ++i)
        t->curve[i].freq_kHz = fa + (unsigned int)((long long)(fb - fa) * (i - a) / (b - a));
}

void rtx5070_stock(Table* t) {
    rtx_stock(t, 45);
    tail_floor_segment(t, 45, 56, 202000u, 1162000u);
    tail_floor_segment(t, 56, 68, 1162000u, 2205000u);
    tail_floor_segment(t, 68, 75, 2205000u, 2452000u);
    tail_floor_segment(t, 75, 126, 2452000u, 3187000u);
}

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
        offsetof(ServiceSnapshot, vfTailFloor) + sizeof(ServiceVfTailFloor) != sizeof(ServiceSnapshot))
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
    if (SERVICE_PROTOCOL_VERSION != 41) return 14656;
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
    // 825 mV (ci 60, stock 1509.666 MHz): a flat tail works from 2182 to
    // 2509 MHz.  Offer 2197 MHz (one temperature bin of headroom) or a pin.
    if (t.curve[60].volt_uV != 825000u) return 14668;
    r = plan_rtx(t, flatten_request(60, 1600), -1005000);
    if (r.disposition != CURVE_PLAN_REFUSED || curve_plan_window_empty(r) ||
        curve_plan_window_low_mhz(r) != 2182 || curve_plan_window_high_mhz(r) != 2509) return 14668;
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, "At 825 mV a flat tail is possible from 2182 to 2509 MHz.") ||
        !strstr(message, "Pin (hard lock) can hold 1600 MHz at 825 mV")) return 14669;
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2197 || !s.usePin || s.pinMHz != 1600) return 14670;
    // The offered clock applies.
    if (plan_rtx(t, flatten_request(60, 2197), -1005000).disposition != CURVE_PLAN_REPRESENTABLE)
        return 14671;
    // Anchor above range with no measurement: only the upper end is a fact.
    r = plan_rtx(t, flatten_request(56, 2400), 0);
    curve_plan_format_message(r, true, message, sizeof(message));
    if (!strstr(message, "At 800 mV a flat tail is possible up to 2162 MHz.") ||
        strstr(message, " from ")) return 14672;
    s = curve_plan_suggest_fix(r);
    if (!s.setClock || s.clockMHz != 2162 || s.usePin) return 14673;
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
    char text[320] = {};
    curve_anchor_window_describe(w, t.curve[56].volt_uV, text, sizeof(text));
    if (strcmp(text, "At 800 mV no flat tail is possible on this GPU: the tail cannot drop below"
                     " 2182 MHz (measured driver limit), but this point reaches at most 2162 MHz."
                     " A pin works up to 2162 MHz.") != 0) return 14682;
    curve_anchor_window_describe(w60, t.curve[60].volt_uV, text, sizeof(text));
    if (strcmp(text, "At 825 mV a flat tail works from 2182 to 2509 MHz (measured driver limit)."
                     " A pin works up to 2509 MHz.") != 0) return 14683;
    // Unmeasured: the tail bound is only a model and is not shown.
    w = curve_anchor_window_khz(base, t.curve, 127, 56, -2500000, 1000000, 0);
    curve_anchor_window_describe(w, t.curve[56].volt_uV, text, sizeof(text));
    if (w.tailMeasured || w.flattenLowKnown ||
        strcmp(text, "At 800 mV a flat tail or a pin works up to 2162 MHz.") != 0) return 14684;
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

}  // namespace

int run_vf_tail_floor_tests() {
    if (int failure = measurement_cases()) return failure;
    if (int failure = record_cases()) return failure;
    if (int failure = wire_cases()) return failure;
    if (int failure = planner_cases()) return failure;
    if (int failure = window_helper_cases()) return failure;
    if (int failure = mismatch_cases()) return failure;
    return 0;
}
