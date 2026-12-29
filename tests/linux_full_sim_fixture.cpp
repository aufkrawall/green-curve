// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Native Linux integrated headless simulation fixture.
// Built and cross-linked by `python build.py --test` on Windows and executed
// natively on Linux/WSL. Runs real linux_daemon.cpp + linux_backend.cpp +
// linux_fan_runtime.h against VirtualOsWorld + universal safety oracles.

#if !defined(_WIN32)
#include "linux_full_sim_scenarios_ext.h"
#include "linux_recovery_scenarios.h"
#include "test_exit_status.h"
#include <cstdio>
#include <memory>

int main() {
    auto host = std::make_unique<linux_sim::SimDaemonHost>();
    if (int rc = linux_sim::run_suite_generations_and_vf_shapes(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: generations/VF suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_thermal_and_fans(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: thermal/fan suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_boot_standby_and_recovery(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: boot/standby/recovery suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_multi_gpu_and_security(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: multi-GPU/security suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_stateful_random_walk(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: stateful random-walk failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_extended_coverage(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: extended coverage suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    if (int rc = linux_sim::run_suite_failure_recovery(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: failure recovery suite failed (%d)\n", rc);
        return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
    }
    std::printf("linux_full_sim_fixture: all 7 suites passed (generations, thermal/fans, hot/cold boot, standby, crash/boot-end, multi-GPU, multi-user, random walk, extended faults/handback/rollback/mutex/fidelity, failure recovery matrix)\n");
    return 0;
}
#else
int main() { return 0; }
#endif
