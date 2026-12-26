#include "log_redaction_policy.h"
#include "debug_log_identity.h"

static bool ensure_directory_recursive_windows(const char* path, char* err, size_t errSize) {
    if (!path || !*path) return true;

    char temp[MAX_PATH] = {};
    StringCchCopyA(temp, ARRAY_COUNT(temp), path);
    trim_ascii(temp);
    size_t len = strlen(temp);
    while (len > 0 && (temp[len - 1] == '\\' || temp[len - 1] == '/')) {
        temp[--len] = 0;
    }
    if (len == 0) return true;

    for (char* p = temp; *p; ++p) {
        if (*p != '\\' && *p != '/') continue;
        if (p == temp) continue;
        if (*(p - 1) == ':') continue;
        char save = *p;
        *p = 0;
        if (temp[0]) {
            if (!gc_CreateDirectoryUtf8(temp, nullptr)) {
                DWORD e = GetLastError();
                if (e != ERROR_ALREADY_EXISTS) {
                    set_message(err, errSize, "Failed creating directory %s (error %lu)", temp, e);
                    return false;
                }
                DWORD attrs = gc_GetFileAttributesUtf8(temp);
                if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    set_message(err, errSize, "Path %s exists but is not a directory", temp);
                    return false;
                }
                if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                    set_message(err, errSize, "Directory %s is a reparse point, refusing to traverse", temp);
                    return false;
                }
            }
        }
        *p = save;
    }

    if (!gc_CreateDirectoryUtf8(temp, nullptr)) {
        DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS) {
            set_message(err, errSize, "Failed creating directory %s (error %lu)", temp, e);
            return false;
        }
        DWORD attrs = gc_GetFileAttributesUtf8(temp);
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            set_message(err, errSize, "Path %s exists but is not a directory", temp);
            return false;
        }
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
            set_message(err, errSize, "Directory %s is a reparse point, refusing to use", temp);
            return false;
        }
    }
    return true;
}

static bool ensure_parent_directory_for_file(const char* path, char* err, size_t errSize) {
    if (!path || !*path) return false;
    char parent[MAX_PATH] = {};
    StringCchCopyA(parent, ARRAY_COUNT(parent), path);
    char* slash = strrchr(parent, '\\');
    if (!slash) slash = strrchr(parent, '/');
    if (!slash) return true;
    *slash = 0;
    return ensure_directory_recursive_windows(parent, err, errSize);
}

static bool get_known_folder_path_utf8(REFKNOWNFOLDERID folderId, char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    PWSTR wide = nullptr;
    HRESULT hr = SHGetKnownFolderPath(folderId, KF_FLAG_DEFAULT, nullptr, &wide);
    if (FAILED(hr) || !wide) return false;
    bool ok = copy_wide_to_utf8(wide, out, (int)outSize);
    CoTaskMemFree(wide);
    return ok;
}

static const char* cli_log_path() {
    return g_cliLogPath[0] ? g_cliLogPath : APP_CLI_LOG_FILE;
}

// Resolve the machine-fixed per-process LocalAppData\Green Curve directory used
// for service-side artifacts (restart history, reapply snapshot, early debug
// log, crash dumps).  For the LocalSystem service this is the SYSTEM profile's
// LocalAppData, which is admin-only, consistent across restarts, and available
// before any interactive logon.  PROJECT POLICY: never place SENSITIVE program
// artifacts (crash dumps, service logs, restart/reapply state) under
// %ProgramData% — it is user-readable, which would disclose SYSTEM-process crash
// dumps.  %ProgramData% IS the correct home for deliberately-shared, non-
// sensitive config (the shared profile bank, shared-profiles.ini) protected with
// an explicit SYSTEM+Admins-Full / Users-Read DACL.  Crash-safe: stack buffers
// and environment variables only (callable from the vectored exception handler).
static bool resolve_service_machine_data_dir(char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    char base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", base, ARRAY_COUNT(base));
    if (n == 0 || n >= ARRAY_COUNT(base)) {
        // A LocalSystem service may not have %LOCALAPPDATA% in its environment;
        // construct the SYSTEM profile's LocalAppData from %SystemRoot%.
        char sysRoot[MAX_PATH] = {};
        DWORD m = GetEnvironmentVariableA("SystemRoot", sysRoot, ARRAY_COUNT(sysRoot));
        if (m == 0 || m >= ARRAY_COUNT(sysRoot)) {
            StringCchCopyA(sysRoot, ARRAY_COUNT(sysRoot), "C:\\Windows");
        }
        if (FAILED(StringCchPrintfA(base, ARRAY_COUNT(base),
                "%s\\System32\\config\\systemprofile\\AppData\\Local", sysRoot))) {
            return false;
        }
    }
    return SUCCEEDED(StringCchPrintfA(out, outSize, "%s\\Green Curve", base));
}

