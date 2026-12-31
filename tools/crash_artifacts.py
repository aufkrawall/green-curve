"""Crash-artifact source gates and Linux debug-symbol extraction.

Split out of build.py so the build script stays under its size ratchet; build.py
owns the CLI and passes its paths, tool locations and check helpers in through
`ctx`.  Nothing here imports build.py, so the dependency runs one way only —
the same contract security_gates/ui_gates/fan_gates/linux_gates follow.

Two subjects, one module, because they are two halves of the same guarantee:
a crash is only diagnosable if the artifact lands somewhere findable AND
something can resolve its addresses.  release_manifest.py sets the precedent for
a module owning both a build step and the guards that describe it.

`ctx` is any object exposing SOURCE_DIR, SCRIPT_DIR, DIST_DIR, ZIG_EXE and
LLVM_MINGW_DIR.
"""
import os
import re
import subprocess


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


# ---------------------------------------------------------------------------
# Source gates
# ---------------------------------------------------------------------------

def _check_driver_recovery_wiring(ctx, require_text, forbid_text, require_order):
    """What feeds, binds and runs the driver-recovery flow.

    The flow (driver_recovery_flow.h) is sequence-tested in
    tests/driver_recovery_sequence_tests.cpp, but the harness compiles no
    service shard, so the calls around it are pinned here. Every check scans a
    single file: a combined surface that also holds the callee's definition
    cannot see a dropped call.
    """
    ops_cpp = _p(ctx, "main_service_driver_recovery.cpp")
    require_text(ops_cpp, "service_driver_recovery_arm(runtime, SERVICE_RESTART_LOOP_THRESHOLD);",
                 "startup arms the validated recovery through the shared flow")
    require_text(ops_cpp, "service_driver_restore_attempt(runtime, detail, sizeof(detail));",
                 "the worker's restore runs the shared flow")
    for name in ("main_service_lifecycle_apply.cpp", "main_service_lifecycle_events.cpp",
                 "main_service_logon_coordinator.cpp", "main_service_controlled_restart.cpp",
                 "main_service_driver_recovery.cpp"):
        forbid_text(_p(ctx, name), "SERVICE_LIFECYCLE_EVENT_DRIVER_WRITE_STARTED",
                    "only the shared flow authorizes the driver-recovery write")
    # Each step binds the runtime call it stands for.
    bindings = (
        ("bool proof_allows(", "service_auto_restore_allowed_after_driver_event(&reason, &ageMs)"),
        ("void disable_automatic_restore(", "service_disable_automatic_restore(reason, context);"),
        ("unsigned recent_recoveries()", "service_count_recent_restarts()"),
        ("void signal_worker()", "service_lifecycle_signal();"),
        ("void publish_provisional_intent()", "g_serviceHasActiveDesired = true;"),
        ("void publish_provisional_intent()", "InterlockedExchange(&g_serviceReapplyInProgress, 1);"),
        ("bool update_install_takes_runtime()", "service_update_install_release_and_block()"),
        ("bool gpu_ready(", "hardware_initialize(detail, detailSize)"),
        ("bool gpu_ready(", "service_select_restart_reapply_gpu("),
        ("void prepare_write()", "service_build_full_restore_request(&g_serviceActiveDesired, &desired);"),
        ("void prepare_write()", "gpuEpoch = service_selected_gpu_capture_write_epoch();"),
        ("bool capture_mature_proof(", "service_capture_mature_oc_apply_proof(&matureProof, &age)"),
        ("bool write_target_current()", "service_selected_gpu_write_epoch_is_current(gpuEpoch)"),
        ("bool apply_full_intent(", "service_apply_desired_settings(&desired, false,"),
        ("bool commit_proof(", "service_restore_mature_oc_apply_proof(matureProof)"),
        ("bool commit_proof(", "service_record_oc_apply_stamp()"),
        ("void write_restart_snapshot()", "service_write_restart_reapply_snapshot();"),
        ("void retire_controlled_recovery()", "InterlockedExchange(&g_serviceReapplyInProgress, 0);"),
        ("void latch_write_failure(", "service_lifecycle_latch_write_failure(SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY,"),
        ("ServiceLifecycleResult finish_write(", "service_lifecycle_set_result_locked("),
    )
    for anchor, needle in bindings:
        ctx.require_text_in_operation(ops_cpp, anchor, needle,
                                      f"driver-recovery step `{anchor}` binds `{needle}`")

    # The old process: the VEH publishes its corroboration before the crash
    # count the watchdog acts on; abandonment counts as corroborated only with
    # both; the exit plan probes the snapshot a replay needs.
    require_order(_p(ctx, "main_crash_artifacts.cpp"), "InterlockedExchange(&g_nvmlVhCrashed, 1);",
                  "InterlockedIncrement(&g_nvmlCrashCount);",
                  "a claimed driver fault is corroborated before it is counted")
    identity_cpp = _p(ctx, "main_service_runtime_identity.cpp")
    require_text(identity_cpp, "bool corroborated = InterlockedExchangeAdd(&g_nvmlVhCrashed, 0) != 0 &&",
                 "mutex abandonment is corroborated by the VEH record")
    require_order(identity_cpp, "InterlockedExchange(&g_serviceRuntimePoisonCorroborated, 1);",
                  "service_emergency_restart_from_poisoned_runtime(",
                  "the corroboration is published before the poisoned-runtime exit")
    require_text(_p(ctx, "main_service_host.cpp"),
                 "InterlockedExchangeAdd(&g_serviceRuntimePoisonCorroborated, 0) != 0",
                 "the watchdog's poisoned exit carries the corroboration")
    ctx.require_order_in_operation(_p(ctx, "main_service_recovery.cpp"),
        "static ServicePoisonedRuntimeExit service_poisoned_runtime_plan_or_exit(",
        "service_restart_snapshot_state();", "service_poisoned_runtime_exit_plan(",
        "the exit plan is fed the on-disk snapshot state")

    # Every successful write leaves what a later recovery replays.
    require_order(_p(ctx, "main_service_pipe_switch.cpp"), "service_write_restart_reapply_snapshot();",
                  "bool proofRecorded = service_record_oc_apply_stamp();",
                  "a successful Apply writes the restart snapshot and starts a proof")
    lifecycle_apply = _p(ctx, "main_service_lifecycle_apply.cpp")
    for anchor in ("static void service_lifecycle_attempt_logon()",
                   "static void service_lifecycle_attempt_standby_restore()"):
        ctx.require_text_in_operation(lifecycle_apply, anchor, "service_write_restart_reapply_snapshot();",
                                      f"{anchor} leaves a restart snapshot after its write")

    # The fresh process: validation, then the handback scope it implies, then
    # arming; the worker runs the restore on every wake after the handback;
    # the device arrival reads the in-progress flag the arming published.
    host_cpp = _p(ctx, "main_service_host.cpp")
    require_order(host_cpp, "service_prepare_controlled_recovery_startup(argc, argv);",
                  "service_ownership_handback_prepare_at_startup(",
                  "the controlled-recovery validation precedes the handback decision")
    require_order(host_cpp, "service_ownership_handback_prepare_at_startup(",
                  "service_arm_validated_controlled_recovery();",
                  "the handback decision precedes arming the recovery")
    require_text(_p(ctx, "main_service_ownership_handback.cpp"),
                 "ownership_handback_windows_start_scope(controlledRecoveryValidated)",
                 "a validated recovery hands back the fan only")
    coordinator_cpp = _p(ctx, "main_service_logon_coordinator.cpp")
    require_order(coordinator_cpp, "service_lifecycle_attempt_ownership_handback();",
                  "service_lifecycle_attempt_driver_restore();",
                  "the lifecycle worker attempts the driver restore after the handback")
    ctx.require_order_in_operation(coordinator_cpp, "if (inbox.selectedGpuArrivalPending)",
        "InterlockedExchangeAdd(&g_serviceReapplyInProgress, 0) != 0;",
        "service_selected_gpu_arrival_action(wasRemoved, hasIntent, recoveryPending);",
        "a device arrival during a pending recovery write is read as readiness")


