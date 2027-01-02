// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Suite 12 (22000-22049): the service's own loops under trouble.  The fan worker
// is the real thread, the watchdog tick, the lifecycle wake and both halves of an
// orderly stop are the functions service_main and the lifecycle worker call.
// Where production ends its process, a child of this fixture runs the case and
// the parent checks the exit code and what the child saw at that moment.

#ifndef GREEN_CURVE_TESTS_WINDOWS_SERVICE_LOOP_SCENARIOS_H
#define GREEN_CURVE_TESTS_WINDOWS_SERVICE_LOOP_SCENARIOS_H

#ifdef _WIN32

namespace win_sim {

// The helper the service starts before it restarts itself: it reports ready and
// waits for the service to end, as the real one does before it starts it again.
inline int recovery_helper_stand_in(char** argv) {
    const HANDLE parent = reinterpret_cast<HANDLE>((uintptr_t)std::strtoull(argv[3], nullptr, 10));
    const HANDLE ready = reinterpret_cast<HANDLE>((uintptr_t)std::strtoull(argv[4], nullptr, 10));
    ::SetEvent(ready);
    ::WaitForSingleObject(parent, INFINITE);
    return 0;
}

// ---- What a driver call can do to the thread inside it ----
#if defined(__SANITIZE_ADDRESS__)
#define GC_LOOP_SIM_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GC_LOOP_SIM_ASAN 1
#endif
#endif

enum LoopDriverAct { LOOP_DRIVER_NONE, LOOP_DRIVER_HANG, LOOP_DRIVER_FAULT, LOOP_DRIVER_GATE };
struct LoopDriverPlan {
    LoopDriverAct act = LOOP_DRIVER_NONE;
    bool fanWorkerOnly = false;
    HANDLE inside = nullptr;    // the call has been reached
    HANDLE release = nullptr;   // LOOP_DRIVER_GATE goes on
};
inline LoopDriverPlan& loop_plan() { static LoopDriverPlan p; return p; }
inline thread_local bool t_loopActor = false;
inline thread_local bool t_insideFakeDriver = false;

inline void loop_driver_call(const char*) {
    LoopDriverPlan& p = loop_plan();
    if (p.act == LOOP_DRIVER_NONE) return;
    if (p.fanWorkerOnly ? !win_sim_rt::t_isFanWorker : !t_loopActor) return;
    const LoopDriverAct act = p.act;
    p.act = LOOP_DRIVER_NONE;
    ::SetEvent(p.inside);
    if (act == LOOP_DRIVER_GATE) {
        ::WaitForSingleObject(p.release, INFINITE);
    } else if (act == LOOP_DRIVER_HANG) {
        // The rest of the world sees a worker that never waits again.
        if (win_sim_rt::t_isFanWorker) {
            win_sim_rt::rt().fanDueMs = ~0ull;
            ::SetEvent(win_sim_rt::rt().fanParked);
        }
        ::Sleep(INFINITE);
    } else {
        t_insideFakeDriver = true;
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    }
}

// The production handler flow on a real access violation; only "is this address
// inside a driver module" is answered by the test, whose driver is linked in.
inline LONG CALLBACK loop_fault_handler(EXCEPTION_POINTERS* info) {
    static const GcVehDriverFaultHandler handler = {
        [](const WCHAR*) { return t_insideFakeDriver; }, green_curve_veh_record_driver_fault, nullptr,
        green_curve_veh_may_end_current_thread };
    return gc_veh_handle_driver_fault(info, &handler);
}

inline void arm_driver(SimServiceHost& host, LoopDriverAct act, bool fanWorkerOnly) {
    LoopDriverPlan& p = loop_plan();
    if (!p.inside) p.inside = ::CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!p.release) p.release = ::CreateEventA(nullptr, TRUE, FALSE, nullptr);
    ::ResetEvent(p.inside);
    ::ResetEvent(p.release);
    p.fanWorkerOnly = fanWorkerOnly;
    p.act = act;
    host.world.onDriverCall = loop_driver_call;
}

