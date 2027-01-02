"""Source gates for the Linux TUI, terminal integration and daemon policy.

Split out of build.py so the build script stays under its size ratchet; build.py
owns the CLI and passes its paths and check helpers in through `ctx`.  Nothing
here imports build.py, so the dependency runs one way only.

`ctx` is any object exposing SOURCE_DIR and SCRIPT_DIR.
"""
import os
import re
import shutil
import shlex
import subprocess
import sys
import arch_recipe_checks
from distro_package_gates import check_distro_package_release_gates


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


def _linux_amalgamation(ctx, root):
    """`root` plus every linux_* file it includes, transitively."""
    order, seen = [], set()

    def walk(name):
        path = _p(ctx, name)
        if name in seen or not os.path.exists(path):
            return
        seen.add(name)
        order.append(name)
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            for include in re.findall(r'^#include "(linux_[^"]+)"', handle.read(), re.M):
                walk(include)
    walk(root)
    return order


def check_tui_layout(ctx, require_text, forbid_text, require_order):
    """F-LNX-TUI: root-cause fix for the reported mouse-offset bug plus the
    keyboard/daemon parity that came with it.  One cell grid owns both painting
    and hit testing, so there is no second row counter to drift out of step."""
    tui_cpp = _p(ctx, "linux_tui.cpp")
    layout_cpp = _p(ctx, "linux_tui_layout.cpp")
    render_cpp = _p(ctx, "linux_tui_render.cpp")
    actions_cpp = _p(ctx, "linux_tui_actions.cpp")
    forbid_text(tui_cpp, "Daemon not running. Install it with",
                "Linux TUI preserves detailed daemon errors instead of masking permission denial")
    require_text(layout_cpp, "tui_layout_actions_valid",
                 "TUI validates disjoint in-bounds hitboxes from its cell grid")
    require_text(layout_cpp, "register_action",
                 "TUI hitboxes are registered by the shared cell-grid builder")
    forbid_text(tui_cpp, "int y = 1;",
                "TUI no longer hand-tracks a row counter that drifts from the printed rows")
    require_text(render_cpp, "build_tui_layout",
                 "TUI renders and hit-tests from the shared pure layout builder")
    require_text(render_cpp, "event.mouseButton & 64",
                 "TUI handles wheel scrolling separately from clicks")
    require_text(render_cpp, "(event.mouseButton & 3) != 0",
                 "TUI mouse activation accepts only the left button")
    require_text(render_cpp, "focus_spatial",
                 "TUI has spatial keyboard navigation")
    require_text(render_cpp, "renderedRows",
                 "TUI redraws only changed terminal rows")
    # Below the mini view nothing is drawn that a key could refer to, so the
    # filter runs before any dialog, edit or shortcut sees the event.
    ctx.require_order_in_operation(
        render_cpp, "void tui_handle_event(",
        "state->layout.tooSmall && !tui_event_allowed_when_too_small(event)",
        "if (state->startupPicker.open)",
        "a terminal too small for the mini view accepts only leaving")
    require_text(actions_cpp, "if (tui_save_hidden_at(state->layout.breakpoint))",
                 "the mini view refuses a Save of values it does not show")
    # Apply/Reset and the live exports moved to linux_tui_mutation_actions.cpp
    # when linux_tui_actions.cpp hit the source-size ratchet; the seam is
    # "edits a draft in memory" versus "leaves the process".
    mutation_actions_cpp = _p(ctx, "linux_tui_mutation_actions.cpp")
    require_text(mutation_actions_cpp, "linux_daemon_apply_checked",
                 "TUI Apply carries reconnect-safe daemon preconditions")
    require_text(actions_cpp, "clamp_int(value, -3000, 3000)",
                 "TUI memory offset matches the +-3000 IPC bound")
    forbid_text(actions_cpp, "memcmp(&left, &right",
                "TUI dirty-state comparison ignores struct padding")
    require_order(mutation_actions_cpp, "bool flushed = fflush(file) == 0;",
                  "bool closed = fclose(file) == 0;",
                  "TUI live export always closes its output after flushing")


def check_tui_graph_axes(ctx, require_text, forbid_text):
    """The VF graph is a scale, not a picture: both axes carry labels.

    The panel used to end with one centred "450-1240 mV - 180-3187 MHz"
    summary, so the two endpoints were the only numbers on it and nothing
    between them could be read off the trace.  The clock scale is reserved out
    of the plot's own width, so a narrow terminal drops the labels rather than
    the graph, and the voltage ticks share the inverse of the mapping
    tui_nearest_graph_point() uses so a tick cannot name a different point than
    a click on that column selects.
    """
    vf_cpp = _p(ctx, "linux_tui_layout_vf.cpp")
    require_text(vf_cpp, "void draw_vf_graph_y_axis(",
                 "the VF graph labels its clock axis")
    require_text(vf_cpp, "void draw_vf_graph_x_axis(",
                 "the VF graph labels its voltage axis")
    require_text(vf_cpp, "TUI_GRAPH_MIN_PLOT_WIDTH",
                 "the axis margin is only reserved while the plot keeps its "
                 "minimum width")
    require_text(vf_cpp, "graph_column_voltage",
                 "voltage ticks invert the same mapping the trace and hit "
                 "testing use")
    forbid_text(vf_cpp, '"%u–%u mV  •  %d–%d MHz"',
                "the endpoints-only range summary was replaced by real axes")


def check_tui_field_selection(ctx, require_text, forbid_text):
    """Entering a numeric field pre-selects it; a second click drops that.

    tui_begin_edit() seeds the buffer with the current value, and the character
    handler used to APPEND unconditionally -- so clicking a field showing 100
    and typing 50 left 10050 and the value had to be cleared by hand first.
    The rule is pure and unit-tested; these gates pin that the TUI actually
    routes through it rather than growing a second copy of the append logic.
    """
    policy_h = _p(ctx, "linux_tui_edit_policy.h")
    actions_cpp = _p(ctx, "linux_tui_actions.cpp")
    render_cpp = _p(ctx, "linux_tui_render.cpp")
    layout_cpp = _p(ctx, "linux_tui_layout.cpp")

    require_text(policy_h, "tui_edit_insert_character",
                 "typing into a field is a pure decision")
    require_text(policy_h, "tui_edit_click_targets_active_field",
                 "the second-click rule is a pure decision")
    require_text(actions_cpp, "state->edit.selectAll = true;",
                 "opening a field pre-selects its contents")
    require_text(actions_cpp, "tui_edit_insert_character(state->edit.text",
                 "the character handler routes through the shared rule")
    forbid_text(actions_cpp, "state->edit.text[length] = character;",
                "the append logic is not duplicated next to the shared rule")
    require_text(render_cpp, "tui_edit_backspace(state->edit.text",
                 "backspace routes through the shared rule so a selection is "
                 "cleared as one edit")
    require_text(render_cpp, "state->edit.selectAll = false;",
                 "a click into the open field drops the pre-selection")
    # Committing and reopening would push the value through the field's
    # clamping and discard a partially typed number, so the second click must
    # not take the ordinary commit path.
    require_text(render_cpp, "tui_edit_click_targets_active_field(state->edit.active",
                 "the second click is recognised before the commit path")
    require_text(layout_cpp, "TUI_STYLE_FIELD_SELECTED",
                 "a pre-selected value renders highlighted rather than being "
                 "discoverable only by typing")


def check_tui_exit(ctx, require_text, forbid_text):
    """F-LNX-EXIT: quitting the TUI must hand the terminal back in one step.

    The exit byte stream used to end with two identical presentation restores
    preceded by empty synchronized-update batches, and finished exactly at the
    alternate-screen exit.  On Konsole the next write then went unpainted until
    more output arrived, so the shell prompt only appeared after one extra
    keypress.  Three invariants keep that from coming back."""
    tui_cpp = _p(ctx, "linux_tui.cpp")
    render_cpp = _p(ctx, "linux_tui_render.cpp")
    # One definition of the restore sequence, ending on a fresh line.
    require_text(tui_cpp, "#define TUI_PRESENTATION_RESTORE",
                 "the TUI presentation restore exists once, not per call site")
    require_text(tui_cpp, "\\x1b[?1049l\\r\\n",
                 "the presentation restore ends on a fresh line so the next write is painted")
    # The supervisor restores only when the child left the terminal modified.
    require_text(tui_cpp, "terminal_modes_equal(afterChild, original)",
                 "the TUI supervisor only restores a terminal the child did not restore")
    forbid_text(tui_cpp, "memcmp(&afterChild",
                "terminal equality never compares padding bytes")
    # No frame is drawn once quitting has been decided.
    require_text(tui_cpp, "if (handled && state.running) tui_render(&state);",
                 "the TUI does not render another frame after the quit action")
    require_text(render_cpp, "if (!anyRowChanged)",
                 "an unchanged frame emits no synchronized-update batch at all")


def check_scroll_and_reveal(ctx, require_text, forbid_text):
    """F-LNX-VFSCROLL: the VF/fan lists stop at both ends and stay where the
    user scrolled them.

    Three separate defects made the wheel unusable and each has its own guard:
    the clamp used the raw VF_NUM_POINTS window instead of the last page of
    *populated* points; the per-frame auto-reveal undid any scroll that moved
    the selection off screen; and the 1 Hz refresh clamped the offset back down
    to the selected point once a second."""
    layout_cpp = _p(ctx, "linux_tui_layout.cpp")
    layout_h = _p(ctx, "linux_tui_layout.h")
    render_cpp = _p(ctx, "linux_tui_render.cpp")
    actions_cpp = _p(ctx, "linux_tui_actions.cpp")
    refresh_cpp = _p(ctx, "linux_tui_refresh.cpp")
    require_text(layout_cpp, "int tui_vf_max_first_visible(",
                 "the end-of-list scroll bound is a pure, testable function")
    require_text(layout_h, "static inline bool tui_selection_needs_reveal(",
                 "the reveal-on-select rule is pure and testable")
    require_text(layout_cpp, "int tui_vf_reveal_first_visible(",
                 "the reveal offset is a pure, testable function")
    forbid_text(render_cpp, "int remaining = state->layout.vfVisibleRows - 1;",
                "the reveal does not bottom-align the selection behind a full "
                "page of the flat low-voltage floor")
    require_text(render_cpp, "bool reveal_selected_point(TuiState* state)",
                 "a reveal that could not run reports it, so it is not "
                 "recorded as done before the daemon arrives")
    # The flat low-voltage floor is not listed, and the count is stated.
    require_text(layout_cpp, "int tui_vf_first_listed_point(",
                 "the flat low-voltage floor bound is a pure, testable function")
    require_text(_p(ctx, "linux_tui_layout_vf.cpp"), "flat pts hidden",
                 "the table states how many low points it leaves out")
    require_text(_p(ctx, "linux_tui_layout_vf.cpp"),
                 "if (index < firstListed) index = firstListed;",
                 "the table never draws below the first listed point")
    # A layout with no VF table carries no scroll information; treating it as a
    # maximum of zero rewound the list every time another tab was showing.
    require_text(render_cpp,
                 "if (state.layout.vfVisibleRows <= 0) return candidate",
                 "clamping without a VF table in the layout leaves the offset alone")
    for path in (render_cpp, actions_cpp):
        require_text(path, "tui_clamp_vf_scroll(",
                     "every VF scroll path clamps against the end of the list")
        forbid_text(path, "VF_NUM_POINTS - 1)",
                    "VF scrolling is not clamped to the raw point window")
    require_text(render_cpp,
                 "tui_selection_needs_reveal(state->selectedPoint, state->revealedPoint)",
                 "the auto-reveal fires only when the selection moved")
    forbid_text(refresh_cpp, "state->vfScroll = state->selectedPoint;",
                "the live refresh never drags the scroll back to the selection")


def check_client_diagnostics(ctx, require_text, forbid_text):
    """F-LNX-DIAGCLIENT: a user who cannot reach the daemon must be able to find
    out why from the log alone.

    The permission diagnostic already existed but only ever reached the caller,
    where the TUI shows it truncated in a status row for one frame."""
    transport = _p(ctx, "linux_daemon_transport.cpp")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    require_text(transport, "void linux_daemon_log_client_environment()",
                 "the client records its daemon-access context up front")
    require_text(transport, "sudo usermod -aG greencurve",
                 "the log names the group remedy verbatim")
    require_text(transport, "static void log_client_failure(",
                 "client failures are logged, deduplicated against the 1 Hz refresh")
    require_text(transport, "log_client_failure(\"connect\", error)",
                 "a refused connection is logged with the full diagnostic")
    require_text(main_cpp, "linux_daemon_log_client_environment()",
                 "every client role records its access context")
    require_text(daemon_cpp, "the client binary is out of date",
                 "the daemon names a rejected caller instead of silently erroring")
    require_text(daemon_cpp, "rejected malformed request pid=%u",
                 "a malformed request is logged with the fields that failed")


def check_daemon_deadlines(ctx, require_text, forbid_text, require_order):
    """F-DAEMON-DEADLINE (2026-09-12): the client's request deadlines versus the
    daemon's own bound for the same request.

    None of this fails visibly when it regresses.  A client deadline below the
    daemon's bound does not crash or break the build; it just turns a busy
    daemon into a failed request -- and the operation recovery that exists to
    catch exactly that used to inherit the same too-short number, so a COMMITTED
    Apply was reported to the user as a failed one."""
    transport = _p(ctx, "linux_daemon_transport.cpp")
    policy = _p(ctx, "linux_daemon_deadline_policy.h")
    client = _p(ctx, "linux_daemon_client.h")
    refresh = _p(ctx, "linux_tui_refresh.cpp")
    mutation_actions = _p(ctx, "linux_tui_mutation_actions.cpp")

    require_text(transport, "linux_daemon_deadline_policy.h",
                 "Linux transport derives its deadlines instead of picking them")
    # The exact shape of the defect: ONE literal serving four roles that ask
    # different questions.  Deriving per role is the fix, so it must not return.
    forbid_text(transport, "GC_DAEMON_IO_TIMEOUT_MS",
                "Linux transport no longer shares one I/O literal across roles")
    forbid_text(transport, "daemon_read_exact(",
                "Linux transport reads carry an explicit deadline")
    forbid_text(transport, "daemon_write_exact(",
                "Linux transport writes carry an explicit deadline")
    require_text(transport, "linux_daemon_command_response_timeout_ms",
                 "Linux client response deadlines are per command class")
    # One deadline spans request write + response header + response body, so a
    # budget of N ms cannot silently cost 2N.
    require_text(transport, "const unsigned long long exchangeDeadline",
                 "one deadline bounds the whole client exchange")
    require_text(transport, "const unsigned long long frameDeadline",
                 "one deadline bounds the daemon's whole request frame")
    # Non-blocking BEFORE connect(): a blocking AF_UNIX connect() against a full
    # listen backlog waits for the daemon to drain it, with no bound at all.
    require_text(transport, "SOCK_NONBLOCK",
                 "Linux client connects non-blockingly so a full backlog cannot hang it")
    require_order(transport, "SOCK_NONBLOCK", "connect(fd,",
                  "Linux client socket is non-blocking before it connects")
    # Turnaround instrumentation.  Its absence is why the deadlines could only
    # be argued about rather than measured.
    require_text(transport, "static void note_exchange_duration(",
                 "Linux client records slow exchanges against their own budget")

    # The recovery query is queued behind the very mutation it asks about, so it
    # must outlast it -- and it must never retry a failure that returns promptly.
    require_text(client, "linux_daemon_recovery_remaining_ms",
                 "Linux outcome recovery uses the mutation budget, not the read one")
    require_text(client, "linux_daemon_recovery_may_retry",
                 "Linux outcome recovery cannot spin on a prompt failure")
    require_text(client, "SERVICE_OPERATION_OUTCOME_UNKNOWN",
                 "Linux reports an unrecovered mutation as unknown, not as failed")
    # Match the static_assert's own failure MESSAGE, not the rationale comment
    # above it: a comment is satisfied by prose, so a gate anchored there passes
    # against a reverted assertion. Same lesson as the Windows recovery gate.
    require_text(policy,
                 "\"Recovery is a mutation-class wait, not a read-class one\"",
                 "the recovery deadline contract is asserted at compile time")
    require_text(policy, "linux_daemon_connect_reachability",
                 "a failed connect is classified rather than assumed to mean offline")

    # A request the daemon ACCEPTED and then did not answer is evidence that it
    # is busy, and none at all that it is gone.
    require_text(refresh, "linux_daemon_failure_means_offline",
                 "Linux TUI keeps live authority when a busy daemon misses a read")
    require_text(mutation_actions, "Apply outcome unknown",
                 "Linux TUI never reports an unrecovered Apply as a failed one")
    require_text(mutation_actions, "Reset outcome unknown",
                 "Linux TUI never reports an unrecovered Reset as a failed one")


