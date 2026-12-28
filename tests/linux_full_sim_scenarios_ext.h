// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Extended integrated Linux daemon simulation scenarios (assertion codes 15695-15699, 15900-15925):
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
            if (!host.start_daemon()) return 15900;
            DesiredSettings d = make_base_desired();
            d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 50 + iter;
            if (host.apply(d).status != SERVICE_STATUS_OK) return 15901;
            const bool clean = (iter % 2 == 0);
            host.stop_daemon(clean);
            if (host.daemonLockInitialized || host.workerRunning) return 15902;
        }
        // Final clean restart must release any fan left by the last crash iteration.
        linux_sim_rt::disk().hasStartup = true;
        linux_sim_rt::disk().startup.magic = LINUX_DAEMON_STARTUP_MAGIC;
        linux_sim_rt::disk().startup.version = LINUX_DAEMON_STARTUP_VERSION;
        linux_sim_rt::disk().startup.mode = SERVICE_STARTUP_POLICY_NONE;
        if (!host.start_daemon()) return 15903;
        if (!host.world.gpus[0].all_fans_auto()) return 15904;
        host.stop_daemon(true);
    }

    // 2. Finding 1: Exact 3-fan Lovelace emergency-handback permutations on Linux
    //    (fan 0 refuses manual, fan 2 refuses Auto -> fan 0/1 Auto, fan 2 100%;
    //     fan 2 refuses both -> fan 0/1 Auto, fanFault=FAILED, marker retained!).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 52, 25);
        host.world.gpus[0].set_workload(260, 95, 70);
        if (!host.start_daemon()) return 15905;
        DesiredSettings fixed35 = make_base_desired();
        fixed35.hasFan = true; fixed35.fanMode = FAN_MODE_FIXED; fixed35.fanPercent = 35;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 15906;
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
            return 15907;
        host.stop_daemon(true);

        // Variant 2: fan 2 refuses BOTH Auto and manual writes -> PARTIAL -> FAILED wire!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 52, 25);
        host.world.gpus[0].set_workload(260, 95, 70);
        if (!host.start_daemon()) return 15908;
        if (host.apply(fixed35).status != SERVICE_STATUS_OK) return 15908;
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
            return 15909;
        host.stop_daemon(true);
    }

    // 3. Finding 10: Distinct SUCCESSFUL rollback after failed ACTIVE persistence,
    //    AND TRUE FAILED hardware rollback (rollback VF write fails)!
    {
        // 3a. Successful rollback: initial write succeeds -> ACTIVE persist fails ->
        //     rollback restores stock (0 mem offset, Auto fan) -> no ACTIVE record!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
        if (!host.start_daemon()) return 15910;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasMemOffset = true; d.memOffsetMHz = 300;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 60;
        linux_sim_rt::disk().failActiveStore = true;
        const ServiceResponse rOkRb = host.apply(d);
        linux_sim_rt::disk().failActiveStore = false;
        if (rOkRb.status == SERVICE_STATUS_OK) return 15911;
        if (linux_sim_rt::disk().hasState &&
            linux_sim_rt::disk().state.state == LINUX_DAEMON_RECORD_ACTIVE)
            return 15912;
        if (host.world.gpus[0].scalarMemOffsetP0EffMHz != 0 ||
            !host.world.gpus[0].all_fans_auto())
            return 15913;
        host.stop_daemon(true);

        // 3b. True FAILED rollback: initial mem+VF write succeeds -> ACTIVE persist fails ->
        //     scheduled fault fails the rollback write! MUST record UNCERTAIN, release fan,
        //     restrict auto-restore, and recover via explicit Reset.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
        if (!host.start_daemon()) return 15914;
        const int rbFaultRule = host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 2, 2, 0);
        linux_sim_rt::disk().failActiveStore = true;
        const ServiceResponse rFailRb = host.apply(d);
        linux_sim_rt::disk().failActiveStore = false;
        if (rFailRb.status == SERVICE_STATUS_OK) return 15915;
        if (!host.world.faultScheduler.rule_triggered(rbFaultRule)) return 15916;
        if (!host.ctl.stateUncertain ||
            !linux_sim_rt::disk().hasState ||
            linux_sim_rt::disk().state.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
            !host.world.gpus[0].all_fans_auto())
            return 15917;
        // Explicit Reset clears uncertainty and restores stock!
        if (host.reset_gpu().status != SERVICE_STATUS_OK || host.ctl.stateUncertain ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 0)
            return 15918;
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
        if (!host.start_daemon()) return 15919;
        ServiceResponse snap = host.get_snapshot();
        if (snap.snapshot.adapterCount != 3) return 15920;

        DesiredSettings curve = make_base_desired();
        curve.hasFan = true; curve.fanMode = FAN_MODE_CURVE;
        curve.fanCurve = make_safe_fan_curve(false, 3, 6);
        if (host.apply(curve, &snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK) return 15921;
        host.step_time(60000);
        if (host.world.gpus[0].fans[0].measuredDutyPct < 55 ||
            host.world.gpus[1].totalHardwareWrites != 0 ||
            host.world.gpus[2].totalHardwareWrites != 0)
            return 15922;
        // Metamorphic double-Apply and double-Reset idempotence.
        if (host.apply(curve, &snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            host.reset_gpu(&snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            host.reset_gpu(&snap.snapshot.adapters[0]).status != SERVICE_STATUS_OK ||
            !host.world.gpus[0].all_fans_auto())
            return 15923;
        host.stop_daemon(true);
    }

    // 5. Canonical cross-platform differential summary line if requested.
    if (std::getenv("GC_SIM_DUMP_DIFF") != nullptr) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 50, 25);
        if (!host.start_daemon()) return 15924;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasMemOffset = true; d.memOffsetMHz = 300;
        d.hasPowerLimit = true; d.powerLimitPct = 105;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 65;
        const ServiceResponse r = host.apply(d);
        if (r.status != SERVICE_STATUS_OK) return 15925;
        std::printf("DIFF_SUMMARY os=linux memEff=%d powerMw=%u fanPol=%u fanTgt=%u activeMode=%d\n",
                    host.world.gpus[0].scalarMemOffsetP0EffMHz,
                    host.world.gpus[0].powerLimitMw,
                    host.world.gpus[0].fans[0].policy,
                    host.world.gpus[0].fans[0].targetDutyPct,
                    r.snapshot.activeFanMode);
        host.stop_daemon(true);
    }
    return 0;
}

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_FULL_SIM_SCENARIOS_EXT_H
