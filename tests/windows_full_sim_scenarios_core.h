// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated Windows service simulation suites 1-4:
//   Suite 1 (15700-15719): All 6 GPU generations + Blackwell -1005 MHz
//                          flatten-tail saturation learning/persistence +
//                          Unsupported/Future R/W + Fanless Notebook + LockOrderOracle
//   Suite 2 (15720-15739): Closed-loop thermal & fan overheating prevention
//                          (zero-RPM, 15s re-verify hysteresis hold, external
//                          override re-assert, profile switch chains, 3-fan
//                          stall -> AUTO, refused AUTO -> emergency 100%,
//                          no-policy-v2 & tach-less GPUs)
//   Suite 3 (15740-15749): Hot boot (82 C) & Very Cold boot (15 C) logon restore
//   Suite 4 (15750-15764): Standby/resume, wake-window fan stash vs stall
//                          exclusion, Fast Startup, and crash ownership handback

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_CORE_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_CORE_H

#if defined(_WIN32)

#include "windows_full_sim_harness.h"

namespace win_sim {

#define WIN_SIM_CHECK(cond, code, msg) do {                                   \
    if (!(cond)) {                                                            \
        std::fprintf(stderr, "WIN_FULL_SIM FAIL [%d]: %s (%s:%d)\n",          \
                     (code), (msg), __FILE__, __LINE__);                      \
        return (code);                                                        \
    }                                                                         \
} while (0)

#define WIN_SIM_ORACLES(host, gpuIdx, maxTemp, ctx) do {                      \
    gc_sim::SimViolation _v{};                                                \
    if (!(host).verify_oracles((gpuIdx), (maxTemp), (ctx), _v)) {             \
        std::fprintf(stderr, "WIN_FULL_SIM ORACLE FAIL [%d]: %s\n",           \
                     _v.code, _v.detail);                                     \
        (host).world.faultScheduler.dump_trace(stderr, 24);                   \
        return _v.code;                                                       \
    }                                                                         \
} while (0)

inline int effective_stock_khz(const gc_sim::VirtualGpuDevice& gpu, int ci) {
    if (ci < 0 || ci >= gpu.profile.pointCount) return 0;
    return (int)gpu.profile.stockBaseKHz[ci] + gpu.compute_thermal_boost_shift_khz();
}

inline int applied_vf_delta_khz(const gc_sim::VirtualGpuDevice& gpu, int ci) {
    if (ci < 0 || ci >= gpu.profile.pointCount) return 0;
    return vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) +
           gpu.active_scalar_gpu_offset_mhz() * 1000;
}

inline FanCurveConfig make_safe_curve(bool zeroRpm, int pollMs = 1000) {
    FanCurveConfig c{};
    fan_curve_set_default(&c);
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) c.points[i] = { 0, 0, 0 };
    c.points[0] = { 1, 45, 35 };
    c.points[1] = { 1, 55, 50 };
    c.points[2] = { 1, 65, 70 };
    c.points[3] = { 1, 75, 88 };
    c.points[4] = { 1, 82, 100 };
    c.pollIntervalMs = pollMs;
    c.hysteresisC = 3;
    c.zeroRpmEnabled = zeroRpm ? 1 : 0;
    c.zeroRpmHysteresisC = 5;
    return c;
}

inline DesiredSettings make_base_desired() {
    DesiredSettings d{};
    initialize_desired_settings_defaults(&d);
    return d;
}

inline void arm_overdrive(gc_sim::VirtualGpuDevice& gpu, unsigned int ceilingMHz) {
    gpu.monitorOverdrive = true;
    gpu.safeTransitionCeilingMHz = ceilingMHz;
    gpu.overdriveExcursionCount = 0;
    gpu.firstExcursion = gc_sim::OverdriveExcursion{};
}

