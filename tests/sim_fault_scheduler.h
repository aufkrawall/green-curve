// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Deterministic transaction-level fault injection scheduler and mutation trace
// recorder shared across the Windows, Linux, differential, and stateful-fuzz
// headless simulators.
//
// Replaces coarse persistent booleans with precise, countable rules targeting
// individual API calls, GPUs, fans, phases, invocation numbers, or virtual
// timestamps — and records how many times each rule fired so scenarios can
// prove an injected fault actually executed.

#ifndef GREEN_CURVE_TESTS_SIM_FAULT_SCHEDULER_H
#define GREEN_CURVE_TESTS_SIM_FAULT_SCHEDULER_H

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace gc_sim {

enum SimFaultKind : unsigned char {
    SIM_FAULT_NONE = 0,
    SIM_FAULT_FAIL_BEFORE_MUTATION = 1,
    SIM_FAULT_FAIL_AFTER_MUTATION = 2,
    SIM_FAULT_SILENT_NOOP = 3,          // returns SUCCESS without changing hardware
    SIM_FAULT_CLAMP_OUTPUT = 4,         // mutates to clampValue and returns SUCCESS
    SIM_FAULT_STALE_READBACK = 5,       // returns staleValue instead of live state
    SIM_FAULT_MISSING_READBACK = 6,     // returns NOT_SUPPORTED / unavailable
    SIM_FAULT_CONTRADICTORY_READBACK = 7, // returns wrong policy or opposite value
    SIM_FAULT_TEMP_UNAVAILABLE = 8,     // returns UNINITIALIZED / transient error
    SIM_FAULT_GPU_LOST = 9,             // returns NVML_ERROR_GPU_IS_LOST
    SIM_FAULT_RESET_HARDWARE = 10,      // resets GPU to stock mid-transaction
    SIM_FAULT_PERSIST_FAIL = 11,        // fails persistence/disk/registry operation
    SIM_FAULT_NO_PROGRESS = 12,         // marks simulated driver stall (no sleep)
};

enum SimFaultOpClass : unsigned char {
    SIM_FAULT_OP_ANY = 0,
    SIM_FAULT_OP_READ = 1,
    SIM_FAULT_OP_WRITE = 2,
    SIM_FAULT_OP_PERSIST = 3,
    SIM_FAULT_OP_LIFECYCLE = 4,
};

struct SimFaultRule {
    int id = 0;
    bool active = false;
    int gpuIndex = -1;            // -1 = any GPU
    int fanIndex = -1;            // -1 = any fan
    SimFaultOpClass opClass = SIM_FAULT_OP_ANY;
    char apiName[48] = {};        // "" = any API, "name*" = every API that starts so, else exactly this one
    char phaseFilter[48] = {};    // "" = any phase
    unsigned int hitStart = 1;    // 1-based match count to start firing (0 = every)
    unsigned int hitEnd = 0;      // 0 = single hit at hitStart (unless hitStart==0)
    unsigned long long minTimeMs = 0;
    unsigned long long maxTimeMs = 0; // 0 = unbounded
    SimFaultKind kind = SIM_FAULT_NONE;
    int value = 0;                // clamp/stale/contradictory override value
    unsigned int matchedCount = 0;
    unsigned int triggeredCount = 0;
    unsigned int appliedCount = 0;
};

inline bool names_api(const char* wanted, const char* api) {
    if (!wanted[0]) return true;
    if (!api) return false;
    const size_t n = std::strlen(wanted);
    return wanted[n - 1] == '*' ? std::strncmp(wanted, api, n - 1) == 0 : std::strcmp(wanted, api) == 0;
}

struct SimTraceSnapshot {
    unsigned char fanPolicy[4] = {};
    unsigned char fanTarget[4] = {};
    unsigned char pinActive = 0;
    unsigned int pinMaxMHz = 0;
    int scalarGpuMHz = 0;
    int memEffMHz = 0;
    unsigned int powerMw = 0;
    unsigned int peakVfMHz = 0;
    int watchdogDepth = 0;
};

struct SimTraceEntry {
    unsigned int seq = 0;
    unsigned long long timeMs = 0;
    int gpuIndex = -1;
    int fanIndex = -1;
    bool isWrite = false;
    int arg0 = 0;
    int arg1 = 0;
    int resultCode = 0;
    SimFaultKind faultKind = SIM_FAULT_NONE;
    int ruleId = 0;
    int watchdogDepth = 0;
    char apiName[40] = {};
    char phase[48] = {};
    SimTraceSnapshot post{};
};

struct SimFaultDecision {
    SimFaultKind kind = SIM_FAULT_NONE;
    int ruleId = 0;
    int value = 0;
};

struct SimFaultScheduler {
    static constexpr int kMaxRules = 24;
    static constexpr int kTraceCapacity = 192;

    SimFaultRule rules[kMaxRules] = {};
    int ruleCount = 0;
    unsigned int globalSeq = 0;
    int noProgressCount = 0;
    int totalFaultsTriggered = 0;
    int totalFaultsApplied = 0;
    int unsupportedFaultCount = 0;
    char firstUnsupportedFault[96] = {};
    int totalDriverReads = 0;
    int totalDriverWrites = 0;
    int driverCallsWithoutWatchdog = 0;
    char firstUnwatchedApi[64] = {};
    bool requireWatchdogOnCalls = false;
    int watchdogDepth = 0;
    const volatile long* externalWatchdogDepthPtr = nullptr;
    const char* externalPhasePtr = nullptr;
    char currentPhase[48] = {};
    // Deterministic mid-transaction concurrency/interleaving hook (Finding K).
    void (*onBoundary)(const char* apiName, int gpuIndex, int seq, void* ctx) = nullptr;
    void* onBoundaryCtx = nullptr;
    bool inBoundaryHook = false;

    const char* active_phase() const {
        if (externalPhasePtr && externalPhasePtr[0]) return externalPhasePtr;
        return currentPhase;
    }

    int current_watchdog_depth() const {
        return externalWatchdogDepthPtr ? (int)(*externalWatchdogDepthPtr) : watchdogDepth;
    }

    void fire_boundary(const char* apiName, int gpuIndex) {
        if (!onBoundary || inBoundaryHook) return;
        inBoundaryHook = true;
        onBoundary(apiName, gpuIndex, (int)globalSeq, onBoundaryCtx);
        inBoundaryHook = false;
    }

    SimTraceEntry trace[kTraceCapacity] = {};
    int traceHead = 0;
    int traceCount = 0;

    void reset() {
        *this = SimFaultScheduler{};
    }

    void clear_rules() {
        for (int i = 0; i < kMaxRules; ++i) rules[i] = SimFaultRule{};
        ruleCount = 0;
    }

    void set_phase(const char* phase) {
        std::snprintf(currentPhase, sizeof(currentPhase), "%s", phase ? phase : "");
    }

    int add_rule(const SimFaultRule& r) {
        if (ruleCount >= kMaxRules) return -1;
        const int idx = ruleCount++;
        rules[idx] = r;
        rules[idx].active = true;
        if (rules[idx].id == 0) rules[idx].id = idx + 1;
        rules[idx].matchedCount = 0;
        rules[idx].triggeredCount = 0;
        return rules[idx].id;
    }

    int add_api_fault(const char* apiName, SimFaultKind kind,
                      unsigned int hitStart = 1, unsigned int hitEnd = 0,
                      int gpuIndex = -1, int fanIndex = -1,
                      SimFaultOpClass opClass = SIM_FAULT_OP_ANY,
                      int value = 0, const char* phaseFilter = nullptr) {
        SimFaultRule r{};
        r.gpuIndex = gpuIndex;
        r.fanIndex = fanIndex;
        r.opClass = opClass;
        std::snprintf(r.apiName, sizeof(r.apiName), "%s", apiName ? apiName : "");
        if (phaseFilter) {
            std::snprintf(r.phaseFilter, sizeof(r.phaseFilter), "%s", phaseFilter);
        }
        r.hitStart = hitStart;
        r.hitEnd = hitEnd;
        r.kind = kind;
        r.value = value;
        return add_rule(r);
    }

    const SimFaultRule* find_rule(int id) const {
        for (int i = 0; i < ruleCount; ++i) {
            if (rules[i].id == id) return &rules[i];
        }
        return nullptr;
    }

    bool rule_triggered(int id) const {
        const SimFaultRule* r = find_rule(id);
        return r && r->triggeredCount > 0;
    }

    bool rule_applied(int id) const {
        const SimFaultRule* r = find_rule(id);
        return r && r->appliedCount > 0;
    }

    void note_applied(int id) {
        if (id <= 0) return;
        for (int i = 0; i < ruleCount; ++i) {
            if (rules[i].id == id) {
                ++rules[i].appliedCount;
                ++totalFaultsApplied;
                return;
            }
        }
    }

    void note_unsupported(const char* apiName, SimFaultKind kind) {
        ++unsupportedFaultCount;
        if (!firstUnsupportedFault[0]) {
            std::snprintf(firstUnsupportedFault, sizeof(firstUnsupportedFault),
                          "unsupported fault kind=%u on api=%s",
                          (unsigned)kind, apiName ? apiName : "<unknown>");
        }
    }

    unsigned int rule_trigger_count(int id) const {
        const SimFaultRule* r = find_rule(id);
        return r ? r->triggeredCount : 0u;
    }

    SimFaultDecision evaluate(const char* apiName, SimFaultOpClass opClass,
                              int gpuIndex, int fanIndex,
                              unsigned long long nowMs) {
        if (opClass == SIM_FAULT_OP_READ) ++totalDriverReads;
        if (opClass == SIM_FAULT_OP_WRITE) ++totalDriverWrites;
        if (requireWatchdogOnCalls &&
            (opClass == SIM_FAULT_OP_READ || opClass == SIM_FAULT_OP_WRITE) &&
            current_watchdog_depth() <= 0) {
            if (driverCallsWithoutWatchdog == 0) {
                std::snprintf(firstUnwatchedApi, sizeof(firstUnwatchedApi),
                              "%s", apiName ? apiName : "<unknown>");
            }
            ++driverCallsWithoutWatchdog;
        }
        for (int i = 0; i < ruleCount; ++i) {
            SimFaultRule& r = rules[i];
            if (!r.active || r.kind == SIM_FAULT_NONE) continue;
            if (r.gpuIndex >= 0 && r.gpuIndex != gpuIndex) continue;
            if (r.fanIndex >= 0 && r.fanIndex != fanIndex) continue;
            if (r.opClass != SIM_FAULT_OP_ANY && r.opClass != opClass) continue;
            if (!names_api(r.apiName, apiName)) continue;
            if (r.phaseFilter[0] && std::strstr(active_phase(), r.phaseFilter) == nullptr) continue;
            if (r.minTimeMs > 0 && nowMs < r.minTimeMs) continue;
            if (r.maxTimeMs > 0 && nowMs > r.maxTimeMs) continue;

            const unsigned int hit = ++r.matchedCount;
            bool fire = false;
            if (r.hitStart == 0) {
                fire = (r.hitEnd == 0 || hit <= r.hitEnd);
            } else {
                const unsigned int end = r.hitEnd >= r.hitStart ? r.hitEnd : r.hitStart;
                fire = (hit >= r.hitStart && hit <= end);
            }
            if (!fire) continue;
            ++r.triggeredCount;
            ++totalFaultsTriggered;
            if (r.kind == SIM_FAULT_NO_PROGRESS) ++noProgressCount;
            SimFaultDecision d{};
            d.kind = r.kind;
            d.ruleId = r.id;
            d.value = r.value;
            return d;
        }
        return SimFaultDecision{};
    }

    void record_trace(unsigned long long nowMs, int gpuIndex, int fanIndex,
                      const char* apiName, bool isWrite, int arg0, int arg1,
                      int resultCode, const SimFaultDecision& fault,
                      const SimTraceSnapshot& post) {
        SimTraceEntry& e = trace[traceHead];
        e.seq = ++globalSeq;
        e.timeMs = nowMs;
        e.gpuIndex = gpuIndex;
        e.fanIndex = fanIndex;
        e.isWrite = isWrite;
        e.arg0 = arg0;
        e.arg1 = arg1;
        e.resultCode = resultCode;
        e.faultKind = fault.kind;
        e.ruleId = fault.ruleId;
        e.watchdogDepth = current_watchdog_depth();
        std::snprintf(e.apiName, sizeof(e.apiName), "%s", apiName ? apiName : "");
        std::snprintf(e.phase, sizeof(e.phase), "%s", active_phase());
        e.post = post;
        traceHead = (traceHead + 1) % kTraceCapacity;
        if (traceCount < kTraceCapacity) ++traceCount;
    }

    int count_writes_matching(const char* apiName, int gpuIndex = -1) const {
        int count = 0;
        for (int i = 0; i < traceCount; ++i) {
            const SimTraceEntry& e = trace[i];
            if (!e.isWrite) continue;
            if (gpuIndex >= 0 && e.gpuIndex != gpuIndex) continue;
            if (apiName && std::strcmp(e.apiName, apiName) != 0) continue;
            ++count;
        }
        return count;
    }

    void dump_trace(FILE* out, int maxEntries = 24) const {
        if (!out) return;
        const int n = traceCount < maxEntries ? traceCount : maxEntries;
        const int start = (traceHead - n + kTraceCapacity) % kTraceCapacity;
        for (int i = 0; i < n; ++i) {
            const SimTraceEntry& e = trace[(start + i) % kTraceCapacity];
            std::fprintf(out,
                         "  [trace #%u t=%llu gpu=%d f=%d wd=%d] %s(%d,%d)->%d fault=%u(r%d) phase=%s pin=%u/%u mem=%d peak=%u\n",
                         e.seq, e.timeMs, e.gpuIndex, e.fanIndex, e.watchdogDepth,
                         e.apiName, e.arg0, e.arg1, e.resultCode,
                         (unsigned)e.faultKind, e.ruleId, e.phase,
                         (unsigned)e.post.pinActive, e.post.pinMaxMHz,
                         e.post.memEffMHz, e.post.peakVfMHz);
        }
    }
};

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_FAULT_SCHEDULER_H
