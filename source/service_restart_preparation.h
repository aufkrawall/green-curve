// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Who is preparing the controlled-restart helper.
//
// Owning the preparation and waiting for its end are one question asked under
// one lock. A flag plus an event cannot answer it: between setting the flag and
// resetting the event, a waiter sees a preparation in progress and an event
// that says none is, and gives up on a helper that is about to exist.
#pragma once

#include <windows.h>

struct ServiceRestartPreparation {
    SRWLOCK lock;
    CONDITION_VARIABLE idle;
    // Written only under `lock`; readers that need no more than a hint (status
    // replies, log lines, the lifecycle worker's guard) read it on its own.
    volatile LONG* preparing;
};

// Claims the preparation. While another thread owns it, waits up to
// `timeoutMs` for that one to finish; 0 only asks. A caller that gets true
// finds whatever the previous owner left behind, and must end its own claim.
static inline bool service_restart_preparation_begin(ServiceRestartPreparation* state,
                                                     DWORD timeoutMs) {
    const ULONGLONG start = GetTickCount64();
    AcquireSRWLockExclusive(&state->lock);
    bool claimed = false;
    for (;;) {
        if (InterlockedCompareExchange(state->preparing, 1, 0) == 0) {
            claimed = true;
            break;
        }
        const ULONGLONG waited = GetTickCount64() - start;
        if (waited >= timeoutMs) break;
        SleepConditionVariableSRW(&state->idle, &state->lock,
                                  (DWORD)(timeoutMs - waited), 0);
    }
    ReleaseSRWLockExclusive(&state->lock);
    return claimed;
}

// Only the thread that claimed the preparation ends it.
static inline void service_restart_preparation_end(ServiceRestartPreparation* state) {
    AcquireSRWLockExclusive(&state->lock);
    InterlockedExchange(state->preparing, 0);
    ReleaseSRWLockExclusive(&state->lock);
    WakeConditionVariable(&state->idle);
}
