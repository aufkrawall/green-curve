// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_pipe_refusal_cases.h -- case 9 of windows_pipe_regression.cpp (760-769):
// the end of a connection whose request the server answered without reading it.

#ifndef GREEN_CURVE_TESTS_WINDOWS_PIPE_REFUSAL_CASES_H
#define GREEN_CURVE_TESTS_WINDOWS_PIPE_REFUSAL_CASES_H

#include <initializer_list>

struct RefusalServer {
    HANDLE pipe;
    HANDLE answered;    // the answer is in the pipe, the wait for the client begins
    HANDLE finished;    // the server has disconnected
    DWORD budgetMs;
    ServicePipeCloseWait result;
    bool ok;
};

static DWORD WINAPI refusal_server_proc(void* parameter) {
    RefusalServer* s = (RefusalServer*)parameter;
    ServicePipePrefixRead prefix = {};
    char err[256] = {};
    ServiceResponse busy = {};
    busy.magic = SERVICE_PROTOCOL_MAGIC;
    busy.version = SERVICE_PROTOCOL_VERSION;
    busy.status = SERVICE_STATUS_ERROR;
    StringCchCopyA(busy.message, ARRAY_COUNT(busy.message), "busy");
    s->ok = (ConnectNamedPipe(s->pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED ||
             GetLastError() == ERROR_IO_PENDING) &&
        service_pipe_read_request_header(s->pipe, &prefix, 4000, err, sizeof(err)) &&
        fixture_io_exact(s->pipe, true, &busy, (DWORD)sizeof(busy), 2000);
    SetEvent(s->answered);
    if (s->ok) s->result = service_pipe_wait_for_client_close(s->pipe, s->budgetMs);
    DisconnectNamedPipe(s->pipe);
    SetEvent(s->finished);
    return 0;
}

// `wholeRequest`: the client sends all of it, else only the 12 header bytes.
// `reads`: it reads the answer and closes, else it just stays.
static int run_pipe_refusal_case(bool wholeRequest, bool reads) {
    static const wchar_t* name = L"\\\\.\\pipe\\greencurve-test-refusal";
    RefusalServer s = {};
    s.budgetMs = reads ? 4000 : 250;
    s.pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
        sizeof(ServiceResponse), sizeof(ServiceRequest), 1000, nullptr);
    s.answered = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    s.finished = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    HANDLE client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (s.pipe == INVALID_HANDLE_VALUE || client == INVALID_HANDLE_VALUE || !s.answered || !s.finished ||
        !SetNamedPipeHandleState(client, &mode, nullptr, nullptr)) return 760;
    HANDLE server = CreateThread(nullptr, 0, refusal_server_proc, &s, 0, nullptr);
    if (!server) return 760;
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = SERVICE_CMD_APPLY;
    int failure = 0;
    if (!fixture_io_exact(client, true, &request, wholeRequest ? (DWORD)sizeof(request) : (DWORD)SERVICE_REQUEST_HEADER_BYTES, 2000) ||
        WaitForSingleObject(s.answered, 4000) != WAIT_OBJECT_0) failure = 761;
    if (!failure && reads) {
        // A client the scheduler leaves out for a moment.  A server that hangs up
        // over the unread request does so in this time; a correct one only waits.
        if (WaitForSingleObject(s.finished, 100) == WAIT_OBJECT_0) failure = 762;
        ServiceResponse answer = {};
        if (!failure && (!fixture_io_exact(client, false, &answer, (DWORD)sizeof(answer), 2000) ||
                         strcmp(answer.message, "busy"))) failure = 763;
        CloseHandle(client);
        client = INVALID_HANDLE_VALUE;
    }
    if (WaitForSingleObject(s.finished, 4000) != WAIT_OBJECT_0 && !failure) failure = 764;
    WaitForSingleObject(server, INFINITE);
    if (!failure && s.result != (reads ? SERVICE_PIPE_CLIENT_CLOSED : SERVICE_PIPE_CLIENT_LINGERED)) failure = 765;
    if (!failure && !s.ok) failure = 766;
    if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
    CloseHandle(server);
    CloseHandle(s.pipe);
    CloseHandle(s.answered);
    CloseHandle(s.finished);
    if (failure)
        fprintf(stderr, "pipe refusal case failed (%d): wholeRequest=%d reads=%d result=%d\n",
                failure, wholeRequest ? 1 : 0, reads ? 1 : 0, (int)s.result);
    return failure;
}

static int run_pipe_refusal_cases() {
    for (const bool whole : {true, false})
        for (const bool reads : {true, false})
            if (int failure = run_pipe_refusal_case(whole, reads)) return failure;
    return 0;
}

#endif  // GREEN_CURVE_TESTS_WINDOWS_PIPE_REFUSAL_CASES_H
