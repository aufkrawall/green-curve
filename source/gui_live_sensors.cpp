// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows live sensor row: the graph header's second row, below the GPU
// selector strip (MAIN_LAYOUT_GRAPH_SENSOR_ROW_LOGICAL).  A themed "Live
// sensors" checkbox at its left shows or hides the readout (config.ini
// [ui] live_sensors, default on); the text is the shared formatter's
// (live_sensor_strip.h), so it says exactly what the Linux TUI header says.
//
// The values arrive with the GUI's existing 1 s telemetry; nothing here reads
// hardware or polls.  gui_live_sensors_invalidate_if_changed() repaints only
// the row (and the graph when the estimated point moves) when the text the
// user would see actually changed.

#include "live_sensor_strip.h"

#include <string>

static bool g_guiLiveSensorsPrefLoaded = false;
static char g_guiLiveSensorsPainted[256] = {};
static int g_guiLiveSensorsPaintedPoint = -2;

static bool gui_live_sensors_visible() {
    if (!g_guiLiveSensorsPrefLoaded) {
        // Read once: a later telemetry tick never touches config.ini.
        g_app.guiLiveSensorsVisible =
            get_config_int(g_app.configPath, "ui", "live_sensors", 1) != 0;
        g_guiLiveSensorsPrefLoaded = true;
        debug_log("gui live sensors: preference loaded visible=%d\n",
                  g_app.guiLiveSensorsVisible ? 1 : 0);
    }
    return g_app.guiLiveSensorsVisible;
}

static void create_live_sensors_checkbox(HWND parent, HINSTANCE instance) {
    // The owner-drawn tick paints from g_app.guiLiveSensorsVisible, so the
    // preference must be loaded before the first WM_DRAWITEM.  Otherwise the box
    // paints unchecked while the service is offline (no state adoption or graph
    // pass loads it), and the first click flips a "shown" preference to hidden.
    gui_live_sensors_visible();
    g_app.hLiveSensorsCheck = CreateWindowExA(
        0, "BUTTON", "Live sensors", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, dp(110), dp(20), parent, (HMENU)(INT_PTR)LIVE_SENSORS_CHECK_ID,
        instance, nullptr);
}

// What the row shows for the current state.  The GUI estimates against the VF
// table it displays (g_app.curve), the same table the editor and graph use.
static LiveSensorReadout gui_live_sensor_readout() {
    LiveSensorReadout r = {};
    r.volt = vf_estimate_active_voltage(nullptr, 0, false, 0);
    if (!g_app.backgroundServiceAvailable || !g_app.loaded) return r;
    return live_sensor_readout_from_app();
}

static RECT gui_live_sensors_row_rect_client() {
    RECT row = {
        -main_layout_scroll_x(),
        dp(MAIN_LAYOUT_GRAPH_SELECTOR_ROW_LOGICAL) - main_layout_scroll_y(),
        main_layout_content_width() - main_layout_scroll_x(),
        dp(MAIN_LAYOUT_GRAPH_TOP_MARGIN_LOGICAL) - main_layout_scroll_y(),
    };
    return row;
}

// Called after every adopted state (stable telemetry included).
static void gui_live_sensors_invalidate_if_changed() {
    if (!g_app.hMainWnd || !IsWindow(g_app.hMainWnd)) return;
    char text[256] = {};
    int point = -1;
    if (gui_live_sensors_visible()) {
        const LiveSensorReadout r = gui_live_sensor_readout();
        LiveSensorStrip strip;
        if (live_sensor_strip_format(r, 200, &strip))
            StringCchCopyA(text, ARRAY_COUNT(text), strip.text);
        if (r.volt.result == VF_VOLTAGE_ESTIMATE_OK) point = r.volt.pointIndex;
    }
    if (point != g_guiLiveSensorsPaintedPoint) {
        // The estimated-point marker sits on the plot: repaint the graph.
        gui_pending_invalidate_graph();
    } else if (strcmp(text, g_guiLiveSensorsPainted) != 0) {
        RECT row = gui_live_sensors_row_rect_client();
        InvalidateRect(g_app.hMainWnd, &row, FALSE);
    }
}

