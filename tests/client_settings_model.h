// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// client_settings_model.h -- what the user asked for, and whether the GPU, the
// service and the editor all agree with it.
//
// Independent on purpose: it uses the virtual GPU's own physics and plain
// arithmetic, and never calls the request, planning, dirty or baseline code of
// either client or service.  The GUI and the TUI session tests share it.

#ifndef GREEN_CURVE_TESTS_CLIENT_SETTINGS_MODEL_H
#define GREEN_CURVE_TESTS_CLIENT_SETTINGS_MODEL_H

#include "sim_invariants.h"

#include <cstdio>
#include <cstring>

namespace client_model {

// Settings::fanMode for a check that leaves the fans to the caller.
constexpr int kFanNotCompared = -1;

struct Settings {
    int offsetMHz = 0;
    int excludeLow = 0;
    bool point[VF_NUM_POINTS] = {};
    unsigned int pointMHz[VF_NUM_POINTS] = {};
    int lockMode = LOCK_MODE_NONE;
    int lockCi = -1;
    unsigned int lockMHz = 0;
    int memoryMHz = 0;
    int powerPct = 100;
    int fanMode = FAN_MODE_AUTO;
    int fanPct = 0;
    FanCurveConfig fanCurve = {};
    int xbarMHz = 0;
    int sysMHz = 0;
    int videoMHz = 0;
};

inline bool same_fan_curve(const FanCurveConfig& a, const FanCurveConfig& b) {
    if (a.pollIntervalMs != b.pollIntervalMs || a.hysteresisC != b.hysteresisC ||
        (a.zeroRpmEnabled != 0) != (b.zeroRpmEnabled != 0) ||
        (a.zeroRpmEnabled && a.zeroRpmHysteresisC != b.zeroRpmHysteresisC)) return false;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        if ((a.points[i].enabled != 0) != (b.points[i].enabled != 0)) return false;
        if (a.points[i].enabled && (a.points[i].temperatureC != b.points[i].temperatureC ||
                                    a.points[i].fanPercent != b.points[i].fanPercent)) return false;
    }
    return true;
}

// Straight line between the enabled points; flat outside them.
inline int fan_curve_duty(const FanCurveConfig& c, int temperatureC) {
    int loT = -1, loP = 0, hiT = -1, hiP = 0;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        if (!c.points[i].enabled) continue;
        const int t = c.points[i].temperatureC, p = c.points[i].fanPercent;
        if (t <= temperatureC) { loT = t; loP = p; }
        else if (hiT < 0) { hiT = t; hiP = p; }
    }
    if (loT < 0) return hiP;
    if (hiT < 0) return loP;
    return loP + ((hiP - loP) * (temperatureC - loT) + (hiT - loT) / 2) / (hiT - loT);
}

// The live curve this GPU would show right now without any setting.
inline void stock_curve(const gc_sim::VirtualGpuDevice& gpu, VFCurvePoint* out) {
    static gc_sim::VirtualGpuDevice stock;
    stock = gpu;
    std::memset(stock.rawControlDelta, 0, sizeof(stock.rawControlDelta));
    stock.scalarGpuOffsetP0MHz = stock.scalarGpuOffsetGlobalMHz = 0;
    stock.pinActive = false;
    stock.evaluate_live_curve(out, nullptr, nullptr);
}

#define CLIENT_MODEL_FAIL(...) do { std::snprintf(why, size, __VA_ARGS__); return false; } while (0)

