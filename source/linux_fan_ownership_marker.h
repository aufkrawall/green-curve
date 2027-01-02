// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_fan_ownership_marker.h -- keeping the durable fan marker and the number
// of driven fans in agreement around Apply, its refusals and the fan worker.
// Included by linux_fan_ownership.h after daemon_fan_ownership_ensure_before_write().

#ifndef GREEN_CURVE_LINUX_FAN_OWNERSHIP_MARKER_H
#define GREEN_CURVE_LINUX_FAN_OWNERSHIP_MARKER_H

static inline bool daemon_fan_ownership_can_release_on_apply(const LinuxGpuController& ctl,
    const DesiredSettings* requested, const DesiredSettings* committed,
    const LinuxHardwareSnapshot* before, char* err, size_t errSize,
    const DesiredSettings* hardware = nullptr) {
    if (!ctl.fanOwnershipMarkerCommitted) return true;
    const gc_u32 scope = requested ? desired_application_scope_kind(requested->applicationScope)
                                   : (gc_u32)DESIRED_SCOPE_LEGACY;
    const bool keepsHold = linux_daemon_fan_in_emergency_hold(ctl) &&
        !(hardware ? hardware->hasFan : (requested && requested->hasFan));
    const bool releasesFan =
        (requested && requested->hasFan &&
         (requested->fanMode == FAN_MODE_AUTO || scope == DESIRED_SCOPE_EXPLICIT_RELEASE)) ||
        (!keepsHold && scope == DESIRED_SCOPE_REPLACE_PROFILE && committed && !committed->hasFan);
    if (!releasesFan) return true;
    const unsigned int requiredFans =
        ctl.gpu.ownedFanCount > ctl.fanOwnershipRecord.ownedFanCount
            ? ctl.gpu.ownedFanCount : ctl.fanOwnershipRecord.ownedFanCount;
    if (!before || !before->fanValid || before->fanCount == 0 ||
        (requiredFans > 0 && before->fanCount < requiredFans)) {
        if (err && errSize)
            gc_strlcpy(err, errSize,
                "cannot release manual fan ownership while fans are unavailable or undercounted");
        return false;
    }
    return true;
}

struct LinuxFanMarkerSnapshot {
    bool committed;
    bool handbackPending;
    bool dirty;
    LinuxFanOwnershipMarker record;
    unsigned int ownedFanCount;
    unsigned int persistedOwnedFanCount;
    unsigned int storeSeq;
};

static inline LinuxFanMarkerSnapshot daemon_fan_ownership_snapshot_marker(const LinuxGpuController& ctl) {
    return {ctl.fanOwnershipMarkerCommitted, ctl.fanOwnershipHandbackPending,
            ctl.fanOwnershipMarkerDirty, ctl.fanOwnershipRecord, ctl.gpu.ownedFanCount,
            ctl.gpu.persistedOwnedFanCount, ctl.fanOwnershipStoreSeq};
}

// Re-read the on-disk marker after a failed store or remove so in-memory state
// reflects what survived on disk (e.g. unlink/rename succeeded before dir fsync
// failed) and forces the next write to prove durable ownership before mutating.
static inline int daemon_fan_ownership_reconcile_io_failure(LinuxGpuController& ctl,
                                                            unsigned int fallbackOwnedFanCount,
                                                            bool allowRecommit) {
    LinuxFanOwnershipMarker postMarker = {};
    char postErr[192] = {};
    const int postLoad = linux_fan_ownership_marker_load(
        GC_DAEMON_FAN_MARKER_FILE, &postMarker, postErr, sizeof(postErr));
    ctl.fanOwnershipMarkerDirty = true;
    if (postLoad == 1 && allowRecommit) {
        ctl.fanOwnershipMarkerCommitted = true;
        ctl.fanOwnershipRecord = postMarker;
        ctl.gpu.fanOwnershipMarkerActive = true;
        ctl.gpu.persistedOwnedFanCount = postMarker.ownedFanCount;
        ctl.gpu.ownedFanCount = fallbackOwnedFanCount > postMarker.ownedFanCount
            ? fallbackOwnedFanCount : postMarker.ownedFanCount;
    } else {
        ctl.fanOwnershipMarkerCommitted = false;
        ctl.fanOwnershipHandbackPending = false;
        ctl.fanOwnershipRecord = {};
        ctl.gpu.fanOwnershipMarkerActive = false;
        ctl.gpu.persistedOwnedFanCount = 0u;
        ctl.gpu.ownedFanCount = fallbackOwnedFanCount;
    }
    return postLoad;
}

