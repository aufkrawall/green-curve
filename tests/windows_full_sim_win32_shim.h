// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Win32 OS-boundary virtualization shim for the integrated Windows service
// headless simulator. Redirects ONLY driver DLLs (nvml/nvapi), virtual clocks
// (GetTickCount64, Sleep, QueryUnbiasedInterruptTime), HKLM\SOFTWARE\GreenCurve
// registry keys, WTS multi-user session tokens, KnownFolders into a throwaway
// sandbox directory, virtual fan-worker thread handle, and LockOrderOracle
// hooks. Never mutates real HKLM, real %ProgramData%, or user profiles.

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_WIN32_SHIM_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_WIN32_SHIM_H

#if defined(_WIN32)

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <sddl.h>
#include <userenv.h>
#include <wtsapi32.h>
#include <winver.h>
#include <strsafe.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"
#include "version_resource_policy.h"

#include "windows_win32_shim_state.h"
#include "windows_win32_shim_driver_registry.h"
#include "windows_win32_shim_sessions.h"
#include "windows_win32_shim_threads.h"

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_WIN32_SHIM_H
