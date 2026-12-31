// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_fan_ownership.h -- the daemon half of ownership_handback_policy.h.
//
// A graceful daemon stop hands the fan back to the driver
// (daemon_release_fan_to_driver).  A crash, SIGKILL or OOM kill does not, and
// systemd's restart used to be non-mutating unless the startup policy replayed
// a fan intent -- so with `none`, a guard lockout or a failed replay the fan
// stayed frozen at its last manual duty with nothing tracking temperature.
//
// The marker is written before any write that takes manual fan control and
// retired once the fan is the driver's again.  At start, a marker from this
// boot is handed back once: fan to driver auto (100% if the driver refuses),
// exactly what the graceful stop does.  Clocks are left alone, as the graceful
// stop leaves them.  Included by linux_daemon.cpp; the ownership state is per
// GPU and lives in the LinuxGpuController each function receives.

#ifndef GREEN_CURVE_LINUX_FAN_OWNERSHIP_H
#define GREEN_CURVE_LINUX_FAN_OWNERSHIP_H
#include "linux_journal_owner_policy.h"
#include "linux_fan_fault_record.h"

#include "fan_recovery_policy.h"
static void daemon_fan_ownership_latch_incomplete(LinuxGpuController& ctl, const char* context);

// When a location-only marker exists alongside active in-memory intent for the
// same target carrying a known UUID, preserve that UUID in resolution so a
// different physical GPU at the same slot is never accepted.
static LinuxFanOwnershipMarker daemon_fan_marker_effective(
    const LinuxGpuController& ctl, const LinuxFanOwnershipMarker& marker) {
    LinuxFanOwnershipMarker effective = marker;
    if (!linux_gpu_uuid_valid(&effective.targetUuid) && ctl.hasActiveDesired &&
        linux_gpu_uuid_valid(&ctl.activeTargetUuid) &&
        (!effective.targetGpu.valid ||
         linux_gpu_identity_matches(&effective.targetGpu, &ctl.activeTarget))) {
        effective.targetUuid = ctl.activeTargetUuid;
        if (!effective.targetGpu.valid && ctl.activeTarget.valid) {
            effective.targetGpu = ctl.activeTarget;
            effective.targetLocationRole = (gc_u32)ctl.activeTargetRole;
        }
    }
    return effective;
}

// The marker's card proven on this inventory by the same rule as the saved
// journal (linux_journal_owner): with several GPUs a marker naming a UUID is
// proven only by a current-session unique read of that UUID (another card's
// unread UUID does not block the safe handback direction), and while discovery
// skipped a device or recovery left it stale a model is never followed to a
// twin. Shared by write checks, startup handback and adapter summary flags.
static LinuxJournalOwner daemon_fan_marker_resolve(LinuxGpuController& ctl,
                                                   const LinuxFanOwnershipMarker& marker,
                                                   int* ownerIndexOut) {
    if (ownerIndexOut) *ownerIndexOut = -1;
    linux_controller_expire_session_uuids(ctl);
    const LinuxFanOwnershipMarker effective = daemon_fan_marker_effective(ctl, marker);
    const LinuxJournalEvidence evidence = {ctl.gpu.adapters, ctl.gpu.adapterUuids, ctl.gpu.adapterCount,
        ctl.gpu.adapterReportedCount,
        ctl.gpu.writeIdentityResolved && ctl.gpu.selectedAdapterIndex < ctl.gpu.adapterCount
            ? (int)ctl.gpu.selectedAdapterIndex : -1,
        ctl.gpu.recoveryInventoryStale};
    return linux_fan_marker_owner_resolve(effective.targetGpu,
        (GpuLocationRole)effective.targetLocationRole, effective.targetUuid,
        evidence, ownerIndexOut);
}

static LinuxJournalOwner daemon_fan_marker_owner(LinuxGpuController& ctl,
                                                 const LinuxFanOwnershipMarker& marker) {
    return daemon_fan_marker_resolve(ctl, marker, nullptr);
}

static int daemon_fan_marker_owner_index(LinuxGpuController& ctl,
                                         const LinuxFanOwnershipMarker& marker) {
    int index = -1;
    const LinuxJournalOwner owner = daemon_fan_marker_resolve(ctl, marker, &index);
    return owner == LINUX_JOURNAL_OWNER_SERVED || owner == LINUX_JOURNAL_OWNER_OTHER ? index : -1;
}