// ============================================================================
// Suite 1: All 6 GPU Generations + Blackwell -1005 MHz Tail Floor + Unsupported R/W
// ============================================================================
inline int run_suite_1_generations(SimServiceHost& host) {
    const gc_sim::SimGpuProfile profiles[6] = {
        gc_sim::make_pascal_gp102_profile(),
        gc_sim::make_turing_tu102_profile(),
        gc_sim::make_ampere_ga102_profile(),
        gc_sim::make_lovelace_ad102_profile(),
        gc_sim::make_blackwell_gb205_profile(),
        gc_sim::make_unsupported_future_profile(),
    };

    for (int gi = 0; gi < 6; ++gi) {
        host.reset_all();
        host.world.add_gpu(profiles[gi], 44, 25);
        host.world.gpus[0].set_workload(240, 99, 75);
        WIN_SIM_CHECK(host.start_service(), 15700, "start_service failed for GPU profile");

        ServiceResponse snap0 = host.get_snapshot();
        WIN_SIM_CHECK(snap0.status == SERVICE_STATUS_OK && snap0.snapshot.loaded,
                      15701, "initial snapshot not loaded");
        if (gi == 5) {
            gc_sim::SimViolation v{};
            WIN_SIM_CHECK(gc_sim::oracle_check_unsupported_gpu_rw(
                              snap0.snapshot, "win-unsupported-rw", v),
                          15702, "unsupported/future GPU must retain read+write by default");
        }

        const int lockCi = 60;
        const int stockAtLockMHz = effective_stock_khz(host.world.gpus[0], lockCi) / 1000;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 75;
        d.gpuOffsetExcludeLowCount = 10;
        d.hasLock = true;
        d.lockMode = LOCK_MODE_FLATTEN;
        d.lockCi = lockCi;
        d.lockMHz = (unsigned int)(stockAtLockMHz + 75);
        d.hasMemOffset = true;
        d.memOffsetMHz = 400;
        d.hasPowerLimit = true;
        d.powerLimitPct = 105;
        if (profiles[gi].supportsXbarV2) {
            d.hasXbarOffsetKhz = true; d.xbarOffsetKhz = 45000;
        }
        if (profiles[gi].supportsSysClk) {
            d.hasSysClkOffsetKhz = true; d.sysClkOffsetKhz = 30000;
        }
        if (profiles[gi].supportsVideoClk) {
            d.hasVideoClkOffsetKhz = true; d.videoClkOffsetKhz = 25000;
        }
        d.hasFan = true;
        d.fanMode = FAN_MODE_CURVE;
        d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);

        arm_overdrive(host.world.gpus[0], (unsigned int)(stockAtLockMHz + 120));

        ServiceResponse r1 = host.apply(d);
        if (r1.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "  [gi=%d %s] r1 status=%u msg=%s\n",
                         gi, profiles[gi].name, (unsigned)r1.status, r1.message);
        }
        WIN_SIM_CHECK(r1.status == SERVICE_STATUS_OK, 15703, "generation apply failed");
        host.step_time(25000);
        WIN_SIM_ORACLES(host, 0, 84, "win-gen-apply-1");

        // Apply-on-top-of-apply with shifted ceiling + hard pin (where supported).
        DesiredSettings d2 = d;
        d2.gpuOffsetMHz = 90;
        d2.lockCi = 64;
        const int stock64MHz = effective_stock_khz(host.world.gpus[0], 64) / 1000;
        d2.lockMHz = (unsigned int)(stock64MHz + 90);
        d2.lockMode = profiles[gi].supportsHardPin ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
        arm_overdrive(host.world.gpus[0], (unsigned int)(stock64MHz + 135));

        ServiceResponse r2 = host.apply(d2, SimServiceHost::kSlotAdminA, nullptr,
                                        SERVICE_APPLY_ORIGIN_GUI, true);
        if (r2.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "  [gi=%d %s] r2 status=%u msg=%s (temp=%dC stock64=%d lockMHz=%u)\n",
                         gi, profiles[gi].name, (unsigned)r2.status, r2.message,
                         host.world.gpus[0].effective_temp_c(), stock64MHz, d2.lockMHz);
        }
        WIN_SIM_CHECK(r2.status == SERVICE_STATUS_OK, 15704, "generation apply-on-top failed");
        host.step_time(15000);
        WIN_SIM_ORACLES(host, 0, 84, "win-gen-apply-2");

        // Reset must clear OC before releasing hard pin: peak must never exceed stock peak!
        const int stockPeakMHz = effective_stock_khz(host.world.gpus[0], profiles[gi].pointCount - 1) / 1000;
        arm_overdrive(host.world.gpus[0], (unsigned int)stockPeakMHz);
        ServiceResponse rr = host.reset_gpu();
        WIN_SIM_CHECK(rr.status == SERVICE_STATUS_OK, 15705, "generation reset failed");
        WIN_SIM_ORACLES(host, 0, 86, "win-gen-reset");
    }

    // Blackwell -1005 MHz driver flatten-tail saturation learning -> persistence -> pre-write refusal.
    {
        host.reset_all();
        auto bw = gc_sim::make_blackwell_gb205_profile();
        bw.scalarGpuMinMHz = -2000;
        bw.driverFlattenTailCapKHz = -1005000;
        host.world.add_gpu(bw, 42, 25);
        WIN_SIM_CHECK(host.start_service(), 15706, "blackwell tail-floor start failed");

        // Request a deep UV flatten (~1300 MHz below peak): allowed by advertised -2000 MHz
        // range, physically saturates at -1005 MHz so vf_tail_floor measures and persists it!
        DesiredSettings deep = make_base_desired();
        deep.hasLock = true;
        deep.lockMode = LOCK_MODE_FLATTEN;
        deep.lockCi = 46;
        deep.lockMHz = (unsigned int)(effective_stock_khz(host.world.gpus[0], 46) / 1000);
        ServiceResponse rDeep = host.apply(deep, SimServiceHost::kSlotAdminA, nullptr,
                                           SERVICE_APPLY_ORIGIN_GUI, true);
        (void)rDeep;
        WIN_SIM_CHECK(g_app.vfTailFloor.valid &&
                      g_app.vfTailFloor.effectiveMinKHz <= -960000 &&
                      g_app.vfTailFloor.effectiveMinKHz >= -1035000,
                      15707, "Blackwell -1005 MHz flatten tail floor was not learned");

        WIN_SIM_CHECK(host.restart_service_process(true), 15708,
                      "restart after tail-floor persist failed");
        ServiceResponse snapReload = host.get_snapshot();
        WIN_SIM_CHECK(snapReload.status == SERVICE_STATUS_OK &&
                      snapReload.snapshot.vfTailFloor.effectiveMinKHz <= -960000 &&
                      snapReload.snapshot.vfTailFloor.effectiveMinKHz >= -1035000,
                      15709, "persisted Blackwell tail floor did not reload across restart");

        const int writesBefore = host.world.gpus[0].vfWriteCount;
        ServiceResponse rRefused = host.apply(deep, SimServiceHost::kSlotAdminA, nullptr,
                                              SERVICE_APPLY_ORIGIN_GUI, true);
        WIN_SIM_CHECK(rRefused.status == SERVICE_STATUS_ERROR, 15710,
                      "infeasible deep flatten should be refused pre-write after floor learned");
        WIN_SIM_CHECK(host.world.gpus[0].vfWriteCount == writesBefore, 15711,
                      "pre-write tail-floor refusal must perform zero VF hardware writes");
        WIN_SIM_ORACLES(host, 0, 85, "win-bw-tail-floor");
    }

    // Ampere memory-offset-wipes-VF-table quirk.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(), 45, 25);
        host.world.gpus[0].memoryWipesVfTable = true;
        WIN_SIM_CHECK(host.start_service(), 15712, "ampere quirk start failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 75;
        d.hasMemOffset = true;
        d.memOffsetMHz = 500;
        ServiceResponse r = host.apply(d);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 15713,
                      "Ampere mem-wipes-VF apply failed");
        WIN_SIM_CHECK(applied_vf_delta_khz(host.world.gpus[0], 60) >= 60000, 15714,
                      "Ampere VF curve was lost after memory offset write");
        WIN_SIM_ORACLES(host, 0, 85, "win-ampere-mem-wipe");
    }

    // Fanless Notebook (0 fans): OC + UV succeeds cleanly with zero fan faults.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_fanless_notebook_profile(), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 15715, "fanless notebook start failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 60;
        ServiceResponse r = host.apply(d);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 15716,
                      "fanless notebook OC apply failed");
        WIN_SIM_ORACLES(host, 0, 90, "win-fanless");
    }
    return 0;
}

