// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// What the Win32 shim keeps: virtual registry, sessions, sandbox, clocks.
// Included by windows_full_sim_win32_shim.h only.
#pragma once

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

}  // namespace win_sim_rt
