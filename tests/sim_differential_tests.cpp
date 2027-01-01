// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Cross-platform differential simulation tests (assertion codes 20850-20899).
// Drives Windows and Linux pure policies side-by-side over the identical
// VirtualOsWorld hardware profiles so any divergence in curve planning,
// Blackwell tail-floor learning, closed-loop fan/zero-RPM/stall behavior,
// F-APPLY-CEILING overdrive protection, standby fan stash, boot-end pause,
// multi-GPU ownership, or multi-user privilege boundaries fails loudly on
// both Windows and Linux hosts.

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"

#include "service_protocol.h"
#include "service_fan_fault.h"
#include "desired_settings_ui_policy.h"
#include "service_lifecycle_policy.h"
#include "service_standby_fan_stash_policy.h"
#include "linux_standby_fan_stash_policy.h"
#include "ownership_handback_policy.h"
#include "linux_boot_end_policy.h"
#include "curve_feasibility_plan.h"
#include "vf_tail_floor_policy.h"
#include "apply_clock_ceiling_policy.h"
#include "fan_runtime_policy.h"
#include "fan_stall_policy.h"
#include "gpu_intent_owner_policy.h"
#include "linux_gpu_selection.h"
#include "service_command_authority_policy.h"
#include "service_ipc_throttle_policy.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using namespace gc_sim;

static GpuAdapterInfo adapter_from_profile(const SimGpuProfile& p) {
    GpuAdapterInfo info{};
    info.valid = true;
    info.pciInfoValid = true;
    info.deviceId = p.deviceId;
    info.subSystemId = p.subSystemId;
    info.pciRevisionId = p.pciRevisionId;
    info.pciDomain = p.pciDomain;
    info.pciBus = p.pciBus;
    info.pciDevice = p.pciDevice;
    info.pciFunction = p.pciFunction;
    std::snprintf(info.name, sizeof(info.name), "%s", p.name);
    return info;
}

static FanCurveConfig make_zero_rpm_curve() {
    FanCurveConfig cfg{};
    fan_curve_set_default(&cfg);
    cfg.zeroRpmEnabled = true;
    cfg.zeroRpmHysteresisC = 5; // ON at 45C, OFF at <= 40C
    cfg.hysteresisC = 4;
    cfg.pollIntervalMs = 1000;
    const int temps[6] = {45, 55, 65, 75, 82, 88};
    const int pcts[6] = {35, 48, 62, 76, 88, 100};
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        if (i < 6) {
            cfg.points[i].enabled = true;
            cfg.points[i].temperatureC = temps[i];
            cfg.points[i].fanPercent = pcts[i];
        } else {
            cfg.points[i].enabled = false;
            cfg.points[i].temperatureC = 0;
            cfg.points[i].fanPercent = 0;
        }
    }
    fan_curve_normalize(&cfg);
    return cfg;
}

