// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Shared, platform-neutral emergency fan handback policy.
//
// Ordinary manual fan writes (nvml_set_fan_manual) are transactional: they
// abort on the first failing fan and roll back earlier fans.  Emergency
// cooling handback has the opposite requirement — one fan refusing Auto or
// refusing manual duty must NEVER prevent other controllable fans from
// reaching driver Auto or maximum cooling, and must NEVER roll back a fan
// that already achieved a safe state.
//
// Outcomes distinguish verified Auto, verified emergency cooling, partial
// protection, failed handback, and unknown/unverified state so neither the
// Windows service nor the Linux daemon ever silently claims an unresolved
// manual fan was handed back cleanly.

#ifndef GREEN_CURVE_FAN_EMERGENCY_HANDBACK_POLICY_H
#define GREEN_CURVE_FAN_EMERGENCY_HANDBACK_POLICY_H

#include "fan_curve.h"
#include "fan_runtime_policy.h"
#include "service_protocol.h"

#include <stdio.h>
#include <string.h>

enum FanHandbackPerFanState : unsigned char {
    FAN_HANDBACK_FAN_UNVISITED = 0,
    FAN_HANDBACK_FAN_VERIFIED_AUTO = 1,
    FAN_HANDBACK_FAN_VERIFIED_EMERGENCY = 2,
    FAN_HANDBACK_FAN_FAILED = 3,
    FAN_HANDBACK_FAN_UNKNOWN = 4,
};

enum FanEmergencyHandbackOutcome : unsigned char {
    FAN_HANDBACK_OUTCOME_ABSENT = 0,
    FAN_HANDBACK_OUTCOME_VERIFIED_AUTO = 1,
    FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING = 2,
    FAN_HANDBACK_OUTCOME_PARTIAL = 3,
    FAN_HANDBACK_OUTCOME_FAILED = 4,
    FAN_HANDBACK_OUTCOME_UNKNOWN = 5,
};

struct FanHandbackReadResult {
    bool readOk;
    bool policyKnown;
    bool policyUnsupported;
    bool isAuto;
    bool isManual;
    bool targetKnown;
    int targetPct;
    bool measuredKnown;
    int measuredPct;
};

struct FanHandbackAutoResult {
    bool accepted;
    bool defaultWriteAttempted;
    bool defaultWriteOk;
    bool policyWriteAttempted;
    bool policyWriteOk;
};

// A GPU without fan-policy control still has the entry points and answers this.
// There is no policy then, so nothing contradicts an accepted default-speed write.
static inline bool fan_policy_api_absent(nvmlReturn_t result) {
    return result == NVML_ERROR_NOT_SUPPORTED || result == NVML_ERROR_FUNCTION_NOT_FOUND;
}

static inline void fan_handback_note_auto_policy(FanHandbackAutoResult* res, nvmlReturn_t result) {
    res->policyWriteAttempted = !fan_policy_api_absent(result);
    res->policyWriteOk = result == NVML_SUCCESS;
}

struct FanHandbackEmergencyResult {
    bool policyWriteAttempted;
    bool policyWriteOk;
    bool dutyWriteOk;
};

struct FanEmergencyHandbackReport {
    FanEmergencyHandbackOutcome outcome;
    unsigned int fanCount;
    unsigned int autoVerifiedCount;
    unsigned int assumedAutoCount;
    unsigned int emergencyVerifiedCount;
    unsigned int failedCount;
    unsigned int unknownCount;
    unsigned int unsupportedAutoCount;
    unsigned int emergencyPolicyFailCount;
    unsigned int recoveryAutoAttemptedCount;
    unsigned int recoveryAutoVerifiedCount;
    unsigned int recoveryEmergencyAttemptedCount;
    unsigned int recoveryEmergencyVerifiedCount;
    int emergencyPercent;
    bool autoAcceptedWithoutPolicyReadback;
    FanHandbackPerFanState perFan[MAX_GPU_FANS];
    char summary[192];
};

static inline const char* fan_emergency_handback_outcome_name(
    FanEmergencyHandbackOutcome outcome) {
    switch (outcome) {
        case FAN_HANDBACK_OUTCOME_ABSENT: return "absent";
        case FAN_HANDBACK_OUTCOME_VERIFIED_AUTO: return "verified-auto";
        case FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING: return "emergency-cooling";
        case FAN_HANDBACK_OUTCOME_PARTIAL: return "partial";
        case FAN_HANDBACK_OUTCOME_FAILED: return "failed";
        case FAN_HANDBACK_OUTCOME_UNKNOWN: return "unknown";
    }
    return "unknown";
}

