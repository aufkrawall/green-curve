// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// client_session_scenarios.h -- the same user sessions for the Windows GUI and
// the Linux TUI.
//
// `Client` drives a production editor (linux_tui_client_driver.h,
// windows_gui_client_driver.h).  The expectation is a plain list of settings
// (client_settings_model.h) that this file updates itself.  Every single step
// is checked, not only the last one:
//   edit    the editor stages exactly this value, and Apply becomes available
//   Apply   the request carries every changed setting with its new value and no
//           setting with another one; the GPU, the service's retained intent,
//           the editor and its accepted baseline all agree afterwards
// so a value that is wrong for one step and repaired by the next still fails.

#ifndef GREEN_CURVE_TESTS_CLIENT_SESSION_SCENARIOS_H
#define GREEN_CURVE_TESTS_CLIENT_SESSION_SCENARIOS_H

#include "client_settings_model.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace client_sessions {

using client_model::Settings;

inline FanCurveConfig test_curve(int hysteresisC, int lift = 0) {
    FanCurveConfig c{};
    fan_curve_set_default(&c);
    static const int temperature[] = {45, 58, 70, 80, 88};
    static const int percent[] = {35, 50, 70, 88, 100};
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        c.points[i].enabled = i < 5 ? 1 : 0;
        if (i >= 5) continue;
        c.points[i].temperatureC = temperature[i];
        c.points[i].fanPercent = i < 4 ? percent[i] + lift : 100;
    }
    c.pollIntervalMs = 1000;
    c.hysteresisC = hysteresisC;
    c.zeroRpmEnabled = 0;
    c.zeroRpmHysteresisC = 8;
    return c;
}

enum Domain : unsigned {
    D_OFFSET = 1, D_CURVE = 2, D_LOCK = 4, D_MEMORY = 8, D_POWER = 16, D_FAN = 32,
    D_XBAR = 64, D_SYS = 128, D_VIDEO = 256
};

inline unsigned changed_domains(const Settings& a, const Settings& b) {
    unsigned d = 0;
    if (a.offsetMHz != b.offsetMHz || (b.offsetMHz && a.excludeLow != b.excludeLow)) d |= D_OFFSET;
    if (std::memcmp(a.point, b.point, sizeof(a.point)) ||
        std::memcmp(a.pointMHz, b.pointMHz, sizeof(a.pointMHz))) d |= D_CURVE;
    if (a.lockMode != b.lockMode || a.lockCi != b.lockCi || a.lockMHz != b.lockMHz) d |= D_LOCK;
    if (a.memoryMHz != b.memoryMHz) d |= D_MEMORY;
    if (a.powerPct != b.powerPct) d |= D_POWER;
    if (a.fanMode != b.fanMode || (b.fanMode == FAN_MODE_FIXED && a.fanPct != b.fanPct) ||
        (b.fanMode == FAN_MODE_CURVE && !client_model::same_fan_curve(a.fanCurve, b.fanCurve))) d |= D_FAN;
    if (a.xbarMHz != b.xbarMHz) d |= D_XBAR;
    if (a.sysMHz != b.sysMHz) d |= D_SYS;
    if (a.videoMHz != b.videoMHz) d |= D_VIDEO;
    return d;
}

