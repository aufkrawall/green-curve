// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_recovery_scenarios.h -- suite 11 of windows_full_sim_fixture.cpp
// (17400-17499).  Sends the service request shapes that no window sends: every
// scope, with and without a fan, while a fan is held at its emergency duty, and
// every way an owned GPU offset has to outlive a reset or a suspend.

#ifndef GREEN_CURVE_TESTS_WINDOWS_RECOVERY_SCENARIOS_H
#define GREEN_CURVE_TESTS_WINDOWS_RECOVERY_SCENARIOS_H
#if defined(_WIN32)

#include "windows_full_sim_scenarios_s2.h"

namespace win_sim {

inline bool win_hold_intact(SimServiceHost& host) {
    const gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
    const ServiceResponse s = host.get_snapshot();
    return gpu.fans[gpu.profile.fanCount - 1u].policy == NVML_FAN_POLICY_MANUAL &&
        gpu.fans[gpu.profile.fanCount - 1u].targetDutyPct == 100u &&
        s.snapshot.activeFanMode == FAN_MODE_FIXED && s.snapshot.activeFanFixedPercent == 100 &&
        s.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
        s.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO;
}

GC_NOINLINE inline int win_enter_hold(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 52, 25);
    WIN_SIM_CHECK(host.start_service(), 17400, "start failed");
    DesiredSettings fan = make_base_desired();
    fan.hasFan = true; fan.fanAuto = false; fan.fanMode = FAN_MODE_FIXED; fan.fanPercent = 40;
    WIN_SIM_CHECK(host.apply(fan, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status ==
                  SERVICE_STATUS_OK, 17400, "manual fan failed");
    host.world.gpus[0].fans[host.world.gpus[0].profile.fanCount - 1u].autoRefused = true;
    host.world.faultScheduler.clear_rules();
    host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
        gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
    DesiredSettings mem = make_base_desired();
    mem.hasMemOffset = true; mem.memOffsetMHz = 450;
    (void)host.apply(mem, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
    host.world.faultScheduler.clear_rules();
    WIN_SIM_CHECK(win_hold_intact(host), 17401, "no emergency duty after the failed Apply");
    return 0;
}

// Scope x setting.  None of them is a fan choice, so none may end the hold, and
// a crash afterwards still has to find the fan.
GC_NOINLINE inline int win_scoped_requests_keep_the_hold(SimServiceHost& host) {
    enum { POWER, MEMORY, OFFSET, POINTS, SETTINGS };
    const gc_u32 scopes[] = {DESIRED_SCOPE_LEGACY, DESIRED_SCOPE_UPDATE_INCLUDED, DESIRED_SCOPE_REPLACE_PROFILE,
                             DESIRED_SCOPE_UPDATE_INCLUDED | DESIRED_SCOPE_REPLACE_VF_POINTS};
    for (gc_u32 scope : scopes)
    for (int setting = POWER; setting < SETTINGS; ++setting) {
        if ((scope & DESIRED_SCOPE_REPLACE_VF_POINTS) && setting != POINTS) continue;
        if (int rc = win_enter_hold(host)) return rc;
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        DesiredSettings d = make_base_desired();
        d.applicationScope = scope;
        if (setting == POWER) { d.hasPowerLimit = true; d.powerLimitPct = 95; }
        if (setting == MEMORY) { d.hasMemOffset = true; d.memOffsetMHz = 250; }
        if (setting == OFFSET) { d.hasGpuOffset = true; d.gpuOffsetMHz = 45; d.gpuOffsetExcludeLowCount = 50; }
        if (setting == POINTS) {
            d.hasCurvePoint[70] = true;
            d.curvePointMHz[70] = (unsigned)(effective_stock_khz(gpu, 70) / 1000);
        }
        const ServiceResponse r = host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 17403, r.message);
        host.step_time(8000);
        WIN_SIM_CHECK(win_hold_intact(host), 17404, "a request without a fan ended the emergency duty");
        WIN_SIM_CHECK(setting != POWER || gpu.powerLimitMw == gpu.profile.powerDefaultMw / 100u * 95u, 17405, "power was not applied");
        WIN_SIM_CHECK(setting != MEMORY || gpu.scalarMemOffsetP0EffMHz == 500, 17405, "memory was not applied");
        const unsigned int last = gpu.profile.fanCount - 1u;
        WIN_SIM_CHECK(host.restart_service_process(false), 17406, "restart failed");
        host.step_time(3000);
        WIN_SIM_CHECK(host.world.gpus[0].fans[last].policy == NVML_FAN_POLICY_MANUAL &&
                      host.world.gpus[0].fans[last].targetDutyPct == 100u, 17407,
                      "a crash after the Apply lost track of the fan");
        host.world.gpus[0].fans[last].autoRefused = false;
        WIN_SIM_CHECK(host.restart_service_process(false), 17408, "second restart failed");
        host.step_time(6000);
        WIN_SIM_CHECK(host.world.gpus[0].all_fans_auto(), 17409, "the fan was not handed back");
    }
    return 0;
}

// The old manual fan is refused before any write, whatever carries it.
GC_NOINLINE inline int win_unmarked_fan_is_refused(SimServiceHost& host) {
    for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED,
                               (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE}) {
        if (int rc = win_enter_hold(host)) return rc;
        DesiredSettings d = make_base_desired();
        d.applicationScope = scope;
        d.hasPowerLimit = true; d.powerLimitPct = 95;
        d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 40;
        const int writes = host.world.gpus[0].totalHardwareWrites;
        const ServiceResponse r = host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        WIN_SIM_CHECK(r.status != SERVICE_STATUS_OK && host.world.gpus[0].totalHardwareWrites == writes,
                      17410, "an unmarked manual fan was accepted during the emergency duty");
        WIN_SIM_CHECK(win_hold_intact(host), 17411, "the refusal changed the fan");
    }
    return 0;
}

