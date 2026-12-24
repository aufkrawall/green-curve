// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The service's cross-process locks (source/service_private_lock_win32.h),
// assertion codes 15010-15029, Windows only.
//
// The service binds its namespace to LocalSystem. A test process cannot
// create that namespace (15010 pins exactly that), so the remaining cases
// bind a namespace to this account's own SID and drive the same calls. Every
// boundary, alias and leaf here carries this process id; no production name
// is touched. Waits that are meant to fail use a zero bound ("is it held
// right now?"), and holder threads report state through events, so no case
// depends on timing.

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)

#include <windows.h>
#include <process.h>
#include <sddl.h>
#include <aclapi.h>

#include "service_private_lock_win32.h"

namespace {

struct LockTestAccount {
    BYTE tokenUser[256];
    PSID sid;
    bool isLocalSystem;
};

bool load_account(LockTestAccount* account) {
    memset(account, 0, sizeof(*account));
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD length = 0;
    bool ok = GetTokenInformation(token, TokenUser, account->tokenUser,
                                  sizeof(account->tokenUser), &length) != FALSE;
    CloseHandle(token);
    if (!ok) return false;
    account->sid = ((TOKEN_USER*)account->tokenUser)->User.Sid;
    account->isLocalSystem = IsWellKnownSid(account->sid, WinLocalSystemSid) != FALSE;
    return true;
}

bool descriptor_trusted(const wchar_t* sddl, PSID boundary, bool* trustedOut) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr))
        return false;
    *trustedOut = service_private_lock_descriptor_is_trusted(sd, boundary);
    LocalFree(sd);
    return true;
}

// "O:<sid>D:P(A;;GA;;;<sid>)" style strings with the account SID spliced in
// (one or two %ls; an unused trailing argument is ignored).
bool format_with_sid(wchar_t* out, size_t outCount, const wchar_t* format, PSID sid) {
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text)) return false;
    bool ok = _snwprintf_s(out, outCount, _TRUNCATE, format, text, text) > 0;
    LocalFree(text);
    return ok;
}

struct HolderContext {
    ServicePrivateLockNamespace* ns;
    const wchar_t* leaf;
    HANDLE held;      // set once the lock is held
    HANDLE release;   // the main thread lets go
    bool releaseOnExit;
    ServicePrivateLockStatus status;
};

unsigned __stdcall holder_thread(void* parameter) {
    HolderContext* context = (HolderContext*)parameter;
    HANDLE mutex = nullptr;
    context->status = service_private_lock_acquire(context->ns, context->leaf, 0, &mutex, nullptr);
    SetEvent(context->held);
    if (!service_private_lock_status_held(context->status)) return 0;
    if (!context->releaseOnExit) {
        // Exit while owning it: the next acquirer sees an abandoned mutex.
        CloseHandle(mutex);
        return 0;
    }
    // Bounded only so a broken case cannot block the harness.
    WaitForSingleObject(context->release, 10000);
    service_private_lock_release(mutex);
    return 0;
}

struct RawHolderContext {
    const wchar_t* name;
    const wchar_t* sddl;  // null: default security
    HANDLE held;
    HANDLE release;
    DWORD createError;
    bool created;
};

// Creates and owns a mutex by its raw name, as some other process would.
unsigned __stdcall raw_holder_thread(void* parameter) {
    RawHolderContext* context = (RawHolderContext*)parameter;
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES attributes = {};
    attributes.nLength = sizeof(attributes);
    if (context->sddl &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(context->sddl, SDDL_REVISION_1, &sd, nullptr))
        attributes.lpSecurityDescriptor = sd;
    SetLastError(ERROR_SUCCESS);
    HANDLE mutex = CreateMutexW(attributes.lpSecurityDescriptor ? &attributes : nullptr, TRUE,
                                context->name);
    context->createError = GetLastError();
    context->created = mutex != nullptr && context->createError != ERROR_ALREADY_EXISTS;
    if (sd) LocalFree(sd);
    SetEvent(context->held);
    if (!mutex) return 0;
    WaitForSingleObject(context->release, 10000);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}

