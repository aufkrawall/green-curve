// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Estimated active core voltage from the live VF curve.
//
// Neither platform can read the core voltage the GPU is running at: NVML has
// no voltage getter, and the driver's VF table only says which voltage each
// frequency NEEDS.  The driver runs a given graphics clock at the lowest-
// voltage point that reaches it, so that point is the best estimate of the
// active voltage -- and with a FLATTEN lock every clock at or below the knee
// maps to at most the knee voltage, which is exactly what an undervolter wants
// to confirm.  Still an estimate: the driver may add a temperature or
// reliability margin the table does not show, and the curve and the clock are
// two separate reads.  Every caller labels it as an estimate, never as a
// measurement.
//
// Pure: shared by the Linux TUI/live exports and the Windows GUI and covered by
// the regression harness (tests/live_sensor_tests.cpp).
#ifndef GREEN_CURVE_VF_VOLTAGE_ESTIMATE_POLICY_H
#define GREEN_CURVE_VF_VOLTAGE_ESTIMATE_POLICY_H

#include "gpu_core.h"

enum VfVoltageEstimateResult {
    VF_VOLTAGE_ESTIMATE_OK = 0,
    VF_VOLTAGE_ESTIMATE_NO_CLOCK,      // no live graphics clock reading
    VF_VOLTAGE_ESTIMATE_NO_CURVE,      // no populated VF point
    VF_VOLTAGE_ESTIMATE_ABOVE_CURVE,   // clock is above every live point
};

struct VfVoltageEstimate {
    VfVoltageEstimateResult result;
    int pointIndex;          // VF index of the chosen point; -1 unless OK
    unsigned int voltageMv;  // that point's voltage; 0 unless OK
    unsigned int pointMHz;   // that point's live frequency (rounded MHz)
};

static inline const char* vf_voltage_estimate_result_name(VfVoltageEstimateResult r) {
    switch (r) {
        case VF_VOLTAGE_ESTIMATE_OK: return "ok";
        case VF_VOLTAGE_ESTIMATE_NO_CLOCK: return "no-clock";
        case VF_VOLTAGE_ESTIMATE_NO_CURVE: return "no-curve";
        case VF_VOLTAGE_ESTIMATE_ABOVE_CURVE: return "above-curve";
        default: return "unknown";
    }
}

// Live MHz of a VF point, rounded the way the TUI and GUI tables show it, so
// the estimate names the same frequency the user reads in the table.
static inline unsigned int vf_voltage_estimate_point_mhz(const VFCurvePoint& p) {
    return (p.freq_kHz + 500u) / 1000u;
}

// The lowest-voltage populated point whose live MHz is >= graphicsClockMHz.
// Ties on voltage pick the lower index.  The clock must be a real reading
// (clockValid); a zero clock is refused rather than mapped to the floor.
static inline VfVoltageEstimate vf_estimate_active_voltage(
    const VFCurvePoint* curve, int count, bool clockValid,
    unsigned int graphicsClockMHz) {
    VfVoltageEstimate out = {VF_VOLTAGE_ESTIMATE_NO_CLOCK, -1, 0u, 0u};
    if (!clockValid || graphicsClockMHz == 0) return out;
    out.result = VF_VOLTAGE_ESTIMATE_NO_CURVE;
    if (!curve || count <= 0) return out;
    if (count > VF_NUM_POINTS) count = VF_NUM_POINTS;
    bool anyPopulated = false;
    for (int i = 0; i < count; ++i) {
        if (curve[i].freq_kHz == 0 || curve[i].volt_uV == 0) continue;
        anyPopulated = true;
        const unsigned int mhz = vf_voltage_estimate_point_mhz(curve[i]);
        if (mhz < graphicsClockMHz) continue;
        const unsigned int mv = curve[i].volt_uV / 1000u;
        if (out.pointIndex < 0 || mv < out.voltageMv) {
            out.pointIndex = i;
            out.voltageMv = mv;
            out.pointMHz = mhz;
        }
    }
    if (out.pointIndex >= 0) out.result = VF_VOLTAGE_ESTIMATE_OK;
    else if (anyPopulated) out.result = VF_VOLTAGE_ESTIMATE_ABOVE_CURVE;
    return out;
}

#endif  // GREEN_CURVE_VF_VOLTAGE_ESTIMATE_POLICY_H
