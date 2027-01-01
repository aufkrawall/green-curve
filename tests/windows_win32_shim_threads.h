// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// The Win32 shim: fan worker in lockstep, locks, files and service status.
// Included by windows_full_sim_win32_shim.h only.
#pragma once

namespace win_sim_rt {

// ---- Fan worker in lockstep + LockOrderOracle hooks ----
//
// The service's own fan worker thread runs.  Only its timed wait is replaced:
// the worker parks there until step_time() has advanced the virtual clock to the
// moment the wait would have ended.  Everything else on that thread is real, so
// its interval, its locking and its exit are what is being tested.
struct FanWorkerStart { LPTHREAD_START_ROUTINE proc; LPVOID param; };
inline thread_local bool t_isFanWorker = false;

inline DWORD WINAPI fan_worker_entry(LPVOID raw) {
    const FanWorkerStart start = *static_cast<FanWorkerStart*>(raw);
    delete static_cast<FanWorkerStart*>(raw);
    t_isFanWorker = true;
    return start.proc(start.param);
}

// Until the worker waits for its next tick, or has ended.  False: it is gone.
inline bool fan_worker_settle() {
    if (!rt().fanThread) return false;
    HANDLE either[2] = {rt().fanThread, rt().fanParked};
    return ::WaitForMultipleObjects(2, either, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
}

// The service reserves small stacks.  Under it the test runs its own functions on the
// same thread, and a sanitizer makes every frame larger.
inline SIZE_T sim_stack_size(SIZE_T asked) { return asked && asked < (4u << 20) ? (4u << 20) : asked; }

inline HANDLE start_fan_worker(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE start,
                               LPVOID param, DWORD flags, LPDWORD tidOut) {
    SimRuntimeState& st = rt();
    if (!st.fanParked) st.fanParked = ::CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!st.fanGo) st.fanGo = ::CreateEventA(nullptr, FALSE, FALSE, nullptr);
    if (st.fanThread) ::CloseHandle(st.fanThread);
    st.fanThread = nullptr;
    ::ResetEvent(st.fanParked);
    ::ResetEvent(st.fanGo);
    FanWorkerStart* boot = new FanWorkerStart{start, param};
    const HANDLE thread = ::CreateThread(sa, sim_stack_size(stack), fan_worker_entry, boot, flags, tidOut);
    if (!thread) { delete boot; return nullptr; }
    ::DuplicateHandle(::GetCurrentProcess(), thread, ::GetCurrentProcess(), &st.fanThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    // The worker needs g_appLock before its first wait.
    if (t_appLockDepth == 0) (void)fan_worker_settle();
    return thread;
}

inline DWORD sim_WaitForMultipleObjects(DWORD count, const HANDLE* handles, BOOL all, DWORD ms) {
    if (t_isFanWorker && count == 1) {
        SimRuntimeState& st = rt();
        const gc_sim::VirtualOsWorld* w = gc_sim::active_world();
        st.fanDueMs = ms == INFINITE || !w ? ~0ull : w->monotonicMs + ms;
        HANDLE waits[2] = {handles[0], st.fanGo};
        ::SetEvent(st.fanParked);
        const DWORD r = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        ::ResetEvent(st.fanParked);
        if (r != WAIT_OBJECT_0 + 1) return r;
        ++st.fanTicks;
        return WAIT_TIMEOUT;
    }
    const DWORD r = ::WaitForMultipleObjects(count, handles, all, ms);
    if (!all && r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + count) note_runtime_lock_acquired(handles[r - WAIT_OBJECT_0]);
    else if (!all && r >= WAIT_ABANDONED_0 && r < WAIT_ABANDONED_0 + count) note_runtime_lock_acquired(handles[r - WAIT_ABANDONED_0]);
    return r;
}

// The time the worker waits for has come: it runs one tick and waits again.
inline void fan_worker_tick() {
    ::ResetEvent(rt().fanParked);
    ::SetEvent(rt().fanGo);
    (void)fan_worker_settle();
}

inline HANDLE sim_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack,
                               LPTHREAD_START_ROUTINE start, LPVOID param,
                               DWORD flags, LPDWORD tidOut) {
    if (start && rt().fanThreadProcAddr && start == rt().fanThreadProcAddr) {
        return start_fan_worker(sa, stack, start, param, flags, tidOut);
    }
    return ::CreateThread(sa, sim_stack_size(stack), start, param, flags, tidOut);
}

inline VOID sim_EnterCriticalSection(LPCRITICAL_SECTION cs) {
    ::EnterCriticalSection(cs);
    if (cs && cs == rt().trackedAppLock) {
        if (++t_appLockDepth == 1) {
            if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
                w->lockOracle.acquire(gc_sim::SIM_LOCK_APP);
            }
        }
    }
}

inline VOID sim_LeaveCriticalSection(LPCRITICAL_SECTION cs) {
    if (cs && cs == rt().trackedAppLock) {
        if (t_appLockDepth > 0 && --t_appLockDepth == 0) {
            if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
                w->lockOracle.release(gc_sim::SIM_LOCK_APP);
            }
        }
    }
    ::LeaveCriticalSection(cs);
}

inline DWORD sim_WaitForSingleObject(HANDLE h, DWORD ms) {
    const DWORD r = ::WaitForSingleObject(h, ms);
    if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) note_runtime_lock_acquired(h);
    return r;
}

inline BOOL sim_ReleaseMutex(HANDLE h) {
    if (rt().trackedRuntimeLockPtr && *rt().trackedRuntimeLockPtr &&
        h == *rt().trackedRuntimeLockPtr) {
        if (t_runtimeLockDepth > 0 && --t_runtimeLockDepth == 0) {
            if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
                w->lockOracle.release(gc_sim::SIM_LOCK_RUNTIME);
            }
        }
    }
    return ::ReleaseMutex(h);
}

inline HANDLE sim_CreateFileW(LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                              LPSECURITY_ATTRIBUTES lpSecurityAttributes,
                              DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes,
                              HANDLE hTemplateFile) {
    if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
        w->lockOracle.check_disk_io("CreateFileW");
    }
    return ::CreateFileW(lpFileName, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                         dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

inline BOOL sim_MoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, DWORD dwFlags) {
    if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
        w->lockOracle.check_disk_io("MoveFileExW");
    }
    return ::MoveFileExW(lpExistingFileName, lpNewFileName, dwFlags);
}

inline BOOL sim_DeleteFileW(LPCWSTR lpFileName) {
    if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
        w->lockOracle.check_disk_io("DeleteFileW");
    }
    return ::DeleteFileW(lpFileName);
}

// The service ends its own process.  A test that expects it runs in a child of
// the fixture, says what the hardware looks like at that moment and really ends.
[[noreturn]] inline void sim_ExitProcess(UINT code) {
    if (rt().beforeExit) rt().beforeExit(code);
    cleanup_sandbox_dir();
    ::TerminateProcess(::GetCurrentProcess(), code);
    ::ExitProcess(code);
}

inline BOOL sim_SetServiceStatus(SERVICE_STATUS_HANDLE h, LPSERVICE_STATUS st) {
    if (h == sim_status_handle()) return TRUE;
    return ::SetServiceStatus(h, st);
}

}  // namespace win_sim_rt
