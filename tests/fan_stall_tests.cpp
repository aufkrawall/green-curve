// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Fan stall policy table (fan_stall_policy.h), cases 12800-12829, and the
// protocol v39 fan fault record with its client notice, 12832-12855.  Executed
// worker fixtures for the Windows runtime and the Linux daemon live with their
// platform tests; this file proves the shared decisions, above all that a
// healthy fan is never judged stalled.
#include "fan_stall_policy.h"
#include "gpu_core.h"
#include "service_protocol.h"
#include "fan_fault_notice_policy.h"
#include "fan_heat_notice_policy.h"

#include <cstdio>
#include <cstring>

namespace fan_stall_table {

static FanStallFanSample spinning(unsigned int rpm = 1200, int measured = 35) {
    FanStallFanSample s = {};
    s.policyKnown = s.policyManual = true;
    s.intentKnown = true;
    s.intentPercent = 40;
    s.rpmKnown = true;
    s.rpm = rpm;
    s.dutyKnown = true;
    s.reportedDuty = measured;
    return s;
}

static FanStallFanSample stopped() { return spinning(0, 0); }

static FanStallCommand manual(int pct = 40) {
    FanStallCommand c = {};
    c.manualCommanded = true;
    c.commandedPercent = pct;
    c.rangeKnown = true;
    c.minPercent = 30;
    return c;
}

// Feeds `sample` every `stepMs` from `startMs` up to and including `endMs` and
// returns the first confirming time, or 0 when none confirmed.
static unsigned long long feed(FanStallTracker* t, unsigned long long deviceKey,
                               unsigned long long commandKey,
                               const FanStallCommand& cmd,
                               const FanStallFanSample& sample,
                               unsigned long long startMs, unsigned long long endMs,
                               unsigned long long stepMs,
                               FanStallReport* last = nullptr) {
    for (unsigned long long now = startMs; now <= endMs; now += stepMs) {
        FanStallFanSample samples[1] = {sample};
        FanStallReport r = fan_stall_observe(t, deviceKey, commandKey, now, &cmd, samples, 1);
        if (last) *last = r;
        if (r.verdict == FAN_STALL_VERDICT_CONFIRMED) return now;
    }
    return 0;
}

static int run() {
    const FanStallCommand cmd = manual();
    // A board without an RPM reading is never judged.
    {
        FanStallTracker t = {};
        FanStallFanSample s = stopped();
        s.rpmKnown = s.dutyKnown = false;
        FanStallReport r = {};
        if (feed(&t, 1, 1, cmd, s, 1000, 120000, 2000, &r) ||
            r.states[0] != FAN_STALL_FAN_NO_EVIDENCE) return 12800;
    }
    // A getter that answers 0 forever proves nothing.
    {
        FanStallTracker t = {};
        FanStallReport r = {};
        if (feed(&t, 1, 1, cmd, stopped(), 1000, 120000, 2000, &r) ||
            r.states[0] != FAN_STALL_FAN_NO_EVIDENCE || t.fans[0].rpmProven) return 12801;
    }
    // Proven tach, then stopped: confirmed once 20 s of readings span the
    // window, not one sample earlier.
    {
        FanStallTracker t = {};
        FanStallReport r = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 4000, 2000, &r);
        if (!t.fans[0].rpmProven ||
            r.states[0] != FAN_STALL_FAN_SPINNING) return 12802;
        // First stopped reading at 6000; 24000 is 18 s in, 26000 is 20 s in.
        if (feed(&t, 1, 1, cmd, stopped(), 6000, 24000, 2000)) return 12803;
        unsigned long long at = feed(&t, 1, 1, cmd, stopped(), 26000, 26000, 2000, &r);
        if (at != 26000 || r.fanIndex != 0 || r.judgedPercent != 40 ||
            r.stalledForMs != 20000 || r.observations != 11) return 12804;
        // Confirmation clears every window: no second request on the next sample.
        if (fan_stall_tracker_has_open_window(&t) ||
            feed(&t, 1, 1, cmd, stopped(), 28000, 28000, 2000)) return 12805;
    }
    // Spin-up after a new Apply: stopped readings for a few seconds, then
    // motion.  The window closes and nothing fires.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 2000, 2000);
        FanStallReport r = {};
        if (feed(&t, 1, 2, cmd, stopped(), 4000, 10000, 2000, &r) ||
            r.reset != FAN_STALL_RESET_NONE) return 12806;
        if (feed(&t, 1, 2, cmd, spinning(), 12000, 12000, 2000, &r) ||
            r.windowClearedMask != 1u || fan_stall_tracker_has_open_window(&t)) return 12807;
    }
    // A zero-RPM curve in its driver-automatic phase: the fan stands still by
    // design and is never judged, however long.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 2000, 2000);
        FanStallCommand zeroRpm = cmd;
        zeroRpm.manualCommanded = false;
        FanStallReport r = {};
        if (feed(&t, 1, 1, zeroRpm, stopped(), 4000, 300000, 2000, &r) ||
            r.states[0] != FAN_STALL_FAN_NOT_JUDGED) return 12808;
    }
    // The driver reports automatic policy (or will not say): not judged.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 2000, 2000);
        FanStallFanSample s = stopped();
        s.policyManual = false;
        if (feed(&t, 1, 1, cmd, s, 4000, 120000, 2000)) return 12809;
        s.policyManual = true;
        s.policyKnown = false;
        if (feed(&t, 1, 1, cmd, s, 122000, 240000, 2000)) return 12810;
    }
    // Duty floors: never below 30%, and never below the advertised minimum.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 2000, 2000);
        FanStallFanSample s = stopped();
        s.intentPercent = 25;
        FanStallCommand unknownRange = manual(25);
        unknownRange.rangeKnown = false;
        unknownRange.minPercent = 0;
        FanStallReport r = {};
        if (feed(&t, 1, 1, unknownRange, s, 4000, 120000, 2000, &r) ||
            r.states[0] != FAN_STALL_FAN_NOT_JUDGED) return 12811;
        FanStallCommand highFloor = manual(40);
        highFloor.minPercent = 45;
        s.intentPercent = 40;
        if (feed(&t, 1, 1, highFloor, s, 122000, 240000, 2000)) return 12812;
        // The driver's intent is what it drives: a 60% command it holds at
        // 20% is judged at 20% and therefore not at all.
        FanStallFanSample lowIntent = stopped();
        lowIntent.intentPercent = 20;
        if (feed(&t, 1, 1, manual(60), lowIntent, 242000, 360000, 2000)) return 12813;
        // Without an intent getter the command is judged.
        FanStallFanSample noIntent = stopped();
        noIntent.intentKnown = false;
        if (feed(&t, 1, 1, manual(60), noIntent, 362000, 400000, 2000, &r) != 382000 ||
            r.judgedPercent != 60) return 12814;
    }
    // Readings more than 12 s apart are not consecutive.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 0, 2000);
        FanStallReport r = {};
        if (feed(&t, 1, 1, cmd, stopped(), 2000, 14000, 6000)) return 12815;
        // 13 s later: the window restarts there.
        feed(&t, 1, 1, cmd, stopped(), 27000, 27000, 2000, &r);
        if (r.windowRestartedMask != 1u || t.fans[0].windowStartMs != 27000) return 12816;
        if (feed(&t, 1, 1, cmd, stopped(), 33000, 45000, 6000) ||
            feed(&t, 1, 1, cmd, stopped(), 47000, 47000, 2000) != 47000) return 12817;
    }
    // A new command clears windows but keeps sensor proof.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 0, 2000);
        if (feed(&t, 1, 1, cmd, stopped(), 2000, 16000, 2000)) return 12818;
        FanStallReport r = {};
        if (feed(&t, 1, 2, cmd, stopped(), 18000, 36000, 2000, &r)) return 12819;
        if (!t.fans[0].rpmProven ||
            feed(&t, 1, 2, cmd, stopped(), 38000, 38000, 2000, &r) != 38000) return 12820;
    }
    // Another GPU drops the proof: its sensors have proven nothing yet.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 0, 2000);
        FanStallReport r = {};
        if (feed(&t, 2, 1, cmd, stopped(), 2000, 120000, 2000, &r) ||
            t.fans[0].rpmProven || r.states[0] != FAN_STALL_FAN_NO_EVIDENCE) return 12821;
    }
    // Multi-fan board: one stopped fan is enough, and it is the one named.
    {
        FanStallTracker t = {};
        FanStallFanSample both[2] = {spinning(), spinning()};
        fan_stall_observe(&t, 1, 1, 0, &cmd, both, 2);
        FanStallFanSample oneStopped[2] = {spinning(), stopped()};
        FanStallReport r = {};
        unsigned long long confirmedAt = 0;
        for (unsigned long long now = 2000; now <= 40000 && !confirmedAt; now += 2000) {
            r = fan_stall_observe(&t, 1, 1, now, &cmd, oneStopped, 2);
            if (r.verdict == FAN_STALL_VERDICT_CONFIRMED) confirmedAt = now;
        }
        if (confirmedAt != 22000 || r.fanIndex != 1 ||
            r.states[0] != FAN_STALL_FAN_SPINNING) return 12822;
        // A fan that disappears from the count closes its window.
        fan_stall_observe(&t, 1, 1, 42000, &cmd, oneStopped, 2);
        r = fan_stall_observe(&t, 1, 1, 44000, &cmd, oneStopped, 1);
        if (r.windowClearedMask != 2u || fan_stall_tracker_has_open_window(&t)) return 12823;
    }
    // Intended duty can stay positive after motion stops. It cannot prove
    // motion, veto zero RPM, or stand in when the RPM channel is missing.
    {
        FanStallTracker t = {};
        FanStallFanSample sample = spinning();
        sample.rpmKnown = false;
        FanStallReport r = {};
        if (feed(&t, 1, 1, cmd, sample, 0, 30000, 2000, &r) ||
            r.states[0] != FAN_STALL_FAN_NO_EVIDENCE || r.proofGainedMask) return 12824;
        FanStallTracker both = {};
        feed(&both, 1, 1, cmd, spinning(), 0, 0, 2000);
        const FanStallFanSample tachZero = spinning(0, 45);
        if (feed(&both, 1, 1, cmd, tachZero, 2000, 22000, 2000, &r) != 22000 ||
            r.verdict != FAN_STALL_VERDICT_CONFIRMED) return 12825;
    }
    // A proven sensor that stops answering mid-window ends the window.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 0, 2000);
        feed(&t, 1, 1, cmd, stopped(), 2000, 14000, 2000);
        FanStallFanSample silent = stopped();
        silent.rpmKnown = silent.dutyKnown = false;
        FanStallReport r = {};
        feed(&t, 1, 1, cmd, silent, 16000, 16000, 2000, &r);
        if (r.windowClearedMask != 1u || r.states[0] != FAN_STALL_FAN_NO_EVIDENCE ||
            feed(&t, 1, 1, cmd, stopped(), 18000, 36000, 2000)) return 12826;
    }
    // A clock that runs backwards restarts the window instead of confirming.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 100000, 100000, 2000);
        feed(&t, 1, 1, cmd, stopped(), 102000, 118000, 2000);
        FanStallReport r = {};
        if (feed(&t, 1, 1, cmd, stopped(), 50000, 50000, 2000, &r) ||
            r.windowRestartedMask != 1u || t.fans[0].windowStartMs != 50000) return 12827;
    }
    // A failed fan read closes windows and still keeps the cadence.
    {
        FanStallTracker t = {};
        feed(&t, 1, 1, cmd, spinning(), 0, 0, 2000);
        feed(&t, 1, 1, cmd, stopped(), 2000, 14000, 2000);
        if (!fan_stall_note_sample_unavailable(&t, 16000) ||
            fan_stall_tracker_has_open_window(&t) || fan_stall_sample_due(&t, 17000) ||
            !t.fans[0].rpmProven) return 12830;
        // Transition lines are rate limited per fan, with a count of the rest.
        FanStallLogLimiter limiter = {};
        unsigned int withheld = 0;
        if (!fan_stall_log_allow(&limiter, 0, 1000, &withheld) || withheld ||
            fan_stall_log_allow(&limiter, 0, 2000, &withheld) ||
            fan_stall_log_allow(&limiter, 0, 30999, &withheld) ||
            !fan_stall_log_allow(&limiter, 1, 2000, &withheld) ||
            !fan_stall_log_allow(&limiter, 0, 31000, &withheld) || withheld != 2) return 12831;
        FanStallReport r = {};
        r.windowStartedMask = 1u;
        char line[192] = {};
        FanStallFanSample s = stopped();
        if (!fan_stall_format_window_event(&r, 0, &s, 40, 0, line, sizeof(line)) ||
            !std::strstr(line, "fan 0 reads stopped under a manual 40% duty") ||
            fan_stall_format_window_event(&r, 1, &s, 40, 0, line, sizeof(line))) return 12831;
    }
    // Sampling cadence.
    {
        FanStallTracker t = {};
        if (!fan_stall_sample_due(&t, 0)) return 12828;
        FanStallFanSample one[1] = {spinning()};
        fan_stall_observe(&t, 1, 1, 10000, &cmd, one, 1);
        if (fan_stall_sample_due(&t, 11999) || !fan_stall_sample_due(&t, 12000) ||
            !fan_stall_sample_due(&t, 9000)) return 12829;
    }
    return 0;
}

} // namespace fan_stall_table

