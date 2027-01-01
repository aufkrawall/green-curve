// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_tui_recovery_scenarios.h -- what the Linux editor says and offers after
// a failure: a fan the driver took back, a choice made for an older failure,
// a resume that restored nothing, and that every control these tests use is on
// the screen and does what it says.
// Included by linux_tui_session_scenarios.h, which defines the helpers.

#ifndef GREEN_CURVE_TESTS_LINUX_TUI_RECOVERY_SCENARIOS_H
#define GREEN_CURVE_TESTS_LINUX_TUI_RECOVERY_SCENARIOS_H
#if !defined(_WIN32)

namespace linux_tui_sim {

// Reachability and meaning apart: each control has to be drawn, and a click on
// it has to do the same as its action does without any screen.
inline int controls_on_screen(Bench& b) {
    struct Control { const char* name; TuiTab tab; ActionType action; int index, value; };
    const int point = 60;
    const Control controls[] = {
        {"GPU offset", TUI_TAB_VF, ACTION_FIELD_EDIT, TUI_FIELD_GPU_OFFSET, 0},
        {"excluded points", TUI_TAB_VF, ACTION_FIELD_EDIT, TUI_FIELD_EXCLUDED_POINTS, 0},
        {"memory offset", TUI_TAB_VF, ACTION_FIELD_EDIT, TUI_FIELD_MEMORY_OFFSET, 0},
        {"power limit", TUI_TAB_VF, ACTION_FIELD_EDIT, TUI_FIELD_POWER_LIMIT, 0},
        {"VF target", TUI_TAB_VF, ACTION_FIELD_EDIT, TUI_FIELD_VF_TARGET, point},
        {"VF point", TUI_TAB_VF, ACTION_VF_SELECT, point, 0},
        {"flatten", TUI_TAB_VF, ACTION_LOCK_CYCLE, point, LOCK_MODE_FLATTEN},
        {"hard pin", TUI_TAB_VF, ACTION_LOCK_CYCLE, point, LOCK_MODE_HARD},
        {"lock off", TUI_TAB_VF, ACTION_LOCK_CYCLE, point, LOCK_MODE_NONE},
        {"fan curve", TUI_TAB_FAN, ACTION_FAN_MODE_SET, 0, FAN_MODE_CURVE},
        {"fan fixed", TUI_TAB_FAN, ACTION_FAN_MODE_SET, 0, FAN_MODE_FIXED},
        {"fixed duty", TUI_TAB_FAN, ACTION_FIELD_EDIT, TUI_FIELD_FAN_FIXED, 0},
        {"fan point", TUI_TAB_FAN, ACTION_FAN_POINT_ENABLE, 2, 0},
        {"fan temperature", TUI_TAB_FAN, ACTION_FIELD_EDIT, TUI_FIELD_FAN_TEMPERATURE, 1},
        {"fan percent", TUI_TAB_FAN, ACTION_FIELD_EDIT, TUI_FIELD_FAN_PERCENT, 1},
        {"zero RPM", TUI_TAB_FAN, ACTION_FAN_ZERO_RPM_TOGGLE, 0, 0},
        {"fan Auto", TUI_TAB_FAN, ACTION_FAN_MODE_SET, 0, FAN_MODE_AUTO},
        {"XBAR", TUI_TAB_ADVANCED, ACTION_FIELD_EDIT, TUI_FIELD_XBAR_OFFSET, 0},
        {"SYS clock", TUI_TAB_ADVANCED, ACTION_FIELD_EDIT, TUI_FIELD_SYS_CLK_OFFSET, 0},
        {"video clock", TUI_TAB_ADVANCED, ACTION_FIELD_EDIT, TUI_FIELD_VIDEO_CLK_OFFSET, 0},
        {"reset draft", TUI_TAB_PROFILES, ACTION_RESET_DRAFT, 0, 0},
    };
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 46)) return __LINE__;
    Editor e(b, "a"), direct(b, "b");
    e.open();
    direct.open();
    for (const Control& c : controls) {
        TUI_CHECK(e.tab(c.tab), c.name);
        const bool listed = c.index == point || c.tab == TUI_TAB_FAN;
        if (listed) (void)e.scroll_to(c.action, c.index, c.value);
        if (c.index == point && c.action == ACTION_LOCK_CYCLE)
            TUI_CHECK(e.scroll_to(ACTION_VF_SELECT, point, 0) && e.press(ACTION_VF_SELECT, point, 0, "VF point"), c.name);
        TUI_CHECK(e.press(c.action, c.index, c.value, c.name), c.name);
        direct.state->tab = c.tab;
        ClickAction plain = {};
        plain.type = c.action; plain.index = c.index; plain.value = c.value;
        tui_apply_action(direct.state.get(), plain);
        direct.settle();
        tui_render(direct.state.get());
        TUI_CHECK(e.state->edit.active == direct.state->edit.active && (!e.state->edit.active ||
                  (e.state->edit.field == direct.state->edit.field && e.state->edit.index == direct.state->edit.index)),
                  "a click opened another field than its action");
        TUI_CHECK(e.state->edit.active == (c.action == ACTION_FIELD_EDIT), "a field did not open");
        TUI_CHECK(desired_settings_equal(&e.state->desired, &direct.state->desired) && e.dirty() == direct.dirty(),
                  "a click did something else than its action");
        if (e.state->edit.active) { e.special(TUI_INPUT_ESCAPE); direct.special(TUI_INPUT_ESCAPE); }
        TUI_CHECK(!e.state->edit.active && e.state->running, "the field did not close");
    }
    // A control that is not drawn is not usable, whatever its action could do.
    TUI_CHECK(e.tab(TUI_TAB_FAN) && !e.click(ACTION_FIELD_EDIT, TUI_FIELD_POWER_LIMIT, 0), "an invisible control was clicked");
    return 0;
}

