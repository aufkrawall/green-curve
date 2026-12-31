// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Linux backend fan setters and maintenance probes used by the daemon fan
// worker.  Included at the end of linux_backend_mutation.cpp, after nvml_set_fan
// and the fan maintenance policy are visible.
#ifndef GREEN_CURVE_LINUX_BACKEND_FAN_CONTROL_H
#define GREEN_CURVE_LINUX_BACKEND_FAN_CONTROL_H

bool linux_backend_set_curve_fan_percent(LinuxGpuState* g, unsigned int percent) {
    if (!g || percent > 100) return false;
    return nvml_set_fan(g, FAN_MODE_FIXED, false, (int)percent);
}

bool linux_backend_set_fan_auto(LinuxGpuState* g) {
    return g && nvml_set_fan(g, FAN_MODE_AUTO, true, 0);
}

bool linux_backend_emergency_fan_handback(LinuxGpuState* g,
                                          FanEmergencyHandbackReport* reportOut) {
    FanEmergencyHandbackReport empty = {};
    if (reportOut) *reportOut = empty;
    if (!g || !g->nvmlDevice) {
        empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        snprintf(empty.summary, sizeof(empty.summary), "GPU handle unavailable for emergency fan handback");
        if (reportOut) *reportOut = empty;
        return false;
    }
    NvmlApi* a = &g->nvml;
    unsigned int numFans = 0;
    // Every fan this process or the durable marker drove must be accounted for.
    const unsigned int ownedFloor = g->ownedFanCount > g->persistedOwnedFanCount
        ? g->ownedFanCount : g->persistedOwnedFanCount;
    if (!a->getNumFans) {
        empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        snprintf(empty.summary, sizeof(empty.summary), "fan count API missing for emergency handback");
        if (reportOut) *reportOut = empty;
        return false;
    }
    const nvmlReturn_t countRc = a->getNumFans(g->nvmlDevice, &numFans);
    if (countRc == NVML_SUCCESS) {
        linux_backend_note_fan_count(g, numFans);
    } else if (g->lastKnownFanCountValid && g->lastKnownFanCount > 0 &&
               g->selectedGpu.valid && g->lastKnownFanCountGpu.valid &&
               linux_gpu_identity_matches(&g->lastKnownFanCountGpu, &g->selectedGpu)) {
        numFans = g->lastKnownFanCount;
        lb_log("fan emergency handback: getNumFans failed (%d); using last-known count=%u for verified GPU\n",
               (int)countRc, numFans);
    } else {
        empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        snprintf(empty.summary, sizeof(empty.summary),
                 "fan count unavailable for emergency handback (nvml=%d cached=%u)",
                 (int)countRc, g->lastKnownFanCountValid ? g->lastKnownFanCount : 0u);
        if (reportOut) *reportOut = empty;
        return false;
    }
    if (numFans == 0 && ownedFloor > 0) {
        empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        snprintf(empty.summary, sizeof(empty.summary), "driver reports no fans but %u are owned", ownedFloor);
        if (reportOut) *reportOut = empty;
        return false;
    }
    if (numFans == 0) {
        empty.outcome = FAN_HANDBACK_OUTCOME_ABSENT;
        snprintf(empty.summary, sizeof(empty.summary), "no controllable fans");
        if (reportOut) *reportOut = empty;
        g->fanWriteLogged = false;
        return true;
    }
    if (numFans > MAX_GPU_FANS) numFans = MAX_GPU_FANS;
    // A fan the driver no longer lists cannot be returned; the visible ones
    // then cool for it instead of going to Auto.
    const bool undercounted = numFans < ownedFloor;
    if (undercounted)
        lb_log("fan emergency handback: driver lists %u fan(s) but %u are owned; cooling the visible ones\n",
               numFans, ownedFloor);
    auto tryAutoEx = [&](unsigned int fan) -> FanHandbackAutoResult {
        FanHandbackAutoResult res = {};
        nvmlReturn_t defRc = NVML_ERROR_NOT_SUPPORTED;
        nvmlReturn_t polRc = NVML_ERROR_NOT_SUPPORTED;
        if (a->setDefaultFanSpeed) {
            res.defaultWriteAttempted = true;
            defRc = a->setDefaultFanSpeed(g->nvmlDevice, fan);
            res.defaultWriteOk = (defRc == NVML_SUCCESS);
        }
        if (a->setFanControlPolicy) {
            polRc = a->setFanControlPolicy(g->nvmlDevice, fan,
                NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
            fan_handback_note_auto_policy(&res, polRc);
        }
        res.accepted = res.defaultWriteOk || res.policyWriteOk;
        if (!res.accepted) {
            lb_log("fan emergency handback: fan %u auto failed (default=%d policy=%d)\n",
                   fan, (int)defRc, (int)polRc);
        } else if (res.policyWriteAttempted && !res.policyWriteOk) {
            lb_log("fan emergency handback: fan %u auto setter conflict (default=%d policy=%d)\n",
                   fan, (int)defRc, (int)polRc);
        }
        return res;
    };
    auto tryEmergency = [&](unsigned int fan, int pct) -> FanHandbackEmergencyResult {
        FanHandbackEmergencyResult res = {};
        if (!a->setFanSpeed) return res;
        if (g->onEmergencyFanCount) g->onEmergencyFanCount(numFans, g->onEmergencyFanCountOpaque);
        if (numFans > g->ownedFanCount) g->ownedFanCount = numFans;
        if (a->setFanControlPolicy) {
            res.policyWriteAttempted = true;
            nvmlReturn_t pr = a->setFanControlPolicy(g->nvmlDevice, fan, NVML_FAN_POLICY_MANUAL);
            res.policyWriteOk = (pr == NVML_SUCCESS);
            if (!res.policyWriteOk) {
                lb_log("fan emergency handback: fan %u manual policy failed (%d); attempting speed %d%%\n",
                       fan, (int)pr, pct);
            }
        }
        nvmlReturn_t sr = a->setFanSpeed(g->nvmlDevice, fan, (unsigned int)pct);
        res.dutyWriteOk = (sr == NVML_SUCCESS);
        if (!res.dutyWriteOk) {
            lb_log("fan emergency handback: fan %u emergency %d%% failed (%d)\n",
                   fan, pct, (int)sr);
        }
        return res;
    };
    auto readFan = [&](unsigned int fan) -> FanHandbackReadResult {
        FanHandbackReadResult rd = {};
        if (a->getFanControlPolicy) {
            unsigned int policy = 0;
            const nvmlReturn_t pr = a->getFanControlPolicy(g->nvmlDevice, fan, &policy);
            if (pr == NVML_SUCCESS) {
                rd.readOk = true;
                rd.policyKnown = true;
                rd.isAuto = (policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
                rd.isManual = (policy == NVML_FAN_POLICY_MANUAL);
            } else if (fan_policy_api_absent(pr)) {
                rd.readOk = true;
                rd.policyUnsupported = true;
            }
        } else {
            rd.readOk = true;
            rd.policyUnsupported = true;
        }
        if (a->getTargetFanSpeed) {
            unsigned int tgt = 0;
            if (a->getTargetFanSpeed(g->nvmlDevice, fan, &tgt) == NVML_SUCCESS) {
                rd.readOk = true;
                rd.targetKnown = true;
                rd.targetPct = (int)tgt;
            }
        }
        if (a->getFanSpeed) {
            unsigned int pct = 0;
            if (a->getFanSpeed(g->nvmlDevice, fan, &pct) == NVML_SUCCESS) {
                rd.readOk = true;
                rd.measuredKnown = true;
                rd.measuredPct = (int)pct;
            }
        }
        return rd;
    };
    FanEmergencyHandbackReport report = fan_emergency_handback_execute_ex2(
        numFans, g->fanMinPct, g->fanMaxPct, g->fanRangeKnown,
        tryAutoEx, tryEmergency, readFan, undercounted);
    unsigned int countAfter = numFans;
    if (undercounted && fan_emergency_handback_is_safe(report.outcome)) {
        // Nobody knows what the missing fan does, whatever the listed ones reached
        // and however their number was found.
        report.outcome = FAN_HANDBACK_OUTCOME_PARTIAL;
        snprintf(report.summary, sizeof(report.summary),
                 "only %u of %u owned fan(s) reachable (auto=%u cooling=%u)", numFans, ownedFloor,
                 report.autoVerifiedCount, report.emergencyVerifiedCount);
    } else if (countRc == NVML_SUCCESS && fan_emergency_handback_is_fully_auto(report.outcome) &&
        (a->getNumFans(g->nvmlDevice, &countAfter) != NVML_SUCCESS || countAfter != numFans)) {
        report.outcome = FAN_HANDBACK_OUTCOME_PARTIAL;
        snprintf(report.summary, sizeof(report.summary),
                 "driver took %u fan(s) back (listed now: %u)", numFans, countAfter);
    }
    const bool autoVerified = fan_emergency_handback_is_fully_auto(report.outcome);
    if (autoVerified) {
        g->fanWriteLogged = false;
        g->ownedFanCount = 0;
    }
    if (reportOut) *reportOut = report;
    lb_log("fan emergency handback: outcome=%s %s\n",
           fan_emergency_handback_outcome_name(report.outcome), report.summary);
    return autoVerified;
}

FanFixedMaintenanceDecision linux_backend_fixed_fan_check(LinuxGpuState* g,
                                                          int requestedPercent) {
    FanFixedMaintenanceDecision result = {false, false, "holding"};
    if (!g || !g->nvml.getNumFans) {
        result.failure = true;
        result.reason = "fan count unavailable";
        return result;
    }
    unsigned int fanCount = 0;
    if (g->nvml.getNumFans(g->nvmlDevice, &fanCount) != NVML_SUCCESS || fanCount == 0) {
        result.failure = true;
        result.reason = "fan count unreadable";
        return result;
    }
    if (fanCount > MAX_GPU_FANS) fanCount = MAX_GPU_FANS;
    const unsigned int ownedFloor =
        g->ownedFanCount > g->persistedOwnedFanCount
            ? g->ownedFanCount : g->persistedOwnedFanCount;
    if (ownedFloor > 0 && fanCount < ownedFloor) {
        result.failure = true;
        result.reason = "fan count below owned fan count";
        return result;
    }
    // Compare against the duty the write actually sets, after the driver-range
    // clamp, so a fan whose floor is above the request does not look drifted.
    int effective = fan_manual_effective_percent(requestedPercent, g->fanMinPct,
        g->fanMaxPct, g->fanRangeKnown);
    for (unsigned int fan = 0; fan < fanCount; ++fan) {
        FanFixedMaintenanceInputs in = {};
        in.fixedModeActive = true;
        in.targetPercent = effective;
        unsigned int policy = 0;
        in.policyKnown = g->nvml.getFanControlPolicy &&
            g->nvml.getFanControlPolicy(g->nvmlDevice, fan, &policy) == NVML_SUCCESS;
        in.policyManual = in.policyKnown && policy == NVML_FAN_POLICY_MANUAL;
        unsigned int intent = 0;
        in.intentKnown = g->nvml.getTargetFanSpeed &&
            g->nvml.getTargetFanSpeed(g->nvmlDevice, fan, &intent) == NVML_SUCCESS;
        in.intentPercent = (int)intent;
        FanFixedMaintenanceDecision d = fan_fixed_maintenance_decide(in);
        if (d.failure) return d;
        if (d.write && !result.write) result = d;
    }
    return result;
}

bool linux_backend_fan_stall_sample(LinuxGpuState* g, FanStallFanSample* samples,
                                    unsigned int* fanCountOut) {
    if (fanCountOut) *fanCountOut = 0;
    if (!g || !samples || !g->nvml.getNumFans) return false;
    unsigned int fanCount = 0;
    if (g->nvml.getNumFans(g->nvmlDevice, &fanCount) != NVML_SUCCESS) return false;
    if (fanCount > MAX_GPU_FANS) fanCount = MAX_GPU_FANS;
    for (unsigned int fan = 0; fan < fanCount; ++fan) {
        FanStallFanSample s = {};
        unsigned int value = 0;
        s.policyKnown = g->nvml.getFanControlPolicy &&
            g->nvml.getFanControlPolicy(g->nvmlDevice, fan, &value) == NVML_SUCCESS;
        s.policyManual = s.policyKnown && value == NVML_FAN_POLICY_MANUAL;
        value = 0;
        s.intentKnown = g->nvml.getTargetFanSpeed &&
            g->nvml.getTargetFanSpeed(g->nvmlDevice, fan, &value) == NVML_SUCCESS;
        s.intentPercent = (int)value;
        value = 0;
        s.dutyKnown = g->nvml.getFanSpeed &&
            g->nvml.getFanSpeed(g->nvmlDevice, fan, &value) == NVML_SUCCESS;
        s.reportedDuty = (int)value;
        if (g->nvml.getFanSpeedRpm) {
            nvmlFanSpeedInfo_t info = {};
            info.version = nvmlFanSpeedInfo_v1;
            info.fan = fan;
            s.rpmKnown = g->nvml.getFanSpeedRpm(g->nvmlDevice, &info) == NVML_SUCCESS;
            s.rpm = s.rpmKnown ? info.speed : 0u;
        }
        samples[fan] = s;
    }
    if (fanCountOut) *fanCountOut = fanCount;
    return true;
}

bool linux_backend_fans_are_auto(LinuxGpuState* g) {
    if (!g || !g->nvml.getNumFans || !g->nvml.getFanControlPolicy) return false;
    unsigned int fanCount = 0;
    if (g->nvml.getNumFans(g->nvmlDevice, &fanCount) != NVML_SUCCESS ||
        fanCount == 0) return false;
    if (fanCount > MAX_GPU_FANS) fanCount = MAX_GPU_FANS;
    const unsigned int ownedFloor =
        g->ownedFanCount > g->persistedOwnedFanCount
            ? g->ownedFanCount : g->persistedOwnedFanCount;
    if (ownedFloor > 0 && fanCount < ownedFloor) return false;
    for (unsigned int fan = 0; fan < fanCount; ++fan) {
        unsigned int policy = 0;
        if (g->nvml.getFanControlPolicy(g->nvmlDevice, fan, &policy) !=
                NVML_SUCCESS ||
            policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) {
            return false;
        }
    }
    return true;
}

#endif  // GREEN_CURVE_LINUX_BACKEND_FAN_CONTROL_H
