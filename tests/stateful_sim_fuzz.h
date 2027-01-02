// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Target 10 (GC_FUZZ_STATEFUL_SIM): coverage-guided stateful libFuzzer over the
// unified virtual GPU/OS world, closed-loop thermal/fan policies, curve
// feasibility planner, Blackwell tail-floor learning, F-APPLY-CEILING overdrive
// guard, standby fan stash, boot-end/ownership handback, multi-GPU isolation,
// and multi-user IPC authority/admission fairness.
//
// Included by tests/fuzz_main.cpp when GC_FUZZ_TARGET == GC_FUZZ_STATEFUL_SIM.

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"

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
#include "fan_emergency_handback_policy.h"
#include "fan_stall_policy.h"
#include "gpu_intent_owner_policy.h"
#include "linux_gpu_selection.h"
#include "service_command_authority_policy.h"
#include "service_ipc_throttle_policy.h"

#include <cstdio>
#include <cstring>

namespace gc_stateful_fuzz {

static gc_sim::SimGpuProfile pick_profile(uint8_t selector, unsigned int bus) {
    switch (selector % 9u) {
        case 0: return gc_sim::make_pascal_gp102_profile(bus);
        case 1: return gc_sim::make_turing_tu102_profile(bus);
        case 2: return gc_sim::make_ampere_ga102_profile(bus);
        case 3: return gc_sim::make_lovelace_ad102_profile(bus);
        case 4: return gc_sim::make_blackwell_gb205_profile(bus);
        case 5: return gc_sim::make_unsupported_future_profile(bus);
        case 6: return gc_sim::make_fanless_notebook_profile(bus);
        case 7: return gc_sim::make_cmp_mining_profile(bus);
        default: return gc_sim::make_integrated_soc_profile(bus);
    }
}

static GpuAdapterInfo make_adapter(const gc_sim::SimGpuProfile& p) {
    GpuAdapterInfo a{};
    a.valid = true;
    a.pciInfoValid = true;
    a.deviceId = p.deviceId;
    a.subSystemId = p.subSystemId;
    a.pciRevisionId = p.pciRevisionId;
    a.pciDomain = p.pciDomain;
    a.pciBus = p.pciBus;
    a.pciDevice = p.pciDevice;
    a.pciFunction = p.pciFunction;
    std::snprintf(a.name, sizeof(a.name), "%s", p.name);
    return a;
}

static FanEmergencyHandbackReport release_fans_to_auto_or_emergency(
    NvmlApi& api, nvmlDevice_t dev, gc_sim::VirtualGpuDevice& gpu) {
    return fan_emergency_handback_execute(
        gpu.profile.fanCountRefused ? 0u : gpu.profile.fanCount,
        (int)gpu.profile.fanMinPct, (int)gpu.profile.fanMaxPct, true,
        [&](unsigned int f) {
            return api.setDefaultFanSpeed(dev, f) == NVML_SUCCESS;
        },
        [&](unsigned int f, int pct) {
            return api.setFanSpeed(dev, f, (unsigned int)pct) == NVML_SUCCESS;
        },
        [&](unsigned int f) {
            FanHandbackReadResult r{};
            unsigned int pol = 0, tgt = 0, meas = 0;
            const nvmlReturn_t pr = api.getFanControlPolicy(dev, f, &pol);
            if (pr == NVML_SUCCESS) {
                r.readOk = true;
                r.policyKnown = true;
                r.isAuto = (pol == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
                r.isManual = (pol == NVML_FAN_POLICY_MANUAL);
            } else if (pr == NVML_ERROR_NOT_SUPPORTED) {
                r.readOk = true;
                r.policyUnsupported = true;
            }
            if (api.getTargetFanSpeed(dev, f, &tgt) == NVML_SUCCESS) {
                r.readOk = true; r.targetKnown = true; r.targetPct = (int)tgt;
            }
            if (api.getFanSpeed(dev, f, &meas) == NVML_SUCCESS) {
                r.readOk = true; r.measuredKnown = true; r.measuredPct = (int)meas;
            }
            return r;
        });
}

// A new driver session: the library is initialised again and the handle is new.
static nvmlDevice_t open_first_gpu(NvmlApi& api) {
    nvmlDevice_t dev = nullptr;
    return api.init() == NVML_SUCCESS && api.getHandleByIndex(0, &dev) == NVML_SUCCESS ? dev : nullptr;
}

static unsigned int curve_peak_mhz(const gc_sim::VirtualGpuDevice& gpu) {
    VFCurvePoint live[VF_NUM_POINTS]{};
    gpu.evaluate_live_curve(live, nullptr);
    unsigned int peakKHz = 0;
    for (const VFCurvePoint& point : live)
        if (point.freq_kHz > peakKHz) peakKHz = point.freq_kHz;
    return peakKHz / 1000u;
}

// The flat tail of a request, on top of the offset that is set already.
static void program_flat_tail(gc_sim::VirtualGpuDevice& gpu, int anchorCi, unsigned int lockMHz) {
    for (int ci = anchorCi; ci < gpu.profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
        const long long stockKHz = gpu.profile.stockBaseKHz[ci];
        int raw = 0;
        if (gpu.on_curve(ci) && vf_graphics_offset_driver_units(gpu.profile.backend,
                (int)((long long)lockMHz * 1000 - stockKHz - gpu.active_scalar_gpu_offset_mhz() * 1000), &raw))
            gpu.rawControlDelta[ci] = raw;
    }
    gpu.check_overdrive(0, "flat tail");
}

}  // namespace gc_stateful_fuzz

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static gc_sim::VirtualOsWorld s_world;
    s_world.reset();
    gc_sim::active_world() = &s_world;

