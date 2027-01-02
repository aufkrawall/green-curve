// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Changing from one set of settings to another: what the new one leaves out must
// leave the GPU, and no voltage point may run above both on the way.  Found by
// the two-GPU campaign (wide_sim_fuzz.h); fixed sequences for both services.

#ifndef GREEN_CURVE_TESTS_SIM_LEFT_OUT_SCENARIOS_H
#define GREEN_CURVE_TESTS_SIM_LEFT_OUT_SCENARIOS_H

#include "sim_invariants.h"
#include "sim_reference_model.h"

namespace gc_sim {

// Ops: start(host), apply(host, desired), reset(host).
template <typename Host, typename Ops>
class LeftOutScenarios {
public:
    LeftOutScenarios(Host& h, const Ops& o, const DesiredSettings& b, int c) : host(h), ops(o), base(b), code(c) {}

    // `half`: 0 runs the older two generations, 1 the newer two, -1 all.
    int run(int half) {
        int index = -1;
        for (const SimGpuProfile& profile : {make_pascal_gp102_profile(1), make_turing_tu102_profile(1), make_lovelace_ad102_profile(1),
                                             make_blackwell_gb205_profile(1)}) {
            if (++index, half >= 0 && index / 2 != half) continue;
            for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE})
                for (const int oldOffset : {-45, 24})
                    for (const int newOffset : {-20, 0, 15})
                        for (const int excluded : {0, 10})
                            if (const int rc = own_points_left_out(profile, scope, oldOffset, newOffset, excluded)) return rc;
            for (const int excluded : {0, 1, 20})
                if (const int rc = lock_replaces_points(profile, excluded)) return rc;
            if (const int rc = raised_points_under_negative_offset(profile)) return rc;
            if (const int rc = points_replace_negative_offset(profile)) return rc;
            for (const SimFaultKind kind : {SIM_FAULT_FAIL_BEFORE_MUTATION, SIM_FAULT_FAIL_AFTER_MUTATION})
                for (unsigned int from = 1; from <= 6; ++from)
                    for (const unsigned int count : {1u, 2u, 3u})
                        for (const char* api : {"", "vfSetControl"})
                            if (const int rc = failed_change(profile, api, kind, from, count)) return rc;
            if (const int rc = own_points_hide_the_old_offset(profile)) return rc;
            if (const int rc = offset_after_hard_lock(profile)) return rc;
            if (const int rc = offset_changes_place(profile)) return rc;
            for (unsigned int nth = 1; nth <= 3; ++nth)
                for (const unsigned int count : {2u, 40u})
                    if (const int rc = lost_write_is_noticed(profile, nth, count)) return rc;
            for (const bool points : {false, true})
                for (const unsigned int count : {2u, 5u, 40u})
                    for (const SimFaultKind kind : {SIM_FAULT_FAIL_BEFORE_MUTATION, SIM_FAULT_SILENT_NOOP})
                        if (const int rc = lost_flat_tail_release_is_noticed(profile, points, count, kind)) return rc;
            for (const int next : {-20, 0, 30})
                for (const int excluded : {0, 20})
                    for (const bool exact : {false, true})
                        for (const gc_u32 scope : {(gc_u32)DESIRED_SCOPE_LEGACY, (gc_u32)DESIRED_SCOPE_REPLACE_PROFILE, (gc_u32)DESIRED_SCOPE_UPDATE_INCLUDED})
                            if (!exact || scope != DESIRED_SCOPE_LEGACY)  // exact values need a scope
                                if (const int rc = left_out_points_stay_calm(profile, scope, next, excluded, exact)) return rc;
            for (const int next : {-22, -9})  // not above the tail
                if (const int rc = rounding_driver_is_no_failure(profile, next)) return rc;
            if (const int rc = points_end_the_flat_tail(profile)) return rc;
            for (unsigned int nth = 1; nth <= 5; ++nth)
                if (const int rc = lost_offset_is_noticed(profile, nth)) return rc;
            for (unsigned int nth = 1; nth <= 3; ++nth)
                for (const bool memoryFirst : {false, true})
                    if (const int rc = offset_after_failed_reset(profile, nth, memoryFirst)) return rc;
            for (const int mhz : {-22, 45})
                for (const int excluded : {3, 10, 20})
                    for (const bool locked : {false, true})
                        for (const int points : {8, 30})
                            if (const int rc = selective_offset_is_shown_whole(profile, mhz, excluded, locked, points)) return rc;
            if (const int rc = fixed_points_are_not_missing(profile)) return rc;
        }
        return 0;
    }

