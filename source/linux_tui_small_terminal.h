// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// A key only acts when the screen shows what it would act on.
//
// - Below the mini view (40x8) the TUI draws a resize notice and nothing
//   else, so only leaving works: Esc (which also closes a dialog or an edit)
//   and Q.  Load, Save and Apply used to stay live there, unseen.
// - In the mini view the slot, its state and the status line are visible, so
//   selecting, loading and applying work.  The draft's values are not, so
//   Save is refused with the reason.
#ifndef GREEN_CURVE_LINUX_TUI_SMALL_TERMINAL_H
#define GREEN_CURVE_LINUX_TUI_SMALL_TERMINAL_H

#include "linux_tui_internal.h"

static inline bool tui_event_allowed_when_too_small(const TuiInputEvent& event) {
    return event.type == TUI_INPUT_ESCAPE ||
           (event.type == TUI_INPUT_CHARACTER &&
            (event.character == 'q' || event.character == 'Q'));
}

static inline bool tui_save_hidden_at(TuiBreakpoint breakpoint) {
    return breakpoint == TUI_BREAKPOINT_MINI;
}

#endif  // GREEN_CURVE_LINUX_TUI_SMALL_TERMINAL_H