// Best-effort removal of legacy SENSITIVE artifacts older builds left in
// %ProgramData%\Green Curve (restart history, reapply snapshot, early debug log,
// and — most importantly — SYSTEM-process crash dumps that were world-readable
// there).  Clears any previously disclosed dumps.  The deliberately-shared
// shared-profiles.ini (MACHINE_CONFIG_FILE_NAME) is PRESERVED — it now lives
// here on purpose, protected by an explicit Users-Read DACL.  Only deletes files
// inside our own directory; never recurses.
static void service_cleanup_legacy_programdata() {
    char programData[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableA("ProgramData", programData, ARRAY_COUNT(programData));
    if (n == 0 || n >= ARRAY_COUNT(programData)) {
        StringCchCopyA(programData, ARRAY_COUNT(programData), "C:\\ProgramData");
    }
    char legacyDir[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(legacyDir, ARRAY_COUNT(legacyDir), "%s\\Green Curve", programData))) return;
    // The sweep deletes by name, so the folder it walks is pinned first: opened
    // without following a reparse point and without FILE_SHARE_DELETE, and
    // refused unless the handle names a real directory.  A junction here
    // would otherwise turn "delete our own leftovers" into deletions in
    // whatever folder it names.  The folder itself may still be unproven (the
    // claim that follows sets it aside); only its entries are swept here, and
    // never recursively.
    ScopedHandle pinned(gc_CreateFileUtf8(legacyDir, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!pinned.valid()) return;
    FILE_ATTRIBUTE_TAG_INFO tag = {};
    if (!GetFileInformationByHandleEx(pinned.get(), FileAttributeTagInfo, &tag, sizeof(tag)) ||
        (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        debug_log("service: legacy ProgramData sweep skipped; the folder is not a plain directory\n");
        return;
    }

    char pattern[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(pattern, ARRAY_COUNT(pattern), "%s\\*", legacyDir))) return;
    WIN32_FIND_DATAA fd = {};
    HANDLE h = gc_FindFirstFileUtf8(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue; // skip ., .., subdirs
            // DeleteFile removes a link itself, never its target.
            // Preserve everything that CURRENTLY belongs here; only sweep
            // sensitive legacy artifacts (dumps/logs/restart state).
            //
            // This used to name shared-profiles.ini alone, which made the rule
            // "delete every file I do not recognise" -- so the update-manifest
            // cache, which lives in this directory by design, was deleted on
            // every service start before it could be read. See
            // machine_dir_policy.h; adding a machine-scope file means adding it
            // there, not here.
            if (gc_machine_dir_file_is_current(fd.cFileName, MACHINE_CONFIG_FILE_NAME))
                continue;
            char filePath[MAX_PATH] = {};
            if (SUCCEEDED(StringCchPrintfA(filePath, ARRAY_COUNT(filePath), "%s\\%s", legacyDir, fd.cFileName))) {
                gc_DeleteFileUtf8(filePath);
            }
        } while (gc_FindNextFileUtf8(h, &fd));
        FindClose(h);
    }
    // RemoveDirectory fails harmlessly if the shared bank file remains; only log
    // when the directory was actually empty and got removed.  The pin is
    // released first: it denies the delete sharing RemoveDirectory needs.
    pinned.reset();
    if (gc_RemoveDirectoryUtf8(legacyDir)) {
        debug_log("service: removed legacy ProgramData\\Green Curve directory (no shared bank present)\n");
    }
}

// Crash-artifact rotation lives with the crash handlers it bounds, in
// main_crash_artifacts.cpp — it needs crash_artifact_data_dir(), which is
// resolved from the same fail-closed policy the dump writers use.

static bool resolve_data_paths(char* err, size_t errSize) {
    if (g_userDataDir[0] && g_cliLogPath[0] && g_debugLogPath[0] && g_jsonPath[0] && g_errorLogPath[0]) {
        return true;
    }

    char localAppData[MAX_PATH] = {};
    if (!get_known_folder_path_utf8(FOLDERID_LocalAppData, localAppData, sizeof(localAppData))) {
        set_message(err, errSize, "Failed resolving LocalAppData");
        return false;
    }
    if (FAILED(StringCchPrintfA(g_userDataDir, ARRAY_COUNT(g_userDataDir), "%s\\Green Curve", localAppData)) ||
        FAILED(StringCchPrintfA(g_cliLogPath, ARRAY_COUNT(g_cliLogPath), "%s\\%s", g_userDataDir, APP_CLI_LOG_FILE)) ||
        FAILED(StringCchPrintfA(g_debugLogPath, ARRAY_COUNT(g_debugLogPath), "%s\\%s", g_userDataDir, APP_DEBUG_LOG_FILE)) ||
        FAILED(StringCchPrintfA(g_jsonPath, ARRAY_COUNT(g_jsonPath), "%s\\%s", g_userDataDir, APP_JSON_FILE)) ||
        FAILED(StringCchPrintfA(g_errorLogPath, ARRAY_COUNT(g_errorLogPath), "%s\\%s", g_userDataDir, APP_LOG_FILE))) {
        set_message(err, errSize, "Resolved storage paths are too long");
        return false;
    }

    if (!ensure_directory_recursive_windows(g_userDataDir, err, errSize)) return false;
    debug_log_set_route_path(g_debugLogPath);
    return true;
}

