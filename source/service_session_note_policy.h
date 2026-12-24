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

// `markerOutstanding`: a marker exists for the note to explain. Without one
// there is nothing to note, and a suspend costs no write.
static inline ServiceSessionNoteAction service_session_note_action(
    ServiceSessionNote wanted, ServiceSessionNote onDisk, bool markerOutstanding) {
    if (wanted == SERVICE_SESSION_NOTE_NONE || !markerOutstanding)
        return onDisk == SERVICE_SESSION_NOTE_NONE ? SERVICE_SESSION_NOTE_KEEP
                                                   : SERVICE_SESSION_NOTE_REMOVE;
    return wanted == onDisk ? SERVICE_SESSION_NOTE_KEEP : SERVICE_SESSION_NOTE_STORE;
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

#endif  // GREEN_CURVE_SERVICE_SESSION_NOTE_POLICY_H
