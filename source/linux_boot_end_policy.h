// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_boot_end_policy.h -- whether the previous boot ended while Green
// Curve's settings were applied, and what the daemon start does about it.
//
// The per-boot crash-loop guard (linux_auto_restore_policy.h) stops a replay
// loop inside one boot.  It does nothing across reboots: its attempt counter
// starts again at every new boot_id, so a setting that hangs or panics the
// machine soon after the start-time replay was applied again at every boot,
// and the only way out was a recovery boot.
//
// Windows answers this with its ownership marker, which every graceful stop
// retires because a Windows stop always returns the GPU to stock.  A graceful
// Linux stop deliberately KEEPS the clocks (restore-last), so the daemon's own
// stop proves nothing about the end of the boot: after `systemctl stop` the
// settings stay applied and the boot can still end in a hang.  The record
// therefore tracks the BOOT, and its clean end is written by the boot's own
// orderly shutdown, not by the daemon:
//
//   - before a hardware write that may leave settings applied (an explicit
//     Apply or any automatic restore): "settings applied in boot X";
//   - when greencurve-boot-end.service stops, which systemd does only on the
//     way down (Conflicts=/Before=shutdown.target, after every regular
//     service, the daemon and the desktop included): "boot X shut down in
//     order";
//   - on a committed Reset: "nothing applied in boot X".
//
// At start, an APPLIED record that names another boot means that boot ended
// -- a panic, a hang, a power loss, a forced reset -- while the settings were
// applied.  The start then latches the sticky automatic-restore lockout (only
// an explicit Apply or Reset clears it), so the settings are not written again
// without the user asking, and consumes the record once the lockout is
// durable.  A normal reboot always passes through the orderly shutdown, so it
// never pauses.
//
// What cannot be told apart: a panic in the last moments of a shutdown, after
// greencurve-boot-end.service recorded the orderly end (filesystems
// unmounting, the final kill, the reboot call itself).  No process can record
// anything later while /var is still writable.  The next boot starts from a
// GPU the reboot reset, and if the replayed settings end that boot too, its
// record still says APPLIED.
//
// A build without this record can run in between: a rolled-back update or a
// package downgrade. It neither ends nor consumes the record, which then still
// names a boot long gone. The restore guard tells: every build writes it, with
// the boot it was written in. A record therefore also keeps the boot the guard
// named when the recording daemon started. If the guard names a third boot at
// the next start, a daemon that does not know the record ran after the recorded
// boot; the record is then treated like an absent one
// (linux_boot_end_record_superseded).
//
// Pure and host-neutral, so both hosts' regression harness drives it.  The
// on-disk record lives here too, field by field: it is small, and keeping its
// validator next to the decision that trusts it keeps the two in step.  The
// daemon half is linux_boot_end_runtime.h; the root-owned atomic store and the
// shutdown verb are linux_daemon_boot_end_store.cpp.

#ifndef GREEN_CURVE_LINUX_BOOT_END_POLICY_H
#define GREEN_CURVE_LINUX_BOOT_END_POLICY_H

#include <stddef.h>
#include <string.h>
#include "linux_auto_restore_policy.h"

enum {
    LINUX_BOOT_END_MAGIC = 0x45425247u,  // "GRBE"
    LINUX_BOOT_END_VERSION = 2,  // 2 added guardBootId, before any release
};

// The stored state.  NONE is in memory only (the tracker has no record for the
// current boot); a stored record always names one of the other three.
enum LinuxBootEndState : gc_u32 {
    LINUX_BOOT_END_NONE = 0,
    // Settings were written in this boot and its orderly shutdown has not been
    // recorded.  Found in another boot, this is the pause signal.  A graceful
    // daemon stop leaves it: the clocks stay applied after one.
    LINUX_BOOT_END_APPLIED = 1,
    // The boot reached its orderly shutdown with settings applied
    // (greencurve-boot-end.service stopping).  Found in this boot, the
    // shutdown unit was stopped while the boot went on, so the settings may
    // still be applied: the next daemon start arms the record again.
    LINUX_BOOT_END_SHUTDOWN = 2,
    // Nothing of Green Curve's is applied in this boot: a Reset committed, or
    // this start consumed the previous boot's record after pausing.
    LINUX_BOOT_END_RELEASED = 3,
    LINUX_BOOT_END_STATE_MAX = LINUX_BOOT_END_RELEASED,
};

