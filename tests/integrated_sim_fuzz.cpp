// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated production-orchestration stateful fuzzer (Findings G, H, I, J).
// Executes the REAL Windows service (SimServiceHost) or REAL Linux daemon
// (SimDaemonHost) from deterministic fuzz bytes — covering mixed-sign VF
// curves, selective/uniform transitions across all sign combinations, explicit
// point edits, FLATTEN/HARD locks, custom fan curves, failing MEM/fan writes,
// persistence errors, crash/restart, standby/resume, and emergency handback —
// verified after EVERY operation by RefDomainState and sim_invariants.h.
//
// Standalone CLI:
//   integrated_sim_fuzz [--replay <bin>] [--count N] [--seed S] [--start I]
//                       [--seq I] [--extended] [--continue] [--max-failures M]
// --extended adds scoped, whole-profile, invalid and (Windows) crash operations.
// The default decoding stays as it is, so recorded sequences replay unchanged.
// Env: GC_INT_FUZZ_TRACE=1 prints decoded operations.
// LibFuzzer build: -DGC_INTEGRATED_LIBFUZZER=1

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <io.h>
#endif

#if defined(_WIN32)
#include "windows_full_sim_scenarios_s2.h"
using win_sim::make_base_desired;
#else
#include "linux_full_sim_scenarios_ext.h"
using linux_sim::make_base_desired;
#endif
#include "sim_reference_model.h"
#include "integrated_fuzz_model.h"

namespace {

struct ByteReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    uint8_t next() { return pos < size ? data[pos++] : 0u; }
    size_t left() const { return pos < size ? size - pos : 0u; }
};

struct RetiredNonFanGuard {
    bool gpu = false;
    bool mem = false;
    bool pwr = false;
    bool lock = false;
    bool active() const { return gpu || mem || pwr || lock; }
    void clear() { *this = RetiredNonFanGuard{}; }
    void clear_replaced_by(const DesiredSettings& d, bool rst) {
        if (d.hasGpuOffset) gpu = false;
        if (d.hasMemOffset) mem = false;
        if (d.hasPowerLimit) pwr = false;
        if (d.hasLock) lock = false;
        if (rst) { gpu = false; mem = false; lock = false; }
    }
};

static gc_sim::SimGpuProfile choose_gpu(uint8_t b) {
    switch (b % 5u) {
        case 0: return gc_sim::make_turing_tu102_profile(1);
        case 1: return gc_sim::make_ampere_ga102_profile(1);
        case 2: return gc_sim::make_lovelace_ad102_profile(1);
        case 3: return gc_sim::make_blackwell_gb205_profile(1);
        default: return gc_sim::make_pascal_gp102_profile(1);
    }
}

static bool trace_enabled() {
    const char* v = std::getenv("GC_INT_FUZZ_TRACE");
    return v && v[0] == '1';
}

static void dump_bytes_c_array(const char* label, const uint8_t* data, size_t size) {
    std::fprintf(stderr, "%s bytes[%zu]={", label, size);
    for (size_t i = 0; i < size; ++i) {
        std::fprintf(stderr, "%s%u", i ? "," : "", (unsigned)data[i]);
    }
    std::fprintf(stderr, "}\n");
}

static bool gpu_has_live_negative_vf(const gc_sim::VirtualGpuDevice& gpu) {
    for (int ci = 0; ci < gpu.profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
        if (gpu.profile.stockBaseKHz[ci] == 0) continue;
        if (vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) < 0)
            return true;
    }
    return false;
}

static void append_trace_line(std::vector<std::string>& log, bool printNow, const char* line) {
    if (printNow) std::fprintf(stderr, "%s\n", line);
    if (log.size() < 24) log.emplace_back(line);
}

static void dump_trace_log(const std::vector<std::string>& log) {
    for (const auto& s : log) std::fprintf(stderr, "  %s\n", s.c_str());
}

