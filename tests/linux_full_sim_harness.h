// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated Linux headless simulation harness: compiles and executes the REAL
// linux_backend.cpp, linux_daemon.cpp, linux_fan_runtime.h,
// linux_fan_ownership.h, linux_boot_end_runtime.h, linux_auto_restore_runtime.h,
// and linux_standby_fan_stash.h against VirtualOsWorld + deterministic lockstep
// virtual-clock fan worker + real-schema fault-injectable persistence.
// Zero sleeps, zero real GPU/driver libraries, zero host filesystem mutation.

#ifndef GREEN_CURVE_TESTS_LINUX_FULL_SIM_HARNESS_H
#define GREEN_CURVE_TESTS_LINUX_FULL_SIM_HARNESS_H

#if !defined(_WIN32)

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"
#include "linux_daemon_state.h"
#include "linux_debug_log.h"
#include "platform.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>

namespace linux_sim_rt {

// Virtual in-memory persistence store exercising real record layouts,
// checksums, and validators, plus deterministic fault injection.
struct VirtualDiskStore {
    bool hasState = false;
    LinuxDaemonStateRecord state{};
    bool hasOperation = false;
    LinuxDaemonOperationRecord operation{};
    bool hasStartup = false;
    LinuxDaemonStartupRecord startup{};
    bool hasGuard = false;
    LinuxAutoRestoreGuard guard{};
    bool guardCorrupt = false;
    bool hasBootEnd = false;
    LinuxBootEndRecord bootEnd{};
    bool bootEndCorrupt = false;
    bool hasFanMarker = false;
    LinuxFanOwnershipMarker fanMarker{};
    bool fanMarkerCorrupt = false;

    // Injectable failures.
    bool failActiveStore = false;
    bool failPreparedStore = false;
    bool failUncertainStore = false;
    bool failStateRemove = false;
    bool failGuardStore = false;
    bool failBootEndStore = false;
    bool failFanMarkerStore = false;

    // Audit counters.
    int stateStoreCalls = 0;
    int activeStoresAfterFailedRollback = 0;

    void reset() { *this = VirtualDiskStore{}; }
};

struct SimLogRing {
    static constexpr int kLines = 32;
    char lines[kLines][256] = {};
    int head = 0;
    int count = 0;
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;  // the daemon's threads all log
    void reset() {
        pthread_mutex_lock(&mutex);
        head = 0; count = 0;
        pthread_mutex_unlock(&mutex);
    }
    void push(const char* s) {
        if (!s || !s[0]) return;
        pthread_mutex_lock(&mutex);
        std::snprintf(lines[head], sizeof(lines[head]), "%s", s);
        head = (head + 1) % kLines;
        if (count < kLines) ++count;
        pthread_mutex_unlock(&mutex);
    }
    void dump(FILE* out) const {
        const int start = (head - count + kLines) % kLines;
        for (int i = 0; i < count; ++i) {
            std::fprintf(out, "  [dlog] %s", lines[(start + i) % kLines]);
        }
    }
};

inline SimLogRing& log_ring() {
    static SimLogRing r;
    return r;
}

inline VirtualDiskStore& disk() {
    static VirtualDiskStore s;
    return s;
}

// Deterministic lockstep scheduler for the real fan_reassert_thread().
// The worker thread runs the exact production fan_reassert_thread() loop,
// preserving local FanRuntimeState and FanStallTracker across the entire
// simulated lifetime. Whenever the worker waits (idle or timed poll), it
// advances VirtualOsWorld time deterministically up to budgetUntilMs and
// pauses cleanly for the test driver — zero sleeps, zero race flakiness.
struct WorkerLockstep {
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t goCond = PTHREAD_COND_INITIALIZER;
    pthread_cond_t pausedCond = PTHREAD_COND_INITIALIZER;
    bool started = false;
    bool workerPaused = false;
    bool workerInIdleWait = false;
    bool wakePending = false;
    bool stopRequested = false;
    unsigned long long budgetUntilMs = 0;
    int ticksExecuted = 0;

