// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// The TUI's two-button questions. Input: tui_confirm_event()
// (linux_tui_profile_load.h), which relies on accept being action 0 and
// decline action 1.
#pragma once
#include "linux_tui_layout_internal.h"

#include <stdio.h>
#include <string>

struct TuiConfirmText {
    const char* title;
    const char* prompt;
    const char* keys;
    const char* acceptLabel;
    const char* declineLabel;
    const char* miniAcceptLabel;
    const char* miniDeclineLabel;
    ActionType accept;
    ActionType decline;
};

static inline void tui_draw_confirm_dialog(TuiCanvas* canvas, const TuiConfirmText& text) {
    TuiLayout* out = canvas->layout();
    out->actions.clear();
    if (out->breakpoint == TUI_BREAKPOINT_MINI) {
        // Full screen, one-row buttons; every line fits 40 columns or wraps.
        canvas->clear(TUI_STYLE_PANEL);
        canvas->text(2, 1, out->width - 2, text.title, TUI_STYLE_TITLE);
        const std::string prompt = text.prompt;
        const size_t split = tui_display_columns(prompt) <= out->width - 2
            ? std::string::npos : prompt.rfind(' ', (size_t)(out->width - 2));
        canvas->text(2, 3, out->width - 2, prompt.substr(0, split).c_str(), TUI_STYLE_TEXT);
        if (split != std::string::npos)
            canvas->text(2, 4, out->width - 2, prompt.c_str() + split + 1, TUI_STYLE_TEXT);
        canvas->button({2, 6, 20, 1}, text.miniAcceptLabel, text.accept);
        canvas->button({23, 6, 16, 1}, text.miniDeclineLabel, text.decline);
        return;
    }
    const TuiRect dialog{(out->width - 64) / 2, (out->height - 9) / 2, 64, 9};
    canvas->box(dialog, text.title);
    canvas->text(dialog.x + 3, dialog.y + 2, 58, text.prompt, TUI_STYLE_TEXT);
    canvas->text(dialog.x + 3, dialog.y + 3, 58, text.keys, TUI_STYLE_MUTED);
    canvas->button({dialog.x + 3, dialog.y + 5, 28, 3}, text.acceptLabel, text.accept);
    canvas->button({dialog.x + 34, dialog.y + 5, 26, 3}, text.declineLabel, text.decline);
}

static inline void tui_draw_confirm_dialogs(TuiCanvas* canvas) {
    const TuiViewModel& vm = canvas->view();
    char prompt[96] = {};
    if (vm.profileLoadPending) {
        snprintf(prompt, sizeof(prompt), "Load slot %d and discard unsaved edits?", vm.pendingProfileSlot);
        tui_draw_confirm_dialog(canvas, {"Replace unsaved draft?", prompt,
            "Y: discard and load    N / Esc: keep draft", "Discard and load", "Keep draft",
            "Y DISCARD + LOAD", "N KEEP DRAFT",
            ACTION_PROFILE_LOAD_DISCARD, ACTION_PROFILE_LOAD_KEEP});
    } else if (vm.saveConfirmPending) {
        if (vm.editorSlot)
            snprintf(prompt, sizeof(prompt), "Slot %d holds another profile; the editor holds slot %d.",
                     vm.pendingSaveSlot, vm.editorSlot);
        else
            snprintf(prompt, sizeof(prompt), "Slot %d already holds a profile.", vm.pendingSaveSlot);
        tui_draw_confirm_dialog(canvas, {"Replace saved slot?", prompt,
            "Y: replace it    N / Esc: keep it", "Replace slot", "Keep slot",
            "Y REPLACE SLOT", "N KEEP SLOT",
            ACTION_PROFILE_SAVE_REPLACE, ACTION_PROFILE_SAVE_KEEP});
    }
}