inline int win_offset_at(const gc_sim::VirtualGpuDevice& gpu, int ci) {
    return (vf_graphics_offset_khz(gpu.profile.backend, gpu.rawControlDelta[ci]) +
            gpu.active_scalar_gpu_offset_mhz() * 1000) / 1000;
}

GC_NOINLINE inline int win_offset_outlives_reset_and_suspend(SimServiceHost& host) {
    const gc_sim::SimGpuProfile profiles[] = {
        gc_sim::make_pascal_gp102_profile(1), gc_sim::make_turing_tu102_profile(1),
        gc_sim::make_ampere_ga102_profile(1), gc_sim::make_lovelace_ad102_profile(1),
        gc_sim::make_blackwell_gb205_profile(1)};
    for (const gc_sim::SimGpuProfile& profile : profiles)
    for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED,
                               (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE})
    for (const int exclude : {0, 10})
    for (const int mhz : {-30, 6}) {  // a small one is easily taken for stock
        const auto start = [&] {
            host.reset_all();
            host.world.add_gpu(profile, 40, 25);
            if (!host.start_service()) return false;
            DesiredSettings d = make_base_desired();
            d.applicationScope = scope;
            d.hasGpuOffset = true; d.gpuOffsetMHz = mhz; d.gpuOffsetExcludeLowCount = exclude;
            return host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK;
        };
        const auto on_gpu = [&] {
            const gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
            return win_offset_at(gpu, 30) == mhz && win_offset_at(gpu, 5) == (exclude ? 0 : mhz) &&
                g_serviceHasActiveDesired && g_serviceActiveDesired.hasGpuOffset &&
                g_serviceActiveDesired.gpuOffsetMHz == mhz && g_serviceActiveDesired.gpuOffsetExcludeLowCount == exclude;
        };
        WIN_SIM_CHECK(start() && on_gpu(), 17420, "the offset was not applied");
        host.suspend_and_resume(30000ull, 30, true);
        WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_APPLIED && on_gpu(), 17421,
                      "the offset is reported after a suspend but not on the GPU");
        // Another program cleared it: applying the same value again has to write.
        DesiredSettings again = make_base_desired();
        again.applicationScope = scope;
        again.hasGpuOffset = true; again.gpuOffsetMHz = mhz; again.gpuOffsetExcludeLowCount = exclude;
        for (const bool afterReading : {false, true}) {
            const auto clear = [&] { host.world.gpus[0].reset_hardware_to_stock(); };
            if (afterReading) host.beforeRequest = clear;
            else clear();
            WIN_SIM_CHECK(host.apply(again, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status ==
                          SERVICE_STATUS_OK && on_gpu(), 17422, "an Apply trusted an old offset reading");
        }

        // A lock with a baseline reset leaves the offset out and keeps it.
        WIN_SIM_CHECK(start(), 17423, "the offset was not applied again");
        const int anchor = profile.family == GPU_FAMILY_PASCAL ? 35 : 55;
        DesiredSettings lock = make_base_desired();
        lock.hasLock = true; lock.lockMode = LOCK_MODE_FLATTEN; lock.lockCi = anchor;
        lock.lockMHz = profile.stockBaseKHz[anchor] / 1000u + 45u;
        const ServiceResponse r = host.apply(lock, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 17424, r.message);
        WIN_SIM_CHECK(on_gpu() && g_serviceActiveDesired.hasLock && g_serviceActiveDesired.lockCi == anchor, 17425,
                      "a lock-only reset dropped the offset it still reports");
    }
    return 0;
}

