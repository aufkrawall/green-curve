"""Source gates for the debug log's write path (F-LOG-ASYNC).

Split out of build.py so the build script stays under its size ratchet; build.py
owns the CLI and passes its paths and check helpers in through `ctx`. Nothing
here imports build.py, so the dependency runs one way only.

Why these rules exist, and why they are gates rather than unit tests:

Until 2026-09-12 `debug_log()` performed the whole file write inline, on the
caller's thread, and in the service that write is durable by construction --
FILE_FLAG_WRITE_THROUGH plus a FlushFileBuffers() after every single line.  The
service calls it from inside `service_handle_telemetry_request()`, which runs
under both the runtime lock and the process-wide serialized dispatch lock.  When
the C: volume stalled (Windows logged Volsnap event 25, "reduce the I/O load on
the system") one such flush blocked for 19.078 seconds, the service could not
answer any request for that whole time, and the GUI presented a healthy service
as a lost connection.

Every rule below therefore guards a NEGATIVE.  If the producer/writer split
regresses, nothing fails: the log still works, it is still complete, it is still
in order -- it has merely become able to wedge the service again, and the next
person finds out from a user report about a window that disconnected itself.

`ctx` is any object exposing SOURCE_DIR.
"""
import os


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


# Calls that can block for an unbounded time and therefore must not appear on a
# producer thread. GetFileSizeEx is in the list because the rotation check it
# serves is a metadata read against the same possibly-stalled volume.
_BLOCKING_CALLS = (
    "WriteFile(",
    "FlushFileBuffers(",
    "OutputDebugStringA(",
    "GetFileSizeEx(",
)

_DEBUG_LOG_ANCHOR = "static void debug_log(const char* fmt, ...)"


def check_all(ctx, require_text, require_text_in_operation,
              forbid_text_in_operation, require_order_in_operation):
    diagnostics_cpp = _p(ctx, "main_diagnostics.cpp")
    writer_cpp = _p(ctx, "main_debug_log_writer.cpp")
    crash_cpp = _p(ctx, "main_crash_artifacts.cpp")

    require_text(writer_cpp, "close_debug_log_file",
                 "debug log file cleanup exists")
    require_text(diagnostics_cpp, "open_debug_log_file_locked",
                 "debug log file open helper exists")
    # Debug logs are size-capped: every append passes the rotation check, and a
    # rotated file opens with an explanatory marker (2026-08 unbounded-growth
    # fix). The check moved with the handle, so the gate follows it.
    require_text(diagnostics_cpp, '#include "debug_log_rotation_policy.h"',
                 "debug log size-cap policy is compiled into the diagnostics shard")
    require_order_in_operation(
        writer_cpp,
        "static HANDLE debug_log_acquire_handle_for_path_locked(",
        "gc_debug_log_rotation::should_rotate(",
        "return g_debugLogFile;",
        "debug log lines append only after the size-cap rotation check")
    require_text(writer_cpp, "gc_debug_log_rotation::marker_line",
                 "a truncated debug log opens with an explanatory marker")
    require_text_in_operation(
        writer_cpp, "static void debug_log_write_line_to_path_locked(",
        "GcDebugLogIdentity identity(route.userToken, route.userDestination)",
        "destination identity covers append, reopen and rotation")
    require_text_in_operation(
        writer_cpp, "static bool debug_log_capture_route_locked(",
        "DUPLICATE_SAME_ACCESS", "queued routes retain independent token handles")
    require_text_in_operation(
        writer_cpp, "static void debug_log_flush_file_locked()",
        "GcDebugLogIdentity identity(g_debugLogFileUserToken, g_debugLogFileUserDestination)",
        "batched flush retains the opened file's destination identity")

    # The producer half: format, hand off, return.
    require_text(diagnostics_cpp, '#include "debug_log_queue_policy.h"',
                 "debug log hand-off policy is compiled into the diagnostics shard")
    require_text_in_operation(
        diagnostics_cpp, _DEBUG_LOG_ANCHOR, "debug_log_enqueue(redacted)",
        "debug_log() hands the formatted line to the writer thread")
    for name in ("main_diagnostics.cpp", "installer_util.cpp", "linux_debug_log.cpp", "linux_backend.cpp",
                 "cli_log_append_policy.h", "cli_console.cpp"):
        require_text(_p(ctx, name), "gc_log_redact_paths(",
                     "persisted diagnostics pass the path redaction boundary")
    for call in _BLOCKING_CALLS:
        forbid_text_in_operation(
            diagnostics_cpp, _DEBUG_LOG_ANCHOR, call,
            f"debug_log() must not call {call.rstrip('(')} on the producer thread")
    # The file lock is the one that is held across I/O. A producer that takes it
    # has undone the split even if it performs no I/O of its own.
    forbid_text_in_operation(
        diagnostics_cpp, _DEBUG_LOG_ANCHOR,
        "EnterCriticalSection(&g_debugLogFileLock)",
        "debug_log() must not take the log FILE lock on the producer thread")

    # The writer half, and the crash path that makes the queue safe to have.
    require_text(writer_cpp, "static DWORD WINAPI debug_log_writer_thread_proc",
                 "the debug log has a dedicated writer thread")
    require_text(writer_cpp, "debug_log_drain_pending_for_crash",
                 "queued debug lines can be flushed to the crash breadcrumb")
    require_text(crash_cpp, "debug_log_drain_pending_for_crash()",
                 "the crash paths drain what the log writer has not written yet")

    check_steady_state_lines(ctx, require_text)
    check_cli_log_appends(ctx, require_text)
    check_auto_apply_failure_notice(ctx, require_text)
    check_runtime_lock_holder(ctx, require_text, require_order_in_operation)
    check_poisoned_runtime_exit_drains_log(ctx, require_order_in_operation)