    void reset() {
        started = false;
        workerPaused = false;
        workerInIdleWait = false;
        wakePending = false;
        stopRequested = false;
        budgetUntilMs = 0;
        ticksExecuted = 0;
    }
};

inline WorkerLockstep& scheduler() {
    static WorkerLockstep s;
    return s;
}

// Taking turns hides every data race.  Running free, the fan worker and the
// request thread share nothing but the daemon's own locks, so that a race
// detector sees what the product does (linux_race_fixture.cpp).  The worker's
// waits end at once and move virtual time on under the daemon lock.
struct FreeRunning {
    std::atomic<bool> on{false}, wake{false}, stop{false};
    std::atomic<unsigned long long> clockMs{0};
    std::atomic<int> workerPasses{0};
};

inline FreeRunning& free_running() {
    static FreeRunning f;
    return f;
}

inline int free_running_wait(pthread_mutex_t* callerMutex, bool timed);

inline int sim_clock_gettime(clockid_t clockId, struct timespec* ts) {
    if (!ts) return -1;
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    const unsigned long long ms = free_running().on.load(std::memory_order_relaxed)
        ? free_running().clockMs.load(std::memory_order_relaxed)
        : w ? (clockId == CLOCK_BOOTTIME ? w->boottimeMs : w->monotonicMs)
        : 100000ull;
    ts->tv_sec = (time_t)(ms / 1000ull);
    ts->tv_nsec = (long)(ms % 1000ull) * 1000000L;
    return 0;
}

inline int sim_mutex_lock(pthread_mutex_t* m);
inline int sim_mutex_unlock(pthread_mutex_t* m);

inline int sim_cond_wait(pthread_cond_t*, pthread_mutex_t* callerMutex) {
    if (free_running().on.load(std::memory_order_relaxed)) return free_running_wait(callerMutex, false);
    // Release caller's wake mutex (g_fanWakeMutex) while paused so main thread
    // can call wake_fan_runtime() or apply requests without deadlocking.
    sim_mutex_unlock(callerMutex);
    WorkerLockstep& s = scheduler();
    pthread_mutex_lock(&s.mu);
    if (s.wakePending) {
        s.wakePending = false;
        pthread_mutex_unlock(&s.mu);
        sim_mutex_lock(callerMutex);
        return 0;
    }
    s.workerPaused = true;
    s.workerInIdleWait = true;
    pthread_cond_signal(&s.pausedCond);
    while (!s.wakePending && !s.stopRequested) {
        pthread_cond_wait(&s.goCond, &s.mu);
    }
    s.workerInIdleWait = false;
    s.workerPaused = false;
    s.wakePending = false;
    pthread_mutex_unlock(&s.mu);
    sim_mutex_lock(callerMutex);
    return 0;
}

inline int sim_cond_timedwait(pthread_cond_t*, pthread_mutex_t* callerMutex,
                              const struct timespec* deadline) {
    if (free_running().on.load(std::memory_order_relaxed)) return free_running_wait(callerMutex, true);
    const unsigned long long deadlineMs =
        (unsigned long long)deadline->tv_sec * 1000ull +
        (unsigned long long)(deadline->tv_nsec / 1000000L);
    sim_mutex_unlock(callerMutex);
    WorkerLockstep& s = scheduler();
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    pthread_mutex_lock(&s.mu);
    for (;;) {
        if (s.stopRequested) {
            s.workerPaused = false;
            pthread_mutex_unlock(&s.mu);
            sim_mutex_lock(callerMutex);
            return 0;
        }
        if (s.wakePending) {
            s.wakePending = false;
            s.workerPaused = false;
            pthread_mutex_unlock(&s.mu);
            sim_mutex_lock(callerMutex);
            return 0;
        }
        const unsigned long long nowMs = w ? w->monotonicMs : deadlineMs;
        if (deadlineMs <= s.budgetUntilMs) {
            if (w && deadlineMs > nowMs) w->advance_time(deadlineMs - nowMs);
            ++s.ticksExecuted;
            s.workerPaused = false;
            pthread_mutex_unlock(&s.mu);
            sim_mutex_lock(callerMutex);
            return ETIMEDOUT;
        }
        if (w && s.budgetUntilMs > nowMs) {
            w->advance_time(s.budgetUntilMs - nowMs);
        }
        s.workerPaused = true;
        pthread_cond_signal(&s.pausedCond);
        pthread_cond_wait(&s.goCond, &s.mu);
    }
}

inline int sim_cond_broadcast(pthread_cond_t*) {
    free_running().wake.store(true, std::memory_order_relaxed);
    if (free_running().on.load(std::memory_order_relaxed)) return 0;
    WorkerLockstep& s = scheduler();
    pthread_mutex_lock(&s.mu);
    s.wakePending = true;
    pthread_cond_broadcast(&s.goCond);
    pthread_mutex_unlock(&s.mu);
    return 0;
}

inline void linux_check_disk(const char* op) {
    if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
        w->lockOracle.check_disk_io(op);
    }
}

inline pthread_mutex_t*& tracked_daemon_lock_ptr() {
    static pthread_mutex_t* p = nullptr;
    return p;
}

inline pthread_mutex_t*& tracked_fan_wake_lock_ptr() {
    static pthread_mutex_t* p = nullptr;
    return p;
}

