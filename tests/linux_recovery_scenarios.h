// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_recovery_scenarios.h -- what may happen after a failed write.
//
// Production daemon and backend against the virtual driver.  The expected
// result comes from a small set model written here from the documented rules,
// never from the daemon's own bookkeeping: which settings a request writes,
// which a suspend loses, and which stay unconfirmed until something writes
// them.  Assertions are on the virtual GPU first and on published state second.

#ifndef GREEN_CURVE_TESTS_LINUX_RECOVERY_SCENARIOS_H
#define GREEN_CURVE_TESTS_LINUX_RECOVERY_SCENARIOS_H

#if !defined(_WIN32)

#include "linux_full_sim_scenarios.h"

namespace linux_sim {
namespace recovery {

enum Setting : unsigned int {
    S_GPU = 1, S_MEM = 2, S_POWER = 4, S_VF = 8, S_LOCK = 16, S_FAN = 32, S_ALL = 63
};
enum Scope { SCOPE_LEGACY, SCOPE_INCLUDED, SCOPE_REPLACE };
enum Event { EVENT_NONE, EVENT_SUSPEND, EVENT_RESTART };

inline const gc_sim::VirtualGpuDevice& gpu(const SimDaemonHost& h) { return h.world.gpus[0]; }

inline bool fan_is_manual_at(const SimDaemonHost& h, unsigned int fan, unsigned int duty) {
    return gpu(h).fans[fan].policy == NVML_FAN_POLICY_MANUAL &&
           gpu(h).fans[fan].targetDutyPct == duty;
}

inline DesiredSettings flatten_lock(const SimDaemonHost& h) {
    DesiredSettings d = make_base_desired();
    d.hasLock = true;
    d.lockMode = LOCK_MODE_FLATTEN;
    d.lockCi = 55;
    d.lockMHz = gpu(h).profile.stockBaseKHz[55] / 1000u + 45u;
    return d;
}

inline void set_scope(DesiredSettings* d, Scope scope) {
    d->applicationScope = scope == SCOPE_LEGACY ? DESIRED_SCOPE_LEGACY
        : scope == SCOPE_INCLUDED ? DESIRED_SCOPE_UPDATE_INCLUDED : DESIRED_SCOPE_REPLACE_PROFILE;
}

inline DesiredSettings single_edit(const SimDaemonHost& h, unsigned int setting) {
    DesiredSettings d = make_base_desired();
    switch (setting) {
        case S_GPU: d.hasGpuOffset = true; d.gpuOffsetMHz = 35; break;
        case S_MEM: d.hasMemOffset = true; d.memOffsetMHz = 250; break;
        case S_POWER: d.hasPowerLimit = true; d.powerLimitPct = 95; break;
        case S_VF: d.hasCurvePoint[40] = true;
            d.curvePointMHz[40] = gpu(h).profile.stockBaseKHz[40] / 1000u + 15u; break;
        case S_LOCK: d = flatten_lock(h); break;
        case S_FAN: d.hasFan = true; d.fanAuto = true; d.fanMode = FAN_MODE_AUTO; break;
        default: break;
    }
    return d;
}

inline void fail_writes(SimDaemonHost& h, unsigned int setting, bool on) {
    gc_sim::VirtualGpuDevice& g = h.world.gpus[0];
    if (setting == S_GPU) g.clockOffsetWriteFails = g.vfSetFails = on;
    if (setting == S_MEM) g.memOffsetWriteFails = on;
    if (setting == S_POWER) g.powerWriteFails = on;
    if (setting == S_LOCK || setting == S_VF) g.vfSetFails = on;
}

// Leaves the daemon with a manual fan the driver refuses to take back: the
// memory write fails, its rollback fails, and Auto is refused on the last fan.
inline int enter_fan_hold(SimDaemonHost& h, bool curve, int base) {
    h.reset_all();
    h.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 54, 25);
    if (!h.start_daemon()) return base;
    DesiredSettings d = flatten_lock(h);
    d.hasPowerLimit = true; d.powerLimitPct = 90;
    d.hasFan = true;
    d.fanMode = curve ? FAN_MODE_CURVE : FAN_MODE_FIXED;
    if (curve) d.fanCurve = make_safe_fan_curve(false, 3, 6);
    else d.fanPercent = 35;
    if (h.apply(d).status != SERVICE_STATUS_OK) return base + 1;
    h.step_time(4000);
    const unsigned int last = gpu(h).profile.fanCount - 1u;
    h.world.gpus[0].fans[last].autoRefused = true;
    fail_writes(h, S_MEM, true);
    const ServiceResponse failed = h.apply(single_edit(h, S_MEM));
    fail_writes(h, S_MEM, false);
    h.world.gpus[0].fans[last].autoRefused = false;
    if (failed.status == SERVICE_STATUS_OK || !fan_is_manual_at(h, last, 100) ||
        !fan_recovery_hold_published(failed.snapshot.fanFault) ||
        (failed.state.activeDesiredValid && fan_request_is_manual(failed.desired)))
        return base + 2;
    return 0;
}

// The emergency duty is physically in place, still owned, and still reported.
inline bool hold_intact(SimDaemonHost& h) {
    const ServiceResponse s = h.get_snapshot();
    return fan_is_manual_at(h, gpu(h).profile.fanCount - 1u, 100) &&
        h.ctl.fanOwnershipMarkerCommitted && linux_sim_rt::disk().hasFanMarker &&
        linux_daemon_fan_in_emergency_hold(h.ctl) &&
        fan_recovery_hold_published(s.snapshot.fanFault) &&
        s.snapshot.activeFanMode == FAN_MODE_FIXED && s.snapshot.activeFanFixedPercent == 100 &&
        !s.snapshot.fanCurveRuntimeActive && !s.snapshot.fanFixedRuntimeActive;
}

// An edit of anything but the fan keeps the emergency duty, whether its request
// carries the old fan (refused before any write) or leaves it out (applied).
inline int unrelated_edits_keep_hold(SimDaemonHost& h) {
    static const unsigned int edits[] = {S_POWER, S_MEM, S_GPU, S_VF};
    for (int curve = 0; curve < 2; ++curve) {
        for (unsigned int edit : edits) {
            for (int shape = 0; shape < 4; ++shape) {
                if (int rc = enter_fan_hold(h, curve != 0, 21300)) return rc;
                DesiredSettings d = single_edit(h, edit);
                const bool graphics = edit == S_GPU || edit == S_VF;
                if (shape < 2) set_scope(&d, SCOPE_LEGACY);
                if (shape == 2) set_scope(&d, SCOPE_INCLUDED);
                if (shape == 3) set_scope(&d, SCOPE_REPLACE);
                if (shape == 0) {
                    d.hasFan = true;
                    d.fanMode = curve ? FAN_MODE_CURVE : FAN_MODE_FIXED;
                    d.fanPercent = curve ? 0 : 35;
                    if (curve) d.fanCurve = make_safe_fan_curve(false, 3, 6);
                }
                const int writes = gpu(h).totalHardwareWrites;
                const ServiceResponse r = h.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI,
                                                  graphics && shape == 1);
                if (shape == 0) {
                    if (r.status == SERVICE_STATUS_OK || gpu(h).totalHardwareWrites != writes) return 21303;
                } else if (r.status != SERVICE_STATUS_OK) {
                    return 21304;
                }
                h.step_time(8000);
                if (!hold_intact(h)) return 21305;
                // Applied settings must be on the GPU although the fan is held.
                if (shape != 0 && edit == S_POWER && gpu(h).powerLimitMw != 237500u) return 21306;
                if (shape != 0 && edit == S_MEM && gpu(h).scalarMemOffsetP0EffMHz != 500) return 21307;

                // A crash loses the in-memory hold; the marker must still find
                // the fan.  Driver refuses once more, then accepts.
                const unsigned int last = gpu(h).profile.fanCount - 1u;
                h.world.gpus[0].fans[last].autoRefused = true;
                h.stop_daemon(false);
                if (!h.start_daemon()) return 21308;
                h.step_time(6000);
                if (!fan_is_manual_at(h, last, 100) || !h.ctl.fanOwnershipMarkerCommitted) return 21309;
                h.world.gpus[0].fans[last].autoRefused = false;
                h.stop_daemon(false);
                if (!h.start_daemon()) return 21310;
                h.step_time(6000);
                if (!gpu(h).all_fans_auto() || h.ctl.fanOwnershipMarkerCommitted ||
                    linux_sim_rt::disk().hasFanMarker) return 21311;
                h.stop_daemon(true);
            }
        }
    }
    return 0;
}