def check_terminal_relaunch(ctx, require_text, forbid_text):
    """F-LNX-TERM: a launch from a graphical file manager opens a terminal.

    The selection table stays in the pure policy header so the regression
    harness can cover it, and the launcher execs a fixed argv -- never a shell
    string -- so a path containing spaces or quotes cannot be re-parsed."""
    policy_h = _p(ctx, "linux_terminal_policy.h")
    launch_cpp = _p(ctx, "linux_terminal_launch.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    require_text(policy_h, "linux_terminal_should_relaunch",
                 "the relaunch decision is pure and testable")
    require_text(policy_h, "linux_terminal_select",
                 "terminal selection is pure and testable")
    require_text(launch_cpp, "execvp(choice.command, relaunchArgs)",
                 "the terminal is started with a fixed argument vector")
    forbid_text(launch_cpp, "system(",
                "the terminal relaunch never goes through a shell")
    forbid_text(launch_cpp, "popen(",
                "the terminal relaunch never goes through a shell")
    require_text(launch_cpp, "--from-desktop",
                 "the relaunched process carries the guard that prevents recursion")
    require_text(main_cpp, "linux_terminal_relaunch_wanted(opts.fromDesktop)",
                 "the TUI path checks for a graphical launch before failing")
    require_text(main_cpp, "Press Enter to close this window",
                 "a desktop-launched failure holds the window open instead of vanishing")


