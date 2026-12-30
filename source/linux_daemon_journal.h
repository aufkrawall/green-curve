// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon.cpp after the daemon state store. The saved
// journal (active.bin) as seen from the GPU about to be written: whose card it
// belongs to (linux_journal_owner_policy.h), whether this write may proceed,
// and its exact bytes, pinned so a failed write restores them.
#pragma once
#include "linux_journal_owner_policy.h"

struct LinuxJournalPin {
    LinuxJournalOwner owner;
    LinuxJournalDecision decision;
    int ownerIndex;
    bool present;                   // one journal was on disk before the write
    bool lost;                      // the loader just refused and removed it
    LinuxDaemonStateRecord record;  // its exact contents
};

static LinuxJournalEvidence daemon_journal_evidence(LinuxGpuController& ctl) {
    LinuxJournalEvidence evidence = {};
    linux_controller_expire_session_uuids(ctl);
    evidence.adapters = ctl.gpu.adapters;
    evidence.uuids = ctl.gpu.adapterUuids;
    evidence.count = ctl.gpu.adapterCount;
    evidence.reportedCount = ctl.gpu.adapterReportedCount;
    evidence.servedIndex = ctl.gpu.writeIdentityResolved &&
        ctl.gpu.selectedAdapterIndex < ctl.gpu.adapterCount
        ? (int)ctl.gpu.selectedAdapterIndex : -1;
    evidence.inventoryStale = ctl.gpu.recoveryInventoryStale;
    return evidence;
}

// Derive the served GPU's fan-marker UUID using the exact same resolution
// rule (linux_fan_marker_owner_resolve) that authorizes writes, so a moved
// ADVISORY marker can never authorize a write without supplying its UUID.
static const LinuxGpuUuid* daemon_served_fan_marker_uuid(LinuxGpuController& ctl) {
    if (!ctl.fanOwnershipMarkerCommitted || !linux_gpu_uuid_valid(&ctl.fanOwnershipRecord.targetUuid))
        return nullptr;
    const LinuxJournalOwner owner = linux_fan_marker_owner_resolve(
        ctl.fanOwnershipRecord.targetGpu,
        (GpuLocationRole)ctl.fanOwnershipRecord.targetLocationRole,
        ctl.fanOwnershipRecord.targetUuid, daemon_journal_evidence(ctl), nullptr);
    return owner == LINUX_JOURNAL_OWNER_SERVED ? &ctl.fanOwnershipRecord.targetUuid : nullptr;
}

// Known owner UUID from a committed fan marker for `target` (matching exact
// PCI identity, legacy single-card marker, or moved non-REQUIRED same-model
// marker), used when classifying UUID-less disk journals and active intent.
static const LinuxGpuUuid* daemon_known_fan_marker_uuid(const LinuxGpuController& ctl,
                                                        const GpuAdapterInfo* target) {
    if (!ctl.fanOwnershipMarkerCommitted || !linux_gpu_uuid_valid(&ctl.fanOwnershipRecord.targetUuid))
        return nullptr;
    if (!ctl.fanOwnershipRecord.targetGpu.valid ||
        (target && linux_gpu_identity_matches(&ctl.fanOwnershipRecord.targetGpu, target)) ||
        (target && ctl.fanOwnershipRecord.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED &&
         linux_gpu_model_known(&ctl.fanOwnershipRecord.targetGpu) &&
         linux_gpu_model_matches(&ctl.fanOwnershipRecord.targetGpu, target)))
        return &ctl.fanOwnershipRecord.targetUuid;
    return nullptr;
}

