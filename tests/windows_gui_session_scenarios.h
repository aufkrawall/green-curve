// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_gui_session_scenarios.h -- what only the Windows window, its mutation
// queue and its pipe can get wrong: writes in progress, lost answers, service
// restarts, users, and the fan after a failure.

#ifndef GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SCENARIOS_H
#define GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SCENARIOS_H

#if defined(_WIN32)

#include "windows_gui_client_driver.h"
#include "client_session_scenarios.h"

#include <functional>

namespace win_gui_sim {

using client_model::Settings;

#define GUI_CHECK(condition, what) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "GUI scenario line %d: %s\n  editor status: %s\n", __LINE__, what, e.status()); \
            return __LINE__; \
        } \
    } while (0)

inline unsigned last_fan(Bench& b) { return b.gpu().profile.fanCount - 1u; }
inline bool power_is(Bench& b, unsigned pct) { return b.gpu().powerLimitMw == b.gpu().profile.powerDefaultMw / 100u * pct; }
inline bool emergency_duty(Bench& b) {
    const gc_sim::VirtualFanState& f = b.gpu().fans[last_fan(b)];
    return f.policy == NVML_FAN_POLICY_MANUAL && f.targetDutyPct == 100u;
}
// The duty runs, the service owns it, and says so.
inline bool hold_owned(Bench& b) {
    b.settle();
    return emergency_duty(b) && fan_recovery_hold_published(g_serviceFanFault) &&
        g_serviceHasActiveDesired && g_serviceActiveDesired.hasFan &&
        g_serviceActiveDesired.fanMode == FAN_MODE_FIXED && g_serviceActiveDesired.fanPercent == 100;
}

// The service runs `curve` or a fixed 35 %, a memory Apply fails, and the
// driver refuses to take the last fan back.
inline int break_fan(Bench& b, Editor& e, bool curve) {
    if (!e.open(false)) return __LINE__;
    e.hold_temperature(54);
    client_sessions::Session<Editor> s(e, "before the failure");
    const FanCurveConfig fan = client_sessions::test_curve(3);
    GUI_CHECK(s.power(1, 90) && (curve ? s.fan_curve(1, fan) : s.fan_fixed(1, 35)) && s.apply(1), "setup did not apply");
    GUI_CHECK(e.set_memory(450), "memory edit");
    b.gpu().fans[last_fan(b)].autoRefused = true;
    e.refuse_memory(1);
    const Outcome o = e.apply();
    e.accept_memory();
    GUI_CHECK(o.sent && !o.applied, "the failing Apply was not reported as failed");
    char state[200];
    const gc_sim::VirtualFanState& f = b.gpu().fans[last_fan(b)];
    std::snprintf(state, sizeof(state), "no emergency duty: policy %d duty %u, fault kind %d handback %d serial %u, runtime %d, intent %d %d/%d",
                  (int)f.policy, f.targetDutyPct, (int)g_serviceFanFault.kind, (int)g_serviceFanFault.handback, (unsigned)g_serviceFanFault.serial,
                  g_app.fanFixedRuntimeActive ? 1 : 0, g_serviceActiveDesired.hasFan ? 1 : 0, g_serviceActiveDesired.fanMode, g_serviceActiveDesired.fanPercent);
    GUI_CHECK(hold_owned(b), state);
    return 0;
}

enum Observer { SAME_WINDOW, NEW_WINDOW, OTHER_OPEN_WINDOW };
enum Edit { EDIT_POWER, EDIT_MEMORY, EDIT_OFFSET, EDIT_LOCK, EDIT_POINT, EDIT_COUNT };

inline bool make_edit(Editor& e, int edit) {
    client_sessions::Session<Editor> s(e, "edit");
    const int low = s.anchor(25, 100), anchor = s.anchor(43, 100);
    switch (edit) {
        case EDIT_POWER: return e.set_power(95);
        case EDIT_MEMORY: return e.set_memory(250);
        case EDIT_OFFSET: return e.set_offset(15);
        case EDIT_LOCK: return e.set_lock(LOCK_MODE_FLATTEN, anchor, s.stock(anchor) + 45u);
        default: return e.set_point(low, s.raised(low));
    }
}

