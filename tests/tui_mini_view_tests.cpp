// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The TUI below 72x24, assertion codes 14860-14889: the mini view shows every
// control whose key acts there, its dialogs stay answerable, and below 40x8
// nothing but leaving works. Terminal input, 15160-15166: broken sequences are
// never key presses, and the end of input ends the loop.

#include "linux_tui_internal.h"
#include "linux_tui_input_policy.h"
#include "linux_tui_small_terminal.h"
#if !defined(_WIN32)
#include "linux_tui_input_read.h"
#endif

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace {

struct Fixture {
    DesiredSettings desired{};
    ServiceResponse service{};
    TuiViewModel vm{};
    TuiLayout layout{};

    Fixture() {
        service.state.gpuPhase = SERVICE_GPU_PHASE_READY;
        vm.desired = &desired;
        vm.service = &service;
        vm.serviceOnline = vm.draftAttached = true;
        vm.selectedGpu = "0000:01:00.0  NVIDIA GeForce GTX 1060";
        vm.status = "Ready";
        vm.currentSlot = 3;
        vm.editorSlot = 2;
    }
    void build(int width, int height) { build_tui_layout(vm, width, height, &layout); }
    std::string row(int y) const {
        std::string text;
        for (int x = 0; x < layout.width; ++x)
            text += layout.cells[(size_t)(y - 1) * layout.width + x].glyph;
        return text;
    }
    std::string screen() const {
        std::string text;
        for (int y = 1; y <= layout.height; ++y) text += row(y) + "\n";
        return text;
    }
    bool shows(const char* text) const { return screen().find(text) != std::string::npos; }
    int count(ActionType type) const {
        int n = 0;
        for (const ClickAction& action : layout.actions) if (action.type == type) ++n;
        return n;
    }
};

int controls() {
    auto f = std::make_unique<Fixture>();
    const int sizes[][2] = {{40, 8}, {71, 23}, {71, 60}, {300, 8}, {72, 23}, {40, 24}};
    for (const auto& size : sizes) {
        f->build(size[0], size[1]);
        if (f->layout.tooSmall || f->layout.breakpoint != TUI_BREAKPOINT_MINI) return 14860;
        if (!tui_layout_actions_valid(f->layout)) return 14861;
        // Exactly the controls whose keys act here, each clickable once.
        if (f->count(ACTION_SLOT_STEP_SAVED) != 2 || f->count(ACTION_LOAD) != 1 ||
            f->count(ACTION_APPLY) != 1 || f->count(ACTION_REFRESH) != 1 ||
            f->count(ACTION_QUIT) != 1 || f->layout.actions.size() != 6) {
            std::fprintf(stderr, "mini controls at %dx%d: %zu\n%s", size[0], size[1],
                         f->layout.actions.size(), f->screen().c_str());
            return 14862;
        }
        for (const char* text : {"SLOT 3 (editor 2)", "L LOAD", "G APPLY", "R REFRESH",
                                 "keys [ ] 1-5", "0000:01:00.0", "full view: 72x24"})
            if (!f->shows(text)) {
                std::fprintf(stderr, "mini view lacks '%s'\n%s", text, f->screen().c_str());
                return 14863;
            }
    }
    f->build(72, 24);
    if (f->layout.breakpoint != TUI_BREAKPOINT_COMPACT) return 14864;
    return 0;
}

int state_and_status() {
    auto f = std::make_unique<Fixture>();
    f->vm.dirty = true;
    f->build(40, 8);
    if (!f->shows("EDITOR NOT APPLIED")) return 14865;
    f->service.state.gpuPhase = SERVICE_GPU_PHASE_RECOVERING;
    f->build(40, 8);
    if (!f->shows("GPU NOT READY")) return 14866;
    f->vm.serviceOnline = false; f->vm.service = nullptr;
    f->build(40, 8);
    if (!f->shows("DAEMON OFFLINE")) return 14867;
    // A long status wraps at words and says when it was cut.
    f->vm.status = "Loaded slot 3 into the editor, not applied yet; G applies it to the GPU";
    f->build(40, 8);
    if (f->row(7).find("Loaded slot 3 into the editor, not") == std::string::npos ||
        f->row(8).find("applied yet; G applies it to the GPU") == std::string::npos) {
        std::fprintf(stderr, "%s", f->screen().c_str());
        return 14868;
    }
    f->vm.status = "one two three four five six seven eight nine ten eleven twelve thirteen "
                   "fourteen fifteen sixteen seventeen eighteen";
    f->build(40, 8);
    if (f->row(8).find("…") == std::string::npos) return 14869;
    // No space to break at, and multi-byte glyphs at the cut.
    const std::string solid(120, 'x');
    f->vm.status = solid.c_str();
    f->build(40, 8);
    if (f->row(7).find(std::string(38, 'x')) == std::string::npos ||
        f->row(8).find(std::string(37, 'x') + "…") == std::string::npos) return 14870;
    std::string bullets;
    for (int i = 0; i < 60; ++i) bullets += "•";
    f->vm.status = bullets.c_str();
    f->build(41, 8);
    if (tui_display_columns(f->row(7)) != 41 || tui_display_columns(f->row(8)) != 41) return 14871;
    // An open field edit still takes the keys, so it is named.
    f->vm.editing = true; f->vm.editText = "1234";
    f->build(40, 8);
    if (!f->shows("Editing a value: 1234")) return 14872;
    return 0;
}

int dialogs() {
    auto f = std::make_unique<Fixture>();
    f->vm.profileLoadPending = true; f->vm.pendingProfileSlot = 3;
    for (int width : {40, 71}) {
        f->build(width, 8);
        if (!tui_layout_actions_valid(f->layout) || f->layout.actions.size() != 2 ||
            f->layout.actions[0].type != ACTION_PROFILE_LOAD_DISCARD ||
            f->layout.actions[1].type != ACTION_PROFILE_LOAD_KEEP ||
            !f->shows("Load slot 3 and discard unsaved edits?") ||
            !f->shows("Y DISCARD + LOAD") || !f->shows("N KEEP DRAFT")) {
            std::fprintf(stderr, "%s", f->screen().c_str());
            return 14873;
        }
    }
    f->vm.profileLoadPending = false;
    f->vm.saveConfirmPending = true; f->vm.pendingSaveSlot = 3;
    f->build(40, 8);
    if (!tui_layout_actions_valid(f->layout) || f->layout.actions.size() != 2 ||
        f->layout.actions[0].type != ACTION_PROFILE_SAVE_REPLACE ||
        !f->shows("Slot 3 holds another profile; the") || !f->shows("editor holds slot 2.")) {
        std::fprintf(stderr, "%s", f->screen().c_str());
        return 14874;
    }
    // Dialogs this view cannot draw say so and offer no control to hit.
    f->vm.saveConfirmPending = false;
    f->vm.startupPicker.open = true;
    f->build(40, 8);
    if (!f->layout.actions.empty() || f->layout.startupPickerVisible || !f->shows("press Esc")) return 14875;
    return 0;
}

int too_small() {
    auto f = std::make_unique<Fixture>();
    for (const auto size : {TuiRect{0,0,39,8}, TuiRect{0,0,40,7}, TuiRect{0,0,200,7}, TuiRect{0,0,1,1}}) {
        f->build(size.width, size.height);
        if (!f->layout.tooSmall || !f->layout.actions.empty() ||
            f->layout.breakpoint != TUI_BREAKPOINT_TOO_SMALL) return 14876;
    }
    f->build(39, 8);
    if (!f->shows("need 40x8")) return 14877;
    TuiInputEvent event{};
    event.type = TUI_INPUT_CHARACTER;
    for (char key : {'g', 'G', 'l', 'L', 's', 'S', 'r', 'i', '1', '[', ']', 'y', ' '}) {
        event.character = key;
        if (tui_event_allowed_when_too_small(event)) return 14878;
    }
    for (char key : {'q', 'Q'}) {
        event.character = key;
        if (!tui_event_allowed_when_too_small(event)) return 14879;
    }
    event.character = 0;
    for (TuiInputType type : {TUI_INPUT_ENTER, TUI_INPUT_MOUSE, TUI_INPUT_UP, TUI_INPUT_F1}) {
        event.type = type;
        if (tui_event_allowed_when_too_small(event)) return 14880;
    }
    event.type = TUI_INPUT_ESCAPE;
    if (!tui_event_allowed_when_too_small(event)) return 14881;
    // Save needs the values on screen; the full views show them.
    if (!tui_save_hidden_at(TUI_BREAKPOINT_MINI) || tui_save_hidden_at(TUI_BREAKPOINT_COMPACT) ||
        tui_save_hidden_at(TUI_BREAKPOINT_WIDE)) return 14882;
    return 0;
}

// Everything the event loop would hand to the key handler, in order: a letter
// per event type, the character itself for a key press. `chunk` is how many
// bytes each read delivers.
std::string drain_input(const std::string& input, size_t chunk, std::string* pending) {
    std::string buffer, seen;
    for (size_t at = 0; at < input.size(); at += chunk) {
        buffer.append(input, at, chunk);
        TuiInputEvent ev = {};
        while (tui_parse_next_input_event(&buffer, &ev)) {
            if (ev.type == TUI_INPUT_NONE) continue;
            if (ev.type == TUI_INPUT_CHARACTER) seen += ev.character;
            else if (ev.type == TUI_INPUT_MOUSE) seen += "<mouse>";
            else if (ev.type == TUI_INPUT_UP) seen += "<up>";
            else if (ev.type == TUI_INPUT_F1) seen += "<f1>";
            else if (ev.type == TUI_INPUT_ENTER) seen += "<enter>";
            else seen += "<other>";
        }
    }
    *pending = buffer;
    return seen;
}

// 15160-15163: a malformed, truncated or oversized escape sequence yields no
// key press and does not wedge the input that follows it, however the terminal
// splits it across reads. Each row is run to exhaustion, as the event loop does:
// one call that returns "no event" says nothing about the payload left behind.
int malformed_sequences_never_become_keys() {
    const std::string ones(70, '1');
    const std::string esc = "\x1b";
    struct Row { std::string input; const char* seen; };
    const Row rows[] = {
        // The letter ends the truncated report; the next one is a key again.
        {esc + "[<0;12q", ""},
        {esc + "[<0;12qg", "g"},
        {esc + "[<0;12;3" + esc + "[Aq", "<up>q"},
        {esc + "[<0;12\r", "<enter>"},
        {esc + "[<" + ones + "g", ""},
        {esc + "[<" + ones + "gq", "q"},
        {esc + "[<" + ones + ";5;5Mq", "q"},
        // The tail of an oversized report must not pass for a report itself.
        {esc + "[<" + ones + ones + ones + "0;1;1Mq", "q"},
        {esc + "[" + ones, ""},
        {esc + "[" + ones + "gq", "q"},
        // ... nor the final byte of an oversized sequence for an arrow key.
        {esc + "[" + ones + "Aq", "q"},
        {esc + "O" + ones + "Aq", "q"},
        {esc + "[<0;99999999999999999999;1Mq", "q"},
        // X10 mouse report whose raw column byte is a `g`; console F1.
        {esc + "[M gGq", "q"},
        {esc + "[[Aq", "<f1>q"},
        {esc + "[<0;12;7Mq", "<mouse>q"},
        {esc + "[Aq", "<up>q"},
    };
    for (const Row& row : rows) {
        for (size_t chunk : {size_t(1), size_t(2), size_t(3), size_t(7), row.input.size()}) {
            std::string pending;
            const std::string seen = drain_input(row.input, chunk, &pending);
            if (seen != row.seen) {
                std::fprintf(stderr, "tui input chunk=%u: '%s' instead of '%s'\n",
                             (unsigned int)chunk, seen.c_str(), row.seen);
                return 15160;
            }
            if (pending.size() > 64 + chunk) return 15161;
        }
    }
    // An endless payload stays bounded and still ends at its final byte.
    std::string buffer = esc + "[";
    TuiInputEvent ev = {};
    for (int i = 0; i < 1000; ++i) {
        buffer.append(16, '5');
        if (tui_parse_next_input_event(&buffer, &ev)) return 15162;
        if (buffer.size() > 80) return 15162;
    }
    buffer += "gq";
    if (!tui_parse_next_input_event(&buffer, &ev) || ev.type != TUI_INPUT_NONE ||
        !tui_parse_next_input_event(&buffer, &ev) || ev.type != TUI_INPUT_CHARACTER ||
        ev.character != 'q' || !buffer.empty()) return 15163;
    return 0;
}

// 15164-15166: the production read, over a real pipe. Input still queued when
// the terminal goes away is delivered first; the end of input then stops the
// loop instead of leaving select() permanently ready.
int end_of_input_stops_the_loop() {
#if !defined(_WIN32)
    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) return 15164;
    auto state = std::make_unique<TuiState>();
    state->running = true;
    if (write(fds[1], "q", 1) != 1) return 15164;
    close(fds[1]);
    const bool read = tui_read_input_from(fds[0], state.get());
    const bool queued = read && state->running && state->inputBuffer == "q";
    const bool ended = !tui_read_input_from(fds[0], state.get()) && !state->running;
    close(fds[0]);
    if (!queued) return 15164;
    if (!ended) return 15165;
    // A descriptor that can no longer be read stops the loop as well.
    state->running = true;
    if (tui_read_input_from(fds[0], state.get()) || state->running) return 15166;
#endif
    return 0;
}

