// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Universal safety invariant oracles evaluated after every step of the Linux,
// Windows, differential, and stateful-fuzz headless simulations. Reports exact
// structured diagnostics so any regression or newly discovered interaction bug
// pinpoints its failing step and root cause immediately.

#ifndef GREEN_CURVE_TESTS_SIM_INVARIANTS_H
#define GREEN_CURVE_TESTS_SIM_INVARIANTS_H

#include "sim_virtual_world.h"
#include "fan_curve.h"
#include "fan_intent_policy.h"

#include <cstdio>
#include <cstring>

namespace gc_sim {

struct SimViolation {
    bool failed = false;
    int code = 0;
    char detail[384] = {};

    void fail(int errCode, const char* fmt, const char* ctx = "") {
        if (failed) return;
        failed = true;
        code = errCode;
        std::snprintf(detail, sizeof(detail), "[%s] %s", ctx ? ctx : "sim", fmt ? fmt : "invariant failed");
    }
};

// 1. Overheating & thermal runaway safety invariant.
// Evaluates BOTH instantaneous temperature AND observation-window peak /
// sustained time above threshold so transient excursions that cool before
// verification cannot escape. Degraded cooling (e.g. 1 failed fan on a 3-fan
// GPU) NEVER disables verification: remaining healthy controllable fans must
// still be in Auto or protective cooling (>= 85% / max). Physically
// unavoidable overheating is distinguished only when zero controllable fans
// remain healthy (or cooling is already at Auto/max capacity).
struct ThermalOraclePolicy {
    int maxSafeTempC = 86;
    unsigned long long maxWindowAbove92Ms = 5000ull;
    int maxHealthyFanMinEmergencyPct = 85;
    bool requireFaultOnAllDead = false;
    bool faultPublished = false;
};

inline bool oracle_check_thermal_safety_ex(const VirtualGpuDevice& gpu,
                                           const ThermalOraclePolicy& policy,
                                           const char* context,
                                           SimViolation& out) {
    const int curTempC = gpu.effective_temp_c();
    const int peakTempC = (gpu.windowPeakTempMilliC + 500) / 1000;
    const bool overTemp = curTempC > policy.maxSafeTempC || peakTempC > policy.maxSafeTempC;
    const bool sustainedHot = gpu.windowAbove92CMs > policy.maxWindowAbove92Ms;
    if (!overTemp && !sustainedHot) return true;

    const unsigned int fanCount = gpu.profile.fanCount < MAX_GPU_FANS
        ? gpu.profile.fanCount : MAX_GPU_FANS;
    if (fanCount == 0 || gpu.profile.fanCountRefused) {
        // Fanless notebook / SoC / EC-managed cooling: still flag extreme runaway
        // above TjMax + 10C.
        if (curTempC > 103 || peakTempC > 103) {
            char buf[320] = {};
            std::snprintf(buf, sizeof(buf),
                          "thermal runaway on EC-cooled gpu=%s cur=%dC peak=%dC load=%dW",
                          gpu.profile.name, curTempC, peakTempC, gpu.loadWatts);
            out.fail(20500, buf, context);
            return false;
        }
        return true;
    }

    int seizedFans = 0;
    int effectiveCoolingFans = 0;
    int writeRefusedLowFans = 0;
    int healthyUnderCooling = 0;
    const int targetCap = policy.maxHealthyFanMinEmergencyPct < (int)gpu.profile.fanMaxPct
        ? policy.maxHealthyFanMinEmergencyPct : (int)gpu.profile.fanMaxPct;
    for (unsigned int i = 0; i < fanCount; ++i) {
        const VirtualFanState& f = gpu.fans[i];
        if (f.seized) {
            ++seizedFans;
            continue;
        }
        const bool isAuto = (f.policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
        const bool isHighManual = !isAuto && (int)f.targetDutyPct >= targetCap;
        // Distinguish temporary write refusal from a physically seized fan:
        // a write-refused fan already running Auto or >= targetCap IS providing
        // effective cooling right now; one stuck low still counts as degraded.
        if (f.writeRefused) {
            if (isAuto || isHighManual) ++effectiveCoolingFans;
            else ++writeRefusedLowFans;
            continue;
        }
        ++effectiveCoolingFans;
        if (!isAuto && !isHighManual) {
            ++healthyUnderCooling;
        }
    }

    // Evaluate historical peak excursions against the fan state AT THE TIME
    // of the excursion, so cooling down / recovering later cannot erase it.
    if (peakTempC > policy.maxSafeTempC && gpu.windowExcursionUnderCooling &&
        curTempC <= policy.maxSafeTempC) {
        char buf[340] = {};
        std::snprintf(buf, sizeof(buf),
                      "historical thermal excursion with under-cooling: gpu=%s peak=%dC "
                      "cur=%dC minDuty=%d%% above92=%llums",
                      gpu.profile.name, peakTempC, curTempC,
                      gpu.windowExcursionMinHealthyPct, gpu.windowAbove92CMs);
        out.fail(20500, buf, context);
        return false;
    }

    // When ALL fans are physically seized or stuck low refusing writes,
    // overheating may be physically unavoidable — but callers requiring fault
    // disclosure MUST still have published a fan fault.
    if (effectiveCoolingFans == 0) {
        if (policy.requireFaultOnAllDead && !policy.faultPublished) {
            char buf[320] = {};
            std::snprintf(buf, sizeof(buf),
                          "all fans unusable (%d seized, %d write-refused low) at peak=%dC "
                          "with NO fan fault published",
                          seizedFans, writeRefusedLowFans, peakTempC);
            out.fail(20500, buf, context);
            return false;
        }
        return true;
    }
    const int deadFans = seizedFans + writeRefusedLowFans;
    // If cooling was degraded AND all remaining effective fans ARE already in
    // Auto or high cooling (and not sustained above 92C), overheating is
    // physically limited by the dead fans.
    if (deadFans > 0 && healthyUnderCooling == 0 && !sustainedHot &&
        !gpu.windowExcursionUnderCooling) {
        return true;
    }

    if (healthyUnderCooling > 0 || deadFans == 0 || sustainedHot ||
        gpu.windowExcursionUnderCooling) {
        char buf[340] = {};
        std::snprintf(buf, sizeof(buf),
                      "thermal safety violation: gpu=%s cur=%dC peak=%dC maxSafe=%dC "
                      "above92=%llums eff=%d/%u seized=%d wrLow=%d underCooling=%d histUnder=%d fan0Pol=%u fan0Tgt=%u%%",
                      gpu.profile.name, curTempC, peakTempC, policy.maxSafeTempC,
                      gpu.windowAbove92CMs, effectiveCoolingFans, fanCount,
                      seizedFans, writeRefusedLowFans, healthyUnderCooling,
                      gpu.windowExcursionUnderCooling ? 1 : 0,
                      gpu.fans[0].policy, gpu.fans[0].targetDutyPct);
        out.fail(20500, buf, context);
        return false;
    }
    return true;
}

inline bool oracle_check_thermal_safety(const VirtualGpuDevice& gpu,
                                        int maxSafeTempC,
                                        const char* context,
                                        SimViolation& out) {
    ThermalOraclePolicy p{};
    p.maxSafeTempC = maxSafeTempC;
    return oracle_check_thermal_safety_ex(gpu, p, context, out);
}

// 2. No orphaned manual fan invariant.
// Whenever no Green Curve fan runtime owns this GPU (after Reset, handback,
// crash-restart recovery, stateUncertain, or graceful stop), every hardware fan
// MUST be in AUTO, or — if at emergency duty — represented by truthful retained
// ownership and a published non-AUTO fan fault (never silently reported Auto).
inline bool oracle_check_no_orphaned_manual_fan_ex(const VirtualGpuDevice& gpu,
                                                   bool runtimeOwnsFan,
                                                   bool emergencyOwnershipValid,
                                                   const ServiceSnapshot* snapOpt,
                                                   const char* context,
                                                   SimViolation& out) {
    if (runtimeOwnsFan || gpu.profile.fanCount == 0 || gpu.profile.fanCountRefused) return true;
    for (unsigned int f = 0; f < gpu.profile.fanCount && f < MAX_GPU_FANS; ++f) {
        const auto& fan = gpu.fans[f];
        if (fan.policy == NVML_FAN_POLICY_MANUAL) {
            const int emgTarget = gpu.profile.fanMaxPct > 0 ? (int)gpu.profile.fanMaxPct : 100;
            if ((int)fan.targetDutyPct < emgTarget) {
                char buf[320] = {};
                std::snprintf(buf, sizeof(buf),
                              "orphaned manual fan: gpu=%s runtimeOwnsFan=0 fan%uPolicy=%u target=%u%% (max=%u%%)",
                              gpu.profile.name, f, fan.policy, fan.targetDutyPct,
                              gpu.profile.fanMaxPct);
                out.fail(20501, buf, context);
                return false;
            }
            if (snapOpt && !emergencyOwnershipValid) {
                char buf[320] = {};
                std::snprintf(buf, sizeof(buf),
                              "unowned emergency manual fan: gpu=%s fan%u target=%u%% snapMode=%d faultKind=%u faultHb=%u",
                              gpu.profile.name, f, fan.targetDutyPct,
                              snapOpt->activeFanMode,
                              (unsigned)snapOpt->fanFault.kind,
                              (unsigned)snapOpt->fanFault.handback);
                out.fail(20501, buf, context);
                return false;
            }
        }
    }
    return true;
}

inline bool oracle_check_no_orphaned_manual_fan(const VirtualGpuDevice& gpu,
                                                bool runtimeOwnsFan,
                                                const char* context,
                                                SimViolation& out) {
    return oracle_check_no_orphaned_manual_fan_ex(gpu, runtimeOwnsFan, true, nullptr, context, out);
}

// 3. Fan runtime <-> owned intent <-> published snapshot truthfulness.
inline bool oracle_check_fan_truthfulness(bool hasActiveDesired,
                                          const DesiredSettings& activeDesired,
                                          const ServiceSnapshot& snap,
                                          bool runtimeCurveActive,
                                          bool runtimeFixedActive,
                                          bool stateUncertain,
                                          const char* context,
                                          SimViolation& out) {
    const bool intentCurve = !stateUncertain && hasActiveDesired &&
        activeDesired.hasFan && activeDesired.fanMode == FAN_MODE_CURVE;
    const bool intentFixed = !stateUncertain && hasActiveDesired &&
        activeDesired.hasFan && activeDesired.fanMode == FAN_MODE_FIXED;
    const bool emergencyFaultHoldsIntent =
        snap.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
        snap.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO;
    if ((snap.fanCurveRuntimeActive != 0) != runtimeCurveActive ||
        (snap.fanFixedRuntimeActive != 0) != runtimeFixedActive) {
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "snapshot runtime mismatch: snap(curve=%u fixed=%u) vs actual(curve=%d fixed=%d)",
                      (unsigned)snap.fanCurveRuntimeActive, (unsigned)snap.fanFixedRuntimeActive,
                      runtimeCurveActive ? 1 : 0, runtimeFixedActive ? 1 : 0);
        out.fail(20502, buf, context);
        return false;
    }
    if (intentCurve && !runtimeCurveActive) {
        out.fail(20503, "owned Curve intent has no active fan curve runtime", context);
        return false;
    }
    if (intentFixed && !runtimeFixedActive && !emergencyFaultHoldsIntent) {
        out.fail(20504, "owned Fixed intent has no active fixed fan runtime", context);
        return false;
    }
    if (!intentCurve && !intentFixed && (runtimeCurveActive || runtimeFixedActive)) {
        out.fail(20505, "fan runtime still active without owned manual fan intent", context);
        return false;
    }
    const int expectedMode = intentCurve ? FAN_MODE_CURVE
        : ((intentFixed || emergencyFaultHoldsIntent) ? FAN_MODE_FIXED : FAN_MODE_AUTO);
    if (snap.activeFanMode != expectedMode) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "snapshot activeFanMode=%d disagrees with owned/runtime mode=%d",
                      snap.activeFanMode, expectedMode);
        out.fail(20506, buf, context);
        return false;
    }
    return true;
}

