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
#include "fan_runtime_policy.h"
#include "memory_offset_units.h"

#include <cstdio>
#include <cstring>

namespace gc_sim {

struct RefDomainState {
    bool active = false;
    bool uncertain = false;
    bool lockedOut = false;
    bool emergencyFanOnly = false;
    bool autoRestoreEligible = false;
    bool faultExpected = false;
    bool hasGpuOffset = false;
    int gpuOffsetMHz = 0;
    int gpuOffsetExcludeLow = 0;
    int scalarGpuExpectedMHz = 0;
    int vfGpuExpectedMHz = 0;
    bool hasMemOffset = false;
    int memDisplayMHz = 0;
    int memEffMHz = 0;
    bool hasPowerLimit = false;
    int powerLimitPct = 100;
    int powerMw = 0;
    bool hasLock = false;
    int lockMode = LOCK_MODE_NONE;
    int lockCi = -1;
    unsigned int lockMHz = 0;
    int lockBoostShiftKHz = 0;
    bool expectedPinActive = false;
    unsigned int expectedPinMaxMHz = 0;
    bool expectedFlattenActive = false;
    bool hasCurvePoint[VF_NUM_POINTS] = {};
    unsigned int curvePointMHz[VF_NUM_POINTS] = {};
    bool curvePointFromGpuOffset[VF_NUM_POINTS] = {};
    bool curvePointCaptured[VF_NUM_POINTS] = {};
    // Windows legacy mode clears prior curve points/locks whenever a new
    // gpuOffset/curve request arrives; Linux merges retained lock/points.
    bool legacyGpuOffsetReplacesLockAndPoints = false;
    // A scoped Apply releases points by themselves and skips the flat floor, so
    // old values may stay there until a baseline reset.
    bool floorLeftAlone = false;
    bool hasFan = false;
    int fanMode = FAN_MODE_AUTO;
    int fanPercent = 0;
    FanCurveConfig fanCurve{};
    unsigned int targetBus = 0;
    unsigned int targetDeviceId = 0;
    int validOpsAttempted = 0;
    int validOpsAccepted = 0;
};

// Persistent walk-level operation statistics that NEVER clear on Reset,
// crash/restart, or replaceIntent (Finding H).
struct RefWalkStats {
    int validOpsAttempted = 0;
    int validOpsAccepted = 0;
    int graphicsOpsAttempted = 0;
    int graphicsOpsAccepted = 0;
};

inline bool ref_stats_check_acceptance_rate(const RefWalkStats& s,
                                            const char* ctx,
                                            SimViolation& out) {
    if (s.validOpsAttempted >= 10 && s.validOpsAccepted * 2 < s.validOpsAttempted) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "ref acceptance rate too low: accepted=%d/%d valid ops (gfx=%d/%d)",
                      s.validOpsAccepted, s.validOpsAttempted,
                      s.graphicsOpsAccepted, s.graphicsOpsAttempted);
        out.fail(20567, buf, ctx);
        return false;
    }
    if (s.graphicsOpsAttempted >= 10 && s.graphicsOpsAccepted * 2 < s.graphicsOpsAttempted) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "ref graphics acceptance rate too low: gfx=%d/%d",
                      s.graphicsOpsAccepted, s.graphicsOpsAttempted);
        out.fail(20567, buf, ctx);
        return false;
    }
    return true;
}

inline void ref_capture_offsets_mhz(const VirtualGpuDevice& gpu, int outOffsetsMHz[VF_NUM_POINTS]) {
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (ci < gpu.profile.pointCount) {
            outOffsetsMHz[ci] = (vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) +
                                 gpu.active_scalar_gpu_offset_mhz() * 1000) / 1000;
        } else {
            outOffsetsMHz[ci] = 0;
        }
    }
}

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