// Persisted byte for byte (no pointers, no padding: 4 x u32, 2 x 40 chars, u32).
struct LinuxBootEndRecord {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 state;
    // /proc/sys/kernel/random/boot_id, or empty when it was unreadable.
    char bootId[LINUX_BOOT_ID_MAX];
    // The boot the restore guard on disk named when the recording daemon
    // started, or empty (no guard, or an unreadable one).
    char guardBootId[LINUX_BOOT_ID_MAX];
    gc_u32 checksum;
};

// In memory, one per daemon process (LinuxGpuController::bootEnd).
struct LinuxBootEndTracker {
    // This process's boot; empty when the kernel's boot_id was unreadable.
    char currentBootId[LINUX_BOOT_ID_MAX];
    // The boot the restore guard named before this start adopted it; goes into
    // every record this process stores.
    char guardBootId[LINUX_BOOT_ID_MAX];
    // What the record on disk says about THIS boot.  NONE while the record on
    // disk is absent, unreadable, or belongs to another boot.
    gc_u32 state;
};

enum LinuxBootEndLoad : gc_u32 {
    LINUX_BOOT_END_LOAD_ABSENT = 0,
    LINUX_BOOT_END_LOAD_VALID = 1,
    // Present but unusable (or its directory could not be opened).
    LINUX_BOOT_END_LOAD_UNREADABLE = 2,
};

enum LinuxBootEndVerdict : gc_u32 {
    // No record: a first start, or the first start after upgrading to a build
    // that writes one.  Settings an older build may have left applied in
    // this boot are armed (LinuxBootEndStartPlan::armNow).
    LINUX_BOOT_END_VERDICT_NO_RECORD = 0,
    // A daemon restart inside this boot (a crash, `systemctl restart`, an
    // upgrade).  The per-boot guard owns that case.
    LINUX_BOOT_END_VERDICT_SAME_BOOT = 1,
    // Another boot that shut down in order or held nothing.
    LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN = 2,
    // Another boot ended while settings were applied.
    LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED = 3,
    // Settings were applied in a boot this start cannot tell apart from its
    // own (one of the two boot ids is unknown).
    LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED = 4,
    // The record exists but cannot be trusted.
    LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE = 5,
    // No record, but the automatic-restore guard an older build left says a
    // start-time restore ran in another boot and its daemon never stopped in
    // order (linux_boot_end_guard_shows_unclean_boot).  The upgrade's first
    // start after such a boot.
    LINUX_BOOT_END_VERDICT_GUARD_SHOWS_UNCLEAN_BOOT = 6,
    // An APPLIED record of another boot, but a build that does not know the
    // record ran in a boot since.  Judged like an absent record.
    LINUX_BOOT_END_VERDICT_RECORD_SUPERSEDED = 7,
};

// What the start knows besides the record, for the case the record cannot
// answer: it is absent (the first start of a build that writes it) or
// superseded.
struct LinuxBootEndHistory {
    // The daemon's active-settings record exists, or its presence cannot be
    // established: settings were committed and not Reset since.
    bool activeSettingsRecorded;
    // linux_boot_end_guard_shows_unclean_boot() of the guard as loaded, before
    // the start adopted it for this boot.
    bool guardShowsUncleanBoot;
    // The boot the guard names, as loaded; null or empty when it names none.
    const char* guardBootId;
};

