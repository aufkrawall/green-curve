// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_tui_client_driver.h -- drives the production TUI against the
// production daemon.
//
// Every edit is a real input event: a click on the hit box the renderer laid
// out, typed characters, Enter.  Everything that follows is production code:
// field validation, staging, dirty and baseline tracking, request preparation,
// the socket client with its deadlines and outcome recovery, the daemon's
// accept loop and request handling, the backend, and the response handling in
// the editor.  Virtual are the GPU, the clock and the daemon's /var/lib files;
// config.ini is a real file in a temporary directory.

#ifndef GREEN_CURVE_TESTS_LINUX_TUI_CLIENT_DRIVER_H
#define GREEN_CURVE_TESTS_LINUX_TUI_CLIENT_DRIVER_H

#if !defined(_WIN32)

#ifndef GREEN_CURVE_SIM_SOCKET
#define GREEN_CURVE_SIM_SOCKET 1
#endif
#include "linux_full_sim_scenarios.h"
#include "client_settings_model.h"
#include "linux_tui_internal.h"

#include <algorithm>
#include <dirent.h>
#include <functional>
#include <memory>
#include <string>

void linux_tui_test_start(TuiState* state, const char* configPath);

namespace linux_tui_sim {

// The daemon behind a socket.  Bounded on every path: stop() wakes the accept
// loop through its own stop pipe, so a failed client can never leave a join
// waiting for a connection that will not come.
struct DaemonServer {
    linux_sim::SimDaemonHost& host;
    pthread_t thread{};
    int listenFd = -1;
    bool running = false;

    explicit DaemonServer(linux_sim::SimDaemonHost& h) : host(h) {}
    ~DaemonServer() { stop(); }
    DaemonServer(const DaemonServer&) = delete;
    DaemonServer& operator=(const DaemonServer&) = delete;

    static void* serve(void* arg) {
        DaemonServer* self = static_cast<DaemonServer*>(arg);
        linux_sim_net::server_thread() = true;
        (void)daemon_serve_until_stopped(self->host.ctl, self->listenFd);
        linux_sim_net::Net& n = linux_sim_net::net();
        pthread_mutex_lock(&n.mu);
        n.serverStopped = true;
        pthread_cond_broadcast(&n.cond);
        pthread_mutex_unlock(&n.mu);
        return nullptr;
    }

    bool start() {
        linux_sim_net::Net& n = linux_sim_net::net();
        if (!n.directory[0]) {
            std::snprintf(n.directory, sizeof(n.directory), "/tmp/gc-tui-XXXXXX");
            if (!::mkdtemp(n.directory)) { n.directory[0] = 0; return false; }
            std::snprintf(n.path, sizeof(n.path), "%s/d.sock", n.directory);
        }
        g_daemonAdmissionTable = ServiceIpcAdmissionTable{};
        ::unlink(n.path);
        listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", n.path);
        if (listenFd < 0 ||
            ::bind(listenFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listenFd, GC_DAEMON_LISTEN_BACKLOG) != 0 ||
            ::pipe2(g_shutdownPipe, O_CLOEXEC) != 0) { close_fds(); return false; }
        n.serverStopped = false;
        n.serverIdle = false;
        if (pthread_create(&thread, nullptr, serve, this) != 0) { close_fds(); return false; }
        running = true;
        return true;
    }

    // Waits until the accept loop is back in its poll, so the virtual world is
    // never touched from two threads.
    static void settle() {
        linux_sim_net::Net& n = linux_sim_net::net();
        pthread_mutex_lock(&n.mu);
        while (!n.serverIdle && !n.serverStopped) pthread_cond_wait(&n.cond, &n.mu);
        pthread_mutex_unlock(&n.mu);
    }

    void stop() {
        if (running) {
            const char byte = 1;
            (void)!::write(g_shutdownPipe[1], &byte, 1);
            pthread_join(thread, nullptr);
            running = false;
        }
        close_fds();
    }

