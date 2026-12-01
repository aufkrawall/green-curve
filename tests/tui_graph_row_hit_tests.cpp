// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Linux TUI: no click target to the right of a graph glyph on the same row,
// assertion codes 14530-14549.
//
// The graphs draw Braille cells (VF) and box diagonals plus dots (fan). Many
// monospace fonts lack those blocks, and a terminal that draws the fallback
// glyph at its own advance instead of snapping it to the cell grid shifts the
// REST OF THAT ROW on screen, while mouse reports keep naming grid columns.
// Observed on a notebook with the window maximized: the wide breakpoint put
// the VF controls to the right of the graph, a row with a long flat trace drew
// its controls about twenty columns right of where clicks landed, and the
// buttons "could not be clicked". A graph is therefore always the rightmost
// panel on its rows; nothing clickable may follow a graph glyph on a row.

#include "gpu_core.h"
#include "service_protocol.h"
#include "desired_settings_ui_policy.h"
#include "linux_tui_layout.h"

#include <stdio.h>
#include <string.h>

namespace {

// Glyphs the graphs draw that a terminal font commonly lacks: the Braille
// block (U+2800..U+28FF) and the fan trace's diagonals (U+2571, U+2572).
bool graph_glyph(const char* glyph) {
    const unsigned char* g = (const unsigned char*)glyph;
    if (!g || g[0] != 0xE2) return false;
    if ((g[1] & 0xFC) == 0xA0) return true;            // E2 A0..A3 xx: Braille
    return g[1] == 0x95 && (g[2] == 0xB1 || g[2] == 0xB2);  // ╱ ╲
}

const TuiCell& cell_at(const TuiLayout& layout, int x, int y) {
    return layout.cells[(size_t)(y - 1) * layout.width + (x - 1)];
}

// First column on row `y` left of `x` holding a graph glyph, or 0.
int graph_glyph_left_of(const TuiLayout& layout, int x, int y) {
    for (int col = 1; col < x && col <= layout.width; ++col)
        if (graph_glyph(cell_at(layout, col, y).glyph)) return col;
    return 0;
}

int count_graph_glyphs(const TuiLayout& layout) {
    int count = 0;
    for (const TuiCell& cell : layout.cells)
        if (graph_glyph(cell.glyph)) ++count;
    return count;
}

struct Fixture {
    DesiredSettings desired;
    ServiceResponse service;
};

void build_fixture(Fixture* f) {
    initialize_desired_settings_defaults(&f->desired);
    f->desired.hasFan = 1;
    f->desired.fanMode = FAN_MODE_CURVE;
    f->desired.fanAuto = 0;
    f->desired.hasLock = 1;
    f->desired.lockMode = LOCK_MODE_FLATTEN;
    f->desired.lockCi = 60;
    f->desired.lockMHz = 1500;
    ServiceResponse& r = f->service;
    memset(&r, 0, sizeof(r));
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.status = SERVICE_STATUS_OK;
    r.state.gpuGeneration = 1;
    r.state.topologySignature = 1;
    r.state.gpuPhase = SERVICE_GPU_PHASE_READY;
    r.state.activeDesiredValid = 1;
    r.desired = f->desired;
    r.snapshot.initialized = 1;
    r.snapshot.loaded = 1;
    r.snapshot.adapterCount = 1;
    r.snapshot.adapters[0].valid = 1;
    r.snapshot.selectedAdapterIndex = 0;
    r.snapshot.numPopulated = VF_NUM_POINTS;
    r.snapshot.health.vfSnapshotFresh = 1;
    r.snapshot.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    r.snapshot.fanSupported = 1;
    r.snapshot.fanRangeKnown = 1;
    r.snapshot.fanCount = 1;
    r.snapshot.fanMaxPct = 100;
    r.snapshot.gpuTemperatureValid = 1;
    r.snapshot.gpuTemperatureC = 55;
    r.snapshot.xbarSupported = 1;
    r.snapshot.sysClkSupported = 1;
    r.snapshot.videoClkSupported = 1;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        r.snapshot.curve[i].volt_uV = (600u + (unsigned)i * 5u) * 1000u;
        r.snapshot.curve[i].freq_kHz = (400u + (unsigned)i * 16u) * 1000u;
    }
}

