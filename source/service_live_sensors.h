// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Protocol v40 wire record, split out of service_protocol.h (size ratchet);
// included by it right before ServiceSnapshot, which carries it last.
#ifndef GREEN_CURVE_SERVICE_LIVE_SENSORS_H
#define GREEN_CURVE_SERVICE_LIVE_SENSORS_H

// v40: what the driver is doing right now, for the live sensor strip (Windows
// graph header, Linux TUI header row, --dump-live / --json-live).  Read by the
// producer on the telemetry refresh it already performs (Windows: the service's
// telemetry request under its existing >= 1 s throttle; Linux: every daemon
// state read).  A value counts only when its validMask bit is set: a failed or
// unsupported NVML read leaves the bit clear and the value 0, and clients show
// it as unavailable, never as a measured 0.
//
// There is deliberately no voltage here.  NVML has no core-voltage reading;
// clients ESTIMATE the active voltage from the live VF curve and this record's
// graphics clock (vf_voltage_estimate_policy.h) and label it as an estimate.
enum ServiceLiveSensorBits : gc_u32 {
    SERVICE_SENSOR_GRAPHICS_CLOCK = 1u << 0,  // current graphics clock, MHz
    SERVICE_SENSOR_MEMORY_CLOCK = 1u << 1,    // current memory clock, MHz (NVML's unit)
    SERVICE_SENSOR_POWER_DRAW = 1u << 2,      // board power draw, mW
    SERVICE_SENSOR_GPU_UTIL = 1u << 3,        // graphics engine utilization, %
    SERVICE_SENSOR_MEMORY_UTIL = 1u << 4,     // memory controller utilization, %
    SERVICE_SENSOR_ALL = (1u << 5) - 1u,
};

struct ServiceLiveSensors {
    gc_u32 validMask;         // ServiceLiveSensorBits
    gc_u32 graphicsClockMHz;
    gc_u32 memoryClockMHz;
    gc_u32 powerDrawmW;
    gc_u32 gpuUtilPct;
    gc_u32 memoryUtilPct;
    // Bit i: ServiceSnapshot::fanPercent[i] / fanRpm[i] is a measurement.
    // Before v40 a zero could mean "stopped" or "not read"; the strip must
    // tell them apart.
    gc_u32 fanPercentValidMask;
    gc_u32 fanRpmValidMask;
};
static_assert(sizeof(ServiceLiveSensors) == 32, "ServiceLiveSensors is a fixed wire record");

static inline bool service_live_sensors_wire_valid(const ServiceLiveSensors* s) {
    if (!s) return false;
    if ((s->validMask & ~(gc_u32)SERVICE_SENSOR_ALL) != 0 ||
        (s->fanPercentValidMask >> MAX_GPU_FANS) != 0 ||
        (s->fanRpmValidMask >> MAX_GPU_FANS) != 0)
        return false;
    // A value without its bit is a fabricated reading.
    if ((!(s->validMask & SERVICE_SENSOR_GRAPHICS_CLOCK) && s->graphicsClockMHz) ||
        (!(s->validMask & SERVICE_SENSOR_MEMORY_CLOCK) && s->memoryClockMHz) ||
        (!(s->validMask & SERVICE_SENSOR_POWER_DRAW) && s->powerDrawmW) ||
        (!(s->validMask & SERVICE_SENSOR_GPU_UTIL) && s->gpuUtilPct) ||
        (!(s->validMask & SERVICE_SENSOR_MEMORY_UTIL) && s->memoryUtilPct))
        return false;
    return s->gpuUtilPct <= 100 && s->memoryUtilPct <= 100;
}

// A stateless refusal carries none: every byte zero.
static inline bool service_live_sensors_is_zero(const ServiceLiveSensors& s) {
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&s);
    for (unsigned int i = 0; i < sizeof(s); ++i)
        if (bytes[i]) return false;
    return true;
}

// Producer helper: record one reading.  Keeps the "bit set <=> value is a
// measurement" rule in one place for both platforms.
static inline void service_live_sensors_set(ServiceLiveSensors* s, gc_u32 bit,
                                            gc_u32* field, gc_u32 value) {
    if (!s || !field) return;
    s->validMask |= bit;
    *field = value;
}

#endif // GREEN_CURVE_SERVICE_LIVE_SENSORS_H