struct LoopApply { SimServiceHost* host; DesiredSettings desired; ServiceResponse response; };
inline DWORD WINAPI loop_apply_thread(void* raw) {
    t_loopActor = true;
    LoopApply& a = *static_cast<LoopApply*>(raw);
    a.response = a.host->apply(a.desired);
    return 0;
}

inline DesiredSettings loop_curve_and_offset(int pollMs) {
    DesiredSettings d = make_base_desired();
    d.hasGpuOffset = true; d.gpuOffsetMHz = 60;
    d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
    d.fanCurve = make_safe_curve(false, pollMs);
    return d;
}

// ---- Cases that end the service process ----
inline SimServiceHost*& loop_child_host() { static SimServiceHost* h = nullptr; return h; }

inline void loop_child_report(UINT code) {
    const gc_sim::VirtualOsWorld& w = loop_child_host()->world;
    std::printf("LOOP_CHILD exit=%u t=%llu duty=%u manual=%d temp=%d snapshot=%d\n", code, w.monotonicMs,
                w.gpus[0].fans[0].targetDutyPct, w.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL ? 1 : 0,
                w.gpus[0].effective_temp_c(), (int)service_restart_snapshot_state());
    std::fflush(stdout);
}

inline int run_loop_child(SimServiceHost& host, const char* name) {
    loop_child_host() = &host;
    host.reset_all();
    win_sim_rt::rt().beforeExit = loop_child_report;
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 50, 25);
    host.world.gpus[0].set_workload(250, 90, 70);
    if (!host.start_service()) return 2;
    if (std::strcmp(name, "fan-hang") == 0 || std::strcmp(name, "fan-fault") == 0) {
        const bool fault = std::strcmp(name, "fan-fault") == 0;
        if (host.apply(loop_curve_and_offset(1000)).status != SERVICE_STATUS_OK) return 3;
        host.step_time(5000);
        if (fault) ::AddVectoredExceptionHandler(1, loop_fault_handler);
        arm_driver(host, fault ? LOOP_DRIVER_FAULT : LOOP_DRIVER_HANG, true);
        const unsigned long long armedAt = host.world.monotonicMs;
        host.step_time(120000);  // ends the process on the way
        std::printf("LOOP_CHILD still running %llu ms after the fan worker was lost\n",
                    host.world.monotonicMs - armedAt);
        return 4;
    }
    if (std::strcmp(name, "apply-hang") == 0) {
        LoopApply job{&host, loop_curve_and_offset(1000), {}};
        arm_driver(host, LOOP_DRIVER_NONE, false);
        const HANDLE at = ::CreateEventA(nullptr, TRUE, FALSE, nullptr);
        host.world.faultScheduler.onBoundaryCtx = at;
        host.world.faultScheduler.onBoundary = [](const char*, int, int, void* e) {  // the first write
            if (!t_loopActor) return;
            ::SetEvent(static_cast<HANDLE>(e));
            ::Sleep(INFINITE);
        };
        const HANDLE thread = ::CreateThread(nullptr, 0, loop_apply_thread, &job, 0, nullptr);
        HANDLE either[2] = {at, thread};
        if (!thread || ::WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0) return 5;
        host.step_time(120000);
        return 4;
    }
    return 6;
}

inline bool run_child(const char* name, DWORD* exitCode, char* out, DWORD outSize) {
    char module[MAX_PATH] = {}, cmd[MAX_PATH + 64] = {};
    ::GetModuleFileNameA(nullptr, module, ARRAYSIZE(module));
    std::snprintf(cmd, sizeof(cmd), "\"%s\" --loop-child=%s", module, name);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!::CreatePipe(&rd, &wr, &sa, 0)) return false;
    ::SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi = {};
    if (!::CreateProcessA(module, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    ::CloseHandle(wr);
    DWORD used = 0, got = 0;
    char chunk[256];
    while (::ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) && got)
        for (DWORD i = 0; i < got; ++i) if (used + 1 < outSize) out[used++] = chunk[i];
    out[used] = 0;
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    ::GetExitCodeProcess(pi.hProcess, exitCode);
    ::CloseHandle(rd); ::CloseHandle(pi.hThread); ::CloseHandle(pi.hProcess);
    return true;
}

