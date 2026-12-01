// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Repeat suppression for the daemon's per-connection peer line.
//
// Every client request is one socket connection, and an open TUI or GUI polls
// state about once a second, so logging `daemon: connection from pid=...` for
// each of them wrote thousands of identical lines per hour to the journal and
// the daemon debug log.  The peer (pid, uid, primary gid) is the state key:
//   - the first connection from a peer logs in full, in the historical format;
//   - repeats are counted per peer, and one `steady` summary per interval
//     reports the count and the gap between connections;
//   - a peer that has not connected for a whole interval is retired with an
//     `idle` summary, so its next connection logs in full again;
//   - the table is bounded: a new peer arriving at a full table evicts the
//     least recently seen one with an `evicted` summary;
//   - `daemon_peer_log_flush()` reports every pending count at shutdown.
// No count is ever dropped silently.  Admission refusals, transport faults and
// request outcomes keep their own unthrottled lines.
//
// The table holds no lock: the daemon's single accept loop owns it.
#ifndef GREEN_CURVE_LINUX_DAEMON_PEER_LOG_H
#define GREEN_CURVE_LINUX_DAEMON_PEER_LOG_H

#include <stdio.h>
#include <string.h>

enum : unsigned long long {
    DAEMON_PEER_LOG_INTERVAL_MS = 10ull * 60ull * 1000ull,
};

enum {
    DAEMON_PEER_LOG_SLOTS = 8,
    DAEMON_PEER_LOG_LINE_BYTES = 256,
};

struct DaemonPeerId {
    int pid;
    int uid;
    int gid;
};

struct DaemonPeerLogSlot {
    bool used;
    DaemonPeerId peer;
    unsigned long long lastMs;
    unsigned long long windowStartMs;
    // Repeats since the last line logged for this peer, and the gaps between
    // consecutive connections inside that window.
    unsigned long long count;
    unsigned long long minGapMs;
    unsigned long long maxGapMs;
    unsigned long long lastGapMs;
};

struct DaemonPeerLog {
    DaemonPeerLogSlot slots[DAEMON_PEER_LOG_SLOTS];
};

typedef void (*DaemonPeerLogEmit)(void* ctx, const char* line);

static inline bool daemon_peer_id_equal(const DaemonPeerId& a, const DaemonPeerId& b) {
    return a.pid == b.pid && a.uid == b.uid && a.gid == b.gid;
}

static inline void daemon_peer_log_emit_line(DaemonPeerLogEmit emit, void* ctx,
                                             const char* line) {
    if (emit && line) emit(ctx, line);
}

// "daemon: connections from pid=<p> uid=<u> primary_gid=<g> <why> n=<count>
// windowS=<s> gapMs=<min>..<max> last=<last>".  Nothing when no repeat is
// pending.
static inline void daemon_peer_log_summary(const DaemonPeerLogSlot& slot, const char* why,
                                           DaemonPeerLogEmit emit, void* ctx) {
    if (!slot.used || slot.count == 0) return;
    const unsigned long long windowMs = slot.lastMs >= slot.windowStartMs
        ? slot.lastMs - slot.windowStartMs : 0;
    char line[DAEMON_PEER_LOG_LINE_BYTES];
    snprintf(line, sizeof(line),
        "daemon: connections from pid=%d uid=%d primary_gid=%d %s n=%llu "
        "windowS=%llu gapMs=%llu..%llu last=%llu\n",
        slot.peer.pid, slot.peer.uid, slot.peer.gid, why ? why : "steady",
        slot.count, windowMs / 1000ull, slot.minGapMs, slot.maxGapMs, slot.lastGapMs);
    daemon_peer_log_emit_line(emit, ctx, line);
}

static inline bool daemon_peer_log_slot_idle(const DaemonPeerLogSlot& slot,
                                             unsigned long long nowMs,
                                             unsigned long long intervalMs) {
    // A clock that reads earlier than the last connection is not idleness.
    return slot.used && nowMs >= slot.lastMs && nowMs - slot.lastMs >= intervalMs;
}

