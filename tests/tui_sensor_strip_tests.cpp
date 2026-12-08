// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Live sensor strip, assertion codes 14600-14629: the shared formatter
// (live_sensor_strip.h) at every column budget, and the Linux TUI header row
// that shows it on every tab at every breakpoint.

#include "gpu_core.h"
#include "service_protocol.h"
#include "desired_settings_ui_policy.h"
#include "live_sensor_strip.h"
#include "linux_tui_layout.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

struct StripFixture {
    DesiredSettings desired;
    ServiceResponse service;
};

// A Pascal notebook under a FLATTEN undervolt: 1200 MHz knee at 890 mV,
// no power limit surface, one fan with a tach.
void build_strip_fixture(StripFixture* f) {
    initialize_desired_settings_defaults(&f->desired);
    std::memset(&f->service, 0, sizeof(f->service));
    ServiceResponse& r = f->service;
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.status = SERVICE_STATUS_OK;
    r.state.gpuPhase = SERVICE_GPU_PHASE_READY;
    ServiceSnapshot& s = r.snapshot;
    s.initialized = 1;
    s.loaded = 1;
    s.adapterCount = 1;
    s.adapters[0].valid = 1;
    s.numPopulated = 40;
    s.health.vfSnapshotFresh = 1;
    s.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    s.gpuTemperatureValid = 1;
    s.gpuTemperatureC = 62;
    s.fanSupported = 1;
    s.fanRangeKnown = 1;
    s.fanCount = 1;
    s.fanMaxPct = 100;
    s.fanPercent[0] = 45;
    s.fanRpm[0] = 1800;
    for (int i = 0; i < 40; ++i) {
        s.curve[i].volt_uV = (650u + (unsigned)i * 12u) * 1000u;
        s.curve[i].freq_kHz = (600u + (unsigned)(i < 20 ? i : 20) * 30u) * 1000u;
    }
    ServiceLiveSensors& live = s.liveSensors;
    service_live_sensors_set(&live, SERVICE_SENSOR_GRAPHICS_CLOCK, &live.graphicsClockMHz, 1200);
    service_live_sensors_set(&live, SERVICE_SENSOR_MEMORY_CLOCK, &live.memoryClockMHz, 4006);
    service_live_sensors_set(&live, SERVICE_SENSOR_POWER_DRAW, &live.powerDrawmW, 54321);
    service_live_sensors_set(&live, SERVICE_SENSOR_GPU_UTIL, &live.gpuUtilPct, 97);
    live.fanPercentValidMask = 1;
    live.fanRpmValidMask = 1;
}

bool segments_concatenate(const LiveSensorStrip& strip) {
    // Each segment starts where the previous one plus its separator ended.
    int column = 0;
    for (int i = 0; i < strip.segmentCount; ++i) {
        if (strip.segments[i].startColumn < column) return false;
        column = strip.segments[i].startColumn + strip.segments[i].columns;
    }
    return column == strip.columns;
}

