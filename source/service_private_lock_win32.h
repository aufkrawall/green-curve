// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Cross-process locks that only the service's own processes (the service and
// its controlled-restart helper, both LocalSystem) can create, open or hold.
//
// The rule, in four parts:
//   * A service-owned lock lives in a private object namespace whose boundary
//     descriptor carries the LocalSystem SID. Windows creates a namespace only
//     for a caller whose token holds every SID of its boundary, so this
//     namespace, and therefore every name in it, exists only as LocalSystem
//     made it. A name in Global\ (or any shared directory) has no such owner.
//   * Every lock object is created with a protected DACL that grants the
//     boundary SID alone.
//   * Before the first wait, the object's owner and every allow ACE must name
//     the boundary SID, LocalSystem or Administrators. Any other trustee (or a
//     missing DACL) makes the object untrusted: it is closed, never waited on.
//   * Every wait is bounded. A refusal, a setup failure or an expired bound is
//     reported to the caller, which fails closed.
//
// The service passes LocalSystem. The config transaction lock
// (config_storage_lock_win32.h) uses the same calls with an account SID or
// Administrators as the boundary, LocalSystem as a second grant and an
// integrity label. The native regression fixture
// (tests/service_private_lock_tests.cpp) passes its own account's SID, the
// only boundary an ordinary test process can create, and so drives the same
// calls; it also pins that a LocalSystem boundary is refused to it.

#ifndef GREEN_CURVE_SERVICE_PRIVATE_LOCK_WIN32_H
#define GREEN_CURVE_SERVICE_PRIVATE_LOCK_WIN32_H

#if defined(_WIN32)

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <stddef.h>
#include <strsafe.h>
#include <wchar.h>

enum ServicePrivateLockStatus {
    SERVICE_PRIVATE_LOCK_ACQUIRED = 0,
    // Held; the previous holder exited without releasing it, so whatever it
    // guarded may be half-written and the caller's own validation applies.
    SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED = 1,
    SERVICE_PRIVATE_LOCK_TIMEOUT = 2,
    SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED = 3,
    SERVICE_PRIVATE_LOCK_CREATE_FAILED = 4,
    SERVICE_PRIVATE_LOCK_UNTRUSTED_OBJECT = 5,
    SERVICE_PRIVATE_LOCK_WAIT_FAILED = 6,
    SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT = 7,
    SERVICE_PRIVATE_LOCK_CANCELLED = 8,
};

// How often a namespace that vanished between "already exists" and the open
// (its last holder exited in between) is created again before giving up.
#define SERVICE_PRIVATE_LOCK_NAMESPACE_ATTEMPTS 4u
// Longest lock leaf name ("AutoRestoreLockout-v1" and the like).
#define SERVICE_PRIVATE_LOCK_MAX_LEAF 64u

static inline bool service_private_lock_status_held(ServicePrivateLockStatus status) {
    return status == SERVICE_PRIVATE_LOCK_ACQUIRED ||
           status == SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED;
}

static inline const char* service_private_lock_status_name(ServicePrivateLockStatus status) {
    switch (status) {
        case SERVICE_PRIVATE_LOCK_ACQUIRED: return "acquired";
        case SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED: return "acquired-abandoned";
        case SERVICE_PRIVATE_LOCK_TIMEOUT: return "timeout";
        case SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED: return "namespace-failed";
        case SERVICE_PRIVATE_LOCK_CREATE_FAILED: return "create-failed";
        case SERVICE_PRIVATE_LOCK_UNTRUSTED_OBJECT: return "untrusted-object";
        case SERVICE_PRIVATE_LOCK_WAIT_FAILED: return "wait-failed";
        case SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT: return "invalid-argument";
        case SERVICE_PRIVATE_LOCK_CANCELLED: return "cancelled";
    }
    return "unknown";
}

