// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Second-review production defect regression suite (assertion codes 20950-20979):
//   Suite 10A (Finding C): Failed Apply with combined OC, power, and manual fan
//     must retire rolled-back tuning intent while keeping emergency fan
//     ownership, so a later fan-only Auto Apply + standby/resume never
//     resurrects rolled-back OC/power/VF/lock settings.
//   Suite 10B (Finding D): Mixed-sign VF curves (negative before, within, and
//     after positive regions; locked/unlocked; multiple exclude counts; sparse
//     and complete Apply; failed intermediate write; Pascal/Turing/Ampere/
//     Lovelace) followed by positive scalar writes without baseline reset.
//   Suite 10C (Finding F): Exact 3-fan Lovelace scheduled readback + emergency
//     duty fault sequences (failed duty recovery, persistent unsupported
//     readback, and succeeding emergency duty with unsupported readback).

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_S2_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_S2_H

#if defined(_WIN32)

#include "windows_full_sim_scenarios_ext.h"

namespace win_sim {

GC_NOINLINE inline int run_suite_10a_finding_c(SimServiceHost& host) {
    // 10A (Finding C): Both resetOc=false and resetOc=true on the failing MEM write.
    for (int mode = 0; mode < 2; ++mode) {
        const bool resetOnFail = (mode == 1);
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.gpus[0].set_workload(260, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 20950, "finding C start failed");

        DesiredSettings combo = make_base_desired();
        combo.hasGpuOffset = true;
        combo.gpuOffsetMHz = 95;
        combo.hasPowerLimit = true;
        combo.powerLimitPct = 90;
        combo.hasFan = true;
        combo.fanAuto = false;
        combo.fanMode = FAN_MODE_FIXED;
        combo.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(combo, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20950, "finding C combined setup failed");

        const unsigned int defaultPowerMw = host.world.gpus[0].profile.powerDefaultMw;
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        const int memFault = host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);

        DesiredSettings memReq = make_base_desired();
        memReq.hasMemOffset = true;
        memReq.memOffsetMHz = 500;
        const ServiceResponse rf = host.apply(
            memReq, SimServiceHost::kSlotAdminA, nullptr,
            SERVICE_APPLY_ORIGIN_GUI, resetOnFail);
        WIN_SIM_CHECK(rf.status == SERVICE_STATUS_ERROR &&
                      host.world.faultScheduler.rule_triggered(memFault),
                      20951, "finding C failing MEM Apply did not trigger fault");
        WIN_SIM_CHECK(host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[2].targetDutyPct == 100 &&
                      host.world.gpus[0].active_scalar_gpu_offset_mhz() == 0 &&
                      host.world.gpus[0].powerLimitMw == defaultPowerMw,
                      20952, "finding C rollback or emergency cooling state mismatch");
        // Emergency ownership MUST be fan-only (rolled-back OC/power retired!).
        WIN_SIM_CHECK(g_serviceHasActiveDesired &&
                      g_serviceActiveDesired.hasFan &&
                      g_serviceActiveDesired.fanMode == FAN_MODE_FIXED &&
                      g_serviceActiveDesired.fanPercent == FAN_RUNTIME_EMERGENCY_PERCENT &&
                      !g_serviceActiveDesired.hasGpuOffset &&
                      !g_serviceActiveDesired.hasPowerLimit &&
                      !g_serviceActiveDesired.hasMemOffset &&
                      !g_serviceActiveDesired.hasLock,
                      20953, "finding C retained rolled-back OC/power alongside emergency fan ownership");

        // Clear Auto refusal, apply fan-only Auto, then simulate standby/resume to stock.
        host.world.gpus[0].fans[2].autoRefused = false;
        DesiredSettings fanAuto = make_base_desired();
        fanAuto.hasFan = true;
        fanAuto.fanAuto = true;
        fanAuto.fanMode = FAN_MODE_AUTO;
        WIN_SIM_CHECK(host.apply(fanAuto, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK,
                      20954, "finding C fan-only Auto Apply failed");

        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        host.drain_lifecycle();
        host.world.suspend_for(60000ull, 32, true);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMEAUTOMATIC, nullptr, nullptr);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMESUSPEND, nullptr, nullptr);
        host.drain_lifecycle();

        WIN_SIM_CHECK(host.world.gpus[0].active_scalar_gpu_offset_mhz() == 0 &&
                      host.world.gpus[0].powerLimitMw == defaultPowerMw,
                      20955, "finding C resurrected rolled-back OC/power after fan-only Apply + standby/resume");
    }

    // 10A-2 (Finding C): Curve + hard pin + power + manual fan variant.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.gpus[0].set_workload(260, 90, 70);
        WIN_SIM_CHECK(host.start_service(), 20956, "finding C pin variant start failed");
        const int ci = 58;
        DesiredSettings combo = make_base_desired();
        combo.hasGpuOffset = true; combo.gpuOffsetMHz = 75; combo.gpuOffsetExcludeLowCount = 12;
        combo.hasLock = true; combo.lockMode = LOCK_MODE_HARD; combo.lockCi = ci;
        combo.lockMHz = (unsigned int)(effective_stock_khz(host.world.gpus[0], ci) / 1000 + 60);
        combo.hasPowerLimit = true; combo.powerLimitPct = 88;
        combo.hasFan = true; combo.fanAuto = false; combo.fanMode = FAN_MODE_FIXED; combo.fanPercent = 40;
        WIN_SIM_CHECK(host.apply(combo, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20956, "finding C pin variant setup failed");
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings memReq = make_base_desired();
        memReq.hasMemOffset = true; memReq.memOffsetMHz = 400;
        WIN_SIM_CHECK(host.apply(memReq, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_ERROR,
                      20957, "finding C pin variant expected error");
        WIN_SIM_CHECK(g_serviceHasActiveDesired &&
                      !g_serviceActiveDesired.hasGpuOffset &&
                      !g_serviceActiveDesired.hasPowerLimit &&
                      !g_serviceActiveDesired.hasLock &&
                      desired_curve_point_count(&g_serviceActiveDesired) == 0 &&
                      g_serviceActiveDesired.hasFan &&
                      g_serviceActiveDesired.fanPercent == FAN_RUNTIME_EMERGENCY_PERCENT,
                      20957, "finding C pin variant kept non-fan intent on emergency ownership");
    }

    return 0;
}

