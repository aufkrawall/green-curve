// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Who may do what on the service pipe, shared by the listener, the client and
// tests/windows_pipe_regression.cpp.
//
// SYSTEM and Administrators get full access. Authenticated Users get exactly
// what a client needs: connect and read (FILE_GENERIC_READ), write request
// messages (FILE_WRITE_DATA) and switch the handle to message read mode
// (FILE_WRITE_ATTRIBUTES, which SetNamedPipeHandleState requires). They do not
// get FILE_CREATE_PIPE_INSTANCE -- GENERIC_WRITE maps to it on a pipe -- so
// only a privileged process can add a server instance of this pipe. Clients
// request SERVICE_PIPE_CLIENT_ACCESS rather than GENERIC_WRITE for the same
// reason: a request wider than the grant is refused. Command authorization is
// still decided server-side after the first read
// (service_command_authority_policy.h).

#ifndef GREEN_CURVE_SERVICE_PIPE_ACCESS_H
#define GREEN_CURVE_SERVICE_PIPE_ACCESS_H

#if defined(_WIN32)

#include <windows.h>

#define SERVICE_PIPE_AUTHENTICATED_USERS_GRANT 0x0012018Bu
#define SERVICE_PIPE_SDDL L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0012018b;;;AU)"
#define SERVICE_PIPE_CLIENT_ACCESS (GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES)

static_assert((FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES) ==
                  SERVICE_PIPE_AUTHENTICATED_USERS_GRANT,
              "the Authenticated Users grant is read + write data + write attributes");
static_assert((SERVICE_PIPE_AUTHENTICATED_USERS_GRANT & FILE_CREATE_PIPE_INSTANCE) == 0,
              "Authenticated Users may not create pipe instances");

#endif  // _WIN32

#endif  // GREEN_CURVE_SERVICE_PIPE_ACCESS_H
