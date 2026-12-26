// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Platform-neutral ControlState merge helper shared by GUI state sync and
// pure regression tests.

#ifndef GREEN_CURVE_CONTROL_STATE_MERGE_POLICY_H
#define GREEN_CURVE_CONTROL_STATE_MERGE_POLICY_H

#include <string.h>
#include "service_protocol.h"
#include "fan_curve_api.h"

static inline bool control_state_has_any_domain(const ControlState* state) {
    if (!state || !state->valid) return false;
    return state->hasGpuOffset || state->hasMemOffset ||
           state->hasPowerLimit || state->hasFan ||
           state->hasXbarOffset || state->hasXbarMsvddOffset ||
           state->hasSysClkOffset || state->hasVideoClkOffset;
}

// Merge a partial or full ControlState update onto an optional previously
// cached ControlState.  Each readback-valid bit travels with its domain so a
// stale "true" from an earlier update never leaks across refreshes, and every
// auxiliary clock domain (XBAR, MSVDD, SYS, VIDEO) is preserved consistently.
static inline bool control_state_merge_update(bool hadExisting,
    const ControlState* existing, const ControlState* state,
    ControlState* mergedOut) {
    if (!mergedOut || !control_state_has_any_domain(state)) return false;
    ControlState merged = {};
    if (hadExisting && existing) merged = *existing;
    merged.valid = true;
    if (state->hasGpuOffset) {
        merged.hasGpuOffset = true;
        merged.gpuOffsetMHz = state->gpuOffsetMHz;
        merged.gpuOffsetReadbackValid = state->gpuOffsetReadbackValid;
        merged.gpuOffsetExcludeLowCount =
            (state->gpuOffsetExcludeLowCount > 0 && state->gpuOffsetMHz != 0)
                ? state->gpuOffsetExcludeLowCount : 0;
    }
    if (state->hasMemOffset) {
        merged.hasMemOffset = true;
        merged.memOffsetMHz = state->memOffsetMHz;
        merged.memOffsetReadbackValid = state->memOffsetReadbackValid;
    }
    if (state->hasPowerLimit) {
        merged.hasPowerLimit = true;
        merged.powerLimitPct = state->powerLimitPct;
        merged.powerLimitReadbackValid = state->powerLimitReadbackValid;
    }
    if (state->hasFan) {
        merged.hasFan = true;
        merged.fanMode = state->fanMode;
        merged.fanFixedPercent = state->fanFixedPercent;
        merged.fanCurrentPercent = state->fanCurrentPercent;
        merged.fanCurrentTemperatureC = state->fanCurrentTemperatureC;
        merged.fanPolicyReadbackValid = state->fanPolicyReadbackValid;
        merged.fanTargetReadbackValid = state->fanTargetReadbackValid;
        memcpy(&merged.fanCurve, &state->fanCurve, sizeof(merged.fanCurve));
        fan_curve_normalize(&merged.fanCurve);
    }
    if (state->hasXbarOffset) {
        merged.hasXbarOffset = true;
        merged.xbarOffsetKhz = state->xbarOffsetKhz;
        merged.xbarOffsetReadbackValid = state->xbarOffsetReadbackValid;
    }
    if (state->hasXbarMsvddOffset) {
        merged.hasXbarMsvddOffset = true;
        merged.xbarMsvddOffsetUv = state->xbarMsvddOffsetUv;
        merged.xbarMsvddOffsetReadbackValid = state->xbarMsvddOffsetReadbackValid;
    }
    if (state->hasSysClkOffset) {
        merged.hasSysClkOffset = true;
        merged.sysClkOffsetKhz = state->sysClkOffsetKhz;
        merged.sysClkOffsetReadbackValid = state->sysClkOffsetReadbackValid;
    }
    if (state->hasVideoClkOffset) {
        merged.hasVideoClkOffset = true;
        merged.videoClkOffsetKhz = state->videoClkOffsetKhz;
        merged.videoClkOffsetReadbackValid = state->videoClkOffsetReadbackValid;
    }
    *mergedOut = merged;
    return true;
}

#endif // GREEN_CURVE_CONTROL_STATE_MERGE_POLICY_H
