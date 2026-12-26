// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// How the running Windows session was last seen to end in order, kept beside
// the ownership marker (ownership_handback_policy.h).
//
// A marker found in another boot means that boot ended while Green Curve's
// settings were applied. That is not always a crash:
//   * The session was suspended and never resumed. Fast Startup's "Shut down"
//     and hibernation do not stop the service, so the marker stays; when
//     Windows cannot resume that session (new hardware, new firmware, a lost
//     hibernation file) it boots cold with a new boot token.
//   * Windows shut down, and the stop did not retire the marker: it belongs to
//     a crashed instance whose handback was still waiting for the GPU, or
//     Windows ended the service at its shutdown time limit.
// The service notes both before they can happen, bound to the boot token of
// the session. A marker from that boot is then discarded without a pause.
//
// The note says "from here on this session ended in order", so it may not
// outlive that state: it is removed on resume and before the next hardware
// write. A manual service stop leaves none, because Windows keeps running and
// nothing can record how it ends.

#ifndef GREEN_CURVE_SERVICE_SESSION_NOTE_POLICY_H
#define GREEN_CURVE_SERVICE_SESSION_NOTE_POLICY_H

#include <string.h>
#include "gpu_core.h"
#include "service_recovery_policy.h"

#define SERVICE_SESSION_NOTE_MAGIC 0x4E534347u  // "GCSN"
#define SERVICE_SESSION_NOTE_VERSION 1u

enum ServiceSessionNote : gc_u32 {
    SERVICE_SESSION_NOTE_NONE = 0,
    SERVICE_SESSION_NOTE_SUSPENDED = 1,
    SERVICE_SESSION_NOTE_SHUTTING_DOWN = 2,
};

struct ServiceSessionNoteRecord {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 note;
    ServiceBootIdentity bootIdentity;
};
static_assert(sizeof(ServiceSessionNoteRecord) == 32, "session note layout changed");

static inline void service_session_note_initialize(ServiceSessionNoteRecord* record,
    ServiceSessionNote note, const ServiceBootIdentity& boot) {
    memset(record, 0, sizeof(*record));
    record->magic = SERVICE_SESSION_NOTE_MAGIC;
    record->version = SERVICE_SESSION_NOTE_VERSION;
    record->size = (gc_u32)sizeof(*record);
    record->note = (gc_u32)note;
    record->bootIdentity = boot;
}

static inline bool service_session_note_decode(const void* bytes, size_t size,
                                               ServiceSessionNoteRecord* out) {
    if (!bytes || !out || size != sizeof(*out)) return false;
    ServiceSessionNoteRecord record;
    memcpy(&record, bytes, sizeof(record));
    if (record.magic != SERVICE_SESSION_NOTE_MAGIC ||
        record.version != SERVICE_SESSION_NOTE_VERSION || record.size != sizeof(record) ||
        (record.note != SERVICE_SESSION_NOTE_SUSPENDED &&
         record.note != SERVICE_SESSION_NOTE_SHUTTING_DOWN) ||
        !service_boot_identity_valid(record.bootIdentity)) return false;
    *out = record;
    return true;
}

// A shutdown outranks a suspend: it is the later statement about the session.
static inline ServiceSessionNote service_session_note_wanted(bool suspended, bool shuttingDown) {
    if (shuttingDown) return SERVICE_SESSION_NOTE_SHUTTING_DOWN;
    return suspended ? SERVICE_SESSION_NOTE_SUSPENDED : SERVICE_SESSION_NOTE_NONE;
}

enum ServiceSessionNoteAction {
    SERVICE_SESSION_NOTE_KEEP = 0,
    SERVICE_SESSION_NOTE_STORE,
    SERVICE_SESSION_NOTE_REMOVE,
};

enum ServiceSessionNoteDiskState : gc_u32 {
    SERVICE_SESSION_NOTE_DISK_ABSENT = 0,
    SERVICE_SESSION_NOTE_DISK_CURRENT_SUSPENDED = 1,
    SERVICE_SESSION_NOTE_DISK_CURRENT_SHUTTING_DOWN = 2,
    // File exists (or open failed with a non-NOT_FOUND error) and is unreadable,
    // corrupt, or bound to a different boot than the current boot.
    SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN = 3,
};

