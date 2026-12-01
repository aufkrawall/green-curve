// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Quick profile slot switching, assertion codes 14550-14569:
// the shared cycle policy (profile_slot_cycle_policy.h), the TUI load of an
// explicit slot through the unsaved-draft confirmation, and the footer's
// quick-switch controls at every breakpoint.

#include "linux_tui_internal.h"
#include "linux_debug_log.h"
#include "desired_settings_ui_policy.h"
#include "profile_slot_cycle_policy.h"
#include "linux_tui_slot_state.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

namespace profile_slot_switch_fixture {
static void linux_debug_logf(const char*, ...) {}
#include "linux_tui_profile_load.h"

static int cycle_policy() {
    // Wraps at both ends of 1..5; a stale slot is treated as slot 1.
    if (profile_slot_cycle(5, 1, 5) != 1 || profile_slot_cycle(1, -1, 5) != 5 ||
        profile_slot_cycle(3, 1, 5) != 4 || profile_slot_cycle(3, -1, 5) != 2)
        return 14550;
    if (profile_slot_cycle(0, 1, 5) != 2 || profile_slot_cycle(9, -1, 5) != 5 ||
        profile_slot_cycle(2, 1, 0) != 0) return 14551;
    // Saved-only stepping skips empty slots and wraps.
    bool saved[6] = {false, true, false, true, false, false};  // slots 1 and 3
    if (profile_slot_cycle_saved(1, 1, 5, saved) != 3 ||
        profile_slot_cycle_saved(3, 1, 5, saved) != 1 ||
        profile_slot_cycle_saved(1, -1, 5, saved) != 3 ||
        profile_slot_cycle_saved(4, -1, 5, saved) != 3) return 14552;
    // One saved slot: the switch reloads it instead of doing nothing.
    bool one[6] = {false, false, false, false, true, false};
    if (profile_slot_cycle_saved(4, 1, 5, one) != 4 ||
        profile_slot_cycle_saved(2, -1, 5, one) != 4) return 14553;
    // Nothing saved: no target, which callers report instead of loading.
    bool none[6] = {};
    if (profile_slot_cycle_saved(2, 1, 5, none) != 0 ||
        profile_slot_cycle_saved(2, 1, 5, nullptr) != 0) return 14554;
    return 0;
}

static int explicit_slot_load() {
    auto state = std::make_unique<TuiState>(); auto& s = *state;
    s.currentSlot = 2; s.dirty = true;
    s.desired.hasPowerLimit = 1; s.desired.powerLimitPct = 77;
    DesiredSettings source{}; source.hasPowerLimit = 1; source.powerLimitPct = 61;
    int binds = 0, lastRead = 0;
    const auto read = [&](int slot, DesiredSettings& out, char* why, size_t size) {
        lastRead = slot;
        if (slot == 5) { std::snprintf(why, size, "slot five unreadable"); return false; }
        out = source; return true;
    };
    const auto bind = [&](TuiState&) { ++binds; };
    // A dirty draft asks first; the selection does not move before the answer.
    tui_request_profile_load_slot(s, 4, read, bind);
    if (lastRead != 4 || !s.profileLoadPending || s.pendingProfileSlot != 4 ||
        s.currentSlot != 2 || binds) return 14555;
    // Keep draft: the switch is declined, slot and draft stay as they were, so
    // a later Save cannot land in the slot the user only looked at.
    s.profileLoadPresented = true;
    tui_finish_profile_load(s, false, bind);
    if (s.profileLoadPending || s.currentSlot != 2 || s.desired.powerLimitPct != 77 || binds)
        return 14556;
    // Discard and load: the switched slot becomes current with its record.
    tui_request_profile_load_slot(s, 4, read, bind);
    s.profileLoadPresented = true;
    tui_finish_profile_load(s, true, bind);
    if (s.currentSlot != 4 || s.desired.powerLimitPct != 61 || binds != 1) return 14557;
    // A failed read changes nothing but the status line.
    s.dirty = false;
    tui_request_profile_load_slot(s, 5, read, bind);
    if (s.currentSlot != 4 || s.profileLoadPending || binds != 1 ||
        !std::strstr(s.status, "slot five unreadable")) return 14558;
    return 0;
}

// The quick switch SKIPS empty slots, so it must not inherit the capture
// labels' "unreadable bank = every slot saved" default.
struct SlotBankIO {
    bool present = true;
    std::string bytes;
    bool read(const std::string&, std::string& out, size_t maximum, bool missing, ProfileCodecError& error) {
        if (!present) { out.clear(); return missing || profile_codec::fail(&error, 0, "missing fixture file"); }
        out = bytes;
        return out.size() <= maximum || profile_codec::fail(&error, 0, "fixture too large");
    }
};

static int strict_slot_read() {
    SlotBankIO io;
    ProfileCodecError error;
    bool saved[6];
    // Slots 2 and 4 hold a profile; slot 3's section is empty.
    io.bytes = "[profiles]\nselected_slot=2\n[profile2]\ngpu_offset_mhz=90\n"
               "[profile3]\n[profile4]\nmem_offset_mhz=500\n";
    if (!tui_profile_slots_read(io, "config.ini", saved, error) ||
        saved[1] || !saved[2] || saved[3] || !saved[4] || saved[5]) return 14563;
    if (profile_slot_cycle_saved(2, 1, 5, saved) != 4 ||
        profile_slot_cycle_saved(4, 1, 5, saved) != 2) return 14564;
    // No config yet: nothing saved, so the switch reports "save one first".
    io.present = false;
    if (!tui_profile_slots_read(io, "config.ini", saved, error) ||
        profile_slot_cycle_saved(1, 1, 5, saved) != 0) return 14565;
    // An undecodable bank (NUL in the text) is an error with every slot
    // unsaved, never the all-saved guess that sent the switch into empty slots.
    io.present = true;
    io.bytes = std::string("[profile1]\ngpu_offset_mhz=1\n", 28) + std::string(1, '\0');
    error = {};
    if (tui_profile_slots_read(io, "config.ini", saved, error) || !error.message[0]) return 14566;
    for (int slot = 1; slot <= 5; ++slot) if (saved[slot]) return 14567;
    // The capture/import labels keep their conservative default.
    bool labels[6];
    tui_profile_slots_saved(io, "config.ini", labels);
    for (int slot = 1; slot <= 5; ++slot) if (!labels[slot]) return 14568;
    return 0;
}
}  // namespace profile_slot_switch_fixture

