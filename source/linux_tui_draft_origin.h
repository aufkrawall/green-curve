// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Where the TUI editor's content came from, and the two questions that hang
// on it.  Pure and header-only so the regression harness pins both.
//
// 1. "Does the GPU run this loaded slot already?"  The editor's dirty flag
//    compares the draft with the daemon's accepted intent.  For a draft the
//    TUI built from that intent the field compare is exact, but a loaded slot
//    can never compare equal to what applying it left behind: the daemon
//    upgrades a legacy request to an explicit scope and drops
//    reset-before-apply, and the TUI projects the accepted intent onto the
//    domains this GPU can write, stripping the board-default power limit and
//    Auto fan every saved slot carries.  So reloading the slot the GPU was
//    running enabled Apply and said the values differ.  A loaded slot asks the
//    shared intent matcher instead (desired_active_intent_match.h, the
//    predicate behind the Windows tray tick), after stripping only those
//    inert requests from both sides.
//
// 2. "Would replacing the editor lose unsaved edits?"  That is a different
//    question from "does it differ from the GPU": a slot loaded but not
//    applied differs from the GPU and is still saved on disk.  The editor
//    remembers the record it last read from or wrote to a slot; only a draft
//    that differs from that record, or an open field edit, asks before Load.
//    A draft with no slot record (the live state, a capture) keeps the old
//    rule: it is unsaved when it differs from the accepted intent.
#ifndef GREEN_CURVE_LINUX_TUI_DRAFT_ORIGIN_H
#define GREEN_CURVE_LINUX_TUI_DRAFT_ORIGIN_H

#include <stdio.h>

#include "gpu_core.h"
#include "desired_settings_ui_policy.h"
#include "desired_active_intent_match.h"
#include "service_inert_request_domains.h"

// The editor content as last read from or written to `slot`.  `editorSlot` is
// the slot the editor's content descends from (0: none).  It outlives the
// record: Apply replaces the draft with the accepted intent, yet the editor
// still shows that slot's settings.  The footer names it beside the selected
// slot, and Save asks before replacing any other saved slot.
struct TuiSlotRecord {
    DesiredSettings record;
    int slot;
    int editorSlot;
    bool valid;
};

static inline void tui_slot_record_note(TuiSlotRecord* origin, int slot,
                                        const DesiredSettings& record) {
    if (!origin) return;
    origin->record = record;
    origin->slot = slot;
    origin->editorSlot = slot;
    origin->valid = true;
}

// The draft is no longer the stored record, but may still descend from it.
static inline void tui_slot_record_forget(TuiSlotRecord* origin) {
    if (!origin) return;
    origin->valid = false;
    origin->slot = 0;
}

// The editor now holds something no slot provided (Reset, live state).
static inline void tui_slot_record_detach(TuiSlotRecord* origin) {
    if (!origin) return;
    tui_slot_record_forget(origin);
    origin->editorSlot = 0;
}

// Something other than the editor rewrote or cleared `slot` (Clear, a capture
// or an import into it): the remembered record is no longer what the slot
// holds, so the editor's copy may be the only one left.
static inline bool tui_slot_record_slot_rewritten(TuiSlotRecord* origin, int slot) {
    if (!origin) return false;
    if (origin->editorSlot == slot) origin->editorSlot = 0;
    if (!origin->valid || origin->slot != slot) return false;
    tui_slot_record_forget(origin);
    return true;
}

// Unsaved edits that a Load would discard.
static inline bool tui_draft_has_unsaved_edits(const DesiredSettings& desired,
    const TuiSlotRecord& origin, bool dirty, bool editActive) {
    if (editActive) return true;
    if (origin.valid) return !desired_settings_equal(&desired, &origin.record);
    return dirty;
}

// Strip what a record asks of domains this GPU cannot write, but only where
// the request is inert (board-default power, Auto fan without a controllable
// fan; service_inert_request_domains.h) or absent.  A real request in a
// missing domain is kept, so it still reads as a difference the TUI cannot
// apply rather than as a match.  The same canonicalization runs on both sides.
static inline void tui_project_inert_domains(DesiredSettings* desired,
                                             const ServiceSnapshot& snapshot) {
    if (!desired) return;
    const gc_u32 realMissing =
        service_snapshot_missing_mutation_domains(desired, &snapshot);
    service_project_desired_to_available_domains(desired,
        snapshot.health.availableMutationDomains | realMissing);
}

// True when the daemon's durable intent is exactly the loaded slot `slot`.
// Needs an answered intent; never true while the daemon reports none.
static inline bool tui_loaded_slot_matches_active(const DesiredSettings& slot,
    const ServiceResponse& response, char* detail, size_t detailSize) {
    if (!response.state.activeDesiredValid) {
        desired_active_intent_detail(detail, detailSize, "daemon reports no active intent");
        return false;
    }
    DesiredSettings profile = slot;
    DesiredSettings active = response.desired;
    normalize_desired_settings_for_ui(&profile);
    normalize_desired_settings_for_ui(&active);
    tui_project_inert_domains(&profile, response.snapshot);
    tui_project_inert_domains(&active, response.snapshot);
    return desired_active_intent_matches(&profile, &active, detail, detailSize, true);
}

// The dirty verdict: the draft differs from the accepted intent, unless it is
// a loaded slot the daemon already runs.  `slotRuns` and `detail` say why.
static inline bool tui_draft_dirty(const DesiredSettings& desired,
    const DesiredSettings& accepted, bool loadedProfile, bool serviceOnline,
    const ServiceResponse& response, bool* slotRuns, char* detail, size_t detailSize) {
    if (slotRuns) *slotRuns = false;
    if (detail && detailSize) detail[0] = '\0';
    if (desired_settings_equal(&desired, &accepted)) return false;
    if (!loadedProfile || !serviceOnline) return true;
    const bool runs = tui_loaded_slot_matches_active(desired, response, detail, detailSize);
    if (slotRuns) *slotRuns = runs;
    return !runs;
}

#endif  // GREEN_CURVE_LINUX_TUI_DRAFT_ORIGIN_H
