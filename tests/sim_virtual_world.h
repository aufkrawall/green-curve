// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Unified deterministic virtual hardware + thermal physics + OS + lock-order
// simulation world shared by the Linux and Windows headless simulators and the
// stateful fuzz harness. Zero sleeps, deterministic integer physics, binary
// NVML + NvAPI ABI compatibility across all GPU families.

#ifndef GREEN_CURVE_TESTS_SIM_VIRTUAL_WORLD_H
#define GREEN_CURVE_TESTS_SIM_VIRTUAL_WORLD_H

#include "sim_virtual_gpu.h"
#include "sim_lock_oracle.h"

namespace gc_sim {

struct VirtualOsWorld {
    // Hardware bus.
    VirtualGpuDevice gpus[MAX_GPU_ADAPTERS] = {};
    unsigned int gpuCount = 0;
    int staleHandleCalls = 0;
    unsigned int nvmlOrder[MAX_GPU_ADAPTERS] = {};
    unsigned int nvapiOrder[MAX_GPU_ADAPTERS] = {};

    // Driver DLL state.
    bool nvmlInstalled = true;
    bool nvapiInstalled = true;
    int nvmlInitRefs = 0;
    bool nvmlForceUninitialized = false;
    bool nvapiInitialized = false;
    bool nvapiSessionLost = false;
    bool vehFaultOnNextNvml = false;
    int vehFaultsTriggered = 0;
    unsigned int driverVersionMs = 0x00200000u; // 32.0
    unsigned int driverVersionLs = 0x000F17CEu; // .15.6094
    char driverVersionText[64] = "572.60";

    // Virtual clocks & boot identity.
    unsigned long long monotonicMs = 100000ull;
    unsigned long long boottimeMs = 100000ull;
    unsigned long long bootGeneration = 1ull;
    char bootId[64] = "sim-boot-0001";

    LockOrderOracle lockOracle{};
    // Runs on the calling thread before the driver call does anything: a test
    // holds the call there, or ends the thread in it.  Kept across reset().
    void (*onDriverCall)(const char* apiName) = nullptr;
    void enter_driver(const char* apiName) {
        lockOracle.check_driver_call(apiName);
        if (onDriverCall) onDriverCall(apiName);
    }
    SimFaultScheduler faultScheduler{};

    void reset() {
        gpuCount = 0;
        for (unsigned int i = 0; i < MAX_GPU_ADAPTERS; ++i) {
            gpus[i] = VirtualGpuDevice{};
            nvmlOrder[i] = i;
            nvapiOrder[i] = i;
        }
        nvmlInstalled = true;
        nvapiInstalled = true;
        staleHandleCalls = 0;
        nvmlInitRefs = 0;
        nvmlForceUninitialized = false;
        nvapiInitialized = false;
        nvapiSessionLost = false;
        vehFaultOnNextNvml = false;
        vehFaultsTriggered = 0;
        driverVersionMs = 0x00200000u;
        driverVersionLs = 0x000F17CEu;
        std::snprintf(driverVersionText, sizeof(driverVersionText), "%s", "572.60");
        monotonicMs = 100000ull;
        boottimeMs = 100000ull;
        bootGeneration = 1ull;
        std::snprintf(bootId, sizeof(bootId), "sim-boot-%04llu", bootGeneration);
        lockOracle.reset();
        faultScheduler.reset();
    }

    unsigned int add_gpu(const SimGpuProfile& prof, int initialTempC = 38, int ambientC = 25) {
        if (gpuCount >= MAX_GPU_ADAPTERS) return MAX_GPU_ADAPTERS;
        const unsigned int idx = gpuCount++;
        gpus[idx].init(prof, initialTempC, ambientC);
        nvmlOrder[idx] = idx;
        nvapiOrder[idx] = idx;
        return idx;
    }

    void advance_time(unsigned long long dtMs) {
        monotonicMs += dtMs;
        boottimeMs += dtMs;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            if (gpus[i].delayedWritePending && monotonicMs >= gpus[i].delayedWriteApplyAtMs) {
                gpus[i].delayedWritePending = false;
                gpus[i].scalarGpuOffsetP0MHz = gpus[i].delayedWriteScalarGpuMHz;
                gpus[i].check_overdrive(i, "delayedWrite(GRAPHICS)");
            }
            gpus[i].step_thermal(dtMs);
        }
    }

    SimTraceSnapshot capture_trace_snapshot(unsigned int gpuIdx) const {
        SimTraceSnapshot s{};
        if (gpuIdx >= gpuCount) return s;
        const VirtualGpuDevice& g = gpus[gpuIdx];
        for (unsigned int f = 0; f < g.profile.fanCount && f < 4; ++f) {
            s.fanPolicy[f] = (unsigned char)g.fans[f].policy;
            s.fanTarget[f] = (unsigned char)g.fans[f].targetDutyPct;
        }
        s.pinActive = g.pinActive ? 1 : 0;
        s.pinMaxMHz = g.pinMaxMHz;
        s.scalarGpuMHz = g.active_scalar_gpu_offset_mhz();
        s.memEffMHz = g.profile.modernClockOffsetsApi
            ? g.scalarMemOffsetP0EffMHz : g.scalarMemOffsetGlobalEffMHz;
        s.powerMw = g.powerLimitMw;
        VFCurvePoint live[VF_NUM_POINTS]{};
        g.evaluate_live_curve(live, nullptr, nullptr);
        s.peakVfMHz = g.profile.pointCount > 0 ? live[g.top_point()].freq_kHz / 1000u : 0u;
        s.watchdogDepth = faultScheduler.current_watchdog_depth();
        return s;
    }

