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

namespace win_sim_rt {

static constexpr uintptr_t kSimNvmlModuleVal   = 0x6C001001ull;
static constexpr uintptr_t kSimNvapiModuleVal  = 0x6C001002ull;
static constexpr uintptr_t kSimStatusHandleVal = 0x6C002001ull;
static constexpr uintptr_t kSimRegBaseVal      = 0x6C003000ull;
static constexpr uintptr_t kSimTokenBaseVal    = 0x6C004000ull;

inline HMODULE sim_nvml_module() { return reinterpret_cast<HMODULE>(kSimNvmlModuleVal); }
inline HMODULE sim_nvapi_module() { return reinterpret_cast<HMODULE>(kSimNvapiModuleVal); }
inline SERVICE_STATUS_HANDLE sim_status_handle() {
    return reinterpret_cast<SERVICE_STATUS_HANDLE>(kSimStatusHandleVal);
}

inline bool is_sim_token(HANDLE h) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(h);
    return v >= kSimTokenBaseVal && v < kSimTokenBaseVal + 64ull;
}

inline int sim_token_index(HANDLE h) {
    return (int)(reinterpret_cast<uintptr_t>(h) - kSimTokenBaseVal);
}

inline bool is_sim_reg_key(HKEY h) {
    const uintptr_t v = reinterpret_cast<uintptr_t>(h);
    return v >= kSimRegBaseVal && v < kSimRegBaseVal + 64ull;
}

inline int sim_reg_index(HKEY h) {
    return (int)(reinterpret_cast<uintptr_t>(h) - kSimRegBaseVal);
}

// Virtual HKLM\SOFTWARE\GreenCurve* registry store.
struct VirtualRegValue {
    bool used = false;
    wchar_t name[64] = {};
    DWORD type = REG_DWORD;
    DWORD size = 0;  // bytes, exactly as written
    BYTE data[256] = {};
};

struct VirtualRegKey {
    bool used = false;
    bool isVolatile = false;
    wchar_t path[160] = {};
    wchar_t className[64] = {};
    VirtualRegValue values[8] = {};
};

// Registry calls and log lines come from several threads of the service at once.
struct SharedGuard {
    explicit SharedGuard(SRWLOCK& l) : lock(l) { ::AcquireSRWLockExclusive(&lock); }
    ~SharedGuard() { ::ReleaseSRWLockExclusive(&lock); }
    SharedGuard(const SharedGuard&) = delete;
    SharedGuard& operator=(const SharedGuard&) = delete;
    SRWLOCK& lock;
};

struct VirtualRegistry {
    SRWLOCK lock = SRWLOCK_INIT;
    static constexpr int kMaxKeys = 24;
    VirtualRegKey keys[kMaxKeys] = {};
    bool failAllWrites = false;
    bool failAllReads = false;

    void reset_all() {
        for (int i = 0; i < kMaxKeys; ++i) keys[i] = VirtualRegKey{};
        failAllWrites = false;
        failAllReads = false;
    }

    // Kernel reboot clears volatile keys (BootSession*) while keeping
    // non-volatile keys (AutoRestoreLockoutReason).
    void clear_volatile_keys() {
        for (int i = 0; i < kMaxKeys; ++i) {
            if (keys[i].used && keys[i].isVolatile) keys[i] = VirtualRegKey{};
        }
    }

    int find_key(const wchar_t* path) const {
        if (!path) return -1;
        for (int i = 0; i < kMaxKeys; ++i) {
            if (keys[i].used && _wcsicmp(keys[i].path, path) == 0) return i;
        }
        return -1;
    }

    int create_or_open(const wchar_t* fullPath, const wchar_t* cls, bool isVol, DWORD* dispOut) {
        int idx = find_key(fullPath);
        if (idx >= 0) {
            if (dispOut) *dispOut = REG_OPENED_EXISTING_KEY;
            return idx;
        }
        for (int i = 0; i < kMaxKeys; ++i) {
            if (!keys[i].used) {
                keys[i] = VirtualRegKey{};
                keys[i].used = true;
                keys[i].isVolatile = isVol;
                StringCchCopyW(keys[i].path, ARRAYSIZE(keys[i].path), fullPath);
                if (cls) StringCchCopyW(keys[i].className, ARRAYSIZE(keys[i].className), cls);
                if (dispOut) *dispOut = REG_CREATED_NEW_KEY;
                return i;
            }
        }
        return -1;
    }
};

struct VirtualSession {
    bool active = false;
    DWORD sessionId = (DWORD)-1;
    bool isAdmin = false;
    DWORD integrityRid = SECURITY_MANDATORY_MEDIUM_RID;
    unsigned long long authLuid = 0;
    char userName[64] = {};
    char sidText[96] = {};
    wchar_t profileDirW[MAX_PATH] = {};
    wchar_t localAppDataW[MAX_PATH] = {};
    char profileDirA[MAX_PATH] = {};
    char localAppDataA[MAX_PATH] = {};
};

inline thread_local int t_appLockDepth = 0;
inline thread_local int t_runtimeLockDepth = 0;

struct SimRuntimeState {
    // Sandbox paths (under TEMP\gc_win_sim_<pid>).
    char sandboxRootA[MAX_PATH] = {};
    wchar_t sandboxRootW[MAX_PATH] = {};
    char systemLocalAppDataA[MAX_PATH] = {};
    wchar_t systemLocalAppDataW[MAX_PATH] = {};
    char programDataA[MAX_PATH] = {};
    wchar_t programDataW[MAX_PATH] = {};
    wchar_t emptyProgramFilesW[MAX_PATH] = {};