// Editing anything but the fan after a fan failure.  Whoever does it, the
// value the user edited lands and the emergency duty stays, for good.
inline int unrelated_edit_keeps_emergency_duty(Bench& b) {
    for (int curve = 0; curve < 2; ++curve)
    for (int observer = SAME_WINDOW; observer <= OTHER_OPEN_WINDOW; ++observer)
    for (int edit = 0; edit < EDIT_COUNT; ++edit) {
        // Every edit with every observer, every edit with both fan modes.
        if (curve && observer != edit % 3) continue;
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor first(b, "a"), second(b, "b");
        if (observer == OTHER_OPEN_WINDOW && !second.open()) return __LINE__;
        if (int rc = break_fan(b, first, curve != 0)) return rc;
        Editor& e = observer == SAME_WINDOW ? first : second;
        if (observer == NEW_WINDOW && !second.open()) return __LINE__;
        e.refresh();
        if (observer == SAME_WINDOW) e.discard();
        GUI_CHECK(e.shown().fanMode == FAN_MODE_FIXED && e.shown().fanPercent == 100 && !e.dirty(),
                  "the window does not show the emergency duty");
        GUI_CHECK(make_edit(e, edit) && e.dirty(), "the edit was not staged");
        GUI_CHECK(e.apply().applied, "an unrelated edit was not applied");
        GUI_CHECK(!e.last_request().hasFan && !(e.last_mutation().flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY),
                  "the request still carried a fan setting");
        if (edit == EDIT_POWER) GUI_CHECK(power_is(b, 95), "power was not applied");
        if (edit == EDIT_MEMORY) GUI_CHECK(b.gpu().scalarMemOffsetP0EffMHz == 500, "memory was not applied");
        if (edit == EDIT_OFFSET) GUI_CHECK(e.accepted().gpuOffsetMHz == 15, "the offset was not applied");
        b.step(8000);
        GUI_CHECK(hold_owned(b), "an unrelated Apply ended the emergency duty");
        // A crash while the driver still refuses Auto keeps the fan owned and
        // cooling; once it accepts, the next start hands the fan back.
        if (!b.restart_service(false)) return __LINE__;
        b.step(3000);
        GUI_CHECK(emergency_duty(b), "the fan lost its emergency duty over a restart");
        b.gpu().fans[last_fan(b)].autoRefused = false;
        if (!b.restart_service(false)) return __LINE__;
        b.step(6000);
        GUI_CHECK(b.gpu().all_fans_auto(), "the restart did not hand the fan back");
        e.reopen();
        GUI_CHECK(e.shown().fanMode == FAN_MODE_AUTO, "the old fan setting is shown as active");
    }
    return 0;
}

// The draft was open and already dirty when the fan failed for another window.
inline int open_draft_does_not_revive_fan(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
    Editor other(b, "b"), e(b, "a");
    if (!other.open()) return __LINE__;
    client_sessions::Session<Editor> s(other, "manual fan");
    GUI_CHECK(s.fan_fixed(1, 35) && s.apply(1), "setup");
    GUI_CHECK(e.open() && e.shown().fanPercent == 35 && e.set_power(95), "draft");
    GUI_CHECK(other.set_memory(450), "other edit");
    b.gpu().fans[last_fan(b)].autoRefused = true;
    other.refuse_memory(1);
    (void)other.apply();
    other.accept_memory();
    GUI_CHECK(hold_owned(b), "no emergency duty");
    // Whether or not the window learned of the failure before the click.
    const Outcome first = e.apply();
    if (!first.applied) {
        GUI_CHECK(hold_owned(b), "a stale draft ended the emergency duty");
        e.refresh();
        GUI_CHECK(e.shown().powerLimitPct == 95 && e.shown().fanPercent == 100, "the draft does not show the held fan");
        GUI_CHECK(e.apply().applied, "the reviewed draft");
    }
    GUI_CHECK(hold_owned(b) && power_is(b, 95), "the draft restarted the fan");
    return 0;
}

