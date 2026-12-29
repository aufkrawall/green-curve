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
//                       [--seq I] [--continue] [--max-failures M]
// Env: GC_INT_FUZZ_TRACE=1 prints decoded operations.
// LibFuzzer build: -DGC_INTEGRATED_LIBFUZZER=1

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include "windows_full_sim_scenarios_s2.h"
using win_sim::make_base_desired;
#else
#include "linux_full_sim_scenarios_ext.h"
using linux_sim::make_base_desired;
#endif
#include "sim_reference_model.h"

namespace {

struct ByteReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;
    uint8_t next() { return pos < size ? data[pos++] : 0u; }
    size_t left() const { return pos < size ? size - pos : 0u; }
};

struct RetiredNonFanGuard {
    bool active = false;
    bool gpu = false;
    bool mem = false;
    bool pwr = false;
    bool lock = false;
    void clear() { *this = RetiredNonFanGuard{}; }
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

static int run_integrated_input(const uint8_t* data, size_t size, bool forceTrace = false) {
    ByteReader in{data, size, 0};
    const uint8_t gpuByte = in.next();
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

    auto do_apply = [&](const DesiredSettings& d, bool rst, const char* tag) -> int {
        int preOffMHz[VF_NUM_POINTS] = {};
        gc_sim::ref_capture_offsets_mhz(host.world.gpus[0], preOffMHz);
        const gc_sim::RefDomainState prevModel = model;
        const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
        host.world.gpus[0].overdriveExcursionCount = 0;
        host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
        host.world.gpus[0].monitorOverdrive = true;
        host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
#if defined(_WIN32)
        const ServiceResponse r = host.apply(
            d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
#else
        const ServiceResponse r = host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
#endif
        host.world.gpus[0].monitorOverdrive = false;
        std::snprintf(line, sizeof(line),
                      "IFUZZ %s rst=%d off=%d excl=%d lock=%d/%d fan=%d/%d status=%u msg=%s",
                      tag, rst ? 1 : 0, d.hasGpuOffset ? d.gpuOffsetMHz : 0,
                      d.gpuOffsetExcludeLowCount, d.hasLock ? (int)d.lockMode : 0,
                      d.lockCi, d.hasFan ? d.fanMode : -1, d.fanPercent,
                      (unsigned)r.status, r.message);
        append_trace_line(traceBuf, printTrace, line);
        if (host.world.gpus[0].overdriveExcursionCount > 0) {
            std::fprintf(stderr, "INTEGRATED_FUZZ OVERDRIVE [%s]: %s peak=%u ceil=%u\n",
                         tag, host.world.gpus[0].firstExcursion.phase,
                         host.world.gpus[0].firstExcursion.livePeakMHz, ceilMHz);
            if (!printTrace) dump_trace_log(traceBuf);
            return 15507;
        }
        if (r.status == SERVICE_STATUS_OK) {
            gc_sim::ref_model_record_success(
                model, host.world.gpus[0], d, false, rst, kLegacyGpuReplacesLock);
            gc_sim::SimViolation rv{};
            if (!gc_sim::ref_verify_successful_apply(
                    host.world.gpus[0], d, r.snapshot, tag, rv, &prevModel, preOffMHz, rst, kLegacyGpuReplacesLock)) {
                std::fprintf(stderr, "INTEGRATED_FUZZ REF FAIL [%s %d]: %s\n",
                             tag, rv.code, rv.detail);
                if (!printTrace) dump_trace_log(traceBuf);
                return rv.code;
            }
        } else {
#if defined(_WIN32)
            if (!g_serviceHasActiveDesired) {
                gc_sim::ref_model_reset(model);
            } else if (g_serviceActiveDesired.hasFan && !g_serviceActiveDesired.hasPowerLimit &&
                       !g_serviceActiveDesired.hasGpuOffset && !g_serviceActiveDesired.hasLock) {
                gc_sim::ref_model_record_failure(model, true, true, true, true);
            }
#endif
        }
        return 0;
    };

    for (uint8_t step = 0; step < steps && in.left() > 0; ++step) {
        const uint8_t op = in.next() % 10u;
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
            retiredGuard.clear();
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
            retiredGuard.clear();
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
                return 15515;
            }
            if (!memReachable && (r.status == SERVICE_STATUS_OK || triggered || writesAfter != writesBefore)) {
                std::fprintf(stderr,
                             "INTEGRATED_FUZZ PRE-WRITE REFUSAL VIOLATED [op2-mem] st=%u trig=%d dw=%d msg=%s\n",
                             (unsigned)r.status, triggered ? 1 : 0, writesAfter - writesBefore, r.message);
                if (!printTrace) dump_trace_log(traceBuf);
                return 15515;
            }
            if (r.status != SERVICE_STATUS_OK && triggered) {
                const bool keptEmg = g_serviceHasActiveDesired &&
                    g_serviceActiveDesired.hasFan && refuseAuto;
                if (keptEmg) {
                    retiredGuard.active = true;
                    retiredGuard.gpu = retiredGuard.mem = retiredGuard.pwr = retiredGuard.lock = true;
                }
                gc_sim::ref_model_record_failure(model, true, true, keptEmg, true);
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
                          "IFUZZ op2-mem refuseAuto=%d reachable=%d negVf=%d triggered=%d dw=%d status=%u msg=%s",
                          refuseAuto ? 1 : 0, memReachable ? 1 : 0, hasNegVf ? 1 : 0,
                          triggered ? 1 : 0, writesAfter - writesBefore, (unsigned)r.status, r.message);
            append_trace_line(traceBuf, printTrace, line);
            if (host.world.gpus[0].profile.modernClockOffsetsApi) {
                if (r.status == SERVICE_STATUS_OK ||
                    (memReachable && !triggered) ||
                    (!memReachable && (triggered || writesAfter != writesBefore))) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ LINUX ROLLBACK FAIL reachable=%d negVf=%d triggered=%d dw=%d status=%u msg=%s\n",
                                 memReachable ? 1 : 0, hasNegVf ? 1 : 0, triggered ? 1 : 0,
                                 writesAfter - writesBefore, (unsigned)r.status, r.message);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 15515;
                }
            }
#endif
            if (lastFan >= 0) host.world.gpus[0].fans[lastFan].autoRefused = false;
        } else if (op == 3u) {
            // Fan-only Auto Apply: retiredGuard persists independently of
            // ref_model_record_success() (Finding J)!
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
            if (int rc = do_apply(fa, false, "op3-fan-auto")) return rc;
#if defined(_WIN32)
            if (retiredGuard.active) {
                const bool leaked = g_serviceHasActiveDesired && (
                    (retiredGuard.gpu && g_serviceActiveDesired.hasGpuOffset) ||
                    (retiredGuard.mem && g_serviceActiveDesired.hasMemOffset) ||
                    (retiredGuard.pwr && g_serviceActiveDesired.hasPowerLimit) ||
                    (retiredGuard.lock && g_serviceActiveDesired.hasLock));
                if (leaked || host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0 ||
                    host.world.gpus[0].scalarMemOffsetP0EffMHz != 0 ||
                    (host.world.gpus[0].profile.powerSupported &&
                     host.world.gpus[0].powerLimitMw != host.world.gpus[0].profile.powerDefaultMw)) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ RESURRECT FAIL [op3-fan-auto]: leaked=%d scalar=%d mem=%d pwr=%u\n",
                                 leaked ? 1 : 0,
                                 host.world.gpus[0].active_scalar_gpu_offset_mhz(),
                                 host.world.gpus[0].scalarMemOffsetP0EffMHz,
                                 host.world.gpus[0].powerLimitMw);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 15565;
                }
            }
