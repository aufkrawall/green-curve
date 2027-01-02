// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// client_recovery_scenarios.h -- what happens in an editor after something went
// wrong, for the Windows window and the Linux TUI alike: a draft whose Apply
// failed, and generated sequences of failures, fan choices, suspends and
// changes by a second editor.  What must be on the GPU is written down from
// what the user saw before the click; the service is never asked.

#ifndef GREEN_CURVE_TESTS_CLIENT_RECOVERY_SCENARIOS_H
#define GREEN_CURVE_TESTS_CLIENT_RECOVERY_SCENARIOS_H

#include "client_session_scenarios.h"

#include <functional>

namespace client_recovery {

using client_model::Settings;

// What a record shown to the user means.
inline Settings settings_of(const DesiredSettings& d) {
    Settings s;
    if (d.hasGpuOffset) { s.offsetMHz = d.gpuOffsetMHz; s.excludeLow = d.gpuOffsetMHz ? d.gpuOffsetExcludeLowCount : 0; }
    if (d.hasLock && d.lockMode != LOCK_MODE_NONE) { s.lockMode = (int)d.lockMode; s.lockCi = d.lockCi; s.lockMHz = d.lockMHz; }
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
        if (d.hasCurvePoint[ci] && !d.curvePointFromGpuOffset[ci] && (s.lockMode == LOCK_MODE_NONE || ci < s.lockCi)) {
            s.point[ci] = true;
            s.pointMHz[ci] = d.curvePointMHz[ci];
        }
    if (d.hasMemOffset) s.memoryMHz = d.memOffsetMHz;
    if (d.hasPowerLimit) s.powerPct = d.powerLimitPct;
    if (d.hasFan) { s.fanMode = (int)d.fanMode; s.fanPct = d.fanPercent; s.fanCurve = d.fanCurve; }
    if (d.hasXbarOffsetKhz) s.xbarMHz = d.xbarOffsetKhz / 1000;
    if (d.hasSysClkOffsetKhz) s.sysMHz = d.sysClkOffsetKhz / 1000;
    if (d.hasVideoClkOffsetKhz) s.videoMHz = d.videoClkOffsetKhz / 1000;
    return s;
}

#define RECOVERY_CHECK(condition, what) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "client recovery line %d, %s: %s\n  editor status: %s\n", __LINE__, label, what, e.status()); \
            return __LINE__; \
        } \
    } while (0)