HANDLE start_thread(unsigned (__stdcall* proc)(void*), void* context) {
    return (HANDLE)_beginthreadex(nullptr, 0, proc, context, 0, nullptr);
}

void close_namespace(ServicePrivateLockNamespace* ns) {
    if (ns->handle) ClosePrivateNamespace(ns->handle, PRIVATE_NAMESPACE_FLAG_DESTROY);
    if (ns->boundary) DeleteBoundaryDescriptor(ns->boundary);
    ns->handle = nullptr;
    ns->boundary = nullptr;
}

wchar_t g_boundaryName[64];
wchar_t g_systemBoundaryName[64];
wchar_t g_aliasA[64];
wchar_t g_aliasB[64];
wchar_t g_aliasSystem[64];
wchar_t g_leaf[64];
wchar_t g_globalSameName[96];

int run_cases(LockTestAccount* account) {
    const DWORD pid = GetCurrentProcessId();
    _snwprintf_s(g_boundaryName, 64, _TRUNCATE, L"GreenCurve-LockTest-%lu", pid);
    _snwprintf_s(g_systemBoundaryName, 64, _TRUNCATE, L"GreenCurve-LockTestSys-%lu", pid);
    _snwprintf_s(g_aliasA, 64, _TRUNCATE, L"GcLockTestA%lu", pid);
    _snwprintf_s(g_aliasB, 64, _TRUNCATE, L"GcLockTestB%lu", pid);
    _snwprintf_s(g_aliasSystem, 64, _TRUNCATE, L"GcLockTestS%lu", pid);
    _snwprintf_s(g_leaf, 64, _TRUNCATE, L"LockTest-%lu", pid);
    _snwprintf_s(g_globalSameName, 96, _TRUNCATE, L"Global\\%ls", g_leaf);

    // 15010: a namespace bound to LocalSystem is refused to any other account,
    // so nothing can be acquired through it and no handle comes back.
    if (!account->isLocalSystem) {
        ServicePrivateLockNamespace system =
            SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(g_systemBoundaryName, g_aliasSystem, nullptr);
        HANDLE mutex = (HANDLE)1;
        ServicePrivateLockDiag diag = {};
        ServicePrivateLockStatus status =
            service_private_lock_acquire(&system, g_leaf, 0, &mutex, &diag);
        bool refused = status == SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED && mutex == nullptr &&
                       diag.error == ERROR_ACCESS_DENIED && system.handle == nullptr;
        close_namespace(&system);
        if (!refused) return 15010;
    }

    // 15011: the trust policy. Owner and every allow ACE must be the boundary
    // SID, LocalSystem or Administrators; a null DACL or any other trustee is
    // untrusted; a deny ACE only narrows and is accepted.
    {
        BYTE systemSid[SECURITY_MAX_SID_SIZE];
        DWORD size = sizeof(systemSid);
        if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, systemSid, &size)) return 15011;
        struct Case { const wchar_t* sddl; bool trusted; };
        const Case cases[] = {
            {L"O:SYD:P(A;;GA;;;SY)", true},
            {L"O:BAD:P(A;;GA;;;SY)(A;;GA;;;BA)", true},
            {L"O:SYD:P(D;;GA;;;WD)(A;;GA;;;SY)", true},
            {L"O:SYD:P(A;;GA;;;SY)(A;;0x00100001;;;AU)", false},
            {L"O:SYD:P(A;;GA;;;WD)", false},
            {L"O:SYD:(A;;GA;;;SY)(A;;GA;;;BU)", false},
            {L"O:BUD:P(A;;GA;;;SY)", false},
            {L"O:WDD:P(A;;GA;;;SY)", false},
            {L"O:SYD:NO_ACCESS_CONTROL", false},
        };
        for (const Case& c : cases) {
            bool trusted = !c.trusted;
            if (!descriptor_trusted(c.sddl, (PSID)systemSid, &trusted) || trusted != c.trusted)
                return 15011;
        }
        // An object this account created (owner and ACE = this account) is
        // untrusted under a LocalSystem boundary and trusted under its own.
        wchar_t own[512];
        if (!format_with_sid(own, 512, L"O:%lsD:P(A;;GA;;;%ls)", account->sid)) return 15011;
        bool trusted = false;
        if (!descriptor_trusted(own, account->sid, &trusted) || !trusted) return 15011;
        if (!account->isLocalSystem &&
            (!descriptor_trusted(own, (PSID)systemSid, &trusted) || trusted)) return 15011;
        if (service_private_lock_descriptor_is_trusted(nullptr, (PSID)systemSid)) return 15011;
    }

    ServicePrivateLockNamespace nsA =
        SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(g_boundaryName, g_aliasA, account->sid);
    ServicePrivateLockNamespace nsB =
        SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(g_boundaryName, g_aliasB, account->sid);
    int failure = 0;
    HANDLE held = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!held || !release) failure = 15012;

    // 15012: the first acquisition creates the namespace and the lock; the
    // lock carries a protected DACL naming the boundary SID alone.
    if (!failure) {
        HANDLE mutex = nullptr;
        ServicePrivateLockDiag diag = {};
        ServicePrivateLockStatus status =
            service_private_lock_acquire(&nsA, g_leaf, 0, &mutex, &diag);
        if (status != SERVICE_PRIVATE_LOCK_ACQUIRED || !mutex || diag.namespaceOpened ||
            diag.objectExisted) {
            failure = 15012;
        } else {
            PSECURITY_DESCRIPTOR sd = nullptr;
            PACL dacl = nullptr;
            SECURITY_DESCRIPTOR_CONTROL control = 0;
            DWORD revision = 0;
            ACL_SIZE_INFORMATION info = {};
            ACCESS_ALLOWED_ACE* ace = nullptr;
            if (GetSecurityInfo(mutex, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                                nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS ||
                !GetSecurityDescriptorControl(sd, &control, &revision) ||
                (control & SE_DACL_PROTECTED) == 0 || !dacl ||
                !GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) ||
                info.AceCount != 1 || !GetAce(dacl, 0, (LPVOID*)&ace) ||
                ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                !EqualSid((PSID)&ace->SidStart, account->sid))
                failure = 15012;
            if (sd) LocalFree(sd);
            service_private_lock_release(mutex);
        }
    }

    // 15013: a second view of the same boundary opens the existing namespace
    // and names the same lock: held through A, it is busy through B, and free
    // again once A lets go.
    if (!failure) {
        HolderContext holder = {&nsA, g_leaf, held, release, true, SERVICE_PRIVATE_LOCK_TIMEOUT};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE thread = start_thread(holder_thread, &holder);
        if (!thread) {
            failure = 15013;
        } else {
            WaitForSingleObject(held, 10000);
            HANDLE mutex = (HANDLE)1;
            ServicePrivateLockDiag diag = {};
            ServicePrivateLockStatus busy =
                service_private_lock_acquire(&nsB, g_leaf, 0, &mutex, &diag);
            if (holder.status != SERVICE_PRIVATE_LOCK_ACQUIRED ||
                busy != SERVICE_PRIVATE_LOCK_TIMEOUT || mutex != nullptr ||
                !diag.namespaceOpened || !diag.objectExisted)
                failure = 15013;
            SetEvent(release);
            WaitForSingleObject(thread, 10000);
            CloseHandle(thread);
            if (!failure) {
                ServicePrivateLockStatus freed =
                    service_private_lock_acquire(&nsB, g_leaf, 0, &mutex, nullptr);
                if (freed != SERVICE_PRIVATE_LOCK_ACQUIRED || !mutex) failure = 15013;
                service_private_lock_release(mutex);
            }
        }
    }

    // 15014: the owning thread may take the lock again (nested helpers).
    if (!failure) {
        HANDLE outer = nullptr;
        HANDLE inner = nullptr;
        ServicePrivateLockStatus first = service_private_lock_acquire(&nsA, g_leaf, 0, &outer, nullptr);
        ServicePrivateLockStatus second = service_private_lock_acquire(&nsA, g_leaf, 0, &inner, nullptr);
        if (first != SERVICE_PRIVATE_LOCK_ACQUIRED || second != SERVICE_PRIVATE_LOCK_ACQUIRED)
            failure = 15014;
        service_private_lock_release(inner);
        service_private_lock_release(outer);
    }

    // 15015: a holder that exits without releasing leaves the lock abandoned;
    // the next acquirer holds it and is told so.
    if (!failure) {
        HolderContext holder = {&nsA, g_leaf, held, release, false, SERVICE_PRIVATE_LOCK_TIMEOUT};
        ResetEvent(held);
        HANDLE keep = nullptr;
        // Keep the object alive across the holder's exit so it stays abandoned.
        if (service_private_lock_acquire(&nsB, g_leaf, 0, &keep, nullptr) != SERVICE_PRIVATE_LOCK_ACQUIRED) {
            failure = 15015;
        } else {
            ReleaseMutex(keep);
            HANDLE thread = start_thread(holder_thread, &holder);
            if (!thread) {
                failure = 15015;
            } else {
                WaitForSingleObject(thread, 10000);
                CloseHandle(thread);
                HANDLE mutex = nullptr;
                ServicePrivateLockStatus status =
                    service_private_lock_acquire(&nsA, g_leaf, 0, &mutex, nullptr);
                if (holder.status != SERVICE_PRIVATE_LOCK_ACQUIRED ||
                    status != SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED || !mutex)
                    failure = 15015;
                service_private_lock_release(mutex);
            }
            CloseHandle(keep);
        }
    }

    // 15016: an object in the namespace whose DACL names another trustee is
    // refused before any wait. It is held while the acquisition runs with a
    // long bound: a regression that waited on it would report a timeout.
    if (!failure) {
        wchar_t otherLeaf[80];
        wchar_t otherName[160];
        wchar_t otherSddl[512];
        _snwprintf_s(otherLeaf, 80, _TRUNCATE, L"%ls-other", g_leaf);
        _snwprintf_s(otherName, 160, _TRUNCATE, L"%ls\\%ls", g_aliasA, otherLeaf);
        if (!format_with_sid(otherSddl, 512, L"D:(A;;GA;;;%ls)(A;;0x00100001;;;WD)",
                             account->sid)) {
            failure = 15016;
        } else {
            RawHolderContext raw = {otherName, otherSddl, held, release, 0, false};
            ResetEvent(held);
            ResetEvent(release);
            HANDLE thread = start_thread(raw_holder_thread, &raw);
            if (!thread) {
                failure = 15016;
            } else {
                WaitForSingleObject(held, 10000);
                HANDLE mutex = (HANDLE)1;
                ServicePrivateLockDiag diag = {};
                ServicePrivateLockStatus status =
                    service_private_lock_acquire(&nsA, otherLeaf, 5000, &mutex, &diag);
                if (!raw.created || status != SERVICE_PRIVATE_LOCK_UNTRUSTED_OBJECT ||
                    mutex != nullptr || !diag.objectExisted || strcmp(diag.step, "mutex-trust") != 0)
                    failure = 15016;
                SetEvent(release);
                WaitForSingleObject(thread, 10000);
                CloseHandle(thread);
            }
        }
    }

    // 15017: a Global\ object of the same leaf name, created and held by
    // anyone, is a different object and never blocks the namespace lock.
    if (!failure) {
        RawHolderContext raw = {g_globalSameName, nullptr, held, release, 0, false};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE thread = start_thread(raw_holder_thread, &raw);
        if (!thread) {
            failure = 15017;
        } else {
            WaitForSingleObject(held, 10000);
            HANDLE mutex = nullptr;
            ServicePrivateLockStatus status =
                service_private_lock_acquire(&nsA, g_leaf, 0, &mutex, nullptr);
            if (!raw.created || status != SERVICE_PRIVATE_LOCK_ACQUIRED || !mutex) failure = 15017;
            service_private_lock_release(mutex);
            SetEvent(release);
            WaitForSingleObject(thread, 10000);
            CloseHandle(thread);
        }
    }

    // 15018: every wait is bounded and every name is a plain leaf; anything
    // else is refused without touching the namespace.
    if (!failure) {
        HANDLE mutex = (HANDLE)1;
        if (service_private_lock_acquire(&nsA, g_leaf, INFINITE, &mutex, nullptr) !=
                SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT || mutex != nullptr ||
            service_private_lock_acquire(&nsA, L"Global\\x", 0, &mutex, nullptr) !=
                SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT ||
            service_private_lock_acquire(&nsA, L"", 0, &mutex, nullptr) !=
                SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT ||
            service_private_lock_acquire(&nsA, nullptr, 0, &mutex, nullptr) !=
                SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT ||
            service_private_lock_acquire(&nsA, g_leaf, 0, nullptr, nullptr) !=
                SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT)
            failure = 15018;
    }

    // 15019: every status has a stable log name.
    if (!failure) {
        for (int s = SERVICE_PRIVATE_LOCK_ACQUIRED; s <= SERVICE_PRIVATE_LOCK_CANCELLED; ++s) {
            if (strcmp(service_private_lock_status_name((ServicePrivateLockStatus)s), "unknown") == 0)
                failure = 15019;
        }
        if (!service_private_lock_status_held(SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED) ||
            service_private_lock_status_held(SERVICE_PRIVATE_LOCK_UNTRUSTED_OBJECT) ||
            service_private_lock_status_held(SERVICE_PRIVATE_LOCK_TIMEOUT))
            failure = 15019;
    }

    // 15020: a wait on a held lock ends at once when its cancel event is set
    // (a long bound: a regression that ignored the event would time out), and
    // the open handle stays valid for a later wait. INFINITE is refused.
    if (!failure) {
        HolderContext holder = {&nsA, g_leaf, held, release, true, SERVICE_PRIVATE_LOCK_TIMEOUT};
        ResetEvent(held);
        ResetEvent(release);
        HANDLE cancel = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        HANDLE thread = cancel ? start_thread(holder_thread, &holder) : nullptr;
        if (!thread) {
            failure = 15020;
        } else {
            WaitForSingleObject(held, 10000);
            HANDLE mutex = nullptr;
            ServicePrivateLockDiag diag = {};
            if (holder.status != SERVICE_PRIVATE_LOCK_ACQUIRED ||
                service_private_lock_open(&nsB, g_leaf, &mutex, &diag) != SERVICE_PRIVATE_LOCK_ACQUIRED ||
                service_private_lock_wait(mutex, 5000, cancel, &diag) != SERVICE_PRIVATE_LOCK_CANCELLED ||
                service_private_lock_wait(mutex, INFINITE, nullptr, &diag) !=
                    SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT)
                failure = 15020;
            SetEvent(release);
            WaitForSingleObject(thread, 10000);
            CloseHandle(thread);
            if (!failure && service_private_lock_wait(mutex, 0, nullptr, &diag) != SERVICE_PRIVATE_LOCK_ACQUIRED)
                failure = 15020;
            if (mutex) service_private_lock_release(mutex);
        }
        if (cancel) CloseHandle(cancel);
    }

    close_namespace(&nsB);
    close_namespace(&nsA);
    if (held) CloseHandle(held);
    if (release) CloseHandle(release);
    return failure;
}

}  // namespace

int run_service_private_lock_tests() {
    LockTestAccount account = {};
    if (!load_account(&account)) return 15029;
    return run_cases(&account);
}

#else

int run_service_private_lock_tests() { return 0; }

#endif