// ---------------------------------------------------------------------------
// 1. Curve planner, thermal Boost drift (15C / 48C / 82C), exclude-low offset
//    projection, unsupported GPU default read+write, and Blackwell -1005 MHz
//    tail-floor parity between Windows and Linux planners.
// ---------------------------------------------------------------------------
static int diff_curve_planner_and_tail_floor() {
    const SimGpuProfile roster[] = {
        make_pascal_gp102_profile(1),
        make_turing_tu102_profile(2),
        make_ampere_ga102_profile(3),
        make_lovelace_ad102_profile(4),
        make_blackwell_gb205_profile(5),
        make_unsupported_future_profile(6),
    };
    const int bootTempsC[3] = {15, 48, 82}; // very cold, nominal, hot boot

    auto gpu = std::make_unique<VirtualGpuDevice>();
    for (size_t gi = 0; gi < sizeof(roster) / sizeof(roster[0]); ++gi) {
        const SimGpuProfile& prof = roster[gi];
        // Non-negotiable: unsupported / future GPUs stay read+write by default.
        if (prof.family == GPU_FAMILY_UNKNOWN) {
            if (!prof.backend->readSupported || !prof.backend->writeSupported ||
                !prof.backend->bestGuessOnly) {
                return 20850;
            }
        }

        for (int ti = 0; ti < 3; ++ti) {
            gpu->init(prof, bootTempsC[ti], 22);
            VFCurvePoint live[VF_NUM_POINTS]{};
            int offKHz[VF_NUM_POINTS]{};
            gpu->evaluate_live_curve(live, offKHz);
            const VfFloorTopology floor =
                vf_floor_topology_compute(live, offKHz, VF_NUM_POINTS);
            if (!floor.valid || floor.graphicsEnd < 30) return 20851;

            // Choose an interior writable lock anchor cleanly above the floor.
            const int anchorCi = (floor.floorEnd + floor.graphicsEnd) / 2;
            if (vf_point_target_status(floor, live, anchorCi) != VF_POINT_TARGET_OK)
                return 20852;
            const unsigned int anchorStockMHz = live[anchorCi].freq_kHz / 1000u;
            const unsigned int uvTargetMHz = anchorStockMHz + 90u;

            // Case A: Healthy UV + FLATTEN must be REPRESENTABLE on BOTH Windows & Linux.
            DesiredSettings uvReq{};
            uvReq.hasLock = 1;
            uvReq.lockMode = LOCK_MODE_FLATTEN;
            uvReq.lockCi = anchorCi;
            uvReq.lockMHz = uvTargetMHz;
            uvReq.resetOcBeforeApply = 1;

            CurvePlanInput winIn{};
            winIn.curve = live;
            winIn.programmedOffsetsKHz = offKHz;
            winIn.floor = floor;
            winIn.evidence = CURVE_PLAN_EVIDENCE_TRANSACTION_BASELINE;
            winIn.range = {-2500000, 1000000, CURVE_PLAN_RANGE_NVML_GRAPHICS};
            winIn.tailStrategy = CURVE_PLAN_TAIL_UNIFORM_MIN_OFFSET;
            winIn.provenanceMode = APPLY_LOCK_PRETAIL_PROVENANCE_STORED;
            winIn.unownedAtStock = true;
            winIn.prefixAppliesToHardLock = true;
            winIn.desired = &uvReq;
            winIn.lockMode = LOCK_MODE_FLATTEN;

            CurvePlanInput lnxIn = winIn;
            lnxIn.prefixAppliesToHardLock = false;

            const CurvePlanResult winRes = curve_plan_evaluate(winIn);
            const CurvePlanResult lnxRes = curve_plan_evaluate(lnxIn);
            if (winRes.disposition != CURVE_PLAN_REPRESENTABLE ||
                lnxRes.disposition != CURVE_PLAN_REPRESENTABLE) {
                return 20853;
            }

            // Case B: Conflicting prefix point above flatten plateau -> BOTH refuse
            // with CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU.
            const int prefixCi = anchorCi - 4;
            if (prefixCi >= floor.floorEnd) {
                DesiredSettings badPrefix = uvReq;
                badPrefix.hasCurvePoint[prefixCi] = 1;
                badPrefix.curvePointMHz[prefixCi] = uvTargetMHz + 150u;
                winIn.desired = &badPrefix;
                lnxIn.desired = &badPrefix;
                const CurvePlanResult wp = curve_plan_evaluate(winIn);
                const CurvePlanResult lp = curve_plan_evaluate(lnxIn);
                if (wp.disposition != CURVE_PLAN_REFUSED ||
                    lp.disposition != CURVE_PLAN_REFUSED) {
                    return 20854;
                }
                const CurvePlanIssue* wi = curve_plan_lead_issue(wp);
                const CurvePlanIssue* li = curve_plan_lead_issue(lp);
                if (!wi || !li ||
                    wi->reason != CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU ||
                    li->reason != CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU) {
                    return 20855;
                }
            }

            // Case C: Global GPU offset + exclude-first-N-points projection parity.
            DesiredSettings offReq{};
            offReq.hasGpuOffset = 1;
            offReq.gpuOffsetMHz = 120;
            offReq.gpuOffsetExcludeLowCount = floor.floorEnd + 8;
            int gpuCompKHz[VF_NUM_POINTS]{};
            for (int ci = offReq.gpuOffsetExcludeLowCount; ci < floor.graphicsEnd; ++ci) {
                gpuCompKHz[ci] = offReq.gpuOffsetMHz * 1000;
            }
            winIn.desired = &offReq;
            winIn.lockMode = LOCK_MODE_NONE;
            winIn.gpuComponentKHz = gpuCompKHz;
            lnxIn.desired = &offReq;
            lnxIn.lockMode = LOCK_MODE_NONE;
            lnxIn.gpuComponentKHz = gpuCompKHz;
            if (curve_plan_evaluate(winIn).disposition != CURVE_PLAN_REPRESENTABLE ||
                curve_plan_evaluate(lnxIn).disposition != CURVE_PLAN_REPRESENTABLE) {
                return 20856;
            }
        }
    }

    // Case D: Blackwell -1005 MHz driver tail-floor measurement, persistence,
    // driver-upgrade invalidation, and pre-write refusal parity on Windows & Linux.
    SimGpuProfile bw = make_blackwell_gb205_profile(1);
    bw.driverFlattenTailCapKHz = -1005000;
    gpu->init(bw, 50, 25);

    VFCurvePoint stockCurve[VF_NUM_POINTS]{};
    int zeroOff[VF_NUM_POINTS]{};
    gpu->evaluate_live_curve(stockCurve, zeroOff);
    const VfFloorTopology bwFloor =
        vf_floor_topology_compute(stockCurve, zeroOff, VF_NUM_POINTS);
    const unsigned int topoKey = vf_floor_topology_key(stockCurve, VF_NUM_POINTS, 0);

    int stockKHz[VF_NUM_POINTS]{};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) stockKHz[ci] = (int)stockCurve[ci].freq_kHz;

    // Simulate a flatten attempt at ci=48 (~1662 MHz stock) targeting 1700 MHz
    // (well below 3090 - 1005 = 2085 MHz, and above every prefix point ci < 48).
    const int flatAnchor = 48;
    const long long lowPlateauKHz = 1700000LL;
    const int scale = (int)bw.backend->graphicsFrequencyScale;
    const int rawFlattenDelta = -2500000 * scale;
    gpu->rawControlDelta[flatAnchor] = (int)(lowPlateauKHz - stockKHz[flatAnchor]) * scale;
    bool tailMask[VF_NUM_POINTS]{};
    for (int ci = flatAnchor; ci < bw.pointCount; ++ci) {
        tailMask[ci] = true;
        if (ci > flatAnchor) gpu->rawControlDelta[ci] = rawFlattenDelta;
    }
    VFCurvePoint postWrite[VF_NUM_POINTS]{};
    int postOff[VF_NUM_POINTS]{};
    gpu->evaluate_live_curve(postWrite, postOff);
    unsigned int liveKHz[VF_NUM_POINTS]{};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) liveKHz[ci] = postWrite[ci].freq_kHz;

    const VfTailFloorMeasurement meas = vf_tail_floor_measure(
        stockKHz, liveKHz, postOff, tailMask, bw.pointCount,
        flatAnchor, lowPlateauKHz, -2500000LL);
    if (!meas.measured || !meas.driverLimited ||
        meas.effectiveMinKHz < -1035000LL || meas.effectiveMinKHz > -975000LL) {
        return 20857;
    }

    VfTailFloor stored{};
    const VfTailFloorUpdate upd =
        vf_tail_floor_update(&stored, meas, topoKey, 32u, 57260u);
    if (upd != VF_TAIL_FLOOR_UPDATE_LEARNED ||
        !vf_tail_floor_matches(stored, topoKey, 32u, 57260u)) {
        return 20858;
    }
    // Persistence round-trip & driver upgrade invalidation.
    char encoded[128]{};
    VfTailFloor parsed{};
    if (!vf_tail_floor_format(stored, encoded, sizeof(encoded)) ||
        !vf_tail_floor_parse(encoded, &parsed) ||
        !vf_tail_floor_matches(parsed, topoKey, 32u, 57260u) ||
        vf_tail_floor_matches(parsed, topoKey, 32u, 58010u)) {
        return 20859;
    }

    // With learned tailFloorKHz, BOTH Windows and Linux planners refuse the
    // unreachable 1700 MHz plateau pre-write with TAIL_UNREACHABLE.
    DesiredSettings lowFlat{};
    lowFlat.hasLock = 1;
    lowFlat.lockMode = LOCK_MODE_FLATTEN;
    lowFlat.lockCi = flatAnchor;
    lowFlat.lockMHz = 1700u;

    CurvePlanInput pWin{};
    pWin.curve = stockCurve;
    pWin.programmedOffsetsKHz = zeroOff;
    pWin.floor = bwFloor;
    pWin.evidence = CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE;
    pWin.range = {-2500000, 1000000, CURVE_PLAN_RANGE_NVML_GRAPHICS};
    pWin.tailStrategy = CURVE_PLAN_TAIL_UNIFORM_MIN_OFFSET;
    pWin.provenanceMode = APPLY_LOCK_PRETAIL_PROVENANCE_STORED;
    pWin.unownedAtStock = true;
    pWin.prefixAppliesToHardLock = true;
    pWin.desired = &lowFlat;
    pWin.lockMode = LOCK_MODE_FLATTEN;
    pWin.tailFloorKHz = parsed.effectiveMinKHz;

    CurvePlanInput pLnx = pWin;
    pLnx.prefixAppliesToHardLock = false;
    const CurvePlanResult rw = curve_plan_evaluate(pWin);
    const CurvePlanResult rl = curve_plan_evaluate(pLnx);
    if (rw.disposition != CURVE_PLAN_REFUSED || rl.disposition != CURVE_PLAN_REFUSED ||
        !rw.tailFloorMeasured || !rl.tailFloorMeasured) {
        return 20860;
    }
    const CurvePlanIssue* iw = curve_plan_lead_issue(rw);
    const CurvePlanIssue* il = curve_plan_lead_issue(rl);
    if (!iw || !il ||
        iw->reason != CURVE_PLAN_REASON_TAIL_UNREACHABLE ||
        il->reason != CURVE_PLAN_REASON_TAIL_UNREACHABLE) {
        return 20861;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 2. Closed-loop thermal + zero-RPM Schmitt trigger + hysteresis anchor +
//    3-fan single-fan stall vs tach-less GPU + failure escalation parity.
// ---------------------------------------------------------------------------
static int diff_fan_thermal_and_stall_parity() {
    const FanCurveConfig curve = make_zero_rpm_curve(); // ON 45C, OFF <= 40C, hyst 4C

    // Compare Linux fan_runtime_next_action vs Windows fan_curve_windows_tick_target
    // across cold idle -> ramp -> hysteresis hold -> cool-down back to zero-RPM.
    FanRuntimeState lnxState{};
    bool winDriverAuto = true;
    bool winHasApplied = false;
    int winLastTemp = 0;
    int winLastPct = 0;
    const int startTempC = fan_curve_first_enabled_temperature(&curve);
    const int stopTempC = startTempC - fan_curve_zero_rpm_hysteresis(&curve);

    const int trajectory[] = {36, 42, 44, 45, 58, 72, 70, 69, 67, 50, 42, 41, 40, 38};
    for (size_t i = 0; i < sizeof(trajectory) / sizeof(trajectory[0]); ++i) {
        const int tC = trajectory[i];
        const FanRuntimeDecision ld =
            fan_runtime_next_action(&lnxState, &curve, tC, false);

        // Windows zero-RPM Schmitt gate mirrors Linux identically.
        const bool winWantAuto = !winHasApplied
            ? (tC < startTempC)
            : (winDriverAuto ? (tC < startTempC) : (tC <= stopTempC));
        if (winWantAuto != ld.useDriverAuto) return 20862;

        if (winWantAuto) {
            winDriverAuto = true;
            winHasApplied = true;
            winLastTemp = tC;
            winLastPct = 0;
        } else {
            const FanCurveTickTarget wt = fan_curve_windows_tick_target(
                &curve, tC, winDriverAuto, winHasApplied, winLastTemp, winLastPct);
            winDriverAuto = false;
            winHasApplied = true;
            winLastTemp = wt.nextAppliedTempC;
            winLastPct = wt.targetPercent;
            // Both platforms must hold identical target percents across rise & hysteresis.
            if (wt.targetPercent != ld.targetPercent) return 20863;
        }
    }
    // After cooling to 38C, both must have returned to driver Auto.
    if (!lnxState.driverAutoActive || !winDriverAuto) return 20864;

    // Closed-loop Lovelace 3-fan thermal test with curve active under 280W load.
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();
    world->add_gpu(make_lovelace_ad102_profile(4), 38, 25);
    NvmlApi api{};
    sim_fill_nvml_api(api);
    if (api.init() != NVML_SUCCESS) return 20865;
    nvmlDevice_t dev = nullptr;
    if (api.getHandleByIndex(0, &dev) != NVML_SUCCESS || !dev) return 20866;

    FanRuntimeState loopState{};
    world->gpus[0].set_workload(280, 99, 85);
    for (int sec = 0; sec < 90; ++sec) {
        unsigned int tempC = 0;
        if (api.getTemperature(dev, NVML_TEMPERATURE_GPU, &tempC) != NVML_SUCCESS)
            return 20867;
        const FanRuntimeDecision d =
            fan_runtime_next_action(&loopState, &curve, (int)tempC, false);
        if (d.shouldWrite) {
            for (unsigned int f = 0; f < world->gpus[0].profile.fanCount; ++f) {
                if (d.useDriverAuto) {
                    (void)api.setDefaultFanSpeed(dev, f);
                } else {
                    const int clamped = fan_manual_effective_percent(
                        d.targetPercent, (int)world->gpus[0].profile.fanMinPct,
                        (int)world->gpus[0].profile.fanMaxPct, true);
                    if (api.setFanSpeed(dev, f, (unsigned int)clamped) != NVML_SUCCESS)
                        return 20868;
                }
            }
        }
        world->advance_time(1000);
    }
    SimViolation v{};
    if (!oracle_check_thermal_safety(world->gpus[0], 85, "diff-ada-curve", v) ||
        !oracle_check_curve_tracks_rising_temp(world->gpus[0], curve, "diff-ada-track", v)) {
        active_world() = nullptr;
        return 20869;
    }

    // Single-fan stall on 3-fan Lovelace (fan 1 seizes) vs tach-less GPU.
    FanStallTracker tracker{};
    FanStallCommand cmd{};
    cmd.manualCommanded = true;
    cmd.commandedPercent = 60;
    cmd.rangeKnown = true;
    cmd.minPercent = 30;
    FanStallFanSample samples[3]{};
    for (int f = 0; f < 3; ++f) {
        samples[f].policyKnown = true;
        samples[f].policyManual = true;
        samples[f].intentKnown = true;
        samples[f].intentPercent = 60;
        samples[f].rpmKnown = true;
        samples[f].rpm = 1800;
        samples[f].dutyKnown = true;
        samples[f].reportedDuty = 60;
    }
    // Prove RPM sensors first.
    FanStallReport rep = fan_stall_observe(&tracker, 1ull, 1ull, 10000ull, &cmd, samples, 3);
    if (rep.verdict != FAN_STALL_VERDICT_NONE || rep.proofGainedMask != 0x7u) return 20870;
    // Seize fan 1 only -> must confirm stall on fan 1 after >= 20 s.
    samples[1].rpm = 0;
    bool confirmed = false;
    unsigned int confirmedIdx = 99;
    for (unsigned long long t = 12000ull; t <= 40000ull; t += 2000ull) {
        rep = fan_stall_observe(&tracker, 1ull, 1ull, t, &cmd, samples, 3);
        if (rep.verdict == FAN_STALL_VERDICT_CONFIRMED) {
            confirmed = true;
            confirmedIdx = rep.fanIndex;
            break;
        }
    }
    if (!confirmed || confirmedIdx != 1u) return 20871;

    // Tach-less GPU (rpmKnown = false, or rpm always 0 never proven): NEVER false-triggers!
    FanStallTracker tachless{};
    FanStallFanSample noRpm[2]{};
    for (int f = 0; f < 2; ++f) {
        noRpm[f].policyKnown = true;
        noRpm[f].policyManual = true;
        noRpm[f].intentKnown = true;
        noRpm[f].intentPercent = 65;
        noRpm[f].rpmKnown = false;
        noRpm[f].rpm = 0;
    }
    for (unsigned long long t = 2000ull; t <= 62000ull; t += 2000ull) {
        rep = fan_stall_observe(&tachless, 2ull, 1ull, t, &cmd, noRpm, 2);
        if (rep.verdict != FAN_STALL_VERDICT_NONE) return 20872;
    }

    // Escalation ladder parity (write failure + telemetry failure + refused Auto -> 100%).
    unsigned int failCount = 0;
    FanRuntimeFailureDecision f1 = fan_runtime_observe_result(
        failCount, FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
    FanRuntimeFailureDecision f2 = fan_runtime_observe_result(
        f1.failureCount, FAN_RUNTIME_OUTCOME_WRITE_FAILED, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
    FanRuntimeFailureDecision f3 = fan_runtime_observe_result(
        f2.failureCount, FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
    if (f1.escalation != FAN_RUNTIME_ESCALATION_NONE ||
        f2.escalation != FAN_RUNTIME_ESCALATION_NONE ||
        f3.escalation != FAN_RUNTIME_ESCALATION_RESTORE_AUTO ||
        fan_runtime_escalation_after_auto_restore(false) != FAN_RUNTIME_ESCALATION_EMERGENCY_MAX) {
        active_world() = nullptr;
        return 20873;
    }

    // Fanless notebook, CMP mining, and Integrated SoC satisfy no-orphaned-fan cleanly.
    const SimGpuProfile zeroFanRoster[] = {
        make_fanless_notebook_profile(7),
        make_cmp_mining_profile(8),
        make_integrated_soc_profile(9),
    };
    for (size_t i = 0; i < 3; ++i) {
        VirtualGpuDevice d{};
        d.init(zeroFanRoster[i], 55, 25);
        SimViolation zv{};
        if (!oracle_check_no_orphaned_manual_fan(d, false, "zero-fan", zv)) {
            active_world() = nullptr;
            return 20874;
        }
    }

    active_world() = nullptr;
    return 0;
}

// ---------------------------------------------------------------------------
// 3. F-APPLY-CEILING overdrive transition guard parity across Blackwell,
//    Pascal (no NVML locked clocks), Ampere (memory wipes flatten), and
//    recovery release gating.
// ---------------------------------------------------------------------------
static int diff_clock_ceiling_and_overdrive_parity() {
    // Blackwell: FLATTEN(2600) -> HARD(2700) must clamp at min(2600, 2700) = 2600 MHz.
    const ApplyClockCeilingPlan bwPlan = apply_clock_ceiling_plan(
        true, true, LOCK_MODE_HARD, 2700u, true, true, true, 2600u, false);
    if (!bwPlan.required || !bwPlan.arm || bwPlan.ceilingMHz != 2600u ||
        bwPlan.finalPinIsCeiling || !bwPlan.symmetricFallbackAllowed) {
        return 20875;
    }
    if (!apply_clock_ceiling_transition_must_refuse(
            bwPlan.required, APPLY_CEILING_ARM_REFUSED, bwPlan.reason) ||
        apply_clock_ceiling_transition_must_refuse(
            bwPlan.required, APPLY_CEILING_ARM_INSTALLED, bwPlan.reason)) {
        return 20876;
    }

    // Verify with VirtualGpuDevice overdrive watchdog under 250W load.
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();
    world->add_gpu(make_blackwell_gb205_profile(1), 52, 25);
    NvmlApi api{};
    sim_fill_nvml_api(api);
    (void)api.init();
    nvmlDevice_t dev = nullptr;
    (void)api.getHandleByIndex(0, &dev);
    world->gpus[0].set_workload(250, 98, 80);
    world->gpus[0].monitorOverdrive = true;
    world->gpus[0].safeTransitionCeilingMHz = bwPlan.ceilingMHz;
    if (api.setGpuLockedClocks(dev, 0, bwPlan.ceilingMHz) != NVML_SUCCESS) {
        active_world() = nullptr;
        return 20877;
    }
    nvmlClockOffset_t raise{};
    raise.version = nvmlClockOffset_v1;
    raise.type = NVML_CLOCK_GRAPHICS;
    raise.pstate = NVML_PSTATE_0;
    raise.clockOffsetMHz = 250;
    if (api.setClockOffsets(dev, &raise) != NVML_SUCCESS) {
        active_world() = nullptr;
        return 20878;
    }
    SimViolation ov{};
    if (!oracle_check_no_overdrive(world->gpus[0], "diff-bw-clamped", ov)) {
        active_world() = nullptr;
        return 20879;
    }
    active_world() = nullptr;

    // Pascal: no locked-clock API. UV->UV reset proceeds unprotected (UNSUPPORTED),
    // HARD pin is refused, and separate scalar+flatten is refused before write.
    const ApplyClockCeilingPlan pascalUv = apply_clock_ceiling_plan(
        true, true, LOCK_MODE_FLATTEN, 1800u, false, true, true, 1850u, false);
    const ApplyClockCeilingPlan pascalHard = apply_clock_ceiling_plan(
        true, true, LOCK_MODE_HARD, 1800u, false, true, true, 1850u, false);
    if (apply_clock_ceiling_transition_must_refuse(
            pascalUv.required, APPLY_CEILING_ARM_UNSUPPORTED, pascalUv.reason) ||
        !apply_clock_ceiling_transition_must_refuse(
            pascalHard.required, APPLY_CEILING_ARM_UNSUPPORTED, pascalHard.reason) ||
        !apply_clock_requires_unavailable_scalar_guard(true, true, true, 100, 0, true, 0) ||
        apply_clock_requires_unavailable_scalar_guard(true, true, true, 100, 10, true, 0)) {
        return 20880;
    }

    // Ampere: memory-only write that may drop an outgoing flatten requires clamp.
    const ApplyClockCeilingPlan ampMem = apply_clock_ceiling_plan(
        false, false, LOCK_MODE_NONE, 0u, true, false, true, 1900u, true);
    if (!ampMem.required || !ampMem.arm ||
        ampMem.reason != APPLY_CEILING_REASON_MEMORY_DROPS_FLATTEN ||
        ampMem.ceilingMHz != 1900u) {
        return 20881;
    }

    // Recovery release rule: NEVER unlock unless BOTH curve and GPU offset verified.
    ApplyRecoveryResult rec{};
    rec.curve = {true, true};
    rec.gpuOffset = {true, false};
    if (apply_recovery_permits_release(rec)) return 20882;
    rec.gpuOffset.verified = true;
    if (!apply_recovery_permits_release(rec)) return 20882;
    return 0;
}

// ---------------------------------------------------------------------------
// 4. Standby fan stash (transient fault vs confirmed stall!) and cross-boot
//    unclean shutdown / crash handback parity between Windows and Linux.
// ---------------------------------------------------------------------------
static int diff_standby_stash_and_boot_end_parity() {
    DesiredSettings manualCurve{};
    manualCurve.hasFan = 1;
    manualCurve.fanAuto = 0;
    manualCurve.fanMode = FAN_MODE_CURVE;
    manualCurve.fanCurve = make_zero_rpm_curve();

    DesiredSettings afterHandback{};
    afterHandback.hasFan = 1;
    afterHandback.fanAuto = 1;
    afterHandback.fanMode = FAN_MODE_AUTO;

    // 4A. Transient REPEATED_FAILURES in standby wake window -> BOTH capture & replay.
    ServiceLifecycleState winLife{};
    winLife.suspendArmed = true;
    winLife.standbyStashEpoch = 7u;
    gc_u64 winEpoch = 0;
    const bool winWindow = service_standby_fan_handback_window(&winLife, &winEpoch);

    const LinuxSuspendMark beforeSleep =
        linux_suspend_mark_from_readings(1000000ull, 1000000ull, 1000500ull);
    const LinuxSuspendMark afterSleep =
        linux_suspend_mark_from_readings(1001000ull, 61001000ull, 1001500ull);
    const bool lnxWindow = linux_suspend_since(&beforeSleep, &afterSleep);
    if (!winWindow || !lnxWindow) return 20883;

    const bool winCapTransient = service_standby_fan_stash_should_capture(
        winWindow, SERVICE_FAN_FAULT_REPEATED_FAILURES, true, &manualCurve);
    const bool lnxCapTransient = linux_standby_fan_stash_should_capture(
        lnxWindow, SERVICE_FAN_FAULT_REPEATED_FAILURES, false, true, true,
        true, &manualCurve);
    if (!winCapTransient || !lnxCapTransient) return 20884;

    // 4B. Confirmed STALL during standby wake window -> NEITHER platform captures!
    const bool winCapStall = service_standby_fan_stash_should_capture(
        winWindow, SERVICE_FAN_FAULT_STALL, true, &manualCurve);
    const bool lnxCapStall = linux_standby_fan_stash_should_capture(
        lnxWindow, SERVICE_FAN_FAULT_STALL, false, true, true,
        true, &manualCurve);
    if (winCapStall || lnxCapStall) return 20885;

    // 4C. Stash replay vs intent-change invalidation parity.
    ServiceStandbyFanStash winStash{};
    winStash.valid = 1;
    winStash.epoch = winEpoch;
    winStash.replaced = manualCurve;
    winStash.handbackHasIntent = 1;
    winStash.handbackIntent = afterHandback;

    LinuxStandbyFanStash lnxStash{};
    lnxStash.valid = true;
    lnxStash.replaced = manualCurve;
    lnxStash.handbackHasIntent = true;
    lnxStash.handbackIntent = afterHandback;
    lnxStash.uncertainSerial = 3ull;

    if (service_standby_fan_stash_use(&winStash, winEpoch, true, &afterHandback) !=
            SERVICE_STANDBY_FAN_STASH_REPLAY ||
        linux_standby_fan_stash_use(&lnxStash, 3ull, true, true, &afterHandback) !=
            LINUX_STANDBY_FAN_STASH_REPLAY) {
        return 20886;
    }
    // Mutating intent before resume invalidates stash on BOTH platforms.
    DesiredSettings userChanged = afterHandback;
    userChanged.hasPowerLimit = 1;
    userChanged.powerLimitPct = 85;
    if (service_standby_fan_stash_use(&winStash, winEpoch, true, &userChanged) !=
            SERVICE_STANDBY_FAN_STASH_INTENT_CHANGED ||
        linux_standby_fan_stash_use(&lnxStash, 3ull, true, true, &userChanged) !=
            LINUX_STANDBY_FAN_STASH_INTENT_CHANGED) {
        return 20887;
    }
    // Used-up rule parity: writeAttempted consumes stash, pre-write refusal preserves it.
    if (!service_standby_fan_stash_used_up(true, false, true) ||
        !linux_standby_fan_stash_used_up(true, false, true) ||
        service_standby_fan_stash_used_up(true, false, false) ||
        linux_standby_fan_stash_used_up(true, false, false)) {
        return 20888;
    }

    // 4D. Unclean previous boot pause parity vs orderly shutdown no-pause parity.
    OwnershipHandbackInputs otherBootIn{};
    otherBootIn.markerPresent = true;
    otherBootIn.markerValid = true;
    otherBootIn.currentBootKnown = true;
    otherBootIn.sameBoot = false;
    const OwnershipHandbackPlan winOtherBoot =
        ownership_handback_plan(otherBootIn, OWNERSHIP_HANDBACK_SCOPE_FULL);

    LinuxBootEndRecord lnxApplied{};
    linux_boot_end_record_initialize(&lnxApplied, "boot-0001", LINUX_BOOT_END_APPLIED);
    LinuxBootEndRecord lnxShutdown{};
    linux_boot_end_record_initialize(&lnxShutdown, "boot-0001", LINUX_BOOT_END_SHUTDOWN);

    const LinuxBootEndStartPlan lnxUnclean = linux_boot_end_start_plan(
        LINUX_BOOT_END_LOAD_VALID, &lnxApplied, "boot-0002", nullptr);
    const LinuxBootEndStartPlan lnxClean = linux_boot_end_start_plan(
        LINUX_BOOT_END_LOAD_VALID, &lnxShutdown, "boot-0002", nullptr);

    const bool winPauseUnclean = ownership_handback_other_boot_pauses_auto_restore(
        winOtherBoot, true, SERVICE_SESSION_NOTE_NONE);
    const bool winPauseClean = ownership_handback_other_boot_pauses_auto_restore(
        winOtherBoot, true, SERVICE_SESSION_NOTE_SHUTTING_DOWN);
    if (!winPauseUnclean || !lnxUnclean.pauseAutoRestore ||
        winPauseClean || lnxClean.pauseAutoRestore) {
        return 20889;
    }

    // 4E. Same-boot crash handback scopes + retry exhaustion parity.
    OwnershipHandbackInputs sameBootCrash{};
    sameBootCrash.markerPresent = true;
    sameBootCrash.markerValid = true;
    sameBootCrash.currentBootKnown = true;
    sameBootCrash.sameBoot = true;
    sameBootCrash.previousAttempts = 0;
    const OwnershipHandbackPlan wOrd = ownership_handback_plan(
        sameBootCrash, ownership_handback_windows_start_scope(false));
    const OwnershipHandbackPlan wRec = ownership_handback_plan(
        sameBootCrash, ownership_handback_windows_start_scope(true));
    const OwnershipHandbackPlan lRec = ownership_handback_plan(
        sameBootCrash, OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY);
    sameBootCrash.previousAttempts = OWNERSHIP_HANDBACK_MAX_ATTEMPTS;
    const OwnershipHandbackPlan exhausted = ownership_handback_plan(
        sameBootCrash, OWNERSHIP_HANDBACK_SCOPE_FULL);
    if (wOrd.verdict != OWNERSHIP_HANDBACK_RUN || wOrd.scope != OWNERSHIP_HANDBACK_SCOPE_FULL ||
        wRec.verdict != OWNERSHIP_HANDBACK_RUN || wRec.scope != OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY ||
        lRec.verdict != OWNERSHIP_HANDBACK_RUN || lRec.scope != OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY ||
        exhausted.verdict != OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED) {
        return 20890;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 5. Multi-GPU ownership isolation (mixed & dual identical Ampere BDFs) +
//    multi-user command authority & IPC admission fairness.
// ---------------------------------------------------------------------------
static int diff_multi_gpu_and_multi_user_authority() {
    // 5A. Mixed multi-GPU (Blackwell bus 1 + Pascal bus 7).
    const GpuAdapterInfo mixed[2] = {
        adapter_from_profile(make_blackwell_gb205_profile(1)),
        adapter_from_profile(make_pascal_gp102_profile(7)),
    };
    const GpuIntentOwnerVerdict wRetargetBusy = gpu_intent_owner_verdict(
        true, &mixed[0], &mixed[1], mixed, 2, true, false);
    const bool lRetargetBusy =
        linux_gpu_switch_preserves_active_intent(true, &mixed[0], &mixed[1]);
    if (gpu_intent_owner_verdict_allows(wRetargetBusy) || lRetargetBusy) {
        return 20891;
    }
    // After Reset releases intent, retargeting to GPU 1 is allowed on both.
    const GpuIntentOwnerVerdict wRetargetFree = gpu_intent_owner_verdict(
        false, &mixed[0], &mixed[1], mixed, 2, true, false);
    const bool lRetargetFree =
        linux_gpu_switch_preserves_active_intent(false, &mixed[0], &mixed[1]);
    if (!gpu_intent_owner_verdict_allows(wRetargetFree) || !lRetargetFree) {
        return 20892;
    }

    // 5B. Dual identical Ampere cards on distinct PCI buses (bus 1 vs bus 9):
    // location role MUST be REQUIRED so moving bus 1 -> bus 3 refuses silent migration.
    const GpuAdapterInfo dualAmp[2] = {
        adapter_from_profile(make_ampere_ga102_profile(1)),
        adapter_from_profile(make_ampere_ga102_profile(9)),
    };
    const GpuLocationRole roleDual =
        linux_gpu_location_role_for_selection(&dualAmp[0], dualAmp, 2);
    if (roleDual != GPU_LOCATION_ROLE_REQUIRED) return 20893;
    GpuAdapterInfo shiftedDual[2] = {dualAmp[0], dualAmp[1]};
    shiftedDual[0].pciBus = 3;
    const LinuxGpuInitSelection selMovedDual =
        linux_gpu_init_selection(&dualAmp[0], shiftedDual, 2, roleDual);
    if (selMovedDual.writeResolved) return 20894;
    // Single unique model has ADVISORY role and follows bus renumbering cleanly.
    const GpuLocationRole roleSingle =
        linux_gpu_location_role_for_selection(&mixed[0], mixed, 2);
    GpuAdapterInfo shiftedMixed[2] = {mixed[0], mixed[1]};
    shiftedMixed[0].pciBus = 4;
    const LinuxGpuInitSelection selMovedSingle =
        linux_gpu_init_selection(&mixed[0], shiftedMixed, 2, roleSingle);
    if (roleSingle != GPU_LOCATION_ROLE_ADVISORY ||
        !selMovedSingle.writeResolved || selMovedSingle.index != 0 ||
        !selMovedSingle.moved) {
        return 20895;
    }

    // 5C. Multi-user privilege boundary: exhaustive sweep over all commands + unknown.
    const unsigned int kLowRid = 0x1000u;
    const unsigned int kMediumRid = 0x2000u;
    for (unsigned int cmd = 1; cmd <= 20; ++cmd) {
        // Low-IL is ALWAYS refused (even READ commands).
        if (!service_command_authority_reject_reason(cmd, kLowRid, kMediumRid, true)) {
            return 20896;
        }
        const bool isMachineAdmin =
            cmd == SERVICE_CMD_SET_UPDATE_POLICY ||
            cmd == SERVICE_CMD_SET_STARTUP_POLICY;
        const char* stdReject =
            service_command_authority_reject_reason(cmd, kMediumRid, kMediumRid, false);
        const char* admReject =
            service_command_authority_reject_reason(cmd, kMediumRid, kMediumRid, true);
        if (isMachineAdmin && !stdReject) return 20897;
        if (!isMachineAdmin && stdReject) return 20897;
        if (admReject) return 20897;
    }
    // Unknown command fails closed to MACHINE_ADMIN.
    if (!service_command_authority_reject_reason(999u, kMediumRid, kMediumRid, false)) {
        return 20898;
    }

    // 5D. IPC admission fairness: flooding Account A normal bucket cannot starve
    // Account A's LOGON_HANDOFF reserve OR Account B's normal lane.
    ServiceIpcAdmissionTable table{};
    table.reset(10000ull);
    ServiceIpcThrottleKey userA{};
    userA.fill(1u, 1001ull, "S-1-5-21-1000-1000-1000-1001");
    ServiceIpcThrottleKey userB{};
    userB.fill(2u, 2002ull, "S-1-5-21-1000-1000-1000-1002");
    for (int i = 0; i < 20; ++i) {
        service_ipc_charge(&table, userA, SERVICE_IPC_CLASS_NORMAL,
                           SERVICE_IPC_COST_TRANSPORT_FAULT, 10000ull);
    }
    if (service_ipc_decide_admission(&table, userA, SERVICE_IPC_CLASS_NORMAL, 10000ull) !=
            SERVICE_IPC_REJECTED_RATE ||
        service_ipc_decide_admission(&table, userA, SERVICE_IPC_CLASS_HANDOFF, 10000ull) !=
            SERVICE_IPC_ADMITTED ||
        service_ipc_decide_admission(&table, userB, SERVICE_IPC_CLASS_NORMAL, 10000ull) !=
            SERVICE_IPC_ADMITTED) {
        return 20899;
    }
    return 0;
}

}  // namespace

int run_sim_differential_tests() {
    if (int rc = diff_curve_planner_and_tail_floor()) return rc;
    if (int rc = diff_fan_thermal_and_stall_parity()) return rc;
    if (int rc = diff_clock_ceiling_and_overdrive_parity()) return rc;
    if (int rc = diff_standby_stash_and_boot_end_parity()) return rc;
    if (int rc = diff_multi_gpu_and_multi_user_authority()) return rc;
    return 0;
}