# The per-tick lines measured at ~97% of the 0.28 field log.  Each must route
# through the steady-state tracker (debug_log_steady_state_policy.h): a plain
# debug_log or a debug_log_on_change whose key carries a per-read counter
# brings back a log that holds two days.  (file, anchor that must be present)
_STEADY_STATE_SITES = (
    ("gui_service_io_log.h", "observe(&s_telemetry"),
    ("gui_service_io_log.h", "observe(&s_adoption"),
    ("main_service_state_envelope.cpp", "observe(\n        &s_envelopeLog"),
    ("xbar_telemetry.h", "observe(&s_xbarLog"),
    ("main_service_fan_worker.cpp", "observe(&s_pulseLog"),
    ("main_service_fan_worker.cpp", "observe(&s_waitLog"),
    ("main_service_fan_worker.cpp", "observe(&s_ensureLog"),
    # Fan-curve duty steps under load: one write per fan per poll.
    ("main_fan_runtime.cpp", "observe(&g_fanRuntimeWriteLog"),
)

# Text that, if it reappears, is the old unconditional per-tick form.
_STEADY_STATE_FORBIDDEN = (
    ("gui_service_state.cpp", '"GUI service state: phase=%s epoch=%llu instance=%llu revision='),
    ("main_service_state_envelope.cpp", '"service envelope: instance=%llu revision='),
    ("gui_mutation_worker.cpp", '"GUI service I/O: read kind='),
)


def _read(path):
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _fail(label):
    import sys
    print(f"Regression source check FAILED: {label}")
    sys.exit(1)