int formatter(const StripFixture& f) {
    const LiveSensorReadout r = live_sensor_readout(&f.service.snapshot);
    if (!r.online || r.volt.result != VF_VOLTAGE_ESTIMATE_OK || r.volt.pointIndex != 20 ||
        r.volt.voltageMv != 890) return 14600;
    LiveSensorStrip strip;
    if (!live_sensor_strip_format(r, 200, &strip) || strip.compact ||
        strip.segmentCount != LIVE_SENSOR_SEG_COUNT) return 14601;
    const std::string full(strip.text);
    // The voltage is always labelled as an estimate with its VF point.
    if (full.find("GPU 1200 MHz") == std::string::npos ||
        full.find("~890 mV est. (pt 20)") == std::string::npos ||
        full.find("62\xC2\xB0" "C") == std::string::npos ||
        full.find("54 W") == std::string::npos ||   // no power limit: draw alone
        full.find(" / ") != std::string::npos ||
        full.find("FAN 45% 1800 rpm") == std::string::npos ||
        full.find("MEM 4006 MHz") == std::string::npos ||
        full.find("LOAD 97%") == std::string::npos) {
        std::fprintf(stderr, "sensor strip: %s\n", strip.text);
        return 14602;
    }
    // Every budget: never wider than allowed, segments whole and in order,
    // the clock and the estimate survive longest, and the estimate label is
    // never cut off.
    for (int width = 1; width <= 200; ++width) {
        if (!live_sensor_strip_format(r, width, &strip)) {
            if (width >= 7) return 14603;  // "1200MHz" always fits from 7
            continue;
        }
        if (strip.columns > width || live_sensor_display_columns(strip.text) != strip.columns ||
            !segments_concatenate(strip)) return 14604;
        if (strip.segments[0].kind != LIVE_SENSOR_SEG_GPU_CLOCK) return 14605;
        const std::string text(strip.text);
        if (strip.segmentCount >= 2 && (strip.segments[1].kind != LIVE_SENSOR_SEG_VOLTAGE ||
            text.find("est") == std::string::npos)) return 14606;
        if (text.find("mV") != std::string::npos && text.find("est") == std::string::npos)
            return 14607;
    }
    // The column counter behind those budgets: one column per UTF-8 leading
    // byte, none for a continuation byte, and (a null or empty string) zero.
    if (live_sensor_display_columns("") != 0 || live_sensor_display_columns(" ") != 1 ||
        live_sensor_display_columns("  ") != 2 ||
        live_sensor_display_columns("GPU 1200 MHz") != 12 ||
        live_sensor_display_columns("62\xC2\xB0" "C") != 4 ||        // degree sign: 2 bytes
        live_sensor_display_columns("\xF0\x9F\x8E\xAE") != 1 ||      // 4-byte sequence
        live_sensor_display_columns(nullptr) != 0) return 14626;
    // The TUI's minimum strip (72 columns wide: 34 usable) keeps clock,
    // estimate, temperature and power.
    if (!live_sensor_strip_format(r, 34, &strip) || strip.segmentCount < 4 ||
        std::string(strip.text).find("~890mV est p20") == std::string::npos) {
        std::fprintf(stderr, "sensor strip @34: %s\n", strip.text);
        return 14608;
    }
    // Unread values are "--", never a fabricated 0.
    StripFixture unread = f;
    unread.service.snapshot.liveSensors = ServiceLiveSensors{};
    unread.service.snapshot.gpuTemperatureValid = 0;
    unread.service.snapshot.gpuTemperatureC = 0;
    const LiveSensorReadout u = live_sensor_readout(&unread.service.snapshot);
    if (!live_sensor_strip_format(u, 200, &strip)) return 14609;
    const std::string none(strip.text);
    if (none.find("GPU --") == std::string::npos || none.find("V est. --") == std::string::npos ||
        none.find("--\xC2\xB0" "C") == std::string::npos || none.find("PWR --") == std::string::npos ||
        none.find("FAN --") == std::string::npos || none.find(" 0 ") != std::string::npos ||
        none.find("0 MHz") != std::string::npos) {
        std::fprintf(stderr, "unread strip: %s\n", strip.text);
        return 14610;
    }
    for (int i = 0; i < strip.segmentCount; ++i)
        if (strip.segments[i].available) return 14611;
    // Fanless board and a board with a power limit.
    StripFixture fanless = f;
    fanless.service.snapshot.fanCount = 0;
    fanless.service.snapshot.fanSupported = 0;
    fanless.service.snapshot.health.availableMutationDomains &= ~SERVICE_MUTATION_DOMAIN_FAN;
    {   // The capability probe found no fan surface (the published evidence).
        GpuCapabilityProbe probe = {};
        gpu_capability_set(&probe, SERVICE_MUTATION_DOMAIN_FAN, GPU_DOMAIN_CAP_ABSENT);
        fanless.service.snapshot.health.capabilityDomainsPacked = gpu_capability_pack_domains(&probe);
    }
    // Fan count 0 alone (an unprobed board) is not proof of no fan control.
    {
        StripFixture unprobed = fanless;
        unprobed.service.snapshot.health.capabilityDomainsPacked = 0;
        if (live_sensor_readout(&unprobed.service.snapshot).fan == LIVE_SENSOR_FAN_NONE)
            return 14624;
    }
    fanless.service.snapshot.powerLimitCurrentmW = 80000;
    if (!live_sensor_strip_format(live_sensor_readout(&fanless.service.snapshot), 200, &strip))
        return 14612;
    const std::string fl(strip.text);
    if (fl.find("no fan control") == std::string::npos || fl.find("54 / 80 W") == std::string::npos)
        return 14613;
    // A clock the curve cannot explain is named, not guessed.
    StripFixture above = f;
    above.service.snapshot.liveSensors.graphicsClockMHz = 1500;
    if (!live_sensor_strip_format(live_sensor_readout(&above.service.snapshot), 200, &strip) ||
        std::string(strip.text).find("V est. above curve") == std::string::npos) return 14614;
    // Offline: nothing to show.
    if (live_sensor_strip_format(live_sensor_readout(nullptr), 200, &strip)) return 14615;
    return 0;
}

std::string row_text(const TuiLayout& layout, int y) {
    std::string text;
    for (int x = 1; x <= layout.width; ++x)
        text += layout.cells[(size_t)(y - 1) * layout.width + (x - 1)].glyph;
    return text;
}