// Restore the prior durable fan marker when Apply demonstrably refused before
// touching any fan, reconciling any on-disk marker published by a store whose
// trailing directory sync failed and reporting cleanup failures to the caller.
static inline bool daemon_fan_ownership_revert_unwritten(LinuxGpuController& ctl,
                                                         const LinuxFanMarkerSnapshot& before,
                                                         char* err = nullptr, size_t errSize = 0) {
    if (err && errSize) err[0] = 0;
    const bool storeAttempted = ctl.fanOwnershipStoreSeq != before.storeSeq;
    if (!before.committed) {
        const bool activeManualFan = ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&ctl.activeDesired);
        if (activeManualFan) {
            if (ctl.fanOwnershipMarkerCommitted) {
                if (before.handbackPending) ctl.fanOwnershipHandbackPending = true;
                return true;
            }
            int postLoad = 0;
            if (storeAttempted)
                postLoad = daemon_fan_ownership_reconcile_io_failure(ctl, before.ownedFanCount, true);
            ctl.fanOwnershipMarkerDirty = true;
            if (before.handbackPending) ctl.fanOwnershipHandbackPending = true;
            if (postLoad < 0) { if (err && errSize) gc_strlcpy(err, errSize, "could not verify fan ownership marker"); return false; }
            return true;
        }
        if (!ctl.fanOwnershipMarkerCommitted && !storeAttempted) return true;
        LinuxFanOwnershipMarker diskMarker = {};
        char loadErr[192] = {};
        const int diskLoad = linux_fan_ownership_marker_load(
            GC_DAEMON_FAN_MARKER_FILE, &diskMarker, loadErr, sizeof(loadErr));
        if (!ctl.fanOwnershipMarkerCommitted && diskLoad == 0) {
            ctl.fanOwnershipMarkerDirty = before.dirty;
            if (before.handbackPending) ctl.fanOwnershipHandbackPending = true;
            return true;
        }
        char localErr[256] = {};
        if (linux_daemon_state_remove(GC_DAEMON_FAN_MARKER_FILE, localErr, sizeof(localErr))) {
            ctl.fanOwnershipMarkerCommitted = false;
            ctl.fanOwnershipHandbackPending = before.handbackPending;
            ctl.fanOwnershipMarkerDirty = before.dirty;
            ctl.fanOwnershipRecord = {};
            ctl.gpu.fanOwnershipMarkerActive = false;
            ctl.gpu.ownedFanCount = before.ownedFanCount;
            ctl.gpu.persistedOwnedFanCount = before.persistedOwnedFanCount;
            return true;
        }
        const int postLoad = daemon_fan_ownership_reconcile_io_failure(ctl, before.ownedFanCount, true);
        if (before.handbackPending) ctl.fanOwnershipHandbackPending = true;
        dlog("daemon fan ownership: unwritten marker removal failed (postLoad=%d): %s\n",
             postLoad, localErr[0] ? localErr : "unknown error");
        if (err && errSize) gc_strlcpy(err, errSize, localErr[0] ? localErr : "could not remove fan marker");
        return false;
    }
    bool needRewrite = memcmp(&ctl.fanOwnershipRecord, &before.record, sizeof(before.record)) != 0;
    if (storeAttempted && !needRewrite) {
        LinuxFanOwnershipMarker diskMarker = {};
        char loadErr[192] = {};
        const int diskLoad = linux_fan_ownership_marker_load(
            GC_DAEMON_FAN_MARKER_FILE, &diskMarker, loadErr, sizeof(loadErr));
        if (diskLoad != 1 || memcmp(&diskMarker, &before.record, sizeof(before.record)) != 0)
            needRewrite = true;
    }
    bool markerOk = true;
    if (needRewrite) {
        char localErr[256] = {};
        markerOk = linux_fan_ownership_marker_store(
            GC_DAEMON_FAN_MARKER_FILE, &before.record, localErr, sizeof(localErr));
        if (markerOk) {
            ctl.fanOwnershipRecord = before.record;
            ctl.fanOwnershipMarkerDirty = false;
        } else {
            const int postLoad = daemon_fan_ownership_reconcile_io_failure(ctl, before.ownedFanCount, true);
            dlog("daemon fan ownership: unwritten marker restore failed (postLoad=%d): %s\n",
                 postLoad, localErr[0] ? localErr : "unknown error");
            if (err && errSize) gc_strlcpy(err, errSize, localErr[0] ? localErr : "could not restore fan marker");
        }
    }
    if (before.handbackPending) ctl.fanOwnershipHandbackPending = true;
    if (markerOk) {
        ctl.fanOwnershipHandbackPending = before.handbackPending;
        ctl.gpu.ownedFanCount = before.ownedFanCount;
        ctl.gpu.persistedOwnedFanCount = before.persistedOwnedFanCount;
    }
    return markerOk;
}