GC_NOINLINE inline int run_loops_lost_in_the_driver() {
    struct { const char* name; int code; unsigned long long latestMs; } cases[] = {
        {"fan-hang", 22010, 30000}, {"fan-fault", 22012, 12000}, {"apply-hang", 22014, 45000}};
    for (const auto& c : cases) {
#if defined(GC_LOOP_SIM_ASAN)
        // ASan handles access violations itself, before the handler under test.
        if (std::strcmp(c.name, "fan-fault") == 0) continue;
#endif
        DWORD exitCode = 0;
        char out[2048] = {};
        WIN_SIM_CHECK(run_child(c.name, &exitCode, out, sizeof(out)), c.code, "the child case did not start");
        const char* line = std::strstr(out, "LOOP_CHILD exit=");
        unsigned code = 0, duty = 0; unsigned long long t = 0; int manual = 0, temp = 0, snapshot = 0;
        const bool parsed = line && std::sscanf(line, "LOOP_CHILD exit=%u t=%llu duty=%u manual=%d temp=%d snapshot=%d",
                                                &code, &t, &duty, &manual, &temp, &snapshot) == 6;
        // A fan worker lost with settings applied restarts through the recovery
        // helper; an Apply that never finished has nothing to put back.
        const DWORD wanted = std::strcmp(c.name, "apply-hang") == 0
            ? (DWORD)ERROR_PROCESS_ABORTED : (DWORD)SERVICE_CONTROLLED_RECOVERY_EXIT_CODE;
        if (!parsed || exitCode != wanted || t > 105000ull + c.latestMs)
            std::fprintf(stderr, "  [%d detail] %s: exit=%lu wanted=%lu output: %s\n", c.code, c.name, exitCode, wanted, out);
        WIN_SIM_CHECK(parsed && exitCode == wanted, c.code, "a thread lost in the driver did not end in the right restart");
        WIN_SIM_CHECK(t <= 105000ull + c.latestMs, c.code + 1, "the watchdog took too long to notice a lost thread");
    }
    return 0;
}

// ---- The fan worker's own timing ----
GC_NOINLINE inline int run_loops_fan_interval(SimServiceHost& host) {
    for (int pollMs : {250, 1000, 3000}) {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 50, 25);
        WIN_SIM_CHECK(host.start_service() && host.apply(loop_curve_and_offset(pollMs)).status == SERVICE_STATUS_OK,
                      22000, "fan interval setup failed");
        host.step_time(3000);
        const int before = win_sim_rt::rt().fanTicks;
        host.step_time(60000);
        const int ticks = win_sim_rt::rt().fanTicks - before;
        WIN_SIM_CHECK(ticks >= 60000 / pollMs - 1 && ticks <= 60000 / pollMs + 1, 22001,
                      "the fan curve is not evaluated at the interval the user set");
    }
    DesiredSettings fixed = make_base_desired();
    fixed.hasFan = true; fixed.fanMode = FAN_MODE_FIXED; fixed.fanAuto = false; fixed.fanPercent = 60;
    WIN_SIM_CHECK(host.apply(fixed).status == SERVICE_STATUS_OK, 22002, "fixed fan setup failed");
    host.step_time((unsigned long long)FAN_FIXED_RUNTIME_INTERVAL_MS);
    // Another program takes the fans; the next tick takes them back.
    for (auto& fan : host.world.gpus[0].fans) fan.policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    host.step_time((unsigned long long)FAN_FIXED_RUNTIME_INTERVAL_MS + 100);
    WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy == NVML_FAN_POLICY_MANUAL, 22003,
                  "a fixed fan speed was not taken back within one interval");
    // Switching from curve to fixed and to driver control leaves no worker behind.
    DesiredSettings automatic = make_base_desired();
    automatic.hasFan = true; automatic.fanMode = FAN_MODE_AUTO; automatic.fanAuto = true;
    WIN_SIM_CHECK(host.apply(automatic).status == SERVICE_STATUS_OK, 22004, "driver fan control was refused");
    const int idle = win_sim_rt::rt().fanTicks;
    host.step_time(60000);
    WIN_SIM_CHECK(win_sim_rt::rt().fanTicks == idle && g_serviceFanThread == nullptr, 22005,
                  "the fan worker keeps running after the driver got the fan back");
    return 0;
}

