// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The driver's own offset adds to every voltage point.  Whatever raises it, an
// Apply, a baseline reset, a Reset or a rollback, raised points come down first,
// and when that cannot be shown to have worked the offset stays (22700-22719).
// Fixed sequences for both services.

#ifndef GREEN_CURVE_TESTS_SIM_OFFSET_RISE_SCENARIOS_H
#define GREEN_CURVE_TESTS_SIM_OFFSET_RISE_SCENARIOS_H

#include "sim_invariants.h"
#include "sim_reference_model.h"

namespace gc_sim {

// Ops: start(host), apply(host, desired, resetBaselineFirst), reset(host),
// kCurveOffsetsNeedBaseline.
template <typename Host, typename Ops>
class OffsetRiseScenarios {
public:
    OffsetRiseScenarios(Host& h, const Ops& o, const DesiredSettings& b) : host(h), ops(o), base(b) {}

    int run() {
        for (const SimGpuProfile& profile : {make_pascal_gp102_profile(1), make_turing_tu102_profile(1),
                                             make_lovelace_ad102_profile(1), make_blackwell_gb205_profile(1)}) {
            for (int next = 0; next < 6; ++next)
                for (const bool resetFirst : {false, true})
                    if (const int rc = raised_points_leave(profile, next, resetFirst)) return rc;
            for (int way = 0; way < 3; ++way)
                if (const int rc = unreadable_curve_keeps_the_offset(profile, way)) return rc;
            for (unsigned int from = 1; from <= 60; ++from)
                if (const int rc = unreadable_curve_in_a_rollback(profile, from)) return rc;
            for (const int before : {0, -90, 45})
                for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED})
                    for (const bool resetFirst : {false, true})
                        if (const int rc = own_points_do_not_rise_with_it(profile, before, scope, resetFirst)) return rc;
            if (const int rc = named_control_rises(profile)) return rc;
            if (const int rc = flat_tail_after_an_offset(profile)) return rc;
            if (const int rc = hidden_conflict(profile)) return rc;
            for (const bool oneStep : {false, true})
                if (const int rc = conflict_is_found_before_writing(profile, oneStep)) return rc;
            for (const int before : {-40, 60})
                for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED})
                    for (int kind = 0; kind < 3; ++kind)
                        if (const int rc = clock_out_of_reach(profile, before, scope, kind)) return rc;
        }
        for (const SimGpuProfile& profile : {make_turing_tu102_profile(1), make_lovelace_ad102_profile(1)})
            if (const int rc = rollback_without_a_clock_limit(profile)) return rc;
        for (const SimGpuProfile& profile : {make_turing_tu102_profile(1), make_lovelace_ad102_profile(1), make_blackwell_gb205_profile(1)})
            if (const int rc = leftover_limit_is_named(profile)) return rc;
        return 0;
    }