// The outgoing request against the settings before and after the edit.
inline bool request_matches(const DesiredSettings& r, const Settings& before, const Settings& after,
                            char* why, size_t size) {
    const unsigned changed = changed_domains(before, after);
#define REQUEST_FAIL(...) do { std::snprintf(why, size, __VA_ARGS__); return false; } while (0)
#define REQUEST_VALUE(domain, present, value, wanted, name) \
    do { \
        if ((present) && (value) != (wanted)) REQUEST_FAIL("request asks for %s %d, expected %d", name, (int)(value), (int)(wanted)); \
        if (!(present) && (changed & (domain))) REQUEST_FAIL("request leaves out the edited %s", name); \
    } while (0)
    const bool replaces = r.resetOcBeforeApply || r.applicationScope == DESIRED_SCOPE_REPLACE_PROFILE;
    if (r.hasGpuOffset || !(replaces && after.offsetMHz == 0))
        REQUEST_VALUE(D_OFFSET, r.hasGpuOffset, r.gpuOffsetMHz, after.offsetMHz, "GPU offset");
    if (r.hasGpuOffset && after.offsetMHz && r.gpuOffsetExcludeLowCount != after.excludeLow)
        REQUEST_FAIL("request excludes %d points, expected %d", r.gpuOffsetExcludeLowCount, after.excludeLow);
    REQUEST_VALUE(D_MEMORY, r.hasMemOffset, r.memOffsetMHz, after.memoryMHz, "memory offset");
    REQUEST_VALUE(D_POWER, r.hasPowerLimit, r.powerLimitPct, after.powerPct, "power limit");
    REQUEST_VALUE(D_FAN, r.hasFan, r.fanMode, after.fanMode, "fan mode");
    if (r.hasFan && after.fanMode == FAN_MODE_FIXED && r.fanPercent != after.fanPct)
        REQUEST_FAIL("request asks for fan %d%%, expected %d%%", r.fanPercent, after.fanPct);
    if (r.hasFan && after.fanMode == FAN_MODE_CURVE && !client_model::same_fan_curve(r.fanCurve, after.fanCurve))
        REQUEST_FAIL("request carries another fan curve (hysteresis %d, expected %d)", r.fanCurve.hysteresisC, after.fanCurve.hysteresisC);
    REQUEST_VALUE(D_XBAR, r.hasXbarOffsetKhz, r.xbarOffsetKhz, after.xbarMHz * 1000, "XBAR offset");
    REQUEST_VALUE(D_SYS, r.hasSysClkOffsetKhz, r.sysClkOffsetKhz, after.sysMHz * 1000, "SYS offset");
    REQUEST_VALUE(D_VIDEO, r.hasVideoClkOffsetKhz, r.videoClkOffsetKhz, after.videoMHz * 1000, "video offset");
    const bool locked = after.lockMode != LOCK_MODE_NONE;
    const bool requestLocks = r.hasLock && r.lockMode != LOCK_MODE_NONE;
    if (requestLocks && (!locked || (int)r.lockMode != after.lockMode || r.lockCi != after.lockCi || r.lockMHz != after.lockMHz))
        REQUEST_FAIL("request locks point %d at %u MHz (mode %d), expected %d at %u (mode %d)", r.lockCi, r.lockMHz,
                     (int)r.lockMode, after.lockCi, after.lockMHz, after.lockMode);
    if (locked && !requestLocks && (changed & D_LOCK)) REQUEST_FAIL("request leaves out the edited lock");
    if (locked && !requestLocks && replaces) REQUEST_FAIL("request replaces the graphics settings without the lock");
    if (!locked && (changed & D_LOCK) && !replaces && !r.hasLock) REQUEST_FAIL("request does not release the lock");
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (locked && ci >= after.lockCi) break;
        const bool typed = r.hasCurvePoint[ci] && !r.curvePointFromGpuOffset[ci];
        if (typed && (!after.point[ci] || r.curvePointMHz[ci] != after.pointMHz[ci]))
            REQUEST_FAIL("request sets VF point %d to %u MHz, expected %u", ci, r.curvePointMHz[ci], after.point[ci] ? after.pointMHz[ci] : 0u);
        if (after.point[ci] && !typed && (replaces || (changed & D_CURVE)))
            REQUEST_FAIL("request leaves out VF point %d", ci);
    }
#undef REQUEST_VALUE
#undef REQUEST_FAIL
    return true;
}

template <class Client>
class Session {
public:
    Session(Client& client, const char* what) : c(client), name(what) {}

    Client& c;
    const char* name;
    Settings staged{};   // what the editor shows
    Settings applied{};  // what the GPU runs
    int step = 0;
    int code = 0;

    bool fail(int line, const char* detail) {
        if (!code) {
            code = line;
            std::fprintf(stderr, "client session '%s' step %d (line %d): %s\n  editor status: %s\n",
                         name, step, line, detail, c.status());
        }
        return false;
    }

    // One user edit.  `act` drives the editor, `expect` states the result.
    template <class Act, class Expect>
    bool edit(int line, Act act, Expect expect) {
        if (code) return false;
        ++step;
        if (!act(c)) return fail(line, "the editor did not take the edit");
        expect(staged);
        char why[256] = {};
        if (!client_model::record_matches(c.shown(), staged, "staged value", why, sizeof(why))) return fail(line, why);
        if (!client_model::record_matches(c.accepted(), applied, "accepted baseline", why, sizeof(why))) return fail(line, why);
        if (changed_domains(applied, staged) && !c.dirty()) return fail(line, "an edited setting did not enable Apply");
        if (!client_model::gpu_matches(c.gpu(), applied, why, sizeof(why))) return fail(line, why);
        return true;
    }

    // Everything agrees with `applied` and nothing is staged.
    bool settled(int line) {
        char why[256] = {};
        if (!client_model::gpu_matches(c.gpu(), applied, why, sizeof(why))) return fail(line, why);
        DesiredSettings retained{};
        if (c.retained(&retained) &&
            !client_model::record_matches(retained, applied, "retained intent", why, sizeof(why))) return fail(line, why);
        if (!client_model::record_matches(c.accepted(), applied, "accepted baseline", why, sizeof(why)) ||
            !client_model::record_matches(c.shown(), applied, "displayed value", why, sizeof(why))) return fail(line, why);
        if (c.dirty()) return fail(line, "the editor still reports unapplied changes");
        if (c.unverified()) return fail(line, "the service reports unconfirmed settings");
        return true;
    }

