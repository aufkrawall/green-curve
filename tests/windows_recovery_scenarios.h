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
    for (const int exclude : {0, 10}) {
        const auto start = [&] {
            host.reset_all();
            host.world.add_gpu(profile, 40, 25);
            if (!host.start_service()) return false;
            DesiredSettings d = make_base_desired();
            d.applicationScope = scope;
            d.hasGpuOffset = true; d.gpuOffsetMHz = -30; d.gpuOffsetExcludeLowCount = exclude;
            return host.apply(d, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status == SERVICE_STATUS_OK;
        };
        const auto on_gpu = [&] {
            const gc_sim::VirtualGpuDevice& gpu = host.world.gpus[0];
            return win_offset_at(gpu, 30) == -30 && win_offset_at(gpu, 5) == (exclude ? 0 : -30) &&
                g_serviceHasActiveDesired && g_serviceActiveDesired.hasGpuOffset &&
                g_serviceActiveDesired.gpuOffsetMHz == -30 && g_serviceActiveDesired.gpuOffsetExcludeLowCount == exclude;
        };
        WIN_SIM_CHECK(start() && on_gpu(), 17420, "the offset was not applied");
        host.suspend_and_resume(30000ull, 30, true);
        WIN_SIM_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_APPLIED && on_gpu(), 17421,
                      "the offset is reported after a suspend but not on the GPU");
        // Another program cleared it: applying the same value again has to write.
        host.world.gpus[0].reset_hardware_to_stock();
        DesiredSettings again = make_base_desired();
        again.applicationScope = scope;
        again.hasGpuOffset = true; again.gpuOffsetMHz = -30; again.gpuOffsetExcludeLowCount = exclude;
        WIN_SIM_CHECK(host.apply(again, SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, false).status ==
                      SERVICE_STATUS_OK && on_gpu(), 17422, "an Apply trusted an old offset reading");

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

inline int run_suite_11_recovery(SimServiceHost& host) {
    if (int rc = win_scoped_requests_keep_the_hold(host)) return rc;
    if (int rc = win_unmarked_fan_is_refused(host)) return rc;
    if (int rc = win_failed_apply_forgets_the_lock(host)) return rc;
    return win_offset_outlives_reset_and_suspend(host);
}

}  // namespace win_sim
#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_RECOVERY_SCENARIOS_H
