// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// main_service_logon_authorization.h -- whether a pending logon may still write,
// and how it is closed.  Included by main_service_lifecycle_apply.cpp.

#ifndef GREEN_CURVE_MAIN_SERVICE_LOGON_AUTHORIZATION_H
#define GREEN_CURVE_MAIN_SERVICE_LOGON_AUTHORIZATION_H

static bool service_lifecycle_pending_logon_snapshot(
    ServiceLifecycleIdentity* identityOut,
    gc_u64* generationOut,
    ServiceLifecycleTrigger* triggerOut,
    LONGLONG* logoffGenerationOut)
{
    if (!identityOut || !generationOut || !triggerOut ||
        !logoffGenerationOut) return false;
    EnterCriticalSection(&g_appLock);
    bool pending = g_serviceLifecycleState.logonPending &&
        !g_serviceLifecycleState.logonWriteIssued &&
        !g_serviceLifecycleState.driverPending &&
        !g_serviceLifecycleState.lockedOut;
    if (pending) {
        *identityOut = g_serviceLifecycleState.pendingLogonIdentity;
        *generationOut = g_serviceLifecycleState.logonGeneration;
        *triggerOut = g_serviceLifecycleState.pendingLogonTrigger;
        *logoffGenerationOut = InterlockedCompareExchange64(
            &g_serviceLogoffEventGeneration, 0, 0);
    }
    LeaveCriticalSection(&g_appLock);
    return pending;
}

static bool service_lifecycle_logon_still_current(
    const ServiceLifecycleIdentity* identity,
    gc_u64 generation)
{
    EnterCriticalSection(&g_appLock);
    bool pending = g_serviceLifecycleState.logonPending;
    bool writeNotIssued = !g_serviceLifecycleState.logonWriteIssued;
    bool sameGeneration = g_serviceLifecycleState.logonGeneration == generation;
    bool sameIdentity = service_lifecycle_identity_equal(
        &g_serviceLifecycleState.pendingLogonIdentity, identity);
    bool current = pending && writeNotIssued && sameGeneration && sameIdentity;
    LeaveCriticalSection(&g_appLock);
    if (!current) {
        debug_log("lifecycle logon: logon_still_current false (pending=%d writeNotIssued=%d sameGeneration=%d sameIdentity=%d gen=%llu)\n",
            pending ? 1 : 0, writeNotIssued ? 1 : 0,
            sameGeneration ? 1 : 0, sameIdentity ? 1 : 0,
            (unsigned long long)generation);
    }
    return current;
}

static void service_lifecycle_finish_logon_without_write(
    const ServiceLifecycleIdentity* identity,
    gc_u64 generation,
    ServiceLifecycleTrigger trigger,
    ServiceLifecycleResult result)
{
    EnterCriticalSection(&g_appLock);
    if (g_serviceLifecycleState.logonPending &&
        !g_serviceLifecycleState.logonWriteIssued &&
        g_serviceLifecycleState.logonGeneration == generation &&
        service_lifecycle_identity_equal(
            &g_serviceLifecycleState.pendingLogonIdentity, identity)) {
        g_serviceLifecycleState.logonPending = false;
        g_serviceLifecycleState.pendingLogonTrigger =
            SERVICE_LIFECYCLE_TRIGGER_NONE;
        memset(&g_serviceLifecycleState.pendingLogonIdentity, 0,
            sizeof(g_serviceLifecycleState.pendingLogonIdentity));
        service_lifecycle_set_result_locked(trigger, result);
    }
    LeaveCriticalSection(&g_appLock);
}

static bool service_lifecycle_authorize_logon_write(
    const ServiceLifecycleIdentity* identity,
    gc_u64 generation,
    LONGLONG capturedLogoffGeneration)
{
    ServiceLifecycleEvent event = {};
    event.type = SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_STARTED;
    event.identity = *identity;
    EnterCriticalSection(&g_appLock);
    bool matchingLogoffArrived =
        InterlockedCompareExchange64(
            &g_serviceLogoffEventGeneration, 0, 0) !=
                capturedLogoffGeneration &&
        (DWORD)InterlockedCompareExchange(
            &g_serviceLastLogoffSessionId, -1, -1) == identity->sessionId;
    bool sameGeneration = g_serviceLifecycleState.logonGeneration == generation;
    bool selectedGpuRecoveryPending =
        service_lifecycle_selected_gpu_recovery_cue_pending_locked();
    ServiceLifecycleDecision decision = sameGeneration &&
        !matchingLogoffArrived && !selectedGpuRecoveryPending
        ? service_lifecycle_reduce_locked(&event)
        : ServiceLifecycleDecision{};
    LeaveCriticalSection(&g_appLock);
    return decision.authorizeLogonWrite != 0;
}

static void service_lifecycle_complete_logon_write(
    const ServiceLifecycleIdentity* identity,
    bool success,
    bool writeAttempted,
    ServiceLifecycleTrigger trigger)
{
    ServiceLifecycleEvent event = {};
    event.type = SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_FINISHED;
    event.identity = *identity;
    event.success = success;
    event.writeAttempted = writeAttempted;
    EnterCriticalSection(&g_appLock);
    ServiceLifecycleDecision decision = service_lifecycle_reduce_locked(&event);
    service_lifecycle_set_result_locked(trigger, decision.result);
    LeaveCriticalSection(&g_appLock);
}

#endif  // GREEN_CURVE_MAIN_SERVICE_LOGON_AUTHORIZATION_H