    bool apply(int line) {
        if (code) return false;
        ++step;
        const auto outcome = c.apply();
        char why[256] = {};
        if (!outcome.sent) return fail(line, "Apply sent nothing");
        if (!request_matches(c.last_request(), applied, staged, why, sizeof(why))) return fail(line, why);
        if (!outcome.applied) return fail(line, "Apply did not succeed");
        note_applied();
        if (!settled(line)) return false;
        c.pass_time(2500);  // fan worker and telemetry must not move anything
        return settled(line);
    }

    // Without a hard clock pin the service cannot guard some transitions and
    // refuses them.  That is allowed only if nothing at all changed.
    int refusals = 0;
    bool apply_or_guarded_refusal(int line, int* count = nullptr) {
        if (code) return false;
        if (c.gpu().profile.supportsHardPin) return apply(line);
        const auto outcome = c.apply();
        char why[256] = {};
        if (!outcome.sent) return fail(line, "Apply sent nothing");
        if (!request_matches(c.last_request(), applied, staged, why, sizeof(why))) return fail(line, why);
        if (!outcome.applied) {
            ++refusals;
            if (count) ++*count;
            c.discard();
            staged = applied;
            return settled(line);
        }
        note_applied();
        return settled(line);
    }

    // An offset of zero has no excluded points, so the service keeps none.
    void note_applied() {
        if (!staged.offsetMHz) staged.excludeLow = 0;
        applied = staged;
    }

    bool reset(int line) {
        if (code) return false;
        ++step;
        if (!c.reset().applied) return fail(line, "Reset did not succeed");
        staged = applied = Settings{};
        return settled(line);
    }

    bool offset(int line, int mhz) { return edit(line, [&](Client& k) { return k.set_offset(mhz); }, [&](Settings& s) { s.offsetMHz = mhz; }); }
    bool exclude(int line, int n) { return edit(line, [&](Client& k) { return k.set_exclude(n); }, [&](Settings& s) { s.excludeLow = n; }); }
    bool memory(int line, int mhz) { return edit(line, [&](Client& k) { return k.set_memory(mhz); }, [&](Settings& s) { s.memoryMHz = mhz; }); }
    bool power(int line, int pct) { return edit(line, [&](Client& k) { return k.set_power(pct); }, [&](Settings& s) { s.powerPct = pct; }); }
    bool point(int line, int ci, unsigned mhz) {
        return edit(line, [&](Client& k) { return k.set_point(ci, mhz); },
                    [&](Settings& s) { s.point[ci] = true; s.pointMHz[ci] = mhz; });
    }
    bool lock(int line, int mode, int ci, unsigned mhz) {
        return edit(line, [&](Client& k) { return k.set_lock(mode, ci, mhz); }, [&](Settings& s) {
            s.lockMode = mode; s.lockCi = mode ? ci : -1; s.lockMHz = mode ? mhz : 0u; });
    }
    bool fan_auto(int line) { return edit(line, [](Client& k) { return k.set_fan_auto(); }, [](Settings& s) { s.fanMode = FAN_MODE_AUTO; }); }
    bool fan_fixed(int line, int pct) {
        return edit(line, [&](Client& k) { return k.set_fan_fixed(pct); }, [&](Settings& s) { s.fanMode = FAN_MODE_FIXED; s.fanPct = pct; });
    }
    bool fan_curve(int line, const FanCurveConfig& f) {
        return edit(line, [&](Client& k) { return k.set_fan_curve(f); }, [&](Settings& s) { s.fanMode = FAN_MODE_CURVE; s.fanCurve = f; });
    }
    bool xbar(int line, int mhz) { return edit(line, [&](Client& k) { return k.set_xbar(mhz); }, [&](Settings& s) { s.xbarMHz = mhz; }); }
    bool sys(int line, int mhz) { return edit(line, [&](Client& k) { return k.set_sys(mhz); }, [&](Settings& s) { s.sysMHz = mhz; }); }
    bool video(int line, int mhz) { return edit(line, [&](Client& k) { return k.set_video(mhz); }, [&](Settings& s) { s.videoMHz = mhz; }); }

    // The curve without settings at the current temperature, which is what the
    // user sees and picks targets from.
    unsigned stock(int ci) const {
        static VFCurvePoint curve[VF_NUM_POINTS];
        std::memset(curve, 0, sizeof(curve));
        client_model::stock_curve(c.gpu(), curve);
        return curve[ci].freq_kHz / 1000u;
    }
    // The highest target for one point that does not cross the next one.
    unsigned raised(int ci) const {
        const unsigned next = stock(ci + 1);
        return next > stock(ci) ? next : stock(ci);
    }
    int anchor(int numerator, int denominator) const {
        int ci = c.gpu().profile.pointCount * numerator / denominator;
        while (ci > 0 && !c.gpu().profile.stockBaseKHz[ci]) --ci;
        return ci;
    }
};

