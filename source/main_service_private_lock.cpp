// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The service's cross-process locks: the automatic-restore lockout state and
// the recovery ledger, shared by the service and its controlled-restart
// helper. They live in the LocalSystem-bound private namespace of
// service_private_lock_win32.h, so no other account can create, open or hold
// them; every wait is bounded and every failure fails closed in the caller.
// Included by main_shell.cpp ahead of the ledger and persistence shards.

#include "service_private_lock_win32.h"

// A holder reads or rewrites a few small files and one registry value. A
// lock held this long means its holder is wedged, and the caller fails
// closed instead of waiting with it.
#define SERVICE_PRIVATE_LOCK_WAIT_MS 30000u

static ServicePrivateLockNamespace g_servicePrivateLockNamespace =
    SERVICE_PRIVATE_LOCK_NAMESPACE_INIT(L"GreenCurve-Service-v1",
                                        L"GreenCurveServiceLocks", nullptr);
static volatile LONG g_servicePrivateLockReadyLogged = 0;

static const wchar_t* const SERVICE_AUTO_RESTORE_LOCKOUT_LOCK_NAME = L"AutoRestoreLockout-v1";
static const wchar_t* const SERVICE_RECOVERY_LEDGER_LOCK_NAME = L"RecoveryLedger-v1";

// The held lock, or null after logging why. Repeats of a failure are
// rate-limited: the first three, then every 64th with the running count.
static HANDLE service_acquire_private_lock(const wchar_t* leaf, const char* purpose,
                                           volatile LONG* failureCount) {
    HANDLE mutex = nullptr;
    ServicePrivateLockDiag diag = {};
    ServicePrivateLockStatus status = service_private_lock_acquire(
        &g_servicePrivateLockNamespace, leaf, SERVICE_PRIVATE_LOCK_WAIT_MS, &mutex, &diag);
    if (service_private_lock_status_held(status)) {
        if (InterlockedCompareExchange(&g_servicePrivateLockReadyLogged, 1, 0) == 0) {
            debug_log("service private lock: namespace %s (first lock: %s)\n",
                diag.namespaceOpened ? "opened from another service process" : "created",
                purpose);
        }
        if (status == SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED) {
            debug_log("service private lock: %s was abandoned by an exited holder; "
                "continuing with ownership\n", purpose);
        }
        return mutex;
    }
    LONG failures = failureCount ? InterlockedIncrement(failureCount) : 1;
    if (failures <= 3 || (failures % 64) == 0) {
        debug_log("service private lock: %s %s (step=%s error=%lu existed=%d "
            "nsOpened=%d failures=%ld); failing closed\n",
            purpose, service_private_lock_status_name(status),
            diag.step ? diag.step : "?", (unsigned long)diag.error,
            diag.objectExisted ? 1 : 0, diag.namespaceOpened ? 1 : 0, (long)failures);
    }
    return nullptr;
}

// The config lock's namespaces are checked against the creating thread's
// token, so the service opens its handles at startup, before any thread
// impersonates a client; a failure leaves every config transaction failing
// closed, which this line names.
static void service_prepare_config_lock() {
    char lockErr[96] = {};
    bool lockReady = config_storage_lock_prepare(lockErr, sizeof(lockErr));
    debug_log("service state: config lock %s%s%s\n", lockReady ? "ready" : "UNAVAILABLE",
        lockReady ? "" : ": ", lockReady ? "" : lockErr);
}
