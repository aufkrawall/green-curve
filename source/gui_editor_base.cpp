// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The editor's base record (gui_editor_base_policy.h): which record Apply and
// Save build on, its lifecycle, and the overlay of the user's edits onto it.
// Included after desired_settings_helpers.cpp (the active-intent match) and
// before main_shell.cpp, whose capture paths use it.

#include "gui_editor_base_policy.h"
#include "gui_apply_shape_policy.h"

static void gui_editor_base_clear_typed() {
    memset(g_app.guiCurvePointTyped, 0, sizeof(g_app.guiCurvePointTyped));
}

static const char* gui_editor_base_mode_name(int mode) {
    return mode == GUI_EDITOR_BASE_LOADED_RECORD ? "loaded-record" :
        mode == GUI_EDITOR_BASE_LOADED_LEGACY ? "loaded-legacy" : "active";
}

// A slot record now fills the editor (Load, shared Load, Save). An explicit
// record becomes the base; a legacy one means the editor holds all of it.
static void gui_editor_base_attach(const DesiredSettings* record, int slot, const char* why) {
    if (!record) return;
    const GuiEditorBaseMode mode = gui_editor_base_mode_for_record(*record);
    g_app.guiEditorBaseMode = (int)mode;
    g_app.guiEditorBaseSlot = slot;
    if (mode == GUI_EDITOR_BASE_LOADED_RECORD) g_app.guiEditorBaseRecord = *record;
    // A legacy record fills the editor fields and leaves no base, so the slot
    // verdict (gui_apply_no_change_outcome()) needs the slot as the tray tick
    // reads it: drift-free, not projected onto the live curve like `record`.
    g_app.guiEditorLegacySlotOwnershipValid = false;
    if (mode == GUI_EDITOR_BASE_LOADED_LEGACY && slot >= 1 && slot <= CONFIG_NUM_SLOTS &&
        g_app.configPath[0]) {
        char readErr[160] = {};
        auto owned = std::make_unique<DesiredSettings>();
        if (load_profile_from_config(g_app.configPath, slot, owned.get(), readErr,
                sizeof(readErr), PROFILE_READ_FOR_OWNERSHIP)) {
            g_app.guiEditorLegacySlotOwnership = *owned;
            g_app.guiEditorLegacySlotOwnershipValid = true;
        } else {
            debug_log("editor base: slot %d ownership read failed; Apply enable uses fields only (%s)\n",
                slot, readErr[0] ? readErr : "-");
        }
    }
    gui_editor_base_clear_typed();
    int captured = 0, explicitPoints = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (record->curvePointCaptured[ci]) ++captured;
        if (record->hasCurvePoint[ci]) ++explicitPoints;
    }
    debug_log("editor base: %s slot=%d mode=%s scope=0x%X captured=%d explicit=%d lock=%d/%u precise(lock=%d mem=%d power=%d) bound=%d\n",
        why ? why : "attach", slot, gui_editor_base_mode_name((int)mode), (unsigned)record->applicationScope,
        captured, explicitPoints, record->hasLock ? record->lockCi : -1, record->hasLock ? record->lockMHz : 0u,
        record->authoring.lockPrecise ? 1 : 0, record->memOffsetPrecise ? 1 : 0, record->powerLimitRatio ? 1 : 0,
        record->authoring.topologyBound ? 1 : 0);
}

// The editor no longer shows a loaded record: it was applied, discarded, or
// replaced by the active intent.
static void gui_editor_base_reset(const char* why) {
    if (g_app.guiEditorBaseMode != GUI_EDITOR_BASE_ACTIVE)
        debug_log("editor base: reset from %s slot=%d (%s)\n", gui_editor_base_mode_name(g_app.guiEditorBaseMode),
            g_app.guiEditorBaseSlot, why ? why : "reset");
    g_app.guiEditorBaseMode = GUI_EDITOR_BASE_ACTIVE;
    g_app.guiEditorBaseSlot = 0;
    g_app.guiEditorLegacySlotOwnershipValid = false;
    gui_editor_base_clear_typed();
}

static const DesiredSettings* gui_editor_base_current() {
    return gui_editor_base_select((GuiEditorBaseMode)g_app.guiEditorBaseMode, &g_app.guiEditorBaseRecord,
        g_app.serviceActiveDesiredValid ? &g_app.serviceActiveDesired : nullptr);
}

static bool gui_editor_point_is_captured_from_base(int ci) {
    return gui_editor_base_owns_captured_point(gui_editor_base_current(), g_app.guiCurvePointTyped, ci);
}

