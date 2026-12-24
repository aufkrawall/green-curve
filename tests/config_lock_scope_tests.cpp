// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Windows config transaction lock (source/config_storage_lock_win32.h),
// assertion codes 15030-15049, Windows only.
//
// This process is an ordinary account process: every transaction takes its
// account lock (a namespace bound to this account's SID). The service's path,
// enter_config_storage_lock_for_account(), is driven with this process's own
// token. Waits that are meant to fail use a zero bound or a cancel event set
// in advance; holder threads report through events, so no case depends on
// timing. The machine lock (Administrators boundary) cannot be created by an
// unelevated test process; 15038 pins exactly that.

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)

#include "app_shared.h"
#include "service_private_lock_win32.h"

#include <aclapi.h>
#include <process.h>

namespace {

struct TransactionHolder {
    HANDLE held;
    HANDLE release;
    bool entered;
};

// Holds an ordinary config transaction (g_configLock + the account lock).
unsigned __stdcall transaction_holder(void* parameter) {
    TransactionHolder* holder = (TransactionHolder*)parameter;
    HANDLE token = nullptr;
    holder->entered = enter_config_storage_lock(&token);
    SetEvent(holder->held);
    if (!holder->entered) return 0;
    WaitForSingleObject(holder->release, 10000);  // bounded: a broken case cannot block
    leave_config_storage_lock(token);
    return 0;
}

struct PeerHolder {
    HANDLE held;
    HANDLE release;
    bool acquired;
};

// Holds only the account lock, through its own handle, as another process of
// this account would.
unsigned __stdcall peer_holder(void* parameter) {
    PeerHolder* holder = (PeerHolder*)parameter;
    HANDLE peer = config_storage_lock_open_account_peer_for_test();
    if (peer) {
        DWORD wait = WaitForSingleObject(peer, 5000);
        holder->acquired = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    }
    SetEvent(holder->held);
    if (holder->acquired) {
        WaitForSingleObject(holder->release, 10000);
        ReleaseMutex(peer);
    }
    if (peer) CloseHandle(peer);
    return 0;
}

HANDLE start(unsigned (__stdcall* proc)(void*), void* context) {
    return (HANDLE)_beginthreadex(nullptr, 0, proc, context, 0, nullptr);
}

void finish(HANDLE thread, HANDLE release) {
    if (release) SetEvent(release);
    if (thread) {
        WaitForSingleObject(thread, 15000);
        CloseHandle(thread);
    }
}

bool token_user_sid(HANDLE token, BYTE* out, DWORD outSize) {
    BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE] = {};
    DWORD length = 0;
    if (!GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &length)) return false;
    return CopySid(outSize, out, ((TOKEN_USER*)buffer)->User.Sid) != FALSE;
}

bool process_is_privileged() {
    BYTE admins[SECURITY_MAX_SID_SIZE] = {};
    BYTE system[SECURITY_MAX_SID_SIZE] = {};
    DWORD size = sizeof(admins);
    BOOL isAdmin = FALSE;
    BOOL isSystem = FALSE;
    if (CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &size))
        CheckTokenMembership(nullptr, admins, &isAdmin);
    size = sizeof(system);
    if (CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &size))
        CheckTokenMembership(nullptr, system, &isSystem);
    return isAdmin || isSystem;
}