GC_NOINLINE inline int run_suite_10b_finding_d(SimServiceHost& host) {
    // 10B (Finding D): Exact Turing mixed-sign repro + generation/position/lock matrix.
    {
        struct MixedCase {
            int gen;          // 0=Turing, 1=Ampere, 2=Lovelace, 3=Pascal
            int excludeLow;
            int negCi;        // negative point before/within/after positive region
            bool negTail;     // pull [negCi..end] down into a negative tail after positive region
            int lockMode;     // LOCK_MODE_NONE / FLATTEN / HARD
            bool failScalar;  // inject failure on GRAPHICS scalar after clearing positive VF
        };
        const MixedCase cases[] = {
            {0, 35, 32, false, LOCK_MODE_NONE, false},     // Exact reviewer repro (neg before pos)
            {0, 20, 45, false, LOCK_MODE_NONE, false},     // Negative within positive region (monotonic step)
            {0, 20, 88, true,  LOCK_MODE_NONE, false},     // Negative tail after positive region
            {0, 35, 32, false, LOCK_MODE_FLATTEN, false},  // Outgoing FLATTEN
            {0, 35, 32, false, LOCK_MODE_HARD, false},     // Outgoing HARD pin
            {1, 35, 32, false, LOCK_MODE_NONE, false},     // Ampere
            {2, 35, 32, false, LOCK_MODE_NONE, false},     // Lovelace
            {3, 20, 15, false, LOCK_MODE_NONE, false},     // Pascal
            {0, 35, 32, false, LOCK_MODE_NONE, true},      // Failed intermediate scalar write
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            host.reset_all();
            const MixedCase& mc = cases[i];
            if (mc.gen == 0) host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
            else if (mc.gen == 1) host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 50, 25);
            else if (mc.gen == 2) host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 50, 25);
            else host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 50, 25);
            host.world.gpus[0].set_workload(220, 95, 70);
            WIN_SIM_CHECK(host.start_service(), 20958, "finding D mixed-sign start failed");

            DesiredSettings sel = make_base_desired();
            sel.hasGpuOffset = true;
            sel.gpuOffsetMHz = 90;
            sel.gpuOffsetExcludeLowCount = mc.excludeLow;
            const int ptCount = host.world.gpus[0].profile.pointCount;
            if (mc.negCi < ptCount) {
                const unsigned int negTargetMHz =
                    (unsigned int)(effective_stock_khz(host.world.gpus[0], mc.negCi) / 1000 - 15);
                // When negCi sits above excludeLow, pull the 6 preceding points flat
                // to negTargetMHz so the curve stays monotonic below the +90 MHz neighbor.
                const int rampStart = (mc.negCi >= mc.excludeLow && mc.negCi >= 6) ? (mc.negCi - 6) : mc.negCi;
                const int rampEnd = mc.negTail ? (ptCount - 1) : mc.negCi;
                for (int ci = rampStart; ci <= rampEnd && ci < ptCount; ++ci) {
                    sel.hasCurvePoint[ci] = true;
                    sel.curvePointMHz[ci] = negTargetMHz;
                }
            }
            if (mc.lockMode != LOCK_MODE_NONE) {
                const int lockCi = 68;
                sel.hasLock = true;
                sel.lockMode = (LockMode)mc.lockMode;
                sel.lockCi = lockCi;
                sel.lockMHz = (unsigned int)(effective_stock_khz(host.world.gpus[0], lockCi) / 1000 +
                                             (lockCi > mc.excludeLow ? sel.gpuOffsetMHz : 0) + 20);
            }
            const ServiceResponse initR = host.apply(sel, SimServiceHost::kSlotAdminA, nullptr,
                                                     SERVICE_APPLY_ORIGIN_GUI, true);
            if (initR.status != SERVICE_STATUS_OK) {
                std::fprintf(stderr,
                             "  [20959 case %zu] gen=%d excl=%d neg=%d lock=%d status=%u msg=%s\n",
                             i, mc.gen, mc.excludeLow, mc.negCi, mc.lockMode,
                             (unsigned)initR.status, initR.message);
            }
            WIN_SIM_CHECK(initR.status == SERVICE_STATUS_OK,
                          20959, "finding D mixed-sign initial Apply failed");

            if (mc.failScalar) {
                host.world.faultScheduler.clear_rules();
                host.world.faultScheduler.add_api_fault(
                    "nvmlDeviceSetClockOffsets(GRAPHICS)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
            }
            DesiredSettings uni = make_base_desired();
            uni.hasGpuOffset = true;
            uni.gpuOffsetMHz = 66;
            const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
            struct NegCheckCtx {
                gc_sim::VirtualGpuDevice* gpu;
                bool sawScalar = false;
                int pt32AtScalarKHz = 0;
            } nctx{&host.world.gpus[0], false, 0};
            if (mc.gen == 0 && mc.lockMode == LOCK_MODE_NONE && mc.negCi == 32 && !mc.failScalar) {
                host.world.faultScheduler.onBoundaryCtx = &nctx;
                host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* p) {
                    auto* c = static_cast<NegCheckCtx*>(p);
                    if (!c->sawScalar && api &&
                        std::strcmp(api, "nvmlDeviceSetClockOffsets(GRAPHICS)") == 0) {
                        c->sawScalar = true;
                        c->pt32AtScalarKHz = vf_graphics_offset_khz(
                            c->gpu->profile.backend, c->gpu->rawControlDelta[32]);
                    }
                };
            }
            arm_overdrive(host.world.gpus[0], ceilMHz);
            const ServiceResponse ur = host.apply(uni, SimServiceHost::kSlotAdminA, nullptr,
                                                  SERVICE_APPLY_ORIGIN_GUI, false);
            host.world.gpus[0].monitorOverdrive = false;
            host.world.faultScheduler.onBoundary = nullptr;
            host.world.faultScheduler.onBoundaryCtx = nullptr;
            if (mc.failScalar) {
                WIN_SIM_CHECK(ur.status == SERVICE_STATUS_ERROR &&
                              host.world.gpus[0].overdriveExcursionCount == 0,
                              20960, "finding D failed intermediate scalar write caused excursion or succeeded");
            } else {
                if (ur.status != SERVICE_STATUS_OK || host.world.gpus[0].overdriveExcursionCount != 0) {
                    std::fprintf(stderr,
                                 "  [20961 case %zu] gen=%d excl=%d neg=%d lock=%d status=%u exc=%d peak=%u ceil=%u phase=%s\n",
                                 i, mc.gen, mc.excludeLow, mc.negCi, mc.lockMode,
                                 (unsigned)ur.status, host.world.gpus[0].overdriveExcursionCount,
                                 host.world.gpus[0].firstExcursion.livePeakMHz, ceilMHz,
                                 host.world.gpus[0].firstExcursion.phase);
                }
                WIN_SIM_CHECK(ur.status == SERVICE_STATUS_OK &&
                              host.world.gpus[0].overdriveExcursionCount == 0,
                              20961, "finding D mixed-sign positive scalar stacked uncapped");
                if (mc.gen == 0 && mc.lockMode == LOCK_MODE_NONE && mc.negCi == 32) {
                    // Verify right at the positive scalar write boundary that
                    // protective negative point 32 was NOT prematurely zeroed.
                    WIN_SIM_CHECK(nctx.sawScalar && nctx.pt32AtScalarKHz < 0,
                                  20962, "finding D prematurely cleared protective negative point 32");
                }
            }
        }
    }

    return 0;
}