// Protocol v39 fan fault record and the words every client uses for it,
// cases 12832-12849.
namespace fan_fault_record {

static ServiceFanFault stall_record(gc_u8 handback) {
    ServiceFanFault f = {};
    f.kind = SERVICE_FAN_FAULT_STALL;
    f.serial = 1;
    f.fanIndex = 1;
    f.commandedPercent = 45;
    f.stalledForMs = 20400;
    f.handback = handback;
    std::snprintf(f.detail, sizeof(f.detail), "fan 2 did not turn");
    return f;
}

static int run() {
    ServiceFanFault none = {};
    if (!service_fan_fault_wire_valid(&none)) return 12832;
    none.serial = 1;
    if (service_fan_fault_wire_valid(&none)) return 12833;

    const ServiceFanFault good = stall_record(SERVICE_FAN_HANDBACK_DRIVER_AUTO);
    if (!service_fan_fault_wire_valid(&good)) return 12834;
    ServiceFanFault bad = good;
    bad.fanIndex = MAX_GPU_FANS;
    if (service_fan_fault_wire_valid(&bad)) return 12835;
    bad = good; bad.commandedPercent = 101;
    if (service_fan_fault_wire_valid(&bad)) return 12836;
    bad = good; bad.serial = 0;
    if (service_fan_fault_wire_valid(&bad)) return 12837;
    bad = good; bad.handback = SERVICE_FAN_HANDBACK_NONE;
    if (service_fan_fault_wire_valid(&bad)) return 12838;
    bad = good; bad.handback = SERVICE_FAN_HANDBACK_MAX + 1;
    if (service_fan_fault_wire_valid(&bad)) return 12839;
    bad = good; bad.kind = SERVICE_FAN_FAULT_KIND_MAX + 1;
    if (service_fan_fault_wire_valid(&bad)) return 12840;
    bad = good; bad.reserved[2] = 1;
    if (service_fan_fault_wire_valid(&bad)) return 12841;
    bad = good; std::memset(bad.detail, 'x', sizeof(bad.detail));
    if (service_fan_fault_wire_valid(&bad)) return 12842;
    // Only a stall names a fan, a duty and a duration.
    bad = good; bad.kind = SERVICE_FAN_FAULT_REPEATED_FAILURES;
    if (service_fan_fault_wire_valid(&bad)) return 12843;

    // Both trust paths: the strict envelope check refuses a malformed record,
    // the canonicalizer voids it, and a stateless refusal may not carry one.
    ServiceStateEnvelope envelope = {};
    envelope.serviceInstanceId = 11;
    envelope.stateRevision = 4;
    envelope.gpuGeneration = 1;
    ServiceSnapshot snapshot = {};
    DesiredSettings desired = {};
    ControlState controls = {};
    snapshot.fanFault = good;
    if (!validate_service_state_envelope_for_ipc(&envelope, &snapshot, &desired, &controls))
        return 12844;
    snapshot.fanFault.fanIndex = MAX_GPU_FANS;
    if (validate_service_state_envelope_for_ipc(&envelope, &snapshot, &desired, &controls))
        return 12845;
    validate_service_snapshot_for_ipc(&snapshot);
    if (snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE || snapshot.fanFault.detail[0])
        return 12846;
    ServiceSnapshot empty = {};
    empty.fanFault.detail[3] = 'x';
    if (service_snapshot_is_zero(empty)) return 12847;

    // Words: the fan is named from 1, with its duty, outcome and action.
    char status[256] = {}, title[64] = {}, body[256] = {};
    if (!gc_fan_fault_compose(&good, status, sizeof(status), title, sizeof(title),
            body, sizeof(body)) ||
        !std::strstr(status, "Fan 2 stopped turning at 45%") ||
        !std::strstr(status, "the driver controls the fan again") ||
        !std::strstr(status, "Check the fan.") ||
        std::strcmp(title, "GPU fan stopped turning") != 0 ||
        !std::strstr(body, "for 20 s at 45%")) return 12848;
    const ServiceFanFault unconfirmed = stall_record(SERVICE_FAN_HANDBACK_FAILED);
    if (!gc_fan_fault_compose(&unconfirmed, status, sizeof(status), title, sizeof(title),
            body, sizeof(body)) || !std::strstr(status, "Check GPU cooling now.")) return 12849;
    const ServiceFanFault forced = stall_record(SERVICE_FAN_HANDBACK_EMERGENCY_MAX);
    if (!gc_fan_fault_compose(&forced, status, sizeof(status), title, sizeof(title),
            body, sizeof(body)) || !std::strstr(status, "forced to 100%")) return 12850;
    ServiceFanFault repeated = {};
    repeated.kind = SERVICE_FAN_FAULT_REPEATED_FAILURES;
    repeated.serial = 3;
    repeated.handback = SERVICE_FAN_HANDBACK_DRIVER_AUTO;
    std::snprintf(repeated.detail, sizeof(repeated.detail), "Fan curve runtime apply failed");
    if (!gc_fan_fault_compose(&repeated, status, sizeof(status), title, sizeof(title),
            body, sizeof(body)) ||
        !std::strstr(status, "repeated fan errors") ||
        !std::strstr(body, "Fan curve runtime apply failed")) return 12851;
    ServiceFanFault zero = {};
    if (gc_fan_fault_compose(&zero, status, sizeof(status), title, sizeof(title),
            body, sizeof(body)) || status[0] || title[0] || body[0]) return 12852;

    // Each fault is announced once; a cleared record re-arms the observer.
    GcFanFaultObserver observer = {};
    if (!gc_fan_fault_observe(&observer, &good) ||
        gc_fan_fault_observe(&observer, &good)) return 12853;
    ServiceFanFault next = good;
    next.serial = 2;
    if (!gc_fan_fault_observe(&observer, &next)) return 12854;
    if (gc_fan_fault_observe(&observer, &zero) || !gc_fan_fault_observe(&observer, &next))
        return 12855;
    return 0;
}

} // namespace fan_fault_record