// Every populated point, not a sample: an error on one point is an error.
inline bool gpu_matches(const gc_sim::VirtualGpuDevice& gpu, const Settings& want,
                        char* why, size_t size) {
    static VFCurvePoint stock[VF_NUM_POINTS], live[VF_NUM_POINTS];
    std::memset(live, 0, sizeof(live));
    std::memset(stock, 0, sizeof(stock));
    stock_curve(gpu, stock);
    gpu.evaluate_live_curve(live, nullptr, nullptr);
    const int bin = (int)(gpu.profile.boostBinStepKHz / 1000u) + 3;
    int ordinal = 0, floor = 0;
    for (int ci = 0; ci < gpu.profile.pointCount; ++ci) {
        if (!stock[ci].freq_kHz) continue;
        const int position = ordinal++;
        const int stockMHz = (int)(stock[ci].freq_kHz / 1000u);
        const int liveMHz = (int)(live[ci].freq_kHz / 1000u);
        const bool tail = want.lockMode != LOCK_MODE_NONE && ci >= want.lockCi;
        int expected = stockMHz + (position >= want.excludeLow ? want.offsetMHz : 0);
        if (want.point[ci]) expected = (int)want.pointMHz[ci];
        if (tail) expected = (int)want.lockMHz;
        if (expected < floor) expected = floor;  // the driver keeps the curve rising
        floor = expected;
        if (tail && want.lockMode == LOCK_MODE_HARD) continue;  // the pin, below
        if (liveMHz < expected - bin || liveMHz > expected + bin)
            CLIENT_MODEL_FAIL("VF point %d is %d MHz, expected %d (stock %d)", ci, liveMHz, expected, stockMHz);
    }
    if (want.lockMode == LOCK_MODE_HARD) {
        if (!gpu.pinActive || (int)gpu.pinMaxMHz < (int)want.lockMHz - bin ||
            (int)gpu.pinMaxMHz > (int)want.lockMHz + bin)
            CLIENT_MODEL_FAIL("hard pin active=%d max=%u, expected %u", gpu.pinActive ? 1 : 0,
                              gpu.pinMaxMHz, want.lockMHz);
    } else if (gpu.pinActive) {
        CLIENT_MODEL_FAIL("a clock pin of %u MHz was left behind", gpu.pinMaxMHz);
    }
    const int memory = gpu.profile.modernClockOffsetsApi ? gpu.scalarMemOffsetP0EffMHz
                                                         : gpu.scalarMemOffsetGlobalEffMHz;
    if (memory != want.memoryMHz * 2)
        CLIENT_MODEL_FAIL("memory offset is %d effective MHz, expected %d", memory, want.memoryMHz * 2);
    if (gpu.profile.powerSupported) {
        const unsigned int milliwatt = (unsigned int)
            ((unsigned long long)gpu.profile.powerDefaultMw * (unsigned)want.powerPct / 100ull);
        if (gpu.powerLimitMw + 1u < milliwatt || gpu.powerLimitMw > milliwatt + 1u)
            CLIENT_MODEL_FAIL("power limit is %u mW, expected %u", gpu.powerLimitMw, milliwatt);
    }
    for (unsigned int f = 0; want.fanMode != kFanNotCompared && f < gpu.profile.fanCount; ++f) {
        const gc_sim::VirtualFanState& fan = gpu.fans[f];
        const bool manual = fan.policy == NVML_FAN_POLICY_MANUAL;
        if (want.fanMode == FAN_MODE_AUTO && manual)
            CLIENT_MODEL_FAIL("fan %u is manual at %u%%, expected Auto", f, fan.targetDutyPct);
        if (want.fanMode == FAN_MODE_AUTO) continue;
        if (!manual) CLIENT_MODEL_FAIL("fan %u is Auto, expected manual control", f);
        if (want.fanMode == FAN_MODE_FIXED) {
            int duty = want.fanPct;
            if (duty < (int)gpu.profile.fanMinPct) duty = (int)gpu.profile.fanMinPct;
            if (duty > (int)gpu.profile.fanMaxPct) duty = (int)gpu.profile.fanMaxPct;
            if ((int)fan.targetDutyPct != duty)
                CLIENT_MODEL_FAIL("fan %u is at %u%%, expected %d%%", f, fan.targetDutyPct, duty);
        }
    }
    if (gpu.profile.supportsXbarV2 && gpu.xbarOffsetKhz != want.xbarMHz * 1000)
        CLIENT_MODEL_FAIL("XBAR offset is %d kHz, expected %d MHz", gpu.xbarOffsetKhz, want.xbarMHz);
    if (gpu.profile.supportsSysClk && gpu.sysClkOffsetKhz != want.sysMHz * 1000)
        CLIENT_MODEL_FAIL("SYS offset is %d kHz, expected %d MHz", gpu.sysClkOffsetKhz, want.sysMHz);
    if (gpu.profile.supportsVideoClk && gpu.videoClkOffsetKhz != want.videoMHz * 1000)
        CLIENT_MODEL_FAIL("video offset is %d kHz, expected %d MHz", gpu.videoClkOffsetKhz, want.videoMHz);
    return true;
}

