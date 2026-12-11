// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Saving in the Linux TUI (linux_tui_profile_save.h), assertion codes
// 14840-14853: selecting a slot does not load it, so a Save asks before it
// replaces a slot the editor's content did not come from, and saves exactly
// the draft it asked about.

#include "linux_tui_internal.h"
#include "linux_debug_log.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace tui_profile_save_fixture {
static void linux_debug_logf(const char*, ...) {}
#include "linux_tui_profile_load.h"
#include "linux_tui_profile_save.h"

struct BankIO {
    std::string bytes = "[profile2]\ngpu_offset_mhz=90\n[profile4]\nmem_offset_mhz=500\n";
    bool readable = true;
    bool read(const std::string&, std::string& out, size_t, bool, ProfileCodecError& error) {
        if (!readable) return profile_codec::fail(&error, 0, "fixture unreadable");
        out = bytes;
        return true;
    }
};

static int decision() {
    if (tui_save_replaces_other_slot(false, 3, 2) ||   // empty slot
        tui_save_replaces_other_slot(true, 2, 2) ||    // the editor's own slot
        !tui_save_replaces_other_slot(true, 4, 2) ||   // someone else's slot
        !tui_save_replaces_other_slot(true, 4, 0)) return 14840;  // live state
    return 0;
}

static int flow() {
    auto state = std::make_unique<TuiState>(); auto& s = *state;
    BankIO io;
    int saves = 0, savedSlot = 0, savedPower = 0;
    const auto save = [&](int slot, const DesiredSettings& record) {
        ++saves; savedSlot = slot; savedPower = record.powerLimitPct;
        tui_slot_record_note(&s.slotRecord, slot, record);
    };
    const auto answer = [&](bool replace) { tui_finish_profile_save(s, replace, save); };
    s.desired.hasPowerLimit = 1; s.desired.powerLimitPct = 77;
    tui_slot_record_note(&s.slotRecord, 2, s.desired);
    // The editor's own slot: no question, also after an Apply dropped the record.
    s.currentSlot = 2;
    tui_request_profile_save(s, io, save);
    if (saves != 1 || savedSlot != 2 || s.saveConfirmPending) return 14841;
    tui_slot_record_forget(&s.slotRecord);
    tui_request_profile_save(s, io, save);
    if (saves != 2 || s.saveConfirmPending) return 14842;
    // An empty slot: no question.
    s.currentSlot = 3;
    tui_request_profile_save(s, io, save);
    if (saves != 3 || savedSlot != 3 || s.saveConfirmPending) return 14843;
    // Another saved slot, only selected: ask, with Keep focused.
    s.currentSlot = 4;
    tui_request_profile_save(s, io, save);
    if (saves != 3 || !s.saveConfirmPending || s.pendingSaveSlot != 4 || s.focusIndex != 1) return 14844;
    // Nothing but a decline counts before the dialog was drawn.
    TuiInputEvent key{}; key.type = TUI_INPUT_CHARACTER; key.character = 'y';
    if (!tui_profile_save_event(s, key, ACTION_NONE, answer) || saves != 3 || !s.saveConfirmPending) return 14845;
    s.saveConfirmPresented = true;
    key.type = TUI_INPUT_ENTER;  // default focus: Keep
    if (!tui_profile_save_event(s, key, ACTION_NONE, answer) || s.saveConfirmPending || saves != 3 ||
        !std::strstr(s.status, "Slot 4 kept")) return 14846;
    // Confirmed: the record and slot from the question, whatever the refresh
    // or a selection did meanwhile.
    tui_request_profile_save(s, io, save);
    s.saveConfirmPresented = true;
    s.desired.powerLimitPct = 50; s.currentSlot = 1;
    key.type = TUI_INPUT_CHARACTER; key.character = 's';  // swallowed
    if (!tui_profile_save_event(s, key, ACTION_NONE, answer) || saves != 3) return 14847;
    key.type = TUI_INPUT_MOUSE;
    if (!tui_profile_save_event(s, key, ACTION_PROFILE_SAVE_REPLACE, answer) || saves != 4 ||
        savedSlot != 4 || savedPower != 77 || s.slotRecord.editorSlot != 4) return 14848;
    if (tui_profile_save_event(s, key, ACTION_PROFILE_SAVE_REPLACE, answer) || saves != 4) return 14849;
    // An unreadable bank may hold a profile anywhere: ask.
    io.readable = false; s.currentSlot = 5;
    tui_request_profile_save(s, io, save);
    if (saves != 4 || !s.saveConfirmPending) return 14850;
    key.type = TUI_INPUT_ESCAPE;
    if (!tui_profile_save_event(s, key, ACTION_NONE, answer) || s.saveConfirmPending || saves != 4) return 14851;
    return 0;
}

static int dialog() {
    DesiredSettings desired{};
    for (const auto size : {TuiRect{0,0,72,24}, TuiRect{0,0,100,32}, TuiRect{0,0,160,48}}) {
        TuiViewModel vm{}; vm.desired = &desired; vm.currentSlot = 4; vm.editorSlot = 2;
        vm.saveConfirmPending = true; vm.pendingSaveSlot = 4;
        TuiLayout layout{}; build_tui_layout(vm, size.width, size.height, &layout);
        if (!tui_layout_actions_valid(layout) || layout.actions.size() != 2 ||
            layout.actions[0].type != ACTION_PROFILE_SAVE_REPLACE ||
            layout.actions[1].type != ACTION_PROFILE_SAVE_KEEP) return 14852;
        std::string cells;
        for (const auto& cell : layout.cells) cells += cell.glyph;
        if (cells.find("Slot 4 holds another profile; the editor holds slot 2.") == std::string::npos ||
            cells.find("Replace slot") == std::string::npos || cells.find("Keep slot") == std::string::npos)
            return 14853;
    }
    return 0;
}
}  // namespace tui_profile_save_fixture

int run_tui_profile_save_tests() {
    if (int failure = tui_profile_save_fixture::decision()) return failure;
    if (int failure = tui_profile_save_fixture::flow()) return failure;
    return tui_profile_save_fixture::dialog();
}
