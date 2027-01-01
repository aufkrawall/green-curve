// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_tui_session_scenarios.h -- what only the Linux editor and its socket
// can get wrong: recovery after a fan failure, several clients, lost answers,
// broken connections and daemon restarts.

#ifndef GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SCENARIOS_H
#define GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SCENARIOS_H

#if !defined(_WIN32)

#include "linux_tui_client_driver.h"
#include "client_session_scenarios.h"
#include "profile_format_scenarios.h"

namespace linux_tui_sim {

using client_model::Settings;

#define TUI_CHECK(condition, what) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "TUI scenario line %d: %s\n  editor status: %s\n", __LINE__, what, e.status()); \
            return __LINE__; \
        } \
    } while (0)

inline unsigned last_fan(Bench& b) { return b.gpu().profile.fanCount - 1u; }
inline bool emergency_duty(Bench& b) {
    const gc_sim::VirtualFanState& f = b.gpu().fans[last_fan(b)];
    return f.policy == NVML_FAN_POLICY_MANUAL && f.targetDutyPct == 100u;
}
inline bool hold_owned(Bench& b) {
    return emergency_duty(b) && b.host.ctl.fanOwnershipMarkerCommitted &&
        linux_sim_rt::disk().hasFanMarker && linux_daemon_fan_in_emergency_hold(b.host.ctl) &&
        fan_recovery_hold_published(b.host.ctl.fanFault);
}

// The daemon runs `curve` or a fixed 35 %, a memory Apply and its rollback
// fail, and the driver refuses to take the last fan back.
inline int break_fan(Bench& b, Editor& e, bool curve) {
    e.open(false);
    b.gpu().holdTemperatureMilliC = 54000;
    client_sessions::Session<Editor> s(e, "before the failure");
    const int a = s.anchor(43, 100);
    const FanCurveConfig fan = client_sessions::test_curve(3);
    TUI_CHECK(s.lock(1, LOCK_MODE_FLATTEN, a, s.stock(a) + 45u) && s.power(1, 90) &&
              (curve ? s.fan_curve(1, fan) : s.fan_fixed(1, 35)) && s.apply(1), "setup did not apply");
    TUI_CHECK(e.set_memory(450), "memory edit");
    b.gpu().fans[last_fan(b)].autoRefused = true;
    e.refuse_memory(0);
    const Outcome o = e.apply();
    e.accept_memory();
    b.gpu().fans[last_fan(b)].autoRefused = false;
    TUI_CHECK(o.sent && !o.applied, "the failing Apply was not reported as failed");
    TUI_CHECK(hold_owned(b), "the fan is not at its emergency duty");
    return 0;
}

enum Observer { SAME_EDITOR, FRESH_EDITOR, OTHER_OPEN_EDITOR };
enum Edit { EDIT_POWER, EDIT_MEMORY, EDIT_OFFSET, EDIT_LOCK, EDIT_POINT, EDIT_COUNT };

inline bool make_edit(Editor& e, int edit) {
    client_sessions::Session<Editor> s(e, "edit");
    switch (edit) {
        case EDIT_POWER: return e.set_power(95);
        case EDIT_MEMORY: return e.set_memory(250);
        case EDIT_OFFSET: return e.set_offset(10);
        case EDIT_LOCK: return e.set_lock(LOCK_MODE_NONE, -1, 0);
        default: return e.set_lock(LOCK_MODE_NONE, -1, 0) && e.set_point(s.anchor(25, 100), s.raised(s.anchor(25, 100)));
    }
}