inline int free_running_wait(pthread_mutex_t* callerMutex, bool timed) {
    FreeRunning& f = free_running();
    ::pthread_mutex_unlock(callerMutex);
    bool woken = false;
    do {
        sched_yield();
        woken = f.wake.exchange(false, std::memory_order_relaxed);
    } while (!timed && !woken && !f.stop.load(std::memory_order_relaxed));
    if (pthread_mutex_t* daemon = tracked_daemon_lock_ptr()) {
        ::pthread_mutex_lock(daemon);
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
            w->advance_time(250);
            f.clockMs.store(w->monotonicMs, std::memory_order_relaxed);
        }
        ::pthread_mutex_unlock(daemon);
    }
    f.workerPasses.fetch_add(1, std::memory_order_relaxed);
    ::pthread_mutex_lock(callerMutex);
    return timed && !woken ? ETIMEDOUT : 0;
}

struct TlsLockStack {
    int items[16] = {};
    int depth = 0;
};

inline TlsLockStack& tls_lock_stack() {
    static thread_local TlsLockStack s;
    return s;
}

inline int sim_mutex_lock(pthread_mutex_t* m) {
    const int rc = ::pthread_mutex_lock(m);
    if (rc == 0) {
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
            int id = 0;
            if (m && m == tracked_daemon_lock_ptr()) id = (int)gc_sim::SIM_LOCK_DAEMON;
            else if (m && m == tracked_fan_wake_lock_ptr()) id = (int)gc_sim::SIM_LOCK_FAN_WAKE;
            if (id != 0) {
                TlsLockStack& st = tls_lock_stack();
                for (int i = 0; i < st.depth; ++i) {
                    if (st.items[i] > id) {
                        ++w->lockOracle.inversionCount;
                        char buf[192] = {};
                        std::snprintf(buf, sizeof(buf),
                                      "linux lock-order inversion: acquiring lock %d while holding lock %d",
                                      id, st.items[i]);
                        w->lockOracle.note_violation(buf);
                        break;
                    }
                }
                if (st.depth < 16) st.items[st.depth++] = id;
            }
        }
    }
    return rc;
}

inline int sim_mutex_unlock(pthread_mutex_t* m) {
    int id = 0;
    if (m && m == tracked_daemon_lock_ptr()) id = (int)gc_sim::SIM_LOCK_DAEMON;
    else if (m && m == tracked_fan_wake_lock_ptr()) id = (int)gc_sim::SIM_LOCK_FAN_WAKE;
    if (id != 0) {
        TlsLockStack& st = tls_lock_stack();
        for (int i = st.depth - 1; i >= 0; --i) {
            if (st.items[i] == id) {
                for (int j = i; j + 1 < st.depth; ++j) st.items[j] = st.items[j + 1];
                --st.depth;
                break;
            }
        }
    }
    return ::pthread_mutex_unlock(m);
}

inline void sim_pl_mutex_lock(pthread_mutex_t* m) {
    (void)sim_mutex_lock(m);
}

inline void sim_pl_mutex_unlock(pthread_mutex_t* m) {
    (void)sim_mutex_unlock(m);
}

inline PlLib sim_open_driver_library(int kind) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (!w) return PL_LIB_NULL;
    if (kind == PL_DRIVER_NVML) return w->nvmlInstalled ? reinterpret_cast<PlLib>(1) : PL_LIB_NULL;
    if (kind == PL_DRIVER_NVAPI) return w->nvapiInstalled ? reinterpret_cast<PlLib>(2) : PL_LIB_NULL;
    return PL_LIB_NULL;
}

inline void* sim_lib_sym(PlLib lib, const char* name) {
    if (lib == reinterpret_cast<PlLib>(2)) {
        if (name && std::strcmp(name, "nvapi_QueryInterface") == 0)
            return reinterpret_cast<void*>(gc_sim::sim_nvapi_query_interface);
        return nullptr;
    }
    if (lib == reinterpret_cast<PlLib>(1)) {
        return gc_sim::sim_nvml_symbol(name);
    }
    return nullptr;
}

inline void sim_lib_close(PlLib) {}

}  // namespace linux_sim_rt

// Route production linux_backend.cpp driver loading to VirtualOsWorld.
bool linux_platform_is_integrated_soc() {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    return w && w->gpuCount > 0 && w->gpus[0].profile.unifiedMemory;
}

#define pl_open_driver_library linux_sim_rt::sim_open_driver_library
#define pl_lib_sym linux_sim_rt::sim_lib_sym
#define pl_lib_close linux_sim_rt::sim_lib_close
#include "linux_backend.cpp"
#undef pl_lib_close
#undef pl_lib_sym
#undef pl_open_driver_library