// Only these end a hold, and each does what it says.
inline int deliberate_choices_end_hold(SimDaemonHost& h) {
    for (int curve = 0; curve < 2; ++curve) {
        const unsigned int last = 1u;
        // Auto: the driver takes the fan, the marker goes.
        if (int rc = enter_fan_hold(h, curve != 0, 21320)) return rc;
        if (h.apply(single_edit(h, S_FAN)).status != SERVICE_STATUS_OK || !gpu(h).all_fans_auto() ||
            h.ctl.fanOwnershipMarkerCommitted || linux_daemon_fan_in_emergency_hold(h.ctl)) return 21323;
        // The old manual fan must not come back once everything is confirmed.
        if (h.apply(single_edit(h, S_MEM)).status != SERVICE_STATUS_OK) return 21324;
        // The limit of the failed change went with it, so nothing stays open.
        if (h.ctl.stateUncertain || linux_daemon_unverified_domains(h.ctl) || gpu(h).pinActive) return 21324;
        h.step_time(8000);
        if (!gpu(h).all_fans_auto()) return 21325;
        h.stop_daemon(true);

        // Auto that the driver still refuses keeps the hold.
        if (int rc = enter_fan_hold(h, curve != 0, 21330)) return rc;
        h.world.gpus[0].fans[last].autoRefused = true;
        (void)h.apply(single_edit(h, S_FAN));
        h.step_time(4000);
        if (!hold_intact(h)) return 21333;
        h.world.gpus[0].fans[last].autoRefused = false;

        // A chosen manual fan waits until the failed setting is confirmed too.
        DesiredSettings manual = make_base_desired();
        manual.hasFan = true; manual.fanMode = FAN_MODE_FIXED; manual.fanPercent = 45;
        h.applyFlags = SERVICE_REQUEST_FLAG_FAN_RECOVERY;
        const int writes = gpu(h).totalHardwareWrites;
        const bool refused = h.apply(manual).status != SERVICE_STATUS_OK;
        if (!refused || gpu(h).totalHardwareWrites != writes || !hold_intact(h)) return 21334;
        manual.hasMemOffset = true; manual.memOffsetMHz = 125;
        const ServiceResponse taken = h.apply(manual);
        h.applyFlags = 0;
        h.step_time(8000);
        if (taken.status != SERVICE_STATUS_OK || !fan_is_manual_at(h, last, 45) ||
            linux_daemon_fan_in_emergency_hold(h.ctl) || h.ctl.stateUncertain ||
            taken.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE ||
            !h.ctl.fanOwnershipMarkerCommitted) return 21335;
        h.stop_daemon(true);

        // Reset.
        if (int rc = enter_fan_hold(h, curve != 0, 21340)) return rc;
        if (h.reset_gpu().status != SERVICE_STATUS_OK || !gpu(h).all_fans_auto() ||
            h.ctl.stateUncertain || h.ctl.fanOwnershipMarkerCommitted) return 21343;
        h.stop_daemon(true);
    }
    return 0;
}

