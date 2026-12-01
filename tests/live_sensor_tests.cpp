// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Live sensors, assertion codes 14570-14599: the estimated active voltage from
// the live VF curve (vf_voltage_estimate_policy.h) and the protocol v40 wire
// record's trust rules (service_live_sensors.h).

#include "gpu_core.h"
#include "service_protocol.h"
#include "vf_voltage_estimate_policy.h"
#include "main_layout_policy.h"

#include <cstddef>
#include <cstring>

namespace {

// A Pascal-like curve: 40 points 650..1118 mV, 600..1770 MHz, then a FLATTEN
// at point 20 (890 mV): every point from the knee up runs at the knee MHz.
void flatten_curve(VFCurvePoint* curve, int kneeIndex) {
    std::memset(curve, 0, sizeof(VFCurvePoint) * VF_NUM_POINTS);
    for (int i = 0; i < 40; ++i) {
        curve[i].volt_uV = (650u + (unsigned)i * 12u) * 1000u;
        curve[i].freq_kHz = (600u + (unsigned)i * 30u) * 1000u;
    }
    const unsigned int kneeKHz = curve[kneeIndex].freq_kHz;
    for (int i = kneeIndex; i < 40; ++i) curve[i].freq_kHz = kneeKHz;
}

int voltage_estimate() {
    static VFCurvePoint curve[VF_NUM_POINTS];
    flatten_curve(curve, 20);  // knee 1200 MHz @ 890 mV
    // Running at the knee clock: the knee point, not any higher tail point.
    VfVoltageEstimate e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 1200);
    if (e.result != VF_VOLTAGE_ESTIMATE_OK || e.pointIndex != 20 || e.voltageMv != 890 ||
        e.pointMHz != 1200) return 14570;
    // Below the knee: the lowest point that still reaches the clock.
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 1001);
    if (e.result != VF_VOLTAGE_ESTIMATE_OK || e.pointIndex != 14 || e.voltageMv != 818)
        return 14571;
    // Exactly on a point.
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 990);
    if (e.pointIndex != 13 || e.voltageMv != 806) return 14572;
    // Idle below the first point maps to the lowest-voltage point.
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 210);
    if (e.result != VF_VOLTAGE_ESTIMATE_OK || e.pointIndex != 0 || e.voltageMv != 650)
        return 14573;
    // A clock above every live point is not explained by this curve.
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 1201);
    if (e.result != VF_VOLTAGE_ESTIMATE_ABOVE_CURVE || e.pointIndex != -1 || e.voltageMv)
        return 14574;
    // No reading is refused, never mapped to the floor.
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, false, 1200);
    if (e.result != VF_VOLTAGE_ESTIMATE_NO_CLOCK || e.voltageMv) return 14575;
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 0);
    if (e.result != VF_VOLTAGE_ESTIMATE_NO_CLOCK) return 14576;
    static VFCurvePoint empty[VF_NUM_POINTS];
    std::memset(empty, 0, sizeof(empty));
    e = vf_estimate_active_voltage(empty, VF_NUM_POINTS, true, 1200);
    if (e.result != VF_VOLTAGE_ESTIMATE_NO_CURVE) return 14577;
    // Unpopulated gaps are skipped; a rounding-up point (1199.6 MHz shows as
    // 1200 in the tables) counts as reaching 1200, as the user reads it.
    flatten_curve(curve, 20);
    curve[19].freq_kHz = 1199600u;
    curve[18].freq_kHz = 0;
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 1200);
    if (e.pointIndex != 19 || e.voltageMv != 878) return 14578;
    // Voltage, not index, decides: a lower-voltage point later in the table wins.
    curve[30].volt_uV = 700000u;
    e = vf_estimate_active_voltage(curve, VF_NUM_POINTS, true, 1200);
    if (e.pointIndex != 30 || e.voltageMv != 700) return 14579;
    return 0;
}