// Whether the intent in memory names adapters[i] by UUID (its PCI identity is
// the caller's check): that card's own read now is the intent's UUID; with
// several GPUs a missing read is no proof, while a single GPU, or an intent
// without a UUID, keeps the location rule. Other cards' reads do not matter:
// this asks which card a handle addresses, not whether a stored record is
// unique on the host (linux_journal_owner does that for records on disk).
static bool daemon_intent_uuid_names(const LinuxGpuController& ctl, unsigned int i) {
    const LinuxGpuUuid* markerUuid = daemon_known_fan_marker_uuid(ctl, &ctl.activeTarget);
    if (markerUuid && linux_gpu_uuid_valid(&ctl.activeTargetUuid) &&
        strcmp(markerUuid->text, ctl.activeTargetUuid.text) != 0) return false;
    const LinuxGpuUuid* expected = linux_gpu_uuid_valid(&ctl.activeTargetUuid)
        ? &ctl.activeTargetUuid : markerUuid;
    if (!expected) return true;
    // A UUID another listed card also reads proves neither card.
    for (unsigned int j = 0; j < ctl.gpu.adapterCount && j < MAX_GPU_ADAPTERS; ++j)
        if (j != i && linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[j]) &&
            strcmp(ctl.gpu.adapterUuids[j].text, expected->text) == 0) return false;
    if (i < ctl.gpu.adapterCount && i < MAX_GPU_ADAPTERS && linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[i]))
        return strcmp(ctl.gpu.adapterUuids[i].text, expected->text) == 0;
    return ctl.gpu.adapterCount <= 1 && ctl.gpu.adapterReportedCount <= 1;
}

// The intent's UUID is what adapters[i] reads now (both known), and no other
// listed card reads it too (a duplicate proves neither): the only proof that
// lets an intent follow its card to another PCI location.
static bool daemon_intent_uuid_read_on(const LinuxGpuController& ctl, unsigned int i) {
    return linux_gpu_uuid_valid(&ctl.activeTargetUuid) && i < ctl.gpu.adapterCount && i < MAX_GPU_ADAPTERS &&
        linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[i]) && daemon_intent_uuid_names(ctl, i);
}

// The intent in memory belongs to the served card: the binding keeps its write
// identity and the card's UUID read in this session is the intent's. A card
// now at its old location is no proof. The fan worker, the snapshot's fan
// state and the adapter summary follow only this.
static bool daemon_active_intent_on_served(LinuxGpuController& ctl) {
    linux_controller_expire_session_uuids(ctl);
    return ctl.hasActiveDesired && ctl.gpu.writeIdentityResolved &&
        linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu) &&
        daemon_intent_uuid_names(ctl, ctl.gpu.selectedAdapterIndex);
}

// Confirm the selected handle's live UUID against its cached/pinned binding
// before any fan worker maintenance write or shutdown handback, synchronizing
// any contradiction into ctl.gpuGeneration. False only for a contradiction or
// a lost binding; a UUID that merely cannot be read now sets `liveUuidUnreadable`.
static bool daemon_fan_confirm_live_identity(LinuxGpuController& ctl,
                                             bool* liveUuidUnreadable = nullptr) {
    if (liveUuidUnreadable) *liveUuidUnreadable = false;
    const LinuxGpuUuid* markerUuid = daemon_known_fan_marker_uuid(ctl,
        ctl.hasActiveDesired ? &ctl.activeTarget : &ctl.gpu.selectedGpu);
    const LinuxGpuUuid* activeUuid = ctl.hasActiveDesired &&
        linux_gpu_uuid_valid(&ctl.activeTargetUuid) ? &ctl.activeTargetUuid : nullptr;
    if (activeUuid && markerUuid && !linux_gpu_uuid_compatible(activeUuid, markerUuid)) {
        dlog("daemon fan: active intent UUID contradicts fan ownership marker UUID\n");
        return false;
    }
    const LinuxGpuUuid* expected = activeUuid ? activeUuid : markerUuid;
    ScopedLinuxTransactionUuid pin(&ctl.gpu, expected);
    char identityErr[192] = {};
    const bool ok = linux_backend_confirm_write_identity(&ctl.gpu, identityErr, sizeof(identityErr),
                                                          liveUuidUnreadable);
    linux_controller_sync_identity_generation(ctl);
    if (!ok) {
        dlog("daemon fan: live GPU identity confirmation failed: %s\n",
             identityErr[0] ? identityErr : "unknown");
    }
    return ok;
}

// Where a stored identity (a journal, a fan marker, the startup binding) is
// proven on this inventory, by the journal rule with the run's UUID evidence;
// -1 when it is not.
static int daemon_stored_gpu_index(LinuxGpuController& ctl, const GpuAdapterInfo& target,
                                   GpuLocationRole role, const LinuxGpuUuid& uuid) {
    int index = -1;
    const LinuxJournalOwner owner = linux_journal_owner(target, role, uuid, daemon_journal_evidence(ctl), &index);
    return owner == LINUX_JOURNAL_OWNER_SERVED || owner == LINUX_JOURNAL_OWNER_OTHER ? index : -1;
}

