// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "linux_tui_internal.h"
#include "linux_tui_capture_input.h"
#include "linux_tui_transfer.h"
#include "linux_tui_small_terminal.h"
#include "linux_tui_profile_load.h"
#include "linux_tui_profile_save.h"
#include "linux_debug_log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>

namespace {

const char* style_escape(TuiStyle style, bool focus) {
    static const char* normal[TUI_STYLE_COUNT] = {
        "\x1b[0;38;2;189;201;220;48;2;14;18;32m",
        "\x1b[0;38;2;189;201;220;48;2;17;23;41m",
        "\x1b[0;38;2;85;115;155;48;2;14;18;32m",
        "\x1b[1;38;2;231;237;247;48;2;17;23;41m",
        "\x1b[0;38;2;231;237;247;48;2;14;18;32m",
        "\x1b[0;38;2;129;144;170;48;2;14;18;32m",
        "\x1b[0;38;2;70;83;108;48;2;14;18;32m",
        "\x1b[1;38;2;66;211;146;48;2;14;18;32m",
        "\x1b[1;38;2;98;183;255;48;2;14;18;32m",
        "\x1b[1;38;2;242;184;75;48;2;14;18;32m",
        "\x1b[1;38;2;255;111;125;48;2;14;18;32m",
        "\x1b[1;38;2;183;156;255;48;2;14;18;32m",
        "\x1b[0;38;2;189;201;220;48;2;10;15;27m",
        "\x1b[1;38;2;66;211;146;48;2;24;61;52m",
        "\x1b[1;38;2;231;237;247;48;2;8;13;23m",
        "\x1b[1;38;2;98;183;255;48;2;8;25;40m",
        // FIELD_SELECTED: FIELD_ACTIVE inverted -- dark text on the same cyan.
        "\x1b[1;38;2;8;25;40;48;2;98;183;255m",
        "\x1b[0;38;2;189;201;220;48;2;14;21;36m",
        "\x1b[1;38;2;231;237;247;48;2;24;51;74m",
        "\x1b[0;38;2;129;144;170;48;2;16;35;31m",
    };
    static const char* focused[TUI_STYLE_COUNT] = {
        "\x1b[0;7;38;2;231;237;247;48;2;20;62;86m",
        "\x1b[0;7;38;2;231;237;247;48;2;20;62;86m",
        "\x1b[0;7;38;2;231;237;247;48;2;20;62;86m",
        "\x1b[1;7;38;2;255;255;255;48;2;20;62;86m",
        "\x1b[0;7;38;2;255;255;255;48;2;20;62;86m",
        "\x1b[0;7;38;2;231;237;247;48;2;20;62;86m",
        "\x1b[0;7;38;2;189;201;220;48;2;20;62;86m",
        "\x1b[1;7;38;2;66;211;146;48;2;20;62;86m",
        "\x1b[1;7;38;2;98;183;255;48;2;20;62;86m",
        "\x1b[1;7;38;2;242;184;75;48;2;20;62;86m",
        "\x1b[1;7;38;2;255;111;125;48;2;20;62;86m",
        "\x1b[1;7;38;2;183;156;255;48;2;20;62;86m",
        "\x1b[0;7;38;2;255;255;255;48;2;20;62;86m",
        "\x1b[1;7;38;2;66;211;146;48;2;20;62;86m",
        "\x1b[1;7;38;2;255;255;255;48;2;20;62;86m",
        "\x1b[1;7;38;2;98;183;255;48;2;20;62;86m",
        // FIELD_SELECTED under focus: a brighter cyan block, no reverse -- the
        // selection is already an inversion, and reversing it again would make
        // it indistinguishable from an ordinary focused field.
        "\x1b[1;38;2;8;25;40;48;2;134;203;255m",
        "\x1b[0;7;38;2;231;237;247;48;2;20;62;86m",
        "\x1b[1;7;38;2;255;255;255;48;2;20;62;86m",
        "\x1b[0;7;38;2;189;201;220;48;2;20;62;86m",
    };
    int index = (int)style;
    if (index < 0 || index >= TUI_STYLE_COUNT) index = 0;
    return focus ? focused[index] : normal[index];
}

bool cell_has_focus(const TuiState& state, int x, int y) {
    if (state.focusIndex < 0 ||
        state.focusIndex >= (int)state.layout.actions.size()) return false;
    const ClickAction& action = state.layout.actions[state.focusIndex];
    return x >= action.x1 && x <= action.x2 &&
           y >= action.y1 && y <= action.y2;
}

std::string rendered_row(const TuiState& state, int y) {
    std::string row;
    TuiStyle activeStyle = TUI_STYLE_COUNT;
    bool activeFocus = false;
    for (int x = 1; x <= state.layout.width; ++x) {
        const TuiCell& cell = state.layout.cells[
            (size_t)(y - 1) * state.layout.width + (x - 1)];
        TuiStyle style = (TuiStyle)cell.style;
        bool focus = cell_has_focus(state, x, y);
        if (style != activeStyle || focus != activeFocus) {
            row += style_escape(style, focus);
            activeStyle = style;
            activeFocus = focus;
        }
        row += cell.glyph[0] ? cell.glyph : " ";
    }
    row += "\x1b[0m";
    return row;
}

void populate_view_model(const TuiState& state, TuiViewModel* vm,
                         char selectedGpu[192]) {
    *vm = TuiViewModel{};
    vm->desired = &state.desired;
    vm->service = state.serviceOnline ? &state.service : nullptr;
    vm->currentSlot = state.currentSlot;
    vm->editorSlot = state.slotRecord.editorSlot;
    vm->showSensors = state.showSensors;
    vm->tab = state.tab;
    vm->selectedPoint = state.selectedPoint;
    vm->vfScroll = state.vfScroll;
    vm->fanScroll = state.fanScroll;
    vm->focusIndex = state.focusIndex;
    vm->dirty = state.dirty;
    vm->profileLoadPending = state.profileLoadPending; vm->pendingProfileSlot = state.pendingProfileSlot;
    vm->saveConfirmPending = state.saveConfirmPending; vm->pendingSaveSlot = state.pendingSaveSlot;
    vm->capture = state.capture; vm->capture.report = &state.captureLines;
    vm->transfer = state.transfer; vm->transfer.path = tui_transfer_path_display(state.transferPath);
    vm->transfer.report = &state.transferLines;
    vm->serviceOnline = state.serviceOnline;
    vm->draftAttached = state.draftAttached;
    vm->editing = state.edit.active;
    vm->editField = state.edit.field;
    vm->editIndex = state.edit.index;
    vm->editText = state.edit.text;
    vm->editSelectAll = state.edit.selectAll;
    vm->configPath = state.configPath;
    vm->status = state.status;
    vm->gpuCount = state.service.snapshot.adapterCount;
    vm->probeCompleted = state.probe.completed;
    vm->probeSummary = state.probe.summary;
    vm->probeReportPath = state.probe.reportPath;
    // Only an online daemon has a policy; offline the control renders the
    // default rather than a stale value from a previous connection.
    vm->startupPolicyMode = state.serviceOnline
        ? state.service.state.startupPolicyMode
        : (unsigned int)SERVICE_STARTUP_POLICY_RESTORE_LAST;
    vm->startupPolicySlot = state.serviceOnline
        ? state.service.state.startupPolicySlot : 0u;
    vm->startupPicker = state.startupPicker;
    vm->startupSnapshotState = state.serviceOnline
        ? state.startupSnapshotState : STARTUP_SNAPSHOT_STATE_NOT_APPLICABLE;
    if (state.serviceOnline)
        vm->intentReadback = compare_intent_to_readback(&state.service);
    char bdf[32] = {};
    format_linux_gpu_bdf(&state.targetGpu, bdf, sizeof(bdf));
    snprintf(selectedGpu, 192, "%s  %s", bdf,
             state.targetGpu.name[0] ? state.targetGpu.name : "NVIDIA GPU");
    vm->selectedGpu = selectedGpu;
}

bool selected_is_visible(const TuiState& state) {
    if (state.layout.vfVisibleRows <= 0 || !state.serviceOnline) return true;
    int drawn = 0;
    for (int i = state.vfScroll; i < VF_NUM_POINTS &&
            drawn < state.layout.vfVisibleRows; ++i) {
        if (state.service.snapshot.curve[i].freq_kHz == 0) continue;
        if (i == state.selectedPoint) return true;
        ++drawn;
    }
    return false;
}

// Returns false when the reveal could not be performed (offline, no table laid
// out yet); the caller must then not record it as done, or the selection would
// never be brought on screen once the daemon does arrive.
bool reveal_selected_point(TuiState* state) {
    if (state->selectedPoint < 0 || !state->serviceOnline ||
        state->layout.vfVisibleRows <= 0) return false;
    if (selected_is_visible(*state)) return true;
    char selectedGpu[192] = {};
    TuiViewModel vm = {};
    populate_view_model(*state, &vm, selectedGpu);
    state->vfScroll = tui_vf_reveal_first_visible(vm, state->selectedPoint,
                                                  state->layout.vfVisibleRows);
    return true;
}

void focus_linear(TuiState* state, int direction) {
    int count = (int)state->layout.actions.size();
    if (count <= 0) { state->focusIndex = -1; return; }
    if (state->focusIndex < 0) {
        state->focusIndex = direction > 0 ? 0 : count - 1;
        return;
    }
    state->focusIndex = ((state->focusIndex + direction) % count + count) % count;
}

void focus_spatial(TuiState* state, int dx, int dy) {
    int count = (int)state->layout.actions.size();
    if (count <= 0) return;
    if (state->focusIndex < 0 || state->focusIndex >= count) {
        state->focusIndex = 0;
        return;
    }
    const ClickAction& current = state->layout.actions[state->focusIndex];
    int currentX = current.x1 + current.x2;
    int currentY = current.y1 + current.y2;
    int best = -1;
    long bestScore = 0;
    for (int i = 0; i < count; ++i) {
        if (i == state->focusIndex) continue;
        const ClickAction& candidate = state->layout.actions[i];
        int candidateX = candidate.x1 + candidate.x2;
        int candidateY = candidate.y1 + candidate.y2;
        int deltaX = candidateX - currentX;
        int deltaY = candidateY - currentY;
        if ((dx < 0 && deltaX >= 0) || (dx > 0 && deltaX <= 0) ||
            (dy < 0 && deltaY >= 0) || (dy > 0 && deltaY <= 0)) continue;
        long primary = dx ? (deltaX < 0 ? -deltaX : deltaX)
                          : (deltaY < 0 ? -deltaY : deltaY);
        long secondary = dx ? (deltaY < 0 ? -deltaY : deltaY)
                            : (deltaX < 0 ? -deltaX : deltaX);
        long score = primary * 1000L + secondary;
        if (best < 0 || score < bestScore) {
            best = i;
            bestScore = score;
        }
    }
    if (best >= 0) state->focusIndex = best;
}

void activate_focused(TuiState* state) {
    if (state->focusIndex >= 0 &&
        state->focusIndex < (int)state->layout.actions.size())
        tui_apply_action(state, state->layout.actions[state->focusIndex]);
}

void scroll_current_tab(TuiState* state, int direction, bool page) {
    if (state->tab == TUI_TAB_VF) {
        // No list on screen (mini view): there is nothing to clamp against.
        if (state->layout.vfVisibleRows <= 0) return;
        int amount = page ? state->layout.vfVisibleRows : 3;
        if (amount < 1) amount = 1;
        // Stops at both ends: the top is index 0 and the bottom is the last
        // page of populated points, not the raw VF_NUM_POINTS window.
        state->vfScroll = tui_clamp_vf_scroll(*state,
            state->vfScroll + direction * amount);
    } else if (state->tab == TUI_TAB_FAN) {
        // Same rule for the fan list: the last position is the one that still
        // fills the table, so scrolling cannot walk off the end.
        int visible = state->layout.fanVisibleRows > 0
            ? state->layout.fanVisibleRows : FAN_CURVE_MAX_POINTS;
        int maximum = FAN_CURVE_MAX_POINTS - visible;
        if (maximum < 0) maximum = 0;
        state->fanScroll += direction * (page ? 4 : 1);
        if (state->fanScroll < 0) state->fanScroll = 0;
        if (state->fanScroll > maximum) state->fanScroll = maximum;
    }
}

void select_curve_end(TuiState* state, bool end) {
    if (!state->serviceOnline) return;
    if (end) {
        for (int i = VF_NUM_POINTS - 1; i >= 0; --i) {
            if (state->service.snapshot.curve[i].freq_kHz == 0) continue;
            state->selectedPoint = i;
            state->vfScroll = tui_clamp_vf_scroll(*state, i);
            return;
        }
    } else {
        // Home goes to the start of the *listed* curve, not into the flat
        // low-voltage floor the table deliberately leaves out.
        char selectedGpu[192] = {};
        TuiViewModel vm = {};
        populate_view_model(*state, &vm, selectedGpu);
        int first = tui_vf_first_listed_point(vm);
        for (int i = first; i < VF_NUM_POINTS; ++i) {
            if (state->service.snapshot.curve[i].freq_kHz == 0) continue;
            state->selectedPoint = i;
            state->vfScroll = tui_clamp_vf_scroll(*state, i);
            return;
        }
    }
}

int edit_step(TuiField field) {
    switch (field) {
        case TUI_FIELD_GPU_OFFSET: return 15;
        case TUI_FIELD_MEMORY_OFFSET: return 100;
        case TUI_FIELD_FAN_POLL: return 250;
        default: return 1;
    }
}

bool parse_mouse_sequence(const std::string& sequence, TuiInputEvent* event) {
    if (!event || sequence.size() < 6) return false;
    const char* p = sequence.c_str();
    if (p[0] != '\x1b' || p[1] != '[' || p[2] != '<') return false;
    p += 3;
    char* end = nullptr;
    errno = 0;
    long button = strtol(p, &end, 10);
    if (!end || *end != ';' || errno != 0) return false;
    p = end + 1;
    errno = 0;
    long x = strtol(p, &end, 10);
    if (!end || *end != ';' || errno != 0) return false;
    p = end + 1;
    errno = 0;
    long y = strtol(p, &end, 10);
    if (!end || (*end != 'M' && *end != 'm') || errno != 0) return false;
    if (end[1] != '\0') return false;
    // F-04-003: errno catches only values outside long, so on a 64-bit host a
    // terminal reporting a coordinate between INT_MAX and LONG_MAX would be
    // silently truncated into a plausible-looking int. No real terminal does
    // that, but this parses untrusted terminal input, and refusing an
    // unrepresentable sequence is cheaper than reasoning about what the
    // truncated value would hit.
    if (button < 0 || button > 0xFFFF) return false;
    if (x < 0 || x > 0xFFFF) return false;
    if (y < 0 || y > 0xFFFF) return false;
    event->type = TUI_INPUT_MOUSE;
    event->mouseX = (int)x;
    event->mouseY = (int)y;
    event->mouseButton = (int)button;
    event->mousePress = (*end == 'M');
    return true;
}

}  // namespace

