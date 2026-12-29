// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// integrated_fuzz_model.h -- what integrated_sim_fuzz.cpp may expect without
// asking the service: which settings a fault or a suspend can have disturbed,
// whether the state a service reports is the state of the GPU, and what a
// campaign has to have reached.

#ifndef GREEN_CURVE_TESTS_INTEGRATED_FUZZ_MODEL_H
#define GREEN_CURVE_TESTS_INTEGRATED_FUZZ_MODEL_H

#include "sim_reference_model.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fuzz_model {

// Settings whose value on the GPU nobody confirmed since something happened to
// them.  Filled only by what the fuzzer itself did (a fault that fired, a write
// that failed, a suspend), never by the service's own opinion.
struct Unverified {
    bool gpu = false, mem = false, power = false, curve = false, fan = false;
    bool lock = false;      // only naming a lock, or a full rebuild, confirms one
    bool advanced = false;  // the fuzzer never sets these, so only Reset confirms them

    bool any() const { return gpu || mem || power || curve || fan || lock || advanced; }
    void disturbed() { gpu = mem = power = curve = fan = lock = true; }
    // The service's own memory of what it wrote is gone, too.
    void restarted() { disturbed(); advanced = true; }
    // A successful Apply confirms what it names and nothing else.
    // A whole profile also returns what was owned before to its default.
    void settled(const DesiredSettings& d, bool everything, const gc_sim::RefDomainState& before,
                 bool fanDormant) {
        const bool replaces = d.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE;
        if (d.hasGpuOffset || everything) gpu = false;
        if (d.hasMemOffset || (replaces && before.hasMemOffset)) mem = false;
        if (d.hasPowerLimit || (replaces && before.hasPowerLimit)) power = false;
        // A sparse update rewrites its own points, not whatever a failed write left.
        if (((d.hasLock || d.hasGpuOffset) && d.applicationScope != DESIRED_SCOPE_UPDATE_INCLUDED) || everything) curve = false;
        if (d.hasLock || everything) lock = false;
        // Nor does it touch a fan that waits for the user's choice.
        if (d.hasFan || (replaces && before.hasFan && !fanDormant)) fan = false;
    }
};

// A client that names a scope has its memory and power kept in exact units.
// From then on both services read an old-style request as a scoped one, too, so
// that it cannot round those values: without a reset it only changes what it
// names (a lock stays), with a reset it is a whole profile that carries over
// what the request leaves out.
struct ExactScalars {
    bool mem = false, power = false;

    DesiredSettings as_understood(const DesiredSettings& d, bool rst, const gc_sim::RefDomainState& before,
                                  bool keepsOffsetOnReset, bool fanDormant) const {
        DesiredSettings e = d;
        if (d.applicationScope != DESIRED_SCOPE_LEGACY || (!mem && !power)) return e;
        e.applicationScope = rst ? DESIRED_SCOPE_REPLACE_PROFILE : DESIRED_SCOPE_UPDATE_INCLUDED;
        if (!rst) return e;
        if (!d.hasMemOffset && before.hasMemOffset) { e.hasMemOffset = true; e.memOffsetMHz = before.memDisplayMHz; }
        if (!d.hasPowerLimit && before.hasPowerLimit) { e.hasPowerLimit = true; e.powerLimitPct = before.powerLimitPct; }
        // A manual fan from before a failure waits for the user's choice.
        if (!d.hasFan && before.hasFan && !fanDormant) {
            e.hasFan = true; e.fanMode = before.fanMode; e.fanAuto = before.fanMode == FAN_MODE_AUTO;
            e.fanPercent = before.fanPercent; e.fanCurve = before.fanCurve;
        }
        if (keepsOffsetOnReset && !d.hasGpuOffset && before.hasGpuOffset) {
            e.hasGpuOffset = true; e.gpuOffsetMHz = before.gpuOffsetMHz;
            e.gpuOffsetExcludeLowCount = before.gpuOffsetExcludeLow;
        }
        return e;
    }
    void applied(const DesiredSettings& e) {
        const bool replaces = e.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE;
        if (e.applicationScope == DESIRED_SCOPE_LEGACY) return;
        mem = e.hasMemOffset || (mem && !replaces);
        power = e.hasPowerLimit || (power && !replaces);
    }
};