static int run_integrated_input(const uint8_t* data, size_t size,
                                bool forceTrace = false,
                                FuzzCampaignStats* statsOut = nullptr,
                                bool extended = false) {
    ByteReader in{data, size, 0};
    const uint8_t gpuByte = in.next();
    if (statsOut) ++statsOut->family[gpuByte % 5u];
    const gc_sim::SimGpuProfile prof = choose_gpu(gpuByte);
    const int initTemp = 22 + (int)(in.next() % 48u);
    const uint8_t steps = 1u + (in.next() % 12u);
    const bool printTrace = forceTrace || trace_enabled();
    std::vector<std::string> traceBuf;
    char line[320] = {};

#if defined(_WIN32)
    constexpr bool kLegacyGpuReplacesLock = true;
    static win_sim::SimServiceHost host{};
    host.reset_all();
    host.world.add_gpu(prof, initTemp, 25);
    host.world.gpus[0].set_workload(220, 92, 70);
    if (!host.start_service()) return 1;
#else
    constexpr bool kLegacyGpuReplacesLock = false;
    static linux_sim::SimDaemonHost host{};
    host.reset_all();
    host.world.add_gpu(prof, initTemp, 25);
    host.world.gpus[0].set_workload(220, 92, 70);
    if (!host.start_daemon()) return 1;
#endif
    std::snprintf(line, sizeof(line), "IFUZZ init gpu=%s temp=%dC steps=%u",
                  prof.name, initTemp, (unsigned)steps);
    append_trace_line(traceBuf, printTrace, line);

    gc_sim::RefDomainState model{};
    gc_sim::ref_model_reset(model);
    RetiredNonFanGuard retiredGuard{};
    fuzz_model::Unverified unverified{};
    fuzz_model::ExactScalars exact{};
#if defined(_WIN32)
    bool heldByFailure = false;  // the model's fan is the emergency duty, nobody's choice
#else
    bool linuxFanEmergencyHoldExpected = false;
    bool intentForgotten = false;  // a restart kept settings only on disk
    int linuxHoldDutyBaseline = 0;
#endif

    auto do_apply = [&](const DesiredSettings& d, bool rst, const char* tag) -> int {
        if (statsOut) { ++statsOut->appliesAttempted; statsOut->note_request(d); }
        int preOffMHz[VF_NUM_POINTS] = {};
        gc_sim::ref_capture_offsets_mhz(host.world.gpus[0], preOffMHz);
#if defined(_WIN32)
        // The hold ends by itself once the driver has every fan, as after a suspend.
        if (heldByFailure && !fan_recovery_hold_published(g_serviceFanFault)) {
            if (!host.world.gpus[0].all_fans_auto()) {
                std::fprintf(stderr, "INTEGRATED_FUZZ FAN-HOLD FORGOTTEN [%s]: a fan is still held\n", tag);
                if (!printTrace) dump_trace_log(traceBuf);
                return 20501;
            }
            heldByFailure = model.hasFan = false;
        }
#endif
        const int writesBefore = host.world.gpus[0].totalHardwareWrites;
        const gc_sim::RefDomainState prevModel = model;
        [[maybe_unused]] const bool curveDisturbed = unverified.curve;
#if defined(_WIN32)
        // A held fan is no part of a request that names none (service_intent_without_held_fan()).
        const bool fanDormant = fan_recovery_hold_published(g_serviceFanFault);
        unsigned int heldDuty[MAX_GPU_FANS] = {};
        for (unsigned int f = 0; fanDormant && !d.hasFan && f < host.world.gpus[0].profile.fanCount && f < MAX_GPU_FANS; ++f) {
            const auto& fn = host.world.gpus[0].fans[f];
            if (fn.policy == NVML_FAN_POLICY_MANUAL) heldDuty[f] = fn.targetDutyPct;
        }
#else
        const bool fanDormant = host.ctl.stateUncertain && unverified.fan;
#endif
        const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
        host.world.gpus[0].reset_overdrive();
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
        gc_sim::TransientPointCheck transient{};
        transient.begin(host.world.gpus[0]);
#if defined(_WIN32)
        const ServiceResponse r = host.apply(
            d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
        const bool ctrlUncertain = false;
#else
        const ServiceResponse r = host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
        const bool ctrlUncertain = host.ctl.stateUncertain;
        if (r.status == SERVICE_STATUS_OK && d.hasFan) {
            if (!ctrlUncertain || d.fanAuto) linuxFanEmergencyHoldExpected = false;
        }
#endif
        const int dw = host.world.gpus[0].totalHardwareWrites - writesBefore;
        host.world.gpus[0].monitorOverdrive = false;
        if (r.status == SERVICE_STATUS_OK) {
            unverified.settled(exact.as_understood(d, rst, prevModel, kLegacyGpuReplacesLock, fanDormant), rst, prevModel, fanDormant);
        } else if (dw != 0) {
            unverified.disturbed();
        }
        if (unverified.any() && r.status == SERVICE_STATUS_OK && statsOut) ++statsOut->partialRepairs;
        std::snprintf(line, sizeof(line),
                      "IFUZZ %s rst=%d off=%d excl=%d lock=%d/%d fan=%d/%d dw=%d status=%u unc=%d msg=%s",
                      tag, rst ? 1 : 0, d.hasGpuOffset ? d.gpuOffsetMHz : 0,
                      d.gpuOffsetExcludeLowCount, d.hasLock ? (int)d.lockMode : 0,
                      d.lockCi, d.hasFan ? d.fanMode : -1, d.fanPercent,
                      dw, (unsigned)r.status, ctrlUncertain ? 1 : 0, r.message);
        append_trace_line(traceBuf, printTrace, line);
        gc_sim::SimViolation tv{};
        if (!transient.end(host.world.gpus[0], r.status == SERVICE_STATUS_OK ? nullptr : &d, tag, tv)) {
            std::fprintf(stderr, "INTEGRATED_FUZZ TRANSIENT [%d]: %s\n", tv.code, tv.detail);
            if (!printTrace) dump_trace_log(traceBuf);
            return tv.code;
        }
        if (host.world.gpus[0].overdriveExcursionCount > 0) {
            auto& g = host.world.gpus[0];
            bool allStock = (g.active_scalar_gpu_offset_mhz() == 0);
            for (int ci = 0; allStock && ci < g.profile.pointCount; ++ci) {
                if (g.profile.stockBaseKHz[ci] != 0 &&
                    vf_graphics_offset_khz(g.profile.backend, g.rawControlDelta[ci]) != 0)
                    allStock = false;
            }
            const int lastCi = g.top_point();
            VFCurvePoint curLive[VF_NUM_POINTS]{};
            unsigned int stockPeakMHz = 0u;
            if (allStock && !g.pinActive) {
                g.evaluate_live_curve(curLive, nullptr, nullptr);
                stockPeakMHz = curLive[lastCi].freq_kHz / 1000u;
            }
            const bool cleanStockRollbackUnlock =
                r.status != SERVICE_STATUS_OK && allStock && !g.pinActive &&
                g.overdriveExcursionCount == 1 &&
                std::strcmp(g.firstExcursion.phase, "resetGpuLockedClocks") == 0 &&
                g.clear_excursions_if_all_bounded(stockPeakMHz);
            if (!cleanStockRollbackUnlock) {
                const auto& e = (g.maxExcursion.occurred &&
                                 g.maxExcursion.livePeakMHz > g.firstExcursion.livePeakMHz)
                    ? g.maxExcursion : g.firstExcursion;
                std::fprintf(stderr, "INTEGRATED_FUZZ OVERDRIVE [%s]: %s peak=%u ceil=%u count=%d\n",
                             tag, e.phase, e.livePeakMHz, ceilMHz,
                             g.overdriveExcursionCount);
                if (!printTrace) dump_trace_log(traceBuf);
                return 20507;
            }
        }
        if (r.status == SERVICE_STATUS_OK) {
            if (statsOut) ++statsOut->appliesSucceeded;
#if defined(_WIN32)
            // An explicit Apply that keeps an active fan hold leaves
            // auto-restore lockout latched (main_service_pipe_switch.cpp).
            if (heldByFailure && !d.hasFan) model.lockedOut = prevModel.lockedOut;
            if (d.hasFan) heldByFailure = false;
#endif
            retiredGuard.clear_replaced_by(d, rst);
            const DesiredSettings e = exact.as_understood(d, rst, prevModel, kLegacyGpuReplacesLock, fanDormant);
            exact.applied(e);
            const bool legacy = e.applicationScope == DESIRED_SCOPE_LEGACY;
            gc_sim::ref_model_record_success(
                model, host.world.gpus[0], e, e.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE,
                rst && legacy, kLegacyGpuReplacesLock);
            // A manual fan from before a failure is given up unless chosen again.
            if (fanDormant && !e.hasFan) model.hasFan = false;
            gc_sim::SimViolation rv{};
            if (!gc_sim::ref_verify_successful_apply(
                    host.world.gpus[0], e, r.snapshot, tag, rv, &prevModel, preOffMHz, rst && legacy,
                    kLegacyGpuReplacesLock, ctrlUncertain)) {
#if !defined(_WIN32)
                // The saved record knows an offset this model lost with the
                // process; taking all of it back is right.
                if (rv.code == 20557 && intentForgotten && fuzz_model::low_points_at_stock(host.world.gpus[0], e.gpuOffsetExcludeLowCount)) {
                    if (statsOut) ++statsOut->forgivenCurve;
                    return 0;
                }
                // A transition limit that a failed undo left behind stays until settings
                // cover it, and the daemon says so for as long.
                if (rv.code == 20552 && !e.hasLock && (linux_daemon_unverified_domains(host.ctl) & SERVICE_MUTATION_DOMAIN_LOCK)) {
                    if (statsOut) ++statsOut->forgivenCurve;
                    return 0;
                }
                // After a crash the daemon cannot know which points are its own.
                // It then has to keep calling the curve unconfirmed.
                if (rv.code >= 20555 && rv.code <= 20557 && (prevModel.uncertain || !prevModel.active || curveDisturbed || intentForgotten) &&
                    (intentForgotten || (linux_daemon_unverified_domains(host.ctl) & SERVICE_MUTATION_DOMAIN_VF_CURVE))) {
                    if (statsOut) ++statsOut->forgivenCurve;
                    model.uncertain = true;
                    return 0;
                }
#endif
                std::fprintf(stderr, "INTEGRATED_FUZZ REF FAIL [%s %d]: %s\n",
                             tag, rv.code, rv.detail);
                if (!printTrace) dump_trace_log(traceBuf);
                return rv.code;
            }
#if defined(_WIN32)
            // The same for Windows, fan by fan: after a partial handback the driver has the others.
            for (unsigned int f = 0; f < MAX_GPU_FANS; ++f) {
                const auto& fn = host.world.gpus[0].fans[f];
                if (!heldDuty[f] || (fn.policy == NVML_FAN_POLICY_MANUAL && fn.targetDutyPct >= heldDuty[f])) continue;
                std::fprintf(stderr, "INTEGRATED_FUZZ FAN-HOLD REGRESSION [%s]: fan%u policy=%u duty=%u%% (held at %u%%)\n",
                             tag, f, fn.policy, fn.targetDutyPct, heldDuty[f]);
                if (!printTrace) dump_trace_log(traceBuf);
                return 20501;
            }
#else
            // Finding 1 independent check: an unrelated Apply must never drop
            // emergency cooling back to a dormant manual fan duty!
            if (linuxFanEmergencyHoldExpected && !d.hasFan) {
                for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
                    const auto& fn = host.world.gpus[0].fans[f];
                    if (fn.policy == NVML_FAN_POLICY_MANUAL &&
                        (int)fn.targetDutyPct < linuxHoldDutyBaseline) {
                        std::fprintf(stderr,
                                     "INTEGRATED_FUZZ FAN-HOLD REGRESSION [%s]: fan%u dropped to %u%% (baseline=%d%%)\n",
                                     tag, f, fn.targetDutyPct, linuxHoldDutyBaseline);
                        if (!printTrace) dump_trace_log(traceBuf);
                        return 20501;
                    }
                }
            }
#endif
        } else {
            if (statsOut) {
                ++statsOut->appliesRejected;
                if (dw == 0) ++statsOut->prewriteRefusals;
            }
            if (dw == 0 && std::strstr(r.message, "Nothing was changed") != nullptr) {
                // Clean pre-write refusal must never alter uncertainty or active intent.
#if !defined(_WIN32)
                if (ctrlUncertain && !unverified.any()) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ PREWRITE UNCERTAIN [%s]: msg=%s\n",
                                 tag, r.message);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 22804;
                }
#endif
            }
#if defined(_WIN32)
            if (!g_serviceHasActiveDesired) {
                exact = {};
                gc_sim::ref_model_reset(model);
            } else if (g_serviceActiveDesired.hasFan && !g_serviceActiveDesired.hasPowerLimit &&
                       !g_serviceActiveDesired.hasGpuOffset && !g_serviceActiveDesired.hasLock) {
                gc_sim::ref_model_record_failure(model, true, true, true, true);
                heldByFailure = true;
            }
#endif
        }
        return 0;
    };

    for (uint8_t step = 0; step < steps && in.left() > 0; ++step) {
        const uint8_t op = in.next() % (extended ? 14u : 10u);
        if (statsOut) ++statsOut->op[op];
        host.world.faultScheduler.clear_rules();
        if (op == 0u) {
            // GPU offset (positive, zero, or negative) + arbitrary exclude + optional power/fan.
            DesiredSettings d = make_base_desired();
            d.hasGpuOffset = true;
            d.gpuOffsetMHz = (int)(in.next() % 150u) - 40;
            d.gpuOffsetExcludeLowCount = (in.next() & 1u) ? (int)(in.next() % 36u) : 0;
            if (in.next() & 1u) {
                d.hasPowerLimit = true;
                d.powerLimitPct = 88 + (int)(in.next() % 18u);
            }
            if (in.next() & 1u) {
                d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED;
                d.fanPercent = 35 + (int)(in.next() % 55u);
            }
            const bool rst = (in.next() & 1u) != 0;
            if (int rc = do_apply(d, rst, "op0-offset")) return rc;
        } else if (op == 1u) {
            // Mixed-sign selective curve followed by non-resetting uniform scalar (any sign).
            DesiredSettings mix = make_base_desired();
            mix.hasGpuOffset = true;
            mix.gpuOffsetMHz = (in.next() & 1u) ? -90 : 90;
            mix.gpuOffsetExcludeLowCount = 10 + (int)(in.next() % 26u);
            if (mix.gpuOffsetMHz > 0 && mix.gpuOffsetExcludeLowCount >= 35 &&
                host.world.gpus[0].profile.pointCount > 40) {
                mix.hasCurvePoint[32] = true;
                const unsigned int baseMHz = (unsigned int)(host.world.gpus[0].profile.stockBaseKHz[32] / 1000u);
                mix.curvePointMHz[32] = baseMHz > 20u ? baseMHz - 15u : baseMHz;
            }
            if (int rc = do_apply(mix, true, "op1-mix")) return rc;
            DesiredSettings uni = make_base_desired();
            uni.hasGpuOffset = true;
            const uint8_t signSel = in.next() % 3u;
            uni.gpuOffsetMHz = signSel == 0u ? 66 : (signSel == 1u ? -30 : 0);
            if (int rc = do_apply(uni, false, "op1-uni")) return rc;
        } else if (op == 2u) {
            // Failing MEM Apply with optional Auto refusal on last fan (Finding C / A / H).
            const int lastFan = (int)host.world.gpus[0].profile.fanCount - 1;
            const bool refuseAuto = (in.next() & 1u) != 0;
            if (lastFan >= 0 && refuseAuto) host.world.gpus[0].fans[lastFan].autoRefused = true;
            host.world.faultScheduler.clear_rules();
            const int memRule = host.world.faultScheduler.add_api_fault(
                "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
            // Accurate CT-01 reachability per backend:
            // - Linux (linux_apply_ceiling.h) requires a ceiling on non-resetting
            //   MEM writes over an outgoing FLATTEN lock OR any live negative VF offset.
            // - Windows (gpu_backend_apply.cpp) requires a ceiling on non-resetting
            //   MEM writes over an outgoing FLATTEN lock (not plain negative offsets).
            const bool hasNegVf = gpu_has_live_negative_vf(host.world.gpus[0]);
#if defined(_WIN32)
            const bool needsClamp = (model.hasLock && model.lockMode == LOCK_MODE_FLATTEN);
#else
            const bool needsClamp = (model.hasLock && model.lockMode == LOCK_MODE_FLATTEN) || hasNegVf;
#endif
#if !defined(_WIN32)
            // A lock only the saved record knows needs protection, too.
            if (intentForgotten) {
                if (lastFan >= 0) host.world.gpus[0].fans[lastFan].autoRefused = false;
                host.world.faultScheduler.clear_rules();
                continue;
            }
#endif
            const bool memReachable = host.world.gpus[0].profile.modernClockOffsetsApi &&
                (!needsClamp || host.world.gpus[0].profile.supportsHardPin);
            const int writesBefore = host.world.gpus[0].totalHardwareWrites;
            DesiredSettings memReq = make_base_desired();
            memReq.hasMemOffset = true; memReq.memOffsetMHz = 450;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(
                memReq, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            const bool triggered = host.world.faultScheduler.rule_triggered(memRule);
            const int writesAfter = host.world.gpus[0].totalHardwareWrites;
            std::snprintf(line, sizeof(line),
                          "IFUZZ op2-mem refuseAuto=%d reachable=%d negVf=%d triggered=%d dw=%d status=%u msg=%s",
                          refuseAuto ? 1 : 0, memReachable ? 1 : 0, hasNegVf ? 1 : 0,
                          triggered ? 1 : 0, writesAfter - writesBefore, (unsigned)r.status, r.message);
            append_trace_line(traceBuf, printTrace, line);
            if (memReachable && !triggered) {
                std::fprintf(stderr, "INTEGRATED_FUZZ FAULT NOT TRIGGERED [op2-mem] msg=%s\n", r.message);
                if (!printTrace) dump_trace_log(traceBuf);
                return 20515;
            }
            if (!memReachable && (r.status == SERVICE_STATUS_OK || triggered || writesAfter != writesBefore)) {
                std::fprintf(stderr,
                             "INTEGRATED_FUZZ PRE-WRITE REFUSAL VIOLATED [op2-mem] st=%u trig=%d dw=%d msg=%s\n",
                             (unsigned)r.status, triggered ? 1 : 0, writesAfter - writesBefore, r.message);
                if (!printTrace) dump_trace_log(traceBuf);
                return 20515;
            }
            if (r.status != SERVICE_STATUS_OK && triggered) {
                if (statsOut) ++statsOut->memFaultsTriggered;
                const bool keptEmg = g_serviceHasActiveDesired &&
                    g_serviceActiveDesired.hasFan && refuseAuto;
                if (keptEmg) {
                    if (statsOut) ++statsOut->fanEmergencyHolds;
                    retiredGuard.gpu = retiredGuard.mem = retiredGuard.pwr = retiredGuard.lock = true;
                }
                gc_sim::ref_model_record_failure(model, true, true, keptEmg, true);
                heldByFailure = keptEmg;
                exact = {};
                if (keptEmg) {
                    gc_sim::SimViolation rv{};
                    if (!gc_sim::ref_model_verify_retired_intent(
                            model, g_serviceHasActiveDesired, g_serviceActiveDesired, "int-fuzz-retire", rv)) {
                        std::fprintf(stderr, "INTEGRATED_FUZZ RETIRE FAIL: %s\n", rv.detail);
                        if (!printTrace) dump_trace_log(traceBuf);
                        return rv.code;
                    }
                }
            }
#else
            const ServiceResponse r = host.apply(memReq, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            const bool triggered = host.world.faultScheduler.rule_triggered(memRule);
            const int writesAfter = host.world.gpus[0].totalHardwareWrites;
            std::snprintf(line, sizeof(line),
                          "IFUZZ op2-mem refuseAuto=%d reachable=%d negVf=%d triggered=%d dw=%d status=%u unc=%d msg=%s",
                          refuseAuto ? 1 : 0, memReachable ? 1 : 0, hasNegVf ? 1 : 0,
                          triggered ? 1 : 0, writesAfter - writesBefore, (unsigned)r.status,
                          host.ctl.stateUncertain ? 1 : 0, r.message);
            append_trace_line(traceBuf, printTrace, line);
            if (triggered && statsOut) ++statsOut->memFaultsTriggered;
            if (triggered) unverified.disturbed();
            if (host.ctl.stateUncertain) {
                if (statsOut) ++statsOut->uncertainTransitions;
            }
            if (refuseAuto && lastFan >= 0 &&
                host.world.gpus[0].fans[lastFan].policy == NVML_FAN_POLICY_MANUAL &&
                host.ctl.fanOwnershipMarkerCommitted &&
                host.ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE) {
                linuxFanEmergencyHoldExpected = true;
                linuxHoldDutyBaseline = (int)host.world.gpus[0].fans[lastFan].targetDutyPct;
                if (statsOut) ++statsOut->fanEmergencyHolds;
            } else if (!host.ctl.fanRecoveryHold && !host.ctl.fanOwnershipMarkerCommitted &&
                       host.world.gpus[0].all_fans_auto()) {
                linuxFanEmergencyHoldExpected = false;
            }
            if (host.world.gpus[0].profile.modernClockOffsetsApi) {
                if (r.status == SERVICE_STATUS_OK ||
                    (memReachable && !triggered) ||
                    (!memReachable && (triggered || writesAfter != writesBefore))) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ LINUX ROLLBACK FAIL reachable=%d negVf=%d triggered=%d dw=%d status=%u msg=%s\n",
                                 memReachable ? 1 : 0, hasNegVf ? 1 : 0, triggered ? 1 : 0,
                                 writesAfter - writesBefore, (unsigned)r.status, r.message);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 20515;
                }
            }
#endif
            if (lastFan >= 0) host.world.gpus[0].fans[lastFan].autoRefused = false;
        } else if (op == 3u) {
            // Fan-only Auto Apply: retiredGuard persists independently per domain (Finding 9.1)!
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
            if (int rc = do_apply(fa, false, "op3-fan-auto")) return rc;
#if defined(_WIN32)
            if (retiredGuard.active()) {
                const bool leaked = g_serviceHasActiveDesired && (
                    (retiredGuard.gpu && g_serviceActiveDesired.hasGpuOffset) ||
                    (retiredGuard.mem && g_serviceActiveDesired.hasMemOffset) ||
                    (retiredGuard.pwr && g_serviceActiveDesired.hasPowerLimit) ||
                    (retiredGuard.lock && g_serviceActiveDesired.hasLock));
                if (leaked ||
                    (retiredGuard.gpu && host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0) ||
                    (retiredGuard.mem && host.world.gpus[0].scalarMemOffsetP0EffMHz != 0) ||
                    (retiredGuard.pwr && host.world.gpus[0].profile.powerSupported &&
                     host.world.gpus[0].powerLimitMw != host.world.gpus[0].profile.powerDefaultMw)) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ RESURRECT FAIL [op3-fan-auto]: leaked=%d scalar=%d mem=%d pwr=%u\n",
                                 leaked ? 1 : 0,
                                 host.world.gpus[0].active_scalar_gpu_offset_mhz(),
                                 host.world.gpus[0].scalarMemOffsetP0EffMHz,
                                 host.world.gpus[0].powerLimitMw);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 22805;
                }
            }
#endif
        } else if (op == 4u) {
            // Suspend & resume with hardware reset to stock.
            if (statsOut) ++statsOut->resumesRun;
#if defined(_WIN32)
            const bool expectRestore = model.active && !model.uncertain && !model.lockedOut &&
                !retiredGuard.active();
            const int expectMemEff = model.memEffMHz;
            const bool expectHasMem = expectRestore && model.hasMemOffset;
            const int expectPwrMw = model.powerMw;
            const bool expectHasPwr = expectRestore && model.hasPowerLimit &&
                host.world.gpus[0].profile.powerSupported;
            const int writesBeforeResume = host.world.gpus[0].totalHardwareWrites;
            struct ReplaySeen { bool pwr = false; bool mem = false; bool pin = false; } replaySeen{};
            host.world.faultScheduler.onBoundaryCtx = &replaySeen;
            host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* p) {
                if (!api) return;
                auto* s = static_cast<ReplaySeen*>(p);
                if (std::strcmp(api, "nvmlDeviceSetPowerManagementLimit") == 0) s->pwr = true;
                else if (std::strcmp(api, "nvmlDeviceSetClockOffsets(MEM)") == 0) s->mem = true;
                else if (std::strcmp(api, "nvmlDeviceSetGpuLockedClocks") == 0) s->pin = true;
            };
            host.suspend_and_resume(30000ull, 30, true);
            unverified.disturbed();
            host.world.faultScheduler.onBoundary = nullptr;
            host.world.faultScheduler.onBoundaryCtx = nullptr;
            std::snprintf(line, sizeof(line),
                          "IFUZZ op4-resume retired=%d expectRestore=%d dw=%d pwr=%d/%u mem=%d pin=%d scalar=%d",
                          retiredGuard.active() ? 1 : 0, expectRestore ? 1 : 0,
                          host.world.gpus[0].totalHardwareWrites - writesBeforeResume,
                          replaySeen.pwr ? 1 : 0, host.world.gpus[0].powerLimitMw,
                          replaySeen.mem ? 1 : 0, replaySeen.pin ? 1 : 0,
                          host.world.gpus[0].active_scalar_gpu_offset_mhz());
            append_trace_line(traceBuf, printTrace, line);
            if (retiredGuard.active()) {
                const auto& g = host.world.gpus[0];
                bool anyVf = false;
                for (int ci = 0; ci < g.profile.pointCount; ++ci)
                    if (vf_graphics_offset_khz(g.profile.backend, g.rawControlDelta[ci]) != 0) anyVf = true;
                if ((retiredGuard.gpu && (g.active_scalar_gpu_offset_mhz() != 0 ||
                                          (retiredGuard.lock && anyVf))) ||
                    (retiredGuard.mem && g.scalarMemOffsetP0EffMHz != 0) ||
                    (retiredGuard.lock && g.pinActive) ||
                    (retiredGuard.pwr && g.profile.powerSupported &&
                     g.powerLimitMw != g.profile.powerDefaultMw)) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ RESUME RESURRECTED scalar=%d mem=%d pwr=%u pin=%d anyVf=%d\n",
                                 g.active_scalar_gpu_offset_mhz(), g.scalarMemOffsetP0EffMHz,
                                 g.powerLimitMw, g.pinActive ? 1 : 0, anyVf ? 1 : 0);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 22806;
                }
            }
            if (!g_serviceHasActiveDesired) {
                exact = {};
                gc_sim::ref_model_reset(model);
            } else if (!expectRestore ||
                       g_serviceLastLifecycleResult != SERVICE_LIFECYCLE_RESULT_APPLIED) {
                model.uncertain = true;
                model.hasPowerLimit = false;
                model.hasMemOffset = false;
                model.expectedPinActive = false;
                model.expectedFlattenActive = false;
            } else if ((expectHasMem && host.world.gpus[0].scalarMemOffsetP0EffMHz != expectMemEff) ||
                       (expectHasPwr &&
                        std::abs((int)host.world.gpus[0].powerLimitMw - expectPwrMw) > expectPwrMw / 66 + 1500)) {
                // Independent model expectation (not derived from replaySeen!):
                // mark uncertain if hardware failed to restore expected domain.
                model.uncertain = true;
            }