def _check_boot_session_wiring(ctx, require_text, forbid_text, require_order):
    """The per-boot identity and what it gates (2026-12-24).

    SystemBootEnvironmentInformation's BootIdentifier repeats across reboots,
    so every same-boot check passed across boots. The identity is now a token
    in a volatile registry key (service_boot_session_policy.h, tests
    14960-14985); the shards that bind it are pinned here, single file each.
    """
    clock_cpp = _p(ctx, "main_service_recovery_clock.cpp")
    for needle in ("SystemBootEnvironmentInformation", "query(90u"):
        forbid_text(clock_cpp, needle,
                    "the boot identity is never the boot-invariant BootIdentifier again")
    ctx.require_text_in_operation(clock_cpp,
        "static BOOL CALLBACK service_resolve_boot_session_once(",
        "service_boot_session_resolve(store, candidate)",
        "the boot identity is resolved through the shared, tested protocol")
    ctx.require_text_in_operation(clock_cpp,
        "static BOOL CALLBACK service_resolve_boot_session_once(",
        "store.root = HKEY_LOCAL_MACHINE;",
        "the service's token lives under HKLM, which standard users cannot write")
    ctx.require_text_in_operation(clock_cpp,
        "static bool service_query_boot_identity(",
        "service_boot_identity_is_session_token(*out)",
        "only a tagged session token is handed out as the boot identity")
    store_h = _p(ctx, "service_boot_session_win32.h")
    ctx.require_order_in_operation(store_h, "bool create_or_open(",
        "REG_OPTION_NON_VOLATILE", "REG_OPTION_VOLATILE",
        "the parent is created non-volatile before the volatile session key, "
        "so the persisted HKLM lockout value is never put under a volatile key")
    handback_cpp = _p(ctx, "main_service_ownership_handback.cpp")
    anchor = "static void service_ownership_handback_prepare_at_startup("
    ctx.require_order_in_operation(handback_cpp, anchor,
        "ownership_handback_other_boot_pauses_auto_restore(plan, markerBootToken, endNote)",
        "service_ownership_marker_clear(",
        "a marker from a boot that ended with settings applied pauses automatic "
        "restore before it is discarded")
    ctx.require_order_in_operation(handback_cpp, anchor,
        "ownership_handback_other_boot_pauses_auto_restore(plan, markerBootToken, endNote)",
        "SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,\n            \"the previous Windows session ended",
        "the pause is the sticky lockout only an explicit Apply clears")
    _check_session_note(ctx, require_order, handback_cpp, anchor)