struct Reported {
    bool active = false;
    bool uncertain = false;
    DesiredSettings intent{};
};

#if defined(_WIN32)
inline Reported reported_by_windows(bool restoreFailurePublished) {
    Reported r;
    r.uncertain = restoreFailurePublished;
    r.active = g_serviceHasActiveDesired;
    r.intent = g_serviceActiveDesired;
    return r;
}
#else
template <class Host>
inline Reported reported_by_linux(const Host& host) {
    Reported r;
    r.active = host.ctl.hasActiveDesired;
    r.uncertain = host.ctl.stateUncertain || linux_daemon_unverified_domains(host.ctl) != 0;
    r.intent = host.ctl.activeDesired;
    return r;
}
#endif

// After every operation, successful or not.
inline int check_reported_state(const gc_sim::VirtualGpuDevice& gpu, const gc_sim::RefDomainState& model,
                                const Unverified& unverified, const Reported& reported, char* why, size_t size) {
    if (reported.uncertain && !unverified.any()) {
        std::snprintf(why, size, "the service calls its state uncertain, but nothing happened to it");
        return 15568;
    }
    if (!reported.active || reported.uncertain || gpu.gpuLost) return 0;
    const DesiredSettings& d = reported.intent;
    // Vouched for means present on the GPU.
    if (d.hasMemOffset && gpu.profile.modernClockOffsetsApi && gpu.scalarMemOffsetP0EffMHz != d.memOffsetMHz * 2) {
        std::snprintf(why, size, "memory offset %d MHz is reported, the GPU has %d effective", d.memOffsetMHz,
                      gpu.scalarMemOffsetP0EffMHz);
        return 15569;
    }
    if (d.hasPowerLimit && gpu.profile.powerSupported) {
        long long want = (long long)gpu.profile.powerDefaultMw * d.powerLimitPct / 100;
        if (want < gpu.profile.powerMinMw) want = gpu.profile.powerMinMw;
        if (want > gpu.profile.powerMaxMw) want = gpu.profile.powerMaxMw;
        const long long delta = (long long)gpu.powerLimitMw - want;
        if (delta > 1500 || delta < -1500) {
            std::snprintf(why, size, "power limit %d%% is reported, the GPU has %u mW", d.powerLimitPct, gpu.powerLimitMw);
            return 15569;
        }
    }
    bool explicitPoint = false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) explicitPoint = explicitPoint || d.hasCurvePoint[ci];
    if (d.hasGpuOffset && !explicitPoint) {
        const int end = d.hasLock && d.lockMode != LOCK_MODE_NONE ? d.lockCi : gpu.profile.pointCount;
        const int bin = (int)(gpu.profile.boostBinStepKHz / 1000u) + 2;
        for (int ci = d.gpuOffsetExcludeLowCount; ci < end; ++ci) {
            if (!gpu.profile.stockBaseKHz[ci] || (model.floorLeftAlone && gc_sim::ref_in_flat_floor(gpu, ci))) continue;
            const int offset = gc_sim::ref_effective_gpu_offset_mhz_at(gpu, ci);
            if (offset < d.gpuOffsetMHz - bin || offset > d.gpuOffsetMHz + bin) {
                std::snprintf(why, size, "GPU offset %d MHz (exclude %d) is reported, VF point %d has %d", d.gpuOffsetMHz,
                              d.gpuOffsetExcludeLowCount, ci, offset);
                return 15569;
            }
        }
    }
    // What the requests asked for, as long as nothing interfered.
    if (model.active && !model.uncertain && !model.emergencyFanOnly && !unverified.any() &&
        ((d.hasMemOffset != 0) != model.hasMemOffset || // (an owned offset of 0 and none at all are the same)
         (d.hasGpuOffset ? d.gpuOffsetMHz : 0) != (model.hasGpuOffset ? model.gpuOffsetMHz : 0) ||
         (model.hasMemOffset && d.memOffsetMHz != model.memDisplayMHz))) {
        std::snprintf(why, size, "reported offset %d/%d memory %d/%d, requested %d/%d memory %d/%d", (int)d.hasGpuOffset,
                      d.gpuOffsetMHz, (int)d.hasMemOffset, d.memOffsetMHz, model.hasGpuOffset ? 1 : 0, model.gpuOffsetMHz,
                      model.hasMemOffset ? 1 : 0, model.memDisplayMHz);
        return 15571;
    }
    return 0;
}

}  // namespace fuzz_model

