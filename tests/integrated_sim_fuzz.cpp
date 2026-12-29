// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated production-orchestration stateful fuzzer (Findings I & G).
// Executes the REAL Windows service (SimServiceHost) or REAL Linux daemon
// (SimDaemonHost) from deterministic fuzz bytes — covering mixed-sign VF
// curves, selective/uniform transitions across all sign combinations, explicit
// point edits, FLATTEN/HARD locks, custom fan curves, failing MEM/fan writes,
// persistence errors, crash/restart, standby/resume, and emergency handback —
// verified after EVERY operation by RefDomainState and sim_invariants.h.
//
// Standalone replay: integrated_sim_fuzz [--replay <file>] (env: GC_INT_FUZZ_TRACE=1)
// LibFuzzer build:   -DGC_INTEGRATED_LIBFUZZER=1

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

static int run_integrated_input(const uint8_t* data, size_t size) {
    ByteReader in{data, size, 0};
    const uint8_t gpuByte = in.next();
    const gc_sim::SimGpuProfile prof = choose_gpu(gpuByte);
    const int initTemp = 22 + (int)(in.next() % 48u);
    const uint8_t steps = 1u + (in.next() % 12u);
    const bool trace = trace_enabled();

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
    if (trace) {
        std::fprintf(stderr, "IFUZZ init gpu=%s temp=%dC steps=%u\n",
                     prof.name, initTemp, (unsigned)steps);
    }

    gc_sim::RefDomainState model{};
    gc_sim::ref_model_reset(model);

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
        if (trace) {
            std::fprintf(stderr, "IFUZZ %s rst=%d off=%d excl=%d lock=%d/%d fan=%d/%d status=%u msg=%s\n",
                         tag, rst ? 1 : 0, d.hasGpuOffset ? d.gpuOffsetMHz : 0,
                         d.gpuOffsetExcludeLowCount, d.hasLock ? (int)d.lockMode : 0,
                         d.lockCi, d.hasFan ? d.fanMode : -1, d.fanPercent,
                         (unsigned)r.status, r.message);
        }
        if (host.world.gpus[0].overdriveExcursionCount > 0) {
            std::fprintf(stderr, "INTEGRATED_FUZZ OVERDRIVE [%s]: %s peak=%u ceil=%u\n",
                         tag, host.world.gpus[0].firstExcursion.phase,
                         host.world.gpus[0].firstExcursion.livePeakMHz, ceilMHz);
            return 15507;
        }
        if (r.status == SERVICE_STATUS_OK) {
            gc_sim::ref_model_record_success(model, host.world.gpus[0], d, false, rst);
            gc_sim::SimViolation rv{};
            if (!gc_sim::ref_verify_successful_apply(
                    host.world.gpus[0], d, r.snapshot, tag, rv, &prevModel, preOffMHz, rst)) {
                std::fprintf(stderr, "INTEGRATED_FUZZ REF FAIL [%s %d]: %s\n",
                             tag, rv.code, rv.detail);
                return rv.code;
            }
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
            // Failing MEM Apply with optional Auto refusal on last fan (Finding C / A).
            const int lastFan = (int)host.world.gpus[0].profile.fanCount - 1;
            const bool refuseAuto = (in.next() & 1u) != 0;
            if (lastFan >= 0 && refuseAuto) host.world.gpus[0].fans[lastFan].autoRefused = true;
            host.world.faultScheduler.clear_rules();
            const int memRule = host.world.faultScheduler.add_api_fault(
                "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
            const bool memReachable = host.world.gpus[0].profile.modernClockOffsetsApi &&
                (!model.hasLock || model.lockMode != LOCK_MODE_FLATTEN ||
                 host.world.gpus[0].profile.supportsHardPin);
            DesiredSettings memReq = make_base_desired();
            memReq.hasMemOffset = true; memReq.memOffsetMHz = 450;
#if defined(_WIN32)
            const ServiceResponse r = host.apply(
                memReq, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            if (memReachable && !host.world.faultScheduler.rule_triggered(memRule)) {
                std::fprintf(stderr, "INTEGRATED_FUZZ FAULT NOT TRIGGERED [op2-mem] msg=%s\n", r.message);
                return 15515;
            }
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
            const ServiceResponse r = host.apply(memReq, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            if (host.world.gpus[0].profile.modernClockOffsetsApi &&
                (r.status == SERVICE_STATUS_OK ||
                 (memReachable && !host.world.faultScheduler.rule_triggered(memRule)))) {
                std::fprintf(stderr, "INTEGRATED_FUZZ LINUX ROLLBACK FAIL triggered=%d status=%u msg=%s\n",
                             host.world.faultScheduler.rule_triggered(memRule) ? 1 : 0, (unsigned)r.status, r.message);
                return 15515;
            }
#endif
            if (lastFan >= 0) host.world.gpus[0].fans[lastFan].autoRefused = false;
        } else if (op == 3u) {
            // Fan-only Auto Apply (verifies retired intent stays retired!).
            DesiredSettings fa = make_base_desired();
            fa.hasFan = true; fa.fanAuto = true; fa.fanMode = FAN_MODE_AUTO;
            if (int rc = do_apply(fa, false, "op3-fan-auto")) return rc;
#if defined(_WIN32)
            if (model.emergencyFanOnly) {
                gc_sim::SimViolation rv{};
                if (!gc_sim::ref_model_verify_retired_intent(
                        model, g_serviceHasActiveDesired, g_serviceActiveDesired, "int-fuzz-fanauto", rv)) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ RESURRECT FAIL: %s\n", rv.detail);
                    return rv.code;
                }
            }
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
            if (!g_serviceHasActiveDesired) gc_sim::ref_model_reset(model);
#else
            host.world.suspend_for(30000ull, 30, true);
            (void)host.resume_restore();
            if (!host.ctl.hasActiveDesired) gc_sim::ref_model_reset(model);
#endif
        } else if (op == 5u) {
            // Reset GPU.
            const ServiceResponse rr = host.reset_gpu();
            if (rr.status == SERVICE_STATUS_OK) {
                gc_sim::ref_model_reset(model);
                gc_sim::SimViolation rv{};
                if (!gc_sim::ref_verify_reset_to_stock(host.world.gpus[0], rr.snapshot, "int-fuzz-reset", rv)) {
                    std::fprintf(stderr, "INTEGRATED_FUZZ RESET FAIL [%d]: %s\n", rv.code, rv.detail);
                    return rv.code;
                }
            }
        } else if (op == 6u) {
            host.step_time(2000ull);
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
        } else {
            // Crash+restart (Linux) or persistence failure check.
#if !defined(_WIN32)
            host.stop_daemon(false);
            if (!host.start_daemon()) return 15691;
            if (!host.ctl.hasActiveDesired || host.ctl.stateUncertain) {
                gc_sim::ref_model_reset(model);
                model.uncertain = host.ctl.stateUncertain;
            }
#else
            host.step_time(1500ull);
#endif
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
int main(int argc, char** argv) {
    // Optional single-file replay mode: integrated_sim_fuzz --replay <bin>
    if (argc >= 3 && std::strcmp(argv[1], "--replay") == 0) {
        FILE* f = std::fopen(argv[2], "rb");
        if (!f) {
            std::fprintf(stderr, "cannot open replay file: %s\n", argv[2]);
            return 2;
        }
        std::vector<uint8_t> bytes;
        uint8_t tmp[512];
        size_t n = 0;
        while ((n = std::fread(tmp, 1, sizeof(tmp), f)) > 0) {
            bytes.insert(bytes.end(), tmp, tmp + n);
        }
        std::fclose(f);
        const int rc = run_integrated_input(bytes.data(), bytes.size());
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz replay failed rc=%d\n", rc);
            return 1;
        }
        std::puts("integrated_sim_fuzz replay passed");
        return 0;
    }

    // Verified deterministic seed corpus (byte-exact comments!):
    // Format: [gpu, initTemp, steps=1+(b%12), ops...]
    //   op0: [0, off+40, hasExcl, (excl if hasExcl&1), hasPwr, (pwr-88 if hasPwr&1), hasFan, (pct-35 if hasFan&1), rst]
    //   op1: [1, negSign, excl-10, uniSign(0=+66,1=-30,2=0)]
    //   op2: [2, refuseAuto]
    //   op3: [3] fan-only Auto
    //   op4: [4] suspend+resume
    //   op5: [5] reset
    //   op7: [7, hardPin, rst]
    //   op8: [8, zeroRpm]
    //   op9: [9] crash+restart (Linux)
    static const uint8_t kSeedReviewer[] = {
        // Reviewer repro (Finding G): Turing, temp=50, 2 steps:
        // op0: +90 excl=10 rst=1 -> op0: -20 uniform rst=0
        0, 28, 1,
        0, 130, 1, 10, 0, 0, 1,
        0, 20,  0,     0, 0, 0,
    };
    static const uint8_t kSeedComboWin[] = {
        // Lovelace, temp=48, 5 steps: op0 (+95,pwr=90,fan=35,rst=1) -> op2 (fail MEM, refuseAuto=1) -> op3 (fan Auto) -> op4 (resume) -> op5 (reset)
        2, 26, 4,
        0, 135, 0, 1, 2, 1, 0, 1,
        2, 1,
        3,
        4,
        5,
    };
    static const uint8_t kSeedMixedPosNeg[] = {
        // Turing, temp=50, 4 steps: op1 (+90 excl=35 mixed -> -30 uni) -> op1 (-90 excl=10 -> +66 uni) -> op5 (reset)
        0, 28, 2,
        1, 0, 25, 1,
        1, 1, 0,  0,
        5,
    };
    static const uint8_t kSeedAmpereLock[] = {
        // Ampere, temp=50, 4 steps: op7 (FLATTEN, rst=1) -> op0 (+50 excl=10, rst=0) -> op8 (curve) -> op5 (reset)
        1, 28, 3,
        7, 0, 1,
        0, 90, 1, 10, 0, 0, 0,
        8, 1,
        5,
    };
    static const uint8_t kSeedBlackwellCrash[] = {
        // Blackwell, temp=45, 4 steps: op0 (+60 excl=10, rst=1) -> op9 (crash+restart) -> op0 (+90 excl=20, rst=0) -> op5 (reset)
        3, 23, 3,
        0, 100, 1, 10, 0, 0, 1,
        9,
        0, 130, 1, 20, 0, 0, 0,
        5,
    };
    static const uint8_t kSeedPascalNegZero[] = {
        // Pascal, temp=42, 3 steps: op1 (-90 excl=10 -> 0 uni) -> op1 (+90 excl=10 -> -30 uni) -> op5 (reset)
        4, 20, 2,
        1, 1, 0, 2,
        1, 0, 0, 1,
        5,
    };
    // Keep the exact reviewer raw byte sequence as well.
    static const uint8_t kSeedReviewerRaw[] = {
        0, 28, 1,
        0, 110, 1, 0, 20, 1,
        0, 0, 0, 0, 20, 0,
    };
    struct SeedEntry { const char* name; const uint8_t* ptr; size_t len; };
    const SeedEntry seeds[] = {
        {"reviewer_sel_pos_to_uni_neg", kSeedReviewer, sizeof(kSeedReviewer)},
        {"reviewer_raw_bytes",          kSeedReviewerRaw, sizeof(kSeedReviewerRaw)},
        {"lovelace_combo_retire",       kSeedComboWin, sizeof(kSeedComboWin)},
        {"turing_mixed_all_signs",      kSeedMixedPosNeg, sizeof(kSeedMixedPosNeg)},
        {"ampere_flatten_selective",    kSeedAmpereLock, sizeof(kSeedAmpereLock)},
        {"blackwell_crash_excl",        kSeedBlackwellCrash, sizeof(kSeedBlackwellCrash)},
        {"pascal_neg_to_zero_neg",      kSeedPascalNegZero, sizeof(kSeedPascalNegZero)},
    };
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); ++i) {
        const int rc = run_integrated_input(seeds[i].ptr, seeds[i].len);
        if (rc != 0) {
            std::fprintf(stderr, "integrated_sim_fuzz seed '%s' failed rc=%d\n", seeds[i].name, rc);
            return 1;
        }
    }
    // 64 deterministic pseudo-random action sequences.
    unsigned int rng = 0xC0FFEE42u;
    for (int s = 0; s < 64; ++s) {
        uint8_t buf[32] = {};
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
    std::puts("integrated_sim_fuzz: 7 seeds + 64 deterministic production-path sequences passed");
    return 0;
}
#endif
