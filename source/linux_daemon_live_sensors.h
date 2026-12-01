// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Included daemon shard (linux_daemon_snapshot_runtime.cpp): the v40 live
// sensor record (service_live_sensors.h).  Read by populate_snapshot() on every
// state request, i.e. at the cadence the TUI/CLI already poll; no new thread,
// timer or poll loop.  A failed or missing NVML getter leaves the reading's
// bit clear, which clients show as unavailable rather than 0.

// Caller holds g_lock (populate_snapshot()).
static void linux_daemon_read_live_sensors(LinuxGpuController& ctl, ServiceSnapshot* s) {
    ServiceLiveSensors& live = s->liveSensors;
    const NvmlApi& nvml = ctl.gpu.nvml;
    unsigned int mhz = 0;
    if (nvml.getClock &&
        nvml.getClock(ctl.gpu.nvmlDevice, NVML_CLOCK_GRAPHICS, NVML_CLOCK_ID_CURRENT, &mhz) == NVML_SUCCESS)
        service_live_sensors_set(&live, SERVICE_SENSOR_GRAPHICS_CLOCK, &live.graphicsClockMHz, mhz);
    if (nvml.getClock &&
        nvml.getClock(ctl.gpu.nvmlDevice, NVML_CLOCK_MEM, NVML_CLOCK_ID_CURRENT, &mhz) == NVML_SUCCESS)
        service_live_sensors_set(&live, SERVICE_SENSOR_MEMORY_CLOCK, &live.memoryClockMHz, mhz);
    unsigned int powerMw = 0;
    if (nvml.getPowerUsage && nvml.getPowerUsage(ctl.gpu.nvmlDevice, &powerMw) == NVML_SUCCESS)
        service_live_sensors_set(&live, SERVICE_SENSOR_POWER_DRAW, &live.powerDrawmW, powerMw);
    nvmlUtilization_t util = {};
    if (nvml.getUtilization && nvml.getUtilization(ctl.gpu.nvmlDevice, &util) == NVML_SUCCESS &&
        util.gpu <= 100 && util.memory <= 100) {
        service_live_sensors_set(&live, SERVICE_SENSOR_GPU_UTIL, &live.gpuUtilPct, util.gpu);
        service_live_sensors_set(&live, SERVICE_SENSOR_MEMORY_UTIL, &live.memoryUtilPct, util.memory);
    }
    // One line per change of WHICH readings work, never per state read.
    static gc_u32 lastMask = 0xFFFFFFFFu;
    if (live.validMask != lastMask) {
        dlog("daemon live sensors: available=0x%02x (was 0x%02x) gfx=%u mem=%u powerMw=%u util=%u\n",
             (unsigned int)live.validMask, (unsigned int)(lastMask == 0xFFFFFFFFu ? 0 : lastMask),
             (unsigned int)live.graphicsClockMHz, (unsigned int)live.memoryClockMHz,
             (unsigned int)live.powerDrawmW, (unsigned int)live.gpuUtilPct);
        lastMask = live.validMask;
    }
}

// Tach of one fan; a board without a tach (or an older driver) leaves the
// RPM unread rather than reporting 0 rpm.
static void linux_daemon_read_fan_rpm(LinuxGpuController& ctl, ServiceSnapshot* s, unsigned int fan) {
    if (!ctl.gpu.nvml.getFanSpeedRpm || fan >= MAX_GPU_FANS) return;
    nvmlFanSpeedInfo_t info = {};
    info.version = nvmlFanSpeedInfo_v1;
    info.fan = fan;
    if (ctl.gpu.nvml.getFanSpeedRpm(ctl.gpu.nvmlDevice, &info) != NVML_SUCCESS) return;
    s->fanRpm[fan] = info.speed;
    s->liveSensors.fanRpmValidMask |= 1u << fan;
}
