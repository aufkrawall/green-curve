// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Production TUI, production socket client and daemon loop, production daemon
// and backend, virtual GPU.  An argument runs one part by its number.

#include "test_exit_status.h"

#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
int main() {
    std::puts("linux_tui_session_sim_fixture: skipped on Windows");
    return 0;
}
#else
#include "linux_tui_session_scenarios.h"

int main(int argc, char** argv) {
    // The production renderer draws every frame; nobody needs to see them.
    const int console = ::dup(STDOUT_FILENO);
    if (!std::freopen("/dev/null", "w", stdout)) return 1;
    const int rc = linux_tui_sim::run_all(argc > 1 ? std::atoi(argv[1]) : -1);
    if (rc != 0) {
        const int exitCode = gc_test_exit_code(rc);
        std::fprintf(stderr, "linux_tui_session_sim_fixture: failed at line %d (exit status %d)\n", rc, exitCode);
        return exitCode;
    }
    const char done[] =
        "linux_tui_session_sim_fixture: passed.  Production: TUI input, editing, profiles on disk, request, "
        "socket client, daemon accept loop, daemon, backend.  Virtual: GPU and driver, clock, daemon state files.\n";
    (void)!::write(console, done, sizeof(done) - 1);
    return 0;
}
#endif