def check_debug_log(ctx, require_text, forbid_text):
    """F-LNX-DEBUGLOG: the Linux binary writes the same durable log Windows has.

    The daemon cannot log next to its own binary: systemd mounts /usr read-only
    for the unit (ProtectSystem=full), so its log goes to the state directory
    instead.  The fatal-signal breadcrumb writes through one descriptor number the
    log opens once and never closes."""
    log_h = _p(ctx, "linux_debug_log.h")
    log_cpp = _p(ctx, "linux_debug_log.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    breadcrumb_h = _p(ctx, "linux_crash_breadcrumb.h")
    require_text(log_h, "static inline bool linux_debug_log_resolve_path",
                 "the debug log path rule is pure and covered by the harness")
    require_text(log_h, "static inline bool linux_debug_log_enabled_for",
                 "the debug enable rule is pure and covered by the harness")
    require_text(log_cpp, "dup3(fresh, g_fd, O_CLOEXEC)",
                 "log rotation preserves the descriptor and O_CLOEXEC for the crash handler")
    require_text(log_h, "#define LINUX_DEBUG_LOG_FILE_MODE 0600",
                 "debug logs containing settings and identifiers are owner-only")
    require_text(log_cpp, "if (fchmod(",
                 "pre-existing permissive debug logs are tightened on open")
    require_text(main_cpp, "linux_debug_log_enabled_for(",
                 "debug logging honours [debug] enabled and GREEN_CURVE_DEBUG")
    # The published number is opened once and never closed: a handler on another
    # thread may already hold it, so nothing may publish the log's own number.
    ctx.require_text_in_operation(log_cpp, "bool crash_sink_ready_locked(",
        "linux_set_crash_log_fd(slot);",
        "a fatal signal leaves a breadcrumb in the log file too, through the lifetime descriptor")
    ctx.require_order_in_operation(log_cpp, "void close_fd_locked(",
        "point_crash_sink_locked(-1);", "close(g_fd);",
        "the crash descriptor leaves the log before the log closes")
    forbid_text(log_cpp, "close(g_crashFd)", "the crash descriptor is never closed")
    for path in (main_cpp, daemon_cpp):
        forbid_text(path, "linux_set_crash_log_fd(",
                    "only the debug log publishes a crash descriptor")
    require_text(daemon_cpp, "if (!linux_debug_log_is_enabled()) return;",
                 "daemon diagnostics route through the shared debug sink")
    # Per-request lines are summarized, not repeated once per client poll.
    serve_h = _p(ctx, "linux_daemon_serve.h")
    discovery_cpp = _p(ctx, "linux_backend_discovery.cpp")
    require_text(daemon_cpp, "daemon_peer_log_observe(peers, peer, nowMs",
                 "the per-connection peer line goes through the per-peer repeat tracker")
    forbid_text(daemon_cpp, 'dlog("daemon: connection from pid=',
                "a polling client must not log one peer line per request")
    require_text(serve_h, "log_peer(conn, &peerLog, monotonic_ms())",
                 "the accept loop owns the peer repeat table")
    require_text(serve_h, "daemon_peer_log_sweep(&peerLog, monotonic_ms()",
                 "watchdog wakeups retire peers that stopped connecting")
    require_text(serve_h, "daemon_peer_log_flush(&peerLog",
                 "shutdown reports pending peer repeat counts")
    require_text(discovery_cpp, "linux_backend_log_same_adapter_reselect(&g->reselectLog,",
                 "routine same-adapter re-selection is summarized per binding")
    require_text(discovery_cpp, "linux_backend_flush_same_adapter_reselect(&g->reselectLog,",
                 "clearing a GPU binding reports its pending re-selection count")
    forbid_text(discovery_cpp, 'lb_log("linux_backend: restore identity uuid=%s\\n"',
                "the select fast path must not log once per state poll")
    # The breadcrumb must stay async-signal-safe: write(2) only, no formatting.
    for forbidden in ("snprintf", "fprintf", "strsignal"):
        forbid_text(breadcrumb_h, forbidden,
                    "crash breadcrumbs stay async-signal-safe (write(2) only)")


def check_crash_report(ctx, require_text, forbid_text, require_order):
    """F-LNX-CRASH: the Linux crash report, the counterpart of a Windows minidump.

    Linux ships stripped and leaves the core file to the kernel, so the two
    things that decide whether a crash is diagnosable are (a) a report carrying
    the fault address, PC/SP and /proc/self/maps, and (b) an extracted .debug
    file with a matching build-id.  Neither existed before; a Linux crash left a
    signal number and nothing else.
    """
    breadcrumb_h = _p(ctx, "linux_crash_breadcrumb.h")
    report_h = _p(ctx, "linux_crash_report.h")
    report_cpp = _p(ctx, "linux_crash_report.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    policy_h = _p(ctx, "crash_artifact_policy.h")

    # SA_SIGINFO is what makes the report actionable rather than a bare signal
    # number: si_code, si_addr and the register context all come from it.  The
    # crash itself is still never suppressed -- SA_RESETHAND + re-raise is
    # asserted by the pre-existing F-LNX-DIAG gates in build.py.
    require_text(breadcrumb_h, "SA_RESETHAND | SA_NODEFER | SA_SIGINFO",
                 "the handler takes siginfo without losing the default-disposition reset")
    require_text(breadcrumb_h, "gc_fault_registers",
                 "the report records the PC/SP at the fault")
    require_text(breadcrumb_h, "gc_signal_safe_write_maps",
                 "the report records /proc/self/maps so a PIE address is attributable")
    require_text(breadcrumb_h, "si_addr",
                 "the report records the faulting address")
    # Still async-signal-safe after the additions.  build.py forbids the
    # formatting calls; these are the allocating/unwinding ones a backtrace
    # helper would drag in.
    for forbidden in ("malloc(", "backtrace"):
        forbid_text(breadcrumb_h, forbidden,
                    "the crash report stays async-signal-safe (write/read/open only)")
    # RLIMIT_CORE belongs to the user.  Raising it to force a core would be a
    # side effect this program has no business having, and a rejected approach
    # is worth a guard so it does not get "fixed" back in.
    # Forbid the CALL, not the constant: both files discuss the decision in
    # prose, and a guard that trips on its own rationale is one that gets
    # deleted rather than obeyed.
    for path in (report_cpp, breadcrumb_h):
        forbid_text(path, "setrlimit(",
                    "the user's own ulimit -c is never overridden")

    # Unlike the per-TU log descriptor, the report state lives in one
    # program-wide slot, so a translation unit that installs handlers cannot
    # forget to arm it and silently write nothing on a crash.
    require_text(breadcrumb_h, "inline volatile sig_atomic_t& gc_crash_report_fd_slot()",
                 "the report descriptor has a single program-wide instance")
    require_text(breadcrumb_h, "inline const char* volatile& gc_crash_report_path_slot()",
                 "the report path has a single program-wide instance")
    forbid_text(breadcrumb_h, "static volatile sig_atomic_t g_crashReportFd",
                "the report descriptor is not a per-TU static")
    forbid_text(daemon_cpp, "linux_set_crash_report_path(",
                "the daemon inherits the armed report path rather than re-arming")

    # F-LNX-CRASH-LAZY: the report file is created by the crash handler and
    # NOWHERE else.  Arming used to open it, which meant every run of every role
    # dropped a 0-byte placeholder next to config.ini -- removed only by
    # linux_crash_report_close(), which nothing called, and which execve()
    # (the TUI's terminal relaunch), _exit() and SIGKILL cannot call anyway.
    # The invariant that replaced it is structural: a report file exists if and
    # only if a crash wrote bytes into it.  These three guards are what keep an
    # "arm it earlier so we know it works" change from bringing the spam back.
    require_text(breadcrumb_h, "gc_crash_report_open_on_demand",
                 "the report file is created on the first fatal write, not at startup")
    require_text(breadcrumb_h, "if (!data || length == 0) return;",
                 "a zero-length emit cannot create a 0-byte report")
    forbid_text(report_cpp, "O_CREAT",
                "arming the report must not create the file; only the handler does")
    require_text(breadcrumb_h, "O_CLOEXEC",
                 "a forked helper cannot inherit the report descriptor")
    require_text(breadcrumb_h, "gc_crash_report_reserve_slot",
                 "a descriptor is reserved up front so a crash under EMFILE can "
                 "still open its report")

    require_text(report_h, "linux_crash_report_path",
                 "the report path is reachable from the arming call site")
    require_text(report_cpp, "gc_linux_crash_dir(",
                 "the report directory comes from the shared fail-closed policy")
    require_text(report_cpp, "gc_crash_artifact_is_older",
                 "report rotation orders by the embedded timestamp")
    require_text(policy_h, "gc_linux_crash_dir",
                 "the Linux report directory rule is pure and covered by the harness")
    require_text(main_cpp, "linux_set_crash_report_path(linux_crash_report_path())",
                 "the report path is armed at startup")
    require_order(main_cpp, "linux_crash_report_configure(",
                  "linux_set_crash_report_path(linux_crash_report_path())",
                  "the path is resolved before the handler is armed with it")

    # The invariant is only worth as much as the fixture that executes it, and
    # that fixture needs real fork/signal/file behaviour, so it can only run on
    # a Linux host.  Guard both halves: that the fixture asserts the two
    # directions, and that build.py actually compiles and runs it.
    fixture_cpp = os.path.join(ctx.SCRIPT_DIR, "tests",
                               "linux_crash_report_regression.cpp")
    build_script = os.path.join(ctx.SCRIPT_DIR, "build.py")
    require_text(fixture_cpp, "arming does not create the report file",
                 "the fixture asserts that a normal run leaves no artifact")
    require_text(fixture_cpp, "a fatal write creates the report file",
                 "the fixture asserts that a crash still produces its report")
    require_text(fixture_cpp, "an execve'd process leaves no report behind",
                 "the fixture covers the relaunch path that cleanup cannot reach")
    require_text(fixture_cpp, "prctl(PR_SET_DUMPABLE, 0, 0, 0, 0)",
                 "the deliberate crash child stays out of systemd-coredump and "
                 "desktop crash notifications")
    # Restricted runners: scratch files follow $TMPDIR, and a refused
    # socket(AF_UNIX) is reported as blocked, never as a pass.
    env_h = os.path.join(ctx.SCRIPT_DIR, "tests", "posix_test_environment.h")
    transport_cpp = os.path.join(ctx.SCRIPT_DIR, "tests", "linux_transport_regression.cpp")
    require_text(env_h, "#define GC_TEST_EXIT_ENVIRONMENT_BLOCKED 120",
                 "the blocked-fixture exit status is defined once for the fixtures")
    require_text(os.path.join(ctx.SCRIPT_DIR, "tools", "security_gates.py"),
                 "FIXTURE_EXIT_ENVIRONMENT_BLOCKED = 120",
                 "the runner recognizes the fixtures' blocked exit status")
    require_text(build_script, "security_gates.finish_environment_blocked()",
                 "a blocked fixture fails the run after the other stages")
    require_order(build_script, "security_gates.finish_environment_blocked()",
                  'print("Regression tests passed")',
                  "a run with a blocked fixture never prints the pass verdict")
    require_text(transport_cpp, "gc_test_unix_sockets_refused(&socketErrno)",
                 "the transport fixture reports a refused AF_UNIX socket as blocked")
    for stem in ("linux_transport_regression", "linux_crash_report_regression",
                 "linux_gpu_selection_store_regression", "diagnostics_followup_tests"):
        forbid_text(os.path.join(ctx.SCRIPT_DIR, "tests", stem + ".cpp"), '"/tmp/',
                    f"{stem}.cpp creates scratch files under the $TMPDIR-aware base")
    gates = os.path.join(ctx.SCRIPT_DIR, "tools", "security_gates.py")
    require_text(build_script, "security_gates.run_linux_fixtures(",
                 "build.py builds and runs the native Linux fixtures")
    require_text(gates, '"linux_crash_report_regression", "crash report"',
                 "the crash-report fixture is in the Linux fixture table")
    # Both Linux fixtures must LINK on every host, not merely compile.  A
    # compile-only cross path cannot see an undefined symbol, so a header-inline
    # call into an out-of-line product shard (gpu_core.h's
    # validate_desired_settings_for_ipc -> fan_curve_normalize_for_ipc, 2026-09)
    # stayed green on a Windows host and only broke the Linux CI job.  Pin the
    # link line's shape and its declared extra translation units.
    require_text(gates, "LINUX_FIXTURE_EXTRA_SOURCES = {",
                 "the Linux fixtures declare their extra link units in one table")
    require_text(gates,
                 '"linux_transport_regression": ("fan_curve.cpp", '
                 '"config_text_utils.cpp")',
                 "the transport fixture links the IPC trust boundary's "
                 "out-of-line fan-curve normalizer and its set_message()")
    require_text(gates, 'f"Cross-linking ({ctx.LINUX_TARGET})"',
                 "non-Linux hosts cross-link the fixtures to a real ELF")
    forbid_text(gates, '"-c", fixture_source',
                "a compile-only cross path hides undefined-symbol regressions "
                "until Linux CI; the fixtures must be linked")


def check_ini_limits(ctx):
    """Malformed INI input must be rejected, not turned into unbounded objects."""
    internal_h = _p(ctx, "linux_port_internal.h")
    port_cpp = _p(ctx, "linux_port.cpp")
    with open(internal_h, "r", encoding="utf-8", errors="replace") as handle:
        header = handle.read()
    with open(port_cpp, "r", encoding="utf-8", errors="replace") as handle:
        source = handle.read()
    for needle in ("LINUX_INI_MAX_BYTES = 1024 * 1024",
                   "LINUX_INI_MAX_SECTIONS = 256",
                   "LINUX_INI_MAX_ENTRIES_PER_SECTION = 4096"):
        if needle not in header:
            print(f"Regression source check FAILED: Linux INI bound missing: {needle}")
            sys.exit(1)
    for needle in ("exceeds the %lld-byte INI limit",
                   "INI has too many sections",
                   "INI section has too many entries"):
        if needle not in source:
            print(f"Regression source check FAILED: Linux INI limit not enforced: {needle}")
            sys.exit(1)


def check_startup_policy(ctx, require_text, forbid_text):
    """F-LNX-STARTUP: the daemon's boot-apply policy.

    The record authorizes an unattended hardware write, so it is persisted with
    the same root-owned checksummed atomic write as the committed intent, and a
    present-but-unreadable record must stop the write rather than silently
    falling back to replaying old intent."""
    protocol_h = _p(ctx, "service_protocol.h")
    state_h = _p(ctx, "linux_daemon_state.h")
    state_cpp = _p(ctx, "linux_daemon_state.cpp")
    policy_h = _p(ctx, "linux_startup_policy.h")
    cli_cpp = _p(ctx, "linux_cli_options.cpp")
    require_text(protocol_h, "SERVICE_PROTOCOL_VERSION = 43",
                 "the startup-policy, readback-validity, outcome-severity and "
                 "update-state/XBAR fields each moved the protocol version with "
                 "them")
    # F-LNX-STARTUP-SNAPSHOT: the boot-apply snapshot must travel in its own
    # response member. It used to ride in `desired`, which the end-of-request
    # stamp overwrites, so every staleness check compared the applied settings
    # against the profile instead of the snapshot.
    require_text(protocol_h, "DesiredSettings startupProfile",
                 "the boot-apply snapshot has its own response field")
    require_text(policy_h, "daemon_publish_startup_snapshot",
                 "the daemon publishes the committed boot-apply snapshot")
    forbid_text(policy_h, "resp->desired = ctl.startupPolicy.desired",
                "the boot-apply snapshot no longer borrows the active-intent field")
    require_text(_p(ctx, "linux_startup_sync.cpp"), "policy.startupProfile",
                 "the staleness report reads the snapshot, not the active intent")
    forbid_text(_p(ctx, "linux_startup_sync.cpp"), "report.snapshot = policy.desired",
                "the staleness report never compares the applied settings again")
    require_text(protocol_h, "SERVICE_CMD_SET_STARTUP_POLICY",
                 "the startup policy is configured over the authenticated socket")
    require_text(protocol_h, "startupPolicyMode",
                 "every state envelope publishes the startup policy")
    require_text(state_h, "linux_daemon_startup_valid",
                 "the startup record has an explicit validity contract")
    require_text(state_h, "record->targetGpu.valid && record->targetGpu.pciInfoValid",
                 "a boot-apply profile must name an exact GPU identity")
    require_text(state_cpp, "store_record_atomic(path, record, sizeof(*record), \"startup policy\"",
                 "the startup policy uses the shared atomic root-owned store")
    require_text(policy_h, "ctl.startupPolicy.mode = SERVICE_STARTUP_POLICY_NONE;",
                 "an unreadable startup policy stops the boot write instead of guessing")
    require_text(_p(ctx, "linux_graphics_recovery_policy.h"), "mode == SERVICE_STARTUP_POLICY_RESTORE_LAST && load == LINUX_DAEMON_STATE_LOADED",
                 "a non-default policy suppresses the committed-intent replay")
    # The in-memory copy is assigned only on the success arm, after the store.
    ctx.require_order_in_operation(
        policy_h, "static void daemon_handle_set_startup_policy(",
        "linux_daemon_startup_store(", "ctl.startupPolicy = record;",
        "an unpersisted startup policy is never advertised as committed")
    require_text(policy_h, "// per daemon start, only for the exact GPU identity recorded with the policy,",
                 "the boot write is a configured event, not drift correction")
    require_text(cli_cpp, "--startup-profile",
                 "the startup policy is reachable from the CLI")
    # F-LNX-STARTUP-SYNC: the boot snapshot must follow the profile it names.
    # The daemon cannot read config.ini, so a profile write that does not push
    # the new content leaves the GPU booting last week's settings while the
    # control still says "PROFILE N".
    snapshot_h = _p(ctx, "startup_snapshot_policy.h")
    sync_cpp = _p(ctx, "linux_startup_sync.cpp")
    tui_actions = _p(ctx, "linux_tui_actions.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    require_text(protocol_h, "SERVICE_CMD_REFRESH_STARTUP_PROFILE",
                 "a bound boot-apply snapshot can be refreshed without re-binding it")
    require_text(snapshot_h, "startup_snapshot_refresh_allowed",
                 "the daemon-side refresh guard is a pure, testable decision")
    require_text(policy_h, "startup_snapshot_refresh_allowed(ctl.startupPolicy.mode,",
                 "a refresh only ever updates a policy that already names the slot")
    require_text(policy_h, "&ctl.startupPolicy.targetGpu, &requested,",
                 "a refresh reuses the stored GPU binding instead of trusting the caller")
    require_text(sync_cpp, "linux_daemon_refresh_startup_profile(",
                 "the shared client path pushes the reloaded profile to the daemon")
    require_text(sync_cpp, "load_startup_slot(configPath, slot",
                 "the pushed snapshot is reloaded from disk, not taken from memory")
    require_text(tui_actions, "sync_startup_snapshot_after_profile_write(state,",
                 "the TUI pushes the new content after writing a bound profile slot")
    require_text(main_cpp, "linux_startup_sync_after_profile_write(",
                 "--save-config refreshes a boot-apply snapshot of the same slot")
    require_text(main_cpp, "print_startup_snapshot_report(stdout,",
                 "--show-startup reports a snapshot that drifted from its profile")
    # The store must succeed before the in-memory policy adopts the refresh, or
    # a policy that never reached disk would be advertised as committed.
    ctx.require_order_in_operation(
        policy_h, "static void daemon_handle_refresh_startup_profile(",
        "linux_daemon_startup_store(", "ctl.startupPolicy = record;",
        "an unpersisted startup refresh is never advertised as committed")


def check_release_packaging(ctx, require_text, forbid_text):
    """F-LNX-PKG: the Linux archive ships the setup script, and never a log.

    The debug log records GPU identifiers, config paths and applied settings, so
    a developer who ran the binary out of dist/ must not be able to publish it
    inside a release archive."""
    build_script = os.path.join(ctx.SCRIPT_DIR, "build.py")
    manifest = os.path.join(ctx.SCRIPT_DIR, "tools", "release_manifest.py")
    setup_script = os.path.join(ctx.SCRIPT_DIR, "tools", "greencurve-setup.sh")
    require_text(build_script, "purge_runtime_artifacts(payload)",
                 "runtime artifacts are removed from a payload before it is archived")
    require_text(manifest, "greencurve_debug.txt",
                 "the debug log is on the runtime-artifact purge list")
    require_text(manifest, '"greencurve-setup.sh"',
                 "the Linux archive manifest includes the setup script")
    require_text(setup_script, "--service-install",
                 "the setup script defers privileged work to the verified binary path")
    # Installing and removing are one transaction each, the script's steps
    # included: script and binary name the same lock and the same refusal.
    install_files_h = _p(ctx, "linux_service_install_files.h")
    install_cpp = _p(ctx, "linux_service_install.cpp")
    for definition, constant in (
            ('#define GC_SETUP_LOCK_PATH "/run/greencurve-setup.lock"',
             'SETUP_LOCK_PATH="/run/greencurve-setup.lock"'),
            ("#define GC_SETUP_LOCK_UNAVAILABLE_EXIT 75", "SETUP_LOCK_UNAVAILABLE=75"),
            ('#define GC_SETUP_LOCK_FD_ENV "GREENCURVE_SETUP_LOCK_FD"',
             'GREENCURVE_SETUP_LOCK_FD=9 "$BINARY" --service-remove')):
        require_text(install_files_h, definition, "the binary's half of the setup lock contract")
        require_text(setup_script, constant, "the script's half of the setup lock contract")
    for operation, first_change in (("int linux_service_install(", "validate_install_parent_chain("),
                                    ("int linux_service_remove(", "run_systemctl(")):
        ctx.require_order_in_operation(install_cpp, operation,
            "LinuxServiceInstallLock installLock(GC_SETUP_LOCK_PATH,", first_change,
            "the setup lock is taken before anything changes")
    require_text(setup_script, "usermod -aG",
                 "the setup script performs the group enrollment the binary refuses to do")
    require_text(setup_script, 'runuser -u "$user" -- sh -c',
                 "desktop files in a user-controlled tree are never written with root privileges")
    forbid_text(setup_script, 'cat > "$entry"',
                "root setup must not follow a planted desktop-entry symlink")
    require_text(setup_script, 'runuser -u "$user" -- rm -f --',
                 "desktop entry cleanup uses the account's own filesystem privileges")
    forbid_text(setup_script, 'rm -f "$home/.local/share/applications/greencurve.desktop"',
                "desktop entry cleanup has no root pathname-deletion fallback")
    import linux_setup_tests
    linux_setup_tests.run_self_tests(ctx.SCRIPT_DIR)
    # F-LNX-GROUPADVICE.  The install summary used to prescribe usermod to
    # everyone, including users who already had the group and users the wrapper
    # was about to enroll on the very next line.
    main_cpp = os.path.join(ctx.SOURCE_DIR, "linux_main.cpp")
    install_cpp = os.path.join(ctx.SOURCE_DIR, "linux_service_install.cpp")
    require_text(main_cpp, "linux_describe_group_enrollment(groupAdvice",
                 "the install summary asks the policy instead of assuming")
    forbid_text(main_cpp, "To control the GPU without sudo, add your user",
                "the unconditional group instruction must stay out of the "
                "install summary; the advice is decided per account")
    require_text(install_cpp, "GREENCURVE_SETUP_OWNS_GROUP",
                 "the wrapper can claim ownership of the group message it acts on")
    forbid_text(install_cpp, "O_TRUNC",
                "the installer never truncates a live daemon or unit")
    ctx.require_order_in_operation(
        install_cpp, "int linux_service_install(",
        "file->save_previous()", "file->publish()",
        "installation preserves every previous file before publishing replacements")
    install_files_h = os.path.join(ctx.SOURCE_DIR, "linux_service_install_files.h")
    require_text(install_files_h, "fchown(fd, owner_, group_)",
                 "staged installer files get an explicit owner and group, never the caller's egid")
    require_text(install_cpp, "service_install_verify_published(",
                 "published daemon and unit files are re-verified as root-owned and not writable by others")
    ctx.require_order_in_operation(
        install_cpp, "int linux_service_install(",
        "file->publish()", "service_install_verify_published(verifyError",
        "installed files are verified on their live paths before any systemctl activation")
    forbid_text(install_cpp, "context->wasEnabled",
                "an already enabled unit is still re-enabled so an upgraded [Install] section is re-linked")
    forbid_text(install_cpp, "context->resumeWasEnabled",
                "an already enabled resume unit is still re-enabled so an upgraded [Install] section is re-linked")
    require_text(install_cpp, "linux_service_rollback_plan(",
                 "failed upgrade rollback uses the tested pure rollback plan")
    require_text(install_cpp, 'service_install_unit_command("reenable", "greencurve.service")',
                 "failed upgrade rollback re-enables a previously enabled daemon unit after restore")
    require_text(install_cpp, 'service_install_unit_command("reenable", GC_RESUME_UNIT_NAME)',
                 "failed upgrade rollback re-enables a previously enabled resume unit after restore")
    ctx.require_text_in_operation(
        install_cpp, "static bool service_install_unit_state(",
        '"--quiet"',
        "systemctl pre-upgrade state probes run with --quiet")
    require_text(setup_script, "GREENCURVE_SETUP_OWNS_GROUP=1",
                 "the setup script claims that ownership when it resolved an account")
    require_text(setup_script, "logname",
                 "a plain root shell still resolves the login account to enroll")
    require_text(setup_script, "pass --purge to remove it",
                 "uninstall keeps persisted settings unless --purge is given")
    check_setup_script_line_endings(setup_script)
    check_setup_exec_escaping(setup_script)
    # F-LNX-EOL / F-LNX-MODE: the archive must be identical off any build host.
    gates = os.path.join(ctx.SCRIPT_DIR, "tools", "security_gates.py")
    require_text(gates, "def check_linux_release_packaging",
                 "a real packaging round-trip covers the Linux archive")
    require_text(gates, "check_linux_release_packaging(ctx)",
                 "that round-trip is actually wired into the build-script regressions")
    require_text(manifest, "def write_linux_tarball",
                 "the Linux archive is written by the standard library, which records Unix modes")
    # F-LNX-CMD: greencurve command in PATH and non-root user config resolution
    require_text(setup_script, 'BIN_DIR="/usr/local/bin"',
                 "the setup script installs to the standard /usr/local/bin PATH")
    require_text(setup_script, 'BIN_PATH="$BIN_DIR/greencurve"',
                 "the setup script manages the greencurve command symlink")
    require_text(setup_script, 'ln -sf "$INSTALL_DIR/greencurve" "$BIN_PATH"',
                 "the setup script symlinks the binary into the command PATH")
    require_text(setup_script, 'rm -f "$BIN_PATH"',
                 "the setup script unlinks the command symlink on uninstall")
    require_text(install_cpp, "GC_SYMLINK_BIN",
                 "the service installer manages the /usr/local/bin/greencurve command symlink")
    port_cpp = os.path.join(ctx.SOURCE_DIR, "linux_port.cpp")
    policy_h = os.path.join(ctx.SOURCE_DIR, "linux_config_path_policy.h")
    require_text(port_cpp, "linux_resolve_default_config_path",
                 "client config resolution delegates to linux_config_path_policy")
    require_text(policy_h, "linux_is_system_binary_dir",
                 "policy identifies system directories for unprivileged user config")

    # Arch Linux packaging verification
    arch_dir = os.path.join(ctx.SCRIPT_DIR, "packaging", "arch")
    require_text(os.path.join(arch_dir, "PKGBUILD"), "pkgname=greencurve",
                 "Arch PKGBUILD defines greencurve source package")
    require_text(os.path.join(arch_dir, "PKGBUILD"), f"pkgver={ctx.APP_VERSION}",
                 "Arch PKGBUILD version matches APP_VERSION")
    require_text(os.path.join(arch_dir, "PKGBUILD.bin"), "pkgname=greencurve-bin",
                 "Arch PKGBUILD.bin defines greencurve binary package")
    require_text(os.path.join(arch_dir, "PKGBUILD.bin"), f"pkgver={ctx.APP_VERSION}",
                 "Arch PKGBUILD.bin version matches APP_VERSION")
    readme = os.path.join(ctx.SCRIPT_DIR, "README.md")
    require_text(readme, f"greencurve-{ctx.APP_VERSION}-1-arch-x86_64.pkg.tar.zst",
                 "README Arch install example matches APP_VERSION")
    require_text(readme, f"greencurve-{ctx.APP_VERSION}-1-debian-amd64.deb",
                 "README Debian/Ubuntu install example matches APP_VERSION")
    require_text(readme, f"greencurve-{ctx.APP_VERSION}-1-fedora-x86_64.rpm",
                 "README Fedora install example matches APP_VERSION")
    require_text(readme, f"greencurve-{ctx.APP_VERSION}-1-suse-x86_64.rpm",
                 "README openSUSE install example matches APP_VERSION")
    require_text(readme, f"greencurve-{ctx.APP_VERSION}-windows-x64-setup.exe",
                 "README silent install example matches APP_VERSION")
    require_text(os.path.join(arch_dir, "greencurve.service"), "ExecStart=/usr/bin/greencurve --daemon",
                 "Arch systemd unit runs daemon")
    sandbox = _p(ctx, "linux_service_sandbox.h")
    with open(sandbox, encoding="utf-8") as handle:
        directives = re.findall(r'"([A-Za-z][^"\\]+)\\n"', handle.read())
    for unit in ("greencurve.service", "greencurve-resume.service", "greencurve-boot-end.service"):
        for directive in directives:
            require_text(os.path.join(arch_dir, unit), directive,
                         f"{unit} matches the shared runtime sandbox: {directive}")
    require_text(_p(ctx, "linux_service_install.cpp"), "GC_LINUX_SERVICE_SANDBOX",
                 "generated units use the shared sandbox")
    require_text(os.path.join(arch_dir, "greencurve-resume.service"), "ExecStart=/usr/bin/greencurve --resume-restore",
                 "Arch resume unit runs binary resume-restore")
    require_text(os.path.join(arch_dir, "greencurve.sysusers"), "g greencurve -",
                 "Arch sysusers declares greencurve group")
    require_text(os.path.join(arch_dir, "greencurve.desktop"), "Terminal=true",
                 "Arch desktop entry opens in terminal")
    require_text(os.path.join(arch_dir, "greencurve.desktop"), "Icon=greencurve",
                 "Arch desktop entry specifies greencurve icon")
    require_text(os.path.join(arch_dir, "greencurve.install"), "_setup_group_enrollment",
                 "Arch install scriptlet automatically enrolls user in greencurve group")
    require_text(os.path.join(arch_dir, "greencurve.install"), "pre_remove()",
                 "Arch install scriptlet defines pre_remove lifecycle hook")
    require_text(os.path.join(arch_dir, "greencurve.install"), "post_upgrade()",
                 "Arch install scriptlet defines post_upgrade lifecycle hook")
    require_text(os.path.join(arch_dir, "greencurve.install"), "greencurve-resume.service",
                 "Arch install scriptlet mentions resume service")
    require_text(manifest, "from arch_package import build_arch_package",
                 "release manifest connects arch package builder")
    require_text(manifest, "from deb_package import build_deb_package",
                 "release manifest connects Debian/Ubuntu package builder")
    require_text(manifest, "from rpm_package import RPM_DISTROS, build_rpm_package",
                 "release manifest connects Fedora/openSUSE package builder")
    require_text(build_script, "build_linux_distro_packages(SCRIPT_DIR, APP_VERSION, arch, binaries[0], package_dir)",
                 "Linux packaging step builds every distro package")
    for workflow, label in ((".github/workflows/release.yml", "release"),
                            (".github/workflows/ci.yml", "CI")):
        wf = os.path.join(ctx.SCRIPT_DIR, *workflow.split("/"))
        for name in ("-1-arch-x86_64.pkg.tar.zst", "-1-debian-amd64.deb",
                     "-1-fedora-x86_64.rpm", "-1-suse-x86_64.rpm"):
            require_text(wf, name, f"{label} workflow checks the {name} package")
    check_distro_package_release_gates(ctx, require_text)
    check_packaging_line_endings(arch_dir)
    arch_recipe_checks.check_all(arch_dir)


def check_setup_exec_escaping(setup_script):
    # Execute only the real escaping assignments, without running installation.
    bash = shutil.which("bash")
    git_bash = os.path.join(os.environ.get("ProgramFiles", ""), "Git", "usr", "bin", "bash.exe")
    if os.name == "nt" and os.path.isfile(git_bash):
        bash = git_bash
    if not bash:
        if os.name != "nt":
            raise RuntimeError("Bash is required to verify setup Exec escaping")
        return  # Native Linux CI executes this fixture; no Windows Bash required.
    with open(setup_script, encoding="utf-8") as handle:
        text = handle.read()
    start = text.index('    local exec_binary=')
    finish = text.index('    command -v runuser', start)
    script = ('fixture() {\n    local target_bin=$1\n' + text[start:finish] +
              '    printf "%s" "$exec_binary"\n}\n')
    slash = chr(92)
    cases = [("/opt/normal path", "/opt/normal path"),
             ("/opt/a" + slash + "b", "/opt/a" + slash * 4 + "b"),
             ("/opt/a$b", "/opt/a" + slash * 2 + "$b"),
             ('/opt/a"b', '/opt/a' + slash * 2 + '"b'),
             ("/opt/a`b", "/opt/a" + slash * 2 + "`b"),
             ("/opt/a%fb", "/opt/a%%fb")]
    for value, expected in cases:
        result = subprocess.run([bash, "-s"], input=script + "fixture " + shlex.quote(value) + "\n",
                                check=True, capture_output=True, text=True)
        if result.stdout != expected:
            raise RuntimeError("setup Exec escaping violates desktop string/argument rules")


def check_setup_script_line_endings(setup_script):
    """The shipped wrapper must be LF in the working tree, not merely in git.

    `.gitattributes` pins `*.sh` to `eol=lf`, but a clone made before that file
    existed keeps its CRLF working copy until the next checkout.  Reading the
    bytes is the only check that notices, and the failure it prevents is total:
    Linux resolves `#!/usr/bin/env bash\\r` as an interpreter named "bash\\r"."""
    with open(setup_script, "rb") as handle:
        data = handle.read()
    if b"\r" not in data:
        return
    print("Regression source check FAILED: tools/greencurve-setup.sh has CRLF line "
          "endings in the working tree")
    print("  A CRLF shell script cannot run on Linux (bad interpreter: bash^M).")
    print("  Fix this checkout with:")
    print("    git add --renormalize . && git checkout -- tools/greencurve-setup.sh")
    sys.exit(1)


def check_packaging_line_endings(arch_dir):
    """Verify all Arch packaging files use LF line endings in the working tree."""
    for name in ("PKGBUILD", "PKGBUILD.bin", "greencurve.service", "greencurve-resume.service",
                 "greencurve-boot-end.service", "greencurve.sysusers", "greencurve.desktop", "greencurve.install"):
        path = os.path.join(arch_dir, name)
        if not os.path.isfile(path):
            print(f"Regression source check FAILED: missing Arch packaging file: {name}")
            sys.exit(1)
        with open(path, "rb") as handle:
            if b"\r" in handle.read():
                print(f"Regression source check FAILED: packaging/arch/{name} has CRLF line endings")
                sys.exit(1)


def check_auto_restore(ctx, require_text, forbid_text, require_order):
    """F-LNX-AUTORESTORE: unattended writes and the unit that survives them.

    Three things write the GPU without a user asking -- the restore-last
    replay, the profile boot apply, and the standby-resume restore -- and all
    three must go through one path, because that path is where the OC baseline
    is reset first and where the crash-loop guard lives. Both used to be
    missing: the boot replays applied the persisted DesiredSettings directly
    (and `resetOcBeforeApply` is stripped before persistence, so every
    automatic Linux write stacked onto whatever the driver already held), and
    a setting that hung the driver was replayed by every systemd restart
    forever."""
    protocol_h = _p(ctx, "service_protocol.h")
    lifecycle_h = _p(ctx, "service_lifecycle_policy.h")
    policy_h = _p(ctx, "linux_auto_restore_policy.h")
    runtime_h = _p(ctx, "linux_auto_restore_runtime.h")
    startup_h = _p(ctx, "linux_startup_policy.h")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    serve_h = _p(ctx, "linux_daemon_serve.h")
    state_h = _p(ctx, "linux_daemon_state.h")
    state_cpp = _p(ctx, "linux_daemon_state.cpp")
    notify_cpp = _p(ctx, "linux_systemd_notify.cpp")
    install_cpp = _p(ctx, "linux_service_install.cpp")
    install_policy_h = _p(ctx, "linux_service_install_policy.h")
    cli_cpp = _p(ctx, "linux_cli_options.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")

    # --- the reset-before-apply contract -----------------------------------
    # The shared builder is the ONLY thing allowed to decide this, on either
    # platform. A lock composes a VF anchor/tail write, so a lock-only intent
    # owns VF policy exactly as a curve does.
    require_text(lifecycle_h,
                 "requestOut->resetOcBeforeApply = service_intent_owns_vf_cleanup(activeIntent);",
                 "a full restore derives reset-to-stock from the shared ownership predicate")
    require_text(lifecycle_h,
                 "bool nextOwnsVf = service_intent_owns_vf_cleanup(nextIntent);",
                 "a profile transition uses the same ownership predicate on both sides")
    require_text(runtime_h, "service_build_full_restore_request(&committed, &request)",
                 "restore-last and resume use the shared replay-request builder")
    require_text(runtime_h, "service_build_profile_transition_request(previous, &committed, &request)",
                 "startup profile selection uses the shared ownership transition builder")
    require_text(runtime_h, "previous, &committed, outcome.message, sizeof(outcome.message)",
                 "the automatic hardware transaction receives its outgoing intent")
    # The three callers must not hand-roll a request around it again.
    forbid_text(startup_h, "linux_backend_apply(",
                "the profile boot apply goes through the shared unattended-write path")
    require_text(startup_h, "LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE",
                 "the profile boot apply is a typed automatic-restore trigger")
    require_text(_p(ctx, "linux_daemon_boot.h"), "LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST",
                 "the restore-last replay is a typed automatic-restore trigger")
    require_text(runtime_h, "LINUX_AUTO_RESTORE_TRIGGER_RESUME",
                 "the resume restore is a typed automatic-restore trigger")

    boot_h = _p(ctx, "linux_daemon_boot.h")
    ctx.require_order_in_operation(boot_h, "static void daemon_apply_boot_policy(LinuxGpuController& ctl)",
        "linux_daemon_state_load(", "linux_daemon_boot_action(",
        "the daemon classifies its incoming journal before dispatching a startup write")
    ctx.require_order_in_operation(daemon_cpp, "int linux_daemon_run(const char* configPath)",
        "linux_daemon_lock_instance(", "daemon_run_owned(configPath)",
        "the daemon acquires its lifetime lock before startup writes or socket replacement")
    ctx.require_order_in_operation(daemon_cpp, "static int daemon_run_owned(const char* configPath)",
        "daemon_release_fan_to_driver(ctl);", "linux_backend_shutdown(&ctl.gpu);",
        "the common teardown hands fans back before unloading the backend")
    ctx.require_order_in_operation(daemon_cpp, "static int daemon_run_owned(const char* configPath)",
        "linux_backend_shutdown(&ctl.gpu);", "linux_driver_close(&g_driver);",
        "the process-wide driver context closes after its last GPU state")

    # --- the crash-loop guard ----------------------------------------------
    require_text(policy_h, "LINUX_AUTO_RESTORE_MAX_START_ATTEMPTS = 3",
                 "the per-boot automatic start-write budget is explicit")
    require_text(policy_h, "guard->lockedOut = guard->lockedOut ? 1 : 0;",
                 "a new boot resets the attempt count but never the sticky lockout")
    require_text(state_h, "linux_daemon_guard_valid",
                 "the automatic-restore guard has an explicit validity contract")
    require_text(state_cpp, "store_record_atomic(path, &record, sizeof(record),",
                 "the guard uses the shared atomic root-owned store")
    require_text(state_cpp, "/proc/sys/kernel/random/boot_id",
                 "the per-boot identity comes from the kernel, not from a clock")
    # Scoped to the load path and anchored on `if (corrupt)` rather than matched
    # as a literal two-line span: an indentation-sensitive needle is a gate that
    # fails on a reformat instead of on a regression.
    ctx.require_order_in_operation(
        runtime_h, "static void load_auto_restore_guard_at_boot(",
        "if (corrupt) {",
        "linux_auto_restore_note_lockout(&ctl.autoRestoreGuard,",
        "an unreadable guard fails closed to locked out, with a reason")
    ctx.forbid_text_in_operation(
        runtime_h, "static void load_auto_restore_guard_at_boot(",
        "ctl.autoRestoreGuard.lockedOut = 1;",
        "the fail-closed lockout is latched through the policy, so it names a reason")

    # --- the published lockout ---------------------------------------------
    # The snapshot's autoRestoreLockoutReason used to be derived from
    # ctl.stateUncertain alone.  That flag is set by a failed WRITE; the crash-loop
    # arm latches the guard without issuing one, so a daemon that had
    # permanently stopped restoring settings at boot published LOCKOUT_NONE and
    # read as healthy everywhere.  The guard is the authority.
    snapshot_cpp = _p(ctx, "linux_daemon_snapshot_runtime.cpp")
    require_text(snapshot_cpp,
                 "s->autoRestoreLockoutReason = linux_auto_restore_published_lockout_reason(",
                 "the published lockout comes from the guard, not from a proxy flag")
    forbid_text(snapshot_cpp,
                "s->autoRestoreLockoutReason = ctl.stateUncertain",
                "the published lockout is never derived from the uncertain flag alone")
    # A locked-out guard that names no reason would publish LOCKOUT_NONE, which
    # is the regression itself; both halves are pinned together.
    require_text(policy_h,
                 "static inline gc_u32 linux_auto_restore_published_lockout_reason(",
                 "the published-lockout decision is pure and testable on both hosts")
    require_text(state_h, "gc_u32 lockoutReason;",
                 "the lockout reason survives a restart with the flag it explains")
    require_text(state_h, "LINUX_DAEMON_GUARD_VERSION = 2",
                 "adding the reason bumped the guard record version")
    # The attempt is persisted BEFORE the write, or a crash mid-write counts
    # nothing at all -- which is the exact case the guard exists for.
    require_order(runtime_h,
                  "linux_auto_restore_note_start_attempt(&ctl.autoRestoreGuard);",
                  "persist_auto_restore_guard(ctl, \"start attempt\")",
                  "the attempt is recorded before it is persisted")
    ctx.require_order_in_operation(
        runtime_h, "static bool auto_restore_authorize(",
        "persist_auto_restore_guard(ctl, \"start attempt\")", "return true;",
        "an attempt that could not be persisted refuses the write")
    require_text(daemon_cpp,
                 "if (!auto_restore_note_explicit_success(ctl, \"apply\", guardErr,",
                 "an explicit Apply checks whether re-arming committed")
    require_text(daemon_cpp,
                 "if (!auto_restore_note_explicit_success(ctl, \"reset\", guardErr,",
                 "an explicit Reset checks whether re-arming committed")
    require_text(daemon_cpp, "SERVICE_OUTCOME_SEVERITY_WARNING",
                 "a committed explicit mutation warns when guard re-arm persistence fails")
    require_text(runtime_h,
                 "LinuxAutoRestoreGuard previous = ctl.autoRestoreGuard;",
                 "explicit re-arm retains the prior guard until persistence commits")
    ctx.require_order_in_operation(
        runtime_h, "static bool auto_restore_note_explicit_success(",
        "persist_auto_restore_guard(ctl, \"explicit success\", errorOut, errorSize)",
        "ctl.autoRestoreGuard = previous;",
        "a failed explicit re-arm persistence restores the truthful prior guard")
    require_text(runtime_h, "auto_restore_note_automatic_failure",
                 "a failed unattended write latches automatic restoration off")
    # Hardware success is not operation success until the ACTIVE record is
    # durable.  The old order set outcome.success first, so resume returned OK
    # while the daemon immediately marked itself uncertain.
    ctx.require_order_in_operation(
        runtime_h, "static LinuxAutoRestoreOutcome daemon_automatic_restore_write(",
        "if (!store_daemon_record(ctl, LINUX_DAEMON_RECORD_ACTIVE",
        "outcome.success = true;",
        "an unattended write reports success only after its ACTIVE record commits")
    require_text(runtime_h, "linux_backend_restore_snapshot(\n"
                 "            &ctl.gpu, ceiling, &before, mutation.attemptedPhases,",
                 "an ACTIVE persistence failure rolls the hardware transaction back")
    require_text(runtime_h, "uncertain record persisted=%d",
                 "automatic persistence failure logs whether its fail-closed record committed")
    # An unsettled rollback/record is a gate, not just a published label: the
    # resume path used to run even while the snapshot reported a lockout, and
    # a pre-write "GPU not available" failure set ctl.stateUncertain even though
    # it wrote nothing -- which disabled fan reassertion and published a
    # lockout until an explicit Apply/Reset.
    require_text(policy_h, "LINUX_AUTO_RESTORE_DENY_STATE_UNCERTAIN",
                 "an uncertain daemon has its own refusal verdict")
    require_text(runtime_h,
                 "linux_auto_restore_decide(&ctl.autoRestoreGuard, trigger,\n"
                 "                                  stateUncertain, nowMs);",
                 "the unattended-write gate consults the uncertain flag, not only the guard")
    # The flag reaches that decision through auto_restore_state_uncertain(),
    # which waives it only for a resume restore replaying a standby fan stash
    # (linux_standby_fan_stash_policy.h; fan_gates.check_linux_standby_fan_stash).
    require_text(runtime_h,
                 "    if (!standbyFanStashReplay) return ctl.stateUncertain;",
                 "every automatic write except a stash replay is judged on the raw uncertain flag")
    require_text(runtime_h,
                 "const bool uncertainAtStart = auto_restore_state_uncertain(ctl, standbyFanStashReplay);",
                 "the guard decision takes its uncertainty from the stash-aware helper")
    # F-LNX-RESUME-BUDGET: the resume trigger is exempt from the per-boot
    # counter but spends a short-window budget, so the socket command cannot be
    # replayed without bound.  Asserted on behaviour in the regression harness
    # (codes 5950-5957); these three keep the wiring in place.
    require_text(policy_h, "LINUX_AUTO_RESTORE_MAX_RESUME_PER_WINDOW",
                 "resume restores are bounded inside a short window")
    require_text(policy_h, "LINUX_AUTO_RESTORE_DENY_RESUME_RATE_LIMITED",
                 "the resume rate limit has its own refusal verdict")
    require_text(runtime_h, "linux_auto_restore_note_resume_attempt(&ctl.autoRestoreGuard, nowMs)",
                 "the resume attempt is counted before the decision, not after")

    # F-LNX-ADMISSION: the serve loop meters its peers with the SAME pure policy
    # the Windows pipe transport runs, rather than having no rate limit at all.
    serve_h = _p(ctx, "linux_daemon_serve.h")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    require_text(daemon_cpp, '#include "service_ipc_throttle_policy.h"',
                 "the Linux daemon reuses the shared per-identity admission policy")
    require_text(serve_h, "g_daemonAdmissionTable",
                 "the Linux serve loop owns an admission table")
    require_text(serve_h, "service_ipc_decide_admission(",
                 "the Linux serve loop asks the admission policy before handling")
    stall_h = _p(ctx, "linux_daemon_stall_policy.h")
    require_text(stall_h, ": (unsigned int)SERVICE_IPC_COST_TRANSPORT_FAULT;",
                 "a peer that connects without delivering a frame is charged for it")
    # F-LNX-STALL: transport time is repaid in time, because the bucket refills
    # faster than a stall costs (tests/peer_stall_tests.cpp, 7240-7279).  Each
    # rule is a negative: dropping one leaves every request working.
    require_text(daemon_cpp, '#include "linux_daemon_stall_policy.h"',
                 "the Linux daemon rations stalls with the pure stall policy")
    require_text(serve_h, "&g_daemonAdmissionTable, *key, outcome, readMs, writeMs, monotonic_ms());",
                 "every admitted exchange is settled by the tested policy")
    require_text(stall_h, "service_ipc_hold(table, key, nowMs + settled.holdMs, nowMs);",
                 "a stalling account is refused for a time, not only charged tokens")
    # Both phases count whatever the outcome: a request that completes just
    # inside its deadline holds the loop as long as one that misses it.
    require_text(serve_h, "daemon_admission_settle(&throttleKey, outcome, readMs, writeMs);",
                 "the hold covers the request read and the response write together")
    forbid_text(serve_h, "daemon_admission_charge(&throttleKey, SERVICE_IPC_COST_SUCCESS)",
                "a completed exchange is not charged around the stall accounting")
    forbid_text(serve_h, "daemon_admission_fault(",
                "no hold is decided from the failing phase alone")
    # Handler time must never count as a stall: the read's clock stops before
    # handle_request(ctl) and the write's starts after it, or a long legitimate
    # APPLY would hold an honest client.
    require_order(serve_h, "const unsigned long long readMs = monotonic_ms() - readStartMs;",
                  "handle_request(ctl, &req, &resp);",
                  "the request-read time is closed before the handler runs")
    require_order(serve_h, "handle_request(ctl, &req, &resp);",
                  "const unsigned long long writeStartMs = monotonic_ms();",
                  "the response-write stall is measured after the handler ran")
    # The identity is the peer uid, not the pid: a client that forks would
    # otherwise get a fresh, unmetered bucket every request.
    require_text(serve_h, "SO_PEERCRED",
                 "the admission identity is the peer credential, not a bare pid")
    # A refusal is sent before the daemon reads anything, so the client's
    # request write races the daemon's close.  The client must read the queued
    # refusal after EPIPE instead of reporting a transport fault (fixture 67-75).
    require_text(_p(ctx, "linux_daemon_transport.cpp"),
                 "daemon_read_refusal_after_failed_write(fd, &writeResult,",
                 "a refused client reads the daemon's queued busy answer after EPIPE")
    # The CLI/TUI atomic writer accepts bare file names and symlinked config
    # directories for ordinary users; the rules are pure and harness-tested.
    require_text(_p(ctx, "linux_port.cpp"), "linux_atomic_write_split(path, &dir, &name)",
                 "the atomic text writer uses the tested path split")
    # The fallback must keep the same create-only guarantee as renameat2.
    publish_h = _p(ctx, "linux_atomic_write_policy.h")
    require_text(_p(ctx, "linux_port.cpp"), "linux_atomic_write_publish_new(",
                 "create-only exports go through the tested atomic publish chain")
    require_text(publish_h, "linux_atomic_write_noreplace_unsupported(renameError)",
                 "only a missing capability, never EEXIST or an I/O error, selects the fallback")
    require_text(publish_h, "return linkError;",
                 "failure of both atomic primitives is returned to the caller")
    require_text(_p(ctx, "linux_port.cpp"),
                 "linux_open_output_directory(dir.c_str(), geteuid() == 0)",
                 "privileged output walks every directory without following links")
    require_text(_p(ctx, "linux_output_directory.h"),
                 "!linux_output_directory_may_follow_link((unsigned int)link.st_uid,",
                 "root follows only a link root placed in a root-only directory")
    require_text(runtime_h, "F-PREP-NO-UNCERTAIN",
                 "a pre-write GPU-not-available failure does not poison the daemon state")

    # --- resume ------------------------------------------------------------
    require_text(protocol_h, "SERVICE_CMD_RESUME_RESTORE = 15",
                 "the resume edge has its own command")
    require_text(_p(ctx, "service_protocol_validation.h"),
                 "resume restore carries mutation fields",
                 "a resume request carries no target, id, origin or flags")
    require_text(_p(ctx, "service_protocol_validation.h"),
                 "resume restore carries settings",
                 "a resume request carries no settings either")
    require_text(install_cpp, "greencurve-resume.service",
                 "the installer writes the resume unit")
    # WantedBy + After on the same sleep targets is what makes a unit run on the
    # way back UP rather than before suspending.
    require_text(install_cpp,
                 "\"After=suspend.target hibernate.target hybrid-sleep.target\"",
                 "the resume unit is ordered after the sleep targets")
    require_text(install_cpp,
                 "\"WantedBy=suspend.target hibernate.target hybrid-sleep.target\"",
                 "the resume unit is wanted by the sleep targets")
    require_text(install_cpp, "After=nvidia-resume.service",
                 "the resume restore waits for the driver's own resume unit, not for a delay")
    require_text(install_policy_h, "LINUX_SERVICE_STEP_ENABLE_RESUME",
                 "enabling the resume unit is a named install step")
    require_text(install_cpp, "unlink(GC_RESUME_UNIT_PATH);",
                 "--service-remove removes the resume unit")
    require_text(cli_cpp, "--resume-restore",
                 "the resume edge is reachable from the CLI")
    require_text(main_cpp, "linux_daemon_resume_restore(",
                 "the CLI verb sends the resume command")

    # --- the unit's own persistence ----------------------------------------
    require_text(install_cpp, "\"Restart=always\\n\"",
                 "an out-of-band kill -TERM does not leave the machine without GPU control")
    forbid_text(install_cpp, "Restart=on-failure",
                "the unit no longer declines to restart after a clean-signal exit")
    require_text(install_cpp, "\"StartLimitIntervalSec=600\\n\"",
                 "the start limit uses the SCM's ten-minute window, not systemd's 10s default")
    forbid_text(install_cpp, "\"After=multi-user.target\\n\\n\"",
                "the daemon is no longer ordered dead last in boot")
    require_text(install_cpp, "\"WatchdogSec=120\\n\"",
                 "a wedged daemon is restarted instead of sitting there active")
    require_text(notify_cpp, "WATCHDOG=1",
                 "the daemon answers the watchdog it asked for")
    require_text(notify_cpp, "WATCHDOG_PID",
                 "watchdog pings are refused when the manager expects another process")
    # The poll loop must stay event-driven when no watchdog is configured.
    require_text(serve_h, "watchdogIntervalMs ? (int)watchdogIntervalMs : -1",
                 "without a watchdog the accept loop still waits forever")
    ctx.require_order_in_operation(daemon_cpp, "static int daemon_run_owned(const char* configPath)",
        "if (workerStarted) {", "daemon_open_listener(&listener)",
        "a daemon that cannot start its fan worker refuses to serve")
    require_text(daemon_cpp, "clear_auto_restore_attempts_on_clean_stop(ctl);",
                 "an orderly stop clears the per-boot attempt counter")


def check_mem_offset_migration(ctx, require_text, forbid_text, require_order):
    """F-MEM-MIGRATION: the pre-parity Linux VRAM offset stored units must be
    converted exactly once on load.  Before the effective/display parity fix a
    stored +2500 was NVML-effective MHz; re-reading it as display MHz and
    doubling on apply would write +5000 effective, twice the user's choice.
    The Windows profile code must never see the Linux-only marker: a Windows
    bank is display MHz end to end, and stamping or reading the marker there
    would fork the shared INI semantics."""
    migration_h = _p(ctx, "linux_profile_mem_migration.h")
    profiles_cpp = _p(ctx, "linux_port_profiles.cpp")
    state_h = _p(ctx, "linux_daemon_state.h")
    regression_cpp = os.path.join(ctx.SCRIPT_DIR, "tests", "regression_main.cpp")
    require_text(migration_h, "LINUX_MEM_MIGRATION_MARKER_KEY[] = \"linux_mem_migrated\"",
                 "the Linux stored-unit migration carries an explicit "
                 "[meta] marker instead of guessing from values")
    require_text(migration_h, "nvml_mem_display_mhz_from_effective_mhz(stored)",
                 "the stored-unit conversion uses the shared parity helper, "
                 "never a local /2 with its own rounding rules")
    forbid_text(migration_h, "/ 2", "the migration must not hand-roll the halving")
    forbid_text(migration_h, "format_version",
                "the marker must not fork the Windows-shared format_version")
    require_text(profiles_cpp, "linux_ini_migrate_mem_offsets_effective_to_display",
                 "every Linux profile load path runs the stored-unit migration")
    require_text(profiles_cpp, "linux_mem_migration_stamp_marker(&doc);",
                 "a Linux save always stamps the marker because everything it "
                 "writes is display MHz")
    # The migration must run before the sections are parsed so the IPC clamp
    # sees post-conversion values (+5000 effective -> +2500 display survives).
    require_order(profiles_cpp,
                  "migrate_profile_bank_mem_units(path, &doc, \"load\");",
                  "load_sections_normalized(path, &doc, controlsSection, "
                  "curveSection, fanCurveSection, destination, desired, context, err, errSize, needsLiveOut)",
                  "the stored-unit conversion happens before any parse/clamp")
    # The unit conversion now rides inside the schema widening (size selects the
    # layout, version selects the semantics -- see tools/persistence_gates.py),
    # so what has to survive is that BOTH records still halve a pre-parity
    # offset exactly once on the way to the current generation.
    require_text(state_h, "linux_daemon_startup_widen_schema1",
                 "the boot-apply startup record converts pre-parity mem units")
    require_text(state_h, "linux_daemon_state_record_widen_schema1",
                 "the committed restore-last record converts pre-parity mem units")
    require_text(state_h, "linux_daemon_migrate_desired_mem_units_to_display(&widened",
                 "the widening path is where the halving happens, once")
    require_text(state_h, "LINUX_DAEMON_STARTUP_VERSION = 9",
                 "the startup record generation moved with the layout change")
    require_text(state_h, "LINUX_DAEMON_RECORD_VERSION = 12",
                 "the committed record generation moved with the layout change")
    require_text(state_h, "LINUX_DAEMON_STARTUP_PRE_DISPLAY_MEM_UNITS_VERSION = 1",
                 "the pre-parity startup generation is still recognized")
    require_text(state_h, "LINUX_DAEMON_RECORD_PRE_DISPLAY_MEM_UNITS_VERSION = 2",
                 "the pre-parity committed generation is still recognized")
    for windows_surface in ("config_profiles.cpp", "config_profiles_ui.cpp",
                            "main_shell.cpp"):
        forbid_text(_p(ctx, windows_surface), "linux_mem_migrated",
                    "the Windows profile code must not read or stamp the "
                    "Linux-only stored-unit marker")
    require_text(regression_cpp, "F-MEM-MIGRATION",
                 "the stored-unit migration keeps its regression coverage")


def check_gpu_location(ctx, require_text, forbid_text, require_order):
    """A PCI bus renumbering (an on-board NIC disabled in the firmware setup)
    moves the GPU's stored BDF.  Every stored target resolves through
    linux_resolve_stored_gpu_target(): the daemon before it compares a request
    with the active intent, backend init for its write decision, and the
    client before it names config.ini's GPU in any request.  A selection that
    does not resolve stops every client write instead of reaching the daemon."""
    snapshot_cpp = _p(ctx, "linux_daemon_snapshot_runtime.cpp")
    discovery_cpp = _p(ctx, "linux_backend_discovery.cpp")
    target_cpp = _p(ctx, "linux_gpu_target_config.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    startup_h = _p(ctx, "linux_startup_policy.h")
    require_order(snapshot_cpp,
                  "int live = linux_resolve_stored_gpu_target(&req->targetGpu,",
                  "ctl.hasActiveDesired, &ctl.activeTarget, &requested)",
                  "a stale request target is resolved before the active-intent "
                  "check, so the active GPU is not refused as another GPU")
    require_text(discovery_cpp, "linux_gpu_restore_selection(target, role, g->adapters",
                 "backend init takes its write decision from the tested pure "
                 "selection, which checks the model on a one-GPU system")
    forbid_text(discovery_cpp, "g->writeIdentityResolved = g->adapterCount == 1 ||",
                "a lone adapter must not resolve writes for any stored target")
    restore_h = _p(ctx, "linux_auto_restore_runtime.h")
    require_text(restore_h, "linux_backend_select_target(&ctl.gpu, target, err, errSize, role, uuid, uuidVerdict)",
                 "automatic restore passes its persisted location role to selection")
    require_text(restore_h, "linux_auto_restore_rebind_hint(trigger, targetUnresolved)",
                 "an aborted automatic restore logs its stored role and remedy")
    require_text(discovery_cpp, "linux_backend_init(&replacement, g->driver, target, err, errSize, role, uuid)",
                 "backend replacement retains the restore location role")
    require_text(discovery_cpp, "linux_gpu_uuid_compatible(uuid, &observed)",
                 "the selection fast path checks fresh optional physical identity evidence")
    driver_cpp = _p(ctx, "linux_driver_context.cpp")
    require_text(driver_cpp, "linux_gpu_read_uuid(driver->getUuid, discovery->devices[i])",
                 "enumerated adapters acquire optional UUIDs without a new prerequisite")
    forbid_text(discovery_cpp, "sym<LinuxGetGpuUuid>",
                "the per-request UUID check reuses the symbol resolved once per process")
    # One process-wide context owns library handles and the NVML reference;
    # a GPU state never loads, initializes or releases a driver library.
    # Token patterns, not spellings: whitespace before "(" must not hide a call.
    library_calls = re.compile(r"\bpl_open_driver_library\s*\(|\bnvml\s*\.\s*init\s*\(|"
                               r"\bnvml\s*\.\s*shutdown\s*\(|\bpl_lib_close\s*\(|"
                               r"\"nvapi_QueryInterface\"|\bNVAPI_INIT_ID\b")
    for shard in _linux_amalgamation(ctx, "linux_backend.cpp"):
        if shard == "linux_driver_context.cpp":
            continue
        with open(_p(ctx, shard), "r", encoding="utf-8", errors="replace") as handle:
            # Comments must not split a call either: drop them before matching.
            code = _strip_cpp_comments(handle.read())
            found = library_calls.search(code)
        if found:
            print("Regression source check FAILED (must be absent): driver libraries are loaded, "
                  f"initialized and released only by linux_driver_context.cpp ({shard}: {found.group(0)})")
            sys.exit(1)
    require_text(driver_cpp, "if (driver->nvmlInitialized && driver->nvml.shutdown)",
                 "the context releases only the NVML reference it acquired")
    require_text(discovery_cpp, "linux_gpu_read_uuid(g->getUuid, g->nvmlDevice)",
                 "the selection fast path reads the UUID through the cached query")
    # A standby fan stash replay forwards the identity the lockout recorded,
    # which is the committed one from before the lockout.
    require_text(restore_h, "const GpuLocationRole role = replay ? stash.replacedRole : ctl.activeTargetRole;",
                 "resume forwards the committed physical identity (role)")
    require_text(restore_h, "const LinuxGpuUuid uuid = replay ? stash.replacedUuid : ctl.activeTargetUuid;",
                 "resume forwards the committed physical identity (UUID)")
    require_text(_p(ctx, "linux_standby_fan_stash.h"),
                 "stash.replacedUuid = ctl.activeTargetUuid;",
                 "a standby fan stash records the committed physical identity")
    require_text(restore_h, "linux_gpu_uuid_retain(linux_backend_selected_uuid(&ctl.gpu), uuid)",
                 "an unavailable optional query does not erase a learned identity")
    require_text(startup_h,
                 "(GpuLocationRole)ctl.startupPolicy.targetLocationRole, &ctl.startupPolicy.targetUuid)",
                 "startup restore and content refresh retain the optional identity")
    require_text(startup_h, "linux_gpu_uuid_for_target(&req->targetGpu, ctl.gpu.adapters",
                 "startup binding captures the requested adapter rather than the telemetry adapter")
    require_text(startup_h, "(GpuLocationRole)ctl.startupPolicy.targetLocationRole",
                 "startup restore and content refresh retain the stored role")
    require_text(_p(ctx, "linux_daemon_boot.h"), "(GpuLocationRole)saved.targetLocationRole",
                 "restore-last passes the committed location role")
    require_text(_p(ctx, "linux_daemon.cpp"),
                 "memset(&ctl.activeTarget, 0, sizeof(ctl.activeTarget));\n"
                 "                // The role belongs to the cleared target: back to the\n"
                 "                // fail-closed default, like a daemon that never had one.\n"
                 "                ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;",
                 "a committed Reset clears the active target's role with it")
    selection_h = _p(ctx, "linux_gpu_selection.h")
    require_text(selection_h,
                 "linux_resolve_stored_gpu_target(&gpu->target, gpu->role,",
                 "config.ini resolves with its recorded location role")
    require_text(target_cpp, "linux_configured_gpu_resolve(gpu, adapters, count",
                 "the client resolves config.ini through the tested pure rule")
    require_text(target_cpp, "geteuid() == 0",
                 "an unasked config.ini rewrite never runs as root")
    # A damaged or unreadable [gpu] record must not load as "no record": no
    # record writes untargeted, which reaches a lone remaining twin.
    require_text(target_cpp, "linux_gpu_selection_record_parse(",
                 "config.ini's [gpu] record is classified by the tested parser")
    # An unreadable config.ini is MALFORMED and `--gpu` is its remedy, so the
    # save must not start from an empty document and replace every profile.
    forbid_text(target_cpp,
                "if (!load_ini_document(path, &doc, loadErr, sizeof(loadErr))) doc.sections.clear();",
                "saving the GPU selection never rewrites an unreadable config.ini")
    require_text(target_cpp, "gpu selection: not saved; config.ini cannot be read",
                 "saving the GPU selection refuses an unreadable config.ini")
    require_text(os.path.join(ctx.SCRIPT_DIR, "tools", "security_gates.py"),
                 '("linux_gpu_selection_store_regression", "GPU selection store")',
                 "the native config.ini selection-store fixture runs on Linux hosts")
    require_text(target_cpp, "linux_configured_gpu_status_for_record(",
                 "a malformed config.ini GPU record starts MALFORMED and stops writes")
    require_text(target_cpp,
                 "if (linux_configured_gpu_request_target(gpu, true, target)) return true;",
                 "a write stops when config.ini's GPU did not resolve")
    # A failed resolution must stop the write: sending the stale record lets
    # the daemon follow it (it resolves request targets without the role), and
    # dropping the target lets an untargeted write reach a lone adapter.
    forbid_text(main_cpp, "clientTarget()",
                "no CLI request names config.ini's GPU without the write gate")
    for verb in ("linux_daemon_apply(writeTarget,",
                 "linux_daemon_reset(writeTarget,",
                 "linux_daemon_resolve_write_target(bindTarget,",
                 "linux_gpu_target_for_read(configPath, &gpuSelection)"):
        require_text(main_cpp, verb,
                     "every CLI request naming config.ini's GPU resolves it first")
    tui_cpp = _p(ctx, "linux_tui.cpp")
    refresh_cpp = _p(ctx, "linux_tui_refresh.cpp")
    mutation_cpp = _p(ctx, "linux_tui_mutation_actions.cpp")
    forbid_text(tui_cpp, "state->targetGpu = *initialTarget",
                "the TUI never adopts the stored record as its target")
    require_text(refresh_cpp,
                 "if (!requestedTarget) tui_adopt_configured_gpu(state, userRequested);",
                 "the TUI resolves and switches to its selected GPU after each "
                 "answered untargeted refresh, never inside its own switch")
    require_text(refresh_cpp,
                 "error, sizeof(error), userRequested)",
                 "an explicit TUI Refresh requests an unavailable-backend retry")
    require_text(
        _p(ctx, "linux_daemon_client_verbs.cpp"),
        "service_request_flags_for_command(\n        req.command, forceBackendRetry)",
        "state-read backend retry uses the existing interactive request flag")
    require_text(
        _p(ctx, "linux_daemon.cpp"),
        "daemon_retry_backend_for_read(ctl,\n"
        "                    (req->flags & SERVICE_REQUEST_FLAG_INTERACTIVE) != 0);",
        "an untargeted state read initializes or retries backend discovery")
    # A hold must stay recoverable from the TUI: the selector steps from the
    # selected GPU, so the GPU the daemon keeps for its active settings can be
    # selected and Reset.  A switch the daemon answered with a refusal is not
    # asked again every tick, and a refusal is never reported as "busy".
    actions_cpp = _p(ctx, "linux_tui_actions.cpp")
    transport_cpp = _p(ctx, "linux_daemon_transport.cpp")
    require_text(refresh_cpp, "linux_tui_selector_origin(&state->configuredGpu,",
                 "the TUI GPU selector steps from the selected GPU")
    require_text(actions_cpp, "tui_select_gpu_step(state, action.value);",
                 "the GPU-name click runs the tested selector")
    require_text(refresh_cpp, "linux_tui_switch_refusal(&target, &state->service)",
                 "an answered switch refusal is recorded with the state it was refused in")
    ctx.require_order_in_operation(
        refresh_cpp, "bool tui_select_gpu_step(",
        "state->configuredGpu.target = chosen;", "tui_switch_to_configured_gpu(state, true)",
        "the explicit choice advances before the daemon may refuse its switch")
    require_text(refresh_cpp,
                 "Daemon refused the request; showing the last state it published",
                 "an answered refusal is not reported as a busy daemon")
    require_text(transport_cpp, "if (outcome) outcome->answered = true;",
                 "the transport reports a complete answer separately from success")
    # The TUI sends the GPU it shows.  A resolved or explicit selection that
    # is not shown yet (`--gpu`, a switch refused for active settings or
    # failed as busy) must not let a write reach the shown GPU.
    require_text(refresh_cpp, "linux_tui_shown_gpu_write(",
                 "TUI writes require the selected GPU to be the one shown")
    forbid_text(refresh_cpp,
                "if (linux_configured_gpu_request_target(&state->configuredGpu, true,",
                "the TUI write gate must not accept a selection that is not shown")
    for action in ("Apply", "Reset"):
        require_text(mutation_cpp, f'tui_configured_gpu_allows_write(state, "{action}")',
                     "TUI writes stop while config.ini's GPU is unresolved")
    require_text(_p(ctx, "linux_tui_startup_actions.cpp"),
                 'tui_configured_gpu_allows_write(state, "Startup profile bind")',
                 "TUI startup binding stops while config.ini's GPU is unresolved")
    require_text(startup_h, "re-bound from %04x:%02x:%02x.%u",
                 "a startup-profile record follows a renumbered GPU after it "
                 "booted on it")


def check_profile_interchange_and_curve_correction(ctx, require_text, forbid_text):
    """Cross-platform profile interchangeability and Linux curve convergence."""
    mutation_cpp = _p(ctx, "linux_backend_mutation.cpp")
    main_cpp = _p(ctx, "linux_main.cpp")
    tui_mut_cpp = _p(ctx, "linux_tui_mutation_actions.cpp")
    cli_load_h = _p(ctx, "linux_cli_profile_load.h")
    require_text(mutation_cpp, "linux_apply_correct_curve_write(",
                 "Linux curve apply runs bounded post-write correction on verification miss")
    require_text(mutation_cpp, "linux_apply_needs_vf_baseline_reset(",
                 "Linux scoped VF replacement over a shaped curve resets the VF baseline first")
    require_text(mutation_cpp, "if (vfBaselineReset) ceiling.scopedCurveTransition = true;",
                 "Linux VF baseline reset arms the transition clock ceiling before zeroing VF")
    require_text(mutation_cpp, "memcpy(baselineMask, context->plannedBuild.pointMask, sizeof(baselineMask));",
                 "Linux scoped VF preparation uses the transaction write set")
    ctx.require_order_in_operation(
        mutation_cpp, "case LINUX_MUTATION_CURVE:",
        "memcpy(baselineMask, context->plannedBuild.pointMask, sizeof(baselineMask));",
        "linux_apply_reset_baseline_vf_curve(g, baselineMask)",
        "the Linux VF baseline reset gets that write set")
    require_text(_p(ctx, "linux_backend_apply_context.h"),
                 "linux_vf_baseline_reset_mask(g->curve, writeMask, vfResetMask, g->vfMask)",
                 "Linux VF baseline reset intersects the editable vfMask")
    require_text(_p(ctx, "linux_backend_reset.h"),
                 "linux_vf_baseline_reset_mask(g->curve, nullptr, mask, g->vfMask)",
                 "Linux full Reset intersects the editable vfMask")
    reset_h = _p(ctx, "linux_backend_reset.h")
    ctx.require_order_in_operation(
        reset_h, "LinuxMutationResult linux_backend_reset(",
        "linux_reset_capture_rollback_ceiling(g, ceiling, previous);",
        "mutation = linux_execute_transaction(",
        "Linux Reset captures its pre-write rollback ceiling")
    require_text(_p(ctx, "linux_backend_rollback.h"),
                 "linux_vf_rollback_masks(g->curve, g->vfMask,",
                 "Linux VF rollback intersects the editable vfMask and preserves placeholder tolerance")
    require_text(mutation_cpp,
                 "linux_apply_prepare_scoped_vf_before_scalar(context)",
                 "scoped VF baseline reset runs post-reset modeled review before raising a named scalar")
    require_text(mutation_cpp,
                 "if (context->vfBaselineResetAttempted) phases |= LINUX_MUTATION_CURVE;",
                 "rollback restores the VF table if a pre-scalar scoped VF baseline reset ran")
    require_text(main_cpp, "desired_prepare_replacement_request(&desired);",
                 "Linux CLI --apply-config prepares profile replacement like Windows")
    require_text(tui_mut_cpp, "linux_tui_prepare_apply_request(",
                 "Linux TUI Apply prepares loaded-profile and curve-edit replacements")
    require_text(main_cpp, "linux_load_default_or_selected_profile_with_daemon_fallback(",
                 "Linux CLI resolves voltage-bound profile slots against the live daemon GPU")
    require_text(cli_load_h, "linux_cli_resolve_profile_target(",
                 "Linux CLI profile loader resolves the GPU target lazily only when live topology is needed")
    require_text(cli_load_h, "linux_gpu_target_for_write(configPath, gpuSelection,",
                 "write-mode Linux CLI voltage-bound loading enforces the write target gate before querying")
    require_text(cli_load_h, "load_profile_from_config_path_for_destination(",
                 "Linux daemon-fallback loader maps voltage-bound slots via live topology")
    require_text(_p(ctx, "linux_tui_startup_actions.cpp"), "load_profile_from_config_path_for_destination(",
                 "Linux TUI startup policy bind resolves voltage-bound slots via live snapshot")
    require_text(_p(ctx, "linux_port_profiles.cpp"),
                 'addInt("lock_tracks_anchor", desired->hasLock && desired->lockTracksAnchor ? 1 : 0);',
                 "Linux save only sets lock_tracks_anchor=1 when a lock is present")
    forbid_text(_p(ctx, "linux_backend_capture.h"),
                "c.memoryClockReader = hardware_capture_memory_clock;",
                "Linux capture keeps the NVML memory getter because Linux max-clock includes the offset")
    require_text(_p(ctx, "profile_editor_transfer.h"),
                 "profile_editor_detect_legacy_ini_format(",
                 "Profile transfer probe auto-detects legacy Linux vs Windows config.ini")


# Per-GPU daemon state (linux_gpu_controller.h). Process-wide statics such as
# the driver context, g_lock or the fan wake signal stay legitimate.
_PER_GPU_TYPES = ("LinuxGpuController", "LinuxGpuState", "DesiredSettings", "GpuAdapterInfo",
                  "LinuxGpuUuid", "LinuxDaemonStartupRecord", "LinuxAutoRestoreGuard",
                  "ServiceAutoApplyFailure", "ServiceOperationTracker",
                  "LinuxFanOwnershipMarker", "ServiceFanFault")
_RETIRED_DAEMON_GLOBALS = ("g_fanWakeGeneration", "g_gpu", "g_gpuReady", "g_backendReadInitAttempted", "g_daemonGpuGeneration", "g_activeDesired", "g_hasActiveDesired", "g_activeTarget", "g_activeTargetUuid", "g_activeTargetRole", "g_stateUncertain", "g_operationTracker", "g_startupPolicy", "g_autoRestoreGuard", "g_autoApplyFailure", "g_fanOwnershipMarkerCommitted", "g_fanOwnershipHandbackPending", "g_fanOwnershipHandbackDeferred", "g_fanOwnershipRecord", "g_fanFailureCount", "g_daemonFanFault")


# The daemon's process-wide file-scope statics. Anything else at file scope is
# a candidate implicit current GPU and must live in LinuxGpuController.
_DAEMON_PROCESS_STATICS = frozenset((
    "g_driver", "g_lock", "g_crashBreadcrumbInstalled", "g_crashLogFd", "g_running",
    "g_fanWakeMutex", "g_fanWakeCondition", "g_shutdownPipe", "g_daemonServiceInstanceId",
    "g_daemonStateRevision", "g_daemonFanFaultSerial", "g_notifyAddress",
    "g_notifyAddressLength", "g_notifyResolved", "g_watchdogIntervalMs",
    "g_watchdogPingFailed", "g_daemonAdmissionTable"))


_NOT_A_VARIABLE = re.compile(
    r"(?:return|typedef|using|struct|class|enum|union|namespace|template|friend|"
    r"static_assert|extern|case|default|public|private|protected|goto|delete|else)\b")


def _file_scope_static_names(text):
    """Names of file-scope (column 0) mutable variables, static or not."""
    names = []
    for line in text.splitlines():
        # Immutable constants (static or not) are not daemon state.
        if re.match(r"(?:static\s+)?(?:inline|constexpr|const)\b", line) or not re.match(r"[A-Za-z_]", line):
            continue
        if not line.startswith("static") and (_NOT_A_VARIABLE.match(line) or not line.rstrip().endswith(";")):
            continue
        head = re.split(r"[=;{]", line, maxsplit=1)[0]
        if "(" in head:
            continue  # a function
        found = re.findall(r"([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*$", head)
        if found:
            names.append(found[-1])
    return names


_CPP_COMMENT_OR_STRING = re.compile(
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*', re.S)


def _strip_cpp_comments(text):
    """Strip C/C++ comments while preserving string/char literals and newlines."""
    return _CPP_COMMENT_OR_STRING.sub(
        lambda m: m.group(0) if m.group(0)[0] in ('"', "'")
        else ("\n" * m.group(0).count("\n") or " "),
        text)


def check_gpu_controller(ctx, require_text, forbid_text, require_order):
    """The daemon has no implicit current GPU: per-GPU state lives in one
    LinuxGpuController owned by daemon_run_owned() and passed explicitly
    (`LinuxGpuController& ctl`) to everything that reads or changes it.
    A file-scope copy, a retired global name or thread_local indirection
    would compile and silently act on whichever GPU it last described."""
    # Values, pointers and references alike: a cached `LinuxGpuState*` is the
    # same implicit current GPU as a copy.
    # Function-local statics of a per-GPU type are the same implicit GPU; ONLY
    # the one `static LinuxGpuController controller;` (or `= {}`) instance in
    # daemon_run_owned() is allowed and counted separately.
    controller_instance = re.compile(
        r"^[ \t]+static\s+LinuxGpuController\s+controller(?:\s*=\s*\{\s*\})?\s*;", re.M)
    local_static = re.compile(
        r"^[ \t]+static\s+(?:volatile\s+)?(?:const\s+)?(%s)\b[\s*&]*(?:const\s+)?[A-Za-z_]\w*\s*[=;\[{]" % "|".join(_PER_GPU_TYPES),
        re.M)
    file_scope = re.compile(
        r"^(?:static\s+)?(?:volatile\s+)?(?:const\s+)?(%s)\b[\s*&]*(?:const\s+)?[A-Za-z_]\w*\s*[=;\[{]" % "|".join(_PER_GPU_TYPES),
        re.M)
    retired = re.compile(r"\b(%s)\b" % "|".join(_RETIRED_DAEMON_GLOBALS))
    instances = 0
    for name in _linux_amalgamation(ctx, "linux_daemon.cpp"):
        with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        code = _strip_cpp_comments(text)
        code_without_owner = controller_instance.sub("", code) if name == "linux_daemon.cpp" else code
        found = file_scope.search(code) or local_static.search(code_without_owner) or retired.search(code)
        unlisted = [n for n in _file_scope_static_names(code) if n not in _DAEMON_PROCESS_STATICS]
        if unlisted:
            print("Regression source check FAILED (must be absent): "
                  f"{name} adds file-scope daemon state {unlisted[0]}; per-GPU state "
                  "belongs in LinuxGpuController, process-wide state in _DAEMON_PROCESS_STATICS")
            sys.exit(1)
        # A namespace (named or anonymous) would hide state from the column-0
        # checks; these files use none. Comments may mention the word.
        if not found:
            found = re.search(r"\bnamespace\b", code) or re.search(r"\bthread_local\b", code)
        if found:
            print("Regression source check FAILED (must be absent): "
                  f"{name} keeps per-GPU daemon state outside the explicit "
                  f"LinuxGpuController ({found.group(0)})")
            sys.exit(1)
        instances += len(controller_instance.findall(code))
    if instances != 1:
        print("Regression source check FAILED: the daemon must own exactly one "
              f"LinuxGpuController instance (found {instances})")
        sys.exit(1)
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    with open(daemon_cpp, "r", encoding="utf-8", errors="replace") as handle:
        daemon_code = _strip_cpp_comments(handle.read())
    owner_fn = daemon_code.find("static int daemon_run_owned(const char* configPath)")
    inst_match = controller_instance.search(daemon_code, owner_fn) if owner_fn >= 0 else None
    ctl_ref = daemon_code.find("LinuxGpuController& ctl = controller;", inst_match.end()) if inst_match else -1
    if owner_fn < 0 or not inst_match or ctl_ref < 0:
        print("Regression source check FAILED: daemon_run_owned() must own the single "
              "static LinuxGpuController controller and bind LinuxGpuController& ctl = controller;")
        sys.exit(1)
    require_order(daemon_cpp, "LinuxGpuController& ctl = controller;",
                  "pl_thread_start(&fanThread, fan_reassert_thread, &ctl);",
                  "the fan worker receives the controller explicitly")
    require_text(_p(ctx, "linux_fan_runtime.h"),
                 "LinuxGpuController& ctl = *static_cast<LinuxGpuController*>(arg);",
                 "the fan worker uses only the controller it was started with")


def check_boot_end_record(ctx, require_text, forbid_text, require_order):
    """F-LNX-BOOTEND: a boot that ended with settings applied pauses the next
    boot's automatic restore.

    The per-boot crash-loop guard reset its attempt counter at every new
    boot_id, so a setting that panicked or hung the machine soon after the
    start-time replay was written again at every boot.  A graceful Linux stop
    keeps the clocks, so the evidence is an explicit record of the BOOT: APPLIED
    before any write that may leave settings applied, SHUTDOWN when
    greencurve-boot-end.service stops on the way down, RELEASED after a Reset.
    These checks pin each hook to its place, that the daemon's own stop records
    nothing, and that every install path ships and orders the shutdown unit."""
    policy_h = _p(ctx, "linux_boot_end_policy.h")
    runtime_h = _p(ctx, "linux_boot_end_runtime.h")
    store_cpp = _p(ctx, "linux_daemon_boot_end_store.cpp")
    state_cpp = _p(ctx, "linux_daemon_state.cpp")
    daemon_cpp = _p(ctx, "linux_daemon.cpp")
    restore_h = _p(ctx, "linux_auto_restore_runtime.h")
    install_cpp = _p(ctx, "linux_service_install.cpp")
    lifecycle_h = _p(ctx, "linux_daemon_lifecycle.h")

    # --- the pure rule -------------------------------------------------------
    ctx.require_order_in_operation(policy_h, "static inline LinuxBootEndStartPlan linux_boot_end_start_plan(",
        "plan.verdict = LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE;", "plan.pauseAutoRestore = true;",
        "an unreadable boot-end record fails closed to a pause")
    ctx.require_order_in_operation(policy_h, "static inline LinuxBootEndStartPlan linux_boot_end_start_plan(",
        "if (record->state != LINUX_BOOT_END_APPLIED) {", "LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN",
        "only an APPLIED record of another boot pauses; an orderly stop never does")
    shutdown_plan = "static inline LinuxBootEndShutdownOutcome linux_boot_end_plan_shutdown("
    ctx.require_order_in_operation(policy_h, shutdown_plan,
        "if (!linux_boot_end_same_boot(record->bootId, currentBootId))",
        "linux_boot_end_record_initialize(out, currentBootId, LINUX_BOOT_END_SHUTDOWN,",
        "the shutdown marks only this boot's record, never another boot's evidence")
    ctx.require_order_in_operation(policy_h, shutdown_plan,
        "if (record->state != LINUX_BOOT_END_APPLIED) return LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED;",
        "return LINUX_BOOT_END_SHUTDOWN_RECORDED;",
        "only an APPLIED record becomes SHUTDOWN")
    start_plan = "static inline LinuxBootEndStartPlan linux_boot_end_start_plan("
    ctx.require_order_in_operation(policy_h, start_plan,
        "if (history && history->guardShowsUncleanBoot) {", "plan.pauseAutoRestore = true;",
        "an absent record still pauses on an older build's unclean-boot evidence")
    ctx.require_text_in_operation(policy_h, start_plan,
        "plan.armNow = history && history->activeSettingsRecorded;",
        "an absent record arms when settings may already be applied")
    ctx.require_text_in_operation(policy_h, start_plan,
        "plan.armNow = record->state == LINUX_BOOT_END_SHUTDOWN;",
        "a same-boot SHUTDOWN (the unit stopped mid-boot) re-arms the record")
    ctx.require_order_in_operation(_p(ctx, "linux_auto_restore_runtime.h"),
        "static void load_auto_restore_guard_at_boot(",
        "linux_boot_end_guard_shows_unclean_boot(&ctl.autoRestoreGuard, bootId);",
        "linux_auto_restore_guard_adopt_boot(&ctl.autoRestoreGuard,",
        "the older build's guard evidence is read before the adopt resets it")
    ctx.require_order_in_operation(_p(ctx, "linux_auto_restore_runtime.h"),
        "static void load_auto_restore_guard_at_boot(",
        "gc_strlcpy(ctl.bootEndGuardBootId, sizeof(ctl.bootEndGuardBootId), ctl.autoRestoreGuard.bootId);",
        "linux_auto_restore_guard_adopt_boot(&ctl.autoRestoreGuard,",
        "the boot the guard named is captured before the adopt replaces it")
    ctx.require_text_in_operation(policy_h, start_plan,
        "linux_boot_end_record_superseded(record, history ? history->guardBootId : nullptr)",
        "a record an older build ran past is judged like an absent one")
    for needle, label in (
            ("record->state == LINUX_BOOT_END_APPLIED && record->bootId[0]", "a record of an unknown boot"),
            ("guardBootId && guardBootId[0]", "a guard that names no boot"),
            ("!linux_boot_end_same_boot(record->bootId, guardBootId)", "the recorded boot's own guard"),
            ("!linux_boot_end_same_boot(record->guardBootId, guardBootId)", "the guard the recording daemon found")):
        ctx.require_text_in_operation(policy_h, "static inline bool linux_boot_end_record_superseded(",
            needle, f"{label} never proves that an older build ran since")
    ctx.require_text_in_operation(policy_h, "static inline gc_u32 linux_boot_end_pause_lockout_reason(",
        "return SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED;",
        "the pause latches the lockout Windows latches for the same event")
    forbid_text(_p(ctx, "linux_auto_restore_policy.h"), "an automatic write failed at the hardware",
                "the lockout name stays true for a pause that wrote nothing")

    # --- the store -----------------------------------------------------------
    require_text(state_cpp, '#include "linux_daemon_boot_end_store.cpp"',
                 "the boot-end record uses the daemon state file's private helpers")
    forbid_text(os.path.join(ctx.SCRIPT_DIR, "build.py"), '"linux_daemon_boot_end_store.cpp"',
                "the boot-end store shard is never compiled on its own")
    require_text(store_cpp, 'store_record_atomic(path, record, sizeof(*record), "boot-end record",',
                 "the boot-end record uses the shared atomic root-owned store")
    for needle, label in (
            ("O_RDONLY | O_CLOEXEC | O_NOFOLLOW", "the boot-end reader refuses links"),
            ("status.st_uid == 0 && status.st_nlink == 1", "the boot-end reader trusts only root's single-link file"),
            ("(status.st_mode & 0077) == 0", "the boot-end reader refuses group/world access"),
            ("status.st_size == (off_t)sizeof(loaded)", "the boot-end reader refuses any other size"),
            ("linux_boot_end_record_valid(&loaded)", "the boot-end reader validates before trusting")):
        ctx.require_text_in_operation(store_cpp, "int linux_boot_end_record_load(", needle, label)
    require_text(_p(ctx, "linux_gpu_controller.h"), "LinuxBootEndTracker bootEnd = {};",
                 "the boot-end tracker lives in the controller, not in a global")

    # --- the start check -----------------------------------------------------
    run_owned = "static void daemon_load_state_at_start(LinuxGpuController& ctl)"
    ctx.require_order_in_operation(daemon_cpp, run_owned,
        "load_auto_restore_guard_at_boot(ctl);", "daemon_boot_end_check_at_start(ctl);",
        "the start check runs after the guard it latches is loaded")
    ctx.require_order_in_operation(daemon_cpp, run_owned,
        "daemon_boot_end_check_at_start(ctl);", "daemon_apply_boot_policy(ctl);",
        "the start check runs before the startup policy can write")
    ctx.require_order_in_operation(runtime_h, "static void daemon_boot_end_check_at_start(",
        "linux_daemon_guard_store(GC_DAEMON_GUARD_FILE,", "if (!latched) {",
        "the pause persists its lockout and checks the store")
    ctx.require_order_in_operation(runtime_h, "static void daemon_boot_end_check_at_start(",
        "if (!latched) {", "linux_boot_end_plan_release(&ctl.bootEnd, &released)",
        "the previous boot's record is consumed only after the lockout is durable")
    ctx.require_order_in_operation(runtime_h, "static void daemon_boot_end_check_at_start(",
        "linux_boot_end_plan_arm(&ctl.bootEnd, &plan, &armed)", "if (!plan.pauseAutoRestore) return;",
        "the start arms the record before anything after it can write")

    # --- the pre-write hook --------------------------------------------------
    ctx.require_order_in_operation(daemon_cpp, "case SERVICE_CMD_APPLY:",
        'daemon_boot_end_note_write(ctl, "explicit apply"', "store_daemon_record(ctl, LINUX_DAEMON_RECORD_PREPARED",
        "an explicit Apply records the applied boot before its PREPARED journal")
    ctx.require_order_in_operation(daemon_cpp, "case SERVICE_CMD_APPLY:",
        'daemon_boot_end_note_write(ctl, "explicit apply"', "linux_backend_apply(",
        "an explicit Apply records the applied boot before the hardware write")
    auto_write = "static LinuxAutoRestoreOutcome daemon_automatic_restore_write("
    ctx.require_order_in_operation(restore_h, auto_write,
        "daemon_boot_end_note_write(ctl, linux_auto_restore_trigger_name(trigger),",
        "outcome.attempted = true;",
        "every automatic restore records the applied boot before the hardware write")
    # Structural: every hardware apply the daemon issues has its own hook, so a
    # new apply path cannot skip the record by being new.
    applies = hooks = 0
    for name in _linux_amalgamation(ctx, "linux_daemon.cpp"):
        if name.startswith("linux_backend"):
            continue  # the backend declares and implements it; callers live in the daemon
        with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
            code = _strip_cpp_comments(handle.read())
        applies += code.count("linux_backend_apply(")
        hooks += len(re.findall(r"!daemon_boot_end_note_write\(ctl,", code))
    if applies == 0 or applies != hooks:
        print("Regression source check FAILED: every daemon linux_backend_apply() needs "
              f"a boot-end pre-write hook (applies={applies} hooks={hooks})")
        sys.exit(1)
    require_order(daemon_cpp, '#include "linux_boot_end_runtime.h"', '#include "linux_auto_restore_runtime.h"',
                  "the boot-end hooks are declared before the unattended-write path")

    # --- release, and the end of the boot -----------------------------------
    ctx.require_order_in_operation(daemon_cpp, "case SERVICE_CMD_RESET:",
        "if (committed) {", 'daemon_boot_end_note_release(ctl, "reset committed");',
        "only a committed Reset releases the boot-end record")
    # The daemon's graceful stop keeps the clocks, so it must not say the boot
    # ended well: only the shutdown unit's stop does, through the one verb call
    # in linux_boot_end_shutdown_main().
    marks = 0
    for name in _linux_amalgamation(ctx, "linux_daemon.cpp"):
        if name in ("linux_boot_end_policy.h", "linux_daemon_state.h"):
            continue  # the rule itself and the verb's declaration
        with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
            code = _strip_cpp_comments(handle.read())
        marks += sum(code.count(needle) for needle in (
            "linux_boot_end_mark_shutdown(", "linux_boot_end_plan_shutdown(",
            "LINUX_BOOT_END_SHUTDOWN)", "daemon_boot_end_note_clean_stop"))
    if marks != 1:
        print("Regression source check FAILED: the daemon records the end of the boot only "
              f"through linux_boot_end_shutdown_main() (found {marks} marks)")
        sys.exit(1)
    ctx.require_text_in_operation(daemon_cpp, "int linux_boot_end_shutdown_main()",
        "linux_boot_end_mark_shutdown(", "the one end-of-boot mark is the shutdown verb's")
    store = "LinuxBootEndShutdownOutcome linux_boot_end_mark_shutdown("
    ctx.require_order_in_operation(store_cpp, store,
        "linux_daemon_lock_instance(statePath,", "linux_boot_end_record_load(recordPath,",
        "the shutdown verb judges the record only under the daemon instance lock")
    ctx.require_text_in_operation(store_cpp, store, "const bool busy = errno == EWOULDBLOCK;",
        "a running daemon is told apart from a failed lock")
    ctx.require_text_in_operation(state_cpp, "int linux_daemon_lock_instance(",
        "errno = lockError;", "the instance lock reports why it was refused")
    ctx.require_text_in_operation(daemon_cpp, "int linux_boot_end_shutdown_main()",
        "geteuid() != 0", "the shutdown verb is root-only")
    require_text(_p(ctx, "linux_cli_options.cpp"), '"--boot-end-shutdown"',
                 "the shutdown verb is reachable from the CLI")
    require_text(_p(ctx, "linux_main.cpp"), "if (opts.bootEndShutdown) return linux_boot_end_shutdown_main();",
                 "the CLI dispatches the shutdown verb")

    # --- the shutdown unit, on every install path ----------------------------
    arch_dir = os.path.join(ctx.SCRIPT_DIR, "packaging", "arch")
    arch_unit = os.path.join(arch_dir, "greencurve-boot-end.service")
    stage = "static bool stage_boot_end_unit("
    for needle, label in (
            ("DefaultDependencies=no", "stops after the regular services"),
            ("RequiresMountsFor=", "the state directory is still mounted when it stops"),
            ("After=local-fs.target", "stops before the local filesystems unmount"),
            ("Before=sysinit.target shutdown.target", "orders before sysinit and shutdown"),
            ("Conflicts=shutdown.target", "every reboot, poweroff, halt and kexec stops it"),
            ("IgnoreOnIsolate=yes", "a rescue or emergency isolate is not the end of the boot"),
            ("Type=oneshot", "has no process to fail"),
            ("RemainAfterExit=yes", "stays active until the boot ends"),
            ("--boot-end-shutdown", "its stop runs the shutdown verb")):
        ctx.require_text_in_operation(install_cpp, stage, needle, f"generated boot-end unit {label}")
        require_text(arch_unit, needle, f"packaged boot-end unit {label}")
    for needle in ("ExecStart=", "[Install]", "WantedBy=", "Restart="):
        ctx.forbid_text_in_operation(install_cpp, stage, needle,
            f"the generated boot-end unit is static and cannot fail to start ({needle})")
        forbid_text(arch_unit, needle,
                    f"the packaged boot-end unit is static and cannot fail to start ({needle})")
    ctx.require_text_in_operation(install_cpp, stage, "GC_LINUX_SERVICE_SANDBOX",
        "the generated boot-end unit uses the shared sandbox")
    daemon_unit = os.path.join(arch_dir, "greencurve.service")
    for needle in ("Requires=greencurve-boot-end.service", "After=greencurve-boot-end.service"):
        require_text(daemon_unit, needle, f"the packaged daemon unit pulls in and stops before the boot-end unit ({needle})")
    for needle in ('"Requires=" GC_BOOT_END_UNIT_NAME', '"After=" GC_BOOT_END_UNIT_NAME'):
        ctx.require_text_in_operation(install_cpp, "static bool stage_daemon_unit(", needle,
            f"the generated daemon unit pulls in and stops before the boot-end unit ({needle})")
    require_text(install_cpp, "!stage_boot_end_unit(bootEnd, err, errSize)",
                 "--service-install writes the boot-end unit")
    require_text(install_cpp, "root_owned_nonwritable_path(GC_BOOT_END_UNIT_PATH, false, err, errSize)",
                 "--service-install verifies the published boot-end unit")
    ctx.require_order_in_operation(install_cpp, "int linux_service_remove(",
        '(char*)"greencurve.service", nullptr};', "(char*)GC_BOOT_END_UNIT_NAME, nullptr};",
        "--service-remove stops the boot-end unit after the daemon")
    install = "int linux_service_install("
    ctx.require_order_in_operation(install_cpp, install,
        "bootEnd.had_previous();", "file->publish()",
        "whether the previous build had the boot-end unit is read before it is replaced")
    ctx.require_order_in_operation(install_cpp, install,
        'service_install_unit_command("stop", "greencurve.service")',
        'service_install_unit_command("stop", GC_BOOT_END_UNIT_NAME)',
        "a rollback stops the boot-end unit after the daemon")
    ctx.require_order_in_operation(install_cpp, install,
        "linux_boot_end_record_remove(GC_DAEMON_BOOT_END_FILE,",
        "const bool filesRestored = service_install_restore_files(",
        "a rollback to a build without the boot-end record removes it before restoring that build")
    require_text(install_cpp, "unlink(GC_BOOT_END_UNIT_PATH);",
                 "--service-remove removes the boot-end unit")
    require_order(os.path.join(arch_dir, "greencurve.install"),
                  "systemctl stop greencurve.service", "systemctl stop greencurve-boot-end.service",
                  "package removal stops the boot-end unit after the daemon")
    for name in ("PKGBUILD", "PKGBUILD.bin"):
        require_text(os.path.join(arch_dir, name),
                     '"$pkgdir/usr/lib/systemd/system/greencurve-boot-end.service"',
                     f"{name} installs the boot-end unit")
    require_text(os.path.join(ctx.SCRIPT_DIR, "tools", "linux_payload.py"),
                 '"usr/lib/systemd/system/greencurve-boot-end.service"',
                 "the deb and rpm payloads ship the boot-end unit")
    for script in ("linux_package_container_inner.sh", "linux_package_install_check.sh"):
        require_text(os.path.join(ctx.SCRIPT_DIR, "tools", script), "greencurve-boot-end.service",
                     f"{script} checks the boot-end unit is installed")


def check_all(ctx, require_text, forbid_text, require_order):
    check_tui_layout(ctx, require_text, forbid_text, require_order)
    check_tui_graph_axes(ctx, require_text, forbid_text)
    check_tui_field_selection(ctx, require_text, forbid_text)
    check_tui_exit(ctx, require_text, forbid_text)
    check_scroll_and_reveal(ctx, require_text, forbid_text)
    check_client_diagnostics(ctx, require_text, forbid_text)
    check_daemon_deadlines(ctx, require_text, forbid_text, require_order)
    check_terminal_relaunch(ctx, require_text, forbid_text)
    check_debug_log(ctx, require_text, forbid_text)
    check_crash_report(ctx, require_text, forbid_text, require_order)
    check_ini_limits(ctx)
    check_startup_policy(ctx, require_text, forbid_text)
    check_mem_offset_migration(ctx, require_text, forbid_text, require_order)
    check_auto_restore(ctx, require_text, forbid_text, require_order)
    check_boot_end_record(ctx, require_text, forbid_text, require_order)
    check_release_packaging(ctx, require_text, forbid_text)
    check_gpu_location(ctx, require_text, forbid_text, require_order)
    check_gpu_controller(ctx, require_text, forbid_text, require_order)
    check_profile_interchange_and_curve_correction(ctx, require_text, forbid_text)