struct LinuxBootEndStartPlan {
    LinuxBootEndVerdict verdict;
    // Latch the sticky lockout before anything can write.
    bool pauseAutoRestore;
    // LinuxBootEndTracker::state for this process before its first write.
    gc_u32 adoptedState;
    // Store APPLIED for this boot now, before anything else can write: the
    // settings a graceful stop kept (or an older build applied) may still be
    // on the hardware, and nothing else would record them.
    bool armNow;
};

// What greencurve-boot-end.service's stop found (linux_boot_end_plan_shutdown
// and the shutdown verb).  Only RECORDED writes.
enum LinuxBootEndShutdownOutcome : gc_u32 {
    // This boot's APPLIED record became SHUTDOWN.
    LINUX_BOOT_END_SHUTDOWN_RECORDED = 0,
    // Nothing of Green Curve's is applied in this boot (no record, a Reset,
    // or the end is already recorded).
    LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED = 1,
    // The record names another boot, or a boot either side cannot identify:
    // it is evidence for the next start and stays as it is.
    LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT = 2,
    // The record cannot be trusted; the next start pauses on it.
    LINUX_BOOT_END_SHUTDOWN_UNREADABLE = 3,
    // A daemon still holds its instance lock, so this is not the end of the
    // boot (the unit was stopped by hand while the daemon ran, or a daemon
    // survived its own stop).  The record keeps saying APPLIED.
    LINUX_BOOT_END_SHUTDOWN_DAEMON_RUNNING = 4,
    // The lock, the boot id or the store failed; the record is unchanged.
    LINUX_BOOT_END_SHUTDOWN_FAILED = 5,
};

// The lockout a pause latches.  The same reason the Windows service latches
// for the same event (ownership_handback_other_boot_pauses_auto_restore):
// the wire has no dedicated value, and without a recorded cause every client
// shows its neutral "paused for safety, press Apply" notice, which is exactly
// true here.  No ServiceAutoApplyFailure is recorded, because no automatic
// write failed.
static inline gc_u32 linux_boot_end_pause_lockout_reason(void) {
    return SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED;
}

static inline const char* linux_boot_end_state_name(gc_u32 state) {
    switch (state) {
        case LINUX_BOOT_END_NONE:     return "none";
        case LINUX_BOOT_END_APPLIED:  return "applied";
        case LINUX_BOOT_END_SHUTDOWN: return "orderly-shutdown";
        case LINUX_BOOT_END_RELEASED: return "released";
        default:                      return "invalid";
    }
}

static inline const char* linux_boot_end_verdict_name(LinuxBootEndVerdict verdict) {
    switch (verdict) {
        case LINUX_BOOT_END_VERDICT_NO_RECORD:            return "no-record";
        case LINUX_BOOT_END_VERDICT_SAME_BOOT:            return "same-boot";
        case LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN:  return "previous-boot-ended-cleanly";
        case LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED:
            return "previous-boot-ended-with-settings-applied";
        case LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED:
            return "settings-applied-in-an-unidentified-boot";
        case LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE:    return "record-unreadable";
        case LINUX_BOOT_END_VERDICT_GUARD_SHOWS_UNCLEAN_BOOT:
            return "no-record-but-guard-shows-an-unclean-boot";
        case LINUX_BOOT_END_VERDICT_RECORD_SUPERSEDED:
            return "record-superseded-by-an-older-build";
        default:                                          return "unknown";
    }
}

static inline const char* linux_boot_end_shutdown_outcome_name(LinuxBootEndShutdownOutcome outcome) {
    switch (outcome) {
        case LINUX_BOOT_END_SHUTDOWN_RECORDED:        return "recorded";
        case LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED: return "nothing-applied";
        case LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT:      return "record-of-another-boot-kept";
        case LINUX_BOOT_END_SHUTDOWN_UNREADABLE:      return "record-unreadable";
        case LINUX_BOOT_END_SHUTDOWN_DAEMON_RUNNING:  return "daemon-still-running";
        case LINUX_BOOT_END_SHUTDOWN_FAILED:          return "failed";
        default:                                      return "unknown";
    }
}