static void gui_live_sensors_toggle() {
    g_app.guiLiveSensorsVisible = !gui_live_sensors_visible();
    const bool saved = set_config_int(g_app.configPath, "ui", "live_sensors",
                                      g_app.guiLiveSensorsVisible ? 1 : 0);
    debug_log("gui live sensors: %s saved=%d\n",
              g_app.guiLiveSensorsVisible ? "shown" : "hidden", saved ? 1 : 0);
    if (!saved)
        set_profile_status_text("Live sensors %s, but the choice could not be saved.",
                                g_app.guiLiveSensorsVisible ? "shown" : "hidden");
    if (g_app.hLiveSensorsCheck) InvalidateRect(g_app.hLiveSensorsCheck, nullptr, FALSE);
    gui_pending_invalidate_graph();
}

// draw_graph() returned before the row (service offline, no snapshot yet):
// nothing is on screen, so the next comparison must not see stale text.
static void gui_live_sensors_forget_painted() {
    g_guiLiveSensorsPainted[0] = 0;
    g_guiLiveSensorsPaintedPoint = -1;
}

// Painted by draw_graph() in scrolled content space.  `left` is where the row
// text may start (right of the checkbox).
static void gui_draw_live_sensor_row(HDC hdc, int left, int contentWidth,
                                     unsigned int* markerMv, unsigned int* markerMHz) {
    g_guiLiveSensorsPainted[0] = 0;
    g_guiLiveSensorsPaintedPoint = -1;
    if (markerMv) *markerMv = 0;
    if (markerMHz) *markerMHz = 0;
    if (!gui_live_sensors_visible()) return;
    const LiveSensorReadout r = gui_live_sensor_readout();
    LiveSensorStrip strip;
    if (!live_sensor_strip_format(r, 200, &strip)) return;
    StringCchCopyA(g_guiLiveSensorsPainted, ARRAY_COUNT(g_guiLiveSensorsPainted), strip.text);
    if (r.volt.result == VF_VOLTAGE_ESTIMATE_OK) {
        g_guiLiveSensorsPaintedPoint = r.volt.pointIndex;
        if (markerMv) *markerMv = r.volt.voltageMv;
        if (markerMHz) *markerMHz = r.volt.pointMHz;
    }
    const std::string text(strip.text);
    int x = left;
    const int y = dp(MAIN_LAYOUT_GRAPH_SELECTOR_ROW_LOGICAL) + dp(4);
    for (int i = 0; i < strip.segmentCount; ++i) {
        const LiveSensorStripSegment& seg = strip.segments[i];
        // Byte range of the segment (UTF-8: the degree sign is two bytes).
        int column = 0;
        size_t from = text.size(), to = text.size();
        for (size_t b = 0; b <= text.size(); ++b) {
            if (b < text.size() && ((unsigned char)text[b] & 0xC0) == 0x80) continue;
            if (column == seg.startColumn && from == text.size()) from = b;
            if (column == seg.startColumn + seg.columns) { to = b; break; }
            ++column;
        }
        if (from >= to) continue;
        WCHAR wide[96] = {};
        const int len = gui_utf8_to_wide_buf(text.substr(from, to - from).c_str(),
                                             wide, ARRAY_COUNT(wide));
        if (len <= 0) continue;
        SetTextColor(hdc, !seg.available ? COL_LABEL
            : seg.kind == LIVE_SENSOR_SEG_VOLTAGE ? COL_CURVE_PINNED : COL_TEXT);
        SIZE extent = {};
        GetTextExtentPoint32W(hdc, wide, len, &extent);
        if (x + extent.cx > contentWidth - dp(MAIN_LAYOUT_SIDE_MARGIN_LOGICAL)) break;
        TextOutW(hdc, x, y, wide, len);
        x += extent.cx + dp(14);
    }
}