def check_steady_state_lines(ctx, require_text):
    require_text(_p(ctx, "app_shared.h"), '#include "debug_log_steady_state_policy.h"',
                 "every shard sees the steady-state log policy")
    require_text(_p(ctx, "gui_mutation_worker.cpp"), '#include "gui_service_io_log.h"',
                 "the GUI worker's read line goes through the summarizing helper")
    for name, anchor in _STEADY_STATE_SITES:
        if anchor not in _read(_p(ctx, name)):
            _fail(f"{name}: per-tick line must use the steady-state tracker ({anchor!r})")
    for name, needle in _STEADY_STATE_FORBIDDEN:
        if needle in _read(_p(ctx, name)):
            _fail(f"{name}: unsummarized per-tick log line is back ({needle!r})")
    # The runtime's duty writes keep the crash/wedge phase marker but do not log
    # an "apply phase:" line each; both runtime callers say they are runtime.
    require_text(_p(ctx, "main_runtime_nvml.cpp"), "set_last_apply_phase(phase, !runtimeTick);",
                 "a runtime fan duty write updates the phase marker without logging it")
    fan_runtime = _read(_p(ctx, "main_fan_runtime.cpp"))
    if fan_runtime.count("sizeof(detail), true) || !exact)") != 2:
        _fail("main_fan_runtime.cpp: both fan runtime ticks must mark their duty writes as runtime")
    # Verbose must be wired in both processes or the per-tick detail is gone.
    require_text(_p(ctx, "entry.cpp"), "refresh_debug_log_verbose();",
                 "the GUI decides verbose per-tick logging after enabling the log")
    require_text(_p(ctx, "main_data_paths.cpp"), "static void refresh_debug_log_verbose()",
                 "verbose per-tick logging has one decision point")
    require_text(_p(ctx, "main_service_host.cpp"), "refresh_debug_log_verbose();",
                 "the service decides verbose per-tick logging at startup")
    # Fan intent lines name Green Curve's own state accurately: a manual policy
    # seen before any readback (boot) or left by our own runtime (shutdown) is
    # not another controller's.
    require_text(_p(ctx, "main_state_sync.cpp"),
                 "!g_app.fanIsAuto && live_fan_policy_readback_complete()",
                 "the snapshot's external-fan-policy line waits for a fan policy readback")
    require_text(_p(ctx, "main_fan_runtime.cpp"),
                 "with the driver fan still manual from Green Curve's own runtime",
                 "a stopped runtime attributes the manual fan to itself")
    if "treating it as external policy" in _read(_p(ctx, "main_fan_runtime.cpp")):
        _fail("main_fan_runtime.cpp: runtime stop misattributes its own manual fan")
    # Steady-state telemetry (1-3 s) must not lock the cross-session config
    # mutex or stat config.ini on every tick in either process.
    require_text(_p(ctx, "main_service_pipe.cpp"),
                 "gc_service_pipe_should_refresh_debug_config(\n"
                 "                            request->command, userPathsChanged,\n"
                 "                            service_debug_config_refresh_pending())",
                 "the service pipe skips steady-state telemetry [debug] config refreshes unless retry is pending")
    require_text(_p(ctx, "main_data_paths.cpp"),
                 "gc_debug_config_resolve_after_read(",
                 "a transient config lock failure preserves active [debug] flags instead of falling back to defaults")
    require_text(_p(ctx, "main_data_paths.cpp"),
                 "debug_log_config_read_cached(",
                 "both [debug] enabled and [debug] verbose share one stamp cache")
    ctx.forbid_text(_p(ctx, "main_data_paths.cpp"),
                    'get_config_int(g_app.configPath, "debug", "enabled"',
                    "[debug] enabled is no longer read uncached on every request")
    gpu_sel_path = _p(ctx, "gpu_selection_config.cpp")
    ctx.require_order_in_operation(
        gpu_sel_path,
        "static void maintain_configured_gpu_selection_record(",
        "gc_gui_gpu_selection_maintenance_should_check(",
        'config_section_presence(g_app.configPath, "gpu")',
        "GPU selection maintenance checks settled state before reading config.ini")
    gpu_sel_text = _read(gpu_sel_path)
    maint_start = gpu_sel_text.find("static void maintain_configured_gpu_selection_record(")
    maint_gate = gpu_sel_text.find("gc_gui_gpu_selection_maintenance_should_check(", maint_start)
    if maint_start < 0 or maint_gate < 0:
        _fail("gpu_selection_config.cpp: could not locate maintain_configured_gpu_selection_record() settled gate")
    maint_prefix = gpu_sel_text[maint_start:maint_gate]
    for forbidden_read in (
        "config_section_has_keys(",
        "config_section_presence(",
        "get_config_int(",
        "get_config_string(",
        "load_configured_gpu_selection(",
        "gc_GetPrivateProfile",
    ):
        if forbidden_read in maint_prefix:
            _fail(f"gpu_selection_config.cpp: {forbidden_read} must not run before gc_gui_gpu_selection_maintenance_should_check()")
    require_text(_p(ctx, "gpu_selection_config.cpp"),
                 "GC_GPU_MAINT_RETRY_LOCK",
                 "GPU selection maintenance leaves adapters unsettled on config lock timeout")
    require_text(_p(ctx, "gpu_selection_config.cpp"),
                 "if (loadLockFailed)",
                 "GPU selection maintenance leaves adapters unsettled if load_configured_gpu_selection loses the config lock")
    require_text(_p(ctx, "config_profiles_ui.cpp"),
                 "gc_applied_profile_sync_should_probe_disk(",
                 "applied-profile sync skips disk stats on unchanged telemetry ticks")
    require_text(_p(ctx, "ui_theme_button.cpp"),
                 "start_on_logon_enabled_cached()",
                 "painting the start-on-logon checkbox reads the in-memory cache")
    require_text(_p(ctx, "ui_main_window.cpp"),
                 "gc_start_on_logon_click_target(",
                 "start-on-logon clicks toggle against painted state so external edits cannot invert intent")
    require_text(_p(ctx, "config_profiles_ui.cpp"),
                 "sync_start_on_logon_checkbox_presentation_from_cache();",
                 "external config stamp changes reconcile and repaint the start-on-logon checkbox")
    require_text(_p(ctx, "main_fan_runtime.cpp"),
                 "gc_menu_open_should_sync_applied_profile(",
                 "opening the tray/Profiles menu never overwrites applied_slot before READY authority")