// Virtualized persistence & debug log sinks for real linux_daemon.cpp.
bool linux_debug_log_is_enabled() { return true; }
const char* linux_debug_log_path() { return ""; }
void linux_debug_logf(const char* fmt, ...) {
    char buf[256] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    linux_sim_rt::log_ring().push(buf);
}

int linux_daemon_lock_instance(const char*, char*, size_t) { return 0; }

LinuxDaemonStateLoadResult linux_daemon_state_load(const char*, LinuxDaemonStateRecord* out,
                                                   char*, size_t, bool* migrated) {
    if (migrated) *migrated = false;
    auto& d = linux_sim_rt::disk();
    if (!d.hasState) return LINUX_DAEMON_STATE_MISSING;
    *out = d.state;
    return LINUX_DAEMON_STATE_LOADED;
}

bool linux_daemon_state_store(const char*, const LinuxDaemonStateRecord* record,
                              char* err, size_t errSize) {
    linux_sim_rt::linux_check_disk("linux_daemon_state_store");
    auto& d = linux_sim_rt::disk();
    ++d.stateStoreCalls;
    if (!record) return false;
    if ((d.failActiveStore && record->state == LINUX_DAEMON_RECORD_ACTIVE) ||
        (d.failPreparedStore && record->state == LINUX_DAEMON_RECORD_PREPARED) ||
        (d.failUncertainStore && record->state == LINUX_DAEMON_RECORD_UNCERTAIN)) {
        gc_strlcpy(err, errSize, "sim: injected state store failure");
        return false;
    }
    if (gc_sim::VirtualOsWorld* w = gc_sim::active_world()) {
        const gc_sim::SimFaultDecision fd = w->faultScheduler.evaluate(
            record->state == LINUX_DAEMON_RECORD_ACTIVE ? "state_store_active"
                : (record->state == LINUX_DAEMON_RECORD_PREPARED ? "state_store_prepared"
                   : "state_store_uncertain"),
            gc_sim::SIM_FAULT_OP_PERSIST, 0, -1, w->monotonicMs);
        if (fd.kind == gc_sim::SIM_FAULT_PERSIST_FAIL) {
            gc_strlcpy(err, errSize, "sim: scheduled state store failure");
            return false;
        }
    }
    d.state = *record;
    d.hasState = true;
    return true;
}

bool linux_daemon_state_remove(const char* path, char* err, size_t errSize) {
    linux_sim_rt::linux_check_disk("linux_daemon_state_remove");
    auto& d = linux_sim_rt::disk();
    if (path && (std::strstr(path, "fan") != nullptr || std::strstr(path, "owner") != nullptr)) {
        d.hasFanMarker = false;
        d.fanMarker = {};
        return true;
    }
    if (d.failStateRemove) {
        gc_strlcpy(err, errSize, "sim: injected state remove failure");
        return false;
    }
    d.hasState = false;
    d.state = {};
    return true;
}

bool linux_daemon_operation_store(const char*, const LinuxDaemonOperationRecord* rec,
                                  char*, size_t) {
    auto& d = linux_sim_rt::disk();
    d.operation = *rec;
    d.hasOperation = true;
    return true;
}

bool linux_daemon_operation_load(const char*, LinuxDaemonOperationRecord* out,
                                 char*, size_t) {
    auto& d = linux_sim_rt::disk();
    if (!d.hasOperation) return false;
    *out = d.operation;
    return true;
}

bool linux_daemon_startup_load(const char*, LinuxDaemonStartupRecord* rec,
                               bool* outCorrupt, char*, size_t, bool* migrated) {
    if (outCorrupt) *outCorrupt = false;
    if (migrated) *migrated = false;
    auto& d = linux_sim_rt::disk();
    if (!d.hasStartup) return false;
    *rec = d.startup;
    return true;
}

bool linux_daemon_startup_store(const char*, const LinuxDaemonStartupRecord* rec,
                                char*, size_t) {
    auto& d = linux_sim_rt::disk();
    d.startup = *rec;
    d.hasStartup = true;
    return true;
}

bool linux_daemon_guard_load(const char*, LinuxAutoRestoreGuard* guard,
                             bool* outCorrupt, char* err, size_t errSize) {
    auto& d = linux_sim_rt::disk();
    if (d.guardCorrupt) {
        if (outCorrupt) *outCorrupt = true;
        gc_strlcpy(err, errSize, "sim: corrupt guard");
        return false;
    }
    if (outCorrupt) *outCorrupt = false;
    if (!d.hasGuard) return false;
    *guard = d.guard;
    return true;
}

