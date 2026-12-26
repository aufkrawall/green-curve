// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "log_redaction_policy.h"
#include "service_runtime_lock_holder.h"

// Driver-recovery monitoring, runtime serialization, and caller/session identity.

// ---- NVML close helper (used by the VEH) ----
//
// GPU driver-recovery itself is handled by restarting the service process
// (see launch_recovery_thread() below).  The only NVML teardown that still
// runs in-process is this no-shutdown close, invoked by the VEH so a stale-
// handle access violation does not leave dangling function pointers before
// the process exits and the SCM relaunches a fresh, clean instance.

// Close NVML WITHOUT calling nvmlShutdown — this can hang at 100% CPU on
// a dead/stale driver instance.  Just FreeLibrary the module and zero all
// pointers.  The no-log helper is also used from the VEH, where taking the
// debug-log lock would be unsafe.
static void service_close_nvml_without_shutdown() {
    g_app.nvmlReady = false;
    g_app.nvmlDevice = nullptr;
    if (g_nvml) {
        HMODULE oldMod = g_nvml;
        g_nvml = nullptr;
        memset(&g_nvml_api, 0, sizeof(g_nvml_api));
        FreeLibrary(oldMod);
    } else {
        memset(&g_nvml_api, 0, sizeof(g_nvml_api));
    }
}


// ---- GPU driver-recovery: recover by restarting the service process ----
//
// In-process reload of nvml.dll / nvapi64.dll after a GPU device reconnect or an
// in-place driver upgrade is unreliable: the NVIDIA user-mode DLLs stay mapped
// (driver-pinned, with live worker threads), so FreeLibrary does not unmap them
// and a subsequent LoadLibrary returns the OLD image; nvmlInit then reports
// ALREADY_INITIALIZED and hands back a device handle bound to the dead driver
// instance.  NvAPI is entangled with the process-global NVIDIA UMD stack, which
// cannot be force-reloaded and must version-match the kernel driver.  The only
// state that reliably re-binds a version-matched UMD to the new kernel driver is
// a FRESH PROCESS.
//
// So every recovery trigger (an exact selected-GPU arrival, with or without a
// removal -- service_selected_gpu_arrival_action() -- a VEH-caught stale-handle
// access violation, or a fan-pulse wedge) requests a controlled service
// restart.  request_service_restart()
// snapshots the active OC/fan profile, records the restart for loop protection,
// launches a nonce-bound helper and commits the dedicated clean exit. Only
// that helper may demand-start a fresh process with the validated continuation.
// The function keeps its historical name because all four trigger call sites
// already call it.
static void launch_recovery_thread() {
    request_service_restart("GPU driver recovery (device reconnect / driver upgrade / TDR)");
}

// The VEH may not log; report its first claimed driver fault once, from here.
static void service_log_vectored_driver_fault_once() {
    if (InterlockedCompareExchange(&g_nvmlVehFaultRecordState, 2, 2) != 2) return;
    if (InterlockedExchange(&g_nvmlVehFaultLogged, 1) != 0) return;
    char line[224] = {};
    gc_veh_driver_fault_format(&g_nvmlVehFaultRecord,
        (long)InterlockedExchangeAdd(&g_nvmlCrashCount, 0), line, sizeof(line));
    debug_log("%s\n", line);
}

static void service_maybe_launch_recovery_from_main_loop(const char* source) {
    service_log_vectored_driver_fault_once();
    bool deviceWasRemoved = false;
    bool pendingRecovery = false;
    EnterCriticalSection(&g_appLock);
    if (g_app.deviceRemoved) deviceWasRemoved = true;
    if (g_app.pendingDeviceRecovery) pendingRecovery = true;
    LeaveCriticalSection(&g_appLock);
    if (deviceWasRemoved) return;

    LONG crashCount = g_nvmlCrashCount;
    if (crashCount <= 0 && !pendingRecovery) return;

    debug_log("service recovery monitor: %s requesting service restart for driver recovery (crashCount=%ld pending=%d)\n",
        source && source[0] ? source : "main loop",
        (long)crashCount,
        pendingRecovery ? 1 : 0);
    launch_recovery_thread();
}