// Loaded ownership has the same authority as a new marker. Resolve its full
// binding so a moved card can be recovered without accepting a replacement.
// A legacy marker has no binding: only an explicit Reset may name its GPU
// among several adapters; automatic recovery still requires a lone adapter.
static bool daemon_fan_ownership_allows_selected_write(LinuxGpuController& ctl, char* err, size_t errSize,
                                                       bool explicitReset = false) {
    if (!ctl.fanOwnershipMarkerCommitted) return true;
    linux_controller_expire_session_uuids(ctl);
    bool matches = false;
    bool recordedAbsent = false;
    int recorded = -1;
    if (ctl.gpu.writeIdentityResolved) {
        const LinuxFanOwnershipMarker effective = daemon_fan_marker_effective(ctl, ctl.fanOwnershipRecord);
        if (!effective.targetGpu.valid) {
            matches = explicitReset ||
                (ctl.gpu.adapterCount == 1 && ctl.gpu.adapterReportedCount <= 1 &&
                 !ctl.gpu.recoveryInventoryStale);
        } else {
            const LinuxJournalOwner owner = daemon_fan_marker_resolve(ctl, effective, &recorded);
            matches = owner == LINUX_JOURNAL_OWNER_SERVED;
            recordedAbsent = owner == LINUX_JOURNAL_OWNER_GONE;
        }
    }
    if (!matches) {
        // The binding stays: a fan only the recorded GPU can return must not
        // be forgotten because that GPU is missing from this enumeration.  A
        // marker is per boot, so a restart of the machine releases it.
        gc_strlcpy(err, errSize, recordedAbsent
            ? "the GPU whose fan Green Curve controlled is not present; reconnect it "
              "and Reset it, or restart the computer, before writing another GPU"
            : "recover the previous GPU's fan ownership with Reset before writing another GPU");
        dlog("daemon fan ownership: write refused; outstanding target %s "
             "(recorded=%d selected=%u adapters=%u explicitReset=%d)\n",
             recordedAbsent ? "is not present"
                            : "does not resolve to the selected adapter",
             recorded, ctl.gpu.selectedAdapterIndex, ctl.gpu.adapterCount,
             explicitReset ? 1 : 0);
    }
    return matches;
}

static bool daemon_fan_ownership_shutdown_should_release(LinuxGpuController& ctl) {
    // An inherited handback belongs to startup. A write this process took
    // ownership of still needs release after a failed Apply cleared intent.
    // A fan this process holds at its emergency duty is offered back once more,
    // but only on the GPU the record names: the release acts on the selected one.
    if (!ctl.fanOwnershipMarkerCommitted) return false;
    if (!ctl.fanOwnershipHandbackPending) return true;
    char why[256] = {};
    return ctl.fanRecoveryHold && daemon_fan_ownership_allows_selected_write(ctl, why, sizeof(why));
}

static bool daemon_desired_takes_manual_fan(const DesiredSettings* desired) {
    return desired && desired->hasFan && desired->fanMode != FAN_MODE_AUTO;
}

