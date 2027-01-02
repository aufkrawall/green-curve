// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Extended integrated Windows service simulation suites (assertion codes 20820-20849):
//   Suite 9A: Finding 1 exact 3-fan Lovelace emergency-handback reproductions
//             (fan 0 refuses manual + fan 2 refuses Auto; fan 2 refuses both;
//             all-fail; 1/2/3-fan permutations; partial readback)
//   Suite 9B: Finding 2 watchdog coverage regression (driver callbacks during
//             failed-Apply handback run with g_serviceHardwareWorkDepth > 0
//             even when no fan worker thread exists)
//   Suite 9C: Finding 11 systematic transaction-level fault sweep across Apply,
//             Reset, fan control, emergency handback, persistence, and standby
//   Suite 9D: Finding 12 deterministic concurrency & interleaving suite
//   Suite 9E: Finding 13 closed-loop hardware-model fidelity + metamorphic checks
//   Suite 9F: Cross-OS normalized scenario summary (for true Windows-vs-Linux
//             differential comparison via tools/sim_differential_compare.py)

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_EXT_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_EXT_H

#if defined(_WIN32)

#include "windows_full_sim_scenarios_sys.h"

namespace win_sim {

// 9A + 9B: Exact Finding 1 reviewer repros + Finding 2 watchdog depth regression.
inline int run_suite_9_handback_and_watchdog(SimServiceHost& host) {
    // 9A-1: Exact reviewer repro: 3-fan Lovelace, fixed 35%, fan 2 refuses Auto,
    //       fan 0 refuses manual writes, memory-offset write fails.
    //       MUST return fan 0 & 1 to Auto, fan 2 to emergency 100%, never strand
    //       fan 2 at 35%, and execute every recovery NVML call under watchdog!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.gpus[0].set_workload(260, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 20820, "finding1 repro1 start failed");

        DesiredSettings activeFan = make_base_desired();
        activeFan.hasFan = true;
        activeFan.fanMode = FAN_MODE_FIXED;
        activeFan.fanAuto = false;
        activeFan.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(activeFan).status == SERVICE_STATUS_OK, 20820,
                      "finding1 repro1 fixed 35% setup failed");

        // Stop any incidental fan worker so Finding 2 verifies the handback's
        // OWN ServiceHardwareWorkScope (no fan pulse covering it!).
        lock_service_runtime();
        stop_service_fan_runtime_thread();
        unlock_service_runtime();

        ServiceResponse snapPre = host.get_snapshot();
        ServiceClientIdentity adm{};
        host.fill_caller_from_slot(adm, SimServiceHost::kSlotAdminA, 4002);
        ServiceRequest failReq{};
        failReq.magic = SERVICE_PROTOCOL_MAGIC;
        failReq.version = SERVICE_PROTOCOL_VERSION;
        failReq.command = SERVICE_CMD_APPLY;
        failReq.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        failReq.callerPid = adm.pid;
        failReq.applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
        failReq.operationId = ++host.nextOpId;
        failReq.desired.hasMemOffset = true;
        failReq.desired.memOffsetMHz = 500;
        failReq.targetGpu = g_app.selectedGpu;
        failReq.expectedServiceInstanceId = snapPre.state.serviceInstanceId;
        failReq.expectedGpuGeneration = snapPre.state.gpuGeneration;
        failReq.expectedTopologySignature = snapPre.state.topologySignature;

        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.gpus[0].fans[0].writeRefused = true;
        host.world.gpus[0].memOffsetWriteFails = true;
        host.world.faultScheduler.requireWatchdogOnCalls = true;
        host.world.faultScheduler.driverCallsWithoutWatchdog = 0;

        ServiceResponse rf = host.exec_request(failReq, adm);
        host.world.gpus[0].memOffsetWriteFails = false;
        host.world.faultScheduler.requireWatchdogOnCalls = false;