// ============================================================================
// Suite 2: Closed-Loop Windows Thermal & Fan Overheating Prevention
// ============================================================================
inline int run_suite_2_thermal_fans(SimServiceHost& host) {
    // 2A. Zero-RPM idle -> 95% gaming ramp (across 15s re-verify hysteresis holds!) -> cooldown.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 36, 25);
        host.world.gpus[0].set_workload(18, 5, 5);
        WIN_SIM_CHECK(host.start_service(), 15720, "zero-rpm start failed");

        DesiredSettings d = make_base_desired();
        d.hasFan = true;
        d.fanMode = FAN_MODE_CURVE;
        d.fanAuto = false;
        d.fanCurve = make_safe_curve(true, 1000);
        ServiceResponse r = host.apply(d);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 15721, "zero-rpm curve apply failed");

        host.step_time(20000);
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      15722, "idle zero-RPM should remain in driver AUTO");

        // Ramp to heavy gaming load for 120s — covers multiple 15s re-verify windows.
        host.world.gpus[0].set_workload(290, 95, 80);
        for (int step = 0; step < 24; ++step) {
            host.step_time(5000);
            WIN_SIM_ORACLES(host, 0, 84, "win-zero-rpm-gaming");
            if (host.world.gpus[0].effective_temp_c() >= 55) {
                gc_sim::SimViolation v{};
                WIN_SIM_CHECK(gc_sim::oracle_check_curve_tracks_rising_temp(
                                  host.world.gpus[0], d.fanCurve,
                                  "win-15s-reverify-tracking", v),
                              15723, "fan curve failed to track rising temp across 15s reverify");
            }
        }
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[0].targetDutyPct >= 55,
                      15724, "zero-RPM curve failed to engage manual cooling under 95% load");

        // Cooldown back to idle -> returns cleanly to zero-RPM AUTO.
        host.world.gpus[0].set_workload(15, 4, 4);
        host.step_time(240000);
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      15725, "zero-RPM failed to return to AUTO after cooldown");
        WIN_SIM_ORACLES(host, 0, 84, "win-zero-rpm-cooldown");
    }

    // 2B. Fixed fan external override re-assertion + profile switch chain.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(), 50, 25);
        host.world.gpus[0].set_workload(180, 75, 50);
        WIN_SIM_CHECK(host.start_service(), 15726, "fixed fan start failed");

        DesiredSettings df = make_base_desired();
        df.hasFan = true; df.fanMode = FAN_MODE_FIXED; df.fanAuto = false; df.fanPercent = 65;
        WIN_SIM_CHECK(host.apply(df).status == SERVICE_STATUS_OK, 15727, "fixed 65% apply failed");

        // External tool hijacks fan back to AUTO -> service_runtime_pulse must re-assert!
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
            host.world.gpus[0].fans[f].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
            host.world.gpus[0].fans[f].targetDutyPct = 30;
            host.world.gpus[0].fans[f].measuredDutyPct = 30;
        }
        host.step_time(15000);
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[0].targetDutyPct == 65,
                      15728, "fixed fan runtime did not re-assert after external AUTO hijack");

        // Profile switch chain: Fixed -> Curve A -> Curve B -> OC-only (keeps Curve B) -> Auto -> Reset.
        DesiredSettings dcA = make_base_desired();
        dcA.hasFan = true; dcA.fanMode = FAN_MODE_CURVE; dcA.fanAuto = false;
        dcA.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(dcA).status == SERVICE_STATUS_OK, 15729, "switch to Curve A failed");
        host.step_time(5000);
        WIN_SIM_ORACLES(host, 0, 84, "win-switch-curve-a");

        DesiredSettings dcB = dcA;
        dcB.fanCurve.points[2].fanPercent = 75;
        WIN_SIM_CHECK(host.apply(dcB).status == SERVICE_STATUS_OK, 15730, "switch to Curve B failed");
        host.step_time(5000);

        DesiredSettings ocOnly = make_base_desired();
        ocOnly.hasGpuOffset = true; ocOnly.gpuOffsetMHz = 60;
        WIN_SIM_CHECK(host.apply(ocOnly).status == SERVICE_STATUS_OK, 15731, "OC-only switch failed");
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive, 15732,
                      "ad-hoc OC-only apply unexpectedly dropped active fan curve");
        WIN_SIM_ORACLES(host, 0, 84, "win-switch-oc-only");

        DesiredSettings dAuto = make_base_desired();
        dAuto.hasFan = true; dAuto.fanMode = FAN_MODE_AUTO; dAuto.fanAuto = true;
        WIN_SIM_CHECK(host.apply(dAuto).status == SERVICE_STATUS_OK, 15733, "switch to AUTO failed");
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive && !g_app.fanFixedRuntimeActive &&
                      host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      15734, "switch to AUTO left fan runtime or manual fan orphaned");
        WIN_SIM_ORACLES(host, 0, 86, "win-switch-auto");
    }

    // 2C. 3-fan Lovelace single-fan stall -> AUTO handback; refused AUTO -> emergency 100%!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 66, 25);
        host.world.gpus[0].set_workload(260, 85, 60);
        WIN_SIM_CHECK(host.start_service(), 15735, "stall test start failed");

        DesiredSettings d = make_base_desired();
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15736, "stall curve apply failed");
        host.step_time(4000);

        // Seize ONLY fan #1 out of 3 (0 RPM while commanding >= 55% duty).
        host.world.gpus[0].fans[1].seized = true;
        host.step_time(30000);
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive &&
                      host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[1].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      15737, "3-fan single-fan stall did not hand all fans back to driver AUTO");

        // Now repeat with autoRefused=true -> must command emergency 100% duty!
        host.world.gpus[0].fans[1].seized = false;
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15738, "re-apply before refused-auto");
        host.step_time(4000);
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f)
            host.world.gpus[0].fans[f].autoRefused = true;
        host.world.gpus[0].fans[1].seized = true;
        host.step_time(30000);
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive &&
                      host.world.gpus[0].fans[0].targetDutyPct == 100 &&
                      host.world.gpus[0].fans[2].targetDutyPct == 100,
                      15739, "refused AUTO on stall did not engage emergency 100% fan");
    }

    // 2D. Unsupported getFanControlPolicy_v2 + tach-less GPU still cools safely.
    {
        host.reset_all();
        auto p = gc_sim::make_pascal_gp102_profile();
        p.supportsFanPolicyApi = false;
        p.supportsFanRpmApi = false;
        host.world.add_gpu(p, 58, 25);
        host.world.gpus[0].set_workload(210, 85, 60);
        WIN_SIM_CHECK(host.start_service(), 15739, "tach-less start failed");

        DesiredSettings d = make_base_desired();
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15739, "tach-less apply failed");
        host.step_time(45000);
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive && host.world.gpus[0].effective_temp_c() < 84,
                      15739, "tach-less / no-policy-v2 GPU failed closed-loop cooling");
    }

    // 2E. Failed Apply after writeAttempted while manual fan is active MUST NOT orphan
    //     hardware fan in manual mode: hands back to driver AUTO (or emergency 100% if AUTO refused).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 48, 25);
        host.world.gpus[0].set_workload(260, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 15739, "failed-apply fan-handback start failed");

        DesiredSettings activeFan = make_base_desired();
        activeFan.hasFan = true; activeFan.fanMode = FAN_MODE_FIXED;
        activeFan.fanAuto = false; activeFan.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(activeFan).status == SERVICE_STATUS_OK, 15739,
                      "active low manual fan setup failed");

        // Inject memory write failure on a subsequent Apply -> writeAttempted=true, Apply fails,
        // service_disable_automatic_restore retires active intent: fan MUST return to AUTO!
        host.world.gpus[0].memOffsetWriteFails = true;
        DesiredSettings failApply = make_base_desired();
        failApply.hasMemOffset = true; failApply.memOffsetMHz = 500;
        ServiceResponse rf = host.apply(failApply, SimServiceHost::kSlotAdminA, nullptr,
                                        SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].memOffsetWriteFails = false;
        WIN_SIM_CHECK(rf.status == SERVICE_STATUS_ERROR &&
                      !g_app.fanCurveRuntimeActive && !g_app.fanFixedRuntimeActive &&
                      host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      15739, "failed Apply orphaned manual fan at 35% instead of handing back to AUTO");
        WIN_SIM_ORACLES(host, 0, 86, "win-failed-apply-fan-auto");

        // Repeat with autoRefused=true -> must command emergency 100% duty!
        WIN_SIM_CHECK(host.reset_gpu().status == SERVICE_STATUS_OK, 15739,
                      "reset before refused-auto half of 2E failed");
        WIN_SIM_CHECK(host.apply(activeFan).status == SERVICE_STATUS_OK, 15739,
                      "re-apply low manual fan before refused-auto failed");
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f)
            host.world.gpus[0].fans[f].autoRefused = true;
        host.world.gpus[0].memOffsetWriteFails = true;
        ServiceResponse rf2 = host.apply(failApply, SimServiceHost::kSlotAdminA, nullptr,
                                         SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].memOffsetWriteFails = false;
        WIN_SIM_CHECK(rf2.status == SERVICE_STATUS_ERROR &&
                      !g_app.fanCurveRuntimeActive && !g_app.fanFixedRuntimeActive &&
                      host.world.gpus[0].fans[0].targetDutyPct == 100,
                      15739, "failed Apply with refused AUTO did not command emergency 100% fan");
    }
    return 0;
}

