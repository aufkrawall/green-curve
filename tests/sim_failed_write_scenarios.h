// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Defects the two-GPU campaign (wide_sim_fuzz.h) found, each as a fixed sequence
// for both services: single writes that fail, take effect although they report an
// error, or vanish without one, a lock across unrelated changes, and a change of
// the GPU.

#ifndef GREEN_CURVE_TESTS_SIM_FAILED_WRITE_SCENARIOS_H
#define GREEN_CURVE_TESTS_SIM_FAILED_WRITE_SCENARIOS_H

#include "sim_reference_model.h"

namespace gc_sim {

// Ops: start(host), apply(host, desired), reset(host), select(host, adapter).
template <typename Host, typename Ops>
class FailedWriteScenarios {
public:
    FailedWriteScenarios(Host& h, const Ops& o, const DesiredSettings& b, int c) : host(h), ops(o), base(b), code(c) {}

    int run() {
        if (const int rc = lock_survives_unrelated_changes()) return rc;
        if (const int rc = refused_clamp_is_undone()) return rc;
        if (const int rc = points_of_the_other_gpu()) return rc;
        for (const SimFaultKind kind : {SIM_FAULT_FAIL_BEFORE_MUTATION, SIM_FAULT_FAIL_AFTER_MUTATION, SIM_FAULT_SILENT_NOOP})
            for (unsigned int from = 1; from <= 3; ++from)
                for (unsigned int count = 1; count <= 3; ++count)
                    for (const int excluded : {0, 5})
                        if (const int rc = lost_curve_writes(kind, from, count, excluded)) return rc;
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
        std::fprintf(stderr, "FAILED WRITES [%d] %s\n  answer %u: %s\n", code + offset, what, (unsigned)r.status, r.message);
        host.world.faultScheduler.dump_trace(stderr, 12);
        return code + offset;
    }
    static DesiredSettings locked(DesiredSettings d, const VirtualGpuDevice& g, int mode, int aboveStockMHz) {
        d.hasLock = true;
        d.lockMode = (LockMode)mode;
        d.lockCi = 55;
        d.lockMHz = (unsigned int)((int)(g.profile.stockBaseKHz[55] / 1000u) + aboveStockMHz);
        return d;
    }
    static bool pinned_at(const VirtualGpuDevice& g, unsigned int mhz) {
        return g.pinActive && std::abs((int)g.pinMaxMHz - (int)mhz) <= (int)(g.profile.boostBinStepKHz / 1000u) + 3;
    }

    // A hard lock ends when somebody ends it, not at the second memory change.
    int lock_survives_unrelated_changes() {
        for (const SimGpuProfile& profile : {make_turing_tu102_profile(1), make_blackwell_gb205_profile(1)}) {
            if (!begin(profile)) return code;
            VirtualGpuDevice& g = host.world.gpus[0];
            // The curve left by an earlier flatten is what made the lock look like one.
            ServiceResponse r = ops.apply(host, locked(base, g, LOCK_MODE_FLATTEN, 0));
            if (r.status != SERVICE_STATUS_OK) return fail(1, "the flatten before the lock was refused", r);
            const DesiredSettings lock = locked(base, g, LOCK_MODE_HARD, 28);
            r = ops.apply(host, lock);
            if (r.status != SERVICE_STATUS_OK || !pinned_at(g, lock.lockMHz)) return fail(1, "the hard lock did not apply", r);
            for (const int memory : {120, -110, -280, 200}) {
                DesiredSettings d = base;
                d.hasMemOffset = true;
                d.memOffsetMHz = memory;
                r = ops.apply(host, d);
                if (r.status != SERVICE_STATUS_OK) return fail(1, "a memory offset under a hard lock was refused", r);
                if (!pinned_at(g, lock.lockMHz)) return fail(1, "a memory offset ended the hard lock", r);
            }
        }
        return 0;
    }

