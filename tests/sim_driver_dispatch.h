// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Binary-ABI virtual NVML + NvAPI callback dispatcher backed by VirtualOsWorld.
// Shared verbatim by the Linux headless simulator (via pl_open_driver_library /
// pl_lib_sym) and the Windows headless simulator (via g_nvml_api / nvapi_qi).

#ifndef GREEN_CURVE_TESTS_SIM_DRIVER_DISPATCH_H
#define GREEN_CURVE_TESTS_SIM_DRIVER_DISPATCH_H

#include "sim_virtual_world.h"

namespace gc_sim {

namespace xbar_abi {
constexpr unsigned int kGetControl = 0xF58938F5u;
constexpr unsigned int kSetControl = 0xD14B69CFu;
constexpr unsigned int kVersionV2 = 0x000261A4u;
constexpr unsigned int kClkMeasure = 0x527FC458u;
constexpr unsigned int kVoltRailsGet = 0x465F9BCFu;
constexpr int kIncompatibleVersion = -9;
constexpr unsigned int kMaskOffset = 8u;
constexpr unsigned int kDomainMask = 0xFFu;
constexpr unsigned int kDomainMarker = 0x0Fu;
constexpr unsigned int kEntryBase = 0x124u;
constexpr unsigned int kEntryStride = 0x304u;
constexpr unsigned int kDomainCount = 8u;
constexpr unsigned int kMsvddEntry = 0u;
constexpr unsigned int kXbarEntry = 1u;
constexpr unsigned int kSysEntry = 3u;
constexpr unsigned int kVideoEntry = 4u;
constexpr unsigned int kFreqField = 0x114u;
constexpr unsigned int kMsvddField = 0x118u;
constexpr unsigned int kMeasureDomainXbar = 1u;
constexpr unsigned int kMeasureDomainSys = 2u;
constexpr unsigned int kMeasureValueOffset = 8u;
constexpr unsigned int kVoltRailsValueOffset = 40u;
}  // namespace xbar_abi

inline bool sim_nvml_ready_check(VirtualOsWorld* w, const char* apiName,
                                 SimFaultOpClass opClass = SIM_FAULT_OP_READ,
                                 int gpuIdx = -1, int fanIdx = -1,
                                 SimFaultDecision* faultOut = nullptr,
                                 nvmlReturn_t* errOut = nullptr) {
    if (faultOut) *faultOut = SimFaultDecision{};
    if (errOut) *errOut = NVML_ERROR_UNINITIALIZED;
    if (!w) return false;
    w->enter_driver(apiName);
    if (!w->nvmlInstalled || w->nvmlForceUninitialized || w->nvmlInitRefs <= 0) return false;
    if (w->vehFaultOnNextNvml) {
        w->vehFaultOnNextNvml = false;
        ++w->vehFaultsTriggered;
        return false;
    }
    const SimFaultDecision fd = w->faultScheduler.evaluate(
        apiName, opClass, gpuIdx, fanIdx, w->monotonicMs);
    if (faultOut) *faultOut = fd;
    if (fd.kind == SIM_FAULT_GPU_LOST) {
        w->faultScheduler.note_applied(fd.ruleId);
        if (errOut) *errOut = NVML_ERROR_GPU_IS_LOST;
        return false;
    }
    if (fd.kind == SIM_FAULT_TEMP_UNAVAILABLE) {
        w->faultScheduler.note_applied(fd.ruleId);
        if (errOut) *errOut = NVML_ERROR_UNINITIALIZED;
        return false;
    }
    if (fd.kind == SIM_FAULT_MISSING_READBACK) {
        w->faultScheduler.note_applied(fd.ruleId);
        if (errOut) *errOut = NVML_ERROR_NOT_SUPPORTED;
        return false;
    }
    if (fd.kind == SIM_FAULT_FAIL_BEFORE_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        if (errOut) *errOut = NVML_ERROR_UNKNOWN;
        return false;
    }
    if (fd.kind == SIM_FAULT_NO_PROGRESS) {
        w->faultScheduler.note_applied(fd.ruleId);
        w->advance_time(fd.value > 0 ? (unsigned long long)fd.value : 5000ull);
        if (errOut) *errOut = NVML_ERROR_UNKNOWN;
        return false;
    }
    if (fd.kind == SIM_FAULT_RESET_HARDWARE) {
        if (gpuIdx >= 0 && (unsigned int)gpuIdx < w->gpuCount) {
            w->gpus[gpuIdx].reset_hardware_to_stock();
            w->faultScheduler.note_applied(fd.ruleId);
        } else {
            w->faultScheduler.note_unsupported(apiName, fd.kind);
        }
        return true;
    }
    if (opClass == SIM_FAULT_OP_READ &&
        (fd.kind == SIM_FAULT_SILENT_NOOP || fd.kind == SIM_FAULT_CLAMP_OUTPUT ||
         fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION)) {
        w->faultScheduler.note_unsupported(apiName, fd.kind);
    }
    if (opClass == SIM_FAULT_OP_WRITE &&
        (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK)) {
        w->faultScheduler.note_unsupported(apiName, fd.kind);
    }
    if (opClass == SIM_FAULT_OP_WRITE) {
        w->faultScheduler.fire_boundary(apiName, gpuIdx);
    }
    return true;
}

inline void sim_trace_nvml(VirtualOsWorld* w, int gpuIdx, int fanIdx,
                           const char* apiName, bool isWrite, int arg0, int arg1,
                           int rc, const SimFaultDecision& fd) {
    if (!w) return;
    if (w->faultScheduler.ruleCount == 0 && !isWrite) return;
    w->faultScheduler.record_trace(
        w->monotonicMs, gpuIdx, fanIdx, apiName, isWrite, arg0, arg1, rc, fd,
        w->capture_trace_snapshot(gpuIdx >= 0 ? (unsigned int)gpuIdx : 0u));
}

inline nvmlReturn_t sim_nvml_init() {
    VirtualOsWorld* w = active_world();
    if (!w || !w->nvmlInstalled) return NVML_ERROR_UNKNOWN;
    w->enter_driver("nvmlInit_v2");
    ++w->nvmlInitRefs;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_shutdown() {
    VirtualOsWorld* w = active_world();
    if (!w) return NVML_ERROR_UNINITIALIZED;
    w->enter_driver("nvmlShutdown");
    if (w->nvmlInitRefs <= 0) return NVML_ERROR_UNINITIALIZED;
    --w->nvmlInitRefs;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_count(unsigned int* count) {
    VirtualOsWorld* w = active_world();
    if (!count) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetCount_v2")) return NVML_ERROR_UNINITIALIZED;
    *count = w->visible_nvml_count();
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_handle(unsigned int idx, nvmlDevice_t* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetHandleByIndex_v2")) return NVML_ERROR_UNINITIALIZED;
    unsigned int phys = 0;
    if (!w->visible_nvml_gpu(idx, &phys)) return NVML_ERROR_NOT_FOUND;
    *out = w->handle_for_gpu(phys);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_pci(nvmlDevice_t dev, nvmlPciInfo_t* pci) {
    VirtualOsWorld* w = active_world();
    if (!pci) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPciInfo_v3")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *pci = {};
    pci->domain = g->profile.pciDomain;
    pci->bus = g->profile.pciBus;
    pci->device = g->profile.pciDevice;
    pci->pciDeviceId = g->profile.deviceId;
    pci->pciSubSystemId = g->profile.subSystemId;
    std::snprintf(pci->busIdLegacy, sizeof(pci->busIdLegacy), "%04X:%02X:%02X.%u",
                  g->profile.pciDomain & 0xFFFFu, g->profile.pciBus & 0xFFu,
                  g->profile.pciDevice & 0xFFu, g->profile.pciFunction & 0x7u);
    std::snprintf(pci->busId, sizeof(pci->busId), "%08X:%02X:%02X.%u",
                  g->profile.pciDomain, g->profile.pciBus & 0xFFu,
                  g->profile.pciDevice & 0xFFu, g->profile.pciFunction & 0x7u);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_name(nvmlDevice_t dev, char* buf, unsigned int len) {
    VirtualOsWorld* w = active_world();
    if (!buf || len == 0) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetName")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    std::snprintf(buf, len, "%s", g->profile.name);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_uuid(nvmlDevice_t dev, char* buf, unsigned int len) {
    VirtualOsWorld* w = active_world();
    if (!buf || len == 0) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetUUID")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    std::snprintf(buf, len, "%s", g->profile.uuid);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_arch(nvmlDevice_t dev, unsigned int* arch) {
    VirtualOsWorld* w = active_world();
    if (!arch) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetArchitecture")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *arch = g->profile.nvmlArch;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_pstate(nvmlDevice_t dev, unsigned int* pstate) {
    VirtualOsWorld* w = active_world();
    if (!pstate) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPerformanceState")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *pstate = g->loadWatts >= 80 ? NVML_PSTATE_0 : NVML_PSTATE_8;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power(nvmlDevice_t dev, unsigned int* mw) {
    VirtualOsWorld* w = active_world();
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPowerManagementLimit",
                              SIM_FAULT_OP_READ, (int)gpuIdx, -1, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerReadFails) return NVML_ERROR_UNKNOWN;
    if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
        w->faultScheduler.note_applied(fd.ruleId);
        *mw = fd.value > 0 ? (unsigned int)fd.value : g->profile.powerDefaultMw;
        return NVML_SUCCESS;
    }
    *mw = g->powerLimitMw;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_default(nvmlDevice_t dev, unsigned int* mw) {
    VirtualOsWorld* w = active_world();
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPowerManagementDefaultLimit")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerReadFails) return NVML_ERROR_UNKNOWN;
    *mw = g->profile.powerDefaultMw;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_constraints(nvmlDevice_t dev, unsigned int* lo, unsigned int* hi) {
    VirtualOsWorld* w = active_world();
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPowerManagementLimitConstraints")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerReadFails) return NVML_ERROR_UNKNOWN;
    *lo = g->profile.powerMinMw;
    *hi = g->profile.powerMaxMw;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_set_power(nvmlDevice_t dev, unsigned int mw) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetPowerManagementLimit",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "setPowerLimit", true, (int)mw, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerWriteFails) return NVML_ERROR_UNKNOWN;
    if (mw < g->profile.powerMinMw || mw > g->profile.powerMaxMw) return NVML_ERROR_INVALID_ARGUMENT;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "setPowerLimit", true, (int)mw, 0, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    unsigned int appliedMw = mw;
    if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) {
        w->faultScheduler.note_applied(fd.ruleId);
        appliedMw = fd.value > 0 ? (unsigned int)fd.value : g->profile.powerMinMw;
    }
    g->powerLimitMw = appliedMw;
    ++g->powerWriteCount;
    ++g->totalHardwareWrites;
    nvmlReturn_t rc = NVML_SUCCESS;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        rc = NVML_ERROR_UNKNOWN;
    }
    sim_trace_nvml(w, (int)gpuIdx, -1, "setPowerLimit", true, (int)mw, (int)appliedMw, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_clock_offsets(nvmlDevice_t dev, nvmlClockOffset_t* v) {
    VirtualOsWorld* w = active_world();
    if (!v) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetClockOffsets",
                              SIM_FAULT_OP_READ, (int)gpuIdx, -1, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.modernClockOffsetsApi) return NVML_ERROR_NOT_SUPPORTED;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    if (v->type == NVML_CLOCK_GRAPHICS) {
        if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
            w->faultScheduler.note_applied(fd.ruleId);
            v->clockOffsetMHz = fd.value;
        } else {
            v->clockOffsetMHz = g->scalarGpuOffsetP0MHz;
        }
        v->minClockOffsetMHz = g->profile.scalarGpuMinMHz;
        v->maxClockOffsetMHz = g->profile.scalarGpuMaxMHz;
        return NVML_SUCCESS;
    }
    if (v->type == NVML_CLOCK_MEM) {
        if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
            w->faultScheduler.note_applied(fd.ruleId);
            v->clockOffsetMHz = fd.value;
        } else {
            v->clockOffsetMHz = g->scalarMemOffsetP0EffMHz;
        }
        v->minClockOffsetMHz = g->profile.scalarMemMinEffectiveMHz;
        v->maxClockOffsetMHz = g->profile.scalarMemMaxEffectiveMHz;
        return NVML_SUCCESS;
    }
    return NVML_ERROR_NOT_SUPPORTED;
}

inline nvmlReturn_t sim_nvml_set_clock_offsets(nvmlDevice_t dev, nvmlClockOffset_t* v) {
    VirtualOsWorld* w = active_world();
    if (!v) return NVML_ERROR_INVALID_ARGUMENT;
    if (!w) return NVML_ERROR_UNINITIALIZED;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w->gpu_from_handle(dev, &gpuIdx);
    if (!g || !g->present) {
        w->enter_driver("nvmlDeviceSetClockOffsets");
        if (!w->nvmlInstalled || w->nvmlForceUninitialized || w->nvmlInitRefs <= 0)
            return NVML_ERROR_UNINITIALIZED;
        return NVML_ERROR_NOT_FOUND;
    }
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.modernClockOffsetsApi) return NVML_ERROR_NOT_SUPPORTED;
    if (v->type == NVML_CLOCK_GRAPHICS) {
        SimFaultDecision fd{};
        nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
        if (!sim_nvml_ready_check(w, "nvmlDeviceSetClockOffsets(GRAPHICS)",
                                  SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
            sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(GFX)", true,
                           v->clockOffsetMHz, 0, (int)err, fd);
            return err;
        }
        if (g->clockOffsetWriteFails) return NVML_ERROR_UNKNOWN;
        if (v->clockOffsetMHz < g->profile.scalarGpuMinMHz ||
            v->clockOffsetMHz > g->profile.scalarGpuMaxMHz) return NVML_ERROR_INVALID_ARGUMENT;
        if (fd.kind == SIM_FAULT_SILENT_NOOP) {
            w->faultScheduler.note_applied(fd.ruleId);
            sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(GFX)", true,
                           v->clockOffsetMHz, 0, (int)NVML_SUCCESS, fd);
            return NVML_SUCCESS;
        }
        if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
        const int written = fd.kind == SIM_FAULT_CLAMP_OUTPUT ? fd.value : v->clockOffsetMHz;
        if (g->writeDelayMs > 0) {
            g->delayedWritePending = true;
            g->delayedWriteScalarGpuMHz = written;
            g->delayedWriteApplyAtMs = w->monotonicMs + (unsigned long long)g->writeDelayMs;
        } else {
            g->scalarGpuOffsetP0MHz = written;
        }
        ++g->scalarGpuWriteCount;
        ++g->totalHardwareWrites;
        g->check_overdrive(gpuIdx, "setClockOffsets(GRAPHICS)");
        nvmlReturn_t rc = NVML_SUCCESS;
        if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
            w->faultScheduler.note_applied(fd.ruleId);
            rc = NVML_ERROR_UNKNOWN;
        }
        sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(GFX)", true,
                       v->clockOffsetMHz, g->scalarGpuOffsetP0MHz, (int)rc, fd);
        return rc;
    }
    if (v->type == NVML_CLOCK_MEM) {
        SimFaultDecision fd{};
        nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
        if (!sim_nvml_ready_check(w, "nvmlDeviceSetClockOffsets(MEM)",
                                  SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
            sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(MEM)", true,
                           v->clockOffsetMHz, 0, (int)err, fd);
            return err;
        }
        if (g->memOffsetWriteFails) return NVML_ERROR_UNKNOWN;
        if (v->clockOffsetMHz < g->profile.scalarMemMinEffectiveMHz ||
            v->clockOffsetMHz > g->profile.scalarMemMaxEffectiveMHz) return NVML_ERROR_INVALID_ARGUMENT;
        if (fd.kind == SIM_FAULT_SILENT_NOOP) {
            w->faultScheduler.note_applied(fd.ruleId);
            sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(MEM)", true,
                           v->clockOffsetMHz, 0, (int)NVML_SUCCESS, fd);
            return NVML_SUCCESS;
        }
        if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
        // Real hardware behavior: memory offsets snap toward zero onto a 2 MHz grid.
        g->scalarMemOffsetP0EffMHz = fd.kind == SIM_FAULT_CLAMP_OUTPUT
            ? fd.value : (v->clockOffsetMHz / 2) * 2;
        if (g->memoryWipesVfTable) {
            std::memset(g->rawControlDelta, 0, sizeof(g->rawControlDelta));
        }
        if (g->memoryMovesTopology) {
            g->topologyVoltShiftUv += 6250;
        }
        ++g->scalarMemWriteCount;
        ++g->totalHardwareWrites;
        g->check_overdrive(gpuIdx, "setClockOffsets(MEM)");
        nvmlReturn_t rc = NVML_SUCCESS;
        if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
            w->faultScheduler.note_applied(fd.ruleId);
            rc = NVML_ERROR_UNKNOWN;
        }
        sim_trace_nvml(w, (int)gpuIdx, -1, "setClockOffsets(MEM)", true,
                       v->clockOffsetMHz, g->scalarMemOffsetP0EffMHz, (int)rc, fd);
        return rc;
    }
    return NVML_ERROR_NOT_SUPPORTED;
}