bool linux_daemon_guard_store(const char*, const LinuxAutoRestoreGuard* guard,
                              char* err, size_t errSize) {
    auto& d = linux_sim_rt::disk();
    if (d.failGuardStore) {
        gc_strlcpy(err, errSize, "sim: injected guard store failure");
        return false;
    }
    d.guard = *guard;
    d.hasGuard = true;
    return true;
}

bool linux_read_boot_id(char* out, size_t outSize) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (!w || !out || outSize == 0) return false;
    gc_strlcpy(out, outSize, w->bootId);
    return true;
}

bool linux_boot_end_record_store(const char*, const LinuxBootEndRecord* rec,
                                 char* err, size_t errSize) {
    auto& d = linux_sim_rt::disk();
    if (d.failBootEndStore || !linux_boot_end_record_valid(rec)) {
        gc_strlcpy(err, errSize, "sim: boot-end store failed");
        return false;
    }
    d.bootEnd = *rec;
    d.hasBootEnd = true;
    return true;
}

int linux_boot_end_record_load(const char*, LinuxBootEndRecord* rec,
                               char* err, size_t errSize) {
    auto& d = linux_sim_rt::disk();
    if (d.bootEndCorrupt) {
        gc_strlcpy(err, errSize, "sim: corrupt boot-end record");
        return -1;
    }
    if (!d.hasBootEnd) return 0;
    *rec = d.bootEnd;
    return 1;
}

bool linux_boot_end_record_remove(const char*, char*, size_t) {
    auto& d = linux_sim_rt::disk();
    d.hasBootEnd = false;
    d.bootEnd = {};
    return true;
}

bool linux_boot_end_active_settings_recorded(const char*) {
    return linux_sim_rt::disk().hasState;
}

LinuxBootEndShutdownOutcome linux_boot_end_mark_shutdown(const char*, const char*,
                                                         const char* currentBootId,
                                                         char* message, size_t messageSize) {
    auto& d = linux_sim_rt::disk();
    LinuxBootEndRecord updated = {};
    const LinuxBootEndLoad load = d.bootEndCorrupt ? LINUX_BOOT_END_LOAD_UNREADABLE
        : (d.hasBootEnd ? LINUX_BOOT_END_LOAD_VALID : LINUX_BOOT_END_LOAD_ABSENT);
    const LinuxBootEndShutdownOutcome outcome = linux_boot_end_plan_shutdown(
        load, d.hasBootEnd ? &d.bootEnd : nullptr, currentBootId, &updated);
    if (outcome == LINUX_BOOT_END_SHUTDOWN_RECORDED) {
        if (!linux_boot_end_record_store("", &updated, message, messageSize))
            return LINUX_BOOT_END_SHUTDOWN_FAILED;
        gc_strlcpy(message, messageSize, "recorded clean shutdown");
        return LINUX_BOOT_END_SHUTDOWN_RECORDED;
    }
    gc_strlcpy(message, messageSize, linux_boot_end_shutdown_outcome_name(outcome));
    return outcome;
}

bool linux_fan_ownership_marker_store(const char*, const LinuxFanOwnershipMarker* marker,
                                      char* err, size_t errSize) {
    linux_sim_rt::linux_check_disk("linux_fan_ownership_marker_store");
    auto& d = linux_sim_rt::disk();
    if (d.failFanMarkerStore) {
        gc_strlcpy(err, errSize, "sim: fan marker store failed");
        return false;
    }
    d.fanMarker = *marker;
    d.hasFanMarker = true;
    return true;
}

int linux_fan_ownership_marker_load(const char*, LinuxFanOwnershipMarker* marker,
                                    char* err, size_t errSize) {
    auto& d = linux_sim_rt::disk();
    if (d.fanMarkerCorrupt) {
        gc_strlcpy(err, errSize, "sim: corrupt fan marker");
        return -1;
    }
    if (!d.hasFanMarker) return 0;
    *marker = d.fanMarker;
    return 1;
}