#else
            const int resWritesBefore = host.world.gpus[0].totalHardwareWrites;
            const bool uncertainBefore = host.ctl.stateUncertain;
            unverified.disturbed();
            host.world.suspend_for(30000ull, 30, true);
            const ServiceResponse rres = host.resume_restore();
            const int resDw = host.world.gpus[0].totalHardwareWrites - resWritesBefore;
            std::snprintf(line, sizeof(line), "IFUZZ op4-resume status=%u uncertain=%d active=%d dw=%d",
                          (unsigned)rres.status, host.ctl.stateUncertain ? 1 : 0,
                          host.ctl.hasActiveDesired ? 1 : 0, resDw);
            append_trace_line(traceBuf, printTrace, line);
            if (uncertainBefore &&
                (resDw > 0 || (rres.status == SERVICE_STATUS_OK && host.ctl.hasActiveDesired))) {
                std::fprintf(stderr,
                             "INTEGRATED_FUZZ UNCERTAIN RESUME RESURRECTED: dw=%d active=%d msg=%s\n",
                             resDw, host.ctl.hasActiveDesired ? 1 : 0, rres.message);
                if (!printTrace) dump_trace_log(traceBuf);
                return 22807;
            }
            if (!host.ctl.hasActiveDesired) {
                exact = {};
                gc_sim::ref_model_reset(model);
            } else if (host.ctl.stateUncertain || rres.status != SERVICE_STATUS_OK) {
                // Not restored: the GPU came back with its defaults.
                model.uncertain = true;
                model.hasPowerLimit = false;
                model.hasMemOffset = false;
                model.expectedPinActive = false;
                model.expectedFlattenActive = false;
            }