inline nvmlReturn_t sim_nvml_get_gpc_vf_offset(nvmlDevice_t dev, int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetGpcClkVfOffset")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    *out = g->scalarGpuOffsetGlobalMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_mem_vf_offset(nvmlDevice_t dev, int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetMemClkVfOffset")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    *out = g->scalarMemOffsetGlobalEffMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_gpc_minmax(nvmlDevice_t dev, int* lo, int* hi) {
    VirtualOsWorld* w = active_world();
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetGpcClkMinMaxVfOffset")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *lo = g->profile.scalarGpuMinMHz;
    *hi = g->profile.scalarGpuMaxMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_mem_minmax(nvmlDevice_t dev, int* lo, int* hi) {
    VirtualOsWorld* w = active_world();
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetMemClkMinMaxVfOffset")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *lo = g->profile.scalarMemMinEffectiveMHz;
    *hi = g->profile.scalarMemMaxEffectiveMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_set_gpc_vf_offset(nvmlDevice_t dev, int val) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetGpcClkVfOffset",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "setGpcClkVfOffset", true, val, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->clockOffsetWriteFails) return NVML_ERROR_UNKNOWN;
    if (val < g->profile.scalarGpuMinMHz || val > g->profile.scalarGpuMaxMHz)
        return NVML_ERROR_INVALID_ARGUMENT;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "setGpcClkVfOffset", true, val, 0, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
    g->scalarGpuOffsetGlobalMHz = fd.kind == SIM_FAULT_CLAMP_OUTPUT ? fd.value : val;
    ++g->scalarGpuWriteCount;
    ++g->totalHardwareWrites;
    g->check_overdrive(gpuIdx, "setGpcClkVfOffset");
    nvmlReturn_t rc = NVML_SUCCESS;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        rc = NVML_ERROR_UNKNOWN;
    }
    sim_trace_nvml(w, (int)gpuIdx, -1, "setGpcClkVfOffset", true, val, g->scalarGpuOffsetGlobalMHz, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_set_mem_vf_offset(nvmlDevice_t dev, int val) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetMemClkVfOffset",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "setMemClkVfOffset", true, val, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->memOffsetWriteFails) return NVML_ERROR_UNKNOWN;
    if (val < g->profile.scalarMemMinEffectiveMHz || val > g->profile.scalarMemMaxEffectiveMHz)
        return NVML_ERROR_INVALID_ARGUMENT;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "setMemClkVfOffset", true, val, 0, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
    g->scalarMemOffsetGlobalEffMHz = fd.kind == SIM_FAULT_CLAMP_OUTPUT ? fd.value : (val / 2) * 2;
    if (g->memoryWipesVfTable) {
        std::memset(g->rawControlDelta, 0, sizeof(g->rawControlDelta));
    }
    ++g->scalarMemWriteCount;
    ++g->totalHardwareWrites;
    g->check_overdrive(gpuIdx, "setMemClkVfOffset");
    nvmlReturn_t rc = NVML_SUCCESS;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        rc = NVML_ERROR_UNKNOWN;
    }
    sim_trace_nvml(w, (int)gpuIdx, -1, "setMemClkVfOffset", true, val, g->scalarMemOffsetGlobalEffMHz, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_num_fans(nvmlDevice_t dev, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetNumFans",
                              SIM_FAULT_OP_READ, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "getNumFans", false, 0, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    *out = g->profile.fanCount;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_minmax_fan(nvmlDevice_t dev, unsigned int* lo, unsigned int* hi) {
    VirtualOsWorld* w = active_world();
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetMinMaxFanSpeed")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->profile.fanCount == 0 || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    *lo = g->profile.fanMinPct;
    *hi = g->profile.fanMaxPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_fan_policy(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetFanControlPolicy_v2",
                              SIM_FAULT_OP_READ, (int)gpuIdx, (int)fan, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].policyReadUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].policyReadFails) return NVML_ERROR_UNKNOWN;
    if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
        *out = (unsigned int)fd.value;
        return NVML_SUCCESS;
    }
    *out = g->fans[fan].policy;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_set_fan_policy(nvmlDevice_t dev, unsigned int fan, unsigned int policy) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetFanControlPolicy",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, (int)fan, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanControlPolicy", true,
                       (int)fan, (int)policy, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].policyWriteUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    if (policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW && g->fans[fan].autoRefused)
        return NVML_ERROR_NO_PERMISSION;
    if (policy == NVML_FAN_POLICY_MANUAL && g->fans[fan].writeRefused)
        return NVML_ERROR_NO_PERMISSION;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) return NVML_SUCCESS;
    g->fans[fan].policy = policy;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    const nvmlReturn_t rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION
        ? NVML_ERROR_UNKNOWN : NVML_SUCCESS;
    sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanControlPolicy", true,
                   (int)fan, (int)policy, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_fan_speed(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetFanSpeed_v2",
                              SIM_FAULT_OP_READ, (int)gpuIdx, (int)fan, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    g->update_fan_kinematics();
    if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
        w->faultScheduler.note_applied(fd.ruleId);
        *out = fd.value >= 0 ? (unsigned int)fd.value : g->fans[fan].measuredDutyPct;
        return NVML_SUCCESS;
    }
    *out = g->fans[fan].measuredDutyPct;
    if (g->fans[fan].spinUpLagNextRead) g->fans[fan].spinUpLagNextRead = false;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_target_fan(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetTargetFanSpeed",
                              SIM_FAULT_OP_READ, (int)gpuIdx, (int)fan, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].targetReadUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
        w->faultScheduler.note_applied(fd.ruleId);
        *out = fd.value >= 0 ? (unsigned int)fd.value : g->fans[fan].targetDutyPct;
        return NVML_SUCCESS;
    }
    *out = g->fans[fan].targetDutyPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_fan_rpm(nvmlDevice_t dev, nvmlFanSpeedInfo_t* info) {
    VirtualOsWorld* w = active_world();
    if (!info) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetFanSpeedRPM",
                              SIM_FAULT_OP_READ, (int)gpuIdx, (int)info->fan, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (info->fan >= g->profile.fanCount || g->profile.fanCountRefused)
        return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[info->fan].rpmUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    g->update_fan_kinematics();
    if (fd.kind == SIM_FAULT_STALE_READBACK || fd.kind == SIM_FAULT_CONTRADICTORY_READBACK) {
        w->faultScheduler.note_applied(fd.ruleId);
        info->speed = fd.value >= 0 ? (unsigned int)fd.value : 0u;
        return NVML_SUCCESS;
    }
    info->speed = g->fans[info->fan].rpm;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_set_fan_speed(nvmlDevice_t dev, unsigned int fan, unsigned int pct) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetFanSpeed_v2",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, (int)fan, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanSpeed", true,
                       (int)fan, (int)pct, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].writeRefused) return NVML_ERROR_NO_PERMISSION;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) return NVML_SUCCESS;
    unsigned int clamped = fd.kind == SIM_FAULT_CLAMP_OUTPUT ? (unsigned int)fd.value : pct;
    if (clamped < g->profile.fanMinPct) clamped = g->profile.fanMinPct;
    if (clamped > g->profile.fanMaxPct) clamped = g->profile.fanMaxPct;
    g->fans[fan].policy = NVML_FAN_POLICY_MANUAL;
    g->fans[fan].targetDutyPct = clamped;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    const nvmlReturn_t rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION
        ? NVML_ERROR_UNKNOWN : NVML_SUCCESS;
    sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanSpeed", true,
                   (int)fan, (int)pct, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_set_default_fan(nvmlDevice_t dev, unsigned int fan) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetDefaultFanSpeed_v2",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, (int)fan, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setDefaultFanSpeed", true,
                       (int)fan, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].autoRefused) return NVML_ERROR_NO_PERMISSION;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) return NVML_SUCCESS;
    g->fans[fan].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    const nvmlReturn_t rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION
        ? NVML_ERROR_UNKNOWN : NVML_SUCCESS;
    sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setDefaultFanSpeed", true,
                   (int)fan, 0, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_cooler_info(nvmlDevice_t dev, nvmlCoolerInfo_t* info) {
    VirtualOsWorld* w = active_world();
    if (!info) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetCoolerInfo")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (info->index >= g->profile.fanCount) return NVML_ERROR_NOT_SUPPORTED;
    info->signalType = NVML_THERMAL_COOLER_SIGNAL_VARIABLE;
    info->target = NVML_THERMAL_COOLER_TARGET_GPU;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_temperature(nvmlDevice_t dev, unsigned int, unsigned int* temp) {
    VirtualOsWorld* w = active_world();
    if (!temp) return NVML_ERROR_INVALID_ARGUMENT;
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetTemperature",
                              SIM_FAULT_OP_READ, (int)gpuIdx, -1, &fd, &err)) return err;
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (g->tempReadFails) return NVML_ERROR_UNKNOWN;
    if (fd.kind == SIM_FAULT_STALE_READBACK) {
        *temp = (unsigned int)(fd.value > 0 ? fd.value : g->lastReadTempC);
        return NVML_SUCCESS;
    }
    int c = g->reported_sensor_temp_c();
    if (c < 0) c = 0;
    g->lastReadTempC = c;
    *temp = (unsigned int)c;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_set_locked_clocks(nvmlDevice_t dev, unsigned int lo, unsigned int hi) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceSetGpuLockedClocks",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "setGpuLockedClocks", true, (int)lo, (int)hi, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.supportsHardPin) return NVML_ERROR_NOT_SUPPORTED;
    if (g->lockWriteRefused) return NVML_ERROR_NO_PERMISSION;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "setGpuLockedClocks", true, (int)lo, (int)hi, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    g->pinActive = true;
    g->pinMinMHz = lo;
    g->pinMaxMHz = fd.kind == SIM_FAULT_CLAMP_OUTPUT && fd.value > 0 ? (unsigned int)fd.value : hi;
    if (fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
    ++g->lockWriteCount;
    ++g->totalHardwareWrites;
    g->check_overdrive(gpuIdx, "setGpuLockedClocks");
    nvmlReturn_t rc = NVML_SUCCESS;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        rc = NVML_ERROR_UNKNOWN;
    }
    sim_trace_nvml(w, (int)gpuIdx, -1, "setGpuLockedClocks", true, (int)lo, (int)hi, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_reset_locked_clocks(nvmlDevice_t dev) {
    VirtualOsWorld* w = active_world();
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
    SimFaultDecision fd{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;
    if (!sim_nvml_ready_check(w, "nvmlDeviceResetGpuLockedClocks",
                              SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, &fd, &err)) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "resetGpuLockedClocks", true, 0, 0, (int)err, fd);
        return err;
    }
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (!g->profile.supportsHardPin) return NVML_ERROR_NOT_SUPPORTED;
    if (g->lockResetRefused) return NVML_ERROR_NO_PERMISSION;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "resetGpuLockedClocks", true, 0, 0, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    g->pinActive = false;
    g->pinMinMHz = 0;
    g->pinMaxMHz = 0;
    ++g->lockWriteCount;
    ++g->totalHardwareWrites;
    g->check_overdrive(gpuIdx, "resetGpuLockedClocks");
    nvmlReturn_t rc = NVML_SUCCESS;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) {
        w->faultScheduler.note_applied(fd.ruleId);
        rc = NVML_ERROR_UNKNOWN;
    }
    sim_trace_nvml(w, (int)gpuIdx, -1, "resetGpuLockedClocks", true, 0, 0, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_clock(nvmlDevice_t dev, unsigned int type, unsigned int, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetClock")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    if (type == NVML_CLOCK_GRAPHICS || type == NVML_CLOCK_SM) {
        *out = g->current_live_operating_clock_mhz();
        return NVML_SUCCESS;
    }
    if (type == NVML_CLOCK_MEM) {
        int base = 7000 + g->scalarMemOffsetP0EffMHz / 2;
        *out = base > 400 ? (unsigned int)base : 400u;
        return NVML_SUCCESS;
    }
    *out = 1200;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_max_clock(nvmlDevice_t dev, unsigned int, unsigned int* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetMaxClockInfo")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *out = g->profile.pointCount > 0 ? g->profile.stockBaseKHz[g->profile.pointCount - 1] / 1000u : 2000u;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_util(nvmlDevice_t dev, nvmlUtilization_t* out) {
    VirtualOsWorld* w = active_world();
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetUtilizationRates")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    out->gpu = g->utilizationGpuPct;
    out->memory = g->utilizationMemPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_usage(nvmlDevice_t dev, unsigned int* mw) {
    VirtualOsWorld* w = active_world();
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    if (!sim_nvml_ready_check(w, "nvmlDeviceGetPowerUsage")) return NVML_ERROR_UNINITIALIZED;
    VirtualGpuDevice* g = w->gpu_from_handle(dev);
    if (!g || !g->present) return NVML_ERROR_NOT_FOUND;
    if (g->gpuLost) return NVML_ERROR_GPU_IS_LOST;
    *mw = (unsigned int)g->loadWatts * 1000u;
    return NVML_SUCCESS;
}

// ---------------------------------------------------------------------------
// Virtual NvAPI callbacks
// ---------------------------------------------------------------------------
inline int sim_nvapi_init() {
    VirtualOsWorld* w = active_world();
    if (!w || !w->nvapiInstalled) return -1;
    w->enter_driver("NvAPI_Initialize");
    w->nvapiInitialized = true;
    w->nvapiSessionLost = false;
    return 0;
}

inline int sim_nvapi_enum_gpus(GPU_HANDLE* handles, int* count) {
    VirtualOsWorld* w = active_world();
    if (!w || !handles || !count) return -5;
    w->enter_driver("NvAPI_EnumPhysicalGPUs");
    if (!w->nvapiInitialized || w->nvapiSessionLost) return -4;
    int n = 0;
    for (unsigned int i = 0; i < w->gpuCount && n < MAX_GPU_ADAPTERS; ++i) {
        const unsigned int phys = w->nvapiOrder[i];
        if (!w->gpus[phys].present) continue;
        handles[n++] = w->handle_for_gpu(phys);
    }
    *count = n;
    return 0;
}

inline int sim_nvapi_get_name(GPU_HANDLE h, char* out) {
    VirtualOsWorld* w = active_world();
    if (!w || !out) return -5;
    w->enter_driver("NvAPI_GPU_GetFullName");
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated) return -6;
    std::snprintf(out, 64, "%s", g->profile.name);
    return 0;
}

inline int sim_nvapi_get_pci_ids(GPU_HANDLE h, unsigned int* dev, unsigned int* sub,
                                 unsigned int* rev, unsigned int* ext) {
    VirtualOsWorld* w = active_world();
    if (!w) return -5;
    w->enter_driver("NvAPI_GPU_GetPCIIdentifiers");
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated) return -6;
    if (dev) *dev = g->profile.deviceId;
    if (sub) *sub = g->profile.subSystemId;
    if (rev) *rev = g->profile.pciRevisionId;
    if (ext) *ext = g->profile.deviceId >> 16;
    return 0;
}