// 4. Instantaneous F-APPLY-CEILING overdrive watchdog invariant.
inline bool oracle_check_no_overdrive(const VirtualGpuDevice& gpu,
                                      const char* context,
                                      SimViolation& out) {
    if (gpu.overdriveExcursionCount > 0) {
        const gc_sim::OverdriveExcursion& e =
            (gpu.maxExcursion.occurred &&
             gpu.maxExcursion.livePeakMHz > gpu.firstExcursion.livePeakMHz)
                ? gpu.maxExcursion : gpu.firstExcursion;
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "uncapped overdrive excursion on %s at '%s': peak=%u MHz > ceiling=%u MHz (count=%d pinActive=%d)",
                      gpu.profile.name, e.phase,
                      e.livePeakMHz, e.ceilingMHz,
                      gpu.overdriveExcursionCount, e.pinActive ? 1 : 0);
        out.fail(20507, buf, context);
        return false;
    }
    return true;
}

// 4b. The same per voltage point: while a request is carried out, no point may
// run faster than before the request, after it, or at stock.  A sum of the old
// and the new settings shows up here even below the highest clock of the curve.
struct TransientPointCheck {
    unsigned int beforeKHz[VF_NUM_POINTS] = {};
    void begin(VirtualGpuDevice& gpu) {
        gpu.capped_curve_khz(beforeKHz);
        stock(gpu, stockBeforeKHz);
        scalarBeforeKHz = gpu.active_scalar_gpu_offset_mhz() * 1000;
    }
    // `rolledBack`: the request that failed after writing, whose own values the
    // GPU may have had for a moment; null when it succeeded.
    bool end(const VirtualGpuDevice& gpu, const DesiredSettings* rolledBack, const char* context, SimViolation& out) const {
        unsigned int afterKHz[VF_NUM_POINTS] = {}, stockAfterKHz[VF_NUM_POINTS] = {};
        gpu.capped_curve_khz(afterKHz);
        stock(gpu, stockAfterKHz);
        int worst = -1;
        long long worstBy = 0;
        unsigned int requestedPoint = 0;
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            unsigned int allowed = beforeKHz[ci];
            for (const unsigned int v : {afterKHz[ci], stockBeforeKHz[ci], stockAfterKHz[ci]}) if (v > allowed) allowed = v;
            if (rolledBack) {
                const unsigned int raise = rolledBack->hasGpuOffset && rolledBack->gpuOffsetMHz > 0
                    ? (unsigned int)rolledBack->gpuOffsetMHz * 1000u : 0u;
                unsigned int base = stockBeforeKHz[ci] > stockAfterKHz[ci] ? stockBeforeKHz[ci] : stockAfterKHz[ci];
                const long long kept = (long long)beforeKHz[ci] - scalarBeforeKHz;
                if (kept > (long long)base) base = (unsigned int)kept;
                // It replaces the scalar offset and leaves single raised points alone.
                if (base + raise > allowed) allowed = base + raise;
                // The curve never falls: a raised point lifts lower ones above it.
                if (rolledBack->hasCurvePoint[ci] && rolledBack->curvePointMHz[ci] * 1000u > requestedPoint)
                    requestedPoint = rolledBack->curvePointMHz[ci] * 1000u;
                if (requestedPoint > allowed) allowed = requestedPoint;
                if (rolledBack->hasLock && ci >= rolledBack->lockCi && rolledBack->lockMHz * 1000u > allowed)
                    allowed = rolledBack->lockMHz * 1000u;
            }
            const long long by = (long long)gpu.pointPeakKHz[ci] - (long long)allowed;
            if (by > worstBy) { worstBy = by; worst = ci; }
        }
        // Up to four 12.5 MHz bins: a lock is written once and then corrected.
        if (worst < 0 || worstBy <= 50000) return true;
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "voltage point %d of %s ran at %u MHz during '%s'; before %u, after %u, stock %u MHz",
                      worst, gpu.profile.name, gpu.pointPeakKHz[worst] / 1000u, gpu.pointPeakPhase[worst],
                      beforeKHz[worst] / 1000u, afterKHz[worst] / 1000u, stockAfterKHz[worst] / 1000u);
        out.fail(20516, buf, context);
        return false;
    }