// A DesiredSettings record (editor content, accepted baseline, outgoing request
// or retained intent) says exactly `want`.  Absent means "at its default".
inline bool record_matches(const DesiredSettings& d, const Settings& want, const char* what,
                           char* why, size_t size) {
    const int offset = d.hasGpuOffset ? d.gpuOffsetMHz : 0;
    // An offset of zero has no points to leave out.
    const int exclude = d.hasGpuOffset && d.gpuOffsetMHz ? d.gpuOffsetExcludeLowCount : 0;
    const int wantExclude = want.offsetMHz ? want.excludeLow : 0;
    if (offset != want.offsetMHz || exclude != wantExclude)
        CLIENT_MODEL_FAIL("%s: GPU offset %d (exclude %d), expected %d (%d)", what, offset, exclude,
                          want.offsetMHz, wantExclude);
    if ((d.hasMemOffset ? d.memOffsetMHz : 0) != want.memoryMHz)
        CLIENT_MODEL_FAIL("%s: memory %d, expected %d", what, d.hasMemOffset ? d.memOffsetMHz : 0, want.memoryMHz);
    if (d.hasMemOffset && d.memOffsetPrecise && d.memOffsetHz != (gc_i64)want.memoryMHz * 1000000)
        CLIENT_MODEL_FAIL("%s: exact memory offset differs from %d MHz", what, want.memoryMHz);
    if ((d.hasPowerLimit ? d.powerLimitPct : 100) != want.powerPct)
        CLIENT_MODEL_FAIL("%s: power %d%%, expected %d%%", what, d.hasPowerLimit ? d.powerLimitPct : 100, want.powerPct);
    const bool locked = d.hasLock && d.lockMode != LOCK_MODE_NONE;
    if (locked != (want.lockMode != LOCK_MODE_NONE) ||
        (locked && ((int)d.lockMode != want.lockMode || d.lockCi != want.lockCi)))
        CLIENT_MODEL_FAIL("%s: lock mode %d at %d, expected %d at %d", what, locked ? (int)d.lockMode : 0,
                          locked ? d.lockCi : -1, want.lockMode, want.lockCi);
    if (locked && d.lockMHz != want.lockMHz)
        CLIENT_MODEL_FAIL("%s: lock at %u MHz, expected %u", what, d.lockMHz, want.lockMHz);
    const int mode = d.hasFan ? d.fanMode : FAN_MODE_AUTO;
    if (mode != want.fanMode) CLIENT_MODEL_FAIL("%s: fan mode %d, expected %d", what, mode, want.fanMode);
    if (mode == FAN_MODE_FIXED && d.fanPercent != want.fanPct)
        CLIENT_MODEL_FAIL("%s: fixed fan %d%%, expected %d%%", what, d.fanPercent, want.fanPct);
    if (mode == FAN_MODE_CURVE && !same_fan_curve(d.fanCurve, want.fanCurve))
        CLIENT_MODEL_FAIL("%s: fan curve differs (hysteresis %d, expected %d)", what,
                          d.fanCurve.hysteresisC, want.fanCurve.hysteresisC);
    if ((d.hasXbarOffsetKhz ? d.xbarOffsetKhz : 0) != want.xbarMHz * 1000 ||
        (d.hasSysClkOffsetKhz ? d.sysClkOffsetKhz : 0) != want.sysMHz * 1000 ||
        (d.hasVideoClkOffsetKhz ? d.videoClkOffsetKhz : 0) != want.videoMHz * 1000)
        CLIENT_MODEL_FAIL("%s: an advanced clock offset differs", what);
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (want.lockMode != LOCK_MODE_NONE && ci >= want.lockCi) break;
        if (want.point[ci] && (!d.hasCurvePoint[ci] || d.curvePointMHz[ci] != want.pointMHz[ci] ||
                               d.curvePointFromGpuOffset[ci]))
            CLIENT_MODEL_FAIL("%s: VF point %d is %u MHz (present %d), expected %u", what, ci,
                              d.curvePointMHz[ci], d.hasCurvePoint[ci] ? 1 : 0, want.pointMHz[ci]);
        if (!want.point[ci] && d.hasCurvePoint[ci] && !d.curvePointFromGpuOffset[ci])
            CLIENT_MODEL_FAIL("%s: VF point %d carries %u MHz nobody typed", what, ci, d.curvePointMHz[ci]);
    }
    return true;
}