// After a failed Apply the curve is back at stock.  A GPU that cannot pin its
// clocks must not go on protecting a flatten that no longer exists.
GC_NOINLINE inline int win_failed_apply_forgets_the_lock(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_pascal_gp102_profile(1), 50, 25);
    WIN_SIM_CHECK(host.start_service(), 17430, "start failed");
    DesiredSettings lock = make_base_desired();
    lock.hasLock = true; lock.lockMode = LOCK_MODE_FLATTEN; lock.lockCi = 35; lock.lockMHz = 1551;
    WIN_SIM_CHECK(host.apply(lock, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status ==
                  SERVICE_STATUS_OK, 17430, "lock failed");
    lock.lockMHz = 4900;  // out of reach
    WIN_SIM_CHECK(host.apply(lock, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status !=
                  SERVICE_STATUS_OK && win_offset_at(host.world.gpus[0], 50) == 0, 17431, "the impossible lock was not undone");
    DesiredSettings mem = make_base_desired();
    mem.hasMemOffset = true; mem.memOffsetMHz = 100;
    const ServiceResponse r = host.apply(mem, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
    WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 17432, r.message);
    return 0;
}

// The mark answers one failure.  Sent for an earlier one, it changes nothing.
GC_NOINLINE inline int win_answers_belong_to_one_failure(SimServiceHost& host) {
    for (const int mode : {(int)FAN_MODE_FIXED, (int)FAN_MODE_CURVE}) {
        if (int rc = win_enter_hold(host)) return rc;
        const unsigned int first = g_serviceFanFault.serial;
        host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
            gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        DesiredSettings mem = make_base_desired();
        mem.hasMemOffset = true; mem.memOffsetMHz = 450;
        (void)host.apply(mem, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
        host.world.faultScheduler.clear_rules();
        const unsigned int second = g_serviceFanFault.serial;
        WIN_SIM_CHECK(win_hold_intact(host) && second != first, 17440, "no second failure");
        DesiredSettings fan = make_base_desired();
        fan.hasFan = true; fan.fanAuto = false; fan.fanMode = mode; fan.fanPercent = 39;
        if (mode == FAN_MODE_CURVE) fan.fanCurve = make_safe_curve(false);
        const int writes = host.world.gpus[0].totalHardwareWrites;
        host.answeredFanFault = first;
        for (int again = 0; again < 2; ++again) {
            const ServiceResponse r = host.apply(fan, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI,
                                                 false, SERVICE_REQUEST_FLAG_FAN_RECOVERY);
            WIN_SIM_CHECK(r.status != SERVICE_STATUS_OK && host.world.gpus[0].totalHardwareWrites == writes, 17441,
                          "an answer to an earlier failure was applied");
            WIN_SIM_CHECK(win_hold_intact(host) && g_serviceFanFault.serial == second, 17442,
                          "an answer to an earlier failure touched the hold");
        }
        host.answeredFanFault = 0;
        const ServiceResponse r = host.apply(fan, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI,
                                             false, SERVICE_REQUEST_FLAG_FAN_RECOVERY);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK && !fan_recovery_hold_published(g_serviceFanFault), 17443, r.message);
    }
    return 0;
}

// Built on settings that changed since: refused before the first write, and
// the answer carries what an editor needs to try again.
GC_NOINLINE inline int win_stale_editor_is_refused(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 44, 25);
    WIN_SIM_CHECK(host.start_service(), 17450, "start failed");
    const auto apply = [&](const DesiredSettings& d) {
        return host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
    };
    DesiredSettings power = make_base_desired();
    power.hasPowerLimit = true; power.powerLimitPct = 95;
    WIN_SIM_CHECK(apply(power).status == SERVICE_STATUS_OK, 17450, "setup");
    const gc_u64 seen = host.get_snapshot().state.controlRevision;
    host.step_time(20000);
    WIN_SIM_CHECK(seen && host.get_snapshot().state.controlRevision == seen, 17451, "the revision moved without a change");
    power.powerLimitPct = 92;
    WIN_SIM_CHECK(apply(power).status == SERVICE_STATUS_OK && host.get_snapshot().state.controlRevision != seen, 17452,
                  "a changed setting kept the revision");
    DesiredSettings stale = make_base_desired();
    stale.hasMemOffset = true; stale.memOffsetMHz = 250;
    stale.hasPowerLimit = true; stale.powerLimitPct = 95;
    const int writes = host.world.gpus[0].totalHardwareWrites;
    host.expectedControlRevision = seen;
    const ServiceResponse refused = apply(stale);
    host.expectedControlRevision = 0;
    WIN_SIM_CHECK(refused.status == SERVICE_STATUS_STALE_STATE && host.world.gpus[0].totalHardwareWrites == writes &&
                  refused.state.controlRevision && refused.state.controlRevision != seen &&
                  refused.desired.powerLimitPct == 92 && g_serviceActiveDesired.powerLimitPct == 92, 17453,
                  "a stale editor was written or not told the current state");
    stale.powerLimitPct = 92;
    host.expectedControlRevision = refused.state.controlRevision;
    const ServiceResponse merged = apply(stale);
    host.expectedControlRevision = 0;
    WIN_SIM_CHECK(merged.status == SERVICE_STATUS_OK && host.world.gpus[0].scalarMemOffsetP0EffMHz == 500, 17454, merged.message);
    return 0;
}

