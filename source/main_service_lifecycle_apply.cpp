// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// ============================================================================
// Lifecycle apply authorization and terminal-write handling
// ============================================================================

// Called with the runtime lock when a failed Apply is about to retire active
// ownership and stop the fan worker (service_disable_automatic_restore).
// Without this handback, an active manual curve or fixed duty would stay
// stranded on the GPU with no worker left to adjust it as load rises.
// Returns true when unresolved or emergency manual fan ownership remains and
// the caller MUST keep ownership/fault records instead of clearing intent.
static bool service_release_owned_fan_on_write_failure(const char* origin) {
    const bool running = g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive;
    const bool ownedNonAuto = service_owned_fan_is_non_auto();
    const bool rollbackAuto = g_app.lastRollbackFanHandbackAutoVerified;
    const bool rollbackIncomplete = g_app.lastRollbackFanHandbackIncomplete;
    const bool mutated = g_app.fanMutationAttempted;
    const char* where = (origin && origin[0]) ? origin : "failed apply";
    FanEmergencyHandbackOutcome outcome = FAN_HANDBACK_OUTCOME_FAILED;
    char summary[192] = {};
    if (rollbackIncomplete) {
        // Rollback already ran nvml_emergency_fan_handback(); publish without a duplicate pass.
        outcome = (FanEmergencyHandbackOutcome)g_app.lastRollbackFanHandbackOutcome;
        StringCchCopyA(summary, ARRAY_COUNT(summary), g_app.lastRollbackFanHandbackSummary);
        g_app.lastRollbackFanHandbackIncomplete = false;
        g_app.lastRollbackFanHandbackOutcome = 0;
        g_app.lastRollbackFanHandbackSummary[0] = 0;
        stop_fan_curve_runtime();
    } else {
        if (!rollbackAuto && !running && !ownedNonAuto && !mutated) return false;
        if (!rollbackAuto && (g_app.deviceRemoved || nvml_crash_recovery_active())) {
            debug_log("apply failure fan handback: skipping NVML release during %s (deviceRemoved=%d crashRecovery=%d)\n",
                where, g_app.deviceRemoved ? 1 : 0, nvml_crash_recovery_active() ? 1 : 0);
            return false;
        }
        // Keep recovery NVML calls under the hardware wedge watchdog even with no worker.
        FanEmergencyHandbackReport report = {}; char fanDetail[192] = {}; bool autoVerified = rollbackAuto;
        if (rollbackAuto) { g_app.lastRollbackFanHandbackAutoVerified = false; }
        else { ServiceHardwareWorkScope hardwareWork("failed-apply fan handback"); autoVerified = nvml_emergency_fan_handback(&report, fanDetail, sizeof(fanDetail)); }
        stop_fan_curve_runtime();
        if (autoVerified) {
            g_app.fanMutationAttempted = false;
            service_fan_fault_clear_stale_handback(where);
            EnterCriticalSection(&g_appLock); g_app.activeFanMode = FAN_MODE_AUTO; g_app.activeFanFixedPercent = 0; LeaveCriticalSection(&g_appLock);
            debug_log("apply failure fan handback: %s (%s; %s)\n", rollbackAuto ? "reused verified rollback Auto" : "returned owned manual fan to driver Auto", where, fanDetail[0] ? fanDetail : "verified");
            return false;
        }
        outcome = report.outcome;
        StringCchCopyA(summary, ARRAY_COUNT(summary), report.summary);
    }
    ServiceFanFault fault = {};
    fault.kind = SERVICE_FAN_FAULT_REPEATED_FAILURES;
    fault.handback = fan_emergency_handback_to_wire(outcome);
    fault.serial = 1;
    set_message(fault.detail, sizeof(fault.detail), "%s; %s",
        summary[0] ? summary : "emergency handback incomplete", where);
    service_fan_runtime_handback_publish(&fault, true);
    populate_control_state(&g_serviceControlState);
    g_serviceControlStateValid = true;
    debug_log("apply failure fan handback: %s outcome=%s %s (%s)\n",
        rollbackIncomplete ? "preserved rollback" : "incomplete Auto",
        fan_emergency_handback_outcome_name(outcome),
        summary[0] ? summary : "none", where);
    return true;
}

// A failed automatic hardware write: the reducer locks out, the cause is
// recorded for the GUI (protocol v29), and automation is disabled.  Called
// with the runtime lock held, like the disable it wraps.
static void service_lifecycle_latch_write_failure(ServiceLifecycleTrigger trigger,
    const char* detail, const char* context) {
    EnterCriticalSection(&g_appLock);
    ServiceLifecycleEvent lockout = {};
    lockout.type = SERVICE_LIFECYCLE_EVENT_LOCKOUT;
    service_lifecycle_reduce_locked(&lockout);
    LeaveCriticalSection(&g_appLock);
    service_auto_apply_failure_record(trigger, detail);
    const bool keepEmergencyOwnership =
        service_release_owned_fan_on_write_failure(context);
    service_disable_automatic_restore(
        SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED, context,
        false, keepEmergencyOwnership);
}