static void service_capture_owner_identity(const char* user, DWORD sessionId) {
    // This runs on the LIFECYCLE worker, not under the pipe dispatch lock, while
    // populate_service_snapshot() reads these fields from any of the six pipe
    // workers under g_appLock.  The two are genuinely concurrent -- a logon
    // handoff with the GUI polling is enough -- so the write belongs under the
    // same lock the reader uses.  Without it a 256-byte non-atomic char array is
    // read while it is being rewritten: torn text, a username paired with
    // another session's id, and formally undefined behaviour.  Nothing here
    // decides authorization; it is the "service is owned by ..." display text
    // and its persisted copy.
    EnterCriticalSection(&g_appLock);
    g_app.backgroundServiceOwnerUser[0] = 0;
    if (user && user[0]) {
        StringCchCopyA(g_app.backgroundServiceOwnerUser, ARRAY_COUNT(g_app.backgroundServiceOwnerUser), user);
    }
    g_app.backgroundServiceOwnerSessionId = sessionId;
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli = {};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    g_app.backgroundServiceOwnerUtcMs = uli.QuadPart / 10000ULL;
    LeaveCriticalSection(&g_appLock);
}

static bool ensure_service_runtime_lock() {
    if (g_serviceRuntimeLock) return true;
    g_serviceRuntimeLock = CreateMutexA(nullptr, FALSE, nullptr);
    if (!g_serviceRuntimeLock) {
        DWORD createError = GetLastError();
        debug_log("service runtime serialization: FATAL mutex creation failed (error=%lu)\n",
            createError);
        SetLastError(createError);
    }
    return g_serviceRuntimeLock != nullptr;
}

// Who holds the runtime lock (service_runtime_lock_holder.h). Written only by
// the owning thread while it holds the mutex; read without a lock by a state
// read whose wait expired and by the wedge watchdog.
static ServiceRuntimeLockHolderRecord g_serviceRuntimeLockHolder = {};
// What this thread is, published as the holder when it takes the lock. Thread
// entry points name themselves; a call site that knows more names a single
// acquisition with lock_service_runtime_as(). A string literal, always.
static thread_local const char* t_serviceRuntimeLockRole = nullptr;

struct ServiceRuntimeLockRoleScope {
    explicit ServiceRuntimeLockRoleScope(const char* role)
        : previous(t_serviceRuntimeLockRole) {
        t_serviceRuntimeLockRole = role;
    }
    ~ServiceRuntimeLockRoleScope() { t_serviceRuntimeLockRole = previous; }
    ServiceRuntimeLockRoleScope(const ServiceRuntimeLockRoleScope&) = delete;
    ServiceRuntimeLockRoleScope& operator=(const ServiceRuntimeLockRoleScope&) = delete;
    const char* previous;
};

static void service_runtime_lock_set_thread_role(const char* role) {
    t_serviceRuntimeLockRole = role;
}

// The one place an acquisition is recorded; the caller owns the mutex. Only
// the outermost acquisition publishes, so a nested lock keeps the original
// holder and its start time.
static void service_runtime_lock_note_acquired() {
    DWORD currentThreadId = GetCurrentThreadId();
    if (g_serviceRuntimeLockOwnerThreadId == currentThreadId) {
        g_serviceRuntimeLockDepth++;
        return;
    }
    g_serviceRuntimeLockOwnerThreadId = currentThreadId;
    g_serviceRuntimeLockDepth = 1;
    service_runtime_lock_holder_publish(&g_serviceRuntimeLockHolder,
        t_serviceRuntimeLockRole, (uint32_t)currentThreadId, GetTickCount64());
}

static ServiceRuntimeLockHolderView service_runtime_lock_holder_now() {
    return service_runtime_lock_holder_read(&g_serviceRuntimeLockHolder);
}

static void service_runtime_lock_describe_holder(char* out, size_t outSize) {
    service_runtime_lock_holder_describe(out, outSize,
        service_runtime_lock_holder_now(), GetTickCount64());
}