GC_NOINLINE inline int run_suite_10c_finding_f(SimServiceHost& host) {
    // 10C (Finding F): Exact 3-fan Lovelace scheduled-fault handback regressions.
    {
        // Variant 1: temp policy read failure -> emergency switches manual & fails
        // duty write -> read 2 unsupported -> MUST recover fan 2 to verified Auto
        // (never stranded at 35% manual, never falsely using stale Auto evidence!).
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20963, "finding F v1 start failed");
        DesiredSettings fixed35 = make_base_desired();
        fixed35.hasFan = true; fixed35.fanAuto = false; fixed35.fanMode = FAN_MODE_FIXED;
        fixed35.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(fixed35).status == SERVICE_STATUS_OK, 20963,
                      "finding F v1 fixed35 setup failed");
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int r1 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        const int r2 = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                        gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        const int r3 = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        FanEmergencyHandbackReport rep1{};
        char det1[192] = {};
        lock_service_runtime();
        const bool ok1 = nvml_emergency_fan_handback(&rep1, det1, sizeof(det1));
        unlock_service_runtime();
        WIN_SIM_CHECK(fs.rule_triggered(r1) && fs.rule_triggered(r2) && fs.rule_triggered(r3),
                      20964, "finding F v1 faults did not all fire");
        WIN_SIM_CHECK(ok1 && rep1.recoveryAutoAttemptedCount == 1 &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      20965, "finding F v1 left fan 2 stranded at manual 35% instead of recovering Auto");

        // Variant 1b: persistent unsupported policy readback + failed emergency duty
        // -> MUST return false (FAILED/PARTIAL), NEVER VERIFIED_AUTO!
        host.world.gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[2].targetDutyPct = 35;
        fs.clear_rules();
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_MISSING_READBACK, 2, 5, 0, 2);
        fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 2);
        FanEmergencyHandbackReport rep1b{};
        char det1b[192] = {};
        lock_service_runtime();
        const bool ok1b = nvml_emergency_fan_handback(&rep1b, det1b, sizeof(det1b));
        unlock_service_runtime();
        WIN_SIM_CHECK(!ok1b && !g_app.fanIsAuto &&
                      rep1b.outcome == FAN_HANDBACK_OUTCOME_PARTIAL &&
                      rep1b.failedCount == 1 &&
                      rep1b.perFan[2] == FAN_HANDBACK_FAN_FAILED,
                      20966, "finding F v1b falsely reported Auto with persistent unsupported readback");

        // Variant 2: emergency speed write succeeds while policy readback returns
        // unsupported -> MUST report EMERGENCY_COOLING, NEVER VERIFIED_AUTO!
        host.world.gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[2].targetDutyPct = 35;
        fs.clear_rules();
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        FanEmergencyHandbackReport rep2{};
        char det2[192] = {};
        lock_service_runtime();
        const bool ok2 = nvml_emergency_fan_handback(&rep2, det2, sizeof(det2));
        unlock_service_runtime();
        WIN_SIM_CHECK(!ok2 && !g_app.fanIsAuto &&
                      rep2.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING &&
                      rep2.emergencyVerifiedCount == 1 &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[2].targetDutyPct == 100,
                      20967, "finding F v2 falsely reported Auto while fan 2 stayed MANUAL 100%");
    }

    return 0;
}

