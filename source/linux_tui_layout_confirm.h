// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// The TUI's two-button questions. Input: tui_confirm_event()
// (linux_tui_profile_load.h), which relies on accept being action 0 and
// decline action 1.
#pragma once
#include "linux_tui_layout_internal.h"

#include <stdio.h>

struct TuiConfirmText {
    const char* title;
    const char* prompt;
    const char* keys;
    const char* acceptLabel;
    const char* declineLabel;
    ActionType accept;
    ActionType decline;
};

static inline void tui_draw_confirm_dialog(TuiCanvas* canvas, const TuiConfirmText& text) {
    TuiLayout* out = canvas->layout();
    out->actions.clear();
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
            ACTION_PROFILE_LOAD_DISCARD, ACTION_PROFILE_LOAD_KEEP});
    } else if (vm.saveConfirmPending) {
        if (vm.editorSlot)
            snprintf(prompt, sizeof(prompt), "Slot %d holds another profile; the editor holds slot %d.",
                     vm.pendingSaveSlot, vm.editorSlot);
        else
            snprintf(prompt, sizeof(prompt), "Slot %d already holds a profile.", vm.pendingSaveSlot);
        tui_draw_confirm_dialog(canvas, {"Replace saved slot?", prompt,
            "Y: replace it    N / Esc: keep it", "Replace slot", "Keep slot",
            ACTION_PROFILE_SAVE_REPLACE, ACTION_PROFILE_SAVE_KEEP});
    }
}