// Reaches `target` on an untouched GPU with one Apply.
template <class Client>
bool stage_all(Session<Client>& s, int line, const Settings& t) {
    if (t.offsetMHz && !s.offset(line, t.offsetMHz)) return false;
    if (t.offsetMHz && t.excludeLow && !s.exclude(line, t.excludeLow)) return false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) if (t.point[ci] && !s.point(line, ci, t.pointMHz[ci])) return false;
    if (t.lockMode != LOCK_MODE_NONE && !s.lock(line, t.lockMode, t.lockCi, t.lockMHz)) return false;
    if (t.memoryMHz && !s.memory(line, t.memoryMHz)) return false;
    if (t.powerPct != 100 && !s.power(line, t.powerPct)) return false;
    if (t.fanMode == FAN_MODE_FIXED && !s.fan_fixed(line, t.fanPct)) return false;
    if (t.fanMode == FAN_MODE_CURVE && !s.fan_curve(line, t.fanCurve)) return false;
    if (t.xbarMHz && !s.xbar(line, t.xbarMHz)) return false;
    if (t.sysMHz && !s.sys(line, t.sysMHz)) return false;
    if (t.videoMHz && !s.video(line, t.videoMHz)) return false;
    return !s.code;
}

#define L __LINE__
#define THEN_APPLY && s.apply(L)
#define THEN_TRY && s.apply_or_guarded_refusal(L)

// Each chain changes settings step by step without a Reset in between.
template <class Client> bool chain_offsets(Session<Client>& s) {
    return s.offset(L, 100) THEN_APPLY && s.offset(L, 150) THEN_APPLY && s.offset(L, -25) THEN_APPLY &&
           s.offset(L, 0) THEN_APPLY && s.offset(L, 50) THEN_APPLY;
}
template <class Client> bool chain_selective(Session<Client>& s) {
    return s.offset(L, 90) && s.exclude(L, 20) THEN_APPLY && s.offset(L, 60) && s.exclude(L, 5) THEN_APPLY &&
           s.offset(L, 90) && s.exclude(L, 10) THEN_APPLY && s.offset(L, -40) THEN_APPLY &&
           s.exclude(L, 25) THEN_APPLY && s.offset(L, 75) THEN_APPLY;
}
template <class Client> bool chain_memory(Session<Client>& s) {
    return s.memory(L, 500) THEN_APPLY && s.power(L, 90) THEN_APPLY && s.memory(L, 750) THEN_APPLY &&
           s.fan_fixed(L, 45) THEN_APPLY && s.memory(L, -250) THEN_APPLY && s.power(L, 105) THEN_APPLY &&
           s.memory(L, 250) THEN_APPLY;
}
template <class Client> bool chain_flatten(Session<Client>& s) {
    const int a = s.anchor(43, 100), b = s.anchor(52, 100), low = s.anchor(38, 100);
    const unsigned up = 45;
    return s.lock(L, LOCK_MODE_FLATTEN, a, s.stock(a) + up) THEN_APPLY &&
           s.lock(L, LOCK_MODE_FLATTEN, b, s.stock(b) + up) THEN_APPLY &&
           s.lock(L, LOCK_MODE_FLATTEN, low, s.stock(low) + up) THEN_APPLY &&
           s.power(L, 92) THEN_APPLY && s.offset(L, 30) THEN_TRY && s.memory(L, 300) THEN_APPLY &&
           s.lock(L, LOCK_MODE_FLATTEN, a, s.stock(a) + 60) THEN_TRY && s.offset(L, 15) THEN_TRY;
}
template <class Client> bool chain_lock_modes(Session<Client>& s) {
    const int a = s.anchor(43, 100);
    const unsigned mhz = s.stock(a) + 45u;
    if (!s.c.gpu().profile.supportsHardPin)
        return s.lock(L, LOCK_MODE_FLATTEN, a, mhz) THEN_APPLY && s.lock(L, LOCK_MODE_NONE, -1, 0) THEN_APPLY &&
               s.offset(L, 40) THEN_APPLY;
    return s.lock(L, LOCK_MODE_FLATTEN, a, mhz) THEN_APPLY && s.lock(L, LOCK_MODE_HARD, a, mhz) THEN_APPLY &&
           s.power(L, 95) THEN_APPLY && s.lock(L, LOCK_MODE_FLATTEN, a, mhz) THEN_APPLY &&
           s.lock(L, LOCK_MODE_NONE, -1, 0) THEN_APPLY && s.offset(L, 40) THEN_APPLY;
}
template <class Client> bool chain_points(Session<Client>& s) {
    const int a = s.anchor(25, 100), b = s.anchor(33, 100);
    return s.point(L, a, s.raised(a)) THEN_APPLY && s.point(L, b, s.raised(b)) THEN_APPLY &&
           s.memory(L, 200) THEN_APPLY && s.point(L, a, (s.stock(a) + s.raised(a) + 1u) / 2u) THEN_APPLY &&
           s.power(L, 94) THEN_APPLY;
}
template <class Client> bool chain_fan(Session<Client>& s) {
    return s.fan_fixed(L, 40) THEN_APPLY && s.fan_fixed(L, 60) THEN_APPLY &&
           s.fan_curve(L, test_curve(3)) THEN_APPLY && s.fan_curve(L, test_curve(4)) THEN_APPLY &&
           s.offset(L, 30) THEN_APPLY && s.fan_curve(L, test_curve(4, 5)) THEN_APPLY &&
           s.fan_auto(L) THEN_APPLY && s.fan_fixed(L, 35) THEN_APPLY;
}
template <class Client> bool chain_advanced(Session<Client>& s) {
    if (!s.c.gpu().profile.supportsXbarV2) return true;
    return s.xbar(L, 45) THEN_APPLY && s.sys(L, 30) THEN_APPLY && s.xbar(L, 15) THEN_APPLY &&
           s.offset(L, 45) THEN_APPLY && s.video(L, 60) THEN_APPLY && s.sys(L, 0) THEN_APPLY;
}

