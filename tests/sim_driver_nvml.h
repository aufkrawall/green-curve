// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The virtual driver's NVML functions, backed by VirtualOsWorld.  Each one asks the
// fault scheduler first and then answers from the card.

#ifndef GREEN_CURVE_TESTS_SIM_DRIVER_NVML_H
#define GREEN_CURVE_TESTS_SIM_DRIVER_NVML_H

#include "sim_virtual_world.h"

namespace gc_sim {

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

// One read of one GPU: the fault due for it, then what the card itself answers.
struct SimNvmlRead {
    VirtualGpuDevice* gpu = nullptr;
    SimFaultDecision fault{};
    nvmlReturn_t err = NVML_ERROR_UNINITIALIZED;

    SimNvmlRead(nvmlDevice_t dev, const char* api, unsigned int fan = ~0u) {
        VirtualOsWorld* w = active_world();
        unsigned int gpuIdx = 0;
        gpu = w ? w->gpu_from_handle(dev, &gpuIdx) : nullptr;
        if (!sim_nvml_ready_check(w, api, SIM_FAULT_OP_READ, gpu ? (int)gpuIdx : -1, (int)fan, &fault, &err)) return;
        err = !gpu || !gpu->present ? NVML_ERROR_NOT_FOUND : gpu->gpuLost ? NVML_ERROR_GPU_IS_LOST : NVML_SUCCESS;
    }
    // The fault replaces the value that is read.
    bool false_readback() const {
        if (fault.kind != SIM_FAULT_STALE_READBACK && fault.kind != SIM_FAULT_CONTRADICTORY_READBACK) return false;
        active_world()->faultScheduler.note_applied(fault.ruleId);
        return true;
    }
};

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
    if (!pci) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetPciInfo_v3");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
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
    if (!buf || len == 0) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetName");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    std::snprintf(buf, len, "%s", g->profile.name);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_uuid(nvmlDevice_t dev, char* buf, unsigned int len) {
    if (!buf || len == 0) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetUUID");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    std::snprintf(buf, len, "%s", g->profile.uuid);
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_arch(nvmlDevice_t dev, unsigned int* arch) {
    if (!arch) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetArchitecture");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *arch = g->profile.nvmlArch;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_pstate(nvmlDevice_t dev, unsigned int* pstate) {
    if (!pstate) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetPerformanceState");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *pstate = g->loadWatts >= 80 ? NVML_PSTATE_0 : NVML_PSTATE_8;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power(nvmlDevice_t dev, unsigned int* mw) {
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetPowerManagementLimit");
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerReadFails) return NVML_ERROR_UNKNOWN;
    if (call.false_readback()) {
        *mw = call.fault.value > 0 ? (unsigned int)call.fault.value : g->profile.powerDefaultMw;
        return NVML_SUCCESS;
    }
    *mw = g->powerLimitMw;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_default(nvmlDevice_t dev, unsigned int* mw) {
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetPowerManagementDefaultLimit");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (!g->profile.powerSupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->powerReadFails) return NVML_ERROR_UNKNOWN;
    *mw = g->profile.powerDefaultMw;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_constraints(nvmlDevice_t dev, unsigned int* lo, unsigned int* hi) {
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetPowerManagementLimitConstraints");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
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
    if (!v) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetClockOffsets");
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (!g->profile.modernClockOffsetsApi) return NVML_ERROR_NOT_SUPPORTED;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    if (v->type == NVML_CLOCK_GRAPHICS) {
        if (call.false_readback()) {
            v->clockOffsetMHz = call.fault.value;
        } else {
            v->clockOffsetMHz = g->scalarGpuOffsetP0MHz;
        }
        v->minClockOffsetMHz = g->profile.scalarGpuMinMHz;
        v->maxClockOffsetMHz = g->profile.scalarGpuMaxMHz;
        return NVML_SUCCESS;
    }
    if (v->type == NVML_CLOCK_MEM) {
        if (call.false_readback()) {
            v->clockOffsetMHz = call.fault.value;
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
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetGpcClkVfOffset");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    *out = g->scalarGpuOffsetGlobalMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_mem_vf_offset(nvmlDevice_t dev, int* out) {
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetMemClkVfOffset");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (g->clockOffsetReadFails) return NVML_ERROR_UNKNOWN;
    *out = g->scalarMemOffsetGlobalEffMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_gpc_minmax(nvmlDevice_t dev, int* lo, int* hi) {
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetGpcClkMinMaxVfOffset");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *lo = g->profile.scalarGpuMinMHz;
    *hi = g->profile.scalarGpuMaxMHz;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_mem_minmax(nvmlDevice_t dev, int* lo, int* hi) {
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetMemClkMinMaxVfOffset");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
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

inline nvmlReturn_t sim_nvml_get_temperature(nvmlDevice_t dev, unsigned int, unsigned int* temp) {
    if (!temp) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetTemperature");
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (g->tempReadFails) return NVML_ERROR_UNKNOWN;
    if (call.false_readback()) {
        *temp = (unsigned int)(call.fault.value > 0 ? call.fault.value : g->lastReadTempC);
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
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetClock");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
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
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetMaxClockInfo");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *out = g->profile.pointCount > 0 ? g->profile.stockBaseKHz[g->top_point()] / 1000u : 2000u;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_util(nvmlDevice_t dev, nvmlUtilization_t* out) {
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetUtilizationRates");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    out->gpu = g->utilizationGpuPct;
    out->memory = g->utilizationMemPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_power_usage(nvmlDevice_t dev, unsigned int* mw) {
    if (!mw) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetPowerUsage");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *mw = (unsigned int)g->loadWatts * 1000u;
    return NVML_SUCCESS;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_DRIVER_NVML_H
