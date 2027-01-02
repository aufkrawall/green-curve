// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Fail-closed automatic-restore state transitions shared by the single
// lifecycle worker and the controlled-restart authorization path.

// Defined in shards the aggregator includes after this one.
static void service_clear_controlled_recovery_files();
static void debug_log_drain_pending_for_crash();
static bool service_ownership_marker_committed();

// Stop every autonomous restoration path without touching live hardware. The
// user's saved profile remains available for an explicit GUI/CLI apply, which
// is the only action permitted to acknowledge and clear this safety lockout.
// Callers serialize this with a real hardware write by holding the runtime
// lock; pre-write authorization failures may call it without that lock.
static void service_disable_automatic_restore(DWORD lockoutReason,
    const char* context, bool keepRunningFan = false,
    bool keepEmergencyOwnership = false) {
    service_latch_auto_restore_lockout(lockoutReason, context);
    service_clear_restart_reapply_snapshot();
    service_clear_oc_apply_stamp();
    InterlockedExchange(&g_serviceReapplyInProgress, 0);
    EnterCriticalSection(&g_appLock);
    g_app.pendingDeviceRecovery = false;
    if (keepRunningFan) {
        LeaveCriticalSection(&g_appLock);
        debug_log("automatic restore: disabled while keeping live fan maintenance (%s)\n", context);
        return;
    }
    if (!keepEmergencyOwnership) {
        g_serviceHasActiveDesired = false;
        memset(&g_serviceActiveDesired, 0, sizeof(g_serviceActiveDesired));
        memset(&g_serviceActiveDesiredGpu, 0, sizeof(g_serviceActiveDesiredGpu));
        g_serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_NONE;
        g_serviceActiveProfileSlot = 0;
    } else {
        // Emergency fan ownership must stay completely separate from rolled-back
        // tuning intent (OC, memory, power, locks, VF points, advanced domains,
        // profile slot attribution) so a later fan-only Apply can never
        // resurrect rolled-back settings for automatic restoration.
        const DesiredSettings prev = g_serviceActiveDesired;
        const GpuAdapterInfo prevGpu = g_serviceActiveDesiredGpu;
        DesiredSettings fanOnly = {};
        initialize_desired_settings_defaults(&fanOnly);
        fanOnly.lockCi = -1;
        fanOnly.powerLimitPct = POWER_LIMIT_DEFAULT_PCT;
        fanOnly.hasFan = 1;
        fanOnly.fanAuto = 0;
        if (prev.hasFan && prev.fanMode == FAN_MODE_CURVE) {
            fanOnly.fanMode = FAN_MODE_CURVE;
            fanOnly.fanCurve = prev.fanCurve;
        } else if (prev.hasFan && prev.fanMode == FAN_MODE_FIXED &&
                   prev.fanPercent > 0) {
            fanOnly.fanMode = FAN_MODE_FIXED;
            fanOnly.fanPercent = prev.fanPercent;
        } else {
            fanOnly.fanMode = FAN_MODE_FIXED;
            fanOnly.fanPercent = FAN_RUNTIME_EMERGENCY_PERCENT;
        }
        g_serviceActiveDesired = fanOnly;
        if (prevGpu.valid) {
            g_serviceActiveDesiredGpu = prevGpu;
        } else if (g_app.selectedGpu.valid) {
            g_serviceActiveDesiredGpu = g_app.selectedGpu;
        }
        g_serviceHasActiveDesired = true;
        g_serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_AD_HOC;
        g_serviceActiveProfileSlot = 0;
    }
    g_app.fanCurveRuntimeActive = false;
    g_app.fanFixedRuntimeActive = false;
    LeaveCriticalSection(&g_appLock);
    // When the caller already owns the runtime lock, the fan worker is either
    // outside a pulse or waiting for that same lock, and that wait also ends on
    // the stop event.  Signalling is therefore enough: the worker exits after
    // the atomic state transition is published, and this fail-closed path does
    // not block on it.  The worker handle is reaped by the next ensure/stop.
    if (service_runtime_lock_held_by_current_thread()) {
        if (g_serviceFanStopEvent) SetEvent(g_serviceFanStopEvent);
    } else {
        stop_service_fan_runtime_thread();
    }
    // What was published before still names the settings retired above.
    if (g_serviceControlStateValid && service_runtime_lock_held_by_current_thread())
        service_publish_control_state();
    debug_log("automatic restore: disabled without a hardware write (%s%s)\n",
        context && context[0] ? context : "unspecified safety condition",
        keepEmergencyOwnership ? "; emergency fan ownership retained" : "");
}

