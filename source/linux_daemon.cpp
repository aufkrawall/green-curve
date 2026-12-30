// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_daemon.cpp — root GPU-control daemon + thin-client transport.
// See linux_daemon.h.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE  // struct ucred + SO_PEERCRED
#endif

#include "linux_daemon.h"
#include "log_redaction_policy.h"
#include "linux_backend.h"
#include "linux_gpu_controller.h"
#include "linux_crash_breadcrumb.h"
#include "linux_daemon_state.h"
#include "linux_graphics_recovery_policy.h"
#include "linux_debug_log.h"
#include "linux_gpu_selection.h"
// The SAME per-identity admission policy the Windows pipe transport runs.  It is
// host-neutral pure logic (a monotonic clock in, a decision out), so reusing it
// here is a port of an existing, tested control rather than a second design.
#include "service_ipc_throttle_policy.h"
// What the bucket cannot ration on a single-threaded loop: time spent waiting
// on a stalled peer, repaid in time.
#include "linux_daemon_stall_policy.h"
#include "linux_daemon_peer_log.h"
#include "linux_mutation_authority.h"
#include "profile_persistence_policy.h"
// The platform-neutral "replay the complete active intent" request builder the
// Windows standby and driver-recovery paths use.  Shared deliberately: it is
// what decides that a replay resets the OC baseline first, and that decision
// must not be reimplemented per platform.
#include "service_lifecycle_policy.h"
#include "service_scoped_apply_policy.h"
#include "startup_snapshot_policy.h"
#include "platform.h"
#include "fan_curve.h"
#include "fan_runtime_policy.h"
#include "fan_intent_policy.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>  // getpwnam: a primary-group member never appears in gr_mem
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif
#ifndef APP_BUILD_NUMBER
#define APP_BUILD_NUMBER 0
#endif