// The same editor goes on after its Apply failed.  The failed value stays on
// the screen as a staged edit: it is retried only where the user can see it,
// and never again once it was discarded.
template <class Client, class Open, class Offline>
int failed_draft_stays_visible(Client& e, Client& other, const gc_sim::SimGpuProfile& profile, Open open, Offline offline) {
    enum Kind { WRITE_REFUSED, ROLLBACK_REFUSED, FOREIGN_CHANGE, NO_SERVICE, KINDS };
    enum Next { RETRY, CORRECT, UNRELATED, DISCARD, NEXTS };
    static const char* const kinds[] = {"refused write", "refused write and rollback", "foreign change", "no connection"};
    static const char* const nexts[] = {"retry", "correct", "unrelated edit", "discard"};
    for (int kind = 0; kind < KINDS; ++kind)
    for (int next = 0; next < NEXTS; ++next) {
        char label[96], why[256] = {};
        std::snprintf(label, sizeof(label), "%s, then %s", kinds[kind], nexts[next]);
        if (!open(profile, 46)) return __LINE__;
        e.hold_temperature(46);
        RECOVERY_CHECK(e.set_offset(30) && e.set_power(96) && e.apply().applied, "setup");
        if (kind == FOREIGN_CHANGE) other.reopen();
        RECOVERY_CHECK(e.set_memory(450), "edit");
        if (kind == WRITE_REFUSED) e.refuse_memory(1);
        if (kind == ROLLBACK_REFUSED) e.refuse_memory(0);
        if (kind == FOREIGN_CHANGE) RECOVERY_CHECK(other.set_power(91) && other.apply().applied, "the other editor");
        if (kind == NO_SERVICE) offline(true);
        const int writes = e.gpu().totalHardwareWrites;
        const auto failed = e.apply();
        if (kind == NO_SERVICE) offline(false);
        e.accept_memory();
        RECOVERY_CHECK(!failed.applied, "a failed Apply was reported as applied");
        if (kind == FOREIGN_CHANGE || kind == NO_SERVICE)
            RECOVERY_CHECK(e.gpu().totalHardwareWrites == writes, "an Apply that was not accepted wrote something");
        for (int look = 0; look < 2; ++look) {
            RECOVERY_CHECK(e.dirty() && e.shown().hasMemOffset && e.shown().memOffsetMHz == 450, "the failed value is not shown as staged");
            RECOVERY_CHECK(!(e.accepted().hasMemOffset && e.accepted().memOffsetMHz == 450), "the failed value is shown as applied");
            e.refresh();
        }
        RECOVERY_CHECK(e.gpu().scalarMemOffsetP0EffMHz != 900, "a refresh retried the failed value");
        if (next == CORRECT) RECOVERY_CHECK(e.set_memory(200), "correction");
        if (next == DISCARD) {
            e.discard();
            RECOVERY_CHECK(!e.dirty() && e.shown().memOffsetMHz != 450, "the discarded value is still staged");
        }
        if (next == UNRELATED || next == DISCARD) RECOVERY_CHECK(e.set_power(88), "unrelated edit");
        const DesiredSettings shown = e.shown();
        RECOVERY_CHECK(shown.memOffsetMHz == (next == CORRECT ? 200 : next == DISCARD ? shown.memOffsetMHz : 450), "the draft changed by itself");
        const int unrepaired = e.gpu().totalHardwareWrites;
        auto again = e.apply();
        if (kind == ROLLBACK_REFUSED && next == DISCARD && e.recovery_needs_all_settings()) {
            // Nobody knows the memory offset, and this Apply does not set it.
            RECOVERY_CHECK(!again.applied && e.gpu().totalHardwareWrites == unrepaired && std::strstr(e.status(), "Reset"),
                           "an unknown memory offset was built on, or the way out is not named");
            RECOVERY_CHECK(e.reset().applied && e.set_power(88), "Reset");
            again = e.apply();
        }
        RECOVERY_CHECK(again.applied, "the next Apply failed");
        // Exactly what was on the screen, on every setting.
        RECOVERY_CHECK(client_model::gpu_matches(e.gpu(), settings_of(shown), why, sizeof(why)), why);
        if (next == DISCARD) RECOVERY_CHECK(e.gpu().scalarMemOffsetP0EffMHz != 900 && e.last_request().memOffsetMHz != 450,
                                            "a discarded value was applied");
        e.refresh();
        RECOVERY_CHECK(!e.dirty() && !e.unverified(), "something is still open");
    }
    return 0;
}

// What the sequences below need to know about the machine and the service.
struct Machine {
    std::function<void(int wakeC)> suspend;
    std::function<void(bool)> refuseFanHandback;
    std::function<bool()> held;         // the service says a fan is held
    std::function<gc_u32()> failure;    // serial of the current failure, 0 without one
};

// The settings an editor was told are active, and whether a fan failed since.
template <class Client>
std::string known_state(Client& e, const Machine& m) {
    const Settings s = settings_of(e.accepted());
    char text[160];
    std::snprintf(text, sizeof(text), "%d/%d %d/%d/%u m%d p%d f%d/%d u%x s%u", s.offsetMHz, s.excludeLow, s.lockMode, s.lockCi, s.lockMHz,
                  s.memoryMHz, s.powerPct, s.fanMode, s.fanMode == FAN_MODE_FIXED ? s.fanPct : 0, (unsigned)e.unverified(), (unsigned)m.failure());
    return text;
}

