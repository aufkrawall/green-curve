// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
#include "linux_tui_internal.h"
#include "linux_debug_log.h"
#include <memory>

// Freeze the loaded record before asking. Confirmation never rereads another
// process's newer file generation, writes a slot or invokes the daemon.
// Loading never writes the GPU; every status line says so, because "did that
// apply it?" is a natural question.
template<class Bind>
static inline void tui_install_profile_load(TuiState& state, const DesiredSettings& loaded, int slot, Bind bind) {
    state.desired = loaded; state.currentSlot = slot; state.edit = {}; state.loadedProfile = true;
    fan_recovery_choice_make(&state.fanChoice);
    tui_slot_record_note(&state.slotRecord, slot, state.desired);
    bind(state);
    if (state.draftAttached && !state.dirty)
        snprintf(state.status, sizeof(state.status), "Loaded slot %d; the GPU already runs it", slot);
    else if (state.draftAttached)
        snprintf(state.status, sizeof(state.status),
                 "Loaded slot %d into the editor, not applied yet; G applies it to the GPU", slot);
    else if (state.serviceOnline) {
        const gc_u32 requested = service_desired_mutation_domains(&state.desired);
        const gc_u32 missing = service_snapshot_missing_mutation_domains(&state.desired, &state.service.snapshot);
        snprintf(state.status, sizeof(state.status),
            "Loaded slot %d, not applied: its draft is detached (requested=0x%02x missing=0x%02x); unavailable/mixed Apply remains blocked",
            slot, (unsigned)requested, (unsigned)missing);
    }
    else
        snprintf(state.status, sizeof(state.status), "Loaded slot %d locally, not applied; daemon is offline, so Apply remains detached", slot);
    linux_debug_logf("profile-draft: staged source=load slot=%d attached=%d dirty=%d",
                     slot, state.draftAttached ? 1 : 0, state.dirty ? 1 : 0);
}
// Load `slot` into the editor.  currentSlot changes only when the record is
// actually installed: a failed read or a kept draft leaves the selection where
// it was.
template<class Read, class Bind>
static inline void tui_request_profile_load_slot(TuiState& state, int slot, Read read, Bind bind) {
    auto loaded = std::make_unique<DesiredSettings>(); char error[256]{};
    if (!read(slot, *loaded, error, sizeof(error))) {
        snprintf(state.status, sizeof(state.status), "Profile load failed: %.220s", error);
        linux_debug_logf("profile-draft: load failed slot=%d", slot);
        return;
    }
    // Ask only for edits a load would lose: a slot loaded but not applied is
    // dirty against the GPU and still saved (linux_tui_draft_origin.h).
    const bool unsaved = tui_draft_has_unsaved_edits(state.desired, state.slotRecord,
                                                     state.dirty, state.edit.active);
    linux_debug_logf("profile-draft: load request slot=%d unsaved=%d dirty=%d edit=%d record=%d recordSlot=%d",
                     slot, unsaved ? 1 : 0, state.dirty ? 1 : 0, state.edit.active ? 1 : 0,
                     state.slotRecord.valid ? 1 : 0, state.slotRecord.slot);
    if (unsaved) {
        state.pendingProfile = *loaded; state.pendingProfileSlot = slot;
        state.profileLoadPending = true; state.profileLoadPresented = false; state.focusIndex = 1;
        snprintf(state.status, sizeof(state.status), "Unsaved draft: confirm Discard and load or Keep draft");
        linux_debug_logf("profile-draft: replacement pending slot=%d", slot);
        return;
    }
    tui_install_profile_load(state, *loaded, slot, bind);
}
template<class Read, class Bind>
static inline void tui_request_profile_load(TuiState& state, Read read, Bind bind) {
    tui_request_profile_load_slot(state, state.currentSlot, read, bind);
}
template<class Bind>
static inline void tui_finish_profile_load(TuiState& state, bool discard, Bind bind) {
    if (!state.profileLoadPending || (discard && !state.profileLoadPresented)) return;
    const int slot = state.pendingProfileSlot;
    if (discard) tui_install_profile_load(state, state.pendingProfile, slot, bind);
    else {
        snprintf(state.status, sizeof(state.status), "Kept the unsaved draft");
        linux_debug_logf("profile-draft: replacement cancelled slot=%d", slot);
    }
    state.profileLoadPending = state.profileLoadPresented = false;
    state.pendingProfileSlot = 0; state.pendingProfile = {}; state.focusIndex = -1;
}
// The two-button questions (replace the draft, replace a slot): keys Y/N,
// Enter on the focused button, or a click.  Nothing but a decline counts
// before the dialog was drawn, and any other input is swallowed.
template<class Answer>
static inline bool tui_confirm_event(bool pending, bool presented, int& focusIndex, const TuiInputEvent& event,
                                     ActionType clicked, ActionType accept, ActionType decline, Answer answer) {
    if (!pending) return false;
    const bool key = event.type == TUI_INPUT_CHARACTER;
    if (event.type == TUI_INPUT_ESCAPE || (key && (event.character == 'n' || event.character == 'N')))
        answer(false);
    else if (!presented) return true;
    else if ((key && (event.character == 'y' || event.character == 'Y')) || clicked == accept ||
        (event.type == TUI_INPUT_ENTER && focusIndex == 0)) answer(true);
    else if (clicked == decline || (event.type == TUI_INPUT_ENTER && focusIndex == 1)) answer(false);
    else if (event.type == TUI_INPUT_TAB || event.type == TUI_INPUT_SHIFT_TAB) focusIndex = focusIndex == 0 ? 1 : 0;
    return true;
}
template<class Answer>
static inline bool tui_profile_load_event(TuiState& state, const TuiInputEvent& event, ActionType clicked, Answer answer) {
    return tui_confirm_event(state.profileLoadPending, state.profileLoadPresented, state.focusIndex, event,
        clicked, ACTION_PROFILE_LOAD_DISCARD, ACTION_PROFILE_LOAD_KEEP, answer);
}