// Editing anything but the fan after a fan failure.  Whoever does it, the
// value the user edited lands and the emergency duty stays, for good.
inline int unrelated_edit_keeps_emergency_duty(Bench& b) {
    for (int curve = 0; curve < 2; ++curve)
    for (int observer = SAME_EDITOR; observer <= OTHER_OPEN_EDITOR; ++observer)
    for (int edit = 0; edit < EDIT_COUNT; ++edit) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor first(b, "a"), second(b, "b");
        if (observer == OTHER_OPEN_EDITOR) second.open();
        if (int rc = break_fan(b, first, curve != 0)) return rc;
        Editor& e = observer == SAME_EDITOR ? first : second;
        if (observer == FRESH_EDITOR) second.open();
        e.refresh_tick();
        if (observer == SAME_EDITOR) e.discard();
        // The editor shows what the fan does, not what it was once set to.
        TUI_CHECK(e.shown().fanMode == FAN_MODE_FIXED && e.shown().fanPercent == 100 && !e.dirty(),
                  "the editor does not show the emergency duty");
        TUI_CHECK(make_edit(e, edit) && e.dirty(), "the edit was not staged");
        const Outcome o = e.apply();
        TUI_CHECK(o.applied, "an unrelated edit was not applied");
        TUI_CHECK(!e.last_request().hasFan && !(e.last_mutation().flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY),
                  "the request still carried a fan setting");
        if (edit == EDIT_POWER) TUI_CHECK(b.gpu().powerLimitMw == 237500u, "power was not applied");
        if (edit == EDIT_MEMORY) TUI_CHECK(b.gpu().scalarMemOffsetP0EffMHz == 500, "memory was not applied");
        b.step(8000);
        TUI_CHECK(hold_owned(b), "an unrelated Apply ended the emergency duty");
        // A crash, then a driver that accepts Auto: handed back exactly once.
        if (!b.restart_daemon(false)) return __LINE__;
        b.step(6000);
        TUI_CHECK(b.gpu().all_fans_auto() && !b.host.ctl.fanOwnershipMarkerCommitted,
                  "the restart did not hand the fan back");
        e.refresh();
        TUI_CHECK(e.shown().fanMode != FAN_MODE_CURVE && !(e.shown().fanMode == FAN_MODE_FIXED && e.shown().fanPercent == 35),
                  "the old fan setting is shown as active");
    }
    return 0;
}

// The draft was open and already dirty when the fan failed for another client.
inline int open_draft_does_not_revive_fan(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
    Editor other(b, "b"), e(b, "a");
    other.open();
    client_sessions::Session<Editor> s(other, "manual fan");
    TUI_CHECK(s.fan_fixed(1, 35) && s.apply(1), "setup");
    e.open();
    TUI_CHECK(e.shown().fanPercent == 35 && e.set_power(95), "draft");
    TUI_CHECK(other.set_memory(450), "other edit");
    b.gpu().fans[last_fan(b)].autoRefused = true;
    other.refuse_memory(0);
    (void)other.apply();
    other.accept_memory();
    b.gpu().fans[last_fan(b)].autoRefused = false;
    TUI_CHECK(hold_owned(b), "no emergency duty");
    // Without a refresh in between the draft is refused, not half applied.
    const int writes = b.gpu().totalHardwareWrites;
    const Outcome stale = e.apply();
    TUI_CHECK(stale.sent && !stale.applied && b.gpu().totalHardwareWrites == writes, "a stale draft was written");
    TUI_CHECK(e.shown().powerLimitPct == 95 && e.shown().fanPercent == 100, "the refusal did not merge the draft");
    TUI_CHECK(e.apply().applied && hold_owned(b) && b.gpu().powerLimitMw == 237500u, "the merged draft");
    return 0;
}

