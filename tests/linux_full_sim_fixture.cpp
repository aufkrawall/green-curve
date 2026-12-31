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
#include "sim_failed_write_scenarios.h"
#include "sim_left_out_scenarios.h"
#include "sim_quirk_matrix.h"
#include "test_exit_status.h"
#include <cstdio>
#include <memory>

static int run_suite_quirks(linux_sim::SimDaemonHost& host) {
    struct Ops {
        static bool start(linux_sim::SimDaemonHost& h) { return h.start_daemon(); }
        static ServiceResponse apply(linux_sim::SimDaemonHost& h, const DesiredSettings& d) { return h.apply(d); }
        static ServiceResponse reset(linux_sim::SimDaemonHost& h) { return h.reset_gpu(); }
        static void select(linux_sim::SimDaemonHost& h, unsigned int index) {
            const ServiceResponse list = h.get_snapshot();
            if (index < list.snapshot.adapterCount) (void)h.get_snapshot(&list.snapshot.adapters[index]);
        }
    };
    if (const int rc = gc_sim::run_failed_write_scenarios(host, Ops{}, linux_sim::make_base_desired(), 22120)) return rc;
    if (const int rc = gc_sim::run_left_out_scenarios(host, Ops{}, linux_sim::make_base_desired(), 22130)) return rc;
    return gc_sim::run_quirk_matrix(host, Ops{}, linux_sim::make_base_desired(), 22100);
}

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
    if (int rc = run_suite_quirks(*host)) {
        std::fprintf(stderr, "linux_full_sim_fixture: driver quirk suite failed (%d)\n", rc);
        return gc_test_exit_code(rc);
    }
    std::printf("linux_full_sim_fixture: all 8 suites passed (generations, thermal/fans, hot/cold boot, standby, crash/boot-end, multi-GPU, multi-user, random walk, extended faults/handback/rollback/mutex/fidelity, failure recovery matrix, driver quirks)\n");
    return 0;
}
#else
int main() { return 0; }
#endif