int wire_record() {
    ServiceLiveSensors good = {};
    service_live_sensors_set(&good, SERVICE_SENSOR_GRAPHICS_CLOCK, &good.graphicsClockMHz, 1500);
    service_live_sensors_set(&good, SERVICE_SENSOR_POWER_DRAW, &good.powerDrawmW, 54000);
    service_live_sensors_set(&good, SERVICE_SENSOR_GPU_UTIL, &good.gpuUtilPct, 97);
    good.fanPercentValidMask = 0x3;
    good.fanRpmValidMask = 0x1;
    if (!service_live_sensors_wire_valid(&good)) return 14580;
    // A value without its bit is a fabricated reading.
    ServiceLiveSensors bad = good;
    bad.memoryClockMHz = 7001;
    if (service_live_sensors_wire_valid(&bad)) return 14581;
    bad = good; bad.validMask |= 1u << 7;
    if (service_live_sensors_wire_valid(&bad)) return 14582;
    bad = good; bad.gpuUtilPct = 101;
    if (service_live_sensors_wire_valid(&bad)) return 14583;
    bad = good; bad.fanRpmValidMask = 1u << MAX_GPU_FANS;
    if (service_live_sensors_wire_valid(&bad)) return 14584;
    // Zero bits with zero values is valid: nothing was read.
    ServiceLiveSensors none = {};
    if (!service_live_sensors_wire_valid(&none) || !service_live_sensors_is_zero(none) ||
        service_live_sensors_is_zero(good)) return 14585;

    // Canonicalization voids an invalid record instead of passing numbers on.
    static ServiceSnapshot snapshot;
    std::memset(&snapshot, 0, sizeof(snapshot));
    snapshot.liveSensors = good;
    snapshot.liveSensors.powerDrawmW = 54000;
    snapshot.liveSensors.memoryUtilPct = 12;  // no MEMORY_UTIL bit
    validate_service_snapshot_for_ipc(&snapshot);
    if (!service_live_sensors_is_zero(snapshot.liveSensors)) return 14586;
    snapshot.liveSensors = good;
    validate_service_snapshot_for_ipc(&snapshot);
    if (std::memcmp(&snapshot.liveSensors, &good, sizeof(good)) != 0) return 14587;
    // A stateless refusal must carry none.
    static ServiceSnapshot zero;
    std::memset(&zero, 0, sizeof(zero));
    if (!service_snapshot_is_zero(zero)) return 14588;
    zero.liveSensors.fanRpmValidMask = 1;
    if (service_snapshot_is_zero(zero)) return 14589;
    // The record is the last snapshot member, so v39 peers are refused by size.
    if (offsetof(ServiceSnapshot, liveSensors) + sizeof(ServiceLiveSensors) >
            sizeof(ServiceSnapshot) ||
        offsetof(ServiceSnapshot, liveSensors) < offsetof(ServiceSnapshot, fanFault))
        return 14590;
    return 0;
}

}  // namespace

// The Windows graph header holds two child-window rows (GPU selector, live
// sensor checkbox); everything the parent paints -- plot, in-flight banner --
// starts below both, and the plot keeps a usable height at the minimum graph.
int windows_header_rows() {
    if (MAIN_LAYOUT_GRAPH_TOP_MARGIN_LOGICAL !=
            MAIN_LAYOUT_GRAPH_SELECTOR_ROW_LOGICAL + MAIN_LAYOUT_GRAPH_SENSOR_ROW_LOGICAL ||
        MAIN_LAYOUT_GRAPH_SENSOR_ROW_LOGICAL < 20 || MAIN_LAYOUT_GRAPH_SELECTOR_ROW_LOGICAL < 35)
        return 14591;
    // draw_graph()'s bottom margin is 55 logical px.
    if (MAIN_LAYOUT_GRAPH_MIN_HEIGHT_LOGICAL - MAIN_LAYOUT_GRAPH_TOP_MARGIN_LOGICAL -
            MAIN_LAYOUT_GRAPH_PLOT_TOP_INSET_LOGICAL - 55 < 120)
        return 14592;
    // The top y-axis label is centred on the top gridline: its upper half
    // (label font dp(11)) must fit in the inset, below the sensor row, or the
    // "Live sensors" checkbox paints over it.
    if (MAIN_LAYOUT_GRAPH_PLOT_TOP_INSET_LOGICAL * 2 < 11 + 4)
        return 14593;
    return 0;
}

int run_live_sensor_tests() {
    if (int failure = voltage_estimate()) return failure;
    if (int failure = windows_header_rows()) return failure;
    return wire_record();
}
