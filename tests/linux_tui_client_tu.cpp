// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Compiles the production TUI entry point so a test can start one editor the
// way the program does (initialize_state) without a terminal.

#if !defined(_WIN32)
#include "linux_tui.cpp"

void linux_tui_test_start(TuiState* state, const char* configPath) {
    initialize_state(state, configPath, 1, nullptr, nullptr);
}

// Diagnostics files, not settings: out of scope for a session test.
bool run_linux_probe(const char*, ProbeSummary*, char* err, size_t errSize) {
    if (err && errSize) snprintf(err, errSize, "not available in the test");
    return false;
}
bool write_linux_assets(const char*, const char*, const char*, char* err, size_t errSize) {
    if (err && errSize) snprintf(err, errSize, "not available in the test");
    return false;
}
#endif