private:
    Host& host;
    const Ops& ops;
    DesiredSettings base;
    int code;

    bool begin(const SimGpuProfile& profile) {
        host.reset_all();
        host.world.add_gpu(profile, 46, 25);
        host.world.gpus[0].set_workload(180, 90, 60);
        return ops.start(host);
    }
    int fail(int offset, const char* what, const ServiceResponse& r) {
        std::fprintf(stderr, "LEFT OUT [%d] %s on %s\n  answer %u: %s\n", code + offset, what, host.world.gpus[0].profile.name,
                     (unsigned)r.status, r.message);
        host.world.faultScheduler.dump_trace(stderr, 12);
        return code + offset;
    }
    DesiredSettings offset(int mhz, int excluded, gc_u32 scope) const {
        DesiredSettings d = base;
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = mhz;
        d.gpuOffsetExcludeLowCount = excluded;
        d.applicationScope = scope;
        return d;
    }
    // Some points of the user's own, above or below the stock curve.
    DesiredSettings with_points(DesiredSettings d, int aboveStockMHz) const {
        const SimGpuProfile& p = host.world.gpus[0].profile;
        for (int ci = 40; ci < 48; ++ci) {
            d.hasCurvePoint[ci] = true;
            d.curvePointMHz[ci] = (unsigned int)((int)(p.stockBaseKHz[ci] / 1000u) + aboveStockMHz);
        }
        return d;
    }
    DesiredSettings flattened(DesiredSettings d) const {
        d.hasLock = true;
        d.lockMode = LOCK_MODE_FLATTEN;
        d.lockCi = 55;
        d.lockMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 10u;
        return d;
    }
    // Applies or resets while every voltage point is watched.
    bool watched(const DesiredSettings* d, ServiceResponse& r, SimViolation& v) {
        VirtualGpuDevice& g = host.world.gpus[0];
        g.reset_overdrive();
        g.monitorOverdrive = true;
        g.safeTransitionCeilingMHz = 0;
        TransientPointCheck check{};
        check.begin(g);
        r = d ? ops.apply(host, *d) : ops.reset(host);
        g.monitorOverdrive = false;
        return check.end(g, nullptr, "left out", v);
    }
    // Without a scope the Linux daemon keeps the points, and says so.
    int wrong_point(int mhz, int excluded, const ServiceResponse& r) const {
        const VirtualGpuDevice& g = host.world.gpus[0];
        for (int ci = 36; ci < g.profile.pointCount; ++ci)
            if (g.on_curve(ci) && !r.desired.hasCurvePoint[ci] &&
                std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - (ci < excluded ? 0 : mhz)) > 17) {
                std::fprintf(stderr, "  point %d has %d MHz, the offset is %d MHz\n", ci, ref_effective_gpu_offset_mhz_at(g, ci), mhz);
                return ci;
            }
        return -1;
    }

    // Points the new settings do not contain take the new offset and nothing else.
    int own_points_left_out(const SimGpuProfile& profile, gc_u32 scope, int oldOffset, int newOffset, int excluded) {
        if (!begin(profile)) return code;
        const DesiredSettings first = with_points(offset(oldOffset, 0, scope), 45);
        const DesiredSettings second = offset(newOffset, excluded, scope);
        ServiceResponse r = ops.apply(host, first);
        if (r.status != SERVICE_STATUS_OK) return fail(1, "an offset with own points was refused", r);
        SimViolation v{};
        const bool calm = watched(&second, r, v);
        if (r.status != SERVICE_STATUS_OK) return fail(1, "the second settings were refused", r);
        if (wrong_point(newOffset, excluded, r) >= 0) return fail(1, "points of the earlier settings stayed on the GPU", r);
        if (!calm) return fail(2, v.detail, r);
        return 0;
    }

    // A lock without a scope replaces the points; the ones below it go back to
    // the offset that is still reported, or to stock.
    int lock_replaces_points(const SimGpuProfile& profile, int excluded) {
        if (!begin(profile)) return code;
        ServiceResponse r = ops.apply(host, with_points(offset(-38, excluded, DESIRED_SCOPE_LEGACY), 25));
        if (r.status != SERVICE_STATUS_OK) return fail(1, "an offset with own points was refused", r);
        r = ops.apply(host, flattened(base));
        if (r.status != SERVICE_STATUS_OK) return 0;
        const int offsetNow = r.desired.hasGpuOffset ? r.desired.gpuOffsetMHz : 0;
        const VirtualGpuDevice& g = host.world.gpus[0];
        for (int ci = 40; ci < 48; ++ci)
            if (!r.desired.hasCurvePoint[ci] && std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - offsetNow) > 17) {
                std::fprintf(stderr, "  point %d has %d MHz, the reported offset is %d MHz\n", ci,
                             ref_effective_gpu_offset_mhz_at(g, ci), offsetNow);
                return fail(1, "points the lock replaced stayed on the GPU", r);
            }
        return 0;
    }

    // Taking the negative offset back must not lift points that are raised already.
    int raised_points_under_negative_offset(const SimGpuProfile& profile) {
        for (const bool together : {true, false}) {
            if (!begin(profile)) return code;
            DesiredSettings first = offset(-60, 0, DESIRED_SCOPE_LEGACY);
            ServiceResponse r{};
            if (!together) {
                // The offset alone goes to the driver's own offset control.
                r = ops.apply(host, first);
                if (r.status != SERVICE_STATUS_OK) return fail(2, "a negative offset was refused", r);
                first = base;
                first.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
            }
            r = ops.apply(host, with_points(first, 75));
            if (r.status != SERVICE_STATUS_OK) return fail(2, "raised points under a negative offset were refused", r);
            SimViolation v{};
            if (!watched(nullptr, r, v)) return fail(2, v.detail, r);
            if (r.status != SERVICE_STATUS_OK) return fail(2, "Reset failed", r);
            if (!ref_verify_reset_to_stock(host.world.gpus[0], r.snapshot, "left out", v)) return fail(2, v.detail, r);
        }
        return 0;
    }

    // A profile that has points and no offset replaces one that has the offset.
    int points_replace_negative_offset(const SimGpuProfile& profile) {
        if (!begin(profile)) return code;
        ServiceResponse r = ops.apply(host, offset(-60, 0, DESIRED_SCOPE_REPLACE_PROFILE));
        if (r.status != SERVICE_STATUS_OK) return fail(4, "a negative offset was refused", r);
        DesiredSettings points = with_points(base, 60);
        points.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
        SimViolation v{};
        const bool calm = watched(&points, r, v);
        if (r.status != SERVICE_STATUS_OK) return fail(4, "own points were refused", r);
        if (!calm) return fail(4, v.detail, r);
        return 0;
    }

    // A change that fails half way: the way back must not run a point above both
    // settings, and the next profile must clear whatever stayed behind.
    int failed_change(const SimGpuProfile& profile, const char* api, SimFaultKind kind, unsigned int from, unsigned int count) {
        for (const int outgoing : {70, -40, 0}) {
            if (!begin(profile)) return code;
            VirtualGpuDevice& g = host.world.gpus[0];
            // Without an offset: a flatten, which names only the points it holds.
            ServiceResponse r = ops.apply(host, outgoing ? offset(outgoing, 0, DESIRED_SCOPE_LEGACY) : flattened(base));
            if (r.status != SERVICE_STATUS_OK) return fail(5, "the first settings were refused", r);
            const DesiredSettings failing = with_points(offset(-40, 0, outgoing ? DESIRED_SCOPE_REPLACE_PROFILE : DESIRED_SCOPE_LEGACY), 95);
            // Both settings count as wanted: the old one is what the rollback restores.
            DesiredSettings tried = failing;
            if (outgoing > tried.gpuOffsetMHz) tried.gpuOffsetMHz = outgoing;
            g.reset_overdrive();
            g.monitorOverdrive = true;
            g.safeTransitionCeilingMHz = 0;
            TransientPointCheck check{};
            check.begin(g);
            (void)host.world.faultScheduler.add_api_fault(api, kind, from, from + count - 1u, -1, -1, SIM_FAULT_OP_WRITE);
            r = ops.apply(host, failing);
            host.world.faultScheduler.clear_rules();
            g.monitorOverdrive = false;
            SimViolation v{};
            if (!check.end(g, &tried, "failed change", v)) return fail(5, v.detail, r);
            r = ops.apply(host, offset(-34, 0, DESIRED_SCOPE_REPLACE_PROFILE));
            if (r.status == SERVICE_STATUS_OK && wrong_point(-34, 0, r) >= 0) {
                std::fprintf(stderr, "  fault %d of '%s', writes %u..%u, first offset %d MHz\n", (int)kind, api, from, from + count - 1u, outgoing);
                return fail(6, "points of the failed settings stayed on the GPU", r);
            }
        }
        return 0;
    }

    // Points set one by one right where the outgoing offset begins must not hide
    // that place, or the old offset stays under the new one.
    int own_points_hide_the_old_offset(const SimGpuProfile& profile) {
        for (const int above : {-20, 0, 15}) {
            if (!begin(profile)) return code;
            DesiredSettings points = offset(-49, 28, DESIRED_SCOPE_LEGACY);
            const SimGpuProfile& p = host.world.gpus[0].profile;
            for (int ci = 30; ci < 38; ++ci) {
                points.hasCurvePoint[ci] = true;
                points.curvePointMHz[ci] = (unsigned int)((int)(p.stockBaseKHz[ci] / 1000u) + above);
            }
            ServiceResponse r = ops.apply(host, points);
            if (r.status != SERVICE_STATUS_OK) return fail(3, "a selective offset with own points was refused", r);
            r = ops.apply(host, offset(12, 3, DESIRED_SCOPE_REPLACE_PROFILE));
            if (r.status != SERVICE_STATUS_OK) return fail(3, "the second selective offset was refused", r);
            const VirtualGpuDevice& g = host.world.gpus[0];
            for (int ci = 25; ci < g.profile.pointCount; ++ci)
                if (g.on_curve(ci) && std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - 12) > 17) {
                    std::fprintf(stderr, "  point %d has %d MHz, the offset is 12 MHz\n", ci, ref_effective_gpu_offset_mhz_at(g, ci));
                    return fail(3, "the old selective offset stayed under the new one", r);
                }
        }
        return 0;
    }

    // Every point, the low ones nobody can set by hand and those a lock held included.
    bool uniform_everywhere(int mhz) const {
        const VirtualGpuDevice& g = host.world.gpus[0];
        for (int ci = 0; ci < g.profile.pointCount; ++ci)
            if (g.on_curve(ci) && std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - mhz) > 17) {
                std::fprintf(stderr, "  point %d has %d MHz, the offset is %d MHz\n", ci, ref_effective_gpu_offset_mhz_at(g, ci), mhz);
                return false;
            }
        return true;
    }

    // Offset, then a hard lock without one, then another offset: no sum of the two.
    int offset_after_hard_lock(const SimGpuProfile& profile) {
        if (!profile.supportsClientLockTable) return 0;  // no hard lock on this card
        // Third and fourth case: a lock below the flat tail it follows, whose points
        // already sit at the lowest offset; the earlier offset goes, or stays.
        for (const int step : {0, 1, 2, 3}) {
            const int first = step == 1 ? 0 : -50;
            const bool below = step != 0;
            if (!begin(profile)) return code;
            ServiceResponse r = ops.apply(host, first ? flattened(offset(first, 0, DESIRED_SCOPE_UPDATE_INCLUDED))
                                                      : offset(0, 0, DESIRED_SCOPE_REPLACE_PROFILE));
            if (r.status != SERVICE_STATUS_OK) return fail(7, "the first settings were refused", r);
            if (first) {
                // The profile that follows takes the memory offset back, too.
                DesiredSettings memory = base;
                memory.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
                memory.hasMemOffset = true;
                memory.memOffsetMHz = -300;
                r = ops.apply(host, memory);
                if (r.status != SERVICE_STATUS_OK) return fail(7, "the memory offset was refused", r);
            }
            // Without an earlier offset the lock is set below stock, and the points
            // under it come down with it; the card says where they are right now.
            const VFCurvePoint* live = r.snapshot.curve;
            DesiredSettings pinned = below ? base : with_points(base, 0);
            for (int ci = 50; below && ci < 55; ++ci) {
                pinned.hasCurvePoint[ci] = true;
                // The earlier offset goes, so the points it lowered count from stock.
                const unsigned int* stock = host.world.gpus[0].profile.stockBaseKHz;
                pinned.curvePointMHz[ci] = step == 2 ? std::max(stock[ci] / 1000u - 80u, stock[49] / 1000u + 15u)
                                                 : std::max(live[ci].freq_kHz / 1000u - 30u, live[49].freq_kHz / 1000u + 15u);
            }
            pinned.hasLock = true;
            pinned.lockMode = LOCK_MODE_HARD;
            pinned.lockCi = 55;
            pinned.lockMHz = below ? live[55].freq_kHz / 1000u - 30u : host.world.gpus[0].profile.stockBaseKHz[55] / 1000u - 15u;
            pinned.applicationScope = step == 3 ? DESIRED_SCOPE_UPDATE_INCLUDED : DESIRED_SCOPE_REPLACE_PROFILE;
            r = ops.apply(host, pinned);
            // Coarser cards may refuse this very lock.  Where the offset lives in the
            // VF table, which is what this is about, it has to work.
            if (r.status != SERVICE_STATUS_OK && profile.family != GPU_FAMILY_BLACKWELL) continue;
            if (r.status != SERVICE_STATUS_OK) return fail(7, "the hard lock was refused", r);
            r = ops.apply(host, offset(-28, 0, DESIRED_SCOPE_REPLACE_PROFILE));
            if (r.status != SERVICE_STATUS_OK) return fail(7, "the offset after the hard lock was refused", r);
            if (!uniform_everywhere(-28)) return fail(7, "earlier settings stayed under the new offset", r);
        }
        return 0;
    }

    // The negative offset moves between the driver's control and the VF table, or
    // is written again there, while points of the user's own are raised.
    int offset_changes_place(const SimGpuProfile& profile) {
        for (const bool lock : {false, true}) {
            if (!begin(profile)) return code;
            ServiceResponse r{};
            if (lock) {
                r = ops.apply(host, offset(-50, 0, DESIRED_SCOPE_UPDATE_INCLUDED));
                if (r.status != SERVICE_STATUS_OK) return fail(8, "the offset was refused", r);
                DesiredSettings points = with_points(base, 10);
                points.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
                r = ops.apply(host, points);
            } else {
                r = ops.apply(host, with_points(offset(-50, 15, DESIRED_SCOPE_LEGACY), 10));
            }
            if (r.status != SERVICE_STATUS_OK) return fail(8, "own points were refused", r);
            DesiredSettings next = lock ? flattened(base) : with_points(offset(-50, 0, DESIRED_SCOPE_UPDATE_INCLUDED), 10);
            next.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
            SimViolation v{};
            if (!watched(&next, r, v)) return fail(8, v.detail, r);
        }
        return 0;
    }

    // A profile with an offset replaces a flat tail, and the driver loses the writes
    // that would release it.  The clocks of the other points are right all the same.
    int lost_flat_tail_release_is_noticed(const SimGpuProfile& profile, bool points, unsigned int count, SimFaultKind kind) {
        if (!begin(profile)) return code;
        DesiredSettings tail = flattened(points ? with_points(base, -20) : base);
        tail.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
        ServiceResponse r = ops.apply(host, tail);
        if (r.status != SERVICE_STATUS_OK) return 0;  // needs a lock control
        const DesiredSettings next = offset(-30, 0, DESIRED_SCOPE_REPLACE_PROFILE);
        for (unsigned int nth = 1; nth <= 4; ++nth) {
            (void)host.world.faultScheduler.add_api_fault("vfSetControl", kind, nth, nth + count - 1u, -1, -1, SIM_FAULT_OP_WRITE);
            r = ops.apply(host, points ? with_points(next, 30) : next);
            host.world.faultScheduler.clear_rules();
            if (r.status == SERVICE_STATUS_OK && !std::strstr(r.message, "points follow it") && wrong_point(-30, 0, r) >= 0)
                return fail(9, "a flat tail that was never released was reported as success", r);
            if (!begin(profile)) return code;
            r = ops.apply(host, tail);
            if (r.status != SERVICE_STATUS_OK) return fail(9, "the flat tail was refused the second time", r);
        }
        return 0;
    }

    // The points a negative selective offset left out never had it.  When another
    // offset follows, they must not rise by what the others get back.  `exact`: with it
    // comes a point in exact Hz, and then points nobody names are not written again.
    int left_out_points_stay_calm(const SimGpuProfile& profile, gc_u32 scope, int next, int excluded, bool exact) {
        if (!begin(profile)) return code;
        unsigned int live[VF_NUM_POINTS] = {};
        host.world.gpus[0].capped_curve_khz(live);
        ServiceResponse r = ops.apply(host, offset(-120, 40, DESIRED_SCOPE_REPLACE_PROFILE));
        if (r.status != SERVICE_STATUS_OK) return fail(14, "the selective offset was refused", r);
        DesiredSettings second = offset(next, excluded, scope);
        if (exact) {
            const int ci = 60;
            second.hasCurvePoint[ci] = true;
            // A clock the card has: whole steps above the one it runs there now.
            const int step = (int)profile.boostBinStepKHz;
            const long long kHz = live[ci] + (long long)((std::max(next, 0) * 1000 + step - 1) / step * step);
            second.curvePointMHz[ci] = (unsigned int)(kHz / 1000);
            second.authoring.pointFrequencyPrecise[ci] = 1;
            second.authoring.pointFrequencyHz[ci] = kHz * 1000;
            second.authoring.topologyBound = 1;  // the voltages it was made for, as a client reads them
            for (int i = 0; i < VF_NUM_POINTS; ++i) {
                if (!r.snapshot.curve[i].freq_kHz || !r.snapshot.curve[i].volt_uV) continue;
                second.authoring.voltageUv[i] = r.snapshot.curve[i].volt_uV;
                ++second.authoring.topologyCount;
            }
        }
        SimViolation v{};
        const bool calm = watched(&second, r, v);
        if (r.status != SERVICE_STATUS_OK) return fail(14, "the next offset was refused", r);
        if (!calm) return fail(14, v.detail, r);
        if (wrong_point(next, excluded, r) >= 0) return fail(14, "the selective offset stayed", r);
        for (int ci = 11; ci < 36; ++ci) {
            const int have = ref_effective_gpu_offset_mhz_at(host.world.gpus[0], ci);
            if (std::abs(have - (ci < excluded ? 0 : next)) <= 17) continue;
            std::fprintf(stderr, "  point %d has %d MHz, the offset is %d MHz from point %d on\n", ci, have, next, excluded);
            return fail(14, "a point no offset covers got one", r);
        }
        return 0;
    }

    // A driver that keeps offsets in steps of its own did write them: a flat tail whose
    // clocks are right is no failure.  The Linux daemon asks for the exact offset.
    int rounding_driver_is_no_failure([[maybe_unused]] const SimGpuProfile& profile, [[maybe_unused]] int next) {
#ifdef _WIN32
        if (!profile.supportsClientLockTable) return 0;  // refuses the flat tail under an offset
        if (!begin(profile)) return code;
        host.world.gpus[0].vfOffsetStepKHz = 5000;  // less than the step between clocks
        ServiceResponse r{};
        for (const int mhz : {-38, next, 0}) {
            DesiredSettings tail = flattened(mhz ? offset(mhz, 10, DESIRED_SCOPE_REPLACE_PROFILE) : base);
            tail.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
            tail.lockMHz += 3u;  // between two of the driver's steps
            r = ops.apply(host, tail);
            if (r.status != SERVICE_STATUS_OK) return fail(15, "a rounded flat tail was taken for a failure", r);
            for (int ci = 20; ci < 50; ++ci)
                if (std::abs(ref_effective_gpu_offset_mhz_at(host.world.gpus[0], ci) - mhz) > 12) {  // two roundings
                    std::fprintf(stderr, "  point %d has %d MHz, the offset is %d MHz\n", ci, ref_effective_gpu_offset_mhz_at(host.world.gpus[0], ci), mhz);
                    return fail(15, "the earlier offset stayed under a rounded one", r);
                }
        }
        r = ops.reset(host);
        SimViolation v{};
        if (r.status != SERVICE_STATUS_OK || !ref_verify_reset_to_stock(host.world.gpus[0], r.snapshot, "rounding driver", v))
            return fail(15, "Reset failed on a rounding driver", r);
#endif
        return 0;
    }

    // Points without a scope and without a lock end the flat tail: on the card, too.
    int points_end_the_flat_tail(const SimGpuProfile& profile) {
        if (!begin(profile)) return code;
        ServiceResponse r = ops.apply(host, with_points(flattened(base), 0));
        if (r.status != SERVICE_STATUS_OK) return 0;  // needs a lock control
        r = ops.apply(host, with_points(base, 0));
        if (r.status != SERVICE_STATUS_OK) return fail(1, "points after a flat tail were refused", r);
        if (r.desired.hasLock && r.desired.lockMode != LOCK_MODE_NONE) return 0;
        if (wrong_point(0, 0, r) >= 0) return fail(1, "the flat tail stayed on the card without a lock", r);
        return 0;
    }

    // A selective offset becomes a uniform one and three writes in a row are lost.
    int lost_offset_is_noticed(const SimGpuProfile& profile, unsigned int nth) {
        if (!begin(profile)) return code;
        DesiredSettings d = offset(-50, 19, DESIRED_SCOPE_REPLACE_PROFILE);
        d.hasMemOffset = true;
        d.memOffsetMHz = -300;
        ServiceResponse r = ops.apply(host, d);
        if (r.status != SERVICE_STATUS_OK) return fail(9, "the selective offset was refused", r);
        d = offset(55, 0, DESIRED_SCOPE_REPLACE_PROFILE);
        d.hasMemOffset = true;
        d.memOffsetMHz = 250;
        (void)host.world.faultScheduler.add_api_fault("", SIM_FAULT_FAIL_BEFORE_MUTATION, nth, nth + 2u, -1, -1, SIM_FAULT_OP_WRITE);
        r = ops.apply(host, d);
        host.world.faultScheduler.clear_rules();
        if (r.status == SERVICE_STATUS_OK && !uniform_everywhere(55)) return fail(9, "an offset that never arrived was reported as success", r);
        return 0;
    }

    // Clients see the offset and the points it leaves out as they were asked for,
    // whatever own points and a flat tail make the curve look like.
    int selective_offset_is_shown_whole(const SimGpuProfile& profile, int mhz, int excluded, bool locked, int points) {
        if (!begin(profile)) return code;
        if (locked && !profile.supportsClientLockTable) return 0;  // refuses the flat tail under an offset
        DesiredSettings d = offset(mhz, excluded, DESIRED_SCOPE_LEGACY);
        for (int ci = 54 - points; ci < 54; ++ci) {
            d.hasCurvePoint[ci] = true;
            d.curvePointMHz[ci] = profile.stockBaseKHz[ci] / 1000u + (mhz > 0 ? 75u : 30u);
        }
        if (locked) {
            d = flattened(d);
            d.lockMHz += 90u;
        }
        ServiceResponse r = ops.apply(host, d);
        if (r.status != SERVICE_STATUS_OK) return fail(11, "a selective offset with own points was refused", r);
        DesiredSettings power = base;
        power.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
        power.hasPowerLimit = true;
        power.powerLimitPct = 95;
        for (int look = 0; look < 2; ++look) {
#ifdef _WIN32
            const int shownMHz = r.controlState.gpuOffsetMHz, shownExcluded = r.controlState.gpuOffsetExcludeLowCount;
#else
            // The Linux control state has the driver's own reading; its clients show these.
            const int shownMHz = r.snapshot.appliedGpuOffsetMHz, shownExcluded = r.snapshot.appliedGpuOffsetExcludeLowCount;
#endif
            if (!r.controlState.valid || shownMHz != mhz || shownExcluded != excluded) {
                std::fprintf(stderr, "  asked %+d MHz without %d points, shown %+d MHz without %d points (look %d, %d own points, lock %d)\n",
                             mhz, excluded, shownMHz, shownExcluded, look, points, locked ? 1 : 0);
                return fail(11, "another offset is shown than the one on the card", r);
            }
            r = ops.apply(host, power);
            if (r.status != SERVICE_STATUS_OK) return fail(11, "a power limit was refused", r);
        }
        return 0;
    }

    // Points nobody can move do not make a GPU-wide offset incomplete.
    int fixed_points_are_not_missing(const SimGpuProfile& profile) {
        host.reset_all();
        host.world.add_gpu(profile, 46, 25);
        for (int ci = 44; ci < 47; ++ci) host.world.gpus[0].notEditable[ci] = true;
        if (!ops.start(host)) return code;
        const ServiceResponse r = ops.apply(host, offset(60, 0, DESIRED_SCOPE_REPLACE_PROFILE));
        if (r.status != SERVICE_STATUS_OK) return fail(12, "an offset was refused because of points nobody can move", r);
        if (std::strstr(r.message, "points follow it")) return fail(12, "points nobody can move are reported as missing", r);
        return 0;
    }

    // What a failed Reset leaves behind does not add up with the next offset, also not
    // when settings that say nothing about the curve worked in between.
    int offset_after_failed_reset(const SimGpuProfile& profile, unsigned int nth, bool memoryFirst) {
        if (!begin(profile)) return code;
        ServiceResponse r = ops.apply(host, flattened(base));
        if (r.status != SERVICE_STATUS_OK) return 0;  // needs a lock control
        (void)host.world.faultScheduler.add_api_fault("", SIM_FAULT_FAIL_BEFORE_MUTATION, nth, nth, -1, -1, SIM_FAULT_OP_WRITE);
        r = ops.reset(host);
        host.world.faultScheduler.clear_rules();
        if (r.status == SERVICE_STATUS_OK) return 0;
        if (memoryFirst) {
            DesiredSettings memory = base;
            memory.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
            memory.hasMemOffset = true;
            memory.memOffsetMHz = 200;
            (void)ops.apply(host, memory);
        }
        r = ops.apply(host, offset(-50, 0, DESIRED_SCOPE_UPDATE_INCLUDED));
        // Linux keeps the lock after a failed Reset, and says so.
        if (r.desired.hasLock && r.desired.lockMode != LOCK_MODE_NONE) return 0;
        if (r.status == SERVICE_STATUS_OK && !uniform_everywhere(-50)) return fail(10, "the rest of a failed Reset stayed under the new offset", r);
        return 0;
    }

    // One or more lost curve writes: repeated or reported, never called a success.
    int lost_write_is_noticed(const SimGpuProfile& profile, unsigned int nth, unsigned int count) {
        if (!begin(profile)) return code;
        if (!profile.supportsClientLockTable) return 0;  // refuses the flat tail under an offset
        DesiredSettings first = with_points(flattened(offset(-50, 0, DESIRED_SCOPE_LEGACY)), -40);
        first.lockMHz -= 60u;
        ServiceResponse r = ops.apply(host, first);
        if (r.status != SERVICE_STATUS_OK) return fail(9, "offset, points and lock were refused", r);
        DesiredSettings next = offset(-9, 0, DESIRED_SCOPE_LEGACY);
        next.hasLock = true;
        next.lockMode = LOCK_MODE_NONE;
        next.lockCi = -1;
        next.hasMemOffset = true;
        next.memOffsetMHz = -300;
        (void)host.world.faultScheduler.add_api_fault("vfSetControl", SIM_FAULT_FAIL_BEFORE_MUTATION, nth, nth + count - 1u, -1, -1, SIM_FAULT_OP_WRITE);
        r = ops.apply(host, next);
        host.world.faultScheduler.clear_rules();
        if (r.status != SERVICE_STATUS_OK) return 0;
        if (wrong_point(-9, 0, r) < 0) return 0;
        return fail(9, "a lost curve write was reported as success", r);
    }
};

template <typename Host, typename Ops>
int run_left_out_scenarios(Host& host, const Ops& ops, const DesiredSettings& base, int code, int half = -1) {
    return LeftOutScenarios<Host, Ops>(host, ops, base, code).run(half);
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_LEFT_OUT_SCENARIOS_H