// One per process and boundary. The namespace handle is kept for the process
// lifetime: the namespace exists while any service process holds it open, so
// the names inside it never fall back to a directory someone else can write.
struct ServicePrivateLockNamespace {
    const wchar_t* boundaryName;
    const wchar_t* alias;       // process-local prefix: "<alias>\\<leaf>"
    PSID boundarySid;           // null: LocalSystem
    PSID grantSid;              // a second trustee granted GENERIC_ALL, or null
    const wchar_t* label;       // SACL integrity label ("S:(ML;;NW;;;ME)"), or null
    SRWLOCK lock;
    HANDLE boundary;
    HANDLE handle;
    bool opened;                // the namespace already existed and was opened
    DWORD lastError;
    const char* lastStep;
};

#define SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(boundaryName, alias, boundarySid, grantSid, label) \
    { (boundaryName), (alias), (boundarySid), (grantSid), (label), SRWLOCK_INIT, nullptr, nullptr, \
      false, 0, nullptr }
#define SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(boundaryName, alias, boundarySid) \
    SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(boundaryName, alias, boundarySid, nullptr, nullptr)

struct ServicePrivateLockDiag {
    const char* step;           // failing step, or "ok"
    DWORD error;                // Win32 error or wait result of that step
    bool objectExisted;         // the lock object was opened, not created
    bool namespaceOpened;       // the namespace was opened, not created
};

static inline PSID service_private_lock_boundary_sid(const ServicePrivateLockNamespace* ns,
                                                     BYTE* buffer, DWORD bufferSize) {
    if (ns->boundarySid) return IsValidSid(ns->boundarySid) ? ns->boundarySid : nullptr;
    DWORD size = bufferSize;
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, buffer, &size)) return nullptr;
    return (PSID)buffer;
}

// The boundary SID, LocalSystem or Administrators: trustees an ordinary
// account can neither be nor assign as an owner.
static inline bool service_private_lock_sid_is_trusted(PSID sid, PSID boundarySid) {
    if (!sid || !IsValidSid(sid)) return false;
    if (boundarySid && IsValidSid(boundarySid) && EqualSid(sid, boundarySid)) return true;
    const WELL_KNOWN_SID_TYPE privileged[2] = {WinLocalSystemSid, WinBuiltinAdministratorsSid};
    for (unsigned i = 0; i < 2; ++i) {
        BYTE buffer[SECURITY_MAX_SID_SIZE] = {};
        DWORD size = sizeof(buffer);
        if (CreateWellKnownSid(privileged[i], nullptr, buffer, &size) && EqualSid(sid, (PSID)buffer))
            return true;
    }
    return false;
}

// True when `sd` lets no one but trusted trustees hold the object: a trusted
// owner (an owner keeps implicit WRITE_DAC), a present DACL (a null DACL
// grants everyone everything), and every allow ACE naming a trusted trustee.
// Deny ACEs only narrow access and are accepted; any other ACE type (object,
// callback, compound) is not something this code writes and is refused.
static inline bool service_private_lock_descriptor_is_trusted(PSECURITY_DESCRIPTOR sd,
                                                              PSID boundarySid) {
    if (!sd || !IsValidSecurityDescriptor(sd)) return false;
    PSID owner = nullptr;
    BOOL ownerDefaulted = FALSE;
    if (!GetSecurityDescriptorOwner(sd, &owner, &ownerDefaulted) ||
        !service_private_lock_sid_is_trusted(owner, boundarySid)) return false;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) || !present || !dacl)
        return false;
    ACL_SIZE_INFORMATION info = {};
    if (!GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) return false;
    for (DWORD i = 0; i < info.AceCount; ++i) {
        ACE_HEADER* header = nullptr;
        if (!GetAce(dacl, i, (LPVOID*)&header) || !header) return false;
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        ACCESS_ALLOWED_ACE* ace = (ACCESS_ALLOWED_ACE*)header;
        if (!service_private_lock_sid_is_trusted((PSID)&ace->SidStart, boundarySid)) return false;
    }
    return true;
}