namespace {

struct FooterFixture {
    DesiredSettings desired;
    ServiceResponse service;
};

void build_footer_fixture(FooterFixture* f) {
    initialize_desired_settings_defaults(&f->desired);
    std::memset(&f->service, 0, sizeof(f->service));
    ServiceResponse& r = f->service;
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.status = SERVICE_STATUS_OK;
    r.state.gpuPhase = SERVICE_GPU_PHASE_READY;
    r.snapshot.initialized = 1;
    r.snapshot.loaded = 1;
    r.snapshot.adapterCount = 1;
    r.snapshot.adapters[0].valid = 1;
    r.snapshot.numPopulated = 40;
    r.snapshot.health.vfSnapshotFresh = 1;
    r.snapshot.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    for (int i = 0; i < 40; ++i) {
        r.snapshot.curve[i].volt_uV = (650u + (unsigned)i * 12u) * 1000u;
        r.snapshot.curve[i].freq_kHz = (600u + (unsigned)i * 30u) * 1000u;
    }
}

int footer_controls() {
    static FooterFixture fixture;
    build_footer_fixture(&fixture);
    const int sizes[][2] = {
        {72, 24}, {80, 24}, {99, 35}, {100, 24}, {100, 30}, {120, 40},
        {139, 48}, {140, 36}, {160, 48}, {200, 50}, {220, 70}, {320, 90},
    };
    for (const auto& size : sizes) {
        for (int tab = TUI_TAB_VF; tab <= TUI_TAB_ADVANCED; ++tab) {
            TuiViewModel vm = {};
            vm.desired = &fixture.desired;
            vm.service = &fixture.service;
            vm.currentSlot = 3;
            vm.tab = (TuiTab)tab;
            vm.serviceOnline = true;
            vm.draftAttached = true;
            vm.selectedGpu = "0000:01:00.0 NVIDIA GeForce GTX 1060";
            vm.gpuCount = 1;
            vm.status = "test";
            TuiLayout layout;
            build_tui_layout(vm, size[0], size[1], &layout);
            if (!tui_layout_actions_valid(layout)) return 14559;
            const int footerRow = size[1] - 2;  // action row of the footer bar
            int previous = -1, next = -1, slotLabel = -1;
            for (int i = 0; i < (int)layout.actions.size(); ++i) {
                const ClickAction& a = layout.actions[i];
                if (a.y1 != footerRow) continue;
                if (a.type == ACTION_SLOT_QUICK_LOAD && a.value == -1) previous = i;
                if (a.type == ACTION_SLOT_QUICK_LOAD && a.value == 1) next = i;
                if (a.type == ACTION_TAB_SET && a.value == TUI_TAB_PROFILES &&
                    a.y1 == footerRow) slotLabel = i;
            }
            if (previous < 0 || next < 0 || slotLabel < 0) {
                std::fprintf(stderr, "quick switch missing: size=%dx%d tab=%d\n",
                             size[0], size[1], tab);
                return 14560;
            }
            // < SLOT n >, in that order, on the footer row.
            if (!(layout.actions[previous].x2 < layout.actions[slotLabel].x1 &&
                  layout.actions[slotLabel].x2 < layout.actions[next].x1)) return 14561;
            // The label names the current slot.
            const ClickAction& label = layout.actions[slotLabel];
            std::string text;
            for (int x = label.x1; x <= label.x2; ++x)
                text += layout.cells[(size_t)(footerRow - 1) * layout.width + (x - 1)].glyph;
            if (text.find("SLOT 3") == std::string::npos) return 14562;
        }
    }
    return 0;
}

}  // namespace

int run_profile_slot_switch_tests() {
    if (int failure = profile_slot_switch_fixture::cycle_policy()) return failure;
    if (int failure = profile_slot_switch_fixture::explicit_slot_load()) return failure;
    if (int failure = profile_slot_switch_fixture::strict_slot_read()) return failure;
    return footer_controls();
}