inline int sim_nvapi_get_bus_id(GPU_HANDLE h, unsigned int* bus) {
    VirtualOsWorld* w = active_world();
    if (!w || !bus) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated) return -6;
    *bus = g->profile.pciBus;
    return 0;
}

inline int sim_nvapi_get_bus_slot_id(GPU_HANDLE h, unsigned int* slot) {
    VirtualOsWorld* w = active_world();
    if (!w || !slot) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated) return -6;
    *slot = g->profile.pciDevice;
    return 0;
}

inline int sim_nvapi_get_arch_info(GPU_HANDLE h, nvapiGpuArchInfo_t* info) {
    VirtualOsWorld* w = active_world();
    if (!w || !info) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated) return -6;
    info->architecture = g->profile.nvapiArch;
    info->implementation = 1;
    info->revision = g->profile.pciRevisionId;
    return 0;
}

inline int sim_nvapi_vf_read(void* h, void* buffer, int kind) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    const char* const api = kind == 0 ? "vfGetInfo" : (kind == 1 ? "vfGetStatus" : "vfGetControl");
    w->enter_driver(api);
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w->gpu_from_handle(h, &gpuIdx);
    const SimFaultDecision fd = w->faultScheduler.evaluate(api, SIM_FAULT_OP_READ, (int)gpuIdx, -1, w->monotonicMs);
    if (fd.kind != SIM_FAULT_NONE) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, api, false, 0, 0, -1, fd);
        return fd.kind == SIM_FAULT_GPU_LOST ? -6 : -1;
    }
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (kind == 1 && g->vfStatusFails) return -1;
    if (kind == 2 && g->vfControlFails) return -1;
    const VfBackendSpec& b = *g->profile.backend;
    const unsigned int sizes[] = {b.infoBufferSize, b.statusBufferSize, b.controlBufferSize};
    const unsigned int masks[] = {b.infoMaskOffset, b.statusMaskOffset, b.controlMaskOffset};
    const unsigned int versions[] = {b.infoVersion, b.statusVersion, b.controlVersion};
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int version = 0;
    std::memcpy(&version, bytes, 4);
    if (version != ((versions[kind] << 16) | sizes[kind])) return -9;
    std::memset(bytes, 0, sizes[kind]);
    std::memcpy(bytes, &version, 4);

    VFCurvePoint live[VF_NUM_POINTS]{};
    g->evaluate_live_curve(live, nullptr, nullptr);
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if (!g->notEditable[i])
            bytes[masks[kind] + (unsigned int)(i / 8)] |= (unsigned char)(1u << (i % 8));
        if (kind == 1) {
            const unsigned int at = b.statusEntriesOffset + (unsigned int)i * b.statusEntryStride;
            const unsigned int rawFreq = live[i].freq_kHz * b.graphicsFrequencyScale;
            const unsigned int volt = live[i].volt_uV;
            std::memcpy(bytes + at, &rawFreq, 4);
            std::memcpy(bytes + at + 4, &volt, 4);
        } else if (kind == 2) {
            const unsigned int at = b.controlEntryBaseOffset +
                (unsigned int)i * b.controlEntryStride + b.controlEntryDeltaOffset;
            std::memcpy(bytes + at, &g->rawControlDelta[i], 4);
        }
    }
    return 0;
}