// The driver takes the held fan back during a suspend.  The hold, the marker,
// the unconfirmed settings and the words on the screen end together.
inline int driver_auto_ends_the_hold(Bench& b) {
    enum { APPLY_AFTER_SUSPEND, RESUME_THEN_LOOK, STILL_REFUSED, CASES };
    for (int c = 0; c < CASES; ++c) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a");
        if (int rc = break_fan(b, e, false)) return rc;
        e.discard();
        TUI_CHECK(e.set_memory(150) && e.apply().applied && std::strstr(e.status(), "emergency"), "the held fan is not named");
        TUI_CHECK(e.unverified() & SERVICE_MUTATION_DOMAIN_FAN, "the fan is not reported as unconfirmed");
        if (c != STILL_REFUSED) {
            b.host.world.suspend_for(30000ull, 54, true);
            b.gpu().holdTemperatureMilliC = 54000;
        }
        if (c == RESUME_THEN_LOOK) {
            (void)b.host.resume_restore();
            e.refresh_tick();
            TUI_CHECK(!std::strstr(e.status(), "emergency") && std::strstr(e.status(), "driver controls the fan"),
                      "the old message about the fan is still shown");
        } else {
            TUI_CHECK(e.set_power(95) && e.apply().applied && b.gpu().powerLimitMw == 237500u, "power");
        }
        if (c == STILL_REFUSED) {
            TUI_CHECK(hold_owned(b) && std::strstr(e.status(), "emergency") && (e.unverified() & SERVICE_MUTATION_DOMAIN_FAN),
                      "a held fan is reported as recovered");
            continue;
        }
        TUI_CHECK(b.gpu().all_fans_auto() && !linux_daemon_fan_in_emergency_hold(b.host.ctl) && !b.host.ctl.fanOwnershipMarkerCommitted,
                  "the hold outlived the driver's own control");
        TUI_CHECK(!(e.unverified() & SERVICE_MUTATION_DOMAIN_FAN) && !fan_recovery_hold_published(e.state->service.snapshot.fanFault) &&
                  !std::strstr(e.status(), "emergency"), "the editor still reports the emergency speed");
        TUI_CHECK(e.shown().fanMode == FAN_MODE_AUTO, "the fan is not shown as Auto");
        TUI_CHECK(e.set_fan_fixed(44) && e.set_memory(125) && e.set_power(95), "a new fan setting");
        const Outcome o = e.apply();
        TUI_CHECK(o.applied || e.unverified(), "a new fan setting was refused without a reason");
        if (!o.applied) TUI_CHECK(e.reset().applied && e.set_fan_fixed(44) && e.apply().applied, "a new fan setting after Reset");
        TUI_CHECK(b.gpu().fans[last_fan(b)].targetDutyPct == 44u, "the new fan setting does not run");
    }
    return 0;
}

