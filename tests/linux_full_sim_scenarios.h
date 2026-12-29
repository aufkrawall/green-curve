// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// End-to-end Linux headless simulation scenarios (assertion codes 15600-15699)
// driving the real linux_daemon.cpp + linux_backend.cpp + linux_fan_runtime.h
// across all GPU generations, thermal/fan safety, hot/cold boots, standby,
// crash handback, multi-GPU isolation, multi-user fairness, and seeded
// randomized state-space exploration.

#ifndef GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_H
#define GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_H

#if !defined(_WIN32)

#include "linux_full_sim_harness.h"
#include "desired_active_intent_match.h"
#include "intent_readback_status.h"
#include "sim_reference_model.h"

#include <cstdio>
#include <cstdlib>
#include <memory>

namespace linux_sim {

inline DesiredSettings make_base_desired() {
    DesiredSettings d{};
    d.lockCi = -1;
    d.powerLimitPct = POWER_LIMIT_DEFAULT_PCT;
    return d;
}

inline FanCurveConfig make_safe_fan_curve(bool zeroRpm = false, int hystC = 4, int zeroGapC = 8) {
    FanCurveConfig c{};
    fan_curve_set_default(&c);
    c.points[0] = {1, 45, 35};
    c.points[1] = {1, 58, 55};
    c.points[2] = {1, 70, 75};
    c.points[3] = {1, 80, 92};
    c.points[4] = {1, 88, 100};
    c.pollIntervalMs = 1000;
    c.hysteresisC = hystC;
    c.zeroRpmEnabled = zeroRpm ? 1 : 0;
    c.zeroRpmHysteresisC = (gc_u8)zeroGapC;
    fan_curve_normalize(&c);
    return c;
}

// ---------------------------------------------------------------------------
// Suite 1: All GPU generations x OC/UV/VF curve shapes x F-APPLY-CEILING
// ---------------------------------------------------------------------------
inline int run_suite_generations_and_vf_shapes(SimDaemonHost& host) {
    const gc_sim::SimGpuProfile profiles[] = {
        gc_sim::make_pascal_gp102_profile(1),
        gc_sim::make_turing_tu102_profile(2),
        gc_sim::make_ampere_ga102_profile(3),
        gc_sim::make_lovelace_ad102_profile(4),
        gc_sim::make_blackwell_gb205_profile(5),
        gc_sim::make_unsupported_future_profile(6),
    };
    for (size_t idx = 0; idx < sizeof(profiles) / sizeof(profiles[0]); ++idx) {
        host.reset_all();
        host.world.add_gpu(profiles[idx], 50, 25);
        if (!host.start_daemon()) return 15600;

        ServiceResponse snap0 = host.get_snapshot();
        if (snap0.status != SERVICE_STATUS_OK || !snap0.snapshot.loaded) return 15601;

        gc_sim::SimViolation v{};
        if (!host.verify_oracles(0, 86, "gen-init", v)) {
            std::fprintf(stderr, "linux sim fail: %s\n", v.detail);
            return v.code;
        }

        // Put GPU under 99% gaming load with overdrive monitor armed.
        host.world.gpus[0].set_workload(240, 99, 80);
        const int anchorCi = profiles[idx].family == GPU_FAMILY_PASCAL ? 35 : 55;
        const unsigned int anchorStockMHz = snap0.snapshot.curve[anchorCi].freq_kHz / 1000u;
        const unsigned int targetFlatMHz = anchorStockMHz + 60u;

        // 1A. Flatten tail + Global GPU offset + Exclude first N points + Mem OC + Power + Curve fan.
        DesiredSettings d1 = make_base_desired();
        d1.hasGpuOffset = 1;
        d1.gpuOffsetMHz = 75;
        d1.gpuOffsetExcludeLowCount = profiles[idx].family == GPU_FAMILY_PASCAL ? 15 : 25;
        d1.hasMemOffset = 1;
        d1.memOffsetMHz = 250; // display MHz -> 500 effective MHz
        d1.hasPowerLimit = 1;
        d1.powerLimitPct = 110;
        d1.hasLock = 1;
        d1.lockMode = LOCK_MODE_FLATTEN;
        d1.lockCi = anchorCi;
        d1.lockMHz = targetFlatMHz;
        d1.hasFan = 1;
        d1.fanMode = FAN_MODE_CURVE;
        d1.fanCurve = make_safe_fan_curve(false, 4, 8);
        if (profiles[idx].supportsXbarV2) {
            d1.hasXbarOffsetKhz = 1;
            d1.xbarOffsetKhz = 45000;
            d1.hasSysClkOffsetKhz = 1;
            d1.sysClkOffsetKhz = 30000;
            d1.hasVideoClkOffsetKhz = 1;
            d1.videoClkOffsetKhz = 60000;
        }
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz =
            snap0.snapshot.curve[profiles[idx].pointCount - 1].freq_kHz / 1000u;
        ServiceResponse r1 = host.apply(d1, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        if (r1.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "linux sim gen %zu flatten+offset failed: %s\n", idx, r1.message);
            return 15602;
        }
        // Verify memory offset landed as 2x effective MHz on hardware.
        if (host.world.gpus[0].scalarMemOffsetP0EffMHz != 500) return 15603;
        if (profiles[idx].supportsXbarV2 &&
            (host.world.gpus[0].xbarOffsetKhz != 45000 ||
             host.world.gpus[0].sysClkOffsetKhz != 30000 ||
             host.world.gpus[0].videoClkOffsetKhz != 60000))
            return 15604;
        if (!host.verify_oracles(0, 86, "gen-flatten-apply", v)) {
            std::fprintf(stderr, "linux sim fail: %s\n", v.detail);
            return v.code;
        }

        // 1B. Apply-on-top-of-apply: switch from Flatten -> Hard Pin (on Volta+) or second Flatten
        // while still under 99% gaming load! F-APPLY-CEILING must hold throughout.
        host.world.gpus[0].safeTransitionCeilingMHz = targetFlatMHz + 45u;
        DesiredSettings d2 = make_base_desired();
        d2.hasGpuOffset = 1;
        d2.gpuOffsetMHz = 90;
        d2.hasLock = 1;
        d2.lockCi = anchorCi;
        d2.lockMHz = targetFlatMHz + 30u;
        d2.lockMode = profiles[idx].supportsHardPin ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
        d2.hasFan = 1;
        d2.fanMode = FAN_MODE_CURVE;
        d2.fanCurve = make_safe_fan_curve(false, 4, 8);
        ServiceResponse r2 = host.apply(d2, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        if (r2.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "linux sim gen %zu transition2 failed: %s\n", idx, r2.message);
            return 15605;
        }
        if (profiles[idx].supportsHardPin &&
            (!host.world.gpus[0].pinActive || host.world.gpus[0].pinMaxMHz != d2.lockMHz))
            return 15606;
        if (!host.verify_oracles(0, 86, "gen-transition2", v)) {
            std::fprintf(stderr, "linux sim fail: %s\n", v.detail);
            return v.code;
        }

        // 1C. Reset to stock: releases clocks, lock, and fan cleanly.
        host.world.gpus[0].monitorOverdrive = false;
        ServiceResponse rReset = host.reset_gpu();
        if (rReset.status != SERVICE_STATUS_OK) return 15607;
        if (!host.world.gpus[0].all_fans_auto() || host.world.gpus[0].pinActive ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 0)
            return 15608;
        if (!host.verify_oracles(0, 86, "gen-reset", v)) return v.code;
        host.stop_daemon(true);
    }

    // 1D. Ampere memory-wipes-VF preservation: memory-only Apply preserves
    // active VF curve points cleanly without leaving them zeroed.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(3), 50, 25);
        host.world.gpus[0].memoryWipesVfTable = true;
        if (!host.start_daemon()) return 15609;
        ServiceResponse snap0 = host.get_snapshot();
        DesiredSettings curveReq = make_base_desired();
        curveReq.hasGpuOffset = 1;
        curveReq.gpuOffsetMHz = 60;
        curveReq.gpuOffsetExcludeLowCount = 20;
        curveReq.hasLock = 1;
        curveReq.lockMode = LOCK_MODE_FLATTEN;
        curveReq.lockCi = 60;
        curveReq.lockMHz = snap0.snapshot.curve[60].freq_kHz / 1000u + 60u;
        if (host.apply(curveReq, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 15610;
        const int savedAnchorRaw = host.world.gpus[0].rawControlDelta[60];
        DesiredSettings memOnly = make_base_desired();
        memOnly.hasMemOffset = 1;
        memOnly.memOffsetMHz = 400;
        if (host.apply(memOnly, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK)
            return 15611;
        if (host.world.gpus[0].scalarMemOffsetP0EffMHz != 800 ||
            host.world.gpus[0].rawControlDelta[60] != savedAnchorRaw)
            return 15612;
        host.stop_daemon(true);
    }

    // 1E. Fanless notebook: Auto + OC succeeds with 0 fan writes; Fixed/Curve
    // refused pre-write with 0 hardware writes; Reset succeeds cleanly.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_fanless_notebook_profile(1), 50, 25);
        if (!host.start_daemon()) return 15613;
        DesiredSettings nbAuto = make_base_desired();
        nbAuto.hasGpuOffset = 1;
        nbAuto.gpuOffsetMHz = 75;
        nbAuto.hasFan = 1;
        nbAuto.fanAuto = 1;
        nbAuto.fanMode = FAN_MODE_AUTO;
        if (host.apply(nbAuto, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 15614;
        if (host.world.gpus[0].fanWriteCount != 0) return 15615;

        const int writesBefore = host.world.gpus[0].totalHardwareWrites;
        DesiredSettings nbCurve = nbAuto;
        nbCurve.fanAuto = 0;
        nbCurve.fanMode = FAN_MODE_CURVE;
        nbCurve.fanCurve = make_safe_fan_curve(false);
        if (host.apply(nbCurve, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK)
            return 15616;
        if (host.world.gpus[0].totalHardwareWrites != writesBefore) return 15617;
        if (host.reset_gpu().status != SERVICE_STATUS_OK) return 15618;
        host.stop_daemon(true);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Suite 2: Closed-loop thermal & fan overheating prevention (Linux)
// ---------------------------------------------------------------------------
inline int run_suite_thermal_and_fans(SimDaemonHost& host) {
    gc_sim::SimViolation v{};

    // 2A. Gaming thermal ramp + cooldown under curve with hysteresis + zero-RPM.
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 30, 24);
    if (!host.start_daemon()) return 15620;

    DesiredSettings curveZero = make_base_desired();
    curveZero.hasFan = 1;
    curveZero.fanMode = FAN_MODE_CURVE;
    curveZero.fanCurve = make_safe_fan_curve(true, 4, 8); // ON=45C, OFF=37C
    if (host.apply(curveZero).status != SERVICE_STATUS_OK) return 15621;

    // Idle cold at 30C: must stay driver AUTO (zero-RPM stopped, 0 RPM) with NO false stall over 45s.
    host.world.gpus[0].set_workload(15, 2, 4);
    host.step_time(45000);
    if (!host.world.gpus[0].all_fans_auto() || host.ctl.stateUncertain ||
        host.ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE)
        return 15622;
    if (!host.verify_oracles(0, 84, "zero-rpm-idle", v)) return v.code;

    // Sudden 250W gaming load: temp rises past 45C ON threshold -> takes manual control,
    // ramps smoothly with curve, NEVER overheats over 120 seconds!
    host.world.gpus[0].set_workload(250, 99, 85);
    for (int i = 0; i < 60; ++i) {
        host.step_time(2000);
        if (!host.verify_oracles(0, 84, "curve-gaming-ramp", v)) {
            std::fprintf(stderr, "linux thermal fail: %s\n", v.detail);
            return v.code;
        }
        if (host.world.gpus[0].effective_temp_c() >= 55) {
            if (!gc_sim::oracle_check_curve_tracks_rising_temp(
                    host.world.gpus[0], curveZero.fanCurve, "curve-tracks-load", v)) {
                std::fprintf(stderr, "linux curve tracking fail: %s\n", v.detail);
                return v.code;
            }
        }
    }
    if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL ||
        host.world.gpus[0].fans[0].targetDutyPct < 65)
        return 15623;

    // Load drops back to idle: cools smoothly past OFF (37C) -> returns to driver AUTO.
    host.world.gpus[0].set_workload(15, 2, 4);
    host.step_time(180000);
    if (!host.world.gpus[0].all_fans_auto() || host.ctl.stateUncertain)
        return 15624;

    // 2B. Fixed fan maintenance: external tool overrides fan to AUTO/30% under load ->
    // 5s maintenance loop detects & re-asserts 70% before GPU overheats!
    DesiredSettings fixedReq = make_base_desired();
    fixedReq.hasFan = 1;
    fixedReq.fanMode = FAN_MODE_FIXED;
    fixedReq.fanPercent = 70;
    if (host.apply(fixedReq).status != SERVICE_STATUS_OK) return 15625;
    host.world.gpus[0].set_workload(240, 98, 80);
    host.step_time(6000);
    // External tool tampers with fan policy to AUTO.
    host.world.gpus[0].fans[0].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    host.world.gpus[0].fans[1].policy = NVML_FAN_POLICY_MANUAL;
    host.world.gpus[0].fans[1].targetDutyPct = 30;
    host.step_time(7000);
    if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL ||
        host.world.gpus[0].fans[0].targetDutyPct != 70 ||
        host.world.gpus[0].fans[1].targetDutyPct != 70)
        return 15626;
    if (!host.verify_oracles(0, 84, "fixed-reassert", v)) return v.code;

    // 2C. Profile switch chain: Curve A -> Curve B -> OC-only legacy Apply ->
    // Scoped replacement Apply -> Auto -> Reset (fan never silently dropped!).
    DesiredSettings curveA = make_base_desired();
    curveA.hasFan = 1;
    curveA.fanMode = FAN_MODE_CURVE;
    curveA.fanCurve = make_safe_fan_curve(true, 4, 8);
    if (host.apply(curveA).status != SERVICE_STATUS_OK) return 15627;
    DesiredSettings ocOnly = make_base_desired();
    ocOnly.hasGpuOffset = 1;
    ocOnly.gpuOffsetMHz = 50;
    if (host.apply(ocOnly, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
        return 15628;
    host.step_time(4000);
    if (!host.ctl.hasActiveDesired || !host.ctl.activeDesired.hasFan ||
        host.ctl.activeDesired.fanMode != FAN_MODE_CURVE)
        return 15629;
    if (!host.verify_oracles(0, 84, "profile-switch-keep-fan", v)) return v.code;

    // 2D. Single-fan stall on 3-fan Lovelace (measuredDuty still echoes 55%, RPM=0!):
    // hands back to driver AUTO within ~22s, sets v39 STALL fault, drops owned fan.
    host.stop_daemon(true);
    host.reset_all();
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(4), 60, 25);
    if (!host.start_daemon()) return 15630;
    DesiredSettings fixed55 = make_base_desired();
    fixed55.hasFan = 1;
    fixed55.fanMode = FAN_MODE_FIXED;
    fixed55.fanPercent = 55;
    if (host.apply(fixed55).status != SERVICE_STATUS_OK) return 15631;
    host.world.gpus[0].set_workload(260, 99, 80);
    host.step_time(6000); // RPM channel proven while all 3 fans spin
    host.world.gpus[0].fans[1].seized = true; // Fan 2 stalls!
    host.step_time(30000);
    ServiceResponse afterStall = host.get_snapshot();
    if (!host.ctl.stateUncertain ||
        afterStall.snapshot.fanFault.kind != SERVICE_FAN_FAULT_STALL ||
        afterStall.snapshot.fanFault.fanIndex != 1 ||
        afterStall.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO ||
        !host.world.gpus[0].all_fans_auto())
        return 15632;
    if (!host.verify_oracles(0, 90, "lovelace-stall-auto", v)) return v.code;

    // 2E. Stall + driver refuses AUTO -> emergency 100% keeps healthy fans cooling!
    host.stop_daemon(true);
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 62, 25);
    if (!host.start_daemon()) return 15633;
    if (host.apply(fixed55).status != SERVICE_STATUS_OK) return 15634;
    host.world.gpus[0].set_workload(220, 95, 70);
    host.step_time(6000);
    host.world.gpus[0].fans[0].autoRefused = true;
    host.world.gpus[0].fans[1].autoRefused = true;
    host.world.gpus[0].fans[1].seized = true;
    host.step_time(30000);
    ServiceResponse emerg = host.get_snapshot();
    if (emerg.snapshot.fanFault.kind != SERVICE_FAN_FAULT_STALL ||
        emerg.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_EMERGENCY_MAX ||
        host.world.gpus[0].fans[0].targetDutyPct != 100)
        return 15635;
    if (!gc_sim::oracle_check_no_orphaned_manual_fan(host.world.gpus[0], false, "stall-emerg-100", v))
        return v.code;

    // 2F. Tach-less GPU (rpmUnsupported=true) must never false-trigger a stall.
    host.stop_daemon(true);
    host.reset_all();
    gc_sim::SimGpuProfile noRpm = gc_sim::make_blackwell_gb205_profile(1);
    noRpm.supportsFanRpmApi = false;
    host.world.add_gpu(noRpm, 55, 25);
    if (!host.start_daemon()) return 15636;
    if (host.apply(fixed55).status != SERVICE_STATUS_OK) return 15637;
    host.step_time(45000);
    if (host.ctl.stateUncertain || host.ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE)
        return 15638;
    host.stop_daemon(true);
    return 0;
}

// ---------------------------------------------------------------------------
// Suite 3: Hot boot (82C) & Very Cold boot (15C) + Standby + Crash/Boot-End
// ---------------------------------------------------------------------------
inline int run_suite_boot_standby_and_recovery(SimDaemonHost& host) {
    gc_sim::SimViolation v{};

    // 3A. Save/commit warm profile -> clean shutdown -> COLD BOOT (15C, +52 MHz Boost)
    // and HOT BOOT (82C, -48 MHz Boost) automatic boot-policy restore!
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
    if (!host.start_daemon()) return 15640;
    ServiceResponse warmSnap = host.get_snapshot();
    DesiredSettings prof = make_base_desired();
    prof.hasGpuOffset = 1;
    prof.gpuOffsetMHz = 75;
    prof.gpuOffsetExcludeLowCount = 20;
    prof.hasLock = 1;
    prof.lockMode = LOCK_MODE_FLATTEN;
    prof.lockCi = 60;
    prof.lockMHz = warmSnap.snapshot.curve[60].freq_kHz / 1000u + 75u;
    prof.hasFan = 1;
    prof.fanMode = FAN_MODE_CURVE;
    prof.fanCurve = make_safe_fan_curve(true, 4, 8);
    if (host.apply(prof, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
        return 15641;

    // Clean shutdown + cold boot at 15C (ambient 12C) with a warm-saved profile
    // whose +75 MHz selective offset pushes pre-tail ci=59 ABOVE the 2025 MHz
    // plateau under +52 MHz cold Boost: MUST refuse safely, leave GPU stock &
    // fans AUTO, and latch lockout (never strand fans or write uncapped clocks!).
    host.stop_daemon(true);
    char msg[256] = {};
    if (linux_boot_end_mark_shutdown("", "", host.world.bootId, msg, sizeof(msg)) !=
        LINUX_BOOT_END_SHUTDOWN_RECORDED)
        return 15642;
    host.world.reboot(15, 12);
    if (!host.start_daemon()) return 15643;
    if (!host.ctl.autoRestoreGuard.lockedOut || !host.world.gpus[0].all_fans_auto()) {
        std::fprintf(stderr, "15644a cold-overflow: lockedOut=%d hasActive=%d fansAuto=%d reason=%u fail=%s\n",
                     (int)host.ctl.autoRestoreGuard.lockedOut, host.ctl.hasActiveDesired ? 1 : 0,
                     host.world.gpus[0].all_fans_auto() ? 1 : 0,
                     (unsigned)host.ctl.autoRestoreGuard.lockoutReason,
                     host.ctl.autoApplyFailure.detail);
        linux_sim_rt::log_ring().dump(stderr);
        return 15644;
    }
    if (!host.verify_oracles(0, 85, "cold-boot-overflow-refusal", v)) return v.code;

    // Now apply a profile with headroom above pre-tail (lockMHz = stock[60] + 160 MHz,
    // selective +75 MHz) -> explicit Apply clears lockout -> clean shutdown ->
    // COLD BOOT (15C, +52 MHz Boost) MUST succeed cleanly!
    prof.lockMHz = warmSnap.snapshot.curve[60].freq_kHz / 1000u + 160u;
    if (host.apply(prof, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
        return 15644;
    host.stop_daemon(true);
    if (linux_boot_end_mark_shutdown("", "", host.world.bootId, msg, sizeof(msg)) !=
        LINUX_BOOT_END_SHUTDOWN_RECORDED)
        return 15642;
    host.world.reboot(15, 12);
    if (!host.start_daemon()) return 15643;
    if (host.ctl.autoRestoreGuard.lockedOut || !host.ctl.hasActiveDesired) {
        std::fprintf(stderr, "15644b cold-feasible: lockedOut=%d hasActive=%d reason=%u fail=%s\n",
                     (int)host.ctl.autoRestoreGuard.lockedOut, host.ctl.hasActiveDesired ? 1 : 0,
                     (unsigned)host.ctl.autoRestoreGuard.lockoutReason,
                     host.ctl.autoApplyFailure.detail);
        return 15644;
    }
    host.step_time(5000);
    if (!host.verify_oracles(0, 85, "cold-boot-15c", v)) return v.code;

    // Clean shutdown + HOT BOOT at 82C (ambient 36C, load immediately on).
    host.stop_daemon(true);
    if (linux_boot_end_mark_shutdown("", "", host.world.bootId, msg, sizeof(msg)) !=
        LINUX_BOOT_END_SHUTDOWN_RECORDED)
        return 15645;
    host.world.reboot(82, 36);
    host.world.gpus[0].set_workload(230, 95, 75);
    if (!host.start_daemon()) return 15646;
    if (host.ctl.autoRestoreGuard.lockedOut || !host.ctl.hasActiveDesired) return 15647;
    // Zero-RPM curve MUST immediately command manual cooling at 82C (never driver AUTO!).
    if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL ||
        host.world.gpus[0].fans[0].targetDutyPct < 85)
        return 15648;
    host.step_time(30000);
    if (!host.verify_oracles(0, 86, "hot-boot-82c", v)) return v.code;

    // 3B. Standby / Suspend & Resume (normal replay + wake-window fan lockout stash
    // replay + stall exclusion from standby stash).
    host.world.suspend_for(600000ull, 24, true); // hardware reset to stock on wake
    ServiceResponse resOk = host.resume_restore();
    if (resOk.status != SERVICE_STATUS_OK || !host.ctl.hasActiveDesired) return 15649;
    host.step_time(4000);
    if (!host.verify_oracles(0, 86, "linux-standby-resume", v)) return v.code;

    // Fan telemetry fails 3x during suspend window -> lockout + stash -> resume replays!
    host.world.suspend_for(60000ull, 55, false);
    host.world.gpus[0].tempReadFails = true;
    host.step_time(8000);
    if (!host.ctl.stateUncertain || !host.world.gpus[0].all_fans_auto()) return 15650;
    host.world.gpus[0].tempReadFails = false;
    ServiceResponse resStash = host.resume_restore();
    if (resStash.status != SERVICE_STATUS_OK || host.ctl.stateUncertain ||
        !host.ctl.hasActiveDesired || !host.ctl.activeDesired.hasFan)
        return 15651;

    // Confirmed fan stall inside suspend window -> stash excluded -> resume refuses replay!
    host.world.gpus[0].set_workload(200, 90, 60);
    host.step_time(6000); // prove RPM
    host.world.suspend_for(60000ull, 62, false);
    host.world.gpus[0].fans[1].seized = true;
    host.step_time(30000);
    if (!host.ctl.stateUncertain || host.ctl.fanFault.kind != SERVICE_FAN_FAULT_STALL)
        return 15652;
    host.world.gpus[0].fans[1].seized = false;
    ServiceResponse resBlocked = host.resume_restore();
    if (resBlocked.status == SERVICE_STATUS_OK || !host.ctl.stateUncertain) return 15653;

    // 3C. Hard daemon crash while driving 30% manual fan -> same-boot restart hands fan back!
    host.stop_daemon(true);
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
    if (!host.start_daemon()) return 15654;
    DesiredSettings lowFixed = make_base_desired();
    lowFixed.hasFan = 1;
    lowFixed.fanMode = FAN_MODE_FIXED;
    lowFixed.fanPercent = 30;
    if (host.apply(lowFixed).status != SERVICE_STATUS_OK) return 15655;
    // SIGKILL daemon (clean=false): GPU stays stuck at 30% manual!
    host.stop_daemon(false);
    if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL) return 15656;
    // Set startup mode NONE so boot policy won't reapply — crash handback alone must free the fan!
    linux_sim_rt::disk().hasStartup = true;
    linux_sim_rt::disk().startup.magic = LINUX_DAEMON_STARTUP_MAGIC;
    linux_sim_rt::disk().startup.version = LINUX_DAEMON_STARTUP_VERSION;
    linux_sim_rt::disk().startup.mode = SERVICE_STARTUP_POLICY_NONE;
    if (!host.start_daemon()) return 15657;
    if (!host.world.gpus[0].all_fans_auto()) return 15658;

    // 3D. Unclean reboot (no shutdown unit) -> cross-boot safety pause latches!
    linux_sim_rt::disk().hasStartup = false;
    if (host.apply(lowFixed).status != SERVICE_STATUS_OK) return 15659;
    host.stop_daemon(false);
    // Do NOT call linux_boot_end_mark_shutdown -> simulates power loss / panic!
    host.world.reboot(40, 25);
    if (!host.start_daemon()) return 15660;
    if (!host.ctl.autoRestoreGuard.lockedOut || host.ctl.hasActiveDesired ||
        !host.world.gpus[0].all_fans_auto())
        return 15661;

    // 3E. Failed ACTIVE persistence + REAL failed hardware rollback -> never publishes
    //     ACTIVE, records UNCERTAIN, hands fan back to driver AUTO, latches stateUncertain!
    host.stop_daemon(true);
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 55, 25);
    if (!host.start_daemon()) return 15662;
    DesiredSettings persistTest = make_base_desired();
    persistTest.hasGpuOffset = 1;
    persistTest.gpuOffsetMHz = 75;
    persistTest.hasMemOffset = 1;
    persistTest.memOffsetMHz = 300;
    persistTest.hasFan = 1;
    persistTest.fanMode = FAN_MODE_FIXED;
    persistTest.fanPercent = 60;
    linux_sim_rt::disk().failActiveStore = true;
    // Fail the 2nd mem-offset write (which is rollback!) while letting the 1st write succeed!
    const int rbRule = host.world.faultScheduler.add_api_fault(
        "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 2, 2, 0);
    ServiceResponse failResp = host.apply(persistTest);
    linux_sim_rt::disk().failActiveStore = false;
    if (failResp.status == SERVICE_STATUS_OK) return 15663;
    if (!host.world.faultScheduler.rule_triggered(rbRule)) return 15664;
    if (!host.ctl.stateUncertain ||
        !linux_sim_rt::disk().hasState ||
        linux_sim_rt::disk().state.state != LINUX_DAEMON_RECORD_UNCERTAIN)
        return 15664;
    if (!host.world.gpus[0].all_fans_auto()) return 15665;
    host.stop_daemon(true);
    return 0;
}

// ---------------------------------------------------------------------------
// Suite 4: Multi-GPU Isolation + Multi-User Admission / Adversarial IPC
// ---------------------------------------------------------------------------
inline int run_suite_multi_gpu_and_security(SimDaemonHost& host) {
    gc_sim::SimViolation v{};

    // 4A. Dual heterogeneous GPU with NVML != NvAPI index permutation.
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
    host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 48, 25);
    host.world.nvmlOrder[0] = 0;
    host.world.nvmlOrder[1] = 1;
    host.world.nvapiOrder[0] = 1; // intentionally swapped!
    host.world.nvapiOrder[1] = 0;
    if (!host.start_daemon()) return 15670;

    ServiceResponse snap = host.get_snapshot();
    if (snap.snapshot.adapterCount != 2) return 15671;
    const GpuAdapterInfo gpu0 = snap.snapshot.adapters[0];
    const GpuAdapterInfo gpu1 = snap.snapshot.adapters[1];
    const int gpu1Writes0 = host.world.gpus[1].totalHardwareWrites;

    DesiredSettings d0 = make_base_desired();
    d0.hasGpuOffset = 1;
    d0.gpuOffsetMHz = 60;
    d0.hasFan = 1;
    d0.fanMode = FAN_MODE_CURVE;
    d0.fanCurve = make_safe_fan_curve(false);
    if (host.apply(d0, &gpu0).status != SERVICE_STATUS_OK) return 15672;
    host.step_time(6000);
    if (!gc_sim::oracle_check_gpu_untouched(host.world.gpus[1], gpu1Writes0, "multi-gpu-apply0", v))
        return v.code;

    // Attempt to write GPU 1 while GPU 0 owns manual fan marker -> refused with 0 writes to GPU 1!
    if (host.apply(d0, &gpu1).status == SERVICE_STATUS_OK) return 15673;
    if (!gc_sim::oracle_check_gpu_untouched(host.world.gpus[1], gpu1Writes0, "multi-gpu-refuse1", v))
        return v.code;

    // Reset GPU 0 -> now GPU 1 can be targeted cleanly, leaving GPU 0 untouched!
    if (host.reset_gpu(&gpu0).status != SERVICE_STATUS_OK) return 15674;
    const int gpu0WritesAfterReset = host.world.gpus[0].totalHardwareWrites;
    if (host.apply(d0, &gpu1).status != SERVICE_STATUS_OK) return 15675;
    if (!gc_sim::oracle_check_gpu_untouched(host.world.gpus[0], gpu0WritesAfterReset, "multi-gpu-apply1", v))
        return v.code;

    // 4B. Multi-user rate-limiting & stall-rationing fairness across UIDs.
    ServiceIpcThrottleKey uidA{}, uidB{};
    uidA.fill(0, 0, "uid:1000");
    uidB.fill(0, 0, "uid:1001");
    unsigned long long now = host.world.monotonicMs;
    // Hostile uid:1001 stalls transport for 1500 ms -> receives hold!
    const GcDaemonExchangeSettlement held = gc_daemon_exchange_account(
        &g_daemonAdmissionTable, uidB, GC_DAEMON_EXCHANGE_READ_FAILED, 1500, 0, now);
    if (held.holdMs == 0) return 15676;
    if (service_ipc_decide_admission(&g_daemonAdmissionTable, uidB,
            SERVICE_IPC_CLASS_NORMAL, now + 10) == SERVICE_IPC_ADMITTED)
        return 15677;
    // Healthy uid:1000 remains admitted despite uid:1001's stall & flood!
    if (service_ipc_decide_admission(&g_daemonAdmissionTable, uidA,
            SERVICE_IPC_CLASS_NORMAL, now + 10) != SERVICE_IPC_ADMITTED)
        return 15678;

    // 4C. Adversarial IPC inputs directly against handle_request() -> 0 hardware writes!
    const int writesBeforeAttack = host.world.gpus[0].totalHardwareWrites +
                                   host.world.gpus[1].totalHardwareWrites;
    {
        // Bad protocol version.
        ServiceRequest bad{};
        bad.magic = SERVICE_PROTOCOL_MAGIC;
        bad.version = SERVICE_PROTOCOL_VERSION - 1;
        bad.command = SERVICE_CMD_APPLY;
        ServiceResponse out{};
        handle_request(host.ctl, &bad, &out);
        if (out.status != SERVICE_STATUS_VERSION_MISMATCH) return 15679;
    }
    {
        // Stale serviceInstanceId precondition -> STALE_STATE, 0 writes.
        ServiceRequest stale{};
        stale.magic = SERVICE_PROTOCOL_MAGIC;
        stale.version = SERVICE_PROTOCOL_VERSION;
        stale.command = SERVICE_CMD_APPLY;
        stale.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        stale.callerPid = 1234;
        stale.applyOrigin = SERVICE_APPLY_ORIGIN_CLI;
        stale.operationId = ++host.nextOpId;
        stale.targetGpu = gpu1;
        stale.expectedServiceInstanceId = 0xDEADBEEFull;
        stale.expectedGpuGeneration = 1;
        stale.expectedTopologySignature = 1;
        stale.desired = make_base_desired();
        stale.desired.hasGpuOffset = 1;
        stale.desired.gpuOffsetMHz = 50;
        ServiceResponse out{};
        handle_request(host.ctl, &stale, &out);
        if (out.status != SERVICE_STATUS_STALE_STATE) {
            std::fprintf(stderr, "15680 stale status=%u msg=%s\n", (unsigned)out.status, out.message);
            return 15680;
        }
    }
    {
        // Enabled lock with LOCK_MODE_NONE -> refused fail-closed.
        DesiredSettings badLock = make_base_desired();
        badLock.hasLock = 1;
        badLock.lockCi = 30;
        badLock.lockMHz = 1500;
        badLock.lockMode = LOCK_MODE_NONE;
        if (host.apply(badLock, &gpu1).status == SERVICE_STATUS_OK) return 15681;
    }
    if (host.world.gpus[0].totalHardwareWrites + host.world.gpus[1].totalHardwareWrites !=
        writesBeforeAttack)
        return 15682;

    host.stop_daemon(true);
    return 0;
}

// ---------------------------------------------------------------------------
// Suite 5: Seeded Deterministic Stateful Random-Walk Explorer (40 x 60 steps)
// Catches unforeseen multi-step interaction regressions continuously!
// ---------------------------------------------------------------------------
inline int run_suite_stateful_random_walk(SimDaemonHost& host) {
    auto next_u32 = [](unsigned int& s) -> unsigned int {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    };

    const gc_sim::SimGpuProfile pool[] = {
        gc_sim::make_blackwell_gb205_profile(1),
        gc_sim::make_lovelace_ad102_profile(2),
        gc_sim::make_ampere_ga102_profile(3),
        gc_sim::make_pascal_gp102_profile(4),
        gc_sim::make_unsupported_future_profile(5),
    };

    const bool extended = std::getenv("GC_SIM_EXTENDED") != nullptr &&
                          std::getenv("GC_SIM_EXTENDED")[0] == '1';
    const bool progress = std::getenv("GC_SIM_PROGRESS") != nullptr &&
                          std::getenv("GC_SIM_PROGRESS")[0] == '1';
    const unsigned int seedStart = std::getenv("GC_SIM_SEED_START")
        ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED_START"), nullptr, 10)
        : (std::getenv("GC_SIM_SEED")
            ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED"), nullptr, 10) : 1u);
    const unsigned int seedEnd = std::getenv("GC_SIM_SEED_END")
        ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED_END"), nullptr, 10)
        : (std::getenv("GC_SIM_SEED")
            ? seedStart : (extended ? 160u : 40u));
    const int maxSteps = std::getenv("GC_SIM_STEPS")
        ? (int)std::strtol(std::getenv("GC_SIM_STEPS"), nullptr, 10)
        : (extended ? 120 : 60);
    unsigned long long walkStartMs = pl_monotonic_ms();
    int lostRetainedPinEvents = 0;
    int hiddenPinObsBoundedEvents = 0;

    for (unsigned int seed = seedStart; seed <= seedEnd; ++seed) {
        if (progress && ((seed - seedStart) % 10u == 0u || seed == seedEnd)) {
            std::fprintf(stderr, "LNX_SIM_PROGRESS seed=%u/%u elapsedMs=%llu lostPins=%d obsBounded=%d\n",
                         seed, seedEnd, pl_monotonic_ms() - walkStartMs,
                         lostRetainedPinEvents, hiddenPinObsBoundedEvents);
        }
        unsigned int rng = seed * 2654435761u + 17u;
        const gc_sim::SimGpuProfile& prof = pool[seed % (sizeof(pool) / sizeof(pool[0]))];
        const int startTemp = 20 + (int)(next_u32(rng) % 60); // 20C..79C
        host.reset_all();
        host.world.add_gpu(prof, startTemp, 24);
        if (!host.start_daemon()) return 15690;

        int acceptedApplies = 0;
        bool hiddenPostCrashPin = false;
        gc_sim::RefDomainState refModel{};
        gc_sim::RefWalkStats walkStats{};
        gc_sim::ref_model_reset(refModel);
        for (int step = 0; step < maxSteps; ++step) {
            const unsigned int op = next_u32(rng) % 12;
            if (op <= 2) {
                // Apply a valid combination of OC / curve / fan with overdrive monitor armed.
                ServiceResponse cur = host.get_snapshot();
                DesiredSettings d = make_base_desired();
                const unsigned int shape = next_u32(rng) % 4;
                if (shape == 0 || shape == 1) {
                    d.hasGpuOffset = 1;
                    d.gpuOffsetMHz = (int)(next_u32(rng) % 120) - 20;
                    d.gpuOffsetExcludeLowCount = (int)(next_u32(rng) % 30);
                }
                if (shape == 1 && cur.snapshot.loaded) {
                    const int ci = prof.family == GPU_FAMILY_PASCAL ? 35 : 55;
                    d.hasLock = 1;
                    d.lockMode = (prof.supportsHardPin && (next_u32(rng) & 1u))
                        ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
                    d.lockCi = ci;
                    d.lockMHz = cur.snapshot.curve[ci].freq_kHz / 1000u + 45u;
                }
                const unsigned int fmode = next_u32(rng) % 3;
                d.hasFan = 1;
                if (fmode == 0) {
                    d.fanAuto = 1;
                    d.fanMode = FAN_MODE_AUTO;
                } else if (fmode == 1) {
                    d.fanMode = FAN_MODE_FIXED;
                    d.fanPercent = 55 + (int)(next_u32(rng) % 40);
                } else {
                    d.fanMode = FAN_MODE_CURVE;
                    d.fanCurve = make_safe_fan_curve((next_u32(rng) & 1u) != 0, 3, 6);
                }
                host.world.gpus[0].reset_overdrive();
                host.world.gpus[0].monitorOverdrive = true;
                unsigned int ceilMHz =
                    gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
                // Keep safeTransitionCeilingMHz at the true physical ceiling;
                // separately record observable peak so unobservable post-SIGKILL
                // NVML pins are audited explicitly instead of hidden.
                VFCurvePoint preLive[VF_NUM_POINTS]{};
                host.world.gpus[0].evaluate_live_curve(preLive, nullptr);
                const unsigned int preObsPeak = host.world.gpus[0].profile.pointCount > 0
                    ? preLive[host.world.gpus[0].profile.pointCount - 1].freq_kHz / 1000u : 0u;
                host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
                const bool resetOc = (next_u32(rng) & 1u) != 0;
                const bool knownFeasible = !d.hasLock && !d.hasGpuOffset;
                const bool knownGfx = d.hasGpuOffset && !d.hasLock &&
                    (resetOc || host.world.gpus[0].profile.separateNvmlGraphicsScalar);
                if (knownFeasible) ++walkStats.validOpsAttempted;
                if (knownGfx) ++walkStats.graphicsOpsAttempted;
                int preOffMHz[VF_NUM_POINTS] = {};
                gc_sim::ref_capture_offsets_mhz(host.world.gpus[0], preOffMHz);
                const ServiceResponse ar = host.apply(
                    d, nullptr, SERVICE_APPLY_ORIGIN_GUI, resetOc);
                host.world.gpus[0].monitorOverdrive = false;
                if (hiddenPostCrashPin && host.world.gpus[0].overdriveExcursionCount > 0) {
                    const unsigned int bound = preObsPeak > ceilMHz ? preObsPeak : ceilMHz;
                    if (host.world.gpus[0].clear_excursions_if_all_bounded(bound)) {
                        ++hiddenPinObsBoundedEvents;
                    }
                }
                if (ar.status == SERVICE_STATUS_OK) {
                    if (resetOc || d.hasLock) hiddenPostCrashPin = false;
                    ++acceptedApplies;
                    if (knownFeasible) ++walkStats.validOpsAccepted;
                    if (knownGfx) ++walkStats.graphicsOpsAccepted;
                    const gc_sim::RefDomainState prevRefModel = refModel;
                    gc_sim::ref_model_record_success(
                        refModel, host.world.gpus[0], d, false, resetOc);
                    --refModel.validOpsAccepted;
                    gc_sim::SimViolation rv{};
                    char rctx[96] = {};
                    std::snprintf(rctx, sizeof(rctx), "lnx-rw-ref-s%u-st%d", seed, step);
                    if (!gc_sim::ref_verify_successful_apply(
                            host.world.gpus[0], d, ar.snapshot, rctx, rv,
                            &prevRefModel, preOffMHz, resetOc, false, host.ctl.stateUncertain)) {
                        std::fprintf(stderr,
                            "linux random-walk ref fail: %s [gpu=%s resetOc=%d reqOff=%d excl=%d hasLock=%d lockMode=%d lockCi=%d msg=%s]\n",
                            rv.detail, host.world.gpus[0].profile.name, resetOc ? 1 : 0,
                            d.gpuOffsetMHz, d.gpuOffsetExcludeLowCount,
                            d.hasLock ? 1 : 0, (int)d.lockMode, d.lockCi, ar.message);
                        return rv.code;
                    }
                } else if (!host.ctl.hasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                }
            } else if (op == 3) {
                const ServiceResponse rr = host.reset_gpu();
                if (rr.status == SERVICE_STATUS_OK) {
                    hiddenPostCrashPin = false;
                    gc_sim::ref_model_reset(refModel);
                    gc_sim::SimViolation rv{};
                    char rctx[96] = {};
                    std::snprintf(rctx, sizeof(rctx), "lnx-rw-rst-s%u-st%d", seed, step);
                    if (!gc_sim::ref_verify_reset_to_stock(
                            host.world.gpus[0], rr.snapshot, rctx, rv)) {
                        std::fprintf(stderr, "linux random-walk reset ref fail: %s\n", rv.detail);
                        return rv.code;
                    }
                }
            } else if (op == 4) {
                // Workload change (idle <-> heavy gaming) + thermal time step.
                const bool heavy = (next_u32(rng) & 1u) != 0;
                host.world.gpus[0].set_workload(heavy ? 245 : 18, heavy ? 98 : 4, heavy ? 80 : 6);
                host.step_time(2000 + (next_u32(rng) % 8000));
            } else if (op == 5) {
                // External tool tampers with fan policy.
                if (host.world.gpus[0].profile.fanCount > 0) {
                    host.world.gpus[0].fans[0].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
                }
                host.step_time(6000);
            } else if (op == 6) {
                // Suspend + resume cycle.
                host.world.suspend_for(120000ull, 25 + (int)(next_u32(rng) % 45), true);
                const ServiceResponse resR = host.resume_restore();
                if (!host.ctl.hasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                } else if (host.ctl.stateUncertain || resR.status != SERVICE_STATUS_OK) {
                    refModel.uncertain = true;
                    refModel.hasPowerLimit = false;
                    refModel.hasMemOffset = false;
                    refModel.expectedPinActive = false;
                    refModel.expectedFlattenActive = false;
                } else if (refModel.hasLock) {
                    refModel.lockBoostShiftKHz = host.world.gpus[0].compute_thermal_boost_shift_khz();
                }
            } else if (op == 7) {
                // Transient temperature read failure followed by recovery.
                host.world.gpus[0].tempReadFails = true;
                host.step_time(4000);
                host.world.gpus[0].tempReadFails = false;
                host.step_time(2000);
            } else if (op == 8) {
                // Hard crash + same-boot daemon restart (must never strand manual fan!).
                const bool lostRetainedPin =
                    host.ctl.gpu.retainedTransitionCeilingMHz > 0 &&
                    (!host.ctl.hasActiveDesired || !host.ctl.activeDesired.hasLock);
                host.stop_daemon(false);
                if (!host.start_daemon()) return 15691;
                if (lostRetainedPin && host.world.gpus[0].pinActive &&
                    !host.ctl.activeDesired.hasLock &&
                    host.ctl.gpu.retainedTransitionCeilingMHz == 0) {
                    hiddenPostCrashPin = true;
                    ++lostRetainedPinEvents;
                }
                if (!host.ctl.hasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                } else if (host.ctl.stateUncertain) {
                    refModel.uncertain = true;
                }
            } else if (op == 9) {
                // Clean shutdown + reboot at cold or hot temperature.
                host.stop_daemon(true);
                char m[128] = {};
                (void)linux_boot_end_mark_shutdown("", "", host.world.bootId, m, sizeof(m));
                host.world.reboot((next_u32(rng) & 1u) ? 18 : 78, 25);
                hiddenPostCrashPin = false;
                if (!host.start_daemon()) return 15692;
                if (!host.ctl.hasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                } else if (host.ctl.stateUncertain) {
                    refModel.uncertain = true;
                } else if (refModel.hasLock) {
                    refModel.lockBoostShiftKHz = host.world.gpus[0].compute_thermal_boost_shift_khz();
                }
            } else if (op == 10) {
                // Transient persistence refusal -> must stay coherent.
                linux_sim_rt::disk().failActiveStore = true;
                DesiredSettings d = make_base_desired();
                d.hasGpuOffset = 1;
                d.gpuOffsetMHz = 40;
                host.world.gpus[0].reset_overdrive();
                host.world.gpus[0].monitorOverdrive = true;
                unsigned int ceilMHz =
                    gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
                VFCurvePoint preLive[VF_NUM_POINTS]{};
                host.world.gpus[0].evaluate_live_curve(preLive, nullptr);
                const unsigned int preObsPeak = host.world.gpus[0].profile.pointCount > 0
                    ? preLive[host.world.gpus[0].profile.pointCount - 1].freq_kHz / 1000u : 0u;
                host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
                const ServiceResponse r10 = host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
                host.world.gpus[0].monitorOverdrive = false;
                if (hiddenPostCrashPin && host.world.gpus[0].overdriveExcursionCount > 0) {
                    const unsigned int bound = preObsPeak > ceilMHz ? preObsPeak : ceilMHz;
                    if (host.world.gpus[0].clear_excursions_if_all_bounded(bound)) {
                        ++hiddenPinObsBoundedEvents;
                    }
                }
                linux_sim_rt::disk().failActiveStore = false;
                if (r10.status == SERVICE_STATUS_OK) {
                    hiddenPostCrashPin = false;
                    gc_sim::ref_model_record_success(
                        refModel, host.world.gpus[0], d, false, true);
                    --refModel.validOpsAccepted;
                    if (host.ctl.stateUncertain) refModel.uncertain = true;
                } else if (!host.ctl.hasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                } else if (host.ctl.stateUncertain) {
                    refModel.uncertain = true;
                }
            } else {
                host.step_time(3000);
            }

            gc_sim::SimViolation v{};
            char ctx[96] = {};
            std::snprintf(ctx, sizeof(ctx), "rand-seed=%u-step=%d-op=%u", seed, step, op);
            if (!host.verify_oracles(0, 90, ctx, v)) {
                const auto& g = host.world.gpus[0];
                const int last = g.profile.pointCount > 0 ? g.profile.pointCount - 1 : 0;
                std::fprintf(stderr, "linux random-walk violation: %s (temp=%dC boostKHz=%d scalar=%d rawLast=%d pin=%d/%u)\n",
                             v.detail, g.effective_temp_c(), g.compute_thermal_boost_shift_khz(),
                             g.active_scalar_gpu_offset_mhz(), g.rawControlDelta[last],
                             g.pinActive ? 1 : 0, g.pinMaxMHz);
                host.world.faultScheduler.dump_trace(stderr, 12);
                return v.code;
            }
        }
        if (acceptedApplies == 0 && maxSteps >= 20) return 15693;
        gc_sim::SimViolation accV{};
        char accCtx[64] = {};
        std::snprintf(accCtx, sizeof(accCtx), "lnx-rw-accept-s%u", seed);
        if (!gc_sim::ref_stats_check_acceptance_rate(walkStats, accCtx, accV)) {
            std::fprintf(stderr, "linux random-walk acceptance fail: %s\n", accV.detail);
            return accV.code;
        }
        host.stop_daemon(true);
    }
    return 0;
}

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_H