// Offset, curve and lock in every order, then a suspend that wakes warmer or
// colder.  Whatever the service does not call missing must be on the GPU, and
// what it cannot restore it must call missing -- until something writes it.
GC_NOINLINE inline int win_restore_after_temperature_change(SimServiceHost& host) {
    enum Shape { SELECTIVE_THEN_HARD, SELECTIVE_THEN_FLATTEN, UNIFORM_THEN_HARD, UNIFORM_THEN_FLATTEN, POINTS_AND_OFFSET, SHAPES };
    enum After { NOTHING, FAN_ONLY, MEMORY_ONLY, REPAIR, RESET_GPU, STANDBY_AGAIN, AFTERS };
    int restored = 0, impossible = 0;
    for (const bool tight : {false, true})
    for (int shape = 0; shape < SHAPES; ++shape)
    for (const bool coldWake : {true, false})
    for (int after = 0; after < AFTERS; ++after) {
        host.reset_all();
        const int before = coldWake ? 65 : 30, wake = coldWake ? 30 : 65;
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), before, 25);
        WIN_SIM_CHECK(host.start_service(), 17460, "start failed");
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        gpu.holdTemperatureMilliC = before * 1000;
        const auto apply = [&](const DesiredSettings& d, bool baseline) {
            return host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, baseline);
        };
        const auto pct = [&](int p) { return gpu.powerLimitMw == gpu.profile.powerDefaultMw / 100u * (unsigned)p; };
        DesiredSettings offset = make_base_desired();
        offset.hasGpuOffset = true; offset.gpuOffsetMHz = 66;
        offset.gpuOffsetExcludeLowCount = shape == SELECTIVE_THEN_HARD || shape == SELECTIVE_THEN_FLATTEN || shape == POINTS_AND_OFFSET ? 34 : 0;
        WIN_SIM_CHECK(apply(offset, false).status == SERVICE_STATUS_OK, 17460, "offset failed");
        DesiredSettings second = make_base_desired();
        second.hasPowerLimit = true; second.powerLimitPct = 105;
        const bool lock = shape != POINTS_AND_OFFSET, hard = shape == SELECTIVE_THEN_HARD || shape == UNIFORM_THEN_HARD;
        if (lock) {
            second.hasLock = true; second.lockCi = 55;
            second.lockMode = hard ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
            // `tight` sits right above the point below it, at this temperature.
            static VFCurvePoint live[VF_NUM_POINTS];
            gpu.evaluate_live_curve(live, nullptr, nullptr);
            second.lockMHz = tight ? live[54].freq_kHz / 1000u : live[55].freq_kHz / 1000u + 60u;
        } else {
            second.hasCurvePoint[70] = true;
            second.curvePointMHz[70] = (unsigned)(effective_stock_khz(gpu, 70) / 1000) + 90u;
        }
        const ServiceResponse set = apply(second, lock);
        // A lock below a point the offset raised is refused; nothing to restore.
        if (set.status != SERVICE_STATUS_OK) { WIN_SIM_CHECK(tight, 17461, set.message); continue; }
        const DesiredSettings wanted = g_serviceActiveDesired;
        gpu.holdTemperatureMilliC = 0;
        host.suspend_and_resume(30000ull, wake, true);
        gpu.holdTemperatureMilliC = wake * 1000;
        ServiceResponse now = host.get_snapshot();
        gc_u32 lost = now.state.unverifiedDomains;
        if (g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_APPLIED) {
            ++restored;
            WIN_SIM_CHECK(!lost && pct(105) && gpu.pinActive == (lock && hard), 17462, "a restore that did not restore");
            WIN_SIM_CHECK(!lock || (now.snapshot.hasLock && now.snapshot.lockMode == wanted.lockMode), 17462, "the lock is not shown");
            continue;
        }
        ++impossible;
        WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE, 17463, "wrong lifecycle result");
        WIN_SIM_CHECK(pct(100) && !gpu.pinActive && win_offset_at(gpu, 60) == 0, 17464, "a refused restore wrote something");
        WIN_SIM_CHECK((lost & SERVICE_MUTATION_DOMAIN_POWER) && (lost & SERVICE_MUTATION_DOMAIN_LOCK) && (lost & SERVICE_MUTATION_DOMAIN_GPU_OFFSET) &&
                      !(lost & SERVICE_MUTATION_DOMAIN_FAN), 17465, "lost settings are not named");
        WIN_SIM_CHECK(!now.snapshot.hasLock, 17466, "a lock the GPU does not run is shown as running");
        if (after == NOTHING) {
            host.step_time(60000);
            WIN_SIM_CHECK(host.get_snapshot().state.unverifiedDomains == lost, 17467, "time alone confirmed a setting");
        } else if (after == FAN_ONLY || after == MEMORY_ONLY) {
            DesiredSettings d = make_base_desired();
            if (after == FAN_ONLY) { d.hasFan = true; d.fanAuto = true; d.fanMode = FAN_MODE_AUTO; }
            else { d.hasMemOffset = true; d.memOffsetMHz = 150; }
            const ServiceResponse r = apply(d, false);
            WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 17468, r.message);
            WIN_SIM_CHECK(r.state.unverifiedDomains == lost && !r.snapshot.hasLock && pct(100) && !gpu.pinActive, 17468,
                          "an unrelated Apply confirmed what the GPU lost");
            WIN_SIM_CHECK(std::strstr(r.message, "not restored"), 17468, "the result does not name what is missing");
        } else if (after == REPAIR) {
            gpu.holdTemperatureMilliC = before * 1000;
            DesiredSettings all = wanted;
            all.hasPowerLimit = true;
            const ServiceResponse r = apply(all, true);
            WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK && !r.state.unverifiedDomains && pct(105) &&
                          gpu.pinActive == hard && r.snapshot.hasLock, 17469, r.message);
        } else if (after == RESET_GPU) {
            const ServiceResponse r = host.reset_gpu();
            WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK && !r.state.unverifiedDomains && !g_serviceHasActiveDesired, 17470, r.message);
        } else {
            gpu.holdTemperatureMilliC = 0;
            host.suspend_and_resume(30000ull, before, true);
            WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_APPLIED && pct(105) && gpu.pinActive == hard &&
                          !host.get_snapshot().state.unverifiedDomains, 17471, "the next standby did not try again");
        }
    }
    WIN_SIM_CHECK(restored >= 20 && impossible >= 6, 17472, "the scenario did not reach both outcomes");
    return 0;
}