// Choosing the fan itself is what ends the hold.
inline int fan_choices_end_emergency_duty(Bench& b) {
    enum { CHOOSE_AUTO, CHOOSE_FIXED, CHOOSE_CURVE, LOAD_PROFILE, RESET_GPU, CHOICES };
    for (int choice = 0; choice < CHOICES; ++choice) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a");
        GUI_CHECK(e.open() && e.set_memory(125) && e.set_power(97) && e.set_fan_fixed(47) && e.save(3), "profile");
        if (int rc = break_fan(b, e, choice % 2 != 0)) return rc;
        b.gpu().fans[last_fan(b)].autoRefused = false;
        e.discard();
        GUI_CHECK(e.set_memory(200), "memory edit");
        bool ok = false;
        switch (choice) {
            case CHOOSE_AUTO: ok = e.set_fan_auto() && e.apply().applied; break;
            case CHOOSE_FIXED: ok = e.set_fan_fixed(45) && e.apply().applied; break;
            case CHOOSE_CURVE: ok = e.set_fan_curve(client_sessions::test_curve(4)) && e.apply().applied; break;
            case LOAD_PROFILE: ok = e.load(3) && e.apply().applied; break;
            default: ok = e.reset().applied; break;
        }
        GUI_CHECK(ok, "a deliberate fan choice was not applied");
        b.step(8000);
        GUI_CHECK(!fan_recovery_hold_published(g_serviceFanFault), "the hold did not end");
        const gc_sim::VirtualFanState& f = b.gpu().fans[last_fan(b)];
        if (choice == CHOOSE_AUTO || choice == RESET_GPU)
            GUI_CHECK(b.gpu().all_fans_auto(), "the fan is not Auto");
        else
            GUI_CHECK(f.policy == NVML_FAN_POLICY_MANUAL && f.targetDutyPct != 100u, "the chosen fan setting does not run");
        if (choice == CHOOSE_FIXED) GUI_CHECK(f.targetDutyPct == 45u, "wrong fixed duty");
        if (choice == LOAD_PROFILE) GUI_CHECK(f.targetDutyPct == 47u && b.gpu().scalarMemOffsetP0EffMHz == 250, "profile");
        if (choice != RESET_GPU && choice != LOAD_PROFILE)
            GUI_CHECK(b.gpu().scalarMemOffsetP0EffMHz == 400, "the other edit was lost");
    }
    return 0;
}

// The window sends only what changed where that is possible, everything where
// the graphics settings change, and nothing when nothing changed.
inline int request_shapes(Bench& b) {
    if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    e.hold_temperature(48);
    client_sessions::Session<Editor> s(e, "request shapes");
    GUI_CHECK(s.offset(1, 45) && s.memory(1, 200) && s.fan_curve(1, client_sessions::test_curve(3)) && s.apply(1), "setup");
    GUI_CHECK(e.last_request().hasGpuOffset && e.last_request().hasMemOffset && e.last_request().hasFan, "full request");
    const int curveWrites = b.gpu().totalHardwareWrites;
    GUI_CHECK(s.power(1, 92) && s.apply(1), "power");
    GUI_CHECK(!e.last_request().resetOcBeforeApply && b.gpu().totalHardwareWrites - curveWrites <= 2,
              "a power edit rewrote other settings");
    GUI_CHECK(s.fan_fixed(1, 44) && s.apply(1), "fan");
    GUI_CHECK(!e.last_request().resetOcBeforeApply && !e.last_request().hasGpuOffset && !e.last_request().hasMemOffset &&
              e.last_request().hasFan, "a fan edit is not a fan-only request");
    const LONG sent = e.link->mutationsSent;
    const int writes = b.gpu().totalHardwareWrites;
    GUI_CHECK(!e.apply().sent && !e.dirty(), "Apply without a change");
    // An edit taken back leaves nothing to apply either.
    GUI_CHECK(e.set_power(95) && e.set_power(92), "edit and undo");
    GUI_CHECK(!e.apply().sent && e.link->mutationsSent == sent && b.gpu().totalHardwareWrites == writes, "an undone edit was sent");
    return 0;
}

