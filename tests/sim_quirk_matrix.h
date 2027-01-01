// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Every way the virtual driver can misbehave, alone and in pairs, against the
// production service of either platform.  The driver may refuse, lose or bend a
// write; what must hold is the answer: "applied" only when the GPU has what was
// asked for, a fan that is never left slow by a failure, and a Reset that works
// once the driver behaves again.

#ifndef GREEN_CURVE_TESTS_SIM_QUIRK_MATRIX_H
#define GREEN_CURVE_TESTS_SIM_QUIRK_MATRIX_H

#include "sim_reference_model.h"

namespace gc_sim {

struct SimQuirk {
    const char* name;
    void (*set)(VirtualGpuDevice& g);
};

inline const SimQuirk* sim_quirks(int* count) {
    static const SimQuirk quirks[] = {
        {"none", [](VirtualGpuDevice&) {}},
        {"one point per batch", [](VirtualGpuDevice& g) { g.onePointPerBatchWrite = true; }},
        {"batches ignored", [](VirtualGpuDevice& g) { g.ignoreBatchWrites = true; }},
        {"curve offsets in 15 MHz steps", [](VirtualGpuDevice& g) { g.vfOffsetStepKHz = 15000; }},
        {"curve offsets up to 45 MHz", [](VirtualGpuDevice& g) { g.vfOffsetHighestKHz = 45000; }},
        {"six points ignored", [](VirtualGpuDevice& g) { for (int i = 57; i < 63; ++i) g.ignoreVfMask[i] = true; }},
        {"memory write clears the curve", [](VirtualGpuDevice& g) { g.memoryWipesVfTable = true; }},
        {"memory write moves the voltages", [](VirtualGpuDevice& g) { g.memoryMovesTopology = true; }},
        {"voltages shifted", [](VirtualGpuDevice& g) { g.topologyVoltShiftUv = 6250; }},
        {"old offset interface", [](VirtualGpuDevice& g) { g.profile.modernClockOffsetsApi = false; }},
        {"offset not readable", [](VirtualGpuDevice& g) { g.clockOffsetReadFails = true; }},
        {"offset refused", [](VirtualGpuDevice& g) { g.clockOffsetWriteFails = true; }},
        {"offset takes 400 ms", [](VirtualGpuDevice& g) { g.writeDelayMs = 400; }},
        {"memory offset refused", [](VirtualGpuDevice& g) { g.memOffsetWriteFails = true; }},
        {"curve writes refused", [](VirtualGpuDevice& g) { g.vfSetFails = true; }},
        {"clock limit refused", [](VirtualGpuDevice& g) { g.lockWriteRefused = true; }},
        {"clock limit stays", [](VirtualGpuDevice& g) { g.lockResetRefused = true; }},
        {"no clock limit interface", [](VirtualGpuDevice& g) { g.profile.supportsHardPin = g.profile.supportsClientLockTable = false; }},
        {"power not readable", [](VirtualGpuDevice& g) { g.powerReadFails = true; }},
        {"power refused", [](VirtualGpuDevice& g) { g.powerWriteFails = true; }},
        {"fan policy unknown", [](VirtualGpuDevice& g) { for (auto& f : g.fans) f.policyReadUnsupported = true; }},
        {"fan target unknown", [](VirtualGpuDevice& g) { for (auto& f : g.fans) f.targetReadUnsupported = true; }},
        {"fan speed unknown", [](VirtualGpuDevice& g) { for (auto& f : g.fans) f.rpmUnsupported = true; }},
        {"fan starts slowly", [](VirtualGpuDevice& g) { for (auto& f : g.fans) { f.fanRampPctPerSec = 20; f.spinUpLagNextRead = true; } }},
        {"fan refuses a speed", [](VirtualGpuDevice& g) { g.fans[0].writeRefused = true; }},
        {"temperature lags", [](VirtualGpuDevice& g) { g.sensorLagTauMs = 4000; }},
    };
    *count = (int)(sizeof(quirks) / sizeof(quirks[0]));
    return quirks;
}

// Misbehaviour ends; the state it caused and the GPU's own properties stay.  A write
// that is still under way arrives now, not in the middle of whatever comes next.
inline void sim_quirks_end(VirtualGpuDevice& g) {
    if (g.delayedWritePending) g.scalarGpuOffsetP0MHz = g.delayedWriteScalarGpuMHz;
    g.delayedWritePending = false;
    g.onePointPerBatchWrite = g.ignoreBatchWrites = g.memoryWipesVfTable = g.memoryMovesTopology = false;
    g.clockOffsetReadFails = g.clockOffsetWriteFails = g.memOffsetWriteFails = g.vfSetFails = false;
    g.lockWriteRefused = g.lockResetRefused = g.powerReadFails = g.powerWriteFails = false;
    g.writeDelayMs = g.vfOffsetStepKHz = g.vfOffsetHighestKHz = 0;
    for (bool& ignored : g.ignoreVfMask) ignored = false;
    for (auto& f : g.fans) f.writeRefused = false;
}

inline int sim_power_mw(const VirtualGpuDevice& g, int pct) {
    return (int)((long long)g.profile.powerDefaultMw * pct / 100);
}

// What the GPU has instead of what one accepted request asked for; "" when it has it.
// `offsetSaid`: the answer names the curve points that do not follow the offset.  That
// explains a missing offset and nothing else.
inline void sim_quirk_missing(const VirtualGpuDevice& g, const DesiredSettings& d, bool offsetSaid, char* out, size_t size) {
    out[0] = 0;
    if (d.hasPowerLimit && std::abs((int)g.powerLimitMw - sim_power_mw(g, d.powerLimitPct)) > 3000)
        std::snprintf(out, size, "power limit %u mW, asked %d%%", g.powerLimitMw, d.powerLimitPct);
    const int mem = g.profile.modernClockOffsetsApi ? g.scalarMemOffsetP0EffMHz : g.scalarMemOffsetGlobalEffMHz;
    if (d.hasMemOffset && std::abs(mem - d.memOffsetMHz * 2) > 2)
        std::snprintf(out, size, "memory offset %d MHz effective, asked %d", mem, d.memOffsetMHz * 2);
    if (d.hasGpuOffset && !d.hasLock && !offsetSaid) {
        for (int ci : {62, 70, 90}) {
            const int have = ref_effective_gpu_offset_mhz_at(g, ci);
            if (std::abs(have - d.gpuOffsetMHz) > 15)
                std::snprintf(out, size, "clock offset %d MHz at point %d, asked %d", have, ci, d.gpuOffsetMHz);
        }
    }
    if (d.hasLock) {
        VFCurvePoint live[VF_NUM_POINTS]{};
        g.evaluate_live_curve(live, nullptr, nullptr);
        unsigned int peak = 0;
        for (int ci = 0; ci < g.profile.pointCount; ++ci)
            if (live[ci].freq_kHz / 1000u > peak && g.on_curve(ci)) peak = live[ci].freq_kHz / 1000u;
        if (g.pinActive && g.pinMaxMHz && g.pinMaxMHz < peak) peak = g.pinMaxMHz;
        if (peak > d.lockMHz + 30u) std::snprintf(out, size, "peak clock %u MHz, asked for at most %u", peak, d.lockMHz);
    }
    if (d.hasFan && d.fanMode == FAN_MODE_FIXED)
        for (unsigned int f = 0; f < g.profile.fanCount; ++f)
            if (g.fans[f].policy != NVML_FAN_POLICY_MANUAL || (int)g.fans[f].targetDutyPct != d.fanPercent)
                std::snprintf(out, size, "fan %u at %u%%, asked %d%%", f, g.fans[f].targetDutyPct, d.fanPercent);
}

struct SimQuirkCounts { int runs = 0, applied = 0, refused = 0; };

// Host adapter: start(host), apply(host, desired), reset(host), uncertain(host).
template <typename Host, typename Ops>
int run_quirk_pair(Host& host, const Ops& ops, const SimGpuProfile& profile, const SimQuirk& a, const SimQuirk& b,
                   DesiredSettings base, int code, SimQuirkCounts& counts) {
    host.reset_all();
    host.world.add_gpu(profile, 46, 25);
    VirtualGpuDevice& g = host.world.gpus[0];
    g.set_workload(230, 92, 70);
    a.set(g);
    b.set(g);
    ++counts.runs;
    char why[200] = {};
    const auto fail = [&](int at, const char* step, const char* what, const char* message) {
        std::fprintf(stderr, "QUIRK MATRIX [%d] %s: '%s' + '%s', %s: %s\n  answer: %s\n", at, g.profile.name,
                     a.name, b.name, step, what, message ? message : "");
        host.world.faultScheduler.dump_trace(stderr, 12);
        return at;
    };
    if (!ops.start(host)) return fail(code, "start", "the service did not start", "");

    DesiredSettings first = base;
    first.hasGpuOffset = true; first.gpuOffsetMHz = 60;
    first.hasMemOffset = true; first.memOffsetMHz = 250;
    first.hasPowerLimit = true; first.powerLimitPct = 95;
    first.hasFan = true; first.fanAuto = false; first.fanMode = FAN_MODE_FIXED; first.fanPercent = 65;
    DesiredSettings second = base;
    second.hasLock = true; second.lockMode = LOCK_MODE_FLATTEN; second.lockCi = 70;
    second.lockMHz = g.profile.stockBaseKHz[70] / 1000u + 30u;
    DesiredSettings third = base;
    third.hasMemOffset = true; third.memOffsetMHz = 100;
    third.hasFan = true; third.fanAuto = false; third.fanMode = FAN_MODE_FIXED; third.fanPercent = 80;

    const struct { const char* name; const DesiredSettings* desired; } steps[] = {
        {"offsets, power and fan", &first}, {"flat curve from point 70", &second}, {"memory and fan", &third}};
    for (const auto& step : steps) {
        const ServiceResponse r = ops.apply(host, *step.desired);
        if (r.status == SERVICE_STATUS_OK) {
            ++counts.applied;
            const bool said = std::strstr(r.message, "points follow it") || std::strstr(r.message, "matched.");
            // True when the answer comes, and still true a little later.
            for (const unsigned int later : {0u, 1500u}) {
                if (later) host.step_time(later);
                sim_quirk_missing(g, *step.desired, said, why, sizeof(why));
                if (why[0]) return fail(code + 1, step.name, why, r.message);
            }
        } else {
            host.step_time(1500);
            ++counts.refused;
            if (!r.message[0]) return fail(code + 2, step.name, "a refusal without a reason", "");
        }
        for (unsigned int f = 0; f < g.profile.fanCount; ++f)
            if (g.fans[f].policy == NVML_FAN_POLICY_MANUAL && !g.fans[f].writeRefused && g.fans[f].targetDutyPct < 65)
                return fail(code + 3, step.name, "the fan was left below every speed that was asked for", r.message);
        SimViolation v{};
        if (!host.verify_oracles(0, 92, "quirk matrix", v)) return fail(v.code, step.name, v.detail, r.message);
    }
    sim_quirks_end(g);
    const ServiceResponse reset = ops.reset(host);
    host.step_time(1500);
    if (reset.status != SERVICE_STATUS_OK) return fail(code + 4, "Reset", "refused after the driver recovered", reset.message);
    SimViolation v{};
    if (!ref_verify_reset_to_stock(g, reset.snapshot, "quirk matrix", v)) return fail(code + 5, "Reset", v.detail, reset.message);
    if (!g.all_fans_auto()) return fail(code + 5, "Reset", "the driver does not have the fan", reset.message);
    if (!host.verify_oracles(0, 92, "quirk matrix", v)) return fail(v.code, "Reset", v.detail, reset.message);
    return 0;
}

template <typename Host, typename Ops>
int run_quirk_matrix(Host& host, const Ops& ops, const DesiredSettings& base, int code) {
    int count = 0;
    const SimQuirk* quirks = sim_quirks(&count);
    SimQuirkCounts counts{};
    int failures = 0, firstCode = 0;
    const bool all = std::getenv("GC_SIM_ALL_FAILURES") != nullptr;
    for (const SimGpuProfile& profile : {make_blackwell_recorded_profile(1), make_lovelace_ad102_profile(1)})
        for (int i = 0; i < count; ++i)
            for (int j = i; j < count; ++j) {
                if (i && i == j) continue;  // "none" + quirk covers it alone
                const int rc = run_quirk_pair(host, ops, profile, quirks[i], quirks[j], base, code, counts);
                if (!rc) continue;
                if (!all) return rc;
                if (!failures++) firstCode = rc;
            }
    if (all) std::fprintf(stderr, "quirk matrix: %d of %d pairs failed\n", failures, counts.runs);
    // A matrix in which everything is refused would prove nothing.
    if (!failures && (counts.applied < counts.runs || counts.refused < counts.runs / 4)) {
        std::fprintf(stderr, "quirk matrix: %d runs, %d applied, %d refused\n", counts.runs, counts.applied, counts.refused);
        return code + 6;
    }
    return firstCode;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_QUIRK_MATRIX_H
