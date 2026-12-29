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
    bool expectedPinActive = false;
    unsigned int expectedPinMaxMHz = 0;
    bool hasCurvePoint[VF_NUM_POINTS] = {};
    unsigned int curvePointMHz[VF_NUM_POINTS] = {};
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
        out.fail(15567, buf, ctx);
        return false;
    }
    if (s.graphicsOpsAttempted >= 10 && s.graphicsOpsAccepted * 2 < s.graphicsOpsAttempted) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "ref graphics acceptance rate too low: gfx=%d/%d",
                      s.graphicsOpsAccepted, s.graphicsOpsAttempted);
        out.fail(15567, buf, ctx);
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
                                     bool resetOc) {
    ++m.validOpsAccepted;
    if (replaceIntent) {
        const int att = m.validOpsAttempted;
        const int acc = m.validOpsAccepted;
        m = RefDomainState{};
        m.validOpsAttempted = att;
        m.validOpsAccepted = acc;
    }
    if (resetOc) {
        m.hasGpuOffset = false; m.gpuOffsetMHz = 0; m.gpuOffsetExcludeLow = 0;
        m.scalarGpuExpectedMHz = 0; m.vfGpuExpectedMHz = 0;
        m.hasLock = false; m.lockMode = LOCK_MODE_NONE; m.lockCi = -1; m.lockMHz = 0;
        m.expectedPinActive = false; m.expectedPinMaxMHz = 0;
        std::memset(m.hasCurvePoint, 0, sizeof(m.hasCurvePoint));
        std::memset(m.curvePointMHz, 0, sizeof(m.curvePointMHz));
    }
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
        const bool inVf = !gpu.profile.separateNvmlGraphicsScalar ||
                          req.gpuOffsetExcludeLowCount > 0 || req.hasLock;
        m.scalarGpuExpectedMHz = inVf ? 0 : req.gpuOffsetMHz;
        m.vfGpuExpectedMHz = inVf ? req.gpuOffsetMHz : 0;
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
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (req.hasCurvePoint[ci]) {
            m.hasCurvePoint[ci] = true;
            m.curvePointMHz[ci] = req.curvePointMHz[ci];
        }
    }
    if (req.hasLock) {
        m.hasLock = (req.lockMode != LOCK_MODE_NONE);
        m.lockMode = req.lockMode;
        m.lockCi = req.lockCi;
        m.lockMHz = req.lockMHz;
        m.expectedPinActive = (req.lockMode == LOCK_MODE_HARD && gpu.profile.supportsHardPin);
        m.expectedPinMaxMHz = m.expectedPinActive ? req.lockMHz : 0u;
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
            out.fail(15564, buf, ctx);
            return false;
        }
    }
    if (!m.hasGpuOffset && internalHasActive && internalActive.hasGpuOffset) {
        out.fail(15565, "ref model violation: rolled-back/absent GPU offset resurrected in activeDesired", ctx);
        return false;
    }
    if (!m.hasPowerLimit && internalHasActive && internalActive.hasPowerLimit) {
        out.fail(15566, "ref model violation: rolled-back/absent power limit resurrected in activeDesired", ctx);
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
        out.fail(15567, buf, ctx);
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
        out.fail(15568, buf, ctx);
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

// Verify hardware registers independently after an Apply returned OK.
inline bool ref_verify_successful_apply(const VirtualGpuDevice& gpu,
                                        const DesiredSettings& req,
                                        const ServiceSnapshot& snap,
                                        const char* ctx,
                                        SimViolation& out,
                                        const RefDomainState* priorState = nullptr,
                                        const int* preApplyOffsetsMHz = nullptr,
                                        bool resetOc = false) {
    const RefApplyExpectation exp = ref_compute_expectation(gpu, req, priorState);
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
            if (snap.activeFanMode != FAN_MODE_FIXED) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref mismatch fan FIXED: snapMode=%d expected=%d",
                              snap.activeFanMode, FAN_MODE_FIXED);
                out.fail(15554, buf, ctx);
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
                    out.fail(15554, buf, ctx);
                    return false;
                }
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
    if (exp.checkGpuOff) {
        const int binTol = (int)(gpu.profile.boostBinStepKHz / 1000u) + 5;
        const bool preservedFlatten = priorState && !resetOc && !req.resetOcBeforeApply &&
            req.applicationScope == DESIRED_SCOPE_LEGACY &&
            priorState->hasLock &&
            (priorState->lockMode == LOCK_MODE_FLATTEN || priorState->lockMode == LOCK_MODE_HARD) &&
            priorState->lockCi >= 0;
        const int upperBoundCi = preservedFlatten && priorState->lockCi < gpu.profile.pointCount
            ? priorState->lockCi : gpu.profile.pointCount;
        // Sample low, mid, and high active points (not just a single point).
        const int startActive = req.gpuOffsetExcludeLowCount > 0 ? req.gpuOffsetExcludeLowCount : 12;
        if (startActive < upperBoundCi) {
            const int samplePts[3] = {
                startActive,
                startActive + (upperBoundCi - startActive) / 2,
                upperBoundCi - 1
            };
            for (int si = 0; si < 3; ++si) {
                const int ci = samplePts[si];
                if (ci < 0 || ci >= gpu.profile.pointCount || ci >= upperBoundCi) continue;
                if (gpu.profile.stockBaseKHz[ci] == 0) continue;
                if (req.hasCurvePoint[ci] || (priorState && priorState->hasCurvePoint[ci])) continue;
                const int actualOff = ref_effective_gpu_offset_mhz_at(gpu, ci);
                if (actualOff < exp.expectedGpuOffMHz - binTol ||
                    actualOff > exp.expectedGpuOffMHz + binTol) {
                    char buf[256] = {};
                    std::snprintf(buf, sizeof(buf),
                                  "ref mismatch gpu offset at ci=%d: actual=%d MHz expected=%d MHz (scalar=%d tol=%d)",
                                  ci, actualOff, exp.expectedGpuOffMHz,
                                  gpu.active_scalar_gpu_offset_mhz(), binTol);
                    out.fail(15556, buf, ctx);
                    return false;
                }
            }
        }
        // On split scalar/VF backends, a uniform scalar request (ANY sign:
        // positive, zero, or negative) replacing an owned/non-explicit curve
        // must leave ZERO residual VF delta across every populated editable
        // point outside any preserved FLATTEN tail or explicit curve point.
        if (gpu.profile.separateNvmlGraphicsScalar &&
            req.gpuOffsetExcludeLowCount == 0 && gpu.profile.pointCount > 4) {
            const bool canVerifyFullClear = resetOc || req.resetOcBeforeApply ||
                (priorState && priorState->active) ||
                req.gpuOffsetMHz > 0;
            if (canVerifyFullClear) {
                for (int ci = 0; ci < upperBoundCi; ++ci) {
                    if (gpu.profile.stockBaseKHz[ci] == 0) continue;
                    if (req.hasCurvePoint[ci]) continue;
                    if (priorState && priorState->hasCurvePoint[ci] &&
                        req.applicationScope != DESIRED_SCOPE_REPLACE_PROFILE) continue;
                    const int vfKHz = vf_graphics_offset_khz(
                        gpu.profile.backend, gpu.rawControlDelta[ci]);
                    // When priorState is absent and incoming scalar > 0, forbid any positive residual.
                    const bool badResidual = (resetOc || req.resetOcBeforeApply ||
                        (priorState && priorState->active))
                        ? (vfKHz != 0)
                        : (vfKHz > 0);
                    if (badResidual) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref split-backend stacking: scalar=%d MHz left %+d kHz VF delta at ci=%d",
                                      gpu.active_scalar_gpu_offset_mhz(), vfKHz, ci);
                        out.fail(15556, buf, ctx);
                        return false;
                    }
                }
            }
        }
        // Verify excluded prefix points according to ownership contract (Finding F):
        // - With resetOc OR trusted prior owned intent: excluded points must be 0 MHz
        //   (unless owned by a preserved explicit curve point or FLATTEN tail).
        // - Without resetOc AND without trusted prior intent (e.g. post-crash restart):
        //   excluded points must remain untouched at preApplyOffsetsMHz (unowned/external).
        if (req.gpuOffsetExcludeLowCount > 0 &&
            req.gpuOffsetExcludeLowCount < gpu.profile.pointCount) {
            // When priorState->active is true (including Linux stateUncertain
            // after a persistence-only failure that retained activeDesired),
            // the backend still owns priorState->hasGpuOffset and clears
            // newly excluded points. Only lost ownership (priorState->active
            // == false, e.g. post-crash restart) leaves them unowned.
            const bool priorOwned = priorState && priorState->active &&
                priorState->hasGpuOffset;
            for (int lowCi = 0; lowCi < req.gpuOffsetExcludeLowCount; ++lowCi) {
                if (lowCi >= upperBoundCi) break;
                if (gpu.profile.stockBaseKHz[lowCi] == 0) continue;
                if (req.hasCurvePoint[lowCi] || (priorState && priorState->hasCurvePoint[lowCi])) continue;
                const int lowOff = ref_effective_gpu_offset_mhz_at(gpu, lowCi);
                // Only points at or above the previously owned exclude-low
                // cutoff were written by priorState; lower points may carry
                // unowned/pre-crash offsets and must stay at preApplyOffsetsMHz.
                const bool expectZeroed = resetOc || req.resetOcBeforeApply ||
                    (priorOwned && lowCi >= priorState->gpuOffsetExcludeLow);
                if (expectZeroed) {
                    if (lowOff > binTol || lowOff < -binTol) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref mismatch exclude-low leaked onto ci=%d: offset=%d MHz (exclude=%d)",
                                      lowCi, lowOff, req.gpuOffsetExcludeLowCount);
                        out.fail(15557, buf, ctx);
                        return false;
                    }
                } else if (preApplyOffsetsMHz) {
                    const int preOff = preApplyOffsetsMHz[lowCi];
                    if (lowOff < preOff - binTol || lowOff > preOff + binTol) {
                        char buf[256] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "ref unowned exclude-low mutated ci=%d: before=%d MHz after=%d MHz (exclude=%d)",
                                      lowCi, preOff, lowOff, req.gpuOffsetExcludeLowCount);
                        out.fail(15557, buf, ctx);
                        return false;
                    }
                }
            }
        }
    }
    // Check full FLATTEN tail plateau ceiling when a FLATTEN lock is active.
    if (req.hasLock && req.lockMode == LOCK_MODE_FLATTEN &&
        req.lockCi >= 0 && req.lockMHz > 0) {
        VFCurvePoint live[VF_NUM_POINTS]{};
        gpu.evaluate_live_curve(live, nullptr, nullptr);
        const unsigned int binTolKHz = gpu.profile.boostBinStepKHz + 5000u;
        const unsigned int maxTailKHz = req.lockMHz * 1000u + binTolKHz;
        for (int ci = req.lockCi; ci < gpu.profile.pointCount; ++ci) {
            if (live[ci].freq_kHz > maxTailKHz) {
                char buf[256] = {};
                std::snprintf(buf, sizeof(buf),
                              "ref flatten tail exceeded target at ci=%d: live=%u kHz > max=%u kHz",
                              ci, live[ci].freq_kHz, maxTailKHz);
                out.fail(15556, buf, ctx);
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
    // Verify EVERY populated VF point returned to zero offset after Reset OK.
    for (int ci = 0; ci < gpu.profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
        const int ptOff = ref_effective_gpu_offset_mhz_at(gpu, ci);
        if (ptOff != 0) {
            char buf[256] = {};
            std::snprintf(buf, sizeof(buf),
                          "ref reset mismatch: VF offset at ci=%d is %d MHz after Reset OK",
                          ci, ptOff);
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