#endif
        } else if (op == 4u) {
            // Suspend & resume with hardware reset to stock.
#if defined(_WIN32)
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
            host.world.faultScheduler.onBoundary = nullptr;
            host.world.faultScheduler.onBoundaryCtx = nullptr;
            std::snprintf(line, sizeof(line), "IFUZZ op4-resume retiredGuard=%d dw=%d pwr=%d/%u mem=%d pin=%d scalar=%d",
                          retiredGuard.active ? 1 : 0,
                          host.world.gpus[0].totalHardwareWrites - writesBeforeResume,
                          replaySeen.pwr ? 1 : 0, host.world.gpus[0].powerLimitMw,
                          replaySeen.mem ? 1 : 0, replaySeen.pin ? 1 : 0,
                          host.world.gpus[0].active_scalar_gpu_offset_mhz());
            append_trace_line(traceBuf, printTrace, line);
            if (retiredGuard.active) {
                const auto& g = host.world.gpus[0];
                bool anyVf = false;
                for (int ci = 0; ci < g.profile.pointCount; ++ci)
                    if (vf_graphics_offset_khz(g.profile.backend, g.rawControlDelta[ci]) != 0) anyVf = true;
                if (g.active_scalar_gpu_offset_mhz() != 0 || g.scalarMemOffsetP0EffMHz != 0 ||
                    g.pinActive || anyVf ||
                    (g.profile.powerSupported && g.powerLimitMw != g.profile.powerDefaultMw)) {
                    std::fprintf(stderr,
                                 "INTEGRATED_FUZZ RESUME RESURRECTED scalar=%d mem=%d pwr=%u pin=%d anyVf=%d\n",
                                 g.active_scalar_gpu_offset_mhz(), g.scalarMemOffsetP0EffMHz,
                                 g.powerLimitMw, g.pinActive ? 1 : 0, anyVf ? 1 : 0);
                    if (!printTrace) dump_trace_log(traceBuf);
                    return 15565;
                }
            }
            if (!g_serviceHasActiveDesired) {
                gc_sim::ref_model_reset(model);
            } else {
                if (!replaySeen.pwr) model.hasPowerLimit = false;
                if (!replaySeen.mem) model.hasMemOffset = false;
                if (!replaySeen.pin) model.expectedPinActive = false;
                if (!replaySeen.pwr && !replaySeen.mem && !replaySeen.pin) model.uncertain = true;
            }
#else
            host.world.suspend_for(30000ull, 30, true);
            const ServiceResponse rres = host.resume_restore();
            std::snprintf(line, sizeof(line), "IFUZZ op4-resume status=%u uncertain=%d",
                          (unsigned)rres.status, host.ctl.stateUncertain ? 1 : 0);
            append_trace_line(traceBuf, printTrace, line);
            if (!host.ctl.hasActiveDesired) {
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
#endif
        } else if (op == 5u) {
            // Reset GPU.
            const ServiceResponse rr = host.reset_gpu();
            std::snprintf(line, sizeof(line), "IFUZZ op5-reset status=%u msg=%s",
                          (unsigned)rr.status, rr.message);
            append_trace_line(traceBuf, printTrace, line);
            if (rr.status == SERVICE_STATUS_OK) {
                retiredGuard.clear();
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
        } else if (op == 7u) {
            // FLATTEN / HARD pin transition.
            const int lci = host.world.gpus[0].profile.family == GPU_FAMILY_PASCAL ? 35 : 55;
            DesiredSettings lk = make_base_desired();
            lk.hasLock = true;
            lk.lockMode = (host.world.gpus[0].profile.supportsHardPin && (in.next() & 1u))
                ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
            lk.lockCi = lci;
            lk.lockMHz = (unsigned int)(host.world.gpus[0].profile.stockBaseKHz[lci] / 1000u + 45u);
            retiredGuard.clear();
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
        } else {
            // Crash+restart (Linux) or time advance (Windows).
#if !defined(_WIN32)
            host.stop_daemon(false);
            if (!host.start_daemon()) return 15691;
            std::snprintf(line, sizeof(line), "IFUZZ op9-crash-restart active=%d uncertain=%d",
                          host.ctl.hasActiveDesired ? 1 : 0, host.ctl.stateUncertain ? 1 : 0);
            append_trace_line(traceBuf, printTrace, line);
            if (!host.ctl.hasActiveDesired) {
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

static void generate_seq_bytes(unsigned int baseSeed, int seqIdx, uint8_t buf[32]) {
    unsigned int rng = baseSeed;
    for (int s = 0; s <= seqIdx; ++s) {
        for (size_t j = 0; j < 32; ++j) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            buf[j] = (uint8_t)(rng & 0xFFu);
        }
    }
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
        const int rc = run_integrated_input(bytes.data(), bytes.size(), trace_enabled());
        if (rc != 0) {
            dump_bytes_c_array("replay", bytes.data(), bytes.size());
            std::fprintf(stderr, "integrated_sim_fuzz replay failed rc=%d\n", rc);
            return 1;
        }
        std::puts("integrated_sim_fuzz replay passed");
        return 0;
    }

    if (singleSeq >= 0) {
        uint8_t buf[32] = {};
        generate_seq_bytes(baseSeed, singleSeq, buf);
        dump_bytes_c_array("seq", buf, sizeof(buf));
        const int rc = run_integrated_input(buf, sizeof(buf), true);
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
    };
    int failures = 0;
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); ++i) {
        const int rc = run_integrated_input(seeds[i].ptr, seeds[i].len);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz seed '%s' failed rc=%d\n", seeds[i].name, rc);
            dump_bytes_c_array(seeds[i].name, seeds[i].ptr, seeds[i].len);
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
        const int rc = run_integrated_input(buf, sizeof(buf));
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz rand %d (seed=0x%08X) failed rc=%d\n",
                         s, baseSeed, rc);
            dump_bytes_c_array("rand", buf, sizeof(buf));
            ++failures;
            if (!keepGoing || failures >= maxFailures) return 1;
        }
    }
    if (failures > 0) {
        std::fprintf(stderr, "integrated_sim_fuzz: %d failure(s) across %zu seeds + %d sequences (start=%d seed=0x%08X)\n",
                     failures, sizeof(seeds) / sizeof(seeds[0]), count, startIdx, baseSeed);
        return 1;
    }
    std::printf("integrated_sim_fuzz: %zu seeds + %d deterministic production-path sequences passed (start=%d seed=0x%08X)\n",
                sizeof(seeds) / sizeof(seeds[0]), count, startIdx, baseSeed);
    return 0;
}
#endif