// Before a write whose committed intent takes manual fan control.  Fails
// closed: a manual fan that a crash could strand must be recorded first.
static bool daemon_fan_ownership_ensure_before_write(LinuxGpuController& ctl,
    const DesiredSettings* committed, char* err, size_t errSize,
    const LinuxGpuUuid* pinnedUuid = nullptr, unsigned int snapshotFanCount = 0u) {
    if (err && errSize) err[0] = 0;
    if (!daemon_desired_takes_manual_fan(committed)) return true;
    if (!ctl.gpu.writeIdentityResolved) {
        gc_strlcpy(err, errSize, "fan ownership requires a resolved GPU target");
        return false;
    }
    // A manual fan is taken only under the proof its return will need: with
    // several GPUs every reported card listed and read now (the marker's proof
    // at Reset, shutdown and the next start) and this card's UUID unique. One
    // that could not be maintained or handed back is not taken.
    linux_controller_expire_session_uuids(ctl);
    const unsigned int sel = ctl.gpu.selectedAdapterIndex;
    const LinuxJournalEvidence reads = {ctl.gpu.adapters, ctl.gpu.adapterUuids, ctl.gpu.adapterCount,
                                        ctl.gpu.adapterReportedCount, (int)sel,
                                        ctl.gpu.recoveryInventoryStale};
    bool ownUuid = sel < ctl.gpu.adapterCount && sel < MAX_GPU_ADAPTERS && linux_journal_every_uuid_read(reads) &&
        linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[sel]);
    for (unsigned int j = 0; ownUuid && j < ctl.gpu.adapterCount && j < MAX_GPU_ADAPTERS; ++j)  // and not shared
        ownUuid = j == sel || !linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[j]) ||
            strcmp(ctl.gpu.adapterUuids[j].text, ctl.gpu.adapterUuids[sel].text) != 0;
    if ((ctl.gpu.adapterCount > 1 || ctl.gpu.adapterReportedCount > 1) && !ownUuid) {
        gc_strlcpy(err, errSize,
                   "manual fan control with several GPUs needs every GPU's UUID readable and this one's unique");
        return false;
    }
    if (!daemon_fan_ownership_allows_selected_write(ctl, err, errSize)) return false;
    const LinuxGpuUuid* liveUuid = linux_backend_selected_uuid(&ctl.gpu);
    const LinuxGpuUuid* retained = pinnedUuid ? pinnedUuid
        : (linux_gpu_uuid_valid(&ctl.gpu.pinnedTransactionUuid)
            ? &ctl.gpu.pinnedTransactionUuid : nullptr);
    const LinuxGpuUuid* existingUuid = ctl.fanOwnershipMarkerCommitted &&
        linux_gpu_uuid_valid(&ctl.fanOwnershipRecord.targetUuid)
        ? &ctl.fanOwnershipRecord.targetUuid : nullptr;
    if ((retained && !linux_gpu_uuid_compatible(retained, liveUuid)) ||
        (existingUuid && !linux_gpu_uuid_compatible(existingUuid, liveUuid)) ||
        (retained && existingUuid && !linux_gpu_uuid_compatible(retained, existingUuid))) {
        gc_strlcpy(err, errSize, "fan ownership target UUID contradicts the selected GPU");
        return false;
    }
    const LinuxGpuUuid merged = linux_gpu_uuid_retain(retained, existingUuid);
    const LinuxGpuUuid markerUuid = linux_gpu_uuid_retain(liveUuid, &merged);
    const bool upgradeUuid = ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipHandbackPending &&
        !linux_gpu_uuid_valid(&ctl.fanOwnershipRecord.targetUuid) && linux_gpu_uuid_valid(&markerUuid);
    if (snapshotFanCount > MAX_GPU_FANS) snapshotFanCount = MAX_GPU_FANS;
    unsigned int liveFans = 0;
    if (ctl.gpu.nvml.getNumFans) {
        if (ctl.gpu.nvml.getNumFans(ctl.gpu.nvmlDevice, &liveFans) != NVML_SUCCESS || liveFans == 0) {
            gc_strlcpy(err, errSize, "fan count unavailable; fan ownership cannot be recorded");
            return false;
        }
        if (liveFans > MAX_GPU_FANS) liveFans = MAX_GPU_FANS;
        if ((snapshotFanCount > 0 && liveFans != snapshotFanCount) ||
            ctl.gpu.ownedFanCount > liveFans ||
            ctl.fanOwnershipRecord.ownedFanCount > liveFans) {
            gc_strlcpy(err, errSize, "fan count changed from expected fan count; refusing inconsistent manual fan control");
            return false;
        }
    }
    unsigned int persistedFans = ctl.fanOwnershipRecord.ownedFanCount;
    if (ctl.gpu.ownedFanCount > persistedFans) persistedFans = ctl.gpu.ownedFanCount;
    if (snapshotFanCount > persistedFans) persistedFans = snapshotFanCount;
    if (!ctl.gpu.nvml.getNumFans && ctl.gpu.lastObservedFanCount > persistedFans) persistedFans = ctl.gpu.lastObservedFanCount;
    if (liveFans > persistedFans) persistedFans = liveFans;
    const bool upgradeFanCount = ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipHandbackPending &&
        persistedFans > ctl.fanOwnershipRecord.ownedFanCount;
    if (ctl.fanOwnershipMarkerCommitted && !ctl.fanOwnershipHandbackPending &&
        !ctl.fanOwnershipMarkerDirty && !upgradeUuid && !upgradeFanCount) {
        ctl.gpu.fanOwnershipMarkerActive = true;
        ctl.gpu.persistedOwnedFanCount = ctl.fanOwnershipRecord.ownedFanCount;
        return true;
    }
    char bootId[LINUX_FAN_OWNERSHIP_BOOT_ID_MAX] = {};
    if (!linux_read_boot_id(bootId, sizeof(bootId))) { gc_strlcpy(err, errSize, "boot identity unavailable; fan ownership cannot be recorded"); return false; }
    LinuxFanOwnershipMarker marker = {};
    linux_fan_ownership_marker_initialize(&marker, bootId, &ctl.gpu.selectedGpu,
        linux_gpu_selection_location_role(ctl.gpu, &ctl.gpu.selectedGpu), &markerUuid, persistedFans);
    ++ctl.fanOwnershipStoreSeq;
    if (!linux_fan_ownership_marker_store(GC_DAEMON_FAN_MARKER_FILE, &marker, err, errSize)) {
        ctl.fanOwnershipMarkerDirty = true;
        dlog("daemon fan ownership: marker could not be committed (%s); refusing the write\n", err && err[0] ? err : "unknown error");
        return false;
    }
    ctl.fanOwnershipMarkerCommitted = true;
    ctl.fanOwnershipHandbackPending = false;
    ctl.fanOwnershipMarkerDirty = false;
    ctl.fanOwnershipRecord = marker;
    ctl.gpu.fanOwnershipMarkerActive = true;
    ctl.gpu.persistedOwnedFanCount = persistedFans;
    if (persistedFans > ctl.gpu.ownedFanCount) ctl.gpu.ownedFanCount = persistedFans;
    dlog("daemon fan ownership: marker committed before taking manual fan control (fans=%u)\n",
         persistedFans);
    return true;
}

