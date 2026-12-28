// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Independent reference model for functional correctness verification in the
// Windows/Linux random walks and end-to-end simulation scenarios.
//
// Computes expected outcomes directly from hardware physics and product
// contracts — NEVER by calling the production planning or orchestration code
// under test — so regressions that silently drop writes, reject valid
// profiles, apply wrong offsets, lose unrelated domains, or corrupt ownership
// fail loudly instead of passing merely because hardware stayed "safe".

#ifndef GREEN_CURVE_TESTS_SIM_REFERENCE_MODEL_H
#define GREEN_CURVE_TESTS_SIM_REFERENCE_MODEL_H

#include "sim_invariants.h"
#include "memory_offset_units.h"

#include <cstdio>
#include <cstring>

namespace gc_sim {

struct RefDomainState {
    bool active = false;
    bool uncertain = false;
    bool hasGpuOffset = false;
    int gpuOffsetMHz = 0;
    int gpuOffsetExcludeLow = 0;
    bool hasMemOffset = false;
    int memDisplayMHz = 0;
    bool hasPowerLimit = false;
    int powerLimitPct = 100;
    bool hasLock = false;
    int lockMode = LOCK_MODE_NONE;
    int lockCi = -1;
    unsigned int lockMHz = 0;
    bool hasFan = false;
    int fanMode = FAN_MODE_AUTO;
    int fanPercent = 0;
    FanCurveConfig fanCurve{};
    unsigned int targetBus = 0;
    unsigned int targetDeviceId = 0;
};

struct RefApplyExpectation {
    bool validOk = false;
    int memEffMHz = 0;
    bool checkMem = false;
    int powerMw = 0;
    bool checkPower = false;
    bool checkLockPin = false;
    unsigned int expectedPinMHz = 0;
    bool checkFanPolicy = false;
    int expectedFanMode = FAN_MODE_AUTO;
    int expectedFanPct = 0;
    int expectedGpuOffMHz = 0;
    bool checkGpuOff = false;
    int gpuOffSampleCi = 0;
};

inline void ref_model_reset(RefDomainState& m) {
    m = RefDomainState{};
}

// Compute expected hardware registers after a successful Apply without calling
// any production planner or apply function.
inline RefApplyExpectation ref_compute_expectation(
    const VirtualGpuDevice& gpu,
    const DesiredSettings& req) {
    RefApplyExpectation e{};
    e.validOk = true;
    if (req.hasMemOffset) {
        e.checkMem = true;
        e.memEffMHz = req.memOffsetMHz * 2;
    }
    if (req.hasPowerLimit && gpu.profile.powerSupported) {
        e.checkPower = true;
        long long mw = ((long long)gpu.profile.powerDefaultMw * (long long)req.powerLimitPct) / 100LL;
        if (mw < (long long)gpu.profile.powerMinMw) mw = gpu.profile.powerMinMw;
        if (mw > (long long)gpu.profile.powerMaxMw) mw = gpu.profile.powerMaxMw;
        e.powerMw = (int)mw;
    }
    if (req.hasLock && req.lockMode == LOCK_MODE_HARD && gpu.profile.supportsHardPin) {
        e.checkLockPin = true;
        e.expectedPinMHz = req.lockMHz;
    }
    if (req.hasFan && gpu.profile.fanCount > 0 && !gpu.profile.fanCountRefused) {
        e.checkFanPolicy = true;
        e.expectedFanMode = req.fanAuto ? FAN_MODE_AUTO : req.fanMode;
        if (e.expectedFanMode == FAN_MODE_FIXED) {
            int pct = req.fanPercent;
            if (pct < (int)gpu.profile.fanMinPct) pct = (int)gpu.profile.fanMinPct;
            if (pct > (int)gpu.profile.fanMaxPct) pct = (int)gpu.profile.fanMaxPct;
            e.expectedFanPct = pct;
        }
    }
    if (req.hasGpuOffset && !req.hasLock) {
        e.checkGpuOff = true;
        e.expectedGpuOffMHz = req.gpuOffsetMHz;
        int ci = req.gpuOffsetExcludeLowCount + 10;
        if (ci < 20) ci = 20;
        if (ci >= gpu.profile.pointCount - 1) ci = gpu.profile.pointCount - 2;
        e.gpuOffSampleCi = ci;
    }
    return e;
}

inline int ref_effective_gpu_offset_mhz_at(const VirtualGpuDevice& gpu, int ci) {
    if (ci < 0 || ci >= gpu.profile.pointCount) return 0;
    return (vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) +
            gpu.active_scalar_gpu_offset_mhz() * 1000) / 1000;
}

