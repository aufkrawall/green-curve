// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// nvml_read_fans(): one complete read of every fan (count, duty range,
// policy, intended and measured duty, tach, cooler signal) with per-fan
// validity, split out of main_runtime_nvml.cpp (size ratchet), which
// includes it in place.

static bool nvml_read_fans_for_count(char* detail, size_t detailSize, unsigned int expectedCount) {
    if (!nvml_ensure_ready()) {
        set_message(detail, detailSize, "NVML not ready");
        return false;
    }

    memset(g_app.fanPercent, 0, sizeof(g_app.fanPercent));
    memset(g_app.fanTargetPercent, 0, sizeof(g_app.fanTargetPercent));
    memset(g_app.fanRpm, 0, sizeof(g_app.fanRpm));
    memset(g_app.fanPolicy, 0, sizeof(g_app.fanPolicy));
    memset(g_app.fanControlSignal, 0, sizeof(g_app.fanControlSignal));
    memset(g_app.fanTargetMask, 0, sizeof(g_app.fanTargetMask));
    memset(&g_app.readback.fan, 0, sizeof(g_app.readback.fan));
    g_app.fanCount = 0;
    g_app.fanMinPct = 0;
    g_app.fanMaxPct = 100;
    g_app.fanRangeKnown = false;
    g_app.fanIsAuto = false;

    if (!g_nvml_api.getNumFans) {
        set_message(detail, detailSize, "nvmlDeviceGetNumFans missing");
        return false;
    }

    unsigned int count = 0;
    nvmlReturn_t r = g_nvml_api.getNumFans(g_app.nvmlDevice, &count);
    if (r != NVML_SUCCESS || count == 0) {
        if (!g_app.fanSupported && r == NVML_SUCCESS && count == 0) g_app.fanIsAuto = true;
        set_message(detail, detailSize, "%s", nvml_err_name(r));
        return false;
    }

    if (expectedCount != 0 && count != expectedCount) {
        set_message(detail, detailSize, "Fan count changed from %u to %u", expectedCount, count);
        return false;
    }
    g_app.fanSupported = true;
    g_app.fanCount = count > MAX_GPU_FANS ? MAX_GPU_FANS : count;

    if (g_nvml_api.getMinMaxFanSpeed) {
        unsigned int mn = 0, mx = 0;
        if (g_nvml_api.getMinMaxFanSpeed(g_app.nvmlDevice, &mn, &mx) == NVML_SUCCESS) {
            g_app.fanMinPct = mn;
            g_app.fanMaxPct = mx;
            g_app.fanRangeKnown = true;
        }
    }

    bool allAuto = true;
    for (unsigned int fan = 0; fan < g_app.fanCount; fan++) {
        bool policyKnown = false;
        if (g_nvml_api.getFanControlPolicy) {
            unsigned int pol = 0;
            const nvmlReturn_t pr = g_nvml_api.getFanControlPolicy(g_app.nvmlDevice, fan, &pol);
            if (pr == NVML_SUCCESS) {
                g_app.fanPolicy[fan] = pol;
                g_app.readback.fan.policy[fan] = policyKnown = true;
                if (pol != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) allAuto = false;
            } else if (pr == NVML_ERROR_NOT_SUPPORTED) {
                g_app.readback.fan.policyUnsupported[fan] = true;
            } else {
                // Operational read failure: never assume driver Auto.
                allAuto = false;
            }
        } else {
            g_app.readback.fan.policyUnsupported[fan] = true;
        }
        bool isAutoForFan = true;
        if (policyKnown) {
            unsigned int pol = g_app.fanPolicy[fan];
            isAutoForFan = (pol == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
        }
        if (g_nvml_api.getFanSpeed) {
            unsigned int pct = 0;
            if (g_nvml_api.getFanSpeed(g_app.nvmlDevice, fan, &pct) == NVML_SUCCESS) {
                g_app.fanPercent[fan] = pct;
                g_app.readback.fan.measured[fan] = true;
            }
        }
        bool shouldReadTarget = !policyKnown
            ? (g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive || g_app.activeFanMode != FAN_MODE_AUTO)
            : !isAutoForFan;
        if (g_nvml_api.getTargetFanSpeed && shouldReadTarget) {
            unsigned int target = 0;
            if (g_nvml_api.getTargetFanSpeed(g_app.nvmlDevice, fan, &target) == NVML_SUCCESS) {
                g_app.fanTargetPercent[fan] = target;
                g_app.readback.fan.target[fan] = true;
                if (!policyKnown && target > 0) allAuto = false;
            }
        }
        if (g_nvml_api.getFanSpeedRpm) {
            nvmlFanSpeedInfo_t info = {};
            info.version = nvmlFanSpeedInfo_v1;
            info.fan = fan;
            if (g_nvml_api.getFanSpeedRpm(g_app.nvmlDevice, &info) == NVML_SUCCESS) {
                g_app.fanRpm[fan] = info.speed;
                g_app.readback.fan.rpm[fan] = true;
            }
        }
        if (g_nvml_api.getCoolerInfo) {
            nvmlCoolerInfo_t info = {};
            info.version = nvmlCoolerInfo_v1;
            info.index = fan;
            if (g_nvml_api.getCoolerInfo(g_app.nvmlDevice, &info) == NVML_SUCCESS) {
                g_app.fanControlSignal[fan] = info.signalType;
                g_app.fanTargetMask[fan] = info.target;
            }
        }
    }
    g_app.fanIsAuto = allAuto;
    // A completed read: the stall check reuses it instead of reading again.
    g_app.fanReadSerial++;
    return true;
}

static bool nvml_read_fans(char* detail, size_t detailSize) {
    return nvml_read_fans_for_count(detail, detailSize, 0);
}

static bool nvml_read_controllable_fan_count(unsigned int* count, char* detail, size_t detailSize) {
    *count = 0;
    const nvmlReturn_t result = g_nvml_api.getNumFans
        ? g_nvml_api.getNumFans(g_app.nvmlDevice, count) : NVML_ERROR_NOT_SUPPORTED;
    if (result != NVML_SUCCESS) {
        set_message(detail, detailSize, "Fan count unavailable: %s", nvml_err_name(result));
        return false;
    }
    if (*count == 0 || *count > MAX_GPU_FANS) {
        set_message(detail, detailSize, "Unsupported fan count: %u", *count);
        return false;
    }
    return true;
}

static bool live_fan_policy_readback_complete() {
    return g_app.fanSupported && g_app.fanCount > 0 &&
        all_fans_known(g_app.readback.fan.policy, g_app.fanCount);
}

static bool live_fan_policy_readback_unsupported() {
    return g_app.fanSupported && g_app.fanCount > 0 &&
        all_fans_known(g_app.readback.fan.policyUnsupported, g_app.fanCount);
}

static bool nvml_set_fan_auto(char* detail, size_t detailSize) {
    if (!nvml_ensure_ready() || !g_app.fanSupported || (!g_nvml_api.setDefaultFanSpeed && !g_nvml_api.setFanControlPolicy)) {
        set_message(detail, detailSize, "Fan auto unsupported");
        return false;
    }
    unsigned int count = 0;
    if (!nvml_read_controllable_fan_count(&count, detail, detailSize)) return false;
    bool allWritesSucceeded = true;
    for (unsigned int fan = 0; fan < count; fan++) {
        nvmlReturn_t defaultResult = NVML_ERROR_NOT_SUPPORTED;
        nvmlReturn_t policyResult = NVML_ERROR_NOT_SUPPORTED;
        char phase[128] = {};
        if (g_nvml_api.setDefaultFanSpeed) {
            StringCchPrintfA(phase, ARRAY_COUNT(phase), "Fan auto default write: fan=%u", fan);
            set_last_apply_phase(phase);
            defaultResult = g_nvml_api.setDefaultFanSpeed(g_app.nvmlDevice, fan);
        }
        if (g_nvml_api.setFanControlPolicy) {
            StringCchPrintfA(phase, ARRAY_COUNT(phase), "Fan auto policy write: fan=%u", fan);
            set_last_apply_phase(phase);
            policyResult = g_nvml_api.setFanControlPolicy(g_app.nvmlDevice, fan,
                NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
        }
        if (defaultResult != NVML_SUCCESS && policyResult != NVML_SUCCESS) {
            allWritesSucceeded = false;
            debug_log("nvml_set_fan_auto: fan=%u default=%d policy=%d\n", fan,
                      (int)defaultResult, (int)policyResult);
        }
    }
    for (int attempt = 0; attempt < 8; attempt++) {
        if (attempt > 0) Sleep(10);
        if (!nvml_read_fans_for_count(detail, detailSize, count)) continue;
        if (live_fan_policy_readback_complete() && g_app.fanIsAuto) return true;
        if (allWritesSucceeded && live_fan_policy_readback_unsupported()) {
            g_app.fanIsAuto = true;
            debug_log("nvml_set_fan_auto: fan policy readback unsupported by driver/GPU;"
                      " accepted Auto from verified writes across %u fans\n", count);
            return true;
        }
    }
    set_message(detail, detailSize, "Fan readback did not confirm driver Auto on all %u fans", count);
    debug_log("nvml_set_fan_auto: driver Auto unverified on %u fans (allWritesSucceeded=%d"
              " policyComplete=%d policyUnsupported=%d fanIsAuto=%d)\n",
        count, allWritesSucceeded ? 1 : 0, live_fan_policy_readback_complete() ? 1 : 0,
        live_fan_policy_readback_unsupported() ? 1 : 0, g_app.fanIsAuto ? 1 : 0);
    return false;
}

// Non-transactional emergency cooling handback (fan_emergency_handback_policy.h).
// Attempts driver Auto independently on every fan; any fan not verified in Auto
// independently receives emergency duty (100%, clamped to driver range). Never
// aborts on the first failed fan, never rolls back a fan that reached a safe
// state, and performs no Sleep() retries.
static bool nvml_emergency_fan_handback(FanEmergencyHandbackReport* reportOut,
                                        char* detail, size_t detailSize) {
    FanEmergencyHandbackReport empty = {};
    if (reportOut) *reportOut = empty;
    if (!nvml_ensure_ready()) {
        empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        set_message(empty.summary, sizeof(empty.summary), "NVML not ready for emergency fan handback");
        if (reportOut) *reportOut = empty;
        set_message(detail, detailSize, "%s", empty.summary);
        return false;
    }
    if (!g_app.fanSupported && g_app.fanCount == 0) {
        empty.outcome = FAN_HANDBACK_OUTCOME_ABSENT;
        set_message(empty.summary, sizeof(empty.summary), "no controllable fans");
        if (reportOut) *reportOut = empty;
        set_message(detail, detailSize, "%s", empty.summary);
        return true;
    }
    unsigned int count = 0;
    if (!nvml_read_controllable_fan_count(&count, detail, detailSize)) {
        if (g_app.fanCount > 0 && g_app.fanCount <= MAX_GPU_FANS) {
            count = g_app.fanCount;
            debug_log("nvml_emergency_fan_handback: fan count query failed; falling back to cached count=%u\n",
                count);
        } else {
            empty.outcome = FAN_HANDBACK_OUTCOME_FAILED;
            set_message(empty.summary, sizeof(empty.summary),
                detail && detail[0] ? "%s" : "fan count unavailable for emergency handback",
                detail && detail[0] ? detail : "");
            if (reportOut) *reportOut = empty;
            set_message(detail, detailSize, "%s", empty.summary);
            return false;
        }
    }
    g_app.fanSupported = true;
    g_app.fanCount = count;
    if (!g_app.fanRangeKnown && g_nvml_api.getMinMaxFanSpeed) {
        unsigned int mn = 0, mx = 0;
        if (g_nvml_api.getMinMaxFanSpeed(g_app.nvmlDevice, &mn, &mx) == NVML_SUCCESS &&
            mx > 0 && mx <= 100 && mn <= mx) {
            g_app.fanMinPct = mn;
            g_app.fanMaxPct = mx;
            g_app.fanRangeKnown = true;
        }
    }
    auto tryAutoEx = [&](unsigned int fan) -> FanHandbackAutoResult {
        FanHandbackAutoResult res = {};
        nvmlReturn_t defaultResult = NVML_ERROR_NOT_SUPPORTED;
        nvmlReturn_t policyResult = NVML_ERROR_NOT_SUPPORTED;
        if (g_nvml_api.setDefaultFanSpeed) {
            char phase[128] = {};
            StringCchPrintfA(phase, ARRAY_COUNT(phase), "Emergency handback auto default: fan=%u", fan);
            set_last_apply_phase(phase);
            res.defaultWriteAttempted = true;
            defaultResult = g_nvml_api.setDefaultFanSpeed(g_app.nvmlDevice, fan);
            res.defaultWriteOk = (defaultResult == NVML_SUCCESS);
        }
        if (g_nvml_api.setFanControlPolicy) {
            char phase[128] = {};
            StringCchPrintfA(phase, ARRAY_COUNT(phase), "Emergency handback auto policy: fan=%u", fan);
            set_last_apply_phase(phase);
            res.policyWriteAttempted = true;
            policyResult = g_nvml_api.setFanControlPolicy(g_app.nvmlDevice, fan,
                NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
            res.policyWriteOk = (policyResult == NVML_SUCCESS);
        }
        res.accepted = res.defaultWriteOk || res.policyWriteOk;
        if (!res.accepted) {
            debug_log("nvml_emergency_fan_handback: fan=%u auto failed (default=%d policy=%d)\n",
                fan, (int)defaultResult, (int)policyResult);
        } else if (res.policyWriteAttempted && !res.policyWriteOk) {
            debug_log("nvml_emergency_fan_handback: fan=%u auto setter conflict (default=%d policy=%d)\n",
                fan, (int)defaultResult, (int)policyResult);
        }
        return res;
    };
    auto tryEmergency = [&](unsigned int fan, int pct) -> FanHandbackEmergencyResult {
        FanHandbackEmergencyResult res = {};
        if (!g_nvml_api.setFanSpeed) {
            debug_log("nvml_emergency_fan_handback: fan=%u setFanSpeed missing\n", fan);
            return res;
        }
        if (g_nvml_api.setFanControlPolicy) {
            char phase[128] = {};
            StringCchPrintfA(phase, ARRAY_COUNT(phase), "Emergency handback manual policy: fan=%u", fan);
            set_last_apply_phase(phase);
            res.policyWriteAttempted = true;
            const nvmlReturn_t pr = g_nvml_api.setFanControlPolicy(
                g_app.nvmlDevice, fan, NVML_FAN_POLICY_MANUAL);
            res.policyWriteOk = (pr == NVML_SUCCESS);
            if (!res.policyWriteOk) {
                debug_log("nvml_emergency_fan_handback: fan=%u manual policy write failed (%s); still attempting speed %d%%\n",
                    fan, nvml_err_name(pr), pct);
            }
        }
        char phase[128] = {};
        StringCchPrintfA(phase, ARRAY_COUNT(phase), "Emergency handback speed: fan=%u pct=%d", fan, pct);
        set_last_apply_phase(phase);
        const nvmlReturn_t sr = g_nvml_api.setFanSpeed(g_app.nvmlDevice, fan, (unsigned int)pct);
        res.dutyWriteOk = (sr == NVML_SUCCESS);
        if (!res.dutyWriteOk) {
            debug_log("nvml_emergency_fan_handback: fan=%u emergency %d%% failed (%s)\n",
                fan, pct, nvml_err_name(sr));
        }
        return res;
    };
    auto readFan = [&](unsigned int fan) -> FanHandbackReadResult {
        FanHandbackReadResult rd = {};
        if (g_nvml_api.getFanControlPolicy) {
            unsigned int pol = 0;
            const nvmlReturn_t pr = g_nvml_api.getFanControlPolicy(g_app.nvmlDevice, fan, &pol);
            if (pr == NVML_SUCCESS) {
                rd.readOk = true;
                rd.policyKnown = true;
                rd.isAuto = (pol == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
                rd.isManual = (pol == NVML_FAN_POLICY_MANUAL);
                g_app.fanPolicy[fan] = pol;
                g_app.readback.fan.policy[fan] = true;
                g_app.readback.fan.policyUnsupported[fan] = false;
            } else if (pr == NVML_ERROR_NOT_SUPPORTED) {
                rd.readOk = true;
                rd.policyUnsupported = true;
                g_app.readback.fan.policy[fan] = false;
                g_app.readback.fan.policyUnsupported[fan] = true;
            } else {
                g_app.readback.fan.policy[fan] = false;
                g_app.readback.fan.policyUnsupported[fan] = false;
            }
        } else {
            rd.readOk = true;
            rd.policyUnsupported = true;
            g_app.readback.fan.policy[fan] = false;
            g_app.readback.fan.policyUnsupported[fan] = true;
        }
        if (g_nvml_api.getTargetFanSpeed) {
            unsigned int tgt = 0;
            if (g_nvml_api.getTargetFanSpeed(g_app.nvmlDevice, fan, &tgt) == NVML_SUCCESS) {
                rd.readOk = true;
                rd.targetKnown = true;
                rd.targetPct = (int)tgt;
                g_app.fanTargetPercent[fan] = tgt;
                g_app.readback.fan.target[fan] = true;
            }
        }
        if (g_nvml_api.getFanSpeed) {
            unsigned int pct = 0;
            if (g_nvml_api.getFanSpeed(g_app.nvmlDevice, fan, &pct) == NVML_SUCCESS) {
                rd.readOk = true;
                rd.measuredKnown = true;
                rd.measuredPct = (int)pct;
                g_app.fanPercent[fan] = pct;
                g_app.readback.fan.measured[fan] = true;
            }
        }
        return rd;
    };
    const FanEmergencyHandbackReport report = fan_emergency_handback_execute_ex2(
        count, (int)g_app.fanMinPct, (int)g_app.fanMaxPct, g_app.fanRangeKnown,
        tryAutoEx, tryEmergency, readFan);
    const bool fullyAuto = fan_emergency_handback_is_fully_auto(report.outcome);
    g_app.fanIsAuto = fullyAuto;
    if (fullyAuto) g_app.fanMutationAttempted = false;
    if (reportOut) *reportOut = report;
    set_message(detail, detailSize, "%s", report.summary);
    debug_log("nvml_emergency_fan_handback: outcome=%s %s\n",
        fan_emergency_handback_outcome_name(report.outcome), report.summary);
    return fullyAuto;
}