#include "main_service_logon_authorization.h"

static bool service_lifecycle_revalidate_logon_context(
    const ServiceSessionConfigContext* originalContext,
    const DesiredSettings* originalDesired,
    int originalSlot,
    ServiceProfileSource originalSource,
    char* detail,
    size_t detailSize)
{
    ServiceSessionConfigContext currentContext = {};
    if (!service_resolve_session_config_context(
            originalContext->identity.sessionId, &currentContext,
            detail, detailSize)) {
        return false;
    }
    if (!service_lifecycle_identity_equal(
            &originalContext->identity, &currentContext.identity)) {
        set_message(detail, detailSize, "session identity changed before write");
        return false;
    }
    DesiredSettings currentDesired = {};
    int currentSlot = 0;
    ServiceProfileSource currentSource = SERVICE_PROFILE_SOURCE_NONE;
    ServiceLogonProfileResolveResult resolved =
        service_load_logon_profile_from_context(&currentContext,
            &currentDesired, &currentSlot, &currentSource);
    if (resolved == SERVICE_LOGON_PROFILE_RESOLVED &&
        !configured_gpu_selection_equal(&currentContext.configuredGpu,
            &originalContext->configuredGpu)) {
        set_message(detail, detailSize,
            "configured target GPU changed before write");
        return false;
    }
    if (resolved == SERVICE_LOGON_PROFILE_TRANSIENT) {
        // Not a change: the config could not be read now.  A busy config lock
        // has armed the worker's wait on it (main_service_sessions.cpp).
        set_message(detail, detailSize, "configured logon profile could not be re-read before write");
        return false;
    }
    if (resolved != SERVICE_LOGON_PROFILE_RESOLVED ||
        currentSlot != originalSlot || currentSource != originalSource) {
        set_message(detail, detailSize, "configured logon profile changed before write");
        return false;
    }
    char matchDetail[256] = {};
    if (!desired_settings_match_active_service_intent(
            originalDesired, &currentDesired, matchDetail,
            sizeof(matchDetail))) {
        set_message(detail, detailSize, "configured profile changed: %s",
            matchDetail[0] ? matchDetail : "intent differs");
        return false;
    }
    return true;
}

static bool service_lifecycle_target_gpu_still_matches(
    const GpuAdapterInfo* expected,
    const GpuAdapterInfo* current)
{
    // PCI identity when both sides carry it; a weak ordinal only on an
    // unambiguous one-adapter system (gpu_adapter_identity.h).
    return gpu_adapter_is_same_write_target(expected, current,
        g_app.adapterCount);
}

