// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The production pipe listener (main_service_pipe_listener.cpp, compiled whole)
// in the native pipe fixture, failure codes 740-752: who may start listening on
// a name that is already taken, and what ends the listener. Only the pieces it
// takes from earlier shards are stand-ins: the ACL (an unelevated test account
// must be able to add instances), the pipe name, and the served connection.
#pragma once

#include "service_pipe_transport_lease.h"
#include "service_stop_coordination.h"

static WCHAR g_listenerPipeName[128] = {};
static HANDLE g_serviceStopEvent = nullptr;
static HANDLE g_servicePipeReadyEvent = nullptr;
static volatile LONG g_servicePipeStartupError = ERROR_IO_PENDING;
static volatile LONG g_listenerServed = 0;

static void debug_log(const char*, ...) {}
static void service_runtime_lock_set_thread_role(const char*) {}
static bool background_service_pipe_name(WCHAR* out, size_t outCount) {
    return SUCCEEDED(StringCchCopyW(out, outCount, g_listenerPipeName));
}
static bool create_restricted_pipe_security_descriptor(PSECURITY_DESCRIPTOR* out) {
    return ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:(A;;GA;;;WD)", SDDL_REVISION_1, out, nullptr) != FALSE;
}
static void service_serve_pipe_connection(HANDLE pipe) {
    BYTE byte = 0;
    fixture_io_exact(pipe, false, &byte, sizeof(byte), 10000);
    InterlockedIncrement(&g_listenerServed);
    fixture_io_exact(pipe, true, &byte, sizeof(byte), 10000);
    // The client closes once it has its answer; only then may the instance go.
    BYTE end = 0;
    fixture_io_exact(pipe, false, &end, sizeof(end), 10000);
    DisconnectNamedPipe(pipe);
}
namespace gc_pipe_dispatch { static void ensure_transport_locks() {} }

#include "main_service_pipe_listener.cpp"

// One start of the listener, as service_main performs it. Returns the startup
// error it published.
static DWORD listener_start() {
    g_servicePipeFirstInstanceClaimed = 0;
    g_servicePipeReadinessPublished = 0;
    g_servicePipeStartupError = ERROR_IO_PENDING;
    ResetEvent(g_servicePipeReadyEvent);
    ResetEvent(g_serviceStopEvent);
    if (!service_pipe_listener_start()) return ERROR_NOT_ENOUGH_MEMORY;
    if (WaitForSingleObject(g_servicePipeReadyEvent, 30000) != WAIT_OBJECT_0) return ERROR_TIMEOUT;
    return (DWORD)g_servicePipeStartupError;
}

static bool listener_answers_client() {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    const ULONGLONG deadline = GetTickCount64() + 30000;
    for (;;) {
        pipe = CreateFileW(g_listenerPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        const DWORD error = GetLastError();
        if ((error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND) ||
            GetTickCount64() >= deadline) return false;
        WaitNamedPipeW(g_listenerPipeName, 250);
    }
    BYTE byte = 0x5A;
    const bool ok = fixture_io_exact(pipe, true, &byte, sizeof(byte), 10000) &&
        fixture_io_exact(pipe, false, &byte, sizeof(byte), 10000) && byte == 0x5A;
    CloseHandle(pipe);
    return ok;
}

static int run_pipe_listener_cases() {
    StringCchPrintfW(g_listenerPipeName, ARRAY_COUNT(g_listenerPipeName),
        L"\\\\.\\pipe\\greencurve-test-listener-%lu", (unsigned long)GetCurrentProcessId());
    g_serviceStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_servicePipeReadyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE mainWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_serviceStopEvent || !g_servicePipeReadyEvent || !mainWake) return 740;

    // The name is taken, by a server that accepts further instances. Startup
    // fails, and no other worker was ever started: one that ran before the
    // claim would have opened an instance of the foreign server's name.
    HANDLE squatter = CreateNamedPipeW(g_listenerPipeName,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        PIPE_UNLIMITED_INSTANCES, 64, 64, 1000, nullptr);
    if (squatter == INVALID_HANDLE_VALUE) return 741;
    const DWORD refused = listener_start();
    if (refused != ERROR_ACCESS_DENIED) {
        fprintf(stderr, "listener on a taken name: startup error=%lu\n", (unsigned long)refused);
        return 742;
    }
    if (WaitForSingleObject(gc_pipe_listener_primary_thread(), 30000) != WAIT_OBJECT_0) return 743;
    for (int i = 1; i < SERVICE_PIPE_WORKER_COUNT; ++i)
        if (g_servicePipeWorkerThreads[i]) return 744;
    DWORD instances = 0;
    if (!GetNamedPipeHandleStateW(squatter, nullptr, &instances, nullptr, nullptr, nullptr, 0) ||
        instances != 1) return 745;
    SetEvent(g_serviceStopEvent);
    service_pipe_listener_stop_and_join();
    CloseHandle(squatter);

    // The name is free: every worker is up before readiness is published.
    if (listener_start() != ERROR_SUCCESS) return 746;
    for (int i = 0; i < SERVICE_PIPE_WORKER_COUNT; ++i)
        if (!g_servicePipeWorkerThreads[i]) return 747;
    if (!listener_answers_client()) return 748;

    // A requested restart wakes service_main only. Superseded, it leaves the
    // same worker threads serving.
    HANDLE before[SERVICE_PIPE_WORKER_COUNT] = {};
    memcpy(before, g_servicePipeWorkerThreads, sizeof(before));
    SetEvent(mainWake);
    if (!service_main_wait(g_serviceStopEvent, mainWake, 30000) ||
        service_stop_decide(false, false, false) != SERVICE_STOP_RESUME) return 749;
    if (WaitForMultipleObjects(SERVICE_PIPE_WORKER_COUNT, before, FALSE, 0) != WAIT_TIMEOUT)
        return 750;
    for (int i = 0; i < 2 * SERVICE_PIPE_WORKER_COUNT; ++i)
        if (!listener_answers_client()) return 751;

    // The committed stop ends all of them.
    SetEvent(g_serviceStopEvent);
    service_pipe_listener_stop_and_join();
    if (g_listenerServed != 1 + 2 * SERVICE_PIPE_WORKER_COUNT) return 752;
    CloseHandle(mainWake);
    CloseHandle(g_servicePipeReadyEvent);
    CloseHandle(g_serviceStopEvent);
    return 0;
}
