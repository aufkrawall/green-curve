// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// How the Windows service stops, restarts itself and takes a restart back,
// assertion codes 15170-15189 (Windows only; real events and threads, no GPU,
// SCM or driver):
//   service_stop_coordination.h   a restart request is not a shutdown;
//   service_restart_preparation.h one owner at a time, and a waiter that never
//                                 mistakes a preparation in flight for none.
// Every wait that must end is ended by an event or a bounded number of rounds;
// no case depends on how fast a thread runs.

#if defined(_WIN32)

#include <windows.h>

#include <initializer_list>
#include <stdio.h>

#include "service_restart_preparation.h"
#include "service_stop_coordination.h"

namespace {

const DWORD kGuardMs = 60000;  // reached only when the case has already failed

// A service worker as the lifecycle and pipe workers are built: it serves until
// the shutdown event and wins no work from it.
struct Worker {
    HANDLE shutdown, work, done, thread;
};
DWORD WINAPI worker_main(void* argument) {
    Worker* worker = (Worker*)argument;
    const HANDLE waits[2] = {worker->shutdown, worker->work};
    while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
        SetEvent(worker->done);
    return 0;
}
bool worker_serves(const Worker& worker) {
    SetEvent(worker.work);
    const HANDLE outcome[2] = {worker.done, worker.thread};
    return WaitForMultipleObjects(2, outcome, FALSE, kGuardMs) == WAIT_OBJECT_0;
}

int superseded_restart_keeps_workers() {
    Worker worker = {};
    worker.shutdown = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    worker.work = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    worker.done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE mainWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    worker.thread = CreateThread(nullptr, 0, worker_main, &worker, 0, nullptr);
    int failure = 0;
    volatile LONG restartRequested = 0;
    // A restart is requested, then an explicit Apply takes it back before the
    // main thread looks: the wake is consumed, nothing stops, the worker serves.
    for (int round = 0; round < 100 && !failure; ++round) {
        InterlockedExchange(&restartRequested, 1);
        SetEvent(mainWake);
        InterlockedExchange(&restartRequested, 0);
        if (!service_main_wait(worker.shutdown, mainWake, kGuardMs)) failure = 15170;
        else if (service_stop_decide(false, false, restartRequested != 0) != SERVICE_STOP_RESUME)
            failure = 15171;
        // The wake is spent: the main loop goes back to waiting, not spinning.
        else if (service_main_wait(worker.shutdown, mainWake, 0)) failure = 15172;
        else if (!worker_serves(worker)) failure = 15173;
    }
    // A request that arrives between the wake being consumed and the next wait
    // is not lost with it.
    if (!failure) {
        SetEvent(mainWake);
        if (!service_main_wait(worker.shutdown, mainWake, 0)) failure = 15174;
        SetEvent(mainWake);
        if (!failure && !service_main_wait(worker.shutdown, mainWake, 0)) failure = 15174;
    }
    // The committed stop is the one signal that ends the worker, and it stays.
    SetEvent(worker.shutdown);
    if (!failure && (WaitForSingleObject(worker.thread, kGuardMs) != WAIT_OBJECT_0 ||
                     !service_main_wait(worker.shutdown, mainWake, 0) ||
                     !service_main_wait(worker.shutdown, mainWake, 0))) failure = 15175;
    WaitForSingleObject(worker.thread, kGuardMs);
    for (HANDLE handle : {worker.thread, worker.shutdown, worker.work, worker.done, mainWake})
        CloseHandle(handle);
    return failure;
}

int stop_decisions() {
    if (service_stop_decide(false, false, true) != SERVICE_STOP_RESTART ||
        service_stop_decide(false, false, false) != SERVICE_STOP_RESUME) return 15176;
    // An SCM stop and a dead lifecycle worker each outrank a restart.
    for (bool restart : {false, true}) {
        if (service_stop_decide(false, true, restart) != SERVICE_STOP_SHUTDOWN ||
            service_stop_decide(true, false, restart) != SERVICE_STOP_SHUTDOWN ||
            service_stop_decide(true, true, restart) != SERVICE_STOP_SHUTDOWN) return 15177;
    }
    return 0;
}

// The preparation in flight and its result, as the restart code keeps them: the
// owner publishes a helper and only then ends its claim.
struct Preparation {
    volatile LONG preparing = 0;
    ServiceRestartPreparation state = {SRWLOCK_INIT, CONDITION_VARIABLE_INIT, &preparing};
    volatile LONG helper = 0;
};
struct Waiter {
    Preparation* preparation;
    HANDLE started;
    bool claimed;
    LONG helperSeen;
};
DWORD WINAPI waiter_main(void* argument) {
    Waiter* waiter = (Waiter*)argument;
    SetEvent(waiter->started);
    waiter->claimed = service_restart_preparation_begin(&waiter->preparation->state, kGuardMs);
    waiter->helperSeen = InterlockedExchangeAdd(&waiter->preparation->helper, 0);
    if (waiter->claimed) service_restart_preparation_end(&waiter->preparation->state);
    return 0;
}

int waiter_sees_the_finished_preparation() {
    // The reported interleaving: emergency recovery looks at a preparation the
    // moment it is claimed. Whichever step it arrives at, it may only continue
    // once the helper exists. Repeated with a waiter started right after the
    // claim, so it lands on both sides of every later step.
    for (int round = 0; round < 500; ++round) {
        Preparation preparation;
        if (!service_restart_preparation_begin(&preparation.state, 0)) return 15178;
        // Claimed means busy at once, for a caller that will not wait.
        if (service_restart_preparation_begin(&preparation.state, 0)) return 15179;
        Waiter waiter = {&preparation, CreateEventW(nullptr, TRUE, FALSE, nullptr), false, 0};
        HANDLE thread = CreateThread(nullptr, 0, waiter_main, &waiter, 0, nullptr);
        if (round % 2) WaitForSingleObject(waiter.started, kGuardMs);
        InterlockedExchange(&preparation.helper, 1);
        service_restart_preparation_end(&preparation.state);
        const bool ended = WaitForSingleObject(thread, kGuardMs) == WAIT_OBJECT_0;
        CloseHandle(thread);
        CloseHandle(waiter.started);
        if (!ended || !waiter.claimed) return 15180;
        if (waiter.helperSeen != 1) return 15181;
        if (preparation.preparing != 0) return 15182;
    }
    // A preparation that never ends is reported, not waited for forever.
    Preparation stuck;
    if (!service_restart_preparation_begin(&stuck.state, 0) ||
        service_restart_preparation_begin(&stuck.state, 1)) return 15183;
    service_restart_preparation_end(&stuck.state);
    if (!service_restart_preparation_begin(&stuck.state, 0)) return 15183;
    return 0;
}

// Four threads hand the claim around: never two owners, and no wake is lost
// (a lost one leaves a waiter to its guard time and fails its claim).
struct Contender {
    Preparation* preparation;
    volatile LONG* owners;
    volatile LONG* failures;
};
DWORD WINAPI contender_main(void* argument) {
    Contender* contender = (Contender*)argument;
    for (int round = 0; round < 2000; ++round) {
        if (!service_restart_preparation_begin(&contender->preparation->state, kGuardMs)) {
            InterlockedIncrement(contender->failures);
            return 0;
        }
        if (InterlockedIncrement(contender->owners) != 1) InterlockedIncrement(contender->failures);
        InterlockedDecrement(contender->owners);
        service_restart_preparation_end(&contender->preparation->state);
    }
    return 0;
}
int one_owner_at_a_time() {
    Preparation preparation;
    volatile LONG owners = 0, failures = 0;
    Contender contender = {&preparation, &owners, &failures};
    HANDLE threads[4] = {};
    for (HANDLE& thread : threads)
        thread = CreateThread(nullptr, 0, contender_main, &contender, 0, nullptr);
    const bool ended = WaitForMultipleObjects(4, threads, TRUE, 2 * kGuardMs) == WAIT_OBJECT_0;
    for (HANDLE thread : threads) CloseHandle(thread);
    if (!ended) {
        fprintf(stderr, "restart preparation: contenders did not finish\n");
        ExitProcess(15184 & 0xFF);  // their stack-allocated state is about to go
    }
    return failures == 0 && preparation.preparing == 0 ? 0 : 15184;
}

}  // namespace

int run_service_restart_coordination_tests() {
    if (int failure = stop_decisions()) return failure;
    if (int failure = superseded_restart_keeps_workers()) return failure;
    if (int failure = waiter_sees_the_finished_preparation()) return failure;
    return one_owner_at_a_time();
}

#else
int run_service_restart_coordination_tests() { return 0; }
#endif
