// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// How service_main is woken, and what it then does.
//
// Two events, because they promise different things:
//
//   shutdown  manual-reset and never reset. The lifecycle worker and the pipe
//             workers exit on it, so it may be set only when nothing can call
//             the stop off any more: an SCM stop, or service_main ending.
//   mainWake  auto-reset. Asks service_main to look at its flags. A controlled
//             restart raises only this one, because an explicit Apply or Reset
//             may still supersede it and needs every worker alive afterwards.
#pragma once

#include <windows.h>

// True when service_main has to look at its flags, false after a quiet tick.
static inline bool service_main_wait(HANDLE shutdown, HANDLE mainWake, DWORD tickMs) {
    const HANDLE waits[2] = {shutdown, mainWake};
    const DWORD result = WaitForMultipleObjects(2, waits, FALSE, tickMs);
    return result == WAIT_OBJECT_0 || result == WAIT_OBJECT_0 + 1;
}

enum ServiceStopDecision {
    SERVICE_STOP_RESUME = 0,  // the restart was superseded; keep serving
    SERVICE_STOP_RESTART,     // hand over to the validated helper
    SERVICE_STOP_SHUTDOWN,    // ordinary stop, no automatic replay
};

// Decided once, with the runtime lock held: an explicit Apply/Reset withdraws a
// restart under that lock, so an answer taken before acquiring it may be stale.
// An SCM stop outranks a restart, and so does a dead lifecycle worker, which
// has already latched automatic restoration off.
static inline ServiceStopDecision service_stop_decide(bool lifecycleWorkerFailed,
                                                      bool externalStop,
                                                      bool restartRequested) {
    if (lifecycleWorkerFailed || externalStop) return SERVICE_STOP_SHUTDOWN;
    return restartRequested ? SERVICE_STOP_RESTART : SERVICE_STOP_RESUME;
}

static inline const char* service_stop_decision_name(ServiceStopDecision decision) {
    switch (decision) {
        case SERVICE_STOP_RESUME: return "resume";
        case SERVICE_STOP_RESTART: return "controlled restart";
        case SERVICE_STOP_SHUTDOWN: return "shutdown";
    }
    return "unknown";
}