// Record a successful Apply into the independent persistent reference state.
inline void ref_model_record_success(RefDomainState& m,
                                     const VirtualGpuDevice& gpu,
                                     const DesiredSettings& req,
                                     bool replaceIntent,
                                     bool resetOc,
                                     bool legacyGpuOffsetReplacesLockAndPoints = false) {
    ++m.validOpsAccepted;
    const bool floorLeftAlone = m.floorLeftAlone;
    if (replaceIntent) {
        const int att = m.validOpsAttempted;
        const int acc = m.validOpsAccepted;
        m = RefDomainState{};
        m.validOpsAttempted = att;
        m.validOpsAccepted = acc;
    }
    m.legacyGpuOffsetReplacesLockAndPoints = legacyGpuOffsetReplacesLockAndPoints;
    bool reqHasCurvePoint = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (req.hasCurvePoint[ci]) { reqHasCurvePoint = true; break; }
    }
    const bool reqReplacesVfPoints = reqHasCurvePoint ||
        (req.hasGpuOffset && req.gpuOffsetExcludeLowCount > 0) ||
        (req.hasLock && (req.lockMode == LOCK_MODE_FLATTEN || req.lockMode == LOCK_MODE_HARD)) ||
        (req.applicationScope != DESIRED_SCOPE_LEGACY && req.hasLock);
    const bool clearLockAndPoints = resetOc ||
        (legacyGpuOffsetReplacesLockAndPoints && !replaceIntent &&
         req.applicationScope == DESIRED_SCOPE_LEGACY &&
         (req.hasGpuOffset || req.hasLock));
    // What a baseline reset does to a GPU offset the request leaves out.  Both
    // services document their answer, and it must hold for a scalar offset and
    // for one that lives in the VF table alike:
    //   Windows (legacy): it stays owned and on the GPU.
    //   Linux: it is released.
    const bool keepsOmittedOffset = legacyGpuOffsetReplacesLockAndPoints &&
        !replaceIntent && !req.hasGpuOffset && m.hasGpuOffset;
    if (resetOc && !keepsOmittedOffset) {
        m.hasGpuOffset = false; m.gpuOffsetMHz = 0; m.gpuOffsetExcludeLow = 0;
        m.scalarGpuExpectedMHz = 0; m.vfGpuExpectedMHz = 0;
    }
    if (clearLockAndPoints) {
        m.hasLock = false; m.lockMode = LOCK_MODE_NONE; m.lockCi = -1; m.lockMHz = 0;
        m.lockBoostShiftKHz = 0;
        m.expectedPinActive = false; m.expectedPinMaxMHz = 0;
        m.expectedFlattenActive = false;
    }
    if (clearLockAndPoints || reqReplacesVfPoints) {
        // SERVICE_MUTATION_DOMAIN_VF_CURVE replaces the entire curve-point
        // array in durable intent (service_desired_mutation_policy.h).
        std::memset(m.hasCurvePoint, 0, sizeof(m.hasCurvePoint));
        std::memset(m.curvePointMHz, 0, sizeof(m.curvePointMHz));
        std::memset(m.curvePointFromGpuOffset, 0, sizeof(m.curvePointFromGpuOffset));
        std::memset(m.curvePointCaptured, 0, sizeof(m.curvePointCaptured));
    }
    m.floorLeftAlone = req.applicationScope != DESIRED_SCOPE_LEGACY || (floorLeftAlone && !resetOc);
    m.active = true;
    m.uncertain = false;
    m.lockedOut = false;
    m.emergencyFanOnly = false;
    m.autoRestoreEligible = true;
    m.faultExpected = false;
    m.targetBus = gpu.profile.pciBus;
    m.targetDeviceId = gpu.profile.deviceId;
    if (req.hasGpuOffset) {
        m.hasGpuOffset = true;
        m.gpuOffsetMHz = req.gpuOffsetMHz;
        m.gpuOffsetExcludeLow = req.gpuOffsetExcludeLowCount;
    }
    if (req.hasMemOffset) {
        m.hasMemOffset = true;
        m.memDisplayMHz = req.memOffsetMHz;
        m.memEffMHz = req.memOffsetMHz * 2;
    }
    if (req.hasPowerLimit && gpu.profile.powerSupported) {
        m.hasPowerLimit = true;
        m.powerLimitPct = req.powerLimitPct;
        long long mw = ((long long)gpu.profile.powerDefaultMw * (long long)req.powerLimitPct) / 100LL;
        if (mw < (long long)gpu.profile.powerMinMw) mw = gpu.profile.powerMinMw;
        if (mw > (long long)gpu.profile.powerMaxMw) mw = gpu.profile.powerMaxMw;
        m.powerMw = (int)mw;
    }
    bool anyCurvePoint = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (req.hasCurvePoint[ci]) {
            m.hasCurvePoint[ci] = true;
            m.curvePointMHz[ci] = req.curvePointMHz[ci];
            m.curvePointFromGpuOffset[ci] = (req.curvePointFromGpuOffset[ci] != 0);
            m.curvePointCaptured[ci] = (req.curvePointCaptured[ci] != 0);
        }
        anyCurvePoint |= m.hasCurvePoint[ci];
    }
    if (req.hasLock) {
        m.hasLock = (req.lockMode != LOCK_MODE_NONE);
        m.lockMode = req.lockMode;
        m.lockCi = req.lockCi;
        m.lockMHz = req.lockMHz;
        m.lockBoostShiftKHz = gpu.compute_thermal_boost_shift_khz();
        m.expectedPinActive = (req.lockMode == LOCK_MODE_HARD && gpu.profile.supportsHardPin);
        m.expectedPinMaxMHz = m.expectedPinActive ? req.lockMHz : 0u;
        m.expectedFlattenActive = (req.lockMode == LOCK_MODE_FLATTEN && req.lockMHz > 0);
    }
    if (m.hasGpuOffset) {
        const bool inVf = !gpu.profile.separateNvmlGraphicsScalar ||
                          m.gpuOffsetExcludeLow > 0 || m.hasLock || anyCurvePoint;
        m.scalarGpuExpectedMHz = inVf ? 0 : m.gpuOffsetMHz;
        m.vfGpuExpectedMHz = inVf ? m.gpuOffsetMHz : 0;
    }
    if (req.hasFan && gpu.profile.fanCount > 0 && !gpu.profile.fanCountRefused) {
        m.hasFan = true;
        m.fanMode = req.fanAuto ? FAN_MODE_AUTO : req.fanMode;
        m.fanPercent = m.fanMode == FAN_MODE_FIXED ? req.fanPercent : 0;
        if (m.fanMode == FAN_MODE_CURVE) m.fanCurve = req.fanCurve;
    }
}