// Choosing the fan itself is what ends the hold.
inline int fan_choices_end_emergency_duty(Bench& b) {
    enum { CHOOSE_AUTO, CHOOSE_FIXED, CHOOSE_CURVE, LOAD_PROFILE, RESET_GPU, CHOICES };
    for (int curve = 0; curve < 2; ++curve)
    for (int choice = 0; choice < CHOICES; ++choice) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a");
        // A profile saved long before the failure.
        e.open();
        TUI_CHECK(e.set_memory(125) && e.set_power(97) && e.set_fan_fixed(47) && e.save(3), "profile");
        e.discard();
        if (int rc = break_fan(b, e, curve != 0)) return rc;
        e.discard();
        TUI_CHECK(e.set_memory(200), "memory edit");  // also confirms the failed setting
        bool ok = false;
        switch (choice) {
            case CHOOSE_AUTO: ok = e.set_fan_auto() && e.apply().applied; break;
            case CHOOSE_FIXED: ok = e.set_fan_fixed(45) && e.apply().applied; break;
            case CHOOSE_CURVE: ok = e.set_fan_curve(client_sessions::test_curve(4)) && e.apply().applied; break;
            case LOAD_PROFILE: ok = e.load(3) && e.apply().applied; break;
            default: ok = e.reset().applied; break;
        }
        TUI_CHECK(ok, "a deliberate fan choice was not applied");
        b.step(8000);
        TUI_CHECK(!linux_daemon_fan_in_emergency_hold(b.host.ctl) && !b.host.ctl.stateUncertain, "the hold did not end");
        e.refresh_tick();
        TUI_CHECK(!e.unverified() && !e.dirty(), "the editor still reports a problem");
        const gc_sim::VirtualFanState& f = b.gpu().fans[last_fan(b)];
        if (choice == CHOOSE_AUTO || choice == RESET_GPU)
            TUI_CHECK(b.gpu().all_fans_auto() && !b.host.ctl.fanOwnershipMarkerCommitted, "fan is not Auto");
        else
            TUI_CHECK(b.host.ctl.fanOwnershipMarkerCommitted && f.policy == NVML_FAN_POLICY_MANUAL && f.targetDutyPct != 100u,
                      "the chosen fan setting does not run");
        if (choice == CHOOSE_FIXED) TUI_CHECK(f.targetDutyPct == 45u, "wrong fixed duty");
        if (choice == LOAD_PROFILE) TUI_CHECK(f.targetDutyPct == 47u && b.gpu().scalarMemOffsetP0EffMHz == 250, "profile");
    }
    return 0;
}

// A profile picked before the failure is not a choice made about it.
inline int profile_loaded_before_failure(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
    Editor e(b, "a"), other(b, "b");
    e.open();
    TUI_CHECK(e.set_power(97) && e.set_fan_fixed(47) && e.save(3), "profile");
    e.discard();
    if (int rc = break_fan(b, other, false)) return rc;
    // `e` loaded nothing yet; load, then a second failure arrives.
    e.refresh_tick();
    TUI_CHECK(e.load(3), "load");
    b.host.ctl.fanFault.serial += 1;  // the worker reports another failed handback
    e.refresh_tick();
    TUI_CHECK(e.apply().applied && !e.last_request().hasFan && hold_owned(b), "the older choice restarted the fan");
    TUI_CHECK(b.gpu().powerLimitMw == 242500u, "the rest of the profile was not applied");
    TUI_CHECK(std::strstr(e.status(), "emergency"), "the editor does not say why the fan did not change");
    return 0;
}

// Reset must be reachable exactly when the state is uncertain.
inline int reset_leaves_uncertain_state(Bench& b) {
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    e.open();
    client_sessions::Session<Editor> s(e, "uncertain");
    TUI_CHECK(s.offset(1, 45) && s.power(1, 93) && s.apply(1), "setup");
    TUI_CHECK(e.set_memory(300), "edit");
    e.refuse_memory(0);
    (void)e.apply();
    e.accept_memory();
    TUI_CHECK(b.host.ctl.stateUncertain && (e.unverified() & SERVICE_MUTATION_DOMAIN_MEM_OFFSET), "not uncertain");
    TUI_CHECK(e.reset().applied && !b.host.ctl.stateUncertain, "Reset was not possible in the uncertain state");
    char why[256] = {};
    TUI_CHECK(client_model::gpu_matches(b.gpu(), Settings{}, why, sizeof(why)), why);
    return 0;
}