// The driver can answer the first read after a resume with a curve table that is
// empty or only partly filled.  That says nothing about the settings: the restore
// has to wait for the next readiness signal instead of giving up.
GC_NOINLINE inline int win_restore_waits_for_the_curve(SimServiceHost& host) {
    enum Shape { FLATTEN, HARD, POINT, SHAPES };
    for (int shape = 0; shape < SHAPES; ++shape)
    for (const bool baseline : {false, true})
    for (const int filled : {0, 30}) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 40, 25);
        WIN_SIM_CHECK(host.start_service(), 17475, "start failed");
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        gpu.holdTemperatureMilliC = 40000;
        static VFCurvePoint live[VF_NUM_POINTS];
        gpu.evaluate_live_curve(live, nullptr, nullptr);
        DesiredSettings d = make_base_desired();
        d.hasPowerLimit = true; d.powerLimitPct = 105;
        if (shape == POINT) {
            d.hasCurvePoint[70] = true;
            d.curvePointMHz[70] = live[70].freq_kHz / 1000u + 90u;
        } else {
            d.hasLock = true; d.lockCi = 55; d.lockMHz = live[55].freq_kHz / 1000u + 60u;
            d.lockMode = shape == HARD ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
        }
        const ServiceResponse set = host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, baseline);
        WIN_SIM_CHECK(set.status == SERVICE_STATUS_OK, 17475, set.message);
        gpu.vfStatusFilledPoints = filled;
        host.suspend_and_resume(30000ull, 40, true);
        char where[160] = {};
        std::snprintf(where, sizeof(where), "an unfilled curve ended the restore for good: shape=%d baseline=%d filled=%d result=%d writes=%d",
                      shape, baseline ? 1 : 0, filled, (int)g_serviceLastLifecycleResult, gpu.totalHardwareWrites);
        WIN_SIM_CHECK(g_serviceLastLifecycleResult != SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE && g_serviceLifecycleState.standbyPending,
                      17476, where);
        gpu.vfStatusFilledPoints = -1;
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMESUSPEND, nullptr, nullptr);
        host.drain_lifecycle();
        const ServiceResponse now = host.get_snapshot();
        WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_APPLIED && !now.state.unverifiedDomains &&
                      gpu.powerLimitMw == gpu.profile.powerDefaultMw / 100u * 105u && gpu.pinActive == (shape == HARD) &&
                      (now.snapshot.hasLock != 0) == (shape != POINT), 17477, "the restore did not run once the curve was there");
    }
    return 0;
}