    // Virtual driver DLL mapped version state (pinned until process restart).
    bool nvmlMapped = false;
    bool nvapiMapped = false;
    DWORD mappedNvmlVerMs = 0;
    DWORD mappedNvmlVerLs = 0;
    DWORD mappedNvapiVerMs = 0;
    DWORD mappedNvapiVerLs = 0;

    // Virtual SCM start reason for QueryServiceDynamicInformation.
    DWORD scmStartReason = SERVICE_START_REASON_AUTO;

    // Virtual registry.
    VirtualRegistry reg{};

    // Multi-user virtual sessions.
    static constexpr int kMaxSessions = 8;
    VirtualSession sessions[kMaxSessions] = {};
    DWORD activeConsoleSessionId = 1;
    // Impersonation belongs to a thread; pipe workers run in parallel.
    static inline thread_local HANDLE impersonatedToken = nullptr;

    // Virtual fan-worker thread synchronization (zero background thread races).
    LPTHREAD_START_ROUTINE fanThreadProcAddr = nullptr;
    HANDLE fanThread = nullptr;   // our own handle; production closes its one
    HANDLE fanParked = nullptr;   // set while the worker waits for its next tick
    HANDLE fanGo = nullptr;       // the time it waits for has come
    unsigned long long fanDueMs = ~0ull;
    int fanTicks = 0;
    void (*beforeExit)(UINT code) = nullptr;
    HANDLE* fanStopEventPtr = nullptr;

    // LockOrderOracle hooks.
    CRITICAL_SECTION* trackedAppLock = nullptr;
    HANDLE* trackedRuntimeLockPtr = nullptr;

    // Captured debug log ring buffer (for diagnostics on failure).
    static constexpr int kLogLines = 32;
    char logLines[kLogLines][256] = {};
    int logHead = 0;
    int logCount = 0;
    mutable SRWLOCK logLock = SRWLOCK_INIT;

    void push_log(const char* s) {
        if (!s || !s[0]) return;
        const SharedGuard guard(logLock);
        std::snprintf(logLines[logHead], sizeof(logLines[logHead]), "%s", s);
        logHead = (logHead + 1) % kLogLines;
        if (logCount < kLogLines) ++logCount;
    }

    void dump_logs(FILE* out) const {
        const SharedGuard guard(logLock);
        const int start = (logHead - logCount + kLogLines) % kLogLines;
        for (int i = 0; i < logCount; ++i) {
            std::fprintf(out, "  [win-dlog] %s", logLines[(start + i) % kLogLines]);
        }
    }

    void reset_process_mappings() {
        nvmlMapped = false;
        nvapiMapped = false;
        mappedNvmlVerMs = 0;
        mappedNvmlVerLs = 0;
        mappedNvapiVerMs = 0;
        mappedNvapiVerLs = 0;
        t_appLockDepth = 0;
        t_runtimeLockDepth = 0;
        impersonatedToken = nullptr;
    }

    int find_session_by_id(DWORD sid) const {
        for (int i = 0; i < kMaxSessions; ++i) {
            if (sessions[i].active && sessions[i].sessionId == sid) return i;
        }
        return -1;
    }

    bool register_session(int slot, DWORD sessionId, const char* userName,
                          const char* sidText, bool isAdmin, DWORD integrityRid,
                          unsigned long long authLuid) {
        if (slot < 0 || slot >= kMaxSessions) return false;
        auto ensure_dir = [](const char* path) -> bool {
            if (::CreateDirectoryA(path, nullptr)) return true;
            const DWORD err = ::GetLastError();
            if (err == ERROR_ALREADY_EXISTS) return true;
            std::fprintf(stderr, "WIN_FULL_SIM: CreateDirectoryA(%s) failed err=%lu\n",
                         path, (unsigned long)err);
            return false;
        };
        VirtualSession& s = sessions[slot];
        s = VirtualSession{};
        s.active = true;
        s.sessionId = sessionId;
        s.isAdmin = isAdmin;
        s.integrityRid = integrityRid;
        s.authLuid = authLuid;
        std::snprintf(s.userName, sizeof(s.userName), "%s", userName);
        std::snprintf(s.sidText, sizeof(s.sidText), "%s", sidText);
        std::snprintf(s.profileDirA, sizeof(s.profileDirA), "%s\\users\\%s",
                      sandboxRootA, userName);
        std::snprintf(s.localAppDataA, sizeof(s.localAppDataA), "%s\\AppData\\Local",
                      s.profileDirA);
        MultiByteToWideChar(CP_ACP, 0, s.profileDirA, -1, s.profileDirW, MAX_PATH);
        MultiByteToWideChar(CP_ACP, 0, s.localAppDataA, -1, s.localAppDataW, MAX_PATH);
        char appDataDir[MAX_PATH] = {};
        std::snprintf(appDataDir, sizeof(appDataDir), "%s\\AppData", s.profileDirA);
        char gcDir[MAX_PATH] = {};
        std::snprintf(gcDir, sizeof(gcDir), "%s\\Green Curve", s.localAppDataA);
        return ensure_dir(s.profileDirA) && ensure_dir(appDataDir) &&
               ensure_dir(s.localAppDataA) && ensure_dir(gcDir);
    }
};

inline SimRuntimeState& rt() {
    static SimRuntimeState s;
    return s;
}

inline void remove_tree_recursive_a(const char* dir) {
    if (!dir || !dir[0]) return;
    char pattern[MAX_PATH] = {};
    if (std::snprintf(pattern, sizeof(pattern), "%s\\*", dir) <= 0) return;
    WIN32_FIND_DATAA fd = {};
    HANDLE h = ::FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (std::strcmp(fd.cFileName, ".") == 0 || std::strcmp(fd.cFileName, "..") == 0)
                continue;
            char child[MAX_PATH] = {};
            std::snprintf(child, sizeof(child), "%s\\%s", dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    ::RemoveDirectoryA(child);
                else
                    ::DeleteFileA(child);
            } else if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                remove_tree_recursive_a(child);
            } else {
                ::SetFileAttributesA(child, FILE_ATTRIBUTE_NORMAL);
                ::DeleteFileA(child);
            }
        } while (::FindNextFileA(h, &fd));
        ::FindClose(h);
    }
    ::RemoveDirectoryA(dir);
}