// Editor A answers failure 1, editor B causes failure 2.
inline int fan_choice_for_an_earlier_failure(Bench& b) {
    enum { FIXED, CURVE, PROFILE, CHOICES };
    for (const bool restarted : {false, true})
    for (int choice = 0; choice < CHOICES; ++choice) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        e.open();
        TUI_CHECK(e.set_power(97) && e.set_fan_fixed(47) && e.save(3), "profile");
        e.discard();
        if (int rc = break_fan(b, other, choice == CURVE)) return rc;
        e.refresh_tick();
        const gc_u32 first = b.host.ctl.fanFault.serial;
        FanCurveConfig fewer = client_sessions::test_curve(4);  // and the point comes back
        fewer.points[1].enabled = 0;
        TUI_CHECK(choice == FIXED ? e.set_fan_fixed(39) : choice == CURVE ? e.set_fan_curve(fewer) && e.set_fan_curve(client_sessions::test_curve(4)) : e.load(3), "choice");
        b.gpu().fans[last_fan(b)].autoRefused = true;
        if (restarted) {
            if (!b.restart_daemon(false)) return __LINE__;
        } else {
            other.refuse_memory(0);
            (void)other.apply();
            other.accept_memory();
            TUI_CHECK(b.host.ctl.fanFault.serial != first, "no second failure");
        }
        TUI_CHECK(hold_owned(b), "the fan is not held");
        const gc_u32 current = b.host.ctl.fanFault.serial;
        const int writes = b.gpu().totalHardwareWrites;
        for (int again = 0; again < 3; ++again) {
            const Outcome o = e.apply();
            TUI_CHECK(again || (!o.applied && b.gpu().totalHardwareWrites == writes), "an answer to an earlier failure was written");
            TUI_CHECK(hold_owned(b) && b.host.ctl.fanFault.serial == current, "an answer to an earlier failure ended the hold");
            TUI_CHECK(!again || !o.sent || !e.last_request().hasFan, "the withdrawn fan setting was sent again");
            e.refresh_tick();
        }
        b.gpu().fans[last_fan(b)].autoRefused = false;
        e.discard();
        if (restarted) TUI_CHECK(e.reset().applied, "Reset after the restart");
        TUI_CHECK(e.set_memory(200) && e.set_fan_fixed(41) && e.apply().applied, "a new choice was not applied");
        TUI_CHECK(b.gpu().fans[last_fan(b)].targetDutyPct == 41u && !linux_daemon_fan_in_emergency_hold(b.host.ctl), "the new choice does not run");
    }
    return 0;
}

