// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Extended integrated Linux daemon simulation scenarios (assertion codes 20695-15699, 20900-15925):
//   - Repeated start/stop/crash/restart mutex-lifetime verification (Finding 4)
//   - Emergency fan-handback permutations (Finding 1 exact 3-fan Lovelace repros)
//   - True failed hardware rollback vs successful rollback (Finding 10)
//   - Systematic transaction-level fault sweep (Finding 11)
//   - Deterministic concurrency & lifecycle interleavings (Finding 12)
//   - Hardware-model fidelity & 3-adapter rig (Finding 13 + multi-GPU)
//   - Canonical cross-platform differential summary line (GC_SIM_DUMP_DIFF=1)

#ifndef GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_EXT_H
#define GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_EXT_H

#if !defined(_WIN32)

#include "linux_full_sim_scenarios.h"
#include "sim_reference_model.h"
#include <cstdlib>

namespace linux_sim {

inline int run_suite_extended_coverage(SimDaemonHost& host) {
    // 1. Finding 4: repeated start/stop/crash/restart verifying mutex lifecycle
    //    (zero double-init UB, zero leaked worker threads, preserved disk state).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 46, 25);
        for (int iter = 0; iter < 8; ++iter) {
            if (!host.start_daemon()) return 20900;
            DesiredSettings d = make_base_desired();
            d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 50 + iter;
            if (host.apply(d).status != SERVICE_STATUS_OK) return 20901;
            const bool clean = (iter % 2 == 0);
            host.stop_daemon(clean);
            if (host.daemonLockInitialized || host.workerRunning) return 20902;
        }
        // Final clean restart must release any fan left by the last crash iteration.
        linux_sim_rt::disk().hasStartup = true;
        linux_sim_rt::disk().startup.magic = LINUX_DAEMON_STARTUP_MAGIC;
        linux_sim_rt::disk().startup.version = LINUX_DAEMON_STARTUP_VERSION;
        linux_sim_rt::disk().startup.mode = SERVICE_STARTUP_POLICY_NONE;
        if (!host.start_daemon()) return 20903;
        if (!host.world.gpus[0].all_fans_auto()) return 20904;
        host.stop_daemon(true);
    }