// Two editors on one daemon.  Policy: what a user did not touch follows the
// other client; what both changed is reported, and the later Apply decides.
inline int concurrent_clients(Bench& b) {
    for (const bool refreshBefore : {false, true}) {
        if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        e.open();
        client_sessions::Session<Editor> s(e, "client A");
        TUI_CHECK(s.power(1, 94) && s.memory(1, 100) && s.fan_fixed(1, 40) && s.apply(1), "setup");
        other.open();
        TUI_CHECK(e.set_offset(30), "draft A");
        TUI_CHECK(other.set_power(92) && other.set_fan_fixed(55) && other.apply().applied, "client B");
        const int writes = b.gpu().totalHardwareWrites;
        if (refreshBefore) {
            e.refresh_tick();
        } else {
            const Outcome o = e.apply();
            TUI_CHECK(o.sent && !o.applied && b.gpu().totalHardwareWrites == writes, "a draft based on old settings was written");
        }
        TUI_CHECK(e.shown().powerLimitPct == 92 && e.shown().fanPercent == 55 && e.shown().gpuOffsetMHz == 30 && e.dirty(),
                  "the draft was not merged");
        TUI_CHECK(std::strstr(e.status(), "power limit") && std::strstr(e.status(), "fan"), "the merge was not reported");
        TUI_CHECK(e.apply().applied, "Apply after the merge");
        TUI_CHECK(b.gpu().powerLimitMw == b.gpu().profile.powerDefaultMw / 100u * 92u, "client B's power limit was undone");
        TUI_CHECK(b.gpu().fans[0].targetDutyPct == 55u && b.gpu().active_scalar_gpu_offset_mhz() == 30 &&
                  b.gpu().scalarMemOffsetP0EffMHz == 200, "another setting was lost");
        // Both change the same setting: nobody loses silently.
        TUI_CHECK(e.set_power(97) && other.set_power(88), "conflict drafts");
        other.refresh_tick();
        TUI_CHECK(other.apply().applied, "client B again");
        e.refresh_tick();
        TUI_CHECK(e.shown().powerLimitPct == 97 && std::strstr(e.status(), "differs"), "the conflict was not reported");
        TUI_CHECK(e.apply().applied && b.gpu().powerLimitMw == b.gpu().profile.powerDefaultMw / 100u * 97u, "the later edit");
        // Reset by the other client while a draft is open.
        TUI_CHECK(e.set_memory(300) && other.reset().applied, "reset by B");
        e.refresh_tick();
        TUI_CHECK(e.shown().gpuOffsetMHz == 0 && e.shown().powerLimitPct == 100 && e.shown().memOffsetMHz == 300, "draft after a foreign Reset");
        TUI_CHECK(e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 0 && b.gpu().scalarMemOffsetP0EffMHz == 600 &&
                  b.gpu().powerLimitMw == b.gpu().profile.powerDefaultMw, "settings removed by Reset came back");
    }
    return 0;
}

// Same settings, other daemon or GPU: the draft must be reviewed, not sent on.
inline int identity_changes(Bench& b) {
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    e.open();
    client_sessions::Session<Editor> s(e, "identity");
    TUI_CHECK(s.power(1, 94) && s.apply(1) && e.set_offset(20), "setup");
    if (!b.restart_daemon(true)) return __LINE__;
    int writes = b.gpu().totalHardwareWrites;
    Outcome o = e.apply();
    TUI_CHECK(!o.applied && b.gpu().totalHardwareWrites == writes, "a draft for the former daemon was written");
    e.refresh();
    writes = b.gpu().totalHardwareWrites;
    o = e.apply();
    TUI_CHECK(!o.sent && b.gpu().totalHardwareWrites == writes, "a detached draft was sent");
    e.discard();
    TUI_CHECK(e.set_offset(20) && e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 20, "after review");
    // A generation change alone, with equal settings.
    TUI_CHECK(e.set_offset(35), "edit");
    ++b.host.ctl.gpuGeneration;
    writes = b.gpu().totalHardwareWrites;
    TUI_CHECK(!e.apply().applied && b.gpu().totalHardwareWrites == writes, "a draft for the former GPU generation was written");
    return 0;
}

