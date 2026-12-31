// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Native Windows integrated service headless simulation fixture.
// Exercises the REAL Windows service binary (GREEN_CURVE_SERVICE_BINARY)
// against VirtualOsWorld + virtualized HKLM registry + virtualized multi-user
// sessions + LockOrderOracle across all 8 domains.

#if !defined(_WIN32)
#include <cstdio>
int main() {
    std::puts("windows_full_sim_fixture: Windows-only fixture skipped");
    return 0;
}
#else

#include "windows_full_sim_scenarios_ext.h"
#include "windows_fan_hold_scenarios.h"
#include "windows_recovery_scenarios.h"
#include "windows_service_loop_scenarios.h"
#include "sim_failed_write_scenarios.h"
#include "sim_left_out_scenarios.h"
#include "sim_offset_rise_scenarios.h"
#include "sim_quirk_matrix.h"
#include "test_exit_status.h"

struct RiseOps {
    enum { kCurveOffsetsNeedBaseline = 1 };
    static bool start(win_sim::SimServiceHost& h) { return h.start_service(); }
    static ServiceResponse apply(win_sim::SimServiceHost& h, const DesiredSettings& d, bool resetFirst) {
        return h.apply(d, win_sim::SimServiceHost::kSlotAdminA, nullptr, SERVICE_APPLY_ORIGIN_GUI, resetFirst);
    }
    static ServiceResponse reset(win_sim::SimServiceHost& h) { return h.reset_gpu(); }
};
static int run_suite_18_offset_rise(win_sim::SimServiceHost& host) {
    return gc_sim::run_offset_rise_scenarios(host, RiseOps{}, win_sim::make_base_desired());
}
struct QuirkOps {
    static bool start(win_sim::SimServiceHost& h) { return h.start_service(); }
    static ServiceResponse apply(win_sim::SimServiceHost& h, const DesiredSettings& d) { return h.apply(d); }
    static ServiceResponse reset(win_sim::SimServiceHost& h) { return h.reset_gpu(); }
    static void select(win_sim::SimServiceHost& h, unsigned int index) {
        const ServiceResponse list = h.get_snapshot();
        if (index < list.snapshot.adapterCount) (void)h.get_snapshot(win_sim::SimServiceHost::kSlotAdminA, &list.snapshot.adapters[index]);
    }
};
static int run_suite_13_settings_changes(win_sim::SimServiceHost& host) {
    if (const int rc = gc_sim::run_failed_write_scenarios(host, QuirkOps{}, win_sim::make_base_desired(), 22120)) return rc;
    return gc_sim::run_left_out_scenarios(host, QuirkOps{}, win_sim::make_base_desired(), 22130, 0);
}
static int run_suite_14_settings_changes(win_sim::SimServiceHost& host) {
    return gc_sim::run_left_out_scenarios(host, QuirkOps{}, win_sim::make_base_desired(), 22130, 1);
}
static int run_suite_15_quirks(win_sim::SimServiceHost& host) {
    return gc_sim::run_quirk_matrix(host, QuirkOps{}, win_sim::make_base_desired(), 22100);
}

int main(int argc, char** argv) {
    if (argc >= 6 && std::strcmp(argv[1], "--recovery-restart-helper") == 0)
        return win_sim::recovery_helper_stand_in(argv);
    static win_sim::SimServiceHost host{};
    int rc = 0;
    if (argc == 2 && std::strncmp(argv[1], "--loop-child=", 13) == 0)
        return win_sim::run_loop_child(host, argv[1] + 13);

    using Suite = int (*)(win_sim::SimServiceHost&);
    static const Suite suites[] = {
        win_sim::run_suite_1_generations,
        win_sim::run_suite_2_thermal_fans,
        win_sim::run_suite_3_hot_cold_boot,
        win_sim::run_suite_4_standby_crash,
        win_sim::run_suite_5_driver_lifecycle,
        win_sim::run_suite_6_multi_gpu,
        win_sim::run_suite_7_multi_user_security,
        win_sim::run_suite_8_random_walk,
        win_sim::run_suite_9_handback_and_watchdog,
        win_sim::run_suite_9_faults_concurrency_and_fidelity,
        win_sim::run_suite_10_second_review_regressions,
        win_sim::run_suite_11_recovery,
        win_sim::run_suite_12_service_loops,
        run_suite_13_settings_changes,
        run_suite_14_settings_changes,
        run_suite_15_quirks,
        win_sim::run_suite_17_fan_hold,
        run_suite_18_offset_rise,
    };
    // --suites=<first>-<last> (1-based) runs a part, so parts can run side by side.
    int first = 1, last = (int)ARRAYSIZE(suites);
    if (argc == 2 && std::sscanf(argv[1], "--suites=%d-%d", &first, &last) != 2) {
        std::fprintf(stderr, "windows_full_sim_fixture: unknown argument %s\n", argv[1]);
        return 2;
    }
    for (int i = first; rc == 0 && i <= last && i <= (int)ARRAYSIZE(suites); ++i) rc = suites[i - 1](host);
    if (rc == 0 && (first > 1 || last < (int)ARRAYSIZE(suites)))
        std::printf("windows_full_sim_fixture: suites %d-%d passed\n", first, last);
    else if (rc == 0)
        std::printf("windows_full_sim_fixture: all %d suites passed (generations+tail-floor, "
                    "thermal/fans, hot/cold boot, standby/fast-startup/crash, driver-lifecycle, "
                    "multi-GPU, multi-user/priv-esc, random walk, handback/watchdog/faults/concurrency/fidelity, "
                    "review regressions, fan-hold and offset recovery, service loops, settings changes, driver quirks); production service code, "
                    "simulated GPU and OS\n", (int)ARRAYSIZE(suites));

    host.reset_in_process_globals();
    win_sim_rt::cleanup_sandbox_dir();
    return gc_test_exit_code(rc, "windows_full_sim_fixture: ");
}

#endif  // _WIN32
