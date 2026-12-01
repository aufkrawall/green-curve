// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Quick profile switching on the Windows profile row: the < and > buttons
// either side of the slot combo load the previous/next SAVED slot in one
// click.  The step is profile_slot_cycle_saved() (profile_slot_cycle_policy.h,
// shared with the Linux TUI footer); the load itself is the Load command,
// unsaved-draft confirmation included, so a declined switch leaves both the
// editor and the selected slot unchanged.

#include "profile_slot_cycle_policy.h"

static void create_profile_quick_switch_buttons(HWND parent, HINSTANCE instance) {
    g_app.hProfilePrevBtn = CreateWindowExA(
        0, "BUTTON", "<", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        0, 0, dp(26), dp(22), parent, (HMENU)(INT_PTR)PROFILE_PREV_ID,
        instance, nullptr);
    g_app.hProfileNextBtn = CreateWindowExA(
        0, "BUTTON", ">", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        0, 0, dp(26), dp(22), parent, (HMENU)(INT_PTR)PROFILE_NEXT_ID,
        instance, nullptr);
}

GC_NOINLINE static void gui_profile_quick_switch_command(int direction) {
    bool saved[CONFIG_NUM_SLOTS + 1] = {};
    for (int slot = 1; slot <= CONFIG_NUM_SLOTS; ++slot)
        saved[slot] = profile_slot_is_saved_cached(slot);
    const int current = selected_profile_slot_from_combo();
    const int target = profile_slot_cycle_saved(current, direction,
                                                CONFIG_NUM_SLOTS, saved);
    debug_log("profile quick switch: from=%d direction=%d target=%d\n",
              current, direction, target);
    if (target == 0) {
        set_profile_status_text("No saved profile slot to switch to. Save a profile first.");
        return;
    }
    gui_profile_load_slot_command(target);
}