// The holder as a printf argument: `service_runtime_lock_holder_text().text`
// lives until the end of the full expression, i.e. the debug_log() call. The
// wedge watchdog uses it so a stuck fan pulse and a pulse queued behind some
// other holder that stopped moving can be told apart in the log.
struct ServiceRuntimeLockHolderText { char text[128]; };
static ServiceRuntimeLockHolderText service_runtime_lock_holder_text() {
    ServiceRuntimeLockHolderText out = {};
    service_runtime_lock_describe_holder(out.text, sizeof(out.text));
    return out;
}

[[noreturn]] static void service_runtime_lock_fail_closed(
    const char* operation, DWORD error) {
    InterlockedExchange(&g_serviceClientRequestsReady, 0);
    service_latch_auto_restore_lockout(
        SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
        "service runtime serialization failed");
    debug_log("service runtime serialization: FATAL %s failed (error=%lu); terminating without another hardware write\n",
        operation && operation[0] ? operation : "operation",
        (unsigned long)error);
    ExitProcess(ERROR_PROCESS_ABORTED);
}

[[noreturn]] static void service_runtime_mutex_abandoned(
    const char* operation) {
    // WAIT_ABANDONED grants ownership to this thread.  Never expose that
    // inconsistent protected state to another hardware caller.  A VEH marker
    // recorded before the faulting thread exited is the only evidence that
    // authorizes the nonce-bound recovery coordinator; an unexplained
    // abandonment remains a sticky, ordinary fail-closed stop.
    bool corroborated = InterlockedExchangeAdd(&g_nvmlVhCrashed, 0) != 0 &&
        InterlockedExchangeAdd(&g_nvmlCrashCount, 0) > 0;
    InterlockedExchange(&g_serviceRuntimeLockPoisoned, 1);
    if (corroborated) {
        InterlockedExchange(&g_serviceRuntimePoisonCorroborated, 1);
        service_log_vectored_driver_fault_once();
    }
    InterlockedExchange(&g_serviceClientRequestsReady, 0);
    // The record still names the thread that died owning the mutex: the one
    // fact this line can add. Read and clear it while this thread owns it.
    char lastHolder[128] = {};
    service_runtime_lock_describe_holder(lastHolder, sizeof(lastHolder));
    service_runtime_lock_holder_clear(&g_serviceRuntimeLockHolder);
    // Cleared while this thread still owns the mutex, so no later owner's
    // bookkeeping can be overwritten.
    g_serviceRuntimeLockOwnerThreadId = 0;
    g_serviceRuntimeLockDepth = 0;
    ReleaseMutex(g_serviceRuntimeLock);
    debug_log("service runtime serialization: %s observed abandoned mutex (VEH-corroborated=%d, last holder: %s); hardware gate is permanently closed for this process\n",
        operation && operation[0] ? operation : "wait",
        corroborated ? 1 : 0, lastHolder);

    if (GetCurrentThreadId() == g_serviceMainThreadId) {
        service_emergency_restart_from_poisoned_runtime(
            corroborated
                ? "VEH-corroborated stale-driver mutex abandonment"
                : "unexplained runtime mutex abandonment",
            corroborated);
    }
    // Only the service main thread may prepare/commit the helper.  Wake it and
    // retire this worker before it can continue from an acquisition whose
    // protected invariants are no longer trustworthy.
    if (g_serviceMainWakeEvent) SetEvent(g_serviceMainWakeEvent);
    ExitThread(ERROR_ABANDONED_WAIT_0);
    __builtin_unreachable();
}