static inline ServiceSessionNoteDiskState service_session_note_disk_state_for_current(
    ServiceSessionNote note) {
    if (note == SERVICE_SESSION_NOTE_SUSPENDED)
        return SERVICE_SESSION_NOTE_DISK_CURRENT_SUSPENDED;
    if (note == SERVICE_SESSION_NOTE_SHUTTING_DOWN)
        return SERVICE_SESSION_NOTE_DISK_CURRENT_SHUTTING_DOWN;
    return SERVICE_SESSION_NOTE_DISK_ABSENT;
}

// Classify the file found at startup relative to the CURRENT boot so that a
// corrupt, unreadable, or previous-boot note is never mistaken for a valid
// current-boot note (which would skip overwriting it on a new suspend or skip
// deleting it when no note is wanted).
static inline ServiceSessionNoteDiskState service_session_note_disk_state_from_startup(
    bool filePresent, bool recordValid, const ServiceSessionNoteRecord& record,
    bool currentBootKnown, const ServiceBootIdentity& currentBoot) {
    if (!filePresent) return SERVICE_SESSION_NOTE_DISK_ABSENT;
    if (!recordValid || !currentBootKnown || !service_boot_identity_valid(currentBoot) ||
        !service_boot_identity_equal(record.bootIdentity, currentBoot))
        return SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN;
    return service_session_note_disk_state_for_current((ServiceSessionNote)record.note);
}

// `markerOutstanding`: a marker exists for the note to explain. Without one
// there is nothing to note, and a suspend costs no write.
static inline ServiceSessionNoteAction service_session_note_action_for_disk(
    ServiceSessionNote wanted, ServiceSessionNoteDiskState disk, bool markerOutstanding) {
    if (wanted == SERVICE_SESSION_NOTE_NONE || !markerOutstanding)
        return disk == SERVICE_SESSION_NOTE_DISK_ABSENT ? SERVICE_SESSION_NOTE_KEEP
                                                        : SERVICE_SESSION_NOTE_REMOVE;
    return disk == service_session_note_disk_state_for_current(wanted)
        ? SERVICE_SESSION_NOTE_KEEP : SERVICE_SESSION_NOTE_STORE;
}

static inline ServiceSessionNoteAction service_session_note_action(
    ServiceSessionNote wanted, ServiceSessionNote onDisk, bool markerOutstanding) {
    return service_session_note_action_for_disk(
        wanted, service_session_note_disk_state_for_current(onDisk), markerOutstanding);
}

// What a stored note says about the boot a marker belongs to. A note from any
// other boot, or an unreadable one, says nothing.
static inline ServiceSessionNote service_session_note_for_boot(bool recordValid,
    const ServiceSessionNoteRecord& record, const ServiceBootIdentity& markerBoot) {
    if (!recordValid || !service_boot_identity_valid(markerBoot) ||
        !service_boot_identity_equal(record.bootIdentity, markerBoot))
        return SERVICE_SESSION_NOTE_NONE;
    return (ServiceSessionNote)record.note;
}

static inline const char* service_session_note_name(ServiceSessionNote note) {
    switch (note) {
        case SERVICE_SESSION_NOTE_NONE: return "none";
        case SERVICE_SESSION_NOTE_SUSPENDED: return "suspended";
        case SERVICE_SESSION_NOTE_SHUTTING_DOWN: return "shutting-down";
    }
    return "unknown";
}

static inline const char* service_session_note_disk_state_name(
    ServiceSessionNoteDiskState state) {
    switch (state) {
        case SERVICE_SESSION_NOTE_DISK_ABSENT: return "none";
        case SERVICE_SESSION_NOTE_DISK_CURRENT_SUSPENDED: return "suspended";
        case SERVICE_SESSION_NOTE_DISK_CURRENT_SHUTTING_DOWN: return "shutting-down";
        case SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN: return "unknown-or-foreign";
    }
    return "unknown";
}

#endif  // GREEN_CURVE_SERVICE_SESSION_NOTE_POLICY_H
