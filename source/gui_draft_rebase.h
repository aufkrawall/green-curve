// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// gui_draft_rebase.h -- keep the window's draft on top of what the service runs
// now.  Window thread only; included by gui_service_state.cpp.
//
// Apply sends every value the editor shows.  When something else changed the
// power limit after a draft was started, the draft would silently write the old
// limit back along with the one value the user edited -- or undo a Reset.  So
// when the service's settings moved, the new state is adopted exactly as by a
// clean editor, and then the settings the user edited are put back on top.
// The service checks the same thing before it writes (expectedControlRevision),
// because a window can only follow what it has read.
//
// A loaded profile is not merged: it is a complete replacement by design.

#ifndef GREEN_CURVE_GUI_DRAFT_REBASE_H
#define GREEN_CURVE_GUI_DRAFT_REBASE_H

enum GuiDraftGroup : unsigned int {
    GUI_DRAFT_GRAPHICS = 1u << 0,  // offset, excluded points, curve and lock
    GUI_DRAFT_MEMORY = 1u << 1,
    GUI_DRAFT_POWER = 1u << 2,
    GUI_DRAFT_FAN = 1u << 3,
    GUI_DRAFT_XBAR = 1u << 4,
    GUI_DRAFT_SYS = 1u << 5,
    GUI_DRAFT_VIDEO = 1u << 6,
    GUI_DRAFT_GROUPS = 7,
};

struct GuiEditorImage {
    bool valid;
    GuiDraft draft;
    bool pointExplicit[VF_NUM_POINTS], pointFromOffset[VF_NUM_POINTS], pointTyped[VF_NUM_POINTS];
    int gpuOffsetMHz, excludeLow, memOffsetMHz, powerPct;
    bool gpuOffsetFromProfile, memOffsetFromProfile;
    int lockedVi, lockedCi;
    unsigned int lockedFreq;
    LockMode lockMode;
    bool lockTracksAnchor;
    int fanMode, fanPercent;
    FanCurveConfig fanCurve;
    FanRecoveryChoice fanChoice;
    int xbarKhz, xbarUv, sysKhz, videoKhz;
    bool userModified;
};

// What the editor showed when it last had no edits.
static GuiEditorImage g_guiEditorCleanImage = {};

static void gui_editor_image_capture(GuiEditorImage* out) {
    out->draft = g_app.guiDraft;
    memcpy(out->pointExplicit, g_app.guiCurvePointExplicit, sizeof(out->pointExplicit));
    memcpy(out->pointFromOffset, g_app.guiCurvePointFromGpuOffset, sizeof(out->pointFromOffset));
    memcpy(out->pointTyped, g_app.guiCurvePointTyped, sizeof(out->pointTyped));
    out->gpuOffsetMHz = g_app.guiGpuOffsetMHz;
    out->excludeLow = g_app.guiGpuOffsetExcludeLowCount;
    out->gpuOffsetFromProfile = g_app.guiGpuOffsetFromProfileLoad;
    out->memOffsetMHz = g_app.guiMemOffsetMHz;
    out->memOffsetFromProfile = g_app.guiMemOffsetFromProfileLoad;
    out->powerPct = g_app.guiPowerLimitPct;
    out->lockedVi = g_app.lockedVi;
    out->lockedCi = g_app.lockedCi;
    out->lockedFreq = g_app.lockedFreq;
    out->lockMode = g_app.lockMode;
    out->lockTracksAnchor = g_app.guiLockTracksAnchor;
    out->fanMode = g_app.guiFanMode;
    out->fanPercent = g_app.guiFanFixedPercent;
    copy_fan_curve(&out->fanCurve, &g_app.guiFanCurve);
    out->fanChoice = g_app.guiFanChoice;
    out->xbarKhz = g_app.guiXbarOffsetKhz;
    out->xbarUv = g_app.guiXbarMsvddOffsetUv;
    out->sysKhz = g_app.guiSysClkOffsetKhz;
    out->videoKhz = g_app.guiVideoClkOffsetKhz;
    out->userModified = g_app.guiHasUserModifiedValues;
    out->valid = true;
}

static void gui_editor_clean_image_update() {
    if (!gui_state_dirty()) gui_editor_image_capture(&g_guiEditorCleanImage);
}

