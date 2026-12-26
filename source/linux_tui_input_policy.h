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

// Parse one event out of the raw terminal input stream without ever wedging on
// Alt+key sequences, double-ESC, or malformed/unterminated CSI/SGR payloads.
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
    if (buffer->size() >= 3 && second == '[' && (*buffer)[2] == '<') {
        size_t end = buffer->find_first_of("Mm", 3);
        if (end == std::string::npos) {
            if (buffer->size() > kMaxEscapeSequenceBytes) {
                buffer->erase(0, 1);
                event->type = TUI_INPUT_NONE;
                return true;
            }
            return false;
        }
        std::string sequence = buffer->substr(0, end + 1);
        buffer->erase(0, end + 1);
        if (!tui_parse_sgr_mouse_sequence(sequence, event)) {
            *event = TuiInputEvent{};
            event->type = TUI_INPUT_NONE;
        }
        return true;
    }
    size_t end = 2;
    while (end < buffer->size()) {
        unsigned char value = (unsigned char)(*buffer)[end];
        if (value >= 0x40 && value <= 0x7E) break;
        ++end;
    }
    if (end >= buffer->size()) {
        if (buffer->size() > kMaxEscapeSequenceBytes) {
            buffer->erase(0, 1);
            event->type = TUI_INPUT_NONE;
            return true;
        }
        return false;
    }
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