#include "linux_fan_ownership_marker.h"

// Return every fan to the driver, or cool at maximum what it refuses
// (fan_emergency_handback_policy.h).  Cooling never waits for the marker, but a
// larger fan count (e.g. 1 -> 2) is recorded durably, so a later undercounted
// handback cannot retire the marker early.  True only when the driver has every
// fan this daemon ever drove.
static bool daemon_fan_ownership_return_or_cool(LinuxGpuController& ctl,
                                                FanEmergencyHandbackReport* report) {
    struct ScopedEmergencyHook {
        LinuxGpuController& ctl;
        explicit ScopedEmergencyHook(LinuxGpuController& c) : ctl(c) {
            ctl.gpu.onEmergencyFanCount = &ScopedEmergencyHook::onCount;
            ctl.gpu.onEmergencyFanCountOpaque = &ctl;
        }
        ~ScopedEmergencyHook() {
            ctl.gpu.onEmergencyFanCount = nullptr;
            ctl.gpu.onEmergencyFanCountOpaque = nullptr;
        }
        static void onCount(unsigned int count, void* opaque) {
            LinuxGpuController& c = *static_cast<LinuxGpuController*>(opaque);
            if (!c.fanOwnershipMarkerCommitted || count <= c.fanOwnershipRecord.ownedFanCount) return;
            LinuxFanOwnershipMarker updated = c.fanOwnershipRecord;
            updated.ownedFanCount = (gc_u32)(count > MAX_GPU_FANS ? MAX_GPU_FANS : count);
            char err[192] = {};
            if (linux_fan_ownership_marker_store(GC_DAEMON_FAN_MARKER_FILE, &updated, err, sizeof(err))) {
                c.fanOwnershipRecord = updated;
                c.fanOwnershipMarkerDirty = false;
                c.gpu.persistedOwnedFanCount = updated.ownedFanCount;
            } else {
                c.fanOwnershipMarkerDirty = true;
                dlog("daemon fan ownership: emergency fan count %u not recorded (%s)\n",
                     count, err[0] ? err : "unknown error");
            }
        }
    } hook(ctl);
    return linux_backend_emergency_fan_handback(&ctl.gpu, report);
}

// The fan is the driver's again (or was never ours): nothing to hand back.
static void daemon_fan_ownership_retire(LinuxGpuController& ctl, const char* reason, bool explicitReset = false) {
    char err[256] = {};
    if (!daemon_fan_ownership_allows_selected_write(ctl, err, sizeof(err), explicitReset)) {
        dlog("daemon fan ownership: marker retained (%s); selected adapter has not recovered its target\n",
             reason ? reason : "unspecified");
        return;
    }
    const bool wasCommitted = ctl.fanOwnershipMarkerCommitted;
    bool ok = linux_daemon_state_remove(GC_DAEMON_FAN_MARKER_FILE, err, sizeof(err));
    if (ok) {
        ctl.fanOwnershipMarkerCommitted = false;
        ctl.fanOwnershipHandbackPending = false;
        ctl.fanRecoveryHold = false;
        ctl.fanOwnershipMarkerDirty = false;
        ctl.fanOwnershipRecord = {};
        ctl.gpu.fanOwnershipMarkerActive = false;
        ctl.gpu.ownedFanCount = 0;
        ctl.gpu.persistedOwnedFanCount = 0;
    } else {
        const int postLoad = daemon_fan_ownership_reconcile_io_failure(ctl, 0u, wasCommitted);
        dlog("daemon fan ownership: marker retirement failed (postLoad=%d)\n", postLoad);
    }
    dlog("daemon fan ownership: marker %s (%s)%s%s\n",
         ok ? "retired" : "could not be retired",
         reason && reason[0] ? reason : "unspecified",
         err[0] ? ": " : "", err);
}

