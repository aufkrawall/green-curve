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

#include "fan_curve_api.h"
#include "service_protocol.h"

// The supported generations start to slow down between 83 and 93 C under
// driver control, so 90 C with idle fan headroom is not normal operation.
#define GC_FAN_HEAT_WARN_C 90
#define GC_FAN_HEAT_CLEAR_C 85

struct GcFanHeatInput {
    gc_u64 gpu;            // which card this is about (gc_fan_heat_gpu_key())
    bool temperatureValid;
    int temperatureC;
    int fanMode;           // the mode the service runs
    bool faultPublished;   // the fan failure notice speaks instead
    unsigned int fanCount;
    unsigned int fanMinPct;
    unsigned int fanMaxPct;            // 0: unknown, taken as 100
    int fixedPercent;                  // the setting of FAN_MODE_FIXED
    const FanCurveConfig* curve;       // the setting of FAN_MODE_CURVE
};

struct GcFanHeatObserver {
    bool active;
    gc_u64 gpu;
};

static inline gc_u64 gc_fan_heat_gpu_key(const GpuAdapterInfo& gpu) {
    if (!gpu.valid) return 0;
    return ((gc_u64)gpu.pciDomain << 32) | ((gc_u64)(gpu.pciBus & 0xffu) << 24) |
        ((gc_u64)(gpu.pciDevice & 0xffu) << 16) | ((gc_u64)(gpu.pciFunction & 0xffu) << 8) | 1u;
}

// Only a user's own fan setting is worth a word.
static inline bool gc_fan_heat_applies(const GcFanHeatInput& in) {
    return !in.faultPublished && in.fanCount &&
        (in.fanMode == FAN_MODE_FIXED || (in.fanMode == FAN_MODE_CURVE && in.curve));
}

// The duty the setting asks for when it leaves the fan below its maximum, -1
// otherwise.  Taken from the setting itself: the driver cannot always say what
// it was told, and an unread target must not pass for a fan at 0%.
static inline int gc_fan_heat_limited_percent(const GcFanHeatInput& in) {
    if (!gc_fan_heat_applies(in) || (in.fanMode == FAN_MODE_CURVE && !in.temperatureValid)) return -1;
    const int full = in.fanMaxPct ? (int)in.fanMaxPct : 100;
    int percent = in.fanMode == FAN_MODE_FIXED ? in.fixedPercent
                                               : fan_curve_interpolate_percent(in.curve, in.temperatureC);
    if (percent < (int)in.fanMinPct) percent = (int)in.fanMinPct;
    return percent < full ? percent : -1;
}

// Whether the condition holds now, with hysteresis; a missing reading keeps
// the last answer.
static inline bool gc_fan_heat_active(bool wasActive, const GcFanHeatInput& in) {
    if (!gc_fan_heat_applies(in)) return false;
    if (!in.temperatureValid) return wasActive;
    if (gc_fan_heat_limited_percent(in) < 0) return false;
    return in.temperatureC >= (wasActive ? GC_FAN_HEAT_CLEAR_C : GC_FAN_HEAT_WARN_C);
}

// True when a new episode starts and the user has to be told.  Another card
// starts its own.
static inline bool gc_fan_heat_observe(GcFanHeatObserver* observer, const GcFanHeatInput& in) {
    if (!observer) return false;
    if (observer->gpu != in.gpu) *observer = GcFanHeatObserver{false, in.gpu};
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
    if (s.selectedAdapterIndex < s.adapterCount && s.selectedAdapterIndex < MAX_GPU_ADAPTERS)
        in.gpu = gc_fan_heat_gpu_key(s.adapters[s.selectedAdapterIndex]);
    in.temperatureValid = s.gpuTemperatureValid != 0;
    in.temperatureC = s.gpuTemperatureC;
    in.fanMode = s.activeFanMode;
    in.faultPublished = s.fanFault.kind != SERVICE_FAN_FAULT_NONE;
    in.fanCount = s.fanCount;
    in.fanMinPct = s.fanMinPct;
    in.fanMaxPct = s.fanMaxPct;
    in.fixedPercent = s.activeFanFixedPercent;
    in.curve = &s.activeFanCurve;
    return in;
}

#endif // GREEN_CURVE_FAN_HEAT_NOTICE_POLICY_H