// Which settings a repair request writes, from the documented request rules.
inline unsigned int model_written(unsigned int repair, Scope scope, bool resetBaseline,
                                  unsigned int owned, unsigned int failed) {
    unsigned int w = repair == S_LOCK ? (unsigned)(S_LOCK | S_VF) : repair;
    if (resetBaseline) return w | S_GPU | S_VF | S_LOCK;
    if (scope == SCOPE_REPLACE) return w | owned;  // releases what the old profile set
    if (scope == SCOPE_INCLUDED && repair == S_GPU && (owned & S_LOCK)) w |= S_LOCK | S_VF;
    // One or a few points say nothing about a curve a failed write left behind.
    if (scope == SCOPE_INCLUDED && (failed & S_VF)) w &= ~(unsigned)S_VF;
    return w;
}

inline unsigned int published(gc_u32 domains) {
    unsigned int s = 0;
    if (domains & SERVICE_MUTATION_DOMAIN_GPU_OFFSET) s |= S_GPU;
    if (domains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) s |= S_MEM;
    if (domains & SERVICE_MUTATION_DOMAIN_POWER) s |= S_POWER;
    if (domains & SERVICE_MUTATION_DOMAIN_VF_CURVE) s |= S_VF;
    if (domains & SERVICE_MUTATION_DOMAIN_LOCK) s |= S_LOCK;
    if (domains & SERVICE_MUTATION_DOMAIN_FAN) s |= S_FAN;
    return s;
}

inline bool at_stock(const SimDaemonHost& h) {
    const gc_sim::VirtualGpuDevice& g = gpu(h);
    for (int i = 0; i < VF_NUM_POINTS; ++i) if (g.rawControlDelta[i]) return false;
    return g.powerLimitMw == g.profile.powerDefaultMw && !g.scalarMemOffsetP0EffMHz &&
           !g.scalarMemOffsetGlobalEffMHz && !g.scalarGpuOffsetP0MHz && !g.pinActive;
}

