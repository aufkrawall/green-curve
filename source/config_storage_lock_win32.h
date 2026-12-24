// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Windows config transaction lock. Included by config_utils.cpp only.
//
// A config transaction is serialized against the other Green Curve processes
// that may touch the same files, through locks only those processes can hold
// (service_private_lock_win32.h: private namespace, protected DACL, owner and
// DACL checked before any wait, bounded waits):
//
//   * The account lock, one per account: bound to the account's SID, so only
//     that account's own processes, or the service impersonating that
//     account, can create it; only that account and LocalSystem may open it.
//     It covers the account's per-user config file. Every process that is
//     not LocalSystem takes its own account's lock for every transaction.
//   * The machine lock: bound to Administrators, which LocalSystem and
//     elevated administrators hold and no other token does. Privileged
//     processes take it for every transaction, so they serialize their writes
//     to the machine-wide files; an unelevated process only reads those.
//
// Order: account lock, then machine lock. An ordinary process takes
// g_configLock before both, so its own threads keep queueing on it without a
// bound; the cross-process locks it then waits on can only be held by its
// own account and by privileged processes, and those waits are bounded. The
// service (LocalSystem) takes g_configLock and then only the machine lock. It
// takes an account lock only through
// enter_config_storage_lock_for_account(), outside any config transaction of
// the calling thread, before g_configLock, with a bounded wait that its stop
// event interrupts; so no account can hold up the service's other config
// work. A bound that expires hands the caller the open, unowned lock
// (ConfigLockWaiter): the lifecycle worker waits for it among its own events
// and tries again when it is free. The service only reads an account's config
// file; what it stores itself is in its own folder (gpu_record_store_policy.h).

#ifndef GREEN_CURVE_CONFIG_STORAGE_LOCK_WIN32_H
#define GREEN_CURVE_CONFIG_STORAGE_LOCK_WIN32_H

#include "service_private_lock_win32.h"

#define CONFIG_ACCOUNT_LOCK_BOUNDARY L"GreenCurve-ConfigAccount-v1"
#define CONFIG_MACHINE_LOCK_BOUNDARY L"GreenCurve-ConfigMachine-v1"
#define CONFIG_LOCK_LEAF L"ConfigLock"
// The account lock is labeled medium so an unelevated process can open (and,
// if it is the first, create inside) a namespace an elevated process or the
// service made; the machine lock high, for the same reason between elevated
// administrators and LocalSystem.
#define CONFIG_ACCOUNT_LOCK_LABEL L"S:(ML;;NW;;;ME)"
#define CONFIG_MACHINE_LOCK_LABEL L"S:(ML;;NW;;;HI)"
#define CONFIG_LOCK_DEFAULT_TIMEOUT_MS 5000u

struct ConfigLockProcessState {
    SRWLOCK lock;
    bool resolved;
    bool takeAccount;   // every process but LocalSystem
    bool takeMachine;   // LocalSystem and elevated administrators
    bool systemLacksAdmins;
    DWORD resolveError;
    const char* resolveStep;
    BYTE accountSid[SECURITY_MAX_SID_SIZE];
    BYTE systemSid[SECURITY_MAX_SID_SIZE];
    BYTE adminsSid[SECURITY_MAX_SID_SIZE];
    ServicePrivateLockNamespace accountNs;
    ServicePrivateLockNamespace machineNs;
    HANDLE accountMutex;  // opened once, kept for the process lifetime
    HANDLE machineMutex;
};

static ConfigLockProcessState g_configLockState = {};
static thread_local int t_configLockDepth = 0;
// The process lock this thread's last enter_config_storage_lock() gave up on
// at its bound, or null when it did not fail or failed for another reason.
static thread_local HANDLE t_configLockTimedOut = nullptr;
static volatile LONG g_configLockFailureLogged = 0;

static void config_lock_log_once(const char* what, const char* step, DWORD error) {
    // One line per process for the first failure; later ones are counted by
    // the callers' own lock-failed results.
    if (InterlockedExchange(&g_configLockFailureLogged, 1) != 0) return;
    char line[224] = {};
    StringCchPrintfA(line, ARRAY_COUNT(line),
        "[GreenCurve] ERROR: config lock %s failed (step=%s error=%lu); failing closed\n",
        what ? what : "operation", step ? step : "?", (unsigned long)error);
    OutputDebugStringA(line);
}

static bool config_lock_thread_is_impersonating() {
    HANDLE token = nullptr;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token)) {
        CloseHandle(token);
        return true;
    }
    return false;
}

static bool config_lock_token_user(HANDLE token, BYTE* out, DWORD outSize, DWORD* errorOut) {
    BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE] = {};
    DWORD length = 0;
    if (!GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &length)) {
        *errorOut = GetLastError();
        return false;
    }
    PSID sid = ((TOKEN_USER*)buffer)->User.Sid;
    if (!IsValidSid(sid) || !CopySid(outSize, out, sid)) {
        *errorOut = ERROR_INVALID_SID;
        return false;
    }
    return true;
}