// The connection breaks at every point of an Apply.  The editor must say what
// it knows, and the GPU must see the write zero times or once, never twice.
inline int broken_connections(Bench& b) {
    using namespace linux_sim_net;
    struct Case { Fault fault; int exchanges; bool committed, applied, unknown; };
    static const Case cases[] = {
        {FAULT_REFUSE_CONNECT, 1, false, false, false},
        {FAULT_BREAK_REQUEST, 1, false, false, false},
        // Answer lost, outcome query answered.
        {FAULT_LOSE_RESPONSE, 1, true, true, false},
        {FAULT_CUT_RESPONSE, 1, true, true, false},
        {FAULT_SILENT_RESPONSE, 1, true, true, false},
        // The query is lost as well.  A daemon that closes the connection at
        // once is not asked in a loop: the outcome is unknown by design.
        {FAULT_LOSE_RESPONSE, 2, true, false, true},
        // No query is ever answered.
        {FAULT_LOSE_RESPONSE, 1000, true, false, true},
        {FAULT_SILENT_RESPONSE, 1000, true, false, true},
    };
    net().faultSparesReads = true;
    // What one undisturbed Apply writes.
    if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
    Editor plain(b, "a");
    plain.open();
    b.gpu().holdTemperatureMilliC = 48000;
    int singleWrites = 0;
    {
        Editor& e = plain;
        TUI_CHECK(e.set_offset(45) && e.set_memory(250) && e.set_power(93), "edits");
        singleWrites = e.apply().writes;
        TUI_CHECK(singleWrites > 0, "nothing was written");
    }
    for (const Case& c : cases) {
        if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
        Editor e(b, "a");
        e.open();
        b.gpu().holdTemperatureMilliC = 48000;
        TUI_CHECK(e.set_offset(45) && e.set_memory(250) && e.set_power(93), "edits");
        const int before = b.gpu().totalHardwareWrites;
        net().fault = c.fault;
        net().faultExchanges = c.exchanges;
        const int exchanges = net().exchanges;
        const Outcome o = e.apply();
        net().fault = FAULT_NONE;
        net().faultExchanges = 0;
        TUI_CHECK(net().exchanges - exchanges < 40, "the outcome queries are not bounded");
        const int writes = b.gpu().totalHardwareWrites - before;
        TUI_CHECK(writes == (c.committed ? singleWrites : 0), "the write trace differs from a single Apply");
        TUI_CHECK(o.unknown == c.unknown, "unknown outcome misreported");
        TUI_CHECK(o.applied == c.applied, "outcome misreported");
        TUI_CHECK((b.gpu().active_scalar_gpu_offset_mhz() == 45) == c.committed, "GPU state");
        e.refresh_tick();
        TUI_CHECK(e.accepted().gpuOffsetMHz == (c.committed ? 45 : 0), "the refresh did not show the real state");
        // The same draft again: a new operation, but the same settings.
        if (!c.applied) {
            const bool stillDirty = e.dirty();
            TUI_CHECK(stillDirty == !c.committed, "the draft state after the refresh is wrong");
            if (stillDirty) TUI_CHECK(e.apply().applied, "retry");
        }
        TUI_CHECK(e.set_offset(60) && e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 60 &&
                  b.gpu().scalarMemOffsetP0EffMHz == 500, "the next correction");
    }
    // A refused operation whose refusal is lost must not read as applied.
    if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    e.open();
    TUI_CHECK(e.set_memory(250), "edit");
    e.refuse_memory(1);
    net().fault = FAULT_LOSE_RESPONSE;
    net().faultExchanges = 1;
    const Outcome o = e.apply();
    net().fault = FAULT_NONE;
    e.accept_memory();
    TUI_CHECK(o.sent && !o.applied && !o.unknown && b.gpu().scalarMemOffsetP0EffMHz == 0, "a refused write read back as applied");
    // The same operation id again answers from the journal, without a write.
    ServiceRequest replay = net().lastMutation;
    ServiceResponse answer{};
    char err[256] = {};
    const int writes = b.gpu().totalHardwareWrites;
    const bool ok = linux_daemon_send(&replay, &answer, err, sizeof(err));
    e.settle();
    TUI_CHECK(b.gpu().totalHardwareWrites == writes, "a replayed operation id wrote again");
    TUI_CHECK(!ok && answer.operationId == replay.operationId, err);
    TUI_CHECK(e.set_memory(300) && e.apply().applied && net().lastMutation.operationId != replay.operationId, "corrected retry");
    return 0;
}