// Every failed setting x what happens next x every repair x request shape.
// While anything is unconfirmed, a later resume writes nothing at all.
inline int unverified_settings_matrix(SimDaemonHost& h) {
    static const unsigned int failures[] = {S_GPU, S_MEM, S_POWER, S_LOCK};
    static const unsigned int repairs[] = {S_GPU, S_MEM, S_POWER, S_LOCK, S_FAN};
    int cases = 0, repaired = 0, limits = 0;
    for (unsigned int failure : failures)
    for (int event = EVENT_NONE; event <= EVENT_RESTART; ++event)
    for (unsigned int repair : repairs)
    for (int scope = SCOPE_LEGACY; scope <= SCOPE_REPLACE; ++scope) {
        const bool graphics = repair == S_GPU || repair == S_LOCK;
        const bool resetBaseline = graphics && scope == SCOPE_LEGACY;
        const int where = 21400;
        h.reset_all();
        h.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 44, 25);
        if (!h.start_daemon()) return where;
        DesiredSettings base = flatten_lock(h);
        base.hasPowerLimit = true; base.powerLimitPct = 90;
        base.hasMemOffset = true; base.memOffsetMHz = 125;
        if (h.apply(base, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK) return where + 1;
        unsigned int owned = S_LOCK | S_VF | S_POWER | S_MEM;

        DesiredSettings bad = single_edit(h, failure);
        if (failure == S_LOCK) bad.lockMHz -= 30u;
        fail_writes(h, failure, true);
        const ServiceResponse failed = h.apply(bad, nullptr, SERVICE_APPLY_ORIGIN_GUI, failure == S_LOCK);
        fail_writes(h, failure, false);
        if (failed.status == SERVICE_STATUS_OK || !h.ctl.stateUncertain) {
            std::fprintf(stderr, "recovery matrix: failure=%u status=%u uncertain=%d: %s\n", failure,
                         (unsigned)failed.status, h.ctl.stateUncertain ? 1 : 0, failed.message);
            return where + 2;
        }
        const unsigned int failedSettings = failure == S_LOCK
            ? (unsigned)(S_LOCK | S_VF | S_GPU) : failure;  // its baseline reset touches the offset too
        unsigned int unconfirmed = failedSettings;
        unsigned int uncertain = failedSettings;
        if (event == EVENT_SUSPEND) {
            h.world.suspend_for(30000ull, 30, true);
            if (h.resume_restore().status == SERVICE_STATUS_OK || !at_stock(h)) return where + 3;
            unconfirmed |= owned;
            uncertain |= owned;
        } else if (event == EVENT_RESTART) {
            h.stop_daemon(false);
            if (!h.start_daemon()) return where + 4;
            unconfirmed = uncertain = S_ALL;
            owned = 0;
        }
        // The clock limit a failed change leaves behind is named for as long as it stays.
        const bool limit = !(unconfirmed & S_LOCK) && gpu(h).pinActive;
        if (published(h.get_snapshot().state.unverifiedDomains) != (unconfirmed | (limit ? S_LOCK : 0u))) return where + 5;

        DesiredSettings fix = single_edit(h, repair);
        set_scope(&fix, (Scope)scope);
        const int before = gpu(h).totalHardwareWrites;
        const ServiceResponse fixedUp = h.apply(fix, nullptr, SERVICE_APPLY_ORIGIN_GUI, resetBaseline);
        // After a restart nobody owns the curve that is still on the GPU, so an
        // offset may not be stacked on it.  Refusing must change nothing.
        if (event == EVENT_RESTART && repair == S_GPU && scope == SCOPE_INCLUDED) {
            if (fixedUp.status == SERVICE_STATUS_OK || gpu(h).totalHardwareWrites != before ||
                published(fixedUp.state.unverifiedDomains) != unconfirmed) return where + 14;
            if (h.reset_gpu().status != SERVICE_STATUS_OK || h.ctl.stateUncertain || !at_stock(h)) return where + 13;
            h.stop_daemon(true);
            ++cases;
            continue;
        }
        if (fixedUp.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "recovery matrix: repair refused failure=%u event=%d repair=%u scope=%d: %s\n",
                         failure, event, repair, scope, fixedUp.message);
            return where + 6;
        }
        unconfirmed &= ~model_written(repair, (Scope)scope, resetBaseline, owned, uncertain);
        if (limit && gpu(h).pinActive) { unconfirmed |= S_LOCK; ++limits; }
        const unsigned int now = published(fixedUp.state.unverifiedDomains);
        if (now != unconfirmed || (h.ctl.stateUncertain != (unconfirmed != 0))) {
            std::fprintf(stderr, "recovery matrix: failure=%u event=%d repair=%u scope=%d: "
                         "unconfirmed=0x%x expected=0x%x\n", failure, event, repair, scope, now, unconfirmed);
            return where + 7;
        }
        // The published reason names what is missing.
        if (unconfirmed && !std::strstr(fixedUp.snapshot.health.detail, "not confirmed")) return where + 8;

        h.world.suspend_for(30000ull, 30, true);
        const int writes = gpu(h).totalHardwareWrites;
        const ServiceResponse resumed = h.resume_restore();
        if (unconfirmed) {
            if (resumed.status == SERVICE_STATUS_OK || !at_stock(h) ||
                gpu(h).totalHardwareWrites != writes) return where + 9;
            // Not even a restart may forget it.
            h.stop_daemon(false);
            if (!h.start_daemon() || !h.ctl.stateUncertain || !at_stock(h)) return where + 10;
        } else {
            ++repaired;
            if (resumed.status != SERVICE_STATUS_OK) return where + 11;
            const DesiredSettings& a = h.ctl.activeDesired;
            const unsigned int wantPower = a.hasPowerLimit
                ? gpu(h).profile.powerDefaultMw / 100u * (unsigned)a.powerLimitPct : gpu(h).profile.powerDefaultMw;
            if (gpu(h).powerLimitMw != wantPower ||
                gpu(h).scalarMemOffsetP0EffMHz != (a.hasMemOffset ? a.memOffsetMHz * 2 : 0)) return where + 12;
        }
        if (h.reset_gpu().status != SERVICE_STATUS_OK || h.ctl.stateUncertain ||
            h.get_snapshot().state.unverifiedDomains || !at_stock(h)) return where + 13;
        h.stop_daemon(true);
        ++cases;
    }
    // Both branches must have run, or the matrix proves nothing.
    return cases == 180 && repaired >= 15 && repaired <= 150 && limits > 0 ? 0 : 21415;
}

