// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Native Linux integrated headless simulation fixture.
// Built and cross-linked by `python build.py --test` on Windows and executed
// natively on Linux/WSL. Runs real linux_daemon.cpp + linux_backend.cpp +
// linux_fan_runtime.h against VirtualOsWorld + universal safety oracles.

#if !defined(_WIN32)
#include "linux_full_sim_scenarios_ext.h"
#include "linux_fan_handback_scenarios.h"
#include "linux_recovery_scenarios.h"
#include "sim_failed_write_scenarios.h"
#include "sim_left_out_scenarios.h"
#include "sim_offset_rise_scenarios.h"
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

static int run_suite_offset_rise(linux_sim::SimDaemonHost& host) {
    struct Ops {
        enum { kCurveOffsetsNeedBaseline = 0 };
        static bool start(linux_sim::SimDaemonHost& h) { return h.start_daemon(); }
        static ServiceResponse apply(linux_sim::SimDaemonHost& h, const DesiredSettings& d, bool resetFirst) {
            return h.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, resetFirst);
        }
        static ServiceResponse reset(linux_sim::SimDaemonHost& h) { return h.reset_gpu(); }
    };
    return gc_sim::run_offset_rise_scenarios(host, Ops{}, linux_sim::make_base_desired());
}

int main(int argc, char** argv) {
    struct Suite { const char* name; int (*run)(linux_sim::SimDaemonHost&); };
    static const Suite suites[] = {
        {"generations/VF", linux_sim::run_suite_generations_and_vf_shapes},
        {"thermal/fan", linux_sim::run_suite_thermal_and_fans},
        {"boot/standby/recovery", linux_sim::run_suite_boot_standby_and_recovery},
        {"multi-GPU/security", linux_sim::run_suite_multi_gpu_and_security},
        {"stateful random walk", linux_sim::run_suite_stateful_random_walk},
        {"extended coverage", linux_sim::run_suite_extended_coverage},
        {"failure recovery", linux_sim::run_suite_failure_recovery},
        {"driver quirk", run_suite_quirks},
        {"fan handback", linux_sim::run_suite_fan_handback},
        {"offset rise", run_suite_offset_rise},
    };
    const int count = (int)(sizeof(suites) / sizeof(suites[0]));
    // --suites=<first>-<last> (1-based) runs a part, so parts can run side by side.
    int first = 1, last = count;
    if (argc > 1 && (argc != 2 || std::sscanf(argv[1], "--suites=%d-%d", &first, &last) != 2 || first < 1 || first > last || last > count)) {
        std::fprintf(stderr, "linux_full_sim_fixture: unknown argument %s\n", argv[1]);
        return 2;
    }
    auto host = std::make_unique<linux_sim::SimDaemonHost>();
    for (int i = first; i <= last; ++i) {
        if (const int rc = suites[i - 1].run(*host)) {
            std::fprintf(stderr, "linux_full_sim_fixture: %s suite failed (%d)\n", suites[i - 1].name, rc);
            return gc_test_exit_code(rc, "linux_full_sim_fixture: ");
        }
    }
    if (host->staleCurveDoubts) {
        std::fprintf(stderr, "linux_full_sim_fixture: %d Applies left their doubt about the curve to the next write\n", host->staleCurveDoubts);
        return gc_test_exit_code(22143, "linux_full_sim_fixture: ");
    }
    if (first > 1 || last < count) std::printf("linux_full_sim_fixture: suites %d-%d passed\n", first, last);
    else std::printf("linux_full_sim_fixture: all %d suites passed (generations, thermal/fans, hot/cold boot, standby, crash/boot-end, multi-GPU, multi-user, random walk, extended faults/handback/rollback/mutex/fidelity, failure recovery matrix, driver quirks, fan handback, offset rise)\n", count);
    return 0;
}
#else
int main() { return 0; }
#endif