static const char* daemon_journal_write_name(LinuxJournalWrite write) {
    return write == LINUX_JOURNAL_WRITE_APPLY ? "apply"
        : write == LINUX_JOURNAL_WRITE_RESET ? "reset" : "automatic";
}

// Until each GPU has its own runtime, one card holds Green Curve state, on
// disk as in memory. Called after the target is selected and before anything
// is written; refuses with the remedy in `err`.
static bool daemon_journal_admit(LinuxGpuController& ctl, LinuxJournalWrite write,
                                 LinuxJournalPin* pin, char* err, size_t errSize) {
    *pin = LinuxJournalPin{};
    pin->ownerIndex = -1;
    if (ctl.journalHoldActive) {
        char holdErr[256] = {};
        if (!linux_daemon_state_store(GC_DAEMON_STATE_FILE, &ctl.journalHold, holdErr, sizeof(holdErr))) {
            gc_snprintf(err, errSize, "Saved Green Curve state could not be made durable (%s); no GPU is "
                "written until it can be stored again", holdErr[0] ? holdErr : "unknown error");
            dlog("daemon journal: %s refused; held journal still not durable: %s\n",
                 daemon_journal_write_name(write), holdErr[0] ? holdErr : "unknown error");
            return false;
        }
        ctl.journalHoldActive = false;
        dlog("daemon journal: held journal stored again; admission continues against it\n");
    }
    char loadErr[256] = {};
    bool migrated = false;
    const LinuxDaemonStateLoadResult load = linux_daemon_state_load(
        GC_DAEMON_STATE_FILE, &pin->record, loadErr, sizeof(loadErr), &migrated);
    const LinuxJournalEvidence evidence = daemon_journal_evidence(ctl);
    if (load == LINUX_DAEMON_STATE_LOADED) {
        pin->present = true;
        pin->owner = linux_journal_owner(pin->record.targetGpu,
            (GpuLocationRole)pin->record.targetLocationRole, pin->record.targetUuid,
            evidence, &pin->ownerIndex);
        // A location-bound (UUID-less) recovery record on disk does not permit
        // ignoring a known owner UUID the controller still holds in memory
        // (active intent or committed fan ownership marker) for the same target.
        if (pin->owner == LINUX_JOURNAL_OWNER_SERVED &&
            !linux_gpu_uuid_valid(&pin->record.targetUuid)) {
            const LinuxGpuUuid* knownOwner =
                (ctl.hasActiveDesired && linux_gpu_uuid_valid(&ctl.activeTargetUuid) &&
                 linux_gpu_identity_matches(&pin->record.targetGpu, &ctl.activeTarget))
                ? &ctl.activeTargetUuid
                : daemon_known_fan_marker_uuid(ctl, &pin->record.targetGpu);
            if (knownOwner) {
                const LinuxGpuUuid* servedUuid = linux_backend_selected_uuid(&ctl.gpu);
                bool seenElsewhere = false;
                for (unsigned int j = 0; j < evidence.count && j < MAX_GPU_ADAPTERS; ++j)
                    if ((int)j != evidence.servedIndex && linux_gpu_uuid_valid(&evidence.uuids[j]) &&
                        strcmp(evidence.uuids[j].text, knownOwner->text) == 0) seenElsewhere = true;
                const bool unreadMulti = !linux_gpu_uuid_valid(servedUuid) &&
                    (evidence.count > 1 || evidence.reportedCount > 1);
                if (!linux_gpu_uuid_compatible(knownOwner, servedUuid) || seenElsewhere || unreadMulti) {
                    pin->owner = linux_journal_owner(pin->record.targetGpu,
                        (GpuLocationRole)pin->record.targetLocationRole, *knownOwner,
                        evidence, &pin->ownerIndex);
                    if (pin->owner == LINUX_JOURNAL_OWNER_SERVED) {
                        pin->owner = LINUX_JOURNAL_OWNER_UNPROVEN;
                        pin->ownerIndex = -1;
                    }
                }
            }
        }
    } else {
        // A missing journal holds no claim; several GPUs' journals or a read
        // failure prove nothing. One the loader refused and removed holds no
        // claim an explicit write could violate, but an unattended write must
        // not proceed past evidence it just lost (boot treats it as recovery).
        pin->lost = load == LINUX_DAEMON_STATE_INVALID_REMOVED ||
            load == LINUX_DAEMON_STATE_LEGACY_REMOVED;
        pin->owner = load == LINUX_DAEMON_STATE_MULTIPLE || load == LINUX_DAEMON_STATE_IO_ERROR ||
            (pin->lost && write == LINUX_JOURNAL_WRITE_AUTOMATIC)
            ? LINUX_JOURNAL_OWNER_UNREADABLE : LINUX_JOURNAL_OWNER_NONE;
    }
    // A UUID-bound record is written only where this card could clear it again:
    // a first record, or one replacing this card's record that had no UUID,
    // must prove this card by the rule its Reset will use (with several GPUs,
    // every card read).
    const LinuxGpuUuid* own = linux_backend_selected_uuid(&ctl.gpu);
    const bool bindsUuidFirst = pin->owner == LINUX_JOURNAL_OWNER_NONE ||
        (pin->owner == LINUX_JOURNAL_OWNER_SERVED && !linux_gpu_uuid_valid(&pin->record.targetUuid));
    if (bindsUuidFirst && write != LINUX_JOURNAL_WRITE_RESET && evidence.servedIndex >= 0 &&
        own && linux_gpu_uuid_valid(own) && linux_journal_owner(ctl.gpu.selectedGpu, GPU_LOCATION_ROLE_UNRECORDED,
            *own, evidence, nullptr) != LINUX_JOURNAL_OWNER_SERVED)
        pin->owner = LINUX_JOURNAL_OWNER_UNPROVEN;
    const bool settledIntent = pin->present && pin->record.state == LINUX_DAEMON_RECORD_ACTIVE &&
        pin->record.graphicsControlSurfaces == 0;
    pin->decision = linux_journal_write_decision(pin->owner, write, settledIntent);
    const bool resetReleases = linux_journal_write_decision(pin->owner, LINUX_JOURNAL_WRITE_RESET,
        settledIntent) == LINUX_JOURNAL_RELEASE;
    const GpuAdapterInfo& stored = pin->record.targetGpu;
    dlog("daemon journal: %s owner=%s decision=%s load=%d state=%u named=%u stored=%04x:%02x:%02x.%u "
         "ownerIndex=%d served=%d adapters=%u reported=%u%s%s\n", daemon_journal_write_name(write),
         linux_journal_owner_name(pin->owner),
         pin->decision == LINUX_JOURNAL_ALLOW ? "allow"
             : pin->decision == LINUX_JOURNAL_RELEASE ? "release" : "refuse",
         (int)load, pin->present ? pin->record.state : 0u,
         pin->present ? pin->record.graphicsControlSurfaces : 0u,
         stored.pciDomain, stored.pciBus, stored.pciDevice, stored.pciFunction,
         pin->ownerIndex, evidence.servedIndex, evidence.count, evidence.reportedCount,
         loadErr[0] ? " detail=" : "", loadErr);
    if (pin->decision != LINUX_JOURNAL_REFUSE) return true;
    switch (pin->owner) {
        case LINUX_JOURNAL_OWNER_OTHER:
            gc_snprintf(err, errSize, "GPU %04x:%02x:%02x.%u holds saved Green Curve state; "
                "select it and Reset it before changing this GPU",
                ctl.gpu.adapters[pin->ownerIndex].pciDomain, ctl.gpu.adapters[pin->ownerIndex].pciBus,
                ctl.gpu.adapters[pin->ownerIndex].pciDevice, ctl.gpu.adapters[pin->ownerIndex].pciFunction);
            break;
        case LINUX_JOURNAL_OWNER_GONE:
            gc_strlcpy(err, errSize, resetReleases
                ? "Saved Green Curve state belongs to a GPU that is not present; Reset this GPU to release it"
                : "Unfinished Green Curve recovery belongs to a GPU that is not present; reconnect it and Reset it");
            break;
        case LINUX_JOURNAL_OWNER_UNPROVEN: {
            int missingIndex = -1;
            if (ctl.gpu.getUuid) {
                for (unsigned int i = 0; i < evidence.count && i < MAX_GPU_ADAPTERS; ++i) {
                    if (evidence.adapters && evidence.adapters[i].valid &&
                        (!evidence.uuids || !linux_gpu_uuid_valid(&evidence.uuids[i]))) {
                        missingIndex = (int)i;
                        break;
                    }
                }
            }
            char missingLabel[48] = {};
            if (missingIndex >= 0) {
                const GpuAdapterInfo& missing = evidence.adapters[missingIndex];
                if (linux_gpu_bdf_valid(&missing)) {
                    gc_snprintf(missingLabel, sizeof(missingLabel), "GPU %04x:%02x:%02x.%u",
                        missing.pciDomain, missing.pciBus, missing.pciDevice, missing.pciFunction);
                } else {
                    gc_snprintf(missingLabel, sizeof(missingLabel), "GPU #%d", missingIndex);
                }
            }
            const char* verb = write == LINUX_JOURNAL_WRITE_APPLY ? "Apply" : "Reset";
            if (!pin->present) {
                if (missingLabel[0])
                    gc_snprintf(err, errSize,
                        "This GPU cannot be identified well enough to save its settings "
                        "(%s did not report a UUID; refresh and retry %s)", missingLabel, verb);
                else
                    gc_strlcpy(err, errSize,
                        "This GPU cannot be identified well enough to save its settings (with several GPUs, every "
                        "GPU's UUID must be readable and this one's unique)");
            } else if (missingLabel[0]) {
                gc_snprintf(err, errSize,
                    "Saved Green Curve state cannot be identified because %s did not report a UUID; "
                    "refresh and retry %s, or reconnect it and restore its PCI slot", missingLabel, verb);
            } else {
                gc_strlcpy(err, errSize,
                    "Saved Green Curve state names a GPU that cannot be identified "
                    "(its UUID is not readable now, it is ambiguous, or not every GPU was discovered); "
                    "reconnect it or restore its PCI slot, then Reset it");
            }
            break;
        }
        default:
            gc_strlcpy(err, errSize, "Saved Green Curve state holds several GPUs' records or cannot be read; "
                "it is kept unchanged and no GPU is written");
            break;
    }
    return false;
}