static inline void daemon_fan_ownership_restore_count(LinuxGpuController& ctl) {
    ctl.gpu.fanOwnershipMarkerActive = ctl.fanOwnershipMarkerCommitted;
    if (ctl.fanOwnershipMarkerCommitted) {
        if (ctl.fanOwnershipRecord.ownedFanCount > ctl.gpu.ownedFanCount)
            ctl.gpu.ownedFanCount = ctl.fanOwnershipRecord.ownedFanCount;
        ctl.gpu.persistedOwnedFanCount = ctl.fanOwnershipRecord.ownedFanCount;
    } else {
        ctl.gpu.persistedOwnedFanCount = 0;
    }
}

// Before any worker manual fan write: refuse undercounts below owned fan count,
// re-establish durable ownership if a prior marker operation left disk state
// dirty/uncommitted, and if the driver now exposes more fans than fan-owned.bin
// covers, durably persist the higher count first so a crash cannot strand fans.
static inline bool daemon_fan_ownership_ensure_live_count(LinuxGpuController& ctl,
                                                          const char** reasonOut = nullptr) {
    const bool activeManualFan = ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&ctl.activeDesired);
    if (!ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipMarkerDirty && !activeManualFan) return true;
    unsigned int liveFans = 0;
    if (!ctl.gpu.nvml.getNumFans ||
        ctl.gpu.nvml.getNumFans(ctl.gpu.nvmlDevice, &liveFans) != NVML_SUCCESS ||
        liveFans == 0) {
        if (reasonOut) *reasonOut = "fan count unavailable";
        return false;
    }
    if (liveFans > MAX_GPU_FANS) liveFans = MAX_GPU_FANS;
    linux_backend_note_fan_count(&ctl.gpu, liveFans);
    if (ctl.fanOwnershipMarkerCommitted &&
        ctl.fanOwnershipRecord.ownedFanCount > ctl.gpu.persistedOwnedFanCount)
        ctl.gpu.persistedOwnedFanCount = ctl.fanOwnershipRecord.ownedFanCount;
    unsigned int ownedFloor = ctl.fanOwnershipMarkerCommitted ? ctl.fanOwnershipRecord.ownedFanCount : 0u;
    if (ctl.gpu.ownedFanCount > ownedFloor) ownedFloor = ctl.gpu.ownedFanCount;
    if (ctl.gpu.persistedOwnedFanCount > ownedFloor) ownedFloor = ctl.gpu.persistedOwnedFanCount;
    if (ownedFloor > 0 && liveFans < ownedFloor) {
        if (reasonOut) *reasonOut = "fan count below owned fan count";
        return false;
    }
    if (ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipMarkerDirty &&
        liveFans <= ctl.fanOwnershipRecord.ownedFanCount)
        return true;
    if (!ctl.fanOwnershipMarkerCommitted) {
        DesiredSettings workerManual = {};
        workerManual.hasFan = 1;
        workerManual.fanMode = FAN_MODE_FIXED;
        const LinuxGpuUuid* activeUuid = (ctl.hasActiveDesired &&
            linux_gpu_uuid_valid(&ctl.activeTargetUuid)) ? &ctl.activeTargetUuid : nullptr;
        char err[192] = {};
        if (!daemon_fan_ownership_ensure_before_write(ctl, &workerManual, err, sizeof(err), activeUuid)) {
            dlog("daemon fan ownership: worker refused write without durable marker (%s)\n",
                 err[0] ? err : "unknown error");
            if (reasonOut) *reasonOut = "fan ownership marker update failed";
            return false;
        }
        return true;
    }
    const unsigned int targetFans = liveFans > ownedFloor ? liveFans : ownedFloor;
    LinuxFanOwnershipMarker updated = ctl.fanOwnershipRecord;
    updated.ownedFanCount = (gc_u32)targetFans;
    char err[192] = {};
    ++ctl.fanOwnershipStoreSeq;
    if (!linux_fan_ownership_marker_store(GC_DAEMON_FAN_MARKER_FILE, &updated, err, sizeof(err))) {
        ctl.fanOwnershipMarkerDirty = true;
        dlog("daemon fan ownership: worker refused fan marker update %u -> %u (%s)\n",
             ctl.fanOwnershipRecord.ownedFanCount, targetFans, err[0] ? err : "unknown error");
        if (reasonOut) *reasonOut = "fan ownership marker update failed";
        return false;
    }
    ctl.fanOwnershipRecord = updated;
    ctl.fanOwnershipMarkerDirty = false;
    ctl.gpu.persistedOwnedFanCount = targetFans;
    if (targetFans > ctl.gpu.ownedFanCount) ctl.gpu.ownedFanCount = targetFans;
    dlog("daemon fan ownership: durably persisted fan marker for %u fan(s) before worker write\n",
         targetFans);
    return true;
}

static inline bool daemon_fan_ownership_repair_if_needed(LinuxGpuController& ctl, const char** reasonOut = nullptr) {
    return (ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipMarkerDirty) ||
        daemon_fan_ownership_ensure_live_count(ctl, reasonOut);
}

#endif  // GREEN_CURVE_LINUX_FAN_OWNERSHIP_MARKER_H
