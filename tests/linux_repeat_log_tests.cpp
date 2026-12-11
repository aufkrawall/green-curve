// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Repeat suppression for the Linux daemon's per-request lines: the peer
// connection line (linux_daemon_peer_log.h) and the same-adapter re-selection
// line (linux_backend_reselect_log.h).  A client polling once a second used to
// add one of each per request.
#include "linux_daemon_peer_log.h"
#include "linux_backend_reselect_log.h"

#include <cstdio>
#include <cstring>

namespace linux_repeat_log_fixture {
static char g_log[8192] = {};
static int g_lines = 0;
static void capture(void*, const char* line) {
    const size_t used = std::strlen(g_log);
    if (used < sizeof(g_log)) std::snprintf(g_log + used, sizeof(g_log) - used, "%s", line);
    ++g_lines;
}
static void clear_log() {
    g_log[0] = '\0';
    g_lines = 0;
}
static bool has(const char* text) { return std::strstr(g_log, text) != nullptr; }
}  // namespace linux_repeat_log_fixture

static int run_peer_log_cases() {
    using namespace linux_repeat_log_fixture;
    const unsigned long long interval = DAEMON_PEER_LOG_INTERVAL_MS;
    DaemonPeerLog log = {};
    const DaemonPeerId tui = {2224, 1000, 1000};
    const DaemonPeerId gui = {3000, 1000, 1000};

    // The first connection from a peer logs in full, in the historical shape.
    clear_log();
    daemon_peer_log_observe(&log, tui, 1000, capture, nullptr);
    if (g_lines != 1 || !has("daemon: connection from pid=2224 uid=1000 primary_gid=1000 "))
        return 14900;

    // A 1 Hz poll stays silent inside the interval.
    clear_log();
    for (unsigned long long t = 2000; t < 1000 + interval; t += 1000)
        daemon_peer_log_observe(&log, tui, t, capture, nullptr);
    if (g_lines != 0) return 14901;

    // The interval closes with one summary carrying the count and the gaps.
    daemon_peer_log_observe(&log, tui, 1000 + interval, capture, nullptr);
    if (g_lines != 1 || !has("pid=2224 uid=1000 primary_gid=1000 steady n=600 windowS=600 "
                             "gapMs=1000..1000 last=1000"))
        return 14902;

    // A second client interleaving with the first logs once and does not
    // flush the first peer's window (one shared key would log every switch).
    clear_log();
    daemon_peer_log_observe(&log, gui, 2000 + interval, capture, nullptr);
    daemon_peer_log_observe(&log, tui, 2500 + interval, capture, nullptr);
    daemon_peer_log_observe(&log, gui, 3000 + interval, capture, nullptr);
    daemon_peer_log_observe(&log, tui, 3500 + interval, capture, nullptr);
    if (g_lines != 1 || !has("connection from pid=3000 ")) return 14903;

    // A peer silent for a whole interval is retired with its final count on
    // the next sweep, and its next connection logs in full again.
    clear_log();
    if (daemon_peer_log_sweep(&log, 3500 + 2 * interval, capture, nullptr) != 2 ||
        g_lines != 2 || !has("pid=2224 uid=1000 primary_gid=1000 idle n=2 windowS=2 ") ||
        !has("pid=3000 uid=1000 primary_gid=1000 idle n=1 windowS=1 "))
        return 14904;
    clear_log();
    daemon_peer_log_observe(&log, tui, 4000 + 2 * interval, capture, nullptr);
    if (g_lines != 1 || !has("connection from pid=2224 ")) return 14905;

    // A peer that only connected once is retired without a summary line.
    clear_log();
    if (daemon_peer_log_sweep(&log, 4000 + 3 * interval, capture, nullptr) != 1 || g_lines)
        return 14906;

    // A full table evicts the least recently seen peer with its count; no
    // count is dropped silently.
    std::memset(&log, 0, sizeof(log));
    for (int i = 0; i < DAEMON_PEER_LOG_SLOTS; ++i) {
        const DaemonPeerId p = {100 + i, 1000, 1000};
        daemon_peer_log_observe(&log, p, 10 + (unsigned long long)i, capture, nullptr);
        daemon_peer_log_observe(&log, p, 20 + (unsigned long long)i, capture, nullptr);
    }
    clear_log();
    const DaemonPeerId newcomer = {999, 1000, 1000};
    daemon_peer_log_observe(&log, newcomer, 100, capture, nullptr);
    if (g_lines != 2 || !has("pid=100 uid=1000 primary_gid=1000 evicted n=1 ") ||
        !has("connection from pid=999 "))
        return 14907;

    // The same pid under another uid or group is another peer.
    clear_log();
    const DaemonPeerId otherUid = {101, 0, 0};
    daemon_peer_log_observe(&log, otherUid, 110, capture, nullptr);
    if (g_lines != 2 || !has("connection from pid=101 uid=0 primary_gid=0 ")) return 14908;

    // Shutdown flushes every pending count and empties the table.
    clear_log();
    daemon_peer_log_flush(&log, capture, nullptr);
    if (g_lines != DAEMON_PEER_LOG_SLOTS - 2 || !has(" final n=1 ")) return 14909;
    for (const DaemonPeerLogSlot& slot : log.slots)
        if (slot.used) return 14909;

    // A clock reading earlier than the last connection neither retires a
    // peer nor closes its window.
    std::memset(&log, 0, sizeof(log));
    daemon_peer_log_observe(&log, tui, 5000, capture, nullptr);
    clear_log();
    if (daemon_peer_log_sweep(&log, 4000, capture, nullptr) != 0) return 14910;
    daemon_peer_log_observe(&log, tui, 4000, capture, nullptr);
    if (g_lines != 0 || log.slots[0].count != 1 || log.slots[0].lastGapMs != 0) return 14910;

    // Without a table every connection logs (the historical contract).
    clear_log();
    daemon_peer_log_observe(nullptr, tui, 1, capture, nullptr);
    daemon_peer_log_observe(nullptr, tui, 2, capture, nullptr);
    if (g_lines != 2 ||
        std::strcmp(g_log, "daemon: connection from pid=2224 uid=1000 primary_gid=1000\n"
                           "daemon: connection from pid=2224 uid=1000 primary_gid=1000\n"))
        return 14911;
    return 0;
}