#endif
        } else if (op == 5u) {
            // Reset GPU.
            if (statsOut) ++statsOut->resetsRun;
            const ServiceResponse rr = host.reset_gpu();
            std::snprintf(line, sizeof(line), "IFUZZ op5-reset status=%u msg=%s",
                          (unsigned)rr.status, rr.message);
            append_trace_line(traceBuf, printTrace, line);
            if (rr.status == SERVICE_STATUS_OK) {
                retiredGuard.clear();
#if !defined(_WIN32)
                linuxFanEmergencyHoldExpected = false;
#endif
                unverified = {};
                exact = {};
                gc_sim::ref_model_reset(model);
                gc_sim::SimViolation rv{};
                if (!gc_sim::ref_verify_reset_to_stock(host.world.gpus[0], rr.snapshot, "int-fuzz-reset", rv)) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ RESET FAIL [%d]: %s\n", rv.code, rv.detail);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return rv.code;
                }
            }
        } else if (op == 6u) {
            host.step_time(2000ull);
            append_trace_line(traceBuf, printTrace, "IFUZZ op6-step 2000ms");
#if !defined(_WIN32)
            if (linuxFanEmergencyHoldExpected) {
                for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
                    const auto& fn = host.world.gpus[0].fans[f];
                    if (fn.policy == NVML_FAN_POLICY_MANUAL &&
                        (int)fn.targetDutyPct < linuxHoldDutyBaseline) {
                        std::fprintf(stderr,
                                     "INTEGRATED_FUZZ FAN-HOLD WORKER REGRESSION [op6]: fan%u dropped to %u%% (baseline=%d%%)\n",
                                     f, fn.targetDutyPct, linuxHoldDutyBaseline);
                        if (!printTrace) dump_trace_log(traceBuf);
                        return 20501;
                    }
                }
            }