def check_cli_log_appends(ctx, require_text):
    # greencurve_cli_log.txt is an appending, capped log (F-01-003).  Replacing
    # it erased the earlier records at every logon, including the FAILED one.
    import re
    pattern = re.compile(r"write_text_file_atomic\(\s*cli_log_path\(\)")
    for name in sorted(os.listdir(ctx.SOURCE_DIR)):
        if not name.endswith((".cpp", ".h")):
            continue
        if pattern.search(_read(_p(ctx, name))):
            _fail(f"source/{name}: the CLI log must be appended, never replaced")
    require_text(_p(ctx, "logon_handoff_status.h"), "gc_cli_log_append_linef(",
                 "the logon handoff success record appends to the CLI log")
    require_text(_p(ctx, "entry.cpp"),
                 'gc_cli_log_append_linef("Green Curve logon handoff FAILED',
                 "the logon handoff FAILED record appends to the CLI log")
    require_text(_p(ctx, "cli_console.cpp"), "gc_cli_log_append_record(cli_log_path(),",
                 "the CLI append goes through the capped append policy")
    # The service writes --dump by atomic replace, so the target is never the
    # CLI log the CLI holds open (that replace failed and would erase history).
    ctx.forbid_text(_p(ctx, "entry.cpp"), "SERVICE_CMD_WRITE_LOG_SNAPSHOT, logPath",
                    "--dump never targets the open, append-only CLI log")
    require_text(_p(ctx, "entry.cpp"), "APP_VF_DUMP_FILE);",
                 "--dump writes its own file beside the CLI log")