// Two GPUs that reached the same settings on different ways must be the same,
// point by point and value by value.
inline bool same_gpu_state(const gc_sim::VirtualGpuDevice& a, const gc_sim::VirtualGpuDevice& b,
                           char* why, size_t size) {
    for (int ci = 0; ci < a.profile.pointCount; ++ci) {
        if (!a.profile.stockBaseKHz[ci]) continue;
        const int ea = vf_graphics_offset_khz(a.profile.backend, a.rawControlDelta[ci]) / 1000 +
                       a.active_scalar_gpu_offset_mhz();
        const int eb = vf_graphics_offset_khz(b.profile.backend, b.rawControlDelta[ci]) / 1000 +
                       b.active_scalar_gpu_offset_mhz();
        if (ea > eb + 8 || eb > ea + 8)
            CLIENT_MODEL_FAIL("VF point %d carries %+d MHz on one way and %+d MHz on the other", ci, ea, eb);
    }
    if (a.scalarMemOffsetP0EffMHz != b.scalarMemOffsetP0EffMHz ||
        a.scalarMemOffsetGlobalEffMHz != b.scalarMemOffsetGlobalEffMHz)
        CLIENT_MODEL_FAIL("memory differs: %d and %d", a.scalarMemOffsetP0EffMHz, b.scalarMemOffsetP0EffMHz);
    if (a.powerLimitMw != b.powerLimitMw)
        CLIENT_MODEL_FAIL("power differs: %u and %u mW", a.powerLimitMw, b.powerLimitMw);
    if (a.pinActive != b.pinActive || (a.pinActive && (a.pinMinMHz != b.pinMinMHz || a.pinMaxMHz != b.pinMaxMHz)))
        CLIENT_MODEL_FAIL("clock pin differs: %d/%u and %d/%u", a.pinActive ? 1 : 0, a.pinMaxMHz,
                          b.pinActive ? 1 : 0, b.pinMaxMHz);
    if (a.xbarOffsetKhz != b.xbarOffsetKhz || a.sysClkOffsetKhz != b.sysClkOffsetKhz ||
        a.videoClkOffsetKhz != b.videoClkOffsetKhz)
        CLIENT_MODEL_FAIL("an advanced clock offset differs");
    for (unsigned int f = 0; f < a.profile.fanCount; ++f)
        if (a.fans[f].policy != b.fans[f].policy)
            CLIENT_MODEL_FAIL("fan %u policy differs: %u and %u", f, a.fans[f].policy, b.fans[f].policy);
    return true;
}

#undef CLIENT_MODEL_FAIL

}  // namespace client_model

#endif  // GREEN_CURVE_TESTS_CLIENT_SETTINGS_MODEL_H