def _check_session_note(ctx, require_order, handback_cpp, startup):
    """The note that a session was suspended or shutting down
    (service_session_note_policy.h, tests 14986-14989) is written before that
    can end the session, and never outlives it."""
    host_cpp = _p(ctx, "main_service_host.cpp")
    handler = "static DWORD WINAPI service_control_handler_ex("
    ctx.require_order_in_operation(host_cpp, handler, "dwEventType == PBT_APMSUSPEND",
        "service_session_note_suspend_from_handler();",
        "the suspend note is on disk before the handler lets Windows suspend")
    ctx.require_text_in_operation(host_cpp, handler,
        "if (dwControl == SERVICE_CONTROL_SHUTDOWN) service_session_note_shutdown_from_handler();",
        "only a Windows shutdown, never a manual stop, notes the end of the session")
    require_order(host_cpp, 'service_session_note_sync("service stop");',
        "service_decide_stop_locked(lifecycleWorkerFailed);",
        "the shutdown note is written before the stop waits for anything")
    note_cpp = _p(ctx, "main_service_session_note.cpp")
    for operation in ("static void service_session_note_suspend_from_handler()",
                      "static ServiceSessionNoteAction service_session_note_apply(",
                      "static bool service_session_note_write_file("):
        ctx.forbid_text_in_operation(note_cpp, operation, "debug_log",
            "the suspend note is written without file-backed logging in the control handler")
    ctx.require_order_in_operation(handback_cpp,
        "static bool service_ownership_marker_ensure_before_write(bool forReset)",
        'service_session_note_sync("hardware write");', "service_ownership_marker_store(&marker)",
        "a session that writes again is no longer noted as ended")
    ctx.require_order_in_operation(handback_cpp, startup,
        "service_ownership_marker_clear(ownership_handback_verdict_name(plan.verdict))",
        'service_session_note_sync("marker discarded at startup");',
        "the note is removed only after the marker it explains")
    ctx.require_order_in_operation(_p(ctx, "main_service_logon_coordinator.cpp"),
        "static void service_lifecycle_process_wake(",
        "service_session_note_sync(inbox.resumeDiagnosticPending", "service_lifecycle_attempt_standby_restore();",
        "a resume removes the note before anything is applied again")


def _check_runtime_lock_bookkeeping(ctx):
    """Only the owner of the runtime mutex touches its owner/depth/holder
    bookkeeping. A rejected acquisition after poison used to zero it from a
    thread that usually did not own the mutex, so a wedged holder that came
    back failed its own release as unbalanced, latched a lockout and exited
    with the wrong code under a controlled restart (2026-12-24 review)."""
    identity_cpp = _p(ctx, "main_service_runtime_identity.cpp")
    reject = "[[noreturn]] static void service_runtime_reject_poisoned_acquisition("
    for needle in ("g_serviceRuntimeLockOwnerThreadId = 0;", "g_serviceRuntimeLockDepth = 0;",
                   "service_runtime_lock_holder_clear("):
        ctx.forbid_text_in_operation(identity_cpp, reject, needle,
            "a rejected acquisition never rewrites the lock owner's bookkeeping")
    ctx.require_order_in_operation(identity_cpp,
        "[[noreturn]] static void service_runtime_mutex_abandoned(",
        "g_serviceRuntimeLockDepth = 0;", "ReleaseMutex(g_serviceRuntimeLock);",
        "the abandoned-mutex path clears ownership before it releases the mutex")


# Every named kernel object in source/ by its literal prefix. Global\ is one
# directory every account can create names in, and so is Local\ inside the
# service (session 0 maps it to the same directory); only the names below may
# use them, each for a reason that does not involve the service's own state.
_NAMED_OBJECT_LITERAL = re.compile(r'"((?:Global|Local)\\\\[^"]*)"')
_NAMED_OBJECT_ALLOWED = {
    # The GUI's per-session single-instance objects (never used by the service).
    ("main.cpp", "Local\\\\GreenCurveSingleInstance"),
    ("app_shared.h", "Local\\\\GreenCurveMainWindowReady"),
}


