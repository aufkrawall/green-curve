// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_backend_nvml_write.cpp — the NVML write helpers of the Linux backend
// (clock-domain offsets, power limit, fan policy/duty) plus the range queries
// they depend on.  Split out of linux_backend.cpp to keep that file under the
// project size guideline; it is #included there, not compiled separately, and
// shares its statics (lb_log, the LinuxGpuState/NvmlApi types).
//
// Legacy clock writes retain documented grid-snap tolerance; exact recovery
// binds the observed programmable control in the included offset helper.
// Manual fan duty is verified as intent while measured tachometer values can
// lag or read zero. Each path names the readback that proves its own contract.

#include "linux_backend_clock_offsets.h"

#include "power_ratio_control.h"

static bool nvml_set_power_limit_ratio(LinuxGpuState* g, TuningPowerRatio ratio,
    unsigned int expectedDefaultMw = 0) {
    const PowerRatioControlResult r = power_ratio_control_apply(ratio,
        [&] { return power_ratio_read_nvml(g->nvml, g->nvmlDevice); },
        [&](unsigned int target) {
            return PowerRatioControlWrite{true,
                g->nvml.setPowerLimit(g->nvmlDevice, target) == NVML_SUCCESS};
        }, false, expectedDefaultMw);
    lb_log("power: ratio=%lld/%lld status=%s target=%u default=%u attempted=%d\n",
        ratio.numerator, ratio.denominator, power_ratio_control_status_text(r.plan.status),
        r.plan.targetMw, r.plan.defaultMw, r.writeAttempted ? 1 : 0);
    return r.success;
}

static bool nvml_set_power_limit_pct(LinuxGpuState* g, int pct) {
    return nvml_set_power_limit_ratio(g, tuning_power_ratio_from_percent(pct));
}

// Read the duty the driver says it intends to hold for `fan`.  Returns false
// when the driver exposes no intent getter, which the caller must distinguish
// from an intent of 0 — see fan_manual_write_confirmed().
static bool nvml_read_fan_intent(LinuxGpuState* g, unsigned int fan, int* intendedPercent) {
    NvmlApi* a = &g->nvml;
    if (!a->getTargetFanSpeed) return false;
    unsigned int target = 0;
    nvmlReturn_t r = a->getTargetFanSpeed(g->nvmlDevice, fan, &target);
    if (r != NVML_SUCCESS) {
        lb_log("fan: intent read failed for fan %u (nvml=%d)\n", fan, (int)r);
        return false;
    }
    if (intendedPercent) *intendedPercent = (int)target;
    return true;
}

static int nvml_read_fan_measured(LinuxGpuState* g, unsigned int fan) {
    NvmlApi* a = &g->nvml;
    unsigned int measured = 0;
    if (!a->getFanSpeed || a->getFanSpeed(g->nvmlDevice, fan, &measured) != NVML_SUCCESS)
        return -1;
    return (int)measured;
}