int tui_clamp_vf_scroll(const TuiState& state, int candidate) {
    // No VF table in the current layout — another tab is showing, or nothing has
    // been drawn yet. There is no information to clamp against, so leave the
    // offset alone. Treating "no rows" as a maximum of zero rewound the list to
    // the start of the curve every time the 1 Hz refresh ticked while the user
    // was on the Fan or Profiles tab.
    if (state.layout.vfVisibleRows <= 0) return candidate < 0 ? 0 : candidate;
    char selectedGpu[192] = {};
    TuiViewModel vm = {};
    populate_view_model(state, &vm, selectedGpu);
    int minimum = tui_vf_first_listed_point(vm);
    int maximum = tui_vf_max_first_visible(vm, state.layout.vfVisibleRows);
    if (candidate < minimum) return minimum;
    return candidate > maximum ? maximum : candidate;
}

void tui_render(TuiState* state) {
    if (!state) return;
    winsize size = {};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
    int width = size.ws_col ? size.ws_col : 120;
    int height = size.ws_row ? size.ws_row : 40;
    char selectedGpu[192] = {};
    TuiViewModel vm = {};
    populate_view_model(*state, &vm, selectedGpu);
    const bool firstFrame = state->renderedWidth == 0;
    const TuiBreakpoint previousBreakpoint = state->layout.breakpoint;
    build_tui_layout(vm, width, height, &state->layout);
    // Once per breakpoint change, not per resize event: dragging a window edge
    // delivers a stream of SIGWINCHs, but a layout-specific report ("buttons
    // misbehave when maximized") only needs to know which layout was live.
    if (firstFrame || previousBreakpoint != state->layout.breakpoint) {
        linux_debug_logf("tui: layout %dx%d breakpoint=%s->%s actions=%zu",
            width, height,
            firstFrame ? "none" : tui_breakpoint_name(previousBreakpoint),
            tui_breakpoint_name(state->layout.breakpoint),
            state->layout.actions.size());
    }
    // Only when the selection actually moved.  Unconditionally revealing on
    // every frame silently undid every scroll that pushed the selected point
    // off screen, so the wheel walked a few rows down and snapped back.
    if (tui_selection_needs_reveal(state->selectedPoint, state->revealedPoint) &&
        reveal_selected_point(state)) {
        state->revealedPoint = state->selectedPoint;
    }
    if (vm.vfScroll != state->vfScroll) {
        populate_view_model(*state, &vm, selectedGpu);
        build_tui_layout(vm, width, height, &state->layout);
    }
    if (!tui_layout_actions_valid(state->layout)) {
        state->layout.actions.clear();
        state->focusIndex = -1;
        snprintf(state->status, sizeof(state->status),
                 "Internal layout collision detected; controls disabled safely");
    }
    state->profileLoadPresented = state->profileLoadPending && !state->layout.tooSmall && state->layout.actions.size() == 2;
    state->saveConfirmPresented = state->saveConfirmPending && !state->layout.tooSmall && state->layout.actions.size() == 2;
    tui_capture_present_layout(*state);
    tui_transfer_present_layout(*state);
    int actionCount = (int)state->layout.actions.size();
    if (actionCount == 0) state->focusIndex = -1;
    else if (state->focusIndex < 0) state->focusIndex = 0;
    else if (state->focusIndex >= actionCount) state->focusIndex = actionCount - 1;

    bool full = state->forceFullRender || width != state->renderedWidth ||
                height != state->renderedHeight ||
                state->renderedRows.size() != (size_t)height;
    std::vector<std::string> rows;
    rows.reserve((size_t)height);
    for (int y = 1; y <= height; ++y) rows.push_back(rendered_row(*state, y));

    // Nothing to repaint: emit no bytes at all rather than an empty
    // synchronized-update batch.  The live refresh ticks every second and is
    // usually a no-op, so those batches were the bulk of what the terminal saw
    // while idle, and the batch that landed last before exit was one of them.
    bool anyRowChanged = full;
    for (int y = 0; !anyRowChanged && y < height; ++y) {
        if (y >= (int)state->renderedRows.size() ||
            rows[y] != state->renderedRows[y]) anyRowChanged = true;
    }
    if (!anyRowChanged) {
        state->renderedRows.swap(rows);
        state->renderedWidth = width;
        state->renderedHeight = height;
        state->forceFullRender = false;
        return;
    }

    fputs("\x1b[?2026h", stdout);
    if (full) fputs("\x1b[2J\x1b[H", stdout);
    for (int y = 0; y < height; ++y) {
        if (!full && y < (int)state->renderedRows.size() &&
            rows[y] == state->renderedRows[y]) continue;
        printf("\x1b[%d;1H\x1b[2K%s", y + 1, rows[y].c_str());
    }
    fputs("\x1b[0m\x1b[?2026l", stdout);
    fflush(stdout);
    state->renderedRows.swap(rows);
    state->renderedWidth = width;
    state->renderedHeight = height;
    state->forceFullRender = false;
}