def _check_service_private_locks(ctx, require_text, require_order):
    """The service's cross-process locks live in the LocalSystem-bound private
    namespace of service_private_lock_win32.h (tests 15010-15019): created with
    a protected DACL, refused unless only privileged trustees can hold them,
    and never waited on without a bound."""
    lock_h = _p(ctx, "service_private_lock_win32.h")
    ctx.require_text_in_operation(lock_h, "static inline PSID service_private_lock_boundary_sid(",
        "CreateWellKnownSid(WinLocalSystemSid,",
        "a namespace without an explicit boundary SID is bound to LocalSystem")
    ctx.require_text_in_operation(lock_h,
        "static inline bool service_private_lock_namespace_ensure_locked(",
        "AddSIDToBoundaryDescriptor(&boundary, sid)",
        "the namespace boundary carries the boundary SID")
    ctx.require_text_in_operation(lock_h, "static inline bool service_private_lock_make_descriptor(",
        'L"D:P(A;;GA;;;%ls)"', "namespace and lock objects get a protected DACL for the boundary SID")
    open_op = "static inline ServicePrivateLockStatus service_private_lock_open("
    ctx.require_order_in_operation(lock_h, open_op, "CreateMutexExW(&attributes, name, 0,",
        "service_private_lock_handle_is_trusted(mutex, sid, &trustError)",
        "every opened lock is verified before it is handed out")
    ctx.forbid_text_in_operation(lock_h, open_op, "WaitFor", "opening a lock never waits")
    wait_op = "static inline ServicePrivateLockStatus service_private_lock_wait("
    ctx.require_text_in_operation(lock_h, wait_op, "timeoutMs == INFINITE",
        "an unbounded wait is refused")
    acquire = "static inline ServicePrivateLockStatus service_private_lock_acquire("
    ctx.require_order_in_operation(lock_h, acquire, "service_private_lock_open(ns, leaf, &mutex, diag)",
        "service_private_lock_wait(mutex, timeoutMs, nullptr, diag)",
        "an acquisition waits only on a verified handle")
    shard = _p(ctx, "main_service_private_lock.cpp")
    require_text(shard, 'L"GreenCurveServiceLocks", nullptr);',
                 "the service's lock namespace uses the LocalSystem boundary")
    for name, anchor, leaf in (
            ("main_service_persist.cpp", "static HANDLE service_acquire_auto_restore_lockout_mutex()",
             "SERVICE_AUTO_RESTORE_LOCKOUT_LOCK_NAME"),
            ("main_service_recovery_ledger.cpp", "static HANDLE service_acquire_recovery_ledger_mutex()",
             "SERVICE_RECOVERY_LEDGER_LOCK_NAME")):
        path = _p(ctx, name)
        ctx.require_text_in_operation(path, anchor, f"service_acquire_private_lock({leaf},",
                                      f"{name} takes its lock from the LocalSystem-only namespace")
        for needle in ("CreateMutex", "WaitForSingleObject", "INFINITE"):
            ctx.forbid_text_in_operation(path, anchor, needle,
                                         f"{name} never opens or waits on its lock directly")

    # The service resolves a logon profile under the account's own config
    # lock, taken before the ordinary lock (config_storage_lock_win32.h).
    sessions = _p(ctx, "main_service_sessions.cpp")
    resolve = "static ServiceLogonProfileResolveResult service_load_logon_profile_from_context("
    ctx.require_order_in_operation(sessions, resolve,
        "service_enter_config_account_lock(context, &accountLock)",
        "enter_config_storage_lock(&configMutex)",
        "the logon transaction takes the account lock before the ordinary config lock")
    ctx.require_order_in_operation(sessions, resolve,
        "leave_config_storage_lock(configMutex);\n    leave_config_storage_lock_for_account(&accountLock);",
        "return transactionResult;", "the logon transaction leaves both locks in reverse order")
    ctx.require_text_in_operation(sessions, "static bool service_enter_config_account_lock(",
        "enter_config_storage_lock_for_account(token, g_serviceStopEvent, lock,",
        "the service's account-lock wait is interrupted by service stop")
    # A bound that expires must not cost the logon apply: the worker waits on
    # the busy lock itself, last in its wait set, and releases it at once.
    ctx.require_text_in_operation(sessions, "static bool service_enter_config_account_lock(",
        'service_busy_config_lock_note(&busy, "account");',
        "an expired account-lock wait arms the lifecycle worker's wait on that lock")
    ctx.require_text_in_operation(sessions, resolve,
        "if (config_storage_lock_busy_waiter(&busy)) service_busy_config_lock_note(&busy, \"machine\");",
        "an expired machine-lock wait arms the lifecycle worker's wait on that lock")
    worker_cpp = _p(ctx, "main_service_logon_coordinator.cpp")
    worker = "static DWORD WINAPI service_lifecycle_thread_proc(void*)"
    for first, second in (
            ("waits[waitCount++] = g_serviceMachineConfigChange;",
             "waits[waitCount++] = g_serviceBusyConfigLock.lock.mutex;"),
            ("waits[waitCount++] = g_serviceBusyConfigLock.lock.mutex;",
             "WaitForMultipleObjects(waitCount, waits, FALSE, INFINITE)"),
            ("wait == WAIT_ABANDONED_0 + configLockWait", "config_lock_waiter_release(&g_serviceBusyConfigLock);"),
            ("config_lock_waiter_release(&g_serviceBusyConfigLock);",
             "dxgiAdapterReadinessSignal, configLockFree);")):
        ctx.require_order_in_operation(worker_cpp, worker, first, second,
            "the worker retries a logon attempt when the busy config lock is free")
    ctx.require_order_in_operation(worker_cpp, "static void service_lifecycle_process_wake(",
        "dxgiAdapterReadinessSignal || configLockFree;", "service_lifecycle_attempt_logon();",
        "a free config lock counts as a reason to try the logon again")

    # The service never writes a user's config.ini: its own records about the
    # GPU live in its data folder (gpu_record_store_policy.h, 15117-15118).
    store_h = _p(ctx, "gpu_record_store.h")
    ctx.require_order_in_operation(store_h, "static bool gpu_record_store_path(",
        "case GPU_RECORD_STORE_SERVICE_DATA:", "resolve_service_machine_data_dir(dir, sizeof(dir))",
        "the service keeps its GPU records in its own data folder")
    for name, anchors in (
            ("main_gpu_state.cpp", ("static void persist_runtime_selective_gpu_offset_request(",
                                    "static void clear_runtime_selective_gpu_offset_request()",
                                    "static bool load_runtime_selective_gpu_offset_request(")),
            ("vf_tail_floor_runtime.h", ("static VfTailFloorUpdate vf_tail_floor_record_measurement(",))):
        for operation in anchors:
            ctx.forbid_text_in_operation(_p(ctx, name), operation, "g_app.configPath",
                "a GPU record is never written to the signed-in user's config.ini")

    # An unelevated process shares no lock with the shared bank's writers.
    shared_h = _p(ctx, "config_profile_shared_read.h")
    loader = "static bool load_profile_from_config("
    ctx.require_order_in_operation(shared_h, loader, "config_stable_read(",
        "machine_profile_slot_is_coherent(path, slot)",
        "a shared profile is read from one version of the bank, publication check included")
    ctx.require_text_in_operation(shared_h, loader, "if (!result.stable) {",
        "a bank that keeps changing is reported, never returned half read")

    require_text(shard, "config_storage_lock_prepare(lockErr, sizeof(lockErr));",
                 "the service prepares its config locks through the shared helper")
    require_order(_p(ctx, "main_service_host.cpp"), "service_prepare_config_lock();",
                  "service_cleanup_legacy_programdata();",
                  "the service opens its config locks before any thread impersonates a client")

    # The config lock is per account plus a privileged machine lock
    # (config_storage_lock_win32.h, tests 15100-15109).
    cfg = _p(ctx, "config_utils.cpp")
    cfg_h = _p(ctx, "config_storage_lock_win32.h")
    for needle in ("GreenCurveConfigMutex", "INFINITE"):
        ctx.forbid_text_in_operation(cfg, "bool enter_config_storage_lock(HANDLE* acquiredMutex)", needle,
                                     "the config lock has no shared name and no unbounded wait")
    require_text(cfg_h, 'L"GreenCurveConfigAccount", (PSID)s->accountSid,', "account lock bound to the process account")
    require_text(cfg_h, 'L"GreenCurveConfigMachine", (PSID)s->adminsSid,\n        (PSID)s->systemSid, CONFIG_MACHINE_LOCK_LABEL);',
                 "machine lock bound to Administrators and granting LocalSystem explicitly")
    require_text(cfg_h, "S:(ML;;NW;;;ME)", "account lock stays usable at medium integrity")
    require_text(cfg_h, "s->takeAccount = !isSystem;", "every process but LocalSystem takes its account lock")
    acct = "bool enter_config_storage_lock_for_account("
    ctx.require_order_in_operation(cfg, acct, "if (t_configLockDepth > 0) {",
        "service_private_lock_wait(mutex, timeout, cancelEvent, &diag);",
        "the account path is refused inside a transaction before it could wait")
    ctx.forbid_text_in_operation(cfg, acct, "EnterCriticalSection", "the account path never waits under g_configLock")

    # No other named object in a shared directory.
    for directory, _dirs, files in os.walk(ctx.SOURCE_DIR):
        for file_name in files:
            if not file_name.endswith((".c", ".cpp", ".h", ".hpp", ".inl")):
                continue
            path = os.path.join(directory, file_name)
            with open(path, "r", encoding="utf-8", errors="replace") as handle:
                text = handle.read()
            for match in _NAMED_OBJECT_LITERAL.finditer(text):
                if (file_name, match.group(1)) not in _NAMED_OBJECT_ALLOWED:
                    print("Regression source check FAILED: named kernel object "
                          f"{match.group(1)} in {file_name} uses a shared directory; "
                          "service-owned objects belong in service_private_lock_win32.h")
                    raise SystemExit(1)


