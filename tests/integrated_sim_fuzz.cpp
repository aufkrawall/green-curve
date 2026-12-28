// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated production-orchestration stateful fuzzer (Finding I).
// Unlike tests/stateful_sim_fuzz.h (which stays as a fast policy fuzzer),
// this driver executes the REAL Windows service (SimServiceHost) or REAL Linux
// daemon (SimDaemonHost) from deterministic fuzz bytes — including real fault
// schedules, mixed-sign VF curves, non-resetting scalar transitions, fan-only
// follow-ups, standby/resume, and emergency handback — judged independently
// by RefDomainState and sim_invariants.h.
//
// Build standalone (replay mode) or with libFuzzer (-DGC_INTEGRATED_LIBFUZZER=1).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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

static gc_sim::SimGpuProfile choose_gpu(uint8_t b) {
    switch (b % 5u) {
        case 0: return gc_sim::make_turing_tu102_profile(1);
        case 1: return gc_sim::make_ampere_ga102_profile(1);
        case 2: return gc_sim::make_lovelace_ad102_profile(1);
        case 3: return gc_sim::make_blackwell_gb205_profile(1);
        default: return gc_sim::make_pascal_gp102_profile(1);
    }
}

static int run_integrated_input(const uint8_t* data, size_t size) {
    ByteReader in{data, size, 0};
    const gc_sim::SimGpuProfile prof = choose_gpu(in.next());
    const int initTemp = 22 + (int)(in.next() % 48u);
    const uint8_t steps = 1u + (in.next() % 10u);

#if defined(_WIN32)
    static win_sim::SimServiceHost host{};
    host.reset_all();
    host.world.add_gpu(prof, initTemp, 25);
    host.world.gpus[0].set_workload(220, 92, 70);
    if (!host.start_service()) return 1;
#else
    static linux_sim::SimDaemonHost host{};
    host.reset_all();
    host.world.add_gpu(prof, initTemp, 25);
    host.world.gpus[0].set_workload(220, 92, 70);
    if (!host.start_daemon()) return 1;
#endif

    gc_sim::RefDomainState model{};
    gc_sim::ref_model_reset(model);

    for (uint8_t step = 0; step < steps && in.left() > 0; ++step) {
        const uint8_t op = in.next() % 7u;
        host.world.faultScheduler.clear_rules();
        if (op == 0u) {
            // Combined OC + power + manual fan (sets up Finding C).
            DesiredSettings d = make_base_desired();
            d.hasGpuOffset = true;
            d.gpuOffsetMHz = (int)(in.next() % 120u) - 20;
            d.gpuOffsetExcludeLowCount = (in.next() & 1u) ? 10 : 0;
            if (in.next() & 1u) {
                d.hasPowerLimit = true;
                d.powerLimitPct = 88 + (int)(in.next() % 18u);
            }
            d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED;
            d.fanPercent = 35 + (int)(in.next() % 55u);
            const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
            host.world.gpus[0].overdriveExcursionCount = 0;
            host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
            host.world.gpus[0].monitorOverdrive = true;
            host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
            const bool rst = (in.next() & 1u) != 0;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
#else
            const ServiceResponse r = host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, rst);
#endif
            host.world.gpus[0].monitorOverdrive = false;
            if (r.status == SERVICE_STATUS_OK) {
                gc_sim::ref_model_record_success(model, host.world.gpus[0], d, false, rst);
            }
        } else if (op == 1u) {
            // Mixed-sign curve followed optionally by positive scalar (Finding D/E).
            DesiredSettings mix = make_base_desired();
            mix.hasGpuOffset = true; mix.gpuOffsetMHz = 90; mix.gpuOffsetExcludeLowCount = 35;
            if (host.world.gpus[0].profile.pointCount > 40) {
                mix.hasCurvePoint[32] = true;
                const unsigned int baseMHz = (unsigned int)(host.world.gpus[0].profile.stockBaseKHz[32] / 1000u);
                mix.curvePointMHz[32] = baseMHz > 20u ? baseMHz - 15u : baseMHz;
            }
#if defined(_WIN32)
            (void)host.apply(mix, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
#else
            (void)host.apply(mix, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
#endif
            DesiredSettings uni = make_base_desired();
            uni.hasGpuOffset = true; uni.gpuOffsetMHz = 66;
            const unsigned int ceilMHz = gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], uni);
            host.world.gpus[0].overdriveExcursionCount = 0;
            host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
            host.world.gpus[0].monitorOverdrive = true;
            host.world.gpus[0].safeTransitionCeilingMHz = ceilMHz;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(uni, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#else
            const ServiceResponse r = host.apply(uni, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#endif
            host.world.gpus[0].monitorOverdrive = false;
            if (host.world.gpus[0].overdriveExcursionCount > 0) {
                std::fprintf(stderr, "INTEGRATED_FUZZ OVERDRIVE: %s peak=%u ceil=%u\n",
                             host.world.gpus[0].firstExcursion.phase,
                             host.world.gpus[0].firstExcursion.livePeakMHz, ceilMHz);
                return 15507;
            }
            if (r.status == SERVICE_STATUS_OK &&
                prof.separateNvmlGraphicsScalar &&
                prof.pointCount > 4) {
                const int lastVf = vf_graphics_offset_khz(
                    prof.backend, host.world.gpus[0].rawControlDelta[prof.pointCount - 1]);
                if (lastVf > 0) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ STACKED VF: lastVf=%d\n", lastVf);
                    return 15556;
                }
            }
        } else if (op == 2u) {
            // Failing MEM Apply with optional Auto refusal on last fan (Finding C / 1).
            const int lastFan = (int)host.world.gpus[0].profile.fanCount - 1;
            const bool refuseAuto = (in.next() & 1u) != 0;
            if (lastFan >= 0 && refuseAuto) host.world.gpus[0].fans[lastFan].autoRefused = true;
            host.world.faultScheduler.add_api_fault(
                "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
            DesiredSettings memReq = make_base_desired();
            memReq.hasMemOffset = true; memReq.memOffsetMHz = 450;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(memReq, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            if (r.status != SERVICE_STATUS_OK && g_serviceHasActiveDesired &&
                g_serviceActiveDesired.hasFan && refuseAuto) {
                gc_sim::ref_model_record_failure(model, true, true, true, true);
                gc_sim::SimViolation rv{};
                if (!gc_sim::ref_model_verify_retired_intent(
                        model, g_serviceHasActiveDesired, g_serviceActiveDesired, "int-fuzz-retire", rv)) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ RETIRE FAIL: %s\n", rv.detail);
                    return rv.code;
                }
            }
#else
            (void)host.apply(memReq, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#endif
            if (lastFan >= 0) host.world.gpus[0].fans[lastFan].autoRefused = false;
        } else if (op == 3u) {
            // Fan-only Auto Apply (tests retired intent stays retired across resume!).
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(fa, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            if (r.status == SERVICE_STATUS_OK && model.emergencyFanOnly) {
                gc_sim::SimViolation rv{};
                if (!gc_sim::ref_model_verify_retired_intent(
                        model, g_serviceHasActiveDesired, g_serviceActiveDesired, "int-fuzz-fanauto", rv)) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ RESURRECT FAIL: %s\n", rv.detail);
                    return rv.code;
                }
            }
#else
            (void)host.apply(fa, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
#endif
        } else if (op == 4u) {
            // Suspend & resume with hardware reset to stock.
#if defined(_WIN32)
            host.suspend_and_resume(30000ull, 30, true);
            if (model.emergencyFanOnly &&
                host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0) {
                std::fprintf(stderr, "INTEGRATED_FUZZ RESUME RESURRECTED GPU OFFSET=%d\n",
                             host.world.gpus[0].active_scalar_gpu_offset_mhz());
                return 15565;
            }
#else
            host.world.suspend_for(30000ull, 30, true);
            (void)host.resume_restore();
#endif
        } else if (op == 5u) {
            // Reset GPU.
            const ServiceResponse rr = host.reset_gpu();
            if (rr.status == SERVICE_STATUS_OK) gc_sim::ref_model_reset(model);
        } else {
            // Step time.
            host.step_time(2000ull);
        }
        gc_sim::SimViolation v{};
        if (!host.verify_oracles(0, 92, "integrated-fuzz", v)) {
            std::fprintf(stderr, "INTEGRATED_FUZZ ORACLE FAIL [%d]: %s\n", v.code, v.detail);
            return v.code;
        }
    }
#if !defined(_WIN32)
    host.stop_daemon(true);
#endif
    return 0;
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
int main() {
    // Deterministic replay corpus exercising all 5 GPU gens and Finding C/D/E/F/G paths.
    static const uint8_t kSeeds[][16] = {
        {0, 48, 8, 1, 1, 1, 2, 1, 3, 4, 5},         // Turing mixed-sign + fail MEM + fan Auto + resume
        {2, 48, 8, 0, 40, 1, 45, 2, 1, 3, 4},       // Lovelace combo + fail MEM + fan Auto + resume
        {1, 50, 8, 0, 30, 0, 50, 1, 2, 0, 5},       // Ampere mixed-sign + fail MEM + reset
        {3, 45, 8, 0, 60, 1, 40, 2, 1, 3, 4},       // Blackwell combo + fail MEM + fan Auto + resume
        {4, 42, 6, 0, 40, 0, 60, 1, 5, 6},          // Pascal mixed-sign + reset
        {2, 52, 8, 0, 90, 1, 35, 2, 1, 4, 3, 5},    // Lovelace resume order variant
    };
    for (size_t i = 0; i < sizeof(kSeeds) / sizeof(kSeeds[0]); ++i) {
        const int rc = run_integrated_input(kSeeds[i], sizeof(kSeeds[i]));
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz seed %zu failed rc=%d\n", i, rc);
            return 1;
        }
    }
    // 64 deterministic pseudo-random action sequences.
    unsigned int rng = 0xC0FFEE42u;
    for (int s = 0; s < 64; ++s) {
        uint8_t buf[24] = {};
        for (size_t j = 0; j < sizeof(buf); ++j) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            buf[j] = (uint8_t)(rng & 0xFFu);
        }
        const int rc = run_integrated_input(buf, sizeof(buf));
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz rand %d failed rc=%d\n", s, rc);
            return 1;
        }
    }
    std::puts("integrated_sim_fuzz: 6 seeds + 64 deterministic production-path sequences passed");
    return 0;
}
#endif