int run_cases(HANDLE processToken, PSID accountSid) {
    HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE cancel = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    if (!held || !release || !cancel) return 15030;
    int failure = 0;
    config_storage_lock_set_test_timeout_ms(-1);

    // 15030: an ordinary transaction enters and leaves, and another process
    // of the account reaches the same lock.
    {
        HANDLE token = nullptr;
        if (!enter_config_storage_lock(&token) || !token) return 15030;
        leave_config_storage_lock(token);
        HANDLE peer = config_storage_lock_open_account_peer_for_test();
        if (!peer) return 15030;
        CloseHandle(peer);
    }

    // 15031: the account lock grants this account and LocalSystem alone,
    // behind a protected DACL, and carries a medium label.
    {
        HANDLE peer = config_storage_lock_open_account_peer_for_test();
        PSECURITY_DESCRIPTOR sd = nullptr;
        PACL dacl = nullptr;
        PACL sacl = nullptr;
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        ACL_SIZE_INFORMATION info = {};
        bool ok = peer &&
            GetSecurityInfo(peer, SE_KERNEL_OBJECT,
                            DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, nullptr,
                            nullptr, &dacl, &sacl, &sd) == ERROR_SUCCESS &&
            GetSecurityDescriptorControl(sd, &control, &revision) &&
            (control & SE_DACL_PROTECTED) != 0 && dacl &&
            GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) &&
            info.AceCount == 2;
        for (DWORD i = 0; ok && i < info.AceCount; ++i) {
            ACCESS_ALLOWED_ACE* ace = nullptr;
            ok = GetAce(dacl, i, (LPVOID*)&ace) && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
                 (EqualSid((PSID)&ace->SidStart, accountSid) ||
                  IsWellKnownSid((PSID)&ace->SidStart, WinLocalSystemSid));
        }
        bool medium = false;
        if (ok && sacl) {
            ACL_SIZE_INFORMATION labels = {};
            GetAclInformation(sacl, &labels, sizeof(labels), AclSizeInformation);
            for (DWORD i = 0; i < labels.AceCount; ++i) {
                SYSTEM_MANDATORY_LABEL_ACE* ace = nullptr;
                if (GetAce(sacl, i, (LPVOID*)&ace) &&
                    ace->Header.AceType == SYSTEM_MANDATORY_LABEL_ACE_TYPE)
                    medium = IsWellKnownSid((PSID)&ace->SidStart, WinMediumLabelSid) != FALSE;
            }
        }
        if (sd) LocalFree(sd);
        if (peer) CloseHandle(peer);
        if (!ok || !medium) return 15031;
    }

    // 15032: while another holder has the account lock, a transaction fails
    // closed at its bound and leaves the in-process lock free behind it.
    if (!failure) {
        PeerHolder peer = {held, release, false};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE thread = start(peer_holder, &peer);
        WaitForSingleObject(held, 10000);
        config_storage_lock_set_test_timeout_ms(0);
        HANDLE token = nullptr;
        bool entered = enter_config_storage_lock(&token);
        if (entered) leave_config_storage_lock(token);
        config_storage_lock_set_test_timeout_ms(-1);
        if (!thread || !peer.acquired || entered) failure = 15032;
        bool csFree = TryEnterCriticalSection(&g_configLock) != FALSE;
        if (csFree) LeaveCriticalSection(&g_configLock);
        if (!csFree) failure = 15032;
        finish(thread, release);
        if (!failure && (!enter_config_storage_lock(&token) || !token)) failure = 15032;
        else if (!failure) leave_config_storage_lock(token);
    }

    // 15033: the service's account path waits on the account lock BEFORE the
    // in-process lock. With another thread inside an ordinary transaction
    // (holding both), it fails at its zero bound instead of queueing on
    // g_configLock; a regression would block until the holder lets go and
    // then succeed.
    if (!failure) {
        TransactionHolder holder = {held, release, false};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE thread = start(transaction_holder, &holder);
        WaitForSingleObject(held, 10000);
        config_storage_lock_set_test_timeout_ms(0);
        ConfigAccountLock lock = {};
        char err[192] = {};
        bool entered = enter_config_storage_lock_for_account(processToken, nullptr, &lock, err, sizeof(err));
        if (entered) leave_config_storage_lock_for_account(&lock);
        config_storage_lock_set_test_timeout_ms(-1);
        if (!thread || !holder.entered || entered || !strstr(err, "timeout")) failure = 15033;
        finish(thread, release);
    }

    // 15034: its wait ends at once when the cancel event is set, with the
    // default (multi-second) bound in force.
    if (!failure) {
        PeerHolder peer = {held, release, false};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE thread = start(peer_holder, &peer);
        WaitForSingleObject(held, 10000);
        ConfigAccountLock lock = {};
        char err[192] = {};
        bool entered = enter_config_storage_lock_for_account(processToken, cancel, &lock, err, sizeof(err));
        if (entered) leave_config_storage_lock_for_account(&lock);
        if (!thread || !peer.acquired || entered || !strstr(err, "cancelled")) failure = 15034;
        finish(thread, release);
    }

    // 15035: it is refused on a thread that is inside a config transaction,
    // so it can never wait while holding g_configLock.
    if (!failure) {
        HANDLE token = nullptr;
        if (!enter_config_storage_lock(&token)) {
            failure = 15035;
        } else {
            ConfigAccountLock lock = {};
            char err[192] = {};
            bool entered = enter_config_storage_lock_for_account(processToken, nullptr, &lock, err, sizeof(err));
            if (entered) leave_config_storage_lock_for_account(&lock);
            leave_config_storage_lock(token);
            if (entered || !strstr(err, "inside a config transaction")) failure = 15035;
        }
    }

    // 15036: the namespace is reached under the account's own identity: a
    // copy of the token whose user SID is deny-only gets nothing.
    if (!failure) {
        BYTE sidBuffer[SECURITY_MAX_SID_SIZE] = {};
        HANDLE restricted = nullptr;
        if (!token_user_sid(processToken, sidBuffer, sizeof(sidBuffer))) {
            failure = 15036;
        } else {
            SID_AND_ATTRIBUTES disable = {(PSID)sidBuffer, 0};
            if (!CreateRestrictedToken(processToken, 0, 1, &disable, 0, nullptr, 0, nullptr, &restricted))
                failure = 15036;
        }
        if (!failure) {
            ConfigAccountLock lock = {};
            char err[192] = {};
            bool entered = enter_config_storage_lock_for_account(restricted, nullptr, &lock, err, sizeof(err));
            if (entered) {
                leave_config_storage_lock_for_account(&lock);
                failure = 15036;
            }
        }
        if (restricted) CloseHandle(restricted);
    }

    // 15037: when free it is taken, the ordinary lock nests inside it, and it
    // can be taken again after release (the namespace view is reopened).
    if (!failure) {
        for (int round = 0; round < 2 && !failure; ++round) {
            ConfigAccountLock lock = {};
            char err[192] = {};
            if (!enter_config_storage_lock_for_account(processToken, nullptr, &lock, err, sizeof(err)) ||
                !lock.mutex || !lock.ns) {
                failure = 15037;
                break;
            }
            HANDLE token = nullptr;
            if (!enter_config_storage_lock(&token)) failure = 15037;
            else leave_config_storage_lock(token);
            leave_config_storage_lock_for_account(&lock);
            if (lock.mutex || lock.ns) failure = 15037;
        }
    }

    // 15038: an unelevated account cannot create the machine lock's
    // namespace (bound to Administrators).
    if (!failure && !process_is_privileged()) {
        BYTE admins[SECURITY_MAX_SID_SIZE] = {};
        DWORD size = sizeof(admins);
        wchar_t boundary[64] = {};
        wchar_t alias[64] = {};
        _snwprintf_s(boundary, 64, _TRUNCATE, L"GreenCurve-ConfigTest-%lu", GetCurrentProcessId());
        _snwprintf_s(alias, 64, _TRUNCATE, L"GcConfigTest%lu", GetCurrentProcessId());
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &size)) {
            failure = 15038;
        } else {
            ServicePrivateLockNamespace machine =
                SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(boundary, alias, (PSID)admins);
            HANDLE mutex = nullptr;
            ServicePrivateLockDiag diag = {};
            ServicePrivateLockStatus status =
                service_private_lock_open(&machine, L"ConfigLock", &mutex, &diag);
            if (mutex) CloseHandle(mutex);
            if (machine.handle) ClosePrivateNamespace(machine.handle, PRIVATE_NAMESPACE_FLAG_DESTROY);
            if (machine.boundary) DeleteBoundaryDescriptor(machine.boundary);
            if (status != SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED || diag.error != ERROR_ACCESS_DENIED)
                failure = 15038;
        }
    }

    // 15040: the machine lock names LocalSystem itself, not only through its
    // Administrators membership: its DACL grants exactly Administrators and
    // LocalSystem behind a protected DACL with a high label, and an object
    // owned by LocalSystem with that DACL passes the trust check.
    if (!failure) {
        PSECURITY_DESCRIPTOR sd = (PSECURITY_DESCRIPTOR)config_storage_lock_machine_descriptor_for_test();
        BOOL present = FALSE;
        BOOL defaulted = FALSE;
        PACL dacl = nullptr;
        PACL sacl = nullptr;
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        ACL_SIZE_INFORMATION info = {};
        bool sawSystem = false;
        bool sawAdmins = false;
        bool ok = sd && GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present && dacl &&
            GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED) &&
            GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) && info.AceCount == 2;
        for (DWORD i = 0; ok && i < info.AceCount; ++i) {
            ACCESS_ALLOWED_ACE* ace = nullptr;
            ok = GetAce(dacl, i, (LPVOID*)&ace) && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE;
            if (!ok) break;
            if (IsWellKnownSid((PSID)&ace->SidStart, WinLocalSystemSid)) sawSystem = true;
            else if (IsWellKnownSid((PSID)&ace->SidStart, WinBuiltinAdministratorsSid)) sawAdmins = true;
            else ok = false;
        }
        bool high = false;
        if (ok && GetSecurityDescriptorSacl(sd, &present, &sacl, &defaulted) && present && sacl) {
            ACL_SIZE_INFORMATION labels = {};
            GetAclInformation(sacl, &labels, sizeof(labels), AclSizeInformation);
            for (DWORD i = 0; i < labels.AceCount; ++i) {
                SYSTEM_MANDATORY_LABEL_ACE* ace = nullptr;
                if (GetAce(sacl, i, (LPVOID*)&ace) && ace->Header.AceType == SYSTEM_MANDATORY_LABEL_ACE_TYPE)
                    high = IsWellKnownSid((PSID)&ace->SidStart, WinHighLabelSid) != FALSE;
            }
        }
        BYTE system[SECURITY_MAX_SID_SIZE] = {};
        BYTE admins[SECURITY_MAX_SID_SIZE] = {};
        DWORD size = sizeof(system);
        bool sidsOk = CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &size) != FALSE;
        size = sizeof(admins);
        sidsOk = sidsOk && CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &size) != FALSE;
        bool systemOwnerTrusted = false;
        if (ok && sidsOk) {
            // Same descriptor, owner set to LocalSystem as the service creates it.
            SECURITY_DESCRIPTOR owned = {};
            systemOwnerTrusted =
                InitializeSecurityDescriptor(&owned, SECURITY_DESCRIPTOR_REVISION) &&
                SetSecurityDescriptorOwner(&owned, (PSID)system, FALSE) &&
                SetSecurityDescriptorDacl(&owned, TRUE, dacl, FALSE) &&
                service_private_lock_descriptor_is_trusted(&owned, (PSID)admins);
        }
        if (sd) LocalFree(sd);
        if (!ok || !sawSystem || !sawAdmins || !high || !systemOwnerTrusted) failure = 15040;
    }

    // 15039: a null token or lock is refused without touching anything.
    if (!failure) {
        ConfigAccountLock lock = {};
        char err[64] = {};
        if (enter_config_storage_lock_for_account(nullptr, nullptr, &lock, err, sizeof(err)) ||
            enter_config_storage_lock_for_account(processToken, nullptr, nullptr, err, sizeof(err)))
            failure = 15039;
        leave_config_storage_lock_for_account(nullptr);
    }

    config_storage_lock_set_test_timeout_ms(-1);
    CloseHandle(held);
    CloseHandle(release);
    CloseHandle(cancel);
    return failure;
}

}  // namespace

int run_config_lock_scope_tests() {
    HANDLE processToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY,
                          &processToken))
        return 15049;
    BYTE sid[SECURITY_MAX_SID_SIZE] = {};
    int result = token_user_sid(processToken, sid, sizeof(sid)) ? run_cases(processToken, (PSID)sid)
                                                                 : 15049;
    CloseHandle(processToken);
    return result;
}

#else

int run_config_lock_scope_tests() { return 0; }

#endif
