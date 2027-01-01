// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_race_fixture.cpp -- the daemon's request thread and its fan worker running
// free against the simulated GPU, for ThreadSanitizer (tools/sim_build.py
// --sanitize=thread).  Which thread runs when is not controlled on purpose; the
// result does not depend on it.  Without the sanitizer it only checks that
// nothing hangs, fails or leaves a fan behind.

#if !defined(_WIN32)
#include <atomic>
#include "linux_full_sim_scenarios_ext.h"
#include <memory>

namespace {

// Far more state reads than two passes of a running worker take.
constexpr int kMaxReads = 200000;
int g_mostReads = 0;

DesiredSettings with_fan(int mode, int percent) {
    DesiredSettings d = linux_sim::make_base_desired();
    d.hasFan = true;
    d.fanAuto = mode == FAN_MODE_AUTO;
    d.fanMode = mode;
    d.fanPercent = percent;
    d.fanCurve = linux_sim::make_safe_fan_curve(false, 3, 6);
    return d;
}

int run_once(linux_sim::SimDaemonHost& host, const gc_sim::SimGpuProfile& profile, int round) {
    host.reset_all();
    host.world.add_gpu(profile, 45, 25);
    host.world.gpus[0].set_workload(180, 90, 50);
    linux_sim_rt::free_running().on = true;
    if (!host.start_daemon()) return 22401;
    for (int i = 0; i < 24; ++i) {
        DesiredSettings d = with_fan(i % 3 == 0 ? FAN_MODE_CURVE : i % 3 == 1 ? FAN_MODE_FIXED : FAN_MODE_AUTO, 60 + i % 20);
        if (i % 2) { d.hasGpuOffset = true; d.gpuOffsetMHz = 15 + i; }
        if (i % 4 == 1) { d.hasMemOffset = true; d.memOffsetMHz = 100 + 10 * i; }
        const ServiceResponse r = host.apply(d);
        if (r.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "round %d apply %d: %s\n", round, i, r.message);
            return 22402;
        }
        if (i % 6 == 5 && host.reset_gpu().status != SERVICE_STATUS_OK) return 22403;
        if (i % 8 == 7) (void)host.resume_restore();
        // Let the worker get in between: at least two of its passes.
        const int passes = linux_sim_rt::free_running().workerPasses.load();
        for (int reads = 0; linux_sim_rt::free_running().workerPasses.load() < passes + 2 && i % 3 != 2; ++reads) {
            if (host.get_snapshot().status != SERVICE_STATUS_OK) return 22405;
            if (reads == kMaxReads) {
                std::fprintf(stderr, "round %d apply %d: the fan worker does nothing\n", round, i);
                return 22407;
            }
            if (reads > g_mostReads) g_mostReads = reads;
        }
    }
    host.stop_daemon(true);
    linux_sim_rt::free_running().on = false;
    return host.world.gpus[0].all_fans_auto() ? 0 : 22406;
}

}  // namespace

int main() {
    auto host = std::make_unique<linux_sim::SimDaemonHost>();
    const gc_sim::SimGpuProfile profiles[] = {gc_sim::make_blackwell_gb205_profile(), gc_sim::make_ampere_ga102_profile()};
    for (int round = 0; round < 6; ++round)
        if (const int rc = run_once(*host, profiles[round % 2], round)) {
            std::fprintf(stderr, "linux_race_fixture: round %d failed (%d)\n", round, rc);
            return 1;
        }
    std::printf("linux_race_fixture: 6 rounds passed, %d worker passes, at most %d reads for two of them\n",
                linux_sim_rt::free_running().workerPasses.load(), g_mostReads);
    return 0;
}
#else
int main() { return 0; }
#endif
