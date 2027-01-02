// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_fan_hold_scenarios.h -- suite 17 of windows_full_sim_fixture.cpp
// (22600-22639).  A held fan is not part of what a request changes: no request
// without a fan writes, releases or restarts it.  And what the service shows
// after a failed Apply, a refused restore or a late handback is what the GPU has.

#ifndef GREEN_CURVE_TESTS_WINDOWS_FAN_HOLD_SCENARIOS_H
#define GREEN_CURVE_TESTS_WINDOWS_FAN_HOLD_SCENARIOS_H
#if defined(_WIN32)

#include "windows_recovery_scenarios.h"

namespace win_sim {

inline ServiceResponse win_gui_apply(SimServiceHost& host, const DesiredSettings& d) {
    return host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false);
}

inline ServiceResponse win_telemetry(SimServiceHost& host) {
    ServiceClientIdentity caller{};
    host.fill_caller_from_slot(caller, SimServiceHost::kSlotAdminA, 4004);
    ServiceRequest r{};
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.command = SERVICE_CMD_GET_TELEMETRY;
    r.flags = service_request_flags_for_command(SERVICE_CMD_GET_TELEMETRY, true);
    r.callerPid = caller.pid;
    return host.exec_request(r, caller);
}

inline DesiredSettings win_fixed_fan(int percent) {
    DesiredSettings d = make_base_desired();
    d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED; d.fanPercent = percent;
    return d;
}

// The GPU has no fan policy: a failed Apply returns the fan, not 100 %.
GC_NOINLINE inline int win_no_policy_is_no_conflict(SimServiceHost& host) {
    gc_sim::SimGpuProfile profile = gc_sim::make_pascal_gp102_profile(1);
    profile.supportsFanPolicyApi = false;
    host.reset_all();
    host.world.add_gpu(profile, 50, 25);
    WIN_SIM_CHECK(host.start_service(), 22600, "start failed");
    WIN_SIM_CHECK(win_gui_apply(host, win_fixed_fan(40)).status == SERVICE_STATUS_OK, 22600, "manual fan failed");
    host.world.faultScheduler.add_api_fault("nvmlDeviceSetMemClkVfOffset", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
    host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
    DesiredSettings mem = make_base_desired();
    mem.hasMemOffset = true; mem.memOffsetMHz = 450;
    const ServiceResponse r = win_gui_apply(host, mem);
    host.world.faultScheduler.clear_rules();
    WIN_SIM_CHECK(r.status != SERVICE_STATUS_OK, 22600, "the memory write did not fail");
    WIN_SIM_CHECK(host.world.gpus[0].all_fans_auto() && !fan_recovery_hold_published(r.snapshot.fanFault), 22601, r.snapshot.fanFault.detail);
    return 0;
}

// Every scope and every setting, given and released: the fan sees no write at
// all, and stays owned.  `stuck`: it takes no manual write either, so any
// attempt would fail the Apply and undo the user's other settings.
GC_NOINLINE inline int win_requests_leave_the_held_fan_alone(SimServiceHost& host) {
    for (const bool stuck : {false, true})
    for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED,
                               (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE, (gc_u32)DESIRED_SCOPE_EXPLICIT_RELEASE})
    for (const bool memory : {false, true}) {
        if (int rc = win_enter_hold(host)) return rc;
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        const unsigned int last = gpu.profile.fanCount - 1u;
        DesiredSettings d = make_base_desired();
        if (memory) { d.hasMemOffset = true; d.memOffsetMHz = 250; }
        else { d.hasPowerLimit = true; d.powerLimitPct = 95; }
        if (scope == DESIRED_SCOPE_EXPLICIT_RELEASE)
            WIN_SIM_CHECK(win_gui_apply(host, d).status == SERVICE_STATUS_OK, 22602, "the setting to release was refused");
        d.applicationScope = scope;
        for (auto& f : gpu.fans) f.writeRefused = stuck;
        const int fanWrites = gpu.fanWriteCount;
        const gc_u32 serial = g_serviceFanFault.serial;
        const ServiceResponse r = win_gui_apply(host, d);
        WIN_SIM_CHECK(r.status == SERVICE_STATUS_OK, 22603, r.message);
        const bool released = scope == DESIRED_SCOPE_EXPLICIT_RELEASE;
        WIN_SIM_CHECK(memory ? gpu.scalarMemOffsetP0EffMHz == (released ? 0 : 500)
                             : gpu.powerLimitMw == (released ? gpu.profile.powerDefaultMw : gpu.profile.powerDefaultMw / 100u * 95u),
                      22604, "the requested change is not on the GPU");
        host.step_time(12000);
        WIN_SIM_CHECK(gpu.fanWriteCount == fanWrites, 22605, "a request without a fan wrote the held fan");
        WIN_SIM_CHECK(!g_app.fanFixedRuntimeActive && !g_app.fanCurveRuntimeActive, 22606, "a fan runtime started under the hold");
        WIN_SIM_CHECK(win_hold_intact(host) && g_serviceFanFault.serial == serial && g_serviceHasActiveDesired &&
                      g_serviceActiveDesired.hasFan && g_serviceActiveDesired.fanMode == FAN_MODE_FIXED &&
                      service_ownership_marker_committed(), 22607, "the held fan is not owned any more");
        // The driver takes it back by itself: only a service without a runtime notices.
        for (auto& f : gpu.fans) { f.writeRefused = f.autoRefused = false; f.policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW; }
        (void)host.get_snapshot();
        WIN_SIM_CHECK(!fan_recovery_hold_published(g_serviceFanFault) && !(g_serviceHasActiveDesired && g_serviceActiveDesired.hasFan) && last < MAX_GPU_FANS,
                      22608, "the hold outlived the driver's own control");
    }
    return 0;
}

