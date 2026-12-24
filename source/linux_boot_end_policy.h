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
// Linux stop deliberately KEEPS the clocks (restore-last), so the absence of a
// clean-stop signal has to be recorded explicitly.  This record does that:
//
//   - before a hardware write that may leave settings applied (an explicit
//     Apply or any automatic restore): "settings applied in boot X";
//   - on the daemon's orderly stop (SIGTERM/SIGINT reaching the serve loop,
//     which is how `systemctl stop`, a restart and every systemd shutdown or
//     reboot end the unit): "boot X stopped cleanly";
//   - on a committed Reset: "nothing applied in boot X".
//
// At start, an APPLIED record that names another boot means that boot ended
// -- a panic, a hang, a power loss, a forced reset -- while the settings were
// applied.  The start then latches the sticky automatic-restore lockout (only
// an explicit Apply or Reset clears it), so the settings are not written again
// without the user asking, and consumes the record once the lockout is
// durable.  A normal reboot always passes through the orderly stop, so it
// never pauses.
//
// Pure and host-neutral, so both hosts' regression harness drives it.  The
// on-disk record lives here too, field by field: it is small, and keeping its
// validator next to the decision that trusts it keeps the two in step.  The
// daemon half is linux_boot_end_runtime.h; the root-owned atomic store is
// linux_daemon_boot_end_store.cpp.

#ifndef GREEN_CURVE_LINUX_BOOT_END_POLICY_H
#define GREEN_CURVE_LINUX_BOOT_END_POLICY_H

#include <stddef.h>
#include <string.h>
#include "linux_auto_restore_policy.h"

enum {
    LINUX_BOOT_END_MAGIC = 0x45425247u,  // "GRBE"
    LINUX_BOOT_END_VERSION = 1,
};

// The stored state.  NONE is in memory only (the tracker has no record for the
// current boot); a stored record always names one of the other three.
enum LinuxBootEndState : gc_u32 {
    LINUX_BOOT_END_NONE = 0,
    // Settings were written in this boot and no orderly daemon stop has been
    // recorded since.  Found in another boot, this is the pause signal.
    LINUX_BOOT_END_APPLIED = 1,
    // The daemon stopped in order.  The clocks may still be applied (that is
    // what restore-last means), but the boot was free to end normally.
    LINUX_BOOT_END_STOPPED = 2,
    // Nothing of Green Curve's is applied in this boot: a Reset committed, or
    // this start consumed the previous boot's record after pausing.
    LINUX_BOOT_END_RELEASED = 3,
    LINUX_BOOT_END_STATE_MAX = LINUX_BOOT_END_RELEASED,
};

// Persisted byte for byte (no pointers, no padding: 4 x u32, 40 chars, u32).
struct LinuxBootEndRecord {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 state;
    // /proc/sys/kernel/random/boot_id, or empty when it was unreadable.
    char bootId[LINUX_BOOT_ID_MAX];
    gc_u32 checksum;
};

// In memory, one per daemon process (LinuxGpuController::bootEnd).
struct LinuxBootEndTracker {
    // This process's boot; empty when the kernel's boot_id was unreadable.
    char currentBootId[LINUX_BOOT_ID_MAX];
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
    // that writes one.  Nothing is known about the previous boot.
    LINUX_BOOT_END_VERDICT_NO_RECORD = 0,
    // A daemon restart inside this boot (a crash, `systemctl restart`, an
    // upgrade).  The per-boot guard owns that case.
    LINUX_BOOT_END_VERDICT_SAME_BOOT = 1,
    // Another boot whose daemon stopped in order or held nothing.
    LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN = 2,
    // Another boot ended while settings were applied.
    LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED = 3,
    // Settings were applied in a boot this start cannot tell apart from its
    // own (one of the two boot ids is unknown).
    LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED = 4,
    // The record exists but cannot be trusted.
    LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE = 5,
};