inline int raw_connect() {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", linux_sim_net::net().path);
    if (fd >= 0 && ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) return fd;
    if (fd >= 0) ::close(fd);
    return -1;
}

// Peers that do not follow the protocol, and a fixture that must end cleanly
// whatever the first request does.
inline int socket_robustness(Bench& b) {
    using namespace linux_sim_net;
    // Start and stop without a single connection: stop() must not wait for one.
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    b.power_off();
    net().faultSparesReads = false;
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    // The very first request fails; the server is still waiting for a second.
    net().fault = FAULT_BREAK_REQUEST;
    net().faultExchanges = 1;
    e.open();
    net().fault = FAULT_NONE;
    TUI_CHECK(!e.state->serviceOnline, "half a request was answered");
    b.power_off();
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    e.reopen();
    TUI_CHECK(e.state->serviceOnline, "no connection after a clean start");
    // Transfers in small pieces, both directions.
    for (size_t chunk : {(size_t)1021, (size_t)97}) {
        net().chunk = chunk;
        TUI_CHECK(e.set_power(chunk == 97 ? 93 : 96) && e.apply().applied, "Apply over short transfers");
        net().chunk = 0;
        TUI_CHECK(b.gpu().powerLimitMw == b.gpu().profile.powerDefaultMw / 100u * (chunk == 97 ? 93u : 96u), "power");
    }
    const int writes = b.gpu().totalHardwareWrites;
    // Connect and leave; half a request; garbage; a peer that stops sending.
    int fd = raw_connect();
    TUI_CHECK(fd >= 0, "connect");
    ::close(fd);
    ServiceRequest half = net().lastMutation;
    half.operationId ^= 0x55u;
    fd = raw_connect();
    TUI_CHECK(::write(fd, &half, sizeof(half) / 2) == (ssize_t)(sizeof(half) / 2), "half request");
    ::close(fd);
    fd = raw_connect();
    char garbage[64];
    std::memset(garbage, 0xA5, sizeof(garbage));
    TUI_CHECK(::write(fd, garbage, sizeof(garbage)) == (ssize_t)sizeof(garbage), "garbage");
    ::close(fd);
    DaemonServer::settle();
    b.host.step_time(5000);
    net().stallPeers = true;
    fd = raw_connect();
    TUI_CHECK(::write(fd, &half, sizeof(half) / 2) == (ssize_t)(sizeof(half) / 2), "stalled request");
    drain_until_closed(fd);  // the daemon gives up at its own deadline
    net().stallPeers = false;
    ::close(fd);
    DaemonServer::settle();
    TUI_CHECK(b.gpu().totalHardwareWrites == writes, "an incomplete request reached the GPU");
    b.host.step_time(60000);  // the stalled account's hold expires
    e.refresh();
    TUI_CHECK(e.state->serviceOnline && e.set_power(98) && e.apply().applied, "the daemon does not serve after bad peers");
    // Daemon gone: definite failure, nothing unknown, draft kept.
    b.power_off();
    TUI_CHECK(e.set_power(91), "edit while the daemon is gone");
    const Outcome o = e.apply();
    TUI_CHECK(!o.sent && !o.applied && !o.unknown, "an Apply without a daemon");
    return 0;
}

