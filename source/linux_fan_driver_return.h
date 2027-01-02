// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_fan_driver_return.h -- the end of an emergency hold that no request of ours
// brought about: the driver has the fan again.  Included by linux_daemon.cpp after
// the ownership functions and the record store.
#ifndef GREEN_CURVE_LINUX_FAN_DRIVER_RETURN_H
#define GREEN_CURVE_LINUX_FAN_DRIVER_RETURN_H

// The saved record still claims the held fan.  Left like that, the next start would
// hold it again and distrust what is confirmed now.  `settled`: nothing else is in doubt.
static bool daemon_record_fan_returned(LinuxGpuController& ctl, const DesiredSettings& kept, bool settled) {
    char err[256] = {};
    bool migrated = false;
    LinuxDaemonStateRecord record = {};
    const LinuxDaemonStateLoadResult load = linux_daemon_state_load(GC_DAEMON_STATE_FILE, &record, err, sizeof(err), &migrated);
    if (load == LINUX_DAEMON_STATE_IO_ERROR) {
        dlog("daemon fan ownership: the saved record cannot be read; the hold stays: %s\n", err);
        return false;
    }
    const LinuxGpuUuid* seen = linux_backend_selected_uuid(&ctl.gpu);
    if (load != LINUX_DAEMON_STATE_LOADED || record.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        !linux_gpu_identity_matches(&record.targetGpu, &ctl.gpu.selectedGpu) ||
        (seen && !linux_gpu_uuid_compatible(&record.targetUuid, seen))) return true;  // says nothing about this fan
    const char* what = "keeps the rest unconfirmed";
    bool ok = false;
    if (settled && daemon_active_intent_on_served(ctl) && service_scoped_has_owned_intent(kept)) {
        what = "active again";
        ok = store_daemon_record(ctl, LINUX_DAEMON_RECORD_ACTIVE, &ctl.activeTarget, &kept, err, sizeof(err), 0,
                                 SERVICE_OPERATION_NONE, ctl.activeTargetRole, &ctl.activeTargetUuid);
    } else {
        if (daemon_desired_takes_manual_fan(&record.desired)) fan_intent_strip(&record.desired);
        if (settled && !record.graphicsControlSurfaces && !record.memoryControlSurfaces &&
            !service_scoped_has_owned_intent(record.desired)) {
            what = "removed";
            ok = linux_daemon_state_remove(GC_DAEMON_STATE_FILE, err, sizeof(err));
        } else {
            const LinuxDaemonStateRecord rest = linux_daemon_record_as_uncertain(&record);
            ok = linux_daemon_state_store(GC_DAEMON_STATE_FILE, &rest, err, sizeof(err));
        }
    }
    dlog("daemon fan ownership: saved record %s after the fan returned: ok=%d%s%s\n", what, ok ? 1 : 0,
         err[0] ? " detail=" : "", err);
    return ok;
}

// A hold ends when the driver has the fan back, whoever gave it back: a suspend
// or a driver reset does that without any request of ours.  Only a policy
// getter that reports Auto on every fan counts, so a driver without one keeps
// the hold until something chooses a fan setting.
static bool daemon_fan_reconcile_driver_auto(LinuxGpuController& ctl, const char* why) {
    const gc_u32 fanBit = SERVICE_MUTATION_DOMAIN_FAN;
    if (!linux_daemon_fan_in_emergency_hold(ctl) || !ctl.gpuReady ||
        !ctl.gpu.writeIdentityResolved ||
        !linux_backend_fans_are_auto(&ctl.gpu)) return false;
    const LinuxGpuUuid* seen = linux_backend_selected_uuid(&ctl.gpu);
    if (ctl.hasActiveDesired) {
        if (!linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu) ||
            (seen && !linux_gpu_uuid_compatible(&ctl.activeTargetUuid, seen))) return false;
    } else if (ctl.fanOwnershipRecord.targetGpu.valid) {
        if (!linux_gpu_identity_matches(&ctl.fanOwnershipRecord.targetGpu, &ctl.gpu.selectedGpu) ||
            (seen && !linux_gpu_uuid_compatible(&ctl.fanOwnershipRecord.targetUuid, seen))) return false;
    }
    // The setting that stopped with the failure must not start again by itself.
    DesiredSettings kept = ctl.activeDesired;
    const bool stripped = ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&kept);
    if (stripped) fan_intent_strip(&kept);
    // Retire the ownership marker before settling/removing active.bin so a
    // failed retirement never leaves active.bin cleared while the hold stays.
    if (ctl.fanOwnershipMarkerCommitted) {
        daemon_fan_ownership_retire(ctl, why);
        if (ctl.fanOwnershipMarkerCommitted) return false;  // another GPU's fan, or not removable
    }
    // Not recorded: the hold stays, and the next Apply or resume tries again.
    if (ctl.stateUncertain && !daemon_record_fan_returned(ctl, kept, !(ctl.uncertainDomains & ~fanBit))) return false;
    ctl.fanRecoveryHold = false;
    linux_daemon_clear_stale_handback_fault(ctl);
    const gc_u32 before = linux_daemon_unverified_domains(ctl);
    ctl.uncertainDomains &= ~fanBit;
    ctl.lifecycleLostDomains &= ~fanBit;
    if (!ctl.uncertainDomains) ctl.stateUncertain = false;
    ctl.activeDesired = kept;
    if (stripped && !service_scoped_has_owned_intent(kept)) {  // the fan was all there was
        ctl.hasActiveDesired = false;
        ctl.activeTarget = {};
        ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
        ctl.activeTargetUuid = {};
    }
    dlog("daemon fan ownership: the driver controls the fan again (%s); unverified 0x%x -> 0x%x"
         " uncertain=%d intentStripped=%d\n", why, (unsigned)before,
         (unsigned)linux_daemon_unverified_domains(ctl), ctl.stateUncertain ? 1 : 0, stripped ? 1 : 0);
    return true;
}

#endif  // GREEN_CURVE_LINUX_FAN_DRIVER_RETURN_H
