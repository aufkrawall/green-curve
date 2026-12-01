// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The drift-free applied VF baseline and the Apply point diff
// (source/gui_applied_curve_baseline_policy.h), assertion codes 14700-14706.
// The reported case: a slot saved as absolute_with_origin (GPU offset +475
// above the first 70 points, flatten lock at point 76 / 2957 MHz) carries its
// projections and its lock tail as zero-MHz points. The baseline recorded none
// of them, so a power-limit-only Apply became a full reapply and sent the live
// plateau (2962 MHz) as the new lock target.
//
// 14707-14709: an Apply with no field change and slot 3 loaded asks the slot
// verdict (gui_apply_shape_policy.h) instead of answering "No changes to
// apply" while the active intent was not slot 3.

#include <memory>

#include "gui_applied_curve_baseline_policy.h"
#include "gui_apply_shape_policy.h"

namespace {

constexpr int kExclude = 70;
constexpr int kAnchor = 76;
constexpr int kGpuOffsetMHz = 475;
constexpr unsigned int kLockMHz = 2957;

std::unique_ptr<DesiredSettings> absolute_with_origin_slot() {
    auto d = std::make_unique<DesiredSettings>();
    d->hasGpuOffset = 1;
    d->gpuOffsetMHz = kGpuOffsetMHz;
    d->gpuOffsetExcludeLowCount = kExclude;
    d->hasLock = 1;
    d->lockCi = kAnchor;
    d->lockMHz = kLockMHz;
    d->lockMode = LOCK_MODE_FLATTEN;
    for (int ci = kExclude; ci < 127; ++ci) {
        d->hasCurvePoint[ci] = 1;
        d->curvePointMHz[ci] = 0;  // zero-MHz: kept as offset intent
        d->curvePointFromGpuOffset[ci] = 1;
    }
    return d;
}

long long stock_base_khz(int ci) { return 2000000LL + ci * 4000LL; }

}  // namespace