// Compile the REAL linux_daemon.cpp over the real linux_backend.cpp above,
// with virtual clock + lockstep fan worker condition waits.
#if defined(GREEN_CURVE_SIM_SOCKET)
// Client-session fixtures talk to the daemon over a real socket.  Before the
// redirections below: its own thread synchronization is real.
#include "linux_sim_transport.h"
#endif
#define clock_gettime linux_sim_rt::sim_clock_gettime
#define pthread_cond_wait linux_sim_rt::sim_cond_wait
#define pthread_cond_timedwait linux_sim_rt::sim_cond_timedwait
#define pthread_cond_broadcast linux_sim_rt::sim_cond_broadcast
#define pl_mutex_lock linux_sim_rt::sim_pl_mutex_lock
#define pl_mutex_unlock linux_sim_rt::sim_pl_mutex_unlock
#define pthread_mutex_lock linux_sim_rt::sim_mutex_lock
#define pthread_mutex_unlock linux_sim_rt::sim_mutex_unlock
#if defined(GREEN_CURVE_SIM_SOCKET)
#define connect gc_sim_connect
#define poll gc_sim_poll
#define read gc_sim_read
#define send gc_sim_send
#endif
#include "linux_daemon.cpp"
#if defined(GREEN_CURVE_SIM_SOCKET)
#undef send
#undef read
#undef poll
#undef connect
#endif
#undef pthread_mutex_unlock
#undef pthread_mutex_lock
#undef pl_mutex_unlock
#undef pl_mutex_lock
#undef pthread_cond_broadcast
#undef pthread_cond_timedwait
#undef pthread_cond_wait
#undef clock_gettime

namespace linux_sim {

// Full simulated Linux daemon lifecycle driver.
struct SimDaemonHost {
    gc_sim::VirtualOsWorld world{};
    LinuxGpuController ctl{};
    pl_thread fanThread{};
    bool workerRunning = false;
    // Added to every apply() until cleared: request flags and the control
    // revision an editor would send.
    gc_u32 applyFlags = 0;
    gc_u64 expectedControlRevision = 0;
    gc_u32 answeredFanFault = 0;  // 0: the current one, as a client that just read it
    bool daemonLockInitialized = false;
    gc_u64 nextOpId = 100;

    ~SimDaemonHost() {
        stop_daemon(false);
    }

    void reset_all() {
        stop_daemon(false);
        world.reset();
        gc_sim::active_world() = &world;
        linux_sim_rt::disk().reset();
        linux_sim_rt::scheduler().reset();
        linux_sim_rt::log_ring().reset();
        g_driver = LinuxDriverContext{};
        g_daemonAdmissionTable = ServiceIpcAdmissionTable{};
        g_daemonAdmissionTable.reset(world.monotonicMs);
        g_daemonFanFaultSerial = 0;
        g_lbDebug = std::getenv("GC_SIM_DAEMON_LOG") != nullptr;
        g_running = 0;
        ctl = LinuxGpuController{};
        nextOpId = 100;
    }

    // Boot a fresh daemon instance (matching daemon_run_owned startup sequence).
    bool start_daemon() {
        // Ensure a prior simulated daemon instance was torn down cleanly so
        // g_lock is never reinitialized while still live (POSIX UB).
        if (workerRunning) stop_daemon(false);
        gc_sim::active_world() = &world;
        g_daemonServiceInstanceId = g_daemonServiceInstanceId + 1ull;
        if (g_daemonServiceInstanceId == 0) g_daemonServiceInstanceId = 1ull;
        g_daemonStateRevision = 0;
        linux_gpu_controller_init(&ctl);
        if (!daemonLockInitialized) {
            pl_mutex_init(&g_lock);
            daemonLockInitialized = true;
        }
        linux_sim_rt::tracked_daemon_lock_ptr() = &g_lock;
        linux_sim_rt::tracked_fan_wake_lock_ptr() = &g_fanWakeMutex;
        g_running = 1;
        char err[256] = {};
        if (linux_backend_init(&ctl.gpu, &g_driver, nullptr, err, sizeof(err))) {
            ctl.gpuReady = true;
        }
        daemon_load_state_at_start(ctl);

        auto& s = linux_sim_rt::scheduler();
        pthread_mutex_lock(&s.mu);
        s.budgetUntilMs = world.monotonicMs;
        s.stopRequested = false;
        s.wakePending = false;
        s.workerPaused = false;
        s.workerInIdleWait = false;
        s.started = true;
        pthread_mutex_unlock(&s.mu);

        linux_sim_rt::free_running().stop = false;
        linux_sim_rt::free_running().clockMs = world.monotonicMs;
        if (!pl_thread_start(&fanThread, fan_reassert_thread, &ctl)) {
            g_running = 0;
            return false;
        }
        workerRunning = true;
        wait_worker_paused();
        return true;
    }