// `ownerRefusedOut` is set when the configured GPU is refused because another
// GPU still owns the active intent. That does not resolve by waiting, so the
// caller finishes the logon work instead of retrying it.
static bool service_lifecycle_select_context_gpu(
    const ServiceSessionConfigContext* context,
    GpuAdapterInfo* targetOut,
    char* detail,
    size_t detailSize,
    bool* ownerRefusedOut)
{
    if (targetOut) memset(targetOut, 0, sizeof(*targetOut));
    if (ownerRefusedOut) *ownerRefusedOut = false;
    if (!context) {
        set_message(detail, detailSize, "configured GPU context is missing");
        return false;
    }
    unsigned int resolvedIndex = context->selectedGpuIndex;
    ConfiguredGpuResolveResult resolution = resolve_configured_gpu_selection(
        &context->configuredGpu, g_app.adapters, g_app.adapterCount,
        &resolvedIndex);
    const bool moved = resolution == CONFIGURED_GPU_RESOLVE_STABLE &&
        resolvedIndex < g_app.adapterCount &&
        resolvedIndex < MAX_GPU_ADAPTERS &&
        configured_gpu_selection_location_moved(
            &context->configuredGpu, &g_app.adapters[resolvedIndex]);
    if (moved || resolution == CONFIGURED_GPU_RESOLVE_NOT_FOUND ||
        resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS) {
        // Lifecycle retries re-resolve the same context; log each distinct
        // stored-versus-live picture once instead of once per retry.
        static char lastLogged[256];
        char resolutionDetail[256] = {};
        format_configured_gpu_resolution_detail(&context->configuredGpu,
            g_app.adapters, g_app.adapterCount, resolutionDetail,
            sizeof(resolutionDetail));
        if (strcmp(lastLogged, resolutionDetail) != 0) {
            StringCchCopyA(lastLogged, ARRAY_COUNT(lastLogged),
                resolutionDetail);
            debug_log("lifecycle logon: configured GPU %s (%s)\n",
                moved ? "followed its model to a new PCI location"
                    : resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS
                        ? "is ambiguous" : "is not present",
                resolutionDetail);
        }
    }
    if (resolution == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL &&
        g_app.adapterCount > 1) {
        set_message(detail, detailSize,
            "legacy GPU ordinal is unsafe on a multi-adapter system; select the GPU again or republish the shared profile to persist its PCI identity");
        return false;
    }
    if (resolution == CONFIGURED_GPU_RESOLVE_NOT_FOUND ||
        resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS) {
        set_message(detail, detailSize,
            "configured GPU identity is %s",
            resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS
                ? "ambiguous" : "not present");
        return false;
    }
    if (resolvedIndex >= g_app.adapterCount ||
        resolvedIndex >= MAX_GPU_ADAPTERS) {
        set_message(detail, detailSize,
            "configured GPU index %u is not available",
            resolvedIndex);
        return false;
    }
    GpuAdapterInfo target = g_app.adapters[resolvedIndex];
    if (!target.valid) {
        set_message(detail, detailSize, "configured GPU is not valid");
        return false;
    }
    if (!target.pciInfoValid && g_app.adapterCount > 1) {
        set_message(detail, detailSize,
            "configured GPU identity is ambiguous on a multi-adapter system");
        return false;
    }
    if (target.pciInfoValid &&
        !gpu_adapter_has_valid_pci_location(&target) &&
        !gpu_adapter_pci_base_identity_is_unique(
            &target, g_app.adapters, g_app.adapterCount)) {
        set_message(detail, detailSize,
            "configured GPU PCI identity is duplicated and has no BDF");
        return false;
    }
    bool change = !g_app.selectedGpuIdentityValid ||
        g_app.selectedGpuIndex != target.nvapiIndex ||
        (target.pciInfoValid && g_app.selectedGpu.pciInfoValid &&
         !gpu_adapter_has_same_pci_identity(&g_app.selectedGpu, &target));
    // An automatic logon write never abandons a GPU that still owns the
    // active intent, present or not; only the owner's explicit Reset may.
    if (!service_intent_owner_permits_target(&target, change, false,
            "logon", detail, detailSize)) {
        if (ownerRefusedOut) *ownerRefusedOut = true;
        return false;
    }
    if (change) {
        debug_log("lifecycle logon: selecting immutable context GPU nvapi=%u nvml=%u pci=%d name=%s\n",
            target.nvapiIndex, target.nvmlIndex,
            target.pciInfoValid ? 1 : 0,
            target.name[0] ? target.name : "<unnamed>");
        reset_gpu_runtime_selection();
    }
    // Freeze the immutable per-session target through the final apply.  This
    // prevents a concurrent/global g_app.configPath change from making a later
    // hardware_initialize() re-read another account's selected_index.
    EnterCriticalSection(&g_appLock);
    if (change) {
        g_app.selectedGpuIndex = target.nvapiIndex;
        g_app.selectedNvmlIndex = target.nvmlIndex;
        g_app.selectedGpu = target;
        g_app.selectedGpuIdentityValid = true;
        g_app.selectedGpuOrdinalFallback = !target.pciInfoValid;
    }
    g_app.selectedGpuExplicit = true;
    LeaveCriticalSection(&g_appLock);
    if (targetOut) *targetOut = target;
    return true;
}