def check_windows_crash_artifacts(ctx, require_text, forbid_text, require_order,
                                  require_text_count):
    """F-CRASH-1/2: where a Windows crash artifact goes, and which crashes make one.

    Two independent failure modes, neither visible after the fact:

      * A dump written to the current working directory is a dump nobody finds
        — %SystemRoot%\\System32 for the service, an arbitrary folder for a
        shell-launched GUI — and for the LocalSystem service it also leaves a
        SYSTEM-process dump outside the admin-only directory.
      * __fastfail and __stack_chk_fail bypass every exception handler Windows
        offers, so a CFG violation or a smashed stack — the two highest-signal
        crashes the program can have — used to leave nothing on disk at all.
    """
    crash_cpp = _p(ctx, "main_crash_artifacts.cpp")
    policy_h = _p(ctx, "crash_artifact_policy.h")
    hook_h = _p(ctx, "fatal_dump_hook.h")
    hardening = _p(ctx, "process_hardening.cpp")
    ssp_glue = _p(ctx, "ssp_glue.cpp")
    entry_cpp = _p(ctx, "entry.cpp")
    main_cpp = _p(ctx, "main.cpp")

    require_text(crash_cpp, "green_curve_unhandled_exception_filter", "crash filter exists")
    require_text(crash_cpp, "MiniDumpWriteDump", "crash filter writes minidump")
    require_text(crash_cpp, "MiniDumpWithThreadInfo",
                 "crash dumps retain actionable thread records")
    require_text(crash_cpp, "MiniDumpWithUnloadedModules",
                 "crash dumps retain unloaded-module history")
    # F-VEH-CET: the driver-fault VEH ends the faulting thread with a direct
    # ExitThread call.  Rewriting the context's instruction pointer and
    # continuing is refused under the /cetcompat shadow stacks and fast-fails
    # the whole service (0xC0000409), which turned every driver update into a
    # non-replaying crash restart.  tests/veh_driver_fault_tests.cpp proves the
    # flow in a child with shadow stacks forced on.
    veh_h = _p(ctx, "veh_driver_fault_win32.h")
    require_text(veh_h, "ExitThread(GC_VEH_DRIVER_FAULT_THREAD_EXIT_CODE);",
                 "the driver-fault flow ends the faulting thread directly")
    require_text(crash_cpp, "return gc_veh_handle_driver_fault(info, &kGreenCurveVehDriverFault);",
                 "the service VEH runs the shared, fixture-tested driver-fault flow")
    for path in (crash_cpp, veh_h):
        for needle in ("ContextRecord->Rip", "ContextRecord->Pc", "EXCEPTION_CONTINUE_EXECUTION"):
            forbid_text(path, needle,
                        "no VEH continues at a rewritten instruction pointer (CET refuses it)")
    # Ending the service main thread (the watchdog) or the SCM dispatcher
    # would leave a hung, never-restarted service; their faults crash instead.
    require_text(veh_h, "if (handler->mayEndCurrentThread && !handler->mayEndCurrentThread(handler->context))",
                 "the driver-fault flow asks before ending the faulting thread")
    require_text(crash_cpp, "return threadId != g_serviceMainThreadId && threadId != g_serviceDispatcherThreadId;",
                 "the service VEH never ends its main or dispatcher thread")
    require_order(main_cpp, "g_serviceDispatcherThreadId = GetCurrentThreadId();",
                  "StartServiceCtrlDispatcherW(table);",
                  "the dispatcher thread is recorded before it can dispatch")
    # A poisoned runtime with nothing to restore restarts plainly; latching the
    # lockout there blocked the next logon's profile.
    restart_cpp = _p(ctx, "main_service_controlled_restart.cpp")
    recovery_cpp = _p(ctx, "main_service_recovery.cpp")
    require_text(restart_cpp, "service_poisoned_runtime_plan_or_exit(reason, corroboratedDriverFailure);",
                 "the poisoned-runtime exit follows the shared, tested plan")
    require_text(recovery_cpp, "service_poisoned_runtime_exit_plan(",
                 "the plan comes from the policy header")
    require_text(recovery_cpp, "service_exit_poisoned_runtime_for_ordinary_restart(reason);",
                 "a poisoned runtime without intent exits for an ordinary restart")
    # A write in flight has committed only its ownership marker; that is
    # evidence of a failed apply, not "nothing to restore".
    require_text(recovery_cpp, "corroboratedDriverFailure, snapshot, liveIntent, ownedState);",
                 "the poisoned-runtime plan weighs GPU state this process owns")
    # The helper may wait while a newer generation runs; its cleanup removes
    # only files still bound to its own nonce.
    require_text_count(restart_cpp, "service_clear_controlled_recovery_files_if_owned(nonceHex);", 4,
                       "every recovery-helper failure path clears only its own generation's files")
    require_text(recovery_cpp, "gc_restart_snapshot_cleanup(snapshot,",
                 "helper cleanup verifies and deletes the pinned snapshot object")
    require_text(recovery_cpp, "FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,",
                 "snapshot cleanup permits a newer generation to replace the pathname")
    ctx.forbid_text_in_operation(recovery_cpp,
        "static void service_clear_controlled_recovery_files_if_owned(",
        "service_clear_restart_reapply_snapshot();",
        "helper cleanup never unconditionally deletes a snapshot by pathname")
    snapshot_file_h = _p(ctx, "restart_snapshot_file_win32.h")
    require_text(snapshot_file_h, "gc_restart_snapshot_identity_equal(actual, expected)",
                 "retirement requires the authorized snapshot's identity and content")
    require_text(snapshot_file_h, "SetFileInformationByHandle(file, FileDispositionInfo,",
                 "snapshot verification and deletion name the same open object")

    # A driver update stops/starts the selected GPU without removing it; the
    # exact-device arrival decides through the shared, tested policy.
    coordinator_cpp = _p(ctx, "main_service_logon_coordinator.cpp")
    require_text(coordinator_cpp, "service_selected_gpu_arrival_action(wasRemoved, hasIntent, recoveryPending);",
                 "the selected-GPU arrival follows the shared arrival policy")
    forbid_text(coordinator_cpp, "selected-GPU arrival without a corroborated removal; diagnostic/readiness only",
                "a started-only driver restart with applied intent is not ignored")

    # A verified driver update waives the awake-time window (it is not
    # stability evidence); the stamp records the driver the apply ran under.
    clock_cpp = _p(ctx, "main_service_recovery_clock.cpp")
    require_text(clock_cpp, "service_get_module_version(g_app.hNvApi, &driverMs, &driverLs)",
                 "the proof stamp records the driver the settings were applied under")
    require_text(clock_cpp, "return service_driver_recovery_proof_accepts(ageMs, SERVICE_OC_STABILIZATION_WINDOW_MS, updated);",
                 "the driver-recovery proof gate uses the shared waiver policy")
    # The on-disk side must be the image the loader maps (nvapia64.dll on
    # ARM64), never a fixed name the native ARM64 driver does not use.
    identity_cpp = _p(ctx, "main_service_driver_version.cpp")
    require_text(identity_cpp, "nvapi_module_first(nvapi_module_host_arch(),",
                 "the proof's disk image follows the loader's module walk")
    require_text(_p(ctx, "nvapi_loader.cpp"), "nvapi_module_first(nvapi_module_host_arch(),",
                 "the loader takes the same module walk as the proof")
    forbid_text(identity_cpp, "\\\\nvapi64.dll\"",
                "no fixed NvAPI image name in the driver-version proof")
    # "In-process" means the mapped image: after an in-place update the
    # module's load path names the new file.
    require_text(identity_cpp, "return gc_module_mapped_version(mod, outMs, outLs);",
                 "the in-process driver version is read from the mapped image")
    # Which driver each process ran under, so a log shows whether a recovery
    # restart crossed a driver change (outgoing process vs replacement).
    loader_cpp = _p(ctx, "nvapi_loader.cpp")
    require_text(loader_cpp, "if (!gc_module_mapped_version(g_app.hNvApi, &ms, &ls)) ms = ls = 0;",
                 "the loader reads the version of the image it mapped")
    require_text(loader_cpp, "nvapi_qi: load %s -> loaded driver=%s",
                 "the loader logs the driver version it runs under")
    require_text(_p(ctx, "main_service_persist.cpp"), "; outgoing driver=%s",
                 "a controlled restart logs the driver of the process it replaces")
    require_text(_p(ctx, "main_service_driver_recovery.cpp"), "priorAgeMs=%llu driver=%s detail=%s",
                 "the driver-recovery outcome names the driver it restored under")
    require_text(identity_cpp, "gc_driver_version_label(g_app.nvapiImageVersionMs, g_app.nvapiImageVersionLs)",
                 "recovery log lines name the version the loader recorded")
    # Setup writes no log on success; the service's first start of a build is
    # the install's footprint in the debug log.
    require_order(_p(ctx, "main_service_host.cpp"),
                  "g_serviceStatus.dwCurrentState = SERVICE_RUNNING;",
                  "service_log_version_change_at_startup();",
                  "the build-change line runs after RUNNING (diagnostic only)")
    require_text(_p(ctx, "main_service_admin_client.cpp"),
                 "gc_run_version_compare(present, text, read,",
                 "the build-change line follows the shared, tested record policy")

    # The SCM failure-action start (2 s after the controlled exit) yields to a
    # live recovery helper before the startup gate can clear its authorization.
    host_cpp = _p(ctx, "main_service_host.cpp")
    require_order(host_cpp, "service_yield_to_controlled_recovery_helper_if_pending(argc, argv);",
                  "service_prepare_controlled_recovery_startup(argc, argv);",
                  "the failure-action yield runs before the startup gate clears recovery state")
    require_text(_p(ctx, "main_service_recovery.cpp"),
                 "service_ordinary_start_yields_to_recovery_helper(",
                 "the yield follows the shared, tested policy")
    _check_driver_recovery_wiring(ctx, require_text, forbid_text, require_order)
    _check_boot_session_wiring(ctx, require_text, forbid_text, require_order)
    _check_runtime_lock_bookkeeping(ctx)
    _check_service_private_locks(ctx, require_text, require_order)

    # The user-facing crash-dump notice: scanned with the service's rights,
    # written under the user's token, and the dumps themselves never leave the
    # admin-only directory (a SYSTEM dump can hold other accounts' data).
    paths_cpp = _p(ctx, "main_data_paths.cpp")
    notice_cpp = _p(ctx, "main_service_crash_notice.cpp")
    require_order(paths_cpp, "service_compose_crash_dump_notice(",
                  "GcDebugLogIdentity userIdentity(",
                  "the dump folders are scanned before the user's token takes over")
    require_order(paths_cpp, "debug_log_set_route_path(g_debugLogPath, hToken);",
                  "service_store_crash_dump_notice_as_user(",
                  "the notice is written under the user's token, logged to the user's route")
    require_text(notice_cpp, "GcDebugLogIdentity self(nullptr, false);",
                 "the scan runs as the service even inside a client impersonation")
    for needle in ("CopyFile", "MoveFile", "write_text_file_atomic"):
        forbid_text(notice_cpp, needle,
                    "the notice never copies dumps or writes with the service's own rights")
    # The notice hands an administrator a command built from folder names the
    # user controls: every path goes in as a single-quoted literal.
    notice_policy_h = _p(ctx, "crash_dump_notice_policy.h")
    require_text_count(notice_policy_h, "gc_powershell_append_literal(out, outSize, used,", 3,
                       "every path in the elevated command is a PowerShell literal")
    forbid_text(notice_policy_h, "= \\\"%s\\\"",
                "no path is formatted into an expandable PowerShell string")
    require_order(main_cpp,
                  "install_crash_handlers(false);",
                  "service_try_dispatch_controlled_restart_helper(&helperExitCode)",
                  "standalone recovery helper installs crash dumping before dispatch")

    # F-CRASH-1: fail closed on location.
    require_text(crash_cpp, "gc_crash_dir_source(",
                 "the crash artifact directory comes from the shared fail-closed policy")
    forbid_text(crash_cpp, 'StringCchCopyA(out, outSize, ".")',
                "crash artifacts never fall back to the current working directory")
    require_text(policy_h, "GC_CRASH_DIR_NONE",
                 "an unresolvable artifact directory is a real outcome, not a fallback")
    require_text(policy_h, "gc_crash_artifact_is_older",
                 "rotation orders by the embedded timestamp, not the filename")
    # One writer for every crash path: three near-identical MiniDumpWriteDump
    # blocks are how the VEH copy drifted onto a different directory rule.
    require_text_count(crash_cpp, "MiniDumpWriteDump(", 1,
                       "every crash path shares one minidump writer")

    # F-CRASH-2: report before the uncatchable instruction.
    require_text(hook_h, "gc_invoke_fatal_dump_hook",
                 "the fast-fail reporting seam exists")
    require_order(ssp_glue,
                  "gc_invoke_fatal_dump_hook(GC_FATAL_STACK_SMASH",
                  "__debugbreak();",
                  "a smashed stack is reported without depending on breakpoint dispatch")
    # The one-shot reporter lives in process_hardening.cpp, linked by BOTH
    # toolchains.
    require_text(hardening, "InterlockedCompareExchange(&g_gcFatalDumpReported, 1, 0)",
                 "the fatal reporter is one-shot so a failure inside it cannot recurse")
    require_text(crash_cpp, "green_curve_report_fatal_dump",
                 "the fatal reporter synthesises a record from the live register context")
    require_text(crash_cpp, "RtlCaptureContext(&context)",
                 "the synthesised dump carries a real thread context for .ecxr")

    # F-REL-2: every artifact kind is bounded, in every process that writes one.
    # The GUI used to write uncapped dumps into the user directory, and only the
    # VEH prefix was ever swept.
    require_text(crash_cpp, "rotate_crash_artifacts_for_process",
                 "crash artifacts are rotated to bound disk usage")
    require_text(crash_cpp, "GC_VEH_DUMP_PREFIX, GC_CRASH_ARTIFACT_MAX_KEEP",
                 "recovered VEH dumps are rotated against their own budget")
    require_text(crash_cpp, "GC_CRASH_DUMP_PREFIX, GC_CRASH_ARTIFACT_MAX_KEEP",
                 "terminal crash dumps are rotated against their own budget")
    require_text(crash_cpp, "rotate_crash_breadcrumb_in_dir",
                 "the append-only crash breadcrumb is capped")
    require_text(entry_cpp, "rotate_crash_artifacts_for_process();",
                 "GUI startup rotates its own crash artifacts")

    # A fast-fail raised OUTSIDE our code (ntdll CFG dispatch, a CET
    # shadow-stack mismatch, heap-corruption detection, /GS in a driver DLL)
    # reaches none of the paths above; only a WER LocalDumps key keeps a dump.
    # Registered by every service install door, removed by removal and by a
    # rolled-back first install, and never touching an administrator's own key.
    install_cpp = _p(ctx, "main_service_install.cpp")
    wer_policy_h = _p(ctx, "wer_local_dumps_policy.h")
    require_order(install_cpp, "service_configure_description(svc.get());",
                  "service_register_wer_local_dumps();",
                  "the WER backstop is registered before the first service start")
    require_order(install_cpp, "service_register_wer_local_dumps();",
                  "if (!StartServiceW(svc.get(), 1, startArgs)) {",
                  "the WER backstop is registered before the first service start")
    require_text_count(install_cpp, "service_unregister_wer_local_dumps();", 2,
                       "both service-removal exits remove the WER backstop")
    require_text(_p(ctx, "installer_transaction.cpp"), "gc_wer_unregister_all(wer);",
                 "a rolled-back first install removes the WER backstop")
    require_text(wer_policy_h, "return state == GC_WER_KEY_OURS ? GC_WER_ACTION_DELETE : GC_WER_ACTION_LEAVE;",
                 "only a key carrying our marker is ever deleted")
    forbid_text(wer_policy_h, "ProgramData",
                "SYSTEM dumps never go to a world-readable folder")


