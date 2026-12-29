// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Standalone Windows fixture for the persistent GUI client-to-hardware-to-
// client session simulator (Finding 6).

#include "test_exit_status.h"

#if !defined(_WIN32)
#include <cstdio>
int main() {
    std::puts("windows_gui_session_sim_fixture: skipped on non-Windows");
    return 0;
}
#else
#include "windows_gui_session_sim.h"

int main() {
    const int rc = win_gui_sim::run_all_windows_gui_session_tests();
    if (rc != 0) {
        const int exitCode = gc_test_exit_code(rc);
        std::fprintf(stderr,
                     "windows_gui_session_sim_fixture: failed with diagnostic code %d "
                     "(normalized exit status %d)\n",
                     rc, exitCode);
        return exitCode;
    }
    std::puts("windows_gui_session_sim_fixture: all GUI parity sequences, "
              "fresh-vs-chained equivalence, queue/stale/UNKNOWN recovery, "
              "and multi-user auth checks passed");
    return 0;
}
#endif
