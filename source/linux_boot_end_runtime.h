// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_boot_end_runtime.h -- the daemon half of linux_boot_end_policy.h.
//
// Three hooks keep the boot-end record true:
//
//   daemon_boot_end_check_at_start()  once per start, after the guard load and
//       before the startup policy can write: a record saying another boot
//       ended with settings applied latches the sticky lockout, durably, and
//       only then is consumed.  A start that finds settings possibly applied
//       in this boot without a record saying so arms one.
//   daemon_boot_end_note_write()  at the pre-write boundary of an explicit
//       Apply and of every automatic restore, beside the fan ownership marker
//       and the PREPARED journal.  Fails closed: a write whose "applied in
//       this boot" cannot be recorded is refused, as one whose fan ownership
//       cannot be recorded is.
//   daemon_boot_end_note_release()  after a committed Reset.
//
// The daemon's own stop records nothing: the clocks stay applied after it.
// The orderly end of the boot is recorded by greencurve-boot-end.service
// (linux_boot_end_mark_shutdown, in its own process).
//
// The fan worker never touches ctl.bootEnd; request handlers reach it under
// the daemon lock, and the start runs single-threaded with respect to it.
// Included by linux_daemon.cpp after linux_fan_ownership.h and before the
// unattended-write path and the request handlers, which call into it.

#ifndef GREEN_CURVE_LINUX_BOOT_END_RUNTIME_H
#define GREEN_CURVE_LINUX_BOOT_END_RUNTIME_H

static bool daemon_boot_end_store(LinuxGpuController& ctl, const LinuxBootEndRecord& record,
                                  const char* why, char* err, size_t errSize) {
    char local[256] = {};
    char* detail = err && errSize ? err : local;
    const size_t detailSize = err && errSize ? errSize : sizeof(local);
    detail[0] = 0;
    const bool ok = linux_boot_end_record_store(GC_DAEMON_BOOT_END_FILE, &record,
                                                detail, detailSize);
    if (ok) linux_boot_end_note_stored(&ctl.bootEnd, &record);
    dlog("daemon boot end: record %s (%s) state=%s boot=%s%s%s\n",
         ok ? "stored" : "NOT stored", why && why[0] ? why : "unspecified",
         linux_boot_end_state_name(record.state),
         record.bootId[0] ? record.bootId : "<unknown>",
         ok ? "" : ": ", ok ? "" : (detail[0] ? detail : "unknown error"));
    return ok;
}