// ---- The GPU leaves and returns while a curve runs ----
GC_NOINLINE inline int run_loops_gpu_leaves_and_returns(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 50, 25);
    host.world.gpus[0].set_workload(250, 90, 70);
    WIN_SIM_CHECK(host.start_service() && host.apply(loop_curve_and_offset(1000)).status == SERVICE_STATUS_OK,
                  22020, "removal setup failed");
    host.step_time(5000);
    host.world.gpus[0].gpuLost = true;
    host.world.gpus[0].nvapiHandleInvalidated = true;
    service_lifecycle_post_selected_gpu_removal();
    host.drain_lifecycle();
    const int reads = host.world.faultScheduler.totalDriverReads;
    const int writes = host.world.faultScheduler.totalDriverWrites;
    host.step_time(30000);
    WIN_SIM_CHECK(host.world.faultScheduler.totalDriverReads == reads &&
                  host.world.faultScheduler.totalDriverWrites == writes, 22021,
                  "the fan worker calls the driver for a GPU that Windows reported as removed");
    WIN_SIM_CHECK(g_serviceHasActiveDesired && !g_serviceRestartRequested, 22022,
                  "a removed GPU dropped the settings or restarted the service before it returned");
    host.world.gpus[0].gpuLost = false;
    host.world.gpus[0].nvapiHandleInvalidated = false;
    host.world.gpus[0].reset_hardware_to_stock(60);
    service_lifecycle_post_selected_gpu_arrival();
    host.drain_lifecycle();
    host.step_time(SERVICE_FAN_WATCHDOG_INTERVAL_MS + 1000);
    WIN_SIM_CHECK(g_serviceRestartRequested != 0, 22023, "a returned GPU did not ask for the recovery restart");
    WIN_SIM_CHECK(host.world.faultScheduler.totalDriverWrites == writes, 22024,
                  "the old service process wrote to a GPU that had been replaced under it");
    service_abort_controlled_restart("simulation end");
    return 0;
}