// The user goes on while a write is in progress.
inline int writes_in_progress(Bench& b) {
    enum { DRAFT_WHILE_APPLYING, SECOND_APPLY, RESET_BEHIND_APPLY, APPLY_BEHIND_RESET,
           SERVICE_RESTARTS, WINDOW_CLOSES, WRITE_FAILS, CASES };
    for (int c = 0; c < CASES; ++c) {
        if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
        Editor e(b, "a");
        if (!e.open()) return __LINE__;
        e.hold_temperature(48);
        GUI_CHECK(e.set_offset(30) && e.set_memory(100), "edit A");
        if (c == WRITE_FAILS) e.refuse_memory(1);
        GUI_CHECK(e.hold(APPLY_BTN_ID) && e.link->mutationsSent == 0, "the write is not in progress");
        if (c == RESET_BEHIND_APPLY || c == APPLY_BEHIND_RESET) {
            GUI_CHECK(e.act(CMD_CLICK, RESET_BTN_ID), "Reset during a write");
            if (c == APPLY_BEHIND_RESET) {
                // Reset must not be lost to a later Apply.
                (void)(e.set_power(91) && e.act(CMD_CLICK, APPLY_BTN_ID));
            }
            GUI_CHECK(e.release(), "release");
            GUI_CHECK(e.link->mutationsSent == 2 && e.link->sentCommands[0] == SERVICE_CMD_APPLY &&
                      e.link->sentCommands[1] == SERVICE_CMD_RESET, "order of the operations");
            char why[256] = {};
            GUI_CHECK(client_model::gpu_matches(b.gpu(), Settings{}, why, sizeof(why)), why);
            GUI_CHECK(e.accepted().gpuOffsetMHz == 0, "the window shows removed settings as active");
            continue;
        }
        GUI_CHECK(e.set_offset(60) && e.set_power(93), "edit B during the write");
        if (c == SECOND_APPLY) {
            // Apply is off while a write runs; the draft waits for its turn.
            GUI_CHECK(!e.act(CMD_CLICK, APPLY_BTN_ID), "a second Apply was accepted during a write");
            GUI_CHECK(e.release() && e.link->mutationsSent == 1, "number of writes");
            GUI_CHECK(e.set_offset(75) && e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 75 && power_is(b, 93) &&
                      b.gpu().scalarMemOffsetP0EffMHz == 200 && !e.dirty(), "the draft after its turn");
            continue;
        }
        if (c == WINDOW_CLOSES) {
            e.let_go();
            e.close();
            const int offset = b.gpu().active_scalar_gpu_offset_mhz();
            GUI_CHECK(offset == 30 || offset == 0, "a half applied request");
            e.reopen();
            GUI_CHECK(e.accepted().gpuOffsetMHz == offset && !e.dirty(), "the next window");
            continue;
        }
        if (c == SERVICE_RESTARTS) {
            if (!b.restart_service(true)) return __LINE__;
            GUI_CHECK(e.release(), "release");
            GUI_CHECK(b.gpu().active_scalar_gpu_offset_mhz() == 0, "a request for the former service was written");
            // The draft waits for a review; it is not lost and not sent on.
            const LONG sent = e.link->mutationsSent;
            const int writes = b.gpu().totalHardwareWrites;
            e.refresh();
            (void)e.apply();
            GUI_CHECK(e.link->mutationsSent == sent || b.gpu().totalHardwareWrites == writes ||
                      b.gpu().active_scalar_gpu_offset_mhz() == 60, "a draft for the former service was half written");
            continue;
        }
        GUI_CHECK(e.release(), "release");
        GUI_CHECK(b.gpu().active_scalar_gpu_offset_mhz() == (c == WRITE_FAILS ? 0 : 30), "result of A");
        // The answer to A must not take B away.
        GUI_CHECK(e.dirty() && e.shown().gpuOffsetMHz == 60 && e.shown().powerLimitPct == 93, "the newer draft was lost");
        GUI_CHECK(e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 60 && power_is(b, 93) &&
                  b.gpu().scalarMemOffsetP0EffMHz == 200, "the newer draft");
    }
    return 0;
}