static int run_reselect_log_cases() {
    using namespace linux_repeat_log_fixture;
    const unsigned long long interval = gc_log_steady::kSummaryIntervalMs;
    gc_log_steady::Tracker tracker = {};

    // A routine re-selection (client poll, no stored UUID) logs once, without
    // the old "restore identity uuid=fallback" wording.
    clear_log();
    linux_backend_log_same_adapter_reselect(&tracker, false, true, 1000, capture, nullptr);
    if (g_lines != 1 ||
        !has("linux_backend: same adapter re-selected without a stored UUID (live uuid readable)") ||
        has("restore identity"))
        return 14912;

    // Repeats stay silent until the interval closes with one summary.
    clear_log();
    for (unsigned long long t = 2000; t < 1000 + interval; t += 1000)
        linux_backend_log_same_adapter_reselect(&tracker, false, true, t, capture, nullptr);
    if (g_lines != 0) return 14913;
    linux_backend_log_same_adapter_reselect(&tracker, false, true, 1000 + interval, capture,
                                            nullptr);
    if (g_lines != 1 ||
        !has("linux_backend: same-adapter re-selection unchanged repeated n=600 windowS=600"))
        return 14914;

    // The live UUID becoming unreadable is a change: the previous count is
    // flushed and the new state logs at once.
    clear_log();
    linux_backend_log_same_adapter_reselect(&tracker, false, true, 2000 + interval, capture,
                                            nullptr);
    linux_backend_log_same_adapter_reselect(&tracker, false, false, 3000 + interval, capture,
                                            nullptr);
    if (g_lines != 2 || !has("re-selection previous repeated n=1 windowS=2") ||
        !has("(live uuid unreadable)"))
        return 14915;

    // A restore with a stored UUID is a decision and logs every time.
    clear_log();
    linux_backend_log_same_adapter_reselect(&tracker, true, true, 4000 + interval, capture,
                                            nullptr);
    linux_backend_log_same_adapter_reselect(&tracker, true, true, 5000 + interval, capture,
                                            nullptr);
    linux_backend_log_same_adapter_reselect(&tracker, true, false, 6000 + interval, capture,
                                            nullptr);
    if (g_lines != 3 ||
        std::strcmp(g_log,
            "linux_backend: restore identity uuid=matched stored=1 observed=1\n"
            "linux_backend: restore identity uuid=matched stored=1 observed=1\n"
            "linux_backend: restore identity uuid=fallback stored=1 observed=0\n"))
        return 14916;

    // Restore lines do not disturb the routine window.
    clear_log();
    linux_backend_log_same_adapter_reselect(&tracker, false, false, 7000 + interval, capture,
                                            nullptr);
    if (g_lines != 0 || tracker.window.count != 1) return 14917;

    // A rebind builds a zeroed LinuxGpuState: the first routine re-selection
    // logs again.  Invalidating a live tracker instead flushes its count first.
    gc_log_steady::Tracker rebound = {};
    clear_log();
    linux_backend_log_same_adapter_reselect(&rebound, false, false, 8000 + interval, capture,
                                            nullptr);
    if (g_lines != 1 || !has("(live uuid unreadable)")) return 14918;
    gc_log_steady::invalidate(&tracker);
    clear_log();
    linux_backend_log_same_adapter_reselect(&tracker, false, false, 9000 + interval, capture,
                                            nullptr);
    if (g_lines != 2 || !has("re-selection previous repeated n=1 ") ||
        !has("(live uuid unreadable)"))
        return 14918;

    // No sink: nothing is formatted and the tracker is left alone.
    gc_log_steady::Tracker untouched = {};
    linux_backend_log_same_adapter_reselect(&untouched, false, true, 1, nullptr, nullptr);
    if (untouched.haveKey) return 14919;

    // Clearing a binding (rebind, re-init, daemon exit) reports the pending
    // count once and empties the tracker.
    gc_log_steady::Tracker closing = {};
    for (unsigned long long t = 1000; t <= 8000; t += 1000)
        linux_backend_log_same_adapter_reselect(&closing, false, true, t, capture, nullptr);
    clear_log();
    linux_backend_flush_same_adapter_reselect(&closing, 9000, capture, nullptr);
    if (g_lines != 1 ||
        std::strcmp(g_log,
            "linux_backend: same-adapter re-selection final repeated n=7 windowS=8\n") ||
        closing.haveKey || closing.window.count)
        return 14920;
    clear_log();
    linux_backend_flush_same_adapter_reselect(&closing, 10000, capture, nullptr);
    if (g_lines != 0) return 14920;

    // No pending repeat (a discarded replacement, a single poll, a window just
    // summarized): silent.
    gc_log_steady::Tracker single = {};
    linux_backend_flush_same_adapter_reselect(&single, 1, capture, nullptr);
    if (g_lines != 0) return 14921;
    linux_backend_log_same_adapter_reselect(&single, false, true, 1, capture, nullptr);
    linux_backend_log_same_adapter_reselect(&single, false, true, 1 + interval, capture, nullptr);
    clear_log();
    linux_backend_flush_same_adapter_reselect(&single, 2 + interval, capture, nullptr);
    linux_backend_flush_same_adapter_reselect(nullptr, 2 + interval, capture, nullptr);
    if (g_lines != 0) return 14921;
    return 0;
}

int run_linux_repeat_log_tests() {
    if (int failure = run_peer_log_cases()) return failure;
    return run_reselect_log_cases();
}