// A resume that could not reach the GPU loses the settings without a failed
// write.  A partial Apply afterwards must not claim the rest is in place.
inline int lost_settings_after_failed_resume(SimDaemonHost& h) {
    h.reset_all();
    h.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 44, 25);
    if (!h.start_daemon()) return 21420;
    DesiredSettings base = flatten_lock(h);
    base.hasPowerLimit = true; base.powerLimitPct = 90;
    if (h.apply(base, nullptr, SERVICE_APPLY_ORIGIN_GUI, true).status != SERVICE_STATUS_OK) return 21421;
    h.world.suspend_for(30000ull, 30, true);
    h.world.gpus[0].gpuLost = true;
    if (h.resume_restore().status == SERVICE_STATUS_OK) return 21422;
    h.world.gpus[0].gpuLost = false;
    if (h.ctl.stateUncertain) return 0;  // reached a write: covered by the matrix
    if (published(h.get_snapshot().state.unverifiedDomains) != (S_LOCK | S_VF | S_POWER)) return 21423;
    if (h.apply(single_edit(h, S_MEM)).status != SERVICE_STATUS_OK) return 21424;
    if (!h.ctl.stateUncertain ||
        published(h.get_snapshot().state.unverifiedDomains) != (S_LOCK | S_VF | S_POWER)) return 21425;
    h.world.suspend_for(30000ull, 30, true);
    if (h.resume_restore().status == SERVICE_STATUS_OK || !at_stock(h)) return 21426;
    h.stop_daemon(true);
    return 0;
}

