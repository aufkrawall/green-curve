// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Platform-neutral Linux TUI input sequence parsing and fan-curve edit guards,
// shared between the TUI runtime and the cross-platform regression harness.

#ifndef GREEN_CURVE_LINUX_TUI_INPUT_POLICY_H
#define GREEN_CURVE_LINUX_TUI_INPUT_POLICY_H

#include <errno.h>
#include <stdlib.h>
#include <string>

#include "gpu_core.h"
#include "linux_tui_internal.h"

static inline bool tui_parse_sgr_mouse_sequence(const std::string& sequence,
                                                TuiInputEvent* event) {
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
    // F-04-003: refuse coordinates outside a bounded 16-bit terminal grid.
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

// Where the escape sequence at the front of `buffer` stands. `length` is how
// many bytes it covers: the final byte included when COMPLETE, everything
// before the offending byte when ABORTED.
enum TuiEscapeScan {
    TUI_ESCAPE_INCOMPLETE = 0,
    TUI_ESCAPE_COMPLETE,
    TUI_ESCAPE_ABORTED,
};

// `buffer` starts with ESC [ or ESC O. The grammar decides the end, not the
// key table: parameter and intermediate bytes (0x20-0x3F) continue a sequence,
// a byte in 0x40-0x7E ends it, and anything else (ESC, another control byte,
// DEL, 8-bit input) cannot belong to it and starts over as input of its own.
static inline TuiEscapeScan tui_scan_escape_sequence(const std::string& buffer,
                                                     size_t* length) {
    *length = 0;
    const bool csi = buffer[1] == '[';
    // Two forms carry payload after what the grammar calls the final byte. Left
    // unconsumed it would read as key presses: an X10 mouse report (sent by a
    // terminal without SGR mouse support) is ESC [ M plus three raw bytes, and
    // the Linux console sends F1-F5 as ESC [ [ plus one letter.
    if (csi && buffer.size() >= 3 && (buffer[2] == 'M' || buffer[2] == '[')) {
        const size_t whole = buffer[2] == 'M' ? 6 : 4;
        if (buffer.size() < whole) return TUI_ESCAPE_INCOMPLETE;
        *length = whole;
        return TUI_ESCAPE_COMPLETE;
    }
    for (size_t i = 2; i < buffer.size(); ++i) {
        const unsigned char value = (unsigned char)buffer[i];
        if (value >= 0x20 && value <= 0x3F) continue;
        const bool final = value >= 0x40 && value <= 0x7E;
        *length = final ? i + 1 : i;
        return final ? TUI_ESCAPE_COMPLETE : TUI_ESCAPE_ABORTED;
    }
    return TUI_ESCAPE_INCOMPLETE;
}

// Parse one event out of the raw terminal input stream. A malformed or
// oversized escape sequence is discarded as a unit: none of its bytes may reach
// the key handler, where `g` applies settings and a digit switches slots. After
// a truncated sequence the next letter is indistinguishable from its final byte
// and goes with it; the one after that is a key press again.
static inline bool tui_parse_next_input_event(std::string* buffer,
                                              TuiInputEvent* event) {
    static const size_t kMaxEscapeSequenceBytes = 64;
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
    unsigned char second = (unsigned char)(*buffer)[1];
    if (second == 27) {
        // Double-ESC: emit one Escape immediately and keep the second ESC for
        // the next pass (or its 40 ms lone-ESC timeout).
        buffer->erase(0, 1);
        event->type = TUI_INPUT_ESCAPE;
        return true;
    }
    if (second != '[' && second != 'O') {
        // Alt+key or other 2-byte ESC sequence: consume both bytes as a no-op
        // so the buffer never stalls with 2 bytes that bypass the 1-byte ESC timer.
        buffer->erase(0, 2);
        event->type = TUI_INPUT_NONE;
        return true;
    }
    size_t length = 0;
    const TuiEscapeScan scan = tui_scan_escape_sequence(*buffer, &length);
    if (scan == TUI_ESCAPE_INCOMPLETE) {
        // Forget an oversized payload but not that the sequence is still open:
        // what follows belongs to it until its final byte. ESC [ ? is a prefix
        // no key or mouse report below starts with.
        if (buffer->size() > kMaxEscapeSequenceBytes) buffer->assign("\x1b[?");
        return false;
    }
    const std::string sequence = buffer->substr(0, length);
    if (scan == TUI_ESCAPE_ABORTED || length > kMaxEscapeSequenceBytes) {
        buffer->erase(0, length);
        event->type = TUI_INPUT_NONE;
        return true;
    }
    if (sequence.size() >= 3 && second == '[' && sequence[2] == '<') {
        if (!tui_parse_sgr_mouse_sequence(sequence, event)) {
            *event = TuiInputEvent{};
            event->type = TUI_INPUT_NONE;
            // Only M or m ends a mouse report. When the corrupt rest of one is
            // already here, resume after its own end, not inside its payload.
            for (size_t i = length; sequence.back() != 'M' && sequence.back() != 'm' &&
                                    i < buffer->size() && (*buffer)[i] >= 0x20 &&
                                    (*buffer)[i] <= 0x7E; ++i) {
                if ((*buffer)[i] != 'M' && (*buffer)[i] != 'm') continue;
                length = i + 1;
                break;
            }
        }
        buffer->erase(0, length);
        return true;
    }
    buffer->erase(0, length);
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
    else if (sequence == "\x1bOP" || sequence == "\x1b[11~" ||
             sequence == "\x1b[[A") event->type = TUI_INPUT_F1;
    else event->type = TUI_INPUT_NONE;
    return true;
}

// Strict integer temperature bounds for fan curve point `index` given its
// nearest enabled neighbors.  Returns false when `minOut > maxOut` (neighbors
// are only 1 C apart, so no strictly increasing temperature fits between them).
static inline bool tui_fan_curve_temperature_bounds(const FanCurveConfig* curve,
                                                    int index, int* minOut,
                                                    int* maxOut) {
    if (!curve || index < 0 || index >= FAN_CURVE_MAX_POINTS) return false;
    int minimum = 0;
    int maximum = 100;
    for (int i = index - 1; i >= 0; --i) {
        if (curve->points[i].enabled) {
            minimum = curve->points[i].temperatureC + 1;
            break;
        }
    }
    for (int i = index + 1; i < FAN_CURVE_MAX_POINTS; ++i) {
        if (curve->points[i].enabled) {
            maximum = curve->points[i].temperatureC - 1;
            break;
        }
    }
    if (minOut) *minOut = minimum;
    if (maxOut) *maxOut = maximum;
    return minimum <= maximum;
}

// Keep at least 2 enabled points on a fan curve, matching the Windows dialog.
static inline bool tui_fan_curve_can_disable_point(const FanCurveConfig* curve,
                                                   int index) {
    if (!curve || index < 0 || index >= FAN_CURVE_MAX_POINTS) return false;
    if (!curve->points[index].enabled) return true;
    int enabledCount = 0;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        if (curve->points[i].enabled) ++enabledCount;
    }
    return enabledCount > 2;
}

#endif // GREEN_CURVE_LINUX_TUI_INPUT_POLICY_H