# ---------------------------------------------------------------------------
# Linux debug symbols
# ---------------------------------------------------------------------------

def linux_symbol_output_path(ctx, output_path, arch):
    """Same rule as Windows: private DWARF stays outside the release payload.

    Linux shipped stripped binaries with NO extracted symbols at all until this
    existed, which made a systemd-coredump core — and the PC in the crash
    report — unsymbolizable.  The addresses were correct and useless.
    """
    name = os.path.basename(output_path)
    if name.endswith(".new"):
        name = name[:-4]
    stem = os.path.splitext(name)[0]
    return os.path.join(ctx.DIST_DIR, "symbols", f"linux-{arch}", stem + ".debug")


def extract_linux_symbols(ctx, binary_path, arch):
    """Split DWARF out of a Linux binary, then strip the binary itself.

    Leaves three things in a consistent state:
      * dist/symbols/linux-<arch>/<name>.debug — the private DWARF.
      * a .gnu_debuglink in the shipped binary naming that file, so a debugger
        sitting next to it finds symbols with no arguments.
      * a fully stripped shipped binary, the same shape the old bare "-s"
        produced, so nothing about the release payload changes.

    `zig objcopy` is used rather than llvm-objcopy because Zig is already the
    Linux compiler; requiring llvm-mingw here would make the Linux build depend
    on the Windows toolchain.  A failure is fatal: shipping a stripped binary
    with no recoverable symbols is the exact regression this exists to prevent,
    so it must not degrade quietly.
    """
    symbol_path = linux_symbol_output_path(ctx, binary_path, arch)
    os.makedirs(os.path.dirname(symbol_path), exist_ok=True)
    if os.path.exists(symbol_path):
        os.remove(symbol_path)
    # objcopy must not read and write the same path: it opens the output for
    # writing first, which truncates the input out from under itself and fails
    # with TRUNCATED_ELF.  Strip into a sibling and swap it in afterwards.
    stripped_path = binary_path + ".stripped"
    if os.path.exists(stripped_path):
        os.remove(stripped_path)
    result = subprocess.run(
        [ctx.ZIG_EXE, "objcopy", "--strip-all", "--extract-to", symbol_path,
         binary_path, stripped_path],
        cwd=ctx.SCRIPT_DIR, text=True, capture_output=True)
    if result.returncode != 0:
        if os.path.exists(stripped_path):
            os.remove(stripped_path)
        raise RuntimeError(
            "Linux symbol extraction failed: "
            f"{(result.stderr or result.stdout or '').strip()}")
    os.replace(stripped_path, binary_path)
    if not os.path.isfile(symbol_path) or os.path.getsize(symbol_path) < 4096:
        raise RuntimeError(f"extracted Linux symbols are missing or empty: {symbol_path}")
    _verify_linux_private_symbols(ctx, symbol_path, binary_path, arch)


