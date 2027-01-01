// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// How the services find the virtual driver: NvAPI by function id, NVML by symbol
// name or as a filled table.  The Linux simulation uses it through
// pl_open_driver_library() / pl_lib_sym(), the Windows one through g_nvml_api and
// nvapi_qi().

#ifndef GREEN_CURVE_TESTS_SIM_DRIVER_DISPATCH_H
#define GREEN_CURVE_TESTS_SIM_DRIVER_DISPATCH_H

#include "sim_driver_nvapi.h"
#include "sim_driver_nvml.h"
#include "sim_driver_nvml_fans.h"

namespace gc_sim {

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