// The same with a fan curve: it keeps running after the failed resume, and an
// unrelated Apply must not leave the fan standing at its last speed.
inline int fan_curve_survives_lost_settings(SimDaemonHost& h) {
    h.reset_all();
    h.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 44, 25);
    if (!h.start_daemon()) return 21427;
    gc_sim::VirtualGpuDevice& g = h.world.gpus[0];
    g.set_workload(330, 90, 60);
    h.step_time(300000);
    // A flatten that just fits the warm curve does not fit the cold one after
    // the suspend: the restore refuses it before it writes anything.
    DesiredSettings base = flatten_lock(h);
    base.hasGpuOffset = true; base.gpuOffsetMHz = 52;
    base.lockMHz = (unsigned int)(((long long)g.profile.stockBaseKHz[54] + g.compute_thermal_boost_shift_khz()) / 1000 + 52 + 4);
    base.hasPowerLimit = true; base.powerLimitPct = 90;
    base.hasFan = true; base.fanAuto = false; base.fanMode = FAN_MODE_CURVE;
    fan_curve_set_default(&base.fanCurve);
    if (h.apply(base).status != SERVICE_STATUS_OK) return 21427;
    h.world.suspend_for(30000ull, 25, true);
    if (h.resume_restore().status == SERVICE_STATUS_OK || h.ctl.stateUncertain) return 21427;
    h.step_time(20000);
    for (int round = 0; round < 2; ++round) {
        if (h.apply(single_edit(h, S_MEM)).status != SERVICE_STATUS_OK) return 21428;
        g.set_workload(round ? 60 : 330, 90, 60);
        const unsigned int before = g.fans[0].targetDutyPct;
        h.step_time(120000);
        // Nobody drives a fan that is manual and does not move with the heat.
        if (g.fans[0].policy == NVML_FAN_POLICY_MANUAL && g.fans[0].targetDutyPct == before) {
            std::fprintf(stderr, "lost settings: fan stands at %u%% at %d C (round %d)\n", before, g.reported_sensor_temp_c(), round);
            return 21429;
        }
    }
    if (g.fans[0].policy != NVML_FAN_POLICY_MANUAL) return 21427;  // the curve must have run, or this proves nothing
    h.stop_daemon(true);
    return 0;
}

// What a real wake-up does besides one tidy resume request: the request comes
// twice, comes before the driver answers, or the daemon was restarted while the
// machine slept.  The settings are back afterwards, once, and never doubled.
inline int untidy_wakeups(SimDaemonHost& h) {
    enum Case { TWICE, DRIVER_LATE, RESTARTED_ASLEEP, SLEPT_AGAIN, CASES };
    for (const gc_sim::SimGpuProfile& profile : {gc_sim::make_blackwell_gb205_profile(1), gc_sim::make_turing_tu102_profile(1)})
    for (int c = 0; c < CASES; ++c) {
        h.reset_all();
        h.world.add_gpu(profile, 44, 25);
        if (!h.start_daemon()) return 21480;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 45;
        d.hasMemOffset = true; d.memOffsetMHz = 200;
        d.hasPowerLimit = true; d.powerLimitPct = 90;
        d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 55;
        if (h.apply(d).status != SERVICE_STATUS_OK) return 21481;
        gc_sim::VirtualGpuDevice& g = h.world.gpus[0];
        if (c == RESTARTED_ASLEEP) h.stop_daemon(false);
        h.world.suspend_for(30000ull, 30, true);
        if (c == DRIVER_LATE) {
            g.gpuLost = true;
            const int writes = g.totalHardwareWrites;
            if (h.resume_restore().status == SERVICE_STATUS_OK || g.totalHardwareWrites != writes) return 21482;
            g.gpuLost = false;
        } else if (c == SLEPT_AGAIN) {
            if (h.resume_restore().status != SERVICE_STATUS_OK) return 21483;
            h.world.suspend_for(30000ull, 30, true);
        } else if (c == RESTARTED_ASLEEP && !h.start_daemon()) return 21484;
        ServiceResponse r = h.resume_restore();
        if (c == DRIVER_LATE && r.status != SERVICE_STATUS_OK) {
            // Refusing is allowed, but then an ordinary Apply has to bring them back.
            r = h.apply(d);
        }
        if (r.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "untidy wake-up %d on %s: %s\n", c, g.profile.name, r.message);
            return 21485;
        }
        if (c == TWICE && h.resume_restore().status != SERVICE_STATUS_OK) return 21486;
        h.step_time(5000);
        for (const int ci : {40, 55})
            if (std::abs(gc_sim::ref_effective_gpu_offset_mhz_at(g, ci) - 45) > 17) {
                std::fprintf(stderr, "untidy wake-up %d on %s: point %d has %d MHz\n", c, g.profile.name, ci,
                             gc_sim::ref_effective_gpu_offset_mhz_at(g, ci));
                return 21487;
            }
        if (g.scalarMemOffsetP0EffMHz != 400 || g.powerLimitMw != g.profile.powerDefaultMw / 100u * 90u) return 21488;
        if (g.fans[0].policy != NVML_FAN_POLICY_MANUAL || g.fans[0].targetDutyPct != 55) return 21489;
        if (h.reset_gpu().status != SERVICE_STATUS_OK || !at_stock(h)) return 21490;
        h.stop_daemon(true);
    }
    return 0;
}