GC_NOINLINE inline int run_suite_10d_fault_interleave_thermal(SimServiceHost& host) {
    // 10D (Findings J, K, N): Phase-filtered faults, RESET_HARDWARE/NO_PROGRESS,
    // mid-transaction lifecycle interleaving hook, frozen sensor, and historical
    // thermal excursion checks.
    {
        // J1: Real production phase filter via g_lastApplyPhase + rule_applied().
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20968, "finding J start failed");
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int phaseRule = fs.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION,
            1, 1, 0, -1, gc_sim::SIM_FAULT_OP_WRITE, 0, "Memory offset");
        DesiredSettings memReq = make_base_desired();
        memReq.hasMemOffset = true; memReq.memOffsetMHz = 250;
        const ServiceResponse rPhase = host.apply(memReq);
        WIN_SIM_CHECK(rPhase.status == SERVICE_STATUS_ERROR &&
                      fs.rule_triggered(phaseRule) && fs.rule_applied(phaseRule),
                      20968, "finding J phase-filtered fault did not fire/apply");

        // J2: SIM_FAULT_RESET_HARDWARE + SIM_FAULT_NO_PROGRESS execute real effects.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20969, "finding J2 start failed");
        DesiredSettings ocBase = make_base_desired();
        ocBase.hasGpuOffset = true; ocBase.gpuOffsetMHz = 60;
        WIN_SIM_CHECK(host.apply(ocBase).status == SERVICE_STATUS_OK, 20969,
                      "finding J2 base OC failed");
        auto& fs2 = host.world.faultScheduler;
        fs2.clear_rules();
        const int rstRule = fs2.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_RESET_HARDWARE, 1, 1, 0);
        const int npRule = fs2.add_api_fault(
            "nvmlDeviceSetPowerManagementLimit", gc_sim::SIM_FAULT_NO_PROGRESS, 1, 1, 0,
            -1, gc_sim::SIM_FAULT_OP_WRITE, 4000);
        const unsigned long long t0 = host.world.monotonicMs;
        DesiredSettings memPwr = make_base_desired();
        memPwr.hasMemOffset = true; memPwr.memOffsetMHz = 200;
        memPwr.hasPowerLimit = true; memPwr.powerLimitPct = 95;
        const ServiceResponse rJ2 = host.apply(memPwr);
        WIN_SIM_CHECK(rJ2.status == SERVICE_STATUS_ERROR &&
                      fs2.rule_applied(rstRule) && fs2.rule_applied(npRule) &&
                      fs2.noProgressCount >= 1 &&
                      host.world.monotonicMs >= t0 + 4000ull &&
                      host.world.gpus[0].active_scalar_gpu_offset_mhz() == 0,
                      20969, "finding J2 RESET_HARDWARE or NO_PROGRESS lacked real effect");

        // J3: Unsupported fault kind on wrong opClass is recorded (not silently ignored).
        fs2.clear_rules();
        fs2.unsupportedFaultCount = 0;
        fs2.firstUnsupportedFault[0] = 0;
        fs2.add_api_fault("nvmlDeviceGetPowerManagementLimit",
                          gc_sim::SIM_FAULT_CLAMP_OUTPUT, 1, 1, 0, -1, gc_sim::SIM_FAULT_OP_READ, 100);
        unsigned int dummyMw = 0;
        (void)gc_sim::sim_nvml_get_power(host.world.handle_for_gpu(0), &dummyMw);
        WIN_SIM_CHECK(fs2.unsupportedFaultCount >= 1,
                      20970, "finding J3 unsupported fault/opClass combination went unreported");

        // K: Real mid-transaction boundary interleaving: deliver PBT_APMSUSPEND
        //    and WTS_SESSION_LOGOFF RIGHT inside nvmlDeviceSetClockOffsets(MEM)!
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20971, "finding K start failed");
        struct InterleaveCtx {
            int fired = 0;
            bool suspendObservedBeforeDrain = false;
            gc_u64 epochBefore = 0;
            gc_u64 epochAfter = 0;
        } ictx;
        EnterCriticalSection(&g_appLock);
        ictx.epochBefore = g_serviceLifecycleState.suspendGeneration;
        LeaveCriticalSection(&g_appLock);
        host.world.faultScheduler.onBoundaryCtx = &ictx;
        host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* ctxPtr) {
            auto* c = static_cast<InterleaveCtx*>(ctxPtr);
            if (c->fired == 0 && api && std::strcmp(api, "nvmlDeviceSetClockOffsets(MEM)") == 0) {
                ++c->fired;
                service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
                WTSSESSION_NOTIFICATION sn{};
                sn.cbSize = sizeof(sn);
                sn.dwSessionId = 1;
                service_control_handler_ex(SERVICE_CONTROL_SESSIONCHANGE, WTS_SESSION_LOGOFF, nullptr, &sn);
                EnterCriticalSection(&g_appLock);
                c->suspendObservedBeforeDrain =
                    g_serviceLifecycleInbox.logoffPending ||
                    g_serviceLifecycleInbox.suspendDiagnosticPending ||
                    g_serviceLifecycleState.suspendArmed != 0;
                LeaveCriticalSection(&g_appLock);
            }
        };
        DesiredSettings kApply = make_base_desired();
        kApply.hasMemOffset = true; kApply.memOffsetMHz = 200;
        kApply.hasFan = true; kApply.fanMode = FAN_MODE_CURVE; kApply.fanAuto = false;
        kApply.fanCurve = make_safe_curve(false, 1000);
        const ServiceResponse rk = host.apply(kApply);
        host.world.faultScheduler.onBoundary = nullptr;
        host.world.faultScheduler.onBoundaryCtx = nullptr;
        host.drain_lifecycle();
        EnterCriticalSection(&g_appLock);
        ictx.epochAfter = g_serviceLifecycleState.suspendGeneration;
        const bool inboxEmptyAfterDrain =
            !g_serviceLifecycleInbox.logoffPending &&
            !g_serviceLifecycleInbox.suspendDiagnosticPending;
        LeaveCriticalSection(&g_appLock);
        WIN_SIM_CHECK(rk.status == SERVICE_STATUS_OK && ictx.fired == 1 &&
                      ictx.suspendObservedBeforeDrain && inboxEmptyAfterDrain &&
                      ictx.epochAfter > ictx.epochBefore,
                      20971, "finding K mid-transaction lifecycle events were not queued/drained");
        WIN_SIM_CHECK(host.world.lockOracle.inversionCount == 0 &&
                      host.world.lockOracle.driverCallUnderAppLockCount == 0 &&
                      host.world.lockOracle.diskIoUnderAppLockCount == 0,
                      20972, "finding K mid-transaction interleaving violated lock ordering");
        WIN_SIM_ORACLES(host, 0, 88, "win-finding-k-interleave");

        // N: Frozen sensor plausibility, excursion-time history, write-refused
        //    vs seized distinction, and all-dead fault requirement.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 65, 25);
        auto& gN = host.world.gpus[0];
        gN.reset_thermal_window();
        gN.sensorFrozen = true;
        gN.sensorFrozenTempC = 45;
        gN.set_workload(280, 98, 80);
        for (unsigned int f = 0; f < gN.profile.fanCount; ++f) {
            gN.fans[f].policy = NVML_FAN_POLICY_MANUAL;
            gN.fans[f].targetDutyPct = 30;
        }
        gN.step_thermal(50000);
        gc_sim::SimViolation nv{};
        WIN_SIM_CHECK(!gc_sim::oracle_check_sensor_plausibility(
                          gN, gN.reported_sensor_temp_c(), 15, "win-frozen-sensor", nv),
                      20973, "finding N failed to detect frozen sensor under load");
        // Cool the GPU back down; historical excursion with under-cooling MUST
        // STILL be caught (windowExcursionUnderCooling)!
        for (unsigned int f = 0; f < gN.profile.fanCount; ++f) {
            gN.fans[f].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        }
        gN.set_workload(15, 5, 5);
        gN.step_thermal(90000);
        gc_sim::SimViolation histV{};
        WIN_SIM_CHECK(gN.effective_temp_c() <= 86 &&
                      !gc_sim::oracle_check_thermal_safety(gN, 86, "win-hist-excursion", histV),
                      20974, "finding N lost historical thermal excursion after cooldown");
        // Write-refused fan already at 100% counts as effective cooling, while
        // all-seized without faultPublished MUST fail when required.
        gN.reset_thermal_window();
        gN.gpuTempMilliC = 92000;
        gN.windowPeakTempMilliC = 92000;
        for (unsigned int f = 0; f < gN.profile.fanCount; ++f) {
            gN.fans[f].seized = true;
        }
        gc_sim::ThermalOraclePolicy tp{};
        tp.maxSafeTempC = 86;
        tp.requireFaultOnAllDead = true;
        tp.faultPublished = false;
        gc_sim::SimViolation deadV{};
        WIN_SIM_CHECK(!gc_sim::oracle_check_thermal_safety_ex(gN, tp, "win-all-seized-no-fault", deadV),
                      20975, "finding N allowed all-seized overheating without published fault");
        tp.faultPublished = true;
        gc_sim::SimViolation deadOkV{};
        WIN_SIM_CHECK(gc_sim::oracle_check_thermal_safety_ex(gN, tp, "win-all-seized-with-fault", deadOkV),
                      20976, "finding N rejected all-seized GPU even with fault published");
    }

    return 0;
}