int tui_header(const StripFixture& f) {
    const int sizes[][2] = {
        {72, 24}, {80, 24}, {99, 35}, {100, 24}, {100, 30}, {120, 40},
        {139, 48}, {140, 36}, {160, 48}, {200, 50}, {220, 70}, {320, 90},
    };
    for (const auto& size : sizes) {
        for (int tab = TUI_TAB_VF; tab <= TUI_TAB_ADVANCED; ++tab) {
            for (int shown = 0; shown <= 1; ++shown) {
                TuiViewModel vm = {};
                vm.desired = &f.desired;
                vm.service = &f.service;
                vm.currentSlot = 1;
                vm.tab = (TuiTab)tab;
                vm.serviceOnline = true;
                vm.draftAttached = true;
                vm.selectedGpu = "0000:01:00.0 NVIDIA GeForce GTX 1060 Mobile";
                vm.gpuCount = 1;
                vm.status = "test";
                vm.showSensors = shown != 0;
                TuiLayout layout;
                build_tui_layout(vm, size[0], size[1], &layout);
                if (!tui_layout_actions_valid(layout)) return 14616;
                const std::string header = row_text(layout, 2);
                const bool hasEstimate = header.find("~890") != std::string::npos &&
                                         header.find("est") != std::string::npos;
                if (shown && !hasEstimate) {
                    std::fprintf(stderr, "sensor strip missing at %dx%d tab %d: %s\n",
                                 size[0], size[1], tab, header.c_str());
                    return 14617;
                }
                if (!shown && (hasEstimate || header.find("VF pts") == std::string::npos))
                    return 14618;
                if (shown && header.find("1200") == std::string::npos) return 14619;
                // The toggle covers row 2 right of the selector (the last column is the
                // header margin) and nothing else.
                int toggles = 0;
                for (const ClickAction& a : layout.actions) {
                    if (a.type != ACTION_SENSOR_TOGGLE) continue;
                    ++toggles;
                    if (a.y1 != 2 || a.y2 != 2 || a.x2 != size[0] - 1) return 14620;
                }
                if (toggles != 1) return 14621;
                // The strip's last column stays blank (no glyph at the edge).
                const TuiCell& edge = layout.cells[(size_t)1 * layout.width + (layout.width - 1)];
                if (shown && std::strcmp(edge.glyph, " ") != 0) return 14622;
            }
        }
    }
    // Offline with the strip enabled: the metadata line, never stale numbers.
    TuiViewModel vm = {};
    vm.desired = &f.desired;
    vm.service = nullptr;
    vm.serviceOnline = false;
    vm.showSensors = true;
    vm.gpuCount = 1;
    vm.status = "offline";
    TuiLayout layout;
    build_tui_layout(vm, 100, 30, &layout);
    if (row_text(layout, 2).find("GPU(s) known") == std::string::npos ||
        row_text(layout, 2).find("est") != std::string::npos) return 14623;
    // Offline, clicking the row would flip and save the preference with
    // nothing on screen changing, so no toggle target is registered.
    for (const ClickAction& a : layout.actions)
        if (a.type == ACTION_SENSOR_TOGGLE) return 14625;
    // Direct field view matches the ServiceSnapshot view (zero-alloc GUI path).
    LiveSensorReadoutInput direct = {};
    direct.initialized = true;
    direct.liveSensors = f.service.snapshot.liveSensors;
    direct.gpuTemperatureValid = f.service.snapshot.gpuTemperatureValid != 0;
    direct.gpuTemperatureC = f.service.snapshot.gpuTemperatureC;
    direct.fanCount = f.service.snapshot.fanCount;
    direct.fanControlKnownAbsent = service_snapshot_fan_control_known_absent(&f.service.snapshot);
    direct.fan0Percent = f.service.snapshot.fanPercent[0];
    direct.fan0Rpm = f.service.snapshot.fanRpm[0];
    direct.powerLimitCurrentmW = f.service.snapshot.powerLimitCurrentmW;
    direct.curve = f.service.snapshot.curve;
    const LiveSensorReadout fromSnap = live_sensor_readout(&f.service.snapshot);
    const LiveSensorReadout fromFields = live_sensor_readout_from_fields(direct);
    if (fromFields.online != fromSnap.online || fromFields.gfxValid != fromSnap.gfxValid ||
        fromFields.gfxMHz != fromSnap.gfxMHz || fromFields.memMHz != fromSnap.memMHz ||
        fromFields.tempC != fromSnap.tempC || fromFields.fan != fromSnap.fan ||
        fromFields.fanPct != fromSnap.fanPct || fromFields.fanRpm != fromSnap.fanRpm ||
        fromFields.powermW != fromSnap.powermW || fromFields.limitmW != fromSnap.limitmW ||
        fromFields.utilPct != fromSnap.utilPct || fromFields.volt.result != fromSnap.volt.result ||
        fromFields.volt.voltageMv != fromSnap.volt.voltageMv) return 14626;
    return 0;
}

}  // namespace

int run_tui_sensor_strip_tests() {
    static StripFixture fixture;
    build_strip_fixture(&fixture);
    if (int failure = formatter(fixture)) return failure;
    return tui_header(fixture);
}