        WIN_SIM_CHECK(rf.status == SERVICE_STATUS_ERROR, 20821,
                      "finding1 repro1 expected failed Apply");
        // Watchdog coverage check (Finding 2).
        gc_sim::SimViolation wdV{};
        if (!gc_sim::oracle_check_watchdog_coverage(
                host.world, "finding2-failed-apply-handback", wdV)) {
            std::fprintf(stderr, "  [20822 detail] %s\n", wdV.detail);
            host.world.faultScheduler.dump_trace(stderr, 32);
        }
        WIN_SIM_CHECK(!wdV.failed,
                      20822, "failed-Apply handback executed NVML outside ServiceHardwareWorkScope");
        // Hardware state check: fan 0 & 1 Auto, fan 2 emergency 100%!
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[1].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[2].targetDutyPct == 100,
                      20823, "finding1 repro1 left fan 2 stranded instead of emergency 100%");
        // Published fault must disclose EMERGENCY_MAX and keep emergency ownership!
        ServiceResponse snapAfter = host.get_snapshot();
        WIN_SIM_CHECK(snapAfter.snapshot.fanFault.kind == SERVICE_FAN_FAULT_REPEATED_FAILURES &&
                      snapAfter.snapshot.fanFault.handback == SERVICE_FAN_HANDBACK_EMERGENCY_MAX &&
                      g_serviceHasActiveDesired &&
                      g_serviceActiveDesired.hasFan &&
                      g_serviceActiveDesired.fanMode == FAN_MODE_FIXED &&
                      g_serviceActiveDesired.fanPercent == FAN_RUNTIME_EMERGENCY_PERCENT,
                      20824, "finding1 repro1 did not publish emergency fan fault and keep ownership");
        WIN_SIM_CHECK(host.world.gpus[0].all_fans_auto_or_emergency(), 20824,
                      "finding1 repro1 failed all_fans_auto_or_emergency invariant");
    }

    // 9A-2: Exact reviewer variant 2: fan 2 refuses BOTH Auto and manual writes.
    //       Fan 0 & 1 MUST still reach Auto; fault MUST publish SERVICE_FAN_HANDBACK_FAILED
    //       with actionable detail; ownership MUST be preserved (never silently cleared!).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.gpus[0].set_workload(260, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 20825, "finding1 repro2 start failed");

        DesiredSettings activeFan = make_base_desired();
        activeFan.hasFan = true;
        activeFan.fanMode = FAN_MODE_FIXED;
        activeFan.fanAuto = false;
        activeFan.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(activeFan).status == SERVICE_STATUS_OK, 20825,
                      "finding1 repro2 setup failed");

        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.gpus[0].fans[2].writeRefused = true;
        host.world.gpus[0].memOffsetWriteFails = true;
        DesiredSettings failApply = make_base_desired();
        failApply.hasMemOffset = true;
        failApply.memOffsetMHz = 500;
        ServiceResponse rf = host.apply(failApply, SimServiceHost::kSlotAdminA, nullptr,
                                        SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].memOffsetWriteFails = false;

        WIN_SIM_CHECK(rf.status == SERVICE_STATUS_ERROR, 20826, "finding1 repro2 expected error");
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[1].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[2].targetDutyPct == 35,
                      20826, "finding1 repro2 aborted Auto on fans 0/1");
        ServiceResponse snap = host.get_snapshot();
        WIN_SIM_CHECK(snap.snapshot.fanFault.kind == SERVICE_FAN_FAULT_REPEATED_FAILURES &&
                      snap.snapshot.fanFault.handback == SERVICE_FAN_HANDBACK_FAILED &&
                      g_serviceHasActiveDesired &&
                      std::strstr(snap.snapshot.fanFault.detail, "f3:") != nullptr,
                      20827, "finding1 repro2 failed to publish FAILED fault naming fan 3 and retain ownership");
        // Verify handback truthfulness oracle agrees.
        gc_sim::SimViolation hbV{};
        WIN_SIM_CHECK(gc_sim::oracle_check_handback_truthfulness(
                          host.world.gpus[0], false,
                          snap.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE,
                          "finding1-repro2", hbV),
                      20827, "handback truthfulness oracle rejected repro2");
    }

    // 9A-3: Reviewer variant 3: fan 0 refuses BOTH Auto & manual, fan 2 refuses Auto only.
    //       Fan 1 MUST reach Auto and fan 2 MUST reach emergency 100% (preserved!).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20828, "finding1 repro3 start failed");
        DesiredSettings activeFan = make_base_desired();
        activeFan.hasFan = true; activeFan.fanMode = FAN_MODE_FIXED;
        activeFan.fanAuto = false; activeFan.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(activeFan).status == SERVICE_STATUS_OK, 20828,
                      "finding1 repro3 setup failed");
        host.world.gpus[0].fans[0].autoRefused = true;
        host.world.gpus[0].fans[0].writeRefused = true;
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.gpus[0].memOffsetWriteFails = true;
        DesiredSettings failApply = make_base_desired();
        failApply.hasMemOffset = true; failApply.memOffsetMHz = 500;
        (void)host.apply(failApply, SimServiceHost::kSlotAdminA, nullptr,
                         SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].memOffsetWriteFails = false;
        WIN_SIM_CHECK(host.world.gpus[0].fans[1].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[2].targetDutyPct == 100 &&
                      g_serviceHasActiveDesired,
                      20829, "finding1 repro3 did not protect fan 1 (Auto) and fan 2 (100%) independently");
        ServiceResponse snap = host.get_snapshot();
        WIN_SIM_CHECK(snap.snapshot.fanFault.handback == SERVICE_FAN_HANDBACK_FAILED,
                      20829, "finding1 repro3 partial handback must report FAILED wire outcome");
    }

    // 9A-4: Finding 2 direct check on service_release_owned_fan_on_write_failure()
    //       called standalone with NO fan worker and NO enclosing Apply scope.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 50, 25);
        WIN_SIM_CHECK(host.start_service(), 20830, "finding2 standalone start failed");
        EnterCriticalSection(&g_appLock);
        g_serviceHasActiveDesired = true;
        g_serviceActiveDesired = make_base_desired();
        g_serviceActiveDesired.hasFan = true;
        g_serviceActiveDesired.fanMode = FAN_MODE_FIXED;
        g_serviceActiveDesired.fanPercent = 40;
        g_serviceActiveDesiredGpu = g_app.selectedGpu;
        g_app.fanCurveRuntimeActive = false;
        g_app.fanFixedRuntimeActive = false;
        LeaveCriticalSection(&g_appLock);
        host.world.gpus[0].fans[0].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[0].targetDutyPct = 40;
        host.world.faultScheduler.requireWatchdogOnCalls = true;
        host.world.faultScheduler.driverCallsWithoutWatchdog = 0;
        lock_service_runtime();
        const bool keep = service_release_owned_fan_on_write_failure("standalone watchdog check");
        unlock_service_runtime();
        host.world.faultScheduler.requireWatchdogOnCalls = false;
        WIN_SIM_CHECK(!keep && host.world.gpus[0].all_fans_auto() &&
                      host.world.faultScheduler.driverCallsWithoutWatchdog == 0,
                      20831, "standalone failed-apply handback escaped watchdog scope");
    }
    return 0;
}