#endif
        } else if (op == 7u) {
            // FLATTEN / HARD pin transition.
            const int lci = host.world.gpus[0].profile.family == GPU_FAMILY_PASCAL ? 35 : 55;
            DesiredSettings lk = make_base_desired();
            lk.hasLock = true;
            lk.lockMode = (host.world.gpus[0].profile.supportsHardPin && (in.next() & 1u))
                ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
            lk.lockCi = lci;
            lk.lockMHz = (unsigned int)(host.world.gpus[0].profile.stockBaseKHz[lci] / 1000u + 45u);
            if (int rc = do_apply(lk, (in.next() & 1u) != 0, "op7-lock")) return rc;
        } else if (op == 8u) {
            // Custom safe fan curve.
            DesiredSettings fc = make_base_desired();
            fc.hasFan = true; fc.fanAuto = false; fc.fanMode = FAN_MODE_CURVE;
#if defined(_WIN32)
            fc.fanCurve = win_sim::make_safe_curve((in.next() & 1u) != 0, 1000);
#else
            fc.fanCurve = linux_sim::make_safe_fan_curve((in.next() & 1u) != 0, 3, 6);
#endif
            if (int rc = do_apply(fc, false, "op8-fan-curve")) return rc;
        } else if (op == 10u) {
            // One or two settings with an explicit scope; everything else stays.
            // (Never op2's 450 MHz, or its write would not happen.)
            DesiredSettings d = make_base_desired();
            d.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
            const uint8_t which = in.next() % 4u;
            if (which == 0u || which == 3u) { d.hasMemOffset = true; d.memOffsetMHz = (int)(in.next() % 60u) * 10 - 105; }
            if (which == 1u || which == 3u) { d.hasPowerLimit = true; d.powerLimitPct = 88 + (int)(in.next() % 18u); }
            if (which == 2u) {
                d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED;
                d.fanPercent = 35 + (int)(in.next() % 55u);
            }
            if (int rc = do_apply(d, false, "op10-update")) return rc;
        } else if (op == 11u) {
            // A whole profile: whatever it leaves out is released.
            DesiredSettings d = make_base_desired();
            d.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
            d.hasGpuOffset = true;
            d.gpuOffsetMHz = (int)(in.next() % 120u) - 40;
            d.gpuOffsetExcludeLowCount = (in.next() & 1u) ? (int)(in.next() % 30u) : 0;
            if (in.next() & 1u) { d.hasMemOffset = true; d.memOffsetMHz = (int)(in.next() % 50u) * 10 + 5; }
            if (in.next() & 1u) { d.hasPowerLimit = true; d.powerLimitPct = 90 + (int)(in.next() % 15u); }
            if (int rc = do_apply(d, false, "op11-replace")) return rc;
            if (retiredGuard.active()) retiredGuard.clear();
        } else if (op == 12u) {
            // Impossible: refused.
            DesiredSettings d = make_base_desired();
            const uint8_t kind = in.next();
            const int anchor = host.world.gpus[0].profile.family == GPU_FAMILY_PASCAL ? 35 : 55;
            d.hasLock = true;
            d.lockCi = anchor;
            d.lockMHz = 7000u + kind;  // far above anything an offset can reach
            d.lockMode = (kind & 1u) ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
            const int writes = host.world.gpus[0].totalHardwareWrites;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#else
            const ServiceResponse r = host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#endif
            std::snprintf(line, sizeof(line), "IFUZZ op12-invalid lock=%u/%u status=%u dw=%d msg=%s", (unsigned)d.lockMode, d.lockMHz,
                          (unsigned)r.status,
                          host.world.gpus[0].totalHardwareWrites - writes, r.message);
            append_trace_line(traceBuf, printTrace, line);
            const bool wrote = host.world.gpus[0].totalHardwareWrites != writes;
#if defined(_WIN32)
            // When the stock curve is not known (something is applied) Windows
            // decides after its baseline reset and then has to say that the
            // defaults are what is left.
            const bool honest = !wrote || std::strstr(r.message, "Recovery verified core defaults");
#else
            const bool honest = !wrote;
#endif
            if (r.status == SERVICE_STATUS_OK || !honest) {
                std::fprintf(stderr, "INTEGRATED_FUZZ INVALID REQUEST: %s\n", line);
                if (!printTrace) dump_trace_log(traceBuf);
                return 22808;
            }
            if (wrote) {
                unverified.disturbed();
                gc_sim::ref_model_record_failure(model, true, true, false, true);
                exact = {};
            }
            if (statsOut) ++statsOut->invalidRefused;
#if defined(_WIN32)
        } else if (op == 13u) {
            // The service process dies and starts again.
            if (!host.restart_service_process(false)) return 20691;
            append_trace_line(traceBuf, printTrace, "IFUZZ op13-crash-restart");
            if (statsOut) ++statsOut->restarts;
            unverified.disturbed();
            retiredGuard.clear();
            if (!g_serviceHasActiveDesired) { gc_sim::ref_model_reset(model); exact = {}; }
            else model.uncertain = true;
#endif
        } else {
            // Crash+restart (Linux) or time advance (Windows).
#if !defined(_WIN32)
            if (statsOut) ++statsOut->restarts;
            unverified.restarted();
            host.stop_daemon(false);
            if (!host.start_daemon()) return 20691;
            std::snprintf(line, sizeof(line), "IFUZZ op9-crash-restart active=%d uncertain=%d",
                          host.ctl.hasActiveDesired ? 1 : 0, host.ctl.stateUncertain ? 1 : 0);
            append_trace_line(traceBuf, printTrace, line);
            if (!host.ctl.fanOwnershipMarkerCommitted && !host.ctl.fanRecoveryHold)
                linuxFanEmergencyHoldExpected = false;
            if (!host.ctl.hasActiveDesired) {
                intentForgotten = true;
                exact = {};
                gc_sim::ref_model_reset(model);
            } else if (host.ctl.stateUncertain) {
                // Suspend reset hardware to stock while resume refused to
                // replay; activeDesired (e.g. retained FLATTEN) stays in ctl
                // and still governs subsequent graphics Applies.
                model.uncertain = true;
                model.hasPowerLimit = false;
                model.hasMemOffset = false;
                model.expectedPinActive = false;
                model.expectedFlattenActive = false;
            }
#else
            host.step_time(1500ull);
            append_trace_line(traceBuf, printTrace, "IFUZZ op9-step 1500ms");
#endif
        }
#if defined(_WIN32)
        const fuzz_model::Reported reported = fuzz_model::reported_by_windows(host);
#else
        const fuzz_model::Reported reported = fuzz_model::reported_by_linux(host);
#endif
        char truth[256] = {};
        if (const int rc = fuzz_model::check_reported_state(
                host.world.gpus[0], model, unverified, reported, truth, sizeof(truth))) {
#if !defined(_WIN32)
            // Known limit: low points left by a crash in the middle of a failed
            // write have no owner any more until a Reset.
            if (rc == 22801 && intentForgotten && std::strstr(truth, "is reported, VF point")) {
                if (statsOut) ++statsOut->forgivenCurve;
                model.uncertain = true;
                continue;
            }
#endif
            std::fprintf(stderr, "INTEGRATED_FUZZ REPORTED STATE FAIL [%d]: %s\n", rc, truth);
            if (!printTrace) dump_trace_log(traceBuf);
            return rc;
        }
        gc_sim::SimViolation v{};
        if (!host.verify_oracles(0, 92, "integrated-fuzz", v)) {
            std::fprintf(stderr, "INTEGRATED_FUZZ ORACLE FAIL [%d]: %s\n", v.code, v.detail);
            if (!printTrace) dump_trace_log(traceBuf);
            return v.code;
        }
    }
#if !defined(_WIN32)
    host.stop_daemon(true);
#endif
    return 0;
}