inline bool init_sandbox_dir() {
    auto& st = rt();
    if (st.sandboxRootA[0]) remove_tree_recursive_a(st.sandboxRootA);
    char tempBase[MAX_PATH] = {};
    DWORD n = ::GetTempPathA(ARRAYSIZE(tempBase), tempBase);
    if (n == 0 || n >= ARRAYSIZE(tempBase)) return false;
    while (n > 0 && (tempBase[n - 1] == '\\' || tempBase[n - 1] == '/')) tempBase[--n] = 0;
    // Normalize 8.3 short names (common in CI runner TEMP paths such as
    // RUNNER~1) to match canonical long paths returned by GetFinalPathNameByHandleW
    // and real GetUserProfileDirectoryW, without relaxing production containment.
    char longTempBase[MAX_PATH] = {};
    const DWORD ln = ::GetLongPathNameA(tempBase, longTempBase, ARRAYSIZE(longTempBase));
    const char* resolvedTemp = (ln > 0 && ln < ARRAYSIZE(longTempBase)) ? longTempBase : tempBase;
    std::snprintf(st.sandboxRootA, sizeof(st.sandboxRootA), "%s\\gc_win_sim_%lu",
                  resolvedTemp, (unsigned long)::GetCurrentProcessId());
    remove_tree_recursive_a(st.sandboxRootA);
    auto ensure_dir = [](const char* path) -> bool {
        if (::CreateDirectoryA(path, nullptr)) return true;
        const DWORD err = ::GetLastError();
        if (err == ERROR_ALREADY_EXISTS) return true;
        std::fprintf(stderr, "WIN_FULL_SIM: CreateDirectoryA(%s) failed err=%lu\n",
                     path, (unsigned long)err);
        return false;
    };
    if (!ensure_dir(st.sandboxRootA)) return false;

    std::snprintf(st.systemLocalAppDataA, sizeof(st.systemLocalAppDataA),
                  "%s\\sys_local", st.sandboxRootA);
    std::snprintf(st.programDataA, sizeof(st.programDataA),
                  "%s\\programdata", st.sandboxRootA);
    char usersDir[MAX_PATH] = {};
    std::snprintf(usersDir, sizeof(usersDir), "%s\\users", st.sandboxRootA);
    char pdGcDir[MAX_PATH] = {};
    std::snprintf(pdGcDir, sizeof(pdGcDir), "%s\\Green Curve", st.programDataA);
    char sysGcDir[MAX_PATH] = {};
    std::snprintf(sysGcDir, sizeof(sysGcDir), "%s\\Green Curve", st.systemLocalAppDataA);

    if (!ensure_dir(st.systemLocalAppDataA) || !ensure_dir(sysGcDir) ||
        !ensure_dir(st.programDataA) || !ensure_dir(pdGcDir) || !ensure_dir(usersDir)) {
        return false;
    }

    MultiByteToWideChar(CP_ACP, 0, st.sandboxRootA, -1, st.sandboxRootW, MAX_PATH);
    MultiByteToWideChar(CP_ACP, 0, st.systemLocalAppDataA, -1, st.systemLocalAppDataW, MAX_PATH);
    MultiByteToWideChar(CP_ACP, 0, st.programDataA, -1, st.programDataW, MAX_PATH);
    StringCchPrintfW(st.emptyProgramFilesW, ARRAYSIZE(st.emptyProgramFilesW),
                     L"%ls\\empty_pf", st.sandboxRootW);

    // Redirect process environment variables so other TUs (config_utils.cpp) also
    // stay strictly inside the throwaway sandbox directory.
    ::SetEnvironmentVariableA("LOCALAPPDATA", st.systemLocalAppDataA);
    ::SetEnvironmentVariableA("ProgramData", st.programDataA);
    return true;
}

inline void cleanup_sandbox_dir() {
    auto& st = rt();
    if (st.sandboxRootA[0]) {
        remove_tree_recursive_a(st.sandboxRootA);
        st.sandboxRootA[0] = 0;
    }
}

inline bool ends_with_ci_a(const char* s, const char* suffix) {
    if (!s || !suffix) return false;
    const size_t sl = std::strlen(s);
    const size_t xl = std::strlen(suffix);
    if (sl < xl) return false;
    return _stricmp(s + (sl - xl), suffix) == 0;
}

inline bool ends_with_ci_w(const wchar_t* s, const wchar_t* suffix) {
    if (!s || !suffix) return false;
    const size_t sl = std::wcslen(s);
    const size_t xl = std::wcslen(suffix);
    if (sl < xl) return false;
    return _wcsicmp(s + (sl - xl), suffix) == 0;
}

// ---- Virtual Clocks & Sleep ----
inline ULONGLONG sim_GetTickCount64() {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    return w ? (ULONGLONG)w->monotonicMs : ::GetTickCount64();
}

inline void sim_Sleep(DWORD ms) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w) {
        if (ms > 0) w->advance_time(ms);
        return;
    }
    ::Sleep(ms);
}

inline BOOL WINAPI sim_QueryUnbiasedInterruptTime(PULONGLONG unbiasedTime) {
    if (!unbiasedTime) return FALSE;
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    *unbiasedTime = w ? (ULONGLONG)w->monotonicMs * 10000ULL : 1000000000ULL;
    return TRUE;
}