    FuzzInput in(data, size);
    const uint8_t profByte = in.byte();
    const uint8_t flagsByte = in.byte();
    const int ambientC = 10 + (int)(in.byte() % 26u);        // 10..35C
    const int bootTempC = 12 + (int)(in.byte() % 77u);       // 12..88C (cold..hot)

    gc_sim::SimGpuProfile p0 = gc_stateful_fuzz::pick_profile(profByte, 1u);
    if (flagsByte & 0x01u) p0.driverFlattenTailCapKHz = -1005000;
    if (flagsByte & 0x02u) p0.supportsFanRpmApi = false;
    if (flagsByte & 0x04u) p0.supportsFanPolicyApi = false;
    s_world.add_gpu(p0, bootTempC, ambientC);
    if (flagsByte & 0x08u) {
        s_world.gpus[0].memoryWipesVfTable = true;
    }

    const bool dualGpu = (flagsByte & 0x10u) != 0;
    if (dualGpu) {
        gc_sim::SimGpuProfile p1 =
            gc_stateful_fuzz::pick_profile((uint8_t)(profByte + 3u), 7u);
        s_world.add_gpu(p1, bootTempC, ambientC);
    }

    // Unsupported / future GPU must keep default read+write enabled.
    if (p0.family == GPU_FAMILY_UNKNOWN) {
        GC_FUZZ_CHECK(p0.backend->readSupported && p0.backend->writeSupported &&
                      p0.backend->bestGuessOnly,
                      "unsupported GPU lost default read+write capability");
    }

    NvmlApi api{};
    gc_sim::sim_fill_nvml_api(api);
    nvmlDevice_t dev0 = gc_stateful_fuzz::open_first_gpu(api);
    GC_FUZZ_CHECK(dev0 != nullptr, "sim NVML init or handle 0 lookup failed");

    bool hasActiveIntent = false;
    DesiredSettings activeIntent{};
    bool fanRuntimeActive = false;
    bool fanOwned = false;
    bool fanFaultPublished = false;
    FanRuntimeState fanRuntime{};
    FanStallTracker stallTracker{};
    unsigned int fanFailures = 0;
    unsigned long long fanCmdKey = 1ull;
    VfTailFloor tailFloor{};
    ServiceStandbyFanStash winStash{};
    LinuxStandbyFanStash lnxStash{};
    ServiceLifecycleState winLife{};
    LinuxBootEndTracker bootEnd{};
    linux_boot_end_tracker_begin(&bootEnd, s_world.bootId);
    LinuxBootEndRecord bootEndDisk{};
    bool bootEndDiskPresent = false;
    ServiceIpcAdmissionTable ipcTable{};
    ipcTable.reset(s_world.monotonicMs);

    const GpuAdapterInfo adapters[2] = {
        gc_stateful_fuzz::make_adapter(s_world.gpus[0].profile),
        dualGpu ? gc_stateful_fuzz::make_adapter(s_world.gpus[1].profile)
                : GpuAdapterInfo{},
    };
    const unsigned int adapterCount = dualGpu ? 2u : 1u;