// Once per start.  The guard must already be loaded: the pause latches it, and
// its load captured ctl.bootEndGuardShowsUncleanBoot before adopting this boot.
static void daemon_boot_end_check_at_start(LinuxGpuController& ctl) {
    char bootId[LINUX_BOOT_ID_MAX] = {};
    if (!linux_read_boot_id(bootId, sizeof(bootId))) bootId[0] = 0;
    linux_boot_end_tracker_begin(&ctl.bootEnd, bootId, ctl.bootEndGuardBootId);
    LinuxBootEndRecord record = {};
    char err[256] = {};
    const int loaded = linux_boot_end_record_load(GC_DAEMON_BOOT_END_FILE, &record,
                                                  err, sizeof(err));
    const LinuxBootEndLoad load = loaded > 0 ? LINUX_BOOT_END_LOAD_VALID
        : loaded == 0 ? LINUX_BOOT_END_LOAD_ABSENT : LINUX_BOOT_END_LOAD_UNREADABLE;
    LinuxBootEndHistory history = {};
    history.guardShowsUncleanBoot = ctl.bootEndGuardShowsUncleanBoot;
    history.guardBootId = ctl.bootEndGuardBootId;
    // Only asked when the record cannot answer: it is absent or superseded.
    history.activeSettingsRecorded = (load == LINUX_BOOT_END_LOAD_ABSENT ||
        (load == LINUX_BOOT_END_LOAD_VALID &&
         linux_boot_end_record_superseded(&record, history.guardBootId))) &&
        linux_boot_end_active_settings_recorded(GC_DAEMON_STATE_FILE);
    const LinuxBootEndStartPlan plan = linux_boot_end_start_plan(load, &record,
        ctl.bootEnd.currentBootId, &history);
    ctl.bootEnd.state = plan.adoptedState;
    ctl.savedIntentFromEarlierBoot = linux_boot_end_saved_settings_from_earlier_boot(
        &plan, &record, ctl.bootEnd.currentBootId);
    dlog("daemon boot end: verdict=%s recorded=%s/%s current=%s pause=%d arm=%d "
         "guardUncleanBoot=%d guardBoot=%s activeSettings=%d savedFromEarlierBoot=%d%s%s\n",
         linux_boot_end_verdict_name(plan.verdict),
         load == LINUX_BOOT_END_LOAD_VALID ? linux_boot_end_state_name(record.state)
             : load == LINUX_BOOT_END_LOAD_ABSENT ? "absent" : "unreadable",
         load == LINUX_BOOT_END_LOAD_VALID && record.bootId[0] ? record.bootId : "-",
         ctl.bootEnd.currentBootId[0] ? ctl.bootEnd.currentBootId : "<unknown>",
         plan.pauseAutoRestore ? 1 : 0, plan.armNow ? 1 : 0,
         history.guardShowsUncleanBoot ? 1 : 0,
         ctl.bootEndGuardBootId[0] ? ctl.bootEndGuardBootId : "-",
         history.activeSettingsRecorded ? 1 : 0,
         ctl.savedIntentFromEarlierBoot ? 1 : 0,
         err[0] ? " detail=" : "", err);
    LinuxBootEndRecord armed = {};
    if (linux_boot_end_plan_arm(&ctl.bootEnd, &plan, &armed)) {
        // A failed store is logged only: the tracker stays unarmed, so the
        // next write tries again and is refused if it cannot record either.
        daemon_boot_end_store(ctl, armed, plan.verdict == LINUX_BOOT_END_VERDICT_SAME_BOOT
            ? "the shutdown unit stopped while this boot went on; settings may still be applied"
            : plan.verdict == LINUX_BOOT_END_VERDICT_RECORD_SUPERSEDED
            ? "an older build ran since the recorded boot; settings it applied may still be applied"
            : "no record yet; settings an older build applied may still be applied",
            nullptr, 0);
    } else if (plan.verdict == LINUX_BOOT_END_VERDICT_RECORD_SUPERSEDED &&
               linux_boot_end_plan_release(&ctl.bootEnd, &armed)) {
        daemon_boot_end_store(ctl, armed, "an older build ran since the recorded boot and "
                              "no settings are active", nullptr, 0);
    }
    if (!plan.pauseAutoRestore) return;
    // Latched through the policy, so the first cause of an earlier lockout
    // still wins, and persisted BEFORE the record is consumed: a crash
    // between the two must leave the evidence for the next start, not a
    // consumed record and a lockout that never reached the disk.
    linux_auto_restore_note_lockout(&ctl.autoRestoreGuard, linux_boot_end_pause_lockout_reason());
    char guardErr[256] = {};
    const bool latched = linux_daemon_guard_store(GC_DAEMON_GUARD_FILE,
        &ctl.autoRestoreGuard, guardErr, sizeof(guardErr));
    dlog("daemon boot end: %s; automatic restore paused until an explicit Apply or "
         "Reset (lockout reason=%u persisted=%d%s%s)\n",
         plan.verdict == LINUX_BOOT_END_VERDICT_RECORD_UNREADABLE
             ? "the record of how the previous boot ended cannot be read"
             : plan.verdict == LINUX_BOOT_END_VERDICT_GUARD_SHOWS_UNCLEAN_BOOT
             ? "an older build's guard shows a boot whose start-time restore never "
               "reached an orderly daemon stop"
             : "the previous boot ended while Green Curve's settings were applied "
               "(no orderly shutdown was recorded)",
         (unsigned int)ctl.autoRestoreGuard.lockoutReason, latched ? 1 : 0,
         guardErr[0] ? ": " : "", guardErr);
    if (!latched) {
        // The in-memory lockout still holds this run; the record stays, so
        // the next start pauses again.
        dlog("daemon boot end: record kept; the next start re-evaluates it\n");
        return;
    }
    LinuxBootEndRecord released = {};
    if (linux_boot_end_plan_release(&ctl.bootEnd, &released))
        daemon_boot_end_store(ctl, released, "the pause consumed the previous boot's record",
                              nullptr, 0);
}

// Before a hardware write that may leave Green Curve's settings applied.
static bool daemon_boot_end_note_write(LinuxGpuController& ctl, const char* origin,
                                       char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    LinuxBootEndRecord record = {};
    if (!linux_boot_end_plan_write(&ctl.bootEnd, &record)) return true;
    char detail[256] = {};
    if (daemon_boot_end_store(ctl, record, origin, detail, sizeof(detail))) return true;
    if (err && errSize)
        gc_snprintf(err, errSize, "the record that settings are applied in this boot "
                    "could not be saved: %s", detail[0] ? detail : "unknown error");
    dlog("daemon boot end: %s refused before any write\n",
         origin && origin[0] ? origin : "write");
    return false;
}

// A committed Reset: nothing of Green Curve's is applied in this boot.  A
// failed store is logged only; the record keeps saying APPLIED, which can
// only pause too much.
static void daemon_boot_end_note_release(LinuxGpuController& ctl, const char* origin) {
    LinuxBootEndRecord record = {};
    if (!linux_boot_end_plan_release(&ctl.bootEnd, &record)) return;
    daemon_boot_end_store(ctl, record, origin, nullptr, 0);
}

#endif // GREEN_CURVE_LINUX_BOOT_END_RUNTIME_H