// The driver sets the temporary clock limit but reports an error, and refuses to
// take it back.  The user must hear about it, and the next Apply has to release it.
GC_NOINLINE inline int win_leftover_clock_limit_is_released(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 40, 25);
    WIN_SIM_CHECK(host.start_service(), 17478, "start failed");
    gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
    gpu.holdTemperatureMilliC = 40000;
    static VFCurvePoint live[VF_NUM_POINTS];
    gpu.evaluate_live_curve(live, nullptr, nullptr);
    DesiredSettings flat = make_base_desired();
    flat.hasLock = true; flat.lockMode = LOCK_MODE_FLATTEN; flat.lockCi = 55;
    flat.lockMHz = live[55].freq_kHz / 1000u + 60u;
    gc_sim::SimFaultRule rule{};
    std::snprintf(rule.apiName, sizeof(rule.apiName), "nvmlDeviceSetGpuLockedClocks");
    rule.hitStart = 0;
    rule.kind = gc_sim::SIM_FAULT_FAIL_AFTER_MUTATION;
    host.world.faultScheduler.add_rule(rule);
    gpu.lockResetRefused = true;
    const ServiceResponse refused = host.apply(flat, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, true);
    WIN_SIM_CHECK(refused.status != SERVICE_STATUS_OK && gpu.pinActive, 17478, "the limit was not left behind");
    WIN_SIM_CHECK(!std::strstr(refused.message, "No clock settings were changed") && std::strstr(refused.message, "run Reset"),
                  17478, refused.message);
    host.world.faultScheduler.clear_rules();
    gpu.lockResetRefused = false;
    DesiredSettings memory = make_base_desired();
    memory.hasMemOffset = true; memory.memOffsetMHz = 150;
    const ServiceResponse next = host.apply(memory, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
    WIN_SIM_CHECK(next.status == SERVICE_STATUS_OK && !gpu.pinActive, 17479, "the leftover limit stayed on the GPU");
    return 0;
}