// Verify hardware registers independently after an Apply returned OK.
inline bool ref_verify_successful_apply(const VirtualGpuDevice& gpu,
                                        const DesiredSettings& req,
                                        const ServiceSnapshot& snap,
                                        const char* ctx,
                                        SimViolation& out) {
    const RefApplyExpectation exp = ref_compute_expectation(gpu, req);
    if (exp.checkMem) {
        const int actual = gpu.profile.modernClockOffsetsApi
            ? gpu.scalarMemOffsetP0EffMHz : gpu.scalarMemOffsetGlobalEffMHz;
        if (actual < exp.memEffMHz - 4 || actual > exp.memEffMHz + 4) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch mem offset: actual=%d effMHz expected=%d effMHz",
                          actual, exp.memEffMHz);
            out.fail(15550, buf, ctx);
            return false;
        }
    }
    if (exp.checkPower) {
        const int diff = (int)gpu.powerLimitMw - exp.powerMw;
        // Allow up to 1.5% tolerance for driver rounding.
        const int tol = exp.powerMw / 66 + 1500;
        if (diff > tol || diff < -tol) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch power limit: actual=%u mW expected=%d mW",
                          gpu.powerLimitMw, exp.powerMw);
            out.fail(15551, buf, ctx);
            return false;
        }
    }
    if (exp.checkLockPin) {
        if (!gpu.pinActive || gpu.pinMaxMHz + 20u < exp.expectedPinMHz ||
            gpu.pinMaxMHz > exp.expectedPinMHz + 20u) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch hard pin: active=%d max=%u MHz expected=%u MHz",
                          gpu.pinActive ? 1 : 0, gpu.pinMaxMHz, exp.expectedPinMHz);
            out.fail(15552, buf, ctx);
            return false;
        }
    }
    if (exp.checkFanPolicy) {
        if (exp.expectedFanMode == FAN_MODE_AUTO) {
            if (!gpu.all_fans_auto() || snap.activeFanMode != FAN_MODE_AUTO) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan AUTO: allAuto=%d snapMode=%d",
                              gpu.all_fans_auto() ? 1 : 0, snap.activeFanMode);
                out.fail(15553, buf, ctx);
                return false;
            }
        } else if (exp.expectedFanMode == FAN_MODE_FIXED) {
            if (snap.activeFanMode != FAN_MODE_FIXED ||
                gpu.fans[0].policy != NVML_FAN_POLICY_MANUAL ||
                (int)gpu.fans[0].targetDutyPct + 2 < exp.expectedFanPct ||
                (int)gpu.fans[0].targetDutyPct > exp.expectedFanPct + 2) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan FIXED: snapMode=%d policy=%u duty=%u%% expected=%d%%",
                              snap.activeFanMode, gpu.fans[0].policy,
                              gpu.fans[0].targetDutyPct, exp.expectedFanPct);
                out.fail(15554, buf, ctx);
                return false;
            }
        } else if (exp.expectedFanMode == FAN_MODE_CURVE) {
            if (snap.activeFanMode != FAN_MODE_CURVE) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan CURVE: snapMode=%d",
                              snap.activeFanMode);
                out.fail(15555, buf, ctx);
                return false;
            }
        }
    }
    if (exp.checkGpuOff && !gpu.profile.separateNvmlGraphicsScalar) {
        const int actualOff = ref_effective_gpu_offset_mhz_at(gpu, exp.gpuOffSampleCi);
        const int binTol = (int)(gpu.profile.boostBinStepKHz / 1000u) + 5;
        if (actualOff < exp.expectedGpuOffMHz - binTol ||
            actualOff > exp.expectedGpuOffMHz + binTol) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch gpu offset at ci=%d: actual=%d MHz expected=%d MHz (tol=%d)",
                          exp.gpuOffSampleCi, actualOff, exp.expectedGpuOffMHz, binTol);
            out.fail(15556, buf, ctx);
            return false;
        }
        // Verify excluded prefix points were NOT shifted when excludeLow > 0.
        if (req.gpuOffsetExcludeLowCount > 12 &&
            req.gpuOffsetExcludeLowCount < gpu.profile.pointCount) {
            const int lowCi = req.gpuOffsetExcludeLowCount - 2;
            const int lowOff = ref_effective_gpu_offset_mhz_at(gpu, lowCi);
            if (req.gpuOffsetMHz > 30 && (lowOff > binTol || lowOff < -binTol)) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch exclude-low leaked onto ci=%d: offset=%d MHz (exclude=%d)",
                              lowCi, lowOff, req.gpuOffsetExcludeLowCount);
                out.fail(15557, buf, ctx);
                return false;
            }
        }
    }
    return true;
}