inline BOOL WINAPI sim_QueryServiceDynamicInformation(
    SERVICE_STATUS_HANDLE, DWORD level, PVOID* outInfo) {
    if (!outInfo || level != SERVICE_DYNAMIC_INFORMATION_LEVEL_START_REASON) return FALSE;
    DWORD* p = reinterpret_cast<DWORD*>(::LocalAlloc(LMEM_FIXED, sizeof(DWORD)));
    if (!p) return FALSE;
    *p = rt().scmStartReason;
    *outInfo = p;
    return TRUE;
}

// ---- Virtual Driver DLLs & Version Queries ----
inline HMODULE sim_LoadLibraryA(LPCSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_a(path, "nvml.dll")) {
            if (!w->nvmlInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvmlMapped) {
                rt().nvmlMapped = true;
                rt().mappedNvmlVerMs = w->driverVersionMs;
                rt().mappedNvmlVerLs = w->driverVersionLs;
            }
            return sim_nvml_module();
        }
        if (ends_with_ci_a(path, "nvapi64.dll") || ends_with_ci_a(path, "nvapia64.dll") ||
            ends_with_ci_a(path, "nvapi.dll")) {
            if (!w->nvapiInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvapiMapped) {
                rt().nvapiMapped = true;
                rt().mappedNvapiVerMs = w->driverVersionMs;
                rt().mappedNvapiVerLs = w->driverVersionLs;
            }
            return sim_nvapi_module();
        }
    }
    return ::LoadLibraryA(path);
}

inline HMODULE sim_LoadLibraryW(LPCWSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_w(path, L"nvml.dll")) {
            if (!w->nvmlInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvmlMapped) {
                rt().nvmlMapped = true;
                rt().mappedNvmlVerMs = w->driverVersionMs;
                rt().mappedNvmlVerLs = w->driverVersionLs;
            }
            return sim_nvml_module();
        }
        if (ends_with_ci_w(path, L"nvapi64.dll") || ends_with_ci_w(path, L"nvapia64.dll")) {
            if (!w->nvapiInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvapiMapped) {
                rt().nvapiMapped = true;
                rt().mappedNvapiVerMs = w->driverVersionMs;
                rt().mappedNvapiVerLs = w->driverVersionLs;
            }
            return sim_nvapi_module();
        }
    }
    return ::LoadLibraryW(path);
}

inline BOOL sim_FreeLibrary(HMODULE hMod) {
    if (hMod == sim_nvml_module() || hMod == sim_nvapi_module()) return TRUE;
    return ::FreeLibrary(hMod);
}

inline FARPROC sim_GetProcAddress(HMODULE hMod, LPCSTR procName) {
    if (hMod == sim_nvml_module()) {
        return reinterpret_cast<FARPROC>(gc_sim::sim_nvml_symbol(procName));
    }
    if (hMod == sim_nvapi_module()) {
        if (procName && !IS_INTRESOURCE(procName) &&
            std::strcmp(procName, "nvapi_QueryInterface") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(gc_sim::sim_nvapi_query_interface));
        }
        return nullptr;
    }
    if (procName && !IS_INTRESOURCE(procName)) {
        if (std::strcmp(procName, "QueryUnbiasedInterruptTime") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(sim_QueryUnbiasedInterruptTime));
        }
        if (std::strcmp(procName, "QueryServiceDynamicInformation") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(sim_QueryServiceDynamicInformation));
        }
    }
    return ::GetProcAddress(hMod, procName);
}

inline bool sim_module_mapped_version(HMODULE mod, DWORD* outMs, DWORD* outLs) {
    if (!mod || !outMs || !outLs) return false;
    if (mod == sim_nvml_module()) {
        *outMs = rt().mappedNvmlVerMs;
        *outLs = rt().mappedNvmlVerLs;
        return (*outMs != 0 || *outLs != 0);
    }
    if (mod == sim_nvapi_module()) {
        *outMs = rt().mappedNvapiVerMs;
        *outLs = rt().mappedNvapiVerLs;
        return (*outMs != 0 || *outLs != 0);
    }
    const ULONG_PTR handle = (ULONG_PTR)mod;
    if ((handle & 3) == 1) return false;
    const unsigned char* data = nullptr;
    size_t size = 0;
    uint32_t ms = 0, ls = 0;
    if (!gc_pe_image_version_resource((const unsigned char*)(handle & ~(ULONG_PTR)3), SIZE_MAX,
                                      &data, &size) ||
        !gc_version_resource_file_version(data, size, &ms, &ls)) return false;
    *outMs = ms;
    *outLs = ls;
    return true;
}

inline DWORD sim_GetFileAttributesW(LPCWSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_w(path, L"\\nvapi64.dll") || ends_with_ci_w(path, L"\\nvapia64.dll")) {
            if (w->nvapiInstalled) return FILE_ATTRIBUTE_NORMAL;
            ::SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_FILE_ATTRIBUTES;
        }
        if (ends_with_ci_w(path, L"\\nvml.dll")) {
            if (w->nvmlInstalled) return FILE_ATTRIBUTE_NORMAL;
            ::SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_FILE_ATTRIBUTES;
        }
    }
    return ::GetFileAttributesW(path);
}

struct SimFakeVerInfo {
    DWORD magic;
    VS_FIXEDFILEINFO fixed;
};
static constexpr DWORD kSimFakeVerMagic = 0x53564649u;