    // Stop the daemon: clean=true runs orderly shutdown + fan handback;
    // clean=false simulates SIGKILL / hard crash (no teardown, no fan handback!).
    void stop_daemon(bool clean) {
        if (workerRunning) {
            g_running = 0;
            linux_sim_rt::free_running().stop = true;
            auto& s = linux_sim_rt::scheduler();
            pthread_mutex_lock(&s.mu);
            s.stopRequested = true;
            s.wakePending = true;
            pthread_cond_broadcast(&s.goCond);
            pthread_mutex_unlock(&s.mu);
            pl_thread_join(fanThread);
            workerRunning = false;
        }
        if (clean) {
            clear_auto_restore_attempts_on_clean_stop(ctl);
            daemon_release_fan_to_driver(ctl);
        }
        linux_backend_shutdown(&ctl.gpu);
        linux_driver_close(&g_driver);
        g_driver = LinuxDriverContext{};
        if (daemonLockInitialized) {
            pl_mutex_destroy(&g_lock);
            daemonLockInitialized = false;
        }
    }

    void wait_worker_paused() {
        if (!workerRunning || linux_sim_rt::free_running().on) return;
        auto& s = linux_sim_rt::scheduler();
        pthread_mutex_lock(&s.mu);
        while (!s.workerPaused && !s.stopRequested) {
            pthread_cond_wait(&s.pausedCond, &s.mu);
        }
        pthread_mutex_unlock(&s.mu);
    }

    // Advance virtual time deterministically while letting the real fan worker
    // execute every poll tick due in [now, now + durationMs], stepping thermal
    // physics continuously between every tick.
    void step_time(unsigned long long durationMs) {
        if (!workerRunning) {
            world.advance_time(durationMs);
            return;
        }
        auto& s = linux_sim_rt::scheduler();
        pthread_mutex_lock(&s.mu);
        s.budgetUntilMs = world.monotonicMs + durationMs;
        if (!s.workerInIdleWait) {
            s.workerPaused = false;
            pthread_cond_broadcast(&s.goCond);
            while (!s.workerPaused && !s.stopRequested) {
                pthread_cond_wait(&s.pausedCond, &s.mu);
            }
        }
        pthread_mutex_unlock(&s.mu);
        // If worker is idle (in cond_wait), advance any remaining time directly.
        if (world.monotonicMs < s.budgetUntilMs) {
            world.advance_time(s.budgetUntilMs - world.monotonicMs);
        }
    }

    void sync_worker_after_request() {
        if (!workerRunning || linux_sim_rt::free_running().on) return;
        auto& s = linux_sim_rt::scheduler();
        pthread_mutex_lock(&s.mu);
        s.budgetUntilMs = world.monotonicMs;
        s.wakePending = true;
        s.workerPaused = false;
        pthread_cond_broadcast(&s.goCond);
        while (!s.workerPaused && !s.stopRequested) {
            pthread_cond_wait(&s.pausedCond, &s.mu);
        }
        pthread_mutex_unlock(&s.mu);
    }

    ServiceResponse get_snapshot(const GpuAdapterInfo* target = nullptr) {
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = 1234;
        if (target && target->valid) req.targetGpu = *target;
        ServiceResponse resp{};
        handle_request(ctl, &req, &resp);
        sync_worker_after_request();
        return resp;
    }

    ServiceResponse apply(const DesiredSettings& desired,
                          const GpuAdapterInfo* target = nullptr,
                          gc_u32 origin = SERVICE_APPLY_ORIGIN_GUI,
                          bool resetOc = false) {
        ServiceResponse snap = get_snapshot(target);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_APPLY;
        req.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true) | applyFlags;
        req.expectedControlRevision = expectedControlRevision;
        if (applyFlags & SERVICE_REQUEST_FLAG_FAN_RECOVERY)
            req.expectedFanFaultSerial = answeredFanFault ? answeredFanFault
                : fan_recovery_shown_serial(ctl.fanFault);
        req.callerPid = 1234;
        req.applyOrigin = origin;
        req.operationId = ++nextOpId;
        req.resetOcBeforeApply = resetOc ? 1 : 0;
        req.desired = desired;
        req.desired.resetOcBeforeApply = resetOc ? 1 : 0;
        req.targetGpu = (target && target->valid) ? *target : ctl.gpu.selectedGpu;
        req.expectedServiceInstanceId = snap.state.serviceInstanceId;
        req.expectedGpuGeneration = snap.state.gpuGeneration;
        req.expectedTopologySignature = snap.state.topologySignature;
        ServiceResponse resp{};
        handle_request(ctl, &req, &resp);
        // Whether the curve is in doubt is decided anew for every Apply.
        if (ctl.gpu.curveInDoubt) ++staleCurveDoubts;
        sync_worker_after_request();
        return resp;
    }
    int staleCurveDoubts = 0;