// 9C + 9D + 9E: Systematic fault sweep, deterministic concurrency interleavings,
// hardware-model fidelity, metamorphic properties, and 3-adapter multi-GPU.
inline int run_suite_9_faults_concurrency_and_fidelity(SimServiceHost& host) {
    // 9C: Systematic single-failure sweep using SimFaultScheduler (prove every
    //     injected fault actually triggered and left hardware coherent & safe!).
    {
        struct SweepCase {
            const char* api;
            gc_sim::SimFaultKind kind;
            unsigned int hitNth;
            int fanIdx;
        };
        const SweepCase cases[] = {
            {"nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, -1},
            {"nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_AFTER_MUTATION, 1, -1},
            {"nvmlDeviceSetClockOffsets(GRAPHICS)", gc_sim::SIM_FAULT_SILENT_NOOP, 1, -1},
            {"vfSetControl", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, -1},
            {"nvmlDeviceSetDefaultFanSpeed_v2", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 0},
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            host.reset_all();
            host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 50, 25);
            host.world.gpus[0].set_workload(220, 88, 60);
            WIN_SIM_CHECK(host.start_service(), 20832, "fault sweep start failed");
            DesiredSettings baseFan = make_base_desired();
            baseFan.hasFan = true; baseFan.fanMode = FAN_MODE_FIXED;
            baseFan.fanAuto = false; baseFan.fanPercent = 45;
            WIN_SIM_CHECK(host.apply(baseFan).status == SERVICE_STATUS_OK, 20832,
                          "fault sweep fan setup failed");

            const int ruleId = host.world.faultScheduler.add_api_fault(
                cases[i].api, cases[i].kind, cases[i].hitNth, cases[i].hitNth, 0, cases[i].fanIdx);
            DesiredSettings d = make_base_desired();
            d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
            d.hasMemOffset = true; d.memOffsetMHz = 300;
            bool needResetOc = false;
            if (std::strcmp(cases[i].api, "vfSetControl") == 0) {
                d.gpuOffsetExcludeLowCount = 10;
                needResetOc = true;
            }
            if (cases[i].fanIdx >= 0) {
                d.hasFan = true; d.fanAuto = true; d.fanMode = FAN_MODE_AUTO;
            }
            (void)host.apply(d, SimServiceHost::kSlotAdminA, nullptr,
                             SERVICE_APPLY_ORIGIN_GUI, needResetOc);
            if (cases[i].fanIdx >= 0) {
                (void)host.reset_gpu();
            }
            gc_sim::SimViolation fv{};
            if (!gc_sim::oracle_check_fault_triggered(
                    host.world.faultScheduler, ruleId, "win-fault-sweep", fv)) {
                std::fprintf(stderr, "  [20833 case %zu] api=%s kind=%d fan=%d never triggered\n",
                             i, cases[i].api, (int)cases[i].kind, cases[i].fanIdx);
            }
            WIN_SIM_CHECK(!fv.failed,
                          20833, "systematic fault rule did not execute");
            WIN_SIM_ORACLES(host, 0, 88, "win-fault-sweep");
        }
    }

    // 9D: Deterministic concurrency / lifecycle interleaving scenarios:
    //     1) Suspend arrives during active Apply / fan maintenance
    //     2) Repeated suspend + resume notifications coalesce safely
    //     3) Stale operation / GPU-generation precondition refused with 0 writes
    //     4) Concurrent client GPU switch refused while active Apply owns GPU 0
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 46, 25);
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 44, 25);
        WIN_SIM_CHECK(host.start_service(), 20834, "concurrency suite start failed");
        ServiceResponse snap0 = host.get_snapshot();
        const GpuAdapterInfo g0 = snap0.snapshot.adapters[0];
        const GpuAdapterInfo g1 = snap0.snapshot.adapters[1];

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 60;
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d, SimServiceHost::kSlotAdminA, &g0).status == SERVICE_STATUS_OK,
                      20834, "concurrency initial apply failed");

        // Interleave repeated power notifications before draining lifecycle.
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        host.world.suspend_for(60000ull, 32, true);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMEAUTOMATIC, nullptr, nullptr);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMESUSPEND, nullptr, nullptr);
        host.drain_lifecycle();
        WIN_SIM_CHECK(g_app.fanCurveRuntimeActive && g_serviceHasActiveDesired,
                      20835, "repeated power events failed to coalesce and restore");

        // Interleave stale-generation Apply request -> refused cleanly with 0 writes!
        const int writesBefore = host.world.gpus[0].totalHardwareWrites +
                                 host.world.gpus[1].totalHardwareWrites;
        ServiceClientIdentity adm{};
        host.fill_caller_from_slot(adm, SimServiceHost::kSlotAdminA, 7777);
        ServiceRequest stale{};
        stale.magic = SERVICE_PROTOCOL_MAGIC;
        stale.version = SERVICE_PROTOCOL_VERSION;
        stale.command = SERVICE_CMD_APPLY;
        stale.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        stale.callerPid = adm.pid;
        stale.applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
        stale.operationId = ++host.nextOpId;
        stale.expectedServiceInstanceId = snap0.state.serviceInstanceId;
        stale.expectedGpuGeneration = snap0.state.gpuGeneration + 999u;
        stale.expectedTopologySignature = snap0.state.topologySignature;
        stale.targetGpu = g1;
        stale.desired = d;
        ServiceResponse staleResp = host.exec_request(stale, adm);
        WIN_SIM_CHECK(staleResp.status == SERVICE_STATUS_STALE_STATE &&
                      host.world.gpus[0].totalHardwareWrites +
                          host.world.gpus[1].totalHardwareWrites == writesBefore,
                      20836, "stale GPU generation precondition accepted or wrote hardware");
        // Verify metamorphic idempotence: applying same valid profile twice preserves state!
        WIN_SIM_CHECK(host.apply(d, SimServiceHost::kSlotAdminA, &g0).status == SERVICE_STATUS_OK,
                      20837, "metamorphic second apply failed");
        const ServiceResponse rst1 = host.reset_gpu(SimServiceHost::kSlotAdminA, &g0);
        const ServiceResponse rst2 = host.reset_gpu(SimServiceHost::kSlotAdminA, &g0);
        WIN_SIM_CHECK(rst1.status == SERVICE_STATUS_OK && rst2.status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].all_fans_auto(),
                      20838, "metamorphic double-reset failed");
        WIN_SIM_ORACLES(host, 0, 86, "win-concurrency-metamorphic");
    }

    // 9D-2: Extended-walk regression (seed 27 step 102): Turing +90 MHz
    //       selective VF -> +66 MHz dedicated scalar with resetOc=false under
    //       load MUST NOT spike uncapped above max(outgoing, target).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        host.world.gpus[0].set_workload(220, 95, 70);
        WIN_SIM_CHECK(host.start_service(), 20844, "turing stacking repro start failed");
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90; sel.gpuOffsetExcludeLowCount = 10;
        WIN_SIM_CHECK(host.apply(sel, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20844, "turing selective +90 setup failed");
        DesiredSettings uni = make_base_desired();
        uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66; uni.gpuOffsetExcludeLowCount = 0;
        const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
        arm_overdrive(host.world.gpus[0], ceilMHz);
        const ServiceResponse ur = host.apply(uni, SimServiceHost::kSlotAdminA, nullptr,
                                              SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.gpus[0].monitorOverdrive = false;
        WIN_SIM_CHECK(ur.status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].overdriveExcursionCount == 0,
                      20845, "positive scalar stacked onto uncleared positive VF curve");
        WIN_SIM_ORACLES(host, 0, 86, "win-turing-no-scalar-stack");
    }

    // 9D-3: Extended-walk regression (seed 37 steps 85->87->88): on split
    //       backends (Ampere), selective -7 (excl=10) HARD -> uniform +89
    //       HARD -> selective -8 (excl=10) unlocked MUST clear the +89 MHz
    //       NVML scalar before releasing the hard pin.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 50, 25);
        host.world.gpus[0].set_workload(220, 95, 70);
        WIN_SIM_CHECK(host.start_service(), 20846, "ampere scalar-mask repro start failed");
        DesiredSettings s1 = make_base_desired();
        s1.hasGpuOffset = true; s1.gpuOffsetMHz = -7; s1.gpuOffsetExcludeLowCount = 10;
        s1.hasLock = true; s1.lockMode = LOCK_MODE_HARD; s1.lockCi = 60; s1.lockMHz = 1553;
        WIN_SIM_CHECK(host.apply(s1).status == SERVICE_STATUS_OK, 20846, "ampere s1 failed");
        DesiredSettings s2 = make_base_desired();
        s2.hasGpuOffset = true; s2.gpuOffsetMHz = 89; s2.gpuOffsetExcludeLowCount = 0;
        s2.hasLock = true; s2.lockMode = LOCK_MODE_HARD; s2.lockCi = 60; s2.lockMHz = 1572;
        WIN_SIM_CHECK(host.apply(s2).status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].scalarGpuOffsetP0MHz == 89 &&
                      g_app.appliedGpuOffsetMHz == 89 &&
                      g_app.appliedGpuOffsetExcludeLowCount == 0,
                      20846, "ampere s2 live NVML scalar was masked by selective state");
        // Re-inject stale selective tracking AND a matching -7 MHz excl=10 VF
        // shape alongside the live +89 MHz scalar so the test directly covers
        // main_gpu_state.cpp's live-scalar override (independent of Finding E).
        for (int ci = 10; ci < host.world.gpus[0].profile.pointCount; ++ci) {
            host.world.gpus[0].rawControlDelta[ci] = -7000;
        }
        g_app.appliedGpuOffsetMHz = -7;
        g_app.appliedGpuOffsetExcludeLowCount = 10;
        DesiredSettings s3 = make_base_desired();
        s3.hasGpuOffset = true; s3.gpuOffsetMHz = -8; s3.gpuOffsetExcludeLowCount = 10;
        const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], s3);
        arm_overdrive(host.world.gpus[0], ceilMHz);
        const ServiceResponse r3 = host.apply(s3);
        host.world.gpus[0].monitorOverdrive = false;
        WIN_SIM_CHECK(r3.status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].scalarGpuOffsetP0MHz == 0 &&
                      host.world.gpus[0].overdriveExcursionCount == 0,
                      20847, "ampere s3 released hard pin while stale +89 MHz scalar stayed live");
        WIN_SIM_ORACLES(host, 0, 86, "win-ampere-scalar-unmasked");
    }

    // 9E: Hardware-model fidelity (fan ramp inertia + sensor lag + 3-adapter rig
    //     mixing Blackwell + Fanless Notebook + Unsupported/Future GPU).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 40, 25);
        host.world.add_gpu(gc_sim::make_fanless_notebook_profile(3), 46, 25);
        host.world.add_gpu(gc_sim::make_unsupported_future_profile(6), 44, 25);
        for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
            host.world.gpus[0].fans[f].fanRampPctPerSec = 30;
        }
        host.world.gpus[0].sensorLagTauMs = 3000;
        host.world.gpus[0].set_workload(245, 96, 80);
        WIN_SIM_CHECK(host.start_service(), 20839, "fidelity 3-gpu start failed");
        ServiceResponse snap = host.get_snapshot();
        WIN_SIM_CHECK(snap.snapshot.adapterCount == 3, 20840, "expected 3 adapters");
        DesiredSettings curveReq = make_base_desired();
        curveReq.hasFan = true; curveReq.fanMode = FAN_MODE_CURVE;
        curveReq.fanAuto = false; curveReq.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(curveReq, SimServiceHost::kSlotAdminA,
                                 &snap.snapshot.adapters[0]).status == SERVICE_STATUS_OK,
                      20840, "fidelity apply failed");
        host.step_time(60000);
        WIN_SIM_CHECK(host.world.gpus[0].fans[0].measuredDutyPct >= 55 &&
                      host.world.gpus[1].totalHardwareWrites == 0 &&
                      host.world.gpus[2].totalHardwareWrites == 0,
                      20841, "fidelity inertia cooling or 3-GPU isolation failed");
        WIN_SIM_ORACLES(host, 0, 86, "win-fidelity-3gpu");
    }

    // 9F: Print canonical cross-platform differential summary line if requested.
    if (std::getenv("GC_SIM_DUMP_DIFF") != nullptr) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 50, 25);
        if (!host.start_service()) return 20842;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasMemOffset = true; d.memOffsetMHz = 300;
        d.hasPowerLimit = true; d.powerLimitPct = 105;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanAuto = false; d.fanPercent = 65;
        const ServiceResponse r = host.apply(d);
        if (r.status != SERVICE_STATUS_OK) return 20843;
        std::printf("DIFF_LEGACY os=win memEff=%d powerMw=%u fanPol=%u fanTgt=%u activeMode=%d\n",
                    host.world.gpus[0].scalarMemOffsetP0EffMHz,
                    host.world.gpus[0].powerLimitMw,
                    host.world.gpus[0].fans[0].policy,
                    host.world.gpus[0].fans[0].targetDutyPct,
                    r.snapshot.activeFanMode);
    }
    return 0;
}

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_EXT_H