// Editor bugs hide in the exact order of edits, and in what a former profile
// leaves behind.  Every chain must end where one Apply on an untouched GPU ends.
template <class Client, class Open>
int run_chains(Client& client, const gc_sim::SimGpuProfile* profiles, int count, Open open) {
    struct Chain { const char* name; bool (*run)(Session<Client>&); };
    static const Chain chains[] = {
        {"GPU offsets", chain_offsets<Client>}, {"selective offsets", chain_selective<Client>},
        {"memory", chain_memory<Client>}, {"flatten", chain_flatten<Client>},
        {"lock modes", chain_lock_modes<Client>}, {"curve points", chain_points<Client>},
        {"fan", chain_fan<Client>}, {"advanced clocks", chain_advanced<Client>},
    };
    static gc_sim::VirtualGpuDevice chained;
    for (int p = 0; p < count; ++p) {
        for (const Chain& chain : chains) {
            const int temperature = 24 + 9 * p;
            if (!open(profiles[p], temperature)) return L;
            // Boost shifts the stock curve with temperature, so both ways are
            // compared at the same one.
            client.hold_temperature(temperature);
            char title[96];
            std::snprintf(title, sizeof(title), "%s, %s", profiles[p].name, chain.name);
            Session<Client> s(client, title);
            if (!chain.run(s)) return s.code ? s.code : L;
            chained = client.gpu();
            const Settings target = s.applied;
            if (!open(profiles[p], temperature)) return L;
            client.hold_temperature(temperature);
            Session<Client> fresh(client, title);
            if (changed_domains(Settings{}, target) && (!stage_all(fresh, L, target) || !fresh.apply(L))) return fresh.code;
            char why[256] = {};
            if (!client_model::same_gpu_state(chained, client.gpu(), why, sizeof(why))) {
                fresh.fail(L, why);
                return fresh.code;
            }
        }
    }
    return 0;
}

// The same edits staged in every rotation of their order, applied once.
template <class Client, class Open>
int run_edit_orders(Client& client, const gc_sim::SimGpuProfile& profile, Open open) {
    static gc_sim::VirtualGpuDevice first;
    constexpr int kEdits = 5;
    for (int turn = 0; turn < kEdits * 2; ++turn) {
        if (!open(profile, 44)) return L;
        client.hold_temperature(44);
        Session<Client> s(client, "edit order");
        const int a = s.anchor(43, 100);
        for (int i = 0; i < kEdits; ++i) {
            const int which = turn < kEdits ? (turn + i) % kEdits : (turn + kEdits - i) % kEdits;
            bool ok = false;
            switch (which) {
                case 0: ok = s.offset(L, 45); break;
                case 1: ok = s.lock(L, LOCK_MODE_FLATTEN, a, s.stock(a) + 75u); break;
                case 2: ok = s.memory(L, 350); break;
                case 3: ok = s.power(L, 91); break;
                default: ok = s.fan_fixed(L, 55); break;
            }
            if (!ok) return s.code;
        }
        if (!s.apply(L)) return s.code;
        char why[256] = {};
        if (turn == 0) first = client.gpu();
        else if (!client_model::same_gpu_state(first, client.gpu(), why, sizeof(why))) { s.fail(L, why); return s.code; }
    }
    return 0;
}

