// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included inside linux_tui_layout.cpp's anonymous namespace.
//
// The view below 72x24: enough to see the state, pick a slot, load and apply
// it.  Keys that act in this view are the ones it shows; Save is refused
// (linux_tui_small_terminal.h) because the draft it would write is not shown.

// Word-wraps `value` into `area`; text that does not fit ends in an ellipsis.
void draw_wrapped(TuiCanvas* c, const TuiRect& area, const char* value, TuiStyle style) {
    std::string rest = value ? value : "";
    for (int row = 0; row < area.height && !rest.empty(); ++row) {
        std::string line = rest;
        if (tui_display_columns(rest) > area.width) {
            const int limit = tui_column_to_byte_offset(rest, area.width + 1);
            const size_t space = rest.rfind(' ', (size_t)limit);
            const size_t cut = space != std::string::npos && space > 0 ? space : (size_t)limit;
            line = rest.substr(0, cut);
            rest.erase(0, cut + (cut < rest.size() && rest[cut] == ' ' ? 1 : 0));
            if (row + 1 == area.height) {
                if (tui_display_columns(line) >= area.width)
                    line.resize((size_t)tui_column_to_byte_offset(line, area.width));
                line += "…";
            }
        } else {
            rest.clear();
        }
        c->text(area.x, area.y + row, area.width, line.c_str(), style);
    }
}

void draw_mini_state(TuiCanvas* c, int y) {
    const TuiViewModel& vm = c->view();
    const char* label = intent_state_label(vm);
    TuiStyle style = intent_state_style(vm);
    if (!vm.serviceOnline || !vm.service) {
        label = "● DAEMON OFFLINE";
    } else if (vm.service->state.gpuPhase != SERVICE_GPU_PHASE_READY) {
        label = "● GPU NOT READY";
        style = TUI_STYLE_ORANGE;
    } else if (vm.dirty) {
        label = vm.intentReadback.divergedDomains
            ? "● NOT APPLIED • HW OVERRIDDEN" : "● EDITOR NOT APPLIED";
    }
    c->text(2, y, c->layout()->width - 2, label, style);
}

void draw_mini_view(TuiCanvas* c) {
    TuiLayout* out = c->layout();
    const TuiViewModel& vm = c->view();
    const int inner = out->width - 2;
    c->fill(1, 1, out->width, 1, TUI_STYLE_PANEL);
    c->text(2, 1, inner, "Green Curve", TUI_STYLE_TITLE);
    c->text(14, 1, out->width - 14, "full view: 72x24", TUI_STYLE_MUTED, true);
    if (vm.capture.active || vm.transfer.active || vm.startupPicker.open) {
        draw_wrapped(c, {2, 3, inner, out->height - 3},
            "A dialog is open that needs more room. Enlarge the terminal to 72x24, or press Esc to close it.",
            TUI_STYLE_ORANGE);
        return;
    }
    c->text(2, 2, inner, vm.selectedGpu && vm.selectedGpu[0]
        ? vm.selectedGpu : "unselected GPU", TUI_STYLE_TEXT);
    draw_mini_state(c, 3);
    if (vm.showSensors && vm.serviceOnline) (void)draw_sensor_strip(c, {2, 4, inner, 1});

    char profile[32] = {};
    tui_slot_label(profile, sizeof(profile), vm.currentSlot, vm.editorSlot);
    c->button({2, 5, 3, 1}, "<", ACTION_SLOT_STEP_SAVED, 0, -1);
    c->text(6, 5, TUI_SLOT_LABEL_COLUMNS, profile,
            vm.editorSlot != 0 && vm.editorSlot == vm.currentSlot ? TUI_STYLE_GREEN : TUI_STYLE_TEXT);
    c->button({24, 5, 3, 1}, ">", ACTION_SLOT_STEP_SAVED, 0, 1);
    c->text(28, 5, out->width - 28, "keys [ ] 1-5", TUI_STYLE_MUTED);
    c->button({2, 6, 8, 1}, "L LOAD", ACTION_LOAD);
    c->button({11, 6, 9, 1}, "G APPLY", ACTION_APPLY, 0, 0, vm.dirty && vm.draftAttached);
    c->button({21, 6, 11, 1}, "R REFRESH", ACTION_REFRESH);
    c->button({33, 6, 3, 1}, "Q", ACTION_QUIT);

    const TuiRect status{2, 7, inner, out->height - 6};
    if (vm.editing) {
        char editing[96] = {};
        snprintf(editing, sizeof(editing), "Editing a value: %s (Enter commits, Esc cancels)",
                 vm.editText ? vm.editText : "");
        draw_wrapped(c, status, editing, TUI_STYLE_CYAN);
    } else {
        draw_wrapped(c, status, vm.status && vm.status[0] ? vm.status : "Ready",
                     vm.serviceOnline ? TUI_STYLE_MUTED : TUI_STYLE_RED);
    }
}

// Below the mini view nothing can be shown reliably, so nothing can be done
// but leave (tui_event_allowed_when_too_small).
void draw_too_small(TuiCanvas* c, int width, int height) {
    char message[96] = {};
    c->text(1, 1, c->layout()->width, "Green Curve", TUI_STYLE_TITLE);
    snprintf(message, sizeof(message), "Too small: %dx%d, need %dx%d.", width, height,
             TUI_MINI_COLS, TUI_MINI_ROWS);
    c->text(1, 2, c->layout()->width, message, TUI_STYLE_RED);
    c->text(1, 3, c->layout()->width, "Keys are off; Q or Esc leaves.", TUI_STYLE_MUTED);
}