// Whether a settings snapshot for the controlled restart exists on disk.  Used
// by the poisoned-runtime exit, which may not consult the live intent it can no
// longer trust; file system only, no hardware.
static ServiceRestartSnapshotState service_restart_snapshot_state() {
    char path[MAX_PATH] = {};
    if (!service_active_desired_persist_path(path, sizeof(path)))
        return SERVICE_RESTART_SNAPSHOT_UNKNOWN;
    HANDLE h = gc_CreateFileUtf8(path, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return SERVICE_RESTART_SNAPSHOT_PRESENT;
    }
    DWORD error = GetLastError();
    return (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        ? SERVICE_RESTART_SNAPSHOT_ABSENT : SERVICE_RESTART_SNAPSHOT_UNKNOWN;
}

// A corroborated driver failure poisoned the runtime while no settings intent
// existed: restart plainly.  Nothing can be replayed, so automatic restore stays
// armed for the next logon/explicit apply.  Reporting STOPPED with an error lets
// the SCM's non-crash failure actions start a fresh process with fresh driver
// libraries; that start hands back anything a previous write still owned.
[[noreturn]] static void service_exit_poisoned_runtime_for_ordinary_restart(
    const char* reason) {
    service_clear_controlled_recovery_files();
    service_clear_oc_apply_stamp();
    debug_log("controlled recovery: poisoned runtime holds no settings intent (%s); ordinary restart, automatic restore stays armed\n",
        reason && reason[0] ? reason : "corroborated driver failure");
    debug_log_drain_pending_for_crash();
    g_serviceStatus.dwControlsAccepted = 0;
    g_serviceStatus.dwWin32ExitCode = ERROR_PROCESS_ABORTED;
    g_serviceStatus.dwServiceSpecificExitCode = 0;
    g_serviceStatus.dwCheckPoint = 0;
    g_serviceStatus.dwWaitHint = 0;
    g_serviceStatus.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);
    ExitProcess(ERROR_PROCESS_ABORTED);
}

// Decide how a poisoned runtime leaves (service_poisoned_runtime_exit_plan) and
// take the plain-restart exit here; the caller handles the other two plans.
static ServicePoisonedRuntimeExit service_poisoned_runtime_plan_or_exit(
    const char* reason, bool corroboratedDriverFailure) {
    const ServiceRestartSnapshotState snapshot = service_restart_snapshot_state();
    const bool liveIntent = g_serviceHasActiveDesired;
    const bool ownedState = service_ownership_marker_committed();
    const ServicePoisonedRuntimeExit plan = service_poisoned_runtime_exit_plan(
        corroboratedDriverFailure, snapshot, liveIntent, ownedState);
    debug_log("controlled recovery: poisoned runtime exit plan=%d corroborated=%d snapshot=%d liveIntent=%d ownedState=%d\n",
        (int)plan, corroboratedDriverFailure ? 1 : 0, (int)snapshot, liveIntent ? 1 : 0,
        ownedState ? 1 : 0);
    if (plan == SERVICE_POISONED_EXIT_ORDINARY_RESTART) {
        service_exit_poisoned_runtime_for_ordinary_restart(reason);
    }
    return plan;
}