[[noreturn]] static void service_runtime_reject_poisoned_acquisition(
    const char* operation, bool ownsMutex) {
    // Owner, depth and holder record belong to whoever holds the lock: this
    // acquisition was never recorded, and a thread that holds it from an
    // outer level keeps holding it until it exits (the next acquirer then
    // sees WAIT_ABANDONED). Zeroing them here, from a thread that usually
    // does not own the mutex at all, made a wedged holder that came back fail
    // its own release as "unbalanced", latch a lockout and exit the process
    // with the wrong code under a controlled restart.
    if (ownsMutex && g_serviceRuntimeLock) {
        ReleaseMutex(g_serviceRuntimeLock);
    }
    InterlockedExchange(&g_serviceClientRequestsReady, 0);
    bool corroborated = InterlockedExchangeAdd(
        &g_serviceRuntimePoisonCorroborated, 0) != 0;
    debug_log("service runtime serialization: rejected %s after runtime mutex poison; no hardware operation may continue\n",
        operation && operation[0] ? operation : "acquisition");
    if (GetCurrentThreadId() == g_serviceMainThreadId) {
        service_emergency_restart_from_poisoned_runtime(
            corroborated ? "corroborated poisoned runtime" :
                "uncorroborated poisoned runtime",
            corroborated);
    }
    if (g_serviceMainWakeEvent) SetEvent(g_serviceMainWakeEvent);
    ExitThread(ERROR_PROCESS_ABORTED);
    __builtin_unreachable();
}

static void lock_service_runtime() {
    if (InterlockedExchangeAdd(&g_serviceRuntimeLockPoisoned, 0) != 0) {
        service_runtime_reject_poisoned_acquisition("blocking acquisition", false);
    }
    if (!ensure_service_runtime_lock()) {
        service_runtime_lock_fail_closed("mutex creation", GetLastError());
    }
    DWORD waitResult = WaitForSingleObject(g_serviceRuntimeLock, INFINITE);
    if (waitResult == WAIT_ABANDONED) {
        service_runtime_mutex_abandoned("blocking wait");
    }
    if (waitResult != WAIT_OBJECT_0) {
        service_runtime_lock_fail_closed("mutex wait",
            waitResult == WAIT_FAILED ? GetLastError() : waitResult);
    }
    if (InterlockedExchangeAdd(&g_serviceRuntimeLockPoisoned, 0) != 0) {
        service_runtime_reject_poisoned_acquisition(
            "blocking acquisition", true);
    }
    service_runtime_lock_note_acquired();
}

// One acquisition under a name more specific than the thread's own, e.g. the
// lifecycle worker's "logon apply". The name is captured when the lock is
// taken, so the scope only has to span the acquisition.
static void lock_service_runtime_as(const char* role) {
    ServiceRuntimeLockRoleScope scope(role);
    lock_service_runtime();
}

// Timed variant: returns true if the lock was acquired, false on timeout.
// Same recursive ownership tracking as lock_service_runtime().  Used by the
// pipe server's state reads so a long holder -- an Apply, a lifecycle write, a
// fan pulse stuck in the driver -- cannot stall them; on a timeout the record
// above says who that holder is.
static bool try_lock_service_runtime(DWORD timeoutMs) {
    if (InterlockedExchangeAdd(&g_serviceRuntimeLockPoisoned, 0) != 0) {
        service_runtime_reject_poisoned_acquisition("timed acquisition", false);
    }
    if (!ensure_service_runtime_lock()) return false;
    DWORD waitResult = WaitForSingleObject(g_serviceRuntimeLock, timeoutMs);
    if (waitResult == WAIT_ABANDONED) {
        service_runtime_mutex_abandoned("timed wait");
    }
    if (waitResult == WAIT_OBJECT_0) {
        if (InterlockedExchangeAdd(&g_serviceRuntimeLockPoisoned, 0) != 0) {
            service_runtime_reject_poisoned_acquisition(
                "timed acquisition", true);
        }
        service_runtime_lock_note_acquired();
        return true;
    }
    return false;
}

static void unlock_service_runtime() {
    DWORD currentThreadId = GetCurrentThreadId();
    if (!g_serviceRuntimeLock ||
        g_serviceRuntimeLockOwnerThreadId != currentThreadId ||
        g_serviceRuntimeLockDepth == 0) {
        service_runtime_lock_fail_closed("unbalanced mutex release",
            ERROR_INVALID_OWNER);
    }
    g_serviceRuntimeLockDepth--;
    if (g_serviceRuntimeLockDepth == 0) {
        g_serviceRuntimeLockOwnerThreadId = 0;
        // Still the owner here, so the next owner's publish comes after this.
        service_runtime_lock_holder_clear(&g_serviceRuntimeLockHolder);
    }
    if (!ReleaseMutex(g_serviceRuntimeLock)) {
        service_runtime_lock_fail_closed("mutex release", GetLastError());
    }
    // The gate moved: whatever held it finished without hanging.
    service_note_hardware_progress();
}

