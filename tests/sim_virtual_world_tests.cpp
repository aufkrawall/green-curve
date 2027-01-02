// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Self-tests for the unified virtual GPU/OS world, closed-loop thermal physics,
// binary NVML/NvAPI ABI dispatcher, overdrive watchdog, and safety oracles
// (assertion codes 20520-20545).

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"
#include "sim_reference_model.h"
#include "fan_emergency_handback_policy.h"
#include "test_exit_status.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using namespace gc_sim;

static int test_gpu_roster_and_thermal_boost_physics() {
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();

    // Verify all 9 hardware profiles initialize cleanly and preserve their contracts.
    const SimGpuProfile roster[] = {
        make_pascal_gp102_profile(1),
        make_turing_tu102_profile(2),
        make_ampere_ga102_profile(3),
        make_lovelace_ad102_profile(4),
        make_blackwell_gb205_profile(5),
        make_unsupported_future_profile(6),
        make_fanless_notebook_profile(7),
        make_cmp_mining_profile(8),
    };
    for (unsigned int i = 0; i < 8; ++i) {
        if (world->add_gpu(roster[i], 50, 25) != i) return 20520;
    }
    if (world->visible_nvml_count() != 8) return 20521;

    // Unsupported / future GPU MUST retain default read + write support.
    const VirtualGpuDevice& futureGpu = world->gpus[5];
    if (futureGpu.profile.family != GPU_FAMILY_UNKNOWN ||
        !futureGpu.profile.backend->readSupported ||
        !futureGpu.profile.backend->writeSupported ||
        !futureGpu.profile.backend->bestGuessOnly)
        return 20522;

    // Lovelace (Ada) profile uses 1x VF units, separate NVML scalar route, 3 fans.
    const VirtualGpuDevice& ada = world->gpus[3];
    if (ada.profile.family != GPU_FAMILY_LOVELACE ||
        ada.profile.backend->graphicsFrequencyScale != 1 ||
        !ada.profile.separateNvmlGraphicsScalar ||
        ada.profile.fanCount != 3)
        return 20523;

    // Temperature-driven Boost physics: cold GPU boosts higher, hot GPU drops lower.
    VirtualGpuDevice& bw = world->gpus[4];
    VFCurvePoint warmCurve[VF_NUM_POINTS]{};
    VFCurvePoint coldCurve[VF_NUM_POINTS]{};
    VFCurvePoint hotCurve[VF_NUM_POINTS]{};
    bw.gpuTempMilliC = 50000;
    bw.evaluate_live_curve(warmCurve, nullptr);
    bw.gpuTempMilliC = 15000; // very cold boot
    bw.evaluate_live_curve(coldCurve, nullptr);
    bw.gpuTempMilliC = 85000; // hot boot
    bw.evaluate_live_curve(hotCurve, nullptr);
    if (coldCurve[80].freq_kHz <= warmCurve[80].freq_kHz + 30000u ||
        hotCurve[80].freq_kHz + 30000u >= warmCurve[80].freq_kHz)
        return 20524;

    // Driver flatten-tail saturation: control table reads back -2500 MHz on the
    // whole tail while physical live clocks lower by at most -1005 MHz (so the
    // 3090 MHz peak saturates near 2085 MHz rather than dropping to the anchor).
    bw.gpuTempMilliC = 50000;
    bw.profile.driverFlattenTailCapKHz = -1005000;
    for (int ci = 56; ci < 128; ++ci) bw.rawControlDelta[ci] = -2500000;
    int offKHz[VF_NUM_POINTS]{};
    VFCurvePoint satCurve[VF_NUM_POINTS]{};
    bw.evaluate_live_curve(satCurve, offKHz);
    if (offKHz[127] != -2500000) return 20525;
    if (satCurve[127].freq_kHz < 2070000u || satCurve[127].freq_kHz > 2100000u)
        return 20526;

    // Integrated SoC profile sanity check.
    const SimGpuProfile soc = make_integrated_soc_profile(9);
    if (!soc.unifiedMemory || soc.fanCount != 0 || soc.powerSupported)
        return 20527;

    active_world() = nullptr;
    return 0;
}