static bool service_sid_string_from_token(HANDLE token, char* sidOut, size_t sidOutSize, char* err, size_t errSize) {
    if (!sidOut || sidOutSize == 0) return false;
    sidOut[0] = 0;
    if (!token) {
        set_message(err, errSize, "Missing user token");
        return false;
    }

    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        set_message(err, errSize, "TokenUser size query failed");
        return false;
    }
    BYTE stackBuf[512] = {};
    void* buf = needed <= sizeof(stackBuf) ? stackBuf : malloc(needed);
    if (!buf) {
        set_message(err, errSize, "TokenUser allocation failed");
        return false;
    }
    DWORD actualNeeded = needed;
    bool ok = GetTokenInformation(token, TokenUser, buf, needed, &actualNeeded) != FALSE;
    if (!ok) {
        set_message(err, errSize, "TokenUser query failed");
        if (buf != stackBuf) free(buf);
        return false;
    }
    TOKEN_USER* user = (TOKEN_USER*)buf;
    LPSTR sidText = nullptr;
    ok = ConvertSidToStringSidA(user->User.Sid, &sidText) != FALSE && sidText && sidText[0];
    if (ok) {
        ok = SUCCEEDED(StringCchCopyA(sidOut, sidOutSize, sidText));
        if (!ok) set_message(err, errSize, "User SID string is too long");
    } else {
        set_message(err, errSize, "User SID conversion failed");
    }
    if (sidText) LocalFree(sidText);
    if (buf != stackBuf) free(buf);
    return ok;
}

static bool service_resolve_session_user_sid(DWORD sessionId, char* sidOut, size_t sidOutSize, char* err, size_t errSize) {
    if (!sidOut || sidOutSize == 0) return false;
    sidOut[0] = 0;
    HANDLE token = nullptr;
    if (!WTSQueryUserToken(sessionId, &token)) {
        set_message(err, errSize, "WTSQueryUserToken failed (error %lu)", GetLastError());
        return false;
    }
    bool ok = service_sid_string_from_token(token, sidOut, sidOutSize, err, errSize);
    CloseHandle(token);
    return ok;
}

static bool service_identity_from_token(
    HANDLE token,
    DWORD sessionId,
    ServiceLifecycleIdentity* identityOut,
    char* err,
    size_t errSize)
{
    if (!identityOut) return false;
    memset(identityOut, 0, sizeof(*identityOut));
    if (!service_sid_string_from_token(token, identityOut->sid,
            ARRAY_COUNT(identityOut->sid), err, errSize)) {
        return false;
    }
    TOKEN_STATISTICS statistics;
    memset(&statistics, 0, sizeof(statistics));
    DWORD returned = 0;
    if (!GetTokenInformation(token, TokenStatistics, &statistics,
            sizeof(statistics), &returned)) {
        set_message(err, errSize, "TokenStatistics query failed (error %lu)", GetLastError());
        memset(identityOut, 0, sizeof(*identityOut));
        return false;
    }
    identityOut->sessionId = sessionId;
    identityOut->authenticationId =
        ((gc_u64)(gc_u32)statistics.AuthenticationId.HighPart << 32) |
        (gc_u64)statistics.AuthenticationId.LowPart;
    identityOut->valid = true;
    return true;
}

static bool service_resolve_session_identity(
    DWORD sessionId,
    ServiceLifecycleIdentity* identityOut,
    char* err,
    size_t errSize)
{
    if (!identityOut) return false;
    memset(identityOut, 0, sizeof(*identityOut));
    HANDLE token = nullptr;
    if (!WTSQueryUserToken(sessionId, &token)) {
        set_message(err, errSize, "WTSQueryUserToken failed (error %lu)", GetLastError());
        return false;
    }
    bool ok = service_identity_from_token(token, sessionId, identityOut, err, errSize);
    CloseHandle(token);
    return ok;
}