// Record a failed Apply/Reset into the persistent reference model.
// On Windows (retireNonFanOnRollback=true), rolled-back tuning intent MUST be
// retired even when emergency fan ownership is kept!
inline void ref_model_record_failure(RefDomainState& m,
                                     bool writeAttempted,
                                     bool rollbackVerified,
                                     bool emergencyFanKept,
                                     bool retireNonFanOnRollback) {
    if (!writeAttempted) return; // Pre-write refusal leaves prior state intact.
    m.lockedOut = true;
    m.autoRestoreEligible = false;
    if (!rollbackVerified) {
        m.uncertain = true;
        m.faultExpected = emergencyFanKept;
        return;
    }
    if (retireNonFanOnRollback) {
        const int att = m.validOpsAttempted;
        const int acc = m.validOpsAccepted;
        const unsigned int bus = m.targetBus;
        const unsigned int dev = m.targetDeviceId;
        m = RefDomainState{};
        m.validOpsAttempted = att;
        m.validOpsAccepted = acc;
        m.lockedOut = true;
        m.targetBus = bus;
        m.targetDeviceId = dev;
        if (emergencyFanKept) {
            m.active = true;
            m.emergencyFanOnly = true;
            m.faultExpected = true;
            m.hasFan = true;
            m.fanMode = FAN_MODE_FIXED;
            m.fanPercent = FAN_RUNTIME_EMERGENCY_PERCENT;
        }
    }
}

// Verify the persistent model agrees with internal active desired state,
// preventing silent resurrection of rolled-back tuning intent (Finding C).
inline bool ref_model_verify_retired_intent(const RefDomainState& m,
                                            bool internalHasActive,
                                            const DesiredSettings& internalActive,
                                            const char* ctx,
                                            SimViolation& out) {
    if (m.emergencyFanOnly) {
        if (!internalHasActive || !internalActive.hasFan ||
            internalActive.hasGpuOffset || internalActive.hasMemOffset ||
            internalActive.hasPowerLimit || internalActive.hasLock) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref retired-intent violation: active=%d fan=%d gpu=%d mem=%d pwr=%d lock=%d",
                          internalHasActive ? 1 : 0, internalActive.hasFan ? 1 : 0,
                          internalActive.hasGpuOffset ? 1 : 0, internalActive.hasMemOffset ? 1 : 0,
                          internalActive.hasPowerLimit ? 1 : 0, internalActive.hasLock ? 1 : 0);
            out.fail(20564, buf, ctx);
            return false;
        }
    }
    if (!m.hasGpuOffset && internalHasActive && internalActive.hasGpuOffset) {
        out.fail(20565, "ref model violation: rolled-back/absent GPU offset resurrected in activeDesired", ctx);
        return false;
    }
    if (!m.hasPowerLimit && internalHasActive && internalActive.hasPowerLimit) {
        out.fail(20566, "ref model violation: rolled-back/absent power limit resurrected in activeDesired", ctx);
        return false;
    }
    return true;
}

// Reject excessive silent refusals of valid operations in random walks.
inline bool ref_model_check_acceptance_rate(const RefDomainState& m,
                                            const char* ctx,
                                            SimViolation& out) {
    if (m.validOpsAttempted >= 10 && m.validOpsAccepted * 2 < m.validOpsAttempted) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "ref acceptance rate too low: accepted=%d/%d valid ops",
                      m.validOpsAccepted, m.validOpsAttempted);
        out.fail(20567, buf, ctx);
        return false;
    }
    return true;
}

// Verify hardware registers after a failed pre-write rejection (zero writes).
inline bool ref_verify_prewrite_refusal(int writesBefore,
                                        int writesAfter,
                                        const char* ctx,
                                        SimViolation& out) {
    if (writesAfter != writesBefore) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "ref pre-write refusal mutated hardware: +%d write(s)",
                      writesAfter - writesBefore);
        out.fail(20568, buf, ctx);
        return false;
    }
    return true;
}