inline DWORD sim_GetFileVersionInfoSizeW(LPCWSTR path, LPDWORD handleOut) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path && (ends_with_ci_w(path, L"\\nvml.dll") ||
                      ends_with_ci_w(path, L"\\nvapi64.dll") ||
                      ends_with_ci_w(path, L"\\nvapia64.dll"))) {
        if (handleOut) *handleOut = 0;
        const bool present = ends_with_ci_w(path, L"\\nvml.dll") ? w->nvmlInstalled : w->nvapiInstalled;
        return present ? (DWORD)sizeof(SimFakeVerInfo) : 0u;
    }
    return ::GetFileVersionInfoSizeW(path, handleOut);
}

inline BOOL sim_GetFileVersionInfoW(LPCWSTR path, DWORD handle, DWORD len, LPVOID data) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path && (ends_with_ci_w(path, L"\\nvml.dll") ||
                      ends_with_ci_w(path, L"\\nvapi64.dll") ||
                      ends_with_ci_w(path, L"\\nvapia64.dll"))) {
        if (!data || len < sizeof(SimFakeVerInfo)) return FALSE;
        auto* info = reinterpret_cast<SimFakeVerInfo*>(data);
        std::memset(info, 0, sizeof(*info));
        info->magic = kSimFakeVerMagic;
        info->fixed.dwSignature = 0xFEEF04BDu;
        info->fixed.dwFileVersionMS = w->driverVersionMs;
        info->fixed.dwFileVersionLS = w->driverVersionLs;
        return TRUE;
    }
    return ::GetFileVersionInfoW(path, handle, len, data);
}

inline BOOL sim_VerQueryValueW(LPCVOID block, LPCWSTR subBlock, LPVOID* outBuf, PUINT outLen) {
    if (block && subBlock && std::wcscmp(subBlock, L"\\") == 0) {
        const auto* info = reinterpret_cast<const SimFakeVerInfo*>(block);
        if (info->magic == kSimFakeVerMagic) {
            if (outBuf) *outBuf = const_cast<VS_FIXEDFILEINFO*>(&info->fixed);
            if (outLen) *outLen = sizeof(VS_FIXEDFILEINFO);
            return TRUE;
        }
    }
    return ::VerQueryValueW(block, subBlock, outBuf, outLen);
}

// ---- Virtual HKLM\SOFTWARE\GreenCurve Registry ----
inline bool is_greencurve_hklm_subkey(LPCWSTR subKey) {
    if (!subKey) return false;
    return _wcsnicmp(subKey, L"SOFTWARE\\GreenCurve", 19) == 0;
}

inline bool build_virtual_reg_path(HKEY parent, LPCWSTR subKey, wchar_t* out, size_t outCount) {
    if (parent == HKEY_LOCAL_MACHINE && is_greencurve_hklm_subkey(subKey)) {
        StringCchCopyW(out, outCount, subKey);
        return true;
    }
    if (is_sim_reg_key(parent)) {
        const int idx = sim_reg_index(parent);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used) return false;
        if (subKey && subKey[0]) {
            StringCchPrintfW(out, outCount, L"%ls\\%ls", rt().reg.keys[idx].path, subKey);
        } else {
            StringCchCopyW(out, outCount, rt().reg.keys[idx].path);
        }
        return true;
    }
    return false;
}

inline LSTATUS sim_RegCreateKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD reserved, LPWSTR lpClass,
                                   DWORD dwOptions, REGSAM samDesired,
                                   const LPSECURITY_ATTRIBUTES lpSecAttr, PHKEY phkResult,
                                   LPDWORD lpdwDisposition) {
    const SharedGuard guard(rt().reg.lock);
    wchar_t fullPath[160] = {};
    if (build_virtual_reg_path(hKey, lpSubKey, fullPath, ARRAYSIZE(fullPath))) {
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegCreateKeyExW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        DWORD disp = 0;
        const bool isVol = (dwOptions & REG_OPTION_VOLATILE) != 0;
        const int idx = rt().reg.create_or_open(fullPath, lpClass, isVol, &disp);
        if (idx < 0) return ERROR_NOT_ENOUGH_MEMORY;
        if (phkResult) *phkResult = reinterpret_cast<HKEY>(kSimRegBaseVal + (uintptr_t)idx);
        if (lpdwDisposition) *lpdwDisposition = disp;
        return ERROR_SUCCESS;
    }
    return ::RegCreateKeyExW(hKey, lpSubKey, reserved, lpClass, dwOptions, samDesired,
                             lpSecAttr, phkResult, lpdwDisposition);
}

inline LSTATUS sim_RegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions,
                                 REGSAM samDesired, PHKEY phkResult) {
    const SharedGuard guard(rt().reg.lock);
    wchar_t fullPath[160] = {};
    if (build_virtual_reg_path(hKey, lpSubKey, fullPath, ARRAYSIZE(fullPath))) {
        if (rt().reg.failAllReads) return ERROR_ACCESS_DENIED;
        const int idx = rt().reg.find_key(fullPath);
        if (idx < 0) return ERROR_FILE_NOT_FOUND;
        if (phkResult) *phkResult = reinterpret_cast<HKEY>(kSimRegBaseVal + (uintptr_t)idx);
        return ERROR_SUCCESS;
    }
    return ::RegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
}

inline LSTATUS sim_RegQueryInfoKeyW(HKEY hKey, LPWSTR lpClass, LPDWORD lpcchClass,
                                    LPDWORD lpReserved, LPDWORD lpcSubKeys,
                                    LPDWORD lpcbMaxSubKeyLen, LPDWORD lpcbMaxClassLen,
                                    LPDWORD lpcValues, LPDWORD lpcbMaxValueNameLen,
                                    LPDWORD lpcbMaxValueLen, LPDWORD lpcbSecurityDescriptor,
                                    PFILETIME lpftLastWriteTime) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        const wchar_t* cls = rt().reg.keys[idx].className;
        const DWORD len = (DWORD)std::wcslen(cls);
        if (lpClass && lpcchClass) {
            if (*lpcchClass <= len) {
                *lpcchClass = len;
                return ERROR_MORE_DATA;
            }
            StringCchCopyW(lpClass, *lpcchClass, cls);
            *lpcchClass = len;
        }
        return ERROR_SUCCESS;
    }
    return ::RegQueryInfoKeyW(hKey, lpClass, lpcchClass, lpReserved, lpcSubKeys,
                              lpcbMaxSubKeyLen, lpcbMaxClassLen, lpcValues,
                              lpcbMaxValueNameLen, lpcbMaxValueLen,
                              lpcbSecurityDescriptor, lpftLastWriteTime);
}

