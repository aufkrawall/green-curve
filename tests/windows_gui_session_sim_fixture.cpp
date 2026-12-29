// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The production GUI process (windows_gui_client_process.exe, next to this
// program) against the production service on a virtual GPU.
//
//   windows_gui_session_sim_fixture [part] [seed]

#include "test_exit_status.h"

#if !defined(_WIN32)
#include <cstdio>
int main() {
    std::puts("windows_gui_session_sim_fixture: skipped on non-Windows");
    return 0;
}
#else
#include "windows_gui_session_scenarios.h"

int main(int argc, char** argv) {
    const int only = argc > 1 ? std::atoi(argv[1]) : -1;
    const uint32_t seed = argc > 2 ? (uint32_t)std::strtoul(argv[2], nullptr, 0) : 0u;
    const int rc = win_gui_sim::run_all(only, seed);
    if (rc != 0) {
        std::fprintf(stderr, "windows_gui_session_sim_fixture: failed (code %d)\n", rc);
        return gc_test_exit_code(rc);
    }
    std::printf("windows_gui_session_sim_fixture: %s passed; production window, queue, pipe and service, simulated GPU\n",
                only < 0 ? "all parts" : "the selected part");
    return 0;
}
#endif
