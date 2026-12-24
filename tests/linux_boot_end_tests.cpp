// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Linux cross-boot pause (linux_boot_end_policy.h) and its daemon hooks
// (linux_boot_end_runtime.h), assertion codes 15040-15079.
//
// The per-boot crash-loop guard reset its attempt counter at every new
// boot_id, so a setting that ended a boot soon after the start-time replay was
// applied again at every boot.  15040-15051 pin the record and the start
// decision, 15052-15057 the transitions, 15058-15061 whole boot sequences over
// a pure in-memory disk (a normal reboot must never pause), 15062-15064 the
// lockout and the notice clients already show, and 15065-15079 the production
// hooks over fixture I/O.

#include <initializer_list>
#include <stdio.h>
#include <string.h>

#include "app_shared.h"
#include "fan_curve.h"
#include "auto_apply_failure_notice_policy.h"
#include "linux_backend.h"
#include "linux_boot_end_policy.h"
#include "linux_daemon_state.h"
#include "linux_gpu_controller.h"

namespace {

LinuxBootEndRecord make_record(const char* bootId, gc_u32 state) {
    LinuxBootEndRecord record = {};
    linux_boot_end_record_initialize(&record, bootId, state);
    return record;
}

LinuxBootEndStartPlan plan_for(const LinuxBootEndRecord& record, const char* current) {
    return linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_VALID, &record, current);
}

// One daemon process over a pure "disk": start, optional writes, optional
// orderly stop.  Returns the start plan this process saw.
struct PureDisk {
    bool present;
    LinuxBootEndRecord record;
};

LinuxBootEndStartPlan pure_start(PureDisk* disk, LinuxBootEndTracker* tracker,
                                 const char* boot) {
    linux_boot_end_tracker_begin(tracker, boot);
    const LinuxBootEndStartPlan plan = linux_boot_end_start_plan(
        disk->present ? LINUX_BOOT_END_LOAD_VALID : LINUX_BOOT_END_LOAD_ABSENT,
        &disk->record, tracker->currentBootId);
    tracker->state = plan.adoptedState;
    if (plan.pauseAutoRestore) {
        LinuxBootEndRecord released = {};
        if (linux_boot_end_plan_release(tracker, &released)) {
            disk->present = true;
            disk->record = released;
            linux_boot_end_note_stored(tracker, &released);
        }
    }
    return plan;
}

void pure_store(PureDisk* disk, LinuxBootEndTracker* tracker,
                bool (*planner)(const LinuxBootEndTracker*, LinuxBootEndRecord*)) {
    LinuxBootEndRecord record = {};
    if (!planner(tracker, &record)) return;
    disk->present = true;
    disk->record = record;
    linux_boot_end_note_stored(tracker, &record);
}