static void service_lifecycle_attempt_logon() {
    ServiceLifecycleIdentity identity = {};
    gc_u64 generation = 0;
    ServiceLifecycleTrigger trigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
    LONGLONG logoffGeneration = 0;
    if (!service_lifecycle_pending_logon_snapshot(
            &identity, &generation, &trigger, &logoffGeneration)) return;

    char detail[256] = {};
    ServiceLifecycleIdentity currentIdentity = {};
    ServiceSessionIdentityCheckResult identityCheck =
        service_verify_active_session_identity(&identity,
            &currentIdentity, detail, sizeof(detail));
    if (identityCheck == SERVICE_SESSION_IDENTITY_TRANSIENT) {
        EnterCriticalSection(&g_appLock);
        service_lifecycle_set_result_locked(trigger,
            SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle logon: identity prerequisite not ready: %s\n", detail);
        return;
    }
    if (identityCheck == SERVICE_SESSION_IDENTITY_SUPERSEDED) {
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_SUPERSEDED);
        debug_log("lifecycle logon: identity superseded before config resolve: %s\n", detail);
        return;
    }
    // If the auth LUID drifted between the snapshot (from task/token handoff)
    // and the live-session identity (from WTSQueryUserToken), update both the
    // lifecycle state and our local copy.  sessionId + SID are still enforced
    // by the check above; the auth LUID mismatch is a false-positive race on
    // early boot, not a real session replacement.
    if (currentIdentity.valid &&
        currentIdentity.authenticationId != identity.authenticationId) {
        EnterCriticalSection(&g_appLock);
        g_serviceLifecycleState.pendingLogonIdentity.authenticationId =
            currentIdentity.authenticationId;
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle logon: pending identity auth LUID updated from %llu to %llu\n",
            (unsigned long long)identity.authenticationId,
            (unsigned long long)currentIdentity.authenticationId);
        identity.authenticationId = currentIdentity.authenticationId;
    }

    ServiceSessionConfigContext context = {};
    if (!service_resolve_session_config_context(identity.sessionId, &context,
            detail, sizeof(detail))) {
        EnterCriticalSection(&g_appLock);
        service_lifecycle_set_result_locked(trigger,
            SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle logon: profile context not ready: %s\n", detail);
        return;
    }
    if (!service_lifecycle_identity_equal(&identity, &context.identity)) {
        debug_log("lifecycle logon: context identity mismatch (session=%lu expectedAuth=%llu contextAuth=%llu)\n",
            (unsigned long)identity.sessionId,
            (unsigned long long)identity.authenticationId,
            (unsigned long long)context.identity.authenticationId);
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_SUPERSEDED);
        return;
    }

    DesiredSettings desired = {};
    int slot = 0;
    ServiceProfileSource profileSource = SERVICE_PROFILE_SOURCE_NONE;
    // Arm the watches before the first selector read.  A post-read sample below
    // detects a rename/write that raced this attempt, eliminating the startup
    // lost-wakeup that previously made an early task handoff disappear forever.
    service_lifecycle_watch_config_context(&context);
    ServiceLogonProfileResolveResult profileResult =
        service_load_logon_profile_from_context(&context, &desired,
            &slot, &profileSource);
    if (service_lifecycle_consume_config_change_if_signaled()) {
        profileResult = SERVICE_LOGON_PROFILE_TRANSIENT;
        debug_log("lifecycle logon: config changed while resolving profile; retaining intent for a clean reread\n");
        // consume_config_change_if_signaled() rearms the directory handle.  The
        // change we just consumed may have been the only one, so queue an
        // immediate clean pass rather than waiting forever for a second edit.
        service_lifecycle_signal();
    }
    if (profileResult == SERVICE_LOGON_PROFILE_TRANSIENT) {
        EnterCriticalSection(&g_appLock);
        service_lifecycle_set_result_locked(trigger,
            SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY);
        LeaveCriticalSection(&g_appLock);
        return;
    }
    if (profileResult == SERVICE_LOGON_PROFILE_NONE) {
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_NO_PROFILE);
        return;
    }
    if (profileResult != SERVICE_LOGON_PROFILE_RESOLVED) {
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_FAILED);
        return;
    }

    DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (service_auto_restore_is_locked_out(&lockoutReason)) {
        EnterCriticalSection(&g_appLock);
        ServiceLifecycleEvent lockout = {};
        lockout.type = SERVICE_LIFECYCLE_EVENT_LOCKOUT;
        ServiceLifecycleDecision decision =
            service_lifecycle_reduce_locked(&lockout);
        service_lifecycle_set_result_locked(trigger, decision.result);
        LeaveCriticalSection(&g_appLock);
        return;
    }
    lock_service_runtime_as("logon apply");
    if (service_update_install_release_and_block()) return;
    lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (service_auto_restore_is_locked_out(&lockoutReason)) {
        unlock_service_runtime();
        EnterCriticalSection(&g_appLock);
        ServiceLifecycleEvent lockout = {};
        lockout.type = SERVICE_LIFECYCLE_EVENT_LOCKOUT;
        ServiceLifecycleDecision decision =
            service_lifecycle_reduce_locked(&lockout);
        service_lifecycle_set_result_locked(trigger, decision.result);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle logon: sticky lockout appeared while waiting for runtime serialization; no write\n");
        return;
    }
    bool writeAuthorized = false;
    bool writeAttempted = false;
    bool success = false;
    bool ownerRefused = false;
    bool fanHoldRefused = false;
    do {
        if (!service_lifecycle_logon_still_current(&identity, generation)) break;
        identityCheck = service_verify_active_session_identity(
            &identity, nullptr, detail, sizeof(detail));
        if (identityCheck != SERVICE_SESSION_IDENTITY_MATCH) break;
        if (nvml_crash_recovery_active()) {
            set_message(detail, sizeof(detail), "driver recovery is active");
            break;
        }
        if (!hardware_initialize(detail, sizeof(detail)) ||
            !g_app.loaded || g_app.numPopulated <= 0) {
            break;
        }
        GpuAdapterInfo targetGpu = {};
        if (!service_lifecycle_select_context_gpu(&context, &targetGpu,
                detail, sizeof(detail), &ownerRefused) ||
            g_app.deviceRemoved) {
            if (!detail[0]) {
                set_message(detail, sizeof(detail), "selected GPU is not ready");
            }
            break;
        }
        if (!g_app.loaded && !hardware_initialize(detail, sizeof(detail))) {
            break;
        }
        if (!service_lifecycle_revalidate_logon_context(&context, &desired,
                slot, profileSource, detail, sizeof(detail))) {
            break;
        }
        service_fan_hold_reconcile_locked("before logon apply", true);
        {
            EnterCriticalSection(&g_appLock);
            const bool fanHoldActive = fan_recovery_hold_published(g_serviceFanFault);
            const unsigned int fanHoldSerial = g_serviceFanFault.serial;
            LeaveCriticalSection(&g_appLock);
            if (fanHoldActive) {
                fanHoldRefused = true;
                set_message(detail, sizeof(detail),
                    "fan emergency hold is active (serial=%u); refusing automatic logon apply",
                    fanHoldSerial);
                break;
            }
        }
        identityCheck = service_verify_active_session_identity(
            &identity, nullptr, detail, sizeof(detail));
        GpuAdapterInfo currentTarget = g_app.selectedGpu;
        if (!currentTarget.valid &&
            g_app.selectedGpuIndex < g_app.adapterCount) {
            currentTarget = g_app.adapters[g_app.selectedGpuIndex];
        }
        if (identityCheck != SERVICE_SESSION_IDENTITY_MATCH ||
            g_app.deviceRemoved ||
            !service_lifecycle_target_gpu_still_matches(
                &targetGpu, &currentTarget)) {
            set_message(detail, sizeof(detail),
                "session or selected GPU changed before write");
            break;
        }
        if (!service_lifecycle_authorize_logon_write(
                &identity, generation, logoffGeneration)) {
            set_message(detail, sizeof(detail), "logon work was superseded");
            break;
        }
        writeAuthorized = true;

        bool hadPreviousIntent = g_serviceHasActiveDesired;
        GpuAdapterInfo previousRestoreTarget =
            g_serviceActiveDesiredGpu;
        service_refresh_selected_gpu_notification_best_effort(
            &currentTarget, "lifecycle logon pre-write target");
        ServiceSelectedGpuWriteEpoch gpuEpoch =
            service_selected_gpu_capture_write_epoch();
        DesiredSettings applyRequest = {};
        service_build_profile_transition_request(
            g_serviceHasActiveDesired ? &g_serviceActiveDesired : nullptr,
            &desired, &applyRequest);
        char result[512] = {};
        if (service_selected_gpu_write_epoch_is_current(gpuEpoch)) {
            success = service_apply_desired_settings(&applyRequest, false,
                result, sizeof(result), &writeAttempted, true, &desired);
        } else {
            StringCchCopyA(result, ARRAY_COUNT(result),
                "Selected GPU changed/was removed immediately before logon write");
        }
        if (!writeAttempted && hadPreviousIntent) {
            service_refresh_selected_gpu_notification_best_effort(
                &previousRestoreTarget,
                "restore prior target after logon preflight loss");
        }
        StringCchCopyA(detail, ARRAY_COUNT(detail),
            result[0] ? result : (success ? "applied" : "apply failed"));
        if (success) {
            service_refresh_selected_gpu_notification_best_effort(
                &g_serviceActiveDesiredGpu,
                "successful lifecycle logon target");
            service_capture_owner_identity("logon automation",
                identity.sessionId);
            EnterCriticalSection(&g_appLock);
            g_serviceActiveProfileSource = profileSource;
            g_serviceActiveProfileSlot = (unsigned int)slot;
            LeaveCriticalSection(&g_appLock);
            service_write_restart_reapply_snapshot();
            service_record_oc_apply_stamp();
        } else if (writeAttempted) {
            service_lifecycle_latch_write_failure(trigger, detail,
                "configured logon profile write failed");
        }
    } while (false);
    unlock_service_runtime();

    if (writeAuthorized) {
        service_lifecycle_complete_logon_write(&identity, success,
            writeAttempted, trigger);
        debug_log("lifecycle logon: hardware write slot=%d source=%u attempted=%d success=%d detail=%s\n",
            slot, (unsigned int)profileSource, writeAttempted ? 1 : 0,
            success ? 1 : 0,
            detail[0] ? detail : "none");
    } else if (identityCheck == SERVICE_SESSION_IDENTITY_SUPERSEDED) {
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_SUPERSEDED);
    } else if (ownerRefused || fanHoldRefused) {
        // Waiting cannot resolve it: only the owner's explicit Reset (which
        // supersedes automatic work) releases the intent, or a deliberate
        // user fan choice ends an emergency hold. Finish without a
        // write rather than retrying on every readiness signal.
        service_lifecycle_finish_logon_without_write(&identity, generation, trigger,
            SERVICE_LIFECYCLE_RESULT_FAILED);
        debug_log("lifecycle logon: configured GPU refused without hardware mutation (%s): %s\n",
            fanHoldRefused ? "fan emergency hold active" : "another GPU owns the active intent",
            detail[0] ? detail : "refused");
    } else {
        EnterCriticalSection(&g_appLock);
        service_lifecycle_set_result_locked(trigger,
            SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle logon: prerequisites remain pending without hardware mutation: %s\n",
            detail[0] ? detail : "not ready");
    }
}