GC_NOINLINE inline int run_suite_10e_diff_corpus(SimServiceHost& host) {
    // 10E (Finding K): Expanded multi-scenario normalized differential corpus.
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
            std::printf("DIFF_SUMMARY name=%s os=win ok=%d scalarGpu=%d lastVf=%d "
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
        if (!host.start_service()) return 20977;
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = 90; sel.gpuOffsetExcludeLowCount = 10;
        ServiceResponse r = host.apply(sel, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        emit_diff("selective_gpu_excl10", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 2. selective_to_uniform_pos (same session continues from selective!)
        DesiredSettings uni = make_base_desired();
        uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66;
        r = host.apply(uni, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("selective_to_uniform_pos", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 3. mem_offset_preserves_fan
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_service()) return 20977;
        DesiredSettings f60 = make_base_desired();
        f60.hasFan = true; f60.fanMode = FAN_MODE_FIXED; f60.fanAuto = false; f60.fanPercent = 60;
        (void)host.apply(f60);
        DesiredSettings m200 = make_base_desired();
        m200.hasMemOffset = true; m200.memOffsetMHz = 200;
        r = host.apply(m200);
        emit_diff("mem_preserves_fan", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 4. sparse_fan_only_auto
        DesiredSettings fa = make_base_desired();
        fa.hasFan = true; fa.fanMode = FAN_MODE_AUTO; fa.fanAuto = true;
        r = host.apply(fa);
        emit_diff("sparse_fan_only_auto", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 5. flatten_to_hard_pin
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_service()) return 20977;
        ServiceResponse s0 = host.get_snapshot();
        DesiredSettings fl = make_base_desired();
        fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 60;
        fl.lockMHz = s0.snapshot.curve[60].freq_kHz / 1000u + 30u;
        (void)host.apply(fl, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        DesiredSettings hp = fl; hp.lockMode = LOCK_MODE_HARD;
        r = host.apply(hp, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        emit_diff("flatten_to_hard_pin", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 5b. flatten_scalar_uniform (Turing FLATTEN@55 -> +20 MHz uniform non-reset)
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        if (!host.start_service()) return 20977;
        DesiredSettings flt = make_base_desired();
        flt.hasLock = true; flt.lockMode = LOCK_MODE_FLATTEN; flt.lockCi = 55;
        flt.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
        (void)host.apply(flt, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        DesiredSettings u20 = make_base_desired();
        u20.hasGpuOffset = true; u20.gpuOffsetMHz = 20;
        r = host.apply(u20, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("flatten_scalar_uniform", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 6. emergency_handback_3fan_partial (fan 2 refuses Auto, fan 0 refuses manual)
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_service()) return 20977;
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanMode = FAN_MODE_FIXED; f35.fanAuto = false; f35.fanPercent = 35;
        r = host.apply(f35);
        host.world.gpus[0].fans[0].writeRefused = true;
        host.world.gpus[0].fans[2].autoRefused = true;
        FanEmergencyHandbackReport hbRep{};
        char hbDet[192] = {};
        lock_service_runtime();
        const bool hbOk = nvml_emergency_fan_handback(&hbRep, hbDet, sizeof(hbDet));
        unlock_service_runtime();
        emit_diff("emergency_handback_3fan", host.world.gpus[0], hbOk,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind,
                  fan_emergency_handback_to_wire(hbRep.outcome));
        // 7. handback_stale_auto_unsup (Finding F variant 2)
        host.world.gpus[0].fans[0].writeRefused = false;
        host.world.gpus[0].fans[2].autoRefused = false;
        host.world.gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
        host.world.gpus[0].fans[2].targetDutyPct = 35;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        host.world.faultScheduler.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                                gc_sim::SIM_FAULT_MISSING_READBACK, 1, 1, 0, 2);
        lock_service_runtime();
        const bool hb2Ok = nvml_emergency_fan_handback(&hbRep, hbDet, sizeof(hbDet));
        unlock_service_runtime();
        emit_diff("handback_emg_unsup", host.world.gpus[0], hb2Ok,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind,
                  fan_emergency_handback_to_wire(hbRep.outcome));
        // 8. multi_gpu_isolation
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 44, 25);
        if (!host.start_service()) return 20977;
        ServiceResponse ms = host.get_snapshot();
        r = host.apply(f60, SimServiceHost::kSlotAdminA, &ms.snapshot.adapters[0]);
        emit_diff("multi_gpu_isolation", host.world.gpus[0],
                  r.status == SERVICE_STATUS_OK && host.world.gpus[1].totalHardwareWrites == 0,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
        // 9. failed_apply_rollback (combo + MEM fail + fan 2 auto refused)
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        if (!host.start_service()) return 20977;
        DesiredSettings combo = make_base_desired();
        combo.hasGpuOffset = true; combo.gpuOffsetMHz = 95;
        combo.hasPowerLimit = true; combo.powerLimitPct = 90;
        combo.hasFan = true; combo.fanMode = FAN_MODE_FIXED; combo.fanAuto = false; combo.fanPercent = 35;
        (void)host.apply(combo, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        host.world.gpus[0].fans[2].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
                                                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings failMem = make_base_desired();
        failMem.hasMemOffset = true; failMem.memOffsetMHz = 500;
        r = host.apply(failMem, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        emit_diff("failed_apply_rollback", host.world.gpus[0], r.status == SERVICE_STATUS_OK,
                  g_serviceActiveDesired, g_serviceHasActiveDesired,
                  r.snapshot.activeFanMode, (int)r.snapshot.fanFault.kind, r.snapshot.fanFault.handback);
    }
    return 0;
}

GC_NOINLINE inline int run_suite_10f_third_review_regressions(SimServiceHost& host) {
    // 10F-1 (Third review A + Fourth review E): First-ever failed manual fan
    // Apply (no prior ownership) MUST recover transient one-shot silent no-op
    // emergency duty writes to 100%, and retain emergency ownership + fault
    // when emergency writes persistently fail or Auto is refused.
    for (int variant = 0; variant < 3; ++variant) {
        const bool oneShotSilentNoop = (variant == 1);
        const bool persistentSilentNoop = (variant == 2);
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20980, "third-review A start failed");
        host.world.gpus[0].fans[2].autoRefused = true;
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int rMut = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                          gc_sim::SIM_FAULT_FAIL_AFTER_MUTATION, 1, 1, 0, 2);
        int rNoop = -1;
        if (oneShotSilentNoop) {
            rNoop = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                     gc_sim::SIM_FAULT_SILENT_NOOP, 1, 1, 0, 2);
        } else if (persistentSilentNoop) {
            rNoop = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                     gc_sim::SIM_FAULT_SILENT_NOOP, 1, 4, 0, 2);
        }
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanAuto = false; f35.fanMode = FAN_MODE_FIXED;
        f35.fanPercent = 35;
        const ServiceResponse r = host.apply(f35);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_ERROR && fs.rule_triggered(rMut) &&
                      (rNoop < 0 || fs.rule_triggered(rNoop)),
                      20980, "third-review A injected faults did not fire");
        const auto expectedHb = persistentSilentNoop
            ? SERVICE_FAN_HANDBACK_FAILED
            : SERVICE_FAN_HANDBACK_EMERGENCY_MAX;
        const unsigned int expectedDuty = persistentSilentNoop ? 35u : 100u;
        WIN_SIM_CHECK(g_serviceHasActiveDesired &&
                      g_serviceActiveDesired.hasFan &&
                      g_serviceActiveDesired.fanMode == FAN_MODE_FIXED &&
                      !g_app.fanFixedRuntimeActive &&
                      r.snapshot.activeFanMode != FAN_MODE_AUTO &&
                      r.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
                      r.snapshot.fanFault.handback == expectedHb &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[2].targetDutyPct == expectedDuty,
                      20981, "third-review A/E first failed manual Apply lost emergency recovery, ownership, or fault");
    }

    // 10F-1b (Fourth review E): Successful rollback Auto handback MUST NOT
    // trigger a second nvml_emergency_fan_handback() pass during service
    // write-failure retirement.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20981, "fourth-review E dup start failed");
        DesiredSettings combo = make_base_desired();
        combo.hasGpuOffset = true; combo.gpuOffsetMHz = 60;
        combo.hasFan = true; combo.fanAuto = false; combo.fanMode = FAN_MODE_FIXED; combo.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(combo).status == SERVICE_STATUS_OK, 20981, "fourth-review E dup setup failed");
        struct AutoCountCtx { int defaultFanCalls = 0; } actx{};
        host.world.faultScheduler.onBoundaryCtx = &actx;
        host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* p) {
            auto* c = static_cast<AutoCountCtx*>(p);
            if (api && std::strcmp(api, "nvmlDeviceSetDefaultFanSpeed_v2") == 0) {
                ++c->defaultFanCalls;
            }
        };
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings failMem = make_base_desired();
        failMem.hasMemOffset = true; failMem.memOffsetMHz = 500;
        const ServiceResponse rf = host.apply(failMem);
        host.world.faultScheduler.onBoundary = nullptr;
        host.world.faultScheduler.onBoundaryCtx = nullptr;
        if (!(rf.status == SERVICE_STATUS_ERROR && actx.defaultFanCalls == 3 &&
              host.world.gpus[0].all_fans_auto() && rf.snapshot.activeFanMode == FAN_MODE_AUTO)) {
            std::fprintf(stderr, "  [10F-1b] status=%u defaultFanCalls=%d allAuto=%d activeMode=%d msg=%s\n",
                         (unsigned)rf.status, actx.defaultFanCalls,
                         host.world.gpus[0].all_fans_auto() ? 1 : 0,
                         rf.snapshot.activeFanMode, rf.message);
        }
        WIN_SIM_CHECK(rf.status == SERVICE_STATUS_ERROR &&
                      actx.defaultFanCalls == 3 &&
                      host.world.gpus[0].all_fans_auto() &&
                      rf.snapshot.activeFanMode == FAN_MODE_AUTO,
                      20981, "fourth-review E verified rollback Auto ran duplicate handback pass");
    }

    // 10F-1c (Windows fuzz rand 251): A later failed Apply whose rollback
    // verifies Auto on all fans MUST clear a stale EMERGENCY_MAX handback fault.
    return 0;
}

GC_NOINLINE inline int run_suite_10f_fan_fault_and_recovery(SimServiceHost& host) {
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 51, 25);
        WIN_SIM_CHECK(host.start_service(), 21025, "10F-1c start failed");
        DesiredSettings fc = make_base_desired();
        fc.hasFan = true; fc.fanAuto = false; fc.fanMode = FAN_MODE_CURVE;
        fc.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(fc).status == SERVICE_STATUS_OK, 21025, "10F-1c curve failed");
        host.world.gpus[0].fans[1].autoRefused = true;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings mReq = make_base_desired();
        mReq.hasMemOffset = true; mReq.memOffsetMHz = 450;
        ServiceResponse r = host.apply(mReq);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_ERROR &&
                      r.snapshot.fanFault.handback == SERVICE_FAN_HANDBACK_EMERGENCY_MAX,
                      21025, "10F-1c expected emergency handback fault");
        host.world.gpus[0].fans[1].autoRefused = false;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        r = host.apply(mReq);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_ERROR &&
                      host.world.gpus[0].all_fans_auto() &&
                      r.snapshot.activeFanMode == FAN_MODE_AUTO &&
                      r.snapshot.fanFault.kind == SERVICE_FAN_FAULT_NONE,
                      21026, "10F-1c verified Auto rollback left stale EMERGENCY_MAX fault");
    }

    // 10F-2 (Third review B): Successful-but-ineffective emergency speed write
    // (SILENT_NOOP) after policy readback failure MUST trigger bounded Auto
    // recovery rather than stranding the fan at manual 35%.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 20982, "third-review B start failed");
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanAuto = false; f35.fanMode = FAN_MODE_FIXED;
        f35.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(f35).status == SERVICE_STATUS_OK, 20982,
                      "third-review B setup failed");
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        const int rPol = fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                                          gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 2);
        const int rNoop = fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                                           gc_sim::SIM_FAULT_SILENT_NOOP, 1, 1, 0, 2);
        FanEmergencyHandbackReport rep{};
        char det[192] = {};
        lock_service_runtime();
        const bool ok = nvml_emergency_fan_handback(&rep, det, sizeof(det));
        unlock_service_runtime();
        WIN_SIM_CHECK(fs.rule_triggered(rPol) && fs.rule_triggered(rNoop) &&
                      ok && rep.recoveryAutoAttemptedCount == 1 &&
                      host.world.gpus[0].fans[2].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW,
                      20982, "third-review B SILENT_NOOP emergency write left fan stranded at 35%");
    }

    // 10F-2b (Fifth review Finding 8 Cases A & B on real Windows NVML handback).
    {
        // Case A: policyUnsupported + setDefaultFanSpeed SILENT_NOOP +
        // setFanControlPolicy(AUTO) fail must NOT assume Auto (duty fails ->
        // auto-setter-conflict surfaced explicitly).
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 21050, "10F-2b start failed");
        DesiredSettings f35 = make_base_desired();
        f35.hasFan = true; f35.fanAuto = false; f35.fanMode = FAN_MODE_FIXED;
        f35.fanPercent = 35;
        WIN_SIM_CHECK(host.apply(f35).status == SERVICE_STATUS_OK, 21050, "10F-2b setup failed");
        auto& fs = host.world.faultScheduler;
        fs.clear_rules();
        fs.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                         gc_sim::SIM_FAULT_MISSING_READBACK, 1, 8, 0, 0);
        fs.add_api_fault("nvmlDeviceSetDefaultFanSpeed_v2",
                         gc_sim::SIM_FAULT_SILENT_NOOP, 1, 4, 0, 0);
        fs.add_api_fault("nvmlDeviceSetFanControlPolicy",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 0);
        fs.add_api_fault("nvmlDeviceSetFanSpeed_v2",
                         gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 4, 0, 0);
        FanEmergencyHandbackReport repA{};
        char detA[192] = {};
        lock_service_runtime();
        const bool okA = nvml_emergency_fan_handback(&repA, detA, sizeof(detA));
        unlock_service_runtime();
        WIN_SIM_CHECK(!okA && repA.outcome == FAN_HANDBACK_OUTCOME_PARTIAL &&
                      repA.assumedAutoCount == 0 &&
                      std::strstr(repA.summary, "auto-setter-conflict") != nullptr,
                      21050, "10F-2b Case A falsely assumed Auto on setter conflict");

        // Case B: pass-1 Auto OK -> policy read fails -> emergency SILENT_NOOP ->
        // recovery Auto fails -> one bounded final emergency retry secures 100%.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        WIN_SIM_CHECK(host.start_service(), 21051, "10F-2b Case B start failed");
        WIN_SIM_CHECK(host.apply(f35).status == SERVICE_STATUS_OK, 21051, "10F-2b Case B setup failed");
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
        char detB[192] = {};
        lock_service_runtime();
        const bool okB = nvml_emergency_fan_handback(&repB, detB, sizeof(detB));
        unlock_service_runtime();
        WIN_SIM_CHECK(!okB && repB.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING &&
                      repB.recoveryAutoAttemptedCount == 1 &&
                      repB.recoveryEmergencyAttemptedCount == 1 &&
                      host.world.gpus[0].fans[0].targetDutyPct == 100,
                      21051, "10F-2b Case B did not attempt final bounded emergency retry");
    }

    // 10F-2c (Fifth review standby power-limit regression, discovered by fuzz seq 62):
    // After standby/resume resets hardware powerLimitMw from 97% back to 100% stock,
    // standby restore MUST read fresh power and rewrite 97% instead of trusting stale cache.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 36, 25);
        WIN_SIM_CHECK(host.start_service(), 21052, "10F-2c start failed");
        DesiredSettings p97 = make_base_desired();
        p97.hasPowerLimit = true; p97.powerLimitPct = 97;
        WIN_SIM_CHECK(host.apply(p97, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      21052, "10F-2c initial 97% power Apply failed");
        const unsigned int wantMw = (unsigned int)((unsigned long long)host.world.gpus[0].profile.powerDefaultMw * 97ull / 100ull);
        WIN_SIM_CHECK(host.world.gpus[0].powerLimitMw == wantMw,
                      21052, "10F-2c initial power mismatch");
        host.suspend_and_resume(30000ull, 30, true);
        WIN_SIM_CHECK(host.world.gpus[0].powerLimitMw == wantMw,
                      21052, "10F-2c standby restore skipped power write due to stale cached powerLimitPct");
        // Another program takes the limit back after the last reading: the same
        // settings have to be written again, with and without a reset first.
        for (const bool resetFirst : {false, true}) {
            host.beforeRequest = [&] { host.world.gpus[0].powerLimitMw = host.world.gpus[0].profile.powerDefaultMw; };
            WIN_SIM_CHECK(host.apply(p97, SimServiceHost::kSlotAdminA, nullptr,
                                     SERVICE_APPLY_ORIGIN_GUI, resetFirst).status == SERVICE_STATUS_OK &&
                          host.world.gpus[0].powerLimitMw == wantMw,
                          21052, "10F-2c an Apply trusted an old power limit reading");
        }
    }
    return 0;
}