int input_and_fan_edit_guards() {
    // 14883: Alt+key sequence must NOT wedge input; it is consumed as a no-op
    // and the following keypress parses immediately.
    {
        std::string buf = "\x1bxq";
        TuiInputEvent ev = {};
        if (!tui_parse_next_input_event(&buf, &ev) || ev.type != TUI_INPUT_NONE) return 14883;
        if (!tui_parse_next_input_event(&buf, &ev) ||
            ev.type != TUI_INPUT_CHARACTER || ev.character != 'q' || !buf.empty()) return 14883;
    }
    // 14884: Double-ESC emits Escape without wedging.
    {
        std::string buf = "\x1b\x1b";
        TuiInputEvent ev = {};
        if (!tui_parse_next_input_event(&buf, &ev) || ev.type != TUI_INPUT_ESCAPE ||
            buf.size() != 1 || buf[0] != '\x1b') return 14884;
    }
    // 14885: a corrupt mouse report that is entirely buffered ends at its own M.
    {
        std::string badMouseTerm = "\x1b[<badMq";
        TuiInputEvent ev = {};
        if (!tui_parse_next_input_event(&badMouseTerm, &ev) || ev.type != TUI_INPUT_NONE) return 14885;
        if (!tui_parse_next_input_event(&badMouseTerm, &ev) ||
            ev.type != TUI_INPUT_CHARACTER || ev.character != 'q') return 14885;
    }
    // 14886: Valid arrows, SS3, Shift+Tab, F1, and SGR mouse still parse accurately.
    {
        std::string seq = "\x1b[A\x1bOB\x1b[Z\x1bOP\x1b[<0;12;7M";
        TuiInputEvent ev = {};
        if (!tui_parse_next_input_event(&seq, &ev) || ev.type != TUI_INPUT_UP) return 14886;
        if (!tui_parse_next_input_event(&seq, &ev) || ev.type != TUI_INPUT_DOWN) return 14886;
        if (!tui_parse_next_input_event(&seq, &ev) || ev.type != TUI_INPUT_SHIFT_TAB) return 14886;
        if (!tui_parse_next_input_event(&seq, &ev) || ev.type != TUI_INPUT_F1) return 14886;
        if (!tui_parse_next_input_event(&seq, &ev) || ev.type != TUI_INPUT_MOUSE ||
            ev.mouseButton != 0 || ev.mouseX != 12 || ev.mouseY != 7 || !ev.mousePress ||
            !seq.empty()) return 14886;
    }
    // 14887: Fan curve temperature edit refuses when adjacent enabled points
    // are only 1 C apart (minimum > maximum), and succeeds when space exists.
    {
        FanCurveConfig curve = {};
        curve.points[0] = {1, 50, 40};
        curve.points[1] = {0, 50, 50};
        curve.points[2] = {1, 51, 60};
        int lo = 0, hi = 0;
        if (tui_fan_curve_temperature_bounds(&curve, 1, &lo, &hi) || lo <= hi) return 14887;
        curve.points[2].temperatureC = 52;
        if (!tui_fan_curve_temperature_bounds(&curve, 1, &lo, &hi) || lo != 51 || hi != 51)
            return 14887;
    }
    // 14888: Disabling a fan point is refused once only 2 enabled points remain.
    {
        FanCurveConfig curve = {};
        curve.points[0] = {1, 40, 40};
        curve.points[1] = {1, 70, 70};
        if (tui_fan_curve_can_disable_point(&curve, 0) ||
            tui_fan_curve_can_disable_point(&curve, 1)) return 14888;
        curve.points[2] = {1, 80, 90};
        if (!tui_fan_curve_can_disable_point(&curve, 1)) return 14888;
    }
    return 0;
}

}  // namespace

int run_tui_mini_view_tests() {
    if (int failure = controls()) return failure;
    if (int failure = state_and_status()) return failure;
    if (int failure = dialogs()) return failure;
    if (int failure = too_small()) return failure;
    if (int failure = malformed_sequences_never_become_keys()) return failure;
    if (int failure = end_of_input_stops_the_loop()) return failure;
    return input_and_fan_edit_guards();
}
