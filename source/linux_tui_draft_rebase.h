// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_tui_draft_rebase.h -- keep a staged draft on top of the settings the
// daemon runs now.
//
// Apply sends every value the editor shows.  When another client changed the
// power limit after this draft was started, the draft would silently write the
// old limit back together with the one value the user edited.  On every
// refresh the draft is therefore merged per setting: what the user did not
// touch follows the live intent, what the user edited stays, and an edit of a
// setting that moved underneath is reported as a conflict.
//
// A loaded profile is not merged: it is a complete replacement by design.
// Pure; pinned by the regression harness.

#ifndef GREEN_CURVE_LINUX_TUI_DRAFT_REBASE_H
#define GREEN_CURVE_LINUX_TUI_DRAFT_REBASE_H

#include <string.h>

#include "gpu_core.h"
#include "desired_authoring_intent.h"
#include "desired_curve_intent.h"
#include "desired_settings_ui_policy.h"

enum TuiDraftGroup : unsigned int {
    TUI_DRAFT_GROUP_GRAPHICS = 1u << 0,  // offset, curve, lock and their authoring
    TUI_DRAFT_GROUP_MEMORY = 1u << 1,
    TUI_DRAFT_GROUP_POWER = 1u << 2,
    TUI_DRAFT_GROUP_FAN = 1u << 3,
    TUI_DRAFT_GROUP_XBAR = 1u << 4,
    TUI_DRAFT_GROUP_SYS_CLK = 1u << 5,
    TUI_DRAFT_GROUP_VIDEO_CLK = 1u << 6,
    TUI_DRAFT_GROUP_ALL = (1u << 7) - 1u,
};

struct TuiDraftRebase {
    unsigned int moved;      // untouched settings that now follow the live intent
    unsigned int conflicts;  // edited settings whose live value changed too
};

static inline void tui_draft_copy_group(DesiredSettings* out, const DesiredSettings& in,
                                        unsigned int group) {
    switch (group) {
        case TUI_DRAFT_GROUP_GRAPHICS:
            memcpy(out->hasCurvePoint, in.hasCurvePoint, sizeof(out->hasCurvePoint));
            memcpy(out->curvePointMHz, in.curvePointMHz, sizeof(out->curvePointMHz));
            memcpy(out->curvePointFromGpuOffset, in.curvePointFromGpuOffset,
                   sizeof(out->curvePointFromGpuOffset));
            memcpy(out->curvePointCaptured, in.curvePointCaptured, sizeof(out->curvePointCaptured));
            memcpy(out->curvePointCapturedOffsetHz, in.curvePointCapturedOffsetHz,
                   sizeof(out->curvePointCapturedOffsetHz));
            out->hasLock = in.hasLock;
            out->lockCi = in.lockCi;
            out->lockMHz = in.lockMHz;
            out->lockMode = in.lockMode;
            out->lockTracksAnchor = in.lockTracksAnchor;
            out->hasGpuOffset = in.hasGpuOffset;
            out->gpuOffsetMHz = in.gpuOffsetMHz;
            out->gpuOffsetExcludeLowCount = in.gpuOffsetExcludeLowCount;
            out->authoring = in.authoring;
            break;
        case TUI_DRAFT_GROUP_MEMORY:
            out->hasMemOffset = in.hasMemOffset;
            out->memOffsetMHz = in.memOffsetMHz;
            out->memOffsetPrecise = in.memOffsetPrecise;
            out->memOffsetSurface = in.memOffsetSurface;
            out->memOffsetHz = in.memOffsetHz;
            break;
        case TUI_DRAFT_GROUP_POWER:
            out->hasPowerLimit = in.hasPowerLimit;
            out->powerLimitPct = in.powerLimitPct;
            out->powerLimitRatio = in.powerLimitRatio;
            out->powerRatioNumerator = in.powerRatioNumerator;
            out->powerRatioDenominator = in.powerRatioDenominator;
            break;
        case TUI_DRAFT_GROUP_FAN:
            out->hasFan = in.hasFan;
            out->fanAuto = in.fanAuto;
            out->fanMode = in.fanMode;
            out->fanPercent = in.fanPercent;
            out->fanCurve = in.fanCurve;
            break;
        case TUI_DRAFT_GROUP_XBAR:
            out->hasXbarOffsetKhz = in.hasXbarOffsetKhz;
            out->xbarOffsetKhz = in.xbarOffsetKhz;
            out->hasXbarMsvddOffsetUv = in.hasXbarMsvddOffsetUv;
            out->xbarMsvddOffsetUv = in.xbarMsvddOffsetUv;
            break;
        case TUI_DRAFT_GROUP_SYS_CLK:
            out->hasSysClkOffsetKhz = in.hasSysClkOffsetKhz;
            out->sysClkOffsetKhz = in.sysClkOffsetKhz;
            break;
        case TUI_DRAFT_GROUP_VIDEO_CLK:
            out->hasVideoClkOffsetKhz = in.hasVideoClkOffsetKhz;
            out->videoClkOffsetKhz = in.videoClkOffsetKhz;
            break;
        default:
            break;
    }
}