static bool service_runtime_lock_held_by_current_thread() {
    return g_serviceRuntimeLockOwnerThreadId == GetCurrentThreadId() && g_serviceRuntimeLockDepth > 0;
}

static bool get_active_interactive_session_id(DWORD* sessionIdOut) {
    if (sessionIdOut) *sessionIdOut = (DWORD)-1;

    // WTSGetActiveConsoleSessionId identifies the console attachment, not a
    // token-ready logged-on user.  During a console attach/logon transition it
    // can therefore name a session that is not yet WTSActive; selecting it
    // blindly makes a session-change worker give up on WTSQueryUserToken and
    // miss the only logon event.  Enumerate state once, prefer the console only
    // when it is actually active, then fall back to an active RDP session.
    DWORD consoleSessionId = WTSGetActiveConsoleSessionId();
    PWTS_SESSION_INFOA sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsA(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) {
        // Console attachment is not proof of WTSActive state.  Returning it on
        // enumeration failure can authorize a disconnected console account
        // while another interactive session is active.  Lifecycle callers keep
        // their identity pending and retry on the next real session cue.
        debug_log("active session: WTSEnumerateSessions failed (error=%lu); failing closed until a session cue\n",
            GetLastError());
        return false;
    }

    DWORD fallbackActiveSessionId = (DWORD)-1;
    bool found = false;
    for (DWORD i = 0; i < count; i++) {
        if (sessions[i].State == WTSActive) {
            if (sessions[i].SessionId == consoleSessionId) {
                if (sessionIdOut) *sessionIdOut = consoleSessionId;
                found = true;
                break;
            }
            if (fallbackActiveSessionId == (DWORD)-1) {
                fallbackActiveSessionId = sessions[i].SessionId;
            }
        }
    }
    WTSFreeMemory(sessions);
    if (!found && fallbackActiveSessionId != (DWORD)-1) {
        if (sessionIdOut) *sessionIdOut = fallbackActiveSessionId;
        found = true;
    }
    return found;
}

static bool get_token_sam_name(HANDLE token, char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    if (!token) return false;

    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) return false;

    TOKEN_USER* user = (TOKEN_USER*)malloc(needed);
    if (!user) return false;

    DWORD actualNeeded = needed;
    if (!GetTokenInformation(token, TokenUser, user, needed, &actualNeeded)) {
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && actualNeeded > needed) {
            free(user);
            user = (TOKEN_USER*)malloc(actualNeeded);
            if (!user) return false;
            if (!GetTokenInformation(token, TokenUser, user, actualNeeded, &actualNeeded)) {
                free(user);
                return false;
            }
        } else {
            free(user);
            return false;
        }
    }

    WCHAR name[256] = {};
    WCHAR domain[256] = {};
    DWORD nameLen = ARRAY_COUNT(name);
    DWORD domainLen = ARRAY_COUNT(domain);
    SID_NAME_USE use = SidTypeUnknown;
    bool ok = false;
    if (LookupAccountSidW(nullptr, user->User.Sid, name, &nameLen, domain, &domainLen, &use)) {
        WCHAR sam[512] = {};
        if (domain[0]) ok = SUCCEEDED(StringCchPrintfW(sam, ARRAY_COUNT(sam), L"%ls\\%ls", domain, name));
        else ok = SUCCEEDED(StringCchCopyW(sam, ARRAY_COUNT(sam), name));
        if (ok) ok = copy_wide_to_ansi(sam, out, (int)outSize);
    }

    free(user);
    return ok;
}