struct LinuxBootEndStartPlan {
    LinuxBootEndVerdict verdict;
    // Latch the sticky lockout before anything can write.
    bool pauseAutoRestore;
    // LinuxBootEndTracker::state for this process before its first write.
    gc_u32 adoptedState;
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
        case LINUX_BOOT_END_STOPPED:  return "stopped-cleanly";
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
        default:                                          return "unknown";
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

// `bootId` may be null or empty (unknown boot); longer ids are truncated the
// way linux_auto_restore_guard_adopt_boot() truncates them.
static inline void linux_boot_end_record_initialize(LinuxBootEndRecord* record,
                                                    const char* bootId,
                                                    gc_u32 state) {
    if (!record) return;
    memset(record, 0, sizeof(*record));
    record->magic = LINUX_BOOT_END_MAGIC;
    record->version = LINUX_BOOT_END_VERSION;
    record->size = (gc_u32)sizeof(*record);
    record->state = state;
    if (bootId) {
        size_t length = strnlen(bootId, sizeof(record->bootId) - 1);
        memcpy(record->bootId, bootId, length);
        record->bootId[length] = '\0';
    }
    record->checksum = linux_boot_end_record_checksum(record);
}

static inline bool linux_boot_end_record_valid(const LinuxBootEndRecord* record) {
    return record && record->magic == LINUX_BOOT_END_MAGIC &&
           record->version == LINUX_BOOT_END_VERSION &&
           record->size == sizeof(*record) &&
           record->state >= LINUX_BOOT_END_APPLIED &&
           record->state <= LINUX_BOOT_END_STATE_MAX &&
           linux_boot_end_id_terminated(record->bootId) &&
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
                                                const char* currentBootId) {
    if (!tracker) return;
    memset(tracker, 0, sizeof(*tracker));
    if (currentBootId) {
        size_t length = strnlen(currentBootId, sizeof(tracker->currentBootId) - 1);
        memcpy(tracker->currentBootId, currentBootId, length);
        tracker->currentBootId[length] = '\0';
    }
}

// The once-per-start decision.  Fails closed: an unreadable record, or an
// APPLIED record whose boot cannot be told apart from this one, pauses.
// Over-pausing costs one Apply; under-pausing replays a setting that may have
// just ended a boot.
static inline LinuxBootEndStartPlan linux_boot_end_start_plan(
    LinuxBootEndLoad load, const LinuxBootEndRecord* record,
    const char* currentBootId) {
    LinuxBootEndStartPlan plan = {};
    plan.verdict = LINUX_BOOT_END_VERDICT_NO_RECORD;
    plan.pauseAutoRestore = false;
    plan.adoptedState = LINUX_BOOT_END_NONE;
    if (load == LINUX_BOOT_END_LOAD_ABSENT) return plan;
    if (load != LINUX_BOOT_END_LOAD_VALID || !linux_boot_end_record_valid(record)) {
        plan.verdict = LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE;
        plan.pauseAutoRestore = true;
        return plan;
    }
    if (linux_boot_end_same_boot(record->bootId, currentBootId)) {
        plan.verdict = LINUX_BOOT_END_VERDICT_SAME_BOOT;
        plan.adoptedState = record->state;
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

// Each planner fills `out` and returns true when the record must be stored;
// false means the record on disk already says it.  The caller updates
// tracker->state only once the store committed (linux_boot_end_note_stored).

// Before a hardware write that may leave settings applied.  Written once per
// boot and process lifetime, not per write: the fsync belongs to the first.
static inline bool linux_boot_end_plan_write(const LinuxBootEndTracker* tracker,
                                             LinuxBootEndRecord* out) {
    if (!tracker || !out) return false;
    if (tracker->state == LINUX_BOOT_END_APPLIED) return false;
    linux_boot_end_record_initialize(out, tracker->currentBootId, LINUX_BOOT_END_APPLIED);
    return true;
}

// The orderly stop.  Only a record THIS boot wrote is marked: an APPLIED
// record of another boot that a failed pause left on disk must survive, so
// the next start pauses again instead of reading a clean end into it.
static inline bool linux_boot_end_plan_clean_stop(const LinuxBootEndTracker* tracker,
                                                  LinuxBootEndRecord* out) {
    if (!tracker || !out) return false;
    if (tracker->state != LINUX_BOOT_END_APPLIED) return false;
    linux_boot_end_record_initialize(out, tracker->currentBootId, LINUX_BOOT_END_STOPPED);
    return true;
}

// A committed Reset, or a pause whose lockout is durable.  Also replaces an
// unconsumed record of another boot: the user has acted on this boot's GPU.
static inline bool linux_boot_end_plan_release(const LinuxBootEndTracker* tracker,
                                               LinuxBootEndRecord* out) {
    if (!tracker || !out) return false;
    if (tracker->state == LINUX_BOOT_END_RELEASED) return false;
    linux_boot_end_record_initialize(out, tracker->currentBootId, LINUX_BOOT_END_RELEASED);
    return true;
}

static inline void linux_boot_end_note_stored(LinuxBootEndTracker* tracker,
                                              const LinuxBootEndRecord* stored) {
    if (!tracker || !stored) return;
    tracker->state = stored->state;
}

#endif // GREEN_CURVE_LINUX_BOOT_END_POLICY_H