// Releasing a missing card's settled journal is its own durable step before
// this card's Reset: every crash point leaves one consistent journal (the old
// one, none, or this Reset's own PREPARED record). False, with the reply
// filled, when the release could not complete; a journal that could not be
// put back holds every write (journalHoldActive) until it can be stored again.
static bool daemon_journal_release_for_reset(LinuxGpuController& ctl, const LinuxJournalPin& journal,
                                             ServiceResponse* resp) {
    char releaseErr[256] = {};
    if (linux_daemon_state_remove(GC_DAEMON_STATE_FILE, releaseErr, sizeof(releaseErr))) {
        // Retire the released owner's in-memory intent immediately so a later
        // Reset failure on the served card cannot leave it resumable.
        if (ctl.hasActiveDesired && !daemon_active_intent_on_served(ctl)) {
            ctl.hasActiveDesired = false;
            memset(&ctl.activeDesired, 0, sizeof(ctl.activeDesired));
            memset(&ctl.activeTarget, 0, sizeof(ctl.activeTarget));
            ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
            ctl.activeTargetUuid = {};
        }
        dlog("daemon journal: Reset released the settled journal of a GPU that is not present; "
             "this GPU's Reset follows\n");
        return true;
    }
    // The unlink may precede a failed directory sync: put the exact journal back.
    char restoreErr[256] = {};
    const bool restored = linux_daemon_state_store(GC_DAEMON_STATE_FILE, &journal.record,
                                                   restoreErr, sizeof(restoreErr));
    if (!restored) {
        ctl.journalHoldActive = true;
        ctl.journalHold = journal.record;
    }
    resp->status = SERVICE_STATUS_ERROR;
    gc_snprintf(resp->message, sizeof(resp->message), restored
        ? "Reset refused: cannot release the saved state of a GPU that is not present: %s"
        : "Reset not run: the saved state of a GPU that is not present may already be gone "
          "(%s); this GPU was not reset and stays blocked until storage recovers",
        releaseErr);
    dlog("daemon journal: release failed (%s); journal restored=%d%s%s\n", releaseErr,
         restored ? 1 : 0, restoreErr[0] ? ": " : "", restoreErr);
    return false;
}