// Fan curve behaviour, not just its configuration: rising and falling
// temperature, with the hysteresis the user set.
template <class Client, class Open>
int run_fan_curve_behaviour(Client& client, const gc_sim::SimGpuProfile& profile, Open open) {
    for (int hysteresis : {2, 6}) {
        if (!open(profile, 50)) return L;
        Session<Client> s(client, "fan curve behaviour");
        const FanCurveConfig curve = test_curve(hysteresis);
        if (!s.fan_curve(L, curve) || !s.apply(L)) return s.code;
        int commandedAt = -1000;
        static const int temperatures[] = {50, 56, 62, 68, 74, 73, 72, 71, 70, 69, 68, 67, 66, 60, 54, 50, 58};
        for (int t : temperatures) {
            client.hold_temperature(t);
            client.pass_time(3000);
            const int seen = client.gpu().effective_temp_c();
            if (seen != t) { s.fail(L, "the virtual GPU did not hold its temperature"); return s.code; }
            // Rising follows at once; falling waits for the full hysteresis.
            if (t > commandedAt || t <= commandedAt - hysteresis) commandedAt = t;
            for (unsigned f = 0; f < client.gpu().profile.fanCount; ++f) {
                const int duty = (int)client.gpu().fans[f].targetDutyPct;
                const int want = client_model::fan_curve_duty(curve, commandedAt);
                if (client.gpu().fans[f].policy != NVML_FAN_POLICY_MANUAL || duty < want - 1 || duty > want + 1) {
                    char why[160];
                    std::snprintf(why, sizeof(why), "hysteresis %d, %d C: fan %u at %d%%, expected %d%%", hysteresis, t, f, duty, want);
                    s.fail(L, why);
                    return s.code;
                }
            }
        }
        client.release_temperature();
    }
    // A fan the user holds low stays there at a critical temperature, but the
    // editor says so; not below it, not twice, and again the next time.
    if (!open(profile, 50)) return L;
    Session<Client> s(client, "critical temperature");
    if (!s.fan_fixed(L, 40) || !s.apply(L)) return s.code;
    static const char kNotice[] = "GPU critically hot";
    struct { int temperatureC; bool active; } const steps[] = {{89, false}, {91, true}, {93, true}, {87, true}, {80, false}, {92, true}};
    bool was = false;
    for (const auto& step : steps) {
        client.hold_temperature(step.temperatureC);
        client.pass_time(6000);  // a fixed fan is looked after every 5 s
        char want[48];
        std::snprintf(want, sizeof(want), "%s: %d C", kNotice, step.temperatureC);
        const bool said = std::strstr(client.status(), want) != nullptr;
        if (said != (step.active && !was)) {
            char why[96];
            std::snprintf(why, sizeof(why), "%d C: the critical temperature notice is %s", step.temperatureC, said ? "not due" : "missing");
            s.fail(L, why);
            return s.code;
        }
        was = step.active;
        for (unsigned f = 0; f < client.gpu().profile.fanCount; ++f)
            if (client.gpu().fans[f].policy != NVML_FAN_POLICY_MANUAL || client.gpu().fans[f].targetDutyPct != 40) {
                s.fail(L, "the fan setting was not obeyed");
                return s.code;
            }
    }
    client.release_temperature();
    return 0;
}

// Real profile files: saved, loaded, edited, closed and reopened.
template <class Client, class Open>
int run_profiles(Client& client, const gc_sim::SimGpuProfile& profile, Open open) {
    if (!open(profile, 46)) return L;
    client.hold_temperature(46);
    Session<Client> s(client, "profiles");
    const int a = s.anchor(43, 100), p = s.anchor(25, 100);
    // A: everything.  B: other settings, several of A's absent.
    if (!s.offset(L, 60) || !s.memory(L, 333) || !s.power(L, 87) || !s.fan_curve(L, test_curve(5)) ||
        !s.lock(L, LOCK_MODE_FLATTEN, a, s.stock(a) + 90u) || !s.apply(L)) return s.code;
    const Settings A = s.applied;
    if (!client.save(1)) { s.fail(L, "saving profile A failed"); return s.code; }
    if (!s.reset(L)) return s.code;
    if (!s.point(L, p, s.raised(p)) || !s.power(L, 103) || !s.fan_fixed(L, 48) || !s.apply(L)) return s.code;
    const Settings B = s.applied;
    if (!client.save(2)) { s.fail(L, "saving profile B failed"); return s.code; }
    static gc_sim::VirtualGpuDevice firstA;
    bool haveA = false;
    for (int round = 0; round < 3; ++round) {
        for (int slot = 1; slot <= 2; ++slot) {
            const Settings& want = slot == 1 ? A : B;
            if (round == 1) client.reopen();
            if (!s.edit(L, [&](Client& k) { return k.load(slot); }, [&](Settings& x) { x = want; }) || !s.apply(L)) return s.code;
            // Saving what was loaded and applied must not drift.
            if (!client.save(slot)) { s.fail(L, "saving again failed"); return s.code; }
            if (slot != 1) continue;
            char why[256] = {};
            if (!haveA) { firstA = client.gpu(); haveA = true; }
            else if (!client_model::same_gpu_state(firstA, client.gpu(), why, sizeof(why))) { s.fail(L, why); return s.code; }
        }
    }
    // A, then B unapplied, then an edit on top: only B with the edit may land.
    if (!s.edit(L, [&](Client& k) { return k.load(1); }, [&](Settings& x) { x = A; }) || !s.apply(L)) return s.code;
    if (!s.edit(L, [&](Client& k) { return k.load(2); }, [&](Settings& x) { x = B; }) ||
        !s.memory(L, 125) || !s.apply(L)) return s.code;
    return 0;
}