static inline bool fan_emergency_handback_is_fully_auto(
    FanEmergencyHandbackOutcome outcome) {
    return outcome == FAN_HANDBACK_OUTCOME_ABSENT ||
           outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO;
}

static inline bool fan_emergency_handback_is_safe(
    FanEmergencyHandbackOutcome outcome) {
    return outcome == FAN_HANDBACK_OUTCOME_ABSENT ||
           outcome == FAN_HANDBACK_OUTCOME_VERIFIED_AUTO ||
           outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING;
}

static inline bool fan_emergency_handback_keeps_ownership(
    FanEmergencyHandbackOutcome outcome) {
    return !fan_emergency_handback_is_fully_auto(outcome);
}

static inline gc_u8 fan_emergency_handback_to_wire(
    FanEmergencyHandbackOutcome outcome) {
    switch (outcome) {
        case FAN_HANDBACK_OUTCOME_ABSENT:
        case FAN_HANDBACK_OUTCOME_VERIFIED_AUTO:
            return (gc_u8)SERVICE_FAN_HANDBACK_DRIVER_AUTO;
        case FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING:
            return (gc_u8)SERVICE_FAN_HANDBACK_EMERGENCY_MAX;
        case FAN_HANDBACK_OUTCOME_PARTIAL:
        case FAN_HANDBACK_OUTCOME_FAILED:
        case FAN_HANDBACK_OUTCOME_UNKNOWN:
            return (gc_u8)SERVICE_FAN_HANDBACK_FAILED;
    }
    return (gc_u8)SERVICE_FAN_HANDBACK_FAILED;
}

