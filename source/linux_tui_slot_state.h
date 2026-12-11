// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
#include "profile_slot_codec.h"
#include "profile_config_encoding.h"  // profile_config::decode (self-contained)
#include <string>

// Which of the five slots hold a profile (ordinary or imported). An unreadable
// bank reports every slot as saved so nothing is presented as free to replace.
template<class IO> static inline void tui_profile_slots_saved(IO& storage, const char* config, bool saved[6]) {
    for (int slot = 0; slot <= 5; ++slot) saved[slot] = true;
    std::string bytes, text;
    ProfileCodecError error;
    if (!storage.read(config, bytes, profile_slot::MAX_CONFIG_BYTES, true, error) || !profile_config::decode(bytes, text, &error)) return;
    for (int slot = 1; slot <= 5; ++slot) {
        std::string body;
        bool found = false;
        if (!profile_slot::extract(text, slot, body, found, &error)) return;
        saved[slot] = found && !profile_codec::trim(body).empty();
    }
}
// Strict variant for callers that SKIP empty slots (the footer slot arrows):
// every slot starts unsaved and a read/decode/extract failure returns false
// with `error` set, so the caller reports it instead of selecting a slot that
// was only assumed to be saved.
template<class IO> static inline bool tui_profile_slots_read(IO& storage, const char* config, bool saved[6],
                                                             ProfileCodecError& error) {
    for (int slot = 0; slot <= 5; ++slot) saved[slot] = false;
    std::string bytes, text;
    if (!storage.read(config, bytes, profile_slot::MAX_CONFIG_BYTES, true, error) || !profile_config::decode(bytes, text, &error)) return false;
    for (int slot = 1; slot <= 5; ++slot) {
        std::string body;
        bool found = false;
        if (!profile_slot::extract(text, slot, body, found, &error)) {
            for (int s = 1; s <= 5; ++s) saved[s] = false;
            return false;
        }
        saved[slot] = found && !profile_codec::trim(body).empty();
    }
    return true;
}
static inline std::string tui_slot_choice_label(int slot, const bool saved[6]) {
    return "Slot " + std::to_string(slot) + (saved[slot] ? " (replace)" : " (empty)");
}