int run_pure() {
    // --- the record --------------------------------------------------------
    LinuxBootEndRecord record = make_record("boot-a", LINUX_BOOT_END_APPLIED);
    if (!linux_boot_end_record_valid(&record) || strcmp(record.bootId, "boot-a") ||
        record.size != sizeof(record)) return 15040;
    {
        LinuxBootEndRecord damaged = record;
        damaged.bootId[1] ^= 1;
        if (linux_boot_end_record_valid(&damaged)) return 15041;
        // In memory only: a stored record always names a real state.
        for (gc_u32 state : {(gc_u32)LINUX_BOOT_END_NONE, (gc_u32)LINUX_BOOT_END_STATE_MAX + 1}) {
            LinuxBootEndRecord wrong = make_record("boot-a", state);
            if (linux_boot_end_record_valid(&wrong)) return 15042;
        }
        LinuxBootEndRecord version = record;
        version.version = LINUX_BOOT_END_VERSION + 1;
        version.checksum = linux_boot_end_record_checksum(&version);
        LinuxBootEndRecord magic = record;
        magic.magic ^= 1;
        magic.checksum = linux_boot_end_record_checksum(&magic);
        if (linux_boot_end_record_valid(&version) || linux_boot_end_record_valid(&magic) ||
            linux_boot_end_record_valid(nullptr)) return 15043;
        LinuxBootEndRecord unterminated = record;
        memset(unterminated.bootId, 'x', sizeof(unterminated.bootId));
        unterminated.checksum = linux_boot_end_record_checksum(&unterminated);
        if (linux_boot_end_record_valid(&unterminated)) return 15044;
        char longId[80] = {};
        memset(longId, 'b', sizeof(longId) - 1);
        LinuxBootEndRecord truncated = make_record(longId, LINUX_BOOT_END_STOPPED);
        if (!linux_boot_end_record_valid(&truncated) ||
            strlen(truncated.bootId) != LINUX_BOOT_ID_MAX - 1) return 15045;
    }

    // --- the start decision ------------------------------------------------
    LinuxBootEndStartPlan plan = linux_boot_end_start_plan(
        LINUX_BOOT_END_LOAD_ABSENT, nullptr, "boot-b");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_NO_RECORD || plan.pauseAutoRestore ||
        plan.adoptedState != LINUX_BOOT_END_NONE) return 15046;
    // Fails closed: a record that exists but cannot be trusted pauses.
    plan = linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_UNREADABLE, nullptr, "boot-b");
    LinuxBootEndRecord bad = record;
    bad.checksum ^= 1;
    LinuxBootEndStartPlan badPlan = plan_for(bad, "boot-b");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE || !plan.pauseAutoRestore ||
        badPlan.verdict != LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE ||
        !badPlan.pauseAutoRestore) return 15047;
    // A restart inside the boot is the per-boot guard's case; the record's
    // state is adopted so the next write or stop knows what is on disk.
    plan = plan_for(record, "boot-a");
    LinuxBootEndStartPlan stoppedSame = plan_for(make_record("boot-a", LINUX_BOOT_END_STOPPED), "boot-a");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_SAME_BOOT || plan.pauseAutoRestore ||
        plan.adoptedState != LINUX_BOOT_END_APPLIED ||
        stoppedSame.adoptedState != LINUX_BOOT_END_STOPPED || stoppedSame.pauseAutoRestore)
        return 15048;
    // The pause: another boot ended with settings applied.
    plan = plan_for(record, "boot-b");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED ||
        !plan.pauseAutoRestore || plan.adoptedState != LINUX_BOOT_END_NONE) return 15049;
    // A boot whose daemon stopped in order, or held nothing, never pauses.
    for (gc_u32 state : {(gc_u32)LINUX_BOOT_END_STOPPED, (gc_u32)LINUX_BOOT_END_RELEASED}) {
        plan = plan_for(make_record("boot-a", state), "boot-b");
        if (plan.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN ||
            plan.pauseAutoRestore || plan.adoptedState != LINUX_BOOT_END_NONE) return 15050;
    }
    // An unknown boot id never proves "same boot"; with settings applied that
    // pauses, without them it does not.  A prefix is not the same boot.
    plan = plan_for(make_record("", LINUX_BOOT_END_APPLIED), "boot-b");
    LinuxBootEndStartPlan unknownCurrent = plan_for(record, "");
    LinuxBootEndStartPlan nullCurrent = plan_for(record, nullptr);
    LinuxBootEndStartPlan bothUnknownClean = plan_for(make_record("", LINUX_BOOT_END_STOPPED), "");
    LinuxBootEndStartPlan prefix = plan_for(record, "boot-a2");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED || !plan.pauseAutoRestore ||
        unknownCurrent.verdict != LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED ||
        !unknownCurrent.pauseAutoRestore || !nullCurrent.pauseAutoRestore ||
        bothUnknownClean.pauseAutoRestore ||
        bothUnknownClean.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN ||
        prefix.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED) return 15051;

    // --- transitions -------------------------------------------------------
    LinuxBootEndTracker tracker = {};
    linux_boot_end_tracker_begin(&tracker, "boot-b");
    LinuxBootEndRecord out = {};
    if (!linux_boot_end_plan_write(&tracker, &out) || out.state != LINUX_BOOT_END_APPLIED ||
        strcmp(out.bootId, "boot-b") || !linux_boot_end_record_valid(&out)) return 15052;
    linux_boot_end_note_stored(&tracker, &out);
    // Once per boot and process, not per write.
    if (linux_boot_end_plan_write(&tracker, &out)) return 15053;
    if (!linux_boot_end_plan_clean_stop(&tracker, &out) || out.state != LINUX_BOOT_END_STOPPED ||
        strcmp(out.bootId, "boot-b")) return 15054;
    linux_boot_end_note_stored(&tracker, &out);
    if (linux_boot_end_plan_clean_stop(&tracker, &out)) return 15055;
    // A same-boot restart that writes again re-arms the record.
    if (!linux_boot_end_plan_write(&tracker, &out)) return 15056;
    // A record of another boot (tracker NONE) is never marked clean; a release
    // replaces anything but its own state.
    LinuxBootEndTracker other = {};
    linux_boot_end_tracker_begin(&other, "boot-c");
    LinuxBootEndRecord released = {};
    if (linux_boot_end_plan_clean_stop(&other, &out) ||
        !linux_boot_end_plan_release(&other, &released) ||
        released.state != LINUX_BOOT_END_RELEASED || strcmp(released.bootId, "boot-c")) return 15057;
    linux_boot_end_note_stored(&other, &released);
    if (linux_boot_end_plan_release(&other, &out) ||
        linux_boot_end_plan_write(nullptr, &out) || linux_boot_end_plan_clean_stop(&other, nullptr))
        return 15057;

    // --- whole boots -------------------------------------------------------
    {
        // A normal reboot: write, orderly stop, next boot.  Never pauses.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        if (pure_start(&disk, &t, "boot-1").pauseAutoRestore) return 15058;
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_store(&disk, &t, linux_boot_end_plan_clean_stop);
        // `systemctl restart` in the same boot, then a normal reboot.
        if (pure_start(&disk, &t, "boot-1").pauseAutoRestore) return 15058;
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_store(&disk, &t, linux_boot_end_plan_clean_stop);
        if (pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15058;
        // A boot that wrote nothing stops in order and the next one is quiet.
        pure_store(&disk, &t, linux_boot_end_plan_clean_stop);
        if (pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15058;
    }
    {
        // The loop this exists for: the boot ends with settings applied.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        // ... a daemon crash and same-boot restart is not a pause ...
        LinuxBootEndStartPlan restart = pure_start(&disk, &t, "boot-1");
        if (restart.pauseAutoRestore || t.state != LINUX_BOOT_END_APPLIED) return 15059;
        // ... the panic is.  Once: the pause consumes the record.
        if (!pure_start(&disk, &t, "boot-2").pauseAutoRestore ||
            disk.record.state != LINUX_BOOT_END_RELEASED ||
            strcmp(disk.record.bootId, "boot-2")) return 15059;
        pure_store(&disk, &t, linux_boot_end_plan_clean_stop);
        if (pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15059;
    }
    {
        // A Reset before the boot ended: nothing was applied, so no pause.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_store(&disk, &t, linux_boot_end_plan_release);
        if (pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15060;
        // An Apply after the Reset applies again.
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (!pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15060;
    }
    {
        // A restart in the boot after an orderly stop that then writes and
        // dies with the machine still pauses the next boot.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_store(&disk, &t, linux_boot_end_plan_clean_stop);
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (!pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15061;
    }

    // --- the lockout and its notice ------------------------------------------
    if (linux_boot_end_pause_lockout_reason() !=
        (gc_u32)SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED)
        return 15062;
    LinuxAutoRestoreGuard guard = {};
    linux_auto_restore_note_lockout(&guard, linux_boot_end_pause_lockout_reason());
    if (linux_auto_restore_decide(&guard, LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST, false, 0) !=
            LINUX_AUTO_RESTORE_DENY_LOCKED_OUT ||
        linux_auto_restore_decide(&guard, LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, false, 0) !=
            LINUX_AUTO_RESTORE_DENY_LOCKED_OUT ||
        linux_auto_restore_published_lockout_reason(&guard, false) !=
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED) return 15063;
    // The TUI announces the edge into it with the neutral notice (no failure
    // record: nothing failed), and --status prints a name that is true of it.
    char status[256] = {}, title[64] = {}, body[256] = {};
    const ServiceAutoApplyFailure none = {};
    if (gc_auto_restore_notice_for_transition(SERVICE_AUTO_RESTORE_LOCKOUT_NONE,
            linux_auto_restore_published_lockout_reason(&guard, false)) !=
            GC_AUTO_RESTORE_NOTICE_AUTO_APPLY_FAILED ||
        !gc_auto_apply_failure_compose(&none, status, sizeof(status), title, sizeof(title),
                                       body, sizeof(body)) ||
        !strstr(status, "paused for safety") || strstr(status, "failed") ||
        strstr(linux_auto_restore_lockout_reason_name(linux_boot_end_pause_lockout_reason()),
               "failed at the hardware") ||
        !strstr(linux_auto_restore_lockout_reason_name(linux_boot_end_pause_lockout_reason()),
                "Apply or Reset")) return 15064;
    // Only an explicit Apply or Reset clears it (linux_auto_restore_policy.h).
    if (!linux_auto_restore_note_explicit_success(&guard) || guard.lockedOut) return 15064;
    return 0;
}

} // namespace

// The production hooks over fixture I/O, in the style of
// linux_fan_ownership_tests.cpp.
#define linux_boot_end_record_load fixture_record_load
#define linux_boot_end_record_store fixture_record_store
#define linux_daemon_guard_store fixture_guard_store
namespace linux_boot_end_fixture {
static LinuxGpuController ctl;
static LinuxBootEndRecord disk;
static int diskLoad;  // 0 absent, 1 valid, -1 unreadable
static bool recordStoreFails, guardStoreFails, bootIdKnown;
static int events, recordStores, guardStores, lastRecordEvent, lastGuardEvent;
static char bootId[LINUX_BOOT_ID_MAX];
static LinuxAutoRestoreGuard persistedGuard;
static void dlog(const char*, ...) {}
static bool linux_read_boot_id(char* out, size_t size) {
    if (!bootIdKnown) return false;
    gc_strlcpy(out, size, bootId);
    return true;
}
static int linux_boot_end_record_load(const char*, LinuxBootEndRecord* out, char* err, size_t errSize) {
    if (out) *out = diskLoad == 1 ? disk : LinuxBootEndRecord{};
    if (diskLoad < 0) gc_strlcpy(err, errSize, "fixture: unreadable");
    return diskLoad;
}
static bool linux_boot_end_record_store(const char*, const LinuxBootEndRecord* record,
                                        char* err, size_t errSize) {
    ++events;
    if (recordStoreFails || !linux_boot_end_record_valid(record)) {
        gc_strlcpy(err, errSize, "fixture: disk full");
        return false;
    }
    ++recordStores;
    lastRecordEvent = events;
    disk = *record;
    diskLoad = 1;
    return true;
}
static bool linux_daemon_guard_store(const char*, const LinuxAutoRestoreGuard* guard,
                                     char* err, size_t errSize) {
    ++events;
    if (guardStoreFails) {
        gc_strlcpy(err, errSize, "fixture: guard store failed");
        return false;
    }
    ++guardStores;
    lastGuardEvent = events;
    persistedGuard = *guard;
    return true;
}
#define GC_DAEMON_BOOT_END_FILE "fixture-boot-end"
#define GC_DAEMON_GUARD_FILE "fixture-guard"
#include "linux_boot_end_runtime.h"
#undef GC_DAEMON_BOOT_END_FILE
#undef GC_DAEMON_GUARD_FILE

// A new daemon process in `boot` (empty: boot_id unreadable).  The guard is
// the one the previous process persisted, as load_auto_restore_guard_at_boot
// would read it.
static void start_process(const char* boot) {
    linux_gpu_controller_init(&ctl);
    ctl.autoRestoreGuard = persistedGuard;
    bootIdKnown = boot && boot[0];
    gc_strlcpy(bootId, sizeof(bootId), boot ? boot : "");
    recordStoreFails = guardStoreFails = false;
    events = recordStores = guardStores = lastRecordEvent = lastGuardEvent = 0;
}
static void reset_disk() {
    disk = {};
    diskLoad = 0;
    persistedGuard = {};
}

static int run() {
    char err[256] = {};
    // A normal reboot never pauses.
    reset_disk();
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (guardStores || recordStores || ctl.autoRestoreGuard.lockedOut ||
        ctl.bootEnd.state != LINUX_BOOT_END_NONE) return 15065;
    if (!daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err)) ||
        recordStores != 1 || disk.state != LINUX_BOOT_END_APPLIED || strcmp(disk.bootId, "boot-a"))
        return 15066;
    // The second write in the same process does not touch the disk again.
    if (!daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err)) ||
        recordStores != 1) return 15066;
    daemon_boot_end_note_clean_stop(ctl);
    if (recordStores != 2 || disk.state != LINUX_BOOT_END_STOPPED) return 15067;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (guardStores || recordStores || ctl.autoRestoreGuard.lockedOut) return 15068;

    // The boot ends with settings applied: the next start pauses, persists
    // the lockout BEFORE it consumes the record, and the boot replay is
    // refused by the guard.
    daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err));
    start_process("boot-c");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED ||
        guardStores != 1 || !persistedGuard.lockedOut) return 15069;
    if (recordStores != 1 || lastGuardEvent >= lastRecordEvent ||
        disk.state != LINUX_BOOT_END_RELEASED || strcmp(disk.bootId, "boot-c") ||
        ctl.bootEnd.state != LINUX_BOOT_END_RELEASED) return 15070;
    if (linux_auto_restore_decide(&ctl.autoRestoreGuard,
            LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST, false, 0) !=
        LINUX_AUTO_RESTORE_DENY_LOCKED_OUT) return 15071;
    // No failure record: nothing failed, so clients show the neutral notice.
    if (ctl.autoApplyFailure.trigger != 0 || ctl.autoApplyFailure.detail[0]) return 15071;
    // Consumed once: the orderly stop of this boot writes nothing, and the
    // next boot is not paused again by the same evidence.
    daemon_boot_end_note_clean_stop(ctl);
    if (recordStores != 1) return 15072;
    persistedGuard = {};  // the user pressed Apply in between (explicit success)
    start_process("boot-d");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut || guardStores) return 15072;

    // A lockout that cannot be persisted keeps the evidence: the record is
    // not consumed, the in-memory lockout still holds this run, and the
    // orderly stop does not paper over the other boot's record.
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_APPLIED);
    diskLoad = 1;
    start_process("boot-b");
    guardStoreFails = true;
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || recordStores || disk.state != LINUX_BOOT_END_APPLIED ||
        strcmp(disk.bootId, "boot-a")) return 15073;
    daemon_boot_end_note_clean_stop(ctl);
    if (recordStores || disk.state != LINUX_BOOT_END_APPLIED) return 15073;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || guardStores != 1 || disk.state != LINUX_BOOT_END_RELEASED)
        return 15074;

    // The first cause of an earlier lockout wins.
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_APPLIED);
    diskLoad = 1;
    persistedGuard.lockedOut = 1;
    persistedGuard.lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_UNSTABLE_APPLY;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_UNSTABLE_APPLY)
        return 15075;

    // A pre-write record that cannot be saved refuses the write.
    reset_disk();
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    recordStoreFails = true;
    err[0] = 0;
    if (daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err)) ||
        !strstr(err, "could not be saved") || ctl.bootEnd.state != LINUX_BOOT_END_NONE)
        return 15076;

    // A committed Reset releases; a crash after it does not pause.
    reset_disk();
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err));
    daemon_boot_end_note_release(ctl, "reset committed");
    if (disk.state != LINUX_BOOT_END_RELEASED) return 15077;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut) return 15077;

    // A same-boot restart after a daemon crash is not a pause; the record
    // is adopted, so the next write does not rewrite it.
    reset_disk();
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err));
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut || ctl.bootEnd.state != LINUX_BOOT_END_APPLIED) return 15078;
    daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err));
    if (recordStores) return 15078;

    // Unreadable record, and an unreadable boot_id: both fail closed; a
    // record written without a boot id still closes cleanly.
    reset_disk();
    diskLoad = -1;
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || disk.state != LINUX_BOOT_END_RELEASED) return 15079;
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_APPLIED);
    diskLoad = 1;
    start_process("");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || disk.bootId[0]) return 15079;
    persistedGuard = {};
    start_process("");
    daemon_boot_end_check_at_start(ctl);
    daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err));
    daemon_boot_end_note_clean_stop(ctl);
    if (disk.state != LINUX_BOOT_END_STOPPED || disk.bootId[0]) return 15079;
    start_process("");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut) return 15079;
    return 0;
}
} // namespace linux_boot_end_fixture
#undef linux_boot_end_record_load
#undef linux_boot_end_record_store
#undef linux_daemon_guard_store

int run_linux_boot_end_tests() {
    int result = run_pure();
    if (!result) result = linux_boot_end_fixture::run();
    if (result) fprintf(stderr, "linux boot end: assertion %d failed\n", result);
    return result;
}