static volatile LONG g_serviceStandbyCurveWaitPending = 0;
// Guarded by g_appLock.
static gc_u64 g_serviceStandbyCurveWaitGeneration = 0;
static unsigned int g_serviceStandbyCurveWaitRetries = 0;
static const unsigned int SERVICE_STANDBY_CURVE_WAIT_MAX_RETRIES = 20u;

static bool service_standby_curve_wait_consume_retry() {
    if (InterlockedExchangeAdd(&g_serviceStandbyCurveWaitPending, 0) == 0) return false;
    bool exhausted = false;
    unsigned int attempts = 0;
    bool wake = false;
    EnterCriticalSection(&g_appLock);
    const bool pending = g_serviceLifecycleState.standbyPending &&
        !g_serviceLifecycleState.standbyWriteIssued &&
        !g_serviceLifecycleState.driverPending &&
        !g_serviceLifecycleState.lockedOut &&
        !g_serviceLifecycleState.stopped;
    const gc_u64 gen = g_serviceLifecycleState.suspendGeneration;
    if (!pending || gen != g_serviceStandbyCurveWaitGeneration) {
        InterlockedExchange(&g_serviceStandbyCurveWaitPending, 0);
        g_serviceStandbyCurveWaitRetries = 0;
    } else if (g_serviceStandbyCurveWaitRetries >= SERVICE_STANDBY_CURVE_WAIT_MAX_RETRIES) {
        InterlockedExchange(&g_serviceStandbyCurveWaitPending, 0);
        exhausted = true;
        attempts = g_serviceStandbyCurveWaitRetries;
    } else {
        ++g_serviceStandbyCurveWaitRetries;
        wake = true;
    }
    LeaveCriticalSection(&g_appLock);
    if (exhausted) {
        debug_log("lifecycle standby: curve-wait retry budget exhausted (%u attempts); waiting for a real PnP/readiness signal\n",
            attempts);
    }
    return wake;
}