// The recovery helper's fail-closed cleanup.  It may only remove the
// continuation files of ITS generation. The authorization is nonce-bound and
// pinned without delete sharing. The snapshot is independently fingerprinted
// and deleted through its own handle: startup can proceed even if clearing the
// authorization failed, so its pathname alone never proves ownership. Snapshot
// delete sharing lets a newer generation replace it without waiting for us.
static void service_clear_controlled_recovery_files_if_owned(const char* nonceHex) {
    char path[MAX_PATH] = {};
    BYTE nonce[SERVICE_CONTROLLED_RECOVERY_NONCE_BYTES] = {};
    if (!service_controlled_recovery_authorization_path(path, sizeof(path)) ||
        !service_parse_controlled_recovery_nonce(nonceHex, nonce)) {
        debug_log("controlled recovery helper: cleanup skipped (no authorization path or nonce)\n");
        return;
    }
    HANDLE file = gc_CreateFileUtf8(path, GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        debug_log("controlled recovery helper: no authorization to clear (error=%lu); continuation files left alone\n",
            GetLastError());
        SecureZeroMemory(nonce, sizeof(nonce));
        return;
    }
    ServiceControlledRecoveryAuthorization authorization = {};
    DWORD read = 0;
    const bool owned = ReadFile(file, &authorization, sizeof(authorization), &read, nullptr) &&
        read == sizeof(authorization) && authorization.magic == SERVICE_CONTROLLED_RECOVERY_MAGIC &&
        authorization.version == SERVICE_CONTROLLED_RECOVERY_VERSION &&
        authorization.size == sizeof(authorization) &&
        service_controlled_recovery_nonce_equal(nonce, authorization.nonce);
    bool deleted = false;
    GcRestartSnapshotCleanup snapshotCleanup = GC_RESTART_SNAPSHOT_PRESERVED;
    DWORD snapshotError = ERROR_SUCCESS;
    if (owned) {
        char snapshotPath[MAX_PATH] = {};
        if (service_active_desired_persist_path(snapshotPath, sizeof(snapshotPath))) {
            HANDLE snapshot = gc_CreateFileUtf8(snapshotPath, GENERIC_READ | DELETE,
                FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (snapshot != INVALID_HANDLE_VALUE) {
                snapshotCleanup = gc_restart_snapshot_cleanup(snapshot,
                    authorization.snapshot, &snapshotError);
                CloseHandle(snapshot);
            } else {
                snapshotError = GetLastError();
                if (snapshotError != ERROR_FILE_NOT_FOUND && snapshotError != ERROR_PATH_NOT_FOUND)
                    snapshotCleanup = GC_RESTART_SNAPSHOT_CLEANUP_FAILED;
            }
        } else {
            snapshotCleanup = GC_RESTART_SNAPSHOT_CLEANUP_FAILED;
            snapshotError = ERROR_PATH_NOT_FOUND;
        }
        FILE_DISPOSITION_INFO disposition = {};
        disposition.DeleteFile = TRUE;
        deleted = SetFileInformationByHandle(file, FileDispositionInfo, &disposition,
            sizeof(disposition)) != FALSE;
    }
    const DWORD error = owned && !deleted ? GetLastError() : ERROR_SUCCESS;
    CloseHandle(file);
    SecureZeroMemory(&authorization, sizeof(authorization));
    SecureZeroMemory(nonce, sizeof(nonce));
    debug_log("controlled recovery helper: %s (authorizationDeleted=%d error=%lu snapshotCleanup=%d snapshotError=%lu)\n",
        owned ? "cleared its own continuation files"
              : "authorization belongs to another generation; continuation files left alone",
        deleted ? 1 : 0, (unsigned long)error, (int)snapshotCleanup, (unsigned long)snapshotError);
}

// A validated controlled recovery that will not run must not leave its
// provisional intent behind: g_serviceReapplyInProgress keeps the published GPU
// phase at REAPPLYING ("GPU reconnecting") until something clears it, and
// without a write nothing would.  The lockout itself is left as it is.
static void service_drop_provisional_recovery_intent(const char* reason) {
    lock_service_runtime();
    const bool wasReapplying = InterlockedExchange(&g_serviceReapplyInProgress, 0) != 0;
    EnterCriticalSection(&g_appLock);
    g_serviceHasActiveDesired = false;
    memset(&g_serviceActiveDesired, 0, sizeof(g_serviceActiveDesired));
    memset(&g_serviceActiveDesiredGpu, 0, sizeof(g_serviceActiveDesiredGpu));
    g_serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_NONE;
    g_serviceActiveProfileSlot = 0;
    LeaveCriticalSection(&g_appLock);
    unlock_service_runtime();
    debug_log("controlled recovery: provisional intent dropped (%s; wasReapplying=%d)\n",
        reason && reason[0] ? reason : "recovery will not run", wasReapplying ? 1 : 0);
}

// ---- An SCM failure-action start yields to a pending controlled recovery ----
//
// The controlled exit leaves the service in STOP_PENDING, which the SCM counts
// as a failure: 2 s later its failure action starts an ordinary instance.  The
// nonce-bound helper normally starts the recovery instance long before that,
// but when it is late the ordinary instance used to win, delete the
// authorization, hand the GPU back to stock and leave the profile unrestored.
// Now that instance steps aside (service_ordinary_start_yields_to_recovery_helper)
// and the helper waits through it (service_classify_controlled_recovery_scm_stop_state).

#ifndef SERVICE_START_REASON_RESTART_ON_FAILURE
#define SERVICE_START_REASON_RESTART_ON_FAILURE 0x00000008
#endif

static bool service_query_scm_start_reason(DWORD* reasonOut);

// Whether the process (pid, creation time) is still running.
static bool service_process_identity_alive(DWORD pid, ULONGLONG creationTime100ns) {
    if (pid == 0 || creationTime100ns == 0) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    ULONGLONG created = 0;
    const bool alive = service_query_process_creation_time_100ns(process, &created) &&
        created == creationTime100ns && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    CloseHandle(process);
    return alive;
}

// A helper-validated, fresh, same-boot authorization, read without its nonce
// and without consuming it.
static bool service_peek_pending_controlled_recovery(
    ServiceControlledRecoveryAuthorization* out) {
    char path[MAX_PATH] = {};
    if (!out || !service_controlled_recovery_authorization_path(path, sizeof(path))) return false;
    HANDLE file = gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD read = 0, trailingRead = 0;
    BYTE trailing = 0;
    bool ok = ReadFile(file, out, sizeof(*out), &read, nullptr) && read == sizeof(*out) &&
        ReadFile(file, &trailing, sizeof(trailing), &trailingRead, nullptr) && trailingRead == 0;
    CloseHandle(file);
    ServiceBootIdentity boot = {};
    const ULONGLONG now = GetTickCount64();
    return ok && out->magic == SERVICE_CONTROLLED_RECOVERY_MAGIC &&
        out->version == SERVICE_CONTROLLED_RECOVERY_VERSION && out->size == sizeof(*out) &&
        out->helperValidationMagic == SERVICE_CONTROLLED_RECOVERY_HELPER_VALIDATION_MAGIC &&
        service_query_boot_identity(&boot) && service_boot_identity_equal(out->bootIdentity, boot) &&
        out->createdUptimeMs != 0 && out->createdUptimeMs <= now &&
        now - out->createdUptimeMs < SERVICE_CONTROLLED_RECOVERY_MAX_AGE_MS;
}

// Called before the startup gate clears recovery state.  Returns for every
// start except a failure-action start racing a live helper, which it ends.
static void service_yield_to_controlled_recovery_helper_if_pending(DWORD argc, LPWSTR* argv) {
    for (DWORD i = 1; argv && i < argc; ++i) {
        if (argv[i] && _wcsicmp(argv[i], L"--controlled-recovery") == 0) return;
    }
    DWORD startReason = 0;
    const bool restartOnFailure = service_query_scm_start_reason(&startReason) &&
        (startReason & SERVICE_START_REASON_RESTART_ON_FAILURE) != 0;
    if (!restartOnFailure) return;
    ServiceControlledRecoveryAuthorization pending = {};
    const bool authorizationPending = service_peek_pending_controlled_recovery(&pending);
    const bool previousGone = authorizationPending && !service_process_identity_alive(
        pending.previousProcessId, pending.previousProcessCreationTime100ns);
    const bool helperAlive = authorizationPending && service_process_identity_alive(
        pending.helperProcessId, pending.helperProcessCreationTime100ns);
    SecureZeroMemory(&pending, sizeof(pending));
    const bool yield = service_ordinary_start_yields_to_recovery_helper(
        restartOnFailure, authorizationPending, previousGone, helperAlive);
    debug_log("controlled recovery: failure-action start (reason=0x%08lX) pending=%d previousGone=%d helperAlive=%d -> %s\n",
        (unsigned long)startReason, authorizationPending ? 1 : 0, previousGone ? 1 : 0,
        helperAlive ? 1 : 0, yield ? "yielding to the recovery helper" : "ordinary start");
    if (!yield) return;
    debug_log_drain_pending_for_crash();
    g_serviceStatus.dwControlsAccepted = 0;
    g_serviceStatus.dwWin32ExitCode = ERROR_RETRY;
    g_serviceStatus.dwServiceSpecificExitCode = 0;
    g_serviceStatus.dwCheckPoint = 0;
    g_serviceStatus.dwWaitHint = 0;
    g_serviceStatus.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);
    ExitProcess(ERROR_RETRY);
}