// A resume without a GPU loses the settings.  The editor then shows what the GPU
// runs and names what is missing; an edit of something else does not bring the lost
// settings back unseen, and applying them again is the user's own step.
inline int settings_lost_in_a_resume(Bench& b) {
    enum { VALID_RETRY, INFEASIBLE_RETRY, RESET_FIRST, CASES };
    for (int c = 0; c < CASES; ++c) {
        const bool cold = c == INFEASIBLE_RETRY;
        if (!b.power_on(cold ? gc_sim::make_ampere_ga102_profile(1) : gc_sim::make_blackwell_gb205_profile(1), cold ? 65 : 44)) return __LINE__;
        Editor e(b, "a");
        e.open();
        b.gpu().holdTemperatureMilliC = cold ? 65000 : 44000;
        client_sessions::Session<Editor> s(e, "resume");
        Settings before;
        char why[256] = {};
        if (cold) {
            TUI_CHECK(e.set_offset(66) && e.set_exclude(34) && e.apply().applied, "offset");
            TUI_CHECK(e.set_power(105) && e.set_offset(0) && e.set_lock(LOCK_MODE_FLATTEN, 55, s.stock(54)) && e.apply().applied, "tight lock");
            before.lockCi = 55; before.lockMHz = s.stock(54); before.lockMode = LOCK_MODE_FLATTEN; before.powerPct = 105;
        } else {
            before.lockCi = s.anchor(43, 100); before.lockMHz = s.stock(before.lockCi) + 45u; before.lockMode = LOCK_MODE_FLATTEN;
            before.powerPct = 90; before.fanMode = FAN_MODE_FIXED; before.fanPct = 45;
            TUI_CHECK(e.set_lock(before.lockMode, before.lockCi, before.lockMHz) && e.set_power(90) && e.set_fan_fixed(45) && e.apply().applied, "setup");
        }
        TUI_CHECK(e.save(2), "save the profile");
        TUI_CHECK(client_model::gpu_matches(b.gpu(), before, why, sizeof(why)), why);
        b.host.world.suspend_for(30000ull, cold ? 20 : 44, true);
        b.gpu().holdTemperatureMilliC = cold ? 20000 : 44000;
        b.gpu().gpuLost = true;
        TUI_CHECK(b.host.resume_restore().status != SERVICE_STATUS_OK, "a resume without a GPU reported success");
        b.gpu().gpuLost = false;
        e.refresh_tick();
        const unsigned lost = e.unverified();
        TUI_CHECK((lost & SERVICE_MUTATION_DOMAIN_LOCK) && (lost & SERVICE_MUTATION_DOMAIN_POWER), "lost settings are not reported");
        TUI_CHECK(!e.dirty() && (!e.shown().hasLock || e.shown().lockMode == LOCK_MODE_NONE) && e.shown().powerLimitPct == 100,
                  "the editor shows lost settings as active");
        TUI_CHECK(std::strstr(e.status(), "Not in force") && std::strstr(e.status(), "power"), "nobody says what is missing");
        if (c == RESET_FIRST) {
            TUI_CHECK(e.reset().applied && !e.unverified(), "Reset");
            TUI_CHECK(client_model::gpu_matches(b.gpu(), Settings{}, why, sizeof(why)), why);
        }
        // Something else: only that, and what is missing stays missing.
        Settings want;
        want.memoryMHz = 150;
        if (c == VALID_RETRY) { want.fanMode = before.fanMode; want.fanPct = before.fanPct; }
        TUI_CHECK(e.set_memory(150) && e.apply().applied, "edit");
        TUI_CHECK(client_model::gpu_matches(b.gpu(), want, why, sizeof(why)), why);
        e.refresh_tick();
        TUI_CHECK(!e.unverified() && !e.dirty() && client_model::record_matches(e.shown(), want, "the editor", why, sizeof(why)), why);
        // The lost settings again, on purpose, from the profile they were saved in.
        const int writes = b.gpu().totalHardwareWrites;
        TUI_CHECK(e.load(2) && e.shown().hasLock && e.shown().lockCi == before.lockCi, "load the profile");
        const Outcome o = e.apply();
        if (c == INFEASIBLE_RETRY) {
            TUI_CHECK(o.sent && !o.applied && b.gpu().totalHardwareWrites == writes, "a lock the curve cannot hold was written");
            TUI_CHECK(std::strstr(e.status(), "MHz") && e.dirty() && e.shown().powerLimitPct == 105, "no reason, or the draft is gone");
            e.refresh_tick();
            TUI_CHECK(!e.unverified(), "a refused Apply put settings in doubt");
            // Without the lock the rest is possible.
            TUI_CHECK(e.set_lock(LOCK_MODE_NONE, -1, 0) && e.apply().applied, "Apply without the impossible lock");
            want = Settings{};
            want.powerPct = before.powerPct;
        } else {
            TUI_CHECK(o.applied, "the settings fit the GPU but were not applied");
            want = before;
        }
        TUI_CHECK(client_model::gpu_matches(b.gpu(), want, why, sizeof(why)), why);
        e.refresh_tick();
        TUI_CHECK(!e.unverified() && !e.dirty() && client_model::record_matches(e.shown(), want, "the editor", why, sizeof(why)), why);
    }
    return 0;
}