bool tui_read_input(TuiState* state) {
    if (!state) return false;
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(STDIN_FILENO, &readSet);
    timeval timeout = {0, 100000};
    int ready = select(STDIN_FILENO + 1, &readSet, nullptr, nullptr, &timeout);
    if (ready <= 0) return false;
    char bytes[256] = {};
    ssize_t count = read(STDIN_FILENO, bytes, sizeof(bytes));
    if (count <= 0) return false;
    state->inputBuffer.append(bytes, (size_t)count);
    return true;
}

bool tui_parse_next_event(std::string* buffer, TuiInputEvent* event) {
    if (!buffer || !event || buffer->empty()) return false;
    *event = TuiInputEvent{};
    unsigned char first = (unsigned char)(*buffer)[0];
    if (first != 27) {
        buffer->erase(0, 1);
        if (first == '\r' || first == '\n') event->type = TUI_INPUT_ENTER;
        else if (first == '\t') event->type = TUI_INPUT_TAB;
        else if (first == 8 || first == 127) event->type = TUI_INPUT_BACKSPACE;
        else if (first == 3) event->type = TUI_INPUT_ESCAPE;
        else { event->type = TUI_INPUT_CHARACTER; event->character = (char)first; }
        return true;
    }
    if (buffer->size() == 1) {
        return false;
    }
    if (buffer->size() >= 3 && (*buffer)[1] == '[' && (*buffer)[2] == '<') {
        size_t end = buffer->find_first_of("Mm", 3);
        if (end == std::string::npos) return false;
        std::string sequence = buffer->substr(0, end + 1);
        buffer->erase(0, end + 1);
        return parse_mouse_sequence(sequence, event);
    }
    size_t end = 2;
    while (end < buffer->size()) {
        unsigned char value = (unsigned char)(*buffer)[end];
        if (value >= 0x40 && value <= 0x7E) break;
        ++end;
    }
    if (end >= buffer->size()) return false;
    std::string sequence = buffer->substr(0, end + 1);
    buffer->erase(0, end + 1);
    if (sequence == "\x1b[A" || sequence == "\x1bOA") event->type = TUI_INPUT_UP;
    else if (sequence == "\x1b[B" || sequence == "\x1bOB") event->type = TUI_INPUT_DOWN;
    else if (sequence == "\x1b[C" || sequence == "\x1bOC") event->type = TUI_INPUT_RIGHT;
    else if (sequence == "\x1b[D" || sequence == "\x1bOD") event->type = TUI_INPUT_LEFT;
    else if (sequence == "\x1b[Z") event->type = TUI_INPUT_SHIFT_TAB;
    else if (sequence == "\x1b[5~") event->type = TUI_INPUT_PAGE_UP;
    else if (sequence == "\x1b[6~") event->type = TUI_INPUT_PAGE_DOWN;
    else if (sequence == "\x1b[5;5~") event->type = TUI_INPUT_CTRL_PAGE_UP;
    else if (sequence == "\x1b[6;5~") event->type = TUI_INPUT_CTRL_PAGE_DOWN;
    else if (sequence == "\x1b[H" || sequence == "\x1b[1~") event->type = TUI_INPUT_HOME;
    else if (sequence == "\x1b[F" || sequence == "\x1b[4~") event->type = TUI_INPUT_END;
    else if (sequence == "\x1bOP" || sequence == "\x1b[11~") event->type = TUI_INPUT_F1;
    else event->type = TUI_INPUT_NONE;
    return true;
}

