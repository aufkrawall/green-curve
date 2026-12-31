// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// Fixed duty is re-checked on the same cadence Windows re-asserts it.
static const unsigned int LINUX_FAN_FIXED_MAINTENANCE_INTERVAL_MS = 5000u;

// Capture under g_lock, in the same lock order as Apply's notification. The
// generation must describe the state snapshot, not the later start of a wait.
static unsigned long long fan_runtime_generation(LinuxGpuController& ctl) {
    pthread_mutex_lock(&g_fanWakeMutex);
    unsigned long long generation = ctl.fanWakeGeneration;
    pthread_mutex_unlock(&g_fanWakeMutex);
    return generation;
}

// A committed fixed duty the driver no longer holds is written again; a read
// that cannot tell counts toward the same escalation as a curve failure.
// Caller holds g_lock.
static FanRuntimeOutcome daemon_fixed_fan_maintain(LinuxGpuController& ctl, const char** reasonOut) {
    int target = ctl.activeDesired.fanPercent;
    if (target < 0) target = 0;
    if (target > 100) target = 100;
    FanFixedMaintenanceDecision d = linux_backend_fixed_fan_check(&ctl.gpu, target);
    if (reasonOut) *reasonOut = d.reason;
    if (d.failure) return FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED;
    if (!d.write) {
        return daemon_fan_ownership_repair_if_needed(ctl, reasonOut)
            ? FAN_RUNTIME_OUTCOME_SUCCESS : FAN_RUNTIME_OUTCOME_WRITE_FAILED;
    }
    if (!daemon_fan_ownership_ensure_live_count(ctl, reasonOut))
        return FAN_RUNTIME_OUTCOME_WRITE_FAILED;
    bool ok = linux_backend_set_curve_fan_percent(&ctl.gpu, (unsigned int)target);
    dlog("daemon: fixed fan re-asserted at %d%% (%s) ok=%d\n", target, d.reason,
         ok ? 1 : 0);
    return ok ? FAN_RUNTIME_OUTCOME_SUCCESS : FAN_RUNTIME_OUTCOME_WRITE_FAILED;
}

static void daemon_fan_fault_clear(LinuxGpuController& ctl, const char* why) {
    if (ctl.fanFault.kind == SERVICE_FAN_FAULT_NONE) return;
    dlog("daemon fan fault: record kind=%u serial=%u cleared by %s\n",
         (unsigned int)ctl.fanFault.kind, (unsigned int)ctl.fanFault.serial,
         why ? why : "unspecified");
    ctl.fanFault = ServiceFanFault{};
}

// A committed Apply or Reset ends any worker lockout: its failure count and its
// fault record are history.  Caller holds g_lock.
static void daemon_fan_runtime_note_commit(LinuxGpuController& ctl, const char* why) {
    ctl.fanFailureCount = 0;
    daemon_fan_fault_clear(ctl, why);
}

#include "linux_fan_fault_record.h"