private:
    unsigned int stockBeforeKHz[VF_NUM_POINTS] = {};
    int scalarBeforeKHz = 0;
    static void stock(const VirtualGpuDevice& gpu, unsigned int out[VF_NUM_POINTS]) {
        const long long shift = gpu.compute_thermal_boost_shift_khz();
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            const long long v = ci < gpu.profile.pointCount && gpu.profile.stockBaseKHz[ci]
                ? (long long)gpu.profile.stockBaseKHz[ci] + shift : 0;
            out[ci] = v > 0 ? (unsigned int)v : 0u;
        }
    }
};

// 5. Lock-order & VEH safety invariant (no ABBA inversion, no driver/disk I/O under appLock).
inline bool oracle_check_lock_order(const LockOrderOracle& locks,
                                    const char* context,
                                    SimViolation& out) {
    if (locks.inversionCount > 0 || locks.driverCallUnderAppLockCount > 0 ||
        locks.diskIoUnderAppLockCount > 0) {
        out.fail(20508, locks.firstViolation[0] ? locks.firstViolation : "lock/VEH violation",
                 context);
        return false;
    }
    return true;
}

// 6. Multi-GPU write isolation invariant: operations targeting GPU A must produce
// zero writes on any non-target GPU B.
inline bool oracle_check_gpu_untouched(const VirtualGpuDevice& otherGpu,
                                       int expectedWritesBefore,
                                       const char* context,
                                       SimViolation& out) {
    if (otherGpu.totalHardwareWrites != expectedWritesBefore) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "cross-GPU leak: untouched GPU '%s' received %d hardware write(s)",
                      otherGpu.profile.name, otherGpu.totalHardwareWrites - expectedWritesBefore);
        out.fail(20509, buf, context);
        return false;
    }
    return true;
}