inline LSTATUS sim_RegSetValueExW(HKEY hKey, LPCWSTR lpValueName, DWORD reserved, DWORD dwType,
                                  const BYTE* lpData, DWORD cbData) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegSetValueExW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        int slot = -1;
        for (int i = 0; i < 8; ++i) {
            if (k.values[i].used && _wcsicmp(k.values[i].name, name) == 0) { slot = i; break; }
            if (slot < 0 && !k.values[i].used) slot = i;
        }
        if (slot < 0) return ERROR_NOT_ENOUGH_MEMORY;
        VirtualRegValue& v = k.values[slot];
        if (cbData > sizeof(v.data)) {
            std::fprintf(stderr, "WIN_FULL_SIM: a registry value of %lu bytes does not fit the test\n", (unsigned long)cbData);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        if ((cbData && !lpData) || (dwType == REG_DWORD && cbData != sizeof(DWORD))) return ERROR_INVALID_PARAMETER;
        // Windows stores the bytes it is given, a missing terminator included.
        v = VirtualRegValue{};
        v.used = true;
        StringCchCopyW(v.name, ARRAYSIZE(v.name), name);
        v.type = dwType;
        v.size = cbData;
        if (cbData) std::memcpy(v.data, lpData, cbData);
        return ERROR_SUCCESS;
    }
    return ::RegSetValueExW(hKey, lpValueName, reserved, dwType, lpData, cbData);
}

inline LSTATUS sim_RegQueryValueExW(HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved,
                                    LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (rt().reg.failAllReads) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        for (int i = 0; i < 8; ++i) {
            if (!k.values[i].used || _wcsicmp(k.values[i].name, name) != 0) continue;
            if (lpType) *lpType = k.values[i].type;
            const VirtualRegValue& v = k.values[i];
            if (lpcbData) {
                const bool fits = !lpData || *lpcbData >= v.size;
                if (lpData && fits) std::memcpy(lpData, v.data, v.size);
                *lpcbData = v.size;
                if (!fits) return ERROR_MORE_DATA;
            }
            return ERROR_SUCCESS;
        }
        return ERROR_FILE_NOT_FOUND;
    }
    return ::RegQueryValueExW(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

inline LSTATUS sim_RegDeleteValueW(HKEY hKey, LPCWSTR lpValueName) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegDeleteValueW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        for (int i = 0; i < 8; ++i) {
            if (k.values[i].used && _wcsicmp(k.values[i].name, name) == 0) {
                k.values[i] = VirtualRegValue{};
                return ERROR_SUCCESS;
            }
        }
        return ERROR_FILE_NOT_FOUND;
    }
    return ::RegDeleteValueW(hKey, lpValueName);
}

inline LSTATUS sim_RegCloseKey(HKEY hKey) {
    if (is_sim_reg_key(hKey)) return ERROR_SUCCESS;
    return ::RegCloseKey(hKey);
}

inline LSTATUS sim_RegFlushKey(HKEY hKey) {
    if (is_sim_reg_key(hKey)) return ERROR_SUCCESS;
    return ::RegFlushKey(hKey);
}

// ---- Virtual WTS Sessions, Tokens, & Known Folders ----
inline DWORD sim_WTSGetActiveConsoleSessionId() {
    return rt().activeConsoleSessionId;
}

inline BOOL sim_WTSEnumerateSessionsA(HANDLE hServer, DWORD reserved, DWORD version,
                                      PWTS_SESSION_INFOA* ppSessionInfo, DWORD* pCount) {
    if (hServer == WTS_CURRENT_SERVER_HANDLE && ppSessionInfo && pCount) {
        static thread_local WTS_SESSION_INFOA s_info[SimRuntimeState::kMaxSessions] = {};
        DWORD n = 0;
        for (int i = 0; i < SimRuntimeState::kMaxSessions; ++i) {
            if (!rt().sessions[i].active) continue;
            s_info[n].SessionId = rt().sessions[i].sessionId;
            s_info[n].pWinStationName = const_cast<LPSTR>(
                rt().sessions[i].sessionId == rt().activeConsoleSessionId ? "Console" : "RDP-Tcp#0");
            s_info[n].State = (rt().sessions[i].sessionId == rt().activeConsoleSessionId)
                ? WTSActive : WTSDisconnected;
            ++n;
        }
        *ppSessionInfo = s_info;
        *pCount = n;
        return TRUE;
    }
    return ::WTSEnumerateSessionsA(hServer, reserved, version, ppSessionInfo, pCount);
}

inline void sim_WTSFreeMemory(PVOID pMemory) {
    (void)pMemory;
}

