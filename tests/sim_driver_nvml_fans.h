// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The fan half of the virtual NVML (sim_driver_nvml.h).

#ifndef GREEN_CURVE_TESTS_SIM_DRIVER_NVML_FANS_H
#define GREEN_CURVE_TESTS_SIM_DRIVER_NVML_FANS_H

#include "sim_driver_nvml.h"

namespace gc_sim {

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
    if (!lo || !hi) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetMinMaxFanSpeed");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (g->profile.fanCount == 0 || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    *lo = g->profile.fanMinPct;
    *hi = g->profile.fanMaxPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_fan_policy(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetFanControlPolicy_v2", (int)fan);
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].policyReadUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].policyReadFails) return NVML_ERROR_UNKNOWN;
    if (call.false_readback()) {
        *out = (unsigned int)call.fault.value;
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
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanControlPolicy", true, (int)fan, (int)policy, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    g->fans[fan].policy = policy;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION || fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
    const nvmlReturn_t rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION
        ? NVML_ERROR_UNKNOWN : NVML_SUCCESS;
    sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanControlPolicy", true,
                   (int)fan, (int)policy, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_fan_speed(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetFanSpeed_v2", (int)fan);
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    g->update_fan_kinematics();
    if (call.false_readback()) {
        *out = call.fault.value >= 0 ? (unsigned int)call.fault.value : g->fans[fan].measuredDutyPct;
        return NVML_SUCCESS;
    }
    *out = g->fans[fan].measuredDutyPct;
    if (g->fans[fan].spinUpLagNextRead) g->fans[fan].spinUpLagNextRead = false;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_target_fan(nvmlDevice_t dev, unsigned int fan, unsigned int* out) {
    if (!out) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetTargetFanSpeed", (int)fan);
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (fan >= g->profile.fanCount || g->profile.fanCountRefused) return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[fan].targetReadUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    if (call.false_readback()) {
        *out = call.fault.value >= 0 ? (unsigned int)call.fault.value : g->fans[fan].targetDutyPct;
        return NVML_SUCCESS;
    }
    *out = g->fans[fan].targetDutyPct;
    return NVML_SUCCESS;
}

inline nvmlReturn_t sim_nvml_get_fan_rpm(nvmlDevice_t dev, nvmlFanSpeedInfo_t* info) {
    if (!info) return NVML_ERROR_INVALID_ARGUMENT;
    SimNvmlRead call(dev, "nvmlDeviceGetFanSpeedRPM", (int)info->fan);
    if (call.err != NVML_SUCCESS) return call.err;
    VirtualGpuDevice* g = call.gpu;
    if (info->fan >= g->profile.fanCount || g->profile.fanCountRefused)
        return NVML_ERROR_NOT_SUPPORTED;
    if (g->fans[info->fan].rpmUnsupported) return NVML_ERROR_NOT_SUPPORTED;
    g->update_fan_kinematics();
    if (call.false_readback()) {
        info->speed = call.fault.value >= 0 ? (unsigned int)call.fault.value : 0u;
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
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setFanSpeed", true, (int)fan, (int)pct, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    unsigned int clamped = fd.kind == SIM_FAULT_CLAMP_OUTPUT ? (unsigned int)fd.value : pct;
    if (clamped < g->profile.fanMinPct) clamped = g->profile.fanMinPct;
    if (clamped > g->profile.fanMaxPct) clamped = g->profile.fanMaxPct;
    g->fans[fan].policy = NVML_FAN_POLICY_MANUAL;
    g->fans[fan].targetDutyPct = clamped;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION || fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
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
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setDefaultFanSpeed", true, (int)fan, 0, (int)NVML_SUCCESS, fd);
        return NVML_SUCCESS;
    }
    g->fans[fan].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    ++g->fanWriteCount;
    ++g->totalHardwareWrites;
    g->update_fan_kinematics();
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION || fd.kind == SIM_FAULT_CLAMP_OUTPUT) w->faultScheduler.note_applied(fd.ruleId);
    const nvmlReturn_t rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION
        ? NVML_ERROR_UNKNOWN : NVML_SUCCESS;
    sim_trace_nvml(w, (int)gpuIdx, (int)fan, "setDefaultFanSpeed", true,
                   (int)fan, 0, (int)rc, fd);
    return rc;
}

inline nvmlReturn_t sim_nvml_get_cooler_info(nvmlDevice_t dev, nvmlCoolerInfo_t* info) {
    if (!info) return NVML_ERROR_INVALID_ARGUMENT;
    const SimNvmlRead call(dev, "nvmlDeviceGetCoolerInfo");
    if (call.err != NVML_SUCCESS) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (info->index >= g->profile.fanCount) return NVML_ERROR_NOT_SUPPORTED;
    info->signalType = NVML_THERMAL_COOLER_SIGNAL_VARIABLE;
    info->target = NVML_THERMAL_COOLER_TARGET_GPU;
    return NVML_SUCCESS;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_DRIVER_NVML_FANS_H