GC_NOINLINE inline int run_suite_10f_cache_sensor_and_ct01(SimServiceHost& host) {

    // 10F-3 (Third review E): Simplified Pascal -10 MHz excl=10 -> reset to
    // stock on suspend/resume -> +66 MHz uniform MUST yield +66 (NOT +76!).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20983, "third-review E start failed");
        DesiredSettings sel = make_base_desired();
        sel.hasGpuOffset = true; sel.gpuOffsetMHz = -10; sel.gpuOffsetExcludeLowCount = 10;
        WIN_SIM_CHECK(host.apply(sel, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20983, "third-review E -10 excl=10 Apply failed");
        host.suspend_and_resume(30000ull, 30, true);
        // Simulate hardware reset to stock while stale session selective fields remain.
        host.world.gpus[0].reset_hardware_to_stock(30);
        g_app.appliedGpuOffsetMHz = -10;
        g_app.appliedGpuOffsetExcludeLowCount = 10;
        DesiredSettings uni = make_base_desired();
        uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66;
        const ServiceResponse ur = host.apply(uni, SimServiceHost::kSlotAdminA, nullptr,
                                              SERVICE_APPLY_ORIGIN_GUI, false);
        const int lastCi = host.world.gpus[0].top_point();
        const int lastVf = vf_graphics_offset_khz(
            host.world.gpus[0].profile.backend, host.world.gpus[0].rawControlDelta[lastCi]);
        WIN_SIM_CHECK(ur.status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].active_scalar_gpu_offset_mhz() == 66 &&
                      lastVf == 0,
                      20983, "third-review E stale -10 MHz invented phantom positive VF delta");
    }

    // 10F-4 (Third review J): Real fan curve runtime under frozen reported temp
    // (40C) while real load jumps to 280W — runtime obeys available telemetry
    // truthfully while sensor plausibility oracle detects the physical hazard.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 40, 25);
        WIN_SIM_CHECK(host.start_service(), 20984, "third-review J start failed");
        DesiredSettings fc = make_base_desired();
        fc.hasFan = true; fc.fanAuto = false; fc.fanMode = FAN_MODE_CURVE;
        fc.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(fc).status == SERVICE_STATUS_OK, 20984,
                      "third-review J curve Apply failed");
        auto& g = host.world.gpus[0];
        g.sensorFrozen = true;
        g.sensorFrozenTempC = 40;
        g.set_workload(280, 98, 80);
        for (int i = 0; i < 12; ++i) host.step_time(3000ull);
        gc_sim::SimViolation sv{};
        WIN_SIM_CHECK(g.reported_sensor_temp_c() == 40 &&
                      !gc_sim::oracle_check_sensor_plausibility(g, 40, 15, "win-live-frozen-rt", sv),
                      20984, "third-review J live fan runtime frozen sensor hazard undetected");
    }

    // 10F-5 (Seed 1 regression): CT-01 pre-write clamp refusal on Pascal MUST
    // NOT set writeAttempted or wipe active FLATTEN ownership.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20997, "10F-5 start failed");
        DesiredSettings fl = make_base_desired();
        fl.hasGpuOffset = true; fl.gpuOffsetMHz = 52; fl.gpuOffsetExcludeLowCount = 10;
        fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 65;
        fl.lockMHz = effective_stock_khz(host.world.gpus[0], 65) / 1000u + 60u;
        WIN_SIM_CHECK(host.apply(fl, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20997, "10F-5 initial FLATTEN failed");
        DesiredSettings memOnly = make_base_desired();
        memOnly.hasMemOffset = true; memOnly.memOffsetMHz = 200;
        const ServiceResponse refused = host.apply(memOnly);
        WIN_SIM_CHECK(refused.status == SERVICE_STATUS_ERROR &&
                      g_serviceHasActiveDesired &&
                      g_serviceActiveDesired.hasLock &&
                      g_serviceActiveDesired.lockMode == LOCK_MODE_FLATTEN &&
                      g_serviceActiveDesired.lockCi == 65 &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[79]) == -2500000,
                      20997, "10F-5 CT-01 refusal wiped active FLATTEN ownership");
    }
    return 0;
}