    // Standby / suspend: boottime advances while monotonic stops; hardware
    // optionally resets to stock at the chosen wake temperature.
    void suspend_for(unsigned long long sleepMs, int wakeTempC = 30,
                     bool hardwareResetsToStock = true) {
        boottimeMs += sleepMs;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            if (!gpus[i].present) continue;
            if (hardwareResetsToStock) {
                gpus[i].reset_hardware_to_stock(wakeTempC);
            } else if (wakeTempC >= 0) {
                gpus[i].gpuTempMilliC = wakeTempC * 1000;
                gpus[i].update_fan_kinematics();
            }
        }
    }

    // Machine reboot: advances bootGeneration / bootId and resets GPU hardware
    // to stock at bootTempC (supports cold boot 15C and hot reboot 82C).
    void reboot(int bootTempC = 35, int ambientC = 25) {
        ++bootGeneration;
        std::snprintf(bootId, sizeof(bootId), "sim-boot-%04llu", bootGeneration);
        monotonicMs = 10000ull;
        boottimeMs = 10000ull;
        nvmlInitRefs = 0;
        nvapiInitialized = false;
        nvapiSessionLost = false;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            gpus[i].ambientTempMilliC = ambientC * 1000;
            gpus[i].reset_hardware_to_stock(bootTempC);
            gpus[i].gpuLost = false;
            gpus[i].nvapiHandleInvalidated = false;
            ++gpus[i].handleGeneration;
        }
    }

    void upgrade_driver(unsigned int newLs, const char* versionText,
                        int stockShiftKHz = 0, bool resetHardware = true) {
        driverVersionLs = newLs;
        std::snprintf(driverVersionText, sizeof(driverVersionText), "%s",
                      versionText ? versionText : "580.00");
        nvmlInstalled = true;
        nvapiInstalled = true;
        nvmlInitRefs = 0;
        nvapiInitialized = false;
        nvapiSessionLost = false;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            if (stockShiftKHz != 0) {
                for (int pt = 0; pt < gpus[i].profile.pointCount && pt < VF_NUM_POINTS; ++pt) {
                    long long f = (long long)gpus[i].profile.stockBaseKHz[pt] + stockShiftKHz;
                    if (f < 210000LL) f = 210000LL;
                    gpus[i].profile.stockBaseKHz[pt] = (unsigned int)f;
                }
            }
            if (resetHardware) gpus[i].reset_hardware_to_stock(-1);
            gpus[i].gpuLost = false;
            gpus[i].nvapiHandleInvalidated = false;
            ++gpus[i].handleGeneration;
        }
    }

    // Lookup physical GPU index from opaque NVML/NvAPI handles (encoded as 1-based).
    VirtualGpuDevice* gpu_from_handle(void* h, unsigned int* idxOut = nullptr) {
        // A handle belongs to one driver session: after a driver upgrade, a
        // reboot or the return of a removed GPU the old one names nothing.
        const uintptr_t raw = reinterpret_cast<uintptr_t>(h);
        if ((raw & 0xFFu) == 0 || (raw & 0xFFu) > gpuCount) return nullptr;
        const unsigned int idx = (unsigned int)((raw & 0xFFu) - 1u);
        if ((raw >> 8) != gpus[idx].handleGeneration) {
            ++staleHandleCalls;
            return nullptr;
        }
        if (idxOut) *idxOut = idx;
        return &gpus[idx];
    }

    void* handle_for_gpu(unsigned int idx) const {
        return reinterpret_cast<void*>(((uintptr_t)gpus[idx].handleGeneration << 8) | (idx + 1u));
    }

    unsigned int visible_nvml_count() const {
        unsigned int n = 0;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            if (gpus[nvmlOrder[i]].present) ++n;
        }
        return n;
    }

    VirtualGpuDevice* visible_nvml_gpu(unsigned int logicalIdx, unsigned int* physIdxOut = nullptr) {
        unsigned int seen = 0;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            const unsigned int phys = nvmlOrder[i];
            if (!gpus[phys].present) continue;
            if (seen == logicalIdx) {
                if (physIdxOut) *physIdxOut = phys;
                return &gpus[phys];
            }
            ++seen;
        }
        return nullptr;
    }

    VirtualGpuDevice* visible_nvapi_gpu(unsigned int logicalIdx, unsigned int* physIdxOut = nullptr) {
        unsigned int seen = 0;
        for (unsigned int i = 0; i < gpuCount; ++i) {
            const unsigned int phys = nvapiOrder[i];
            if (!gpus[phys].present) continue;
            if (seen == logicalIdx) {
                if (physIdxOut) *physIdxOut = phys;
                return &gpus[phys];
            }
            ++seen;
        }
        return nullptr;
    }
};

// Active world pointer for C-ABI NVML/NvAPI callbacks.
inline VirtualOsWorld*& active_world() {
    static VirtualOsWorld* world = nullptr;
    return world;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_VIRTUAL_WORLD_H