TuiViewModel view_for(const Fixture& f, TuiTab tab) {
    TuiViewModel vm = {};
    vm.desired = &f.desired;
    vm.service = &f.service;
    vm.currentSlot = 1;
    vm.tab = tab;
    vm.selectedPoint = 60;
    vm.vfScroll = 50;
    vm.serviceOnline = true;
    vm.draftAttached = true;
    vm.selectedGpu = "0000:01:00.0 NVIDIA GeForce GTX 1060";
    vm.gpuCount = 1;
    vm.status = "test";
    vm.intentReadback = compare_intent_to_readback(&f.service);
    vm.showSensors = true;  // the header sensor strip and its toggle are on
    return vm;
}

}  // namespace

int run_tui_graph_row_hit_tests() {
    static Fixture fixture;
    build_fixture(&fixture);
    const int sizes[][2] = {
        {72, 24}, {99, 35}, {100, 30}, {120, 40}, {139, 48},
        {140, 36}, {160, 48}, {200, 50}, {220, 70}, {320, 90},
    };
    for (const auto& size : sizes) {
        for (int tab = TUI_TAB_VF; tab <= TUI_TAB_ADVANCED; ++tab) {
            TuiViewModel vm = view_for(fixture, (TuiTab)tab);
            TuiLayout layout;
            build_tui_layout(vm, size[0], size[1], &layout);
            if (!tui_layout_actions_valid(layout)) return 14530;
            for (const ClickAction& action : layout.actions) {
                for (int y = action.y1; y <= action.y2; ++y) {
                    int col = graph_glyph_left_of(layout, action.x1, y);
                    if (col == 0) continue;
                    fprintf(stderr,
                        "TUI graph-row hit: size=%dx%d tab=%d action=%d "
                        "rect=(%d,%d)-(%d,%d) graph glyph at column %d\n",
                        size[0], size[1], tab, (int)action.type,
                        action.x1, action.y1, action.x2, action.y2, col);
                    return 14531;
                }
            }
        }
    }

    // Not vacuous: the wide layouts really draw both graphs, and the VF plot
    // sits right of every VF control while staying clickable itself.
    {
        TuiViewModel vm = view_for(fixture, TUI_TAB_VF);
        TuiLayout layout;
        build_tui_layout(vm, 160, 48, &layout);
        if (layout.breakpoint != TUI_BREAKPOINT_WIDE) return 14532;
        if (count_graph_glyphs(layout) < 20) return 14533;
        const TuiRect& plot = layout.graphRect;
        if (plot.width < 40 || plot.height < 4) return 14534;
        bool sawPlotAction = false, sawStep = false;
        for (const ClickAction& action : layout.actions) {
            if (action.type == ACTION_VF_SELECT && action.index < 0)
                sawPlotAction = true;
            if (action.type == ACTION_FIELD_STEP ||
                action.type == ACTION_LOCK_CYCLE) {
                if (action.y1 >= plot.y + plot.height ||
                    action.y2 < plot.y) continue;
                sawStep = true;
                if (action.x2 >= plot.x) return 14535;
            }
        }
        if (!sawPlotAction || !sawStep) return 14536;
    }
    {
        TuiViewModel vm = view_for(fixture, TUI_TAB_FAN);
        TuiLayout layout;
        build_tui_layout(vm, 160, 48, &layout);
        if (count_graph_glyphs(layout) == 0) return 14537;
    }
    // The renderer's breakpoint-change log line names every layout.
    if (strcmp(tui_breakpoint_name(TUI_BREAKPOINT_WIDE), "wide") != 0 ||
        strcmp(tui_breakpoint_name(TUI_BREAKPOINT_MEDIUM), "medium") != 0 ||
        strcmp(tui_breakpoint_name(TUI_BREAKPOINT_COMPACT), "compact") != 0 ||
        strcmp(tui_breakpoint_name(TUI_BREAKPOINT_TOO_SMALL), "too-small") != 0)
        return 14538;
    return 0;
}