// Two clients.  An editor's Apply is bound to the settings it was shown.
inline int stale_editor_is_refused(SimDaemonHost& h) {
    h.reset_all();
    h.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 44, 25);
    if (!h.start_daemon()) return 21430;
    if (h.apply(single_edit(h, S_POWER)).status != SERVICE_STATUS_OK) return 21431;
    const gc_u64 seen = h.get_snapshot().state.controlRevision;
    if (!seen || h.get_snapshot().state.controlRevision != seen) return 21432;
    // Telemetry, temperature and time are not setting changes.
    h.step_time(20000);
    if (h.get_snapshot().state.controlRevision != seen) return 21433;
    DesiredSettings other = make_base_desired();
    other.hasPowerLimit = true; other.powerLimitPct = 92;
    if (h.apply(other).status != SERVICE_STATUS_OK) return 21434;
    if (h.get_snapshot().state.controlRevision == seen) return 21435;
    DesiredSettings stale = single_edit(h, S_MEM);
    stale.hasPowerLimit = true; stale.powerLimitPct = 95;
    const int writes = gpu(h).totalHardwareWrites;
    h.expectedControlRevision = seen;
    const ServiceResponse refused = h.apply(stale);
    h.expectedControlRevision = 0;
    if (refused.status != SERVICE_STATUS_STALE_STATE || gpu(h).totalHardwareWrites != writes ||
        gpu(h).powerLimitMw != 230000u || h.ctl.activeDesired.powerLimitPct != 92) return 21436;
    h.expectedControlRevision = refused.state.controlRevision;
    const bool ok = h.apply(single_edit(h, S_MEM)).status == SERVICE_STATUS_OK;
    h.expectedControlRevision = 0;
    if (!ok || gpu(h).powerLimitMw != 230000u || gpu(h).scalarMemOffsetP0EffMHz != 500) return 21437;
    h.stop_daemon(true);
    return 0;
}

// The driver takes the fan back without being asked by us: every fan is Auto
// after a suspend or a reset.  Hold, marker, fault, unconfirmed settings and
// published state must agree on that at once -- and must not when it is not so.
inline int driver_took_the_fan_back(SimDaemonHost& h) {
    enum Case { SUSPEND_THEN_APPLY, SUSPEND_THEN_RESUME, SUSPEND_THEN_FAILED_APPLY, HANDBACK_REFUSED,
                NO_POLICY_GETTER, ONE_FAN_ONLY, DAEMON_RESTART, FRESH_CHOICE, CASES };
    for (int curve = 0; curve < 2; ++curve)
    for (int c = 0; c < CASES; ++c) {
        if (int rc = enter_fan_hold(h, curve != 0, 21440)) return rc;
        gc_sim::VirtualGpuDevice& g = h.world.gpus[0];
        const gc_u32 oldSerial = h.ctl.fanFault.serial;
        // An unrelated Apply first: the fan itself is what stays unconfirmed.
        if (h.apply(single_edit(h, S_MEM)).status != SERVICE_STATUS_OK || !hold_intact(h) ||
            !(h.get_snapshot().state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_FAN)) return 21441;
        const bool stillHeld = c == HANDBACK_REFUSED || c == ONE_FAN_ONLY || c == NO_POLICY_GETTER;
        if (c == ONE_FAN_ONLY) g.fans[0].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        else if (c != HANDBACK_REFUSED) h.world.suspend_for(30000ull, 44, true);
        nvmlReturn_t (*getter)(nvmlDevice_t, unsigned int, unsigned int*) = h.ctl.gpu.nvml.getFanControlPolicy;
        if (c == NO_POLICY_GETTER) h.ctl.gpu.nvml.getFanControlPolicy = nullptr;
        const unsigned int duty = g.fans[1].targetDutyPct;
        ServiceResponse r = {};
        if (c == SUSPEND_THEN_RESUME) {
            (void)h.resume_restore();
            r = h.get_snapshot();
        } else if (c == DAEMON_RESTART) {
            h.stop_daemon(false);
            if (!h.start_daemon()) return 21442;
            h.step_time(6000);
            r = h.get_snapshot();
        } else if (c == SUSPEND_THEN_FAILED_APPLY) {
            fail_writes(h, S_POWER, true);
            r = h.apply(single_edit(h, S_POWER));
            fail_writes(h, S_POWER, false);
            if (r.status == SERVICE_STATUS_OK) return 21443;
        } else if (c == FRESH_CHOICE) {
            DesiredSettings manual = flatten_lock(h);
            manual.hasPowerLimit = true; manual.powerLimitPct = 95;
            manual.hasMemOffset = true; manual.memOffsetMHz = 125;
            manual.hasFan = true; manual.fanMode = FAN_MODE_FIXED; manual.fanPercent = 45;
            // Nothing is held any more, so a manual fan needs no answer to it.
            r = h.apply(manual);
            if (r.status != SERVICE_STATUS_OK || !fan_is_manual_at(h, 1u, 45) || h.ctl.stateUncertain ||
                !h.ctl.fanOwnershipMarkerCommitted || fan_recovery_hold_published(r.snapshot.fanFault)) return 21444;
            h.stop_daemon(true);
            continue;
        } else {
            r = h.apply(single_edit(h, S_POWER));
            if (r.status != SERVICE_STATUS_OK) return 21445;
        }
        h.ctl.gpu.nvml.getFanControlPolicy = getter;
        if (stillHeld) {
            if (!linux_daemon_fan_in_emergency_hold(h.ctl) || !h.ctl.fanOwnershipMarkerCommitted ||
                !fan_recovery_hold_published(r.snapshot.fanFault) || r.snapshot.fanFault.serial != oldSerial ||
                !(r.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_FAN) ||
                g.fans[1].targetDutyPct != duty) return 21446;
        } else {
            if (!gpu(h).all_fans_auto() || linux_daemon_fan_in_emergency_hold(h.ctl) ||
                h.ctl.fanOwnershipMarkerCommitted || linux_sim_rt::disk().hasFanMarker ||
                fan_recovery_hold_published(r.snapshot.fanFault) ||
                r.snapshot.activeFanMode != FAN_MODE_AUTO) return 21447;
            if (c != DAEMON_RESTART && (r.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_FAN)) return 21448;
            // The manual fan that stopped with the failure stays stopped.
            h.step_time(12000);
            if (!gpu(h).all_fans_auto()) return 21449;
        }
        h.stop_daemon(true);
    }
    return 0;
}

