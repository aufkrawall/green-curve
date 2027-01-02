// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// gui_draft_projection.h -- what the draft holds for values the user did not
// edit, and how an attached draft gets back into the fields.  Window thread only; included by gui_service_state.cpp.

#ifndef GREEN_CURVE_GUI_DRAFT_PROJECTION_H
#define GREEN_CURVE_GUI_DRAFT_PROJECTION_H

static void gui_draft_capture_clean_projection() {
    gui_editor_base_clear_typed();
    memset(g_app.guiDraft.curveMHz, 0, sizeof(g_app.guiDraft.curveMHz));
    memset(g_app.guiDraft.curveValueValid, 0,
        sizeof(g_app.guiDraft.curveValueValid));
    memset(g_app.guiDraft.curveText, 0, sizeof(g_app.guiDraft.curveText));
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        int ci = g_app.visibleMap[vi];
        if (ci < 0 || ci >= VF_NUM_POINTS) continue;
        unsigned int value = g_app.appliedCurveMHz[ci];
        if (!value) value = displayed_curve_mhz(g_app.curve[ci].freq_kHz);
        if (!value) continue;
        g_app.guiDraft.curveMHz[ci] = value;
        g_app.guiDraft.curveValueValid[ci] = true;
        StringCchPrintfA(g_app.guiDraft.curveText[ci],
            ARRAY_COUNT(g_app.guiDraft.curveText[ci]), "%u", value);
    }
    StringCchPrintfA(g_app.guiDraft.gpuOffsetText,
        ARRAY_COUNT(g_app.guiDraft.gpuOffsetText), "%d",
        g_app.guiGpuOffsetMHz);
    StringCchPrintfA(g_app.guiDraft.gpuOffsetExcludeLowText,
        ARRAY_COUNT(g_app.guiDraft.gpuOffsetExcludeLowText), "%d",
        g_app.guiGpuOffsetExcludeLowCount);
    StringCchPrintfA(g_app.guiDraft.memOffsetText,
        ARRAY_COUNT(g_app.guiDraft.memOffsetText), "%d",
        g_app.guiMemOffsetMHz);
    StringCchPrintfA(g_app.guiDraft.powerLimitText,
        ARRAY_COUNT(g_app.guiDraft.powerLimitText), "%d",
        g_app.guiPowerLimitPct);
    StringCchPrintfA(g_app.guiDraft.fanFixedText,
        ARRAY_COUNT(g_app.guiDraft.fanFixedText), "%d",
        g_app.guiFanFixedPercent);
    StringCchPrintfA(g_app.guiDraft.xbarOffsetText,
        ARRAY_COUNT(g_app.guiDraft.xbarOffsetText), "%d",
        g_app.guiXbarOffsetKhz / 1000);
    StringCchPrintfA(g_app.guiDraft.xbarMsvddOffsetText,
        ARRAY_COUNT(g_app.guiDraft.xbarMsvddOffsetText), "%d",
        g_app.guiXbarMsvddOffsetUv / 1000);
    StringCchPrintfA(g_app.guiDraft.sysClkOffsetText,
        ARRAY_COUNT(g_app.guiDraft.sysClkOffsetText), "%d",
        g_app.guiSysClkOffsetKhz / 1000);
    StringCchPrintfA(g_app.guiDraft.videoClkOffsetText,
        ARRAY_COUNT(g_app.guiDraft.videoClkOffsetText), "%d",
        g_app.guiVideoClkOffsetKhz / 1000);
    gui_draft_bind_current_ready_state();
}

// The service now runs other settings than when this draft was started. Points
// the user did not set show the new state, so an offset or a lock that tracks
// its anchor starts from what is applied, not from what used to be.
static void gui_draft_follow_unset_points() {
    int followed = 0;
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        const int ci = g_app.visibleMap[vi];
        if (ci < 0 || ci >= VF_NUM_POINTS || gui_editor_point_is_owned(ci) ||
            g_app.guiCurvePointTyped[ci] ||
            (ci == g_app.lockedCi && !g_app.guiLockTracksAnchor)) continue;
        const unsigned int now = g_app.appliedCurveMHz[ci]
            ? g_app.appliedCurveMHz[ci] : displayed_curve_mhz(g_app.curve[ci].freq_kHz);
        if (!now || (g_app.guiDraft.curveValueValid[ci] && g_app.guiDraft.curveMHz[ci] == now)) continue;
        g_app.guiDraft.curveMHz[ci] = now;
        g_app.guiDraft.curveValueValid[ci] = true;
        StringCchPrintfA(g_app.guiDraft.curveText[ci],
            ARRAY_COUNT(g_app.guiDraft.curveText[ci]), "%u", now);
        ++followed;
    }
    if (followed)
        debug_log("GUI draft: %d curve points without an edit follow the newly applied settings\n", followed);
}

static void gui_set_editor_enabled(bool ready);

static void gui_project_attached_draft_to_controls() {
    begin_programmatic_edit_update();
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        int ci = g_app.visibleMap[vi];
        if (ci < 0 || ci >= VF_NUM_POINTS) continue;
        const char* curveText = g_app.guiDraft.curveText[ci];
        if (g_app.hEditsMhz[vi]) SetWindowTextA(g_app.hEditsMhz[vi],
            curveText && curveText[0] ? curveText : "");
        if (g_app.hEditsMv[vi])
            set_edit_value(g_app.hEditsMv[vi],
                g_app.curve[ci].volt_uV / 1000);
        // No lock-checkbox update here on purpose: draw_lock_checkbox() derives
        // the tick from g_app.lockedVi/lockMode, which this snapshot projection
        // does not change.  The paths that DO change them repaint themselves,
        // and invalidating every lock checkbox on each service tick would be the
        // background-probe flicker this projection exists to avoid.
    }
    if (g_app.hGpuOffsetEdit)
        SetWindowTextA(g_app.hGpuOffsetEdit, g_app.guiDraft.gpuOffsetText);
    if (g_app.hGpuOffsetExcludeLowEdit)
        SetWindowTextA(g_app.hGpuOffsetExcludeLowEdit,
            g_app.guiDraft.gpuOffsetExcludeLowText);
    if (g_app.hMemOffsetEdit)
        SetWindowTextA(g_app.hMemOffsetEdit, g_app.guiDraft.memOffsetText);
    if (g_app.hPowerLimitEdit)
        SetWindowTextA(g_app.hPowerLimitEdit,
            g_app.guiDraft.powerLimitText);
    if (g_app.hFanEdit)
        SetWindowTextA(g_app.hFanEdit, g_app.guiDraft.fanFixedText);
    end_programmatic_edit_update();
    gui_set_editor_enabled(true);
}

#endif  // GREEN_CURVE_GUI_DRAFT_PROJECTION_H