static inline bool service_private_lock_handle_is_trusted(HANDLE object, PSID boundarySid,
                                                          DWORD* errorOut) {
    if (errorOut) *errorOut = ERROR_SUCCESS;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD rc = GetSecurityInfo(object, SE_KERNEL_OBJECT,
                               OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                               nullptr, nullptr, nullptr, nullptr, &sd);
    if (rc != ERROR_SUCCESS || !sd) {
        if (errorOut) *errorOut = rc != ERROR_SUCCESS ? rc : ERROR_INVALID_SECURITY_DESCR;
        if (sd) LocalFree(sd);
        return false;
    }
    bool trusted = service_private_lock_descriptor_is_trusted(sd, boundarySid);
    LocalFree(sd);
    if (!trusted && errorOut) *errorOut = ERROR_INVALID_OWNER;
    return trusted;
}

// A protected DACL granting GENERIC_ALL to `sid` and, when given, `grant`
// alone, plus an optional integrity label (no owner part: the creator's token
// supplies it).
static inline bool service_private_lock_make_descriptor(PSID sid, PSID grant, const wchar_t* label,
                                                        PSECURITY_DESCRIPTOR* out,
                                                        DWORD* errorOut) {
    *out = nullptr;
    LPWSTR sidText = nullptr;
    LPWSTR grantText = nullptr;
    if (!ConvertSidToStringSidW(sid, &sidText) ||
        (grant && !ConvertSidToStringSidW(grant, &grantText))) {
        *errorOut = GetLastError();
        if (sidText) LocalFree(sidText);
        return false;
    }
    wchar_t sddl[640] = {};
    HRESULT hr = StringCchPrintfW(sddl, ARRAYSIZE(sddl), L"D:P(A;;GA;;;%ls)", sidText);
    if (SUCCEEDED(hr) && grantText)
        hr = StringCchPrintfW(sddl + wcslen(sddl), ARRAYSIZE(sddl) - wcslen(sddl),
                              L"(A;;GA;;;%ls)", grantText);
    if (SUCCEEDED(hr) && label) hr = StringCchCatW(sddl, ARRAYSIZE(sddl), label);
    LocalFree(sidText);
    if (grantText) LocalFree(grantText);
    if (FAILED(hr)) {
        *errorOut = ERROR_INSUFFICIENT_BUFFER;
        return false;
    }
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, out, nullptr)) {
        *errorOut = GetLastError();
        *out = nullptr;
        return false;
    }
    return true;
}

static inline bool service_private_lock_namespace_fail(ServicePrivateLockNamespace* ns,
                                                       const char* step, DWORD error) {
    ns->lastStep = step;
    ns->lastError = error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE;
    return false;
}