// Single bounded pass:
//   1. Attempt driver Auto independently on every fan; never abort on error.
//   2. Read back every fan; lock in verified Auto (and Auto when policy
//      readback is unsupported and Auto write succeeded).
//   3. For every fan NOT in a verified Auto state, independently attempt
//      emergency cooling (FAN_RUNTIME_EMERGENCY_PERCENT clamped to driver
//      [minPct, maxPct]). Never abort on error; never roll back any fan.
//   4. Read back those fans and classify each strictly from post-emergency
//      evidence. Prior Auto write acceptance is NEVER reused after an
//      intervening emergency attempt. If a fan previously accepted Auto,
//      attempted a manual policy write, and failed its emergency duty write,
//      perform one bounded Auto restore attempt and accept Auto ONLY if live
//      policy readback explicitly confirms it.
// Callbacks:
//   tryAuto(unsigned int fan) -> bool (true if driver accepted Auto write)
//   tryEmergencyEx(unsigned int fan, int pct) -> FanHandbackEmergencyResult
//   readFan(unsigned int fan) -> FanHandbackReadResult
// `coolEveryFan`: a fan is out of reach, so the listed ones cool for it.  None
// is asked for Auto, and one that already is in Auto gets the emergency duty.
template <typename TryAutoEx, typename TryEmergencyEx, typename ReadFan>
static inline FanEmergencyHandbackReport fan_emergency_handback_execute_ex2(
    unsigned int fanCount,
    int minPct,
    int maxPct,
    bool rangeKnown,
    TryAutoEx&& tryAutoEx,
    TryEmergencyEx&& tryEmergencyEx,
    ReadFan&& readFan,
    bool coolEveryFan = false) {
    FanEmergencyHandbackReport report = {};
    report.emergencyPercent = fan_manual_effective_percent(
        FAN_RUNTIME_EMERGENCY_PERCENT, minPct, maxPct, rangeKnown);
    if (fanCount == 0) {
        report.outcome = FAN_HANDBACK_OUTCOME_ABSENT;
        snprintf(report.summary, sizeof(report.summary), "no controllable fans");
        return report;
    }
    if (fanCount > MAX_GPU_FANS) fanCount = MAX_GPU_FANS;
    report.fanCount = fanCount;

    FanHandbackAutoResult autoRes[MAX_GPU_FANS] = {};
    bool autoWriteOk[MAX_GPU_FANS] = {};
    bool emergencyWriteAttempted[MAX_GPU_FANS] = {};
    FanHandbackEmergencyResult emgRes[MAX_GPU_FANS] = {};
    bool acceptedUnsupportedAuto[MAX_GPU_FANS] = {};
    bool setterConflictAuto[MAX_GPU_FANS] = {};
    bool recoveryUnverified[MAX_GPU_FANS] = {};

    for (unsigned int f = 0; f < fanCount && !coolEveryFan; ++f) {
        autoRes[f] = tryAutoEx(f);
        autoWriteOk[f] = autoRes[f].accepted;
    }

    for (unsigned int f = 0; f < fanCount && !coolEveryFan; ++f) {
        const FanHandbackReadResult rd = readFan(f);
        if (!coolEveryFan && rd.readOk && rd.policyKnown && rd.isAuto) {
            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
        } else if (rd.readOk && rd.policyUnsupported && autoWriteOk[f]) {
            // When policy readback is unsupported, an explicit failure from
            // setFanControlPolicy(AUTO) contradicts a silent OK from
            // setDefaultFanSpeed(); never assume Auto on conflicting setters.
            if (autoRes[f].policyWriteAttempted && !autoRes[f].policyWriteOk) {
                setterConflictAuto[f] = true;
            } else {
                acceptedUnsupportedAuto[f] = true;
                report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
            }
        }
    }

    for (unsigned int f = 0; f < fanCount; ++f) {
        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO) continue;
        emergencyWriteAttempted[f] = true;
        emgRes[f] = tryEmergencyEx(f, report.emergencyPercent);
        if (emgRes[f].policyWriteAttempted && !emgRes[f].policyWriteOk) {
            ++report.emergencyPolicyFailCount;
        }
    }

    for (unsigned int f = 0; f < fanCount; ++f) {
        if (!emergencyWriteAttempted[f]) continue;
        const FanHandbackReadResult rd = readFan(f);
        if (!coolEveryFan && rd.readOk && rd.policyKnown && rd.isAuto) {
            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
        } else if (rd.readOk &&
                   (!rd.policyKnown || rd.isManual) &&
                   fan_manual_write_confirmed(
                       report.emergencyPercent,
                       rd.measuredKnown ? rd.measuredPct : 0,
                       rd.targetPct, rd.targetKnown)) {
            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_EMERGENCY;
        } else {
            // Neither verified Auto nor verified emergency cooling (covers
            // explicit duty error, silent no-op returning NVML_SUCCESS, driver
            // clamping below emergency target, contradictory or missing
            // readback). Never reuse pass-1 autoWriteOk[f] as final evidence:
            // if pass 1 accepted Auto and pass 2 may have switched policy to
            // MANUAL without achieving safe duty, attempt one bounded Auto
            // restore and accept Auto only on explicit live Auto readback.
            const bool confirmedLowManual =
                rd.readOk && rd.isManual &&
                ((rd.targetKnown && rd.targetPct < report.emergencyPercent) ||
                 (rd.measuredKnown && rd.measuredPct < report.emergencyPercent));
            if (autoWriteOk[f] && emgRes[f].policyWriteAttempted) {
                ++report.recoveryAutoAttemptedCount;
                const FanHandbackAutoResult recAuto = tryAutoEx(f);
                if (recAuto.accepted) {
                    const FanHandbackReadResult recRd = readFan(f);
                    if (recRd.readOk && recRd.policyKnown && recRd.isAuto) {
                        report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
                        ++report.recoveryAutoVerifiedCount;
                        continue;
                    }
                    recoveryUnverified[f] = true;
                }
                // Auto recovery failed or stayed unverified after an initial
                // emergency attempt that did not secure cooling. Make one
                // bounded final emergency duty attempt and verify live state.
                ++report.recoveryEmergencyAttemptedCount;
                const FanHandbackEmergencyResult finalEmg =
                    tryEmergencyEx(f, report.emergencyPercent);
                if (finalEmg.policyWriteAttempted && !finalEmg.policyWriteOk) {
                    ++report.emergencyPolicyFailCount;
                }
                emgRes[f] = finalEmg;
                const FanHandbackReadResult finRd = readFan(f);
                if (!coolEveryFan && finRd.readOk && finRd.policyKnown && finRd.isAuto) {
                    report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
                    ++report.recoveryEmergencyVerifiedCount;
                    continue;
                }
                if (finRd.readOk &&
                    (!finRd.policyKnown || finRd.isManual) &&
                    fan_manual_write_confirmed(
                        report.emergencyPercent,
                        finRd.measuredKnown ? finRd.measuredPct : 0,
                        finRd.targetPct, finRd.targetKnown)) {
                    report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_EMERGENCY;
                    ++report.recoveryEmergencyVerifiedCount;
                    continue;
                }
                const bool finLowManual =
                    finRd.readOk && finRd.isManual &&
                    ((finRd.targetKnown && finRd.targetPct < report.emergencyPercent) ||
                     (finRd.measuredKnown && finRd.measuredPct < report.emergencyPercent));
                report.perFan[f] = (!emgRes[f].dutyWriteOk || finLowManual)
                    ? FAN_HANDBACK_FAN_FAILED
                    : FAN_HANDBACK_FAN_UNKNOWN;
                continue;
            } else if (!autoWriteOk[f]) {
                // Auto was refused and the first emergency write left neither
                // verified Auto nor verified emergency cooling (e.g. one-shot
                // silent no-op, transient write error, clamp, or missing
                // readback). Perform one bounded emergency duty retry so a
                // transient failure cannot strand the fan at low manual duty.
                ++report.recoveryEmergencyAttemptedCount;
                const FanHandbackEmergencyResult retryEmg =
                    tryEmergencyEx(f, report.emergencyPercent);
                if (retryEmg.policyWriteAttempted && !retryEmg.policyWriteOk) {
                    ++report.emergencyPolicyFailCount;
                }
                emgRes[f] = retryEmg;
                const FanHandbackReadResult recRd = readFan(f);
                if (!coolEveryFan && recRd.readOk && recRd.policyKnown && recRd.isAuto) {
                    report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
                    ++report.recoveryEmergencyVerifiedCount;
                    continue;
                }
                if (recRd.readOk &&
                    (!recRd.policyKnown || recRd.isManual) &&
                    fan_manual_write_confirmed(
                        report.emergencyPercent,
                        recRd.measuredKnown ? recRd.measuredPct : 0,
                        recRd.targetPct, recRd.targetKnown)) {
                    report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_EMERGENCY;
                    ++report.recoveryEmergencyVerifiedCount;
                    continue;
                }
                const bool retryLowManual =
                    recRd.readOk && recRd.isManual &&
                    ((recRd.targetKnown && recRd.targetPct < report.emergencyPercent) ||
                     (recRd.measuredKnown && recRd.measuredPct < report.emergencyPercent));
                report.perFan[f] = (!emgRes[f].dutyWriteOk || retryLowManual)
                    ? FAN_HANDBACK_FAN_FAILED
                    : FAN_HANDBACK_FAN_UNKNOWN;
                continue;
            }
            report.perFan[f] = (!emgRes[f].dutyWriteOk || confirmedLowManual)
                ? FAN_HANDBACK_FAN_FAILED
                : FAN_HANDBACK_FAN_UNKNOWN;
        }
    }

    for (unsigned int f = 0; f < fanCount; ++f) {
        if (acceptedUnsupportedAuto[f]) {
            ++report.unsupportedAutoCount;
            ++report.assumedAutoCount;
        }
        switch (report.perFan[f]) {
            case FAN_HANDBACK_FAN_VERIFIED_AUTO:
                ++report.autoVerifiedCount;
                break;
            case FAN_HANDBACK_FAN_VERIFIED_EMERGENCY:
                ++report.emergencyVerifiedCount;
                break;
            case FAN_HANDBACK_FAN_FAILED:
                ++report.failedCount;
                break;
            case FAN_HANDBACK_FAN_UNKNOWN:
            case FAN_HANDBACK_FAN_UNVISITED:
            default:
                ++report.unknownCount;
                break;
        }
    }
    report.autoAcceptedWithoutPolicyReadback = (report.unsupportedAutoCount > 0);

    if (report.failedCount == 0 && report.unknownCount == 0) {
        report.outcome = report.emergencyVerifiedCount > 0
            ? FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING
            : FAN_HANDBACK_OUTCOME_VERIFIED_AUTO;
    } else if (report.autoVerifiedCount + report.emergencyVerifiedCount > 0) {
        report.outcome = FAN_HANDBACK_OUTCOME_PARTIAL;
    } else if (report.failedCount > 0) {
        report.outcome = FAN_HANDBACK_OUTCOME_FAILED;
    } else {
        report.outcome = FAN_HANDBACK_OUTCOME_UNKNOWN;
    }

    size_t pos = 0;
    int n = snprintf(report.summary, sizeof(report.summary),
                     "auto=%u/%u emg=%u/%u fail=%u unk=%u (emg=%d%%)",
                     report.autoVerifiedCount, report.fanCount,
                     report.emergencyVerifiedCount, report.fanCount,
                     report.failedCount, report.unknownCount,
                     report.emergencyPercent);
    if (n > 0) pos = (size_t)n < sizeof(report.summary) ? (size_t)n : sizeof(report.summary) - 1;
    unsigned int listed = 0;
    for (unsigned int f = 0; f < fanCount && pos + 20 < sizeof(report.summary); ++f) {
        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO ||
            report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_EMERGENCY)
            continue;
        if (listed >= 4) {
            int more = snprintf(report.summary + pos, sizeof(report.summary) - pos, " ...");
            if (more > 0) pos += (size_t)more < sizeof(report.summary) - pos
                ? (size_t)more : sizeof(report.summary) - pos - 1;
            break;
        }
        const char* tag = "unverified";
        if (setterConflictAuto[f]) {
            tag = "auto-setter-conflict";
        } else if (recoveryUnverified[f]) {
            tag = "rec-auto-unverified";
        } else if (report.perFan[f] == FAN_HANDBACK_FAN_FAILED) {
            if (!autoWriteOk[f]) tag = "auto+emg-fail";
            else if (emgRes[f].policyWriteAttempted && !emgRes[f].policyWriteOk)
                tag = "emg-pol+duty-fail";
            else tag = "emg-duty-fail";
        }
        int part = snprintf(report.summary + pos, sizeof(report.summary) - pos,
                            "%sf%u:%s", listed == 0 ? " [" : ",", f + 1u, tag);
        if (part > 0) {
            size_t avail = sizeof(report.summary) - pos - 1;
            pos += (size_t)part < avail ? (size_t)part : avail;
        }
        ++listed;
    }
    if (listed > 0 && pos + 1 < sizeof(report.summary)) {
        report.summary[pos++] = ']';
        report.summary[pos] = '\0';
    }
    return report;
}