static void clear_service_user_data_path_cache() {
    close_debug_log_file();
    g_userDataDir[0] = 0;
    g_cliLogPath[0] = 0;
    g_debugLogPath[0] = 0;
    g_jsonPath[0] = 0;
    g_errorLogPath[0] = 0;
    g_serviceUserProfileDir[0] = 0;
    // configPath is shared with pipe workers, the lifecycle worker and the
    // redaction sites, so it is cleared under the same lock set_default_config_
    // path() publishes it under.  Truncation is the whole point here, so this
    // is a single write of the first byte.
    EnterCriticalSection(&g_appLock);
    g_app.configPath[0] = 0;
    LeaveCriticalSection(&g_appLock);
    g_serviceUserPathsResolved = false;
    g_serviceUserPathsSessionId = (DWORD)-1;
    g_serviceUserPathsSid[0] = 0;
    if (app_is_service_process()) {
        debug_log_set_route_path(service_early_debug_log_path());
    }
}

static bool service_user_paths_identity_matches(DWORD sessionId) {
    if (!g_serviceUserPathsResolved || g_serviceUserPathsSessionId != sessionId || !g_serviceUserPathsSid[0]) {
        return false;
    }
    char sid[184] = {};
    char err[128] = {};
    if (!service_resolve_session_user_sid(sessionId, sid, sizeof(sid), err, sizeof(err))) {
        debug_log("service user paths: failed to verify cached session identity for session %lu: %s\n",
            (unsigned long)sessionId, err[0] ? err : "unknown");
        return false;
    }
    return strcmp(g_serviceUserPathsSid, sid) == 0;
}

#include "main_service_crash_notice.cpp"