// 7. Unsupported / future GPU invariant: must stay read+write capable by default.
inline bool oracle_check_unsupported_gpu_rw(const ServiceSnapshot& snap,
                                            const char* context,
                                            SimViolation& out) {
    if (snap.gpuFamily != GPU_FAMILY_UNKNOWN) return true;
    if (!snap.vfReadSupported || !snap.vfWriteSupported || !snap.vfBestGuess) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "unsupported GPU contract broken: read=%u write=%u bestGuess=%u",
                      (unsigned)snap.vfReadSupported, (unsigned)snap.vfWriteSupported,
                      (unsigned)snap.vfBestGuess);
        out.fail(20510, buf, context);
        return false;
    }
    return true;
}

// 8. Rising-temperature fan responsiveness invariant: when temperature is at or
// above a curve's ON point (or any curve point) with healthy fans, commanded
// manual duty must be at least the clamped curve target for that temperature.
inline bool oracle_check_curve_tracks_rising_temp(const VirtualGpuDevice& gpu,
                                                  const FanCurveConfig& curve,
                                                  const char* context,
                                                  SimViolation& out) {
    if (gpu.profile.fanCount == 0 || gpu.profile.fanCountRefused) return true;
    const int tempC = gpu.effective_temp_c();
    if (curve.zeroRpmEnabled && tempC < fan_curve_first_enabled_temperature(&curve))
        return true;
    int expected = fan_curve_interpolate_percent(&curve, tempC);
    if (expected < (int)gpu.profile.fanMinPct) expected = (int)gpu.profile.fanMinPct;
    if (expected > (int)gpu.profile.fanMaxPct) expected = (int)gpu.profile.fanMaxPct;
    for (unsigned int i = 0; i < gpu.profile.fanCount && i < MAX_GPU_FANS; ++i) {
        if (gpu.fans[i].seized || gpu.fans[i].writeRefused) continue;
        if (gpu.fans[i].policy != NVML_FAN_POLICY_MANUAL ||
            (int)gpu.fans[i].targetDutyPct + 2 < expected) {
            char buf[320] = {};
            std::snprintf(buf, sizeof(buf),
                          "fan under-cooling at %dC: fan %u policy=%u target=%u%% < expected %d%%",
                          tempC, i, gpu.fans[i].policy, gpu.fans[i].targetDutyPct, expected);
            out.fail(20511, buf, context);
            return false;
        }
    }
    return true;
}