    const unsigned int maxSteps = 1u + (unsigned int)(in.byte() % 24u);
    for (unsigned int step = 0; step < maxSteps && in.remaining() > 0; ++step) {
        const uint8_t op = in.byte() % 11u;
        gc_sim::VirtualGpuDevice& gpu0 = s_world.gpus[0];

        if (op == 0u) {
            // Plan & apply VF curve + optional global offset + exclude-low + lock.  The
            // plan starts from the baseline the request resets to.
            VFCurvePoint live[VF_NUM_POINTS]{};
            int offKHz[VF_NUM_POINTS]{};
            static gc_sim::VirtualGpuDevice s_baseline;
            s_baseline = gpu0;
            s_baseline.reset_clocks_to_stock();
            s_baseline.evaluate_live_curve(live, offKHz);
            const VfFloorTopology floor =
                vf_floor_topology_compute(live, offKHz, VF_NUM_POINTS);
            if (!floor.valid || floor.graphicsEnd <= 4) continue;

            DesiredSettings req{};
            const int span = floor.graphicsEnd - floor.floorEnd;
            const int anchorCi = span > 2
                ? floor.floorEnd + (int)(in.byte() % (unsigned int)span)
                : floor.floorEnd;
            const uint8_t lockChoice = in.byte() % 3u;
            req.hasLock = lockChoice != 0u ? 1 : 0;
            req.lockMode = lockChoice == 1u ? LOCK_MODE_FLATTEN
                : (lockChoice == 2u ? LOCK_MODE_HARD : LOCK_MODE_NONE);
            req.lockCi = anchorCi;
            const unsigned int stockMHz = live[anchorCi].freq_kHz / 1000u;
            const int deltaMHz = (int)(in.byte() % 121u) - 60;
            req.lockMHz = (unsigned int)(
                (int)stockMHz + deltaMHz > 300 ? (int)stockMHz + deltaMHz : 300);
            req.hasGpuOffset = (in.byte() & 1u) ? 1 : 0;
            req.gpuOffsetMHz = (int)(in.byte() % 201u) - 100;
            req.gpuOffsetExcludeLowCount = (int)(in.byte() % 32u);
            req.resetOcBeforeApply = 1;

            int gpuCompKHz[VF_NUM_POINTS]{};
            if (req.hasGpuOffset) {
                for (int ci = req.gpuOffsetExcludeLowCount; ci < floor.graphicsEnd; ++ci) {
                    gpuCompKHz[ci] = req.gpuOffsetMHz * 1000;
                }
            }
            const unsigned int topoKey =
                vf_floor_topology_key(live, VF_NUM_POINTS, 0);
            const int activeFloorKHz = vf_tail_floor_matches(
                tailFloor, topoKey, s_world.driverVersionMs, s_world.driverVersionLs)
                ? tailFloor.effectiveMinKHz : 0;
            // Exercise real tail-floor learning when flatten saturates (Finding 5).
            if (gpu0.profile.driverFlattenTailCapKHz < 0 &&
                floor.graphicsEnd > 50 &&
                !vf_tail_floor_matches(tailFloor, topoKey,
                                       s_world.driverVersionMs, s_world.driverVersionLs)) {
                int stockKHz[VF_NUM_POINTS]{};
                int simOff[VF_NUM_POINTS]{};
                unsigned int liveKHz[VF_NUM_POINTS]{};
                bool tailMask[VF_NUM_POINTS]{};
                const int flatCi = floor.floorEnd + 8;
                const int scale = (int)gpu0.profile.backend->graphicsFrequencyScale;
                for (int ci = 0; ci < floor.graphicsEnd; ++ci) {
                    stockKHz[ci] = (int)live[ci].freq_kHz;
                    simOff[ci] = ci > flatCi ? -2500000 : 0;
                    tailMask[ci] = (ci >= flatCi);
                    const int eff = ci > flatCi ? gpu0.profile.driverFlattenTailCapKHz : 0;
                    const long long lf = (long long)stockKHz[ci] + eff;
                    liveKHz[ci] = (unsigned int)(lf > 135000LL ? lf : 135000LL);
                    (void)scale;
                }
                const VfTailFloorMeasurement meas = vf_tail_floor_measure(
                    stockKHz, liveKHz, simOff, tailMask, floor.graphicsEnd,
                    flatCi, (long long)stockKHz[flatCi], -2500000LL);
                if (meas.measured && meas.driverLimited) {
                    (void)vf_tail_floor_update(
                        &tailFloor, meas, topoKey,
                        s_world.driverVersionMs, s_world.driverVersionLs);
                    char enc[128]{};
                    VfTailFloor dec{};
                    GC_FUZZ_CHECK(vf_tail_floor_format(tailFloor, enc, sizeof(enc)) &&
                                  vf_tail_floor_parse(enc, &dec) &&
                                  dec.effectiveMinKHz == tailFloor.effectiveMinKHz,
                                  "learned tail floor failed persistence round-trip");
                }
            }

            CurvePlanInput planIn{};
            planIn.curve = live;
            planIn.programmedOffsetsKHz = offKHz;
            planIn.floor = floor;
            planIn.evidence = CURVE_PLAN_EVIDENCE_TRANSACTION_BASELINE;
            planIn.range = {-2500000, 1000000, CURVE_PLAN_RANGE_NVML_GRAPHICS};
            planIn.tailStrategy = CURVE_PLAN_TAIL_UNIFORM_MIN_OFFSET;
            planIn.provenanceMode = APPLY_LOCK_PRETAIL_PROVENANCE_STORED;
            planIn.unownedAtStock = true;
            planIn.prefixAppliesToHardLock = true;
            planIn.desired = &req;
            planIn.lockMode = req.lockMode;
            planIn.gpuComponentKHz = req.hasGpuOffset ? gpuCompKHz : nullptr;
            planIn.tailFloorKHz = activeFloorKHz;

            const CurvePlanResult planRes = curve_plan_evaluate(planIn);
            GC_FUZZ_CHECK(planRes.issueCount >= 0 &&
                          planRes.issueCount <= CURVE_PLAN_MAX_ISSUES &&
                          planRes.omittedIssues >= 0,
                          "curve planner issue count escaped bounds");
            if (planRes.disposition != CURVE_PLAN_REPRESENTABLE) continue;

            // Evaluate F-APPLY-CEILING and verify overdrive safety when armed.
            unsigned int outPeak = gc_stateful_fuzz::curve_peak_mhz(gpu0);
            if (gpu0.pinActive && gpu0.pinMaxMHz && gpu0.pinMaxMHz < outPeak) outPeak = gpu0.pinMaxMHz;
            const ApplyClockCeilingPlan ceilPlan = apply_clock_ceiling_plan(
                true, req.hasLock != 0, req.lockMode, req.lockMHz,
                gpu0.profile.supportsHardPin, true, true, outPeak, false);
            bool armed = false;
            if (ceilPlan.arm && ceilPlan.ceilingMHz > 0) {
                gpu0.reset_overdrive();
                gpu0.monitorOverdrive = true;
                gpu0.safeTransitionCeilingMHz = ceilPlan.ceilingMHz;
                if (api.setGpuLockedClocks(dev0, 0, ceilPlan.ceilingMHz) == NVML_SUCCESS) {
                    armed = true;
                }
            }
            if (armed) {
                // Clocks only run high under load, and the oracle looks only then.
                const int loadWatts = gpu0.loadWatts;
                if (gpu0.loadWatts < 150) gpu0.loadWatts = 150;
                gpu0.reset_clocks_to_stock();
                gpu0.pinActive = true;  // the baseline reset leaves the ceiling in place
                gpu0.pinMaxMHz = ceilPlan.ceilingMHz;
                gpu0.check_overdrive(0, "baseline");
                nvmlClockOffset_t off{};
                off.version = nvmlClockOffset_v1;
                off.type = NVML_CLOCK_GRAPHICS;
                off.pstate = NVML_PSTATE_0;
                off.clockOffsetMHz = req.hasGpuOffset ? req.gpuOffsetMHz : 0;
                (void)api.setClockOffsets(dev0, &off);
                if (req.hasLock && req.lockMode == LOCK_MODE_FLATTEN)
                    gc_stateful_fuzz::program_flat_tail(gpu0, req.lockCi, req.lockMHz);
                GC_FUZZ_CHECK(gpu0.overdriveExcursionCount == 0,
                              "overdrive excursion occurred while transition ceiling was armed");
                // The ceiling goes when the new settings hold by themselves, and the
                // oracle watches that step too.  What they allow is the bound then.
                unsigned int settled = gc_stateful_fuzz::curve_peak_mhz(gpu0);
                const bool pinned = req.hasLock && req.lockMode == LOCK_MODE_HARD;
                if (pinned || (req.hasLock && settled < req.lockMHz)) settled = req.lockMHz;
                const bool flat = !req.hasLock || pinned || settled <= req.lockMHz + 15u;
                gpu0.safeTransitionCeilingMHz = req.hasLock ? req.lockMHz : settled;
                if (pinned) {
                    (void)api.setGpuLockedClocks(dev0, req.lockMHz, req.lockMHz);
                } else if (flat) {
                    (void)api.resetGpuLockedClocks(dev0);
                    GC_FUZZ_CHECK(!gpu0.pinActive, "a transition ceiling stayed after its settings held");
                }
                GC_FUZZ_CHECK(gpu0.overdriveExcursionCount == 0,
                              "overdrive excursion when the transition ceiling was released");
                gpu0.loadWatts = loadWatts;
            }
            gpu0.monitorOverdrive = false;
            hasActiveIntent = true;
            activeIntent.hasLock = req.hasLock;
            activeIntent.lockMode = req.lockMode;
            activeIntent.lockCi = req.lockCi;
            activeIntent.lockMHz = req.lockMHz;
            activeIntent.hasGpuOffset = req.hasGpuOffset;
            activeIntent.gpuOffsetMHz = req.gpuOffsetMHz;
            if (linux_boot_end_plan_write(&bootEnd, &bootEndDisk)) {
                linux_boot_end_note_stored(&bootEnd, &bootEndDisk);
                bootEndDiskPresent = true;
            }
            // Invalidate any pending standby stash on explicit Apply.
            winStash.valid = 0;
            lnxStash.valid = false;
            ++winLife.standbyStashEpoch;
        } else if (op == 1u) {
            // Apply fan mode: AUTO, FIXED, or CURVE (with optional zero-RPM).
            const uint8_t fMode = in.byte() % 3u;
            const int fixedPct = (int)(in.byte() % 101u);
            const bool zeroRpm = (in.byte() & 1u) != 0;
            ++fanCmdKey;
            fanFailures = 0;
            if (fMode == 0u || gpu0.profile.fanCount == 0 || gpu0.profile.fanCountRefused) {
                const FanEmergencyHandbackReport hb =
                    gc_stateful_fuzz::release_fans_to_auto_or_emergency(api, dev0, gpu0);
                fanRuntimeActive = false;
                fanOwned = fan_emergency_handback_keeps_ownership(hb.outcome);
                fanFaultPublished = fanOwned;
                activeIntent.hasFan = 1;
                activeIntent.fanAuto = fan_emergency_handback_is_fully_auto(hb.outcome) ? 1 : 0;
                activeIntent.fanMode = fan_emergency_handback_is_fully_auto(hb.outcome)
                    ? FAN_MODE_AUTO : FAN_MODE_FIXED;
                gc_sim::SimViolation v{};
                GC_FUZZ_CHECK(gc_sim::oracle_check_handback_truthfulness(
                                  gpu0, hb.outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO,
                                  fanFaultPublished,
                                  "fuzz-auto", v),
                              "dishonest fan handback after fuzz AUTO switch");
            } else {
                hasActiveIntent = true;
                activeIntent.hasFan = 1;
                activeIntent.fanAuto = 0;
                activeIntent.fanMode = fMode == 1u ? FAN_MODE_FIXED : FAN_MODE_CURVE;
                activeIntent.fanPercent = fixedPct;
                fan_curve_set_default(&activeIntent.fanCurve);
                activeIntent.fanCurve.zeroRpmEnabled = zeroRpm;
                activeIntent.fanCurve.zeroRpmHysteresisC = 5;
                activeIntent.fanCurve.hysteresisC = 3;
                fan_curve_normalize(&activeIntent.fanCurve);
                fanRuntime = FanRuntimeState{};
                fanRuntimeActive = true;
                fanOwned = true;
                fanFaultPublished = false;
                const int effPct = fan_manual_effective_percent(
                    fixedPct, (int)gpu0.profile.fanMinPct,
                    (int)gpu0.profile.fanMaxPct, true);
                GC_FUZZ_CHECK(effPct >= 0 && effPct <= 100,
                              "effective fan percent escaped 0..100");
                if (fMode == 1u) {
                    for (unsigned int f = 0; f < gpu0.profile.fanCount && f < MAX_GPU_FANS; ++f) {
                        (void)api.setFanSpeed(dev0, f, (unsigned int)effPct);
                    }
                }
            }
        } else if (op == 2u) {
            // Advance thermal physics + drive fan runtime + stall detector.
            const unsigned long long dtMs = 1000ull + (unsigned long long)(in.byte() % 4u) * 1000ull;
            s_world.advance_time(dtMs);
            if (fanRuntimeActive && gpu0.profile.fanCount > 0 && !gpu0.profile.fanCountRefused) {
                unsigned int tempC = 0;
                const nvmlReturn_t trc = api.getTemperature(dev0, NVML_TEMPERATURE_GPU, &tempC);
                FanRuntimeOutcome outcome = FAN_RUNTIME_OUTCOME_SUCCESS;
                bool manualCmd = false;
                int cmdPct = 0;
                if (trc != NVML_SUCCESS) {
                    outcome = FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED;
                } else if (activeIntent.fanMode == FAN_MODE_CURVE) {
                    const FanRuntimeDecision dec = fan_runtime_next_action(
                        &fanRuntime, &activeIntent.fanCurve, (int)tempC, false);
                    GC_FUZZ_CHECK(dec.targetPercent >= 0 && dec.targetPercent <= 100,
                                  "fan runtime decision percent out of range");
                    manualCmd = !dec.useDriverAuto;
                    cmdPct = fan_manual_effective_percent(
                        dec.targetPercent, (int)gpu0.profile.fanMinPct,
                        (int)gpu0.profile.fanMaxPct, true);
                    if (dec.shouldWrite) {
                        for (unsigned int f = 0; f < gpu0.profile.fanCount && f < MAX_GPU_FANS; ++f) {
                            const nvmlReturn_t wrc = dec.useDriverAuto
                                ? api.setDefaultFanSpeed(dev0, f)
                                : api.setFanSpeed(dev0, f, (unsigned int)cmdPct);
                            if (wrc != NVML_SUCCESS) outcome = FAN_RUNTIME_OUTCOME_WRITE_FAILED;
                        }
                    }
                } else {
                    manualCmd = true;
                    cmdPct = fan_manual_effective_percent(
                        activeIntent.fanPercent, (int)gpu0.profile.fanMinPct,
                        (int)gpu0.profile.fanMaxPct, true);
                }
                const FanRuntimeFailureDecision fd = fan_runtime_observe_result(
                    fanFailures, outcome, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
                fanFailures = fd.failureCount;
                bool triggerHandback = fd.escalation != FAN_RUNTIME_ESCALATION_NONE;

                if (!triggerHandback && fan_stall_sample_due(&stallTracker, s_world.monotonicMs)) {
                    FanStallCommand sc{};
                    sc.manualCommanded = manualCmd;
                    sc.commandedPercent = cmdPct;
                    sc.rangeKnown = true;
                    sc.minPercent = (int)gpu0.profile.fanMinPct;
                    FanStallFanSample samples[MAX_GPU_FANS]{};
                    for (unsigned int f = 0; f < gpu0.profile.fanCount && f < MAX_GPU_FANS; ++f) {
                        unsigned int pol = 0, tgt = 0, duty = 0;
                        if (api.getFanControlPolicy(dev0, f, &pol) == NVML_SUCCESS) {
                            samples[f].policyKnown = true;
                            samples[f].policyManual = (pol == NVML_FAN_POLICY_MANUAL);
                        }
                        if (api.getTargetFanSpeed(dev0, f, &tgt) == NVML_SUCCESS) {
                            samples[f].intentKnown = true;
                            samples[f].intentPercent = (int)tgt;
                        }
                        nvmlFanSpeedInfo_t rpmInfo{};
                        rpmInfo.version = nvmlFanSpeedInfo_v1;
                        rpmInfo.fan = f;
                        if (api.getFanSpeedRpm(dev0, &rpmInfo) == NVML_SUCCESS) {
                            samples[f].rpmKnown = true;
                            samples[f].rpm = rpmInfo.speed;
                        }
                        if (api.getFanSpeed(dev0, f, &duty) == NVML_SUCCESS) {
                            samples[f].dutyKnown = true;
                            samples[f].reportedDuty = (int)duty;
                        }
                    }
                    const FanStallReport srep = fan_stall_observe(
                        &stallTracker, 1ull, fanCmdKey, s_world.monotonicMs,
                        &sc, samples, gpu0.profile.fanCount);
                    if (!gpu0.profile.supportsFanRpmApi) {
                        GC_FUZZ_CHECK(srep.verdict == FAN_STALL_VERDICT_NONE,
                                      "tach-less GPU produced a false-positive fan stall");
                    }
                    if (srep.verdict == FAN_STALL_VERDICT_CONFIRMED) {
                        triggerHandback = true;
                    }
                }
                if (triggerHandback) {
                    const FanEmergencyHandbackReport hb =
                        gc_stateful_fuzz::release_fans_to_auto_or_emergency(api, dev0, gpu0);
                    fanRuntimeActive = false;
                    fanOwned = fan_emergency_handback_keeps_ownership(hb.outcome);
                    fanFaultPublished = fanOwned;
                    activeIntent.fanAuto = fan_emergency_handback_is_fully_auto(hb.outcome) ? 1 : 0;
                    activeIntent.fanMode = fan_emergency_handback_is_fully_auto(hb.outcome)
                        ? FAN_MODE_AUTO : FAN_MODE_FIXED;
                    gc_sim::SimViolation v{};
                    GC_FUZZ_CHECK(gc_sim::oracle_check_handback_truthfulness(
                                      gpu0, hb.outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO,
                                      fanFaultPublished,
                                      "fuzz-handback", v),
                                  "dishonest fan handback after runtime escalation");
                }
            }
            // Working fans must cool the GPU, whoever drives them, unless the user fixed a
            // low speed.  How long a dead fan may go unnoticed is for the service tests.
            bool limited = fanRuntimeActive && activeIntent.fanMode == FAN_MODE_FIXED &&
                activeIntent.fanPercent < 85;
            for (unsigned int f = 0; f < gpu0.profile.fanCount && f < MAX_GPU_FANS; ++f)
                limited |= gpu0.fans[f].seized || gpu0.fans[f].autoRefused || gpu0.fans[f].writeRefused;
            if (limited) {
                gpu0.reset_thermal_window();
            } else {
                gc_sim::SimViolation v{};
                const bool cool = gc_sim::oracle_check_thermal_safety(gpu0, 95, "fuzz-cooling", v);
                if (!cool) fprintf(stderr, "%s\n", v.detail);
                GC_FUZZ_CHECK(cool,
                              "the GPU overheated while its fans could have cooled it");
            }
        } else if (op == 3u) {
            // Change workload & optional single-fan hardware fault injection.
            const int watts = 15 + (int)(in.byte() % 306u); // 15..320W
            const unsigned int util = (unsigned int)(in.byte() % 101u);
            gpu0.set_workload(watts, util, 50u);
            const uint8_t faultBits = in.byte();
            if (gpu0.profile.fanCount > 0) {
                const unsigned int fi = (unsigned int)(in.byte() % gpu0.profile.fanCount);
                gpu0.fans[fi].seized = (faultBits & 0x01u) != 0;
                gpu0.fans[fi].autoRefused = (faultBits & 0x02u) != 0;
                gpu0.fans[fi].writeRefused = (faultBits & 0x08u) != 0;
                gpu0.tempReadFails = (faultBits & 0x04u) != 0;
            }
        } else if (op == 4u) {
            // Standby + wake window fan stash parity (transient vs confirmed stall).
            const int wakeTempC = 15 + (int)(in.byte() % 70u);
            const unsigned long long mono0 = s_world.monotonicMs * 1000000ull;
            const unsigned long long boot0 = s_world.boottimeMs * 1000000ull;
            const LinuxSuspendMark m0 =
                linux_suspend_mark_from_readings(mono0, boot0, mono0 + 100ull);
            s_world.suspend_for(60000ull, wakeTempC, true);
            const unsigned long long mono1 = s_world.monotonicMs * 1000000ull;
            const unsigned long long boot1 = s_world.boottimeMs * 1000000ull;
            const LinuxSuspendMark m1 =
                linux_suspend_mark_from_readings(mono1, boot1, mono1 + 100ull);

            winLife.suspendArmed = true;
            gc_u64 epoch = 0;
            const bool wWin = service_standby_fan_handback_window(&winLife, &epoch);
            const bool lWin = linux_suspend_since(&m0, &m1);
            const gc_u32 fKind = (in.byte() & 1u)
                ? (gc_u32)SERVICE_FAN_FAULT_STALL
                : (gc_u32)SERVICE_FAN_FAULT_REPEATED_FAILURES;
            const bool wCap = service_standby_fan_stash_should_capture(
                wWin, fKind, hasActiveIntent, &activeIntent);
            const bool lCap = linux_standby_fan_stash_should_capture(
                lWin, fKind, false, true, true, hasActiveIntent, &activeIntent);
            if (fKind == (gc_u32)SERVICE_FAN_FAULT_STALL) {
                GC_FUZZ_CHECK(!wCap && !lCap,
                              "standby fan stash captured a confirmed fan stall");
            }
            if (wCap) {
                winStash.valid = 1;
                winStash.epoch = epoch;
                winStash.replaced = activeIntent;
                winStash.handbackHasIntent = 1;
                winStash.handbackIntent = activeIntent;
                winStash.handbackIntent.fanAuto = 1;
                winStash.handbackIntent.fanMode = FAN_MODE_AUTO;
            }
            if (lCap) {
                lnxStash.valid = true;
                lnxStash.replaced = activeIntent;
                lnxStash.handbackHasIntent = true;
                lnxStash.handbackIntent = activeIntent;
                lnxStash.handbackIntent.fanAuto = 1;
                lnxStash.handbackIntent.fanMode = FAN_MODE_AUTO;
                lnxStash.uncertainSerial = 1ull;
            }
            // Hardware reset to stock on sleep means manual fans are now Auto.
            fanRuntimeActive = false;
            fanOwned = false;
            fanFaultPublished = false;
        } else if (op == 5u) {
            // Driver upgrade invalidates previous learned tail floor.
            const unsigned int oldLs = s_world.driverVersionLs;
            const unsigned int newLs = oldLs + 100u + (unsigned int)(in.byte() % 50u);
            s_world.upgrade_driver(newLs, "580.10", 0, true);
            unsigned int unusedTempC = 0;
            GC_FUZZ_CHECK(api.getTemperature(dev0, NVML_TEMPERATURE_GPU, &unusedTempC) != NVML_SUCCESS,
                          "a handle of the previous driver session still works");
            dev0 = gc_stateful_fuzz::open_first_gpu(api);
            GC_FUZZ_CHECK(dev0 != nullptr, "the GPU is not reachable after a driver upgrade");
            fanRuntimeActive = false;
            fanOwned = false;
            fanFaultPublished = false;
            if (tailFloor.valid && tailFloor.driverVersionLs == oldLs) {
                GC_FUZZ_CHECK(!vf_tail_floor_matches(
                                  tailFloor, tailFloor.topologyKey,
                                  s_world.driverVersionMs, s_world.driverVersionLs),
                              "stale tail floor matched after driver upgrade");
            }
        } else if (op == 6u) {
            // Reboot (cold or hot, clean vs unclean) + cross-boot pause parity.
            const bool clean = (in.byte() & 1u) != 0;
            const int nextBootTemp = (in.byte() & 2u) ? 15 : 82;
            if (clean && bootEndDiskPresent) {
                LinuxBootEndRecord shutRec{};
                if (linux_boot_end_plan_shutdown(
                        LINUX_BOOT_END_LOAD_VALID, &bootEndDisk,
                        s_world.bootId, &shutRec) == LINUX_BOOT_END_SHUTDOWN_RECORDED) {
                    bootEndDisk = shutRec;
                }
            }
            s_world.reboot(nextBootTemp, ambientC);
            dev0 = gc_stateful_fuzz::open_first_gpu(api);
            GC_FUZZ_CHECK(dev0 != nullptr, "the GPU is not reachable after a reboot");
            fanRuntimeActive = false;
            fanOwned = false;
            fanFaultPublished = false;
            if (bootEndDiskPresent) {
                const LinuxBootEndStartPlan lPlan = linux_boot_end_start_plan(
                    LINUX_BOOT_END_LOAD_VALID, &bootEndDisk, s_world.bootId, nullptr);
                if (bootEndDisk.state == LINUX_BOOT_END_APPLIED) {
                    GC_FUZZ_CHECK(lPlan.pauseAutoRestore,
                                  "unclean previous boot with APPLIED record did not pause");
                } else if (bootEndDisk.state == LINUX_BOOT_END_SHUTDOWN) {
                    GC_FUZZ_CHECK(!lPlan.pauseAutoRestore,
                                  "orderly shutdown falsely paused automatic restore");
                }
            }
            linux_boot_end_tracker_begin(&bootEnd, s_world.bootId);
            bootEndDiskPresent = false;
        } else if (op == 7u && dualGpu) {
            // Multi-GPU retargeting parity between Windows and Linux policies.
            const GpuIntentOwnerVerdict wv = gpu_intent_owner_verdict(
                hasActiveIntent, &adapters[0], &adapters[1],
                adapters, adapterCount, true, false);
            const bool lv = linux_gpu_switch_preserves_active_intent(
                hasActiveIntent, &adapters[0], &adapters[1]);
            GC_FUZZ_CHECK(gpu_intent_owner_verdict_allows(wv) == lv,
                          "Windows and Linux disagreed on multi-GPU intent retargeting");
        } else if (op == 8u) {
            // Multi-user command authority & IPC admission fairness.
            const unsigned int cmd = (unsigned int)in.byte();
            const bool isAdmin = (in.byte() & 1u) != 0;
            const bool lowIl = (in.byte() & 2u) != 0;
            const unsigned int rid = lowIl ? 0x1000u : 0x2000u;
            const char* rej =
                service_command_authority_reject_reason(cmd, rid, 0x2000u, isAdmin);
            if (lowIl) {
                GC_FUZZ_CHECK(rej != nullptr, "Low-IL client was not rejected");
            }
            if (!isAdmin && service_command_requires_local_admin(cmd)) {
                GC_FUZZ_CHECK(rej != nullptr,
                              "non-admin client reached a MACHINE_ADMIN command");
            }
            ServiceIpcThrottleKey attacker{};
            attacker.fill(1u, 111ull, "S-1-5-21-1-1-1-1001");
            ServiceIpcThrottleKey victim{};
            victim.fill(2u, 222ull, "S-1-5-21-1-1-1-1002");
            service_ipc_charge(&ipcTable, attacker, SERVICE_IPC_CLASS_NORMAL,
                               SERVICE_IPC_COST_TRANSPORT_FAULT, s_world.monotonicMs);
            GC_FUZZ_CHECK(service_ipc_decide_admission(
                              &ipcTable, victim, SERVICE_IPC_CLASS_NORMAL,
                              s_world.monotonicMs) == SERVICE_IPC_ADMITTED,
                          "attacker traffic starved an unrelated user account");
        } else if (op == 9u) {
            // Reset GPU to stock -> releases fans + intent + boot-end state.  A fan that
            // refuses stays manual; only what the handback achieved is judged.
            const FanEmergencyHandbackReport hb =
                gc_stateful_fuzz::release_fans_to_auto_or_emergency(api, dev0, gpu0);
            gpu0.reset_clocks_to_stock();
            hasActiveIntent = false;
            activeIntent = DesiredSettings{};
            fanRuntimeActive = false;
            fanOwned = fan_emergency_handback_keeps_ownership(hb.outcome);
            fanFaultPublished = fanOwned;
            if (linux_boot_end_plan_release(&bootEnd, &bootEndDisk)) {
                linux_boot_end_note_stored(&bootEnd, &bootEndDisk);
                bootEndDiskPresent = true;
            }
            gc_sim::SimViolation v{};
            GC_FUZZ_CHECK(gc_sim::oracle_check_no_orphaned_manual_fan(
                              gpu0, fanOwned, "fuzz-reset", v) &&
                          gc_sim::oracle_check_handback_truthfulness(
                              gpu0, hb.outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO,
                              fanFaultPublished, "fuzz-reset", v),
                          "manual fan survived Reset");
        } else if (op == 10u) {
            // Exercise the shared non-transactional emergency handback policy
            // across arbitrary per-fan Auto/manual refusal combinations!
            FanEmergencyHandbackReport hb{};
            hb.outcome = FAN_HANDBACK_OUTCOME_ABSENT;
            if (fanRuntimeActive || fanOwned) {
                hb = gc_stateful_fuzz::release_fans_to_auto_or_emergency(api, dev0, gpu0);
                fanOwned = fan_emergency_handback_keeps_ownership(hb.outcome);
                fanFaultPublished = fanOwned;
            }
            fanRuntimeActive = false;
            hasActiveIntent = fanOwned;
            gc_sim::SimViolation v{};
            GC_FUZZ_CHECK(gc_sim::oracle_check_handback_truthfulness(
                              gpu0, hb.outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO,
                              fanFaultPublished,
                              "fuzz-failed-apply", v),
                          "failed Apply left fan state dishonest or unreported");
        }
    }

    gc_sim::active_world() = nullptr;
    return 0;
}