// The duty a held fan already runs at is a choice like any other: it waits for
// Apply across the refreshes, reaches the daemon marked as one, and ends the hold.
inline int choosing_the_held_duty(Bench& b) {
    for (const bool later : {false, true}) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        e.open();
        if (int rc = break_fan(b, other, false)) return rc;
        e.refresh_tick();
        TUI_CHECK(e.shown().fanMode == FAN_MODE_FIXED && e.shown().fanPercent == 100 && !e.dirty(), "the emergency duty is not shown");
        TUI_CHECK(e.set_fan_mode(FAN_MODE_FIXED) && e.dirty(), "the choice is not pending");
        for (int tick = 0; later && tick < 3; ++tick) e.refresh_tick();
        TUI_CHECK(e.dirty(), "a refresh dropped the choice");
        const Outcome o = e.apply();
        TUI_CHECK(o.applied && (e.last_mutation().flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY), "the choice did not reach the daemon");
        TUI_CHECK(!linux_daemon_fan_in_emergency_hold(b.host.ctl) && b.gpu().fans[last_fan(b)].targetDutyPct == 100u, "the hold did not end");
        e.refresh_tick();
        TUI_CHECK(!e.dirty() && !fan_recovery_hold_published(e.state->service.snapshot.fanFault), "the choice stays pending");
    }
    return 0;
}

// "Nothing was written" is a promise.  Only a request refused as outdated keeps it.
inline int failed_apply_says_what_happened(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 46)) return __LINE__;
    Editor e(b, "a"), other(b, "b");
    e.open();
    TUI_CHECK(e.set_power(90) && e.set_memory(100) && e.set_fan_fixed(45) && e.apply().applied, "setup");
    TUI_CHECK(e.set_power(95) && e.set_memory(300), "edit");
    e.refuse_memory(0);
    const Outcome failed = e.apply();
    e.accept_memory();
    TUI_CHECK(failed.sent && !failed.applied && failed.writes > 0 && e.unverified(), "the Apply did not fail half-way");
    TUI_CHECK(!std::strstr(e.status(), "nothing was written") && std::strstr(e.status(), "Apply failed"), "a half-written Apply is called unwritten");
    e.discard();
    TUI_CHECK(e.reset().applied, "Reset");
    // Outdated: another client applied something first.
    other.open();
    TUI_CHECK(e.set_power(95) && other.set_memory(200) && other.apply().applied, "the other client");
    const int writes = b.gpu().totalHardwareWrites;
    const Outcome stale = e.apply();
    TUI_CHECK(stale.sent && !stale.applied && b.gpu().totalHardwareWrites == writes, "an outdated request was written");
    TUI_CHECK(std::strstr(e.status(), "nothing was written") && e.dirty(), "an outdated request is not explained");
    return 0;
}

// Rebuilding from stock needs a control some GPUs lack.  There the Apply goes ahead
// without it instead of being refused for something nobody asked for.
inline int unconfirmed_without_a_baseline_reset(Bench& b) {
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 46)) return __LINE__;
    Editor e(b, "a");
    e.open();
    TUI_CHECK(e.set_offset(45) && e.set_power(90) && e.apply().applied, "setup");
    b.host.world.suspend_for(30000ull, 40, true);
    b.gpu().gpuLost = true;
    TUI_CHECK(b.host.resume_restore().status != SERVICE_STATUS_OK, "a resume without a GPU reported success");
    b.gpu().gpuLost = false;
    g_driver.nvml.resetGpuLockedClocks = b.host.ctl.gpu.nvml.resetGpuLockedClocks = nullptr;
    e.refresh_tick();
    const gc_u32 available = e.state->service.snapshot.health.availableMutationDomains;
    TUI_CHECK(!(available & SERVICE_MUTATION_DOMAIN_RESET_BASELINE) && (available & SERVICE_MUTATION_DOMAIN_GPU_OFFSET), "the GPU still offers the reset");
    TUI_CHECK(e.unverified() & SERVICE_MUTATION_DOMAIN_GPU_OFFSET, "the offset is not in doubt");
    TUI_CHECK(e.set_memory(150), "edit");
    const Outcome o = e.apply();
    TUI_CHECK(o.sent && !e.last_request().resetOcBeforeApply, "the Apply was refused for a control this GPU lacks");
    TUI_CHECK(o.applied && b.gpu().scalarMemOffsetP0EffMHz == 300, "the edit was not applied");
    return 0;
}

}  // namespace linux_tui_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_TUI_RECOVERY_SCENARIOS_H