// Every daemon and client-transport diagnostic goes through the shared file
// sink.  The daemon additionally mirrors to stderr (systemd routes it to the
// journal); interactive clients do not, because stderr is the terminal the TUI
// is about to take over and transport chatter used to land on top of the user's
// shell before the alternate screen was even entered.
static void dlog(const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
static void dlog(const char* fmt, ...) {
    if (!linux_debug_log_is_enabled()) return;
    char text[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    gc_vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    linux_debug_logf("%s", text);
}

#include "linux_daemon_transport.cpp"

// ===========================================================================
// Client side convenience requests
// ===========================================================================

#include "linux_daemon_client.h"


#include "linux_daemon_client_verbs.cpp"

// ===========================================================================
// Daemon side
// ===========================================================================
// Process-wide: the driver libraries every GPU state binds against
// (linux_driver_context.h) and the one lock serializing requests, the fan
// worker and backend (re)initialization.
static LinuxDriverContext g_driver = {};
static pl_mutex g_lock;
// The GPU this daemon binds is a LinuxGpuController owned by
// daemon_run_owned(); every other function receives it as `ctl`.

#include "linux_operation_runtime.h"
#include "linux_daemon_lifecycle.h"

static bool store_daemon_record(LinuxGpuController& ctl, LinuxDaemonRecordState state,
                                const GpuAdapterInfo* target,
                                const DesiredSettings* desired,
                                char* err, size_t errSize,
                                gc_u64 operationId = 0,
                                gc_u32 operationState = SERVICE_OPERATION_NONE,
                                GpuLocationRole role = GPU_LOCATION_ROLE_UNRECORDED,
                                const LinuxGpuUuid* uuid = nullptr,
                                gc_u32 preparedMemSurfaces = 0,
                                bool clearActiveMemSurfaces = false) {
    if (state == LINUX_DAEMON_RECORD_ACTIVE && !ctl.gpu.writeIdentityResolved) return false;  // never an unproven card
    if (role == GPU_LOCATION_ROLE_UNRECORDED)
        role = ctl.hasActiveDesired && linux_gpu_identity_matches(target, &ctl.activeTarget) &&
            ctl.activeTargetRole == GPU_LOCATION_ROLE_REQUIRED
            ? GPU_LOCATION_ROLE_REQUIRED : linux_gpu_selection_location_role(ctl.gpu, target);
    LinuxDaemonStateRecord record = {};
    const LinuxGpuUuid* seen = ctl.gpu.writeIdentityResolved && linux_gpu_identity_matches(target, &ctl.gpu.selectedGpu)
        ? linux_backend_selected_uuid(&ctl.gpu) : nullptr;  // a revoked binding's read names no card
    const LinuxGpuUuid binding = uuid ? *uuid : linux_gpu_uuid_retain(seen, nullptr);  // a pinned binding is kept
    const gc_u32 memSurfaces = target && target->valid == 1
        ? (state == LINUX_DAEMON_RECORD_ACTIVE && clearActiveMemSurfaces ? 0u
           : (ctl.gpu.memoryControlSurfaces | (state == LINUX_DAEMON_RECORD_PREPARED ? preparedMemSurfaces : 0u))) : 0u;
    linux_daemon_record_initialize(&record, state, target, desired, operationId, operationState, role, &binding,
        ctl.gpu.graphicsRecovery.covered | (state == LINUX_DAEMON_RECORD_PREPARED && desired
            ? graphics_scalar_recovery_bit(desired_named_graphics_surface(*desired)) : 0u), memSurfaces);
    if (state == LINUX_DAEMON_RECORD_PREPARED)
        return graphics_scalar_operation_prepare(ctl.gpu.graphicsRecovery, record.graphicsControlSurfaces,
            [&] { return linux_daemon_state_store(GC_DAEMON_STATE_FILE, &record, err, errSize); });
    const bool stored = linux_daemon_state_store(GC_DAEMON_STATE_FILE, &record, err, errSize);
    if (stored && state == LINUX_DAEMON_RECORD_ACTIVE) ctl.savedIntentFromEarlierBoot = false;
    return stored;
}

// False when nothing was restored: the write failed, or a failed hardware
// rollback leaves no earlier record that may be published again.
static bool restore_committed_record(LinuxGpuController& ctl, bool rollbackOk,
                                     bool wasUncertain, bool hadPrevious,
                                     const GpuAdapterInfo* previousTarget,
                                     const DesiredSettings* previousDesired,
                                     const LinuxDaemonStateRecord* uncertainRecord,
                                     const LinuxDaemonStateRecord* diskPreimage,
                                     GpuLocationRole role = GPU_LOCATION_ROLE_UNRECORDED,
                                     const LinuxGpuUuid* uuid = nullptr) {
    char err[256] = {};
    switch (linux_failed_operation_record(wasUncertain, hadPrevious, rollbackOk)) {
        case LINUX_FAILED_OPERATION_MARK_UNCERTAIN:
            return false;
        case LINUX_FAILED_OPERATION_KEEP_UNCERTAIN: {
            if (uncertainRecord) {
                const LinuxDaemonStateRecord restored =
                    linux_daemon_record_as_uncertain(uncertainRecord);
                const bool ok = linux_daemon_state_store(GC_DAEMON_STATE_FILE,
                                                         &restored, err, sizeof(err));
                dlog("daemon state: restored prior uncertain intent ok=%d%s%s\n",
                     ok ? 1 : 0, err[0] ? ": " : "", err);
                return ok;
            }
            const GpuLocationRole keptRole = role != GPU_LOCATION_ROLE_UNRECORDED
                ? role : (hadPrevious ? ctl.activeTargetRole : GPU_LOCATION_ROLE_UNRECORDED);
            const LinuxGpuUuid* keptUuid = uuid ? uuid
                : (hadPrevious ? &ctl.activeTargetUuid : nullptr);
            const bool ok = store_daemon_record(ctl, LINUX_DAEMON_RECORD_UNCERTAIN,
                hadPrevious ? previousTarget : &ctl.gpu.selectedGpu,
                hadPrevious ? previousDesired : nullptr,
                err, sizeof(err), 0, SERVICE_OPERATION_NONE, keptRole, keptUuid);
            dlog("daemon state: failed operation kept the uncertain record ok=%d%s%s\n",
                 ok ? 1 : 0, err[0] ? ": " : "", err);
            return ok;
        }
        case LINUX_FAILED_OPERATION_RESTORE_ACTIVE:
            if (diskPreimage && diskPreimage->state == LINUX_DAEMON_RECORD_ACTIVE &&
                linux_gpu_uuid_compatible(&diskPreimage->targetUuid, &ctl.activeTargetUuid) &&
                (linux_gpu_identity_matches(&diskPreimage->targetGpu, previousTarget) ||
                 (linux_gpu_uuid_valid(&ctl.activeTargetUuid) &&
                  linux_gpu_uuid_valid(&diskPreimage->targetUuid))))
                return linux_daemon_state_store(GC_DAEMON_STATE_FILE, diskPreimage, err, sizeof(err));
            return store_daemon_record(ctl, LINUX_DAEMON_RECORD_ACTIVE, previousTarget,
                                       previousDesired, err, sizeof(err), 0, SERVICE_OPERATION_NONE,
                                       ctl.activeTargetRole, &ctl.activeTargetUuid);
        case LINUX_FAILED_OPERATION_REMOVE_RECORD:
            break;
    }
    if (diskPreimage) {  // policy "none", no intent in memory: put the replaced journal back intact
        const bool ok = linux_daemon_state_store(GC_DAEMON_STATE_FILE, diskPreimage, err, sizeof(err));
        dlog("daemon state: failed operation restored the journal it replaced ok=%d state=%u%s%s\n",
             ok ? 1 : 0, diskPreimage->state, err[0] ? ": " : "", err);
        return ok;
    }
    return linux_daemon_state_remove(GC_DAEMON_STATE_FILE, err, sizeof(err));
}

#include "linux_daemon_record_recovery.h"
#include "linux_daemon_journal.h"
// The fan ownership marker and once-per-crash startup handback.  Before the
// unattended-write path below, which records ownership through it.
#include "linux_fan_ownership.h"
// Whether a boot ended with settings applied; the pre-write hook below and in
// the unattended-write path, the start check and the clean-stop mark.
#include "linux_boot_end_runtime.h"
// The suspend window and the copy a fan lockout inside it keeps; used by the
// fan worker and the resume restore below.
#include "linux_standby_fan_stash.h"
#include "linux_daemon_snapshot_runtime.cpp"
// The single unattended-write path, shared by both boot-apply modes and the
// standby-resume restore.  Needs store_daemon_record(), populate_snapshot(),
// the fan runtime and the guard helpers above it, and must precede the boot
// policy below, which calls into it.
#include "linux_daemon_scoped_apply.h"
#include "linux_auto_restore_runtime.h"
// The whole boot-apply policy feature: client requests, the two daemon request
// handlers, the startup write, and the once-per-start record load.  Needs
// store_daemon_record() and populate_snapshot() above it.
#include "linux_startup_policy.h"
#include "linux_daemon_capture.h"

static void handle_request(LinuxGpuController& ctl, const ServiceRequest* wireReq, ServiceResponse* resp) {
    memset(resp, 0, sizeof(*resp));
    resp->magic = SERVICE_PROTOCOL_MAGIC;
    resp->version = SERVICE_PROTOCOL_VERSION;
    resp->servicePid = (gc_u32)getpid();
    resp->serviceBuildNumber = APP_BUILD_NUMBER;
    gc_strlcpy(resp->serviceVersion, sizeof(resp->serviceVersion), APP_VERSION);

    ServiceRequest validatedRequest = *wireReq;
    const ServiceRequest* req = &validatedRequest;
    bool protocolMatches = req->magic == SERVICE_PROTOCOL_MAGIC &&
        req->version == SERVICE_PROTOCOL_VERSION;
    bool requestValid = protocolMatches &&
        validate_service_request_for_ipc(&validatedRequest);

    pl_mutex_lock(&g_lock);
    linux_controller_expire_session_uuids(ctl);  // no handler sees an older session's UUIDs
    const gc_u64 reqGen = ctl.gpuGeneration;
    const bool reqResolved = ctl.gpu.writeIdentityResolved;
    const LinuxGpuUuid reqUuid = linux_gpu_uuid_retain(linux_backend_selected_uuid(&ctl.gpu), nullptr);
    if (!protocolMatches) {
        resp->status = SERVICE_STATUS_VERSION_MISMATCH;
        gc_strlcpy(resp->message, sizeof(resp->message), "protocol version mismatch");
        // Names the caller, so a stale binary left behind by a partial upgrade
        // can be found instead of guessed at.
        dlog("daemon: rejected pid=%u command=%u magic=0x%08x version=%u "
             "(this daemon is protocol %u); the client binary is out of date\n",
             (unsigned int)wireReq->callerPid, (unsigned int)wireReq->command,
             (unsigned int)wireReq->magic, (unsigned int)wireReq->version,
             (unsigned int)SERVICE_PROTOCOL_VERSION);
    } else if (!requestValid) {
        resp->status = SERVICE_STATUS_ERROR;
        const char* reason = service_request_reject_reason(req);
        gc_snprintf(resp->message, sizeof(resp->message),
            "invalid protocol fields: %s", reason);
        dlog("daemon: rejected malformed request pid=%u command=%u flags=0x%08x "
             "operationId=%llu applyOrigin=%u profileSlot=%u startupMode=%u "
             "targetValid=%u preconditions=%llu/%llu/%llu reason=%s\n",
             (unsigned int)req->callerPid, (unsigned int)req->command,
             (unsigned int)req->flags,
             (unsigned long long)req->operationId,
             (unsigned int)req->applyOrigin, (unsigned int)req->profileSlot,
             (unsigned int)req->startupMode, (unsigned int)req->targetGpu.valid,
             (unsigned long long)req->expectedServiceInstanceId,
             (unsigned long long)req->expectedGpuGeneration,
             (unsigned long long)req->expectedTopologySignature, reason);
    } else if (((req->command == SERVICE_CMD_APPLY ||
                 req->command == SERVICE_CMD_RESET) &&
                (!daemon_control_preconditions_match(ctl, req, resp) ||
                 !mutation_preconditions_match(ctl, req, resp))) ||
               !daemon_route_admits(ctl, req, resp)) {
        // State and message were filled by the fail-closed precondition gate,
        // or by the route gate for a GPU this daemon is not serving.
    } else switch (req->command) {
        case SERVICE_CMD_PING:
            resp->status = SERVICE_STATUS_OK;
            gc_strlcpy(resp->message, sizeof(resp->message), "pong");
            break;
        case SERVICE_CMD_GET_SNAPSHOT:
        case SERVICE_CMD_GET_TELEMETRY:
            if (!ctl.gpuReady && !req->targetGpu.valid)
                daemon_retry_backend_for_read(ctl,
                    (req->flags & SERVICE_REQUEST_FLAG_INTERACTIVE) != 0);
            // Only the full state read moves the daemon; a routed telemetry
            // read already addresses the served GPU (daemon_route_admits).
            if (req->command == SERVICE_CMD_GET_SNAPSHOT &&
                (req->flags & SERVICE_REQUEST_FLAG_SHARED_SLOT) != 0) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_strlcpy(resp->message, sizeof(resp->message),
                    "shared-slot GPU selection is not supported on Linux");
                break;
            }
            if (req->targetGpu.valid && req->command == SERVICE_CMD_GET_SNAPSHOT) {
                char targetErr[256] = {};
                if (!select_request_gpu(ctl, req, targetErr, sizeof(targetErr))) {
                    resp->status = SERVICE_STATUS_ERROR;
                    gc_strlcpy(resp->message, sizeof(resp->message), targetErr);
                    break;
                }
            }
            if (req->command == SERVICE_CMD_GET_SNAPSHOT &&
                (req->flags & SERVICE_REQUEST_FLAG_INTERACTIVE) != 0 && ctl.gpuReady)
                daemon_refresh_incomplete_inventory(ctl);
            if (ctl.gpuReady) daemon_refresh_gpu(ctl);
            populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
            if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
            resp->status = SERVICE_STATUS_OK;
            break;
#include "linux_daemon_read_switch.h"
        case SERVICE_CMD_RESUME_RESTORE:
            daemon_handle_resume_restore(ctl, resp);
            break;
        case SERVICE_CMD_GET_STARTUP_POLICY:
        case SERVICE_CMD_SET_STARTUP_POLICY:
        case SERVICE_CMD_REFRESH_STARTUP_PROFILE:
            daemon_handle_startup_policy_command(ctl, req, resp);
            break;
        case SERVICE_CMD_APPLY: {
            LinuxOperationRequestGuard operation(ctl.operationTracker, req, resp, "apply");
            if (!operation.execute()) {
                if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
                populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
                break;
            }
            daemon_standby_fan_stash_clear(ctl, "an explicit Apply");
            daemon_standby_window_close(ctl, "an explicit Apply");
            if (!ctl.gpuReady) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_strlcpy(resp->message, sizeof(resp->message), "GPU backend not initialized");
                break;
            }
            if (!select_mutation_gpu(ctl, req, resp) ||
                !daemon_control_preconditions_match(ctl, req, resp)) break;
            DesiredSettings d = req->desired;
            validate_desired_settings_for_ipc(&d);
            if (!daemon_validate_apply_desired(&d, resp)) break;
            const bool hadPrevious = daemon_active_intent_on_served(ctl);
            const bool wasUncertain = ctl.stateUncertain;
            DesiredSettings previousDesired = hadPrevious ? ctl.activeDesired : DesiredSettings{};
            GpuAdapterInfo previousTarget = hadPrevious ? ctl.activeTarget : GpuAdapterInfo{};
            LinuxJournalPin journal = {};
            const LinuxDaemonStateRecord* journalPreimage = nullptr;
            LinuxGpuUuid learned = {};
            if (!daemon_journal_prepare_write(ctl, LINUX_JOURNAL_WRITE_APPLY, hadPrevious,
                    &ctl.activeTargetUuid, &journal, &journalPreimage, &learned, resp)) break;
            DesiredSettings diskPrevious = {};
            const DesiredSettings* effectivePrevious = daemon_effective_apply_previous(
                ctl, hadPrevious, &previousDesired, journal, &diskPrevious);
            daemon_adopt_journal_memory_surfaces(ctl, journal);
            DesiredSettings committedDesired{};
            if (!daemon_prepare_explicit_apply_ownership(ctl, req, effectivePrevious, &d, &committedDesired, resp)) break;
            const GpuLocationRole committedRole = linux_gpu_selection_location_role(ctl.gpu, &ctl.gpu.selectedGpu);
            const LinuxGpuUuid* learnedUuid = &learned;
            ScopedLinuxTransactionUuid transactionUuid(&ctl.gpu, learnedUuid);
            daemon_fan_ownership_restore_count(ctl);
            const LinuxFanMarkerSnapshot prevFanMarker = daemon_fan_ownership_snapshot_marker(ctl);
            LinuxHardwareSnapshot before = {};
            char stateErr[256] = {};
            GraphicsScalarOperation graphicsOperation(ctl.gpu.graphicsRecovery);
            LinuxDaemonStateRecord uncertainRecord = {};
            bool capturedUncertain = false;
            if (!capture_uncertain_record(ctl, wasUncertain, &uncertainRecord, &capturedUncertain, stateErr, sizeof(stateErr)) ||
                !daemon_fan_ownership_allows_selected_write(ctl, stateErr, sizeof(stateErr)) ||
                !linux_backend_capture_apply_snapshot(&ctl.gpu, &d, &before, stateErr, sizeof(stateErr), effectivePrevious, &committedDesired) ||
                !daemon_fan_ownership_can_release_on_apply(ctl, &d, &committedDesired, &before, stateErr, sizeof(stateErr)) ||
                !daemon_fan_ownership_ensure_before_write(ctl, &committedDesired, stateErr, sizeof(stateErr), learnedUuid, before.fanCountReported ? before.fanCount : 0u) ||
                !daemon_boot_end_note_write(ctl, "explicit apply", stateErr, sizeof(stateErr)) ||
                !store_daemon_record(ctl, LINUX_DAEMON_RECORD_PREPARED, &ctl.gpu.selectedGpu, &committedDesired,
                    stateErr, sizeof(stateErr), req->operationId, SERVICE_OPERATION_IN_PROGRESS,
                    committedRole, learnedUuid, nvml_reset_memory_surfaces_mask(before.resetMemory.validMask))) {
                char revErr[128] = {};
                const bool revOk = daemon_fan_ownership_revert_unwritten(ctl, prevFanMarker, revErr, sizeof(revErr));
                resp->status = SERVICE_STATUS_ERROR;
                gc_snprintf(resp->message, sizeof(resp->message), "Apply aborted before hardware write: %s%s%s",
                    stateErr, revOk ? "" : "; fan marker cleanup failed: ", revOk ? "" : revErr);
                break;
            }
            LinuxApplyCeilingTransaction ceiling = {};
            LinuxMutationResult mutation = linux_backend_apply(&ctl.gpu, ceiling, &d,
                effectivePrevious, &committedDesired, resp->message, sizeof(resp->message), &before);
            const bool hasOwned = service_scoped_has_owned_intent(committedDesired);
            const bool keepRecovery = (!mutation.memoryReleased && ctl.gpu.memoryControlSurfaces != 0u) ||
                ctl.gpu.graphicsRecovery.covered != 0u;
            bool committed = false;
            if (mutation.success) {
                const bool identityOk = linux_backend_confirm_write_identity(&ctl.gpu, stateErr, sizeof(stateErr));
                if (!identityOk) dlog("daemon apply: commit refused after write: %s\n", stateErr);
                committed = identityOk && ((hasOwned || keepRecovery)
                    ? store_daemon_record(ctl, hasOwned ? LINUX_DAEMON_RECORD_ACTIVE : LINUX_DAEMON_RECORD_UNCERTAIN,
                        &ctl.gpu.selectedGpu, &committedDesired, stateErr, sizeof(stateErr), req->operationId,
                        SERVICE_OPERATION_SUCCEEDED, committedRole, learnedUuid, 0u, mutation.memoryReleased)
                    : linux_daemon_state_remove(GC_DAEMON_STATE_FILE, stateErr, sizeof(stateErr)));
            }
            if (!mutation.success && !(mutation.attemptedPhases & LINUX_MUTATION_FAN) &&
                !daemon_fan_ownership_revert_unwritten(ctl, prevFanMarker, stateErr, sizeof(stateErr))) {
                const size_t n = strlen(resp->message);
                gc_snprintf(resp->message + n, sizeof(resp->message) - n, "; fan marker cleanup failed: %s", stateErr);
            }
            if (mutation.success && !committed) {
                char rollbackErr[256] = {};
                bool rollbackOk = linux_backend_restore_snapshot(&ctl.gpu, ceiling, &before,
                    mutation.attemptedPhases, rollbackErr, sizeof(rollbackErr));
                const bool recordOk = settle_failed_operation_record(ctl, "apply", rollbackOk, wasUncertain,
                    hadPrevious, &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                    &committedDesired, journalPreimage, committedRole, learnedUuid);
                if (linux_failed_operation_leaves_uncertain(wasUncertain, rollbackOk, recordOk))
                    daemon_enter_uncertain_state(ctl, "apply persistence failed");
                gc_snprintf(resp->message, sizeof(resp->message), "Apply persistence failed; hardware rollback %s",
                    rollbackOk ? "succeeded" : "is uncertain");
            } else if (!mutation.success && (mutation.rollbackSucceeded || !mutation.anyWrite)) {
                if (!settle_failed_operation_record(ctl, "apply", true, wasUncertain, hadPrevious,
                        &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                        &committedDesired, journalPreimage, committedRole, learnedUuid))
                    daemon_enter_uncertain_state(ctl, "apply record restore failed");
            } else if (!mutation.success) {
                settle_failed_operation_record(ctl, "apply", false, wasUncertain, hadPrevious,
                    &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                    &committedDesired, journalPreimage, committedRole, learnedUuid);
                daemon_enter_uncertain_state(ctl, "apply rollback failed");
            }
            if (committed) {
                ctl.activeDesired = committedDesired;
                ctl.activeTargetRole = committedRole;
                ctl.activeTarget = ctl.gpu.selectedGpu;
                ctl.activeTargetUuid = learned;
                ctl.hasActiveDesired = hasOwned;
                if (mutation.memoryReleased) ctl.gpu.memoryControlSurfaces = 0;
                if (!ctl.hasActiveDesired) { ctl.activeTarget = {}; ctl.activeTargetUuid = {}; ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED; }
                if (req->desired.hasFan) daemon_fan_runtime_note_commit(ctl, "a committed Apply"); else ctl.fanFailureCount = 0;
                if (ctl.fanOwnershipMarkerCommitted && (mutation.completedPhases & LINUX_MUTATION_FAN) != 0 &&
                    ctl.gpu.ownedFanCount == 0 && ((d.hasFan && d.fanMode == FAN_MODE_AUTO) ||
                     (d.applicationScope != DESIRED_SCOPE_LEGACY && !committedDesired.hasFan)))
                    daemon_fan_ownership_retire(ctl, "committed intent leaves the fan to the driver");
                if (!hasOwned && keepRecovery) daemon_enter_uncertain_state(ctl, "unreleased recovery coverage remains");
                else ctl.stateUncertain = false;
                char guardErr[256] = {};
                if (!auto_restore_note_explicit_success(ctl, "apply", guardErr,
                                                        sizeof(guardErr))) {
                    resp->outcomeSeverity = SERVICE_OUTCOME_SEVERITY_WARNING;
                    gc_snprintf(resp->message, sizeof(resp->message),
                        "Apply committed, but the automatic restore guard "
                        "could not be cleared durably: %s",
                        guardErr[0] ? guardErr : "unknown error");
                }
                wake_fan_runtime(ctl);
            }
            populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
            if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
            resp->status = committed ? SERVICE_STATUS_OK : SERVICE_STATUS_ERROR;
            if (ctl.stateUncertain) wake_fan_runtime(ctl);
            break;
        }
        case SERVICE_CMD_RESET: {
            LinuxOperationRequestGuard operation(ctl.operationTracker, req, resp, "reset");
            if (!operation.execute()) {
                if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
                populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
                break;
            }
            daemon_standby_fan_stash_clear(ctl, "an explicit Reset");
            daemon_standby_window_close(ctl, "an explicit Reset");
            if (!ctl.gpuReady) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_strlcpy(resp->message, sizeof(resp->message), "GPU backend not initialized");
                break;
            }
            if (!select_mutation_gpu(ctl, req, resp) ||
                !daemon_control_preconditions_match(ctl, req, resp)) break;
            const bool wasUncertain = ctl.stateUncertain;
            const bool ownsSelected = daemon_active_intent_on_served(ctl);
            DesiredSettings previousDesired = ownsSelected ? ctl.activeDesired : DesiredSettings{};
            GpuAdapterInfo previousTarget = ownsSelected ? ctl.activeTarget : GpuAdapterInfo{};
            const DesiredSettings* previous = ownsSelected ? &previousDesired : nullptr;
            LinuxJournalPin journal = {};
            const LinuxDaemonStateRecord* journalPreimage = nullptr;
            LinuxGpuUuid resetUuid = {};
            if (!daemon_journal_prepare_write(ctl, LINUX_JOURNAL_WRITE_RESET, ownsSelected,
                    &ctl.activeTargetUuid, &journal, &journalPreimage, &resetUuid, resp)) break;
            const LinuxGpuUuid* learnedUuid = &resetUuid;
            const LinuxGpuUuid resetPin = linux_gpu_uuid_retain(learnedUuid,
                ownsSelected ? &ctl.activeTargetUuid : linux_backend_selected_uuid(&ctl.gpu));
            ScopedLinuxTransactionUuid transactionUuid(&ctl.gpu, &resetPin);
            const DesiredSettings* resetPrevious = previous ? previous
                : (journal.present && journal.owner == LINUX_JOURNAL_OWNER_SERVED &&
                   journal.record.state == LINUX_DAEMON_RECORD_ACTIVE
                   ? &journal.record.desired : nullptr);
            const bool ownedOnlyReq = (req->flags & SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY) != 0;
            const LinuxResetOwnershipPlan resetPlan = daemon_reset_ownership_plan(
                ctl, journal, ownsSelected, previous, wasUncertain, ownedOnlyReq,
                req->expectedTopologySignature);
            if (ownedOnlyReq && (!resetPlan.allowOwnedOnlyFallback ||
                                 (resetPlan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) != 0 ||
                                 ((resetPlan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) != 0 &&
                                  req->expectedTopologySignature == 0))) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_strlcpy(resp->message, sizeof(resp->message),
                    "Reset refused: owned-control release without VF topology requires a settled non-VF ACTIVE record");
                break;
            }
            daemon_fan_ownership_restore_count(ctl);
            ctl.gpu.memoryControlSurfaces |= resetPlan.requiredMemorySurfaces;
            LinuxHardwareSnapshot before = {};
            char stateErr[256] = {};
            DesiredSettings empty = {};
            GraphicsScalarOperation graphicsOperation(ctl.gpu.graphicsRecovery);
            LinuxDaemonStateRecord uncertainRecord = {};
            bool capturedUncertain = false;
            if (!capture_uncertain_record(ctl, wasUncertain, &uncertainRecord, &capturedUncertain, stateErr, sizeof(stateErr), true) ||
                !daemon_fan_ownership_allows_selected_write(ctl, stateErr, sizeof(stateErr), true) ||
                !linux_backend_capture_reset_snapshot(&ctl.gpu, resetPrevious, &before, stateErr, sizeof(stateErr), resetPlan)) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_snprintf(resp->message, sizeof(resp->message),
                            "Reset aborted before hardware write: %s", stateErr);
                break;
            }
            if (journal.decision == LINUX_JOURNAL_RELEASE) {
                if (!daemon_journal_release_for_reset(ctl, journal, resp)) break;
                journalPreimage = nullptr;
                capturedUncertain = false;
            }
            const GpuLocationRole resetRole = (ctl.gpu.adapterCount > 1 || ctl.gpu.adapterReportedCount > 1) &&
                !linux_gpu_uuid_valid(learnedUuid) ? GPU_LOCATION_ROLE_REQUIRED : GPU_LOCATION_ROLE_UNRECORDED;
            if (!store_daemon_record(ctl, LINUX_DAEMON_RECORD_PREPARED, &ctl.gpu.selectedGpu,
                                     &empty, stateErr, sizeof(stateErr), req->operationId,
                                     SERVICE_OPERATION_IN_PROGRESS, resetRole, learnedUuid)) {
                resp->status = SERVICE_STATUS_ERROR;
                gc_snprintf(resp->message, sizeof(resp->message), "Reset aborted before hardware write: %s", stateErr);
                break;
            }
            LinuxApplyCeilingTransaction ceiling = {};
            LinuxMutationResult mutation = linux_backend_reset(&ctl.gpu, ceiling, resetPrevious,
                resp->message, sizeof(resp->message), resetPlan, &before);
            const bool resetIdentityOk = !mutation.success ||
                linux_backend_confirm_write_identity(&ctl.gpu, stateErr, sizeof(stateErr));
            if (mutation.success && !resetIdentityOk) dlog("daemon reset: commit refused after write: %s\n", stateErr);
            bool committed = mutation.success && resetIdentityOk &&
                linux_daemon_state_remove(GC_DAEMON_STATE_FILE, stateErr, sizeof(stateErr));
            if (mutation.success && !committed) {
                char rollbackErr[256] = {};
                bool rollbackOk = linux_backend_restore_snapshot(&ctl.gpu, ceiling, &before,
                    mutation.attemptedPhases, rollbackErr, sizeof(rollbackErr));
                const bool recordOk = settle_failed_operation_record(ctl, "reset", rollbackOk, wasUncertain,
                    ownsSelected, &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                    &empty, journalPreimage, resetRole, learnedUuid);
                // The rollback put back the pre-Reset fan, possibly a manual duty.
                if (linux_failed_operation_leaves_uncertain(wasUncertain, rollbackOk, recordOk))
                    daemon_enter_uncertain_state(ctl, "reset persistence failed");
                gc_snprintf(resp->message, sizeof(resp->message),
                    "Reset persistence failed; hardware rollback %s",
                    rollbackOk ? "succeeded" : "is uncertain");
            } else if (!mutation.success && !(mutation.rollbackSucceeded || !mutation.anyWrite)) {
                settle_failed_operation_record(ctl, "reset", false, wasUncertain, ownsSelected,
                    &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                    &empty, journalPreimage, resetRole, learnedUuid);
                daemon_enter_uncertain_state(ctl, "reset rollback failed");
            } else if (!mutation.success) {
                if (!settle_failed_operation_record(ctl, "reset", true, wasUncertain, ownsSelected,
                        &previousTarget, &previousDesired, capturedUncertain ? &uncertainRecord : nullptr,
                        &empty, journalPreimage, resetRole, learnedUuid))
                    daemon_enter_uncertain_state(ctl, "reset record restore failed");
            }
            if (committed) {
                ctl.hasActiveDesired = false;
                memset(&ctl.activeDesired, 0, sizeof(ctl.activeDesired));
                memset(&ctl.activeTarget, 0, sizeof(ctl.activeTarget));
                // The role belongs to the cleared target: back to the
                // fail-closed default, like a daemon that never had one.
                ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
                ctl.activeTargetUuid = {};
                ctl.gpu.memoryControlSurfaces = 0;
                ctl.stateUncertain = false;
                daemon_fan_runtime_note_commit(ctl, "a committed Reset");
                // Reset returned the fan to the driver: nothing to hand back.
                daemon_fan_ownership_retire(ctl, "reset committed", true);
                // Nothing of ours is applied: a later crash in this boot is
                // not a reason to pause the next boot.
                daemon_boot_end_note_release(ctl, "reset committed");
                char guardErr[256] = {};
                if (!auto_restore_note_explicit_success(ctl, "reset", guardErr,
                                                        sizeof(guardErr))) {
                    resp->outcomeSeverity = SERVICE_OUTCOME_SEVERITY_WARNING;
                    gc_snprintf(resp->message, sizeof(resp->message),
                        "Reset committed, but the automatic restore guard "
                        "could not be cleared durably: %s",
                        guardErr[0] ? guardErr : "unknown error");
                }
                wake_fan_runtime(ctl);
            }
            populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
            resp->status = committed ? SERVICE_STATUS_OK : SERVICE_STATUS_ERROR;
            if (ctl.stateUncertain) wake_fan_runtime(ctl);
            break;
        }
        default:
            resp->status = SERVICE_STATUS_ERROR;
            gc_strlcpy(resp->message, sizeof(resp->message), "unknown command");
            break;
    }
    // Stamp every response as one daemon/GPU generation. The envelope derives
    // READY versus DEGRADED from the complete atomic snapshot and advertises
    // only independently rollback-safe mutation domains.
    daemon_sync_request_identity(ctl, reqGen, reqResolved, &reqUuid);
    daemon_stamp_state_envelope(ctl, resp, req->command == SERVICE_CMD_CAPTURE_CURRENT);
    // The daemon's counterpart of the Windows write-out stamp, and for the same
    // reason: every branch above sets `status` and breaks, so severity is
    // derived once here instead of in each of them.  The Linux hardware
    // mutation path is transactional and has no partial-verify warning class,
    // but an otherwise committed explicit Apply/Reset warns when its separate
    // automatic-restore guard cannot be re-armed durably.
    resp->outcomeSeverity = service_response_resolve_outcome_severity(
        resp->status, resp->outcomeSeverity);
    pl_mutex_unlock(&g_lock);
}