// The worker gives the fan up: driver automatic control first, maximum cooling
// when the driver refuses it, an UNCERTAIN record, the v39 fault record, and
// uncertainty through the ownership helper (which retires the marker only when
// the driver took the fan back).  Every later fan write waits for an explicit
// Apply or Reset.  Caller holds g_lock.
static void daemon_fan_runtime_lockout(LinuxGpuController& ctl, gc_u32 kind, const char* reason,
                                       unsigned int fanIndex, int commandedPercent,
                                       unsigned long long stalledForMs) {
    const char* why = reason && reason[0] ? reason : "fan runtime locked out";
    FanEmergencyHandbackReport report = {};
    const bool autoOk = daemon_fan_ownership_return_or_cool(ctl, &report);
    if (fan_runtime_escalation_after_auto_restore(autoOk) ==
            FAN_RUNTIME_ESCALATION_EMERGENCY_MAX) {
        dlog("daemon: fan runtime emergency: outcome=%s %s\n",
             fan_emergency_handback_outcome_name(report.outcome),
             report.summary[0] ? report.summary : "none");
    }
    const gc_u8 handback = fan_emergency_handback_to_wire(report.outcome);
    char faultDetail[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};
    if (!autoOk && report.summary[0]) {
        // Put the compact per-fan handback summary first so the 104-byte wire
        // detail never truncates the failing fan tag (e.g. [f3:auto+emg-fail]).
        snprintf(faultDetail, sizeof(faultDetail), "%s; %s", report.summary, why);
    } else {
        gc_strlcpy(faultDetail, sizeof(faultDetail), why);
    }
    const bool hadIntent = ctl.hasActiveDesired;
    const int previousMode = fan_owned_intent_mode(
        hadIntent && ctl.activeDesired.hasFan, ctl.activeDesired.fanMode,
        ctl.activeDesired.fanAuto != 0);
    const GpuAdapterInfo recordTarget = ctl.activeTarget.valid
        ? ctl.activeTarget : ctl.gpu.selectedGpu;
    // What this lockout replaces, for a resume restore that may still be
    // ahead (linux_standby_fan_stash_policy.h).
    const DesiredSettings previousDesired = ctl.activeDesired;
    const GpuAdapterInfo previousTarget = ctl.activeTarget;
    const bool wasUncertain = ctl.stateUncertain;
    // The journal keeps the binding's role and learned UUID with the card it
    // names, captured before the intent below may release that binding.
    const bool ownBinding = ctl.activeTarget.valid;
    const GpuLocationRole recordRole = ownBinding ? ctl.activeTargetRole : GPU_LOCATION_ROLE_UNRECORDED;
    const auto recordUuid = ctl.activeTargetUuid;
    if (autoOk) {
        // The driver has the fan back: stop claiming the failed/stalled fan so
        // snapshots and later non-fan Applies cannot resurrect it.
        ctl.activeDesired.hasFan = 0;
        ctl.activeDesired.fanAuto = 1;
        ctl.activeDesired.fanMode = FAN_MODE_AUTO;
        ctl.activeDesired.fanPercent = 0;
    } else {
        // Driver refused auto: own the emergency duty, never the failed curve.
        if (!hadIntent) {
            ctl.activeDesired = {};
            ctl.activeDesired.lockCi = -1;
            ctl.activeDesired.powerLimitPct = POWER_LIMIT_DEFAULT_PCT;
            ctl.activeTarget = recordTarget;
        }
        ctl.activeDesired.hasFan = 1;
        ctl.activeDesired.fanAuto = 0;
        ctl.activeDesired.fanMode = FAN_MODE_FIXED;
        ctl.activeDesired.fanPercent = FAN_RUNTIME_EMERGENCY_PERCENT;
    }
    ctl.hasActiveDesired = service_scoped_has_owned_intent(ctl.activeDesired);
    if (!ctl.hasActiveDesired) ctl.activeTarget = {};
    char stateErr[256] = {};
    const bool recordPersisted = store_daemon_record(ctl, LINUX_DAEMON_RECORD_UNCERTAIN, &recordTarget,
        &ctl.activeDesired, stateErr, sizeof(stateErr), 0, SERVICE_OPERATION_NONE,
        recordRole, ownBinding ? &recordUuid : nullptr);
    dlog("daemon: %s; auto=%d handback=%u fanIntent=%d->%d owned=%d state=%s\n",
         why, autoOk ? 1 : 0, (unsigned int)handback, previousMode,
         fan_owned_intent_mode(ctl.hasActiveDesired && ctl.activeDesired.hasFan,
             ctl.activeDesired.fanMode, ctl.activeDesired.fanAuto != 0),
         ctl.hasActiveDesired ? 1 : 0,
         stateErr[0] ? stateErr : "persisted");
    daemon_fan_fault_record(ctl, kind, handback,
        fanIndex, commandedPercent, stalledForMs, faultDetail);
    daemon_enter_uncertain_after_fan_lockout(ctl, why, autoOk);
    daemon_standby_fan_stash_note_lockout(ctl, kind, hadIntent, &previousDesired,
        &previousTarget, wasUncertain, autoOk, recordPersisted);
    // A released intent leaves no binding behind (the stash above took it).
    if (!ctl.hasActiveDesired) {
        ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
        ctl.activeTargetUuid = {};
    }
}