// Helper: persist a real profile slot 1 + [profiles] logon_slot=1 + [gpu] for AdminA
// using Green Curve's real profile serializer and GPU identity formatter.
inline bool write_admin_logon_profile_ini(int gpuOffsetMHz, int excludeLow,
                                          int lockCi, unsigned int lockMHz,
                                          bool zeroRpmCurve,
                                          const GpuAdapterInfo& gpu,
                                          const gc_sim::VirtualGpuDevice& vgpu) {
    char cfgPath[MAX_PATH] = {};
    std::snprintf(cfgPath, sizeof(cfgPath), "%s\\Green Curve\\%s",
                  win_sim_rt::rt().sessions[SimServiceHost::kSlotAdminA].localAppDataA,
                  CONFIG_FILE_NAME);
    DesiredSettings d = make_base_desired();
    d.hasGpuOffset = true;
    d.gpuOffsetMHz = gpuOffsetMHz;
    d.gpuOffsetExcludeLowCount = excludeLow;
    for (int i = 10; i < vgpu.profile.pointCount && i < VF_NUM_POINTS; ++i) {
        d.hasCurvePoint[i] = 1;
        d.curvePointFromGpuOffset[i] = 1;
        const int comp = (i < excludeLow) ? 0 : gpuOffsetMHz;
        int mhz = effective_stock_khz(vgpu, i) / 1000 + comp;
        if (lockCi >= 0 && i >= lockCi) mhz = (int)lockMHz;
        d.curvePointMHz[i] = (unsigned int)(mhz > 135 ? mhz : 135);
    }
    if (lockCi >= 0) {
        d.hasLock = true;
        d.lockMode = LOCK_MODE_FLATTEN;
        d.lockCi = lockCi;
        d.lockMHz = lockMHz;
    }
    d.hasFan = true;
    d.fanMode = FAN_MODE_CURVE;
    d.fanAuto = false;
    d.fanCurve = make_safe_curve(zeroRpmCurve, 1000);
    char err[256] = {};
    const bool prevSvc = g_app.isServiceProcess;
    g_app.isServiceProcess = false;
    const bool saved = save_profile_to_config(cfgPath, 1, &d, err, sizeof(err));
    g_app.isServiceProcess = prevSvc;
    if (!saved) {
        std::fprintf(stderr, "  [write_admin_logon_profile_ini] save failed: %s\n", err);
        return false;
    }
    if (!gc_WritePrivateProfileStringUtf8("profiles", "logon_slot", "1", cfgPath)) return false;
    ConfiguredGpuSelection sel{};
    sel.stableIdentityPresent = 1;
    sel.legacyIndex = 0;
    sel.identity = gpu;
    sel.locationRole = configured_gpu_location_role_for_selection(&gpu, g_app.adapters, g_app.adapterCount);
    char gpuSec[512] = {};
    if (!format_configured_gpu_selection_section("gpu", &sel, gpuSec, sizeof(gpuSec),
                                                 err, sizeof(err))) return false;
    // Append [gpu] section cleanly.
    FILE* f = std::fopen(cfgPath, "ab");
    if (!f) return false;
    std::fprintf(f, "\r\n%s\r\n", gpuSec);
    std::fclose(f);
    (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr, cfgPath);
    return true;
}

