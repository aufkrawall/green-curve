// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_gui_recovery_scenarios.h -- a window whose picture of the service is
// out of date: a fan choice made for an earlier failure, a draft started
// before something else changed the settings, and settings a suspend took off
// the GPU for good.  The expected result is written down per hardware setting
// and compared with the virtual GPU, never with the service's own records.
// Included by windows_gui_session_scenarios.h, which defines the helpers.

#ifndef GREEN_CURVE_TESTS_WINDOWS_GUI_RECOVERY_SCENARIOS_H
#define GREEN_CURVE_TESTS_WINDOWS_GUI_RECOVERY_SCENARIOS_H
#if defined(_WIN32)

namespace win_gui_sim {

// Window A answers failure 1; window B causes failure 2 before A's click counts.
inline int fan_choice_for_an_earlier_failure(Bench& b) {
    enum Choice { FIXED, CURVE, PROFILE, CHOICES };
    enum Timing { UNSEEN, IN_FLIGHT, SERVICE_RESTARTED, TIMINGS };
    for (int timing = 0; timing < TIMINGS; ++timing)
    for (int choice = 0; choice < CHOICES; ++choice) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        if (!e.open()) return __LINE__;
        GUI_CHECK(e.set_power(97) && e.set_fan_fixed(47) && e.save(3), "profile");
        e.discard();
        if (int rc = break_fan(b, other, choice == CURVE)) return rc;
        e.refresh();
        const gc_u32 first = g_serviceFanFault.serial;
        GUI_CHECK(!e.dirty() && e.shown().fanPercent == 100, "the first failure is not shown");
        GUI_CHECK(choice == FIXED ? e.set_fan_fixed(39) : choice == CURVE ? e.set_fan_curve(client_sessions::test_curve(4)) : e.load(3),
                  "the choice");
        if (timing == IN_FLIGHT) GUI_CHECK(e.hold(APPLY_BTN_ID) && e.link->mutationsSent == 0, "the write is not in progress");
        if (timing == SERVICE_RESTARTED) {
            // The driver still refuses Auto, so the new process holds the fan too.
            if (!b.restart_service(false)) return __LINE__;
            b.step(3000);
        } else {
            other.refresh();
            GUI_CHECK(other.set_memory(460), "the other edit");
            other.refuse_memory(1);
            const Outcome failed = other.apply();
            other.accept_memory();
            GUI_CHECK(failed.sent && !failed.applied && g_serviceFanFault.serial != first, "no second failure");
        }
        GUI_CHECK(emergency_duty(b), "the fan is not at its emergency duty");
        const gc_u32 current = g_serviceFanFault.serial;
        GUI_CHECK(fan_recovery_hold_published(g_serviceFanFault), "the failure is not published");
        const int writes = b.gpu().totalHardwareWrites;
        if (timing == IN_FLIGHT) (void)e.release();
        else GUI_CHECK(!e.apply().applied, "an answer to an earlier failure was applied");
        GUI_CHECK(b.gpu().totalHardwareWrites == writes, "an outdated answer wrote something");
        GUI_CHECK(emergency_duty(b) && fan_recovery_hold_published(g_serviceFanFault) && g_serviceFanFault.serial == current,
                  "an answer to an earlier failure ended the hold");
        e.refresh();
        // The same click again is still not an answer to the new failure.
        for (int again = 0; again < 2; ++again) {
            const Outcome o = e.apply();
            GUI_CHECK(emergency_duty(b) && g_serviceFanFault.serial == current, "repeating the click ended the hold");
            GUI_CHECK(!o.sent || !e.last_request().hasFan, "the withdrawn fan setting was sent again");
        }
        b.gpu().fans[last_fan(b)].autoRefused = false;
        e.refresh();
        GUI_CHECK(e.set_fan_fixed(41) && e.apply().applied, "a new choice was not applied");
        b.step(8000);
        GUI_CHECK(b.gpu().fans[last_fan(b)].targetDutyPct == 41u && !fan_recovery_hold_published(g_serviceFanFault),
                  "the new choice does not run");
    }
    return 0;
}

