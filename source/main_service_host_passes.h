// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// main_service_host_passes.h -- what service_main does on every watchdog tick and
// on an orderly stop.  Functions of their own so the headless simulation runs
// them, not a copy.  Included by main_service_host.cpp.

#ifndef GREEN_CURVE_MAIN_SERVICE_HOST_PASSES_H
#define GREEN_CURVE_MAIN_SERVICE_HOST_PASSES_H

// One watchdog tick.  False when the lifecycle worker died: the service then
// stops for an ordinary restart.  Does not return for a wedged driver call.
static bool service_main_watchdog_pass() {
    if (service_session_note_retry_pending()) service_session_note_sync("watchdog retry");

    // Automatic update check.  This is a no-op unless the user turned
    // auto-check on AND the interval (or its failure backoff) elapsed,
    // both of which are decided by the pure policy in
    // update_schedule_policy.h against a real clock reading.  Riding the
    // existing watchdog tick rather than owning a timer keeps the
    // service's thread inventory unchanged; the tick's period has no
    // bearing on the check interval, which is measured in wall time.
    service_update_maybe_auto_check();

    DWORD lifecycleState = g_serviceLifecycleThread
        ? WaitForSingleObject(g_serviceLifecycleThread, 0)
        : WAIT_OBJECT_0;
    if (lifecycleState != WAIT_TIMEOUT) {
        debug_log("service_main: FATAL lifecycle worker died unexpectedly (wait=%lu error=%lu); latching automatic restoration off and stopping for an ordinary non-replaying SCM restart\n",
            lifecycleState,
            lifecycleState == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS);
        lock_service_runtime();
        service_disable_automatic_restore(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "long-lived lifecycle worker terminated unexpectedly");
        unlock_service_runtime();
        if (g_serviceStopEvent) SetEvent(g_serviceStopEvent);
        return false;
    }

    // Wedge watchdog: if a fan pulse has been in-flight far longer than
    // any healthy pulse (a driver restart can HANG a read inside nvml.dll
    // — a hang the VEH cannot catch), the fan thread is stuck inside the
    // stale nvml.dll module.  Recover by restarting the process: a fresh
    // process maps clean driver DLLs, and ExitProcess tears down the
    // wedged thread.  Do NOT TerminateThread / close NVML here — racy and
    // unnecessary right before the process exits.
    // Any other hardware work -- an Apply, a Reset, the crash handback --
    // that stops making progress is the same wedge, fan curve or not.
    // Windows cannot see it (a hung thread in a running service is
    // healthy to the SCM), so a fresh process with fresh driver DLLs is
    // requested exactly as for a wedged fan pulse.
    if (InterlockedExchangeAdd(&g_serviceHardwareWorkDepth, 0) > 0) {
        ULONGLONG workProgressAgeMs = service_progress_age_ms(
            GetTickCount64(), g_serviceHardwareProgressMs);
        if (service_hardware_work_is_wedged(true, workProgressAgeMs)) {
            const char* label = g_serviceHardwareWorkLabel;
            debug_log("service_main: hardware work '%s' made no progress for %llu ms"
                      " (limit %llu ms, phase=%s, runtime lock holder: %s) -- treating it"
                      " as wedged inside the driver and restarting into a fresh process\n",
                label ? label : "unknown", workProgressAgeMs,
                SERVICE_HARDWARE_WORK_WEDGE_TIMEOUT_MS, g_lastApplyPhase, service_runtime_lock_holder_text().text);
            service_emergency_restart_from_poisoned_runtime(
                "hardware work wedged inside the driver", true);
        }
    }
    if (g_serviceFanPulseInFlight && g_serviceFanPulseHeartbeatMs != 0) {
        ULONGLONG nowTickMs = GetTickCount64();
        ULONGLONG stuckMs = nowTickMs - g_serviceFanPulseHeartbeatMs;
        // The pulse stamps its heartbeat BEFORE queuing on the runtime
        // lock, so its age alone cannot tell a hang from a wait.  Require
        // that the hardware gate itself has also stopped moving: a wedge
        // inside nvml.dll stops every stamp, while an apply that is merely
        // slow keeps advancing phases.  Without this second test a normal
        // under-load profile switch was destroying a healthy driver
        // session (2026-09-17).
        ULONGLONG progressAgeMs = g_serviceHardwareProgressMs != 0
            ? nowTickMs - g_serviceHardwareProgressMs
            : stuckMs;
        if (stuckMs > SERVICE_FAN_PULSE_WEDGE_TIMEOUT_MS &&
            progressAgeMs > SERVICE_FAN_PULSE_WEDGE_TIMEOUT_MS) {
            debug_log("service_main: fan pulse wedged for %llu ms and the hardware gate has not moved for %llu ms (runtime lock holder: %s) — closing the hardware gate and using durable controlled recovery\n",
                stuckMs, progressAgeMs, service_runtime_lock_holder_text().text);
            service_emergency_restart_from_poisoned_runtime(
                "fan pulse wedged inside nvml.dll", true);
        } else if (stuckMs > SERVICE_FAN_PULSE_WEDGE_TIMEOUT_MS) {
            debug_log("service_main: fan pulse waiting %llu ms, but the hardware gate moved %llu ms ago (runtime lock holder: %s) — the gate holder is working, not wedged; not recovering\n",
                stuckMs, progressAgeMs, service_runtime_lock_holder_text().text);
        }
    }

    // If a pipe-server request was the first thread to touch stale
    // NVML/NvAPI after a driver restart, the VEH kills that pipe
    // thread rather than the fan thread.  The main loop must still
    // launch recovery so reset/apply works again even when no fan
    // runtime is active.
    service_maybe_launch_recovery_from_main_loop("main loop");
    if (service_standby_curve_wait_consume_retry()) {
        service_lifecycle_signal();
    }

    // NOTE: there is deliberately NO continuous VF-drift monitor / auto-reapply
    // here (removed in 0.18). NVIDIA's VF curve legitimately shifts a few MHz
    // with temperature/boost; actively "correcting" it meant re-applying the
    // whole OC (reset-to-stock spike + aggressive rewrite) over and over under
    // game load — a TDR risk — and it looped forever whenever the flatten target
    // was below the driver's reachable floor (e.g. 2957 vs a floored 2962). We
    // now LIVE WITH the drift. Settings are re-applied only on real events that
    // actually wipe the OC: resume-from-standby, driver/TDR recovery restart,
    // and session logon (the event-driven reapply worker below/elsewhere).

    // Check fan runtime thread health.  The worker handle is owned under
    // the runtime lock; this thread used to touch it without, racing an
    // Apply/Reset that closes or replaces it.  Never block here -- the
    // wedge checks above must keep running behind a long Apply -- so a
    // busy lock simply defers the check to the next tick.
    if (try_lock_service_runtime(0)) {
        EnterCriticalSection(&g_appLock);
        bool fanRuntimeWanted =
            g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive;
        LeaveCriticalSection(&g_appLock);
        if (fanRuntimeWanted) ensure_service_fan_runtime_thread();
        unlock_service_runtime();
    }
    return true;
}

