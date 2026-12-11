// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
#include "linux_tui_internal.h"
#include "linux_tui_slot_state.h"
#include "linux_debug_log.h"
#include "profile_slot_cycle_policy.h"

// Selecting a profile slot never touches the editor: Load is its own step
// (key L, the LOAD buttons).  The status line says whether the slot is the one
// in the editor and how to get it there.
static inline void tui_select_profile_slot(TuiState& state, int slot, const char* source) {
    const int editorSlot = state.slotRecord.editorSlot;
    linux_debug_logf("profile-draft: slot selected from=%d to=%d editor=%d source=%s",
                     state.currentSlot, slot, editorSlot, source);
    state.currentSlot = slot;
    snprintf(state.status, sizeof(state.status), slot == editorSlot
        ? "Slot %d selected; it is the one in the editor"
        : "Slot %d selected, not loaded; L loads it into the editor", slot);
}

// Footer arrows and [ ]: the previous/next SAVED slot.
template<class IO>
static inline void tui_step_saved_profile_slot(TuiState& state, int direction, IO& storage) {
    bool saved[CONFIG_NUM_SLOTS + 1] = {};
    ProfileCodecError error;
    if (!tui_profile_slots_read(storage, state.configPath, saved, error)) {
        linux_debug_logf("profile-draft: slot step read failed: %.160s", error.message);
        snprintf(state.status, sizeof(state.status),
                 "Profile slots could not be read: %.200s", error.message);
        return;
    }
    const int target = profile_slot_cycle_saved(state.currentSlot, direction,
                                                CONFIG_NUM_SLOTS, saved);
    if (target == 0) {
        snprintf(state.status, sizeof(state.status),
                 "No saved profile slot to select; save one first");
        return;
    }
    tui_select_profile_slot(state, target, "arrow");
}