static ServiceRestartPreparation g_serviceRestartPreparation = {
    SRWLOCK_INIT, CONDITION_VARIABLE_INIT, &g_serviceRestartPreparing};

static bool service_has_live_restart_helper() {
    HANDLE helper = (HANDLE)InterlockedCompareExchangePointer(
        (PVOID volatile*)&g_serviceRestartHelperProcess, nullptr, nullptr);
    return helper != nullptr && WaitForSingleObject(helper, 0) == WAIT_TIMEOUT;
}

static void service_reap_helper_handle(HANDLE helper) {
    if (!helper) return;
    if (WaitForSingleObject(helper, 0) == WAIT_TIMEOUT) {
        TerminateProcess(helper, 1);
        WaitForSingleObject(helper, 2000);
    }
    CloseHandle(helper);
}

static bool service_stop_or_restart_requested() {
    return InterlockedExchangeAdd(&g_serviceExternalStopRequested, 0) != 0 ||
        InterlockedExchangeAdd(&g_serviceRestartRequested, 0) != 0;
}

// service_main's verdict once it was woken to stop. The caller holds the runtime
// lock, which an explicit Apply/Reset holds while it withdraws a restart.
static ServiceStopDecision service_decide_stop_locked(bool lifecycleWorkerFailed) {
    const bool externalStop =
        InterlockedExchangeAdd(&g_serviceExternalStopRequested, 0) != 0;
    const bool restartRequested =
        InterlockedExchangeAdd(&g_serviceRestartRequested, 0) != 0;
    const ServiceStopDecision decision = service_stop_decide(
        lifecycleWorkerFailed, externalStop, restartRequested);
    debug_log("service_main: woken to stop -> %s (externalStop=%d workerFailed=%d restartRequested=%d)\n",
        service_stop_decision_name(decision), externalStop ? 1 : 0,
        lifecycleWorkerFailed ? 1 : 0, restartRequested ? 1 : 0);
    if (decision == SERVICE_STOP_SHUTDOWN &&
        (restartRequested ||
         InterlockedExchangeAdd(&g_serviceRestartPreparing, 0) != 0 ||
         InterlockedCompareExchangePointer(
             (PVOID volatile*)&g_serviceRestartHelperProcess,
             nullptr, nullptr) != nullptr)) {
        service_abort_controlled_restart(externalStop
            ? "external SCM stop/shutdown superseded controlled recovery"
            : "lifecycle worker failure superseded controlled recovery");
    }
    return decision;
}

static void service_replace_restart_helper_handle(HANDLE nextHelper) {
    service_reap_helper_handle((HANDLE)InterlockedExchangePointer(
        (PVOID volatile*)&g_serviceRestartHelperProcess, nextHelper));
}