// Caller holds g_configLockState.lock exclusively.
static bool config_lock_resolve_locked() {
    ConfigLockProcessState* s = &g_configLockState;
    if (s->resolved) return true;
    DWORD size = sizeof(s->systemSid);
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, s->systemSid, &size)) {
        s->resolveStep = "system-sid";
        s->resolveError = GetLastError();
        return false;
    }
    size = sizeof(s->adminsSid);
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, s->adminsSid, &size)) {
        s->resolveStep = "admins-sid";
        s->resolveError = GetLastError();
        return false;
    }
    HANDLE process = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process)) {
        s->resolveStep = "process-token";
        s->resolveError = GetLastError();
        return false;
    }
    DWORD error = ERROR_SUCCESS;
    bool ok = config_lock_token_user(process, s->accountSid, sizeof(s->accountSid), &error);
    BOOL elevated = FALSE;
    if (ok) {
        // Membership of the process token, not of a thread's impersonation.
        HANDLE identification = nullptr;
        ok = DuplicateToken(process, SecurityIdentification, &identification) != FALSE;
        if (ok) ok = CheckTokenMembership(identification, (PSID)s->adminsSid, &elevated) != FALSE;
        if (!ok) error = GetLastError();
        if (identification) CloseHandle(identification);
    }
    CloseHandle(process);
    if (!ok) {
        s->resolveStep = "process-identity";
        s->resolveError = error;
        return false;
    }
    const bool isSystem = EqualSid((PSID)s->accountSid, (PSID)s->systemSid) != FALSE;
    s->takeAccount = !isSystem;
    s->takeMachine = isSystem || elevated;
    // The machine lock's DACL and owner check name LocalSystem itself, but
    // creating its namespace needs the boundary SID (Administrators) in the
    // creating token; the LocalSystem token carries it as an enabled group.
    // Said once if it ever does not, since every service transaction then
    // fails closed.
    s->systemLacksAdmins = isSystem && !elevated;
    if (s->systemLacksAdmins)
        config_lock_log_once("LocalSystem token without Administrators", "process-identity",
                             ERROR_NO_SUCH_GROUP);
    ServicePrivateLockNamespace account = SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(
        CONFIG_ACCOUNT_LOCK_BOUNDARY, L"GreenCurveConfigAccount", (PSID)s->accountSid,
        (PSID)s->systemSid, CONFIG_ACCOUNT_LOCK_LABEL);
    ServicePrivateLockNamespace machine = SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(
        CONFIG_MACHINE_LOCK_BOUNDARY, L"GreenCurveConfigMachine", (PSID)s->adminsSid,
        (PSID)s->systemSid, CONFIG_MACHINE_LOCK_LABEL);
    s->accountNs = account;
    s->machineNs = machine;
    s->resolved = true;
    return true;
}

// The process's own lock handles, opened on first use and kept. A thread that
// is impersonating never creates them: the namespace boundary is checked
// against the impersonated token, so the service prepares them at startup
// (config_storage_lock_prepare) and an unprepared impersonating caller fails.
static bool config_lock_process_handles(HANDLE* accountOut, HANDLE* machineOut) {
    *accountOut = nullptr;
    *machineOut = nullptr;
    ConfigLockProcessState* s = &g_configLockState;
    AcquireSRWLockExclusive(&s->lock);
    bool ok = config_lock_resolve_locked();
    if (!ok) {
        config_lock_log_once("identity", s->resolveStep, s->resolveError);
    } else {
        const bool missing = (s->takeAccount && !s->accountMutex) ||
                             (s->takeMachine && !s->machineMutex);
        if (missing && config_lock_thread_is_impersonating()) {
            config_lock_log_once("setup while impersonating", "impersonating",
                                 ERROR_BAD_IMPERSONATION_LEVEL);
            ok = false;
        }
        ServicePrivateLockDiag diag = {};
        if (ok && s->takeAccount && !s->accountMutex) {
            ServicePrivateLockStatus status =
                service_private_lock_open(&s->accountNs, CONFIG_LOCK_LEAF, &s->accountMutex, &diag);
            if (status != SERVICE_PRIVATE_LOCK_ACQUIRED) {
                config_lock_log_once("account lock open", diag.step, diag.error);
                ok = false;
            }
        }
        if (ok && s->takeMachine && !s->machineMutex) {
            ServicePrivateLockStatus status =
                service_private_lock_open(&s->machineNs, CONFIG_LOCK_LEAF, &s->machineMutex, &diag);
            if (status != SERVICE_PRIVATE_LOCK_ACQUIRED) {
                config_lock_log_once("machine lock open", diag.step, diag.error);
                ok = false;
            }
        }
    }
    if (ok) {
        *accountOut = s->takeAccount ? s->accountMutex : nullptr;
        *machineOut = s->takeMachine ? s->machineMutex : nullptr;
        ok = *accountOut || *machineOut;
    }
    ReleaseSRWLockExclusive(&s->lock);
    return ok;
}

static bool config_lock_wait_logged(HANDLE mutex, DWORD timeoutMs, HANDLE cancelEvent,
                                    const char* which) {
    t_configLockTimedOut = nullptr;
    ServicePrivateLockDiag diag = {};
    ServicePrivateLockStatus status = service_private_lock_wait(mutex, timeoutMs, cancelEvent, &diag);
    if (status == SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED) {
        // Ownership IS acquired; a peer process died holding it (possible torn
        // config write), which the caller's own validation covers.
        char line[160] = {};
        StringCchPrintfA(line, ARRAY_COUNT(line),
            "[GreenCurve] WARNING: config %s lock was abandoned by an exited process; "
            "continuing with ownership\n", which);
        OutputDebugStringA(line);
        return true;
    }
    if (status == SERVICE_PRIVATE_LOCK_ACQUIRED) return true;
    if (status == SERVICE_PRIVATE_LOCK_TIMEOUT) t_configLockTimedOut = mutex;
    char line[192] = {};
    StringCchPrintfA(line, ARRAY_COUNT(line),
        "[GreenCurve] ERROR: config %s lock %s after %lu ms (error %lu)\n", which,
        service_private_lock_status_name(status), (unsigned long)timeoutMs,
        (unsigned long)diag.error);
    OutputDebugStringA(line);
    return false;
}

#endif  // GREEN_CURVE_CONFIG_STORAGE_LOCK_WIN32_H