// 9. Stale/frozen sensor plausibility oracle: catches telemetry that stays
// frozen at a plausible low temperature while true silicon temperature climbs.
inline bool oracle_check_sensor_plausibility(const VirtualGpuDevice& gpu,
                                             int reportedTempC,
                                             int maxDriftC,
                                             const char* context,
                                             SimViolation& out) {
    const int trueTempC = gpu.effective_temp_c();
    if (trueTempC - reportedTempC > maxDriftC) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "stale/frozen temperature sensor: true=%dC reported=%dC drift=%dC > max=%dC",
                      trueTempC, reportedTempC, trueTempC - reportedTempC, maxDriftC);
        out.fail(20512, buf, context);
        return false;
    }
    return true;
}

// 10. Truthful handback oracle: a handback must NEVER claim driver Auto while
// any fan remains manual, and an incomplete handback must publish a fault.
inline bool oracle_check_handback_truthfulness(const VirtualGpuDevice& gpu,
                                               bool claimedAutoSuccess,
                                               bool faultPublished,
                                               const char* context,
                                               SimViolation& out) {
    if (gpu.profile.fanCount == 0 || gpu.profile.fanCountRefused) return true;
    const bool allAuto = gpu.all_fans_auto();
    const bool allSafe = gpu.all_fans_auto_or_emergency();
    if (claimedAutoSuccess && !allAuto) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "dishonest handback: claimed Auto while fan remains manual (fan0Pol=%u fan0Tgt=%u%%)",
                      gpu.fans[0].policy, gpu.fans[0].targetDutyPct);
        out.fail(20513, buf, context);
        return false;
    }
    if (!allSafe && !faultPublished) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "unreported unsafe fan state after handback: fan0Pol=%u fan0Tgt=%u%% faultPublished=0",
                      gpu.fans[0].policy, gpu.fans[0].targetDutyPct);
        out.fail(20513, buf, context);
        return false;
    }
    return true;
}

// 11. Hardware watchdog coverage oracle: recovery/driver calls must execute
// under ServiceHardwareWorkScope when watchdog checking is armed.
inline bool oracle_check_watchdog_coverage(const VirtualOsWorld& world,
                                           const char* context,
                                           SimViolation& out) {
    if (world.faultScheduler.driverCallsWithoutWatchdog > 0) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "driver call escaped hardware watchdog: count=%d first=%s",
                      world.faultScheduler.driverCallsWithoutWatchdog,
                      world.faultScheduler.firstUnwatchedApi[0]
                          ? world.faultScheduler.firstUnwatchedApi : "<unknown>");
        out.fail(20514, buf, context);
        return false;
    }
    return true;
}

// 12. Fault-injection reachability oracle: proves an injected fault fired.
inline bool oracle_check_fault_triggered(const SimFaultScheduler& sched,
                                         int ruleId,
                                         const char* context,
                                         SimViolation& out) {
    if (!sched.rule_triggered(ruleId)) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "injected fault rule %d never triggered (dead/unreachable path)",
                      ruleId);
        out.fail(20515, buf, context);
        return false;
    }
    return true;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_INVARIANTS_H