// The connection breaks at every point of an Apply.  The window must say what
// it knows, and the GPU must see the write zero times or once, never twice.
inline int broken_connections(Bench& b) {
    struct Case { Fault fault; int exchanges; bool committed; };
    static const Case cases[] = {
        {FAULT_REFUSE_CONNECT, 1, false}, {FAULT_BREAK_REQUEST, 1, false},
        // Answer lost, outcome query answered.
        {FAULT_LOSE_RESPONSE, 1, true}, {FAULT_CUT_RESPONSE, 1, true}, {FAULT_SILENT_RESPONSE, 1, true},
        // No query is ever answered.
        {FAULT_LOSE_RESPONSE, 1000, true}, {FAULT_SILENT_RESPONSE, 1000, true},
    };
    int singleWrites = 0;
    for (int n = -1; n < (int)ARRAYSIZE(cases); ++n) {
        const Case c = n < 0 ? Case{FAULT_NONE, 0, true} : cases[n];
        if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
        Editor e(b, "a");
        if (!e.open()) return __LINE__;
        e.hold_temperature(48);
        GUI_CHECK(e.set_offset(45) && e.set_memory(250) && e.set_power(93), "edits");
        const int before = b.gpu().totalHardwareWrites;
        e.link->faultExchanges = c.exchanges;
        e.link->fault = c.fault;
        const LONG exchanges = e.link->exchanges;
        const Outcome o = e.apply();
        e.link->fault = FAULT_NONE;
        e.link->faultExchanges = 0;
        GUI_CHECK(e.link->exchanges - exchanges < 40, "the outcome queries are not bounded");
        const int writes = b.gpu().totalHardwareWrites - before;
        if (n < 0) { singleWrites = writes; GUI_CHECK(o.applied && writes > 0, "nothing was written"); continue; }
        char what[160];
        std::snprintf(what, sizeof(what), "fault %d, %d exchanges: writes %d of %d, applied %d, unknown %d, offset %d", (int)c.fault,
                      c.exchanges, writes, singleWrites, o.applied, o.unknown, b.gpu().active_scalar_gpu_offset_mhz());
        GUI_CHECK(writes == (c.committed ? singleWrites : 0), what);
        GUI_CHECK(o.unknown == (c.exchanges > 1), what);
        GUI_CHECK(o.applied == (c.committed && c.exchanges == 1), what);
        e.refresh();
        GUI_CHECK(e.accepted().gpuOffsetMHz == (c.committed ? 45 : 0), "the refresh did not show the real state");
        if (!c.committed) GUI_CHECK(e.dirty() && e.apply().applied, "retry");
        GUI_CHECK(e.set_offset(60) && e.apply().applied && b.gpu().active_scalar_gpu_offset_mhz() == 60 &&
                  b.gpu().scalarMemOffsetP0EffMHz == 500, "the next correction");
    }
    // A refused operation whose refusal is lost must not read as applied.
    if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    GUI_CHECK(e.set_memory(250), "edit");
    e.refuse_memory(1);
    e.link->faultExchanges = 1;
    e.link->fault = FAULT_LOSE_RESPONSE;
    const Outcome o = e.apply();
    e.link->fault = FAULT_NONE;
    e.accept_memory();
    GUI_CHECK(o.sent && !o.applied && !o.unknown && b.gpu().scalarMemOffsetP0EffMHz == 0, "a refused write read back as applied");
    const gc_u64 id = e.last_mutation().operationId;
    GUI_CHECK(e.apply().applied && e.last_mutation().operationId != id && b.gpu().scalarMemOffsetP0EffMHz == 500, "corrected retry");
    return 0;
}

// Who may write.  A user without rights sees the state and changes nothing.
inline int users_and_sessions(Bench& b) {
    const int users[] = {win_sim::SimServiceHost::kSlotStdB, win_sim::SimServiceHost::kSlotStdC};
    for (int user : users) {
        b.user = win_sim::SimServiceHost::kSlotAdminA;
        if (!b.power_on(gc_sim::make_lovelace_ad102_profile(1), 48)) return __LINE__;
        Editor e(b, "a");
        if (!e.open()) return __LINE__;
        GUI_CHECK(e.set_power(94) && e.apply().applied, "administrator");
        e.close();
        b.power_off();
        b.user = user;
        if (!b.listen()) return __LINE__;
        (void)e.open(false);
        const int writes = b.gpu().totalHardwareWrites;
        if (e.set_offset(30)) (void)e.apply();
        b.user = win_sim::SimServiceHost::kSlotAdminA;
        GUI_CHECK(b.gpu().totalHardwareWrites == writes && power_is(b, 94), "a user of another session changed the GPU");
    }
    return 0;
}

// Suspend, resume and a restarted service under an open window.
inline int power_and_restart(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 44)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    e.hold_temperature(44);
    client_sessions::Session<Editor> s(e, "suspend and restart");
    const int a = s.anchor(43, 100);
    GUI_CHECK(s.lock(1, LOCK_MODE_FLATTEN, a, s.stock(a) + 45u) && s.power(1, 90) && s.fan_fixed(1, 45) && s.apply(1), "setup");
    b.settle();
    b.host.suspend_and_resume(30000ull, 44);
    e.hold_temperature(44);
    e.refresh();
    GUI_CHECK(s.settled(1), "after resume");
    GUI_CHECK(e.set_offset(15), "draft");
    if (!b.restart_service(true)) return __LINE__;
    const int writes = b.gpu().totalHardwareWrites;
    const Outcome o = e.apply();
    GUI_CHECK(!o.applied && b.gpu().totalHardwareWrites == writes, "a draft for the former service was written");
    e.discard();
    GUI_CHECK(e.shown().gpuOffsetMHz == 0 && e.set_offset(15) && e.apply().applied, "after review");
    return 0;
}

