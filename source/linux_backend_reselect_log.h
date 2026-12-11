// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Logging for linux_backend_select_target()'s same-adapter fast path.
//
// Every daemon state read that names a GPU re-selects it.  A client poll
// carries no stored UUID, so the fast path proves nothing new on each of them,
// yet it logged `restore identity uuid=fallback` once per request (about once
// a second while the TUI is open), which also read like a failed identity
// check.  The two callers are now told apart:
//   - with a stored UUID (automatic restore, fan-ownership recovery) the line
//     is a restore decision and logs in full every time, as before;
//   - without one, the line is routine: the first re-selection and every
//     change of whether the live UUID was readable log at once, and repeats
//     are summarized per interval (debug_log_steady_state_policy.h).
// linux_backend_shutdown() clears the binding on every rebind, re-init and
// daemon exit, so it reports the pending repeat count first.
// The caller serializes `tracker` (one per GPU binding, reset on rebind).
#ifndef GREEN_CURVE_LINUX_BACKEND_RESELECT_LOG_H
#define GREEN_CURVE_LINUX_BACKEND_RESELECT_LOG_H

#include "debug_log_steady_state_policy.h"

#include <stdio.h>

typedef void (*LinuxReselectLogEmit)(void* ctx, const char* line);

static inline void linux_backend_log_same_adapter_reselect(
    gc_log_steady::Tracker* tracker, bool storedUuidValid, bool observedUuidValid,
    unsigned long long nowMs, LinuxReselectLogEmit emit, void* ctx) {
    if (!emit) return;
    char line[192];
    if (storedUuidValid) {
        snprintf(line, sizeof(line),
            "linux_backend: restore identity uuid=%s stored=1 observed=%d\n",
            observedUuidValid ? "matched" : "fallback", observedUuidValid ? 1 : 0);
        emit(ctx, line);
        return;
    }
    char key[gc_log_steady::kKeyBytes];
    snprintf(key, sizeof(key), "stored=0 observed=%d", observedUuidValid ? 1 : 0);
    // Linux has no per-tick verbose mode, so repeats are always summarized.
    const gc_log_steady::Decision d =
        gc_log_steady::observe(tracker, key, nowMs, 0, false);
    if (gc_log_steady::wants_summary(d)) {
        snprintf(line, sizeof(line),
            "linux_backend: same-adapter re-selection %s repeated n=%llu windowS=%llu\n",
            d.action == gc_log_steady::LOG_CHANGE ? "previous" : "unchanged",
            d.pending.count, d.pending.elapsedMs / 1000ull);
        emit(ctx, line);
    }
    if (gc_log_steady::wants_full_line(d)) {
        snprintf(line, sizeof(line),
            "linux_backend: same adapter re-selected without a stored UUID "
            "(live uuid %s); repeats summarized\n",
            observedUuidValid ? "readable" : "unreadable");
        emit(ctx, line);
    }
}

// Reports the pending repeat count of a binding that is about to be cleared and
// empties the tracker.  Nothing when no repeat is pending, so discarding a
// state that never served a poll stays silent.
static inline void linux_backend_flush_same_adapter_reselect(
    gc_log_steady::Tracker* tracker, unsigned long long nowMs,
    LinuxReselectLogEmit emit, void* ctx) {
    if (!tracker || !emit) return;
    if (tracker->window.count > 0) {
        char line[192];
        snprintf(line, sizeof(line),
            "linux_backend: same-adapter re-selection final repeated n=%llu windowS=%llu\n",
            tracker->window.count, (nowMs - tracker->windowStartMs) / 1000ull);
        emit(ctx, line);
    }
    *tracker = gc_log_steady::Tracker{};
}

#endif // GREEN_CURVE_LINUX_BACKEND_RESELECT_LOG_H