// Nothing requested is nothing to apply, whether or not a fan is held.
GC_NOINLINE inline int win_empty_request_stays_empty(SimServiceHost& host) {
    if (int rc = win_enter_hold(host)) return rc;
    const int writes = host.world.gpus[0].totalHardwareWrites;
    const ServiceResponse r = win_gui_apply(host, make_base_desired());
    WIN_SIM_CHECK(r.status != SERVICE_STATUS_OK && host.world.gpus[0].totalHardwareWrites == writes && win_hold_intact(host), 22609,
                  "an empty request was applied because a fan is held");
    return 0;
}

// After a failed Apply that returned the fan, nothing shows the old fan setting,
// and an earlier stall is no longer a fan nobody took back.
GC_NOINLINE inline int win_failed_apply_shows_the_returned_fan(SimServiceHost& host) {
    // 0: another setting fails; 1: the same after a stall; 2: the fan write itself fails.
    for (int variant = 0; variant < 3; ++variant) {
        const bool stalled = variant == 1;
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 52, 25);
        WIN_SIM_CHECK(host.start_service(), 22610, "start failed");
        WIN_SIM_CHECK(win_gui_apply(host, win_fixed_fan(40)).status == SERVICE_STATUS_OK, 22610, "manual fan failed");
        if (stalled) {
            ServiceFanFault fault = {};
            fault.kind = SERVICE_FAN_FAULT_STALL;
            fault.handback = SERVICE_FAN_HANDBACK_EMERGENCY_MAX;
            fault.serial = 1;
            lock_service_runtime();
            service_fan_runtime_handback_publish(&fault, false);
            unlock_service_runtime();
        }
        host.world.faultScheduler.add_api_fault(variant == 2 ? "nvmlDeviceSetFanSpeed_v2" : "nvmlDeviceSetClockOffsets(MEM)",
                                                gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, variant == 2 ? 2 : 1, 0);
        DesiredSettings change = make_base_desired();
        change.hasMemOffset = true; change.memOffsetMHz = 450;
        const ServiceResponse r = win_gui_apply(host, variant == 2 ? win_fixed_fan(70) : change);
        host.world.faultScheduler.clear_rules();
        WIN_SIM_CHECK(r.status != SERVICE_STATUS_OK && host.world.gpus[0].all_fans_auto(), 22611, "the fan was not returned");
        // The cached state too: a read while the service is busy answers with that.
        WIN_SIM_CHECK(r.controlState.valid && r.controlState.fanMode == FAN_MODE_AUTO &&
                      g_serviceControlStateValid && g_serviceControlState.fanMode == FAN_MODE_AUTO,
                      22612, "the withdrawn fan setting is still shown");
        WIN_SIM_CHECK(!fan_recovery_hold_published(r.snapshot.fanFault), 22613, "a returned fan is reported as held");
        WIN_SIM_CHECK(!stalled || r.snapshot.fanFault.kind == SERVICE_FAN_FAULT_STALL, 22613, "the stall is no longer reported");
    }
    return 0;
}