static bool resolve_service_user_data_paths(DWORD sessionId, char* err, size_t errSize, bool* pathsChangedOut = nullptr) {
    if (pathsChangedOut) *pathsChangedOut = false;
    if (service_user_paths_identity_matches(sessionId)) {
        return true;
    }
    HANDLE hToken = nullptr;
    if (!WTSQueryUserToken(sessionId, &hToken)) {
        set_message(err, errSize, "WTSQueryUserToken failed (error %lu)", GetLastError());
        return false;
    }
    ScopedHandle sessionToken(hToken);
    char userSid[184] = {};
    if (!service_sid_string_from_token(hToken, userSid, sizeof(userSid), err, errSize)) {
        return false;
    }
    if (g_serviceUserPathsResolved) {
        bool sameIdentity = g_serviceUserPathsSessionId == sessionId &&
            g_serviceUserPathsSid[0] &&
            strcmp(g_serviceUserPathsSid, userSid) == 0;
        if (sameIdentity) {
            return true;
        }
        char oldSidToken[32] = {};
        char newSidToken[32] = {};
        gc_log_identifier_token(g_serviceUserPathsSid, oldSidToken, sizeof(oldSidToken));
        gc_log_identifier_token(userSid, newSidToken, sizeof(newSidToken));
        debug_log("service user paths: identity changed, clearing cached paths (oldSession=%lu newSession=%lu oldSid=%s newSid=%s)\n",
            (unsigned long)g_serviceUserPathsSessionId,
            (unsigned long)sessionId,
            oldSidToken,
            newSidToken);
        clear_service_user_data_path_cache();
    }
    WCHAR profileDirW[MAX_PATH] = {};
    DWORD profileSize = ARRAY_COUNT(profileDirW);
    if (!GetUserProfileDirectoryW(hToken, profileDirW, &profileSize)) {
        set_message(err, errSize, "GetUserProfileDirectoryW failed");
        return false;
    }
    char profileDir[MAX_PATH] = {};
    if (!copy_wide_to_utf8(profileDirW, profileDir, ARRAY_COUNT(profileDir))) {
        set_message(err, errSize, "Profile path conversion failed");
        return false;
    }

    // Resolve the user's LocalAppData using the USER'S token, not the service's
    // own (SYSTEM) token.  SHGetKnownFolderPath with the user token honors
    // redirected/roaming LocalAppData (folder redirection policies), which the
    // naive "<profile>\AppData\Local" string concatenation below does not.  The
    // concatenation is kept as a fallback for the rare case where the known
    // folder cannot be resolved for the token.
    char localAppData[MAX_PATH] = {};
    PWSTR localAppDataW = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, hToken, &localAppDataW)) && localAppDataW) {
        copy_wide_to_utf8(localAppDataW, localAppData, ARRAY_COUNT(localAppData));
        CoTaskMemFree(localAppDataW);
        localAppDataW = nullptr;
    }
    if (!localAppData[0]) {
        if (FAILED(StringCchPrintfA(localAppData, ARRAY_COUNT(localAppData), "%s\\AppData\\Local", profileDir))) {
            set_message(err, errSize, "Profile path too long");
            return false;
        }
    }
    // Build all candidate paths in locals first so a path-length error or
    // refused directory (e.g., junction/reparse point) never leaves rejected
    // paths published in process-wide globals.
    char userDataDir[MAX_PATH] = {};
    char cliLogPath[MAX_PATH] = {};
    char debugLogPath[MAX_PATH] = {};
    char jsonPath[MAX_PATH] = {};
    char errorLogPath[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(userDataDir, ARRAY_COUNT(userDataDir), "%s\\Green Curve", localAppData)) ||
        FAILED(StringCchPrintfA(cliLogPath, ARRAY_COUNT(cliLogPath), "%s\\%s", userDataDir, APP_CLI_LOG_FILE)) ||
        FAILED(StringCchPrintfA(debugLogPath, ARRAY_COUNT(debugLogPath), "%s\\%s", userDataDir, APP_DEBUG_LOG_FILE)) ||
        FAILED(StringCchPrintfA(jsonPath, ARRAY_COUNT(jsonPath), "%s\\%s", userDataDir, APP_JSON_FILE)) ||
        FAILED(StringCchPrintfA(errorLogPath, ARRAY_COUNT(errorLogPath), "%s\\%s", userDataDir, APP_LOG_FILE))) {
        set_message(err, errSize, "Resolved storage paths are too long");
        return false;
    }
    // Scanned with the service's rights before the user's token takes over.
    char crashNotice[4096] = {};
    size_t crashDumps = 0, crashWerDumps = 0;
    const ServiceCrashNoticeScan crashNoticeScan = service_compose_crash_dump_notice(
        userDataDir, crashNotice, sizeof(crashNotice), &crashDumps, &crashWerDumps);
    ScopedHandle logToken(gc_debug_log_user_token(hToken));
    GcDebugLogIdentity userIdentity(logToken.valid() ? logToken.get() : nullptr, true);
    if (!userIdentity.valid() || !gc_debug_log_user_directory(userDataDir)) {
        char dirToken[32] = {};
        gc_log_path_token(userDataDir, dirToken, sizeof(dirToken));
        debug_log("service user paths: rejected user data directory (session=%lu dir=%s identityValid=%d); leaving cached paths empty\n",
            (unsigned long)sessionId, dirToken, userIdentity.valid() ? 1 : 0);
        set_message(err, errSize, "Cannot prepare the user data directory with its user's permissions");
        return false;
    }
    StringCchCopyA(g_serviceUserProfileDir, ARRAY_COUNT(g_serviceUserProfileDir), profileDir);
    StringCchCopyA(g_userDataDir, ARRAY_COUNT(g_userDataDir), userDataDir);
    StringCchCopyA(g_cliLogPath, ARRAY_COUNT(g_cliLogPath), cliLogPath);
    StringCchCopyA(g_debugLogPath, ARRAY_COUNT(g_debugLogPath), debugLogPath);
    StringCchCopyA(g_jsonPath, ARRAY_COUNT(g_jsonPath), jsonPath);
    StringCchCopyA(g_errorLogPath, ARRAY_COUNT(g_errorLogPath), errorLogPath);
    g_serviceUserPathsResolved = true;
    g_serviceUserPathsSessionId = sessionId;
    StringCchCopyA(g_serviceUserPathsSid, ARRAY_COUNT(g_serviceUserPathsSid), userSid);
    debug_log_set_route_path(g_debugLogPath, hToken);
    // Still under the user's token, and logged to the user's route.
    service_store_crash_dump_notice_as_user(g_userDataDir, crashNoticeScan, crashNotice,
        crashDumps, crashWerDumps);
    if (pathsChangedOut) *pathsChangedOut = true;
    return true;
}

static bool service_debug_env_override(bool* enabledOut) {
    if (enabledOut) *enabledOut = false;
    char value[32] = {};
    DWORD n = GetEnvironmentVariableA(APP_DEBUG_ENV, value, ARRAY_COUNT(value));
    if (n == 0) return false;
    value[ARRAY_COUNT(value) - 1] = 0;
    trim_ascii(value);
    bool enabled = true;
    if (n >= ARRAY_COUNT(value) || value[0] == 0) {
        enabled = true;
    } else if ((value[0] == '0' && value[1] == 0) ||
               ((value[0] == 'f' || value[0] == 'F') &&
                (value[1] == 'a' || value[1] == 'A') &&
                (value[2] == 'l' || value[2] == 'L') &&
                (value[3] == 's' || value[3] == 'S') &&
                (value[4] == 'e' || value[4] == 'E') &&
                value[5] == 0)) {
        enabled = false;
    }
    if (enabledOut) *enabledOut = enabled;
    return true;
}