def check_auto_apply_failure_notice(ctx, require_text):
    # A failed automatic logon/standby/driver-recovery write latched the
    # AUTOMATIC_APPLY_FAILED lockout silently.  Every such site records its
    # cause for the GUI (protocol v29), and the GUI announces the new lockout.
    lifecycle = _read(_p(ctx, "main_service_lifecycle_apply.cpp"))
    if lifecycle.count("service_lifecycle_latch_write_failure(") != 3:
        _fail("main_service_lifecycle_apply.cpp: each failed automatic write "
              "(logon, standby) must record its cause")
    # The driver-recovery write runs driver_recovery_flow.h, whose
    # latch_write_failure step the service binds here.
    if _read(_p(ctx, "main_service_driver_recovery.cpp")).count(
            "service_lifecycle_latch_write_failure(SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY,") != 1:
        _fail("main_service_driver_recovery.cpp: a failed driver-recovery write must record its cause")
    require_text(_p(ctx, "gpu_backend_apply_failure.h"), "GC_APPLY_RECOVERY_VERIFIED_TEXT",
                 "the apply's recovery sentence is the shared constant the service matches")
    require_text(_p(ctx, "main_service_pipe_switch.cpp"), "service_auto_apply_failure_clear();",
                 "an explicit successful Apply clears the recorded failure cause")
    # Before the lockout can read NONE: a re-latch after a failed re-arm is the
    # Apply's own lockout and must not republish (and re-announce) the old cause.
    ctx.require_order(_p(ctx, "main_service_pipe_switch.cpp"),
                      "service_auto_apply_failure_clear();",
                      "service_clear_auto_restore_lockout();",
                      "the failure record is cleared before the lockout it explains")
    pipe_switch = _read(_p(ctx, "main_service_pipe_switch.cpp"))
    if pipe_switch.count("service_auto_apply_failure_clear();") != 1:
        _fail("main_service_pipe_switch.cpp: the failure record is cleared at exactly one place")
    notice = _read(_p(ctx, "auto_apply_failure_notice_policy.h"))
    require_text(_p(ctx, "auto_apply_failure_notice_policy.h"),
                 '"Automatic profile restore is paused for safety. "',
                 "a lockout with no recorded cause uses neutral, non-attributing text")
    if "automatic apply failed" in notice.split("if (!when) {", 1)[-1].split("return true;", 1)[0]:
        _fail("auto_apply_failure_notice_policy.h: a causeless lockout must not "
              "claim an automatic apply failed")
    require_text(_p(ctx, "main_state_sync.cpp"),
                 "service_auto_apply_failure_for_snapshot_locked(snapshotLockoutReason)",
                 "the snapshot publishes the failure record only with its lockout")
    state = _p(ctx, "gui_service_state.cpp")
    adoption = "static bool gui_service_accept_response_on_main_thread("
    for earlier in ("gui_apply_ready_envelope(", "apply_logon_startup_behavior();",
                    "maybe_load_app_launch_profile_to_gui();"):
        ctx.require_order_in_operation(state, adoption, earlier,
            "gui_announce_auto_restore_lockout();",
            "the lockout notice follows generic READY adoption and startup status writes")
    ctx.forbid_text_in_operation(state, "static void gui_apply_ready_envelope(",
        "gui_announce_auto_restore_lockout(",
        "generic refresh/adoption cannot consume the notice before final status projection")
    require_text(_p(ctx, "gui_auto_restore_notice.h"), "g_guiNoticeObservedLockout",
                 "notice observation is independent of pre-window snapshot adoption")
    # The Linux daemon publishes the same record and both Linux clients show it.
    require_text(_p(ctx, "linux_daemon_snapshot_runtime.cpp"),
                 "s->autoApplyFailure = ctl.autoApplyFailure;",
                 "the Linux snapshot publishes the failure record with its lockout")
    runtime = _read(_p(ctx, "linux_auto_restore_runtime.h"))
    if runtime.count("auto_restore_note_automatic_failure(ctl, trigger, outcome.message") != 2:
        _fail("linux_auto_restore_runtime.h: each failed unattended write records its cause")
    require_text(_p(ctx, "linux_live_output.cpp"), "Automatic restore notice: %s",
                 "the Linux CLI status shows the automatic-apply failure notice")
    # Both clients judge the edge against what THEY last observed in an answered
    # snapshot; an offline refresh is not a transition from "not locked out".
    require_text(_p(ctx, "linux_tui_refresh.cpp"),
                 "gc_auto_restore_notice_observe(\n        &state->noticeObservedLockout,",
                 "the Linux TUI announces a new automatic-restore lockout once per observation")
    require_text(_p(ctx, "gui_auto_restore_notice.h"),
                 "gc_auto_restore_notice_observe(\n        &g_guiNoticeObservedLockout,",
                 "the GUI uses the shared lockout observer")
    ctx.forbid_text(_p(ctx, "linux_tui_refresh.cpp"),
                    "wasOnline ? previous.snapshot.autoRestoreLockoutReason",
                    "a TUI reconnect is not treated as a transition from no lockout")
    # The driver-restart lockouts (UNSTABLE_APPLY, TDR_SPAM) are announced by
    # every client, not only the failed-apply and handback ones.
    for name in ("gui_auto_restore_notice.h", "linux_tui_refresh.cpp", "linux_live_output.cpp"):
        require_text(_p(ctx, name), "gc_auto_restore_lockout_compose(",
                     f"{name} announces the driver-restart lockouts")
    # A validated recovery that will not run drops its provisional intent, so
    # the published phase cannot stay at REAPPLYING ("GPU reconnecting").
    # The refusal path itself is driver_recovery_flow.h (sequence-tested).
    require_text(_p(ctx, "main_service_driver_recovery.cpp"),
                 "service_drop_provisional_recovery_intent(",
                 "a refused controlled recovery leaves no REAPPLYING state behind")


