// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The drift-free "applied" VF baseline the GUI keeps per point
// (appliedCurveMHz / appliedCurveFromGpuOffset in AppData), and how a GUI Apply
// compares an editor point against it.
//
// The baseline is built from intent (the applied or service-active
// DesiredSettings), never from live readback.  A profile saved as
// absolute_with_origin carries its GPU-offset projections and its lock tail as
// ZERO-MHz points: the projection is "stock base + GPU offset", and a tail
// point is the lock target.  Recording only points with a stored MHz left the
// whole baseline empty for such a profile, and two things then fell back to
// live readback:
//  - the editor draft seeded the lock anchor from the boosted live plateau
//    (2962 MHz for a 2957 MHz lock), so the next Apply sent the readback as
//    the new lock target and the active intent stopped matching its slot;
//  - every owned pre-anchor point looked "changed" (baseline 0), so a
//    power-limit-only edit was sent as a full reset-and-reapply.
// Zero-MHz points therefore resolve exactly the way Load resolves them into
// the editor (gui_draft_desired_point_mhz()), and the lock anchor always takes
// the lock target.

#ifndef GREEN_CURVE_GUI_APPLIED_CURVE_BASELINE_POLICY_H
#define GREEN_CURVE_GUI_APPLIED_CURVE_BASELINE_POLICY_H

#include "gui_draft_desired_policy.h"

enum AppliedCurveBaselineSource {
    APPLIED_CURVE_BASELINE_NONE = 0,      // absent or captured-offset point
    APPLIED_CURVE_BASELINE_EXPLICIT,      // stored MHz
    APPLIED_CURVE_BASELINE_LOCK,          // lock anchor / zero-MHz tail point
    APPLIED_CURVE_BASELINE_PROJECTION,    // zero-MHz GPU-offset projection
    APPLIED_CURVE_BASELINE_UNRESOLVED,    // zero-MHz point, no stock base yet
};

struct AppliedCurveBaselinePoint {
    unsigned int mhz = 0;
    bool fromGpuOffset = false;
    AppliedCurveBaselineSource source = APPLIED_CURVE_BASELINE_NONE;
};

static inline const char* applied_curve_baseline_source_name(AppliedCurveBaselineSource s) {
    switch (s) {
        case APPLIED_CURVE_BASELINE_NONE: return "none";
        case APPLIED_CURVE_BASELINE_EXPLICIT: return "explicit";
        case APPLIED_CURVE_BASELINE_LOCK: return "lock";
        case APPLIED_CURVE_BASELINE_PROJECTION: return "projection";
        case APPLIED_CURVE_BASELINE_UNRESOLVED: return "unresolved";
    }
    return "unknown";
}

// `stockBaseKHz` / `gpuOffsetComponentMHz` are the point's stock base and the
// GPU-offset component the intent applies there (0 inside the excluded low
// range).  Captured-offset points stay outside the baseline: the apply path
// carries their exact offset on its own (gui_pre_tail_point_decision()).
static inline AppliedCurveBaselinePoint applied_curve_baseline_point(
    const DesiredSettings& d, int ci, long long stockBaseKHz,
    int gpuOffsetComponentMHz) {
    AppliedCurveBaselinePoint out;
    if (ci < 0 || ci >= VF_NUM_POINTS) return out;
    const bool lockAnchor = d.hasLock && d.lockCi == ci && d.lockMHz > 0;
    if (!d.hasCurvePoint[ci] && !lockAnchor) return out;
    if (d.hasCurvePoint[ci] && d.curvePointMHz[ci] > 0 && !lockAnchor) {
        out.mhz = d.curvePointMHz[ci];
        out.fromGpuOffset = d.curvePointFromGpuOffset[ci] != 0;
        out.source = APPLIED_CURVE_BASELINE_EXPLICIT;
        return out;
    }
    bool fromLock = false;
    bool fromProjection = false;
    const unsigned int mhz = gui_draft_desired_point_mhz(d, ci, &fromLock,
        stockBaseKHz, gpuOffsetComponentMHz, &fromProjection);
    if (!mhz) {
        out.source = APPLIED_CURVE_BASELINE_UNRESOLVED;
        return out;
    }
    out.mhz = mhz;
    out.fromGpuOffset = fromProjection && !fromLock;
    out.source = fromLock ? APPLIED_CURVE_BASELINE_LOCK
                          : APPLIED_CURVE_BASELINE_PROJECTION;
    return out;
}

// Whether a GUI Apply must treat one editor-owned pre-anchor point as a curve
// edit.  Two GPU-offset projections describe the same thing -- "whatever the
// stock base is, plus the offset" -- and the offset is compared as its own
// domain, so their MHz (an observation of a drifting stock base) is never
// compared.  A typed point is absolute (the edit handler clears its
// projection flag) and compares by MHz; a point with no baseline is new.
static inline bool gui_apply_curve_point_changed(unsigned int editorMHz,
    bool editorFromGpuOffset, unsigned int baselineMHz,
    bool baselineFromGpuOffset) {
    if (editorFromGpuOffset && baselineFromGpuOffset) return false;
    if (baselineMHz == 0) return true;
    return editorMHz != baselineMHz;
}

#endif  // GREEN_CURVE_GUI_APPLIED_CURVE_BASELINE_POLICY_H