// Two windows, one setting each.  A's first Apply was built on settings that
// no longer run: it must write nothing, show the merged result, and only the
// next Apply may write -- exactly what is shown, on every hardware setting.
inline int concurrent_windows(Bench& b) {
    struct Case {
        const char* name;
        std::function<bool(Editor&)> draft;         // window A, not applied
        std::function<bool(Editor&)> foreign;       // window B, applied
        std::function<void(Settings&)> afterForeign, result;  // on top of the start
        const char* conflict;                       // named to the user, or null
        bool profile;                               // A loaded a complete profile
    };
    const gc_sim::SimGpuProfile profile = gc_sim::make_lovelace_ad102_profile(1);
    const int a = 55, high = 70;
    const unsigned lockMHz = profile.stockBaseKHz[a] / 1000u + 45u, pointMHz = profile.stockBaseKHz[high] / 1000u + 90u;
    const auto stock = [](Settings& w) { w = Settings{}; };
    const Case cases[] = {
        {"power during an offset draft", [](Editor& e) { return e.set_offset(30); }, [](Editor& e) { return e.set_power(92); },
         [](Settings& w) { w.powerPct = 92; }, [](Settings& w) { w.powerPct = 92; w.offsetMHz = 30; }, nullptr, false},
        {"fan during a memory draft", [](Editor& e) { return e.set_memory(300); }, [](Editor& e) { return e.set_fan_fixed(55); },
         [](Settings& w) { w.fanPct = 55; }, [](Settings& w) { w.fanPct = 55; w.memoryMHz = 300; }, nullptr, false},
        {"Auto fan during a power draft", [](Editor& e) { return e.set_power(88); }, [](Editor& e) { return e.set_fan_auto(); },
         [](Settings& w) { w.fanMode = FAN_MODE_AUTO; }, [](Settings& w) { w.fanMode = FAN_MODE_AUTO; w.powerPct = 88; }, nullptr, false},
        {"Reset during a memory draft", [](Editor& e) { return e.set_memory(300); }, nullptr,
         stock, [](Settings& w) { w = Settings{}; w.memoryMHz = 300; }, "memory", false},
        {"Reset during a fan draft", [](Editor& e) { return e.set_fan_fixed(52); }, nullptr,
         stock, [](Settings& w) { w = Settings{}; w.fanMode = FAN_MODE_FIXED; w.fanPct = 52; }, "fan", false},
        {"lock during a memory draft", [](Editor& e) { return e.set_memory(300); },
         [&](Editor& e) { return e.set_lock(LOCK_MODE_FLATTEN, a, lockMHz); },
         [&](Settings& w) { w.lockMode = LOCK_MODE_FLATTEN; w.lockCi = a; w.lockMHz = lockMHz; },
         [&](Settings& w) { w.lockMode = LOCK_MODE_FLATTEN; w.lockCi = a; w.lockMHz = lockMHz; w.memoryMHz = 300; }, nullptr, false},
        {"hard lock during a fan draft", [](Editor& e) { return e.set_fan_fixed(52); },
         [&](Editor& e) { return e.set_lock(LOCK_MODE_HARD, a, lockMHz); },
         [&](Settings& w) { w.lockMode = LOCK_MODE_HARD; w.lockCi = a; w.lockMHz = lockMHz; },
         [&](Settings& w) { w.lockMode = LOCK_MODE_HARD; w.lockCi = a; w.lockMHz = lockMHz; w.fanPct = 52; }, nullptr, false},
        {"excluded points during a power draft", [](Editor& e) { return e.set_power(88); }, [](Editor& e) { return e.set_exclude(20); },
         [](Settings& w) { w.excludeLow = 20; }, [](Settings& w) { w.excludeLow = 20; w.powerPct = 88; }, nullptr, false},
        // The offset, the curve and the lock are one setting to the editor.
        {"curve point during an offset draft", [](Editor& e) { return e.set_offset(30); },
         [&](Editor& e) { return e.set_point(high, pointMHz); },
         [&](Settings& w) { w.point[high] = true; w.pointMHz[high] = pointMHz; },
         [](Settings& w) { w.offsetMHz = 30; }, "GPU offset/curve/lock", false},
        {"the same setting twice", [](Editor& e) { return e.set_memory(300); }, [](Editor& e) { return e.set_memory(150); },
         [](Settings& w) { w.memoryMHz = 150; }, [](Settings& w) { w.memoryMHz = 300; }, "memory", false},
        // A profile replaces everything, but only settings the user has seen.
        {"power before a loaded profile", [](Editor& e) { return e.load(3); }, [](Editor& e) { return e.set_power(92); },
         [](Settings& w) { w.powerPct = 92; },
         [](Settings& w) { w = Settings{}; w.powerPct = 91; w.memoryMHz = 125; w.fanMode = FAN_MODE_FIXED; w.fanPct = 47; }, nullptr, true},
    };
    int index = 0;
    for (const Case& c : cases)
    for (const bool seen : {false, true}) {
        // Every case unseen; every other one also with a refresh in between.
        if (seen && index++ % 2) continue;
        if (!b.power_on(profile, 48)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        if (!e.open()) return __LINE__;
        e.hold_temperature(48);
        const auto fail = [&](int line, const char* what) {
            std::fprintf(stderr, "GUI scenario line %d: %s (seen %d): %s\n  editor status: %s\n", line, c.name, seen, what, e.status());
            return line;
        };
        if (c.profile && !(e.set_power(91) && e.set_memory(125) && e.set_fan_fixed(47) && e.save(3))) return fail(__LINE__, "profile");
        if (c.profile) e.discard();
        char why[256] = {};
        Settings start;
        start.offsetMHz = 45; start.powerPct = 94; start.memoryMHz = 100;
        start.fanMode = FAN_MODE_FIXED; start.fanPct = 40;
        if (!(e.set_offset(45) && e.set_power(94) && e.set_memory(100) && e.set_fan_fixed(40) && e.apply().applied) ||
            !client_model::gpu_matches(b.gpu(), start, why, sizeof(why))) return fail(__LINE__, why);
        if (!other.open() || !c.draft(e) || !e.dirty()) return fail(__LINE__, "the draft");
        Settings foreign = start, result = start;
        c.afterForeign(foreign);
        c.result(result);
        if (c.foreign ? !(c.foreign(other) && other.apply().applied) : !other.reset().applied) return fail(__LINE__, "the other window");
        if (!client_model::gpu_matches(b.gpu(), foreign, why, sizeof(why))) return fail(__LINE__, why);
        const int writes = b.gpu().totalHardwareWrites;
        if (seen) {
            e.refresh();
        } else {
            const Outcome o = e.apply();
            if (o.applied || !o.sent || b.gpu().totalHardwareWrites != writes) return fail(__LINE__, "a draft built on old settings was written");
            if (c.conflict && !std::strstr(e.status(), c.conflict)) return fail(__LINE__, "the conflict is not named");
        }
        if (!client_model::gpu_matches(b.gpu(), foreign, why, sizeof(why))) return fail(__LINE__, why);
        if (!e.dirty()) return fail(__LINE__, "the draft was lost");
        if (!client_model::record_matches(e.shown(), result, "the merged draft", why, sizeof(why))) return fail(__LINE__, why);
        if (!e.apply().applied) return fail(__LINE__, "Apply after the review");
        if (!client_model::gpu_matches(b.gpu(), result, why, sizeof(why))) return fail(__LINE__, why);
        other.refresh();
        if (other.dirty() || !client_model::record_matches(other.shown(), result, "the other window", why, sizeof(why))) return fail(__LINE__, why);
    }
    // Something that is no window: an Apply from the command line.
    if (!b.power_on(profile, 48)) return __LINE__;
    Editor e(b, "a");
    if (!e.open()) return __LINE__;
    e.hold_temperature(48);
    GUI_CHECK(e.set_power(94) && e.apply().applied && e.set_memory(300), "draft");
    DesiredSettings d;
    initialize_desired_settings_defaults(&d);
    d.lockCi = -1;
    d.hasPowerLimit = true;
    d.powerLimitPct = 86;
    b.settle();
    GUI_CHECK(b.host.apply(d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_CLI).status == SERVICE_STATUS_OK, "command line");
    const int writes = b.gpu().totalHardwareWrites;
    GUI_CHECK(!e.apply().applied && b.gpu().totalHardwareWrites == writes, "the command line's setting was undone");
    GUI_CHECK(e.shown().powerLimitPct == 86 && e.shown().memOffsetMHz == 300 && e.apply().applied && power_is(b, 86) &&
              b.gpu().scalarMemOffsetP0EffMHz == 600, "the merged draft");
    return 0;
}

// A lock that fits the warm curve does not fit the cold one after a suspend.
// The window must not show it as running, whatever is applied next.
inline int failed_restore(Bench& b) {
    enum Next { NEW_WINDOW, FAN_ONLY, MEMORY_ONLY, RESET, SUSPEND_AGAIN, REPAIR, CASES };
    for (int next = 0; next < CASES; ++next) {
        if (!b.power_on(gc_sim::make_ampere_ga102_profile(1), 65)) return __LINE__;
        Editor e(b, "a");
        if (!e.open()) return __LINE__;
        e.hold_temperature(65);
        GUI_CHECK(e.set_offset(66) && e.set_exclude(34) && e.apply().applied, "offset");
        GUI_CHECK(e.set_power(105) && e.set_lock(LOCK_MODE_HARD, 55, 1200) && e.apply().applied && b.gpu().pinActive &&
                  power_is(b, 105), "hard lock");
        b.settle();
        e.release_temperature();
        b.host.suspend_and_resume(30000ull, 30, true);
        char why[256] = {};
        GUI_CHECK(client_model::gpu_matches(b.gpu(), Settings{}, why, sizeof(why)), why);
        e.refresh_tick();
        e.refresh();
        const gc_u32 lost = service_unverified_domains_locked();
        GUI_CHECK((lost & SERVICE_MUTATION_DOMAIN_LOCK) && (lost & SERVICE_MUTATION_DOMAIN_POWER) &&
                  (lost & SERVICE_MUTATION_DOMAIN_GPU_OFFSET), "the service hides what the GPU lost");
        GUI_CHECK(g_serviceLastLifecycleResult == SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE, "wrong lifecycle result");
        GUI_CHECK(!e.dirty() && client_model::record_matches(e.shown(), Settings{}, "the window", why, sizeof(why)), why);
        Settings want;
        if (next == NEW_WINDOW) {
            // A window that never saw the settings running must not show them either.
            e.reopen();
            GUI_CHECK(!e.dirty() && client_model::record_matches(e.shown(), Settings{}, "the new window", why, sizeof(why)), why);
            GUI_CHECK(e.set_power(95) && e.apply().applied && !e.last_request().hasLock, "the new window sent a lost lock");
            want.powerPct = 95;
        } else if (next == RESET) {
            GUI_CHECK(e.reset().applied && !service_unverified_domains_locked(), "Reset");
        } else if (next == SUSPEND_AGAIN) {
            // Warm this time: the retained settings fit again.
            b.settle();
            b.host.suspend_and_resume(30000ull, 65, true);
            e.refresh();
            GUI_CHECK(!service_unverified_domains_locked() && b.gpu().pinActive && power_is(b, 105) &&
                      e.shown().hasLock && e.shown().lockMode == LOCK_MODE_HARD, "the next resume did not restore the settings");
            continue;
        } else if (next == REPAIR) {
            e.hold_temperature(65);
            GUI_CHECK(e.set_offset(66) && e.set_exclude(34) && e.set_power(105) && e.apply().applied &&
                      !service_unverified_domains_locked(), "the repair");
            want.offsetMHz = 66; want.excludeLow = 34; want.powerPct = 105;
        } else {
            GUI_CHECK(next == FAN_ONLY ? e.set_fan_fixed(48) : e.set_memory(200), "edit");
            GUI_CHECK(e.apply().applied, "an unrelated setting was not applied");
            if (next == FAN_ONLY) { want.fanMode = FAN_MODE_FIXED; want.fanPct = 48; }
            else want.memoryMHz = 200;
            // Only what the request itself wrote may count as known again.
            const DesiredSettings& sent = e.last_request();
            gc_u32 left = lost;
            if (sent.resetOcBeforeApply)
                left &= ~(gc_u32)(SERVICE_MUTATION_DOMAIN_GPU_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE | SERVICE_MUTATION_DOMAIN_LOCK);
            if (sent.hasMemOffset) left &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
            if (sent.hasPowerLimit) left &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_POWER;
            GUI_CHECK(next != FAN_ONLY || left == lost, "a fan edit sent more than the fan");
            GUI_CHECK(service_unverified_domains_locked() == left, "an unrelated Apply confirmed settings the GPU does not run");
        }
        GUI_CHECK(client_model::gpu_matches(b.gpu(), want, why, sizeof(why)), why);
        e.refresh();
        GUI_CHECK(client_model::record_matches(e.shown(), want, "the window", why, sizeof(why)), why);
    }
    return 0;
}

// The user answers a hold with the very duty the held fan runs at.  Nothing the
// window does to its own fields afterwards takes that answer back.
inline int fan_choice_survives_the_window(Bench& b) {
    enum { STRAIGHT, SAVE, UNLOCK, OTHER_WINDOW, TIMER, CASES };
    static const char* const names[] = {"straight away", "after Save", "after releasing a lock", "after another window's Apply", "after telemetry"};
    for (int c = 0; c < CASES; ++c) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 54)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        if (!e.open()) return __LINE__;
        if (int rc = break_fan(b, other, false)) return rc;
        b.gpu().fans[last_fan(b)].autoRefused = false;
        e.refresh();
        GUI_CHECK(!e.dirty() && e.shown().fanPercent == 100, names[c]);
        if (c == UNLOCK) GUI_CHECK(e.set_lock(LOCK_MODE_FLATTEN, 60, b.gpu().profile.stockBaseKHz[60] / 1000u + 45u), "lock");
        GUI_CHECK(e.set_fan_fixed(100) && e.dirty(), "the choice");
        if (c == SAVE) GUI_CHECK(e.save(4), "Save");
        if (c == UNLOCK) GUI_CHECK(e.act(CMD_LOCK, 60, LOCK_MODE_NONE), "releasing the lock");
        if (c == OTHER_WINDOW) {
            other.refresh();
            GUI_CHECK(other.set_power(93) && other.apply().applied && hold_owned(b), "the other window");
            e.refresh();
            GUI_CHECK(e.shown().powerLimitPct == 93, "the other window's setting is not shown");
        }
        for (int i = 0; c == TIMER && i < 3; ++i) e.refresh_tick();
        GUI_CHECK(e.dirty(), "the window forgot the choice");
        const Outcome o = e.apply();
        GUI_CHECK(o.applied && e.last_request().hasFan && (e.last_mutation().flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY), names[c]);
        b.step(4000);
        GUI_CHECK(b.gpu().fans[last_fan(b)].targetDutyPct == 100u && !fan_recovery_hold_published(g_serviceFanFault), "the hold did not end");
    }
    return 0;
}