// A suspend returns the held fan to the driver.  With automatic restores
// paused after the failure, nothing takes it back, so nothing is held.
GC_NOINLINE inline int win_driver_took_the_fan_back(SimServiceHost& host) {
    for (const bool suspended : {true, false})
    for (const bool byApply : {true, false}) {
        if (int rc = win_enter_hold(host)) return rc;
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        if (suspended) {
            host.suspend_and_resume(30000ull, 44, true);
            WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_LOCKED_OUT && gpu.all_fans_auto(), 17480,
                          "the resume wrote something while restores are paused");
        }
        ServiceResponse r = {};
        if (byApply) {
            DesiredSettings d = make_base_desired();
            d.hasPowerLimit = true; d.powerLimitPct = 95;
            r = host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
            WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK && gpu.powerLimitMw == gpu.profile.powerDefaultMw / 100u * 95u, 17481, r.message);
        } else {
            host.step_time(5000);
            r = host.get_snapshot();
        }
        if (!suspended) {
            WIN_SIM_CHECK(win_hold_intact(host), 17482, "a fan the driver refuses is reported as recovered");
            continue;
        }
        WIN_SIM_CHECK(gpu.all_fans_auto() && !fan_recovery_hold_published(r.snapshot.fanFault) && r.snapshot.activeFanMode == FAN_MODE_AUTO &&
                      !(g_serviceHasActiveDesired && g_serviceActiveDesired.hasFan), 17483,
                      byApply ? "the hold outlived the driver's own control after an Apply" : "the hold outlived the driver's own control");
        WIN_SIM_CHECK(byApply == service_ownership_marker_committed(), 17484, "the ownership record does not follow the fan");
        host.step_time(12000);
        WIN_SIM_CHECK(gpu.all_fans_auto(), 17485, "the stopped fan setting started again");
    }
    return 0;
}

