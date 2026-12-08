// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Shared synthetic VF tables and planner helpers for tests/curve_plan_tests.cpp
// and tests/curve_prefix_repair_tests.cpp.  Fixture shapes are described in
// tests/curve_plan_tests.cpp.

#ifndef GREEN_CURVE_TESTS_CURVE_PLAN_FIXTURES_H
#define GREEN_CURVE_TESTS_CURVE_PLAN_FIXTURES_H

#include <string.h>

#include "curve_feasibility_plan.h"

namespace {

struct Table {
    VFCurvePoint curve[VF_NUM_POINTS];
    int offsets[VF_NUM_POINTS];
};

// ---- Pascal --------------------------------------------------------------
unsigned int pascal_volt_uv(int i) {
    if (i <= 25) return (unsigned int)(700000 - (25 - i) * 12500);
    return (unsigned int)(700000 + (long long)(i - 25) * 425000 / 42);
}

unsigned int pascal_base_khz(int i) {
    if (i <= 21) return (unsigned int)(1000000 - (21 - i) * 25000);
    if (i == 22) return 1050000;
    if (i == 23) return 1096500;
    if (i == 24) return 1143000;
    if (i <= 67) return (unsigned int)(1189500 + (long long)(i - 25) * (1974000 - 1189500) / 42);
    return 1974000;
}

void pascal_stock(Table* t) {
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < 80; ++i) {
        t->curve[i].volt_uV = pascal_volt_uv(i);
        t->curve[i].freq_kHz = pascal_base_khz(i);
    }
}

// Another writer's flatten at 1000 MHz from point 21: 22..66 read with
// sub-MHz jitter, 67..79 at exactly 1000000 kHz.
void pascal_external_flatten(Table* t) {
    pascal_stock(t);
    for (int i = 22; i < 80; ++i) {
        const unsigned int live = i >= 67 ? 1000000u : ((i % 2) ? 999600u : 1000400u);
        t->offsets[i] = (int)live - (int)pascal_base_khz(i);
        t->curve[i].freq_kHz = live;
    }
}

// ---- Blackwell-shaped tables ----------------------------------------------
// 100 points from 700 mV in 5 mV steps; bases supplied per case.
void linear_table(Table* t, int count, unsigned int startUv, unsigned int stepUv) {
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < count; ++i) {
        t->curve[i].volt_uV = startUv + (unsigned int)i * stepUv;
        t->curve[i].freq_kHz = 900000u + (unsigned int)i * 10000u;
    }
}

// ---- RTX 5070 floor (same table as tests/vf_point_visibility_tests.cpp) ---
unsigned int rtx_volt_mv(int i) {
    if (i == 127) return 540;
    unsigned int mv = 450;
    for (int k = 1; k <= i; ++k) mv += (k % 4 == 1) ? 10 : 5;
    return mv;
}

void rtx_stock(Table* t, int rampStart) {
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < 127; ++i) {
        t->curve[i].volt_uV = rtx_volt_mv(i) * 1000u;
        unsigned int mhz = 180;
        if (i >= rampStart) {
            mhz = 202 + (unsigned int)(i - rampStart) * 85u;
            if (mhz > 2400) mhz = 2400;
        }
        t->curve[i].freq_kHz = mhz * 1000u;
    }
}

// ---- RTX 5070 stock readback (2026-12-08) --------------------------------
// Stock 1162 MHz at 800 mV (ci 56), 2205 at 875 mV (ci 68), 2452 at 920 mV
// (ci 75) and 3187 at 1240 mV (ci 126); see tests/vf_tail_floor_tests.cpp.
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

DesiredSettings flatten_request(int lockCi, unsigned int lockMHz);

// The 820 mV case: stock 1245/1335/1425/1507 MHz at 810/815/820/825 mV
// (815 mV assumed), and a 2600 MHz flat tail at 820 mV (ci 59) with 2540 and
// 2570 MHz typed at 810 and 815 mV, every one beyond the +1000 MHz maximum.
void point_limit_fixture(Table* t) {
    rtx5070_stock(t);
    t->curve[57].freq_kHz = 1245000u;
    t->curve[58].freq_kHz = 1335000u;
    t->curve[59].freq_kHz = 1425000u;
    t->curve[60].freq_kHz = 1507000u;
}

DesiredSettings point_limit_request() {
    DesiredSettings d = flatten_request(59, 2600);
    d.hasCurvePoint[57] = true;
    d.curvePointMHz[57] = 2540;
    d.hasCurvePoint[58] = true;
    d.curvePointMHz[58] = 2570;
    return d;
}

DesiredSettings flatten_request(int lockCi, unsigned int lockMHz) {
    DesiredSettings d = {};
    d.hasLock = true;
    d.lockCi = lockCi;
    d.lockMHz = lockMHz;
    d.lockMode = LOCK_MODE_FLATTEN;
    d.resetOcBeforeApply = true;
    return d;
}

CurvePlanRange nvml_range(int minMHz, int maxMHz) {
    CurvePlanRange r = {};
    r.minKHz = minMHz * 1000;
    r.maxKHz = maxMHz * 1000;
    r.source = CURVE_PLAN_RANGE_NVML_GRAPHICS;
    return r;
}

// The Windows pre-write input shape; `t` and `d` must outlive the input.
CurvePlanInput plan_input_windows(const Table& t, const DesiredSettings& d,
                                  CurvePlanEvidence evidence, CurvePlanRange range) {
    CurvePlanInput in = {};
    in.curve = t.curve;
    in.programmedOffsetsKHz = t.offsets;
    in.floor = vf_floor_topology_compute(t.curve, t.offsets, VF_NUM_POINTS);
    in.evidence = evidence;
    in.range = range;
    in.tailStrategy = CURVE_PLAN_TAIL_UNIFORM_MIN_OFFSET;
    in.provenanceMode = APPLY_LOCK_PRETAIL_PROVENANCE_AGREEMENT;
    in.unownedAtStock = d.resetOcBeforeApply != 0;
    in.prefixAppliesToHardLock = true;
    in.desired = &d;
    in.lockMode = d.lockMode;
    return in;
}

CurvePlanResult plan_windows(const Table& t, const DesiredSettings& d,
                             CurvePlanEvidence evidence, CurvePlanRange range) {
    return curve_plan_evaluate(plan_input_windows(t, d, evidence, range));
}

const CurvePlanIssue* find_issue(const CurvePlanResult& r, CurvePlanReason reason) {
    for (int i = 0; i < r.issueCount; ++i)
        if (r.issues[i].reason == reason) return &r.issues[i];
    return nullptr;
}

}  // namespace

#endif  // GREEN_CURVE_TESTS_CURVE_PLAN_FIXTURES_H