inline int sim_nvapi_vf_info(void* h, void* b) { return sim_nvapi_vf_read(h, b, 0); }
inline int sim_nvapi_vf_status(void* h, void* b) { return sim_nvapi_vf_read(h, b, 1); }
inline int sim_nvapi_vf_control_get(void* h, void* b) { return sim_nvapi_vf_read(h, b, 2); }

inline int sim_nvapi_vf_control_set(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    w->enter_driver("vfSetControl");
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w->gpu_from_handle(h, &gpuIdx);
    const SimFaultDecision fd = w->faultScheduler.evaluate(
        "vfSetControl", SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, w->monotonicMs);
    if (fd.kind == SIM_FAULT_FAIL_BEFORE_MUTATION || fd.kind == SIM_FAULT_TEMP_UNAVAILABLE ||
        fd.kind == SIM_FAULT_GPU_LOST) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "vfSetControl", true, 0, 0, -1, fd);
        return fd.kind == SIM_FAULT_GPU_LOST ? -6 : -1;
    }
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (g->vfSetFails) return -1;
    const VfBackendSpec& b = *g->profile.backend;
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    unsigned int version = 0;
    std::memcpy(&version, bytes, 4);
    if (version != ((b.controlVersion << 16) | b.controlBufferSize)) return -9;

    ++g->vfWriteCount;
    ++g->totalHardwareWrites;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        sim_trace_nvml(w, (int)gpuIdx, -1, "vfSetControl", true, 0, 0, 0, fd);
        return 0;
    }
    int selected = 0;
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if ((bytes[b.controlMaskOffset + (unsigned int)(i / 8)] & (1u << (i % 8))) != 0)
            ++selected;
    }
    if (g->ignoreBatchWrites && selected > 1) return 0;
    bool wroteOne = false;
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if ((bytes[b.controlMaskOffset + (unsigned int)(i / 8)] & (1u << (i % 8))) == 0)
            continue;
        if (g->ignoreVfMask[i] || g->notEditable[i]) continue;
        if (g->onePointPerBatchWrite && wroteOne) continue;
        const unsigned int at = b.controlEntryBaseOffset +
            (unsigned int)i * b.controlEntryStride + b.controlEntryDeltaOffset;
        int rawDelta = 0;
        std::memcpy(&rawDelta, bytes + at, 4);
        g->rawControlDelta[i] = rawDelta;
        wroteOne = true;
    }
    g->check_overdrive(gpuIdx, "vfSetControl");
    const int rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION ? -1 : 0;
    sim_trace_nvml(w, (int)gpuIdx, -1, "vfSetControl", true, selected, 0, rc, fd);
    return rc;
}