    // "Nothing was changed" has to be true when the driver set the temporary
    // clock limit and called that an error.
    int refused_clamp_is_undone() {
        for (const unsigned int failures : {1u, 2u}) for (const bool lockedBefore : {true, false}) {
            if (!begin(make_lovelace_ad102_profile(1))) return code;
            VirtualGpuDevice& g = host.world.gpus[0];
            const DesiredSettings lock = locked(base, g, LOCK_MODE_HARD, 30);
            ServiceResponse r{};
            if (lockedBefore) {
                r = ops.apply(host, lock);
                if (r.status != SERVICE_STATUS_OK) return fail(2, "the hard lock did not apply", r);
            }
            (void)host.world.faultScheduler.add_api_fault("nvmlDeviceSetGpuLockedClocks", SIM_FAULT_FAIL_AFTER_MUTATION, 1, failures, -1, -1,
                                                          SIM_FAULT_OP_WRITE);
            r = ops.apply(host, locked(base, g, LOCK_MODE_FLATTEN, 6));
            host.world.faultScheduler.clear_rules();
            if (r.status == SERVICE_STATUS_OK) continue;
            // Saying that the lock is in doubt is an honest answer, too.
            if ((failures > 1 || !lockedBefore) && (r.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_LOCK)) continue;
            if (lockedBefore ? !pinned_at(g, lock.lockMHz) : g.pinActive)
                return fail(2, "a refused Apply left its temporary clock limit behind", r);
        }
        return 0;
    }

    // The list of editable points belongs to one GPU.
    int points_of_the_other_gpu() {
        host.reset_all();
        SimGpuProfile second = make_lovelace_ad102_profile(1);
        second.pciBus = 6;
        std::snprintf(second.uuid, sizeof(second.uuid), "GPU-00000000-0000-0000-0000-0000000000c6");
        host.world.add_gpu(make_pascal_gp102_profile(1), 46, 25);
        host.world.add_gpu(second, 46, 25);
        if (!ops.start(host)) return code;
        DesiredSettings d = base;
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 60;
        d.gpuOffsetExcludeLowCount = 25;
        for (const unsigned int gpu : {0u, 1u}) {
            ops.select(host, gpu);
            const ServiceResponse r = ops.apply(host, d);
            if (r.status != SERVICE_STATUS_OK) return fail(3, "a selective offset was refused", r);
            const VirtualGpuDevice& g = host.world.gpus[gpu];
            for (const int ci : {30, g.profile.pointCount - 1})
                if (std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - 60) > 17)
                    return fail(3, "part of the curve did not get the offset after the GPU was changed", r);
            if (ops.reset(host).status != SERVICE_STATUS_OK) return fail(3, "Reset failed", r);
        }
        return 0;
    }

    // One to three curve writes in a row go wrong.  Applied means every point.
    int lost_curve_writes(SimFaultKind kind, unsigned int from, unsigned int count, int excluded) {
        if (!begin(make_blackwell_gb205_profile(1))) return code;
        VirtualGpuDevice& g = host.world.gpus[0];
        DesiredSettings d = base;
        d.hasGpuOffset = true;
        d.gpuOffsetMHz = 52;
        d.gpuOffsetExcludeLowCount = excluded;
        (void)host.world.faultScheduler.add_api_fault("vfSetControl", kind, from, from + count - 1u, -1, -1, SIM_FAULT_OP_WRITE);
        const ServiceResponse r = ops.apply(host, d);
        host.world.faultScheduler.clear_rules();
        if (r.status == SERVICE_STATUS_OK && r.outcomeSeverity == SERVICE_OUTCOME_SEVERITY_SUCCESS)
            for (int ci = excluded; ci < g.profile.pointCount; ++ci)
                if (g.profile.stockBaseKHz[ci] && std::abs(ref_effective_gpu_offset_mhz_at(g, ci) - 52) > 17) {
                    std::fprintf(stderr, "  fault %d, writes %u..%u, exclude %d: point %d has %d MHz\n", (int)kind, from,
                                 from + count - 1u, excluded, ci, ref_effective_gpu_offset_mhz_at(g, ci));
                    return fail(4, "applied, but a curve point does not have the offset", r);
                }
        if (ops.reset(host).status != SERVICE_STATUS_OK) return fail(5, "Reset failed after the driver recovered", r);
        SimViolation v{};
        if (!ref_verify_reset_to_stock(g, r.snapshot, "failed writes", v)) return fail(5, v.detail, r);
        return 0;
    }
};

template <typename Host, typename Ops>
int run_failed_write_scenarios(Host& host, const Ops& ops, const DesiredSettings& base, int code) {
    return FailedWriteScenarios<Host, Ops>(host, ops, base, code).run();
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_FAILED_WRITE_SCENARIOS_H