// ---- Stopping ----
GC_NOINLINE inline int run_loops_stop_during_apply(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 50, 25);
    host.world.gpus[0].set_workload(250, 90, 70);
    WIN_SIM_CHECK(host.start_service(), 22030, "stop setup failed");
    LoopApply job{&host, loop_curve_and_offset(1000), {}};
    arm_driver(host, LOOP_DRIVER_GATE, false);
    const HANDLE thread = ::CreateThread(nullptr, 0, loop_apply_thread, &job, 0, nullptr);
    ::WaitForSingleObject(loop_plan().inside, INFINITE);
    service_control_handler_ex(SERVICE_CONTROL_STOP, 0, nullptr, nullptr);
    ::SetEvent(loop_plan().release);
    ::WaitForSingleObject(thread, INFINITE);
    ::CloseHandle(thread);
    host.world.onDriverCall = nullptr;
    host.step_time(3000);
    WIN_SIM_CHECK(host.restart_service_process(true), 22031, "the service did not start again after the stop");
    WIN_SIM_CHECK(host.lastStopSecuredCooling &&
                  host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL &&
                  applied_vf_delta_khz(host.world.gpus[0], 60) == 0, 22032,
                  "a stop during an Apply left the applied settings on the GPU");
    WIN_SIM_ORACLES(host, 0, 90, "win-stop-during-apply");

    // The driver refuses to take the fan back: the stop says so, keeps the fan
    // loud enough and leaves the note for the next start, which returns it.
    WIN_SIM_CHECK(host.apply(loop_curve_and_offset(1000)).status == SERVICE_STATUS_OK, 22033, "second stop setup failed");
    host.step_time(5000);
    auto& faults = host.world.faultScheduler;
    faults.add_api_fault("nvmlDeviceSetDefaultFanSpeed_v2", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 0);
    faults.add_api_fault("nvmlDeviceSetFanControlPolicy", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 0);
    service_session_note_sync("service stop");
    lock_service_runtime();
    bool hadIntent = false;
    const bool cooling = service_main_secure_fan_for_stop_locked(false, &hadIntent);
    host.lastStopSecuredCooling = service_main_reset_for_stop(hadIntent, cooling);
    unlock_service_runtime();
    const gc_sim::VirtualFanState& kept = host.world.gpus[0].fans[0];
    WIN_SIM_CHECK(kept.policy == NVML_FAN_POLICY_MANUAL && kept.targetDutyPct >= 60, 22034,
                  "a stop whose fan release was refused left the fan too slow");
    WIN_SIM_CHECK(service_ownership_marker_committed(), 22035,
                  "a stop that could not return the fan forgot that it still owns it");
    faults.clear_rules();
    WIN_SIM_CHECK(host.restart_service_process(false), 22036, "the next start failed");
    host.drain_lifecycle();
    WIN_SIM_CHECK(host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL, 22037,
                  "the next start did not return the fan the last stop could not");
    return 0;
}

// ---- A sign-in is still pending when the service process is replaced ----
GC_NOINLINE inline int run_loops_restart_with_pending_logon(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 50, 25);
    WIN_SIM_CHECK(host.start_service() &&
                  write_admin_logon_profile_ini(60, 10, -1, 0, true, g_app.selectedGpu, host.world.gpus[0]),
                  22040, "pending logon setup failed");
    WTSSESSION_NOTIFICATION note = {sizeof(note), 1};
    service_control_handler_ex(SERVICE_CONTROL_SESSIONCHANGE, WTS_SESSION_LOGON, &note, nullptr);
    const int writes = host.world.faultScheduler.totalDriverWrites;
    WIN_SIM_CHECK(host.restart_service_process(false), 22041, "replacement service did not start");
    host.drain_lifecycle();
    host.step_time(30000);
    WIN_SIM_CHECK(host.world.faultScheduler.totalDriverWrites == writes && !g_serviceHasActiveDesired, 22042,
                  "a new service process applied settings nobody asked it for");
    service_control_handler_ex(SERVICE_CONTROL_SESSIONCHANGE, WTS_SESSION_LOGON, nullptr, &note);
    service_control_handler_ex(SERVICE_CONTROL_SESSIONCHANGE, WTS_SESSION_LOGON, &note, nullptr);
    host.drain_lifecycle();
    host.step_time(5000);
    WIN_SIM_CHECK(g_serviceHasActiveDesired && g_app.fanCurveRuntimeActive, 22043,
                  "the sign-in after a service restart did not restore the profile");
    return 0;
}

inline int run_suite_12_service_loops(SimServiceHost& host) {
    if (int rc = run_loops_fan_interval(host)) return rc;
    if (int rc = run_loops_gpu_leaves_and_returns(host)) return rc;
    if (int rc = run_loops_stop_during_apply(host)) return rc;
    if (int rc = run_loops_restart_with_pending_logon(host)) return rc;
    return run_loops_lost_in_the_driver();
}

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_SERVICE_LOOP_SCENARIOS_H