// Caller holds ns->lock exclusively.
static inline bool service_private_lock_namespace_ensure_locked(ServicePrivateLockNamespace* ns) {
    if (ns->handle) return true;
    if (!ns->boundaryName || !ns->boundaryName[0] || !ns->alias || !ns->alias[0])
        return service_private_lock_namespace_fail(ns, "namespace-config", ERROR_INVALID_PARAMETER);
    BYTE sidBuffer[SECURITY_MAX_SID_SIZE] = {};
    PSID sid = service_private_lock_boundary_sid(ns, sidBuffer, sizeof(sidBuffer));
    if (!sid) return service_private_lock_namespace_fail(ns, "boundary-sid", GetLastError());
    if (!ns->boundary) {
        HANDLE boundary = CreateBoundaryDescriptorW(ns->boundaryName, 0);
        if (!boundary)
            return service_private_lock_namespace_fail(ns, "boundary-create", GetLastError());
        if (!AddSIDToBoundaryDescriptor(&boundary, sid)) {
            DWORD error = GetLastError();
            DeleteBoundaryDescriptor(boundary);
            return service_private_lock_namespace_fail(ns, "boundary-add-sid", error);
        }
        ns->boundary = boundary;
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD sdError = ERROR_SUCCESS;
    if (!service_private_lock_make_descriptor(sid, ns->grantSid, ns->label, &sd, &sdError))
        return service_private_lock_namespace_fail(ns, "namespace-dacl", sdError);
    SECURITY_ATTRIBUTES attributes = {};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = sd;
    attributes.bInheritHandle = FALSE;
    DWORD lastError = ERROR_GEN_FAILURE;
    const char* lastStep = "namespace-create";
    for (unsigned attempt = 0; attempt < SERVICE_PRIVATE_LOCK_NAMESPACE_ATTEMPTS; ++attempt) {
        HANDLE created = CreatePrivateNamespaceW(&attributes, ns->boundary, ns->alias);
        if (created) {
            ns->handle = created;
            ns->opened = false;
            LocalFree(sd);
            return true;
        }
        lastError = GetLastError();
        lastStep = "namespace-create";
        if (lastError != ERROR_ALREADY_EXISTS) break;
        // Another service process has it. Only a LocalSystem token could have
        // created a namespace with this boundary, so opening it is safe.
        HANDLE opened = OpenPrivateNamespaceW(ns->boundary, ns->alias);
        if (opened) {
            ns->handle = opened;
            ns->opened = true;
            LocalFree(sd);
            return true;
        }
        lastError = GetLastError();
        lastStep = "namespace-open";
        // Its last holder closed it between the two calls: create it again.
        if (lastError != ERROR_PATH_NOT_FOUND && lastError != ERROR_FILE_NOT_FOUND) break;
    }
    LocalFree(sd);
    return service_private_lock_namespace_fail(ns, lastStep, lastError);
}

static inline ServicePrivateLockStatus service_private_lock_fail(ServicePrivateLockDiag* diag,
        ServicePrivateLockStatus status, const char* step, DWORD error) {
    diag->step = step;
    diag->error = error;
    return status;
}

// Opens or creates `<alias>\<leaf>` in the namespace and refuses it unless
// only trusted trustees can hold it. Never waits. On success `*mutexOut` is a
// handle with SYNCHRONIZE | MUTEX_MODIFY_STATE | READ_CONTROL that the caller
// owns (CloseHandle); on every other result it is null.
static inline ServicePrivateLockStatus service_private_lock_open(
        ServicePrivateLockNamespace* ns, const wchar_t* leaf, HANDLE* mutexOut,
        ServicePrivateLockDiag* diagOut) {
    ServicePrivateLockDiag localDiag = {};
    ServicePrivateLockDiag* diag = diagOut ? diagOut : &localDiag;
    diag->step = "ok";
    diag->error = ERROR_SUCCESS;
    diag->objectExisted = false;
    diag->namespaceOpened = false;
    if (mutexOut) *mutexOut = nullptr;
    const size_t leafChars = leaf ? wcslen(leaf) : 0;
    if (!ns || !mutexOut || leafChars == 0 || leafChars > SERVICE_PRIVATE_LOCK_MAX_LEAF ||
        wcschr(leaf, L'\\'))
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT,
                                         "arguments", ERROR_INVALID_PARAMETER);

    AcquireSRWLockExclusive(&ns->lock);
    bool namespaceReady = service_private_lock_namespace_ensure_locked(ns);
    const char* namespaceStep = ns->lastStep;
    DWORD namespaceError = ns->lastError;
    diag->namespaceOpened = ns->opened;
    const wchar_t* alias = ns->alias;
    ReleaseSRWLockExclusive(&ns->lock);
    if (!namespaceReady)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED,
                                         namespaceStep ? namespaceStep : "namespace",
                                         namespaceError);

    wchar_t name[MAX_PATH] = {};
    if (FAILED(StringCchPrintfW(name, ARRAYSIZE(name), L"%ls\\%ls", alias, leaf)))
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT,
                                         "name", ERROR_INSUFFICIENT_BUFFER);
    BYTE sidBuffer[SECURITY_MAX_SID_SIZE] = {};
    PSID sid = service_private_lock_boundary_sid(ns, sidBuffer, sizeof(sidBuffer));
    if (!sid)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_CREATE_FAILED,
                                         "boundary-sid", GetLastError());
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD sdError = ERROR_SUCCESS;
    if (!service_private_lock_make_descriptor(sid, ns->grantSid, ns->label, &sd, &sdError))
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_CREATE_FAILED,
                                         "mutex-dacl", sdError);
    SECURITY_ATTRIBUTES attributes = {};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = sd;
    attributes.bInheritHandle = FALSE;
    SetLastError(ERROR_SUCCESS);
    HANDLE mutex = CreateMutexExW(&attributes, name, 0,
                                  SYNCHRONIZE | MUTEX_MODIFY_STATE | READ_CONTROL);
    DWORD createError = GetLastError();
    LocalFree(sd);
    if (!mutex)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_CREATE_FAILED,
                                         "mutex-create", createError);
    diag->objectExisted = createError == ERROR_ALREADY_EXISTS;

    // Checked for every handle, the created object included: no handle this
    // returns names an object another account can hold.
    DWORD trustError = ERROR_SUCCESS;
    if (!service_private_lock_handle_is_trusted(mutex, sid, &trustError)) {
        CloseHandle(mutex);
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_UNTRUSTED_OBJECT,
                                         "mutex-trust", trustError);
    }
    *mutexOut = mutex;
    return SERVICE_PRIVATE_LOCK_ACQUIRED;
}