// Hardware without its own profile, and boards with fewer controls: what they
// have stays writable, what they lack is not offered.
inline int unusual_hardware(Bench& b) {
    {
        if (!b.power_on(gc_sim::make_unsupported_future_profile(1), 45)) return __LINE__;
        Editor e(b, "a");
        if (!e.open()) return __LINE__;
        e.hold_temperature(45);
        client_sessions::Session<Editor> s(e, "unknown GPU");
        GUI_CHECK(s.offset(1, 30) && s.memory(1, 200) && s.power(1, 93) && s.fan_fixed(1, 50) && s.apply(1) &&
                  s.offset(1, 45) && s.apply(1) && s.reset(1), "read and write on an unknown GPU");
    }
    if (!b.power_on(gc_sim::make_fanless_notebook_profile(1), 45)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    e.hold_temperature(45);
    GUI_CHECK(e.set_offset(30) && e.apply().applied, "Apply without a controllable fan");
    GUI_CHECK(!e.last_request().hasFan || e.last_request().fanMode == FAN_MODE_AUTO, "a fan setting for a GPU without a fan");
    return 0;
}

// Two cards: a choice in the selector moves every later write, and a card
// that holds settings cannot be left before Reset.
inline int two_gpus(Bench& b) {
    const gc_sim::SimGpuProfile second = gc_sim::make_pascal_gp102_profile(2);
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 45, &second)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    GUI_CHECK(e.link->ready && e.link->shownBus == 1, "the window does not start on the first GPU");
    const int idle = b.gpu(1).totalHardwareWrites;
    // Nobody chose a card yet, so nothing is written to either.
    const int untouched = b.gpu(0).totalHardwareWrites;
    GUI_CHECK(e.set_power(95) && !e.apply().applied && b.gpu(0).totalHardwareWrites == untouched && b.gpu(1).totalHardwareWrites == idle,
              "a GPU was written before the user chose one");
    GUI_CHECK(e.choose_gpu(0) && e.link->shownBus == 1, "the shown GPU could not be chosen");
    GUI_CHECK(e.set_offset(45) && e.set_power(90) && e.apply().applied, "Apply on the first GPU");
    Settings want;
    want.offsetMHz = 45;
    want.powerPct = 90;
    char why[256];
    GUI_CHECK(client_model::gpu_matches(b.gpu(0), want, why, sizeof(why)), why);
    GUI_CHECK(b.gpu(1).totalHardwareWrites == idle, "the neighbour was written");
    e.choose_gpu(1);
    GUI_CHECK(e.link->shownBus == 1 && b.gpu(1).totalHardwareWrites == idle, "a GPU with active settings was left");
    GUI_CHECK(e.reset().applied, "Reset of the first GPU");
    const int left = b.gpu(0).totalHardwareWrites;
    GUI_CHECK(e.choose_gpu(1) && e.link->ready && e.link->shownBus == 2, "the second GPU was not shown");
    GUI_CHECK(!e.dirty() && e.shown().gpuOffsetMHz == 0, "values of the first GPU are shown for the second");
    GUI_CHECK(e.set_power(85) && e.set_memory(150) && e.apply().applied, "Apply on the second GPU");
    want = Settings{};
    want.powerPct = 85;
    want.memoryMHz = 150;
    GUI_CHECK(client_model::gpu_matches(b.gpu(1), want, why, sizeof(why)), why);
    GUI_CHECK(b.gpu(0).totalHardwareWrites == left, "the first GPU was written again");
    // A new window finds the same card again.
    e.reopen();
    GUI_CHECK(e.link->ready && e.link->shownBus == 2 && e.accepted().powerLimitPct == 85, "a new window shows another GPU");
    GUI_CHECK(e.reset().applied && b.gpu(0).totalHardwareWrites == left, "Reset of the second GPU");
    return 0;
}