// The first handback after a crash fails, the Reset behind it returns the fan:
// that is a complete handback.
GC_NOINLINE inline int win_reset_completes_the_handback(SimServiceHost& host) {
    int completed = 0;
    for (unsigned int failures = 1; failures <= 6; ++failures) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 50, 25);
        WIN_SIM_CHECK(host.start_service(), 22614, "start failed");
        DesiredSettings d = win_fixed_fan(40);
        d.hasPowerLimit = true; d.powerLimitPct = 95;
        WIN_SIM_CHECK(win_gui_apply(host, d).status == SERVICE_STATUS_OK, 22614, "setup failed");
        for (const char* api : {"nvmlDeviceSetDefaultFanSpeed_v2", "nvmlDeviceSetFanControlPolicy"})
            host.world.faultScheduler.add_api_fault(api, gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, failures, 0);
        WIN_SIM_CHECK(host.restart_service_process(false), 22615, "restart failed");
        host.world.faultScheduler.clear_rules();
        const bool back = host.world.gpus[0].all_fans_auto();
        // Before any client reads: a reading would tidy up by itself.
        DWORD lockout = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        (void)service_auto_restore_is_locked_out(&lockout);
        WIN_SIM_CHECK(back != fan_recovery_hold_published(g_serviceFanFault), 22616,
                      back ? "a returned fan is held as far as the service knows" : "a held fan is not known");
        WIN_SIM_CHECK(back != (lockout == SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE), 22616, "the pause does not follow the fan");
        const ServiceResponse s = host.get_snapshot();
        WIN_SIM_CHECK(back != fan_recovery_hold_published(s.snapshot.fanFault), 22616,
                      back ? "a returned fan is reported as held" : "a held fan is not reported");
        WIN_SIM_CHECK(back != service_ownership_marker_committed(), 22617, "the ownership record does not follow the fan");
        WIN_SIM_CHECK((s.controlState.fanMode == FAN_MODE_AUTO) == back, 22618, "the shown fan mode is not the real one");
        completed += back ? 1 : 0;
    }
    WIN_SIM_CHECK(completed > 0, 22619, "the Reset never returned the fan");
    return 0;
}

// A restore that cannot run leaves the GPU at stock; polling clients are shown
// that, not the values from before the suspend.
GC_NOINLINE inline int win_refused_restore_shows_the_gpu(SimServiceHost& host) {
    int refused = 0;
    for (const bool fan : {false, true}) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 65, 25);
        WIN_SIM_CHECK(host.start_service(), 22620, "start failed");
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
        gpu.holdTemperatureMilliC = 65000;
        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 66; d.gpuOffsetExcludeLowCount = 34;
        d.hasMemOffset = true; d.memOffsetMHz = 200;
        if (fan) { d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 45; }
        WIN_SIM_CHECK(win_gui_apply(host, d).status == SERVICE_STATUS_OK, 22620, "offset failed");
        // A lock right above the point below it fits the warm curve only.
        DesiredSettings lock = make_base_desired();
        lock.hasLock = true; lock.lockCi = 55; lock.lockMode = LOCK_MODE_HARD;
        lock.hasPowerLimit = true; lock.powerLimitPct = 105;
        static VFCurvePoint live[VF_NUM_POINTS];
        gpu.evaluate_live_curve(live, nullptr, nullptr);
        lock.lockMHz = live[54].freq_kHz / 1000u;
        if (win_gui_apply(host, lock).status != SERVICE_STATUS_OK) continue;
        gpu.holdTemperatureMilliC = 0;
        host.suspend_and_resume(30000ull, 30, true);
        gpu.holdTemperatureMilliC = 30000;
        if (g_serviceLastLifecycleResult != SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE) continue;
        ++refused;
        for (int second = 0; second < 4; ++second) {
            const ServiceResponse t = win_telemetry(host);
            WIN_SIM_CHECK(t.controlState.valid && t.controlState.gpuOffsetMHz == 0 && t.controlState.memOffsetMHz == 0 &&
                          t.controlState.powerLimitPct == 100, 22621, "values from before the suspend are shown as current");
            host.step_time(1000);
        }
    }
    WIN_SIM_CHECK(refused > 0, 22622, "no restore was refused");
    return 0;
}

inline int run_suite_17_fan_hold(SimServiceHost& host) {
    if (int rc = win_no_policy_is_no_conflict(host)) return rc;
    if (int rc = win_requests_leave_the_held_fan_alone(host)) return rc;
    if (int rc = win_empty_request_stays_empty(host)) return rc;
    if (int rc = win_failed_apply_shows_the_returned_fan(host)) return rc;
    if (int rc = win_reset_completes_the_handback(host)) return rc;
    return win_refused_restore_shows_the_gpu(host);
}

}  // namespace win_sim
#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FAN_HOLD_SCENARIOS_H