static inline gc_u32 linux_boot_end_record_checksum(const LinuxBootEndRecord* record) {
    if (!record) return 0;
    const unsigned char* bytes = (const unsigned char*)record;
    gc_u32 hash = 2166136261u;
    for (size_t i = 0; i < offsetof(LinuxBootEndRecord, checksum); ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static inline bool linux_boot_end_id_terminated(const char* id) {
    return id && memchr(id, '\0', LINUX_BOOT_ID_MAX) != nullptr;
}

static inline void linux_boot_end_copy_id(char (&out)[LINUX_BOOT_ID_MAX], const char* id) {
    memset(out, 0, sizeof(out));
    if (id) memcpy(out, id, strnlen(id, sizeof(out) - 1));
}

// `bootId` may be null or empty (unknown boot); longer ids are truncated the
// way linux_auto_restore_guard_adopt_boot() truncates them.
static inline void linux_boot_end_record_initialize(LinuxBootEndRecord* record,
                                                    const char* bootId, gc_u32 state,
                                                    const char* guardBootId = nullptr) {
    if (!record) return;
    memset(record, 0, sizeof(*record));
    record->magic = LINUX_BOOT_END_MAGIC;
    record->version = LINUX_BOOT_END_VERSION;
    record->size = (gc_u32)sizeof(*record);
    record->state = state;
    linux_boot_end_copy_id(record->bootId, bootId);
    linux_boot_end_copy_id(record->guardBootId, guardBootId);
    record->checksum = linux_boot_end_record_checksum(record);
}

static inline bool linux_boot_end_record_valid(const LinuxBootEndRecord* record) {
    return record && record->magic == LINUX_BOOT_END_MAGIC &&
           record->version == LINUX_BOOT_END_VERSION &&
           record->size == sizeof(*record) &&
           record->state >= LINUX_BOOT_END_APPLIED &&
           record->state <= LINUX_BOOT_END_STATE_MAX &&
           linux_boot_end_id_terminated(record->bootId) &&
           linux_boot_end_id_terminated(record->guardBootId) &&
           record->checksum == linux_boot_end_record_checksum(record);
}

// Same boot only when BOTH ids are known and equal: an unknown id proves
// nothing, and "same boot" is the answer that withholds the pause.
static inline bool linux_boot_end_same_boot(const char* recorded, const char* current) {
    return recorded && current && recorded[0] && current[0] &&
           linux_boot_end_id_terminated(recorded) &&
           strncmp(recorded, current, LINUX_BOOT_ID_MAX) == 0;
}

static inline void linux_boot_end_tracker_begin(LinuxBootEndTracker* tracker,
                                                const char* currentBootId,
                                                const char* guardBootId = nullptr) {
    if (!tracker) return;
    memset(tracker, 0, sizeof(*tracker));
    linux_boot_end_copy_id(tracker->currentBootId, currentBootId);
    linux_boot_end_copy_id(tracker->guardBootId, guardBootId);
}

// Whether a daemon that does not know the record ran after the recorded boot.
// The guard on disk names the boot it was last written in.  While the
// recording daemon ran it named record->guardBootId or that daemon's own boot;
// any other name was written since.  This build's start consumes an APPLIED
// record of another boot, and until it has, the only guard it stores is the one
// carrying the pause's lockout.  So an older build wrote it, or the pause is
// already durable.  An unknown id proves nothing.
static inline bool linux_boot_end_record_superseded(const LinuxBootEndRecord* record,
                                                    const char* guardBootId) {
    return record && record->state == LINUX_BOOT_END_APPLIED && record->bootId[0] &&
           guardBootId && guardBootId[0] &&
           !linux_boot_end_same_boot(record->bootId, guardBootId) &&
           !linux_boot_end_same_boot(record->guardBootId, guardBootId);
}

// The evidence an older build leaves for the first start of this one.  Its
// guard counts the start-time restores of one boot and clears the count on the
// daemon's orderly stop (linux_auto_restore_note_clean_stop), so a count for
// ANOTHER boot means a replay ran there and its daemon never stopped in order.
// Read before linux_auto_restore_guard_adopt_boot() resets it for this boot.
static inline bool linux_boot_end_guard_shows_unclean_boot(const LinuxAutoRestoreGuard* loaded,
                                                           const char* currentBootId) {
    if (!loaded || loaded->startAttempts == 0) return false;
    if (!currentBootId || !currentBootId[0] || !loaded->bootId[0]) return false;
    return strncmp(loaded->bootId, currentBootId, sizeof(loaded->bootId) - 1) != 0;
}

// The once-per-start decision.  Fails closed: an unreadable record, or an
// APPLIED record whose boot cannot be told apart from this one, pauses.
// Over-pausing costs one Apply; under-pausing replays a setting that may have
// just ended a boot.  `history` may be null (nothing known besides the record).
// A record is superseded only while this start knows its own boot: otherwise
// the record could be this boot's.
static inline LinuxBootEndStartPlan linux_boot_end_start_plan(
    LinuxBootEndLoad load, const LinuxBootEndRecord* record,
    const char* currentBootId, const LinuxBootEndHistory* history) {
    LinuxBootEndStartPlan plan = {};
    plan.verdict = LINUX_BOOT_END_VERDICT_NO_RECORD;
    plan.pauseAutoRestore = false;
    plan.adoptedState = LINUX_BOOT_END_NONE;
    plan.armNow = false;
    const bool superseded = load == LINUX_BOOT_END_LOAD_VALID &&
        linux_boot_end_record_valid(record) && currentBootId && currentBootId[0] &&
        !linux_boot_end_same_boot(record->bootId, currentBootId) &&
        linux_boot_end_record_superseded(record, history ? history->guardBootId : nullptr);
    if (load == LINUX_BOOT_END_LOAD_ABSENT || superseded) {
        if (superseded) plan.verdict = LINUX_BOOT_END_VERDICT_RECORD_SUPERSEDED;
        if (history && history->guardShowsUncleanBoot) {
            plan.verdict = LINUX_BOOT_END_VERDICT_GUARD_SHOWS_UNCLEAN_BOOT;
            plan.pauseAutoRestore = true;
            return plan;
        }
        // Nothing records how this boot's settings got there: an older build
        // may have applied them before this start, and a graceful stop kept
        // them.  Arming costs one fsync; not arming lets this boot end in a
        // hang that nothing pauses on.
        plan.armNow = history && history->activeSettingsRecorded;
        return plan;
    }
    if (load != LINUX_BOOT_END_LOAD_VALID || !linux_boot_end_record_valid(record)) {
        plan.verdict = LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE;
        plan.pauseAutoRestore = true;
        return plan;
    }
    if (linux_boot_end_same_boot(record->bootId, currentBootId)) {
        plan.verdict = LINUX_BOOT_END_VERDICT_SAME_BOOT;
        plan.adoptedState = record->state;
        // The shutdown unit stopped while this boot went on (by hand, or a
        // package removal that was not completed): SHUTDOWN is only ever
        // written over APPLIED, and no Reset followed, so what was applied
        // may still be on the hardware.
        plan.armNow = record->state == LINUX_BOOT_END_SHUTDOWN;
        return plan;
    }
    if (record->state != LINUX_BOOT_END_APPLIED) {
        plan.verdict = LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN;
        return plan;
    }
    const bool bothKnown = record->bootId[0] && currentBootId && currentBootId[0];
    plan.verdict = bothKnown ? LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED
                             : LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED;
    plan.pauseAutoRestore = true;
    return plan;
}

// Whether the settings saved on disk are known to come from an earlier boot, so
// the reboot already returned the GPU to stock and nothing of them is applied.
// Both boots must be known. A RELEASED record of this boot over saved settings is
// a start that consumed an earlier boot's record after pausing (a Reset removes
// the saved settings with it). Every other verdict proves nothing.
static inline bool linux_boot_end_saved_settings_from_earlier_boot(
    const LinuxBootEndStartPlan* plan, const LinuxBootEndRecord* record,
    const char* currentBootId) {
    if (!plan || !record || !record->bootId[0] || !currentBootId || !currentBootId[0])
        return false;
    return plan->verdict == LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN ||
           plan->verdict == LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED ||
           (plan->verdict == LINUX_BOOT_END_VERDICT_SAME_BOOT &&
            plan->adoptedState == LINUX_BOOT_END_RELEASED);
}

// Each planner fills `out` and returns true when the record must be stored;
// false means the record on disk already says it.  The caller updates
// tracker->state only once the store committed (linux_boot_end_note_stored).

// Before a hardware write that may leave settings applied.  Written once per
// boot and process lifetime, not per write: the fsync belongs to the first.
static inline bool linux_boot_end_plan_write(const LinuxBootEndTracker* tracker,
                                             LinuxBootEndRecord* out) {
    if (!tracker || !out) return false;
    if (tracker->state == LINUX_BOOT_END_APPLIED) return false;
    linux_boot_end_record_initialize(out, tracker->currentBootId, LINUX_BOOT_END_APPLIED,
                                     tracker->guardBootId);
    return true;
}

// The arm a start plan asks for (LinuxBootEndStartPlan::armNow).
static inline bool linux_boot_end_plan_arm(const LinuxBootEndTracker* tracker,
                                           const LinuxBootEndStartPlan* plan,
                                           LinuxBootEndRecord* out) {
    if (!plan || !plan->armNow) return false;
    return linux_boot_end_plan_write(tracker, out);
}

// greencurve-boot-end.service stopping: the boot's orderly end.  Separate
// process, no tracker: it judges the record on disk.  Only an APPLIED record
// of THIS boot becomes SHUTDOWN.  An APPLIED record of another boot (a pause
// whose lockout could not be stored left it) is that boot's evidence, and both
// ids must be known: an unknown id never proves "this boot".
static inline LinuxBootEndShutdownOutcome linux_boot_end_plan_shutdown(
    LinuxBootEndLoad load, const LinuxBootEndRecord* record,
    const char* currentBootId, LinuxBootEndRecord* out) {
    if (load == LINUX_BOOT_END_LOAD_ABSENT) return LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED;
    if (load != LINUX_BOOT_END_LOAD_VALID || !linux_boot_end_record_valid(record))
        return LINUX_BOOT_END_SHUTDOWN_UNREADABLE;
    if (!linux_boot_end_same_boot(record->bootId, currentBootId))
        return record->state == LINUX_BOOT_END_APPLIED ? LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT
                                                       : LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED;
    if (record->state != LINUX_BOOT_END_APPLIED) return LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED;
    if (!out) return LINUX_BOOT_END_SHUTDOWN_FAILED;
    linux_boot_end_record_initialize(out, currentBootId, LINUX_BOOT_END_SHUTDOWN,
                                     record->guardBootId);
    return LINUX_BOOT_END_SHUTDOWN_RECORDED;
}

// A committed Reset, or a pause whose lockout is durable.  Also replaces an
// unconsumed record of another boot: the user has acted on this boot's GPU.
static inline bool linux_boot_end_plan_release(const LinuxBootEndTracker* tracker,
                                               LinuxBootEndRecord* out) {
    if (!tracker || !out) return false;
    if (tracker->state == LINUX_BOOT_END_RELEASED) return false;
    linux_boot_end_record_initialize(out, tracker->currentBootId, LINUX_BOOT_END_RELEASED,
                                     tracker->guardBootId);
    return true;
}

static inline void linux_boot_end_note_stored(LinuxBootEndTracker* tracker,
                                              const LinuxBootEndRecord* stored) {
    if (!tracker || !stored) return;
    tracker->state = stored->state;
}

#endif // GREEN_CURVE_LINUX_BOOT_END_POLICY_H