// The driver goes away under an open draft and comes back with a new card in
// front of the old one. Nothing is written meanwhile, and never to the neighbour.
inline int driver_recovery(Bench& b) {
    if (!b.power_on(gc_sim::make_ampere_ga102_profile(1), 46)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    e.hold_temperature(46);
    GUI_CHECK(e.set_offset(45) && e.set_power(92) && e.set_fan_fixed(50) && e.apply().applied, "setup");
    GUI_CHECK(e.set_memory(200), "draft");
    b.settle();
    const GpuAdapterInfo before = g_app.selectedGpu;
    gc_sim::VirtualGpuDevice& card = b.gpu();
    EnterCriticalSection(&g_appLock);
    g_app.deviceRemoved = true;
    LeaveCriticalSection(&g_appLock);
    card.nvapiHandleInvalidated = card.gpuLost = true;
    const int lost = card.totalHardwareWrites;
    const Outcome during = e.apply();
    GUI_CHECK(!during.applied && card.totalHardwareWrites == lost, "Apply without a driver");
    b.settle();
    b.host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 44, 25);
    b.host.world.nvmlOrder[0] = b.host.world.nvapiOrder[0] = 1;
    b.host.world.nvmlOrder[1] = b.host.world.nvapiOrder[1] = 0;
    card.gpuLost = card.nvapiHandleInvalidated = false;
    card.reset_hardware_to_stock(46);
    EnterCriticalSection(&g_appLock);
    g_app.deviceRemoved = false;
    g_app.nvmlReady = false;
    g_app.nvmlDevice = nullptr;
    g_app.gpuHandle = nullptr;
    g_app.vfBackend = nullptr;
    g_app.loaded = false;
    LeaveCriticalSection(&g_appLock);
    char err[256] = {};
    lock_service_runtime();
    const bool back = hardware_initialize(err, sizeof(err)) && service_select_restart_reapply_gpu(&before, err, sizeof(err)) &&
                      hardware_initialize(err, sizeof(err));
    unlock_service_runtime();
    GUI_CHECK(back, err);
    const int neighbour = b.gpu(1).totalHardwareWrites;
    e.reopen();
    e.hold_temperature(46);
    GUI_CHECK(e.link->ready && e.link->shownBus == 1, "the window shows another GPU after the driver returned");
    GUI_CHECK(e.set_offset(30) && e.set_power(88) && e.set_fan_fixed(45) && e.apply().applied, "Apply after the driver returned");
    GUI_CHECK(card.active_scalar_gpu_offset_mhz() == 30 && power_is(b, 88) && b.gpu(1).totalHardwareWrites == neighbour,
              "settings after the driver returned");
    return 0;
}

