// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_daemon_record_store.h -- writing the daemon's intent journal and putting
// the earlier record back after an operation that did not commit.
// Included by linux_daemon.cpp.

#ifndef GREEN_CURVE_LINUX_DAEMON_RECORD_STORE_H
#define GREEN_CURVE_LINUX_DAEMON_RECORD_STORE_H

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

#endif  // GREEN_CURVE_LINUX_DAEMON_RECORD_STORE_H
