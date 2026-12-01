// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The service's v40 live sensor record (service_live_sensors.h): current
// graphics/memory clock, board power draw and utilization, plus which fan
// duty/tach values the last fan read actually measured.
//
// Read inside the telemetry request the GUI already sends once per second
// (service_refresh_telemetry_for_request(), runtime lock held); no new thread,
// timer or poll loop.  A short minimum interval keeps several clients asking
// at once from multiplying NVML calls.

static const ULONGLONG SERVICE_LIVE_SENSOR_MIN_INTERVAL_MS = 500;
static ULONGLONG g_serviceLiveSensorsReadTickMs = 0;

// Caller holds the service runtime lock.
static void service_refresh_live_sensors() {
    const ULONGLONG now = GetTickCount64();
    if (g_serviceLiveSensorsReadTickMs != 0 &&
        now - g_serviceLiveSensorsReadTickMs < SERVICE_LIVE_SENSOR_MIN_INTERVAL_MS)
        return;
    g_serviceLiveSensorsReadTickMs = now;
    ServiceLiveSensors live = {};
    if (nvml_ensure_ready()) {
        unsigned int mhz = 0;
        if (g_nvml_api.getClock &&
            g_nvml_api.getClock(g_app.nvmlDevice, NVML_CLOCK_GRAPHICS,
                                NVML_CLOCK_ID_CURRENT, &mhz) == NVML_SUCCESS)
            service_live_sensors_set(&live, SERVICE_SENSOR_GRAPHICS_CLOCK,
                                     &live.graphicsClockMHz, mhz);
        if (g_nvml_api.getClock &&
            g_nvml_api.getClock(g_app.nvmlDevice, NVML_CLOCK_MEM,
                                NVML_CLOCK_ID_CURRENT, &mhz) == NVML_SUCCESS)
            service_live_sensors_set(&live, SERVICE_SENSOR_MEMORY_CLOCK,
                                     &live.memoryClockMHz, mhz);
        unsigned int powerMw = 0;
        if (g_nvml_api.getPowerUsage &&
            g_nvml_api.getPowerUsage(g_app.nvmlDevice, &powerMw) == NVML_SUCCESS)
            service_live_sensors_set(&live, SERVICE_SENSOR_POWER_DRAW,
                                     &live.powerDrawmW, powerMw);
        nvmlUtilization_t util = {};
        if (g_nvml_api.getUtilization &&
            g_nvml_api.getUtilization(g_app.nvmlDevice, &util) == NVML_SUCCESS &&
            util.gpu <= 100 && util.memory <= 100) {
            service_live_sensors_set(&live, SERVICE_SENSOR_GPU_UTIL,
                                     &live.gpuUtilPct, util.gpu);
            service_live_sensors_set(&live, SERVICE_SENSOR_MEMORY_UTIL,
                                     &live.memoryUtilPct, util.memory);
        }
    }
    // One line per change of WHICH readings work, never per refresh.
    if (live.validMask != g_app.liveSensors.validMask)
        debug_log("service live sensors: available=0x%02x (was 0x%02x) gfx=%u mem=%u powerMw=%u util=%u\n",
                  (unsigned int)live.validMask,
                  (unsigned int)g_app.liveSensors.validMask,
                  (unsigned int)live.graphicsClockMHz, (unsigned int)live.memoryClockMHz,
                  (unsigned int)live.powerDrawmW, (unsigned int)live.gpuUtilPct);
    g_app.liveSensors = live;
}

// The record a published snapshot carries.  Fan validity comes from the last
// nvml_read_fans(), which resets its per-fan flags on every read.
static ServiceLiveSensors service_live_sensors_for_snapshot() {
    ServiceLiveSensors live = g_app.liveSensors;
    live.fanPercentValidMask = 0;
    live.fanRpmValidMask = 0;
    for (unsigned int fan = 0; fan < g_app.fanCount && fan < MAX_GPU_FANS; ++fan) {
        if (g_app.readback.fan.measured[fan]) live.fanPercentValidMask |= 1u << fan;
        if (g_app.readback.fan.rpm[fan]) live.fanRpmValidMask |= 1u << fan;
    }
    return live;
}