static void daemon_peer_log_line(void*, const char* line) {
    dlog("%s", line);
}

// One connection per request: repeats from the same peer are summarized
// (linux_daemon_peer_log.h) so a polling client cannot flood the journal.
static void log_peer(int connFd, DaemonPeerLog* peers, unsigned long long nowMs) {
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(connFd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0) {
        const DaemonPeerId peer = {(int)cred.pid, (int)cred.uid, (int)cred.gid};
        daemon_peer_log_observe(peers, peer, nowMs, daemon_peer_log_line, nullptr);
    }
}

#include "linux_socket_permissions.h"
#include "linux_systemd_notify.cpp"
#include "linux_daemon_serve.h"
#include "linux_daemon_boot.h"

static int daemon_run_owned(const char* configPath) {
    // The only place the controller is named. Static storage: it is large and
    // outlives the fan worker, which is joined before this returns.
    static LinuxGpuController controller;
    LinuxGpuController& ctl = controller;
    linux_gpu_controller_init(&ctl);
    pl_mutex_init(&g_lock);
    if (!init_fan_wake_condition()) {
        dlog("daemon: cannot initialize monotonic fan wake condition\n");
        return 1;
    }
    if (!install_daemon_signal_handlers()) {
        dlog("daemon: cannot install stop signal handlers\n");
        return 1;
    }
    // Re-label the breadcrumbs installed in main(): this process is the root
    // daemon, and its crashes are the ones that matter most in the journal.
    linux_install_crash_breadcrumbs("daemon");
    linux_set_crash_phase("daemon-init");
    char daemonConfigToken[32] = {};
    char daemonLogToken[32] = {};
    gc_log_path_token(configPath, daemonConfigToken, sizeof(daemonConfigToken));
    gc_log_path_token(linux_debug_log_path(), daemonLogToken,
                      sizeof(daemonLogToken));
    dlog("daemon: version=%s build=%u protocol=%u pid=%ld config=%s log=%s\n",
         APP_VERSION, (unsigned int)APP_BUILD_NUMBER,
         (unsigned int)SERVICE_PROTOCOL_VERSION, (long)getpid(),
         daemonConfigToken,
         daemonLogToken);

    char err[256] = {};
    if (linux_backend_init(&ctl.gpu, &g_driver, nullptr, err, sizeof(err))) {
        ctl.gpuReady = true;
        dlog("daemon: GPU backend online (%s family=%d match=%s architectureSource=%s "
             "vfFresh=%d infoStatus=%d statusStatus=%d controlStatus=%d "
             "health=%s)\n",
             ctl.gpu.gpuName, (int)ctl.gpu.family,
             linux_gpu_match_method_name(ctl.gpu.nvapiMatchMethod),
             linux_gpu_architecture_source_name(ctl.gpu.architectureSource),
             ctl.gpu.vfSnapshotFresh ? 1 : 0,
             ctl.gpu.vfInfoStatus, ctl.gpu.vfStatusStatus,
             ctl.gpu.vfControlStatus,
             service_gpu_health_reason_name(ctl.gpu.health.reason));
    } else {
        dlog("daemon: GPU backend init failed: %s (serving telemetry-less)\n", err);
    }

    LinuxDaemonOperationRecord operation = {};
    if (linux_daemon_operation_load(GC_DAEMON_OPERATION_FILE, &operation,
            err, sizeof(err))) {
        gc_u32 restoredState = operation.state == SERVICE_OPERATION_IN_PROGRESS
            ? SERVICE_OPERATION_OUTCOME_UNKNOWN : operation.state;
        service_operation_restore(&ctl.operationTracker, operation.operationId,
            restoredState, operation.responseStatus, operation.outcomeSeverity,
            restoredState == SERVICE_OPERATION_OUTCOME_UNKNOWN
                ? "operation outcome became uncertain across daemon restart"
                : operation.message);
    }

    load_auto_restore_guard_at_boot(ctl);
    // After the guard load (a pause latches it), before any startup write: a
    // previous boot that ended with settings applied pauses automatic restore
    // instead of replaying them (linux_boot_end_policy.h).
    daemon_boot_end_check_at_start(ctl);
    // After the guard load (a give-up latches it), before any startup write
    // and before the fan worker exists: a previous daemon in this boot that
    // died with the fan under manual control gets it handed back to the
    // driver, at most twice (linux_fan_ownership.h).
    daemon_fan_ownership_handback_at_start(ctl);
    load_startup_policy_at_boot(ctl);

    daemon_apply_boot_policy(ctl);
    // Before the fan worker exists: a lockout opens the standby window only
    // after a suspend this daemon lived through.
    daemon_standby_window_close(ctl, "daemon start");

    pl_thread fanThread;
    const bool workerStarted = pl_thread_start(&fanThread, fan_reassert_thread, &ctl);
    if (!workerStarted) {
        // Fatal, not "degraded".  Without this worker a curve or fixed duty is
        // written once and never re-asserted, and the driver silently takes the
        // fan back at the next opportunity -- a running daemon that reports
        // healthy while quietly not controlling the fan is worse than one that
        // is visibly absent.  Windows treats lifecycle-worker creation failure
        // the same way: it stops startup.  Exiting non-zero also lets the unit's
        // Restart= net make another attempt.
        dlog("daemon: fan reassertion worker could not be started; refusing to "
             "serve without it\n");
    }
    DaemonListener listener = {};
    bool listenerOpened = false;
    int exitStatus = 1;
    if (workerStarted) {
        listenerOpened = daemon_open_listener(&listener);
        if (listenerOpened) {
            char readinessError[256] = {};
            ServiceSnapshot readinessSnapshot = {};
            ControlState readinessControls = {};
            pl_mutex_lock(&g_lock);
            populate_snapshot(ctl, &readinessSnapshot, &readinessControls);
            pl_mutex_unlock(&g_lock);
            if (linux_systemd_notify_ready(&readinessSnapshot.health,
                    readinessError, sizeof(readinessError))) {
                linux_set_crash_phase("daemon-serving");
                exitStatus = daemon_serve_until_stopped(ctl, listener.socketFd);
            } else {
                dlog("daemon: startup readiness failed: %s\n", readinessError);
            }
        }
    }

    linux_set_crash_phase("daemon-shutdown");
    g_running = 0;
    // Records nothing about the end of the boot: the clocks stay applied after
    // a graceful stop, so greencurve-boot-end.service records that end.
    if (exitStatus == 0) clear_auto_restore_attempts_on_clean_stop(ctl);
    if (workerStarted) {
        wake_fan_runtime(ctl);
        pl_thread_join(fanThread);
    }
    daemon_release_fan_to_driver(ctl);
    if (listenerOpened) daemon_close_listener(&listener);
    close_daemon_shutdown_pipe();
    linux_backend_shutdown(&ctl.gpu);
    linux_driver_close(&g_driver);
    dlog("daemon: exiting with status %d\n", exitStatus);
    return exitStatus;
}