// Refused by the driver, corrected, applied: nothing of the refused value stays.
// `persistent` also refuses the rollback, which leaves the setting unconfirmed.
template <class Client, class Open>
int run_rejected_then_corrected(Client& client, const gc_sim::SimGpuProfile& profile, Open open) {
    for (const bool persistent : {false, true}) {
        if (!open(profile, 46)) return L;
        client.hold_temperature(46);
        Session<Client> s(client, persistent ? "refused write and rollback" : "refused write");
        if (!s.offset(L, 30) || !s.memory(L, 200) || !s.power(L, 96) || !s.apply(L)) return s.code;
        if (!s.memory(L, 600)) return s.code;
        client.refuse_memory(persistent ? 0 : 1);
        const auto refused = client.apply();
        client.accept_memory();
        if (!refused.sent || refused.applied) { s.fail(L, "a refused write was reported as applied"); return s.code; }
        client.refresh();
        const bool wiped = client.refused_write_resets();
        if (client.gpu().scalarMemOffsetP0EffMHz != (wiped && !persistent ? 0 : 400)) { s.fail(L, "the refused value stayed on the GPU"); return s.code; }
        if (!client.set_memory(500)) { s.fail(L, "the editor did not take the correction"); return s.code; }
        s.staged.memoryMHz = 500;
        if (wiped || (client.recovery_needs_all_settings() && persistent)) {
            if (!s.reset(L) || !s.offset(L, 30) || !s.power(L, 96) || !s.memory(L, 500)) return s.code;
        }
        if (!s.apply(L) || !s.power(L, 101) || !s.apply(L)) return s.code;
    }
    return 0;
}

// Seeded user behaviour.  Any difference between editor, service and GPU after
// any step fails; the seed and step reproduce it.
struct CampaignStats {
    int sessions = 0, applies = 0, resets = 0, loads = 0, saves = 0, reopens = 0, refreshes = 0;
    int offsetsPositive = 0, offsetsNegative = 0, selective = 0, flatten = 0, hard = 0, unlock = 0;
    int guardedRefusals = 0, curveFan = 0, fixedFan = 0, autoFan = 0, memory = 0, power = 0, advanced = 0;
};