// Uncertain state idles the fan worker, so a manual duty this daemon may hold
// would stop tracking temperature. Return it to the driver first, as Windows
// rollback does; only an explicit Apply/Reset takes manual control again.
static void daemon_fan_ownership_release_for_uncertain(LinuxGpuController& ctl, const char* reason) {
    const char* why = reason && reason[0] ? reason : "unspecified";
    if (!ctl.fanOwnershipMarkerCommitted) {
        dlog("daemon fan ownership: uncertain state (%s); no manual fan recorded\n", why);
        return;
    }
    char err[192] = {};
    if (!ctl.gpuReady || !daemon_fan_ownership_allows_selected_write(ctl, err, sizeof(err))) {
        dlog("daemon fan ownership: uncertain state (%s) left the owned fan untouched; "
             "gpuReady=%d target not selected\n", why, ctl.gpuReady ? 1 : 0);
        // The fan may still be under manual duty while the card can no longer
        // be proven; record pending handback, lockout and fault now instead of
        // leaving it silent once stateUncertain idles the fan worker.
        ctl.fanOwnershipHandbackPending = true;
        daemon_fan_ownership_latch_incomplete(ctl, why);
        daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
                                SERVICE_FAN_HANDBACK_FAILED, 0, 0, 0,
                                ctl.gpuReady
                                    ? "fan control stopped: this GPU's identity can no longer be confirmed"
                                    : "fan control stopped: GPU backend is unavailable");
        return;
    }
    FanEmergencyHandbackReport report = {};
    const bool autoOk = daemon_fan_ownership_return_or_cool(ctl, &report);
    const bool emergencySafe = !autoOk &&
        report.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING;
    dlog("daemon fan ownership: uncertain state (%s) outcome=%s %s\n",
         why, fan_emergency_handback_outcome_name(report.outcome),
         report.summary[0] ? report.summary : (emergencySafe ? "emergency" : "failed"));
    if (autoOk) {
        daemon_fan_ownership_retire(ctl, why);
        linux_daemon_clear_stale_handback_fault(ctl);
        ctl.fanRecoveryHold = false;
    } else {
        ctl.fanRecoveryHold = true;
        ctl.fanOwnershipHandbackPending = true;
        daemon_fan_ownership_latch_incomplete(ctl, why);
        char faultDetail[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};
        snprintf(faultDetail, sizeof(faultDetail), "%s; %s",
                 report.summary[0] ? report.summary : "emergency handback incomplete", why);
        daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
            fan_emergency_handback_to_wire(report.outcome), 0u, 0, 0ull, faultDetail);
    }
}

// A hold ends when the driver has the fan back, whoever gave it back: a suspend
// or a driver reset does that without any request of ours.  Only a policy
// getter that reports Auto on every fan counts, so a driver without one keeps
// the hold until something chooses a fan setting.
static bool daemon_fan_reconcile_driver_auto(LinuxGpuController& ctl, const char* why) {
    const gc_u32 fanBit = SERVICE_MUTATION_DOMAIN_FAN;
    if (!linux_daemon_fan_in_emergency_hold(ctl) || !ctl.gpuReady ||
        !linux_backend_fans_are_auto(&ctl.gpu)) return false;
    if (ctl.fanOwnershipMarkerCommitted) {
        daemon_fan_ownership_retire(ctl, why);
        if (ctl.fanOwnershipMarkerCommitted) return false;  // another GPU's fan, or not removable
    }
    ctl.fanRecoveryHold = false;
    linux_daemon_clear_stale_handback_fault(ctl);
    const gc_u32 before = linux_daemon_unverified_domains(ctl);
    ctl.uncertainDomains &= ~fanBit;
    ctl.lifecycleLostDomains &= ~fanBit;
    if (!ctl.uncertainDomains) ctl.stateUncertain = false;
    // The setting that stopped with the failure must not start again by itself.
    const bool stripped = ctl.hasActiveDesired &&
        daemon_desired_takes_manual_fan(&ctl.activeDesired);
    if (stripped) fan_intent_strip(&ctl.activeDesired);
    dlog("daemon fan ownership: the driver controls the fan again (%s); unverified 0x%x -> 0x%x"
         " uncertain=%d intentStripped=%d\n", why, (unsigned)before,
         (unsigned)linux_daemon_unverified_domains(ctl), ctl.stateUncertain ? 1 : 0, stripped ? 1 : 0);
    return true;
}