// Monotonic milliseconds: the clock the worker's waits use.
static unsigned long long daemon_fan_monotonic_ms() {
    struct timespec now = {};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (unsigned long long)now.tv_sec * 1000ull +
           (unsigned long long)(now.tv_nsec / 1000000L);
}

// After a successful poll: the shared stall check (fan_stall_policy.h), on the
// readings it takes at most every 2 s.  A confirmed stall locks the worker out
// exactly like repeated failures and is reported as a stall.  `commandKey` is
// the wake generation, so every Apply or Reset starts the windows over; sensor
// proof belongs to the selected GPU's generation.  Caller holds g_lock.
static void daemon_fan_stall_check(LinuxGpuController& ctl, FanStallTracker* tracker, FanStallLogLimiter* limiter,
                                   unsigned long long commandKey, bool manualCommanded,
                                   int requestedPercent) {
    const unsigned long long now = daemon_fan_monotonic_ms();
    if (!fan_stall_sample_due(tracker, now)) return;
    FanStallFanSample samples[MAX_GPU_FANS] = {};
    unsigned int fanCount = 0;
    if (!linux_backend_fan_stall_sample(&ctl.gpu, samples, &fanCount)) {
        if (fan_stall_note_sample_unavailable(tracker, now))
            dlog("daemon fan stall: fan read failed; open stall windows closed\n");
        return;
    }
    FanStallCommand command = {};
    command.manualCommanded = manualCommanded;
    command.rangeKnown = ctl.gpu.fanRangeKnown;
    command.minPercent = ctl.gpu.fanMinPct;
    command.commandedPercent = fan_manual_effective_percent(requestedPercent,
        ctl.gpu.fanMinPct, ctl.gpu.fanMaxPct, ctl.gpu.fanRangeKnown);
    const FanStallReport r = fan_stall_observe(tracker,
        (unsigned long long)ctl.gpuGeneration, commandKey, now, &command,
        samples, fanCount);
    if (r.reset == FAN_STALL_RESET_DEVICE)
        dlog("daemon fan stall: tracking restarted for another GPU; sensor proof dropped\n");
    for (unsigned int fan = 0; fan < MAX_GPU_FANS; ++fan) {
        const unsigned int bit = 1u << fan;
        const FanStallFanSample* s = fan < fanCount ? &samples[fan] : nullptr;
        if ((r.proofGainedMask & bit) && s)
            dlog("daemon fan stall: fan %u RPM channel proven (rpm=%u%s reportedDuty=%d%%%s); "
                 "stall detection armed\n", fan, s->rpm, s->rpmKnown ? "" : "?",
                 s->reportedDuty, s->dutyKnown ? "" : "?");
        if (r.verdict == FAN_STALL_VERDICT_CONFIRMED && r.fanIndex == fan) continue;
        if (!((r.windowStartedMask | r.windowRestartedMask | r.windowClearedMask) & bit))
            continue;
        unsigned int suppressed = 0;
        if (!fan_stall_log_allow(limiter, fan, now, &suppressed)) continue;
        char line[192] = {};
        const int judged = s ? fan_stall_judged_percent(&command, s) : command.commandedPercent;
        if (fan_stall_format_window_event(&r, fan, s, judged, suppressed, line, sizeof(line)))
            dlog("daemon fan stall: %s\n", line);
    }
    if (r.verdict != FAN_STALL_VERDICT_CONFIRMED) return;
    const FanStallFanSample& s = samples[r.fanIndex];
    char rpmText[24] = "n/a", measuredText[24] = "n/a";
    if (s.rpmKnown) snprintf(rpmText, sizeof(rpmText), "%u RPM", s.rpm);
    if (s.dutyKnown) snprintf(measuredText, sizeof(measuredText), "%d%%", s.reportedDuty);
    char summary[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};
    snprintf(summary, sizeof(summary), "Fan %u did not turn at %d%% for %llu s (RPM %s, reported duty %s)",
             r.fanIndex + 1, r.judgedPercent, (r.stalledForMs + 500ull) / 1000ull,
             rpmText, measuredText);
    dlog("daemon FAN STALL: %s over %u readings; handing the fan back to the driver\n",
         summary, r.observations);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_STALL, summary, r.fanIndex,
                               r.judgedPercent, r.stalledForMs);
}