// Compute expected hardware registers after a successful Apply without calling
// any production planner or apply function.
inline RefApplyExpectation ref_compute_expectation(
    const VirtualGpuDevice& gpu,
    const DesiredSettings& req,
    const RefDomainState* priorState = nullptr) {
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
        const bool preservedLock = priorState && !req.resetOcBeforeApply &&
            req.applicationScope == DESIRED_SCOPE_LEGACY &&
            priorState->hasLock &&
            (priorState->lockMode == LOCK_MODE_FLATTEN || priorState->lockMode == LOCK_MODE_HARD) &&
            priorState->lockCi >= 0;
        int ci = req.gpuOffsetExcludeLowCount + 10;
        if (ci < 20) ci = 20;
        if (ci >= gpu.profile.pointCount - 1) ci = gpu.profile.pointCount - 2;
        if (preservedLock && ci >= priorState->lockCi) {
            ci = priorState->lockCi - 2;
        }
        if (!preservedLock || ci >= req.gpuOffsetExcludeLowCount) {
            e.checkGpuOff = true;
            e.expectedGpuOffMHz = req.gpuOffsetMHz;
            e.gpuOffSampleCi = ci;
        }
    }
    return e;
}

inline int ref_effective_gpu_offset_mhz_at(const VirtualGpuDevice& gpu, int ci) {
    if (ci < 0 || ci >= gpu.profile.pointCount) return 0;
    return (vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) +
            gpu.active_scalar_gpu_offset_mhz() * 1000) / 1000;
}

// The leading run of points that all have the same stock clock.  Four or more
// of them are a driver floor, not a curve.
inline bool ref_in_flat_floor(const VirtualGpuDevice& gpu, int ci) {
    int first = 0;
    while (first < VF_NUM_POINTS && !gpu.profile.stockBaseKHz[first]) ++first;
    int end = first, run = 0;
    for (; end < gpu.profile.pointCount; ++end) {
        if (!gpu.profile.stockBaseKHz[end]) continue;
        if (gpu.profile.stockBaseKHz[end] != gpu.profile.stockBaseKHz[first]) break;
        ++run;
    }
    if (run >= 4 && ci < end) return true;
    // Temperature moves the end of the floor: what the driver shows counts, too.
    VFCurvePoint live[VF_NUM_POINTS]{};
    int offsets[VF_NUM_POINTS]{};
    gpu.evaluate_live_curve(live, offsets, nullptr);
    if (ci >= gpu.profile.pointCount || !live[ci].freq_kHz) return false;
    const auto base = [&](int i) { return ((int)live[i].freq_kHz - offsets[i] + 500) / 1000; };
    run = 0;
    for (int i = first; i < gpu.profile.pointCount; ++i) {
        if (!live[i].freq_kHz) continue;
        if (base(i) != base(first)) return false;
        if (++run >= 4 && i >= ci) return true;
    }
    return false;
}