// Shared non-mutating pre-write journal admission for explicit Apply and Reset:
// checks the saved journal on disk and pins its preimage and verified UUID
// through commit. Reset executes daemon_journal_release_for_reset() only after
// fan-ownership and pre-write snapshot checks also succeed.
static bool daemon_journal_prepare_write(LinuxGpuController& ctl, LinuxJournalWrite write,
                                         bool hasFallbackUuid, const LinuxGpuUuid* fallbackUuid,
                                         LinuxJournalPin* journal,
                                         const LinuxDaemonStateRecord** preimageOut,
                                         LinuxGpuUuid* pinnedUuidOut, ServiceResponse* resp) {
    char targetErr[256] = {};
    if (!daemon_journal_admit(ctl, write, journal, targetErr, sizeof(targetErr))) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_snprintf(resp->message, sizeof(resp->message), "%s refused: %s",
                    write == LINUX_JOURNAL_WRITE_RESET ? "Reset" : "Apply", targetErr);
        return false;
    }
    *preimageOut = journal->present ? &journal->record : nullptr;
    const LinuxGpuUuid* own = linux_backend_selected_uuid(&ctl.gpu);
    const LinuxGpuUuid* markerUuid = daemon_served_fan_marker_uuid(ctl);
    const LinuxGpuUuid* memoryFallback =
        hasFallbackUuid && fallbackUuid && linux_gpu_uuid_valid(fallbackUuid)
        ? fallbackUuid : markerUuid;
    if (write == LINUX_JOURNAL_WRITE_RESET &&
        (journal->owner != LINUX_JOURNAL_OWNER_SERVED ||
         !linux_gpu_uuid_valid(&journal->record.targetUuid))) {
        // Do not mint a fresh UUID binding on Reset unless the current host
        // inventory can re-admit it on retry (otherwise a failed Reset would
        // leave an UNCERTAIN journal its own retry refuses). On a lone GPU,
        // a known fallback UUID remains re-admittable even across transient loss.
        const LinuxGpuUuid candidate = linux_gpu_uuid_retain(own, memoryFallback);
        const LinuxJournalEvidence evidence = daemon_journal_evidence(ctl);
        const bool canReAdmit = linux_gpu_uuid_valid(&candidate) &&
            linux_journal_owner(ctl.gpu.selectedGpu, GPU_LOCATION_ROLE_UNRECORDED,
                                candidate, evidence, nullptr) == LINUX_JOURNAL_OWNER_SERVED;
        *pinnedUuidOut = canReAdmit ? candidate : LinuxGpuUuid{};
    } else {
        const LinuxGpuUuid* stored = journal->owner == LINUX_JOURNAL_OWNER_SERVED &&
            linux_gpu_uuid_valid(&journal->record.targetUuid)
            ? &journal->record.targetUuid : memoryFallback;
        if (markerUuid && (!linux_gpu_uuid_compatible(markerUuid, own) ||
                           !linux_gpu_uuid_compatible(markerUuid, stored))) {
            resp->status = SERVICE_STATUS_ERROR;
            gc_snprintf(resp->message, sizeof(resp->message),
                        "%s refused: fan ownership target UUID contradicts the selected GPU",
                        write == LINUX_JOURNAL_WRITE_RESET ? "Reset" : "Apply");
            return false;
        }
        *pinnedUuidOut = linux_gpu_uuid_retain(own, stored);
    }
    return true;
}

