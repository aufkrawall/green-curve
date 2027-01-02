// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Which locks a simulated process holds, and what it must not do under them.
#pragma once

#include <cstdio>

namespace gc_sim {

// Dynamic lock-order & VEH safety oracle. Tracks acquired locks on the current
// thread and asserts strict lock order + zero driver/disk calls under LOCK_APP.
enum SimLockId : int {
    SIM_LOCK_DISPATCH = 1,
    SIM_LOCK_RUNTIME = 2,
    SIM_LOCK_CONFIG = 3,
    SIM_LOCK_APP = 4,
    SIM_LOCK_FAN_WAKE = 5,
    SIM_LOCK_UPDATE_STATE = 6,
    // Linux daemon lock sits below FAN_WAKE (matching real linux_daemon.cpp);
    // disk/driver calls are intentionally permitted under DAEMON, never under
    // APP or FAN_WAKE.
    SIM_LOCK_DAEMON = 2,
};

// A counter several threads of the service may raise at once.
struct SharedCount {
    int value = 0;
    SharedCount() = default;
    SharedCount(const SharedCount& other) : value((int)other) {}
    SharedCount& operator=(const SharedCount& other) { return *this = (int)other; }
    SharedCount& operator=(int v) { __atomic_store_n(&value, v, __ATOMIC_RELEASE); return *this; }
    SharedCount& operator++() { __atomic_fetch_add(&value, 1, __ATOMIC_ACQ_REL); return *this; }
    operator int() const { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }
};

struct LockOrderOracle {
    // Which locks a thread holds belongs to that thread; the findings are shared.
    static inline thread_local int stack[16] = {};
    static inline thread_local int depth = 0;
    SharedCount inversionCount, driverCallUnderAppLockCount, diskIoUnderAppLockCount;
    char firstViolation[192] = {};
    int described = 0;  // the first finding owns the text; counts are raised after it

    void reset() { *this = LockOrderOracle{}; depth = 0; }

    void note_violation(const char* msg) {
        if (msg && !__atomic_exchange_n(&described, 1, __ATOMIC_ACQ_REL)) {
            std::snprintf(firstViolation, sizeof(firstViolation), "%s", msg);
        }
    }

    void acquire(SimLockId id) {
        for (int i = 0; i < depth; ++i) {
            if (stack[i] == (int)id) {
                // Re-entrant acquisition of the same lock is allowed for CS/mutex.
                if (depth < 16) stack[depth++] = (int)id;
                return;
            }
            // Enforce strict hierarchy: DISPATCH < RUNTIME < CONFIG < APP < FAN_WAKE.
            if (stack[i] > (int)id) {
                char buf[192] = {};
                std::snprintf(buf, sizeof(buf),
                              "lock-order inversion: acquiring lock %d while holding lock %d",
                              (int)id, stack[i]);
                note_violation(buf);
                ++inversionCount;
            }
        }
        if (depth < 16) stack[depth++] = (int)id;
    }

    void release(SimLockId id) {
        for (int i = depth - 1; i >= 0; --i) {
            if (stack[i] == (int)id) {
                for (int j = i; j + 1 < depth; ++j) stack[j] = stack[j + 1];
                --depth;
                return;
            }
        }
    }

    bool holding(SimLockId id) const {
        for (int i = 0; i < depth; ++i) {
            if (stack[i] == (int)id) return true;
        }
        return false;
    }

    void check_driver_call(const char* apiName) {
        if (holding(SIM_LOCK_APP)) {
            char buf[192] = {};
            std::snprintf(buf, sizeof(buf),
                          "VEH safety violation: driver call '%s' while holding appLock",
                          apiName ? apiName : "?");
            note_violation(buf);
            ++driverCallUnderAppLockCount;
        }
    }

    void check_disk_io(const char* opName) {
        if (holding(SIM_LOCK_APP) || holding(SIM_LOCK_FAN_WAKE)) {
            char buf[192] = {};
            std::snprintf(buf, sizeof(buf),
                          "blocking I/O violation: disk op '%s' while holding appLock/fanWake",
                          opName ? opName : "?");
            note_violation(buf);
            ++diskIoUnderAppLockCount;
        }
    }
};

}  // namespace gc_sim