// True if `token`'s user is a member of BUILTIN\Administrators.  Matches even
// when the group is USE_FOR_DENY_ONLY (an unelevated admin's UAC-filtered token
// carries Administrators deny-only), so this answers "is this account a machine
// administrator" independent of the current elevation state.
static bool token_is_local_admin(HANDLE token) {
    if (!token) return false;
    BYTE adminSid[SECURITY_MAX_SID_SIZE] = {};
    DWORD sidLen = sizeof(adminSid);
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &sidLen)) return false;
    DWORD len = 0;
    GetTokenInformation(token, TokenGroups, nullptr, 0, &len);
    if (len == 0) return false;
    TOKEN_GROUPS* groups = (TOKEN_GROUPS*)malloc(len);
    if (!groups) return false;
    bool isAdmin = false;
    if (GetTokenInformation(token, TokenGroups, groups, len, &len)) {
        for (DWORD i = 0; i < groups->GroupCount; i++) {
            if (groups->Groups[i].Sid && EqualSid(groups->Groups[i].Sid, adminSid)) {
                isAdmin = true;
                break;
            }
        }
    }
    free(groups);
    return isAdmin;
}

bool current_user_is_local_admin() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    bool isAdmin = token_is_local_admin(token);
    CloseHandle(token);
    return isAdmin;
}

// Is the interactive user of `sessionId` a machine administrator?  Queries the
// session's primary token (the SYSTEM service has the privilege) and reuses the
// deny-only-aware token_is_local_admin.  Used to enforce the shared-only policy
// on the service-side logon auto-apply, mirroring the SERVICE_CMD_APPLY caller
// admin check so all apply paths agree on "who is an admin".
static bool service_session_user_is_local_admin(DWORD sessionId) {
    if (sessionId == (DWORD)-1) return false;
    HANDLE token = nullptr;
    if (!WTSQueryUserToken(sessionId, &token)) return false;
    bool isAdmin = token_is_local_admin(token);
    CloseHandle(token);
    return isAdmin;
}

static bool token_integrity_level_rid(HANDLE token, DWORD* ridOut) {
    if (ridOut) *ridOut = 0;
    if (!token || !ridOut) return false;
    DWORD needed = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &needed);
    if (needed == 0) return false;
    HeapBuffer buffer(needed);
    if (!buffer) return false;
    if (!GetTokenInformation(token, TokenIntegrityLevel, buffer, needed,
            &needed)) {
        return false;
    }
    TOKEN_MANDATORY_LABEL* label = (TOKEN_MANDATORY_LABEL*)(unsigned char*)buffer;
    DWORD count = *GetSidSubAuthorityCount(label->Label.Sid);
    if (count == 0) return false;
    *ridOut = *GetSidSubAuthority(label->Label.Sid, count - 1);
    return true;
}

class ScopedPipeClientImpersonation {
public:
    explicit ScopedPipeClientImpersonation(HANDLE pipe)
        : active_(pipe && ImpersonateNamedPipeClient(pipe) != FALSE) {}
    ~ScopedPipeClientImpersonation() {
        if (active_ && !RevertToSelf()) {
            fail_closed_revert("RAII", GetLastError());
        }
    }
    bool active() const { return active_; }
    bool revert() {
        if (!active_) return true;
        if (!RevertToSelf()) {
            fail_closed_revert("explicit", GetLastError());
            return false;
        }
        active_ = false;
        return true;
    }
    ScopedPipeClientImpersonation(const ScopedPipeClientImpersonation&) = delete;
    ScopedPipeClientImpersonation& operator=(
        const ScopedPipeClientImpersonation&) = delete;
private:
    static void fail_closed_revert(const char* site, DWORD error) {
        // Never allow a LocalSystem service thread to continue executing under
        // an un-reverted client impersonation token.
        OutputDebugStringA("[GreenCurve] FATAL: pipe client impersonation RevertToSelf failed; terminating\n");
        debug_log("service auth: FATAL %s RevertToSelf failed error=%lu; terminating\n",
            site, (unsigned long)error);
        TerminateProcess(GetCurrentProcess(), ERROR_CANNOT_IMPERSONATE);
        ExitProcess(ERROR_CANNOT_IMPERSONATE);
    }
    bool active_;
};