// An owned manual fan whose card can no longer be proven is not silently
// left: nothing is written to a card that may be another one, so the handback
// is reported incomplete, a fault and uncertainty are recorded, and the
// ownership marker keeps the card's binding until a Reset on the proven card
// returns the fan. The journal is untouched. Caller holds g_lock.
static void daemon_fan_report_unproven(LinuxGpuController& ctl) {
    const bool fanDormant = ctl.stateUncertain || linux_daemon_fan_in_emergency_hold(ctl);
    if (!linux_daemon_fan_runtime_active(true, ctl.hasActiveDesired, fanDormant, true,
            ctl.activeDesired.hasFan != 0, ctl.activeDesired.fanMode, ctl.activeDesired.fanAuto != 0)) return;
    static const char kUnproven[] = "fan control stopped: this GPU's identity can no longer be confirmed";
    daemon_fan_ownership_latch_incomplete(ctl, kUnproven);
    daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES, SERVICE_FAN_HANDBACK_FAILED,
                            0, 0, 0, kUnproven);
    daemon_enter_uncertain_after_fan_lockout(ctl, kUnproven, false);  // marker kept, no write
    dlog("daemon: %s; no fan write, ownership retained for Reset\n", kUnproven);
}

// Evaluates whether the fan worker still holds verified maintenance authority
// on the served GPU. Whenever a previously owned manual fan loses maintenance
// authority (missing PCI metadata, revoked write identity, swapped/different
// GPU, or offline backend), accounts for it explicitly without touching hardware.
// A bound UUID that cannot be read right now is not lost authority: the worker
// stays active and `liveUuidUnreadable` makes the poll a failed one
// (daemon_fan_note_unreadable_uuid). Caller holds g_lock.
static bool daemon_fan_worker_evaluate_state(LinuxGpuController& ctl, unsigned int* pollMsOut,
                                             bool* liveUuidUnreadable = nullptr) {
    if (liveUuidUnreadable) *liveUuidUnreadable = false;
    // A fan setting from before a failure stays dormant during the hold.
    const bool fanDormant = ctl.stateUncertain || linux_daemon_fan_in_emergency_hold(ctl);
    // The intent must be proven on the served card (a revoked binding, lost
    // PCI metadata, or another card at its old location is not the card it was
    // written for).
    bool active = linux_daemon_fan_runtime_active(ctl.gpuReady,
        ctl.hasActiveDesired, fanDormant,
        linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu) && daemon_active_intent_on_served(ctl),
        ctl.activeDesired.hasFan != 0, ctl.activeDesired.fanMode,
        ctl.activeDesired.fanAuto != 0);
    // Confirm the live NVML handle's UUID and fan-marker authority before
    // allowing maintenance writes: a hot-swapped GPU or conflicting marker must
    // be caught even before the next telemetry refresh.
    if (active && !daemon_fan_maintenance_authority_ok(ctl, liveUuidUnreadable)) active = false;
    if (!active && linux_daemon_fan_runtime_active(true, ctl.hasActiveDesired, fanDormant, true,
            ctl.activeDesired.hasFan != 0, ctl.activeDesired.fanMode, ctl.activeDesired.fanAuto != 0))
        daemon_fan_report_unproven(ctl);
    if (pollMsOut) {
        if (active && ctl.activeDesired.fanMode == FAN_MODE_FIXED) {
            *pollMsOut = LINUX_FAN_FIXED_MAINTENANCE_INTERVAL_MS;
        } else if (active) {
            unsigned int ms = (unsigned int)ctl.activeDesired.fanCurve.pollIntervalMs;
            *pollMsOut = ms < 250 ? 250 : ms;
        } else {
            *pollMsOut = 0;
        }
    }
    return active;
}