def _verify_linux_private_symbols(ctx, symbol_path, binary_path, arch):
    """Require the symbol file to be structurally usable and actually matched.

    Mirrors verify_windows_private_symbols.  The build-id equality check is the
    part that matters operationally: a .debug file whose build-id differs from
    the shipped binary's is one coredumpctl and gdb silently refuse to use,
    which looks identical to having no symbols at all.
    """
    readobj = ctx.LLVM_MINGW_READOBJ
    if not os.path.isfile(readobj):
        # The Linux build must not hard-depend on the Windows toolchain being
        # present; the extraction and size checks above already ran.
        print(f"  Extracted private symbols: {symbol_path} "
              f"({os.path.getsize(symbol_path):,} bytes, build-id unverified)")
        return
    ids = []
    for path in (binary_path, symbol_path):
        result = subprocess.run([readobj, "--notes", path], text=True, capture_output=True)
        if result.returncode != 0:
            raise RuntimeError(f"private Linux debug file failed structural verification: {path}")
        match = re.search(r"Build ID:\s*([0-9a-fA-F]+)", result.stdout or "")
        if not match:
            raise RuntimeError(
                f"no GNU build-id found in {path}; a core cannot be matched to symbols")
        ids.append(match.group(1).lower())
    if ids[0] != ids[1]:
        raise RuntimeError(
            f"Linux {arch} symbol file does not match the shipped binary "
            f"(binary build-id {ids[0]}, symbols {ids[1]})")
    print(f"  Verified private symbols: {symbol_path} "
          f"({os.path.getsize(symbol_path):,} bytes, build-id {ids[0]})")


def check_linux_symbols(ctx, require_text):
    """F-LNX-SYMBOLS: a stripped Linux binary must still be symbolizable.

    LINUX_FLAGS used to carry a bare "-s" with no extraction step, so the
    shipped binary had neither .symtab nor DWARF and nothing anywhere matched
    it.  Debug info is now emitted, split out post-link, and verified to carry
    the same build-id as the binary that ships.
    """
    build_script = os.path.join(ctx.SCRIPT_DIR, "build.py")
    module = os.path.join(ctx.SCRIPT_DIR, "tools", "crash_artifacts.py")
    require_text(build_script, "-Wl,--build-id=sha1",
                 "Linux binaries carry a build-id so a core can be matched to symbols")
    require_text(build_script, "crash_artifacts.extract_linux_symbols(",
                 "Linux debug info is split out instead of discarded at link time")
    require_text(module, "def linux_symbol_output_path",
                 "Linux symbols land outside the release payload")
    require_text(module, "extracted Linux symbols are missing or empty",
                 "an empty Linux symbol file fails the build instead of shipping")
    require_text(module, "does not match the shipped binary",
                 "a build-id mismatch between binary and symbols fails the build")
    require_text(module, 'f"linux-{arch}"',
                 "Linux symbols are separated per architecture")