inline int sim_nvapi_client_locks_get(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (!g->profile.supportsClientLockTable) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int ver = 0;
    std::memcpy(&ver, bytes, 4);
    if (ver != NVAPI_CLIENT_LOCK_TABLE_VERSION_WORD) return -9;
    std::memset(bytes, 0, NVAPI_CLIENT_LOCK_TABLE_SIZE);
    std::memcpy(bytes, &ver, 4);
    const unsigned int count = 8u;
    std::memcpy(bytes + NVAPI_CLIENT_LOCK_TABLE_COUNT_OFFSET, &count, 4);
    for (unsigned int i = 0; i < count; ++i) {
        const unsigned int at = NVAPI_CLIENT_LOCK_TABLE_ENTRIES_OFFSET +
            i * NVAPI_CLIENT_LOCK_TABLE_ENTRY_STRIDE;
        std::memcpy(bytes + at, &i, 4);
        unsigned int mode = NVAPI_CLIENT_LOCK_MODE_NONE;
        unsigned int value = 0;
        if (g->pinActive && i == NVAPI_CLIENT_LOCK_ENTRY_GRAPHICS_MAX && g->pinMaxMHz > 0) {
            mode = NVAPI_CLIENT_LOCK_MODE_FREQUENCY;
            value = g->pinMaxMHz * 1000u;
        } else if (g->pinActive && i == NVAPI_CLIENT_LOCK_ENTRY_GRAPHICS_MIN && g->pinMinMHz > 0) {
            mode = NVAPI_CLIENT_LOCK_MODE_FREQUENCY;
            value = g->pinMinMHz * 1000u;
        } else if (g->voltageLockActive && i == NVAPI_CLIENT_LOCK_ENTRY_VOLTAGE) {
            mode = NVAPI_CLIENT_LOCK_MODE_VOLTAGE;
            value = g->voltageLockUv;
        }
        std::memcpy(bytes + at + NVAPI_CLIENT_LOCK_ENTRY_MODE_OFFSET, &mode, 4);
        std::memcpy(bytes + at + NVAPI_CLIENT_LOCK_ENTRY_VALUE_OFFSET, &value, 4);
    }
    return 0;
}