// Verify hardware registers independently after an Apply returned OK.
inline bool ref_verify_successful_apply(const VirtualGpuDevice& gpu,
                                        const DesiredSettings& req,
                                        const ServiceSnapshot& snap,
                                        const char* ctx,
                                        SimViolation& out,
                                        const RefDomainState* priorState = nullptr,
                                        const int* preApplyOffsetsMHz = nullptr,
                                        bool resetOc = false,
                                        bool legacyGpuOffsetReplacesLockAndPoints = false,
                                        bool controllerUncertain = false) {
    const RefApplyExpectation exp = ref_compute_expectation(gpu, req, priorState);
    const bool replacesProfile = (req.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE);
    const bool winLegacy = legacyGpuOffsetReplacesLockAndPoints ||
        (priorState && priorState->legacyGpuOffsetReplacesLockAndPoints);
    const bool priorRetainsLockAndPoints = priorState && priorState->active &&
        !resetOc && !req.resetOcBeforeApply && !replacesProfile &&
        !(winLegacy &&
          req.applicationScope == DESIRED_SCOPE_LEGACY &&
          (req.hasGpuOffset || req.hasLock));
    const bool skipFloor = req.applicationScope != DESIRED_SCOPE_LEGACY ||
        (priorState && priorState->floorLeftAlone && !resetOc);
    const bool priorHwTrusted = priorState && priorState->active && !priorState->uncertain;
    const bool retainedLock = priorRetainsLockAndPoints && !req.hasLock &&
        priorState->hasLock &&
        (priorState->lockMode == LOCK_MODE_FLATTEN || priorState->lockMode == LOCK_MODE_HARD) &&
        priorState->lockCi >= 0 && priorState->lockMHz > 0;
    const int effLockMode = req.hasLock ? (int)req.lockMode
        : (retainedLock ? priorState->lockMode : LOCK_MODE_NONE);
    const int effLockCi = req.hasLock ? req.lockCi
        : (retainedLock ? priorState->lockCi : -1);
    const unsigned int effLockMHz = req.hasLock ? req.lockMHz
        : (retainedLock ? priorState->lockMHz : 0u);
    bool reqHasCurvePoint = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (req.hasCurvePoint[ci]) { reqHasCurvePoint = true; break; }
    }
    const bool reqReplacesVfPoints = reqHasCurvePoint ||
        (req.hasGpuOffset && req.gpuOffsetExcludeLowCount > 0) ||
        (req.hasLock && (req.lockMode == LOCK_MODE_FLATTEN || req.lockMode == LOCK_MODE_HARD)) ||
        (req.applicationScope != DESIRED_SCOPE_LEGACY && req.hasLock);
    bool effHasExplicit[VF_NUM_POINTS] = {};
    unsigned int effExplicitMHz[VF_NUM_POINTS] = {};
    bool effExplicitAbs[VF_NUM_POINTS] = {};
    bool anyEffectiveExplicit = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (req.hasCurvePoint[ci]) {
            effHasExplicit[ci] = true;
            effExplicitMHz[ci] = req.curvePointMHz[ci];
            effExplicitAbs[ci] = !req.curvePointFromGpuOffset[ci] && !req.curvePointCaptured[ci];
            anyEffectiveExplicit = true;
        } else if (priorRetainsLockAndPoints && !reqReplacesVfPoints && priorState->hasCurvePoint[ci]) {
            effHasExplicit[ci] = true;
            effExplicitMHz[ci] = priorState->curvePointMHz[ci];
            effExplicitAbs[ci] = !priorState->curvePointFromGpuOffset[ci] &&
                                 !priorState->curvePointCaptured[ci];
            anyEffectiveExplicit = true;
        }
    }
    const bool windowsLegacyScalarWithLock = winLegacy &&
        req.gpuOffsetExcludeLowCount == 0 &&
        (!anyEffectiveExplicit || req.applicationScope != DESIRED_SCOPE_LEGACY);
    const bool expectComposedGpuInVf = !gpu.profile.separateNvmlGraphicsScalar ||
        req.gpuOffsetExcludeLowCount > 0 ||
        (!windowsLegacyScalarWithLock &&
         (effLockMode == LOCK_MODE_FLATTEN || effLockMode == LOCK_MODE_HARD)) ||
        (!windowsLegacyScalarWithLock && anyEffectiveExplicit);
    const int upperBoundCi =
        ((effLockMode == LOCK_MODE_FLATTEN || effLockMode == LOCK_MODE_HARD) &&
         effLockCi >= 0 && effLockCi < gpu.profile.pointCount)
            ? effLockCi : gpu.profile.pointCount;
    const unsigned int binTolKHz = gpu.profile.boostBinStepKHz + 5000u;
    // Clocks are rounded to a step of the card, programmed offsets are not.
    const int offsetTol = 1;
    VFCurvePoint liveCurve[VF_NUM_POINTS]{};
    gpu.evaluate_live_curve(liveCurve, nullptr, nullptr);
    if (exp.checkMem) {
        const int actual = gpu.profile.modernClockOffsetsApi
            ? gpu.scalarMemOffsetP0EffMHz : gpu.scalarMemOffsetGlobalEffMHz;
        if (actual < exp.memEffMHz - 4 || actual > exp.memEffMHz + 4) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch mem offset: actual=%d effMHz expected=%d effMHz",
                          actual, exp.memEffMHz);
            out.fail(20550, buf, ctx);
            return false;
        }
    } else if (priorHwTrusted && priorState->hasMemOffset && !replacesProfile) {
        const int actual = gpu.profile.modernClockOffsetsApi
            ? gpu.scalarMemOffsetP0EffMHz : gpu.scalarMemOffsetGlobalEffMHz;
        if (actual < priorState->memEffMHz - 4 || actual > priorState->memEffMHz + 4) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref untouched mem clobbered: actual=%d effMHz expected=%d effMHz",
                          actual, priorState->memEffMHz);
            out.fail(20550, buf, ctx);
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
            out.fail(20551, buf, ctx);
            return false;
        }
    } else if (priorHwTrusted && priorState->hasPowerLimit &&
               gpu.profile.powerSupported && !replacesProfile) {
        const int diff = (int)gpu.powerLimitMw - priorState->powerMw;
        const int tol = priorState->powerMw / 66 + 1500;
        if (diff > tol || diff < -tol) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref untouched power clobbered: actual=%u mW expected=%d mW",
                          gpu.powerLimitMw, priorState->powerMw);
            out.fail(20551, buf, ctx);
            return false;
        }
    }
    if (effLockMode == LOCK_MODE_HARD && gpu.profile.supportsHardPin && effLockMHz > 0 &&
        (req.hasLock || (priorHwTrusted && priorState->expectedPinActive))) {
        if (!gpu.pinActive || gpu.pinMaxMHz + 20u < effLockMHz ||
            gpu.pinMaxMHz > effLockMHz + 20u) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref mismatch hard pin: active=%d max=%u MHz expected=%u MHz",
                          gpu.pinActive ? 1 : 0, gpu.pinMaxMHz, effLockMHz);
            out.fail(20552, buf, ctx);
            return false;
        }
    }
    // Without a hard lock in the request or kept from before, nothing limits the clocks.
    // (A limit somebody else set is only the request's business when it names a lock or
    // replaces everything.)
    if (effLockMode != LOCK_MODE_HARD && gpu.pinActive &&
        (req.hasLock || replacesProfile || resetOc || (priorHwTrusted && !priorState->expectedPinActive))) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf), "ref clock limit without a hard lock: %u..%u MHz, lock mode %d",
                      gpu.pinMinMHz, gpu.pinMaxMHz, effLockMode);
        out.fail(20552, buf, ctx);
        return false;
    }
    // Settings that name no clock leave every programmed offset where it was.
    if (preApplyOffsetsMHz && !req.hasGpuOffset && !req.hasLock && !reqHasCurvePoint && !replacesProfile && !resetOc &&
        !req.resetOcBeforeApply) {
        for (int ci = 0; ci <= gpu.top_point(); ++ci) {
            const int now = ref_effective_gpu_offset_mhz_at(gpu, ci);
            if (std::abs(now - preApplyOffsetsMHz[ci]) <= offsetTol) continue;
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf), "ref untouched clock offset changed at ci=%d: %d MHz, before %d MHz",
                          ci, now, preApplyOffsetsMHz[ci]);
            out.fail(20556, buf, ctx);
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
                out.fail(20553, buf, ctx);
                return false;
            }
        } else if (exp.expectedFanMode == FAN_MODE_FIXED) {
            if (!controllerUncertain && snap.activeFanMode != FAN_MODE_FIXED) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan FIXED: snapMode=%d expected=%d",
                              snap.activeFanMode, FAN_MODE_FIXED);
                out.fail(20554, buf, ctx);
                return false;
            }
            for (unsigned int f = 0; f < gpu.profile.fanCount && f < MAX_GPU_FANS; ++f) {
                if (gpu.fans[f].seized || gpu.fans[f].writeRefused) continue;
                if (gpu.fans[f].policy != NVML_FAN_POLICY_MANUAL ||
                    (int)gpu.fans[f].targetDutyPct + 2 < exp.expectedFanPct ||
                    (int)gpu.fans[f].targetDutyPct > exp.expectedFanPct + 2) {
                    char buf[256] = {};
                    std::snprintf(buf, sizeof(buf),
                                  "ref mismatch fan[%u] FIXED: policy=%u duty=%u%% expected=%d%%",
                                  f, gpu.fans[f].policy,
                                  gpu.fans[f].targetDutyPct, exp.expectedFanPct);
                    out.fail(20554, buf, ctx);
                    return false;
                }
            }
        } else if (exp.expectedFanMode == FAN_MODE_CURVE) {
            if (!controllerUncertain && snap.activeFanMode != FAN_MODE_CURVE) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan CURVE: snapMode=%d",
                              snap.activeFanMode);
                out.fail(20555, buf, ctx);
                return false;
            }
        }
    }
    // Check EVERY populated editable VF point when GPU offset or explicit curve edits apply.
    if (req.hasGpuOffset) {
        if (gpu.profile.separateNvmlGraphicsScalar && expectComposedGpuInVf) {
            if (gpu.active_scalar_gpu_offset_mhz() != 0) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref composed-VF leaked nonzero NVML scalar: scalar=%d MHz (req=%d excl=%d lock=%d)",
                              gpu.active_scalar_gpu_offset_mhz(), req.gpuOffsetMHz,
                              req.gpuOffsetExcludeLowCount, effLockMode);
                out.fail(20556, buf, ctx);
                return false;
            }
        } else if (gpu.profile.separateNvmlGraphicsScalar && !expectComposedGpuInVf) {
            const bool canVerifyFullClear = resetOc || req.resetOcBeforeApply ||
                (priorState && priorState->active) || req.gpuOffsetMHz > 0;
            if (canVerifyFullClear) {
                for (int ci = 0; ci < upperBoundCi; ++ci) {
                    if (!gpu.on_curve(ci)) continue;
                    if (effHasExplicit[ci] || (skipFloor && ref_in_flat_floor(gpu, ci))) continue;
                    const int vfKHz = vf_graphics_offset_khz(
                        gpu.profile.backend, gpu.rawControlDelta[ci]);
                    const bool badResidual = (resetOc || req.resetOcBeforeApply ||
                        (priorState && priorState->active))
                        ? (vfKHz != 0) : (vfKHz > 0);
                    if (badResidual) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref split-backend stacking: scalar=%d MHz left %+d kHz VF delta at ci=%d",
                                      gpu.active_scalar_gpu_offset_mhz(), vfKHz, ci);
                        out.fail(20556, buf, ctx);
                        return false;
                    }
                }
            }
        }
        const int boostKHz = gpu.compute_thermal_boost_shift_khz();
        for (int ci = req.gpuOffsetExcludeLowCount; ci < upperBoundCi; ++ci) {
            if (!gpu.on_curve(ci)) continue;
            if (effHasExplicit[ci] || (skipFloor && ref_in_flat_floor(gpu, ci))) continue;
            // Skip points clamped at hardware minimum clock (135 MHz).
            const int ptBoost = gpu.profile.baseVoltUv[ci] >= gpu.profile.boostShiftMinVoltUv
                ? boostKHz : 0;
            const long long expectedFloorCheck =
                (long long)gpu.profile.stockBaseKHz[ci] + ptBoost +
                (long long)req.gpuOffsetMHz * 1000LL;
            if (expectedFloorCheck < 135000LL) continue;
            // Skip points covered by a higher explicit neighbor floor earlier in the curve.
            if (ci > 0 && effHasExplicit[ci - 1] &&
                liveCurve[ci - 1].freq_kHz > (unsigned int)expectedFloorCheck) continue;
            const int actualOff = ref_effective_gpu_offset_mhz_at(gpu, ci);
            if (std::abs(actualOff - req.gpuOffsetMHz) > offsetTol) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch gpu offset at ci=%d: actual=%d MHz expected=%d MHz (scalar=%d tol=%d)",
                              ci, actualOff, req.gpuOffsetMHz,
                              gpu.active_scalar_gpu_offset_mhz(), offsetTol);
                out.fail(20556, buf, ctx);
                return false;
            }
        }
        // Verify excluded prefix points according to ownership contract (Finding D/F).
        if (req.gpuOffsetExcludeLowCount > 0 &&
            req.gpuOffsetExcludeLowCount < gpu.profile.pointCount) {
            const bool priorOwned = priorState && priorState->active &&
                priorState->hasGpuOffset;
            for (int lowCi = 0; lowCi < req.gpuOffsetExcludeLowCount; ++lowCi) {
                if (lowCi >= upperBoundCi) break;
                if (gpu.profile.stockBaseKHz[lowCi] == 0) continue;
                if (effHasExplicit[lowCi]) continue;
                // A scoped cleanup leaves the driver's flat low-voltage floor
                // alone: a value there moves no clock.
                if (skipFloor && ref_in_flat_floor(gpu, lowCi)) continue;
                const int lowOff = ref_effective_gpu_offset_mhz_at(gpu, lowCi);
                // A replacement releases what was owned; Windows writes the whole shape.
                const bool expectZeroed = resetOc || req.resetOcBeforeApply ||
                    (replacesProfile && winLegacy) ||
                    (priorOwned && lowCi >= priorState->gpuOffsetExcludeLow) ||
                    (priorState && priorState->active && priorState->hasCurvePoint[lowCi]);
                if (expectZeroed) {
                    if (std::abs(lowOff) > offsetTol) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref mismatch exclude-low leaked onto ci=%d: offset=%d MHz (exclude=%d)",
                                      lowCi, lowOff, req.gpuOffsetExcludeLowCount);
                        out.fail(20557, buf, ctx);
                        return false;
                    }
                } else if (preApplyOffsetsMHz && !(replacesProfile && !(priorState && priorState->active))) {
                    // (A whole profile over an offset nobody owns takes it over: a uniform
                    // one cannot stay on the excluded points alone.)
                    const int preOff = preApplyOffsetsMHz[lowCi];
                    if (std::abs(lowOff - preOff) > offsetTol) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref unowned exclude-low mutated ci=%d: before=%d MHz after=%d MHz (exclude=%d)",
                                      lowCi, preOff, lowOff, req.gpuOffsetExcludeLowCount);
                        out.fail(20557, buf, ctx);
                        return false;
                    }
                }
            }
        }
    }
    // Verify EVERY requested or retained explicit absolute-frequency VF point (Finding B/I).
    if (anyEffectiveExplicit && (req.hasGpuOffset || service_desired_has_curve_point(&req))) {
        for (int ci = 0; ci < upperBoundCi; ++ci) {
            if (!effHasExplicit[ci] || !effExplicitAbs[ci]) continue;
            if (!gpu.on_curve(ci)) continue;
            const unsigned int targetKHz = effExplicitMHz[ci] * 1000u;
            if (liveCurve[ci].freq_kHz + binTolKHz < targetKHz ||
                liveCurve[ci].freq_kHz > targetKHz + binTolKHz) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref explicit VF point mismatch at ci=%d: live=%u kHz target=%u kHz (scalar=%d)",
                              ci, liveCurve[ci].freq_kHz, targetKHz,
                              gpu.active_scalar_gpu_offset_mhz());
                out.fail(20556, buf, ctx);
                return false;
            }
        }
    }
    // Check full FLATTEN tail plateau ceiling for BOTH incoming AND retained locks (Finding A/I).
    // When a graphics Apply runs (req.hasLock || req.hasGpuOffset), enforce the
    // exact target ceiling with zero thermal allowance. On sparse non-graphics
    // Applies (e.g. fan-only), allow only the GPU's positive thermal-boost
    // shift since the lock was written (physical driver behavior as a GPU cools).
    if (effLockMode == LOCK_MODE_FLATTEN && effLockCi >= 0 && effLockMHz > 0 &&
        (req.hasLock || req.hasGpuOffset || (priorHwTrusted && priorState->expectedFlattenActive))) {
        unsigned int thermalShiftKHz = 0u;
        if (!req.hasLock && !req.hasGpuOffset && priorState) {
            const int curBoost = gpu.compute_thermal_boost_shift_khz();
            if (curBoost > priorState->lockBoostShiftKHz) {
                thermalShiftKHz = (unsigned int)(curBoost - priorState->lockBoostShiftKHz);
                if (gpu.profile.boostBinStepKHz > 0) {
                    const unsigned int step = gpu.profile.boostBinStepKHz;
                    thermalShiftKHz = ((thermalShiftKHz + step - 1u) / step) * step;
                }
            }
        }
        const unsigned int maxTailKHz = effLockMHz * 1000u + binTolKHz + thermalShiftKHz;
        // A flat tail stands at its clock, not somewhere below it.
        if (req.hasLock && liveCurve[effLockCi].freq_kHz + binTolKHz < effLockMHz * 1000u) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf), "ref flatten tail below target at ci=%d: live=%u kHz, asked %u MHz",
                          effLockCi, liveCurve[effLockCi].freq_kHz, effLockMHz);
            out.fail(20556, buf, ctx);
            return false;
        }
        for (int ci = effLockCi; ci < gpu.profile.pointCount; ++ci) {
            if (liveCurve[ci].freq_kHz > maxTailKHz) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref flatten tail exceeded target at ci=%d: live=%u kHz > max=%u kHz (retained=%d)",
                              ci, liveCurve[ci].freq_kHz, maxTailKHz, retainedLock ? 1 : 0);
                out.fail(20556, buf, ctx);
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
        out.fail(20558, "ref reset mismatch: hardware fans not AUTO after Reset OK", ctx);
        return false;
    }
    if (gpu.pinActive) {
        out.fail(20559, "ref reset mismatch: hard pin still active after Reset OK", ctx);
        return false;
    }
    if (gpu.scalarMemOffsetP0EffMHz != 0 || gpu.scalarMemOffsetGlobalEffMHz != 0) {
        out.fail(20560, "ref reset mismatch: memory offset non-zero after Reset OK", ctx);
        return false;
    }
    if (gpu.profile.powerSupported &&
        gpu.powerLimitMw != gpu.profile.powerDefaultMw) {
        out.fail(20561, "ref reset mismatch: power limit not default after Reset OK", ctx);
        return false;
    }
    if (snap.activeFanMode != FAN_MODE_AUTO) {
        out.fail(20562, "ref reset mismatch: snapshot activeFanMode not AUTO after Reset OK", ctx);
        return false;
    }
    // Verify EVERY populated VF point returned to zero offset after Reset OK.
    for (int ci = 0; ci < gpu.profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
        const int ptOff = ref_effective_gpu_offset_mhz_at(gpu, ci);
        if (ptOff != 0) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref reset mismatch: VF offset at ci=%d is %d MHz after Reset OK",
                          ci, ptOff);
            out.fail(20563, buf, ctx);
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
        ? live[gpu.top_point()].freq_kHz / 1000u : 0u;
    const unsigned int curCappedMHz =
        (gpu.pinActive && gpu.pinMaxMHz > 0 && gpu.pinMaxMHz < curPeakMHz)
            ? gpu.pinMaxMHz : curPeakMHz;
    if (req.hasLock && req.lockMHz > 0) {
        return curCappedMHz > req.lockMHz ? curCappedMHz : req.lockMHz;
    }
    unsigned int stockPeakMHz = curPeakMHz;
    if (gpu.profile.pointCount > 0) {
        const long long s = (long long)gpu.profile.stockBaseKHz[gpu.top_point()] +
                            (long long)gpu.compute_thermal_boost_shift_khz();
        stockPeakMHz = s > 0 ? (unsigned int)(s / 1000LL) : 0u;
    }
    const int upMHz = (req.hasGpuOffset && req.gpuOffsetMHz > 0) ? req.gpuOffsetMHz : 0;
    const unsigned int targetPeak = stockPeakMHz + (unsigned int)upMHz;
    return curCappedMHz > targetPeak ? curCappedMHz : targetPeak;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_REFERENCE_MODEL_H
