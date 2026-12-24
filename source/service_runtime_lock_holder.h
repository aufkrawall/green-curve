// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Who holds the Windows service's runtime lock, and since when.
//
// A state read that cannot take the lock within its budget serves cached
// state. It used to log "runtime lock busy (recovery reapply in progress)" for
// every such miss. That was a guess, and it was wrong whenever anything else
// held the lock: on 2026-12-24 a fan pulse was stuck in nvml.dll while the
// driver reset the GPU, and no recovery had run at all. Each holder now says
// who it is when it takes the lock, so a miss (and the wedge watchdog) can log
// what is known instead of a cause nobody checked.
//
// One writer at a time: only the thread that owns the mutex publishes or
// clears the record, so the mutex itself orders successive writers. Readers
// (a pipe thread whose wait expired, the main-thread watchdog) take no lock.
// The sequence is odd while a write is under way and changes with every write,
// so a read that sees the same even sequence before and after the fields is
// consistent. A read that is not says so ("changing hands") instead of
// retrying in a loop: the caller is already late, and a log line is all it
// needs.
//
// Host-neutral and clock-free (the caller passes its tick) so the regression
// harness can drive it on either host. Both toolchains are GCC/Clang, so the
// fields use the sequentially consistent __atomic builtins (platform.h does
// the same for its Linux counters); none of them needs libatomic.

#ifndef GREEN_CURVE_SERVICE_RUNTIME_LOCK_HOLDER_H
#define GREEN_CURVE_SERVICE_RUNTIME_LOCK_HOLDER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// The command ids. Like every includer of it, a translation unit brings the
// core types first (the harness via fan_curve.h; the service via main.cpp).
#include "service_protocol.h"

struct ServiceRuntimeLockHolderRecord {
    uint32_t sequence;
    // Zero while nobody holds the lock (no Windows thread has id 0).
    uint32_t threadId;
    // A string literal naming the holder, or null for a thread nobody named.
    const char* role;
    alignas(8) uint64_t acquiredMs;
};

struct ServiceRuntimeLockHolderView {
    // False when a write was under way or completed during the read; the
    // other fields are then zero.
    bool consistent;
    bool held;
    const char* role;
    uint32_t threadId;
    uint64_t acquiredMs;
};

// The two halves of a write, separate so a test can read in between.
static inline void service_runtime_lock_holder_begin_write(
    ServiceRuntimeLockHolderRecord* record) {
    __atomic_fetch_add(&record->sequence, 1u, __ATOMIC_SEQ_CST);
}

static inline void service_runtime_lock_holder_end_write(
    ServiceRuntimeLockHolderRecord* record) {
    __atomic_fetch_add(&record->sequence, 1u, __ATOMIC_SEQ_CST);
}

// Called by the new owner, with the mutex held, on its outermost acquisition.
static inline void service_runtime_lock_holder_publish(
    ServiceRuntimeLockHolderRecord* record, const char* role,
    uint32_t threadId, uint64_t nowMs) {
    if (!record) return;
    service_runtime_lock_holder_begin_write(record);
    __atomic_store_n(&record->role, role, __ATOMIC_SEQ_CST);
    __atomic_store_n(&record->threadId, threadId, __ATOMIC_SEQ_CST);
    __atomic_store_n(&record->acquiredMs, nowMs, __ATOMIC_SEQ_CST);
    service_runtime_lock_holder_end_write(record);
}

// Called by the owner, with the mutex still held, on its final release.
static inline void service_runtime_lock_holder_clear(
    ServiceRuntimeLockHolderRecord* record) {
    service_runtime_lock_holder_publish(record, nullptr, 0, 0);
}