// Curve MHz of points nobody typed is a live reading and drifts with
// temperature, so it never counts as a difference.
static unsigned int gui_editor_image_diff(const GuiEditorImage& a, const GuiEditorImage& b) {
    unsigned int groups = 0;
    const auto text = [](const char* left, const char* right) { return strcmp(left, right) != 0; };
    bool graphics = text(a.draft.gpuOffsetText, b.draft.gpuOffsetText) ||
        text(a.draft.gpuOffsetExcludeLowText, b.draft.gpuOffsetExcludeLowText) ||
        a.gpuOffsetMHz != b.gpuOffsetMHz || a.excludeLow != b.excludeLow ||
        a.lockedCi != b.lockedCi ||
        (a.lockedCi >= 0 && (a.lockedFreq != b.lockedFreq || a.lockMode != b.lockMode ||
                             a.lockTracksAnchor != b.lockTracksAnchor));
    for (int ci = 0; ci < VF_NUM_POINTS && !graphics; ++ci) {
        graphics = a.pointExplicit[ci] != b.pointExplicit[ci] ||
            a.pointFromOffset[ci] != b.pointFromOffset[ci] || a.pointTyped[ci] != b.pointTyped[ci] ||
            (a.pointExplicit[ci] && text(a.draft.curveText[ci], b.draft.curveText[ci]));
    }
    if (graphics) groups |= GUI_DRAFT_GRAPHICS;
    if (text(a.draft.memOffsetText, b.draft.memOffsetText)) groups |= GUI_DRAFT_MEMORY;
    if (text(a.draft.powerLimitText, b.draft.powerLimitText)) groups |= GUI_DRAFT_POWER;
    if (a.fanMode != b.fanMode ||
        (a.fanMode == FAN_MODE_FIXED && text(a.draft.fanFixedText, b.draft.fanFixedText)) ||
        (a.fanMode == FAN_MODE_CURVE && !fan_curve_equals(&a.fanCurve, &b.fanCurve)))
        groups |= GUI_DRAFT_FAN;
    if (text(a.draft.xbarOffsetText, b.draft.xbarOffsetText) ||
        text(a.draft.xbarMsvddOffsetText, b.draft.xbarMsvddOffsetText)) groups |= GUI_DRAFT_XBAR;
    if (text(a.draft.sysClkOffsetText, b.draft.sysClkOffsetText)) groups |= GUI_DRAFT_SYS;
    if (text(a.draft.videoClkOffsetText, b.draft.videoClkOffsetText)) groups |= GUI_DRAFT_VIDEO;
    return groups;
}

#define GUI_DRAFT_PUT(field) memcpy(&g_app.guiDraft.field, &from.draft.field, sizeof(g_app.guiDraft.field))
static void gui_editor_image_put(const GuiEditorImage& from, unsigned int groups) {
    if (groups & GUI_DRAFT_GRAPHICS) {
        GUI_DRAFT_PUT(curveMHz);
        GUI_DRAFT_PUT(curveValueValid);
        GUI_DRAFT_PUT(curveText);
        GUI_DRAFT_PUT(gpuOffsetText);
        GUI_DRAFT_PUT(gpuOffsetExcludeLowText);
        memcpy(g_app.guiCurvePointExplicit, from.pointExplicit, sizeof(from.pointExplicit));
        memcpy(g_app.guiCurvePointFromGpuOffset, from.pointFromOffset, sizeof(from.pointFromOffset));
        memcpy(g_app.guiCurvePointTyped, from.pointTyped, sizeof(from.pointTyped));
        g_app.guiGpuOffsetMHz = from.gpuOffsetMHz;
        g_app.guiGpuOffsetExcludeLowCount = from.excludeLow;
        g_app.guiGpuOffsetFromProfileLoad = from.gpuOffsetFromProfile;
        g_app.lockedVi = from.lockedVi;
        g_app.lockedCi = from.lockedCi;
        g_app.lockedFreq = from.lockedFreq;
        g_app.lockMode = from.lockMode;
        g_app.guiLockTracksAnchor = from.lockTracksAnchor;
    }
    if (groups & GUI_DRAFT_MEMORY) {
        GUI_DRAFT_PUT(memOffsetText);
        g_app.guiMemOffsetMHz = from.memOffsetMHz;
        g_app.guiMemOffsetFromProfileLoad = from.memOffsetFromProfile;
    }
    if (groups & GUI_DRAFT_POWER) {
        GUI_DRAFT_PUT(powerLimitText);
        g_app.guiPowerLimitPct = from.powerPct;
    }
    if (groups & GUI_DRAFT_FAN) {
        GUI_DRAFT_PUT(fanFixedText);
        g_app.guiFanMode = from.fanMode;
        g_app.guiFanFixedPercent = from.fanPercent;
        copy_fan_curve(&g_app.guiFanCurve, &from.fanCurve);
        g_app.guiFanChoice = from.fanChoice;
    }
    if (groups & GUI_DRAFT_XBAR) {
        GUI_DRAFT_PUT(xbarOffsetText);
        GUI_DRAFT_PUT(xbarMsvddOffsetText);
        g_app.guiXbarOffsetKhz = from.xbarKhz;
        g_app.guiXbarMsvddOffsetUv = from.xbarUv;
    }
    if (groups & GUI_DRAFT_SYS) {
        GUI_DRAFT_PUT(sysClkOffsetText);
        g_app.guiSysClkOffsetKhz = from.sysKhz;
    }
    if (groups & GUI_DRAFT_VIDEO) {
        GUI_DRAFT_PUT(videoClkOffsetText);
        g_app.guiVideoClkOffsetKhz = from.videoKhz;
    }
}
#undef GUI_DRAFT_PUT