def check_runtime_lock_holder(ctx, require_text, require_order_in_operation):
    # A state read that could not take the runtime lock logged "recovery
    # reapply in progress" for every miss. On 2026-12-24 no recovery had run:
    # a fan pulse was stuck in the driver. The miss now names the holder the
    # lock itself records (service_runtime_lock_holder.h, tests 14940-14959).
    # The shards are not compiled by the harness, so the wiring is pinned here.
    # (Operation anchors stop before the opening brace: the region starts at
    # the first brace AFTER the anchor.)
    snapshot = _p(ctx, "main_service_snapshot_request.cpp")
    if "recovery reapply in progress" in _read(snapshot):
        _fail("main_service_snapshot_request.cpp: a busy runtime lock must not "
              "be attributed to a recovery reapply nobody checked")
    if _read(snapshot).count("service_state_read_format_lock_busy(") != 1:
        _fail("main_service_snapshot_request.cpp: both state reads log a busy "
              "lock through the one holder-naming formatter")
    identity = _p(ctx, "main_service_runtime_identity.cpp")
    require_text(identity, '#include "service_runtime_lock_holder.h"',
                 "the runtime lock shard records its holder")
    require_text_in = ctx.require_text_in_operation
    require_text_in(identity, "static void service_runtime_lock_note_acquired()",
                    "service_runtime_lock_holder_publish(&g_serviceRuntimeLockHolder,",
                    "the outermost acquisition publishes the holder")
    require_order_in_operation(identity, "static void unlock_service_runtime()",
                               "service_runtime_lock_holder_clear(&g_serviceRuntimeLockHolder);",
                               "if (!ReleaseMutex(g_serviceRuntimeLock)) {",
                               "the final release clears the holder while it still owns the mutex")
    for anchor in ("static void lock_service_runtime()",
                   "static bool try_lock_service_runtime(DWORD timeoutMs)"):
        require_text_in(identity, anchor, "service_runtime_lock_note_acquired();",
                        "every runtime lock acquisition records its holder")
    worker = _p(ctx, "main_service_fan_worker.cpp")
    require_text_in(worker,
                    "static bool lock_service_runtime_unless_signaled(HANDLE cancelEvent)",
                    "service_runtime_lock_note_acquired();",
                    "the fan worker's cancellable acquisition records its holder")
    if "g_serviceRuntimeLockDepth = 1;" in _read(worker):
        _fail("main_service_fan_worker.cpp: ownership is recorded only through "
              "service_runtime_lock_note_acquired(), never by hand")
    for path, role in (("main_service_fan_worker.cpp", '"fan pulse"'),
                       ("main_service_logon_coordinator.cpp", '"lifecycle worker"'),
                       ("main_service_pipe_listener.cpp", '"pipe worker"'),
                       ("main_service_update_worker_thread.cpp", '"update worker"'),
                       ("main_service_host.cpp", '"service main"')):
        require_text(_p(ctx, path), "service_runtime_lock_set_thread_role(" + role + ")",
                     f"{path}: its thread names itself as a runtime lock holder")
    require_text(_p(ctx, "main_service_pipe_switch.cpp"),
                 "service_runtime_lock_role_for_command((unsigned int)request->command)",
                 "a pipe request names its command as the runtime lock holder")
    host = _read(_p(ctx, "main_service_host_passes.h"))
    if host.count("(runtime lock holder: %s)") != 2 or host.count("runtime lock holder: %s)") < 3:
        _fail("main_service_host_passes.h: the wedge watchdog lines name the runtime lock holder")


def check_poisoned_runtime_exit_drains_log(ctx, require_order_in_operation):
    # ExitProcess ends the log writer wherever it is. The poisoned-runtime
    # restart's commit exit used to leave its own "committed" line (and any
    # other queued line) in the ring, so the log could not say whether the
    # restart was committed. Both of its exits drain to the write-through
    # crash breadcrumb first, like the ordinary-restart and yield exits.
    restart = _p(ctx, "main_service_controlled_restart.cpp")
    anchor = "[[noreturn]] static void service_emergency_restart_from_poisoned_runtime("
    require_order_in_operation(restart, anchor,
        "poisoned runtime committed through durable snapshot/helper only",
        "debug_log_drain_pending_for_crash();",
        "the poisoned-runtime commit drains queued log lines")
    require_order_in_operation(restart, anchor,
        "debug_log_drain_pending_for_crash();",
        "ExitProcess(SERVICE_CONTROLLED_RECOVERY_EXIT_CODE);",
        "the drain comes before the controlled-recovery exit")
    require_order_in_operation(restart, anchor,
        "poisoned runtime stopped without replay",
        "debug_log_drain_pending_for_crash();\n    g_serviceStatus.dwControlsAccepted = 0;\n    g_serviceStatus.dwWin32ExitCode = ERROR_PROCESS_ABORTED;",
        "the no-replay stop drains queued log lines before it exits")
    text = _read(restart)
    region = text[text.index(anchor):]
    region = region[:region.index("static void service_abort_controlled_restart(")]
    if region.count("debug_log_drain_pending_for_crash();") != 2 or region.count("ExitProcess(") != 2:
        _fail("main_service_controlled_restart.cpp: each poisoned-runtime exit drains the log once")

