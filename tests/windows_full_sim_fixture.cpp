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
#include "windows_recovery_scenarios.h"
#include "test_exit_status.h"

int main() {
    static win_sim::SimServiceHost host{};
    int rc = 0;

    if ((rc = win_sim::run_suite_1_generations(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_2_thermal_fans(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_3_hot_cold_boot(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_4_standby_crash(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_5_driver_lifecycle(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_6_multi_gpu(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_7_multi_user_security(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_8_random_walk(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_9_handback_and_watchdog(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_9_faults_concurrency_and_fidelity(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_10_second_review_regressions(host)) != 0) goto done;
    if ((rc = win_sim::run_suite_11_recovery(host)) != 0) goto done;

    std::puts("windows_full_sim_fixture: all 11 suites passed (generations+tail-floor, "
              "thermal/fans, hot/cold boot, standby/fast-startup/crash, driver-lifecycle, "
              "multi-GPU, multi-user/priv-esc, random walk, handback/watchdog/faults/concurrency/fidelity, "
              "review regressions, fan-hold and offset recovery); production service code, simulated GPU and OS");

done:
    host.reset_in_process_globals();
    win_sim_rt::cleanup_sandbox_dir();
    return gc_test_exit_code(rc, "windows_full_sim_fixture: ");
}

#endif  // _WIN32