template <class Client, class Open>
int run_random_sessions(Client& client, const gc_sim::SimGpuProfile* profiles, int profileCount,
                        uint32_t seed, int sessions, int steps, Open open, CampaignStats* stats, int first = 0) {
    for (int n = first; n < first + sessions; ++n) {
        uint32_t rng = seed + (uint32_t)n * 2654435761u;
        if (!rng) rng = 1;
        const auto pick = [&](int limit) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            return (int)(rng % (uint32_t)limit);
        };
        const gc_sim::SimGpuProfile& profile = profiles[pick(profileCount)];
        const int temperature = 24 + pick(40);
        if (!open(profile, temperature)) return L;
        client.hold_temperature(temperature);
        char title[96];
        std::snprintf(title, sizeof(title), "random seed %u session %d (%s)", seed, n, profile.name);
        Session<Client> s(client, title);
        Settings saved[3];
        bool hasSaved[3] = {};
        ++stats->sessions;
        const bool trace = std::getenv("GC_SIM_TRACE") != nullptr;
        for (int step = 0; step < steps && !s.code; ++step) {
            const int a = s.anchor(36 + pick(20), 100);
            if (trace) std::fprintf(stderr, "step %d: %s | staged offset %d(%d) memory %d power %d fan %d/%d lock %d; differs 0x%x\n", s.step, client.status(),
                s.staged.offsetMHz, s.staged.excludeLow, s.staged.memoryMHz, s.staged.powerPct, s.staged.fanMode, s.staged.fanPct, s.staged.lockMode, (unsigned)changed_domains(s.applied, s.staged));
            // Points and locks exclude each other here: a point above its
            // neighbour is refused by both editors, which is tested elsewhere.
            switch (pick(16)) {
                case 0: case 1: {
                    const int mhz = pick(12) * 15 - 60;
                    if (s.staged.lockMode || changed_domains(Settings{}, s.staged) & D_CURVE) break;
                    s.offset(L, mhz);
                    if (mhz > 0) ++stats->offsetsPositive;
                    if (mhz < 0) ++stats->offsetsNegative;
                    break;
                }
                case 2:
                    if (s.staged.lockMode || !s.staged.offsetMHz || (changed_domains(Settings{}, s.staged) & D_CURVE)) break;
                    s.exclude(L, pick(30)); ++stats->selective; break;
                case 3: s.memory(L, pick(40) * 25 - 200); ++stats->memory; break;
                case 4: s.power(L, 85 + pick(25)); ++stats->power; break;
                case 5: s.fan_fixed(L, 35 + pick(60)); ++stats->fixedFan; break;
                case 6: s.fan_curve(L, test_curve(1 + pick(6), pick(8))); ++stats->curveFan; break;
                case 7: s.fan_auto(L); ++stats->autoFan; break;
                case 8: case 9: {
                    if (s.staged.offsetMHz || s.applied.offsetMHz || (changed_domains(Settings{}, s.staged) & D_CURVE)) break;
                    const bool hard = pick(3) == 0 && profile.supportsHardPin;
                    // An editor keeps a new anchor above the curve it shows, so
                    // moving one onto a flattened tail is not free; the chains
                    // cover moves, this keeps the anchor.
                    const int at = s.applied.lockMode ? s.applied.lockCi : a;
                    s.lock(L, hard ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN, at, s.stock(at) + 15u * (unsigned)(1 + pick(5)));
                    if (hard) ++stats->hard; else ++stats->flatten;
                    break;
                }
                case 10: if (s.staged.lockMode) { s.lock(L, LOCK_MODE_NONE, -1, 0); ++stats->unlock; } break;
                case 11: {
                    const int slot = 1 + pick(2);
                    if (!client.save(slot)) { s.fail(L, "saving a profile failed"); break; }
                    saved[slot] = s.staged; hasSaved[slot] = true; ++stats->saves;
                    break;
                }
                case 12: {
                    const int slot = 1 + pick(2);
                    if (!hasSaved[slot]) break;
                    s.edit(L, [&](Client& k) { return k.load(slot); }, [&](Settings& x) { x = saved[slot]; });
                    ++stats->loads;
                    break;
                }
                case 13:
                    if (pick(2)) { client.refresh(); ++stats->refreshes; break; }
                    client.reopen(); s.staged = s.applied; ++stats->reopens;
                    s.settled(L);
                    break;
                case 14: if (pick(4) == 0) { s.reset(L); ++stats->resets; } break;
                default:
                    if (profile.supportsXbarV2) { s.xbar(L, pick(5) * 15); ++stats->advanced; }
                    break;
            }
            if (!s.code && client.dirty() && changed_domains(s.applied, s.staged) && pick(2)) {
                s.apply_or_guarded_refusal(L, &stats->guardedRefusals);
                ++stats->applies;
            }
        }
        if (s.code) return s.code;
    }
    return 0;
}

inline bool campaign_covered(const CampaignStats& c) {
    const int seen[] = {c.applies, c.resets, c.loads, c.saves, c.reopens, c.refreshes, c.offsetsPositive,
                        c.offsetsNegative, c.selective, c.flatten, c.hard, c.unlock, c.curveFan, c.fixedFan,
                        c.autoFan, c.memory, c.power, c.advanced};
    int lowest = 1 << 30;
    for (int v : seen) if (v < lowest) lowest = v;
    std::fprintf(stderr, "client sessions: %d sessions, %d applies, %d resets, %d loads, %d saves, %d reopens, %d refreshes; "
                 "offset +%d/-%d selective %d; flatten %d hard %d unlock %d; fan curve %d fixed %d auto %d; "
                 "memory %d power %d advanced %d\n", c.sessions, c.applies, c.resets, c.loads, c.saves, c.reopens,
                 c.refreshes, c.offsetsPositive, c.offsetsNegative, c.selective, c.flatten, c.hard, c.unlock,
                 c.curveFan, c.fixedFan, c.autoFan, c.memory, c.power, c.advanced);
    return lowest >= 3;
}

#undef THEN_APPLY
#undef THEN_TRY
#undef L

}  // namespace client_sessions

#endif  // GREEN_CURVE_TESTS_CLIENT_SESSION_SCENARIOS_H