    void close_fds() {
        if (listenFd >= 0) ::close(listenFd);
        listenFd = -1;
        for (int i = 0; i < 2; ++i) {
            if (g_shutdownPipe[i] >= 0) ::close(g_shutdownPipe[i]);
            g_shutdownPipe[i] = -1;
        }
    }
};

inline void remove_directory(const char* path) {
    if (!path || !path[0]) return;
    if (DIR* d = ::opendir(path)) {
        while (struct dirent* e = ::readdir(d)) {
            if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
            const std::string child = std::string(path) + "/" + e->d_name;
            if (::unlink(child.c_str()) != 0) (void)::rmdir(child.c_str());
        }
        ::closedir(d);
    }
    (void)::rmdir(path);
}

// One daemon with its GPUs; editors connect to it.
struct Bench {
    linux_sim::SimDaemonHost host{};
    std::unique_ptr<DaemonServer> server;

    ~Bench() { power_off(); remove_directory(linux_sim_net::net().directory); linux_sim_net::net().directory[0] = 0; }

    void power_off(bool clean = true) {
        if (!server) return;
        server->stop();
        server.reset();
        host.stop_daemon(clean);
    }
    bool power_on(const gc_sim::SimGpuProfile& profile, int temperatureC) {
        power_off();
        host.reset_all();
        host.world.add_gpu(profile, temperatureC, 25);
        return serve();
    }
    bool serve() {
        if (!host.start_daemon()) return false;
        server = std::make_unique<DaemonServer>(host);
        return server->start();
    }
    bool restart_daemon(bool clean) { power_off(clean); return serve(); }
    void step(unsigned long long ms) { DaemonServer::settle(); host.step_time(ms); }
    gc_sim::VirtualGpuDevice& gpu(unsigned int i = 0) { return host.world.gpus[i]; }
};

struct Outcome {
    bool applied = false;
    bool sent = false;      // a mutation left the editor
    bool unknown = false;   // reported as unknown, not as failed
    int writes = 0;
};

class Editor {
public:
    explicit Editor(Bench& b, const char* name = "a") : bench(b), state(std::make_unique<TuiState>()) {
        std::snprintf(config, sizeof(config), "%s/config-%s.ini", linux_sim_net::net().directory, name);
    }

    Bench& bench;
    std::unique_ptr<TuiState> state;
    char config[128] = {};

    void open(bool freshConfig = true) {
        if (freshConfig) ::unlink(config);
        linux_tui_test_start(state.get(), config);
        settle();
        tui_render(state.get());
    }
    // The program closed and started again on the same config.ini.
    void reopen() { state = std::make_unique<TuiState>(); open(false); }

    void settle() {
        DaemonServer::settle();
        bench.host.sync_worker_after_request();
        // A user's actions are not instantaneous, and the daemon meters peers.
        bench.host.step_time(200);
    }

    void event(const TuiInputEvent& e) {
        tui_handle_event(state.get(), e);
        settle();
        tui_render(state.get());
    }
    void key(char c) { TuiInputEvent e = {}; e.type = TUI_INPUT_CHARACTER; e.character = c; event(e); }
    void special(TuiInputType type) { TuiInputEvent e = {}; e.type = type; event(e); }
    void type(const char* text) { while (*text) key(*text++); }