// A choice answers the failure it was made for, not a later one.
inline int answers_belong_to_one_failure(SimDaemonHost& h) {
    for (int curve = 0; curve < 2; ++curve) {
        if (int rc = enter_fan_hold(h, curve != 0, 21450)) return rc;
        DesiredSettings manual = make_base_desired();
        manual.hasMemOffset = true; manual.memOffsetMHz = 125;
        manual.hasFan = true;
        manual.fanMode = curve ? FAN_MODE_CURVE : FAN_MODE_FIXED;
        manual.fanPercent = curve ? 0 : 39;
        if (curve) manual.fanCurve = make_safe_fan_curve(false, 3, 6);
        const gc_u32 first = h.ctl.fanFault.serial;
        h.world.gpus[0].fans[1].autoRefused = true;
        fail_writes(h, S_MEM, true);
        (void)h.apply(single_edit(h, S_MEM));
        fail_writes(h, S_MEM, false);
        const gc_u32 second = h.ctl.fanFault.serial;
        if (second == first || !hold_intact(h)) return 21451;
        h.applyFlags = SERVICE_REQUEST_FLAG_FAN_RECOVERY;
        h.answeredFanFault = first;
        const int writes = gpu(h).totalHardwareWrites;
        for (int again = 0; again < 2; ++again)
            if (h.apply(manual).status == SERVICE_STATUS_OK || gpu(h).totalHardwareWrites != writes ||
                h.ctl.fanFault.serial != second || !hold_intact(h)) return 21452;
        h.answeredFanFault = second;
        const bool ok = h.apply(manual).status == SERVICE_STATUS_OK;
        h.applyFlags = 0;
        h.world.gpus[0].fans[1].autoRefused = false;
        if (!ok || linux_daemon_fan_in_emergency_hold(h.ctl)) return 21453;
        h.stop_daemon(true);
    }
    return 0;
}

}  // namespace recovery

inline int run_suite_failure_recovery(SimDaemonHost& host) {
    if (int rc = recovery::unrelated_edits_keep_hold(host)) return rc;
    if (int rc = recovery::deliberate_choices_end_hold(host)) return rc;
    if (int rc = recovery::unverified_settings_matrix(host)) return rc;
    if (int rc = recovery::lost_settings_after_failed_resume(host)) return rc;
    if (int rc = recovery::fan_curve_survives_lost_settings(host)) return rc;
    if (int rc = recovery::untidy_wakeups(host)) return rc;
    if (int rc = recovery::driver_took_the_fan_back(host)) return rc;
    if (int rc = recovery::answers_belong_to_one_failure(host)) return rc;
    return recovery::stale_editor_is_refused(host);
}

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_RECOVERY_SCENARIOS_H