// Two clients at once: while one Apply writes, the other's request arrives on
// another service thread.  Whether a hold is kept belongs to each request
// alone, in both orders.
GC_NOINLINE inline int win_overlapping_requests_keep_their_own_hold(SimServiceHost& host) {
    struct Second {
        SimServiceHost* host;
        ServiceRequest request;
        ServiceClientIdentity caller;
        ServiceResponse response;
        HANDLE thread;
        static DWORD WINAPI run(void* p) {
            Second* s = static_cast<Second*>(p);
            s->response = s->host->exec_request(s->request, s->caller);
            return 0;
        }
    };
    for (const bool chooseFirst : {true, false}) {
        if (int rc = win_enter_hold(host)) return rc;
        DesiredSettings fan = make_base_desired(), power = make_base_desired();
        fan.hasFan = true; fan.fanAuto = false; fan.fanMode = FAN_MODE_FIXED; fan.fanPercent = 45;
        fan.hasMemOffset = true; fan.memOffsetMHz = 125;
        power.hasPowerLimit = true; power.powerLimitPct = 95;
        auto second = std::make_unique<Second>();
        second->host = &host;
        host.fill_caller_from_slot(second->caller, SimServiceHost::kSlotAdminA, 4003);
        const ServiceResponse seen = host.get_snapshot();
        ServiceRequest& r = second->request;
        r.magic = SERVICE_PROTOCOL_MAGIC;
        r.version = SERVICE_PROTOCOL_VERSION;
        r.command = SERVICE_CMD_APPLY;
        r.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        r.callerPid = second->caller.pid;
        r.applyOrigin = SERVICE_APPLY_ORIGIN_CLI;
        r.operationId = 990001u + (chooseFirst ? 1u : 0u);
        r.desired = chooseFirst ? power : fan;
        r.targetGpu = g_app.selectedGpu;
        r.expectedServiceInstanceId = seen.state.serviceInstanceId;
        r.expectedGpuGeneration = seen.state.gpuGeneration;
        r.expectedTopologySignature = seen.state.topologySignature;
        fan_recovery_mark_request(&r, !chooseFirst, fan_recovery_shown_serial(seen.snapshot.fanFault));
        host.world.faultScheduler.onBoundaryCtx = second.get();
        host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* p) {
            Second* s = static_cast<Second*>(p);
            if (api && !s->thread) s->thread = CreateThread(nullptr, 0, Second::run, s, 0, nullptr);
        };
        const ServiceResponse first = host.apply(chooseFirst ? fan : power, SimServiceHost::kSlotAdminA, nullptr,
            SERVICE_APPLY_ORIGIN_GUI, false, chooseFirst ? (gc_u32)SERVICE_REQUEST_FLAG_FAN_RECOVERY : 0u);
        const bool started = second->thread != nullptr;
        if (started) WaitForSingleObject(second->thread, INFINITE);
        host.world.faultScheduler.onBoundary = nullptr;
        host.world.faultScheduler.onBoundaryCtx = nullptr;
        if (started) CloseHandle(second->thread);
        WIN_SIM_CHECK(started, 17490, "the second request never overlapped");
        WIN_SIM_CHECK(first.status == SERVICE_STATUS_OK, 17491, first.message);
        WIN_SIM_CHECK(second->response.status == SERVICE_STATUS_OK, 17492, second->response.message);
        const gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        WIN_SIM_CHECK(!fan_recovery_hold_published(g_serviceFanFault) && gpu.fans[gpu.profile.fanCount - 1u].targetDutyPct == 45u &&
                      gpu.powerLimitMw == gpu.profile.powerDefaultMw / 100u * 95u, 17493,
                      "one request's hold was applied to the other");
    }
    return 0;
}

inline int run_suite_11_recovery(SimServiceHost& host) {
    if (int rc = win_overlapping_requests_keep_their_own_hold(host)) return rc;
    if (int rc = win_driver_took_the_fan_back(host)) return rc;
    if (int rc = win_answers_belong_to_one_failure(host)) return rc;
    if (int rc = win_stale_editor_is_refused(host)) return rc;
    if (int rc = win_restore_after_temperature_change(host)) return rc;
    if (int rc = win_restore_waits_for_the_curve(host)) return rc;
    if (int rc = win_leftover_clock_limit_is_released(host)) return rc;
    if (int rc = win_scoped_requests_keep_the_hold(host)) return rc;
    if (int rc = win_unmarked_fan_is_refused(host)) return rc;
    if (int rc = win_failed_apply_forgets_the_lock(host)) return rc;
    return win_offset_outlives_reset_and_suspend(host);
}

}  // namespace win_sim
#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_RECOVERY_SCENARIOS_H