// Another window changes something while this one has a fan edit of its own: the
// fan row keeps showing the edit, and only the field that mode uses takes input.
inline int rebased_fan_controls(Bench& b) {
    for (const bool curve : {true, false}) {
        if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 48)) return __LINE__;
        Editor e(b, "a"), other(b, "b");
        if (!e.open()) return __LINE__;
        const FanCurveConfig points = client_sessions::test_curve(4);
        GUI_CHECK((curve ? e.set_fan_fixed(40) : e.set_fan_curve(points)) && e.apply().applied, "setup");
        GUI_CHECK(other.open(), "the other window");
        GUI_CHECK(curve ? e.set_fan_curve(points) : e.set_fan_fixed(44), "the fan edit");
        GUI_CHECK(other.set_power(91) && other.apply().applied, "the other window's Apply");
        e.refresh();
        GUI_CHECK(e.dirty() && e.shown().powerLimitPct == 91 && e.shown().fanMode == (curve ? FAN_MODE_CURVE : FAN_MODE_FIXED), "the merged draft");
        GUI_CHECK(e.link->fanModeShown == (curve ? FAN_MODE_CURVE : FAN_MODE_FIXED), "the list shows the other fan mode");
        GUI_CHECK((e.link->fanCurveEnabled != 0) == curve && (e.link->fieldEnabled[FIELD_FAN] != 0) == !curve, "a fan field of the other mode takes input");
        GUI_CHECK(e.apply().applied, "Apply of the merged draft");
    }
    return 0;
}