// Compatibility wrapper for callers whose auto callback returns bool.
template <typename TryAuto, typename TryEmergencyEx, typename ReadFan>
static inline FanEmergencyHandbackReport fan_emergency_handback_execute_ex(
    unsigned int fanCount,
    int minPct,
    int maxPct,
    bool rangeKnown,
    TryAuto&& tryAuto,
    TryEmergencyEx&& tryEmergencyEx,
    ReadFan&& readFan) {
    auto wrapAuto = [&](unsigned int f) -> FanHandbackAutoResult {
        FanHandbackAutoResult r = {};
        r.accepted = tryAuto(f);
        return r;
    };
    return fan_emergency_handback_execute_ex2(
        fanCount, minPct, maxPct, rangeKnown, wrapAuto, tryEmergencyEx, readFan);
}

// Compatibility wrapper for callers whose emergency callback returns bool.
// Conservatively assumes the emergency callback may have written fan policy.
template <typename TryAuto, typename TryEmergency, typename ReadFan>
static inline FanEmergencyHandbackReport fan_emergency_handback_execute(
    unsigned int fanCount,
    int minPct,
    int maxPct,
    bool rangeKnown,
    TryAuto&& tryAuto,
    TryEmergency&& tryEmergency,
    ReadFan&& readFan) {
    auto wrapEmergency = [&](unsigned int f, int pct) -> FanHandbackEmergencyResult {
        const bool ok = tryEmergency(f, pct);
        FanHandbackEmergencyResult res = {};
        res.policyWriteAttempted = true;
        res.policyWriteOk = ok;
        res.dutyWriteOk = ok;
        return res;
    };
    return fan_emergency_handback_execute_ex(
        fanCount, minPct, maxPct, rangeKnown, tryAuto, wrapEmergency, readFan);
}

#endif // GREEN_CURVE_FAN_EMERGENCY_HANDBACK_POLICY_H