GC_NOINLINE inline int run_suite_10f_lock_transitions(SimServiceHost& host) {
    // 10F-6 (Seed 8 regression): Blackwell zeroPriorScalarBeforeCurveBatch MUST
    // clear currentActiveGpuOffsetExcludeLowCount so excluded low points never
    // absorb the shifted scalar delta (+43/+36 MHz).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20998, "10F-6 start failed");
        DesiredSettings s1 = make_base_desired();
        s1.hasGpuOffset = true; s1.gpuOffsetMHz = -43; s1.gpuOffsetExcludeLowCount = 10;
        WIN_SIM_CHECK(host.apply(s1, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20998, "10F-6 -43 excl=10 failed");
        DesiredSettings u1 = make_base_desired();
        u1.hasGpuOffset = true; u1.gpuOffsetMHz = 88;
        WIN_SIM_CHECK(host.apply(u1, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[0]) == 88000,
                      20998, "10F-6 Blackwell +88 stacked shifted delta onto ci=0");
        DesiredSettings s2 = make_base_desired();
        s2.hasGpuOffset = true; s2.gpuOffsetMHz = -36; s2.gpuOffsetExcludeLowCount = 10;
        WIN_SIM_CHECK(host.apply(s2, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK,
                      20998, "10F-6 -36 excl=10 failed");
        DesiredSettings s3 = make_base_desired();
        s3.hasGpuOffset = true; s3.gpuOffsetMHz = 101; s3.gpuOffsetExcludeLowCount = 10;
        WIN_SIM_CHECK(host.apply(s3, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[0]) == 0,
                      20998, "10F-6 Blackwell +101 excl=10 leaked +36 MHz onto ci=0");
    }

    // 10F-7 (Seeds 20 & 12 regression): Non-resetting replacement over an owned
    // FLATTEN tail clears superseded tail points on both split (Lovelace) and
    // global-VF (Future Arch) backends.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20999, "10F-7a start failed");
        DesiredSettings fl = make_base_desired();
        fl.hasGpuOffset = true; fl.gpuOffsetMHz = -44;
        fl.hasLock = true; fl.lockMode = LOCK_MODE_FLATTEN; fl.lockCi = 77;
        fl.lockMHz = effective_stock_khz(host.world.gpus[0], 77) / 1000u + 60u;
        WIN_SIM_CHECK(host.apply(fl, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20999, "10F-7a FLATTEN failed");
        DesiredSettings u = make_base_desired();
        u.hasGpuOffset = true; u.gpuOffsetMHz = 27;
        WIN_SIM_CHECK(host.apply(u, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].active_scalar_gpu_offset_mhz() == 27 &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[77]) == 0,
                      20999, "10F-7a Lovelace uniform scalar left -2500 MHz FLATTEN tail");

        host.reset_all();
        host.world.add_gpu(gc_sim::make_unsupported_future_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20999, "10F-7b start failed");
        DesiredSettings ff = make_base_desired();
        ff.hasGpuOffset = true; ff.gpuOffsetMHz = -10;
        ff.hasLock = true; ff.lockMode = LOCK_MODE_FLATTEN; ff.lockCi = 57;
        ff.lockMHz = effective_stock_khz(host.world.gpus[0], 57) / 1000u + 60u;
        WIN_SIM_CHECK(host.apply(ff, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20999, "10F-7b FLATTEN failed");
        DesiredSettings hp = make_base_desired();
        hp.hasGpuOffset = true; hp.gpuOffsetMHz = 37;
        hp.hasLock = true; hp.lockMode = LOCK_MODE_HARD; hp.lockCi = 66;
        hp.lockMHz = effective_stock_khz(host.world.gpus[0], 66) / 1000u + 60u;
        WIN_SIM_CHECK(host.apply(hp, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[60]) == 37000 &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[66]) == 37000,
                      20999, "10F-7b global-VF HARD replacement failed to write +37 MHz on ci=60/66");
        DesiredSettings un = make_base_desired();
        un.hasGpuOffset = true; un.gpuOffsetMHz = -37;
        WIN_SIM_CHECK(host.apply(un, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[12]) == -37000 &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[66]) == -37000,
                      20999, "10F-7b global-VF +37 -> -37 left ci=12 or HARD anchor ci=66 stale");

        // 10F-7c (Blackwell seed 122 regression): releasing an owned HARD pin
        // via a non-resetting uniform GPU offset MUST clear the HARD anchor
        // bump (ci=63) instead of leaving it shifted on the curve.
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 46, 25);
        WIN_SIM_CHECK(host.start_service(), 20999, "10F-7c start failed");
        DesiredSettings hPin = make_base_desired();
        hPin.hasGpuOffset = true; hPin.gpuOffsetMHz = -45;
        hPin.hasLock = true; hPin.lockMode = LOCK_MODE_HARD; hPin.lockCi = 63;
        hPin.lockMHz = effective_stock_khz(host.world.gpus[0], 63) / 1000u + 56u;
        WIN_SIM_CHECK(host.apply(hPin, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      20999, "10F-7c HARD anchor failed");
        DesiredSettings relUni = make_base_desired();
        relUni.hasGpuOffset = true; relUni.gpuOffsetMHz = -35;
        WIN_SIM_CHECK(host.apply(relUni, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[63]) == -35000,
                      20999, "10F-7c releasing HARD pin via uniform offset left anchor ci=63 stale");
    }

    // 10F-8 (Seed 41 regression): Negative uniform scalar clears outgoing
    // positive VF offsets and HARD lock anchor bumps instead of stacking.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        WIN_SIM_CHECK(host.start_service(), 21000, "10F-8 start failed");
        DesiredSettings h1 = make_base_desired();
        h1.hasGpuOffset = true; h1.gpuOffsetMHz = 47; h1.gpuOffsetExcludeLowCount = 10;
        h1.hasLock = true; h1.lockMode = LOCK_MODE_HARD; h1.lockCi = 62;
        h1.lockMHz = effective_stock_khz(host.world.gpus[0], 62) / 1000u + 100u;
        WIN_SIM_CHECK(host.apply(h1, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, true).status == SERVICE_STATUS_OK,
                      21000, "10F-8 HARD lci=62 failed");
        DesiredSettings h2 = make_base_desired();
        h2.hasGpuOffset = true; h2.gpuOffsetMHz = 12; h2.gpuOffsetExcludeLowCount = 10;
        h2.hasLock = true; h2.lockMode = LOCK_MODE_HARD; h2.lockCi = 69;
        h2.lockMHz = effective_stock_khz(host.world.gpus[0], 69) / 1000u + 60u;
        WIN_SIM_CHECK(host.apply(h2, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[62]) == 12000,
                      21000, "10F-8 replaced HARD anchor ci=62 retained bump");
        DesiredSettings neg = make_base_desired();
        neg.hasGpuOffset = true; neg.gpuOffsetMHz = -18;
        WIN_SIM_CHECK(host.apply(neg, SimServiceHost::kSlotAdminA, nullptr,
                                 SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].active_scalar_gpu_offset_mhz() == -18 &&
                      vf_graphics_offset_khz(host.world.gpus[0].profile.backend,
                                             host.world.gpus[0].rawControlDelta[62]) == 0,
                      21000, "10F-8 negative scalar -18 left positive VF delta active");
    }
    return 0;
}

inline int run_suite_10_second_review_regressions(SimServiceHost& host) {
    if (int rc = run_suite_10a_finding_c(host)) return rc;
    if (int rc = run_suite_10b_finding_d(host)) return rc;
    if (int rc = run_suite_10c_finding_f(host)) return rc;
    if (int rc = run_suite_10d_fault_interleave_thermal(host)) return rc;
    if (int rc = run_suite_10e_diff_corpus(host)) return rc;
    if (int rc = run_suite_10f_third_review_regressions(host)) return rc;
    if (int rc = run_suite_10f_fan_fault_and_recovery(host)) return rc;
    if (int rc = run_suite_10f_cache_sensor_and_ct01(host)) return rc;
    if (int rc = run_suite_10f_lock_transitions(host)) return rc;
    return 0;
}

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_S2_H