static void gui_draft_group_names(unsigned int groups, char* out, size_t size) {
    static const char* const names[GUI_DRAFT_GROUPS] = {
        "GPU offset/curve/lock", "memory", "power limit", "fan", "XBAR", "SYS clock", "video clock"};
    out[0] = 0;
    for (unsigned int bit = 0; bit < GUI_DRAFT_GROUPS; ++bit) {
        if (!(groups & (1u << bit))) continue;
        if (out[0]) StringCchCatA(out, size, ", ");
        StringCchCatA(out, size, names[bit]);
    }
}

// One adoption of a changed service state under a dirty draft.
struct GuiDraftRebase {
    bool active;
    unsigned int edited;
    GuiEditorImage before, draft;
};
static GuiDraftRebase g_guiDraftRebase = {};
// What the last one did, for the result of a refused Apply.
static char g_guiDraftRebaseNote[320] = {};

// Before the adoption: remembers the edits and hands it a clean editor.
static bool gui_draft_rebase_begin(bool settingsMoved) {
    g_guiDraftRebase.active = false;
    if (settingsMoved) g_guiDraftRebaseNote[0] = 0;
    if (!settingsMoved || !gui_state_dirty() || !g_guiEditorCleanImage.valid ||
        !g_app.guiDraft.attached || !g_app.guiDraft.gpu.valid ||
        g_app.guiEditorBaseMode != GUI_EDITOR_BASE_ACTIVE) return false;
    g_guiDraftRebase.before = g_guiEditorCleanImage;
    gui_editor_image_capture(&g_guiDraftRebase.draft);
    g_guiDraftRebase.edited = gui_editor_image_diff(g_guiDraftRebase.before, g_guiDraftRebase.draft);
    // Choosing the duty a held fan already runs at changes no value but is an edit.
    if (g_guiDraftRebase.draft.fanChoice.chosen && g_guiDraftRebase.draft.fanChoice.holdSerial)
        g_guiDraftRebase.edited |= GUI_DRAFT_FAN;
    g_guiDraftRebase.active = true;
    set_gui_state_dirty(false);
    return true;
}

// After it: the editor shows the new state; the edits go back on top. Another
// GPU or another curve layout keeps the whole draft, detached, as before.
static void gui_draft_rebase_finish(bool sameTarget) {
    if (!g_guiDraftRebase.active) return;
    g_guiDraftRebase.active = false;
    const GuiEditorImage& draft = g_guiDraftRebase.draft;
    if (!sameTarget) {
        set_gui_state_dirty(true);
        gui_editor_image_put(draft, ~0u);
        g_app.guiDraft = draft.draft;
        g_app.guiDraft.attached = false;
        g_app.guiDraft.detached = true;
        g_app.guiHasUserModifiedValues = draft.userModified;
        return;
    }
    gui_draft_capture_clean_projection();
    gui_editor_image_capture(&g_guiEditorCleanImage);
    const unsigned int edited = g_guiDraftRebase.edited;
    const unsigned int moved = gui_editor_image_diff(g_guiDraftRebase.before, g_guiEditorCleanImage);
    const unsigned int conflicts = moved & edited & gui_editor_image_diff(draft, g_guiEditorCleanImage);
    if (edited) {
        set_gui_state_dirty(true);
        gui_editor_image_put(draft, edited);
        g_app.guiHasUserModifiedValues = draft.userModified;
        if (edited & GUI_DRAFT_GRAPHICS) gui_draft_follow_unset_points();
    }
    char followed[128] = {}, kept[128] = {};
    gui_draft_group_names(moved & ~edited, followed, sizeof(followed));
    gui_draft_group_names(conflicts, kept, sizeof(kept));
    g_guiDraftRebaseNote[0] = 0;
    if (followed[0])
        StringCchPrintfA(g_guiDraftRebaseNote, ARRAY_COUNT(g_guiDraftRebaseNote),
            "Settings changed outside this editor; it now shows the new %s.", followed);
    if (kept[0]) {
        char note[192] = {};
        StringCchPrintfA(note, ARRAY_COUNT(note),
            "%sYour edit of %s would replace a newer setting.", g_guiDraftRebaseNote[0] ? " " : "", kept);
        StringCchCatA(g_guiDraftRebaseNote, ARRAY_COUNT(g_guiDraftRebaseNote), note);
    }
    debug_log("GUI draft: rebased on changed settings edited=0x%x moved=0x%x conflicts=0x%x\n",
        edited, moved, conflicts);
    if (g_guiDraftRebaseNote[0]) set_profile_status_text("%s", g_guiDraftRebaseNote);
}

#endif  // GREEN_CURVE_GUI_DRAFT_REBASE_H