// Every transition into uncertainty after a hardware write goes through here.
static void daemon_enter_uncertain_state(LinuxGpuController& ctl, const char* reason,
                                         gc_u32 domains = 0) {
    if (!ctl.stateUncertain)
        dlog("daemon state: entering uncertain state (%s)\n",
             reason && reason[0] ? reason : "unspecified");
    ctl.uncertainDomains |= (domains != 0 ? domains : linux_daemon_owned_domains_mask(ctl));
    ctl.uncertainDomains |= ctl.lifecycleLostDomains;
    ctl.lifecycleLostDomains = 0;
    ctl.stateUncertain = true;
    ++ctl.uncertainSerial;
    daemon_fan_ownership_release_for_uncertain(ctl, reason);
    // The manual fan is dormant now: keeping it as active intent would let a
    // later Apply of something else start it again.
    if (ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&ctl.activeDesired)) {
        dlog("daemon state: manual fan intent dropped with the uncertain state (mode=%d)\n",
             (int)ctl.activeDesired.fanMode);
        fan_intent_strip(&ctl.activeDesired);
    }
}

// The fan worker's lockout has already asked the driver for the fan (and
// forced the emergency duty if that failed), so this records the uncertainty
// without writing the fan again.  A fan the driver took back is no longer
// owned; one it refused keeps the marker for the next start's handback.
static void daemon_enter_uncertain_after_fan_lockout(LinuxGpuController& ctl, const char* reason,
                                                     bool autoOk, gc_u32 alsoUnconfirmed = 0) {
    const char* why = reason && reason[0] ? reason : "unspecified";
    const gc_u32 before = ctl.uncertainDomains;
    // The lockout wrote the fan and nothing else: clocks and power are as
    // confirmed as they were before it, unless the caller knows better.
    ctl.uncertainDomains |= (gc_u32)SERVICE_MUTATION_DOMAIN_FAN | ctl.lifecycleLostDomains | alsoUnconfirmed;
    dlog("daemon state: %s uncertain state (%s); unconfirmed 0x%x -> 0x%x\n",
         ctl.stateUncertain ? "extending the" : "entering", why, (unsigned)before,
         (unsigned)ctl.uncertainDomains);
    ctl.lifecycleLostDomains = 0;
    ctl.stateUncertain = true;
    ++ctl.uncertainSerial;
    // Whether the fan is held does not depend on the record of it: that one can
    // be missing after an I/O error.
    ctl.fanRecoveryHold = !autoOk;
    if (autoOk) {
        if (ctl.fanOwnershipMarkerCommitted) daemon_fan_ownership_retire(ctl, why);
        linux_daemon_clear_stale_handback_fault(ctl);
        return;
    }
    if (ctl.fanOwnershipMarkerCommitted) ctl.fanOwnershipHandbackPending = true;
    dlog("daemon fan ownership: marker %s (%s); the driver did not take the fan back\n",
         ctl.fanOwnershipMarkerCommitted ? "retained" : "MISSING", why);
}

// Latch the automatic-restore guard with the reason clients show as "run
// Reset".  The guard is loaded before this runs (linux_daemon_run order).
static void daemon_fan_ownership_latch_incomplete(LinuxGpuController& ctl, const char* context) {
    linux_auto_restore_note_lockout(&ctl.autoRestoreGuard,
        SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE);
    char guardErr[256] = {};
    bool stored = linux_daemon_guard_store(GC_DAEMON_GUARD_FILE,
        &ctl.autoRestoreGuard, guardErr, sizeof(guardErr));
    dlog("daemon fan ownership: latched handback-incomplete lockout (%s) "
         "persisted=%d%s%s\n", context ? context : "", stored ? 1 : 0,
         guardErr[0] ? " detail=" : "", guardErr);
}

static void daemon_fan_ownership_run_handback(LinuxGpuController& ctl, LinuxFanOwnershipMarker marker);

