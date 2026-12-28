// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Normalizes internal regression diagnostic codes into reliable process exit
// statuses. On POSIX systems main() return values are truncated to the low 8
// bits (rc & 0xFF), so any assertion code divisible by 256 (such as 15616 or
// 15872) silently exits 0 and lets CI treat a failure as a pass.

#ifndef GREEN_CURVE_TESTS_TEST_EXIT_STATUS_H
#define GREEN_CURVE_TESTS_TEST_EXIT_STATUS_H

#include <stdio.h>

#if !defined(_WIN32)
#include "posix_test_environment.h"
#endif

static inline int gc_test_exit_code(int diagnosticCode, const char* label = nullptr) {
    if (diagnosticCode == 0) return 0;
#if !defined(_WIN32)
    if (diagnosticCode == GC_TEST_EXIT_ENVIRONMENT_BLOCKED)
        return GC_TEST_EXIT_ENVIRONMENT_BLOCKED;
    const int low8 = diagnosticCode & 0xFF;
    // Keep ordinary small codes (1..119) verbatim; avoid 0, reserved 120, and
    // shell/signal exit codes >= 126.
    int normalized = (diagnosticCode > 0 && diagnosticCode < 120)
        ? diagnosticCode
        : (low8 > 0 && low8 < 120 ? low8 : 1);
    if (normalized == 0 || normalized == GC_TEST_EXIT_ENVIRONMENT_BLOCKED)
        normalized = 1;
    fprintf(stderr, "%sfailed with diagnostic code %d (normalized exit status %d)\n",
            (label && label[0]) ? label : "", diagnosticCode, normalized);
    return normalized;
#else
    if (diagnosticCode > 0) return diagnosticCode;
    fprintf(stderr, "%sfailed with diagnostic code %d (normalized exit status 1)\n",
            (label && label[0]) ? label : "", diagnosticCode);
    return 1;
#endif
}

#endif  // GREEN_CURVE_TESTS_TEST_EXIT_STATUS_H
