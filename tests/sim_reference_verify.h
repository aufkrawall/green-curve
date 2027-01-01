// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The reference model against the simulated hardware after an Apply or a Reset.
// Included by sim_reference_model.h only.
#pragma once

namespace gc_sim {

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

}  // namespace gc_sim