static void service_lifecycle_attempt_standby_restore() {
    EnterCriticalSection(&g_appLock);
    bool pending = g_serviceLifecycleState.standbyPending &&
        !g_serviceLifecycleState.standbyWriteIssued &&
        !g_serviceLifecycleState.driverPending &&
        !g_serviceLifecycleState.lockedOut;
    const gc_u64 suspendGeneration = g_serviceLifecycleState.suspendGeneration;
    LeaveCriticalSection(&g_appLock);
    if (!pending) {
        InterlockedExchange(&g_serviceStandbyCurveWaitPending, 0);
        return;
    }

    DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (service_auto_restore_is_locked_out(&lockoutReason)) {
        lock_service_runtime_as("standby restore paused");
        if (!service_update_install_release_and_block()) {
            if (g_serviceHasActiveDesired && !service_unverified_domains_locked())
                service_mark_settings_not_in_force("resume while automatic restore is paused");
            unlock_service_runtime();
        }
        EnterCriticalSection(&g_appLock);
        ServiceLifecycleEvent event = {};
        event.type = SERVICE_LIFECYCLE_EVENT_LOCKOUT;
        service_lifecycle_reduce_locked(&event);
        LeaveCriticalSection(&g_appLock);
        return;
    }
    DesiredSettings desired = {};
    GpuAdapterInfo target = {};
    lock_service_runtime_as("standby restore");
    if (service_update_install_release_and_block()) return;
    lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (service_auto_restore_is_locked_out(&lockoutReason)) {
        if (g_serviceHasActiveDesired && !service_unverified_domains_locked())
            service_mark_settings_not_in_force("resume while automatic restore is paused");
        unlock_service_runtime();
        EnterCriticalSection(&g_appLock);
        ServiceLifecycleEvent event = {};
        event.type = SERVICE_LIFECYCLE_EVENT_LOCKOUT;
        service_lifecycle_reduce_locked(&event);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle standby: sticky lockout appeared while waiting for runtime serialization; no write\n");
        return;
    }
    // A fan runtime handback between suspend and now kept the intent it
    // replaced; replay that instead, once (service_standby_fan_stash_policy.h).
    EnterCriticalSection(&g_appLock);
    const gc_u64 stashEpoch = g_serviceLifecycleState.standbyStashEpoch;
    LeaveCriticalSection(&g_appLock);
    ServiceStandbyFanStash fanStash = {};
    const bool replayFanStash = service_standby_fan_stash_peek(
        stashEpoch, &fanStash) == SERVICE_STANDBY_FAN_STASH_REPLAY;
    if (replayFanStash) {
        debug_log("lifecycle standby: replaying the intent a fan handback replaced during this standby"
                  " (epoch=%llu fanMode=%s ownedNow=%d)\n",
            (unsigned long long)stashEpoch,
            fan_mode_label(fan_owned_intent_mode(fanStash.replaced.hasFan != 0,
                fanStash.replaced.fanMode, fanStash.replaced.fanAuto != 0)),
            g_serviceHasActiveDesired ? 1 : 0);
    }
    const DesiredSettings* restoreIntent = nullptr;
    if (!service_standby_restore_select(replayFanStash, &fanStash,
            g_serviceHasActiveDesired, &g_serviceActiveDesired,
            &g_serviceActiveDesiredGpu, &restoreIntent, &target)) {
        unlock_service_runtime();
        EnterCriticalSection(&g_appLock);
        g_serviceLifecycleState.standbyPending = false;
        g_serviceLastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
        g_serviceLastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NO_PROFILE;
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle standby: no in-memory active intent; no write\n");
        return;
    }
    service_build_full_restore_request(restoreIntent, &desired);
    service_mark_settings_not_in_force("resume; restore not done yet");
    char detail[512] = {};
    bool ready = hardware_initialize(detail, sizeof(detail));
    if (ready && target.valid) {
        ready = service_select_restart_reapply_gpu(&target,
            detail, sizeof(detail));
    }

    // Clients see what the GPU runs now, also when the restore below has to wait
    // or is refused.  Never validate or apply against a stale curve if reading
    // fresh controls after suspend failed.
    if (ready && !service_read_controls_after_loss("resume")) {
        ready = false;
        set_message(detail, sizeof(detail), "fresh VF controls are not readable yet after resume");
    }

    bool fanHoldKept = false;
    if (ready && !replayFanStash) {
        if (service_fan_hold_reconcile_locked("before standby restore", true, true)) {
            if (!service_standby_restore_select(false, nullptr,
                    g_serviceHasActiveDesired, &g_serviceActiveDesired,
                    &g_serviceActiveDesiredGpu, &restoreIntent, &target)) {
                unlock_service_runtime();
                EnterCriticalSection(&g_appLock);
                g_serviceLifecycleState.standbyPending = false;
                g_serviceLastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
                g_serviceLastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NO_PROFILE;
                LeaveCriticalSection(&g_appLock);
                debug_log("lifecycle standby: held fan returned to driver Auto on resume; no other intent to restore\n");
                return;
            }
            service_build_full_restore_request(restoreIntent, &desired);
        } else {
            EnterCriticalSection(&g_appLock);
            fanHoldKept = fan_recovery_hold_published(g_serviceFanFault);
            const unsigned int fanHoldSerial = g_serviceFanFault.serial;
            LeaveCriticalSection(&g_appLock);
            if (fanHoldKept) {
                fan_intent_strip(&desired);
                if (!service_scoped_has_owned_intent(desired)) {
                    unlock_service_runtime();
                    EnterCriticalSection(&g_appLock);
                    g_serviceLifecycleState.standbyPending = false;
                    g_serviceLastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
                    g_serviceLastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NO_PROFILE;
                    LeaveCriticalSection(&g_appLock);
                    debug_log("lifecycle standby: keeping fan emergency hold (serial=%u); no non-fan intent to restore\n",
                        fanHoldSerial);
                    return;
                }
                debug_log("lifecycle standby: keeping fan emergency hold (serial=%u) across resume restore\n",
                    fanHoldSerial);
            }
        }
    }

    // Judged by an unfilled curve, a good intent looks impossible or is written
    // half.  The restore stays pending; the next readiness signal tries again.
    if (ready && !vf_curve_has_intent_points(*restoreIntent, g_app.curve)) {
        ready = false;
        set_message(detail, sizeof(detail), "the VF curve is not filled in yet (%d points, lock point %d)",
            g_app.numPopulated, restoreIntent->hasLock ? restoreIntent->lockCi : -1);
    }

    ServiceLifecycleDecision authorization = {};
    if (ready && !g_app.deviceRemoved) {
        ServiceLifecycleEvent start = {};
        start.type = SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_STARTED;
        EnterCriticalSection(&g_appLock);
        if (!service_lifecycle_selected_gpu_recovery_cue_pending_locked()) {
            authorization = service_lifecycle_reduce_locked(&start);
        }
        LeaveCriticalSection(&g_appLock);
    }

    bool success = false;
    bool writeAuthorized = authorization.authorizeStandbyWrite != 0;
    bool writeAttempted = false;
    bool notPossible = false;
    ServiceOcApplyProofStamp matureProof = {};
    ULONGLONG matureProofAgeMs = 0;
    bool preserveMatureProof = false;
    bool proofCommitOk = false;
    if (writeAuthorized) {
        preserveMatureProof = service_capture_mature_oc_apply_proof(
            &matureProof, &matureProofAgeMs);
        GpuAdapterInfo standbyTarget = g_app.selectedGpu.valid
            ? g_app.selectedGpu : target;
        service_refresh_selected_gpu_notification_best_effort(
            &standbyTarget, "standby restore pre-write target");
        ServiceSelectedGpuWriteEpoch gpuEpoch =
            service_selected_gpu_capture_write_epoch();
        gc_u32 applySeverity = (gc_u32)SERVICE_OUTCOME_SEVERITY_ERROR;
        if (service_selected_gpu_write_epoch_is_current(gpuEpoch)) {
            success = service_apply_desired_settings(&desired, false,
                detail, sizeof(detail), &writeAttempted, true, nullptr,
                &applySeverity, replayFanStash, fanHoldKept);
            notPossible = !success && !writeAttempted && g_app.lastApplyRefusedAsImpossible;
        } else {
            StringCchCopyA(detail, ARRAY_COUNT(detail),
                "Selected GPU changed/was removed immediately before standby restore");
        }
        // A refusal before any hardware write leaves the restore pending (the
        // reducer retries it on the next readiness cue), so it keeps the stash.
        if (service_standby_fan_stash_used_up(replayFanStash, success, writeAttempted))
            service_standby_fan_stash_consume(success);
        if (success) {
            if (service_standby_fan_stash_should_restore_profile(
                    replayFanStash, success, applySeverity)) {
                // The replayed intent is the profile the handback detached.
                EnterCriticalSection(&g_appLock);
                g_serviceActiveProfileSource = fanStash.replacedProfileSource;
                g_serviceActiveProfileSlot = fanStash.replacedProfileSlot;
                LeaveCriticalSection(&g_appLock);
                debug_log("lifecycle standby: fan handback replay restored profile attribution source=%u slot=%d\n",
                    (unsigned int)fanStash.replacedProfileSource, fanStash.replacedProfileSlot);
            } else if (replayFanStash) {
                debug_log("lifecycle standby: fan handback replay kept ad-hoc profile attribution (severity=%s)\n",
                    service_outcome_severity_name(applySeverity));
            }
            service_refresh_selected_gpu_notification_best_effort(
                &g_serviceActiveDesiredGpu,
                "successful standby restore target");
            if (preserveMatureProof) {
                proofCommitOk = service_restore_mature_oc_apply_proof(
                    matureProof);
            } else {
                proofCommitOk = service_record_oc_apply_stamp();
            }
            service_write_restart_reapply_snapshot();
        } else if (writeAttempted) {
            service_lifecycle_latch_write_failure(
                SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME, detail,
                "standby resume restore write failed");
        }
    }
    unlock_service_runtime();

    if (writeAuthorized) {
        EnterCriticalSection(&g_appLock);
        InterlockedExchange(&g_serviceStandbyCurveWaitPending, 0);
        g_serviceStandbyCurveWaitRetries = 0;
        LeaveCriticalSection(&g_appLock);
        ServiceLifecycleEvent finish = {};
        finish.type = SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_FINISHED;
        finish.success = success;
        finish.writeAttempted = writeAttempted;
        finish.notPossible = notPossible;
        EnterCriticalSection(&g_appLock);
        ServiceLifecycleDecision decision = service_lifecycle_reduce_locked(&finish);
        service_lifecycle_set_result_locked(
            SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME, decision.result);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle standby: full-intent restore attempted=%d success=%d notPossible=%d fanStashReplay=%d proof=%s priorAgeMs=%llu detail=%s\n",
            writeAttempted ? 1 : 0, success ? 1 : 0, notPossible ? 1 : 0, replayFanStash ? 1 : 0,
            !success ? "not-committed" : !proofCommitOk
                ? "commit-failed-lockout" : preserveMatureProof
                ? "preserved-mature" : "restarted",
            (unsigned long long)matureProofAgeMs,
            detail[0] ? detail : "none");
    } else {
        // Readiness did not authorize a hardware write.  Keep the single
        // generation pending and let the watchdog retry boundedly in case the
        // driver emits no PnP/DXGI event when the VF curve finishes populating.
        unsigned int retries = 0;
        EnterCriticalSection(&g_appLock);
        if (suspendGeneration != g_serviceStandbyCurveWaitGeneration) {
            g_serviceStandbyCurveWaitGeneration = suspendGeneration;
            g_serviceStandbyCurveWaitRetries = 0;
        }
        retries = g_serviceStandbyCurveWaitRetries;
        InterlockedExchange(&g_serviceStandbyCurveWaitPending, 1);
        LeaveCriticalSection(&g_appLock);
        debug_log("lifecycle standby: GPU prerequisite not ready; restore remains pending (retry=%u/%u): %s\n",
            retries, SERVICE_STANDBY_CURVE_WAIT_MAX_RETRIES,
            detail[0] ? detail : "unknown");
    }
}
