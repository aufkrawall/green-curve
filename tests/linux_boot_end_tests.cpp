// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Linux cross-boot pause (linux_boot_end_policy.h) and its daemon hooks
// (linux_boot_end_runtime.h), assertion codes 15040-15079, 15084-15097 and
// 15120-15125.
//
// The per-boot crash-loop guard reset its attempt counter at every new
// boot_id, so a setting that ended a boot soon after the start-time replay was
// applied again at every boot.  A graceful daemon stop keeps the clocks, so the
// record tracks the boot and its orderly end is written by
// greencurve-boot-end.service's stop, never by the daemon.  15040-15051 and
// 15084-15085 pin the record and the start decision, 15052-15057 the
// transitions and the shutdown plan, 15058-15061 and 15086-15090 whole boot
// sequences over a pure in-memory disk (a normal reboot must never pause; a
// manual daemon stop, a mid-boot unit stop and an upgrade's first start must
// not hide a boot that ended with settings applied), 15062-15064 the lockout
// and the notice clients already show, 15065-15079 and 15091-15097 the
// production hooks over fixture I/O, and 15120-15125 a record an older build
// ran past (a rolled-back update, a package downgrade).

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
    return linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_VALID, &record, current, nullptr);
}

LinuxBootEndHistory history_of(bool activeSettings, bool guardUnclean) {
    LinuxBootEndHistory history = {};
    history.activeSettingsRecorded = activeSettings;
    history.guardShowsUncleanBoot = guardUnclean;
    return history;
}

// The daemon processes and the shutdown unit of a machine over a pure "disk".
struct PureDisk {
    bool present;
    LinuxBootEndRecord record;
};

LinuxBootEndLoad pure_load(const PureDisk* disk) {
    return disk->present ? LINUX_BOOT_END_LOAD_VALID : LINUX_BOOT_END_LOAD_ABSENT;
}

void pure_put(PureDisk* disk, LinuxBootEndTracker* tracker, const LinuxBootEndRecord& record) {
    disk->present = true;
    disk->record = record;
    if (tracker) linux_boot_end_note_stored(tracker, &record);
}

// A daemon start, as daemon_boot_end_check_at_start() runs it.
LinuxBootEndStartPlan pure_start(PureDisk* disk, LinuxBootEndTracker* tracker,
                                 const char* boot, const LinuxBootEndHistory* history = nullptr) {
    linux_boot_end_tracker_begin(tracker, boot);
    const LinuxBootEndStartPlan plan = linux_boot_end_start_plan(
        pure_load(disk), &disk->record, tracker->currentBootId, history);
    tracker->state = plan.adoptedState;
    LinuxBootEndRecord record = {};
    if (linux_boot_end_plan_arm(tracker, &plan, &record)) pure_put(disk, tracker, record);
    if (plan.pauseAutoRestore && linux_boot_end_plan_release(tracker, &record))
        pure_put(disk, tracker, record);
    return plan;
}

void pure_store(PureDisk* disk, LinuxBootEndTracker* tracker,
                bool (*planner)(const LinuxBootEndTracker*, LinuxBootEndRecord*)) {
    LinuxBootEndRecord record = {};
    if (planner(tracker, &record)) pure_put(disk, tracker, record);
}