namespace fan_heat_notice {

static int run() {
    ServiceSnapshot s = {};
    s.gpuTemperatureValid = 1;
    s.gpuTemperatureC = 95;
    s.fanCount = 2;
    s.fanMaxPct = 100;
    // No driver reading of the target: that must not look like a fan at 0%.
    s.activeFanFixedPercent = 40;
    fan_curve_set_default(&s.activeFanCurve);
    // Only a user's own setting is worth a word, and only with room left.
    s.activeFanMode = FAN_MODE_AUTO;
    if (gc_fan_heat_active(false, gc_fan_heat_input(s))) return 22200;
    s.activeFanMode = FAN_MODE_FIXED;
    if (!gc_fan_heat_active(false, gc_fan_heat_input(s)) || gc_fan_heat_limited_percent(gc_fan_heat_input(s)) != 40) return 22201;
    s.activeFanFixedPercent = 100;
    if (gc_fan_heat_active(true, gc_fan_heat_input(s))) return 22202;
    // The range the driver gives bounds what a setting can ask for.
    s.activeFanFixedPercent = 0;
    s.fanMinPct = 30;
    if (gc_fan_heat_limited_percent(gc_fan_heat_input(s)) != 30) return 22213;
    s.fanMaxPct = 80;
    s.activeFanFixedPercent = 90;
    if (gc_fan_heat_active(false, gc_fan_heat_input(s))) return 22213;
    s.fanMaxPct = 100;
    // A curve counts with what it asks for at this temperature.
    s.activeFanMode = FAN_MODE_CURVE;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        s.activeFanCurve.points[i].enabled = i < 2;
        s.activeFanCurve.points[i].temperatureC = i ? 95 : 40;
        s.activeFanCurve.points[i].fanPercent = i ? 100 : 30;
    }
    if (gc_fan_heat_active(false, gc_fan_heat_input(s))) return 22214;
    s.activeFanCurve.points[1].fanPercent = 60;
    if (!gc_fan_heat_active(false, gc_fan_heat_input(s)) || gc_fan_heat_limited_percent(gc_fan_heat_input(s)) != 60) return 22214;
    s.activeFanMode = FAN_MODE_FIXED;
    s.activeFanFixedPercent = 40;
    s.fanFault.kind = SERVICE_FAN_FAULT_STALL;
    if (gc_fan_heat_active(true, gc_fan_heat_input(s))) return 22203;
    s.fanFault = ServiceFanFault{};
    // Edges and hysteresis; a lost reading neither starts nor ends an episode.
    GcFanHeatObserver seen = {};
    const struct { bool valid; int c; bool fresh, active; } steps[] = {
        {false, 0, false, false}, {true, GC_FAN_HEAT_WARN_C - 1, false, false}, {true, GC_FAN_HEAT_WARN_C, true, true},
        {false, 0, false, true}, {true, GC_FAN_HEAT_CLEAR_C, false, true}, {true, GC_FAN_HEAT_WARN_C, false, true},
        {true, GC_FAN_HEAT_CLEAR_C - 1, false, false}, {true, GC_FAN_HEAT_WARN_C, true, true}};
    for (const auto& step : steps) {
        s.gpuTemperatureValid = step.valid;
        s.gpuTemperatureC = step.c;
        if (gc_fan_heat_observe(&seen, gc_fan_heat_input(s)) != step.fresh || seen.active != step.active) return 22204;
    }
    // The other card of a pair starts its own episode.
    s.adapterCount = 2;
    s.selectedAdapterIndex = 1;
    s.adapters[1].valid = true;
    s.adapters[1].pciBus = 7;
    if (!gc_fan_heat_observe(&seen, gc_fan_heat_input(s)) || gc_fan_heat_observe(&seen, gc_fan_heat_input(s))) return 22215;
    char status[256] = {}, title[64] = {}, body[256] = {};
    gc_fan_heat_compose(gc_fan_heat_input(s), status, sizeof(status), title, sizeof(title), body, sizeof(body));
    if (!std::strstr(status, "90 C") || !std::strstr(status, "40%") || !std::strstr(body, "40%")) return 22205;
    return 0;
}

} // namespace fan_heat_notice

int run_fan_stall_tests() {
    int result = fan_stall_table::run();
    if (!result) result = fan_fault_record::run();
    if (!result) result = fan_heat_notice::run();
    if (result) std::fprintf(stderr, "regression assertion failed: %d\n", result);
    return result;
}
