// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Standalone native-Linux fixture for the persistent TUI client-to-hardware-
// to-client session simulator (Finding 6).

#include "test_exit_status.h"

#if defined(_WIN32)
#include <cstdio>
int main() {
    std::puts("linux_tui_session_sim_fixture: skipped on Windows");
    return 0;
}
#else
#include "linux_tui_session_sim.h"

int main() {
    const int rc = linux_tui_sim::run_all_linux_tui_session_tests();
    if (rc != 0) {
        const int exitCode = gc_test_exit_code(rc);
        std::fprintf(stderr,
                     "linux_tui_session_sim_fixture: failed with diagnostic code %d "
                     "(normalized exit status %d)\n",
                     rc, exitCode);
        return exitCode;
    }
    std::puts("linux_tui_session_sim_fixture: all GUI/TUI parity sequences, "
              "fresh-vs-chained equivalence, stale-client/UNKNOWN recovery, "
              "and AF_UNIX round-trip passed");
    return 0;
}
#endif