static int test_closed_loop_thermal_overheating_and_oracles() {
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();
    world->add_gpu(make_blackwell_gb205_profile(1), 35, 25);

    NvmlApi api{};
    sim_fill_nvml_api(api);
    if (api.init() != NVML_SUCCESS) return 20528;
    nvmlDevice_t dev = nullptr;
    if (api.getHandleByIndex(0, &dev) != NVML_SUCCESS || !dev) return 20529;

    // Scenario A: healthy driver AUTO keeps a 250W gaming load thermally safe.
    world->gpus[0].set_workload(250, 99, 80);
    for (int s = 0; s < 120; ++s) world->advance_time(1000);
    SimViolation v{};
    if (!oracle_check_thermal_safety(world->gpus[0], 85, "auto-load", v) || v.failed)
        return 20530;

    // Scenario B: stranded low 30% manual fan under 250W load MUST overheat
    // (proving our thermal plant actually catches stranded-fan overheating!).
    world->gpus[0].reset_hardware_to_stock(45);
    if (api.setFanSpeed(dev, 0, 30) != NVML_SUCCESS ||
        api.setFanSpeed(dev, 1, 30) != NVML_SUCCESS)
        return 20531;
    world->gpus[0].set_workload(250, 99, 80);
    for (int s = 0; s < 120; ++s) world->advance_time(1000);
    SimViolation overheated{};
    if (oracle_check_thermal_safety(world->gpus[0], 88, "stranded-30pct", overheated) ||
        !overheated.failed || overheated.code != 20500)
        return 20532;

    // Scenario C: orphaned manual fan oracle catches inactive runtime with 30% manual fan,
    // and passes after verified AUTO handback or emergency 100%.
    SimViolation orphan{};
    if (oracle_check_no_orphaned_manual_fan(world->gpus[0], false, "orphan-check", orphan) ||
        !orphan.failed || orphan.code != 20501)
        return 20533;
    if (api.setDefaultFanSpeed(dev, 0) != NVML_SUCCESS ||
        api.setDefaultFanSpeed(dev, 1) != NVML_SUCCESS)
        return 20534;
    orphan = SimViolation{};
    if (!oracle_check_no_orphaned_manual_fan(world->gpus[0], false, "after-auto", orphan))
        return 20535;

    // Scenario D: Overdrive watchdog catches an uncapped curve raise under load,
    // and accepts the same write when NVML locked-clock ceiling is armed first.
    world->gpus[0].reset_hardware_to_stock(50);
    world->gpus[0].set_workload(220, 95, 70);
    world->gpus[0].monitorOverdrive = true;
    world->gpus[0].safeTransitionCeilingMHz = 2600;
    nvmlClockOffset_t off{};
    off.version = nvmlClockOffset_v1;
    off.type = NVML_CLOCK_GRAPHICS;
    off.pstate = NVML_PSTATE_0;
    off.clockOffsetMHz = 200;
    if (api.setClockOffsets(dev, &off) != NVML_SUCCESS) return 20536;
    SimViolation ov{};
    if (oracle_check_no_overdrive(world->gpus[0], "uncapped-raise", ov) ||
        !ov.failed || ov.code != 20507)
        return 20537;

    // Now arm the ceiling BEFORE raising clocks -> zero overdrive excursions!
    world->gpus[0].reset_hardware_to_stock(50);
    world->gpus[0].overdriveExcursionCount = 0;
    world->gpus[0].firstExcursion = OverdriveExcursion{};
    world->gpus[0].monitorOverdrive = true;
    world->gpus[0].safeTransitionCeilingMHz = 2600;
    if (api.setGpuLockedClocks(dev, 0, 2600) != NVML_SUCCESS) return 20538;
    if (api.setClockOffsets(dev, &off) != NVML_SUCCESS) return 20539;
    ov = SimViolation{};
    if (!oracle_check_no_overdrive(world->gpus[0], "capped-raise", ov))
        return 20540;

    // Scenario E: LockOrderOracle catches ABBA inversion and VEH driver-under-appLock.
    world->lockOracle.reset();
    world->lockOracle.acquire(SIM_LOCK_APP);
    unsigned int t = 0;
    (void)api.getTemperature(dev, NVML_TEMPERATURE_GPU, &t);
    world->lockOracle.acquire(SIM_LOCK_RUNTIME); // inversion: RUNTIME < APP
    world->lockOracle.release(SIM_LOCK_RUNTIME);
    world->lockOracle.release(SIM_LOCK_APP);
    SimViolation lockV{};
    if (oracle_check_lock_order(world->lockOracle, "lock-check", lockV) ||
        !lockV.failed || lockV.code != 20508 ||
        world->lockOracle.driverCallUnderAppLockCount != 1 ||
        world->lockOracle.inversionCount != 1)
        return 20541;

    // Scenario F: Suspend/resume boottime jump vs monotonic clock, and reboot bootId rotation.
    world->lockOracle.reset();
    const unsigned long long monoBefore = world->monotonicMs;
    const unsigned long long bootBefore = world->boottimeMs;
    world->suspend_for(600000ull, 24, true);
    if (world->monotonicMs != monoBefore || world->boottimeMs != bootBefore + 600000ull ||
        world->gpus[0].effective_temp_c() != 24 || world->gpus[0].pinActive)
        return 20542;

    char oldBootId[64] = {};
    std::snprintf(oldBootId, sizeof(oldBootId), "%s", world->bootId);
    world->reboot(82, 30); // hot reboot at 82C
    if (std::strcmp(oldBootId, world->bootId) == 0 ||
        world->gpus[0].effective_temp_c() != 82 ||
        world->nvmlInitRefs != 0)
        return 20543;

    // Scenario G: Multi-GPU NVML!=NvAPI permutation and PCI lookup integrity.
    world->reset();
    world->add_gpu(make_blackwell_gb205_profile(1), 40, 25);
    world->add_gpu(make_pascal_gp102_profile(7), 42, 25);
    world->nvmlOrder[0] = 1;
    world->nvmlOrder[1] = 0;
    world->nvapiOrder[0] = 0;
    world->nvapiOrder[1] = 1;
    if (api.init() != NVML_SUCCESS) return 20544;
    nvmlDevice_t d0 = nullptr;
    nvmlPciInfo_t pci{};
    if (api.getHandleByIndex(0, &d0) != NVML_SUCCESS ||
        api.getPciInfo(d0, &pci) != NVML_SUCCESS ||
        pci.bus != 7 || pci.pciDeviceId != 0x1B0610DEu)
        return 20545;

    active_world() = nullptr;
    return 0;
}