private:
    Host& host;
    const Ops& ops;
    DesiredSettings base;

    VirtualGpuDevice& gpu() { return host.world.gpus[0]; }
    bool begin(const SimGpuProfile& profile) {
        host.reset_all();
        host.world.add_gpu(profile, 46, 25);
        gpu().set_workload(180, 90, 60);
        return ops.start(host);
    }
    int fail(int code, const char* what, const ServiceResponse& r) {
        std::fprintf(stderr, "OFFSET RISE [%d] %s on %s\n  answer %u: %s\n", code, what, gpu().profile.name,
                     (unsigned)r.status, r.message);
        host.world.faultScheduler.dump_trace(stderr, 16);
        return code;
    }
    DesiredSettings offset(int mhz, int excluded, gc_u32 scope) const {
        DesiredSettings d = base;
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = mhz;
        d.gpuOffsetExcludeLowCount = excluded;
        d.applicationScope = scope;
        return d;
    }
    // No point above this many MHz, 20 MHz of clock steps allowed.
    bool all_points_under(unsigned int mhz, int first = 0) {
        unsigned int live[VF_NUM_POINTS] = {};
        gpu().capped_curve_khz(live);
        for (int ci = first; ci < gpu().profile.pointCount; ++ci)
            if (gpu().on_curve(ci) && live[ci] > mhz * 1000u + 20000u) {
                std::fprintf(stderr, "  point %d runs at %u MHz, the limit is %u MHz\n", ci, live[ci] / 1000u, mhz);
                return false;
            }
        return true;
    }
    unsigned int stock_mhz(int ci) { return gpu().profile.stockBaseKHz[ci] / 1000u; }
    DesiredSettings points(int first, int count, int aboveStockMHz, gc_u32 scope) {
        DesiredSettings d = base;
        d.applicationScope = scope;
        for (int ci = first; ci < first + count; ++ci) {
            d.hasCurvePoint[ci] = true;
            d.curvePointMHz[ci] = (unsigned int)((int)stock_mhz(ci) + aboveStockMHz);
        }
        return d;
    }
    DesiredSettings flattened(int belowStockMHz, gc_u32 scope) {
        DesiredSettings d = base;
        d.applicationScope = scope;
        d.hasLock = true;
        d.lockMode = LOCK_MODE_FLATTEN;
        d.lockCi = 55;
        d.lockMHz = stock_mhz(55) - (unsigned int)belowStockMHz;
        return d;
    }
    // -90 MHz in the driver's own control and eight points 110 MHz above stock:
    // together 20 MHz above it, and 110 MHz as soon as the offset is gone.
    bool raised_points_under_an_offset(const SimGpuProfile& profile, ServiceResponse& r) {
        if (!begin(profile)) return false;
        r = ops.apply(host, offset(-90, 0, DESIRED_SCOPE_LEGACY), false);
        if (r.status != SERVICE_STATUS_OK) return false;
        r = ops.apply(host, points(40, 8, 110, DESIRED_SCOPE_UPDATE_INCLUDED), false);
        return r.status == SERVICE_STATUS_OK;
    }
    template <typename Call>
    bool watched(ServiceResponse& r, SimViolation& v, Call&& call) {
        VirtualGpuDevice& g = gpu();
        g.reset_overdrive();
        g.monitorOverdrive = true;
        g.safeTransitionCeilingMHz = 0;
        TransientPointCheck check{};
        check.begin(g);
        r = call();
        g.monitorOverdrive = false;
        return check.end(g, nullptr, "offset rise", v);
    }

    int raised_points_leave(const SimGpuProfile& profile, int next, bool resetFirst) {
        ServiceResponse r{};
        if (!raised_points_under_an_offset(profile, r)) return fail(22700, "setup", r);
        DesiredSettings d{};
        switch (next) {
            case 0: d = offset(-20, 10, DESIRED_SCOPE_REPLACE_PROFILE); break;
            case 1: d = offset(-20, 10, DESIRED_SCOPE_LEGACY); break;
            case 2: d = offset(0, 0, DESIRED_SCOPE_REPLACE_PROFILE); break;
            case 3: d = flattened(0, DESIRED_SCOPE_REPLACE_PROFILE); break;
            case 4: d = points(50, 4, 0, DESIRED_SCOPE_REPLACE_PROFILE); break;
            default: d = points(40, 8, 0, DESIRED_SCOPE_REPLACE_PROFILE); break;
        }
        // Only a request without a scope may ask for the baseline reset.
        if (resetFirst) d.applicationScope = DESIRED_SCOPE_LEGACY;
        SimViolation v{};
        const bool calm = watched(r, v, [&] { return ops.apply(host, d, resetFirst); });
        if (!calm) return fail(22701, v.detail, r);
        // Some of these need a clock limit control, which the oldest card lacks.
        if (r.status != SERVICE_STATUS_OK && profile.family != GPU_FAMILY_PASCAL) return fail(22702, "the next settings were refused", r);
        return 0;
    }

    // 0: Reset, 1: a baseline reset, 2: an offset that goes into the VF table.
    int unreadable_curve_keeps_the_offset(const SimGpuProfile& profile, int way) {
        ServiceResponse r{};
        if (!raised_points_under_an_offset(profile, r)) return fail(22700, "setup", r);
        for (const char* api : {"vfGetStatus", "vfGetControl"}) {
            SimViolation v{};
            const bool calm = watched(r, v, [&] {
                // The preparations read the curve, too: every later point is tried.
                ServiceResponse last{};
                for (unsigned int from = 1; from <= 9; from += 2) {
                    host.world.faultScheduler.clear_rules();
                    host.world.faultScheduler.add_api_fault(api, SIM_FAULT_FAIL_BEFORE_MUTATION, from, from + 40u, -1, -1, SIM_FAULT_OP_READ);
                    last = way == 0 ? ops.reset(host)
                        : ops.apply(host, offset(-20, 10, way == 1 ? DESIRED_SCOPE_LEGACY : DESIRED_SCOPE_REPLACE_PROFILE), way == 1);
                }
                host.world.faultScheduler.clear_rules();
                return last;
            });
            if (!calm) return fail(22703, v.detail, r);
            r = ops.reset(host);
            if (r.status != SERVICE_STATUS_OK) return fail(22704, "Reset did not work once the curve could be read again", r);
            if (!raised_points_under_an_offset(profile, r)) return fail(22700, "setup", r);
        }
        return 0;
    }

    // +60 MHz in the driver's control, then settings that raise points; the write
    // fails and the curve cannot be read on the way back.
    int unreadable_curve_in_a_rollback(const SimGpuProfile& profile, unsigned int from) {
        if (!begin(profile)) return 22700;
        ServiceResponse r = ops.apply(host, offset(60, 0, DESIRED_SCOPE_LEGACY), false);
        if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
        DesiredSettings failing = points(40, 8, 95, DESIRED_SCOPE_REPLACE_PROFILE);
        failing.hasPowerLimit = true;
        failing.powerLimitPct = 90;
        SimViolation v{};
        (void)watched(r, v, [&] {
            host.world.faultScheduler.add_api_fault("vfGetStatus", SIM_FAULT_FAIL_BEFORE_MUTATION, from, from + 60u, -1, -1, SIM_FAULT_OP_READ);
            const ServiceResponse answer = ops.apply(host, failing, false);
            host.world.faultScheduler.clear_rules();
            return answer;
        });
        // The refused settings were 95 MHz above stock, the old ones 60 MHz.  Never the
        // sum, not even as the final state, which the check above would accept.
        for (int ci = 40; ci < 48; ++ci) {
            if (gpu().pointPeakKHz[ci] <= gpu().profile.stockBaseKHz[ci] + 95000u + 40000u) continue;
            std::fprintf(stderr, "  read %u failed: point %d ran at %u MHz, stock is %u MHz\n", from, ci,
                         gpu().pointPeakKHz[ci] / 1000u, stock_mhz(ci));
            return fail(22705, "both offsets added up", r);
        }
        return 0;
    }

    // +150 MHz for the card and a curve whose lower half the user keeps at stock: it
    // must not run 150 MHz faster until its own write comes.
    int own_points_do_not_rise_with_it(const SimGpuProfile& profile, int before, gc_u32 scope, bool resetFirst) {
        if (resetFirst && scope != DESIRED_SCOPE_LEGACY) return 0;
        if (!begin(profile)) return 22700;
        ServiceResponse r{};
        if (before) {
            r = ops.apply(host, offset(before, 0, DESIRED_SCOPE_LEGACY), false);
            if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
        }
        DesiredSettings d = points(0, 48, 0, scope);
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 150;
        SimViolation v{};
        const bool calm = watched(r, v, [&] { return ops.apply(host, d, resetFirst); });
        char how[200] = {};
        std::snprintf(how, sizeof(how), "from %+d MHz, scope %u, reset first %d: %s", before, (unsigned)scope, resetFirst ? 1 : 0, calm ? "refused" : v.detail);
        if (!calm) return fail(22712, how, r);
        // The flat floor of newer cards cannot be set point by point; with the offset it
        // ends above the first own point, and such a request is refused.
        if (r.status != SERVICE_STATUS_OK && profile.family == GPU_FAMILY_PASCAL) return fail(22712, how, r);
        return 0;
    }

    // An offset control the request names, with points it sets again in one go.
    int named_control_rises(const SimGpuProfile& profile) {
        if (!begin(profile)) return 22700;
        auto named = [&](DesiredSettings d, int mhz) {
            d.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
            d.hasGpuOffset = true;
            d.gpuOffsetMHz = mhz;
            d.gpuOffsetExcludeLowCount = 0;
            d.authoring.graphicsPrecise = 1;
            d.authoring.graphicsOffsetHz = mhz * 1000000LL;
            d.authoring.graphicsSurface = DESIRED_GRAPHICS_P0;
            return d;
        };
        ServiceResponse r = ops.apply(host, named(base, -90), false);
        if (r.status != SERVICE_STATUS_OK) return 0;  // this card has no such control
        r = ops.apply(host, points(40, 8, 110, DESIRED_SCOPE_UPDATE_INCLUDED), false);
        if (r.status != SERVICE_STATUS_OK) return 0;  // the Linux daemon asks for a Reset first
        SimViolation v{};
        if (!watched(r, v, [&] { return ops.apply(host, named(points(40, 8, 0, DESIRED_SCOPE_UPDATE_INCLUDED), 0), false); }))
            return fail(22706, v.detail, r);
        if (!watched(r, v, [&] { return ops.reset(host); })) return fail(22706, v.detail, r);
        return 0;
    }

    // The check for points above a flat tail judges the curve without the offset
    // that is about to go, not the one that still has it.
    int flat_tail_after_an_offset(const SimGpuProfile& profile) {
        if (!profile.supportsClientLockTable) return 0;  // needs a clock limit control
        for (const int excluded : {0, 5}) {
            if (!begin(profile)) return 22700;
            ServiceResponse r = ops.apply(host, offset(200, excluded, DESIRED_SCOPE_REPLACE_PROFILE), false);
            if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
            DesiredSettings d = flattened(0, DESIRED_SCOPE_REPLACE_PROFILE);
            d.hasGpuOffset = true;
            SimViolation v{};
            const bool calm = watched(r, v, [&] { return ops.apply(host, d, false); });
            if (r.status != SERVICE_STATUS_OK) return fail(22707, "a flat tail was refused because of the outgoing offset", r);
            if (!calm) return fail(22701, v.detail, r);
            if (!all_points_under(d.lockMHz, 55)) return fail(22707, "the tail is not flat", r);
        }
        return 0;
    }

    // -150 MHz bring every lower point under the flat tail; without them the points
    // reach above it.  Refused, or done right, but never reported done when it is not.
    int hidden_conflict(const SimGpuProfile& profile) {
        if (!profile.supportsClientLockTable) return 0;
        if (!begin(profile)) return 22700;
        ServiceResponse r = ops.apply(host, offset(-150, 0, DESIRED_SCOPE_LEGACY), false);
        if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
        DesiredSettings d = flattened(100, DESIRED_SCOPE_REPLACE_PROFILE);
        d.hasGpuOffset = true;
        SimViolation v{};
        const bool calm = watched(r, v, [&] { return ops.apply(host, d, false); });
        if (!calm) return fail(22701, v.detail, r);
        if (r.status != SERVICE_STATUS_OK) return 0;
        if (!all_points_under(d.lockMHz)) return fail(22708, "points above the flat tail were reported as done", r);
        return 0;
    }

    // +60 MHz are taken back, but the tail is 100 MHz below stock: lower points
    // reach above it either way, so nothing may be written for this.  Where the
    // offset is part of the curve, Windows trusts only a curve it has reset itself
    // and must then leave a card that is verifiably at stock.  `oneStep`: too low by
    // less than a clock step, which Windows leaves to the check after the write.
    int conflict_is_found_before_writing(const SimGpuProfile& profile, bool oneStep) {
        if (!begin(profile)) return 22700;
        ServiceResponse r = ops.apply(host, offset(60, 0, DESIRED_SCOPE_LEGACY), false);
        if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
        const int writes = gpu().totalHardwareWrites;
        DesiredSettings d = flattened(100, DESIRED_SCOPE_REPLACE_PROFILE);
        if (oneStep) {
            unsigned int live[VF_NUM_POINTS] = {};
            gpu().capped_curve_khz(live);
            d.lockMHz = live[54] / 1000u - 60u - 9u;
        }
        r = ops.apply(host, d, false);
        if (oneStep && Ops::kCurveOffsetsNeedBaseline && r.status == SERVICE_STATUS_OK) return 0;
        if (r.status == SERVICE_STATUS_OK) return fail(22710, "an impossible flat tail was accepted", r);
        if (gpu().totalHardwareWrites != writes) {
            SimViolation v{};
            if (!Ops::kCurveOffsetsNeedBaseline || (profile.family != GPU_FAMILY_BLACKWELL && !oneStep))
                return fail(22710, "an impossible flat tail was found out by writing it", r);
            if (!ref_verify_reset_to_stock(gpu(), r.snapshot, "impossible flat tail", v)) return fail(22710, v.detail, r);
        }
        if (r.state.unverifiedDomains) return fail(22710, "a refusal without a write leaves settings unconfirmed", r);
        return 0;
    }

    // A clock no permitted offset leads to, as a flat tail, a hard lock or a typed
    // point, while an offset is set.  Taking that offset back moves the curve by less
    // than what is missing, so this is known without trying.  With -40 MHz set, a
    // clock 20 MHz inside the range looks 20 MHz outside and must not be refused for it.
    int clock_out_of_reach(const SimGpuProfile& profile, int before, gc_u32 scope, int kind) {
        for (const bool reachable : {false, true}) {
            if (reachable && before > 0) continue;
            if (!begin(profile)) return 22700;
            // Clocks depend on the temperature: from the live curve, not the table's.
            unsigned int live[VF_NUM_POINTS] = {};
            gpu().capped_curve_khz(live);
            const int ci = 55;  // low enough that 5000 MHz, the highest clock a request may name, is out of reach
            const int above = gpu().profile.scalarGpuMaxMHz + (reachable ? -20 : 300) + (int)(live[ci] / 1000u) - (int)stock_mhz(ci);
            ServiceResponse r = ops.apply(host, offset(before, 0, DESIRED_SCOPE_LEGACY), false);
            if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
            const int writes = gpu().totalHardwareWrites;
            DesiredSettings d = kind == 2 ? points(ci, 1, above, scope) : flattened(-above, scope);
            if (kind == 1) d.lockMode = LOCK_MODE_HARD;
            // Without a word about the offset, only a whole profile replaces it.
            if (reachable || scope == DESIRED_SCOPE_UPDATE_INCLUDED) { d.hasGpuOffset = true; d.gpuOffsetMHz = 0; }
            r = ops.apply(host, d, false);
            if (reachable) {
                if (r.status != SERVICE_STATUS_OK && std::strstr(r.message, "range"))
                    return fail(22716, "a clock within reach was refused because of the offset it replaces", r);
                continue;
            }
            if (r.status == SERVICE_STATUS_OK) return fail(22715, "a clock out of reach was accepted", r);
            if (gpu().totalHardwareWrites == writes) {
                if (r.state.unverifiedDomains) return fail(22715, "a refusal without a write leaves settings unconfirmed", r);
                continue;
            }
            if (!Ops::kCurveOffsetsNeedBaseline) return fail(22715, "a clock out of reach was found out by writing", r);
            SimViolation v{};
            if (!ref_verify_reset_to_stock(gpu(), r.snapshot, "clock out of reach", v)) return fail(22715, v.detail, r);
        }
        return 0;
    }

    // A failed change whose undo fails, too, leaves its clock limit as protection.
    // Nobody asked for it: as long as it stays, the answers call the lock unconfirmed.
    int leftover_limit_is_named(const SimGpuProfile& profile) {
        bool seen = false;
        for (const bool locked : {true, false})
        for (const char* api : {"nvmlDeviceSetClockOffsets(MEM)", "vfSetControl", "nvmlDeviceResetGpuLockedClocks"}) {
            if (!begin(profile)) return 22700;
            // With a flat tail of its own, or with lowered points a memory change may drop.
            ServiceResponse r = ops.apply(host, locked ? flattened(0, DESIRED_SCOPE_REPLACE_PROFILE) : offset(-40, 1, DESIRED_SCOPE_REPLACE_PROFILE), false);
            if (r.status != SERVICE_STATUS_OK) return fail(22700, "setup", r);
            DesiredSettings d = locked ? offset(30, 0, DESIRED_SCOPE_REPLACE_PROFILE) : base;
            d.hasMemOffset = true;
            d.memOffsetMHz = 200;
            host.world.faultScheduler.add_api_fault(api, SIM_FAULT_FAIL_AFTER_MUTATION, 1, 80, -1, -1, SIM_FAULT_OP_WRITE);
            r = ops.apply(host, d, false);
            host.world.faultScheduler.clear_rules();
            if (gpu().pinActive) {
                seen |= !locked;
                if (!(r.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_LOCK)) return fail(22713, "a clock limit stayed and the answer does not name it", r);
            }
            // Something else does not make it go away, so it does not end the doubt.
            DesiredSettings power = base;
            power.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
            power.hasPowerLimit = true;
            power.powerLimitPct = 95;
            r = ops.apply(host, power, false);
            if (gpu().pinActive && !(r.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_LOCK)) return fail(22713, "a clock limit is forgotten after an unrelated change", r);
            r = ops.reset(host);
            if (r.status != SERVICE_STATUS_OK || gpu().pinActive || r.state.unverifiedDomains) return fail(22714, "Reset left the clock limit", r);
        }
        if (!seen && !Ops::kCurveOffsetsNeedBaseline) return fail(22713, "no clock limit stayed, the case tests nothing", ServiceResponse{});
        return 0;
    }

    // A driver without a clock limit control is no reason to leave failed settings
    // on the card.  The card then runs what the service reports.
    int rollback_without_a_clock_limit(SimGpuProfile profile) {
        profile.supportsHardPin = profile.supportsClientLockTable = false;
        for (unsigned int nth = 0; nth <= 6; ++nth) {
            if (!begin(profile)) return 22700;
            ServiceResponse r = ops.apply(host, offset(45, 0, DESIRED_SCOPE_LEGACY), false);
            if (r.status != SERVICE_STATUS_OK) return fail(22711, "an offset failed because there is no clock limit to release", r);
            DesiredSettings failing = offset(105, 0, DESIRED_SCOPE_LEGACY);
            failing.hasMemOffset = true;
            failing.memOffsetMHz = 300;
            failing.hasPowerLimit = true;
            failing.powerLimitPct = 90;
            // 0: the power limit, which is written after the clocks.
            host.world.faultScheduler.add_api_fault(nth ? "" : "nvmlDeviceSetPowerManagementLimit", SIM_FAULT_FAIL_BEFORE_MUTATION,
                                                    nth ? nth : 1u, nth ? nth : 1u, -1, -1, SIM_FAULT_OP_WRITE);
            r = ops.apply(host, failing, false);
            host.world.faultScheduler.clear_rules();
            if (r.status == SERVICE_STATUS_OK) continue;
            const int reported = r.desired.hasGpuOffset ? r.desired.gpuOffsetMHz : 0;
            if (std::abs(ref_effective_gpu_offset_mhz_at(gpu(), 60) - reported) > 17) {
                std::fprintf(stderr, "  write %u failed: the card has %d MHz, reported are %d MHz\n", nth,
                             ref_effective_gpu_offset_mhz_at(gpu(), 60), reported);
                return fail(22709, "failed settings stayed on the card", r);
            }
        }
        return 0;
    }
};

template <typename Host, typename Ops>
int run_offset_rise_scenarios(Host& host, const Ops& ops, const DesiredSettings& base) {
    return OffsetRiseScenarios<Host, Ops>(host, ops, base).run();
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_OFFSET_RISE_SCENARIOS_H
