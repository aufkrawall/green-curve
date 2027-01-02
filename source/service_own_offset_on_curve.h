// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_SERVICE_OWN_OFFSET_ON_CURVE_H
#define GREEN_CURVE_SERVICE_OWN_OFFSET_ON_CURVE_H
#include "gpu_core.h"
#include <stdlib.h>

// A driver rounds each point to its own clock step, so an offset is never compared
// more exactly than this.
constexpr int kOwnOffsetToleranceKHz = 12000;

// The tolerance for one offset: never so wide that a point at stock passes for a
// point with a small offset, which would then not be written again after a loss.
static inline int offset_reading_tolerance_khz(int offsetKHz) {
    return offsetKHz && abs(offsetKHz) <= kOwnOffsetToleranceKHz ? abs(offsetKHz) / 2 : kOwnOffsetToleranceKHz;
}

// The settings in force name a selective offset.  Points of their own and a lock
// hide its shape from a guess, so ask only the points it alone covers: when most of
// them carry it, it is the offset on the card.
static inline bool service_own_offset_is_on_curve(const DesiredSettings& own,
    const VFCurvePoint* curve, const int* offsetsKHz) {
    if (!own.hasGpuOffset || own.gpuOffsetMHz == 0 || own.gpuOffsetExcludeLowCount <= 0) return false;
    const int ownKHz = own.gpuOffsetMHz * 1000, tolerance = offset_reading_tolerance_khz(ownKHz);
    int ordinal = 0, covered = 0, carrying = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!curve[ci].freq_kHz) continue;
        if (ordinal++ < own.gpuOffsetExcludeLowCount || desired_curve_point_present(&own, ci)) continue;
        if (own.hasLock && own.lockMode != LOCK_MODE_NONE && own.lockCi >= 0 && ci >= own.lockCi) break;
        ++covered;
        if (abs(offsetsKHz[ci] - ownKHz) <= tolerance) ++carrying;
    }
    return covered > 0 && carrying * 2 > covered;
}
#endif