// Once per start, before the startup policy runs and before the fan worker
// exists, so nothing races it.
static void daemon_fan_ownership_handback_at_start(LinuxGpuController& ctl) {
    LinuxFanOwnershipMarker marker = {};
    char err[256] = {};
    int loaded = linux_fan_ownership_marker_load(GC_DAEMON_FAN_MARKER_FILE,
                                                 &marker, err, sizeof(err));
    char bootId[LINUX_FAN_OWNERSHIP_BOOT_ID_MAX] = {};
    bool bootKnown = linux_read_boot_id(bootId, sizeof(bootId));
    OwnershipHandbackInputs in = {};
    in.markerPresent = loaded != 0;
    in.markerValid = loaded == 1;
    in.currentBootKnown = bootKnown;
    in.sameBoot = loaded == 1 && bootKnown && strcmp(marker.bootId, bootId) == 0;
    in.previousAttempts = loaded == 1 ? (unsigned int)marker.handbackAttempts : 0u;
    OwnershipHandbackPlan plan = ownership_handback_plan(
        in, OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY);
    if (plan.verdict == OWNERSHIP_HANDBACK_NO_MARKER) return;
    dlog("daemon fan ownership: previous daemon left the fan under manual control; "
         "verdict=%s markerValid=%d bootKnown=%d sameBoot=%d "
         "previousAttempts=%u/%u retry=%d%s%s\n",
         ownership_handback_verdict_name(plan.verdict), in.markerValid ? 1 : 0,
         in.currentBootKnown ? 1 : 0, in.sameBoot ? 1 : 0,
         in.previousAttempts, (unsigned int)OWNERSHIP_HANDBACK_MAX_ATTEMPTS,
         plan.retry ? 1 : 0, err[0] ? " detail=" : "", err);
    if (plan.deleteMarker &&
        plan.verdict != OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED) {
        daemon_fan_ownership_retire(ctl, ownership_handback_verdict_name(plan.verdict));
        return;
    }
    // Keep the complete loaded binding even when no startup write can run.
    // Exhausting automatic attempts stops retries, not explicit recovery.
    ctl.fanOwnershipMarkerCommitted = true;
    ctl.fanOwnershipHandbackPending = true;
    ctl.fanOwnershipRecord = marker;
    ctl.gpu.fanOwnershipMarkerActive = true;
    ctl.gpu.persistedOwnedFanCount = marker.ownedFanCount;
    if (marker.ownedFanCount > ctl.gpu.ownedFanCount)
        ctl.gpu.ownedFanCount = marker.ownedFanCount;
    dlog("daemon fan ownership: loaded outstanding marker retained for target-bound recovery\n");
    if (plan.verdict == OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED) {
        dlog("daemon fan ownership: every allowed handback attempt died or "
             "hung (systemd start timeout); NOT retrying (restart-loop guard). "
             "Reset returns the fan.\n");
        // Published to clients (protocol v28) so the TUI/CLI say what to do.
        daemon_fan_ownership_latch_incomplete(ctl,
            "every allowed fan handback attempt died");
        return;
    }
    if (!ctl.gpuReady) {
        // Nothing can be written now. Retried when the backend becomes usable
        // in this process, otherwise at the next start in this boot.
        ctl.fanOwnershipHandbackDeferred = true;
        dlog("daemon fan ownership: GPU backend not ready; handback deferred\n");
        return;
    }
    daemon_fan_ownership_run_handback(ctl, marker);
}