int run_gui_applied_curve_baseline_tests() {
    auto slot = absolute_with_origin_slot();

    // Pre-anchor zero-MHz projection: stock base + offset, still a projection.
    AppliedCurveBaselinePoint p = applied_curve_baseline_point(
        *slot, kExclude, stock_base_khz(kExclude), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_PROJECTION || !p.fromGpuOffset ||
        p.mhz != (unsigned int)((stock_base_khz(kExclude) + 500) / 1000) + kGpuOffsetMHz)
        return 14700;

    // The lock anchor is the lock target, never the boosted live plateau, and
    // it is absolute (so the draft and the lock diff see 2957).
    p = applied_curve_baseline_point(*slot, kAnchor, stock_base_khz(kAnchor), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_LOCK || p.fromGpuOffset || p.mhz != kLockMHz)
        return 14701;
    // A zero-MHz tail point is the lock target as well.
    p = applied_curve_baseline_point(*slot, 120, stock_base_khz(120), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_LOCK || p.mhz != kLockMHz) return 14701;

    // A lock-only record (no anchor point) still pins the anchor baseline.
    auto lockOnly = absolute_with_origin_slot();
    lockOnly->hasCurvePoint[kAnchor] = 0;
    lockOnly->curvePointFromGpuOffset[kAnchor] = 0;
    p = applied_curve_baseline_point(*lockOnly, kAnchor, stock_base_khz(kAnchor), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_LOCK || p.mhz != kLockMHz) return 14702;

    // Stored MHz pass through unchanged, with their provenance.
    auto stored = absolute_with_origin_slot();
    stored->curvePointMHz[72] = 2842;
    stored->curvePointFromGpuOffset[72] = 0;
    p = applied_curve_baseline_point(*stored, 72, stock_base_khz(72), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_EXPLICIT || p.fromGpuOffset || p.mhz != 2842)
        return 14703;

    // Absent and captured points are not part of the baseline; a projection
    // with no stock base yet is reported as unresolved, not invented.
    p = applied_curve_baseline_point(*slot, 10, stock_base_khz(10), 0);
    if (p.source != APPLIED_CURVE_BASELINE_NONE || p.mhz) return 14704;
    auto captured = absolute_with_origin_slot();
    captured->hasCurvePoint[71] = 0;
    captured->curvePointFromGpuOffset[71] = 0;
    captured->curvePointCaptured[71] = 1;
    captured->curvePointCapturedOffsetHz[71] = 475000000LL;
    p = applied_curve_baseline_point(*captured, 71, stock_base_khz(71), kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_NONE || p.mhz) return 14704;
    p = applied_curve_baseline_point(*slot, kExclude, 0, kGpuOffsetMHz);
    if (p.source != APPLIED_CURVE_BASELINE_UNRESOLVED || p.mhz) return 14704;
    if (applied_curve_baseline_point(*slot, -1, 1, 0).source != APPLIED_CURVE_BASELINE_NONE ||
        applied_curve_baseline_point(*slot, VF_NUM_POINTS, 1, 0).source != APPLIED_CURVE_BASELINE_NONE)
        return 14704;

    // Apply diff: two projections are the same intent even when the stock-base
    // estimate moved between the draft and the baseline (thermal drift).
    if (gui_apply_curve_point_changed(2797, true, 2802, true)) return 14705;
    // A typed point (projection flag cleared) compares by MHz.
    if (!gui_apply_curve_point_changed(2800, false, 2797, true)) return 14705;
    if (gui_apply_curve_point_changed(2797, false, 2797, false)) return 14705;
    if (!gui_apply_curve_point_changed(2797, false, 2790, false)) return 14705;

    // A point the editor owns with no baseline at all is a real change, and a
    // projection over a typed baseline is one too.
    if (!gui_apply_curve_point_changed(2797, true, 0, false) ||
        !gui_apply_curve_point_changed(2797, false, 0, false) ||
        !gui_apply_curve_point_changed(2797, true, 2790, false))
        return 14706;

    // The reported case: slot 3 loaded, the active intent differs from it
    // (2962 vs 2957 lock) -> apply the loaded slot, not "No changes".
    GuiApplyNoChangeInputs in = {};
    in.loadedSlot = 3;
    in.maxSlots = 5;
    in.serviceAuthoritative = true;
    in.activeIntentKnown = true;
    in.slotReadable = true;
    in.slotMatchesActive = false;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT) return 14707;
    // No active profile at all: the loaded slot is still real work.
    in.activeIntentKnown = false;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT) return 14707;

    // The service runs exactly this slot: nothing to send, say which slot.
    in.activeIntentKnown = true;
    in.slotMatchesActive = true;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_SLOT_ACTIVE) return 14708;
    // A stale match bit without an active intent never claims "active".
    in.activeIntentKnown = false;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT) return 14708;

    // No slot loaded, out of range, or unreadable: nothing to send.
    in.activeIntentKnown = true;
    in.slotMatchesActive = false;
    in.loadedSlot = 0;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_NOTHING_PENDING) return 14709;
    in.loadedSlot = 6;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_NOTHING_PENDING) return 14709;
    in.loadedSlot = 3;
    in.slotReadable = false;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_NOTHING_PENDING) return 14709;
    // A service view that is not authoritative yet decides nothing, neither
    // "already active" nor a full reapply.
    in.slotReadable = true;
    in.serviceAuthoritative = false;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_NOTHING_PENDING) return 14709;
    in.slotMatchesActive = true;
    if (gui_apply_no_change_outcome(in) != GUI_APPLY_NO_CHANGE_NOTHING_PENDING) return 14709;
    // The capture result starts empty: no claim, not a no-change.
    const GuiApplyCaptureResult fresh;
    if (fresh.noChange || fresh.loadedSlotApplied != 0) return 14709;
    return 0;
}