static inline ServiceRuntimeLockHolderView service_runtime_lock_holder_read(
    const ServiceRuntimeLockHolderRecord* record) {
    ServiceRuntimeLockHolderView view = {};
    if (!record) return view;
    const uint32_t before = __atomic_load_n(&record->sequence, __ATOMIC_SEQ_CST);
    const char* role = __atomic_load_n(&record->role, __ATOMIC_SEQ_CST);
    const uint32_t threadId = __atomic_load_n(&record->threadId, __ATOMIC_SEQ_CST);
    const uint64_t acquiredMs = __atomic_load_n(&record->acquiredMs, __ATOMIC_SEQ_CST);
    const uint32_t after = __atomic_load_n(&record->sequence, __ATOMIC_SEQ_CST);
    if ((before & 1u) != 0 || before != after) return view;
    view.consistent = true;
    view.held = threadId != 0;
    if (view.held) {
        view.role = role;
        view.threadId = threadId;
        view.acquiredMs = acquiredMs;
    }
    return view;
}

// "fan pulse tid=5232 for 1950 ms". A stamp newer than `nowMs` (taken by the
// holder after the reader read its clock) is a hold of 0 ms, never negative.
static inline void service_runtime_lock_holder_describe(char* out,
    size_t outSize, const ServiceRuntimeLockHolderView& view, uint64_t nowMs) {
    if (!out || outSize == 0) return;
    if (!view.consistent) {
        snprintf(out, outSize, "changing hands");
        return;
    }
    if (!view.held) {
        snprintf(out, outSize, "none");
        return;
    }
    const unsigned long long heldMs = view.acquiredMs != 0 &&
            view.acquiredMs <= nowMs
        ? (unsigned long long)(nowMs - view.acquiredMs) : 0ull;
    snprintf(out, outSize, "%s tid=%lu for %llu ms",
        view.role && view.role[0] ? view.role : "unnamed thread",
        (unsigned long)view.threadId, heldMs);
}

// The line a state read logs when the lock stayed busy for its whole budget.
// `holder` is read AFTER the wait, so it names who still has the lock. "none"
// means it was released between the timeout and the read; the read still
// falls back, because it gave up first. `fallback` is what the caller does
// instead ("serving cached telemetry", "refusing the capture").
static inline void service_state_read_format_lock_busy(char* out,
    size_t outSize, const char* logPrefix, unsigned long long waitedMs,
    unsigned int budgetMs, const ServiceRuntimeLockHolderView& holder,
    uint64_t nowMs, const char* fallback) {
    if (!out || outSize == 0) return;
    char holderText[128] = {};
    service_runtime_lock_holder_describe(holderText, sizeof(holderText),
        holder, nowMs);
    snprintf(out, outSize,
        "%s: runtime lock not acquired after %llu ms (budget %u ms; holder: %s%s), %s\n",
        logPrefix && logPrefix[0] ? logPrefix : "service state read",
        waitedMs, budgetMs, holderText,
        holder.consistent && !holder.held
            ? ", released after the wait ended" : "",
        fallback && fallback[0] ? fallback : "serving cached state");
}

// The name a pipe request holds the lock under. Static strings only: the
// record keeps the pointer.
static inline const char* service_runtime_lock_role_for_command(
    unsigned int command) {
    switch (command) {
        case SERVICE_CMD_PING: return "pipe ping";
        case SERVICE_CMD_GET_SNAPSHOT: return "pipe snapshot read";
        case SERVICE_CMD_GET_TELEMETRY: return "pipe telemetry read";
        case SERVICE_CMD_APPLY: return "pipe apply";
        case SERVICE_CMD_RESET: return "pipe reset";
        case SERVICE_CMD_GET_ACTIVE_DESIRED: return "pipe active-intent read";
        case SERVICE_CMD_WRITE_LOG_SNAPSHOT:
        case SERVICE_CMD_WRITE_JSON_SNAPSHOT:
        case SERVICE_CMD_WRITE_PROBE_REPORT: return "pipe diagnostics file";
        case SERVICE_CMD_LOGON_HANDOFF: return "pipe logon handoff";
        case SERVICE_CMD_GET_OPERATION_RESULT: return "pipe operation result";
        case SERVICE_CMD_GET_UPDATE_STATE:
        case SERVICE_CMD_CHECK_FOR_UPDATE:
        case SERVICE_CMD_INSTALL_UPDATE:
        case SERVICE_CMD_SET_UPDATE_POLICY: return "pipe update command";
        case SERVICE_CMD_CAPTURE_CURRENT: return "pipe capture";
        default: return "pipe request";
    }
}

#endif