inline int sim_nvapi_xbar_get(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (!g->profile.supportsXbarV2) return xbar_abi::kIncompatibleVersion;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int ver = xbar_abi::kVersionV2;
    std::memset(bytes, 0, 0x61A4u);
    std::memcpy(bytes, &ver, 4);
    unsigned int mask = xbar_abi::kDomainMask;
    std::memcpy(bytes + xbar_abi::kMaskOffset, &mask, 4);
    for (unsigned int i = 0; i < xbar_abi::kDomainCount; ++i) {
        const unsigned int at = xbar_abi::kEntryBase + i * xbar_abi::kEntryStride;
        unsigned int marker = xbar_abi::kDomainMarker;
        std::memcpy(bytes + at, &marker, 4);
    }
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kXbarEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->xbarOffsetKhz, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kMsvddEntry * xbar_abi::kEntryStride + xbar_abi::kMsvddField,
                &g->xbarMsvddOffsetUv, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kSysEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->sysClkOffsetKhz, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kVideoEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->videoClkOffsetKhz, 4);
    return 0;
}

inline int sim_nvapi_xbar_set(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    w->enter_driver("xbarSetControl");
    unsigned int gpuIdx = 0;
    VirtualGpuDevice* g = w->gpu_from_handle(h, &gpuIdx);
    const SimFaultDecision fd = w->faultScheduler.evaluate(
        "xbarSetControl", SIM_FAULT_OP_WRITE, (int)gpuIdx, -1, w->monotonicMs);
    if (fd.kind == SIM_FAULT_FAIL_BEFORE_MUTATION || fd.kind == SIM_FAULT_TEMP_UNAVAILABLE ||
        fd.kind == SIM_FAULT_GPU_LOST || fd.kind == SIM_FAULT_NO_PROGRESS) {
        w->faultScheduler.note_applied(fd.ruleId);
        if (fd.kind == SIM_FAULT_NO_PROGRESS) w->advance_time(fd.value > 0 ? (unsigned long long)fd.value : 5000ull);
        sim_trace_nvml(w, (int)gpuIdx, -1, "xbarSetControl", true, 0, 0, -1, fd);
        return fd.kind == SIM_FAULT_GPU_LOST ? -6 : -1;
    }
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (!g->profile.supportsXbarV2) return xbar_abi::kIncompatibleVersion;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "xbarSetControl", true, 0, 0, 0, fd);
        return 0;
    }
    if (fd.kind == SIM_FAULT_RESET_HARDWARE) {
        g->reset_hardware_to_stock();
        w->faultScheduler.note_applied(fd.ruleId);
    }
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    std::memcpy(&g->xbarOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kXbarEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    std::memcpy(&g->xbarMsvddOffsetUv,
                bytes + xbar_abi::kEntryBase + xbar_abi::kMsvddEntry * xbar_abi::kEntryStride + xbar_abi::kMsvddField, 4);
    std::memcpy(&g->sysClkOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kSysEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    std::memcpy(&g->videoClkOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kVideoEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    ++g->xbarWriteCount;
    ++g->totalHardwareWrites;
    const int rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION ? -1 : 0;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) w->faultScheduler.note_applied(fd.ruleId);
    sim_trace_nvml(w, (int)gpuIdx, -1, "xbarSetControl", true, g->xbarOffsetKhz, g->sysClkOffsetKhz, rc, fd);
    return rc;
}

inline int sim_nvapi_clk_measure(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (!g->profile.supportsXbarV2) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int domain = 0;
    std::memcpy(&domain, bytes + 4, 4);
    unsigned int khz = 1800000u;
    if (domain == xbar_abi::kMeasureDomainXbar) khz = (unsigned int)(2100000 + g->xbarOffsetKhz);
    else if (domain == xbar_abi::kMeasureDomainSys) khz = (unsigned int)(1900000 + g->sysClkOffsetKhz);
    std::memcpy(bytes + xbar_abi::kMeasureValueOffset, &khz, 4);
    return 0;
}

inline int sim_nvapi_volt_rails_get(void* h, void* buffer) {
    VirtualOsWorld* w = active_world();
    if (!w || !buffer) return -5;
    VirtualGpuDevice* g = w->gpu_from_handle(h);
    if (!g || !g->present || g->nvapiHandleInvalidated || g->gpuLost) return -6;
    if (!g->profile.supportsVoltRails) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int uv = (unsigned int)(850000 + g->xbarMsvddOffsetUv);
    std::memcpy(bytes + xbar_abi::kVoltRailsValueOffset, &uv, 4);
    return 0;
}

inline void* sim_nvapi_query_interface(unsigned int id) {
    VirtualOsWorld* w = active_world();
    if (!w || !w->nvapiInstalled) return nullptr;
    switch (id) {
        case NVAPI_INIT_ID: return reinterpret_cast<void*>(sim_nvapi_init);
        case NVAPI_ENUM_GPU_ID: return reinterpret_cast<void*>(sim_nvapi_enum_gpus);
        case NVAPI_GET_NAME_ID: return reinterpret_cast<void*>(sim_nvapi_get_name);
        case NVAPI_GPU_GET_PCI_IDENTIFIERS_ID: return reinterpret_cast<void*>(sim_nvapi_get_pci_ids);
        case NVAPI_GPU_GET_BUS_ID_ID: return reinterpret_cast<void*>(sim_nvapi_get_bus_id);
        case NVAPI_GPU_GET_BUS_SLOT_ID_ID: return reinterpret_cast<void*>(sim_nvapi_get_bus_slot_id);
        case NVAPI_GPU_GET_ARCH_INFO_ID: return reinterpret_cast<void*>(sim_nvapi_get_arch_info);
        case NVAPI_CLIENT_LOCK_TABLE_GET: return reinterpret_cast<void*>(sim_nvapi_client_locks_get);
        case xbar_abi::kGetControl: return reinterpret_cast<void*>(sim_nvapi_xbar_get);
        case xbar_abi::kSetControl: return reinterpret_cast<void*>(sim_nvapi_xbar_set);
        case xbar_abi::kClkMeasure: return reinterpret_cast<void*>(sim_nvapi_clk_measure);
        case xbar_abi::kVoltRailsGet: return reinterpret_cast<void*>(sim_nvapi_volt_rails_get);
        default: break;
    }
    if (id == g_vfBackendBlackwell.getInfoId) return reinterpret_cast<void*>(sim_nvapi_vf_info);
    if (id == g_vfBackendBlackwell.getStatusId) return reinterpret_cast<void*>(sim_nvapi_vf_status);
    if (id == g_vfBackendBlackwell.getControlId) return reinterpret_cast<void*>(sim_nvapi_vf_control_get);
    if (id == g_vfBackendBlackwell.setControlId) return reinterpret_cast<void*>(sim_nvapi_vf_control_set);
    return nullptr;
}

inline void* sim_nvml_symbol(const char* name) {
    if (!name) return nullptr;
    if (std::strcmp(name, "nvmlInit_v2") == 0) return reinterpret_cast<void*>(sim_nvml_init);
    if (std::strcmp(name, "nvmlShutdown") == 0) return reinterpret_cast<void*>(sim_nvml_shutdown);
    if (std::strcmp(name, "nvmlDeviceGetCount_v2") == 0) return reinterpret_cast<void*>(sim_nvml_get_count);
    if (std::strcmp(name, "nvmlDeviceGetHandleByIndex_v2") == 0) return reinterpret_cast<void*>(sim_nvml_get_handle);
    if (std::strcmp(name, "nvmlDeviceGetPciInfo_v3") == 0 ||
        std::strcmp(name, "nvmlDeviceGetPciInfo_v2") == 0 ||
        std::strcmp(name, "nvmlDeviceGetPciInfo") == 0) return reinterpret_cast<void*>(sim_nvml_get_pci);
    if (std::strcmp(name, "nvmlDeviceGetName") == 0) return reinterpret_cast<void*>(sim_nvml_get_name);
    if (std::strcmp(name, "nvmlDeviceGetUUID") == 0) return reinterpret_cast<void*>(sim_nvml_get_uuid);
    if (std::strcmp(name, "nvmlDeviceGetArchitecture") == 0) return reinterpret_cast<void*>(sim_nvml_get_arch);
    if (std::strcmp(name, "nvmlDeviceGetPerformanceState") == 0) return reinterpret_cast<void*>(sim_nvml_get_pstate);
    if (std::strcmp(name, "nvmlDeviceGetPowerManagementLimit") == 0) return reinterpret_cast<void*>(sim_nvml_get_power);
    if (std::strcmp(name, "nvmlDeviceGetPowerManagementDefaultLimit") == 0) return reinterpret_cast<void*>(sim_nvml_get_power_default);
    if (std::strcmp(name, "nvmlDeviceGetPowerManagementLimitConstraints") == 0) return reinterpret_cast<void*>(sim_nvml_get_power_constraints);
    if (std::strcmp(name, "nvmlDeviceSetPowerManagementLimit") == 0) return reinterpret_cast<void*>(sim_nvml_set_power);
    if (std::strcmp(name, "nvmlDeviceGetClockOffsets") == 0) return reinterpret_cast<void*>(sim_nvml_get_clock_offsets);
    if (std::strcmp(name, "nvmlDeviceSetClockOffsets") == 0) return reinterpret_cast<void*>(sim_nvml_set_clock_offsets);
    if (std::strcmp(name, "nvmlDeviceGetGpcClkVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_get_gpc_vf_offset);
    if (std::strcmp(name, "nvmlDeviceGetMemClkVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_get_mem_vf_offset);
    if (std::strcmp(name, "nvmlDeviceGetGpcClkMinMaxVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_get_gpc_minmax);
    if (std::strcmp(name, "nvmlDeviceGetMemClkMinMaxVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_get_mem_minmax);
    if (std::strcmp(name, "nvmlDeviceSetGpcClkVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_set_gpc_vf_offset);
    if (std::strcmp(name, "nvmlDeviceSetMemClkVfOffset") == 0) return reinterpret_cast<void*>(sim_nvml_set_mem_vf_offset);
    if (std::strcmp(name, "nvmlDeviceGetNumFans") == 0) return reinterpret_cast<void*>(sim_nvml_get_num_fans);
    if (std::strcmp(name, "nvmlDeviceGetMinMaxFanSpeed") == 0) return reinterpret_cast<void*>(sim_nvml_get_minmax_fan);
    if (std::strcmp(name, "nvmlDeviceGetFanControlPolicy_v2") == 0) return reinterpret_cast<void*>(sim_nvml_get_fan_policy);
    if (std::strcmp(name, "nvmlDeviceSetFanControlPolicy") == 0) return reinterpret_cast<void*>(sim_nvml_set_fan_policy);
    if (std::strcmp(name, "nvmlDeviceGetFanSpeed_v2") == 0) return reinterpret_cast<void*>(sim_nvml_get_fan_speed);
    if (std::strcmp(name, "nvmlDeviceGetTargetFanSpeed") == 0) return reinterpret_cast<void*>(sim_nvml_get_target_fan);
    if (std::strcmp(name, "nvmlDeviceGetFanSpeedRPM") == 0) return reinterpret_cast<void*>(sim_nvml_get_fan_rpm);
    if (std::strcmp(name, "nvmlDeviceSetFanSpeed_v2") == 0) return reinterpret_cast<void*>(sim_nvml_set_fan_speed);
    if (std::strcmp(name, "nvmlDeviceSetDefaultFanSpeed_v2") == 0) return reinterpret_cast<void*>(sim_nvml_set_default_fan);
    if (std::strcmp(name, "nvmlDeviceGetCoolerInfo") == 0) return reinterpret_cast<void*>(sim_nvml_get_cooler_info);
    if (std::strcmp(name, "nvmlDeviceGetTemperature") == 0) return reinterpret_cast<void*>(sim_nvml_get_temperature);
    if (std::strcmp(name, "nvmlDeviceSetGpuLockedClocks") == 0) return reinterpret_cast<void*>(sim_nvml_set_locked_clocks);
    if (std::strcmp(name, "nvmlDeviceResetGpuLockedClocks") == 0) return reinterpret_cast<void*>(sim_nvml_reset_locked_clocks);
    if (std::strcmp(name, "nvmlDeviceGetClock") == 0) return reinterpret_cast<void*>(sim_nvml_get_clock);
    if (std::strcmp(name, "nvmlDeviceGetMaxClockInfo") == 0) return reinterpret_cast<void*>(sim_nvml_get_max_clock);
    if (std::strcmp(name, "nvmlDeviceGetUtilizationRates") == 0) return reinterpret_cast<void*>(sim_nvml_get_util);
    if (std::strcmp(name, "nvmlDeviceGetPowerUsage") == 0) return reinterpret_cast<void*>(sim_nvml_get_power_usage);
    return nullptr;
}

inline void sim_fill_nvml_api(NvmlApi& a) {
    a = NvmlApi{};
    a.init = sim_nvml_init;
    a.shutdown = sim_nvml_shutdown;
    a.getCount = sim_nvml_get_count;
    a.getHandleByIndex = sim_nvml_get_handle;
    a.getPciInfo = sim_nvml_get_pci;
    a.getPowerLimit = sim_nvml_get_power;
    a.getPowerDefaultLimit = sim_nvml_get_power_default;
    a.getPowerConstraints = sim_nvml_get_power_constraints;
    a.setPowerLimit = sim_nvml_set_power;
    a.getClockOffsets = sim_nvml_get_clock_offsets;
    a.setClockOffsets = sim_nvml_set_clock_offsets;
    a.getPerformanceState = sim_nvml_get_pstate;
    a.getArchitecture = sim_nvml_get_arch;
    a.getGpcClkVfOffset = sim_nvml_get_gpc_vf_offset;
    a.getMemClkVfOffset = sim_nvml_get_mem_vf_offset;
    a.getGpcClkMinMaxVfOffset = sim_nvml_get_gpc_minmax;
    a.getMemClkMinMaxVfOffset = sim_nvml_get_mem_minmax;
    a.setGpcClkVfOffset = sim_nvml_set_gpc_vf_offset;
    a.setMemClkVfOffset = sim_nvml_set_mem_vf_offset;
    a.getNumFans = sim_nvml_get_num_fans;
    a.getMinMaxFanSpeed = sim_nvml_get_minmax_fan;
    a.getFanControlPolicy = sim_nvml_get_fan_policy;
    a.setFanControlPolicy = sim_nvml_set_fan_policy;
    a.getFanSpeed = sim_nvml_get_fan_speed;
    a.getTargetFanSpeed = sim_nvml_get_target_fan;
    a.getFanSpeedRpm = sim_nvml_get_fan_rpm;
    a.setFanSpeed = sim_nvml_set_fan_speed;
    a.setDefaultFanSpeed = sim_nvml_set_default_fan;
    a.getCoolerInfo = sim_nvml_get_cooler_info;
    a.getTemperature = sim_nvml_get_temperature;
    a.getClock = sim_nvml_get_clock;
    a.getMaxClock = sim_nvml_get_max_clock;
    a.getUtilization = sim_nvml_get_util;
    a.getPowerUsage = sim_nvml_get_power_usage;
    a.setGpuLockedClocks = sim_nvml_set_locked_clocks;
    a.resetGpuLockedClocks = sim_nvml_reset_locked_clocks;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_DRIVER_DISPATCH_H