// Waits at most `timeoutMs` (never INFINITE) for a handle from
// service_private_lock_open(), or until `cancelEvent` (optional) is set. The
// handle stays open either way; on a held result the caller owns the mutex
// once more and releases it with ReleaseMutex.
static inline ServicePrivateLockStatus service_private_lock_wait(
        HANDLE mutex, DWORD timeoutMs, HANDLE cancelEvent, ServicePrivateLockDiag* diagOut) {
    ServicePrivateLockDiag localDiag = {};
    ServicePrivateLockDiag* diag = diagOut ? diagOut : &localDiag;
    if (!mutex || timeoutMs == INFINITE)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT,
                                         "wait-arguments", ERROR_INVALID_PARAMETER);
    HANDLE waits[2] = {mutex, cancelEvent};
    DWORD wait = WaitForMultipleObjects(cancelEvent ? 2u : 1u, waits, FALSE, timeoutMs);
    if (wait == WAIT_OBJECT_0) return SERVICE_PRIVATE_LOCK_ACQUIRED;
    if (wait == WAIT_ABANDONED_0) {
        diag->step = "wait-abandoned";
        diag->error = wait;
        return SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED;
    }
    if (cancelEvent && wait == WAIT_OBJECT_0 + 1)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_CANCELLED, "wait", wait);
    if (wait == WAIT_TIMEOUT)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_TIMEOUT, "wait", wait);
    return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_WAIT_FAILED, "wait",
                                     wait == WAIT_FAILED ? GetLastError() : wait);
}

// service_private_lock_open() then service_private_lock_wait(): on a held
// result `*mutexOut` is the handle to pass to service_private_lock_release();
// on every other result it is null and nothing stays open.
static inline ServicePrivateLockStatus service_private_lock_acquire(
        ServicePrivateLockNamespace* ns, const wchar_t* leaf, DWORD timeoutMs,
        HANDLE* mutexOut, ServicePrivateLockDiag* diagOut) {
    ServicePrivateLockDiag localDiag = {};
    ServicePrivateLockDiag* diag = diagOut ? diagOut : &localDiag;
    if (mutexOut) *mutexOut = nullptr;
    if (timeoutMs == INFINITE || !mutexOut)
        return service_private_lock_fail(diag, SERVICE_PRIVATE_LOCK_INVALID_ARGUMENT,
                                         "arguments", ERROR_INVALID_PARAMETER);
    HANDLE mutex = nullptr;
    ServicePrivateLockStatus status = service_private_lock_open(ns, leaf, &mutex, diag);
    if (status != SERVICE_PRIVATE_LOCK_ACQUIRED) return status;
    status = service_private_lock_wait(mutex, timeoutMs, nullptr, diag);
    if (!service_private_lock_status_held(status)) {
        CloseHandle(mutex);
        return status;
    }
    *mutexOut = mutex;
    return status;
}

static inline void service_private_lock_release(HANDLE mutex) {
    if (!mutex) return;
    ReleaseMutex(mutex);
    CloseHandle(mutex);
}

#endif  // _WIN32

#endif  // GREEN_CURVE_SERVICE_PRIVATE_LOCK_WIN32_H
