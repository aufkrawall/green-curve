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

#include "live_sensor_strip.h"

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
    // Synchronize g_app.liveSensors under g_appLock so concurrent pipe
    // snapshot readers (populate_service_snapshot_locked) never observe a
    // torn struct.
    gc_u32 previousMask = 0;
    EnterCriticalSection(&g_appLock);
    previousMask = g_app.liveSensors.validMask;
    g_app.liveSensors = live;
    LeaveCriticalSection(&g_appLock);
    if (live.validMask != previousMask)
        debug_log("service live sensors: available=0x%02x (was 0x%02x) gfx=%u mem=%u powerMw=%u util=%u\n",
                  (unsigned int)live.validMask,
                  (unsigned int)previousMask,
                  (unsigned int)live.graphicsClockMHz, (unsigned int)live.memoryClockMHz,
                  (unsigned int)live.powerDrawmW, (unsigned int)live.gpuUtilPct);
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

// The readout live_sensor_strip.h formats, from this process's state: the
// service's own reading in the service (the --dump file), the last adopted
// snapshot in the GUI (the graph header row).  Uses the stack-allocated field
// view (live_sensor_readout_from_fields()) to avoid allocating a full 4.6 KB
// ServiceSnapshot on every telemetry tick and graph repaint.
static LiveSensorReadout live_sensor_readout_from_app() {
    LiveSensorReadoutInput in = {};
    in.initialized = g_app.loaded;
    if (app_is_service_process()) {
        EnterCriticalSection(&g_appLock);
        in.liveSensors = service_live_sensors_for_snapshot();
        LeaveCriticalSection(&g_appLock);
    } else {
        in.liveSensors = g_app.liveSensors;
    }
    in.gpuTemperatureValid = g_app.gpuTemperatureValid != 0;
    in.gpuTemperatureC = g_app.gpuTemperatureC;
    in.fanCount = g_app.fanCount;
    in.fanControlKnownAbsent = fan_control_known_absent(
        g_app.fanCount > 0,
        gpu_capability_domain_is_missing(
            gpu_capability_get(&g_app.gpuCapability, SERVICE_MUTATION_DOMAIN_FAN)));
    in.fan0Percent = g_app.fanPercent[0];
    in.fan0Rpm = g_app.fanRpm[0];
    in.powerLimitCurrentmW = g_app.powerLimitCurrentmW;
    in.curve = g_app.curve;
    return live_sensor_readout_from_fields(in);
}

// The --json snapshot's live fields (one line in write_json_snapshot(), which
// is at its size limit).  Unread values are null; the voltage is an estimate.
// Service file commands are serialized, so one static buffer is enough.
static const char* live_sensors_json_fields() {
    static char json[512];
    const LiveSensorReadout r = live_sensor_readout_from_app();
    char gfx[16] = "null", mem[16] = "null", power[16] = "null", util[16] = "null",
         est[16] = "null", point[16] = "null";
    if (r.gfxValid) StringCchPrintfA(gfx, ARRAY_COUNT(gfx), "%u", r.gfxMHz);
    if (r.memValid) StringCchPrintfA(mem, ARRAY_COUNT(mem), "%u", r.memMHz);
    if (r.powerValid) StringCchPrintfA(power, ARRAY_COUNT(power), "%u", r.powermW);
    if (r.utilValid) StringCchPrintfA(util, ARRAY_COUNT(util), "%u", r.utilPct);
    if (r.volt.result == VF_VOLTAGE_ESTIMATE_OK) {
        StringCchPrintfA(est, ARRAY_COUNT(est), "%u", r.volt.voltageMv);
        StringCchPrintfA(point, ARRAY_COUNT(point), "%d", r.volt.pointIndex);
    }
    StringCchPrintfA(json, ARRAY_COUNT(json),
        "  \"graphics_clock_mhz\": %s,\n  \"memory_clock_mhz\": %s,\n"
        "  \"power_draw_mw\": %s,\n  \"gpu_util_pct\": %s,\n"
        "  \"estimated_voltage_mv\": %s,\n  \"estimated_voltage_point\": %s,\n"
        "  \"estimated_voltage_status\": \"%s\",\n  \"estimated_voltage_measured\": false,\n",
        gfx, mem, power, util, est, point, vf_voltage_estimate_result_name(r.volt.result));
    return json;
}
