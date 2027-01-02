// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The window's side of fan_recovery_policy.h.  Window thread only.
#ifndef GREEN_CURVE_GUI_FAN_RECOVERY_H
#define GREEN_CURVE_GUI_FAN_RECOVERY_H

#include "fan_recovery_policy.h"

// The user edited the fan itself or loaded a profile that sets it.
static void gui_fan_choice_made(const char* how) {
    if (g_app.guiFanChoice.holdSerial && !g_app.guiFanChoice.chosen)
        debug_log("GUI fan: setting chosen during a hold (serial=%u by %s)\n",
            (unsigned int)g_app.guiFanChoice.holdSerial, how ? how : "edit");
    fan_recovery_choice_make(&g_app.guiFanChoice);
}

// After each adopted service state.  A draft that was started before the
// failure must show what the fan does now, not the setting that stopped.
static void gui_fan_choice_observe_service(gc_u64 authority) {
    fan_recovery_choice_observe(&g_app.guiFanChoice, g_app.serviceFanFault, authority);
    if (!g_app.guiFanChoice.holdSerial || g_app.guiFanChoice.chosen ||
        !gui_state_dirty() ||
        fan_setting_matches_current(g_app.guiFanMode, g_app.guiFanFixedPercent,
            &g_app.guiFanCurve)) return;
    debug_log("GUI fan: draft fan mode %d withdrawn; the fan is held (serial=%u), showing mode %d %d%%\n",
        g_app.guiFanMode, (unsigned int)g_app.guiFanChoice.holdSerial,
        g_app.activeFanMode, g_app.activeFanFixedPercent);
    g_app.guiFanMode = g_app.activeFanMode;
    g_app.guiFanFixedPercent = clamp_percent(g_app.activeFanFixedPercent);
    copy_fan_curve(&g_app.guiFanCurve, &g_app.activeFanCurve);
    ensure_valid_fan_curve_config(&g_app.guiFanCurve);
    StringCchPrintfA(g_app.guiDraft.fanFixedText,
        ARRAY_COUNT(g_app.guiDraft.fanFixedText), "%d", g_app.guiFanFixedPercent);
    if (g_app.hFanEdit) {
        // Otherwise EN_CHANGE takes this for a duty the user typed: a choice.
        begin_programmatic_edit_update();
        gui_set_window_text_if_changed(g_app.hFanEdit, g_app.guiDraft.fanFixedText);
        end_programmatic_edit_update();
    }
    update_fan_controls_enabled_state();
    gui_pending_changes_refresh();
}

#endif // GREEN_CURVE_GUI_FAN_RECOVERY_H