struct FuzzCampaignStats {
    long long appliesAttempted = 0, appliesSucceeded = 0, appliesRejected = 0, prewriteRefusals = 0;
    long long memFaultsTriggered = 0, fanEmergencyHolds = 0, uncertainTransitions = 0, partialRepairs = 0;
    long long resumesRun = 0, resetsRun = 0, restarts = 0, invalidRefused = 0;
    long long family[5] = {}, op[14] = {};
    long long offsetUp = 0, offsetDown = 0, offsetZero = 0, selective = 0, uniform = 0;
    long long flatten = 0, hard = 0, fanFixed = 0, fanCurve = 0, fanAuto = 0;
    long long scopeLegacy = 0, scopeUpdate = 0, scopeReplace = 0;

    void note_request(const DesiredSettings& d) {
        if (d.hasGpuOffset) {
            ++(d.gpuOffsetMHz > 0 ? offsetUp : d.gpuOffsetMHz < 0 ? offsetDown : offsetZero);
            ++(d.gpuOffsetExcludeLowCount > 0 ? selective : uniform);
        }
        if (d.hasLock) ++(d.lockMode == LOCK_MODE_HARD ? hard : flatten);
        if (d.hasFan) ++(d.fanAuto ? fanAuto : d.fanMode == FAN_MODE_CURVE ? fanCurve : fanFixed);
        ++(d.applicationScope == DESIRED_SCOPE_UPDATE_INCLUDED ? scopeUpdate :
           d.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE ? scopeReplace : scopeLegacy);
    }

    bool covered(int sequences, bool extended, char* missing, size_t size) const {
        const long long floor = sequences / 64;  // rare combinations still show up
        size_t used = 0;
        bool ok = true;
        const auto need = [&](const char* name, long long seen) {
            if (seen >= floor) return;
            ok = false;
            if (used < size) used += (size_t)std::snprintf(missing + used, size - used, " %s=%lld", name, seen);
        };
        need("Turing", family[0]); need("Ampere", family[1]); need("Lovelace", family[2]);
        need("Blackwell", family[3]); need("Pascal", family[4]);
        for (int i = 0; i < (extended ? 14 : 10); ++i) need("operation", op[i]);
        need("ok", appliesSucceeded); need("offset-up", offsetUp); need("offset-down", offsetDown);
        need("selective", selective); need("uniform", uniform); need("flatten", flatten); need("hard", hard);
        need("fan-fixed", fanFixed); need("fan-curve", fanCurve); need("fan-auto", fanAuto);
        need("memory-fault", memFaultsTriggered); need("reset", resetsRun); need("resume", resumesRun);
        if (sequences >= 256) { need("emergency", fanEmergencyHolds * 8); need("refusal", prewriteRefusals * 8); need("partial-repair", partialRepairs * 8); }
        if (extended) {
            need("scope-update", scopeUpdate); need("scope-replace", scopeReplace);
            need("invalid", invalidRefused); need("restart", restarts);
        }
        return ok;
    }
};

#endif  // GREEN_CURVE_TESTS_INTEGRATED_FUZZ_MODEL_H