static bool service_initial_debug_logging_enabled() {
    bool envEnabled = false;
    if (service_debug_env_override(&envEnabled)) return envEnabled;
    return SERVICE_DEBUG_DEFAULT_ENABLED != 0;
}

static GcConfigFileStamp config_file_stamp_win32(const char* path) {
    GcConfigFileStamp stamp = {};
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    if (path && path[0] &&
        gc_GetFileAttributesExUtf8(path, GetFileExInfoStandard, &data) &&
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        stamp.present = true;
        stamp.sizeHigh = (gc_u32)data.nFileSizeHigh;
        stamp.sizeLow = (gc_u32)data.nFileSizeLow;
        stamp.lastWriteLow = (gc_u32)data.ftLastWriteTime.dwLowDateTime;
        stamp.lastWriteHigh = (gc_u32)data.ftLastWriteTime.dwHighDateTime;
    }
    return stamp;
}

static volatile LONG g_serviceDebugConfigRefreshPending = 0;

static bool service_debug_config_refresh_pending() {
    return InterlockedCompareExchange(&g_serviceDebugConfigRefreshPending, 0, 0) != 0;
}

static bool debug_log_config_read_cached(const char* path, bool defaultEnabled,
    bool* enabledOut, bool* verboseOut) {
    static SRWLOCK s_lock = SRWLOCK_INIT;
    static GcDebugConfigCache s_cache = {};
    bool enabled = defaultEnabled;
    bool verbose = false;
    if (!path || !path[0]) {
        if (enabledOut) *enabledOut = enabled;
        if (verboseOut) *verboseOut = verbose;
        return true;
    }
    const GcConfigFileStamp stamp = config_file_stamp_win32(path);
    AcquireSRWLockShared(&s_lock);
    const bool hit = gc_debug_config_cache_hit(&s_cache, path, stamp, defaultEnabled);
    if (hit) {
        enabled = s_cache.enabled;
        verbose = s_cache.verbose;
    }
    ReleaseSRWLockShared(&s_lock);
    if (!hit) {
        bool readOk = !stamp.present;
        if (stamp.present) {
            HANDLE configMutex = nullptr;
            if (enter_config_storage_lock(&configMutex)) {
                auto read_int_locked = [&](const char* key, int fallback) -> int {
                    char buf[32] = {};
                    DWORD n = gc_GetPrivateProfileStringUtf8("debug", key, "",
                        buf, sizeof(buf), path);
                    if (n >= sizeof(buf) - 1) return fallback;
                    trim_ascii(buf);
                    if (!buf[0]) return fallback;
                    int parsed = fallback;
                    return parse_int_strict(buf, &parsed) ? parsed : fallback;
                };
                enabled = read_int_locked("enabled", defaultEnabled ? 1 : 0) != 0;
                verbose = read_int_locked("verbose", 0) != 0;
                leave_config_storage_lock(configMutex);
                readOk = true;
            }
        }
        if (!readOk) {
            return false;
        }
        AcquireSRWLockExclusive(&s_lock);
        gc_debug_config_cache_store(&s_cache, path, stamp, defaultEnabled,
            enabled, verbose);
        ReleaseSRWLockExclusive(&s_lock);
        if (enabled && g_debug_logging) {
            debug_log("debug log: config stamp changed; loaded [debug] enabled=%d verbose=%d (present=%d)\n",
                enabled ? 1 : 0, verbose ? 1 : 0, stamp.present ? 1 : 0);
        }
    }
    if (enabledOut) *enabledOut = enabled;
    if (verboseOut) *verboseOut = verbose;
    return true;
}

static void copy_current_config_path_locked(char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    EnterCriticalSection(&g_appLock);
    StringCchCopyA(out, outSize, g_app.configPath);
    LeaveCriticalSection(&g_appLock);
}

