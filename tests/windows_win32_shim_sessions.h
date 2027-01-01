// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// The Win32 shim: sessions, tokens, known folders and the service pipe.
// Included by windows_full_sim_win32_shim.h only.
#pragma once

namespace win_sim_rt {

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

}  // namespace win_sim_rt