struct RecoveryStats { int failures = 0, held = 0, stale = 0, suspends = 0, applied = 0, chosen = 0, refusedChoices = 0; };

// Two editors, one GPU, and everything that can go wrong in any order.
template <class Client, class Open>
int run_recovery_sequences(Client& a, Client& b, const gc_sim::SimGpuProfile* profiles, int profileCount, uint32_t seed,
                           int sequences, int steps, Open open, const Machine& m, RecoveryStats* stats) {
    enum { EDIT_POWER, EDIT_MEMORY, EDIT_OFFSET, EDIT_LOCK, EDIT_UNLOCK, CHOOSE_FAN, CHOOSE_AUTO, APPLY, FAILING_APPLY, REFRESH,
           SUSPEND_COLD, SUSPEND_SAME, RESET };
    static const int mix[] = {EDIT_POWER, EDIT_POWER, EDIT_MEMORY, EDIT_MEMORY, EDIT_OFFSET, EDIT_LOCK, EDIT_UNLOCK, CHOOSE_FAN,
        CHOOSE_FAN, CHOOSE_AUTO, APPLY, APPLY, APPLY, APPLY, APPLY, APPLY, FAILING_APPLY, FAILING_APPLY, REFRESH, REFRESH,
        SUSPEND_COLD, SUSPEND_SAME, RESET};
    // While a fan is held, mostly what decides about it.
    static const int heldMix[] = {EDIT_POWER, EDIT_MEMORY, CHOOSE_FAN, CHOOSE_FAN, CHOOSE_FAN, CHOOSE_FAN, CHOOSE_AUTO, APPLY, APPLY,
        APPLY, APPLY, APPLY, FAILING_APPLY, REFRESH, SUSPEND_SAME};
    for (int q = 0; q < sequences; ++q) {
        uint32_t x = seed * 2654435761u + (uint32_t)q * 40503u + 1u;
        const auto next = [&](uint32_t n) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return (x >> 8) % n; };
        Client* clients[2] = {&a, &b};
        const gc_sim::SimGpuProfile& profile = profiles[q % profileCount];
        if (!open(profile, 52)) return __LINE__;
        (void)b.open();  // a new user: nothing remembered from another GPU
        a.hold_temperature(52);
        const unsigned last = profile.fanCount - 1u;
        gc_u32 answered[2] = {0, 0};       // the failure this editor's fan choice answers; 0: none
        // A manual fan runs from the start, or there is nothing to hand back.
        if (!a.set_fan_fixed(45) || !a.apply().applied) return __LINE__;
        b.refresh();
        std::string seen[2], current;      // the state each editor was last told, and the one there is
        a.refresh(); b.refresh();
        seen[0] = known_state(a, m);
        current = seen[1] = known_state(b, m);
        std::string trace;
        int lastWho = 0;
        for (int step = 0; step < steps; ++step) {
            // Whoever saw the failure mostly goes on; that is when choices matter.
            const int who = m.held() && next(4) ? lastWho : (int)next(2);
            lastWho = who;
            const int op = m.held() ? heldMix[next(sizeof(heldMix) / sizeof(heldMix[0]))] : mix[next(sizeof(mix) / sizeof(mix[0]))];
            Client& e = *clients[who];
            char label[64], why[256] = {};
            std::snprintf(label, sizeof(label), "seed %u sequence %d step %d op %d editor %d", seed, q, step, op, who);
            trace += std::to_string(op) + (who ? "b " : "a ");
            const auto fail = [&](int line, const char* what) {
                std::fprintf(stderr, "client recovery line %d, %s on %s: %s\n  editor status: %s\n  operations: %s\n", line, label,
                             profile.name, what, e.status(), trace.c_str());
                return line;
            };
            const auto told = [&] { seen[who] = current = known_state(e, m); };
            const bool stale = seen[who] != current;
            const bool heldBefore = m.held();
            const gc_u32 failureBefore = m.failure();
            const auto emergency = [&] {
                const gc_sim::VirtualFanState& f = e.gpu().fans[last];
                return f.policy == NVML_FAN_POLICY_MANUAL && f.targetDutyPct == 100u;
            };
            bool holdMayEnd = false;
            bool ok = true;
            client_sessions::Session<Client> anchors(e, "anchor");
            switch (op) {
                case EDIT_POWER: ok = e.set_power(88 + (int)next(14)); break;
                case EDIT_MEMORY: ok = e.set_memory(50 + 25 * (int)next(12)); break;
                case EDIT_OFFSET: ok = e.set_lock(LOCK_MODE_NONE, -1, 0) && e.set_offset(15 * (int)next(5)); break;
                case EDIT_LOCK: {
                    const int ci = anchors.anchor(43, 100);
                    ok = e.set_offset(0) && e.set_lock(LOCK_MODE_FLATTEN, ci, anchors.stock(ci) + 45u);
                    break;
                }
                case EDIT_UNLOCK: ok = e.set_lock(LOCK_MODE_NONE, -1, 0); break;
                case CHOOSE_FAN: ok = e.set_fan_fixed(40 + (int)next(30)); answered[who] = failureBefore; break;
                case CHOOSE_AUTO: ok = e.set_fan_auto(); answered[who] = failureBefore; break;
                case REFRESH: e.refresh(); told(); break;
                case SUSPEND_COLD: case SUSPEND_SAME: {
                    a.release_temperature();
                    const int wake = op == SUSPEND_COLD ? 30 : 52;
                    m.suspend(wake);
                    a.hold_temperature(wake);
                    ++stats->suspends;
                    holdMayEnd = true;
                    // It may or may not have changed what the service vouches for.
                    a.refresh(); b.refresh();
                    seen[0] = known_state(a, m);
                    current = seen[1] = known_state(b, m);
                    break;
                }
                case RESET: {
                    m.refuseFanHandback(false);
                    if (!e.reset().applied) return fail(__LINE__, "Reset");
                    if (!client_model::gpu_matches(e.gpu(), Settings{}, why, sizeof(why))) return fail(__LINE__, why);
                    holdMayEnd = true;
                    told();
                    answered[0] = answered[1] = 0;
                    break;
                }
                case FAILING_APPLY: {
                    // Memory cannot be written, nor may the driver take the fan back.
                    if (!e.set_memory(450 + (int)next(20))) { ok = false; break; }
                    m.refuseFanHandback(true);
                    e.refuse_memory(0);
                    const int writes = e.gpu().totalHardwareWrites;
                    const auto o = e.apply();
                    e.accept_memory();
                    if (o.applied) return fail(__LINE__, "an Apply whose memory write failed was reported as applied");
                    if (stale && e.gpu().totalHardwareWrites != writes) return fail(__LINE__, "a draft built on old settings was written");
                    m.refuseFanHandback(false);
                    if (e.gpu().totalHardwareWrites != writes) ++stats->failures;
                    e.refresh();
                    told();
                    // (The other editor may have put the very same value on the GPU.)
                    if (e.shown().memOffsetMHz < 450 || (!e.dirty() && e.gpu().scalarMemOffsetP0EffMHz != e.shown().memOffsetMHz * 2)) {
                        std::snprintf(why, sizeof(why), "the failed value is no longer staged: dirty %d, shown %d, applied %d, GPU %d, sent %d", e.dirty() ? 1 : 0,
                                      e.shown().memOffsetMHz, e.accepted().hasMemOffset ? e.accepted().memOffsetMHz : 0,
                                      e.gpu().scalarMemOffsetP0EffMHz, o.sent ? 1 : 0);
                        return fail(__LINE__, why);
                    }
                    if (heldBefore && !m.held()) holdMayEnd = false;
                    break;
                }
                default: {
                    if (!e.dirty()) break;
                    const DesiredSettings shown = e.shown();
                    const bool manualFan = shown.hasFan && shown.fanMode != FAN_MODE_AUTO;
                    const int writes = e.gpu().totalHardwareWrites;
                    const auto o = e.apply();
                    if (stale) {
                        ++stats->stale;
                        if (o.applied || e.gpu().totalHardwareWrites != writes) return fail(__LINE__, "a draft built on old settings was written");
                        told();
                        break;
                    }
                    told();
                    // Only a choice made for this very failure ends the hold.
                    const bool answers = answered[who] == failureBefore && failureBefore != 0;
                    if (heldBefore && answers) holdMayEnd = true;
                    if (heldBefore && !answers) ++stats->refusedChoices;
                    if (!o.applied) break;  // refused or infeasible; the checks below still hold
                    ++stats->applied;
                    if (heldBefore && answers && manualFan) ++stats->chosen;
                    // Written is what was shown, setting by setting.
                    Settings want = settings_of(shown);
                    if (m.held()) {
                        // Only the fan the driver refused is held, checked below.  The
                        // others are the driver's again; this Apply wrote none of them.
                        for (unsigned f = 0; f < profile.fanCount; ++f) {
                            const gc_sim::VirtualFanState& fan = e.gpu().fans[f];
                            if (fan.policy == NVML_FAN_POLICY_MANUAL && fan.targetDutyPct != 100u)
                                return fail(__LINE__, "a fan runs neither for the driver nor at the emergency duty");
                        }
                        want.fanMode = client_model::kFanNotCompared;
                    }
                    if (!e.unverified() && want.fanMode != FAN_MODE_CURVE && !client_model::gpu_matches(e.gpu(), want, why, sizeof(why)))
                        return fail(__LINE__, why);
                    answered[who] = 0;
                    break;
                }
            }
            if (!ok) return fail(__LINE__, "the editor did not take the edit");
            if (m.failure() != failureBefore) answered[0] = answered[1] = 0;
            if (heldBefore && !holdMayEnd && !m.held()) return fail(__LINE__, "the fan hold ended without a choice for this failure");
            if (m.held()) {
                ++stats->held;
                if (!emergency()) return fail(__LINE__, (std::snprintf(why, sizeof(why), "a held fan is not at its emergency duty: policy %d duty %u", (int)e.gpu().fans[last].policy, e.gpu().fans[last].targetDutyPct), why));
            }
            // An editor without edits shows what the GPU runs.
            if (!e.dirty() && seen[who] == current) {
                const Settings seen = settings_of(e.shown());
                if (!(e.unverified() & SERVICE_MUTATION_DOMAIN_POWER) &&
                    e.gpu().powerLimitMw != e.gpu().profile.powerDefaultMw / 100u * (unsigned)seen.powerPct &&
                    std::abs((long long)e.gpu().powerLimitMw - (long long)e.gpu().profile.powerDefaultMw * seen.powerPct / 100) > 1)
                    return fail(__LINE__, "the editor shows a power limit the GPU does not have");
                if (!(e.unverified() & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) && e.gpu().profile.modernClockOffsetsApi &&
                    e.gpu().scalarMemOffsetP0EffMHz != seen.memoryMHz * 2)
                    return fail(__LINE__, "the editor shows a memory offset the GPU does not have");
            }
        }
        a.release_temperature();
    }
    return 0;
}

inline bool recovery_covered(const RecoveryStats& s) {
    std::fprintf(stderr, "client recovery sequences: %d failures, %d steps with a held fan, %d outdated drafts, %d suspends, %d applies,"
                 " %d fan choices, %d Applies that did not answer the failure\n",
                 s.failures, s.held, s.stale, s.suspends, s.applied, s.chosen, s.refusedChoices);
    return s.failures && s.held && s.stale && s.suspends && s.applied && s.chosen && s.refusedChoices;
}

#undef RECOVERY_CHECK

}  // namespace client_recovery

#endif  // GREEN_CURVE_TESTS_CLIENT_RECOVERY_SCENARIOS_H