static bool config_file_exists() {
    char configPath[MAX_PATH] = {};
    copy_current_config_path_locked(configPath, ARRAY_COUNT(configPath));
    if (!configPath[0]) return false;
    DWORD attrs = gc_GetFileAttributesUtf8(configPath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static void clear_service_authoritative_state() {
    g_app.serviceSnapshotAuthoritative = false;
    g_app.serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_NONE;
    g_app.serviceActiveProfileSlot = 0;
    g_app.serviceLastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
    g_app.serviceLastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NONE;
    g_app.serviceAutoRestoreLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    memset(&g_app.serviceAutoApplyFailure, 0, sizeof(g_app.serviceAutoApplyFailure));
    memset(&g_app.serviceFanFault, 0, sizeof(g_app.serviceFanFault));
    g_app.serviceActiveDesiredValid = false;
    memset(&g_app.serviceActiveDesired, 0, sizeof(g_app.serviceActiveDesired));
    g_app.serviceControlStateValid = false;
    memset(&g_app.serviceControlState, 0, sizeof(g_app.serviceControlState));
    g_serviceControlStateValid = false;
    memset(&g_serviceControlState, 0, sizeof(g_serviceControlState));
    g_serviceTelemetryLastHardwarePollTickMs = 0;
    g_serviceTelemetryLastPollSource[0] = 0;
    applied_clear_curve_point_origins();
#ifndef GREEN_CURVE_SERVICE_BINARY
    sync_applied_profile_from_service_metadata();
#endif
}

static int format_log_timestamp_prefix(char* out, size_t outSize) {
    if (!out || outSize == 0) return 0;
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    HRESULT hr = StringCchPrintfA(out, outSize,
        "[%04u-%02u-%02u %02u:%02u:%02u.%03u] ",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds);
    if (FAILED(hr)) {
        out[0] = 0;
        return 0;
    }
    return (int)strlen(out);
}


static void set_default_config_path() {
    // g_app.configPath is read by pipe workers (refresh_service_debug_logging_
    // from_config), by the lifecycle worker, and by the redaction sites, while
    // it is written here.  Resolution does file I/O and a legacy copy, so the
    // lock is NOT held across any of it: resolve into a local, then publish the
    // finished string under the lock in one copy.  A half-written path would
    // otherwise reach gc_log_path_token() and produce a fingerprint of a
    // truncated path.
    EnterCriticalSection(&g_appLock);
    bool alreadyResolved = g_app.configPath[0] != 0;
    LeaveCriticalSection(&g_appLock);
    if (alreadyResolved) return;

    char err[256] = {};
    if (!resolve_data_paths(err, sizeof(err))) {
        // FAIL CLOSED: do NOT fall back to a config.ini next to the executable.
        // That fallback historically created a stray, dysfunctional config file
        // beside the binaries (admin/SYSTEM-owned in %ProgramFiles%, or inside an
        // admin's user profile) that the GUI never reads and that can shadow the
        // real per-user config via the legacy-import read below. Writing beside
        // the binary is never correct, so we leave configPath empty and surface
        // the resolution failure to the caller instead of silently misplacing the
        // file. Logging/debug-log paths may still resolve independently.
        debug_log("config path resolution failed, refusing to fall back to a "
            "config.ini beside the executable: %s\n", err[0] ? err : "unknown");
        invalidate_tray_profile_cache();
        return;
    }

    char resolved[MAX_PATH] = {};
    StringCchPrintfA(resolved, ARRAY_COUNT(resolved), "%s\\%s", g_userDataDir, CONFIG_FILE_NAME);

    // Legacy one-time import (READ ONLY): if a config.ini exists beside the
    // executable from a very old portable install AND the user has no config yet,
    // copy it into the user's real config location. This branch only ever reads
    // the beside-binary file; it never creates one.
    char exeConfigPath[MAX_PATH] = {};
    gc_GetModuleFileNameUtf8(nullptr, exeConfigPath, ARRAY_COUNT(exeConfigPath));
    char* slash = strrchr(exeConfigPath, '\\');
    if (!slash) slash = strrchr(exeConfigPath, '/');
    if (slash) {
        slash[1] = 0;
        StringCchCatA(exeConfigPath, ARRAY_COUNT(exeConfigPath), CONFIG_FILE_NAME);
        DWORD legacyAttrs = gc_GetFileAttributesUtf8(exeConfigPath);
        DWORD currentAttrs = gc_GetFileAttributesUtf8(resolved);
        if (legacyAttrs != INVALID_FILE_ATTRIBUTES && currentAttrs == INVALID_FILE_ATTRIBUTES) {
            gc_CopyFileUtf8(exeConfigPath, resolved, TRUE);
        }
    }

    // Publish last, under the lock, and only if nothing beat us to it.  The
    // legacy copy above used the local so this assignment is a single copy.
    EnterCriticalSection(&g_appLock);
    if (!g_app.configPath[0]) {
        StringCchCopyA(g_app.configPath, ARRAY_COUNT(g_app.configPath), resolved);
    }
    LeaveCriticalSection(&g_appLock);

    invalidate_tray_profile_cache();
}

// Per-tick steady-state detail (debug_log_steady_state_policy.h).  Both
// processes call this after deciding g_debug_logging; verbose never outlives
// logging itself.  The transition is logged once, so a log says which mode it
// was written in.
//
// Both [debug] enabled and [debug] verbose share one path+stamp cache
// (debug_log_config_read_cached) so non-telemetry pipe requests never take the
// cross-session config mutex when config.ini has not changed, while steady-
// state SERVICE_CMD_GET_TELEMETRY skips this refresh altogether.
static void refresh_debug_log_verbose() {
    char value[32] = {};
    DWORD n = GetEnvironmentVariableA(APP_DEBUG_ENV, value, ARRAY_COUNT(value));
    bool envVerbose = n > 0 && n < ARRAY_COUNT(value) &&
        gc_log_steady::env_value_requests_verbose(value);
    bool configVerbose = g_debug_log_verbose;
    bool readSucceeded = true;
    if (g_debug_logging && !envVerbose) {
        const bool defaultEnabled = app_is_service_process()
            ? (SERVICE_DEBUG_DEFAULT_ENABLED != 0)
            : (APP_DEBUG_DEFAULT_ENABLED != 0);
        char configPath[MAX_PATH] = {};
        copy_current_config_path_locked(configPath, ARRAY_COUNT(configPath));
        readSucceeded = debug_log_config_read_cached(configPath,
            defaultEnabled, nullptr, &configVerbose);
        if (!readSucceeded) {
            debug_log_on_change("debug log: config lock unavailable while refreshing verbose mode; preserving current state (verbose=%d)\n",
                g_debug_log_verbose ? 1 : 0);
        }
    }
    bool verbose = false;
    gc_debug_config_resolve_after_read(true, g_debug_logging, envVerbose,
        readSucceeded, g_debug_logging, configVerbose,
        g_debug_logging, g_debug_log_verbose, nullptr, &verbose);
    if (verbose == g_debug_log_verbose) return;
    g_debug_log_verbose = verbose;
    debug_log("debug log: per-tick verbose detail %s (env=%d config=%d); steady-state lines otherwise summarize every %llu s\n",
        verbose ? "ON" : "OFF", envVerbose ? 1 : 0, configVerbose ? 1 : 0,
        (unsigned long long)(gc_log_steady::kSummaryIntervalMs / 1000ull));
}

static void refresh_service_debug_logging_from_config() {
    if (!app_is_service_process()) return;
    bool envEnabled = false;
    bool haveEnv = service_debug_env_override(&envEnabled);
    char value[32] = {};
    DWORD n = GetEnvironmentVariableA(APP_DEBUG_ENV, value, ARRAY_COUNT(value));
    bool envVerbose = n > 0 && n < ARRAY_COUNT(value) &&
        gc_log_steady::env_value_requests_verbose(value);
    bool configEnabled = g_debug_logging;
    bool configVerbose = g_debug_log_verbose;
    bool readSucceeded = true;
    if (gc_debug_config_needs_disk_probe(haveEnv, envEnabled, envVerbose)) {
        char configPath[MAX_PATH] = {};
        copy_current_config_path_locked(configPath, ARRAY_COUNT(configPath));
        readSucceeded = debug_log_config_read_cached(configPath,
            SERVICE_DEBUG_DEFAULT_ENABLED != 0, &configEnabled, &configVerbose);
    }
    InterlockedExchange(&g_serviceDebugConfigRefreshPending,
        readSucceeded ? 0 : 1);
    if (!readSucceeded) {
        debug_log_on_change("debug log: config lock unavailable while refreshing [debug]; preserving state (enabled=%d verbose=%d) and retrying\n",
            g_debug_logging ? 1 : 0, g_debug_log_verbose ? 1 : 0);
    }
    bool newDebugLogging = g_debug_logging;
    bool newVerbose = g_debug_log_verbose;
    gc_debug_config_resolve_after_read(haveEnv, envEnabled, envVerbose,
        readSucceeded, configEnabled, configVerbose,
        g_debug_logging, g_debug_log_verbose,
        &newDebugLogging, &newVerbose);
    if (newDebugLogging != g_debug_logging) {
        if (!newDebugLogging) {
            debug_log("debug log: disabled by %s (env=%d config=%d)\n",
                haveEnv ? "environment" : "config",
                haveEnv ? (envEnabled ? 1 : 0) : -1, configEnabled ? 1 : 0);
            g_debug_logging = false;
            close_debug_log_file();
        } else {
            g_debug_logging = true;
            debug_log("debug log: enabled by %s (env=%d config=%d)\n",
                haveEnv ? "environment" : "config",
                haveEnv ? (envEnabled ? 1 : 0) : -1, configEnabled ? 1 : 0);
        }
    } else if (!g_debug_logging) {
        close_debug_log_file();
    }
    if (newVerbose != g_debug_log_verbose) {
        g_debug_log_verbose = newVerbose;
        debug_log("debug log: per-tick verbose detail %s (env=%d config=%d); steady-state lines otherwise summarize every %llu s\n",
            newVerbose ? "ON" : "OFF", envVerbose ? 1 : 0, configVerbose ? 1 : 0,
            (unsigned long long)(gc_log_steady::kSummaryIntervalMs / 1000ull));
    }
}