    // Everything below goes through what the renderer drew: a control that is
    // not on the screen cannot be used, and the test fails there.  What an
    // action does without a screen is the semantics test's business (controls_on_screen).
    bool click(ActionType action, int index, int value) {
        const ClickAction* a = drawn(action, index, value);
        if (!a) return false;
        TuiInputEvent e = {};
        e.type = TUI_INPUT_MOUSE;
        e.mousePress = true;
        e.mouseX = a->x1;
        e.mouseY = a->y1;
        event(e);
        return true;
    }
    bool press(ActionType action, int index, int value, const char* what) {
        if (click(action, index, value)) return true;
        std::fprintf(stderr, "TUI driver: '%s' is not on the screen (tab %d, action %d/%d/%d, %zu controls drawn)\n", what,
                     (int)state->tab, (int)action, index, value, state->layout.actions.size());
        return false;
    }
    const ClickAction* drawn(ActionType type, int index, int value) const {
        for (const ClickAction& a : state->layout.actions)
            if (a.type == type && a.index == index && a.value == value) return &a;
        return nullptr;
    }
    // The characters inside a drawn control.
    std::string text_of(const ClickAction& a) const {
        std::string text;
        for (int y = std::max(a.y1, 1); y <= std::min(a.y2, state->layout.height); ++y)
            for (int x = std::max(a.x1, 1); x <= std::min(a.x2, state->layout.width); ++x) {
                const size_t cell = (size_t)(y - 1) * state->layout.width + (x - 1);
                if (cell < state->layout.cells.size()) text += state->layout.cells[cell].glyph;
            }
        return text;
    }
    void wheel(bool down) {
        TuiInputEvent e = {};
        e.type = TUI_INPUT_MOUSE;
        e.mousePress = true;
        e.mouseButton = down ? 65 : 64;
        e.mouseX = e.mouseY = 1;
        event(e);
    }
    // Turns the wheel until the row is drawn, as a user would.
    bool scroll_to(ActionType type, int index, int value) {
        for (int way = 0; way < 2; ++way)
            for (int turn = 0; turn < VF_NUM_POINTS; ++turn) {
                if (drawn(type, index, value)) return true;
                const int vf = state->vfScroll, fan = state->fanScroll;
                wheel(way != 0);
                if (vf == state->vfScroll && fan == state->fanScroll) break;
            }
        return drawn(type, index, value) != nullptr;
    }
    bool tab(TuiTab t) {
        return state->tab == t || (press(ACTION_TAB_SET, 0, t, "tab") && state->tab == t);
    }

    bool field(TuiField f, int index, int value) {
        const TuiTab where = f >= TUI_FIELD_FAN_FIXED && f <= TUI_FIELD_FAN_PERCENT ? TUI_TAB_FAN
            : f >= TUI_FIELD_XBAR_OFFSET ? TUI_TAB_ADVANCED : TUI_TAB_VF;
        if (!tab(where)) return false;
        if (f == TUI_FIELD_VF_TARGET || f == TUI_FIELD_FAN_TEMPERATURE || f == TUI_FIELD_FAN_PERCENT)
            (void)scroll_to(ACTION_FIELD_EDIT, f, index);
        if (!enter(f, index, value)) return false;
        const ClickAction* shown = drawn(ACTION_FIELD_EDIT, f, index);
        const std::string now = shown ? text_of(*shown) : std::string("not drawn");
        const size_t digits = now.find_first_of("+-0123456789");
        if (digits == std::string::npos || std::atoi(now.c_str() + digits) != value) {
            std::fprintf(stderr, "TUI driver: field %d/%d shows \"%s\" after typing %d\n", (int)f, index, now.c_str(), value);
            return false;
        }
        return true;
    }
    // Opens a drawn field, types and confirms.
    bool enter(TuiField f, int index, int value) {
        if (!press(ACTION_FIELD_EDIT, f, index, "field")) return false;
        if (!state->edit.active || state->edit.field != f || state->edit.index != index) {
            std::fprintf(stderr, "TUI driver: the click did not open field %d/%d\n", (int)f, index);
            return false;
        }
        char text[16];
        std::snprintf(text, sizeof(text), "%d", value);
        type(text);
        special(TUI_INPUT_ENTER);
        return !state->edit.active;
    }