// The window follows to another GPU while it has a draft for the first.  The draft
// waits, and the curve on the screen is the one of the GPU that is shown.
inline int draft_stays_with_its_gpu(Bench& b) {
    const gc_sim::SimGpuProfile second = gc_sim::make_pascal_gp102_profile(2);
    if (!b.power_on(gc_sim::make_blackwell_gb205_profile(1), 45, &second)) return __LINE__;
    Editor e(b, "a"), other(b, "b");
    if (!e.open()) return __LINE__;
    GUI_CHECK(e.choose_gpu(0) && e.set_memory(140) && e.apply().applied && e.reset().applied, "setup");
    const int ci = 60;
    const unsigned drafted = b.gpu(0).profile.stockBaseKHz[ci] / 1000u + 75u;
    GUI_CHECK(e.set_point(ci, drafted) && e.set_power(91) && e.dirty() && e.link->pointShown[ci] == (LONG)drafted, "the draft");
    GUI_CHECK(other.open() && other.choose_gpu(1) && other.link->shownBus == 2, "the other window");
    GUI_CHECK(other.set_memory(120) && other.apply().applied, "the other window's Apply");
    const int writes = b.gpu(1).totalHardwareWrites;
    e.refresh_tick();
    GUI_CHECK(e.link->shownBus == 2 && e.link->detached && e.dirty(), "the draft is lost or not marked");
    int differ = 0;
    char what[160] = {};
    for (int p = 0; p < 128; ++p) {
        if (e.link->pointShown[p] == other.link->pointShown[p]) continue;
        if (!differ++) std::snprintf(what, sizeof(what), "point %d shows %d MHz, the GPU runs %d", p, (int)e.link->pointShown[p], (int)other.link->pointShown[p]);
    }
    GUI_CHECK(!differ, what);
    GUI_CHECK(!e.link->foreignPoints, "points drafted for the first GPU stood in the fields of the second");
    GUI_CHECK(!e.apply().sent && b.gpu(1).totalHardwareWrites == writes, "the draft was sent to the other GPU");
    return 0;
}

}  // namespace win_gui_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_GUI_RECOVERY_SCENARIOS_H