// Suspend and resume with an open editor.
inline int suspend_with_open_editor(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 44)) return __LINE__;
    Editor e(b, "a");
    e.open();
    b.gpu().holdTemperatureMilliC = 44000;
    client_sessions::Session<Editor> s(e, "suspend");
    const int a = s.anchor(43, 100);
    TUI_CHECK(s.lock(1, LOCK_MODE_FLATTEN, a, s.stock(a) + 45u) && s.power(1, 90) && s.fan_fixed(1, 45) && s.apply(1), "setup");
    char result[256] = {};
    b.host.world.suspend_for(30000ull, 44, true);
    b.gpu().holdTemperatureMilliC = 44000;
    TUI_CHECK(linux_daemon_resume_restore(result, sizeof(result)), result);
    e.refresh_tick();
    TUI_CHECK(s.settled(1), "after a restored resume");
    return 0;
}

// Every kind of value a slot can hold, through the production reader and writer
// on a real file next to the test's config.ini.
inline int profile_formats_survive(Bench&) {
    const std::string path = std::string(linux_sim_net::net().directory) + "/profile-formats.ini";
    const auto save = [&](int slot, DesiredSettings* d, char* why, size_t size) {
        return save_profile_to_config_path(path.c_str(), slot, d, why, size); };
    const auto load = [&](int slot, DesiredSettings* d, char* why, size_t size) {
        return load_profile_from_config_path(path.c_str(), slot, d, why, size); };
    char why[512] = {};
    const int rc = profile_formats::round_trips(path.c_str(), save, load, why, sizeof(why));
    if (rc) std::fprintf(stderr, "profile formats: %s\n", why);
    return rc;
}

}  // namespace linux_tui_sim
#include "linux_tui_recovery_scenarios.h"
#include "client_recovery_scenarios.h"
namespace linux_tui_sim {

#undef TUI_CHECK

inline int run_all(int only = -1) {
    static Bench bench;
    if (!bench.power_on(gc_sim::make_turing_tu102_profile(1), 48)) return __LINE__;
    auto editor = std::make_unique<Editor>(bench, "s");
    const auto open = [&](const gc_sim::SimGpuProfile& profile, int temperature) {
        if (!bench.power_on(profile, temperature)) return false;
        editor->state = std::make_unique<TuiState>();
        editor->open();
        return editor->state->serviceOnline;
    };
    const gc_sim::SimGpuProfile profiles[] = {
        gc_sim::make_pascal_gp102_profile(1), gc_sim::make_turing_tu102_profile(1),
        gc_sim::make_ampere_ga102_profile(1), gc_sim::make_lovelace_ad102_profile(1),
        gc_sim::make_blackwell_gb205_profile(1)};
    const auto random_sessions = [&] {
        client_sessions::CampaignStats stats;
        for (uint32_t seed : {1u, 0x0D15EA5Eu}) {
            if (int rc = client_sessions::run_random_sessions(*editor, profiles, 5, seed, 40, 30, open, &stats)) return rc;
        }
        return client_sessions::campaign_covered(stats) ? 0 : __LINE__;
    };
    auto second = std::make_unique<Editor>(bench, "t");
    const auto failed_drafts = [&] {
        return client_recovery::failed_draft_stays_visible(*editor, *second, profiles[3], open, [&](bool off) {
            linux_sim_net::net().faultSparesReads = false;
            linux_sim_net::net().fault = off ? linux_sim_net::FAULT_REFUSE_CONNECT : linux_sim_net::FAULT_NONE;
            linux_sim_net::net().faultExchanges = off ? 1000 : 0;
        });
    };
    const auto recovery_sequences = [&] {
        client_recovery::Machine m;
        m.suspend = [&](int wake) {
            DaemonServer::settle();
            bench.host.world.suspend_for(30000ull, wake, true);
            (void)bench.host.resume_restore();
        };
        m.refuseFanHandback = [&](bool on) { bench.gpu().fans[last_fan(bench)].autoRefused = on; };
        m.held = [&] { return linux_daemon_fan_in_emergency_hold(bench.host.ctl); };
        m.failure = [&] { return fan_recovery_shown_serial(bench.host.ctl.fanFault); };
        client_recovery::RecoveryStats stats;
        for (uint32_t seed : {1u, 0x7ACEB00Cu})
            if (int rc = client_recovery::run_recovery_sequences(*editor, *second, profiles + 1, 4, seed, 40, 24, open, m, &stats)) return rc;
        return client_recovery::recovery_covered(stats) ? 0 : __LINE__;
    };
    struct Part { const char* name; std::function<int()> run; };
    const Part parts[] = {
        {"setting chains", [&] { return client_sessions::run_chains(*editor, profiles, 5, open); }},
        {"edit orders", [&] { return client_sessions::run_edit_orders(*editor, profiles[4], open); }},
        {"fan curve behaviour", [&] { return client_sessions::run_fan_curve_behaviour(*editor, profiles[4], open); }},
        {"profile files", [&] { return client_sessions::run_profiles(*editor, profiles[4], open); }},
        {"refused writes", [&] { return client_sessions::run_rejected_then_corrected(*editor, profiles[3], open); }},
        {"random sessions", random_sessions},
        {"unrelated edit after a fan failure", [&] { return unrelated_edit_keeps_emergency_duty(bench); }},
        {"open draft during a fan failure", [&] { return open_draft_does_not_revive_fan(bench); }},
        {"fan choice after a fan failure", [&] { return fan_choices_end_emergency_duty(bench); }},
        {"profile loaded before a fan failure", [&] { return profile_loaded_before_failure(bench); }},
        {"Reset in an uncertain state", [&] { return reset_leaves_uncertain_state(bench); }},
        {"concurrent clients", [&] { return concurrent_clients(bench); }},
        {"daemon and GPU identity", [&] { return identity_changes(bench); }},
        {"broken connections", [&] { return broken_connections(bench); }},
        {"socket robustness", [&] { return socket_robustness(bench); }},
        {"suspend with an open editor", [&] { return suspend_with_open_editor(bench); }},
        {"profile formats", [&] { return profile_formats_survive(bench); }},
        {"controls on the screen", [&] { return controls_on_screen(bench); }},
        {"driver takes the fan back", [&] { return driver_auto_ends_the_hold(bench); }},
        {"fan choice for an earlier failure", [&] { return fan_choice_for_an_earlier_failure(bench); }},
        {"settings lost in a resume", [&] { return settings_lost_in_a_resume(bench); }},
        {"choosing the held duty", [&] { return choosing_the_held_duty(bench); }},
        {"what a failed Apply says", [&] { return failed_apply_says_what_happened(bench); }},
        {"unconfirmed without a baseline reset", [&] { return unconfirmed_without_a_baseline_reset(bench); }},
        {"failed draft", failed_drafts},
        {"recovery sequences", recovery_sequences},
    };
    if (only >= (int)(sizeof(parts) / sizeof(parts[0]))) return __LINE__;  // a part that does not exist has not passed
    int index = 0;
    for (const Part& part : parts) {
        if (only >= 0 && only != index++) continue;
        if (int rc = part.run()) {
            std::fprintf(stderr, "TUI session part '%s' failed (%d)\n", part.name, rc);
            linux_sim_rt::log_ring().dump(stderr);
            bench.power_off();
            return rc;
        }
    }
    bench.power_off();
    return 0;
}

}  // namespace linux_tui_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SCENARIOS_H