    // The settings a user changes; the names match the GUI session driver.
    bool set_offset(int mhz) { return field(TUI_FIELD_GPU_OFFSET, 0, mhz); }
    bool set_exclude(int points) { return field(TUI_FIELD_EXCLUDED_POINTS, 0, points); }
    bool set_memory(int mhz) { return field(TUI_FIELD_MEMORY_OFFSET, 0, mhz); }
    bool set_power(int pct) { return field(TUI_FIELD_POWER_LIMIT, 0, pct); }
    bool set_point(int ci, unsigned int mhz) { return field(TUI_FIELD_VF_TARGET, ci, (int)mhz); }
    // Marks the point in the list, then uses the buttons above it.
    bool lock_button(int ci, int mode) {
        return tab(TUI_TAB_VF) && scroll_to(ACTION_VF_SELECT, ci, 0) && press(ACTION_VF_SELECT, ci, 0, "VF point") &&
            press(ACTION_LOCK_CYCLE, ci, mode, "lock mode") && (state->desired.hasLock ? (int)state->desired.lockMode : 0) == mode;
    }
    bool set_lock(int mode, int ci, unsigned int mhz) {
        if (state->desired.hasLock && (mode == LOCK_MODE_NONE || state->desired.lockCi != ci) &&
            !lock_button(state->desired.lockCi, LOCK_MODE_NONE)) return false;
        return mode == LOCK_MODE_NONE || (lock_button(ci, mode) && set_point(ci, mhz));
    }
    bool set_fan_mode(int mode) {
        return tab(TUI_TAB_FAN) && press(ACTION_FAN_MODE_SET, 0, mode, "fan mode") && state->desired.fanMode == mode;
    }
    bool set_fan_auto() { return set_fan_mode(FAN_MODE_AUTO); }
    bool set_fan_fixed(int pct) { return set_fan_mode(FAN_MODE_FIXED) && field(TUI_FIELD_FAN_FIXED, 0, pct); }
    // The editor may hold a value back at a neighbour; the next pass goes on.
    bool fan_value(TuiField f, int i, int value) {
        return tab(TUI_TAB_FAN) && scroll_to(ACTION_FIELD_EDIT, f, i) && enter(f, i, value);
    }
    bool toggle_fan_point(int i) {
        return scroll_to(ACTION_FAN_POINT_ENABLE, i, 0) && press(ACTION_FAN_POINT_ENABLE, i, 0, "fan point");
    }
    bool set_fan_curve(const FanCurveConfig& c) {
        if (!set_fan_mode(FAN_MODE_CURVE)) return false;
        // Widen first: a point may not cross its enabled neighbours.
        for (int i = FAN_CURVE_MAX_POINTS - 1; i >= 0; --i)
            if (!c.points[i].enabled && state->desired.fanCurve.points[i].enabled && !toggle_fan_point(i)) return false;
        for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i)
            if (c.points[i].enabled && !state->desired.fanCurve.points[i].enabled && !toggle_fan_point(i)) return false;
        for (int pass = 0; pass < FAN_CURVE_MAX_POINTS; ++pass) {
            bool done = true;
            for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
                if (!c.points[i].enabled) continue;
                const FanCurvePoint& p = state->desired.fanCurve.points[i];
                if (p.temperatureC != c.points[i].temperatureC) { done = false; if (!fan_value(TUI_FIELD_FAN_TEMPERATURE, i, c.points[i].temperatureC)) return false; }
                if (p.fanPercent != c.points[i].fanPercent) { done = false; if (!fan_value(TUI_FIELD_FAN_PERCENT, i, c.points[i].fanPercent)) return false; }
            }
            if (done) break;
        }
        if (!field(TUI_FIELD_FAN_POLL, 0, c.pollIntervalMs) || !field(TUI_FIELD_FAN_HYSTERESIS, 0, c.hysteresisC)) return false;
        if ((state->desired.fanCurve.zeroRpmEnabled != 0) != (c.zeroRpmEnabled != 0) &&
            !press(ACTION_FAN_ZERO_RPM_TOGGLE, 0, 0, "zero RPM")) return false;
        if (c.zeroRpmEnabled && !field(TUI_FIELD_FAN_ZERO_RPM_HYSTERESIS, 0, c.zeroRpmHysteresisC)) return false;
        return client_model::same_fan_curve(state->desired.fanCurve, c);
    }
    bool set_xbar(int mhz) { return field(TUI_FIELD_XBAR_OFFSET, 0, mhz); }
    bool set_sys(int mhz) { return field(TUI_FIELD_SYS_CLK_OFFSET, 0, mhz); }
    bool set_video(int mhz) { return field(TUI_FIELD_VIDEO_CLK_OFFSET, 0, mhz); }

    Outcome apply() { return mutate([&] { key('g'); }); }
    Outcome reset() { return mutate([&] { (void)press(ACTION_APPLY_RESET, 0, 0, "RESET GPU"); }); }
    void refresh() { key('r'); }
    void discard() { (void)(tab(TUI_TAB_PROFILES) && press(ACTION_RESET_DRAFT, 0, 0, "RESET DRAFT")); }
    bool save(int slot) {
        key((char)('0' + slot));
        key('s');
        if (state->saveConfirmPending) key('y');
        return state->slotRecord.editorSlot == slot && !state->saveConfirmPending;
    }
    bool load(int slot) {
        key((char)('0' + slot));
        key('l');
        if (state->profileLoadPending) key('y');
        return state->loadedProfile && state->currentSlot == slot && !state->profileLoadPending;
    }

    // Interface shared with the GUI driver (client_session_scenarios.h).
    gc_sim::VirtualGpuDevice& gpu() { return bench.gpu(); }
    void pass_time(unsigned long long ms) { bench.step(ms); refresh_tick(); }
    // What the running program does once a second.
    void refresh_tick() { tui_refresh_service(state.get(), false); settle(); tui_render(state.get()); }
    void hold_temperature(int c) { bench.gpu().holdTemperatureMilliC = c * 1000; }
    void release_temperature() { bench.gpu().holdTemperatureMilliC = 0; }
    // The driver refuses the next `count` memory writes; 0 refuses all of them.
    void refuse_memory(int count) {
        if (!count) bench.gpu().memOffsetWriteFails = true;
        else bench.host.world.faultScheduler.add_api_fault("nvmlDeviceSetClockOffsets(MEM)",
            gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, (unsigned)count, 0);
    }
    void accept_memory() { bench.gpu().memOffsetWriteFails = false; bench.host.world.faultScheduler.clear_rules(); }
    // The TUI sends every setting it shows, which confirms all of them again.
    bool recovery_needs_all_settings() const { return false; }
    // What a refused write leaves: the settings from before it.
    bool refused_write_resets() const { return false; }
    unsigned unverified() const { return state->service.state.unverifiedDomains; }
    const DesiredSettings& last_request() const { return linux_sim_net::net().lastMutation.desired; }
    const ServiceRequest& last_mutation() const { return linux_sim_net::net().lastMutation; }

    const DesiredSettings& shown() const { return state->desired; }
    const DesiredSettings& accepted() const { return state->acceptedDesired; }
    bool dirty() const { return state->dirty; }
    const char* status() const { return state->status; }
    bool retained(DesiredSettings* out) const {
        *out = bench.host.ctl.activeDesired;
        return bench.host.ctl.hasActiveDesired;
    }

private:
    template <class Send>
    Outcome mutate(Send send) {
        Outcome o;
        linux_sim_net::Net& n = linux_sim_net::net();
        const int before = n.mutationsSubmitted;
        const int writes = bench.gpu().totalHardwareWrites;
        send();
        o.sent = n.mutationsSubmitted != before;
        o.writes = bench.gpu().totalHardwareWrites - writes;
        o.unknown = std::strstr(state->status, "outcome unknown") != nullptr;
        o.applied = o.sent && !o.unknown && std::strncmp(state->status, "Apply failed", 12) &&
                    std::strncmp(state->status, "GPU reset failed", 16) &&
                    std::strncmp(state->status, "Apply blocked", 13) && !state->dirty;
        return o;
    }
};

}  // namespace linux_tui_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_TUI_CLIENT_DRIVER_H