static bool nvml_set_fan(LinuxGpuState* g, int fanMode, bool fanAuto, int fanPercent,
                         unsigned int expectedFanCount = 0,
                         bool* refusedBeforeWriteOut = nullptr) {
    if (refusedBeforeWriteOut) *refusedBeforeWriteOut = false;
    NvmlApi* a = &g->nvml;
    unsigned int numFans = 0;
    if (!a->getNumFans || a->getNumFans(g->nvmlDevice, &numFans) != NVML_SUCCESS ||
        numFans == 0) {
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    if (numFans > MAX_GPU_FANS) numFans = MAX_GPU_FANS;
    const unsigned int ownedFloor =
        g->ownedFanCount > g->persistedOwnedFanCount
            ? g->ownedFanCount : g->persistedOwnedFanCount;
    const bool enforceFloor = (fanAuto || fanMode == FAN_MODE_AUTO) || !g->emergencyFanWriteActive;
    const unsigned int minRequiredFans =
        (enforceFloor && ownedFloor > expectedFanCount) ? ownedFloor : expectedFanCount;
    if ((expectedFanCount > 0 && numFans != expectedFanCount) ||
        (minRequiredFans > 0 && numFans < minRequiredFans)) {
        lb_log("fan: fan count mismatch (reported=%u expected=%u owned=%u persisted=%u); refusing incomplete fan write\n",
               numFans, expectedFanCount, g->ownedFanCount, g->persistedOwnedFanCount);
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    bool ok = true;
    if (fanAuto || fanMode == FAN_MODE_AUTO) {
        for (unsigned int f = 0; f < numFans; f++) {
            bool fanOk = false;
            if (a->setDefaultFanSpeed)
                fanOk = a->setDefaultFanSpeed(g->nvmlDevice, f) == NVML_SUCCESS;
            else if (a->setFanControlPolicy)
                fanOk = a->setFanControlPolicy(g->nvmlDevice, f,
                    NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) == NVML_SUCCESS;
            unsigned int policy = 0;
            fanOk = fanOk && a->getFanControlPolicy &&
                    a->getFanControlPolicy(g->nvmlDevice, f, &policy) == NVML_SUCCESS &&
                    policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
            if (!fanOk) lb_log("fan: auto restore failed for fan %u\n", f);
            ok &= fanOk;
        }
        unsigned int verifyFans = 0;
        if (ok && (a->getNumFans(g->nvmlDevice, &verifyFans) != NVML_SUCCESS ||
                   verifyFans == 0 || verifyFans > MAX_GPU_FANS ||
                   verifyFans != numFans ||
                   verifyFans < minRequiredFans ||
                   (expectedFanCount > 0 && verifyFans != expectedFanCount))) {
            lb_log("fan: post-auto fan count mismatch (before=%u after=%u expected=%u owned=%u)\n",
                   numFans, verifyFans, expectedFanCount, g->ownedFanCount);
            ok = false;
        }
        if (ok) g->ownedFanCount = 0;
        // Handing the fan back ends the manual episode: the next manual duty is
        // a transition again and must be logged.
        g->fanWriteLogged = false;
        return ok;
    }
    // Fixed (and the initial set for curve mode; the daemon reasserts curve).
    if (!a->setFanSpeed) {
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    if (!g->emergencyFanWriteActive && g->persistedOwnedFanCount > 0 &&
        numFans > g->persistedOwnedFanCount) {
        lb_log("fan: live fan count %u exceeds durable fan ownership count %u; "
               "refusing manual fan write\n", numFans, g->persistedOwnedFanCount);
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    if (g->emergencyFanWriteActive && g->onEmergencyFanCount)
        g->onEmergencyFanCount(numFans, g->onEmergencyFanCountOpaque);
    if (numFans > g->ownedFanCount) g->ownedFanCount = numFans;
    int requestedPercent = fanPercent;
    int effectivePercent = fan_manual_effective_percent(
        requestedPercent, g->fanMinPct, g->fanMaxPct, g->fanRangeKnown);
    for (unsigned int f = 0; f < numFans; f++) {
        // Mirror the Windows order: take manual policy first, then set the
        // duty.  nvmlDeviceSetFanSpeed_v2 flips the policy by itself on current
        // drivers, but an explicit, verified policy write keeps the failure
        // attributable when it does not.
        if (a->setFanControlPolicy) {
            nvmlReturn_t pr = a->setFanControlPolicy(g->nvmlDevice, f, NVML_FAN_POLICY_MANUAL);
            if (pr != NVML_SUCCESS)
                lb_log("fan: manual policy write failed for fan %u (nvml=%d); "
                       "relying on the speed write to switch policy\n", f, (int)pr);
        }
        nvmlReturn_t sr = a->setFanSpeed(g->nvmlDevice, f, (unsigned int)effectivePercent);
        bool fanOk = sr == NVML_SUCCESS;
        int intended = 0;
        bool intendedKnown = false;
        int measured = -1;
        if (fanOk) {
            intendedKnown = nvml_read_fan_intent(g, f, &intended);
            measured = nvml_read_fan_measured(g, f);
            // The measured duty is telemetry: it reads 0 for as long as the
            // zero-RPM fan stop holds and overshoots while the fan spins up.
            // Verifying against it rejected every accepted write on an idle
            // GPU, which is what broke manual fan control on Linux outright.
            fanOk = fan_manual_write_confirmed(effectivePercent,
                measured < 0 ? 0 : measured, intended, intendedKnown);
        }
        if (!fanOk) {
            lb_log("fan: fixed write/readback failed for fan %u "
                   "(set=%d nvml=%d intent=%s%d measured=%d)\n",
                   f, effectivePercent, (int)sr,
                   intendedKnown ? "" : "unknown:", intended, measured);
        }
        ok &= fanOk;
    }
    // Transition-only: a failure, a recovery, or a new duty is logged; the
    // per-poll curve re-assertion of an unchanged duty is not.  The gate is on
    // the *effective* duty, so a curve wandering across 27/28/29% while the
    // driver floor pins all three at 30% does not produce a line per poll —
    // nothing about the hardware state changed.
    if (!g->fanWriteLogged || g->lastLoggedFanPercent != effectivePercent ||
        g->lastLoggedFanOk != ok) {
        if (effectivePercent != requestedPercent) {
            lb_log("fan: set fixed %d%% across %u fan(s) ok=%d "
                   "(requested %d%%, clamped by the driver range %d..%d%%)\n",
                   effectivePercent, numFans, ok ? 1 : 0, requestedPercent,
                   g->fanMinPct, g->fanMaxPct);
        } else {
            lb_log("fan: set fixed %d%% across %u fan(s) ok=%d\n", effectivePercent, numFans, ok ? 1 : 0);
        }
        g->lastLoggedFanPercent = effectivePercent;
        g->lastLoggedFanOk = ok;
        g->fanWriteLogged = true;
    }
    return ok;
}

static void nvml_query_ranges(LinuxGpuState* g) {
    NvmlApi* a = &g->nvml;
    NvmlClockOffsetReadback gpu =
        nvml_read_clock_offset(g, NVML_CLOCK_GRAPHICS);
    if (gpu.rangeValid) {
        g->gpuOffsetMinMHz = gpu.minMHz;
        g->gpuOffsetMaxMHz = gpu.maxMHz;
        const VfOffsetRange scalarRange = vf_offset_range_from_probe(
            true, gpu.minMHz * 1000, gpu.maxMHz * 1000);
        const VfOffsetRange vfRange = vf_offset_range_for_vf_points(scalarRange);
        if (!g->curveOffsetRangeKnown || g->curveOffsetMinKHz != vfRange.minKHz ||
            g->curveOffsetMaxKHz != vfRange.maxKHz) {
            g->curveOffsetMinKHz = vfRange.minKHz;
            g->curveOffsetMaxKHz = vfRange.maxKHz;
            g->curveOffsetRangeKnown = true;
            if (vf_offset_range_was_neg_widened(scalarRange, vfRange)) {
                lb_log("vf_offset_range: widened VF negative floor from scalar %d..%d kHz to %d..%d kHz\n",
                       scalarRange.minKHz, scalarRange.maxKHz, vfRange.minKHz, vfRange.maxKHz);
            }
        }
    }
    NvmlClockOffsetReadback memory =
        nvml_read_clock_offset(g, NVML_CLOCK_MEM);
    if (memory.rangeValid) {
        // NVML reports effective MHz; the published range is display MHz
        // (matches Windows, which halves in main_runtime_nvml.cpp).
        int displayMinMHz =
            nvml_mem_display_mhz_from_effective_mhz(memory.minMHz);
        int displayMaxMHz =
            nvml_mem_display_mhz_from_effective_mhz(memory.maxMHz);
        if (displayMinMHz != g->memOffsetMinMHz ||
            displayMaxMHz != g->memOffsetMaxMHz) {
            lb_log("mem: driver effective range %d..%d -> display %d..%d MHz\n",
                   memory.minMHz, memory.maxMHz, displayMinMHz, displayMaxMHz);
        }
        g->memOffsetMinMHz = displayMinMHz;
        g->memOffsetMaxMHz = displayMaxMHz;
    }
    if (a->getPowerConstraints) {
        unsigned int pmin = 0, pmax = 0;
        if (a->getPowerConstraints(g->nvmlDevice, &pmin, &pmax) == NVML_SUCCESS) {
            g->powerLimitMinmW = (int)pmin; g->powerLimitMaxmW = (int)pmax;
        }
    }
    if (a->getPowerDefaultLimit) {
        unsigned int d = 0;
        if (a->getPowerDefaultLimit(g->nvmlDevice, &d) == NVML_SUCCESS) g->powerLimitDefaultmW = (int)d;
    }
    if (a->getMinMaxFanSpeed) {
        // Logged only on a transition: nvml_query_ranges() runs on every
        // backend refresh, and an unconditional line here would bury the
        // journal under one duplicate per telemetry poll (F-15-011).
        unsigned int fmin = 0, fmax = 0;
        bool known = a->getMinMaxFanSpeed(g->nvmlDevice, &fmin, &fmax) == NVML_SUCCESS &&
                     fmax > 0 && fmax <= 100 && fmin <= fmax;
        bool changed = known != g->fanRangeKnown ||
                       (known && ((int)fmin != g->fanMinPct || (int)fmax != g->fanMaxPct));
        if (known) {
            g->fanMinPct = (int)fmin;
            g->fanMaxPct = (int)fmax;
        }
        g->fanRangeKnown = known;
        if (changed) {
            if (known) lb_log("fan: driver duty range %u..%u%%\n", fmin, fmax);
            else lb_log("fan: driver duty range unavailable; manual writes are unclamped\n");
        }
    }
}
