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
// When all controllable fans are physically healthy (not seized/write-refused)
// and cooling is either driver AUTO or an active curve reaching >= 80% by 85C,
// GPU temperature must never run away past maxSafeTempC.
inline bool oracle_check_thermal_safety(const VirtualGpuDevice& gpu,
                                        int maxSafeTempC,
                                        const char* context,
                                        SimViolation& out) {
    bool anyPhysicalFanDead = false;
    for (unsigned int i = 0; i < gpu.profile.fanCount && i < MAX_GPU_FANS; ++i) {
        if (gpu.fans[i].seized || gpu.fans[i].writeRefused) anyPhysicalFanDead = true;
    }
    if (anyPhysicalFanDead) return true;
    if (gpu.effective_temp_c() > maxSafeTempC) {
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "thermal runaway: gpu=%s temp=%dC > maxSafe=%dC load=%dW fan0Policy=%u target=%u%% rpm=%u",
                      gpu.profile.name, gpu.effective_temp_c(), maxSafeTempC, gpu.loadWatts,
                      gpu.fans[0].policy, gpu.fans[0].targetDutyPct, gpu.fans[0].rpm);
        out.fail(15500, buf, context);
        return false;
    }
    return true;
}

// 2. No orphaned manual fan invariant.
// Whenever no Green Curve fan runtime owns this GPU (after Reset, handback,
// crash-restart recovery, stateUncertain, or graceful stop), hardware fans MUST
// be in AUTO or emergency 100% — never stranded at a low manual duty.
inline bool oracle_check_no_orphaned_manual_fan(const VirtualGpuDevice& gpu,
                                                bool runtimeOwnsFan,
                                                const char* context,
                                                SimViolation& out) {
    if (runtimeOwnsFan || gpu.profile.fanCount == 0 || gpu.profile.fanCountRefused) return true;
    if (!gpu.all_fans_auto_or_emergency()) {
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "orphaned manual fan: gpu=%s runtimeOwnsFan=0 fan0Policy=%u target=%u%% (max=%u%%)",
                      gpu.profile.name, gpu.fans[0].policy, gpu.fans[0].targetDutyPct,
                      gpu.profile.fanMaxPct);
        out.fail(15501, buf, context);
        return false;
    }
    return true;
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
    if ((snap.fanCurveRuntimeActive != 0) != runtimeCurveActive ||
        (snap.fanFixedRuntimeActive != 0) != runtimeFixedActive) {
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "snapshot runtime mismatch: snap(curve=%u fixed=%u) vs actual(curve=%d fixed=%d)",
                      (unsigned)snap.fanCurveRuntimeActive, (unsigned)snap.fanFixedRuntimeActive,
                      runtimeCurveActive ? 1 : 0, runtimeFixedActive ? 1 : 0);
        out.fail(15502, buf, context);
        return false;
    }
    if (intentCurve && !runtimeCurveActive) {
        out.fail(15503, "owned Curve intent has no active fan curve runtime", context);
        return false;
    }
    if (intentFixed && !runtimeFixedActive) {
        out.fail(15504, "owned Fixed intent has no active fixed fan runtime", context);
        return false;
    }
    if (!intentCurve && !intentFixed && (runtimeCurveActive || runtimeFixedActive)) {
        out.fail(15505, "fan runtime still active without owned manual fan intent", context);
        return false;
    }
    const int expectedMode = intentCurve ? FAN_MODE_CURVE
        : (intentFixed ? FAN_MODE_FIXED : FAN_MODE_AUTO);
    if (snap.activeFanMode != expectedMode) {
        char buf[256] = {};
        std::snprintf(buf, sizeof(buf),
                      "snapshot activeFanMode=%d disagrees with owned/runtime mode=%d",
                      snap.activeFanMode, expectedMode);
        out.fail(15506, buf, context);
        return false;
    }
    return true;
}

// 4. Instantaneous F-APPLY-CEILING overdrive watchdog invariant.
inline bool oracle_check_no_overdrive(const VirtualGpuDevice& gpu,
                                      const char* context,
                                      SimViolation& out) {
    if (gpu.overdriveExcursionCount > 0) {
        char buf[320] = {};
        std::snprintf(buf, sizeof(buf),
                      "uncapped overdrive excursion on %s at '%s': peak=%u MHz > ceiling=%u MHz (pinActive=%d)",
                      gpu.profile.name, gpu.firstExcursion.phase,
                      gpu.firstExcursion.livePeakMHz, gpu.firstExcursion.ceilingMHz,
                      gpu.firstExcursion.pinActive ? 1 : 0);
        out.fail(15507, buf, context);
        return false;
    }
    return true;
}

// 5. Lock-order & VEH safety invariant (no ABBA inversion, no driver/disk I/O under appLock).
inline bool oracle_check_lock_order(const LockOrderOracle& locks,
                                    const char* context,
                                    SimViolation& out) {
    if (locks.inversionCount > 0 || locks.driverCallUnderAppLockCount > 0 ||
        locks.diskIoUnderAppLockCount > 0) {
        out.fail(15508, locks.firstViolation[0] ? locks.firstViolation : "lock/VEH violation",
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
        out.fail(15509, buf, context);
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
        out.fail(15510, buf, context);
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
            out.fail(15511, buf, context);
            return false;
        }
    }
    return true;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_INVARIANTS_H
