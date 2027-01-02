// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_fan_handback_scenarios.h -- suite 9 of linux_full_sim_fixture.cpp
// (22500-22527).  How the daemon gives a fan back when the driver knows no fan
// policy, lists fewer fans than it handed out, or answers late, and what a fan
// failure says about the settings it never touched.

#ifndef GREEN_CURVE_TESTS_LINUX_FAN_HANDBACK_SCENARIOS_H
#define GREEN_CURVE_TESTS_LINUX_FAN_HANDBACK_SCENARIOS_H

#if !defined(_WIN32)

#include "linux_recovery_scenarios.h"

namespace linux_sim {
namespace handback {

using recovery::fan_is_manual_at;
using recovery::gpu;

inline int fail(SimDaemonHost& h, int code, const char* what, const char* detail = "") {
    std::fprintf(stderr, "FAN HANDBACK [%d] %s\n  %s\n", code, what, detail);
    h.world.faultScheduler.dump_trace(stderr, 14);
    return code;
}

inline DesiredSettings fixed_fan(int percent) {
    DesiredSettings d = make_base_desired();
    d.hasFan = true;
    d.fanMode = FAN_MODE_FIXED;
    d.fanPercent = percent;
    return d;
}

inline bool begin(SimDaemonHost& h, const gc_sim::SimGpuProfile& profile, const DesiredSettings& d) {
    h.reset_all();
    h.world.add_gpu(profile, 48, 25);
    return h.start_daemon() && h.apply(d).status == SERVICE_STATUS_OK;
}

// The policy entry points exist but the GPU has none: the accepted default-speed
// write is the handback, not a conflict that ends in 100 %.
inline int no_policy_is_no_conflict(SimDaemonHost& h) {
    for (const bool stop : {true, false}) {
        if (!begin(h, gc_sim::make_pascal_gp102_profile(1), fixed_fan(35))) return fail(h, 22500, "setup");
        for (auto& f : h.world.gpus[0].fans) f.policyReadUnsupported = f.policyWriteUnsupported = true;
        FanEmergencyHandbackReport report{};
        bool ok = true;
        if (stop) h.stop_daemon(true);
        else ok = linux_backend_emergency_fan_handback(&h.ctl.gpu, &report);
        if (!ok || !gpu(h).all_fans_auto()) return fail(h, 22500, "a GPU without fan policy was held at full speed", report.summary);
        // A setter that exists and fails still contradicts the accepted write.
        if (stop) continue;
        for (auto& f : h.world.gpus[0].fans) f.policyWriteUnsupported = false;
        h.world.faultScheduler.add_api_fault("nvmlDeviceSetFanControlPolicy", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0, 0);
        if (linux_backend_emergency_fan_handback(&h.ctl.gpu, &report)) return fail(h, 22501, "a failing policy setter counted as Auto");
        h.world.faultScheduler.clear_rules();
        h.stop_daemon(true);
    }
    return 0;
}

// Fewer fans than were taken: the listed ones cool, also one the zero-RPM part of
// a curve had left in Auto, and the record of the missing one stays.
inline int missing_fan_is_not_forgotten(SimDaemonHost& h) {
    for (const bool countFails : {false, true})
        for (const bool visibleIsAuto : {false, true}) {
            if (!begin(h, gc_sim::make_lovelace_ad102_profile(1), fixed_fan(35))) return fail(h, 22502, "setup");
            gc_sim::VirtualGpuDevice& g = h.world.gpus[0];
            const unsigned int all = g.profile.fanCount;
            if (all < 2 || h.ctl.gpu.ownedFanCount != all) return fail(h, 22502, "the daemon does not own every fan");
            if (visibleIsAuto) g.fans[0].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
            g.profile.fanCount = 1;
            if (countFails) {
                h.ctl.gpu.lastKnownFanCount = 1;
                h.world.faultScheduler.add_api_fault("nvmlDeviceGetNumFans", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1000, 0);
            }
            FanEmergencyHandbackReport report{};
            const bool ok = linux_backend_emergency_fan_handback(&h.ctl.gpu, &report);
            if (ok || h.ctl.gpu.ownedFanCount != all) return fail(h, 22503, "an unreachable fan counts as returned", report.summary);
            if (!fan_is_manual_at(h, 0, 100)) return fail(h, 22504, "the reachable fan does not cool for the missing one", report.summary);
            if (fan_emergency_handback_to_wire(report.outcome) != SERVICE_FAN_HANDBACK_FAILED)
                return fail(h, 22505, "cooling with part of the fans is reported as safe", report.summary);
            h.stop_daemon(true);
            if (!linux_sim_rt::disk().hasFanMarker) return fail(h, 22506, "the shutdown forgot the missing fan");
            // Once every fan is listed again, the next start returns them; the
            // saved setting may then take them anew.
            h.world.faultScheduler.clear_rules();
            g.profile.fanCount = all;
            if (!h.start_daemon()) return fail(h, 22506, "restart");
            if (h.ctl.fanOwnershipHandbackPending || linux_daemon_fan_in_emergency_hold(h.ctl) ||
                g.fans[0].targetDutyPct == 100 || g.fans[0].policy != g.fans[all - 1].policy)
                return fail(h, 22506, "the fans did not come back");
            h.stop_daemon(true);
        }
    return 0;
}

// The last known count comes from the latest reading, whoever made it.
inline int fan_count_is_remembered(SimDaemonHost& h) {
    if (!begin(h, gc_sim::make_lovelace_ad102_profile(1), fixed_fan(35))) return fail(h, 22507, "setup");
    LinuxGpuState& g = h.ctl.gpu;
    const unsigned int all = gpu(h).profile.fanCount;
    g.lastKnownFanCountValid = false;
    LinuxHardwareSnapshot before{};
    char err[256] = {};
    if (!linux_backend_capture_snapshot(&g, &before, err, sizeof(err)) || !g.lastKnownFanCountValid || g.lastKnownFanCount != all)
        return fail(h, 22507, "a snapshot does not remember the fan count");
    g.lastKnownFanCountValid = false;
    if (!daemon_fan_ownership_ensure_live_count(h.ctl) || !g.lastKnownFanCountValid) return fail(h, 22507, "the worker's reading is not remembered");
    static LinuxGpuState fresh;
    fresh = g;
    fresh.lastKnownFanCountValid = false;
    linux_backend_preserve_same_gpu_log_state(&g, &fresh);
    if (!fresh.lastKnownFanCountValid || fresh.lastKnownFanCount != all) return fail(h, 22508, "a rebuilt backend lost the fan count");
    h.stop_daemon(true);
    return 0;
}

// A fan failure says nothing about clocks and power, and once the driver has the
// fan the user can choose a fan setting again without a Reset.
inline int fan_failure_is_about_the_fan(SimDaemonHost& h) {
    for (const bool withPower : {false, true})
        for (const bool curve : {false, true}) {
            DesiredSettings d = fixed_fan(35);
            if (curve) { d.fanMode = FAN_MODE_CURVE; d.fanCurve = make_safe_fan_curve(false, 3, 6); }
            if (withPower) { d.hasPowerLimit = true; d.powerLimitPct = 90; }
            if (!begin(h, gc_sim::make_blackwell_gb205_profile(1), d)) return fail(h, 22510, "setup");
            pl_mutex_lock(&g_lock);
            daemon_fan_runtime_lockout(h.ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES, "test", 0, 35, 0);
            pl_mutex_unlock(&g_lock);
            if (!gpu(h).all_fans_auto()) return fail(h, 22510, "the lockout did not return the fan");
            if (linux_daemon_unverified_domains(h.ctl) != SERVICE_MUTATION_DOMAIN_FAN)
                return fail(h, 22511, "a fan failure put other settings in doubt");
            const ServiceResponse r = h.apply(fixed_fan(45));
            if (r.status != SERVICE_STATUS_OK || !fan_is_manual_at(h, 0, 45) || h.ctl.stateUncertain)
                return fail(h, 22512, "a new fan setting was refused after the driver took the fan back", r.message);
            if (withPower != (h.ctl.activeDesired.hasPowerLimit != 0)) return fail(h, 22512, "the power limit was lost");
            h.stop_daemon(true);
        }
    return 0;
}

// The record of a held fan can be missing after an I/O error; the hold cannot.
inline int hold_without_a_marker(SimDaemonHost& h) {
    if (!begin(h, gc_sim::make_blackwell_gb205_profile(1), fixed_fan(35))) return fail(h, 22513, "setup");
    const unsigned int last = gpu(h).profile.fanCount - 1u;
    h.world.gpus[0].fans[last].autoRefused = true;
    pl_mutex_lock(&g_lock);
    h.ctl.fanOwnershipMarkerCommitted = false;
    daemon_fan_runtime_lockout(h.ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES, "test", 0, 35, 0);
    pl_mutex_unlock(&g_lock);
    if (!fan_is_manual_at(h, last, 100) || !fan_recovery_hold_published(h.ctl.fanFault)) return fail(h, 22513, "no emergency duty");
    if (!linux_daemon_fan_in_emergency_hold(h.ctl)) return fail(h, 22514, "a held fan without a record is not a hold");
    const ServiceResponse r = h.apply(fixed_fan(35));
    if (r.status == SERVICE_STATUS_OK || !fan_is_manual_at(h, last, 100)) return fail(h, 22514, "the failed setting started again", r.message);
    h.world.gpus[0].fans[last].autoRefused = false;
    DesiredSettings automatic = make_base_desired();
    automatic.hasFan = automatic.fanAuto = true;
    automatic.fanMode = FAN_MODE_AUTO;
    const ServiceResponse back = h.apply(automatic);
    if (back.status != SERVICE_STATUS_OK || !gpu(h).all_fans_auto() || linux_daemon_fan_in_emergency_hold(h.ctl) ||
        fan_recovery_hold_published(back.snapshot.fanFault)) return fail(h, 22515, "Auto did not end the hold", back.message);
    h.stop_daemon(true);
    return 0;
}

// Whatever goes wrong while an Auto request is confirmed: what the daemon holds
// and what it tells its clients are the same thing.
inline int hold_and_report_agree(SimDaemonHost& h) {
    int held = 0, ended = 0;
    for (const bool afterStall : {false, true})
        for (unsigned int nth = 1; nth <= 80; ++nth) {
            if (int rc = recovery::enter_fan_hold(h, false, 22516)) return rc;
            if (afterStall) h.ctl.fanFault.kind = SERVICE_FAN_FAULT_STALL;
            // The driver still refuses Auto until the request itself.
            (void)h.get_snapshot();
            h.world.faultScheduler.clear_rules();
            const int rule = h.world.faultScheduler.add_api_fault("nvmlDeviceGetFanControlPolicy_v2",
                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, nth, nth, 0);
            const ServiceResponse r = h.apply(recovery::single_edit(h, recovery::S_FAN));
            const bool hit = h.world.faultScheduler.rule_triggered(rule);
            h.world.faultScheduler.clear_rules();
            const bool hold = linux_daemon_fan_in_emergency_hold(h.ctl);
            if (hold != fan_recovery_hold_published(r.snapshot.fanFault))
                return fail(h, 22517, hold ? "a held fan nobody is told about" : "a reported hold that does not exist", r.message);
            if (!hold && !gpu(h).all_fans_auto()) return fail(h, 22518, "the hold ended with a fan still under manual control", r.message);
            ++(hold ? held : ended);
            if (r.status == SERVICE_STATUS_OK && !hold && h.ctl.fanOwnershipMarkerCommitted)
                return fail(h, 22518, "the record outlived the hold");
            h.stop_daemon(true);
            if (!hit) break;
        }
    return held && ended ? 0 : fail(h, 22519, "the scenario did not reach both outcomes");
}

// The driver takes a held fan back by itself, in a suspend or a reset.  The hold ends
// whatever else is set, and the saved record says so too: the next start must neither
// hold the fan again nor distrust settings that are confirmed.
inline int hold_ends_on_record_too(SimDaemonHost& h) {
    enum { FAN_ONLY, SUSPEND_WITH_POWER, APPLY_REFUSED, STORE_FAILS, CASES };
    static const char* const names[] = {"fan only, suspend", "with power, suspend", "with power, refused Apply", "record not writable"};
    for (int c = 0; c < CASES; ++c) {
        DesiredSettings d = fixed_fan(35);
        if (c != FAN_ONLY) { d.hasPowerLimit = true; d.powerLimitPct = 90; }
        if (!begin(h, gc_sim::make_blackwell_gb205_profile(1), d)) return fail(h, 22520, "setup", names[c]);
        const unsigned int last = gpu(h).profile.fanCount - 1u;
        h.world.gpus[0].fans[last].autoRefused = true;
        pl_mutex_lock(&g_lock);
        daemon_fan_runtime_lockout(h.ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES, "test", 0, 35, 0);
        // What a failed Apply leaves on a GPU nobody set anything else on.
        if (c == FAN_ONLY) { h.ctl.hasActiveDesired = false; h.ctl.activeDesired = {}; h.ctl.activeTarget = {}; }
        h.ctl.standbyFanStash = LinuxStandbyFanStash{};
        pl_mutex_unlock(&g_lock);
        auto& disk = linux_sim_rt::disk();
        if (!linux_daemon_fan_in_emergency_hold(h.ctl) || !disk.hasState || disk.state.state != LINUX_DAEMON_RECORD_UNCERTAIN)
            return fail(h, 22520, "the fan is not held", names[c]);
        h.world.gpus[0].fans[last].autoRefused = false;
        for (auto& f : h.world.gpus[0].fans) f.policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        DesiredSettings memory = make_base_desired();
        memory.hasMemOffset = true; memory.memOffsetMHz = 200;
        if (c <= SUSPEND_WITH_POWER) {
            h.world.suspend_for(30000ull, 44, false);
            (void)h.resume_restore();
        } else {
            // Stopped before its first write, so only the returned fan is on record.
            disk.failPreparedStore = true;
            disk.failActiveStore = c == STORE_FAILS;
            if (h.apply(memory).status == SERVICE_STATUS_OK) return fail(h, 22520, "the Apply was not stopped", names[c]);
            if (c == STORE_FAILS) {
                // Not on record, so not over: the next request tries again.
                if (!linux_daemon_fan_in_emergency_hold(h.ctl) || !(linux_daemon_unverified_domains(h.ctl) & SERVICE_MUTATION_DOMAIN_FAN))
                    return fail(h, 22523, "a hold ended that the saved record still claims", names[c]);
                disk.failActiveStore = false;
                (void)h.apply(memory);
            }
            disk.failPreparedStore = false;
        }
        if (linux_daemon_fan_in_emergency_hold(h.ctl) || fan_recovery_hold_published(h.get_snapshot().snapshot.fanFault))
            return fail(h, 22521, "the driver has the fan, but the daemon reports it as held", names[c]);
        // A resume cannot vouch for the power limit it did not restore.
        const gc_u32 left = c == SUSPEND_WITH_POWER ? (gc_u32)SERVICE_MUTATION_DOMAIN_POWER : 0u;
        if ((linux_daemon_unverified_domains(h.ctl) & (SERVICE_MUTATION_DOMAIN_FAN | SERVICE_MUTATION_DOMAIN_POWER)) != left)
            return fail(h, 22521, "the wrong settings stay in doubt", names[c]);
        if (disk.hasState != (c != FAN_ONLY)) return fail(h, 22522, "a record without any setting stays, or the settings lost theirs", names[c]);
        if (disk.hasState && (disk.state.state != (left ? LINUX_DAEMON_RECORD_UNCERTAIN : LINUX_DAEMON_RECORD_ACTIVE) ||
                              daemon_desired_takes_manual_fan(&disk.state.desired) || !disk.state.desired.hasPowerLimit))
            return fail(h, 22522, "the saved record still claims the fan, or not the power limit", names[c]);
        h.stop_daemon(true);
    }
    return 0;
}

}  // namespace handback

inline int run_suite_fan_handback(SimDaemonHost& host) {
    if (int rc = handback::no_policy_is_no_conflict(host)) return rc;
    if (int rc = handback::missing_fan_is_not_forgotten(host)) return rc;
    if (int rc = handback::fan_count_is_remembered(host)) return rc;
    if (int rc = handback::fan_failure_is_about_the_fan(host)) return rc;
    if (int rc = handback::hold_without_a_marker(host)) return rc;
    if (int rc = handback::hold_ends_on_record_too(host)) return rc;
    return handback::hold_and_report_agree(host);
}

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_FAN_HANDBACK_SCENARIOS_H