    ServiceResponse reset_gpu(const GpuAdapterInfo* target = nullptr) {
        ServiceResponse snap = get_snapshot(target);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_RESET;
        req.flags = service_request_flags_for_command(SERVICE_CMD_RESET, true);
        req.callerPid = 1234;
        req.operationId = ++nextOpId;
        req.targetGpu = (target && target->valid) ? *target : ctl.gpu.selectedGpu;
        req.expectedServiceInstanceId = snap.state.serviceInstanceId;
        req.expectedGpuGeneration = snap.state.gpuGeneration;
        req.expectedTopologySignature = snap.state.topologySignature;
        ServiceResponse resp{};
        handle_request(ctl, &req, &resp);
        sync_worker_after_request();
        return resp;
    }

    ServiceResponse resume_restore() {
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_RESUME_RESTORE;
        req.flags = service_request_flags_for_command(SERVICE_CMD_RESUME_RESTORE, false);
        req.callerPid = 1;
        ServiceResponse resp{};
        handle_request(ctl, &req, &resp);
        sync_worker_after_request();
        return resp;
    }

    bool verify_oracles(unsigned int gpuIdx, int maxSafeTempC, const char* ctx,
                        gc_sim::SimViolation& v) {
        if (!gc_sim::oracle_check_lock_order(world.lockOracle, ctx, v)) return false;
        ServiceResponse snap = get_snapshot();
        gc_sim::ThermalOraclePolicy tp{};
        tp.maxSafeTempC = maxSafeTempC;
        tp.requireFaultOnAllDead = true;
        tp.faultPublished = (snap.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE);
        if (!gc_sim::oracle_check_thermal_safety_ex(world.gpus[gpuIdx], tp, ctx, v))
            return false;
        if (!world.gpus[gpuIdx].sensorFrozen && world.gpus[gpuIdx].profile.fanCount > 0) {
            const int maxDriftC = world.gpus[gpuIdx].sensorLagTauMs > 0 ? 35 : 8;
            if (!gc_sim::oracle_check_sensor_plausibility(
                    world.gpus[gpuIdx], world.gpus[gpuIdx].reported_sensor_temp_c(),
                    maxDriftC, ctx, v)) {
                return false;
            }
        }
        if (!gc_sim::oracle_check_no_overdrive(world.gpus[gpuIdx], ctx, v))
            return false;
        const bool intentMatches = ctl.hasActiveDesired &&
            linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu);
        const bool runtimeActive = linux_daemon_fan_runtime_active(
            ctl.gpuReady, ctl.hasActiveDesired, linux_daemon_fan_dormant(ctl), intentMatches,
            ctl.activeDesired.hasFan != 0, ctl.activeDesired.fanMode,
            ctl.activeDesired.fanAuto != 0);
        const bool curveActive = runtimeActive && ctl.activeDesired.fanMode == FAN_MODE_CURVE;
        const bool fixedActive = runtimeActive && ctl.activeDesired.fanMode == FAN_MODE_FIXED;
        const bool markerMatchesSelected = ctl.fanOwnershipMarkerCommitted &&
            (!ctl.fanOwnershipRecord.targetGpu.valid ||
             linux_gpu_identity_matches(&ctl.fanOwnershipRecord.targetGpu, &ctl.gpu.selectedGpu));
        const bool emergencyOwnershipValid =
            markerMatchesSelected &&
            snap.snapshot.activeFanMode == FAN_MODE_FIXED &&
            snap.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
            snap.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO;
        const bool isSelectedPhysical = ctl.gpu.selectedGpu.valid
            ? (world.gpus[gpuIdx].profile.pciBus == ctl.gpu.selectedGpu.pciBus &&
               world.gpus[gpuIdx].profile.deviceId == ctl.gpu.selectedGpu.deviceId)
            : (gpuIdx == ctl.gpu.selectedAdapterIndex);
        if (isSelectedPhysical) {
            if (!gc_sim::oracle_check_no_orphaned_manual_fan_ex(
                    world.gpus[gpuIdx], runtimeActive, emergencyOwnershipValid,
                    &snap.snapshot, ctx, v))
                return false;
            if (!gc_sim::oracle_check_fan_truthfulness(
                    ctl.hasActiveDesired && intentMatches, ctl.activeDesired,
                    snap.snapshot, curveActive, fixedActive, linux_daemon_fan_dormant(ctl), ctx, v))
                return false;
            if (!gc_sim::oracle_check_unsupported_gpu_rw(snap.snapshot, ctx, v))
                return false;
        } else if (world.gpus[gpuIdx].present) {
            if (!gc_sim::oracle_check_no_orphaned_manual_fan_ex(
                    world.gpus[gpuIdx], false, false, &snap.snapshot, ctx, v))
                return false;
        }
        return true;
    }
};

}  // namespace linux_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_FULL_SIM_HARNESS_H