// A poll whose bound GPU UUID could not be read writes nothing and counts like
// lost telemetry: a driver still waking up recovers on a later poll, and
// FAN_RUNTIME_DEFAULT_FAILURE_LIMIT failures in a row hand the fan back through
// the ordinary lockout, so a lockout after a suspend keeps the intent the resume
// restore replays (linux_standby_fan_stash.h). Caller holds g_lock.
static void daemon_fan_note_unreadable_uuid(LinuxGpuController& ctl) {
    const FanRuntimeFailureDecision failure = fan_runtime_observe_result(
        ctl.fanFailureCount, FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED,
        FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
    ctl.fanFailureCount = failure.failureCount;
    if (failure.shouldLogFailure) {
        dlog("daemon: fan poll skipped (%u/%u): the GPU's UUID could not be read\n",
             failure.failureCount, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
    }
    if (failure.escalation == FAN_RUNTIME_ESCALATION_RESTORE_AUTO) {
        daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
            "fan control locked out: the GPU's UUID could not be read", 0, 0, 0);
    }
}

static pl_thread_ret fan_reassert_thread(void* arg) {
    if (!arg) {
        dlog("daemon: fan worker started without a GPU controller\n");
        return (pl_thread_ret)0;
    }
    LinuxGpuController& ctl = *static_cast<LinuxGpuController*>(arg);
    FanRuntimeState runtime = {};
    FanStallTracker stall = {};
    FanStallLogLimiter stallLog = {};
    unsigned long long observedGeneration = 0;
    unsigned long long runtimeGeneration = 0;
    while (g_running) {
        unsigned int pollMs = 0;
        pl_mutex_lock(&g_lock);
        if (ctl.fanOwnershipHandbackDeferred && ctl.gpuReady) {
            const GpuAdapterInfo before = ctl.gpu.selectedGpu;
            if (daemon_fan_ownership_resume_deferred_handback(ctl)) {
                const GpuAdapterInfo& after = ctl.gpu.selectedGpu;
                const bool changed = before.valid != after.valid ||
                    (before.valid && after.valid &&
                     !linux_gpu_identity_matches(&before, &after));
                if (changed) {
                    ++ctl.gpuGeneration;
                    dlog("daemon fan ownership: deferred handback changed the"
                         " selected GPU; generation=%llu\n",
                         (unsigned long long)ctl.gpuGeneration);
                }
            }
        }
        observedGeneration = fan_runtime_generation(ctl);
        bool active = daemon_fan_worker_evaluate_state(ctl, &pollMs);
        if (!active) memset(&runtime, 0, sizeof(runtime));
        pl_mutex_unlock(&g_lock);

        pthread_mutex_lock(&g_fanWakeMutex);
        if (observedGeneration != ctl.fanWakeGeneration) {
            pthread_mutex_unlock(&g_fanWakeMutex);
            dlog("daemon: fan runtime state changed before wait; refreshing generation=%llu\n",
                 observedGeneration);
            continue;
        }
        if (active && runtimeGeneration != observedGeneration) {
            // A successful Apply already established the new curve's initial
            // hardware policy/target.  Drop the previous curve's hysteresis
            // memory so the next poll observes that state instead of
            // reasserting an old percentage or auto/manual sub-state.
            memset(&runtime, 0, sizeof(runtime));
            runtimeGeneration = observedGeneration;
        }
        if (!g_running) {
            pthread_mutex_unlock(&g_fanWakeMutex);
            break;
        }
        if (!active) {
            while (g_running && observedGeneration == ctl.fanWakeGeneration)
                pthread_cond_wait(&g_fanWakeCondition, &g_fanWakeMutex);
            pthread_mutex_unlock(&g_fanWakeMutex);
            continue;
        }
        // CLOCK_MONOTONIC, paired with pthread_condattr_setclock on
        // g_fanWakeCondition.  A backwards wall-clock step — NTP correcting a
        // machine without a battery-backed RTC, a manual date change, a VM
        // resume — would otherwise stall this wait for the size of the step
        // while a manual fan duty stays pinned.
        struct timespec deadline = {};
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += (time_t)(pollMs / 1000u);
        deadline.tv_nsec += (long)(pollMs % 1000u) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        int waitResult = 0;
        while (g_running && observedGeneration == ctl.fanWakeGeneration &&
               waitResult == 0) {
            waitResult = pthread_cond_timedwait(&g_fanWakeCondition,
                &g_fanWakeMutex, &deadline);
        }
        if (waitResult != 0 && waitResult != ETIMEDOUT) {
            dlog("daemon: fan worker timed wait failed (%s); re-evaluating loop\n",
                 strerror(waitResult));
        }
        bool pollDue = waitResult == ETIMEDOUT && g_running &&
            observedGeneration == ctl.fanWakeGeneration;
        pthread_mutex_unlock(&g_fanWakeMutex);
        if (!pollDue) continue;

        pl_mutex_lock(&g_lock);
        if (observedGeneration != fan_runtime_generation(ctl)) {
            pl_mutex_unlock(&g_lock);
            dlog("daemon: fan runtime state changed before poll; discarding generation=%llu\n",
                 observedGeneration);
            continue;
        }
        bool uuidUnreadable = false;
        active = daemon_fan_worker_evaluate_state(ctl, nullptr, &uuidUnreadable);
        if (active && uuidUnreadable) {
            daemon_fan_note_unreadable_uuid(ctl);
        } else if (active && ctl.activeDesired.fanMode == FAN_MODE_FIXED) {
            const char* reason = "";
            FanRuntimeOutcome outcome = daemon_fixed_fan_maintain(ctl, &reason);
            FanRuntimeFailureDecision failure = fan_runtime_observe_result(
                ctl.fanFailureCount, outcome, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
            ctl.fanFailureCount = failure.failureCount;
            if (failure.shouldLogFailure) {
                dlog("daemon: fixed fan maintenance failed (%u/%u) target=%d%%: %s\n",
                     failure.failureCount, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT,
                     ctl.activeDesired.fanPercent, reason ? reason : "unknown");
            }
            if (failure.escalation == FAN_RUNTIME_ESCALATION_RESTORE_AUTO) {
                daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
                    "fixed fan maintenance locked out", 0, 0, 0);
            } else if (outcome == FAN_RUNTIME_OUTCOME_SUCCESS) {
                daemon_fan_stall_check(ctl, &stall, &stallLog, observedGeneration, true,
                                       ctl.activeDesired.fanPercent);
            }
        } else if (active) {
            // Telemetry loss is escalated exactly like a refused write: either
            // way the curve stops tracking temperature while a manual duty
            // stays pinned.  Silently skipping the read left the fan stuck
            // forever with no journal entry.
            FanRuntimeOutcome outcome = FAN_RUNTIME_OUTCOME_TELEMETRY_FAILED;
            bool manualCommanded = false;
            int pct = -1;
            unsigned int t = 0;
            const char* reason = "temperature source unavailable";
            if (!ctl.gpu.nvml.getTemperature) {
                reason = "nvmlDeviceGetTemperature is unavailable";
            } else {
                nvmlReturn_t tempStatus = ctl.gpu.nvml.getTemperature(
                    ctl.gpu.nvmlDevice, NVML_TEMPERATURE_GPU, &t);
                if (tempStatus != NVML_SUCCESS) {
                    reason = "temperature read failed";
                    dlog("daemon: fan reassert temperature read failed (nvml=%d)\n",
                         (int)tempStatus);
                } else {
                    if (!runtime.initialized) {
                        runtime.initialized = true;
                        runtime.lastTemperatureC = (int)t;
                        runtime.lastPercent = fan_curve_interpolate_percent(
                            &ctl.activeDesired.fanCurve, (int)t);
                        runtime.driverAutoActive =
                            linux_backend_fans_are_auto(&ctl.gpu);
                    }
                    FanRuntimeDecision decision = fan_runtime_next_action(&runtime,
                        &ctl.activeDesired.fanCurve, (int)t, false);
                    pct = decision.targetPercent;
                    bool writeOk = false;
                    const char* ownErr = nullptr;
                    if (decision.useDriverAuto) {
                        writeOk = linux_backend_fans_are_auto(&ctl.gpu) ||
                            linux_backend_set_fan_auto(&ctl.gpu);
                    } else {
                        writeOk = daemon_fan_ownership_ensure_live_count(ctl, &ownErr) &&
                            linux_backend_set_curve_fan_percent(&ctl.gpu, (unsigned int)pct);
                    }
                    if (writeOk) {
                        outcome = FAN_RUNTIME_OUTCOME_SUCCESS;
                        manualCommanded = !decision.useDriverAuto;
                        if (decision.controlModeChanged) {
                            dlog("daemon: fan curve transition temp=%uC control=%s "
                                 "target=%d%% curveDownshift=%dC "
                                 "zeroRpmGap=%dC start=%dC stop=%dC\n",
                                 t,
                                 decision.useDriverAuto
                                    ? "driver-auto/native-zero-RPM"
                                    : "manual",
                                 pct,
                                 ctl.activeDesired.fanCurve.hysteresisC,
                                 fan_curve_zero_rpm_hysteresis(
                                     &ctl.activeDesired.fanCurve),
                                 fan_curve_first_enabled_temperature(
                                     &ctl.activeDesired.fanCurve),
                                 fan_curve_first_enabled_temperature(
                                     &ctl.activeDesired.fanCurve) -
                                     fan_curve_zero_rpm_hysteresis(
                                         &ctl.activeDesired.fanCurve));
                        }
                    } else {
                        outcome = FAN_RUNTIME_OUTCOME_WRITE_FAILED;
                        reason = ownErr ? ownErr
                            : (decision.useDriverAuto ? "driver auto handback failed"
                                                      : "fan write failed");
                    }
                }
            }

            FanRuntimeFailureDecision failure = fan_runtime_observe_result(
                ctl.fanFailureCount, outcome, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT);
            ctl.fanFailureCount = failure.failureCount;
            if (failure.shouldLogFailure) {
                dlog("daemon: fan reassert failed (%u/%u) target=%d%% temp=%uC: %s\n",
                     failure.failureCount, FAN_RUNTIME_DEFAULT_FAILURE_LIMIT,
                     pct, t, reason);
            }
            if (failure.escalation == FAN_RUNTIME_ESCALATION_RESTORE_AUTO) {
                daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
                    "fan curve runtime locked out", 0, 0, 0);
            } else if (outcome == FAN_RUNTIME_OUTCOME_SUCCESS) {
                daemon_fan_stall_check(ctl, &stall, &stallLog, observedGeneration,
                                       manualCommanded, pct);
            }
        }
        pl_mutex_unlock(&g_lock);
    }
    return PL_THREAD_RET_OK;
}