// Unlike clocks and power limits, manual fan control is returned to the driver
// and its boot-bound marker retired on stop, crash handback, or reboot. Strip
// that retired manual fan from a disk journal when no fan marker is committed
// so neither sparse Apply nor owned-control Reset resurrects or claims it.
static void daemon_strip_retired_manual_fan(const LinuxGpuController& ctl, DesiredSettings* desired) {
    if (!desired || ctl.fanOwnershipMarkerCommitted) return;
    if (desired->hasFan && desired->fanMode != FAN_MODE_AUTO) {
        desired->hasFan = 0;
        desired->fanAuto = 1;
        desired->fanMode = FAN_MODE_AUTO;
        desired->fanPercent = 0;
        memset(&desired->fanCurve, 0, sizeof(desired->fanCurve));
    }
}

// Builds the ownership-release plan enforced by both full Reset and limited
// owned-control Reset:
// - requiredOwnedDomains covers every non-inert control owned by the served
//   journal (minus any retired manual fan without a committed marker), active
//   in-memory intent, or committed fan marker so full Reset never silently
//   discards an unreadable owned power limit or active manual fan.
// - allowOwnedOnlyFallback is true strictly for settled ACTIVE records on the
//   served card (!wasUncertain, no named graphics recovery); verifiedEmptyRelease
//   distinguishes an entirely inert settled record from unfinished recovery.
static LinuxResetOwnershipPlan daemon_reset_ownership_plan(
    LinuxGpuController& ctl, const LinuxJournalPin& journal,
    bool ownsSelected, const DesiredSettings* previous,
    bool wasUncertain, bool forceOwnedOnly, gc_u64 expectedTopologySignature = 0) {
    LinuxResetOwnershipPlan plan = {};
    plan.forceOwnedOnly = forceOwnedOnly;
    plan.expectedTopologySignature = expectedTopologySignature;
    const bool servedJournal = journal.present && journal.owner == LINUX_JOURNAL_OWNER_SERVED;
    const bool settledActive = !wasUncertain && servedJournal &&
        journal.record.state == LINUX_DAEMON_RECORD_ACTIVE &&
        journal.record.graphicsControlSurfaces == 0 &&
        ctl.gpu.graphicsRecovery.covered == 0;
    bool probed = ctl.gpu.health.availableMutationDomains != 0;
    if ((settledActive || ownsSelected || ctl.fanOwnershipMarkerCommitted) &&
        !probed && ctl.gpuReady) {
        LinuxHardwareSnapshot probe = {};
        char probeErr[128] = {};
        probed = linux_backend_capture_snapshot(&ctl.gpu, &probe, probeErr, sizeof(probeErr));
    }
    const bool fanKnownAbsent = gpu_capability_get(&ctl.gpu.capability,
        SERVICE_MUTATION_DOMAIN_FAN) == GPU_DOMAIN_CAP_ABSENT;
    const bool powerKnownAbsent = probed &&
        (ctl.gpu.health.availableMutationDomains & SERVICE_MUTATION_DOMAIN_POWER) == 0;
    gc_u32 owned = 0u;
    if (servedJournal) {
        DesiredSettings journalDesired = journal.record.desired;
        if (!ownsSelected) daemon_strip_retired_manual_fan(ctl, &journalDesired);
        owned |= service_owned_reset_domains(&journalDesired,
            ctl.fanOwnershipMarkerCommitted, fanKnownAbsent, powerKnownAbsent);
    }
    if (ownsSelected && previous) {
        owned |= service_owned_reset_domains(previous,
            ctl.fanOwnershipMarkerCommitted, fanKnownAbsent, powerKnownAbsent);
    }
    if (ctl.fanOwnershipMarkerCommitted) owned |= SERVICE_MUTATION_DOMAIN_FAN;
    gc_u32 memSurfaces = ctl.gpu.memoryControlSurfaces;
    if (servedJournal) {
        memSurfaces |= journal.record.memoryControlSurfaces;
        if (journal.record.desired.hasMemOffset && journal.record.desired.memOffsetPrecise)
            memSurfaces |= graphics_scalar_recovery_bit(journal.record.desired.memOffsetSurface);
    }
    if (ownsSelected && previous && previous->hasMemOffset && previous->memOffsetPrecise)
        memSurfaces |= graphics_scalar_recovery_bit(previous->memOffsetSurface);
    if (memSurfaces != 0u) owned |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
    plan.requiredMemorySurfaces = memSurfaces;
    plan.requiredOwnedDomains = owned;
    plan.allowOwnedOnlyFallback = settledActive;
    plan.verifiedEmptyRelease = settledActive && owned == 0u && !ctl.fanOwnershipMarkerCommitted;
    return plan;
}