// ============================================================================
// Suite 3: Hot Boot (82 C) & Very Cold Boot (15 C) Windows Logon Restore
// ============================================================================
inline int run_suite_3_hot_cold_boot(SimServiceHost& host) {
    // 3A. Hot boot at 82 C under 90% load with zero-RPM logon curve -> immediate cooling!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 82, 30);
        host.world.gpus[0].set_workload(270, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 15740, "hot boot start failed");
        WIN_SIM_CHECK(write_admin_logon_profile_ini(60, 10, -1, 0, true, g_app.selectedGpu,
                                                    host.world.gpus[0]),
                      15741, "write hot-boot logon ini failed");

        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, SimServiceHost::kSlotAdminA, 4100);
        ServiceRequest hreq{};
        hreq.magic = SERVICE_PROTOCOL_MAGIC;
        hreq.version = SERVICE_PROTOCOL_VERSION;
        hreq.command = SERVICE_CMD_LOGON_HANDOFF;
        hreq.flags = service_request_flags_for_command(SERVICE_CMD_LOGON_HANDOFF, false);
        hreq.callerPid = caller.pid;
        hreq.applyOrigin = SERVICE_APPLY_ORIGIN_LOGON;
        ServiceResponse hresp = host.exec_request(hreq, caller);
        WIN_SIM_CHECK(hresp.status == SERVICE_STATUS_OK, 15742, "hot-boot logon handoff failed");

        host.drain_lifecycle();
        host.step_time(30000);
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive &&
                      host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[0].targetDutyPct >= 75 &&
                      host.world.gpus[0].effective_temp_c() <= 83,
                      15743, "hot boot at 82 C failed to engage immediate manual cooling");
        WIN_SIM_ORACLES(host, 0, 86, "win-hot-boot-82c");
    }

    // 3B. Very Cold Boot at 15 C: both pre-tail-overflow safe refusal AND feasible restore!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(), 45, 25);
        WIN_SIM_CHECK(host.start_service(), 15744, "cold boot warm setup failed");
        const int warmStock60MHz = effective_stock_khz(host.world.gpus[0], 60) / 1000;
        const GpuAdapterInfo savedGpu = g_app.selectedGpu;

        WIN_SIM_CHECK(write_admin_logon_profile_ini(75, 0, 60, (unsigned int)(warmStock60MHz + 75),
                                                    false, savedGpu, host.world.gpus[0]),
                      15745, "write cold-boot overflow ini failed");
        WIN_SIM_CHECK(host.reboot_machine(15, 10, true), 15745, "cold reboot 15 C failed");
        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, SimServiceHost::kSlotAdminA, 4101);
        ServiceRequest hreq{};
        hreq.magic = SERVICE_PROTOCOL_MAGIC;
        hreq.version = SERVICE_PROTOCOL_VERSION;
        hreq.command = SERVICE_CMD_LOGON_HANDOFF;
        hreq.flags = service_request_flags_for_command(SERVICE_CMD_LOGON_HANDOFF, false);
        hreq.callerPid = caller.pid;
        hreq.applyOrigin = SERVICE_APPLY_ORIGIN_LOGON;
        WIN_SIM_CHECK(host.exec_request(hreq, caller).status == SERVICE_STATUS_OK, 15746,
                      "cold-boot overflow handoff failed");
        const int vfWritesBefore = host.world.gpus[0].vfWriteCount;
        const int scalarWritesBefore = host.world.gpus[0].scalarGpuWriteCount;
        const int lockWritesBefore = host.world.gpus[0].lockWriteCount;
        const int memWritesBefore = host.world.gpus[0].scalarMemWriteCount;
        host.world.faultScheduler.traceCount = 0;
        host.world.faultScheduler.traceHead = 0;
        host.drain_lifecycle();
        DWORD coldLockout = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        const bool lockedOut = service_auto_restore_is_locked_out(&coldLockout);
        WIN_SIM_CHECK(host.world.gpus[0].all_fans_auto(),
                      15747, "cold-boot overflow refusal left a manual fan orphaned");
        if (host.world.gpus[0].vfWriteCount != vfWritesBefore ||
            host.world.gpus[0].scalarGpuWriteCount != scalarWritesBefore ||
            host.world.gpus[0].lockWriteCount != lockWritesBefore ||
            host.world.gpus[0].scalarMemWriteCount != memWritesBefore) {
            std::fprintf(stderr,
                         "  [15747 detail] dVf=%d dScalar=%d dLock=%d dMem=%d lockedOut=%d fail='%s'\n",
                         host.world.gpus[0].vfWriteCount - vfWritesBefore,
                         host.world.gpus[0].scalarGpuWriteCount - scalarWritesBefore,
                         host.world.gpus[0].lockWriteCount - lockWritesBefore,
                         host.world.gpus[0].scalarMemWriteCount - memWritesBefore,
                         lockedOut ? 1 : 0, g_serviceAutoApplyFailure.detail);
        }
        WIN_SIM_CHECK(host.world.gpus[0].vfWriteCount == vfWritesBefore &&
                      host.world.gpus[0].scalarGpuWriteCount == scalarWritesBefore &&
                      host.world.gpus[0].lockWriteCount == lockWritesBefore &&
                      host.world.gpus[0].scalarMemWriteCount == memWritesBefore,
                      15747, "cold-boot overflow refusal mutated GPU clocks before refusing");
        WIN_SIM_CHECK(host.world.gpus[0].scalarGpuOffsetP0MHz == 0 &&
                      host.world.gpus[0].scalarMemOffsetP0EffMHz == 0 &&
                      !host.world.gpus[0].pinActive &&
                      !g_serviceHasActiveDesired &&
                      !lockedOut,
                      15747, "cold-boot overflow pre-write refusal must keep stock, no ownership, and no write-failure lockout");
        WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY,
                      15747, "cold-boot overflow pre-write refusal did not record SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY");
        WIN_SIM_ORACLES(host, 0, 85, "win-cold-boot-overflow");

        // Feasible cold-boot profile with headroom (warmStock60 + 160) -> applies cleanly!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(), 15, 10);
        WIN_SIM_CHECK(host.start_service(), 15748, "cold boot feasible start failed");
        WIN_SIM_CHECK(write_admin_logon_profile_ini(75, 10, 60, (unsigned int)(warmStock60MHz + 160),
                                                    false, g_app.selectedGpu, host.world.gpus[0]),
                      15748, "write cold-boot feasible ini failed");
        ServiceClientIdentity c2{};
        host.fill_caller_from_slot(c2, SimServiceHost::kSlotAdminA, 4102);
        hreq.callerPid = c2.pid;
        WIN_SIM_CHECK(host.exec_request(hreq, c2).status == SERVICE_STATUS_OK, 15748,
                      "cold-boot feasible handoff failed");
        host.drain_lifecycle();
        WIN_SIM_CHECK(g_serviceHasActiveDesired && g_app.fanCurveRuntimeActive,
                      15749, "feasible 15 C cold-boot logon restore did not apply");
        host.world.gpus[0].set_workload(260, 95, 70);
        host.step_time(45000);
        WIN_SIM_ORACLES(host, 0, 84, "win-cold-boot-warmed");
    }
    return 0;
}