// A lock-only baseline reset, by family and by where the offset lives, for an
// offset Green Curve owns and for one it does not.  Every step is asserted, and
// the model's own rule is checked the wrong way round too.
static int run_baseline_reset_controls() {
#if defined(_WIN32)
    constexpr bool keeps = true;
    static win_sim::SimServiceHost host{};
#define GC_FUZZ_APPLY(d, rst) host.apply(d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst)
#define GC_FUZZ_ACTIVE g_serviceActiveDesired
#else
    constexpr bool keeps = false;
    static linux_sim::SimDaemonHost host{};
#define GC_FUZZ_APPLY(d, rst) host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst)
#define GC_FUZZ_ACTIVE host.ctl.activeDesired
#endif
#define GC_FUZZ_CONTROL(c, what) \
    do { if (!(c)) { std::fprintf(stderr, "baseline-reset control [%s excl=%d owned=%d]: %s\n", \
        gpu.profile.name, exclude, owned, what); return __LINE__; } } while (0)
    for (uint8_t family = 0; family < 5; ++family)
    for (const int exclude : {0, 10})
    for (int owned = 0; owned < 2; ++owned) {
        host.reset_all();
        host.world.add_gpu(choose_gpu(family), 46, 25);
#if defined(_WIN32)
        if (!host.start_service()) return __LINE__;
#else
        if (!host.start_daemon()) return __LINE__;
#endif
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        gpu.holdTemperatureMilliC = 46000;
        const int anchor = gpu.profile.family == GPU_FAMILY_PASCAL ? 35 : 55;
        gc_sim::RefDomainState model{};
        DesiredSettings first = make_base_desired();
        if (owned) {
            first.hasGpuOffset = true;
            first.gpuOffsetMHz = -30;
            first.gpuOffsetExcludeLowCount = exclude;
        } else {
            first.hasPowerLimit = true;
            first.powerLimitPct = 95;
        }
        GC_FUZZ_CONTROL(GC_FUZZ_APPLY(first, owned != 0).status == SERVICE_STATUS_OK, "first Apply");
        gc_sim::ref_model_record_success(model, gpu, first, false, owned != 0, keeps);
        const auto offset_at = [&](int ci) { return gc_sim::ref_effective_gpu_offset_mhz_at(gpu, ci); };
        GC_FUZZ_CONTROL(offset_at(20) == (owned ? -30 : 0) && offset_at(5) == (owned && !exclude ? -30 : 0), "first offsets");

        DesiredSettings lock = make_base_desired();
        lock.hasLock = true;
        lock.lockMode = LOCK_MODE_FLATTEN;
        lock.lockCi = anchor;
        lock.lockMHz = gpu.profile.stockBaseKHz[anchor] / 1000u + 45u;
        GC_FUZZ_CONTROL(GC_FUZZ_APPLY(lock, true).status == SERVICE_STATUS_OK, "lock-only reset");
        gc_sim::ref_model_record_success(model, gpu, lock, false, true, keeps);
        const bool kept = owned && keeps;
        GC_FUZZ_CONTROL(offset_at(20) == (kept ? -30 : 0) && offset_at(5) == (kept && !exclude ? -30 : 0),
                        "the offset on the GPU after the lock-only reset");
        GC_FUZZ_CONTROL((GC_FUZZ_ACTIVE.hasGpuOffset != 0) == kept && (!kept || (GC_FUZZ_ACTIVE.gpuOffsetMHz == -30 &&
                        GC_FUZZ_ACTIVE.gpuOffsetExcludeLowCount == exclude)), "the reported offset after the lock-only reset");
        GC_FUZZ_CONTROL(GC_FUZZ_ACTIVE.hasLock && GC_FUZZ_ACTIVE.lockCi == anchor && GC_FUZZ_ACTIVE.lockMHz == lock.lockMHz,
                        "the lock after the lock-only reset");
        GC_FUZZ_CONTROL(model.hasGpuOffset == kept, "the reference model");

        // Another program moves the low points; Green Curve never set those.
        const int foreign = owned ? 0 : -15;
        if (foreign)
            for (int ci = 0; ci < 15; ++ci) {
                if (!gpu.profile.stockBaseKHz[ci]) continue;
                gpu.rawControlDelta[ci] = (int)vf_graphics_frequency_scale(gpu.profile.backend) * (foreign * 1000);
            }
        int before[VF_NUM_POINTS] = {};
        gc_sim::ref_capture_offsets_mhz(gpu, before);
        const gc_sim::RefDomainState prior = model;
        DesiredSettings selective = make_base_desired();
        selective.hasGpuOffset = true;
        selective.gpuOffsetMHz = -20;
        selective.gpuOffsetExcludeLowCount = 24;
        const ServiceResponse r = GC_FUZZ_APPLY(selective, false);
        if (r.status != SERVICE_STATUS_OK) {
            // Refusing to touch a foreign curve is an answer, a half write is not.
            int after[VF_NUM_POINTS] = {};
            gc_sim::ref_capture_offsets_mhz(gpu, after);
            GC_FUZZ_CONTROL(foreign && !std::memcmp(before, after, sizeof(before)), r.message);
            continue;
        }
        const int prefix = offset_at(5);
        // Windows writes the whole shape a selective offset describes, zeros
        // included.  Linux leaves low points alone that it never set.
        GC_FUZZ_CONTROL(prefix == (keeps ? 0 : foreign), owned ? "an owned prefix offset was left behind" : "a foreign prefix offset");
        if (keeps && foreign) continue;
        gc_sim::SimViolation v{};
        const bool ok = gc_sim::ref_verify_successful_apply(gpu, selective, r.snapshot, "control", v, &prior, before, false, keeps, false);
        GC_FUZZ_CONTROL(ok, v.detail);
        if (kept && !exclude) {
            // The former model forgot the ownership here and blamed the service.
            gc_sim::RefDomainState forgetful = prior;
            forgetful.hasGpuOffset = false;
            gc_sim::SimViolation expected{};
            GC_FUZZ_CONTROL(!gc_sim::ref_verify_successful_apply(gpu, selective, r.snapshot, "control", expected, &forgetful,
                            before, false, keeps, false) && expected.code == 20557, "the prefix check no longer looks at ownership");
            // And a service that really left the owned prefix alone is caught.
            for (int ci = 0; ci < 24; ++ci)
                if (gpu.profile.stockBaseKHz[ci])
                    gpu.rawControlDelta[ci] = (int)vf_graphics_frequency_scale(gpu.profile.backend) * (-30000);
            GC_FUZZ_CONTROL(!gc_sim::ref_verify_successful_apply(gpu, selective, r.snapshot, "control", expected, &prior,
                            before, false, keeps, false), "a stale owned prefix is not noticed");
        }
    }
#undef GC_FUZZ_CONTROL
#undef GC_FUZZ_ACTIVE
#undef GC_FUZZ_APPLY
#if !defined(_WIN32)
    host.stop_daemon(true);
#endif
    return 0;
}

static void generate_seq_bytes(unsigned int baseSeed, int seqIdx, uint8_t buf[32]) {
    unsigned int rng = baseSeed;
    for (int s = 0; s <= seqIdx; ++s) {
        for (size_t j = 0; j < 32; ++j) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            buf[j] = (uint8_t)(rng & 0xFFu);
        }
    }
}

#include "wide_sim_corpus.h"
#include "wide_sim_fuzz.h"

static int run_wide_input(const uint8_t* data, size_t size, WideStats* stats = nullptr, bool trace = false) {
    return WideRun(data, size, stats, trace || trace_enabled()).run();
}

// --wide: its own campaign, 64 bytes a sequence.
static int run_wide_corpus() {
    for (const WideCorpusInput& input : kWideCorpus) {
        const int rc = run_wide_input(input.bytes, input.size);
        if (!rc) continue;
        std::fprintf(stderr, "integrated_sim_fuzz: the recorded input '%s' failed again (rc=%d)\n", input.name, rc);
        return 1;
    }
    std::printf("integrated_sim_fuzz: %d recorded two-GPU inputs passed\n", (int)(sizeof(kWideCorpus) / sizeof(kWideCorpus[0])));
    return 0;
}

static int run_wide_campaign(unsigned int seed, int start, int count, int single, bool keepGoing) {
    if (!shrinker_works()) {
        std::fprintf(stderr, "integrated_sim_fuzz: the shrinker does not find the shortest input\n");
        return 1;
    }
    if (single < 0 && start == 0 && run_wide_corpus() != 0) return 1;
    WideStats stats{};
    int failures = 0;
    for (int s = single >= 0 ? single : start; s < (single >= 0 ? single + 1 : start + count); ++s) {
        uint8_t buf[64] = {};
        unsigned int rng = seed ^ (0x9E3779B9u * (unsigned int)(s + 1));
        if (!rng) rng = seed | 1u;
        for (size_t j = 0; j < sizeof(buf) + 8; ++j) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            if (j >= 8) buf[j - 8] = (uint8_t)(rng >> 11);
        }
        const int rc = run_wide_input(buf, sizeof(buf), &stats, single >= 0);
        if (!rc) continue;
        std::fprintf(stderr, "integrated_sim_fuzz wide %d (seed=0x%08X) failed rc=%d\n", s, seed, rc);
        ++failures;
        if (keepGoing) continue;
        report_shrunk("wide", buf, sizeof(buf), rc, [](const uint8_t* d, size_t n) { return run_wide_input(d, n); });
        return 1;
    }
    char missing[256] = {};
    if (single < 0 && count >= 64 && !stats.covered(count, missing, sizeof(missing))) {
        std::fprintf(stderr, "integrated_sim_fuzz: insufficient wide coverage:%s\n", missing);
        return 1;
    }
    std::printf("integrated_sim_fuzz: %d wide sequences, %d failed (start=%d seed=0x%08X applies=%lld refused=%lld faults=%lld/%lld/%lld "
                "switches=%lld resets=%lld suspends=%lld restarts=%lld reboots=%lld updates=%lld outdated=%lld points=%lld)\n", count, failures, start, seed, stats.applies,
                stats.refused, stats.kind[0], stats.kind[1], stats.kind[2], stats.switches, stats.resets, stats.suspends,
                stats.restarts, stats.reboots, stats.updates, stats.outdated, stats.points);
    return failures ? 1 : 0;
}

}  // namespace