// Retires every peer that has been silent for a whole interval.  Called on
// each connection and on the accept loop's watchdog wakeups, so a client that
// quit reports its final count within about one interval.  Returns how many
// peers were retired.
static inline unsigned int daemon_peer_log_sweep(
    DaemonPeerLog* log, unsigned long long nowMs, DaemonPeerLogEmit emit, void* ctx,
    unsigned long long intervalMs = DAEMON_PEER_LOG_INTERVAL_MS) {
    if (!log) return 0;
    unsigned int retired = 0;
    for (DaemonPeerLogSlot& slot : log->slots) {
        if (!daemon_peer_log_slot_idle(slot, nowMs, intervalMs)) continue;
        daemon_peer_log_summary(slot, "idle", emit, ctx);
        memset(&slot, 0, sizeof(slot));
        ++retired;
    }
    return retired;
}

// Records one accepted connection from `peer`.
static inline void daemon_peer_log_observe(
    DaemonPeerLog* log, const DaemonPeerId& peer, unsigned long long nowMs,
    DaemonPeerLogEmit emit, void* ctx,
    unsigned long long intervalMs = DAEMON_PEER_LOG_INTERVAL_MS) {
    char line[DAEMON_PEER_LOG_LINE_BYTES];
    if (!log) {
        snprintf(line, sizeof(line), "daemon: connection from pid=%d uid=%d primary_gid=%d\n",
                 peer.pid, peer.uid, peer.gid);
        daemon_peer_log_emit_line(emit, ctx, line);
        return;
    }
    daemon_peer_log_sweep(log, nowMs, emit, ctx, intervalMs);
    DaemonPeerLogSlot* oldest = nullptr;
    DaemonPeerLogSlot* freeSlot = nullptr;
    for (DaemonPeerLogSlot& slot : log->slots) {
        if (!slot.used) {
            if (!freeSlot) freeSlot = &slot;
            continue;
        }
        if (daemon_peer_id_equal(slot.peer, peer)) {
            const unsigned long long gap = nowMs >= slot.lastMs ? nowMs - slot.lastMs : 0;
            if (slot.count == 0 || gap < slot.minGapMs) slot.minGapMs = gap;
            if (slot.count == 0 || gap > slot.maxGapMs) slot.maxGapMs = gap;
            slot.lastGapMs = gap;
            slot.lastMs = nowMs;
            ++slot.count;
            if (nowMs >= slot.windowStartMs && nowMs - slot.windowStartMs >= intervalMs) {
                daemon_peer_log_summary(slot, "steady", emit, ctx);
                slot.windowStartMs = nowMs;
                slot.count = 0;
                slot.minGapMs = slot.maxGapMs = slot.lastGapMs = 0;
            }
            return;
        }
        if (!oldest || slot.lastMs < oldest->lastMs) oldest = &slot;
    }
    DaemonPeerLogSlot* target = freeSlot;
    if (!target) {
        target = oldest;
        daemon_peer_log_summary(*target, "evicted", emit, ctx);
    }
    memset(target, 0, sizeof(*target));
    target->used = true;
    target->peer = peer;
    target->lastMs = nowMs;
    target->windowStartMs = nowMs;
    snprintf(line, sizeof(line),
        "daemon: connection from pid=%d uid=%d primary_gid=%d "
        "(new peer; repeats summarized)\n",
        peer.pid, peer.uid, peer.gid);
    daemon_peer_log_emit_line(emit, ctx, line);
}

// Reports every pending repeat count, e.g. when the accept loop ends.
static inline void daemon_peer_log_flush(DaemonPeerLog* log, DaemonPeerLogEmit emit,
                                         void* ctx) {
    if (!log) return;
    for (DaemonPeerLogSlot& slot : log->slots) {
        daemon_peer_log_summary(slot, "final", emit, ctx);
        memset(&slot, 0, sizeof(slot));
    }
}

#endif // GREEN_CURVE_LINUX_DAEMON_PEER_LOG_H