static bool get_pipe_client_identity(HANDLE pipe, char* userOut,
    size_t userOutSize, DWORD* sessionIdOut, DWORD* pidOut, bool* isAdminOut,
    ServiceLifecycleIdentity* lifecycleIdentityOut, DWORD* integrityRidOut,
    HANDLE* duplicatedTokenOut, char* err, size_t errSize) {
    if (isAdminOut) *isAdminOut = false;
    if (lifecycleIdentityOut) {
        memset(lifecycleIdentityOut, 0, sizeof(*lifecycleIdentityOut));
    }
    if (userOut && userOutSize > 0) userOut[0] = 0;
    if (sessionIdOut) *sessionIdOut = (DWORD)-1;
    if (pidOut) *pidOut = 0;
    if (integrityRidOut) *integrityRidOut = 0;
    if (duplicatedTokenOut) *duplicatedTokenOut = nullptr;
    if (!pipe) {
        set_message(err, errSize, "Invalid service pipe handle");
        return false;
    }

    ULONG clientPid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &clientPid) || clientPid == 0) {
        set_message(err, errSize, "Failed determining service client process");
        return false;
    }
    if (pidOut) *pidOut = (DWORD)clientPid;

    // Bind authorization to the token attached to this exact pipe connection.
    // Looking the PID up later leaves a lifetime/PID-reuse gap between the pipe
    // kernel object and OpenProcess/OpenProcessToken.
    ScopedPipeClientImpersonation impersonation(pipe);
    if (!impersonation.active()) {
        set_message(err, errSize,
            "Failed impersonating the connected service client (error %lu)",
            GetLastError());
        return false;
    }
    HANDLE threadToken = nullptr;
    bool opened = OpenThreadToken(GetCurrentThread(),
        TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE,
        &threadToken) != FALSE;
    DWORD openError = opened ? ERROR_SUCCESS : GetLastError();
    if (!impersonation.revert()) {
        if (threadToken) CloseHandle(threadToken);
        set_message(err, errSize,
            "Failed reverting service client impersonation (error %lu)",
            GetLastError());
        return false;
    }
    if (!opened) {
        set_message(err, errSize,
            "Failed opening connected service client token (error %lu)",
            openError);
        return false;
    }

    HANDLE token = nullptr;
    if (!DuplicateTokenEx(threadToken, TOKEN_QUERY | TOKEN_IMPERSONATE,
            nullptr, SecurityImpersonation, TokenImpersonation, &token)) {
        DWORD error = GetLastError();
        CloseHandle(threadToken);
        set_message(err, errSize,
            "Failed duplicating connected service client token (error %lu)",
            error);
        return false;
    }
    CloseHandle(threadToken);

    DWORD sessionId = (DWORD)-1;
    DWORD returned = 0;
    DWORD integrityRid = 0;
    if (!GetTokenInformation(token, TokenSessionId, &sessionId,
            sizeof(sessionId), &returned) ||
        !token_integrity_level_rid(token, &integrityRid)) {
        CloseHandle(token);
        set_message(err, errSize,
            "Failed resolving connected service client token metadata");
        return false;
    }
    if (sessionIdOut) *sessionIdOut = sessionId;
    if (integrityRidOut) *integrityRidOut = integrityRid;

    ServiceLifecycleIdentity lifecycleIdentity = {};
    bool ok = get_token_sam_name(token, userOut, userOutSize) &&
        service_identity_from_token(token, sessionId, &lifecycleIdentity,
            err, errSize);
    if (ok && isAdminOut) *isAdminOut = token_is_local_admin(token);
    if (!ok) {
        CloseHandle(token);
        set_message(err, errSize, "Failed resolving service client identity");
        return false;
    }
    if (duplicatedTokenOut) {
        *duplicatedTokenOut = token;
    } else {
        CloseHandle(token);
    }
    if (lifecycleIdentityOut) *lifecycleIdentityOut = lifecycleIdentity;
    return true;
}