// Index of the action rectangle under the pointer, or -1.  Shared by the
// editing and non-editing mouse paths so both consult the exact layout that was
// rendered, and in the same order.
static int tui_action_index_at(const TuiState& state, int x, int y) {
    for (int i = 0; i < (int)state.layout.actions.size(); ++i) {
        const ClickAction& action = state.layout.actions[i];
        if (x >= action.x1 && x <= action.x2 &&
            y >= action.y1 && y <= action.y2) return i;
    }
    return -1;
}

void tui_handle_event(TuiState* state, const TuiInputEvent& event) {
    if (!state || event.type == TUI_INPUT_NONE) return;
    if (state->layout.tooSmall && !tui_event_allowed_when_too_small(event)) {
        linux_debug_logf("tui: input type=%d ignored at %dx%d, below the mini view",
                         (int)event.type, state->layout.width, state->layout.height);
        return;
    }
    if (state->startupPicker.open) {
        if (event.type == TUI_INPUT_ESCAPE) {
            tui_apply_action(state, ClickAction{0, 0, 0, 0, ACTION_STARTUP_POLICY_CANCEL, 0, 0, 0});
            return;
        }
        if (!state->layout.startupPickerVisible) return;
        // Use the normal focus and hitbox handling, but keep editor shortcuts
        // and tab switches out of the modal picker.
        switch (event.type) {
            case TUI_INPUT_MOUSE:
            case TUI_INPUT_ENTER:
            case TUI_INPUT_TAB:
            case TUI_INPUT_SHIFT_TAB:
            case TUI_INPUT_UP:
            case TUI_INPUT_DOWN:
            case TUI_INPUT_LEFT:
            case TUI_INPUT_RIGHT: break;
            case TUI_INPUT_CHARACTER:
                if (event.character == ' ') break;
                return;
            default: return;
        }
    } else if (state->layout.startupPickerVisible) {
        return; // The input batch still refers to the dismissed dialog's layout.
    }
    if (tui_transfer_modal_event(*state, event,
        [&](const ClickAction& action) { tui_apply_action(state, action); },
        [&](int direction) { focus_linear(state, direction); },
        [&] { activate_focused(state); },
        [&](int x, int y) { return tui_action_index_at(*state, x, y); })) return;
    // Opening file tools must not commit or reject an unfinished numeric edit.
    if (event.type == TUI_INPUT_MOUSE && event.mousePress && event.mouseButton == 0) {
        const int hit = tui_action_index_at(*state, event.mouseX, event.mouseY);
        if (hit >= 0 && state->layout.actions[hit].type == ACTION_TRANSFER_BEGIN) {
            tui_apply_action(state, state->layout.actions[hit]); return;
        }
    }
    if (tui_capture_modal_event(*state, event,
        [&](const ClickAction& action) { tui_apply_action(state, action); },
        [&](int direction) { focus_linear(state, direction); },
        [&] { activate_focused(state); },
        [&](int x, int y) { return tui_action_index_at(*state, x, y); })) return;
    ActionType clicked = ACTION_NONE;
    if ((state->profileLoadPending || state->saveConfirmPending) && event.type == TUI_INPUT_MOUSE && event.mousePress && event.mouseButton == 0) {
        const int hit = tui_action_index_at(*state, event.mouseX, event.mouseY);
        if (hit >= 0) clicked = state->layout.actions[hit].type;
    }
    if (tui_profile_load_event(*state, event, clicked,
        [&](bool discard) { tui_answer_profile_load(state, discard); })) return;
    if (tui_profile_save_event(*state, event, clicked,
        [&](bool replace) { tui_answer_profile_save(state, replace); })) return;
    if (state->edit.active) {
        if (event.type == TUI_INPUT_ESCAPE) tui_cancel_edit(state);
        else if (event.type == TUI_INPUT_ENTER) tui_commit_edit(state);
        else if (event.type == TUI_INPUT_BACKSPACE) {
            tui_edit_backspace(state->edit.text, &state->edit.selectAll);
        } else if (event.type == TUI_INPUT_UP || event.type == TUI_INPUT_DOWN) {
            TuiField field = state->edit.field;
            int index = state->edit.index;
            int delta = edit_step(field) *
                        (event.type == TUI_INPUT_UP ? 1 : -1);
            tui_commit_edit(state);
            if (!state->edit.active) {
                ClickAction step = {0,0,0,0,ACTION_FIELD_STEP,
                    (int)field, delta, index};
                tui_apply_action(state, step);
            }
        } else if (event.type == TUI_INPUT_TAB ||
                   event.type == TUI_INPUT_SHIFT_TAB) {
            tui_commit_edit(state);
            if (!state->edit.active)
                focus_linear(state, event.type == TUI_INPUT_TAB ? 1 : -1);
        } else if (event.type == TUI_INPUT_CHARACTER) {
            tui_handle_character(state, event.character);
        } else if (event.type == TUI_INPUT_MOUSE && event.mousePress &&
                   (event.mouseButton & 64) == 0) {
            int hit = tui_action_index_at(*state, event.mouseX, event.mouseY);
            if (hit >= 0) {
                const ClickAction& action = state->layout.actions[hit];
                if (action.type == ACTION_FIELD_EDIT &&
                    tui_edit_click_targets_active_field(state->edit.active,
                        (int)state->edit.field, state->edit.index,
                        action.index, action.value)) {
                    // Clicking again into the field that is already open means
                    // "let me amend this number", so the pre-selection is
                    // dropped and the buffer kept.  Deliberately not a
                    // commit-and-reopen: that would push the value through the
                    // field's clamping and discard a partially typed number.
                    state->focusIndex = hit;
                    state->edit.selectAll = false;
                    return;
                }
            }
            tui_commit_edit(state);
            if (state->edit.active) return;
            tui_handle_event(state, event);
        }
        return;
    }

    if (event.type == TUI_INPUT_MOUSE) {
        if (!event.mousePress) return;
        if (event.mouseButton & 64) {
            scroll_current_tab(state, (event.mouseButton & 1) ? 1 : -1, false);
            return;
        }
        if ((event.mouseButton & 3) != 0) return;
        int hit = tui_action_index_at(*state, event.mouseX, event.mouseY);
        if (hit < 0) return;
        const ClickAction& action = state->layout.actions[hit];
        state->focusIndex = hit;
        if (action.type == ACTION_VF_SELECT && action.index < 0) {
            TuiViewModel vm = {};
            char selectedGpu[192] = {};
            populate_view_model(*state, &vm, selectedGpu);
            int point = tui_nearest_graph_point(vm,
                state->layout.graphRect, event.mouseX);
            if (point >= 0) state->selectedPoint = point;
        } else {
            tui_apply_action(state, action);
        }
        return;
    }

    switch (event.type) {
        case TUI_INPUT_ESCAPE: state->running = false; break;
        case TUI_INPUT_ENTER: activate_focused(state); break;
        case TUI_INPUT_CHARACTER:
            if (event.character == ' ') activate_focused(state);
            else tui_handle_character(state, event.character);
            break;
        case TUI_INPUT_TAB: focus_linear(state, 1); break;
        case TUI_INPUT_SHIFT_TAB: focus_linear(state, -1); break;
        case TUI_INPUT_UP: focus_spatial(state, 0, -1); break;
        case TUI_INPUT_DOWN: focus_spatial(state, 0, 1); break;
        case TUI_INPUT_LEFT: focus_spatial(state, -1, 0); break;
        case TUI_INPUT_RIGHT: focus_spatial(state, 1, 0); break;
        case TUI_INPUT_PAGE_UP: scroll_current_tab(state, -1, true); break;
        case TUI_INPUT_PAGE_DOWN: scroll_current_tab(state, 1, true); break;
        case TUI_INPUT_CTRL_PAGE_UP:
            state->tab = (TuiTab)((state->tab + TUI_TAB_COUNT - 1) %
                                  TUI_TAB_COUNT);
            state->focusIndex = -1; break;
        case TUI_INPUT_CTRL_PAGE_DOWN:
            state->tab = (TuiTab)((state->tab + 1) % TUI_TAB_COUNT);
            state->focusIndex = -1; break;
        case TUI_INPUT_HOME: select_curve_end(state, false); break;
        case TUI_INPUT_END: select_curve_end(state, true); break;
        case TUI_INPUT_F1:
            state->tab = TUI_TAB_PROFILES;
            snprintf(state->status, sizeof(state->status), "%s", TUI_KEY_HELP);
            break;
        default: break;
    }
}
