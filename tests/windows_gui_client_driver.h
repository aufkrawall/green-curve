// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_gui_client_driver.h -- drives the production GUI process
// (windows_gui_client_process.cpp) against the production service with its own
// named-pipe listener in this process and a virtual GPU behind it.
//
//   window control -> its handler -> draft -> Apply -> request -> mutation
//   queue and worker -> named pipe -> pipe workers -> authorization ->
//   dispatch -> service -> backend -> virtual GPU -> response -> pipe ->
//   window adoption
//
// Every step waits for an event: the window reports when it has nothing left
// to do, the listener when it has served every connection.  No sleeps.

#ifndef GREEN_CURVE_TESTS_WINDOWS_GUI_CLIENT_DRIVER_H
#define GREEN_CURVE_TESTS_WINDOWS_GUI_CLIENT_DRIVER_H

#if defined(_WIN32)

#include "windows_full_sim_harness.h"
#include "windows_gui_link.h"
#include "client_settings_model.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace win_gui_sim {

using namespace win_gui_link;

// One service with its GPUs; GUI processes connect to it.
struct Bench {
    win_sim::SimServiceHost host{};
    bool listening = false;
    WCHAR desktopName[64] = {};
    HDESK desktop = nullptr;
    HANDLE job = nullptr;
    int serviceRun = 0;     // counts service starts
    int user = win_sim::SimServiceHost::kSlotAdminA;
    bool stuck = false;     // the service did not become idle
    LONG refusedCalls = 0;  // what a window tried to do outside the test