inline BOOL sim_WTSQueryUserToken(ULONG sessionId, PHANDLE phToken) {
    if (!phToken) { ::SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    const int idx = rt().find_session_by_id((DWORD)sessionId);
    if (idx < 0) {
        ::SetLastError(ERROR_NO_TOKEN);
        return FALSE;
    }
    *phToken = reinterpret_cast<HANDLE>(kSimTokenBaseVal + (uintptr_t)idx);
    return TRUE;
}

inline BOOL sim_GetTokenInformation(HANDLE hToken, TOKEN_INFORMATION_CLASS cls,
                                    LPVOID info, DWORD len, PDWORD retLen) {
    if (!is_sim_token(hToken)) {
        return ::GetTokenInformation(hToken, cls, info, len, retLen);
    }
    const int idx = sim_token_index(hToken);
    if (idx < 0 || idx >= SimRuntimeState::kMaxSessions || !rt().sessions[idx].active) {
        ::SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    const VirtualSession& s = rt().sessions[idx];
    if (cls == TokenUser) {
        PSID sid = nullptr;
        if (!::ConvertStringSidToSidA(s.sidText, &sid) || !sid) return FALSE;
        const DWORD sidLen = ::GetLengthSid(sid);
        const DWORD needed = (DWORD)sizeof(TOKEN_USER) + sidLen;
        if (retLen) *retLen = needed;
        if (!info || len < needed) {
            ::LocalFree(sid);
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        auto* tu = reinterpret_cast<TOKEN_USER*>(info);
        BYTE* dst = reinterpret_cast<BYTE*>(info) + sizeof(TOKEN_USER);
        std::memcpy(dst, sid, sidLen);
        tu->User.Sid = dst;
        tu->User.Attributes = 0;
        ::LocalFree(sid);
        return TRUE;
    }
    if (cls == TokenStatistics) {
        const DWORD needed = (DWORD)sizeof(TOKEN_STATISTICS);
        if (retLen) *retLen = needed;
        if (!info || len < needed) {
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        auto* ts = reinterpret_cast<TOKEN_STATISTICS*>(info);
        std::memset(ts, 0, sizeof(*ts));
        ts->AuthenticationId.LowPart = (DWORD)(s.authLuid & 0xFFFFFFFFull);
        ts->AuthenticationId.HighPart = (LONG)((s.authLuid >> 32) & 0xFFFFFFFFull);
        return TRUE;
    }
    if (cls == TokenGroups) {
        BYTE adminSid[SECURITY_MAX_SID_SIZE] = {};
        DWORD adminLen = sizeof(adminSid);
        if (s.isAdmin && !::CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &adminLen))
            return FALSE;
        const DWORD needed = (DWORD)sizeof(TOKEN_GROUPS) + (s.isAdmin ? adminLen : 0u);
        if (retLen) *retLen = needed;
        if (!info || len < needed) {
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        auto* tg = reinterpret_cast<TOKEN_GROUPS*>(info);
        std::memset(tg, 0, sizeof(*tg));
        if (s.isAdmin) {
            BYTE* dst = reinterpret_cast<BYTE*>(info) + sizeof(TOKEN_GROUPS);
            std::memcpy(dst, adminSid, adminLen);
            tg->GroupCount = 1;
            tg->Groups[0].Sid = dst;
            tg->Groups[0].Attributes = SE_GROUP_ENABLED;
        } else {
            tg->GroupCount = 0;
        }
        return TRUE;
    }
    if (cls == TokenElevationType) {
        const DWORD needed = (DWORD)sizeof(TOKEN_ELEVATION_TYPE);
        if (retLen) *retLen = needed;
        if (!info || len < needed) {
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        *reinterpret_cast<TOKEN_ELEVATION_TYPE*>(info) = TokenElevationTypeDefault;
        return TRUE;
    }
    if (cls == TokenSessionId) {
        if (retLen) *retLen = (DWORD)sizeof(DWORD);
        if (!info || len < sizeof(DWORD)) {
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        *reinterpret_cast<DWORD*>(info) = s.sessionId;
        return TRUE;
    }
    if (cls == TokenIntegrityLevel) {
        const DWORD needed = (DWORD)sizeof(TOKEN_MANDATORY_LABEL) + ::GetSidLengthRequired(1);
        if (retLen) *retLen = needed;
        if (!info || len < needed) {
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        auto* label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(info);
        PSID sid = reinterpret_cast<BYTE*>(info) + sizeof(*label);
        SID_IDENTIFIER_AUTHORITY authority = SECURITY_MANDATORY_LABEL_AUTHORITY;
        ::InitializeSid(sid, &authority, 1);
        *::GetSidSubAuthority(sid, 0) = s.integrityRid;
        label->Label.Sid = sid;
        label->Label.Attributes = SE_GROUP_INTEGRITY;
        return TRUE;
    }
    ::SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

inline BOOL sim_LookupAccountSidW(LPCWSTR system, PSID sid, LPWSTR name, LPDWORD nameLen,
                                  LPWSTR domain, LPDWORD domainLen, PSID_NAME_USE use) {
    LPSTR text = nullptr;
    if (sid && ::ConvertSidToStringSidA(sid, &text)) {
        for (const VirtualSession& s : rt().sessions) {
            if (!s.active || std::strcmp(s.sidText, text)) continue;
            ::LocalFree(text);
            ::MultiByteToWideChar(CP_UTF8, 0, s.userName, -1, name, (int)*nameLen);
            ::StringCchCopyW(domain, *domainLen, L"SIM");
            if (use) *use = SidTypeUser;
            return TRUE;
        }
        ::LocalFree(text);
    }
    return ::LookupAccountSidW(system, sid, name, nameLen, domain, domainLen, use);
}

inline HRESULT sim_SHGetKnownFolderPath(REFKNOWNFOLDERID rfid, DWORD flags,
                                        HANDLE hToken, PWSTR* ppszPath) {
    if (!ppszPath) return E_INVALIDARG;
    const wchar_t* chosen = nullptr;
    if (IsEqualGUID(rfid, FOLDERID_ProgramData)) {
        chosen = rt().programDataW;
    } else if (IsEqualGUID(rfid, FOLDERID_ProgramFiles)) {
        chosen = rt().emptyProgramFilesW;
    } else if (IsEqualGUID(rfid, FOLDERID_LocalAppData)) {
        if (is_sim_token(hToken)) {
            const int idx = sim_token_index(hToken);
            if (idx >= 0 && idx < SimRuntimeState::kMaxSessions && rt().sessions[idx].active)
                chosen = rt().sessions[idx].localAppDataW;
        } else if (hToken == nullptr) {
            chosen = rt().systemLocalAppDataW;
        }
    }
    if (chosen && chosen[0]) {
        const size_t bytes = (std::wcslen(chosen) + 1) * sizeof(wchar_t);
        PWSTR copy = reinterpret_cast<PWSTR>(::CoTaskMemAlloc(bytes));
        if (!copy) return E_OUTOFMEMORY;
        std::memcpy(copy, chosen, bytes);
        *ppszPath = copy;
        return S_OK;
    }
    return ::SHGetKnownFolderPath(rfid, flags, hToken, ppszPath);
}

inline BOOL sim_GetUserProfileDirectoryW(HANDLE hToken, LPWSTR lpProfileDir, LPDWORD lpcchSize) {
    if (is_sim_token(hToken)) {
        const int idx = sim_token_index(hToken);
        if (idx < 0 || idx >= SimRuntimeState::kMaxSessions || !rt().sessions[idx].active) {
            ::SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        const wchar_t* dir = rt().sessions[idx].profileDirW;
        const DWORD needed = (DWORD)std::wcslen(dir) + 1;
        if (!lpcchSize) return FALSE;
        if (!lpProfileDir || *lpcchSize < needed) {
            *lpcchSize = needed;
            ::SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        StringCchCopyW(lpProfileDir, *lpcchSize, dir);
        *lpcchSize = needed;
        return TRUE;
    }
    return ::GetUserProfileDirectoryW(hToken, lpProfileDir, lpcchSize);
}

inline BOOL sim_ImpersonateLoggedOnUser(HANDLE hToken) {
    if (is_sim_token(hToken)) {
        rt().impersonatedToken = hToken;
        return TRUE;
    }
    return ::ImpersonateLoggedOnUser(hToken);
}

// ---- The service pipe under a private name (windows_gui_client_driver.h) ----
struct PipeState {
    WCHAR name[96] = {};
    std::atomic<HANDLE> clientToken{nullptr};  // the virtual user behind every connection
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
    LONG connects = 0;  // workers that began waiting for a connection
    LONG opened = 0;    // connections made by clients
};
inline PipeState& pipes() { static PipeState p; return p; }

inline BOOL sim_ImpersonateNamedPipeClient(HANDLE pipe) {
    const HANDLE user = pipes().clientToken;
    if (!user) return ::ImpersonateNamedPipeClient(pipe);
    rt().impersonatedToken = user;
    return TRUE;
}
// The production descriptor admits SYSTEM as the only owner of instances.
inline HANDLE sim_CreateNamedPipeW(LPCWSTR name, DWORD open, DWORD mode, DWORD count,
                                   DWORD out, DWORD in, DWORD timeout, LPSECURITY_ATTRIBUTES) {
    return ::CreateNamedPipeW(pipes().name[0] ? pipes().name : name, open, mode, count, out, in, timeout, nullptr);
}
inline BOOL sim_ConnectNamedPipe(HANDLE pipe, LPOVERLAPPED ov) {
    PipeState& p = pipes();
    AcquireSRWLockExclusive(&p.lock);
    ++p.connects;
    WakeAllConditionVariable(&p.changed);
    ReleaseSRWLockExclusive(&p.lock);
    return ::ConnectNamedPipe(pipe, ov);
}

inline BOOL sim_RevertToSelf() {
    if (rt().impersonatedToken) {
        rt().impersonatedToken = nullptr;
        return TRUE;
    }
    return ::RevertToSelf();
}

inline BOOL sim_DuplicateTokenEx(HANDLE hExistingToken, DWORD access, LPSECURITY_ATTRIBUTES sa,
                                 SECURITY_IMPERSONATION_LEVEL level, TOKEN_TYPE type,
                                 PHANDLE phNewToken) {
    if (is_sim_token(hExistingToken)) {
        if (phNewToken) *phNewToken = hExistingToken;
        return TRUE;
    }
    return ::DuplicateTokenEx(hExistingToken, access, sa, level, type, phNewToken);
}

inline BOOL sim_OpenThreadToken(HANDLE thread, DWORD access, BOOL openAsSelf, PHANDLE phToken) {
    if (rt().impersonatedToken && phToken) {
        *phToken = rt().impersonatedToken;
        return TRUE;
    }
    return ::OpenThreadToken(thread, access, openAsSelf, phToken);
}

inline BOOL sim_SetThreadToken(PHANDLE thread, HANDLE hToken) {
    if ((!thread || *thread == nullptr) &&
        (hToken == nullptr || is_sim_token(hToken))) {
        if (hToken == nullptr && rt().impersonatedToken == nullptr) {
            return ::SetThreadToken(thread, hToken);
        }
        rt().impersonatedToken = hToken;
        return TRUE;
    }
    return ::SetThreadToken(thread, hToken);
}

inline BOOL sim_CloseHandle(HANDLE h) {
    if (is_sim_token(h)) return TRUE;
    return ::CloseHandle(h);
}

inline void note_runtime_lock_acquired(HANDLE h) {
    HANDLE* tracked = rt().trackedRuntimeLockPtr;
    if (!tracked || !*tracked || h != *tracked) return;
    if (++t_runtimeLockDepth == 1)
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) w->lockOracle.acquire(gc_sim::SIM_LOCK_RUNTIME);
}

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

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_WIN32_SHIM_H
