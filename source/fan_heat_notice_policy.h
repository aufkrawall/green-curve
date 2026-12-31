// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// What a client says when the GPU gets critically hot while the user's own fan
// setting holds the fans below full speed.  The setting is obeyed -- the GPU
// still slows itself down and shuts off at its own limits -- but the user is
// told, once per episode.  Shared by the Windows GUI, the Linux TUI and the
// Linux status output.
#ifndef GREEN_CURVE_FAN_HEAT_NOTICE_POLICY_H
#define GREEN_CURVE_FAN_HEAT_NOTICE_POLICY_H

#include <stddef.h>
#include <stdio.h>

#include "service_protocol.h"

// The supported generations start to slow down between 83 and 93 C under
// driver control, so 90 C with idle fan headroom is not normal operation.
#define GC_FAN_HEAT_WARN_C 90
#define GC_FAN_HEAT_CLEAR_C 85

struct GcFanHeatInput {
    bool temperatureValid;
    int temperatureC;
    int fanMode;           // the mode the service runs
    bool faultPublished;   // the fan failure notice speaks instead
    unsigned int fanCount;
    unsigned int fanMaxPct;            // 0: unknown, taken as 100
    const unsigned int* targetPercent; // fanCount entries
};

struct GcFanHeatObserver {
    bool active;
};

// The lowest commanded duty when a user setting leaves a fan below its
// maximum, -1 otherwise.
static inline int gc_fan_heat_limited_percent(const GcFanHeatInput& in) {
    if (in.fanMode != FAN_MODE_FIXED && in.fanMode != FAN_MODE_CURVE) return -1;
    if (in.faultPublished || !in.fanCount || !in.targetPercent) return -1;
    const unsigned int full = in.fanMaxPct ? in.fanMaxPct : 100u;
    unsigned int lowest = full;
    for (unsigned int i = 0; i < in.fanCount && i < MAX_GPU_FANS; ++i)
        if (in.targetPercent[i] < lowest) lowest = in.targetPercent[i];
    return lowest < full ? (int)lowest : -1;
}

// Whether the condition holds now, with hysteresis; a missing reading keeps
// the last answer.
static inline bool gc_fan_heat_active(bool wasActive, const GcFanHeatInput& in) {
    if (gc_fan_heat_limited_percent(in) < 0) return false;
    if (!in.temperatureValid) return wasActive;
    return in.temperatureC >= (wasActive ? GC_FAN_HEAT_CLEAR_C : GC_FAN_HEAT_WARN_C);
}

// True when a new episode starts and the user has to be told.
static inline bool gc_fan_heat_observe(GcFanHeatObserver* observer, const GcFanHeatInput& in) {
    if (!observer) return false;
    const bool active = gc_fan_heat_active(observer->active, in);
    const bool fresh = active && !observer->active;
    observer->active = active;
    return fresh;
}

static inline void gc_fan_heat_compose(const GcFanHeatInput& in,
                                       char* status, size_t statusSize,
                                       char* title, size_t titleSize,
                                       char* body, size_t bodySize) {
    const int percent = gc_fan_heat_limited_percent(in);
    if (status && statusSize)
        snprintf(status, statusSize,
                 "GPU critically hot: %d C with the fan held at %d%% by your setting. Raise the fan or choose Auto.",
                 in.temperatureC, percent);
    if (title && titleSize) snprintf(title, titleSize, "GPU critically hot");
    if (body && bodySize)
        snprintf(body, bodySize,
                 "The GPU reached %d C while your fan setting holds the fan at %d%%. "
                 "Raise the fan speed or choose Auto.", in.temperatureC, percent);
}

static inline GcFanHeatInput gc_fan_heat_input(const ServiceSnapshot& s) {
    GcFanHeatInput in = {};
    in.temperatureValid = s.gpuTemperatureValid != 0;
    in.temperatureC = s.gpuTemperatureC;
    in.fanMode = s.activeFanMode;
    in.faultPublished = s.fanFault.kind != SERVICE_FAN_FAULT_NONE;
    in.fanCount = s.fanCount;
    in.fanMaxPct = s.fanMaxPct;
    in.targetPercent = s.fanTargetPercent;
    return in;
}

#endif // GREEN_CURVE_FAN_HEAT_NOTICE_POLICY_H
