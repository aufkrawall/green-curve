// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
#include "linux_tui_internal.h"
#include "linux_tui_profile_load.h"
#include "linux_tui_slot_state.h"
#include "linux_debug_log.h"

// Save writes the editor into the SELECTED slot, and selecting does not load.
// So a Save asks first whenever that slot holds a profile the editor's content
// did not come from.  Saving back to the editor's own slot or into an empty
// one stays a single key.
static inline bool tui_save_replaces_other_slot(bool slotSaved, int slot, int editorSlot) {
    return slotSaved && slot != editorSlot;
}

// `save(slot, record)` writes the record.  The question freezes the record:
// the 1 Hz refresh may replace a clean editor while the dialog is open, and
// what gets saved must be what the user asked to save.
template<class IO, class Save>
static inline void tui_request_profile_save(TuiState& state, IO& storage, Save save) {
    const int slot = state.currentSlot;
    if (slot < 1 || slot > CONFIG_NUM_SLOTS) return;
    bool saved[CONFIG_NUM_SLOTS + 1];
    tui_profile_slots_saved(storage, state.configPath, saved);  // unreadable counts as saved
    const bool ask = tui_save_replaces_other_slot(saved[slot], slot, state.slotRecord.editorSlot);
    linux_debug_logf("profile-save: request slot=%d saved=%d editor=%d ask=%d",
                     slot, saved[slot] ? 1 : 0, state.slotRecord.editorSlot, ask ? 1 : 0);
    if (!ask) { save(slot, state.desired); return; }
    state.pendingSave = state.desired; state.pendingSaveSlot = slot;
    state.saveConfirmPending = true; state.saveConfirmPresented = false;
    state.focusIndex = 1;
    snprintf(state.status, sizeof(state.status),
             "Slot %d already holds a profile: confirm Replace or Keep", slot);
}

template<class Save>
static inline void tui_finish_profile_save(TuiState& state, bool replace, Save save) {
    if (!state.saveConfirmPending || (replace && !state.saveConfirmPresented)) return;
    const int slot = state.pendingSaveSlot;
    const DesiredSettings record = state.pendingSave;
    state.saveConfirmPending = state.saveConfirmPresented = false;
    state.pendingSaveSlot = 0; state.pendingSave = {}; state.focusIndex = -1;
    linux_debug_logf("profile-save: replacement %s slot=%d", replace ? "confirmed" : "declined", slot);
    if (replace) save(slot, record);
    else snprintf(state.status, sizeof(state.status), "Slot %d kept; nothing was saved", slot);
}

template<class Answer>
static inline bool tui_profile_save_event(TuiState& state, const TuiInputEvent& event, ActionType clicked, Answer answer) {
    return tui_confirm_event(state.saveConfirmPending, state.saveConfirmPresented, state.focusIndex, event,
        clicked, ACTION_PROFILE_SAVE_REPLACE, ACTION_PROFILE_SAVE_KEEP, answer);
}