// ============================================================================
// Suite 4: Standby/Resume, Wake-Window Fan Stash, Fast Startup, & Crash Handback
// ============================================================================
inline int run_suite_4_standby_crash(SimServiceHost& host) {
    // 4A. Normal standby/resume restores OC + fan curve after hardware stock reset.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 45, 25);
        WIN_SIM_CHECK(host.start_service(), 15750, "standby test start failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasMemOffset = true; d.memOffsetMHz = 300;
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15751, "pre-standby apply failed");

        host.suspend_and_resume(600000ull, 30, true);
        host.world.gpus[0].set_workload(250, 90, 70);
        host.step_time(25000);
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive &&
                      applied_vf_delta_khz(host.world.gpus[0], 60) >= 60000,
                      15752, "standby resume did not restore OC + fan curve");
        WIN_SIM_ORACLES(host, 0, 84, "win-standby-resume");
    }

    // 4B. Wake-window fan stash: transient fault replays on resume; confirmed stall does NOT!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 55, 25);
        WIN_SIM_CHECK(host.start_service(), 15753, "stash test start failed");

        DesiredSettings d = make_base_desired();
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15754, "stash pre-apply failed");

        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f)
            host.world.gpus[0].fans[f].writeRefused = true;
        host.step_time(20000);
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive && g_serviceStandbyFanStash.valid,
                      15755, "wake-window transient fan fault did not stash fan curve");

        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f)
            host.world.gpus[0].fans[f].writeRefused = false;
        host.world.suspend_for(60000ull, 34, true);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMEAUTOMATIC, nullptr, nullptr);
        service_lifecycle_attempt_standby_restore();
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive, 15756,
                      "standby resume did not replay stashed fan curve after transient fault");

        // Confirmed hardware fan stall during standby window must NOT be stashed/replayed!
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        host.world.gpus[0].gpuTempMilliC = 65000;
        host.world.gpus[0].fans[0].seized = true;
        host.step_time(30000);
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive && !g_serviceStandbyFanStash.valid,
                      15757, "confirmed fan stall must NEVER be stashed for standby replay");
        host.world.gpus[0].fans[0].seized = false;
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMEAUTOMATIC, nullptr, nullptr);
        service_lifecycle_attempt_standby_restore();
        WIN_SIM_CHECK(!g_app.fanCurveRuntimeActive, 15758,
                      "confirmed fan stall was unexpectedly replayed on standby resume");
    }

    // 4C. Fast Startup (PBT_APMSUSPEND followed by kernel boot session rotation without resume).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 15759, "fast-startup setup failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 60;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanAuto = false; d.fanPercent = 50;
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15760, "fast-startup apply failed");

        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        WIN_SIM_CHECK(host.reboot_machine(28, 22, false), 15761, "fast-startup reboot failed");
        DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        WIN_SIM_CHECK(!service_auto_restore_is_locked_out(&lockoutReason), 15762,
                      "Fast Startup falsely latched auto-restore lockout");
        WIN_SIM_ORACLES(host, 0, 85, "win-fast-startup");
    }

    // 4D. Unclean crash (abrupt same-boot service kill with 30% manual fan stranded) -> handback!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 55, 25);
        host.world.gpus[0].set_workload(240, 85, 60);
        WIN_SIM_CHECK(host.start_service(), 15763, "crash-handback setup failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanAuto = false; d.fanPercent = 30;
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15763, "crash-handback apply failed");
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[0].targetDutyPct == 30,
                      15763, "expected 30% manual fan before simulated crash");

        WIN_SIM_CHECK(host.restart_service_process(false), 15764,
                      "post-crash service restart failed");
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      applied_vf_delta_khz(host.world.gpus[0], 60) == 0,
                      15764, "startup ownership handback failed to release 30% manual fan & OC");
        WIN_SIM_ORACLES(host, 0, 85, "win-crash-handback");
    }
    return 0;
}

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_CORE_H