// Capture the connected client's identity by impersonating it briefly and
// duplicating its token. Legal ONLY after at least one completed read on the
// pipe -- pre-read impersonation fails with ERROR_CANNOT_IMPERSONATE (1368),
// which is exactly what the 2026-08-22 live regression demonstrated. The
// transport's header probe provides that mandatory first read. No
// authorization decision happens here: callers run the session rule below and
// all command policy after the full request has been read and validated.
static bool service_capture_pipe_client_identity(HANDLE pipe,
    char* callerUserOut, size_t callerUserOutSize, DWORD* callerSessionIdOut,
    DWORD* callerPidOut, bool* callerIsAdminOut,
    ServiceLifecycleIdentity* lifecycleIdentityOut, DWORD* integrityRidOut,
    HANDLE* duplicatedTokenOut, char* err, size_t errSize) {
    return get_pipe_client_identity(pipe, callerUserOut, callerUserOutSize,
        callerSessionIdOut, callerPidOut, callerIsAdminOut,
        lifecycleIdentityOut, integrityRidOut, duplicatedTokenOut, err,
        errSize);
}

// Active-session rule for a captured identity. The scheduled settings-free
// handoff may arrive before its session is WTS-active; the lifecycle worker
// retains this exact token identity and rechecks active-session ownership
// immediately before any write, so that path intentionally skips this rule
// (requireActiveSession == false). Rejecting it here would recreate the
// startup timing bug.
static bool service_captured_identity_passes_session_rule(
    const ServiceLifecycleIdentity* lifecycleIdentity, DWORD callerSessionId,
    bool requireActiveSession, const char* source, char* err, size_t errSize) {
    if (!requireActiveSession) {
        char lifecycleUserToken[32] = {};
        char lifecycleAuthToken[32] = {};
        gc_log_identifier_token(lifecycleIdentity->sid, lifecycleUserToken,
                                sizeof(lifecycleUserToken));
        gc_log_u64_token(lifecycleIdentity->authenticationId,
                         lifecycleAuthToken, sizeof(lifecycleAuthToken));
        debug_log("service auth: accepted settings-free lifecycle handoff before active-session gating session=%lu user=%s auth=%s\n",
            (unsigned long)callerSessionId,
            lifecycleUserToken,
            lifecycleAuthToken);
        return true;
    }
    DWORD activeSessionId = (DWORD)-1;
    if (!get_active_interactive_session_id(&activeSessionId)) {
        set_message(err, errSize,
            "Failed determining the active interactive session");
        return false;
    }
    if (callerSessionId != activeSessionId) {
        set_message(err, errSize,
            "Service control is restricted to the active interactive session");
        char userToken[32] = {};
        gc_log_identifier_token(lifecycleIdentity->sid, userToken,
                                sizeof(userToken));
        debug_log("service auth reject: source=%s session=%lu activeSession=%lu user=%s\n",
            source ? source : "<none>",
            (unsigned long)callerSessionId,
            (unsigned long)activeSessionId,
            userToken);
        return false;
    }
    return true;
}

#include "service_client_impersonation.h"

static void service_set_pending_operation_source(const char* source) {
    char callerUser[256] = {};
    if (source && source[0]) {
        StringCchCopyA(callerUser, ARRAY_COUNT(callerUser), source);
    }
    set_pending_operation_source(callerUser);
}

static bool service_resolve_active_user_paths_for_startup(const char* context) {
    DWORD sessionId = WTSGetActiveConsoleSessionId();
    if (sessionId == 0xFFFFFFFF) {
        debug_log("service user path resolve skipped%s%s: no active console session\n",
            context && context[0] ? " for " : "",
            context && context[0] ? context : "");
        return false;
    }

    char pathErr[256] = {};
    if (!resolve_service_user_data_paths(sessionId, pathErr, sizeof(pathErr))) {
        debug_log("service user path resolve failed%s%s: %s\n",
            context && context[0] ? " for " : "",
            context && context[0] ? context : "",
            pathErr[0] ? pathErr : "unknown");
        return false;
    }
    if (!g_app.configPath[0]) {
        set_default_config_path();
    }
    refresh_service_debug_logging_from_config();
    vf_tail_floor_load_if_needed();
    char readyConfigToken[32] = {};
    gc_log_path_token(g_app.configPath, readyConfigToken, sizeof(readyConfigToken));
    debug_log("service user paths ready%s%s: session=%lu config=%s\n",
        context && context[0] ? " for " : "",
        context && context[0] ? context : "",
        sessionId,
        readyConfigToken);
    return true;
}