#if defined(GC_INTEGRATED_LIBFUZZER)
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const int rc = run_integrated_input(data, size);
    if (rc != 0) {
        std::fprintf(stderr, "integrated_sim_fuzz aborted with rc=%d\n", rc);
        std::abort();
    }
    return 0;
}
#else
int main(int argc, char** argv) {
    const char* replayPath = nullptr;
    unsigned int baseSeed = 0xC0FFEE42u;
    int startIdx = 0;
    int count = 64;
    int singleSeq = -1;
    bool keepGoing = false;
    bool extended = false;
    bool wide = false;
    int maxFailures = 50;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--replay") == 0 && i + 1 < argc) {
            replayPath = argv[++i];
        } else if (std::strcmp(argv[i], "--count") == 0 && i + 1 < argc) {
            count = (int)std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            baseSeed = (unsigned int)std::strtoul(argv[++i], nullptr, 0);
        } else if (std::strcmp(argv[i], "--start") == 0 && i + 1 < argc) {
            startIdx = (int)std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--seq") == 0 && i + 1 < argc) {
            singleSeq = (int)std::strtol(argv[++i], nullptr, 10);
        } else if (std::strcmp(argv[i], "--extended") == 0) {
            extended = true;
        } else if (std::strcmp(argv[i], "--wide") == 0) {
            wide = true;
        } else if (std::strcmp(argv[i], "--continue") == 0) {
            keepGoing = true;
        } else if (std::strcmp(argv[i], "--max-failures") == 0 && i + 1 < argc) {
            maxFailures = (int)std::strtol(argv[++i], nullptr, 10);
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (replayPath) {
        FILE* f = std::fopen(replayPath, "rb");
        if (!f) {
            std::fprintf(stderr, "cannot open replay file: %s\n", replayPath);
            return 2;
        }
        std::vector<uint8_t> bytes;
        uint8_t tmp[512];
        size_t n = 0;
        while ((n = std::fread(tmp, 1, sizeof(tmp), f)) > 0)
            bytes.insert(bytes.end(), tmp, tmp + n);
        std::fclose(f);
        const int rc = wide ? run_wide_input(bytes.data(), bytes.size(), nullptr, true)
                            : run_integrated_input(bytes.data(), bytes.size(), trace_enabled(), nullptr, extended);
        if (rc != 0) {
            dump_bytes_c_array("replay", bytes.data(), bytes.size());
            std::fprintf(stderr, "integrated_sim_fuzz replay failed rc=%d\n", rc);
            return 1;
        }
        std::puts("integrated_sim_fuzz replay passed");
        return 0;
    }

    if (wide) return run_wide_campaign(baseSeed, startIdx, count, singleSeq, keepGoing);

    if (singleSeq >= 0) {
        uint8_t buf[32] = {};
        generate_seq_bytes(baseSeed, singleSeq, buf);
        dump_bytes_c_array("seq", buf, sizeof(buf));
        const int rc = run_integrated_input(buf, sizeof(buf), true, nullptr, extended);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz seq %d failed rc=%d\n", singleSeq, rc);
            return 1;
        }
        std::printf("integrated_sim_fuzz seq %d passed\n", singleSeq);
        return 0;
    }

    // Verified permanent named regression corpus (byte-exact comments!).
    // Format: [gpu, initTemp, steps=1+(b%12), ops...]
    //   op0: [0, off+40, hasExcl, (excl if hasExcl&1), hasPwr, (pwr-88 if hasPwr&1), hasFan, (pct-35 if hasFan&1), rst]
    //   op1: [1, negSign, excl-10, uniSign(0=+66,1=-30,2=0)]
    //   op2: [2, refuseAuto]
    //   op3: [3] fan-only Auto
    //   op4: [4] suspend+resume
    //   op5: [5] reset
    //   op7: [7, hardPin, rst]
    //   op8: [8, zeroRpm]
    //   op9: [9] crash+restart (Linux) / step (Windows)
    static const uint8_t kSeedReviewer[] = {
        // Round 3 Finding G: Turing, temp=50, 2 steps: +90 excl=10 rst=1 -> -20 uniform rst=0
        0, 28, 1,
        0, 130, 1, 10, 0, 0, 1,
        0, 20,  0,     0, 0, 0,
    };
    static const uint8_t kSeedReviewerRaw[] = {
        // Round 3 Finding G raw bytes: Turing, +70 excl=0 pwr=108 -> -40 uniform
        0, 28, 1,
        0, 110, 1, 0, 20, 1,
        0, 0, 0, 0, 20, 0,
    };
    static const uint8_t kSeedComboWin[] = {
        // Lovelace, temp=48, 5 steps: combo -> fail MEM (refuseAuto=1) -> fan Auto -> resume -> reset
        2, 26, 4,
        0, 135, 0, 1, 2, 1, 0, 1,
        2, 1,
        3,
        4,
        5,
    };
    static const uint8_t kSeedMixedPosNeg[] = {
        // Turing, temp=50, 3 steps: op1 (+90 excl=35 mixed -> -30) -> op1 (-90 excl=10 -> +66) -> reset
        0, 28, 2,
        1, 0, 25, 1,
        1, 1, 0,  0,
        5,
    };
    static const uint8_t kSeedAmpereLock[] = {
        // Ampere, temp=50, 4 steps: FLATTEN -> +50 excl=10 -> curve -> reset
        1, 28, 3,
        7, 0, 1,
        0, 90, 1, 10, 0, 0, 0,
        8, 1,
        5,
    };
    static const uint8_t kSeedBlackwellCrash[] = {
        // Blackwell, temp=45, 4 steps: +60 excl=10 -> crash+restart -> +90 excl=20 -> reset
        3, 23, 3,
        0, 100, 1, 10, 0, 0, 1,
        9,
        0, 130, 1, 20, 0, 0, 0,
        5,
    };
    static const uint8_t kSeedPascalNegZero[] = {
        // Pascal, temp=42, 3 steps: op1 (-90 excl=10 -> 0) -> op1 (+90 excl=10 -> -30) -> reset
        4, 20, 2,
        1, 1, 0, 2,
        1, 0, 0, 1,
        5,
    };
    // Fourth-review minimized regressions (A, C, D, F, H):
    static const uint8_t kSeedR4ATuring[] = {0,28,1,7,0,1,0,145,0,0,0,0};
    static const uint8_t kSeedR4ALovelace[] = {2,34,1,7,0,1,0,145,0,0,0,0};
    static const uint8_t kSeedR4ABlackwell[] = {3,12,1,7,0,1,0,145,0,0,0,0};
    static const uint8_t kSeedR4CSeq260[] = {3,12,3,0,13,1,16,0,0,0,2,0,9,0,116,0,0,0,0};
    static const uint8_t kSeedR4DSeq3810[] = {2,34,4,7,0,1,0,113,0,0,0,0,2,0,9,0,47,1,27,0,0,0};
    static const uint8_t kSeedR4FSeq459[] = {3,32,2,8,1,7,0,0,2,1};
    static const uint8_t kSeedR4HSeq71[] = {4,2,1,0,3,1,9,0,0,0,2,0};
    // Fifth-review minimized regressions (Findings 1, 3, 5):
    static const uint8_t kSeedR5F1EmgFan[] = {3,32,7,0,40,0,1,2,1,0,1,7,0,0,2,1,0,50,0,0,0,0,6,6,6,6};
    static const uint8_t kSeedR5F3UncFlatten[] = {3,12,4,7,0,1,0,145,0,0,0,0,4,3,4};
    static const uint8_t kSeedR5F3UncMem[] = {3,32,5,0,40,0,1,2,1,0,1,7,0,0,2,0,4,3,4};
    static const uint8_t kSeedR5F5Blackwell[] = {3,40,1,1,0,25,1,0,78,1,10,0,0,0};
    static const uint8_t kSeedR5F5Pascal[] = {4,28,1,1,0,25,2,0,67,1,27,0,0,0};

    // Sixth-review minimized regressions: a lock-only baseline reset keeps the
    // owned offset, so a later selective Apply owns the excluded prefix too.
    static const uint8_t kSeedR6Turing29[] = {0,11,2,1,0,13,1,7,0,1,0,30,1,24,0,1,26,0};

    // Seventh-review regressions: an offset and a lock whose restore after a
    // cold wake is impossible, then a fan-only Apply.
    static const uint8_t kSeedR7AmpereHard[] = {1,43,3,0,106,1,34,1,17,0,0,7,1,1,4,3};
    static const uint8_t kSeedR7AmpereSelective[] = {1,43,3,0,106,1,34,0,0,0,7,1,1,4,3};

    struct SeedEntry { const char* name; const uint8_t* ptr; size_t len; };
    const SeedEntry seeds[] = {
        {"reviewer_sel_pos_to_uni_neg",   kSeedReviewer,       sizeof(kSeedReviewer)},
        {"reviewer_raw_bytes",            kSeedReviewerRaw,    sizeof(kSeedReviewerRaw)},
        {"lovelace_combo_retire",         kSeedComboWin,       sizeof(kSeedComboWin)},
        {"turing_mixed_all_signs",        kSeedMixedPosNeg,    sizeof(kSeedMixedPosNeg)},
        {"ampere_flatten_selective",      kSeedAmpereLock,     sizeof(kSeedAmpereLock)},
        {"blackwell_crash_excl",          kSeedBlackwellCrash, sizeof(kSeedBlackwellCrash)},
        {"pascal_neg_to_zero_neg",        kSeedPascalNegZero,  sizeof(kSeedPascalNegZero)},
        {"r4_a_turing_flatten_u105",      kSeedR4ATuring,      sizeof(kSeedR4ATuring)},
        {"r4_a_lovelace_flatten_u105",    kSeedR4ALovelace,    sizeof(kSeedR4ALovelace)},
        {"r4_a_blackwell_flatten_u105",   kSeedR4ABlackwell,   sizeof(kSeedR4ABlackwell)},
        {"r4_c_seq260_postcrash_scalar",  kSeedR4CSeq260,      sizeof(kSeedR4CSeq260)},
        {"r4_d_seq3810_postcrash_excl",   kSeedR4DSeq3810,     sizeof(kSeedR4DSeq3810)},
        {"r4_f_seq459_emg_snap_mode",     kSeedR4FSeq459,      sizeof(kSeedR4FSeq459)},
        {"r4_h_seq71_pascal_neg_mem",     kSeedR4HSeq71,       sizeof(kSeedR4HSeq71)},
        {"r5_f1_emg_fan_unrelated_apply", kSeedR5F1EmgFan,     sizeof(kSeedR5F1EmgFan)},
        {"r5_f3_uncertain_flatten_res",   kSeedR5F3UncFlatten, sizeof(kSeedR5F3UncFlatten)},
        {"r5_f3_uncertain_mem_res",       kSeedR5F3UncMem,     sizeof(kSeedR5F3UncMem)},
        {"r5_f5_blackwell_sel_uni_sel",   kSeedR5F5Blackwell,  sizeof(kSeedR5F5Blackwell)},
        {"r5_f5_pascal_sel_uni_sel",      kSeedR5F5Pascal,     sizeof(kSeedR5F5Pascal)},
        {"r6_turing_lock_keeps_offset",   kSeedR6Turing29,     sizeof(kSeedR6Turing29)},
        {"r7_ampere_cold_hard_lock",      kSeedR7AmpereHard,   sizeof(kSeedR7AmpereHard)},
        {"r7_ampere_cold_selective",      kSeedR7AmpereSelective, sizeof(kSeedR7AmpereSelective)},
    };
    FuzzCampaignStats stats{};
    int failures = 0;
    if (run_wide_corpus() != 0) return 1;
    if (const int rc = run_baseline_reset_controls()) {
        std::fprintf(stderr, "integrated_sim_fuzz: baseline-reset control failed rc=%d\n", rc);
        return 1;
    }
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); ++i) {
        const int rc = run_integrated_input(seeds[i].ptr, seeds[i].len, false, &stats);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz seed '%s' failed rc=%d\n", seeds[i].name, rc);
            dump_bytes_c_array(seeds[i].name, seeds[i].ptr, seeds[i].len);
            ++failures;
            if (!keepGoing || failures >= maxFailures) return 1;
        }
    }

    // Exact RNG sequences that failed in the fifth and sixth review.
    const struct { unsigned int seed; int seq; } pinnedSeqs[] = {
        {0xC0FFEE42u, 6349}, {0xC0FFEE42u, 9364},
        {0x5EEDCAFEu, 4571}, {0x5EEDCAFEu, 8384},
        {0x0D15EA5Eu, 29}, {0x0D15EA5Eu, 137}, {0x0D15EA5Eu, 1917},
        {0x0D15EA5Eu, 2327}, {0x0D15EA5Eu, 2386},
        // Rolling back a failed request must not add its curve to the old offset.
        {0xC0FFEE42u, 3382}, {0xC0FFEE42u, 801},
        // The rest use every operation: saved settings that are gone after a
        // suspend, and a leftover offset in the re-measured low end of the curve.
        {0x77777777u, 44}, {0x12345678u, 20400}, {0x12345678u, 21348},
        // A clock out of reach while an offset is set, 6 MHz lost in a suspend, a fan that
        // is held at full speed while the driver has the others, and a hold a suspend ended.
        {0xC0FFEE42u, 90}, {4711u, 108}, {90210u, 33}, {13u, 11},
    };
    constexpr size_t kPinnedExtendedFrom = 11;
    for (size_t i = 0; i < sizeof(pinnedSeqs) / sizeof(pinnedSeqs[0]); ++i) {
        uint8_t sbuf[32] = {};
        generate_seq_bytes(pinnedSeqs[i].seed, pinnedSeqs[i].seq, sbuf);
        const int rc = run_integrated_input(sbuf, sizeof(sbuf), false, &stats, i >= kPinnedExtendedFrom);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz pinned seed=0x%08X seq=%d failed rc=%d\n",
                         pinnedSeqs[i].seed, pinnedSeqs[i].seq, rc);
            ++failures;
            if (!keepGoing || failures >= maxFailures) return 1;
        }
    }

    // Deterministic pseudo-random action sequences (byte-exact RNG matching
    // seed 0xC0FFEE42, 32-byte input format).
    unsigned int rng = baseSeed;
    for (int s = 0; s < startIdx + count; ++s) {
        uint8_t buf[32] = {};
        for (size_t j = 0; j < sizeof(buf); ++j) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            buf[j] = (uint8_t)(rng & 0xFFu);
        }
        if (s < startIdx) continue;
        const int rc = run_integrated_input(buf, sizeof(buf), false, &stats, extended);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz rand %d (seed=0x%08X) failed rc=%d\n",
                         s, baseSeed, rc);
            dump_bytes_c_array("rand", buf, sizeof(buf));
            if (!keepGoing)
                report_shrunk("rand", buf, sizeof(buf), rc, [&](const uint8_t* d, size_t n) {
                    return run_integrated_input(d, n, false, nullptr, extended); });
            ++failures;
            if (!keepGoing || failures >= maxFailures) return 1;
        }
    }
    if (failures > 0) {
        std::fprintf(stderr, "integrated_sim_fuzz: %d failure(s) across %zu seeds + %d sequences (start=%d seed=0x%08X)\n",
                     failures, sizeof(seeds) / sizeof(seeds[0]), count, startIdx, baseSeed);
        return 1;
    }
    // A campaign that stopped reaching something it is meant to cover has to
    // fail, not pass more quietly.
    char missing[256] = {};
    if (count >= 64 && !stats.covered(count, extended, missing, sizeof(missing))) {
        std::fprintf(stderr, "integrated_sim_fuzz: insufficient coverage:%s\n", missing);
        return 1;
    }
    // Curves of unknown origin are the one thing let pass.  That has to stay rare.
    if (stats.forgivenCurve * 100 > stats.appliesSucceeded + 100) {
        std::fprintf(stderr, "integrated_sim_fuzz: %lld of %lld Applies left a curve the check let pass\n",
                     stats.forgivenCurve, stats.appliesSucceeded);
        return 1;
    }
    std::printf("integrated_sim_fuzz: %zu seeds + %zu pinned + %d %s sequences passed (start=%d seed=0x%08X "
                "ok=%lld/%lld rej=%lld prewrite=%lld memFault=%lld emgHold=%lld unc=%lld res=%lld rst=%lld letPass=%lld)\n",
                sizeof(seeds) / sizeof(seeds[0]), sizeof(pinnedSeqs) / sizeof(pinnedSeqs[0]), count, extended ? "extended" : "recorded-format", startIdx, baseSeed,
                stats.appliesSucceeded, stats.appliesAttempted, stats.appliesRejected,
                stats.prewriteRefusals, stats.memFaultsTriggered, stats.fanEmergencyHolds,
                stats.uncertainTransitions, stats.resumesRun, stats.resetsRun, stats.forgivenCurve);
    return 0;
}
#endif