static bool gui_editor_point_is_owned(int ci) {
    if (ci < 0 || ci >= VF_NUM_POINTS) return false;
    return g_app.guiCurvePointExplicit[ci] || gui_editor_point_is_captured_from_base(ci);
}

// A loaded explicit record that is not what the service runs: Apply has work
// even when no field differs from the applied state (captured points, exact
// values and scope are not fields).
static bool gui_editor_loaded_record_pending() {
    if (g_app.guiEditorBaseMode != GUI_EDITOR_BASE_LOADED_RECORD) return false;
    if (!g_app.serviceActiveDesiredValid) return true;
    char detail[192] = {};
    return !desired_settings_match_active_service_intent(&g_app.guiEditorBaseRecord,
        &g_app.serviceActiveDesired, detail, sizeof(detail));
}

// The same question for a legacy-loaded personal slot, asked the way the tray
// tick and a no-change Apply ask it (gui_apply_no_change_outcome(), relaxed
// ownership match): true when Apply would send the loaded slot. Its record is
// the editor fields, so the field diff usually sees a difference first; this
// covers what the fields cannot show (lock anchor tracking, point provenance
// at equal MHz, fan ownership) and keeps Apply reachable for a slot the tray
// does not tick.
static bool gui_editor_loaded_legacy_slot_pending() {
    if (g_app.guiEditorBaseMode != GUI_EDITOR_BASE_LOADED_LEGACY) return false;
    const bool sharedLoaded = g_app.loadedSharedSlot >= 1 &&
        g_app.loadedSharedSlot <= CONFIG_NUM_SLOTS;
    GuiApplyNoChangeInputs in = {};
    in.loadedSlot = sharedLoaded ? 0 : g_app.guiEditorBaseSlot;
    in.maxSlots = CONFIG_NUM_SLOTS;
    in.serviceAuthoritative = g_app.serviceSnapshotAuthoritative;
    in.activeIntentKnown = g_app.serviceActiveDesiredValid;
    in.slotReadable = g_app.guiEditorLegacySlotOwnershipValid;
    char detail[192] = {};
    if (in.loadedSlot >= 1 && in.slotReadable && in.activeIntentKnown) {
        in.slotMatchesActive = desired_settings_match_active_service_intent(
            &g_app.guiEditorLegacySlotOwnership, &g_app.serviceActiveDesired,
            detail, sizeof(detail), true);
    }
    const GuiApplyNoChangeOutcome outcome = gui_apply_no_change_outcome(in);
    debug_log_on_change("editor base: legacy slot=%d verdict=%s (authoritative=%d activeIntent=%d readable=%d matches=%d detail=%s)\n",
        g_app.guiEditorBaseSlot, gui_apply_no_change_outcome_name(outcome),
        in.serviceAuthoritative ? 1 : 0, in.activeIntentKnown ? 1 : 0,
        in.slotReadable ? 1 : 0, in.slotMatchesActive ? 1 : 0, detail[0] ? detail : "-");
    return outcome == GUI_APPLY_NO_CHANGE_APPLY_LOADED_SLOT;
}

// The request on the editor's base, or *used = false when there is none (the
// legacy editor request stays in charge). `editor` is the full field request.
static bool gui_editor_base_overlay_request(const DesiredSettings& editor, const GuiEditorCurrentScalars& current,
    DesiredSettings* out, bool* used, const char* purpose, char* err, size_t errSize) {
    if (used) *used = false;
    const DesiredSettings* base = gui_editor_base_current();
    if (!base || !out) return true;
    const GuiEditorEdits edits = gui_editor_edits(*base, editor, current, g_app.guiCurvePointTyped);
    char summary[160] = {};
    gui_editor_edits_describe(edits, summary, sizeof(summary));
    auto merged = std::make_unique<DesiredSettings>();
    char why[160] = {};
    if (!gui_editor_overlay(*base, editor, edits, merged.get(), why, sizeof(why))) {
        debug_log("editor base: %s overlay refused mode=%s slot=%d edits={%s}: %s\n", purpose,
            gui_editor_base_mode_name(g_app.guiEditorBaseMode), g_app.guiEditorBaseSlot, summary, why);
        set_message(err, errSize, "Your edits could not be combined with the loaded profile: %s.", why);
        return false;
    }
    debug_log("editor base: %s on %s base slot=%d scope=0x%X edits={%s}\n", purpose,
        gui_editor_base_mode_name(g_app.guiEditorBaseMode), g_app.guiEditorBaseSlot,
        (unsigned)merged->applicationScope, summary);
    *out = *merged;
    if (used) *used = true;
    return true;
}