// Drops what an absent setting still carries: the anchor of a lock that is off,
// the MHz of a point nobody set, the duty of a fan on Auto.
static inline void tui_draft_canonicalize(DesiredSettings* d) {
    if (!d->hasLock || d->lockMode == LOCK_MODE_NONE) {
        d->hasLock = false;
        d->lockCi = -1;
        d->lockMHz = 0;
        d->lockMode = LOCK_MODE_NONE;
        d->lockTracksAnchor = false;
    }
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (d->hasCurvePoint[ci]) continue;
        d->curvePointMHz[ci] = 0;
        d->curvePointFromGpuOffset[ci] = 0;
    }
    if (!d->hasGpuOffset) d->gpuOffsetMHz = 0;
    if (!d->gpuOffsetMHz) d->gpuOffsetExcludeLowCount = 0;
    if (!d->hasFan || d->fanMode == FAN_MODE_AUTO) {
        d->fanAuto = true;
        d->fanMode = FAN_MODE_AUTO;
        d->fanPercent = 0;
        d->fanCurve = FanCurveConfig{};
    } else {
        d->fanAuto = false;
        if (d->fanMode == FAN_MODE_FIXED) d->fanCurve = FanCurveConfig{};
        else d->fanPercent = 0;
    }
}

static inline bool tui_draft_group_equal(const DesiredSettings& a, const DesiredSettings& b,
                                         unsigned int group) {
    DesiredSettings left = a, right = a;
    tui_draft_copy_group(&right, b, group);
    tui_draft_canonicalize(&left);
    tui_draft_canonicalize(&right);
    return desired_settings_equal(&left, &right);
}

// The draft asks for nothing but what runs already.
static inline bool tui_draft_settings_equal(const DesiredSettings& a, const DesiredSettings& b) {
    for (unsigned int group = 1u; group <= TUI_DRAFT_GROUP_ALL; group <<= 1)
        if (!tui_draft_group_equal(a, b, group)) return false;
    return true;
}

static inline TuiDraftRebase tui_draft_rebase(const DesiredSettings& before,
    const DesiredSettings& after, DesiredSettings* draft) {
    TuiDraftRebase result = {};
    if (!draft) return result;
    for (unsigned int group = 1u; group <= TUI_DRAFT_GROUP_ALL; group <<= 1) {
        if (tui_draft_group_equal(before, after, group)) continue;
        if (tui_draft_group_equal(*draft, before, group)) {
            tui_draft_copy_group(draft, after, group);
            result.moved |= group;
        } else if (!tui_draft_group_equal(*draft, after, group)) {
            result.conflicts |= group;
        }
    }
    // The scope says how the graphics part is meant; the two travel together.
    if ((result.conflicts & TUI_DRAFT_GROUP_GRAPHICS) == 0 &&
        draft->applicationScope == before.applicationScope)
        draft->applicationScope = after.applicationScope;
    // Never leave precise scalar flags, captured points, or authoring fields
    // under DESIRED_SCOPE_LEGACY (service_protocol_validation.h rejects that).
    if (draft->applicationScope == DESIRED_SCOPE_LEGACY &&
        (draft->memOffsetPrecise || draft->powerLimitRatio ||
         !desired_authoring_is_zero(draft->authoring) ||
         desired_curve_captured_any(draft))) {
        draft->applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    }
    return result;
}

static inline void tui_draft_group_names(unsigned int groups, char* out, size_t size) {
    static const char* const names[] = {
        "graphics", "memory", "power limit", "fan", "XBAR", "SYS clock", "video clock"};
    if (!out || !size) return;
    out[0] = 0;
    size_t used = 0;
    for (unsigned int bit = 0; bit < 7u; ++bit) {
        if (!(groups & (1u << bit))) continue;
        const int n = snprintf(out + used, size - used, "%s%s", used ? ", " : "", names[bit]);
        if (n < 0 || (size_t)n >= size - used) return;
        used += (size_t)n;
    }
}

#endif  // GREEN_CURVE_LINUX_TUI_DRAFT_REBASE_H