// Every kind of value a slot can hold, through the window's reader and writer.
inline int profile_formats(Bench& b) {
    if (!b.power_on(gc_sim::make_turing_tu102_profile(1), 46)) return __LINE__;
    Editor e(b, "a");
    std::string why;
    GUI_CHECK(e.open(), "the window did not open");
    const bool ok = e.profile_formats(&why);
    GUI_CHECK(ok, why.c_str());
    return 0;
}

}  // namespace win_gui_sim
#include "windows_gui_recovery_scenarios.h"
#include "client_recovery_scenarios.h"
namespace win_gui_sim {

#undef GUI_CHECK

inline constexpr int kPartCount = 26;

inline int run_all(int only = -1, uint32_t seed = 0) {
    if (only >= kPartCount) return __LINE__;  // a part that does not exist has not passed
    Bench bench;
    Editor editor(bench, "s");
    const auto open = [&](const gc_sim::SimGpuProfile& profile, int temperature) {
        return bench.power_on(profile, temperature) && editor.open() && editor.link->ready;
    };
    const gc_sim::SimGpuProfile profiles[] = {
        gc_sim::make_pascal_gp102_profile(1), gc_sim::make_turing_tu102_profile(1),
        gc_sim::make_ampere_ga102_profile(1), gc_sim::make_lovelace_ad102_profile(1),
        gc_sim::make_blackwell_gb205_profile(1)};
    const auto random_sessions = [&] {
        client_sessions::CampaignStats stats;
        if (int rc = client_sessions::run_random_sessions(editor, profiles, 5, seed ? seed : 1u, 14, 30, open, &stats)) return rc;
        return client_sessions::campaign_covered(stats) ? 0 : __LINE__;
    };
    Editor second(bench, "t");
    const auto failed_drafts = [&] {
        return client_recovery::failed_draft_stays_visible(editor, second, profiles[3], open, [&](bool off) {
            editor.link->faultExchanges = off ? 1000 : 0;
            editor.link->fault = off ? FAULT_REFUSE_CONNECT : FAULT_NONE;
        });
    };
    const auto recovery_sequences = [&] {
        client_recovery::Machine m;
        m.suspend = [&](int wake) { bench.settle(); bench.host.suspend_and_resume(30000ull, wake); };
        m.refuseFanHandback = [&](bool on) { bench.gpu().fans[last_fan(bench)].autoRefused = on; };
        m.held = [&] { bench.settle(); return fan_recovery_hold_published(g_serviceFanFault); };
        m.failure = [&] { bench.settle(); return fan_recovery_shown_serial(g_serviceFanFault); };
        client_recovery::RecoveryStats stats;
        if (int rc = client_recovery::run_recovery_sequences(editor, second, profiles + 1, 4, seed ? seed : 1u, 24, 24, open, m, &stats)) return rc;
        return client_recovery::recovery_covered(stats) ? 0 : __LINE__;
    };
    struct Part { const char* name; std::function<int()> run; };
    const Part parts[kPartCount] = {
        {"setting chains", [&] { return client_sessions::run_chains(editor, profiles, 5, open); }},
        {"edit orders", [&] { return client_sessions::run_edit_orders(editor, profiles[4], open); }},
        {"fan curve behaviour", [&] { return client_sessions::run_fan_curve_behaviour(editor, profiles[4], open); }},
        {"profile files", [&] { return client_sessions::run_profiles(editor, profiles[4], open); }},
        {"refused writes", [&] { return client_sessions::run_rejected_then_corrected(editor, profiles[3], open); }},
        {"random sessions", random_sessions},
        {"unrelated edit after a fan failure", [&] { return unrelated_edit_keeps_emergency_duty(bench); }},
        {"open draft during a fan failure", [&] { return open_draft_does_not_revive_fan(bench); }},
        {"fan choice after a fan failure", [&] { return fan_choices_end_emergency_duty(bench); }},
        {"request shapes", [&] { return request_shapes(bench); }},
        {"writes in progress", [&] { return writes_in_progress(bench); }},
        {"broken connections", [&] { return broken_connections(bench); }},
        {"concurrent windows", [&] { return concurrent_windows(bench); }},
        {"users and sessions", [&] { return users_and_sessions(bench); }},
        {"suspend and service restart", [&] { return power_and_restart(bench); }},
        {"unusual hardware", [&] { return unusual_hardware(bench); }},
        {"profile formats", [&] { return profile_formats(bench); }},
        {"two GPUs", [&] { return two_gpus(bench); }},
        {"driver recovery", [&] { return driver_recovery(bench); }},
        {"fan choice for an earlier failure", [&] { return fan_choice_for_an_earlier_failure(bench); }},
        {"failed restore after a suspend", [&] { return failed_restore(bench); }},
        {"fan choice survives the window", [&] { return fan_choice_survives_the_window(bench); }},
        {"fan row after a merge", [&] { return rebased_fan_controls(bench); }},
        {"draft stays with its GPU", [&] { return draft_stays_with_its_gpu(bench); }},
        {"failed draft", failed_drafts},
        {"recovery sequences", recovery_sequences},
    };
    int index = 0;
    for (const Part& part : parts) {
        if (only >= 0 && only != index++) continue;
        if (int rc = part.run()) {
            std::fprintf(stderr, "GUI session part '%s' failed (%d)\n", part.name, rc);
            return rc;
        }
        // Whatever the part was about: no window reaches out of the test, and no
        // service thread uses a GPU handle of an earlier driver session.
        const int stale = bench.host.world.staleHandleCalls;
        if (bench.stuck || bench.refusedCalls || stale) {
            std::fprintf(stderr, "GUI session part '%s': service idle %d, refused calls %ld, calls with an old GPU handle %d\n",
                         part.name, bench.stuck ? 0 : 1, bench.refusedCalls, stale);
            return __LINE__;
        }
    }
    return 0;
}

}  // namespace win_gui_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SCENARIOS_H