// Return an inherited manual fan on its recorded adapter. Runs at startup, or
// later when that start found no usable backend; either way under the state
// lock and before anything else writes the GPU.
static void daemon_fan_ownership_run_handback(LinuxGpuController& ctl, LinuxFanOwnershipMarker marker) {
    char err[256] = {};
    if (!marker.targetGpu.valid) {
        // A legacy record carries no target. Multiple live adapters provide
        // no evidence about which fan the previous instance controlled.
        // NVML reporting more devices than discovery opened is not one card.
        if (ctl.gpu.adapterCount != 1 || ctl.gpu.adapterReportedCount > 1 ||
            !ctl.gpu.writeIdentityResolved) {
            daemon_fan_ownership_latch_incomplete(ctl, "legacy fan ownership target is ambiguous");
            dlog("daemon fan ownership: legacy target unresolved; marker retained, no write\n");
            return;
        }
        marker.targetGpu = ctl.gpu.selectedGpu;
        marker.targetUuid = linux_gpu_uuid_retain(linux_backend_selected_uuid(&ctl.gpu), nullptr);
    }
    if (!linux_backend_select_target(&ctl.gpu, &marker.targetGpu, err, sizeof(err),
            (GpuLocationRole)marker.targetLocationRole, &marker.targetUuid) ||
        !ctl.gpu.writeIdentityResolved) {
        daemon_fan_ownership_latch_incomplete(ctl, "owned fan GPU is unavailable or ambiguous");
        dlog("daemon fan ownership: target resolution failed; marker retained, no write (%s)\n",
             err[0] ? err : "unresolved identity");
        return;
    }
    // Following the marker's model to a twin while a reported device was not
    // opened would write the wrong card's fan and retire the right one's claim.
    if (marker.targetGpu.valid && daemon_fan_marker_owner(ctl, marker) != LINUX_JOURNAL_OWNER_SERVED) {
        daemon_fan_ownership_latch_incomplete(ctl, "owned fan GPU cannot be proven on the resolved card");
        dlog("daemon fan ownership: marker owner not proven (adapters=%u reported=%u); marker retained, no write\n",
             ctl.gpu.adapterCount, ctl.gpu.adapterReportedCount);
        return;
    }
    marker.targetGpu = ctl.gpu.selectedGpu;
    marker.targetUuid = linux_gpu_uuid_retain(linux_backend_selected_uuid(&ctl.gpu),
                                             &marker.targetUuid);
    ctl.gpu.persistedOwnedFanCount = marker.ownedFanCount;
    if (marker.ownedFanCount > ctl.gpu.ownedFanCount)
        ctl.gpu.ownedFanCount = marker.ownedFanCount;
    dlog("daemon fan ownership: recorded adapter resolved before handback\n");
    // Counted before writing: a hang is killed by systemd (the start timeout
    // before READY=1, the watchdog after it), and the next start retries at
    // most once.
    LinuxFanOwnershipMarker inFlight = marker;
    inFlight.handbackAttempts = marker.handbackAttempts + 1u;
    if (!linux_fan_ownership_marker_store(GC_DAEMON_FAN_MARKER_FILE, &inFlight,
                                          err, sizeof(err))) {
        ctl.fanOwnershipMarkerDirty = true;
        dlog("daemon fan ownership: in-flight record failed (%s); not writing "
             "(an unguarded handback could loop)\n", err[0] ? err : "unknown");
        daemon_fan_ownership_latch_incomplete(ctl,
            "the fan handback marker could not be saved before returning the fan");
        return;
    }
    ctl.fanOwnershipRecord = inFlight;
    ctl.fanOwnershipMarkerDirty = false;
    FanEmergencyHandbackReport report = {};
    const bool autoOk = daemon_fan_ownership_return_or_cool(ctl, &report);
    dlog("daemon fan ownership: startup handback outcome=%s %s\n",
         fan_emergency_handback_outcome_name(report.outcome),
         report.summary[0] ? report.summary : "none");
    if (autoOk) {
        daemon_fan_ownership_retire(ctl, "startup handback returned the fan");
        linux_daemon_clear_stale_handback_fault(ctl);
        ctl.fanRecoveryHold = false;
    } else {
        ctl.fanRecoveryHold = true;
        // Survived but refused: this attempt returned, so it does not count as
        // one that died; the next start may try again.  Tell clients now.
        // Keep any ownedFanCount the emergency cooling expanded.
        char faultDetail[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};
        snprintf(faultDetail, sizeof(faultDetail), "%s; startup handback",
                 report.summary[0] ? report.summary : "emergency handback incomplete");
        daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
            fan_emergency_handback_to_wire(report.outcome), 0u, 0, 0ull, faultDetail);
        inFlight = ctl.fanOwnershipRecord;
        inFlight.handbackAttempts = 0u;
        if (linux_fan_ownership_marker_store(GC_DAEMON_FAN_MARKER_FILE, &inFlight,
                                             err, sizeof(err))) {
            ctl.fanOwnershipRecord = inFlight;
            ctl.fanOwnershipMarkerDirty = false;
        } else {
            ctl.fanOwnershipMarkerDirty = true;
            dlog("daemon fan ownership: could not reset handback attempt counter (%s)\n",
                 err[0] ? err : "unknown");
        }
        daemon_fan_ownership_latch_incomplete(ctl,
            "the driver refused to take the fan back after an unexpected stop");
    }
}

// A start whose backend was unusable kept inherited ownership without a write.
// Once a read or automatic restore brings the backend up, the fan worker runs
// this counted handback before normal maintenance. True when it ran: the
// selected adapter may then have changed to the owned one.
static bool daemon_fan_ownership_resume_deferred_handback(LinuxGpuController& ctl) {
    if (!ctl.fanOwnershipHandbackDeferred || !ctl.gpuReady) return false;
    ctl.fanOwnershipHandbackDeferred = false;
    if (!ctl.fanOwnershipMarkerCommitted || !ctl.fanOwnershipHandbackPending) {
        dlog("daemon fan ownership: deferred handback no longer needed\n");
        return false;
    }
    dlog("daemon fan ownership: GPU backend became ready; running the deferred handback\n");
    daemon_fan_ownership_run_handback(ctl, ctl.fanOwnershipRecord);
    return true;
}

#endif // GREEN_CURVE_LINUX_FAN_OWNERSHIP_H