    Bench() {
        StringCchPrintfW(desktopName, ARRAYSIZE(desktopName), L"gc-sim-%lu", GetCurrentProcessId());
        desktop = CreateDesktopW(desktopName, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        // GUI processes never outlive the test, however it ends.
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        StringCchPrintfW(win_sim_rt::pipes().name, ARRAYSIZE(win_sim_rt::pipes().name),
                         L"\\\\.\\pipe\\gc-sim-%lu", GetCurrentProcessId());
    }
    ~Bench() {
        power_off();
        if (job) CloseHandle(job);
        if (desktop) CloseDesktop(desktop);
    }
    Bench(const Bench&) = delete;
    Bench& operator=(const Bench&) = delete;

    void power_off() {
        if (!listening) return;
        settle();
        SetEvent(g_serviceStopEvent);
        service_pipe_listener_stop_and_join();
        listening = false;
    }
    bool listen() {
        win_sim_rt::PipeState& p = win_sim_rt::pipes();
        p.connects = 0;
        p.opened = 0;
        p.clientToken = reinterpret_cast<HANDLE>(win_sim_rt::kSimTokenBaseVal + (uintptr_t)user);
        g_servicePipeFirstInstanceClaimed = 0;
        g_servicePipeReadinessPublished = 0;
        ResetEvent(g_serviceStopEvent);
        if (!service_pipe_listener_start()) return false;
        listening = true;
        ++serviceRun;
        settle();
        return true;
    }
    // `second` is enumerated first by NVML and last by NvAPI.
    bool power_on(const gc_sim::SimGpuProfile& profile, int temperatureC, const gc_sim::SimGpuProfile* second = nullptr) {
        power_off();
        host.reset_all();
        host.world.add_gpu(profile, temperatureC, 25);
        if (second) {
            host.world.add_gpu(*second, temperatureC, 25);
            host.world.nvmlOrder[0] = 1;
            host.world.nvmlOrder[1] = 0;
        }
        host.start_service();
        return listen();
    }
    bool restart_service(bool clean) {
        power_off();
        host.restart_service_process(clean);
        return listen();
    }
    // Every worker is back in ConnectNamedPipe, so this thread may use the
    // virtual world and the service's state.
    void settle() {
        if (!listening) return;
        win_sim_rt::PipeState& p = win_sim_rt::pipes();
        AcquireSRWLockExclusive(&p.lock);
        while (p.connects < SERVICE_PIPE_WORKER_COUNT + p.opened)
            if (!SleepConditionVariableSRW(&p.changed, &p.lock, 20000, 0)) {
                std::fprintf(stderr, "windows GUI sim: the service's pipe workers did not come back\n");
                stuck = true;
                break;
            }
        ReleaseSRWLockExclusive(&p.lock);
    }
    void add_connections(LONG count) {
        win_sim_rt::PipeState& p = win_sim_rt::pipes();
        AcquireSRWLockExclusive(&p.lock);
        p.opened += count;
        ReleaseSRWLockExclusive(&p.lock);
        settle();
    }
    void step(unsigned long long ms) { settle(); host.step_time(ms); }
    gc_sim::VirtualGpuDevice& gpu(unsigned int i = 0) { return host.world.gpus[i]; }
};

struct Outcome {
    bool applied = false;
    bool sent = false;      // a mutation left the window
    bool unknown = false;   // reported as unknown, not as failed
    int writes = 0;
};

class Editor {
public:
    explicit Editor(Bench& b, const char* name = "a") : bench(b) {
        static int serial = 0;
        std::snprintf(tag, sizeof(tag), "gc-sim-%lu-%d", GetCurrentProcessId(), ++serial);
        char leaf[64];
        std::snprintf(leaf, sizeof(leaf), "\\gc_gui_sim_%lu_%s", GetCurrentProcessId(), name);
        char temp[MAX_PATH] = {};
        GetTempPathA(ARRAYSIZE(temp), temp);
        char longTemp[MAX_PATH] = {};
        if (!GetLongPathNameA(temp, longTemp, ARRAYSIZE(longTemp))) std::snprintf(longTemp, sizeof(longTemp), "%s", temp);
        folder = longTemp;
        while (!folder.empty() && folder.back() == '\\') folder.pop_back();
        folder += leaf;
        mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Link), (std::string(tag) + "-link").c_str());
        link = mapping ? static_cast<Link*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0)) : nullptr;
        commandEvent = CreateEventA(nullptr, FALSE, FALSE, (std::string(tag) + "-command").c_str());
        heldEvent = CreateEventA(nullptr, FALSE, FALSE, (std::string(tag) + "-held").c_str());
        releaseEvent = CreateEventA(nullptr, FALSE, FALSE, (std::string(tag) + "-release").c_str());
        doneEvent = CreateEventA(nullptr, FALSE, FALSE, (std::string(tag) + "-done").c_str());
    }
    ~Editor() {
        close();
        win_sim_rt::remove_tree_recursive_a(folder.c_str());
        if (link) UnmapViewOfFile(link);
        if (mapping) CloseHandle(mapping);
        if (commandEvent) CloseHandle(commandEvent);
        if (doneEvent) CloseHandle(doneEvent);
        if (heldEvent) CloseHandle(heldEvent);
        if (releaseEvent) CloseHandle(releaseEvent);
    }
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    Bench& bench;
    char tag[48] = {};
    std::string folder;
    HANDLE mapping = nullptr, commandEvent = nullptr, doneEvent = nullptr, heldEvent = nullptr,
           releaseEvent = nullptr, process = nullptr;
    Link* link = nullptr;
    bool alive = false;
    LONG refusedSeen = 0;

    // The program is started; its window has read the service's state.
    bool open(bool freshConfig = true) {
        close();
        if (!link) return false;
        if (freshConfig) win_sim_rt::remove_tree_recursive_a(folder.c_str());
        CreateDirectoryA(folder.c_str(), nullptr);
        std::memset(static_cast<void*>(link), 0, sizeof(*link));
        link->servicePid = GetCurrentProcessId();
        link->waitForIdle = 1;
        StringCchCopyW(link->pipeName, ARRAYSIZE(link->pipeName), win_sim_rt::pipes().name);
        MultiByteToWideChar(CP_ACP, 0, folder.c_str(), -1, link->userFolder, ARRAYSIZE(link->userFolder));
        ResetEvent(commandEvent);
        ResetEvent(doneEvent);
        WCHAR self[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
        if (WCHAR* slash = std::wcsrchr(self, L'\\')) *slash = 0;
        WCHAR line[MAX_PATH + 96] = {};
        StringCchPrintfW(line, ARRAYSIZE(line), L"\"%ls\\windows_gui_client_process.exe\" %hs", self, tag);
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        si.lpDesktop = bench.desktopName;
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            std::fprintf(stderr, "windows GUI sim: cannot start the GUI process (error %lu)\n", GetLastError());
            return false;
        }
        if (bench.job) AssignProcessToJobObject(bench.job, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        alive = true;
        served = 0;
        return finish();
    }
    void reopen() { open(false); }
    void close() {
        if (!process) return;
        if (alive) {
            link->command = CMD_QUIT;
            SetEvent(commandEvent);
            if (WaitForSingleObject(process, 20000) != WAIT_OBJECT_0) TerminateProcess(process, 99);
        }
        count_connections();
        CloseHandle(process);
        process = nullptr;
        alive = false;
        bench.settle();
    }

    // Gives the window something to do and waits until it is idle again.
    bool act(LONG command, LONG a = 0, LONG b = 0, const char* text = "") {
        if (!begin(command, a, b, text)) return false;
        return finish() && link->accepted;
    }
    bool begin(LONG command, LONG a = 0, LONG b = 0, const char* text = "") {
        if (!alive) return false;
        link->command = command;
        link->a = a;
        link->b = b;
        std::snprintf(link->text, sizeof(link->text), "%s", text);
        return SetEvent(commandEvent) != FALSE;
    }
    bool finish() {
        HANDLE waits[2] = {doneEvent, process};
        const DWORD r = WaitForMultipleObjects(2, waits, FALSE, 60000);
        if (r != WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(process, &code);
            std::fprintf(stderr, "windows GUI sim: the GUI process %s (exit 0x%08lX)\n", r == WAIT_TIMEOUT ? "did not answer" : "ended", code);
            alive = false;
            if (r == WAIT_TIMEOUT) TerminateProcess(process, 98);
            return false;
        }
        count_connections();
        if (link->blockedCalls != refusedSeen) {
            std::fprintf(stderr, "windows GUI sim: the window called %s\n", link->blocked);
            bench.refusedCalls += link->blockedCalls - refusedSeen;
            refusedSeen = link->blockedCalls;
        }
        // A user's actions are not instantaneous, and the service meters peers.
        bench.host.step_time(200);
        return true;
    }
    void count_connections() {
        // The connection of a held write is open but not served yet.
        const LONG added = InterlockedExchangeAdd(&link->exchanges, 0) - served - (link->holdMutations && held ? 1 : 0);
        served += added;
        bench.add_connections(added);
    }
    bool number(LONG field, int value) {
        char text[16];
        std::snprintf(text, sizeof(text), "%d", value);
        return act(CMD_TEXT, field, 0, text);
    }

    // Clicks a button whose hardware write then stays in progress, so the test
    // can go on using the window until release().
    bool hold(int button) {
        link->holdMutations = 1;
        link->waitForIdle = 0;
        HANDLE waits[2] = {heldEvent, process};
        if (!begin(CMD_CLICK, button)) return false;
        heldRun = bench.serviceRun;
        held = WaitForMultipleObjects(2, waits, FALSE, 20000) == WAIT_OBJECT_0;
        return finish() && link->accepted && held;
    }
    // Lets the write go on and waits for everything that follows from it.
    bool release() {
        let_go();
        return act(CMD_LOOK);
    }
    void let_go() {
        link->holdMutations = 0;
        // Its connection ended with the service it was made to.
        if (held && heldRun != bench.serviceRun) ++served;
        held = false;
        link->waitForIdle = 1;
        SetEvent(releaseEvent);
    }

    // The settings a user changes; the names match the TUI session driver.
    bool set_offset(int mhz) { return number(FIELD_OFFSET, mhz); }
    bool set_exclude(int points) { return number(FIELD_EXCLUDE, points); }
    bool set_memory(int mhz) { return number(FIELD_MEMORY, mhz); }
    bool set_power(int pct) { return number(FIELD_POWER, pct); }
    bool set_point(int ci, unsigned int mhz) {
        char text[16];
        std::snprintf(text, sizeof(text), "%u", mhz);
        return act(CMD_POINT, ci, 0, text);
    }
    bool set_lock(int mode, int ci, unsigned int mhz) {
        return act(CMD_LOCK, ci, mode) && (mode == LOCK_MODE_NONE || set_point(ci, mhz));
    }
    bool set_fan_auto() { return act(CMD_FAN_MODE, FAN_MODE_AUTO); }
    bool set_fan_fixed(int pct) { return act(CMD_FAN_MODE, FAN_MODE_FIXED) && number(FIELD_FAN, pct); }
    bool set_fan_curve(const FanCurveConfig& c) {
        if (!act(CMD_FAN_MODE, FAN_MODE_CURVE)) return false;
        link->curve = c;
        return act(CMD_FAN_CURVE);
    }
    bool advanced(LONG field, int mhz) {
        char text[16];
        std::snprintf(text, sizeof(text), "%d", mhz);
        return act(CMD_ADVANCED, field, 0, text);
    }
    bool set_xbar(int mhz) { return advanced(ADVANCED_XBAR, mhz); }
    bool set_sys(int mhz) { return advanced(ADVANCED_SYS, mhz); }
    bool set_video(int mhz) { return advanced(ADVANCED_VIDEO, mhz); }

    Outcome apply() { return mutate(APPLY_BTN_ID); }
    Outcome reset() { return mutate(RESET_BTN_ID); }
    void refresh() { act(CMD_CLICK, REFRESH_BTN_ID); }
    // The window has no "discard": the user closes the program.
    void discard() { reopen(); }
    bool choose_gpu(int index) { return act(CMD_GPU, index); }
    bool save(int slot) { return act(CMD_SLOT, slot) && act(CMD_CLICK, PROFILE_SAVE_ID) && !std::strncmp(link->status, "Saved ", 6); }
    bool load(int slot) { return act(CMD_SLOT, slot) && act(CMD_CLICK, PROFILE_LOAD_ID) && link->editorSlot == slot; }

    bool profile_formats(std::string* why) { const bool ok = act(CMD_FORMATS); *why = link->note; return ok; }

    gc_sim::VirtualGpuDevice& gpu() { return bench.gpu(); }
    void pass_time(unsigned long long ms) { bench.step(ms); refresh_tick(); }
    // The telemetry timer of a running window.
    void refresh_tick() { act(CMD_TIMER, FAN_TELEMETRY_TIMER_ID); }
    void hold_temperature(int c) { bench.gpu().holdTemperatureMilliC = c * 1000; }
    void release_temperature() { bench.gpu().holdTemperatureMilliC = 0; }
    void refuse_memory(int count) {
        if (!count) bench.gpu().memOffsetWriteFails = true;
        else bench.host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
            gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, (unsigned)count, 0);
    }
    void accept_memory() { bench.gpu().memOffsetWriteFails = false; bench.host.world.faultScheduler.clear_rules(); }
    // The service forgets its settings when a write and its rollback fail.
    bool recovery_needs_all_settings() const { return true; }
    // The Windows service answers a refused write with verified defaults.
    bool refused_write_resets() const { return true; }
    // What the service last said is wanted but not on the GPU.
    unsigned unverified() const { bench.settle(); return service_unverified_domains_locked(); }
    const DesiredSettings& last_request() const { return link->lastMutation.desired; }
    const ServiceRequest& last_mutation() const { return link->lastMutation; }

    const DesiredSettings& shown() const { return link->shown; }
    const DesiredSettings& accepted() const {
        static const DesiredSettings none = [] { DesiredSettings d; initialize_desired_settings_defaults(&d); d.lockCi = -1; return d; }();
        return link->activeValid ? link->active : none;
    }
    bool dirty() const { return link->dirty != 0; }
    const char* status() const {
        std::snprintf(statusText, sizeof(statusText), "%s %s%s%s%s%s%s", link->status, link->serviceError, link->boxes ? " | last message: " : "",
                      link->boxes ? link->box : "", link->shownValid ? "" : link->captureError,
                      link->blocked[0] ? " | refused: " : "", link->blocked);
        return statusText;
    }
    bool retained(DesiredSettings* out) const {
        *out = g_serviceActiveDesired;
        return g_serviceHasActiveDesired;
    }

private:
    LONG served = 0;
    bool held = false;
    int heldRun = 0;
    mutable char statusText[1100] = {};

    Outcome mutate(int button) {
        Outcome o;
        const LONG before = link->mutationsSent;
        const LONG boxes = link->boxes;
        const int writes = bench.gpu().totalHardwareWrites;
        const bool clicked = act(CMD_CLICK, button);
        o.sent = link->mutationsSent != before;
        o.writes = bench.gpu().totalHardwareWrites - writes;
        const bool said = link->boxes != boxes;
        o.unknown = std::strstr(link->status, "outcome is unknown") || (said && std::strstr(link->box, "outcome is unknown"));
        // Reset asks for confirmation first; the last box counts.
        o.applied = clicked && o.sent && !o.unknown && !link->dirty &&
            !(said && std::strncmp(link->box, "Reset will restore", 18));
        return o;
    }
};

}  // namespace win_gui_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_GUI_CLIENT_DRIVER_H
