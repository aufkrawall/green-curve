// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Which request a manual GUI Apply sends, given which editor domains differ
// from what the service already applied.
//
// A FULL apply resets the GPU to stock first (reset-before-apply), settles for
// a second, and rewrites the whole VF curve and lock -- the transition the
// F-APPLY-CEILING clamp exists to protect, and the slowest thing the service
// does.  It is the right request whenever a clock-affecting domain changed.
// It was also what a power-limit tweak sent, so nudging the power target
// mid-game put the GPU through a full stock round trip.
//
// A power target write changes no clock, VF point or lock, so a request that
// changes only power (and optionally fan) is sent sparse, exactly like the
// fan-only request: the service merges it into the intent it already owns
// (see service_apply_desired_settings) and the curve is never touched.
//
// Deliberately NOT sparse:
//   - memory offset: a memory write can drop the VF curve on some drivers
//     (why the backend has preserveCurveAcrossMem), and a sparse request would
//     run that window without the transition clamp the full path arms;
//   - XBAR / SYS / VIDEO: the reset-to-stock baseline owns those domains, and
//     nothing here has been measured to show a direct write is equivalent;
//   - a loaded profile the service does not run yet: its captured points,
//     exact values and scope are not editor fields, so no field diff can say
//     which of its domains would be left out (gui_editor_base_policy.h).

#ifndef GREEN_CURVE_GUI_APPLY_SHAPE_POLICY_H
#define GREEN_CURVE_GUI_APPLY_SHAPE_POLICY_H

enum GuiApplyShape {
    GUI_APPLY_SHAPE_NO_CHANGE = 0,
    GUI_APPLY_SHAPE_FAN_ONLY,
    GUI_APPLY_SHAPE_POWER_SPARSE,
    GUI_APPLY_SHAPE_FULL,
};

// Each flag is "this domain differs from what the service applied".
struct GuiApplyChangeSet {
    bool gpuOffset;
    bool memOffset;
    bool powerLimit;
    bool advancedClocks;  // XBAR clock/MSVDD, SYS clock, VIDEO clock
    bool curve;
    bool lock;
    bool fan;
    bool loadedProfile;  // a loaded explicit record is not the active profile
};

static inline GuiApplyShape gui_apply_shape(const GuiApplyChangeSet& changed) {
    const bool clockDomainChanged = changed.gpuOffset || changed.memOffset ||
        changed.advancedClocks || changed.curve || changed.lock || changed.loadedProfile;
    if (clockDomainChanged) return GUI_APPLY_SHAPE_FULL;
    if (changed.powerLimit) return GUI_APPLY_SHAPE_POWER_SPARSE;
    return changed.fan ? GUI_APPLY_SHAPE_FAN_ONLY : GUI_APPLY_SHAPE_NO_CHANGE;
}

// Whether a FULL (reset-before-apply) request carries the fan domain.
//
// Omitting the fan means "leave it alone", which is right while the editor
// shows Auto: another fan controller may own the fan and an Auto write would
// take it away.  But a full request becomes a profile REPLACEMENT in the
// service, where an omitted fan that Green Curve owns is released to driver
// Auto.  Leaving an unchanged Fixed/Curve selection out therefore stopped the
// running fan curve while the profile was still reported as active.  An owned
// manual selection always rides along; the service writes nothing when it
// already holds (fan_setting_matches_current()), so a running curve is not
// disturbed.
static inline bool gui_full_apply_carries_fan(bool fanChanged,
                                              bool editorSelectsManualFan) {
    return fanChanged || editorSelectsManualFan;
}

// What an Apply whose field diff found nothing does when a personal slot was
// loaded into the editor.
//
// The field diff compares a lock target with one VF grid step of tolerance
// (a re-applied target can settle one step away), while the slot tick asks
// whether the service's active intent IS the slot, exactly
// (desired_settings_match_active_service_intent(), the predicate the service
// records ownership with). Answering "No changes to apply" while the two
// disagreed left the user with a loaded slot that Apply refused to apply and
// a tray menu that would not tick it. The slot verdict decides instead:
//   - the service runs exactly this slot: nothing to send, say so;
//   - it runs something else (or nothing): apply the loaded slot in full;
//   - no slot is loaded, it cannot be read, or the service view is not
//     authoritative yet: nothing to send.
// A slot applied this way is claimed as the LOADED slot, not as whatever the
// profile combo shows by now (GuiApplyCaptureResult::loadedSlotApplied).
enum GuiApplyNoChangeOutcome {
    GUI_APPLY_NO_CHANGE_NOTHING_PENDING = 0,
    GUI_APPLY_NO_CHANGE_SLOT_ACTIVE,
    GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT,
};

struct GuiApplyNoChangeInputs {
    int loadedSlot;          // personal slot loaded into the editor, 0 = none
    int maxSlots;
    bool serviceAuthoritative;  // the snapshot the verdict reads is current
    bool activeIntentKnown;     // the service reports an active intent
    bool slotReadable;
    bool slotMatchesActive;     // exact ownership match against the active intent
};

// What capture_gui_apply_settings() tells its caller besides the request.
struct GuiApplyCaptureResult {
    bool noChange = false;       // nothing to send; the message is status
    int loadedSlotApplied = 0;   // the request IS this loaded slot: claim it
};

static inline GuiApplyNoChangeOutcome gui_apply_no_change_outcome(
    const GuiApplyNoChangeInputs& in) {
    if (in.loadedSlot < 1 || in.loadedSlot > in.maxSlots || !in.slotReadable ||
        !in.serviceAuthoritative)
        return GUI_APPLY_NO_CHANGE_NOTHING_PENDING;
    if (in.activeIntentKnown && in.slotMatchesActive)
        return GUI_APPLY_NO_CHANGE_SLOT_ACTIVE;
    return GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT;
}

static inline const char* gui_apply_no_change_outcome_name(GuiApplyNoChangeOutcome o) {
    switch (o) {
        case GUI_APPLY_NO_CHANGE_NOTHING_PENDING: return "nothing-pending";
        case GUI_APPLY_NO_CHANGE_SLOT_ACTIVE: return "slot-active";
        case GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT: return "apply-loaded-slot";
    }
    return "unknown";
}

static inline const char* gui_apply_shape_name(GuiApplyShape shape) {
    switch (shape) {
        case GUI_APPLY_SHAPE_NO_CHANGE: return "no-change";
        case GUI_APPLY_SHAPE_FAN_ONLY: return "fan-only";
        case GUI_APPLY_SHAPE_POWER_SPARSE: return "power-sparse";
        case GUI_APPLY_SHAPE_FULL: return "full";
    }
    return "unknown";
}

#endif  // GREEN_CURVE_GUI_APPLY_SHAPE_POLICY_H