static int test_negative_controls_and_emergency_handback() {
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();

    // 1. Finding 3: exit code normalization never truncates %256 codes to 0.
    if (gc_test_exit_code(0) != 0) return 20564;
    static_assert(20480 % 256 == 0 && 20736 % 256 == 0, "these stand for codes that truncate to 0");
    if (gc_test_exit_code(20480) == 0 || gc_test_exit_code(20736) == 0 ||
        gc_test_exit_code(256) == 0 || gc_test_exit_code(512) == 0 ||
        gc_test_exit_code(-5) == 0 || gc_test_exit_code(128) == 0)
        return 20565;
#if !defined(_WIN32)
    if (gc_test_exit_code(120) != 120 || gc_test_exit_code(42) != 42)
        return 20566;
#endif

    // 2. Finding 6: LockOrderOracle::check_disk_io catches disk I/O under APP/FAN_WAKE
    //    while allowing Linux daemon's real g_lock contract.
    world->lockOracle.reset();
    world->lockOracle.acquire(SIM_LOCK_DAEMON);
    world->lockOracle.check_disk_io("linux_state_store");
    world->lockOracle.release(SIM_LOCK_DAEMON);
    if (world->lockOracle.diskIoUnderAppLockCount != 0) return 20567;
    world->lockOracle.acquire(SIM_LOCK_APP);
    world->lockOracle.check_disk_io("RegSetValueExW");
    world->lockOracle.release(SIM_LOCK_APP);
    SimViolation diskV{};
    if (oracle_check_lock_order(world->lockOracle, "disk-under-app", diskV) ||
        world->lockOracle.diskIoUnderAppLockCount != 1)
        return 20568;

    // 3. Finding 7 negative controls (all 7 required conditions):
    // 3a. 3-fan Lovelace with 1 seized fan + 2 healthy fans stranded at 30% -> 110C MUST FAIL!
    world->reset();
    world->add_gpu(make_lovelace_ad102_profile(1), 110, 25);
    world->gpus[0].fans[0].seized = true;
    world->gpus[0].fans[1].policy = NVML_FAN_POLICY_MANUAL;
    world->gpus[0].fans[1].targetDutyPct = 30;
    world->gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
    world->gpus[0].fans[2].targetDutyPct = 30;
    SimViolation degV{};
    if (oracle_check_thermal_safety(world->gpus[0], 88, "one-dead-two-stranded", degV) ||
        degV.code != 20500)
        return 20569;

    // 3b. Temporary thermal excursion followed by cooling before check -> window peak catches it!
    world->reset();
    world->add_gpu(make_lovelace_ad102_profile(1), 45, 25);
    world->gpus[0].reset_thermal_window();
    world->gpus[0].windowPeakTempMilliC = 96000;
    SimViolation peakV{};
    if (oracle_check_thermal_safety(world->gpus[0], 88, "transient-excursion", peakV) ||
        peakV.code != 20500)
        return 20570;

    // 3c. Stale/frozen sensor reporting plausible 45C while GPU hits 95C -> MUST FAIL 20512!
    world->gpus[0].gpuTempMilliC = 95000;
    world->gpus[0].sensorFrozen = true;
    world->gpus[0].sensorFrozenTempC = 45;
    SimViolation sensV{};
    if (oracle_check_sensor_plausibility(
            world->gpus[0], world->gpus[0].reported_sensor_temp_c(), 15, "frozen-sensor", sensV) ||
        sensV.code != 20512)
        return 20571;

    // 3d. Dishonest handback claiming Auto while fan stays manual at 35% -> MUST FAIL 20513!
    world->reset();
    world->add_gpu(make_lovelace_ad102_profile(1), 55, 25);
    world->gpus[0].fans[2].policy = NVML_FAN_POLICY_MANUAL;
    world->gpus[0].fans[2].targetDutyPct = 35;
    SimViolation hbV{};
    if (oracle_check_handback_truthfulness(world->gpus[0], true, false, "dishonest-auto", hbV) ||
        hbV.code != 20513)
        return 20572;
    hbV = SimViolation{};
    if (oracle_check_handback_truthfulness(world->gpus[0], false, false, "unreported-unsafe", hbV) ||
        hbV.code != 20513)
        return 20573;

    // 3e. Watchdog oracle detects driver call executed with depth == 0.
    world->reset();
    world->add_gpu(make_lovelace_ad102_profile(1), 55, 25);
    world->faultScheduler.reset();
    world->faultScheduler.requireWatchdogOnCalls = true;
    long fakeDepth = 0;
    world->faultScheduler.externalWatchdogDepthPtr = &fakeDepth;
    NvmlApi api{};
    sim_fill_nvml_api(api);
    (void)api.init();
    nvmlDevice_t dev = nullptr;
    (void)api.getHandleByIndex(0, &dev);
    unsigned int tmp = 0;
    (void)api.getTemperature(dev, NVML_TEMPERATURE_GPU, &tmp);
    SimViolation wdV{};
    if (oracle_check_watchdog_coverage(*world, "no-wd", wdV) || wdV.code != 20514)
        return 20574;

    // 4. Finding 11: SimFaultScheduler hitNth, silent no-op, fail-after-mutation, and reachability.
    world->faultScheduler.reset();
    const int r1 = world->faultScheduler.add_api_fault(
        "nvmlDeviceSetClockOffsets(GRAPHICS)", SIM_FAULT_FAIL_AFTER_MUTATION, 2, 2, 0);
    const int rUnreached = world->faultScheduler.add_api_fault(
        "nonexistentApi", SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
    nvmlClockOffset_t off{};
    off.version = nvmlClockOffset_v1;
    off.type = NVML_CLOCK_GRAPHICS;
    off.pstate = NVML_PSTATE_0;
    off.clockOffsetMHz = 50;
    if (api.setClockOffsets(dev, &off) != NVML_SUCCESS) return 20575;
    off.clockOffsetMHz = 75;
    if (api.setClockOffsets(dev, &off) == NVML_SUCCESS ||
        world->gpus[0].scalarGpuOffsetP0MHz != 75 ||
        !world->faultScheduler.rule_triggered(r1) ||
        world->faultScheduler.traceCount < 2)
        return 20576;
    SimViolation unreachV{};
    if (oracle_check_fault_triggered(world->faultScheduler, rUnreached, "unreached", unreachV) ||
        unreachV.code != 20515)
        return 20577;

    // 5. Finding 13: Hardware-model fidelity (fan ramp inertia + sensor lag + TjMax throttling).
    world->reset();
    world->add_gpu(make_blackwell_gb205_profile(1), 40, 25);
    world->gpus[0].fans[0].fanRampPctPerSec = 20;
    world->gpus[0].fans[0].policy = NVML_FAN_POLICY_MANUAL;
    world->gpus[0].fans[0].targetDutyPct = 100;
    world->gpus[0].fans[0].physicalDutyMilliPct = 30000;
    world->gpus[0].sensorLagTauMs = 4000;
    world->gpus[0].sensorQuantStepC = 2;
    world->gpus[0].set_workload(260, 99, 80);
    world->advance_time(1000);
    if (world->gpus[0].fans[0].measuredDutyPct < 45 ||
        world->gpus[0].fans[0].measuredDutyPct > 55)
        return 20578;
    world->gpus[0].gpuTempMilliC = 95000;
    world->advance_time(500);
    if (!world->gpus[0].hwThrottled) return 20579;

    // 6. Finding 1 shared emergency handback policy permutations (1/2/3 fans,
    //    exact reviewer combo: f0 refuses manual, f2 refuses Auto!).
    {
        bool autoRef[3] = {false, false, true};
        bool manRef[3] = {true, false, false};
        bool polIsAuto[3] = {false, false, false};
        int tgt[3] = {35, 35, 35};
        const FanEmergencyHandbackReport rep = fan_emergency_handback_execute(
            3, 30, 100, true,
            [&](unsigned int f) {
                if (autoRef[f]) return false;
                polIsAuto[f] = true; tgt[f] = 0; return true;
            },
            [&](unsigned int f, int pct) {
                if (manRef[f]) return false;
                polIsAuto[f] = false; tgt[f] = pct; return true;
            },
            [&](unsigned int f) {
                FanHandbackReadResult r{};
                r.readOk = true; r.policyKnown = true;
                r.isAuto = polIsAuto[f]; r.isManual = !polIsAuto[f];
                r.targetKnown = true; r.targetPct = tgt[f];
                r.measuredKnown = true; r.measuredPct = tgt[f];
                return r;
            });
        if (rep.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
            rep.autoVerifiedCount != 2 || rep.emergencyVerifiedCount != 1 ||
            !polIsAuto[0] || !polIsAuto[1] || polIsAuto[2] || tgt[2] != 100 ||
            fan_emergency_handback_to_wire(rep.outcome) != SERVICE_FAN_HANDBACK_EMERGENCY_MAX)
            return 20580;

        // Reviewer variant 2: f2 refuses BOTH Auto and manual writes -> PARTIAL + FAILED wire!
        manRef[2] = true;
        polIsAuto[0] = polIsAuto[1] = polIsAuto[2] = false;
        tgt[0] = tgt[1] = tgt[2] = 35;
        const FanEmergencyHandbackReport repPartial = fan_emergency_handback_execute(
            3, 30, 100, true,
            [&](unsigned int f) {
                if (autoRef[f]) return false;
                polIsAuto[f] = true; tgt[f] = 0; return true;
            },
            [&](unsigned int f, int pct) {
                if (manRef[f]) return false;
                polIsAuto[f] = false; tgt[f] = pct; return true;
            },
            [&](unsigned int f) {
                FanHandbackReadResult r{};
                r.readOk = true; r.policyKnown = true;
                r.isAuto = polIsAuto[f]; r.isManual = !polIsAuto[f];
                r.targetKnown = true; r.targetPct = tgt[f];
                return r;
            });
        if (repPartial.outcome != FAN_HANDBACK_OUTCOME_PARTIAL ||
            repPartial.autoVerifiedCount != 2 || repPartial.failedCount != 1 ||
            !fan_emergency_handback_keeps_ownership(repPartial.outcome) ||
            fan_emergency_handback_to_wire(repPartial.outcome) != SERVICE_FAN_HANDBACK_FAILED ||
            tgt[2] != 35)
            return 20581;

        // All policyUnsupported + Auto writes succeed -> VERIFIED_AUTO (acceptedWithoutPolicyReadback).
        const FanEmergencyHandbackReport repLegacy = fan_emergency_handback_execute(
            2, 20, 100, true,
            [](unsigned int) { return true; },
            [](unsigned int, int) { return false; },
            [](unsigned int) {
                FanHandbackReadResult r{};
                r.readOk = true; r.policyUnsupported = true;
                return r;
            });
        if (repLegacy.outcome != FAN_HANDBACK_OUTCOME_VERIFIED_AUTO ||
            !repLegacy.autoAcceptedWithoutPolicyReadback)
            return 20582;

        // All fans refuse both Auto and manual -> FAILED.
        const FanEmergencyHandbackReport repAllFail = fan_emergency_handback_execute(
            2, 30, 100, true,
            [](unsigned int) { return false; },
            [](unsigned int, int) { return false; },
            [](unsigned int) {
                FanHandbackReadResult r{};
                r.readOk = true; r.policyKnown = true; r.isManual = true;
                r.targetKnown = true; r.targetPct = 35;
                return r;
            });
        if (repAllFail.outcome != FAN_HANDBACK_OUTCOME_FAILED ||
            repAllFail.failedCount != 2 ||
            fan_emergency_handback_to_wire(repAllFail.outcome) != SERVICE_FAN_HANDBACK_FAILED)
            return 20583;

        // Finding F (Variant 1a): pass-1 Auto succeeds, pass-1 policy read fails,
        // emergency switches policy to MANUAL and fails duty write, pass-2 policy
        // read returns unsupported (and recovery readback also unsupported).
        // MUST NEVER reuse pass-1 autoWriteOk[f] to claim VERIFIED_AUTO!
        {
            int readCalls = 0;
            int autoCalls = 0;
            const FanEmergencyHandbackReport repStale = fan_emergency_handback_execute_ex(
                1, 30, 100, true,
                [&](unsigned int) { ++autoCalls; return true; },
                [](unsigned int, int) {
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = false;
                    return res;
                },
                [&](unsigned int) {
                    ++readCalls;
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    if (readCalls == 1) {
                        r.policyKnown = false; r.policyUnsupported = false;
                        r.targetKnown = true; r.targetPct = 35;
                    } else {
                        r.policyKnown = false; r.policyUnsupported = true;
                        r.targetKnown = true; r.targetPct = 35;
                    }
                    return r;
                });
            if (repStale.outcome != FAN_HANDBACK_OUTCOME_FAILED ||
                repStale.autoVerifiedCount != 0 ||
                repStale.failedCount != 1 ||
                repStale.recoveryAutoAttemptedCount != 1 ||
                autoCalls != 2 ||
                std::strstr(repStale.summary, "rec-auto-unverified") == nullptr)
                return 20584;
        }

        // Finding F (Variant 2): pass-1 Auto succeeds, pass-1 policy read fails,
        // emergency writes MANUAL + 100% successfully, pass-2 policy read reports
        // unsupported while duty reads 100% -> MUST report EMERGENCY_COOLING,
        // NEVER VERIFIED_AUTO!
        {
            int readCalls = 0;
            const FanEmergencyHandbackReport repEmgUnsup = fan_emergency_handback_execute_ex(
                1, 30, 100, true,
                [](unsigned int) { return true; },
                [](unsigned int, int) {
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = true;
                    return res;
                },
                [&](unsigned int) {
                    ++readCalls;
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    if (readCalls == 1) {
                        r.targetKnown = true; r.targetPct = 35;
                    } else {
                        r.policyUnsupported = true;
                        r.targetKnown = true; r.targetPct = 100;
                        r.measuredKnown = true; r.measuredPct = 100;
                    }
                    return r;
                });
            if (repEmgUnsup.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
                repEmgUnsup.autoVerifiedCount != 0 ||
                repEmgUnsup.emergencyVerifiedCount != 1 ||
                !fan_emergency_handback_keeps_ownership(repEmgUnsup.outcome))
                return 20585;
        }

        // Mixed policy readback: fan 0 supports policy readback (AUTO), fan 1
        // reports policyUnsupported (autoWriteOk=true) -> autoAcceptedWithoutPolicyReadback
        // and unsupportedAutoCount MUST reflect fan 1!
        {
            const FanEmergencyHandbackReport repMixed = fan_emergency_handback_execute(
                2, 30, 100, true,
                [](unsigned int) { return true; },
                [](unsigned int, int) { return false; },
                [](unsigned int f) {
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    if (f == 0) { r.policyKnown = true; r.isAuto = true; }
                    else { r.policyUnsupported = true; }
                    return r;
                });
            if (repMixed.outcome != FAN_HANDBACK_OUTCOME_VERIFIED_AUTO ||
                !repMixed.autoAcceptedWithoutPolicyReadback ||
                repMixed.unsupportedAutoCount != 1)
                return 20586;
        }

        // Fourth review E: Auto refused + one-shot ineffective emergency duty
        // write (duty stays 35% on attempt 1, succeeds 100% on attempt 2) MUST
        // trigger one bounded retry and reach EMERGENCY_COOLING.
        {
            int emgCalls = 0;
            int dutyPct = 35;
            const FanEmergencyHandbackReport repRetry = fan_emergency_handback_execute_ex(
                1, 30, 100, true,
                [](unsigned int) { return false; },
                [&](unsigned int, int pct) {
                    ++emgCalls;
                    if (emgCalls >= 2) dutyPct = pct;
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = true;
                    return res;
                },
                [&](unsigned int) {
                    FanHandbackReadResult r{};
                    r.readOk = true; r.policyKnown = true; r.isManual = true;
                    r.targetKnown = true; r.targetPct = dutyPct;
                    r.measuredKnown = true; r.measuredPct = dutyPct;
                    return r;
                });
            if (repRetry.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
                emgCalls != 2 ||
                repRetry.recoveryEmergencyAttemptedCount != 1 ||
                repRetry.recoveryEmergencyVerifiedCount != 1)
                return 20587;
        }

        // Fifth review Finding 8 Case A: policyUnsupported + setDefaultFanSpeed
        // silent OK + setFanControlPolicy(AUTO) explicit failure MUST NOT be
        // accepted as verified Auto (setter conflict triggers emergency/failure).
        {
            const FanEmergencyHandbackReport repConflict = fan_emergency_handback_execute_ex2(
                2, 30, 100, true,
                [](unsigned int f) {
                    FanHandbackAutoResult a{};
                    a.defaultWriteAttempted = true;
                    a.defaultWriteOk = true;
                    a.policyWriteAttempted = true;
                    a.policyWriteOk = (f != 0);
                    a.accepted = true;
                    return a;
                },
                [](unsigned int, int) {
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = false;
                    return res;
                },
                [](unsigned int f) {
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    if (f == 0) { r.policyUnsupported = true; r.targetKnown = true; r.targetPct = 35; }
                    else { r.policyKnown = true; r.isAuto = true; }
                    return r;
                });
            if (repConflict.outcome != FAN_HANDBACK_OUTCOME_PARTIAL ||
                repConflict.autoVerifiedCount != 1 ||
                repConflict.assumedAutoCount != 0 ||
                repConflict.failedCount != 1 ||
                !fan_emergency_handback_keeps_ownership(repConflict.outcome) ||
                std::strstr(repConflict.summary, "auto-setter-conflict") == nullptr)
                return 20590;
        }

        // Fifth review Finding 8 Case B: pass-1 Auto OK -> emergency silent
        // no-op -> Auto recovery fails -> MUST run one bounded final emergency
        // retry and verify 100% emergency cooling.
        {
            int autoCalls = 0, emgCalls = 0, dutyPct = 35;
            bool isAuto = false;
            const FanEmergencyHandbackReport repFinalEmg = fan_emergency_handback_execute_ex2(
                1, 30, 100, true,
                [&](unsigned int) {
                    ++autoCalls;
                    FanHandbackAutoResult a{};
                    a.defaultWriteAttempted = true;
                    a.defaultWriteOk = (autoCalls == 1);
                    a.accepted = (autoCalls == 1);
                    if (autoCalls == 1) isAuto = true;
                    return a;
                },
                [&](unsigned int, int pct) {
                    ++emgCalls;
                    isAuto = false;
                    if (emgCalls >= 2) dutyPct = pct;
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = true;
                    return res;
                },
                [&](unsigned int) {
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    if (autoCalls == 1 && emgCalls == 0) {
                        r.policyKnown = false; r.targetKnown = true; r.targetPct = 35;
                    } else {
                        r.policyKnown = true; r.isAuto = isAuto; r.isManual = !isAuto;
                        r.targetKnown = true; r.targetPct = dutyPct;
                        r.measuredKnown = true; r.measuredPct = dutyPct;
                    }
                    return r;
                });
            if (repFinalEmg.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
                autoCalls != 2 || emgCalls != 2 ||
                repFinalEmg.recoveryAutoAttemptedCount != 1 ||
                repFinalEmg.recoveryEmergencyAttemptedCount != 1 ||
                repFinalEmg.recoveryEmergencyVerifiedCount != 1 ||
                dutyPct != 100)
                return 20591;
        }
        // coolEveryFan=true: a visible fan in Auto whose first emergency write
        // silently no-ops must take the bounded emergency retry, never return
        // VERIFIED_AUTO.
        {
            int autoCalls = 0, emgCalls = 0, dutyPct = 35;
            bool isAuto = true;
            const FanEmergencyHandbackReport repCoolAll = fan_emergency_handback_execute_ex2(
                1, 30, 100, true,
                [&](unsigned int) {
                    ++autoCalls;
                    return FanHandbackAutoResult{};
                },
                [&](unsigned int, int pct) {
                    ++emgCalls;
                    if (emgCalls >= 2) { isAuto = false; dutyPct = pct; }
                    FanHandbackEmergencyResult res{};
                    res.policyWriteAttempted = true;
                    res.policyWriteOk = true;
                    res.dutyWriteOk = true;
                    return res;
                },
                [&](unsigned int) {
                    FanHandbackReadResult r{};
                    r.readOk = true;
                    r.policyKnown = true;
                    r.isAuto = isAuto;
                    r.isManual = !isAuto;
                    r.targetKnown = true;
                    r.targetPct = dutyPct;
                    r.measuredKnown = true;
                    r.measuredPct = dutyPct;
                    return r;
                },
                true);
            if (repCoolAll.outcome != FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING ||
                autoCalls != 0 || emgCalls != 2 ||
                repCoolAll.recoveryEmergencyAttemptedCount != 1 ||
                repCoolAll.recoveryEmergencyVerifiedCount != 1 ||
                dutyPct != 100)
                return 20595;
        }
    }

    // Fifth review Finding 7 negative controls: bounded first excursion MUST NOT
    // hide an excessive second excursion or >8 excursions overflow.
    {
        VirtualGpuDevice g{};
        g.init(make_turing_tu102_profile(1), 50, 25);
        g.set_workload(220, 95, 70);
        g.reset_overdrive();
        g.monitorOverdrive = true;
        g.safeTransitionCeilingMHz = 1950;
        const int lastCi = g.top_point();
        VFCurvePoint baseLive[VF_NUM_POINTS]{};
        g.evaluate_live_curve(baseLive, nullptr, nullptr);
        const unsigned int basePeakMHz = baseLive[lastCi].freq_kHz / 1000u;
        // Excursion 1: bounded slightly above 1950 (e.g., basePeak + 50).
        int r1 = 0, r2 = 0;
        (void)vf_graphics_offset_driver_units_hz(g.profile.backend, 50000000LL, &r1);
        g.rawControlDelta[lastCi] = r1;
        g.check_overdrive(0, "phase1");
        // Excursion 2: excessive spike (+350 MHz).
        (void)vf_graphics_offset_driver_units_hz(g.profile.backend, 350000000LL, &r2);
        g.rawControlDelta[lastCi] = r2;
        g.check_overdrive(0, "phase2");
        const unsigned int bound = basePeakMHz + 100u;
        if (g.clear_excursions_if_all_bounded(bound) ||
            g.overdriveExcursionCount != 2 ||
            g.maxExcursion.livePeakMHz <= bound)
            return 20592;
        SimViolation ov{};
        char expectPeak[16] = {};
        std::snprintf(expectPeak, sizeof(expectPeak), "%u", g.maxExcursion.livePeakMHz);
        if (oracle_check_no_overdrive(g, "second-excursion", ov) ||
            std::strstr(ov.detail, expectPeak) == nullptr)
            return 20593;
        g.reset_overdrive();
        g.rawControlDelta[lastCi] = r1;
        for (int i = 0; i < 9; ++i) g.check_overdrive(0, "overflow");
        if (g.clear_excursions_if_all_bounded(bound) || g.overdriveExcursionCount != 9)
            return 20594;
    }

    // Negative controls for upgraded RefDomainState (Fourth review I):
    //   - Single corrupted unsampled interior VF point (ci=41) must be caught (20588).
    //   - Retained FLATTEN ceiling violation on scalar-only update must be caught (20589).
    {
        VirtualGpuDevice g{};
        g.init(make_turing_tu102_profile(1), 50, 25);
        ServiceSnapshot snap{};
        snap.activeFanMode = FAN_MODE_AUTO;
        DesiredSettings req{};
        req.hasGpuOffset = true;
        req.gpuOffsetMHz = 60;
        req.gpuOffsetExcludeLowCount = 10;
        for (int ci = 10; ci < g.profile.pointCount; ++ci) {
            int raw = 0;
            (void)vf_graphics_offset_driver_units_hz(g.profile.backend, 60000000LL, &raw);
            g.rawControlDelta[ci] = raw;
        }
        int badRaw = 0;
        (void)vf_graphics_offset_driver_units_hz(g.profile.backend, 0LL, &badRaw);
        g.rawControlDelta[41] = badRaw;
        SimViolation rv{};
        if (ref_verify_successful_apply(g, req, snap, "ref-unsampled", rv, nullptr, nullptr, true))
            return 20588;

        g.reset_hardware_to_stock(50);
        RefDomainState prior{};
        prior.active = true;
        prior.hasLock = true;
        prior.lockMode = LOCK_MODE_FLATTEN;
        prior.lockCi = 55;
        prior.lockMHz = 1365;
        g.scalarGpuOffsetGlobalMHz = 0;
        for (int ci = 0; ci < g.profile.pointCount; ++ci) {
            const long long offHz = ci >= 55 ? 120000000LL : 20000000LL;
            int raw = 0;
            (void)vf_graphics_offset_driver_units_hz(g.profile.backend, offHz, &raw);
            g.rawControlDelta[ci] = raw;
        }
        DesiredSettings scalarOnly{};
        scalarOnly.hasGpuOffset = true;
        scalarOnly.gpuOffsetMHz = 20;
        SimViolation fv{};
        if (ref_verify_successful_apply(g, scalarOnly, snap, "ref-retained-flatten", fv, &prior, nullptr, false))
            return 20589;
    }

    active_world() = nullptr;
    return 0;
}

}  // namespace

int run_sim_virtual_world_tests() {
    if (int rc = test_gpu_roster_and_thermal_boost_physics()) return rc;
    if (int rc = test_closed_loop_thermal_overheating_and_oracles()) return rc;
    if (int rc = test_negative_controls_and_emergency_handback()) return rc;
    return 0;
}