inline bool ref_verify_reset_to_stock(const VirtualGpuDevice& gpu,
                                      const ServiceSnapshot& snap,
                                      const char* ctx,
                                      SimViolation& out) {
    if (!gpu.all_fans_auto()) {
        out.fail(15558, "ref reset mismatch: hardware fans not AUTO after Reset OK", ctx);
        return false;
    }
    if (gpu.pinActive) {
        out.fail(15559, "ref reset mismatch: hard pin still active after Reset OK", ctx);
        return false;
    }
    if (gpu.scalarMemOffsetP0EffMHz != 0 || gpu.scalarMemOffsetGlobalEffMHz != 0) {
        out.fail(15560, "ref reset mismatch: memory offset non-zero after Reset OK", ctx);
        return false;
    }
    if (gpu.profile.powerSupported &&
        gpu.powerLimitMw != gpu.profile.powerDefaultMw) {
        out.fail(15561, "ref reset mismatch: power limit not default after Reset OK", ctx);
        return false;
    }
    if (snap.activeFanMode != FAN_MODE_AUTO) {
        out.fail(15562, "ref reset mismatch: snapshot activeFanMode not AUTO after Reset OK", ctx);
        return false;
    }
    if (gpu.profile.pointCount > 40) {
        const int midOff = ref_effective_gpu_offset_mhz_at(gpu, gpu.profile.pointCount / 2);
        if (midOff != 0) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref reset mismatch: mid VF offset=%d MHz after Reset OK", midOff);
            out.fail(15563, buf, ctx);
            return false;
        }
    }
    return true;
}

// Compute tight transition-appropriate ceiling for overdrive checking.
// Uses stockPeak (not curPeak) for unlocked incoming requests so releasing a
// pin over a raised outgoing curve is still caught while legitimate unlocked
// final states remain allowed.
inline unsigned int ref_transition_ceiling_mhz(const VirtualGpuDevice& gpu,
                                               const DesiredSettings& req) {
    VFCurvePoint live[VF_NUM_POINTS]{};
    gpu.evaluate_live_curve(live, nullptr);
    const unsigned int curPeakMHz = gpu.profile.pointCount > 0
        ? live[gpu.profile.pointCount - 1].freq_kHz / 1000u : 0u;
    const unsigned int curCappedMHz =
        (gpu.pinActive && gpu.pinMaxMHz > 0 && gpu.pinMaxMHz < curPeakMHz)
            ? gpu.pinMaxMHz : curPeakMHz;
    if (req.hasLock && req.lockMHz > 0) {
        return curCappedMHz > req.lockMHz ? curCappedMHz : req.lockMHz;
    }
    unsigned int stockPeakMHz = curPeakMHz;
    if (gpu.profile.pointCount > 0) {
        const long long s = (long long)gpu.profile.stockBaseKHz[gpu.profile.pointCount - 1] +
                            (long long)gpu.compute_thermal_boost_shift_khz();
        stockPeakMHz = s > 0 ? (unsigned int)(s / 1000LL) : 0u;
    }
    const int upMHz = (req.hasGpuOffset && req.gpuOffsetMHz > 0) ? req.gpuOffsetMHz : 0;
    const unsigned int targetPeak = stockPeakMHz + (unsigned int)upMHz;
    return curCappedMHz > targetPeak ? curCappedMHz : targetPeak;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_REFERENCE_MODEL_H