// Orderly stop, first half: the fan goes back to the driver before its worker
// ends.  Caller holds the runtime lock.  False when cooling is not secured.
static bool service_main_secure_fan_for_stop_locked(bool lifecycleWorkerFailed,
                                                    bool* hadOwnedIntentOut) {
    *hadOwnedIntentOut = g_serviceHasActiveDesired;
    const bool coolingSecured = lifecycleWorkerFailed || service_shutdown_owned_fan();
    stop_service_fan_runtime_thread();
    return coolingSecured;
}

// Orderly stop, second half: what is still applied.  Returns whether cooling is
// secured once it is done.
static bool service_main_reset_for_stop(bool hadOwnedIntentForShutdown, bool coolingSecured) {
    // A service that was merely installed/started/repaired owns nothing and
    // must remain completely non-mutating even when that ordinary instance is
    // later stopped.  If this process successfully applied settings, retain
    // the established graceful-stop behavior of returning them to defaults.
    // A write this process made whose return was never proven (the marker is
    // still committed although no intent is active) is returned too, so a
    // clean stop never leaves the next start a crash handback to run
    // (ownership_graceful_stop_reset in ownership_handback_policy.h).
    const bool markerCommittedForShutdown =
        InterlockedExchangeAdd(&g_serviceOwnershipMarkerCommitted, 0) != 0;
    const OwnershipGracefulStopReset stopReset = ownership_graceful_stop_reset(
        hadOwnedIntentForShutdown, markerCommittedForShutdown);
    debug_log("service_main: graceful shutdown reset decision=%s ownedIntent=%d"
              " markerCommitted=%d handbackPending=%ld\n",
        ownership_graceful_stop_reset_name(stopReset),
        hadOwnedIntentForShutdown ? 1 : 0, markerCommittedForShutdown ? 1 : 0,
        (long)InterlockedExchangeAdd(&g_serviceHandbackPending, 0));
    if (stopReset != OWNERSHIP_STOP_RESET_NONE) {
        service_report_stop_progress(stopReset == OWNERSHIP_STOP_RESET_OWNED_INTENT
            ? "GPU reset of owned intent" : "GPU reset of an unreturned write");
        char resetDetail[256] = {};
        bool resetWriteAttempted = false;
        bool resetOk = service_reset_all(resetDetail, sizeof(resetDetail),
            &resetWriteAttempted);
        coolingSecured = coolingSecured || resetOk;
        debug_log("service_main: shutdown GPU reset ok=%d attempted=%d (%s)\n",
            resetOk ? 1 : 0, resetWriteAttempted ? 1 : 0, resetDetail);
        if (!resetOk && resetWriteAttempted) {
            service_latch_auto_restore_lockout(
                SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
                "graceful shutdown reset hardware write did not complete");
        }
    } else {
        debug_log("service_main: graceful shutdown has no owned intent and no unreturned write;"
                  " skipping all GPU reset writes\n");
    }
    return coolingSecured;
}

#endif  // GREEN_CURVE_MAIN_SERVICE_HOST_PASSES_H