    // 2. Finding 1: Exact 3-fan Lovelace emergency-handback permutations on Linux
    //    (fan 0 refuses manual, fan 2 refuses Auto -> fan 0/1 Auto, fan 2 100%;
    //     fan 2 refuses both -> fan 0/1 Auto, fanFault=FAILED, marker retained!).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 52, 25);
        host.world.gpus[0].set_workload(260, 95, 70);
        if (!host.start_daemon()) return 20905;
        DesiredSettings fixed35 = make_base_desired();
        fixed35.hasFan = true; fixed35.fanMode = FAN_MODE_FIXED; fixed35.fanPercent = 35;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 20906;
        host.step_time(6000);
        host.world.gpus[0].fans[0].writeRefused = true;
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.gpus[0].fans[1].seized = true;
        host.step_time(30000);
        ServiceResponse snap = host.get_snapshot();
        if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW ||
            host.world.gpus[0].fans[1].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW ||
            host.world.gpus[0].fans[2].policy != NVML_FAN_POLICY_MANUAL ||
            host.world.gpus[0].fans[2].targetDutyPct != 100 ||
            snap.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_EMERGENCY_MAX ||
            !host.ctl.fanOwnershipMarkerCommitted)
            return 20907;
        host.stop_daemon(true);

        // Variant 2: fan 2 refuses BOTH Auto and manual writes -> PARTIAL -> FAILED wire!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 52, 25);
        host.world.gpus[0].set_workload(260, 95, 70);
        if (!host.start_daemon()) return 20908;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 20908;
        host.step_time(6000);
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.gpus[0].fans[2].writeRefused = true;
        host.world.gpus[0].fans[1].seized = true;
        host.step_time(30000);
        ServiceResponse snapFail = host.get_snapshot();
        if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW ||
            host.world.gpus[0].fans[1].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW ||
            host.world.gpus[0].fans[2].targetDutyPct != 35 ||
            snapFail.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
            !host.ctl.fanOwnershipMarkerCommitted ||
            std::strstr(snapFail.snapshot.fanFault.detail, "f3:") == nullptr)
            return 20909;
        host.stop_daemon(true);
    }

    // 3. Finding 10: Distinct SUCCESSFUL rollback after failed ACTIVE persistence,
    //    AND TRUE FAILED hardware rollback (rollback VF write fails)!
    {
        // 3a. Successful rollback: initial write succeeds -> ACTIVE persist fails ->
        //     rollback restores stock (0 mem offset, Auto fan) -> no ACTIVE record!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
        if (!host.start_daemon()) return 20910;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasMemOffset = true; d.memOffsetMHz = 300;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 60;
        linux_sim_rt::disk().failActiveStore = true;
        const ServiceResponse rOkRb = host.apply(d);
        linux_sim_rt::disk().failActiveStore = false;
        if (rOkRb.status == SERVICE_STATUS_OK) return 20911;
        if (linux_sim_rt::disk().hasState &&
            linux_sim_rt::disk().state.state == LINUX_DAEMON_RECORD_ACTIVE)
            return 20912;
        if (host.world.gpus[0].scalarMemOffsetP0EffMHz != 0 ||
            !host.world.gpus[0].all_fans_auto())
            return 20913;
        host.stop_daemon(true);

        // 3b. True FAILED rollback: initial mem+VF write succeeds -> ACTIVE persist fails ->
        //     scheduled fault fails the rollback write! MUST record UNCERTAIN, release fan,
        //     restrict auto-restore, and recover via explicit Reset.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
        if (!host.start_daemon()) return 20914;
        const int rbFaultRule = host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 2, 2, 0);
        linux_sim_rt::disk().failActiveStore = true;
        const ServiceResponse rFailRb = host.apply(d);
        linux_sim_rt::disk().failActiveStore = false;
        if (rFailRb.status == SERVICE_STATUS_OK) return 20915;
        if (!host.world.faultScheduler.rule_triggered(rbFaultRule)) return 20916;
        if (!host.ctl.stateUncertain ||
            !linux_sim_rt::disk().hasState ||
            linux_sim_rt::disk().state.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
            !host.world.gpus[0].all_fans_auto())
            return 20917;
        // Explicit Reset clears uncertainty and restores stock!
        if (host.reset_gpu().status != SERVICE_STATUS_OK || host.ctl.stateUncertain ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 0)
            return 20918;
        host.stop_daemon(true);
    }

    // 4. Finding 11/12/13: Scheduled fault sweep, metamorphic checks, fidelity & 3-GPU rig.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 40, 25);
        host.world.add_gpu(gc_sim::make_fanless_notebook_profile(3), 45, 25);
        host.world.add_gpu(gc_sim::make_unsupported_future_profile(6), 44, 25);
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
            host.world.gpus[0].fans[f].fanRampPctPerSec = 30;
        }
        host.world.gpus[0].sensorLagTauMs = 3000;
        host.world.gpus[0].set_workload(240, 96, 80);
        if (!host.start_daemon()) return 20919;
        ServiceResponse snap = host.get_snapshot();
        if (snap.snapshot.adapterCount != 3) return 20920;

        DesiredSettings curve = make_base_desired();
        curve.hasFan = true; curve.fanMode = FAN_MODE_CURVE;
        curve.fanCurve = make_safe_fan_curve(false, 3, 6);
        if (host.apply(curve, &snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK) return 20921;
        host.step_time(60000);
        if (host.world.gpus[0].fans[0].measuredDutyPct < 55 ||
            host.world.gpus[1].totalHardwareWrites != 0 ||
            host.world.gpus[2].totalHardwareWrites != 0)
            return 20922;
        // Metamorphic double-Apply and double-Reset idempotence.
        if (host.apply(curve, &snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            host.reset_gpu(&snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            host.reset_gpu(&snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            !host.world.gpus[0].all_fans_auto())
            return 20923;
        host.stop_daemon(true);
    }

    // 5. Finding E: Linux non-resetting selective-to-uniform GPU offset transition
    //    (Turing TU102: +90 excl=10 -> +66 resetOc=false) MUST NOT spike above
    //    2130 MHz AND must clear upper VF deltas instead of stacking!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        host.world.gpus[0].set_workload(220, 95, 70);
        if (!host.start_daemon()) return 20926;
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90; sel.gpuOffsetExcludeLowCount = 10;
        if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20926;
        DesiredSettings uni = make_base_desired();
        uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66; uni.gpuOffsetExcludeLowCount = 0;
        const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
        host.world.gpus[0].overdriveExcursionCount = 0;
        host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
        const ServiceResponse ur = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].monitorOverdrive = false;
        const int lastCi = host.world.gpus[0].top_point();
        const int remVfKHz = vf_graphics_offset_khz(
            host.world.gpus[0].profile.backend, host.world.gpus[0].rawControlDelta[lastCi]);
        if (ur.status != SERVICE_STATUS_OK ||
            host.world.gpus[0].overdriveExcursionCount != 0 ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 66 ||
            remVfKHz != 0)
            return 20927;
        host.stop_daemon(true);

        // Mixed-sign curve on Turing: positive +90 excl=35 plus negative
        // explicit absolute point 32 (base-15) -> uniform +66 violates
        // monotonicity (base[31]+66 > point 32) so it MUST refuse safely
        // without overdrive or losing point 32; feasible uniform 0 and -30
        // MUST succeed with scalar=0, vf[lastCi]=uni*1000, and point 32 intact!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        host.world.gpus[0].set_workload(220, 95, 70);
        if (!host.start_daemon()) return 20928;
        ServiceResponse s0 = host.get_snapshot();
        DesiredSettings mix = make_base_desired();
        mix.hasGpuOffset = true; mix.gpuOffsetMHz = 90; mix.gpuOffsetExcludeLowCount = 35;
        mix.hasCurvePoint[32] = true;
        mix.curvePointMHz[32] = s0.snapshot.curve[32].freq_kHz / 1000u - 15u;
        if (host.apply(mix, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20928;
        const unsigned int mixCeil = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
        host.world.gpus[0].overdriveExcursionCount = 0;
        host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz = mixCeil;
        const ServiceResponse mr = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].monitorOverdrive = false;
        VFCurvePoint liveMix[VF_NUM_POINTS]{};
        host.world.gpus[0].evaluate_live_curve(liveMix, nullptr, nullptr);
        const unsigned int pt32TargetKHz = mix.curvePointMHz[32] * 1000u;
        const unsigned int pt32TolKHz = host.world.gpus[0].profile.boostBinStepKHz + 5000u;
        const int remNegKHz = vf_graphics_offset_khz(
            host.world.gpus[0].profile.backend, host.world.gpus[0].rawControlDelta[32]);
        if (mr.status == SERVICE_STATUS_OK ||
            host.world.gpus[0].overdriveExcursionCount != 0 ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
            liveMix[32].freq_kHz + pt32TolKHz < pt32TargetKHz ||
            liveMix[32].freq_kHz > pt32TargetKHz + pt32TolKHz ||
            remNegKHz >= 0)
            return 20929;
        for (int okOff : {0, -30}) {
            DesiredSettings okUni = make_base_desired();
            okUni.hasGpuOffset = true; okUni.gpuOffsetMHz = okOff;
            const ServiceResponse okr = host.apply(okUni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            host.world.gpus[0].evaluate_live_curve(liveMix, nullptr, nullptr);
            if (okr.status != SERVICE_STATUS_OK ||
                host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
                vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                       host.world.gpus[0].rawControlDelta[lastCi]) != okOff * 1000 ||
                liveMix[32].freq_kHz + pt32TolKHz < pt32TargetKHz ||
                liveMix[32].freq_kHz > pt32TargetKHz + pt32TolKHz)
                return 20929;
        }
        // Pre-write refusal when VF curve becomes unreadable over selective offset!
        host.world.gpus[0].vfControlFails = true;
        host.world.gpus[0].vfStatusFails = true;
        if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK)
            return 20930;
        host.world.gpus[0].vfControlFails = false;
        host.world.gpus[0].vfStatusFails = false;
        host.stop_daemon(true);

        // Pre-write refusal specifically for non-resetting positive scalar over
        // owned selective VF offset when VF snapshot is unreadable.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 20930;
        if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20930;
        const int scalarBefore = host.world.gpus[0].scalarGpuWriteCount;
        host.world.gpus[0].vfControlFails = true;
        const ServiceResponse refusedScalar =
            host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].vfControlFails = false;
        if (refusedScalar.status == SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarGpuWriteCount != scalarBefore)
            return 20931;
        host.stop_daemon(true);
    }

    // 6. Finding F (Linux integrated): temporary policy read failure -> manual
    //    policy + failed emergency duty -> unsupported readback -> no false Auto
    //    and no stranded 35% manual fan; variant 2: emergency succeeds -> EMERG.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20932;
        DesiredSettings fixed35 = make_base_desired();
        fixed35.hasFan = true; fixed35.fanMode = FAN_MODE_FIXED; fixed35.fanPercent = 35;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 20932;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int r1 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        const int r2 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        const int r3 = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        FanEmergencyHandbackReport rep{};
        const bool ok = linux_backend_emergency_fan_handback(&host.ctl.gpu, &rep);
        if (!fs.rule_triggered(r1) || !fs.rule_triggered(r2) || !fs.rule_triggered(r3))
            return 20933;
        // Variant 1 recovers fan 2 back to verified Auto (NOT stranded at 35% manual!).
        if (!ok || host.world.gpus[0].fans[2].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW)
            return 20934;
        // Variant 2: emergency speed write succeeds while policy read returns unsupported.
        host.world.gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[2].targetDutyPct = 35;
        fs.clear_rules();
        const int r4 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        const int r5 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        FanEmergencyHandbackReport rep2{};
        const bool ok2 = linux_backend_emergency_fan_handback(&host.ctl.gpu, &rep2);
        if (!fs.rule_triggered(r4) || !fs.rule_triggered(r5) ||
            ok2 || rep2.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
            rep2.emergencyVerifiedCount != 1 ||
            host.world.gpus[0].fans[2].policy != NVML_FAN_POLICY_MANUAL ||
            host.world.gpus[0].fans[2].targetDutyPct != 100)
            return 20935;
        host.stop_daemon(true);
    }

    // 7. Finding G: Exact 2-fan Turing shutdown regression! Fan 1 refuses Auto,
    //    fan 0 fails first setFanSpeed_v2 write -> stop_daemon(true) MUST keep
    //    fan 0 in AUTO (never dragged back to manual 35%!), set fan 1 to 100%,
    //    and retain the fan ownership marker on disk!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20936;
        DesiredSettings fixed35 = make_base_desired();
        fixed35.hasFan = true; fixed35.fanMode = FAN_MODE_FIXED; fixed35.fanPercent = 35;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 20936;
        host.world.gpus[0].fans[1].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetFanSpeed_v2", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 0);
        host.stop_daemon(true);
        if (host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW ||
            host.world.gpus[0].fans[1].policy != NVML_FAN_POLICY_MANUAL ||
            host.world.gpus[0].fans[1].targetDutyPct != 100 ||
            !linux_sim_rt::disk().hasFanMarker)
            return 20937;
    }

    // 8. Bonus defect regression (seed 97 step 55): linux_apply_reset_baseline()
    //    must reset VF curve BEFORE releasing locked clocks even if a hardware
    //    pin is active with no committed pin recorded in previousIntent.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 63, 25);
        host.world.gpus[0].set_workload(245, 98, 80);
        if (!host.start_daemon()) return 20938;
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 60; sel.gpuOffsetExcludeLowCount = 10;
        if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20938;
        // Simulate an active hardware pin at 2145 MHz not reflected in previousIntent.
        host.world.gpus[0].pinActive = true;
        host.world.gpus[0].pinMinMHz = 2145;
        host.world.gpus[0].pinMaxMHz = 2145;
        host.world.gpus[0].overdriveExcursionCount = 0;
        host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz = 2145;
        DesiredSettings rstReq = make_base_desired();
        rstReq.hasFan = true; rstReq.fanMode = FAN_MODE_AUTO; rstReq.fanAuto = true;
        const ServiceResponse rr = host.apply(rstReq, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        host.world.gpus[0].monitorOverdrive = false;
        if (rr.status != SERVICE_STATUS_OK ||
            host.world.gpus[0].overdriveExcursionCount != 0)
            return 20939;
        host.stop_daemon(true);
    }

    // 8b. Findings J, K, N on Linux: RESET_HARDWARE/NO_PROGRESS + applied
    //     tracking, lock-order oracle under real g_lock/g_fanWakeMutex,
    //     frozen sensor plausibility, and historical excursion preservation.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20940;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int rstRule = fs.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_RESET_HARDWARE, 1, 1, 0);
        const int npRule = fs.add_api_fault(
            "nvmlDeviceSetPowerManagementLimit", gc_sim::SIM_FAULT_NO_PROGRESS, 1, 1, 0,
            -1, gc_sim::SIM_FAULT_OP_WRITE, 4000);
        const unsigned long long t0 = host.world.monotonicMs;
        DesiredSettings ocBase = make_base_desired();
        ocBase.hasGpuOffset = true; ocBase.gpuOffsetMHz = 60;
        if (host.apply(ocBase).status != SERVICE_STATUS_OK) return 20940;
        DesiredSettings mp = make_base_desired();
        mp.hasMemOffset = true; mp.memOffsetMHz = 200;
        mp.hasPowerLimit = true; mp.powerLimitPct = 95;
        const ServiceResponse rj = host.apply(mp);
        if (rj.status == SERVICE_STATUS_OK ||
            !fs.rule_applied(rstRule) || !fs.rule_applied(npRule) ||
            host.world.monotonicMs < t0 + 4000ull ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0)
            return 20941;
        // Finding K: Verify Linux lock-order oracle stayed clean across real g_lock.
        gc_sim::SimViolation lv{};
        if (!gc_sim::oracle_check_lock_order(host.world.lockOracle, "lnx-lock-order", lv))
            return 20508;
        // And it can fail: the daemon's own locks are the ones it watches.
        gc_sim::LockOrderOracle& watch = host.world.lockOracle;
        linux_sim_rt::sim_mutex_lock(linux_sim_rt::tracked_fan_wake_lock_ptr());
        linux_sim_rt::linux_check_disk("self-test");
        linux_sim_rt::sim_mutex_lock(linux_sim_rt::tracked_daemon_lock_ptr());
        linux_sim_rt::sim_mutex_unlock(linux_sim_rt::tracked_daemon_lock_ptr());
        linux_sim_rt::sim_mutex_unlock(linux_sim_rt::tracked_fan_wake_lock_ptr());
        linux_sim_rt::linux_check_disk("self-test, nothing held");
        const bool watched = watch.diskIoUnderAppLockCount == 1 && watch.inversionCount == 1;
        watch.reset();
        if (!watched) return 20947;
        // Finding N: Frozen sensor + historical excursion preservation.
        auto& gN = host.world.gpus[0];
        gN.reset_thermal_window();
        gN.gpuTempMilliC = 65000;
        gN.sensorFrozen = true; gN.sensorFrozenTempC = 45;
        gN.set_workload(280, 98, 80);
        for (unsigned int f = 0; f < gN.profile.fanCount; ++f) {
            gN.fans[f].policy = NVML_FAN_POLICY_MANUAL;
            gN.fans[f].targetDutyPct = 30;
        }
        gN.step_thermal(50000);
        gc_sim::SimViolation nv{};
        if (gc_sim::oracle_check_sensor_plausibility(
                gN, gN.reported_sensor_temp_c(), 15, "lnx-frozen-sensor", nv))
            return 20942;
        for (unsigned int f = 0; f < gN.profile.fanCount; ++f) {
            gN.fans[f].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        }
        gN.set_workload(15, 5, 5);
        gN.step_thermal(90000);
        gc_sim::SimViolation hv{};
        if (gN.effective_temp_c() > 86 ||
            gc_sim::oracle_check_thermal_safety(gN, 86, "lnx-hist-excursion", hv)) {
            std::fprintf(stderr, "lnx-15943 cur=%dC peak=%dC histUnder=%d above92=%llums\n",
                         gN.effective_temp_c(), (gN.windowPeakTempMilliC + 500) / 1000,
                         gN.windowExcursionUnderCooling ? 1 : 0, gN.windowAbove92CMs);
            return 20943;
        }
        host.stop_daemon(true);
    }

    // 8b (Third review B): SILENT_NOOP emergency speed write during orderly
    // Linux shutdown after policy readback failure MUST trigger bounded Auto
    // recovery rather than stranding fan 0 at manual 35%.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20986;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanPercent = 35;
        if (host.apply(f35).status != SERVICE_STATUS_OK) return 20986;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int rPol = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 0);
        const int rNoop = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                           gc_sim::SIM_FAULT_SILENT_NOOP, 1, 1, 0, 0);
        host.stop_daemon(true);
        if (!fs.rule_triggered(rPol) || !fs.rule_triggered(rNoop) ||
            host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW)
            return 20986;
    }

    // 8c (Third review C): Transient nvmlDeviceGetNumFans failure during
    // Linux orderly shutdown MUST use identity-verified lastKnownFanCount.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20987;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanPercent = 35;
        if (host.apply(f35).status != SERVICE_STATUS_OK) return 20987;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int rCnt = fs.add_api_fault("nvmlDeviceGetNumFans",
                                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        host.stop_daemon(true);
        if (!fs.rule_triggered(rCnt) || !host.world.gpus[0].all_fans_auto())
            return 20987;
    }

    // 8d (Third review D): Complete 6-way selective->uniform sign matrix on
    // Turing TU102 and Pascal GP102 (+90/+66, +90/0, +90/-30, -90/+66, -90/0, -90/-30).
    {
        const struct SignCase { int outOff; int inOff; int code; } cases[] = {
            { 90,  66, 20988},
            { 90,   0, 20989},
            { 90, -30, 20990},
            {-90,  66, 20991},
            {-90,   0, 20992},
            {-90, -30, 20993},
        };
        for (int gen = 0; gen < 2; ++gen) {
            for (const auto& c : cases) {
                host.reset_all();
                host.world.add_gpu(gen == 0 ? gc_sim::make_turing_tu102_profile(1)
                                            : gc_sim::make_pascal_gp102_profile(1), 50, 25);
                host.world.gpus[0].set_workload(220, 95, 70);
                if (!host.start_daemon()) return c.code;
                DesiredSettings sel = make_base_desired();
                sel.hasGpuOffset = true; sel.gpuOffsetMHz = c.outOff;
                sel.gpuOffsetExcludeLowCount = 10;
                if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                    return c.code;
                DesiredSettings uni = make_base_desired();
                uni.hasGpuOffset = true; uni.gpuOffsetMHz = c.inOff;
                const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
                host.world.gpus[0].overdriveExcursionCount = 0;
                host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
                host.world.gpus[0].monitorOverdrive = true;
                host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
                const ServiceResponse ur = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
                host.world.gpus[0].monitorOverdrive = false;
                if (ur.status != SERVICE_STATUS_OK ||
                    host.world.gpus[0].overdriveExcursionCount > 0 ||
                    host.world.gpus[0].active_scalar_gpu_offset_mhz() != c.inOff)
                    return c.code;
                const int ptCount = host.world.gpus[0].profile.pointCount;
                for (int ci = 0; ci < ptCount; ++ci) {
                    const int vf = vf_graphics_offset_khz(
                        host.world.gpus[0].profile.backend, host.world.gpus[0].rawControlDelta[ci]);
                    if (vf != 0) {
                        std::fprintf(stderr, "lnx-sign[%d] gen=%d %d->%d ci=%d residualVf=%d\n",
                                     c.code, gen, c.outOff, c.inOff, ci, vf);
                        return c.code;
                    }
                }
                host.stop_daemon(true);
            }
        }
    }

    // 8e (Third review F): Minimized seed=8 post-crash exclusion contract.
    // - After crash+restart loses activeDesired while +39 remains live,
    //   resetOc=false +98 excl=17 preserves unowned ci=12 (+39) and sets ci=20 (+98).
    // - With resetOc=true, ci=12 is cleared to 0.
    // - While ownership IS active, +39 excl=2 -> +98 excl=17 clears [2..16] to 0.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 46, 25);
        if (!host.start_daemon()) return 20994;
        DesiredSettings s39 = make_base_desired();
        s39.hasGpuOffset = true; s39.gpuOffsetMHz = 39; s39.gpuOffsetExcludeLowCount = 2;
        if (host.apply(s39, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20994;
        // Owned transition 2 -> 17 clears ci=12 to 0.
        DesiredSettings s98 = make_base_desired();
        s98.hasGpuOffset = true; s98.gpuOffsetMHz = 98; s98.gpuOffsetExcludeLowCount = 17;
        if (host.apply(s98, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[12]) != 0 ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[20]) != 98000)
            return 20994;
        // Re-apply +39 excl=2, crash without a persisted ACTIVE record, and
        // restart so activeDesired is lost while +39 remains live in hardware.
        if (host.apply(s39, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 20995;
        host.stop_daemon(false);
        char rmErr[128] = {};
        if (!linux_daemon_state_remove(GC_DAEMON_STATE_FILE, rmErr, sizeof(rmErr)))
            return 20995;
        if (!host.start_daemon() || host.ctl.hasActiveDesired) return 20995;
        if (host.apply(s98, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[12]) != 39000 ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[20]) != 98000)
            return 20995;
        if (host.apply(s98, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[12]) != 0)
            return 20995;
        host.stop_daemon(true);
    }

    // 8f (Third review J): Real Linux fan curve runtime under frozen reported temp.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 40, 25);
        if (!host.start_daemon()) return 20996;
        DesiredSettings fc = make_base_desired();
        fc.hasFan = true; fc.fanMode = FAN_MODE_CURVE;
        fc.fanCurve = make_safe_fan_curve(false, 3, 6);
        if (host.apply(fc).status != SERVICE_STATUS_OK) return 20996;
        auto& g = host.world.gpus[0];
        g.sensorFrozen = true;
        g.sensorFrozenTempC = 40;
        g.set_workload(280, 98, 80);
        for (int i = 0; i < 12; ++i) host.step_time(3000ull);
        gc_sim::SimViolation sv{};
        if (g.reported_sensor_temp_c() != 40 ||
            gc_sim::oracle_check_sensor_plausibility(g, 40, 15, "lnx-live-frozen-rt", sv))
            return 20996;
        host.stop_daemon(true);
    }

    // 8g (Fourth review A): Retained FLATTEN/HARD lock + non-resetting scalar
    // across Turing/Lovelace/Blackwell (+105 refused/capped, +20/0/-30 preserve
    // ceiling & scalar=0, survive resume & sparse fan Apply).
    {
        for (int gen = 0; gen < 3; ++gen) {
            host.reset_all();
            if (gen == 0) host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
            else if (gen == 1) host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 56, 25);
            else host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 34, 25);
            host.world.gpus[0].set_workload(220, 92, 70);
            if (!host.start_daemon()) return 21010;
            DesiredSettings fl = make_base_desired();
            fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 55;
            fl.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
            if (host.apply(fl, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                return 21010;
            const unsigned int targetKHz = fl.lockMHz * 1000u +
                host.world.gpus[0].profile.boostBinStepKHz + 5000u;
            const int wBefore105 = host.world.gpus[0].totalHardwareWrites;
            const DesiredSettings prevActive105 = host.ctl.activeDesired;
            const bool prevHasActive105 = host.ctl.hasActiveDesired;
            const bool prevUncertain105 = host.ctl.stateUncertain;
            const bool prevMarker105 = host.ctl.fanOwnershipMarkerCommitted;
            DesiredSettings u105 = make_base_desired();
            u105.hasGpuOffset = true; u105.gpuOffsetMHz = 105;
            const ServiceResponse r105 = host.apply(u105, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            const int dw105 = host.world.gpus[0].totalHardwareWrites - wBefore105;
            VFCurvePoint live[VF_NUM_POINTS]{};
            host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
            const int lastCi = host.world.gpus[0].top_point();
            if (r105.status == SERVICE_STATUS_OK || dw105 != 0 ||
                host.ctl.stateUncertain != prevUncertain105 ||
                host.ctl.hasActiveDesired != prevHasActive105 ||
                host.ctl.fanOwnershipMarkerCommitted != prevMarker105 ||
                host.ctl.activeDesired.hasLock != prevActive105.hasLock ||
                host.ctl.activeDesired.lockMHz != prevActive105.lockMHz ||
                live[lastCi].freq_kHz > targetKHz ||
                live[55].freq_kHz > targetKHz)
                return 21011;
            // Feasible +20, 0, and -30 preserve FLATTEN ceiling and scalar=0.
            for (int off : {20, 0, -30}) {
                DesiredSettings u = make_base_desired();
                u.hasGpuOffset = true; u.gpuOffsetMHz = off;
                const ServiceResponse ru = host.apply(u, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
                host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
                if (ru.status != SERVICE_STATUS_OK ||
                    host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
                    !host.ctl.activeDesired.hasLock ||
                    live[55].freq_kHz > targetKHz || live[lastCi].freq_kHz > targetKHz)
                    return 21012;
            }
            // Sparse fan Apply & suspend/resume keep the retained FLATTEN ceiling.
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
            if (host.apply(fa).status != SERVICE_STATUS_OK) return 21013;
            host.world.suspend_for(30000ull, 30, true);
            if (host.resume_restore().status != SERVICE_STATUS_OK) return 21013;
            host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
            if (live[55].freq_kHz > targetKHz || live[lastCi].freq_kHz > targetKHz)
                return 21013;
            host.stop_daemon(true);
        }
    }

    // 8h (Fourth review B): Turing explicit positive and negative abs VF edits
    // survive non-resetting uniform scalar writes (0 / +20 keep exact abs;
    // +180 cannot silently overwrite the retained target).
    {
        for (int negEdit = 0; negEdit < 2; ++negEdit) {
            host.reset_all();
            host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
            host.world.gpus[0].set_workload(220, 92, 70);
            if (!host.start_daemon()) return 21014;
            DesiredSettings sel = make_base_desired();
            sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90; sel.gpuOffsetExcludeLowCount = 35;
            sel.hasCurvePoint[32] = true;
            const unsigned int base32 = host.world.gpus[0].profile.stockBaseKHz[32] / 1000u;
            sel.curvePointMHz[32] = negEdit ? (base32 - 15u) : (base32 + 36u);
            if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                return 21014;
            const unsigned int targetKHz = sel.curvePointMHz[32] * 1000u;
            const unsigned int tolKHz = host.world.gpus[0].profile.boostBinStepKHz + 5000u;
            DesiredSettings u0 = make_base_desired();
            u0.hasGpuOffset = true; u0.gpuOffsetMHz = 0;
            VFCurvePoint live[VF_NUM_POINTS]{};
            if (host.apply(u0, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK)
                return 21015;
            host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
            if (host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
                live[32].freq_kHz + tolKHz < targetKHz ||
                live[32].freq_kHz > targetKHz + tolKHz)
                return 21015;
            const int wBefore180 = host.world.gpus[0].totalHardwareWrites;
            const bool prevUncertain180 = host.ctl.stateUncertain;
            const bool prevHasActive180 = host.ctl.hasActiveDesired;
            const unsigned int prevPt32 = host.ctl.activeDesired.curvePointMHz[32];
            DesiredSettings u180 = make_base_desired();
            u180.hasGpuOffset = true; u180.gpuOffsetMHz = 180;
            const ServiceResponse r180 = host.apply(u180, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            const int dw180 = host.world.gpus[0].totalHardwareWrites - wBefore180;
            host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
            if (r180.status == SERVICE_STATUS_OK || dw180 != 0 ||
                host.ctl.stateUncertain != prevUncertain180 ||
                host.ctl.hasActiveDesired != prevHasActive180 ||
                host.ctl.activeDesired.curvePointMHz[32] != prevPt32 ||
                live[32].freq_kHz + tolKHz < targetKHz || live[32].freq_kHz > targetKHz + tolKHz) {
                std::fprintf(stderr, "16016a neg=%d st=%u dw=%d unc=%d/%d act=%d/%d pt=%u/%u\n",
                             negEdit, (unsigned)r180.status, dw180,
                             host.ctl.stateUncertain ? 1 : 0, prevUncertain180 ? 1 : 0,
                             host.ctl.hasActiveDesired ? 1 : 0, prevHasActive180 ? 1 : 0,
                             host.ctl.activeDesired.curvePointMHz[32], prevPt32);
                return 21016;
            }
            // Confirm a subsequent valid Apply still succeeds cleanly.
            DesiredSettings uNext = make_base_desired();
            uNext.hasGpuOffset = true; uNext.gpuOffsetMHz = negEdit ? -20 : 20;
            const ServiceResponse rn = host.apply(uNext, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            if (rn.status != SERVICE_STATUS_OK) {
                std::fprintf(stderr, "16016b neg=%d st=%u msg=%s\n", negEdit, (unsigned)rn.status, rn.message);
                return 21016;
            }
            host.stop_daemon(true);
        }
    }

    // 8i (Fourth review C & D): Unowned post-crash VF/scalar conflicts refuse
    // pre-write with zero hardware mutation on non-resetting Apply.
    {
        // C: unowned -27 MHz VF -> non-resetting uniform +76 refused.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 34, 25);
        if (!host.start_daemon()) return 21017;
        DesiredSettings s = make_base_desired();
        s.hasGpuOffset = true; s.gpuOffsetMHz = -27; s.gpuOffsetExcludeLowCount = 16;
        if (host.apply(s, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 21017;
        host.stop_daemon(false);
        char rmErr[128] = {};
        if (!linux_daemon_state_remove(GC_DAEMON_STATE_FILE, rmErr, sizeof(rmErr))) return 21017;
        if (!host.start_daemon() || host.ctl.hasActiveDesired) return 21017;
        const int wBefore = host.world.gpus[0].totalHardwareWrites;
        DesiredSettings u76 = make_base_desired();
        u76.hasGpuOffset = true; u76.gpuOffsetMHz = 76;
        const ServiceResponse rC = host.apply(u76, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        if (rC.status == SERVICE_STATUS_OK || host.world.gpus[0].totalHardwareWrites != wBefore)
            return 21017;
        host.stop_daemon(true);

        // D: unowned scalar +73 -> non-resetting selective +7 excl=27 refused;
        // resetOc=true succeeds and zeroes excluded [0..26].
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 56, 25);
        if (!host.start_daemon()) return 21018;
        DesiredSettings s73 = make_base_desired();
        s73.hasGpuOffset = true; s73.gpuOffsetMHz = 73;
        if (host.apply(s73, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 21018;
        host.stop_daemon(false);
        if (!linux_daemon_state_remove(GC_DAEMON_STATE_FILE, rmErr, sizeof(rmErr))) return 21018;
        if (!host.start_daemon() || host.ctl.hasActiveDesired) return 21018;
        const int wBeforeD = host.world.gpus[0].totalHardwareWrites;
        DesiredSettings sel7 = make_base_desired();
        sel7.hasGpuOffset = true; sel7.gpuOffsetMHz = 7; sel7.gpuOffsetExcludeLowCount = 27;
        const ServiceResponse rD = host.apply(sel7, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        if (rD.status == SERVICE_STATUS_OK || host.world.gpus[0].totalHardwareWrites != wBeforeD ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 73)
            return 21018;
        if (host.apply(sel7, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[0]) != 0 ||
            vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                   host.world.gpus[0].rawControlDelta[30]) != 7000)
            return 21019;
        host.stop_daemon(true);
    }

    // 8j (Fourth review E/B + F + rand 709): Shutdown one-shot SILENT_NOOP
    // recovers to 100%, emergency marker snapshot never reports AUTO, and a
    // later successful Auto uncertain handback clears stale EMERGENCY_MAX fault.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 21020;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanPercent = 35;
        if (host.apply(f35).status != SERVICE_STATUS_OK) return 21020;
        host.world.gpus[0].fans[0].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        const int rNoop = host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetFanSpeed_v2", gc_sim::SIM_FAULT_SILENT_NOOP, 1, 1, 0, 0);
        host.stop_daemon(true);
        if (!host.world.faultScheduler.rule_triggered(rNoop) ||
            host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL ||
            host.world.gpus[0].fans[0].targetDutyPct != 100)
            return 21020;

        // F + rand 709: uncertain handback with Auto refused publishes FIXED
        // (never AUTO), and subsequent Auto handback clears stale fault.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 54, 25);
        if (!host.start_daemon()) return 21021;
        DesiredSettings fc = make_base_desired();
        fc.hasFan = true; fc.fanMode = FAN_MODE_CURVE;
        fc.fanCurve = make_safe_fan_curve(false, 3, 6);
        if (host.apply(fc).status != SERVICE_STATUS_OK) return 21021;
        DesiredSettings flF = make_base_desired();
        flF.hasLock = true; flF.lockMode = LOCK_MODE_FLATTEN; flF.lockCi = 55;
        flF.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
        if (host.apply(flF).status != SERVICE_STATUS_OK) return 21021;
        host.world.gpus[0].fans[1].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings mReq = make_base_desired();
        mReq.hasMemOffset = true; mReq.memOffsetMHz = 450;
        (void)host.apply(mReq);
        ServiceResponse snapEmg = host.get_snapshot();
        if (snapEmg.snapshot.activeFanMode != FAN_MODE_FIXED ||
            snapEmg.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_EMERGENCY_MAX ||
            !host.ctl.fanOwnershipMarkerCommitted)
            return 21021;
        host.world.gpus[0].fans[1].autoRefused = false;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        (void)host.apply(mReq);
        ServiceResponse snapCleared = host.get_snapshot();
        if (host.ctl.fanOwnershipMarkerCommitted ||
            snapCleared.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE ||
            snapCleared.snapshot.activeFanMode != FAN_MODE_AUTO)
            return 21022;
        host.stop_daemon(true);
    }

    // 8k (Fourth review M): Lost unpersisted retained transition pin on SIGKILL
    // keeps the physical pin intact across missing persisted ownership and
    // subsequent sparse fan Apply.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 21023;
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90;
        if (host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 21023;
        // Inject a retained pin over the raised curve, then SIGKILL + wipe state.
        host.world.gpus[0].pinActive = true;
        host.world.gpus[0].pinMaxMHz = 1800;
        host.ctl.gpu.retainedTransitionCeilingMHz = 1800;
        host.stop_daemon(false);
        char rmErr[128] = {};
        (void)linux_daemon_state_remove(GC_DAEMON_STATE_FILE, rmErr, sizeof(rmErr));
        if (!host.start_daemon() || host.ctl.hasActiveDesired ||
            host.ctl.gpu.retainedTransitionCeilingMHz != 0)
            return 21023;
        if (!host.world.gpus[0].pinActive || host.world.gpus[0].pinMaxMHz != 1800)
            return 21023;
        DesiredSettings fa = make_base_desired();
        fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
        if (host.apply(fa).status != SERVICE_STATUS_OK ||
            !host.world.gpus[0].pinActive || host.world.gpus[0].pinMaxMHz != 1800)
            return 21024;
        host.stop_daemon(true);
    }

    // 8l (Fifth review Finding 1): Unrelated GPU/power Apply, worker ticks,
    // restart, and resume must NEVER wake dormant manual fan duty (fixed 35%
    // or custom curve) while emergency fan recovery hold is active.
    {
        for (int useCurve = 0; useCurve < 2; ++useCurve) {
            host.reset_all();
            host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 54, 25);
            if (!host.start_daemon()) return 21030;
            DesiredSettings init = make_base_desired();
            init.hasFan = true; init.fanAuto = false;
            if (useCurve) {
                init.fanMode = FAN_MODE_CURVE;
                init.fanCurve = make_safe_fan_curve(false, 3, 6);
            } else {
                init.fanMode = FAN_MODE_FIXED;
                init.fanPercent = 35;
            }
            init.hasPowerLimit = true; init.powerLimitPct = 90;
            if (host.apply(init).status != SERVICE_STATUS_OK) return 21030;
            DesiredSettings fl = make_base_desired();
            fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 55;
            fl.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
            if (host.apply(fl).status != SERVICE_STATUS_OK) return 21030;
            const int lastFan = (int)host.world.gpus[0].profile.fanCount - 1;
            host.world.gpus[0].fans[lastFan].autoRefused = true;
            host.world.faultScheduler.clear_rules();
            host.world.faultScheduler.add_api_fault(
                "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
            DesiredSettings failMem = make_base_desired();
            failMem.hasMemOffset = true; failMem.memOffsetMHz = 450;
            (void)host.apply(failMem);
            if (!host.ctl.fanRecoveryHold ||
                host.world.gpus[0].fans[lastFan].policy != NVML_FAN_POLICY_MANUAL ||
                host.world.gpus[0].fans[lastFan].targetDutyPct != 100)
                return 21030;
            // Unrelated GPU-offset Apply + worker ticks must NOT drop fan to 35%/curve.
            DesiredSettings gpuOnly = make_base_desired();
            gpuOnly.hasGpuOffset = true; gpuOnly.gpuOffsetMHz = 10;
            if (host.apply(gpuOnly, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK)
                return 21031;
            for (int t = 0; t < 4; ++t) host.step_time(2000ull);
            if (!host.ctl.fanRecoveryHold || !host.ctl.stateUncertain ||
                host.ctl.activeDesired.hasFan ||
                host.world.gpus[0].fans[lastFan].targetDutyPct < 100 ||
                host.ctl.fanFault.kind == SERVICE_FAN_FAULT_NONE)
                return 21031;
            // Power-only Apply + worker ticks must ALSO keep emergency hold active.
            DesiredSettings pwrOnly = make_base_desired();
            pwrOnly.hasPowerLimit = true; pwrOnly.powerLimitPct = 95;
            if (host.apply(pwrOnly, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK)
                return 21032;
            for (int t = 0; t < 4; ++t) host.step_time(2000ull);
            if (!host.ctl.fanRecoveryHold || !host.ctl.stateUncertain ||
                host.world.gpus[0].fans[lastFan].targetDutyPct < 100)
                return 21032;
            // Restart while Auto still refused keeps hold and 100% emergency duty.
            host.stop_daemon(false);
            if (!host.start_daemon()) return 21033;
            for (int t = 0; t < 3; ++t) host.step_time(2000ull);
            if (!host.ctl.fanRecoveryHold ||
                host.world.gpus[0].fans[lastFan].targetDutyPct < 100)
                return 21033;
            // Explicit Reset after clearing Auto refusal restores Auto cleanly.
            host.world.gpus[0].fans[lastFan].autoRefused = false;
            if (host.reset_gpu().status != SERVICE_STATUS_OK ||
                host.ctl.fanRecoveryHold || host.ctl.stateUncertain ||
                !host.world.gpus[0].all_fans_auto())
                return 21034;
            host.stop_daemon(true);
        }
    }

    // 8m (Fifth review Finding 3): Uncertain lifecycle recovery — fan-only Auto
    // Apply must NEVER clear uncertainty on untouched FLATTEN / power domains,
    // and a second suspend/resume must NOT resurrect them.
    {
        for (int variant = 0; variant < 2; ++variant) {
            host.reset_all();
            host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), variant ? 54 : 34, 25);
            if (!host.start_daemon()) return 21035;
            if (variant == 0) {
                DesiredSettings fl = make_base_desired();
                fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 55;
                fl.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
                if (host.apply(fl, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                    return 21035;
                // Force uncertain state via failed rollback (inject failure on reset).
                host.world.faultScheduler.clear_rules();
                host.world.faultScheduler.add_api_fault(
                    "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
                DesiredSettings failMem = make_base_desired();
                failMem.hasMemOffset = true; failMem.memOffsetMHz = 450;
                (void)host.apply(failMem);
            } else {
                DesiredSettings combo = make_base_desired();
                combo.hasPowerLimit = true; combo.powerLimitPct = 90;
                combo.hasLock = true; combo.lockMode = LOCK_MODE_FLATTEN; combo.lockCi = 55;
                combo.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
                if (host.apply(combo, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                    return 21035;
                host.world.faultScheduler.clear_rules();
                host.world.faultScheduler.add_api_fault(
                    "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
                DesiredSettings failMem = make_base_desired();
                failMem.hasMemOffset = true; failMem.memOffsetMHz = 450;
                (void)host.apply(failMem);
            }
            if (!host.ctl.stateUncertain) return 21036;
            const unsigned int stockPwr = host.world.gpus[0].profile.powerDefaultMw;
            host.world.suspend_for(30000ull, 30, true);
            if (host.resume_restore().status == SERVICE_STATUS_OK) return 21036;
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
            if (host.apply(fa, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK ||
                !host.ctl.stateUncertain)
                return 21037;
            // Second suspend/resume MUST still refuse to resurrect untouched domains.
            const int wBefore = host.world.gpus[0].totalHardwareWrites;
            host.world.suspend_for(30000ull, 30, true);
            const ServiceResponse r2 = host.resume_restore();
            if (r2.status == SERVICE_STATUS_OK ||
                host.world.gpus[0].totalHardwareWrites != wBefore ||
                host.world.gpus[0].powerLimitMw != stockPwr)
                return 21038;
            // Crash+restart MUST preserve uncertainty across the partial fan-only Auto commit.
            host.stop_daemon(false);
            if (!host.start_daemon() || !host.ctl.stateUncertain) return 21039;
            host.stop_daemon(true);
        }
    }

    // 8n (Fifth review Finding 4 + s14-st38): Per-point ownership of previously
    // excluded VF prefix and selective prior intent over live scalar.
    {
        for (int resSign = 0; resSign < 2; ++resSign) {
            const int initOff = resSign ? 45 : -45;
            host.reset_all();
            host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
            if (!host.start_daemon()) return 21040;
            DesiredSettings sInit = make_base_desired();
            sInit.hasGpuOffset = true; sInit.gpuOffsetMHz = initOff; sInit.gpuOffsetExcludeLowCount = 3;
            if (host.apply(sInit, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
                return 21040;
            host.stop_daemon(false);
            char rmErr[128] = {};
            if (!linux_daemon_state_remove(GC_DAEMON_STATE_FILE, rmErr, sizeof(rmErr))) return 21040;
            if (!host.start_daemon() || host.ctl.hasActiveDesired) return 21040;
            DesiredSettings s90 = make_base_desired();
            s90.hasGpuOffset = true; s90.gpuOffsetMHz = 90; s90.gpuOffsetExcludeLowCount = 20;
            if (host.apply(s90, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status != SERVICE_STATUS_OK ||
                vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                       host.world.gpus[0].rawControlDelta[12]) != initOff * 1000)
                return 21041;
            for (int uOff : {66, -30}) {
                const int wBefore = host.world.gpus[0].totalHardwareWrites;
                DesiredSettings uni = make_base_desired();
                uni.hasGpuOffset = true; uni.gpuOffsetMHz = uOff;
                const ServiceResponse ru = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
                if (ru.status == SERVICE_STATUS_OK ||
                    host.world.gpus[0].totalHardwareWrites != wBefore ||
                    vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                           host.world.gpus[0].rawControlDelta[12]) != initOff * 1000)
                    return 21042;
            }
            // Explicit resetOc=true succeeds and replaces the unowned residual.
            DesiredSettings uniRst = make_base_desired();
            uniRst.hasGpuOffset = true; uniRst.gpuOffsetMHz = 66;
            if (host.apply(uniRst, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK ||
                host.world.gpus[0].active_scalar_gpu_offset_mhz() != 66 ||
                vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                       host.world.gpus[0].rawControlDelta[12]) != 0)
                return 21043;
            host.stop_daemon(true);
        }
        // Selective prior intent (excl=22) over live scalar (+40) must refuse non-resetting selective.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_unsupported_future_profile(1), 46, 25);
        if (!host.start_daemon()) return 21044;
        DesiredSettings s22 = make_base_desired();
        s22.hasGpuOffset = true; s22.gpuOffsetMHz = 30; s22.gpuOffsetExcludeLowCount = 22;
        if (host.apply(s22, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK)
            return 21044;
        host.world.gpus[0].scalarGpuOffsetP0MHz = 40;
        const int wBeforeS = host.world.gpus[0].totalHardwareWrites;
        DesiredSettings s28 = make_base_desired();
        s28.hasGpuOffset = true; s28.gpuOffsetMHz = 48; s28.gpuOffsetExcludeLowCount = 28;
        const ServiceResponse rs = host.apply(s28, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        if (rs.status == SERVICE_STATUS_OK ||
            host.world.gpus[0].totalHardwareWrites != wBeforeS ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 40)
            return 21044;
        host.stop_daemon(true);
    }

    // 8o (Fifth review Finding 8 Cases A & B on real Linux backend + Finding 9.4
    // expanded fan runtime fault scenarios: intermittent sensor read failure,
    // missed target speed, external policy tamper, worker recovery).
    {
        // Case A: fan 0 policyUnsupported + setDefaultFanSpeed SILENT_NOOP +
        // setFanControlPolicy(AUTO) fails while fan 1 is readable Auto.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 21045;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanPercent = 35;
        if (host.apply(f35).status != SERVICE_STATUS_OK) return 21045;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_MISSING_READBACK, 1, 8, 0, 0);
        fs.add_api_fault("nvmlDeviceSetDefaultFanSpeed_v2",
                         gc_sim::SIM_FAULT_SILENT_NOOP, 1, 4, 0, 0);
        fs.add_api_fault("nvmlDeviceSetFanControlPolicy",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 0);
        FanEmergencyHandbackReport repA{};
        const bool okA = linux_backend_emergency_fan_handback(&host.ctl.gpu, &repA);
        if (okA || repA.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
            repA.assumedAutoCount != 0 ||
            host.world.gpus[0].fans[0].targetDutyPct != 100)
            return 21045;
        // Emergency duty also failing surfaces auto-setter-conflict explicitly.
        host.world.gpus[0].fans[0].targetDutyPct = 35;
        fs.clear_rules();
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_MISSING_READBACK, 1, 8, 0, 0);
        fs.add_api_fault("nvmlDeviceSetDefaultFanSpeed_v2",
                         gc_sim::SIM_FAULT_SILENT_NOOP, 1, 4, 0, 0);
        fs.add_api_fault("nvmlDeviceSetFanControlPolicy",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 0);
        fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 0);
        FanEmergencyHandbackReport repA2{};
        const bool okA2 = linux_backend_emergency_fan_handback(&host.ctl.gpu, &repA2);
        if (okA2 || repA2.outcome != FAN_HANDBACK_OUTCOME_PARTIAL ||
            repA2.assumedAutoCount != 0 ||
            std::strstr(repA2.summary, "auto-setter-conflict") == nullptr)
            return 21045;
        host.stop_daemon(true);

        // Case B: pass-1 Auto OK -> policy read fails -> emergency SILENT_NOOP ->
        // recovery Auto fails -> one bounded final emergency retry secures 100%.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 21046;
        if (host.apply(f35).status != SERVICE_STATUS_OK) return 21046;
        auto& fsB = host.world.faultScheduler;
        fsB.clear_rules();
        fsB.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 0);
        fsB.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                          gc_sim::SIM_FAULT_SILENT_NOOP, 1, 1, 0, 0);
        fsB.add_api_fault("nvmlDeviceSetDefaultFanSpeed_v2",
                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 2, 2, 0, 0);
        fsB.add_api_fault("nvmlDeviceSetFanControlPolicy",
                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 3, 3, 0, 0);
        FanEmergencyHandbackReport repB{};
        const bool okB = linux_backend_emergency_fan_handback(&host.ctl.gpu, &repB);
        if (okB || repB.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
            repB.recoveryAutoAttemptedCount != 1 ||
            repB.recoveryEmergencyAttemptedCount != 1 ||
            host.world.gpus[0].fans[0].targetDutyPct != 100)
            return 21046;
        host.stop_daemon(true);

        // Finding 9.4: intermittent sensor failure, external policy tamper,
        // and fan curve recovery under rising thermal load.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 46, 25);
        if (!host.start_daemon()) return 21047;
        DesiredSettings fc = make_base_desired();
        fc.hasFan = true; fc.fanMode = FAN_MODE_CURVE;
        fc.fanCurve = make_safe_fan_curve(false, 3, 6);
        if (host.apply(fc).status != SERVICE_STATUS_OK) return 21047;
        auto& g9 = host.world.gpus[0];
        g9.set_workload(240, 95, 75);
        g9.tempReadFails = true;
        host.step_time(2000ull);
        g9.tempReadFails = false;
        host.step_time(4000ull);
        // External controller forces fan 0 back to Auto; worker restores curve control.
        g9.fans[0].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        host.step_time(6000ull);
        if (g9.effective_temp_c() > 90) return 21047;
        gc_sim::SimViolation v9{};
        if (!host.verify_oracles(0, 92, "lnx-f94-fan-runtime", v9)) return v9.code;
        host.stop_daemon(true);
    }

    // 9. Canonical cross-platform differential summary corpus (Finding K).
    if (std::getenv("GC_SIM_DUMP_DIFF") != nullptr) {
        auto emit_diff = [](const char* name, const gc_sim::VirtualGpuDevice& g,
                            bool ok, const DesiredSettings& act, bool keptActive,
                            int snapFanMode, int faultKind, int faultHandback) {
            const int lastCi = g.top_point();
            const int lastVf = vf_graphics_offset_khz(g.profile.backend, g.rawControlDelta[lastCi]);
            int vfMin = 0, vfMax = 0;
            unsigned int vfHash = 2166136261u;
            for (int ci = 0; ci < g.profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
                const int v = vf_graphics_offset_khz(g.profile.backend, g.rawControlDelta[ci]);
                if (ci == 0 || v < vfMin) vfMin = v;
                if (ci == 0 || v > vfMax) vfMax = v;
                vfHash ^= (unsigned int)v;
                vfHash *= 16777619u;
            }
            const int lockMode = (keptActive && act.hasLock) ? (int)act.lockMode : 0;
            const int lockCi = (keptActive && act.hasLock) ? act.lockCi : -1;
            const unsigned int lockMHz = (keptActive && act.hasLock) ? act.lockMHz : 0u;
            const int excl = (keptActive && act.hasGpuOffset) ? act.gpuOffsetExcludeLowCount : 0;
            std::printf("DIFF_SUMMARY name=%s os=linux ok=%d scalarGpu=%d lastVf=%d "
                        "vfMin=%d vfMax=%d vfHash=%08x lock=%d/%d/%u excl=%d memEff=%d "
                        "powerMw=%u pin=%d/%u fan0=%u/%u fan1=%u/%u fan2=%u/%u "
                        "activeMode=%d faultKind=%d faultHb=%d active=%d actGpu=%d actPwr=%d\n",
                        name, ok ? 1 : 0, g.active_scalar_gpu_offset_mhz(), lastVf,
                        vfMin, vfMax, vfHash, lockMode, lockCi, lockMHz, excl,
                        g.scalarMemOffsetP0EffMHz, g.powerLimitMw,
                        g.pinActive ? 1 : 0, g.pinMaxMHz,
                        g.fans[0].policy, g.fans[0].targetDutyPct,
                        g.fans[1].policy, g.fans[1].targetDutyPct,
                        g.fans[2].policy, g.fans[2].targetDutyPct,
                        snapFanMode, faultKind, faultHandback,
                        keptActive ? 1 : 0, act.hasGpuOffset ? 1 : 0, act.hasPowerLimit ? 1 : 0);
        };
        // 1. selective_gpu_excl10
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 20924;
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90; sel.gpuOffsetExcludeLowCount = 10;
        ServiceResponse r = host.apply(sel, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        emit_diff("selective_gpu_excl10", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 2. selective_to_uniform_pos
        DesiredSettings uni = make_base_desired();
        uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66;
        r = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("selective_to_uniform_pos", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
        // 3. mem_preserves_fan
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20924;
        DesiredSettings f60 = make_base_desired();
        f60.hasFan = true; f60.fanMode = FAN_MODE_FIXED; f60.fanPercent = 60;
        (void)host.apply(f60);
        DesiredSettings m200 = make_base_desired();
        m200.hasMemOffset = true; m200.memOffsetMHz = 200;
        r = host.apply(m200);
        emit_diff("mem_preserves_fan", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 4. sparse_fan_only_auto
        DesiredSettings fa = make_base_desired();
        fa.hasFan = true; fa.fanMode = FAN_MODE_AUTO; fa.fanAuto = true;
        r = host.apply(fa);
        emit_diff("sparse_fan_only_auto", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
        // 5. flatten_to_hard_pin
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20924;
        ServiceResponse s0 = host.get_snapshot();
        DesiredSettings fl = make_base_desired();
        fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 60;
        fl.lockMHz = s0.snapshot.curve[60].freq_kHz / 1000u + 30u;
        (void)host.apply(fl, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        DesiredSettings hp = fl; hp.lockMode = LOCK_MODE_HARD;
        r = host.apply(hp, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        emit_diff("flatten_to_hard_pin", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
        // 5b. flatten_scalar_uniform (Turing FLATTEN@55 -> +20 MHz uniform non-reset)
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_daemon()) return 20924;
        DesiredSettings flt = make_base_desired();
        flt.hasLock = true; flt.lockMode = LOCK_MODE_FLATTEN; flt.lockCi = 55;
        flt.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
        (void)host.apply(flt, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        DesiredSettings u20 = make_base_desired();
        u20.hasGpuOffset = true; u20.gpuOffsetMHz = 20;
        r = host.apply(u20, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("flatten_scalar_uniform", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
        // 6. emergency_handback_3fan (capture fresh r from host.apply(f35)!)
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20924;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanPercent = 35;
        r = host.apply(f35);
        host.world.gpus[0].fans[0].writeRefused = true;
        host.world.gpus[0].fans[2].autoRefused = true;
        FanEmergencyHandbackReport hbRep{};
        const bool hbOk = linux_backend_emergency_fan_handback(&host.ctl.gpu, &hbRep);
        emit_diff("emergency_handback_3fan", host.world.gpus[0], hbOk,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind,
                  fan_emergency_handback_to_wire(hbRep.outcome));
        // 7. handback_emg_unsup
        host.world.gpus[0].fans[0].writeRefused = false;
        host.world.gpus[0].fans[2].autoRefused = false;
        host.world.gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[2].targetDutyPct = 35;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        host.world.faultScheduler.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                                gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        const bool hb2Ok = linux_backend_emergency_fan_handback(&host.ctl.gpu, &hbRep);
        emit_diff("handback_emg_unsup", host.world.gpus[0], hb2Ok,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind,
                  fan_emergency_handback_to_wire(hbRep.outcome));
        host.stop_daemon(true);
        // 8. multi_gpu_isolation
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 44, 25);
        if (!host.start_daemon()) return 20924;
        ServiceResponse ms = host.get_snapshot();
        r = host.apply(f60, &ms.snapshot.adapters[0]);
        emit_diff("multi_gpu_isolation", host.world.gpus[0],
                  r.status == SERVICE_STATUS_OK && host.world.gpus[1].totalHardwareWrites == 0,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
        // 9. failed_apply_rollback
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_daemon()) return 20924;
        DesiredSettings combo = make_base_desired();
        combo.hasGpuOffset = true; combo.gpuOffsetMHz = 95;
        combo.hasPowerLimit = true; combo.powerLimitPct = 90;
        combo.hasFan = true; combo.fanMode = FAN_MODE_FIXED; combo.fanPercent = 35;
        (void)host.apply(combo, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
                                                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings failMem = make_base_desired();
        failMem.hasMemOffset = true; failMem.memOffsetMHz = 500;
        r = host.apply(failMem, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("failed_apply_rollback", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  host.ctl.activeDesired, host.ctl.hasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        host.stop_daemon(true);
    }
    return 0;
}

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_EXT_H