// greencurve-boot-end.service stopping at the end of `boot`.  Separate process:
// it sees the disk only, never a daemon's tracker.
LinuxBootEndShutdownOutcome pure_shutdown(PureDisk* disk, const char* boot) {
    LinuxBootEndRecord record = {};
    const LinuxBootEndShutdownOutcome outcome = linux_boot_end_plan_shutdown(
        pure_load(disk), &disk->record, boot, &record);
    if (outcome == LINUX_BOOT_END_SHUTDOWN_RECORDED) pure_put(disk, nullptr, record);
    return outcome;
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
        LinuxBootEndRecord truncated = make_record(longId, LINUX_BOOT_END_SHUTDOWN);
        if (!linux_boot_end_record_valid(&truncated) ||
            strlen(truncated.bootId) != LINUX_BOOT_ID_MAX - 1) return 15045;
    }

    // --- the start decision ------------------------------------------------
    LinuxBootEndStartPlan plan = linux_boot_end_start_plan(
        LINUX_BOOT_END_LOAD_ABSENT, nullptr, "boot-b", nullptr);
    if (plan.verdict != LINUX_BOOT_END_VERDICT_NO_RECORD || plan.pauseAutoRestore ||
        plan.armNow || plan.adoptedState != LINUX_BOOT_END_NONE) return 15046;
    {
        // No record: settings an older build applied are armed; an older
        // build's guard showing an unclean boot pauses, and wins over arming.
        const LinuxBootEndHistory active = history_of(true, false);
        const LinuxBootEndHistory unclean = history_of(true, true);
        const LinuxBootEndHistory nothing = history_of(false, false);
        LinuxBootEndStartPlan armed = linux_boot_end_start_plan(
            LINUX_BOOT_END_LOAD_ABSENT, nullptr, "boot-b", &active);
        LinuxBootEndStartPlan paused = linux_boot_end_start_plan(
            LINUX_BOOT_END_LOAD_ABSENT, nullptr, "boot-b", &unclean);
        LinuxBootEndStartPlan quiet = linux_boot_end_start_plan(
            LINUX_BOOT_END_LOAD_ABSENT, nullptr, "boot-b", &nothing);
        if (armed.verdict != LINUX_BOOT_END_VERDICT_NO_RECORD || !armed.armNow ||
            armed.pauseAutoRestore ||
            paused.verdict != LINUX_BOOT_END_VERDICT_GUARD_SHOWS_UNCLEAN_BOOT ||
            !paused.pauseAutoRestore || paused.armNow ||
            quiet.armNow || quiet.pauseAutoRestore) return 15046;
        // History answers only for an absent record: a record that exists is
        // judged on its own, whatever the guard or the active record say.
        LinuxBootEndStartPlan recorded = linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_VALID,
            &record, "boot-a", &unclean);
        const LinuxBootEndRecord shutdownRecord = make_record("boot-a", LINUX_BOOT_END_SHUTDOWN);
        LinuxBootEndStartPlan clean = linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_VALID,
            &shutdownRecord, "boot-b", &unclean);
        if (recorded.pauseAutoRestore || recorded.armNow || clean.pauseAutoRestore ||
            clean.armNow) return 15046;
    }
    // Fails closed: a record that exists but cannot be trusted pauses.
    plan = linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_UNREADABLE, nullptr, "boot-b", nullptr);
    LinuxBootEndRecord bad = record;
    bad.checksum ^= 1;
    LinuxBootEndStartPlan badPlan = plan_for(bad, "boot-b");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE || !plan.pauseAutoRestore ||
        badPlan.verdict != LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE ||
        !badPlan.pauseAutoRestore || plan.armNow || badPlan.armNow) return 15047;
    // A restart inside the boot is the per-boot guard's case; the record's
    // state is adopted so the next write knows what is on disk.  A SHUTDOWN of
    // this very boot means the unit stopped while the boot went on: re-armed.
    plan = plan_for(record, "boot-a");
    LinuxBootEndStartPlan shutdownSame = plan_for(make_record("boot-a", LINUX_BOOT_END_SHUTDOWN), "boot-a");
    LinuxBootEndStartPlan releasedSame = plan_for(make_record("boot-a", LINUX_BOOT_END_RELEASED), "boot-a");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_SAME_BOOT || plan.pauseAutoRestore ||
        plan.adoptedState != LINUX_BOOT_END_APPLIED || plan.armNow ||
        shutdownSame.adoptedState != LINUX_BOOT_END_SHUTDOWN || shutdownSame.pauseAutoRestore ||
        !shutdownSame.armNow || releasedSame.armNow || releasedSame.pauseAutoRestore)
        return 15048;
    // The pause: another boot ended with settings applied.
    plan = plan_for(record, "boot-b");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED ||
        !plan.pauseAutoRestore || plan.adoptedState != LINUX_BOOT_END_NONE || plan.armNow)
        return 15049;
    // A boot that shut down in order, or held nothing, never pauses.
    for (gc_u32 state : {(gc_u32)LINUX_BOOT_END_SHUTDOWN, (gc_u32)LINUX_BOOT_END_RELEASED}) {
        plan = plan_for(make_record("boot-a", state), "boot-b");
        if (plan.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN ||
            plan.pauseAutoRestore || plan.adoptedState != LINUX_BOOT_END_NONE || plan.armNow)
            return 15050;
    }
    // An unknown boot id never proves "same boot"; with settings applied that
    // pauses, without them it does not.  A prefix is not the same boot.
    plan = plan_for(make_record("", LINUX_BOOT_END_APPLIED), "boot-b");
    LinuxBootEndStartPlan unknownCurrent = plan_for(record, "");
    LinuxBootEndStartPlan nullCurrent = plan_for(record, nullptr);
    LinuxBootEndStartPlan bothUnknownClean = plan_for(make_record("", LINUX_BOOT_END_SHUTDOWN), "");
    LinuxBootEndStartPlan prefix = plan_for(record, "boot-a2");
    if (plan.verdict != LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED || !plan.pauseAutoRestore ||
        unknownCurrent.verdict != LINUX_BOOT_END_VERDICT_BOOT_UNKNOWN_APPLIED ||
        !unknownCurrent.pauseAutoRestore || !nullCurrent.pauseAutoRestore ||
        bothUnknownClean.pauseAutoRestore || bothUnknownClean.armNow ||
        bothUnknownClean.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_CLEAN ||
        prefix.verdict != LINUX_BOOT_END_VERDICT_PREVIOUS_BOOT_APPLIED) return 15051;

    // --- an older build's guard ---------------------------------------------
    {
        LinuxAutoRestoreGuard guard = {};
        gc_strlcpy(guard.bootId, sizeof(guard.bootId), "boot-a");
        if (linux_boot_end_guard_shows_unclean_boot(&guard, "boot-b") ||  // no attempts
            linux_boot_end_guard_shows_unclean_boot(nullptr, "boot-b")) return 15085;
        guard.startAttempts = 1;
        if (!linux_boot_end_guard_shows_unclean_boot(&guard, "boot-b") ||
            !linux_boot_end_guard_shows_unclean_boot(&guard, "boot-a2") ||
            linux_boot_end_guard_shows_unclean_boot(&guard, "boot-a") ||  // this boot: per-boot guard's case
            linux_boot_end_guard_shows_unclean_boot(&guard, "") ||
            linux_boot_end_guard_shows_unclean_boot(&guard, nullptr)) return 15085;
        LinuxAutoRestoreGuard anonymous = guard;
        anonymous.bootId[0] = 0;
        if (linux_boot_end_guard_shows_unclean_boot(&anonymous, "boot-b")) return 15085;
        // Read before the adopt: afterwards the count belongs to this boot.
        linux_auto_restore_guard_adopt_boot(&guard, "boot-b");
        if (linux_boot_end_guard_shows_unclean_boot(&guard, "boot-b")) return 15085;
    }

    // --- transitions -------------------------------------------------------
    LinuxBootEndTracker tracker = {};
    linux_boot_end_tracker_begin(&tracker, "boot-b");
    LinuxBootEndRecord out = {};
    if (!linux_boot_end_plan_write(&tracker, &out) || out.state != LINUX_BOOT_END_APPLIED ||
        strcmp(out.bootId, "boot-b") || !linux_boot_end_record_valid(&out)) return 15052;
    linux_boot_end_note_stored(&tracker, &out);
    // Once per boot and process, not per write.
    if (linux_boot_end_plan_write(&tracker, &out)) return 15053;
    // The shutdown unit turns this boot's APPLIED into SHUTDOWN ...
    LinuxBootEndRecord applied = out;
    if (linux_boot_end_plan_shutdown(LINUX_BOOT_END_LOAD_VALID, &applied, "boot-b", &out) !=
            LINUX_BOOT_END_SHUTDOWN_RECORDED || out.state != LINUX_BOOT_END_SHUTDOWN ||
        strcmp(out.bootId, "boot-b") || !linux_boot_end_record_valid(&out)) return 15054;
    // ... and nothing else: no record, nothing applied, already recorded,
    // another boot's evidence (kept), unknown ids (kept), a damaged record.
    {
        LinuxBootEndRecord scratch = {};
        const LinuxBootEndRecord shutdown = out;
        LinuxBootEndRecord damaged = applied;
        damaged.checksum ^= 1;
        struct Case { LinuxBootEndLoad load; LinuxBootEndRecord record; const char* boot;
                      LinuxBootEndShutdownOutcome want; };
        const Case cases[] = {
            {LINUX_BOOT_END_LOAD_ABSENT, {}, "boot-b", LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED},
            {LINUX_BOOT_END_LOAD_VALID, make_record("boot-b", LINUX_BOOT_END_RELEASED), "boot-b",
             LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED},
            {LINUX_BOOT_END_LOAD_VALID, shutdown, "boot-b", LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED},
            {LINUX_BOOT_END_LOAD_VALID, make_record("boot-a", LINUX_BOOT_END_APPLIED), "boot-b",
             LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT},
            {LINUX_BOOT_END_LOAD_VALID, make_record("boot-a", LINUX_BOOT_END_RELEASED), "boot-b",
             LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED},
            {LINUX_BOOT_END_LOAD_VALID, make_record("", LINUX_BOOT_END_APPLIED), "",
             LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT},
            {LINUX_BOOT_END_LOAD_VALID, applied, "", LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT},
            {LINUX_BOOT_END_LOAD_VALID, damaged, "boot-b", LINUX_BOOT_END_SHUTDOWN_UNREADABLE},
            {LINUX_BOOT_END_LOAD_UNREADABLE, {}, "boot-b", LINUX_BOOT_END_SHUTDOWN_UNREADABLE},
        };
        for (const Case& c : cases) {
            scratch = {};
            if (linux_boot_end_plan_shutdown(c.load, &c.record, c.boot, &scratch) != c.want ||
                scratch.magic != 0) return 15055;
        }
        if (linux_boot_end_plan_shutdown(LINUX_BOOT_END_LOAD_VALID, &applied, "boot-b", nullptr) !=
            LINUX_BOOT_END_SHUTDOWN_FAILED) return 15055;
    }
    // A same-boot daemon that writes after the unit recorded SHUTDOWN re-arms.
    linux_boot_end_note_stored(&tracker, &out);
    if (!linux_boot_end_plan_write(&tracker, &out) || out.state != LINUX_BOOT_END_APPLIED)
        return 15056;
    // A release replaces anything but its own state.
    LinuxBootEndTracker other = {};
    linux_boot_end_tracker_begin(&other, "boot-c");
    LinuxBootEndRecord released = {};
    if (!linux_boot_end_plan_release(&other, &released) ||
        released.state != LINUX_BOOT_END_RELEASED || strcmp(released.bootId, "boot-c")) return 15057;
    linux_boot_end_note_stored(&other, &released);
    if (linux_boot_end_plan_release(&other, &out) ||
        linux_boot_end_plan_write(nullptr, &out)) return 15057;
    {
        // The arm asked for by a plan: once, and never over APPLIED.
        LinuxBootEndTracker t = {};
        linux_boot_end_tracker_begin(&t, "boot-d");
        LinuxBootEndStartPlan arm = {};
        if (linux_boot_end_plan_arm(&t, &arm, &out) || linux_boot_end_plan_arm(&t, nullptr, &out))
            return 15084;
        arm.armNow = true;
        if (!linux_boot_end_plan_arm(&t, &arm, &out) || out.state != LINUX_BOOT_END_APPLIED ||
            strcmp(out.bootId, "boot-d")) return 15084;
        linux_boot_end_note_stored(&t, &out);
        if (linux_boot_end_plan_arm(&t, &arm, &out)) return 15084;
    }

    // --- whole boots -------------------------------------------------------
    {
        // A normal reboot: write, orderly shutdown, next boot.  Never pauses.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        if (pure_start(&disk, &t, "boot-1").pauseAutoRestore) return 15058;
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (pure_shutdown(&disk, "boot-1") != LINUX_BOOT_END_SHUTDOWN_RECORDED) return 15058;
        if (pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15058;
        // `systemctl restart` in the same boot, then a normal reboot.
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15058;
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_shutdown(&disk, "boot-2");
        if (pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15058;
        // A boot that wrote nothing shuts down and the next one is quiet.
        if (pure_shutdown(&disk, "boot-3") != LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED ||
            pure_start(&disk, &t, "boot-4").pauseAutoRestore) return 15058;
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
        if (pure_shutdown(&disk, "boot-2") != LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED ||
            pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15059;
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
        // A restart in the boot after the unit recorded SHUTDOWN, that then
        // writes and dies with the machine, still pauses the next boot.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_shutdown(&disk, "boot-1");
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (!pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15061;
    }
    {
        // `systemctl stop greencurve` keeps the clocks: the daemon's stop
        // records nothing, so a hang later in that boot pauses the next one ...
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        // (the daemon stops here; there is no daemon stop hook to run)
        if (disk.record.state != LINUX_BOOT_END_APPLIED ||
            !pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15086;
        // ... and a normal reboot after it does not, although no daemon was
        // running: the shutdown unit judges the disk, not a daemon.
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (pure_shutdown(&disk, "boot-2") != LINUX_BOOT_END_SHUTDOWN_RECORDED ||
            pure_start(&disk, &t, "boot-3").pauseAutoRestore) return 15086;
    }
    {
        // The unit stopped mid-boot (by hand) and the daemon started again
        // without writing: the start re-arms, so the boot ending in a hang
        // still pauses.  Without the arm the record would say SHUTDOWN.
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        pure_start(&disk, &t, "boot-1");
        pure_store(&disk, &t, linux_boot_end_plan_write);
        pure_shutdown(&disk, "boot-1");
        LinuxBootEndStartPlan restart = pure_start(&disk, &t, "boot-1");
        if (!restart.armNow || disk.record.state != LINUX_BOOT_END_APPLIED ||
            t.state != LINUX_BOOT_END_APPLIED) return 15087;
        if (!pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15087;
    }
    {
        // An upgrade's first start, the daemon restarted inside the boot an
        // older build applied settings in: armed, so that boot ending in a
        // hang pauses the next, and ending normally does not.
        const LinuxBootEndHistory active = history_of(true, false);
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        if (pure_start(&disk, &t, "boot-1", &active).pauseAutoRestore ||
            disk.record.state != LINUX_BOOT_END_APPLIED) return 15088;
        if (!pure_start(&disk, &t, "boot-2", &active).pauseAutoRestore) return 15088;
        PureDisk clean = {};
        pure_start(&clean, &t, "boot-1", &active);
        pure_shutdown(&clean, "boot-1");
        if (pure_start(&clean, &t, "boot-2", &active).pauseAutoRestore) return 15088;
    }
    {
        // An upgrade's first start after a boot an older build's replay did not
        // survive: paused, and the record it leaves answers every later start.
        const LinuxBootEndHistory unclean = history_of(true, true);
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        if (!pure_start(&disk, &t, "boot-2", &unclean).pauseAutoRestore ||
            !disk.present || disk.record.state != LINUX_BOOT_END_RELEASED) return 15089;
        if (pure_start(&disk, &t, "boot-3", &unclean).pauseAutoRestore) return 15089;
    }
    {
        // A first install: nothing to arm, nothing to pause; the first Apply
        // arms the record as usual.
        const LinuxBootEndHistory nothing = history_of(false, false);
        PureDisk disk = {};
        LinuxBootEndTracker t = {};
        if (pure_start(&disk, &t, "boot-1", &nothing).pauseAutoRestore || disk.present) return 15090;
        pure_store(&disk, &t, linux_boot_end_plan_write);
        if (!disk.present || !pure_start(&disk, &t, "boot-2").pauseAutoRestore) return 15090;
    }

    // --- a record an older build ran past -----------------------------------
    {
        // Recorded in boot-1, whose daemon started with a guard from boot-0.
        LinuxBootEndTracker t = {};
        LinuxBootEndRecord stale = {};
        linux_boot_end_tracker_begin(&t, "boot-1", "boot-0");
        if (!linux_boot_end_plan_write(&t, &stale) || strcmp(stale.guardBootId, "boot-0") ||
            !linux_boot_end_record_valid(&stale)) return 15120;
        LinuxBootEndRecord damaged = stale;
        memset(damaged.guardBootId, 'x', sizeof(damaged.guardBootId));
        damaged.checksum = linux_boot_end_record_checksum(&damaged);
        if (linux_boot_end_record_valid(&damaged)) return 15120;

        // Only a guard written in a third boot proves a build that does not
        // consume the record ran since; an unknown id proves nothing.
        LinuxBootEndRecord anonymous = stale, released = stale;
        anonymous.bootId[0] = 0;
        released.state = LINUX_BOOT_END_RELEASED;
        if (!linux_boot_end_record_superseded(&stale, "boot-4") ||
            linux_boot_end_record_superseded(&stale, "boot-0") ||
            linux_boot_end_record_superseded(&stale, "boot-1") ||
            linux_boot_end_record_superseded(&stale, "") ||
            linux_boot_end_record_superseded(&stale, nullptr) ||
            linux_boot_end_record_superseded(&anonymous, "boot-4") ||
            linux_boot_end_record_superseded(&released, "boot-4") ||
            linux_boot_end_record_superseded(nullptr, "boot-4")) return 15121;

        struct Case { const char* boot; const char* guardBoot; bool active, unclean, pause, arm; };
        for (const Case& c : {
                 Case{"boot-9", "boot-4", true,  false, false, true},   // older build ran, settings kept
                 Case{"boot-9", "boot-4", false, false, false, false},  // and nothing active
                 Case{"boot-9", "boot-4", true,  true,  true,  false},  // but its last boot ended badly
                 Case{"boot-2", "boot-1", true,  true,  true,  false},  // the boot after a real crash
                 Case{"boot-2", "boot-0", true,  false, true,  false},  // crash before any guard write
                 Case{"boot-2", "",       true,  false, true,  false},  // no guard at all
                 Case{"",       "boot-4", true,  false, true,  false}}) {  // own boot unknown
            LinuxBootEndHistory h = history_of(c.active, c.unclean);
            h.guardBootId = c.guardBoot;
            const LinuxBootEndStartPlan p = linux_boot_end_start_plan(
                LINUX_BOOT_END_LOAD_VALID, &stale, c.boot, &h);
            if (p.pauseAutoRestore != c.pause || p.armNow != c.arm) return 15122;
        }
        // The same boot stays the same boot, whatever the guard names.
        LinuxBootEndHistory h = history_of(true, false);
        h.guardBootId = "boot-4";
        if (linux_boot_end_start_plan(LINUX_BOOT_END_LOAD_VALID, &stale, "boot-1", &h).verdict !=
            LINUX_BOOT_END_VERDICT_SAME_BOOT) return 15123;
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
#define linux_boot_end_active_settings_recorded fixture_active_settings_recorded
namespace linux_boot_end_fixture {
static LinuxGpuController ctl;
static LinuxBootEndRecord disk;
static int diskLoad;  // 0 absent, 1 valid, -1 unreadable
static bool recordStoreFails, guardStoreFails, bootIdKnown, activeSettings;
static int events, recordStores, guardStores, lastRecordEvent, lastGuardEvent, presenceQueries;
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
static bool linux_boot_end_active_settings_recorded(const char*) {
    ++presenceQueries;
    return activeSettings;
}
#define GC_DAEMON_BOOT_END_FILE "fixture-boot-end"
#define GC_DAEMON_GUARD_FILE "fixture-guard"
#define GC_DAEMON_STATE_FILE "fixture-active"
#include "linux_boot_end_runtime.h"
#undef GC_DAEMON_BOOT_END_FILE
#undef GC_DAEMON_GUARD_FILE
#undef GC_DAEMON_STATE_FILE

// A new daemon process in `boot` (empty: boot_id unreadable).  The guard is
// the one the previous process persisted, as load_auto_restore_guard_at_boot
// would read it; `guardUnclean` is what that load would have captured.
static void start_process(const char* boot, bool guardUnclean = false,
                          const char* guardBoot = "") {
    linux_gpu_controller_init(&ctl);
    ctl.autoRestoreGuard = persistedGuard;
    ctl.bootEndGuardShowsUncleanBoot = guardUnclean;
    gc_strlcpy(ctl.bootEndGuardBootId, sizeof(ctl.bootEndGuardBootId), guardBoot);
    bootIdKnown = boot && boot[0];
    gc_strlcpy(bootId, sizeof(bootId), boot ? boot : "");
    recordStoreFails = guardStoreFails = false;
    events = recordStores = guardStores = lastRecordEvent = lastGuardEvent = presenceQueries = 0;
}
static void reset_disk() {
    disk = {};
    diskLoad = 0;
    persistedGuard = {};
    activeSettings = false;
}
// greencurve-boot-end.service stopping at the end of `boot`, over the same
// fixture disk (the verb's I/O half is in linux_daemon_state_regression.cpp).
static LinuxBootEndShutdownOutcome shutdown_unit(const char* boot) {
    LinuxBootEndRecord out = {};
    const LinuxBootEndLoad load = diskLoad > 0 ? LINUX_BOOT_END_LOAD_VALID
        : diskLoad == 0 ? LINUX_BOOT_END_LOAD_ABSENT : LINUX_BOOT_END_LOAD_UNREADABLE;
    const LinuxBootEndShutdownOutcome outcome = linux_boot_end_plan_shutdown(load, &disk, boot, &out);
    if (outcome == LINUX_BOOT_END_SHUTDOWN_RECORDED) {
        disk = out;
        diskLoad = 1;
    }
    return outcome;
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
    // The daemon has no stop hook: only the shutdown unit marks the end.
    if (shutdown_unit("boot-a") != LINUX_BOOT_END_SHUTDOWN_RECORDED ||
        disk.state != LINUX_BOOT_END_SHUTDOWN) return 15067;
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
    // Consumed once: this boot's shutdown finds nothing applied, and the
    // next boot is not paused again by the same evidence.
    if (shutdown_unit("boot-c") != LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED) return 15072;
    persistedGuard = {};  // the user pressed Apply in between (explicit success)
    start_process("boot-d");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut || guardStores) return 15072;

    // A lockout that cannot be persisted keeps the evidence: the record is
    // not consumed, the in-memory lockout still holds this run, and the
    // shutdown unit does not paper over the other boot's record.
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_APPLIED);
    diskLoad = 1;
    start_process("boot-b");
    guardStoreFails = true;
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || recordStores || disk.state != LINUX_BOOT_END_APPLIED ||
        strcmp(disk.bootId, "boot-a")) return 15073;
    if (shutdown_unit("boot-b") != LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT ||
        disk.state != LINUX_BOOT_END_APPLIED || strcmp(disk.bootId, "boot-a")) return 15073;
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

    // Unreadable record, and an unreadable boot_id: both fail closed.  A
    // record written without a boot id cannot be claimed by the shutdown
    // either (an unknown id never proves "this boot"), so it pauses again.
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
    if (shutdown_unit("") != LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT ||
        disk.state != LINUX_BOOT_END_APPLIED || disk.bootId[0]) return 15079;
    start_process("");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut) return 15079;

    // An upgrade's first start (no record) with saved active settings arms
    // the record at start, before any write, and only once.
    reset_disk();
    activeSettings = true;
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (recordStores != 1 || disk.state != LINUX_BOOT_END_APPLIED || strcmp(disk.bootId, "boot-a") ||
        ctl.bootEnd.state != LINUX_BOOT_END_APPLIED || guardStores || ctl.autoRestoreGuard.lockedOut)
        return 15091;
    daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err));
    if (recordStores != 1) return 15091;
    // ... and that boot ending in a hang pauses the next one.
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut) return 15091;

    // A failed arm is logged only: the tracker stays unarmed, so the next
    // write records (or is refused) on its own.
    reset_disk();
    activeSettings = true;
    start_process("boot-a");
    recordStoreFails = true;
    daemon_boot_end_check_at_start(ctl);
    if (ctl.bootEnd.state != LINUX_BOOT_END_NONE || diskLoad != 0 || ctl.autoRestoreGuard.lockedOut)
        return 15092;
    recordStoreFails = false;
    if (!daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err)) ||
        disk.state != LINUX_BOOT_END_APPLIED) return 15092;

    // The shutdown unit stopped while the boot went on: the next daemon start
    // in that boot re-arms, so a hang later still pauses.
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_SHUTDOWN);
    diskLoad = 1;
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (recordStores != 1 || disk.state != LINUX_BOOT_END_APPLIED ||
        ctl.bootEnd.state != LINUX_BOOT_END_APPLIED || ctl.autoRestoreGuard.lockedOut) return 15093;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut) return 15093;

    // No record, but an older build's guard shows an unclean boot: pause,
    // lockout durable first, then a RELEASED record so later starts are judged
    // by the record alone.  Never armed over the pause.
    reset_disk();
    activeSettings = true;
    start_process("boot-b", true);
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || guardStores != 1 || recordStores != 1 ||
        lastGuardEvent >= lastRecordEvent || disk.state != LINUX_BOOT_END_RELEASED ||
        strcmp(disk.bootId, "boot-b")) return 15094;
    // The same evidence is not consulted once a record exists.
    persistedGuard = {};
    start_process("boot-c", true);
    daemon_boot_end_check_at_start(ctl);
    if (ctl.autoRestoreGuard.lockedOut || guardStores || recordStores) return 15095;

    // The active-settings presence is asked only when the record is absent.
    reset_disk();
    disk = make_record("boot-a", LINUX_BOOT_END_RELEASED);
    diskLoad = 1;
    activeSettings = true;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (presenceQueries || recordStores) return 15096;
    reset_disk();
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (presenceQueries != 1 || recordStores) return 15096;

    // A manual daemon stop keeps APPLIED: a later normal shutdown, with no
    // daemon running, still records the end; a hang instead pauses.
    reset_disk();
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    daemon_boot_end_note_write(ctl, "explicit apply", err, sizeof(err));
    if (disk.state != LINUX_BOOT_END_APPLIED) return 15097;
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut) return 15097;

    // A build that does not know the record ran since: no pause, and the start
    // leaves a record of its own boot whether or not settings are active.
    for (bool active : {true, false}) {
        reset_disk();
        start_process("boot-a", false, "boot-0");
        daemon_boot_end_check_at_start(ctl);
        daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err));
        if (strcmp(disk.guardBootId, "boot-0")) return 15124;
        activeSettings = active;
        start_process("boot-n", false, "boot-m");
        daemon_boot_end_check_at_start(ctl);
        if (ctl.autoRestoreGuard.lockedOut || guardStores || recordStores != 1 ||
            presenceQueries != 1 || strcmp(disk.bootId, "boot-n") ||
            strcmp(disk.guardBootId, "boot-m") ||
            disk.state != (gc_u32)(active ? LINUX_BOOT_END_APPLIED : LINUX_BOOT_END_RELEASED))
            return 15124;
    }
    // Without that evidence the same record still pauses, and is consumed.
    reset_disk();
    start_process("boot-a", false, "boot-0");
    daemon_boot_end_check_at_start(ctl);
    daemon_boot_end_note_write(ctl, "boot restore-last", err, sizeof(err));
    start_process("boot-b", false, "boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.autoRestoreGuard.lockedOut || disk.state != LINUX_BOOT_END_RELEASED) return 15125;

    // 16087: which starts know that the saved settings are an earlier boot's.
    const auto savedFromEarlierBoot = [](const char* recorded, gc_u32 state, const char* current) {
        reset_disk();
        disk = make_record(recorded, state);
        diskLoad = 1;
        activeSettings = true;
        start_process(current);
        daemon_boot_end_check_at_start(ctl);
        return ctl.savedIntentFromEarlierBoot;
    };
    // Another boot, whether it ended in order or not.
    if (!savedFromEarlierBoot("boot-a", LINUX_BOOT_END_SHUTDOWN, "boot-b") ||
        !savedFromEarlierBoot("boot-a", LINUX_BOOT_END_APPLIED, "boot-b")) return 16087;
    // That pause consumed the record; a daemon restart still knows.
    start_process("boot-b");
    daemon_boot_end_check_at_start(ctl);
    if (!ctl.savedIntentFromEarlierBoot) return 16087;
    // This boot applied them, or nothing says which boot did.
    if (savedFromEarlierBoot("boot-a", LINUX_BOOT_END_APPLIED, "boot-a") ||
        savedFromEarlierBoot("boot-a", LINUX_BOOT_END_SHUTDOWN, "boot-a") ||
        savedFromEarlierBoot("", LINUX_BOOT_END_SHUTDOWN, "boot-b") ||
        savedFromEarlierBoot("boot-a", LINUX_BOOT_END_SHUTDOWN, "")) return 16087;
    reset_disk();
    activeSettings = true;
    start_process("boot-a");
    daemon_boot_end_check_at_start(ctl);
    if (ctl.savedIntentFromEarlierBoot) return 16087;
    return 0;
}
} // namespace linux_boot_end_fixture
#undef linux_boot_end_record_load
#undef linux_boot_end_record_store
#undef linux_daemon_guard_store
#undef linux_boot_end_active_settings_recorded

int run_linux_boot_end_tests() {
    int result = run_pure();
    if (!result) result = linux_boot_end_fixture::run();
    if (result) fprintf(stderr, "linux boot end: assertion %d failed\n", result);
    return result;
}
