# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Source gates for how the Windows service stops and restarts itself.

The primitives have executing tests (tests/service_restart_coordination_tests.cpp,
tests/windows_pipe_listener_cases.h). What those cannot see is which event the
service raises where: a restart that goes back to setting the stop event compiles,
passes them all, and ends the lifecycle worker of a service that keeps running.
"""
import os


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


def check_all(ctx, require_text, forbid_text):
    main_cpp = _p(ctx, "main.cpp")
    host_cpp = _p(ctx, "main_service_host.cpp")
    identity_cpp = _p(ctx, "main_service_runtime_identity.cpp")
    restart_cpp = _p(ctx, "main_service_controlled_restart.cpp")
    recovery_cpp = _p(ctx, "main_service_recovery.cpp")

    # A restart request, and a worker that found the runtime lock poisoned, wake
    # the main thread; neither may commit the stop for it.
    forbid_text(main_cpp, "SetEvent(g_serviceStopEvent)",
                "a restart request never raises the irreversible stop event")
    require_text(main_cpp, "SetEvent(g_serviceMainWakeEvent);",
                 "a restart request wakes the main thread")
    forbid_text(identity_cpp, "SetEvent(g_serviceStopEvent)",
                "a poisoned acquisition wakes the main thread instead of stopping workers")
    for path in (main_cpp, host_cpp, identity_cpp, restart_cpp, recovery_cpp):
        forbid_text(path, "ResetEvent(g_serviceStopEvent)",
                    "the stop event is never taken back: workers have already exited on it")

    # The verdict is taken under the lock that a superseding Apply/Reset holds,
    # and only a committed one turns clients away for good.
    service_main = "static void WINAPI service_main("
    ctx.require_order_in_operation(host_cpp, service_main,
        "lock_service_runtime();\n    const ServiceStopDecision stopDecision = "
        "service_decide_stop_locked(lifecycleWorkerFailed);",
        "if (stopDecision == SERVICE_STOP_RESUME) {",
        "the stop decision is taken with the runtime lock held, before anything stops")
    require_text(host_cpp, "service_main_wait(g_serviceStopEvent, g_serviceMainWakeEvent,",
                 "service_main waits for either signal")

    # One owner for the helper preparation; recovery waits for it through the
    # same lock that hands it over.
    ctx.require_order_in_operation(restart_cpp,
        "static bool service_prepare_controlled_restart(",
        "service_restart_preparation_begin(&g_serviceRestartPreparation, busyWaitMs)",
        "service_launch_controlled_restart_helper(",
        "the preparation is claimed before a helper is launched")
    ctx.require_text_in_operation(restart_cpp,
        "[[noreturn]] static void service_emergency_restart_from_poisoned_runtime(",
        "SERVICE_CONTROLLED_HELPER_READY_TIMEOUT_MS + 1000",
        "emergency recovery waits for a preparation in flight instead of failing beside it")
    for path in (restart_cpp, recovery_cpp, host_cpp, main_cpp):
        forbid_text(path, "InterlockedExchange(&g_serviceRestartPreparing",
                    "only the preparation's owner ends it (service_restart_preparation.h)")