#include "linux_service_install.cpp"

int linux_daemon_run(const char* configPath) {
    char lockError[256] = {};
    const int lockFd = linux_daemon_lock_instance(GC_DAEMON_STATE_FILE, lockError, sizeof(lockError));
    if (lockFd < 0) { fprintf(stderr, "greencurve daemon: %s\n", lockError); return 1; }
    const int result = daemon_run_owned(configPath);
    close(lockFd);
    return result;
}

// greencurve-boot-end.service's ExecStop: the orderly end of this boot.  Never
// touches the GPU or the daemon socket.  The unit's stdout and stderr are the
// journal, so the one line below is the diagnostic; exit 1 only on a failure.
int linux_boot_end_shutdown_main() {
    if (geteuid() != 0) { fprintf(stderr, "greencurve boot end: --boot-end-shutdown requires root\n"); return 1; }
    char bootId[LINUX_BOOT_ID_MAX] = {};
    if (!linux_read_boot_id(bootId, sizeof(bootId))) bootId[0] = 0;
    char message[384] = {};
    const LinuxBootEndShutdownOutcome outcome = linux_boot_end_mark_shutdown(
        GC_DAEMON_STATE_FILE, GC_DAEMON_BOOT_END_FILE, bootId, message, sizeof(message));
    const bool failed = outcome == LINUX_BOOT_END_SHUTDOWN_FAILED;
    fprintf(failed ? stderr : stdout, "greencurve boot end: %s (%s, boot=%s)\n",
            message[0] ? message : "no detail", linux_boot_end_shutdown_outcome_name(outcome),
            bootId[0] ? bootId : "<unknown>");
    dlog("boot end: shutdown outcome=%s boot=%s: %s\n",
         linux_boot_end_shutdown_outcome_name(outcome), bootId[0] ? bootId : "<unknown>",
         message[0] ? message : "no detail");
    return failed ? 1 : 0;
}
