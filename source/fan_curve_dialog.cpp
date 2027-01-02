// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "fan_zero_rpm_gui_policy.h"
static int fan_curve_dialog_combo_value(HWND combo, int fallback) {
    if (!combo) return fallback;
    int sel = (int)SendMessageA(combo, CB_GETCURSEL, 0, 0);
    if (sel < 0) return fallback;
    LRESULT value = SendMessageA(combo, CB_GETITEMDATA, (WPARAM)sel, 0);
    if (value == CB_ERR) return fallback;
    return (int)value;
}

static void fan_curve_dialog_select_combo_value(HWND combo, int value) {
    if (!combo) return;
    int count = (int)SendMessageA(combo, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < count; i++) {
        if ((int)SendMessageA(combo, CB_GETITEMDATA, (WPARAM)i, 0) == value) {
            SendMessageA(combo, CB_SETCURSEL, (WPARAM)i, 0);
            return;
        }
    }
    if (count > 0) SendMessageA(combo, CB_SETCURSEL, 0, 0);
}

static SIZE fan_curve_dialog_min_size() {
    return adjusted_window_size_for_client(dp(500), dp(FAN_ZERO_RPM_GUI_MIN_CLIENT_HEIGHT),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, WS_EX_DLGMODALFRAME);
}

static SIZE fan_curve_dialog_default_size() {
    return adjusted_window_size_for_client(dp(520), dp(600),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME, WS_EX_DLGMODALFRAME);
}

static void fan_curve_dialog_update_zero_rpm_description() {
    if (!g_fanCurveDialog.zeroRpmDescription) return;
    char description[128] = {};
    int startC = fan_curve_first_enabled_temperature(&g_fanCurveDialog.working);
    fan_zero_rpm_gui_format_description(description, sizeof(description), startC,
        fan_curve_zero_rpm_hysteresis(&g_fanCurveDialog.working));
    gui_set_window_text_if_changed(g_fanCurveDialog.zeroRpmDescription, description);
}

static void fan_curve_dialog_sync_controls() {
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
        if (g_fanCurveDialog.enableChecks[i]) {
            // Owner-draw: the tick is derived from working.points[i].enabled at
            // paint time, so re-synchronizing the working curve only has to ask
            // for a repaint.  There is no native check state to write.
            InvalidateRect(g_fanCurveDialog.enableChecks[i], nullptr, FALSE);
        }
        if (g_fanCurveDialog.tempEdits[i]) {
            char buf[16] = {};
            StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d", g_fanCurveDialog.working.points[i].temperatureC);
            SetWindowTextA(g_fanCurveDialog.tempEdits[i], buf);
        }
        if (g_fanCurveDialog.percentEdits[i]) {
            char buf[16] = {};
            StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d", g_fanCurveDialog.working.points[i].fanPercent);
            SetWindowTextA(g_fanCurveDialog.percentEdits[i], buf);
        }
    }

    fan_curve_dialog_select_combo_value(g_fanCurveDialog.intervalCombo, g_fanCurveDialog.working.pollIntervalMs);
    fan_curve_dialog_select_combo_value(g_fanCurveDialog.hysteresisCombo, g_fanCurveDialog.working.hysteresisC);
    fan_curve_dialog_select_combo_value(g_fanCurveDialog.zeroRpmHysteresisCombo,
        g_fanCurveDialog.working.zeroRpmHysteresisC);
    fan_curve_dialog_update_zero_rpm_description();
    if (g_fanCurveDialog.zeroRpmCheck) {
        InvalidateRect(g_fanCurveDialog.zeroRpmCheck, nullptr, FALSE);
    }
}

static void fan_curve_dialog_temperature_bounds(const FanCurveConfig* curve, int pointIndex, int* minimumOut, int* maximumOut) {
    int minimum = 0;
    int maximum = 100;
    if (curve) {
        for (int i = pointIndex - 1; i >= 0; i--) {
            if (!curve->points[i].enabled) continue;
            minimum = curve->points[i].temperatureC + 1;
            break;
        }
        for (int i = pointIndex + 1; i < FAN_CURVE_MAX_POINTS; i++) {
            if (!curve->points[i].enabled) continue;
            maximum = curve->points[i].temperatureC - 1;
            break;
        }
    }
    minimum = nvmax(0, minimum);
    maximum = nvmin(100, maximum);
    if (maximum < minimum) maximum = minimum;
    if (minimumOut) *minimumOut = minimum;
    if (maximumOut) *maximumOut = maximum;
}

static bool fan_curve_dialog_temperature_in_bounds(const FanCurveConfig* curve, int pointIndex, int value) {
    int minimum = 0;
    int maximum = 100;
    fan_curve_dialog_temperature_bounds(curve, pointIndex, &minimum, &maximum);
    return value >= minimum && value <= maximum;
}

static void fan_curve_dialog_percent_bounds(const FanCurveConfig* curve, int pointIndex, int* minimumOut, int* maximumOut) {
    int minimum = 0;
    int maximum = 100;
    if (curve) {
        for (int i = pointIndex - 1; i >= 0; i--) {
            if (!curve->points[i].enabled) continue;
            minimum = curve->points[i].fanPercent;
            break;
        }
        for (int i = pointIndex + 1; i < FAN_CURVE_MAX_POINTS; i++) {
            if (!curve->points[i].enabled) continue;
            maximum = curve->points[i].fanPercent;
            break;
        }
    }
    minimum = nvmax(0, minimum);
    maximum = nvmin(100, maximum);
    if (maximum < minimum) maximum = minimum;
    if (minimumOut) *minimumOut = minimum;
    if (maximumOut) *maximumOut = maximum;
}

static bool fan_curve_dialog_percent_in_bounds(const FanCurveConfig* curve, int pointIndex, int value) {
    int minimum = 0;
    int maximum = 100;
    fan_curve_dialog_percent_bounds(curve, pointIndex, &minimum, &maximum);
    return value >= minimum && value <= maximum;
}

static void fan_curve_dialog_set_temperature_error(const FanCurveConfig* curve, int pointIndex, char* err, size_t errSize) {
    int minimum = 0;
    int maximum = 100;
    fan_curve_dialog_temperature_bounds(curve, pointIndex, &minimum, &maximum);
    if (minimum == maximum) {
        set_message(err, errSize, "Fan point %d temperature must be %d" GC_DEGREE "C", pointIndex + 1, minimum);
        return;
    }
    set_message(err, errSize, "Fan point %d temperature must be between %d" GC_DEGREE "C and %d" GC_DEGREE "C", pointIndex + 1, minimum, maximum);
}

static void fan_curve_dialog_set_percent_error(const FanCurveConfig* curve, int pointIndex, char* err, size_t errSize) {
    int minimum = 0;
    int maximum = 100;
    fan_curve_dialog_percent_bounds(curve, pointIndex, &minimum, &maximum);
    if (minimum == maximum) {
        set_message(err, errSize, "Fan point %d percentage must be %d%%", pointIndex + 1, minimum);
        return;
    }
    set_message(err, errSize, "Fan point %d percentage must be between %d%% and %d%%", pointIndex + 1, minimum, maximum);
}

static bool fan_curve_dialog_validate_temperature_order(const FanCurveConfig* curve, char* err, size_t errSize) {
    if (!curve) return false;
    int previousEnabled = -1;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
        if (!curve->points[i].enabled) continue;
        if (previousEnabled >= 0 && curve->points[i].temperatureC <= curve->points[previousEnabled].temperatureC) {
            fan_curve_dialog_set_temperature_error(curve, i, err, errSize);
            return false;
        }
        previousEnabled = i;
    }
    return true;
}

static bool fan_curve_dialog_validate_percent_order(const FanCurveConfig* curve, char* err, size_t errSize) {
    if (!curve) return false;
    int previousEnabled = -1;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
        if (!curve->points[i].enabled) continue;
        if (previousEnabled >= 0 && curve->points[i].fanPercent < curve->points[previousEnabled].fanPercent) {
            fan_curve_dialog_set_percent_error(curve, i, err, errSize);
            return false;
        }
        previousEnabled = i;
    }
    return true;
}

static bool fan_curve_dialog_capture_working(bool strict, bool normalize, FanCurveConfig* out, char* err, size_t errSize) {
    FanCurveConfig preview = g_fanCurveDialog.working;
    preview.pollIntervalMs = fan_curve_dialog_combo_value(g_fanCurveDialog.intervalCombo, preview.pollIntervalMs);
    preview.hysteresisC = fan_curve_dialog_combo_value(g_fanCurveDialog.hysteresisCombo, preview.hysteresisC);
    preview.zeroRpmHysteresisC = (gc_u8)fan_curve_dialog_combo_value(
        g_fanCurveDialog.zeroRpmHysteresisCombo, preview.zeroRpmHysteresisC);

    for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
        char buf[32] = {};

        if (g_fanCurveDialog.tempEdits[i]) {
            get_window_text_safe(g_fanCurveDialog.tempEdits[i], buf, sizeof(buf));
            int value = preview.points[i].temperatureC;
            if (buf[0]) {
                if (!parse_int_strict(buf, &value)) {
                    if (strict) {
                        set_message(err, errSize, "Invalid temperature for fan point %d", i + 1);
                        return false;
                    }
                } else {
                    if (value < 0) value = 0;
                    if (value > 100) value = 100;
                    if (preview.points[i].enabled && !fan_curve_dialog_temperature_in_bounds(&preview, i, value)) {
                        if (strict) {
                            fan_curve_dialog_set_temperature_error(&preview, i, err, errSize);
                            return false;
                        }
                    } else {
                        preview.points[i].temperatureC = value;
                    }
                }
            }
        }

        if (g_fanCurveDialog.percentEdits[i]) {
            get_window_text_safe(g_fanCurveDialog.percentEdits[i], buf, sizeof(buf));
            int value = preview.points[i].fanPercent;
            if (buf[0]) {
                if (!parse_int_strict(buf, &value)) {
                    if (strict) {
                        set_message(err, errSize, "Invalid fan percentage for fan point %d", i + 1);
                        return false;
                    }
                } else {
                    value = clamp_percent(value);
                    if (preview.points[i].enabled && !fan_curve_dialog_percent_in_bounds(&preview, i, value)) {
                        if (strict) {
                            fan_curve_dialog_set_percent_error(&preview, i, err, errSize);
                            return false;
                        }
                    } else {
                        preview.points[i].fanPercent = value;
                    }
                }
            }
        }

        if (preview.points[i].temperatureC < 0) preview.points[i].temperatureC = 0;
        if (preview.points[i].temperatureC > 100) preview.points[i].temperatureC = 100;
        preview.points[i].fanPercent = clamp_percent(preview.points[i].fanPercent);
    }

    if (strict && !fan_curve_dialog_validate_temperature_order(&preview, err, errSize)) return false;
    if (strict && !fan_curve_dialog_validate_percent_order(&preview, err, errSize)) return false;
    if (normalize) fan_curve_normalize(&preview);
    if (strict && !fan_curve_validate(&preview, err, errSize)) return false;

    if (out) *out = preview;
    return true;
}

static void fan_curve_dialog_toggle_point(int pointIndex, HWND hwnd) {
    if (pointIndex < 0 || pointIndex >= FAN_CURVE_MAX_POINTS) return;

    FanCurveConfig candidate = g_fanCurveDialog.working;
    candidate.points[pointIndex].enabled = !candidate.points[pointIndex].enabled;
    if (fan_curve_active_count(&candidate) < 2) {
        gc_message_box(hwnd, "At least two fan curve points must remain enabled.", "Green Curve", MB_OK | MB_ICONINFORMATION);
        fan_curve_dialog_sync_controls();
        return;
    }

    g_fanCurveDialog.working = candidate;
    fan_curve_dialog_sync_controls();
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void fan_curve_dialog_update_working_from_controls(HWND hwnd) {
    FanCurveConfig preview = {};
    if (!fan_curve_dialog_capture_working(false, false, &preview, nullptr, 0)) return;
    g_fanCurveDialog.working = preview;
    fan_curve_dialog_update_zero_rpm_description();
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void fan_curve_dialog_sanitize_temperature_edit(int pointIndex) {
    if (pointIndex < 0 || pointIndex >= FAN_CURVE_MAX_POINTS) return;
    if (!g_fanCurveDialog.tempEdits[pointIndex]) return;

    char buf[32] = {};
    get_window_text_safe(g_fanCurveDialog.tempEdits[pointIndex], buf, sizeof(buf));

    int minimum = 0;
    int maximum = 100;
    if (g_fanCurveDialog.working.points[pointIndex].enabled) {
        fan_curve_dialog_temperature_bounds(&g_fanCurveDialog.working, pointIndex, &minimum, &maximum);
    }

    int value = g_fanCurveDialog.working.points[pointIndex].temperatureC;
    if (buf[0] && parse_int_strict(buf, &value)) {
        if (value < minimum) value = minimum;
        if (value > maximum) value = maximum;
    }

    char normalized[16] = {};
    StringCchPrintfA(normalized, ARRAY_COUNT(normalized), "%d", value);
    if (strcmp(buf, normalized) != 0) {
        SetWindowTextA(g_fanCurveDialog.tempEdits[pointIndex], normalized);
    }
}

static void fan_curve_dialog_sanitize_percent_edit(int pointIndex) {
    if (pointIndex < 0 || pointIndex >= FAN_CURVE_MAX_POINTS) return;
    if (!g_fanCurveDialog.percentEdits[pointIndex]) return;

    char buf[32] = {};
    get_window_text_safe(g_fanCurveDialog.percentEdits[pointIndex], buf, sizeof(buf));

    int minimum = 0;
    int maximum = 100;
    if (g_fanCurveDialog.working.points[pointIndex].enabled) {
        fan_curve_dialog_percent_bounds(&g_fanCurveDialog.working, pointIndex, &minimum, &maximum);
    }

    int value = g_fanCurveDialog.working.points[pointIndex].fanPercent;
    if (buf[0] && parse_int_strict(buf, &value)) {
        value = clamp_percent(value);
        if (value < minimum) value = minimum;
        if (value > maximum) value = maximum;
    }

    char normalized[16] = {};
    StringCchPrintfA(normalized, ARRAY_COUNT(normalized), "%d", value);
    if (strcmp(buf, normalized) != 0) {
        SetWindowTextA(g_fanCurveDialog.percentEdits[pointIndex], normalized);
    }
}

static void fan_curve_dialog_draw_preview(HWND hwnd, HDC hdc) {
    RECT client = {};
    GetClientRect(hwnd, &client);

    RECT graph = { dp(16), dp(16), client.right - dp(16), dp(220) };
    RECT plot = graph;
    int pointRadius = dp(3);
    plot.left += dp(34);
    plot.right -= dp(8);
    plot.top += dp(8);
    plot.bottom -= dp(24);
    if ((plot.right - plot.left) < dp(40) || (plot.bottom - plot.top) < dp(40)) {
        plot = graph;
    }

    HBRUSH bg = CreateSolidBrush(COL_PANEL);
    FillRect(hdc, &graph, bg);
    DeleteObject(bg);

    HPEN gridPen = CreatePen(PS_SOLID, 1, COL_GRID);
    HPEN axisPen = CreatePen(PS_SOLID, 1, COL_AXIS);
    HGDIOBJ oldPen = SelectObject(hdc, gridPen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    HFONT hFont = create_ui_sized_font(dp(11), FW_NORMAL);
    HFONT oldFont = nullptr;
    if (hFont) {
        oldFont = (HFONT)SelectObject(hdc, hFont);
    }
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COL_LABEL);

    const int width = nvmax(1, plot.right - plot.left);
    const int height = nvmax(1, plot.bottom - plot.top);
    for (int t = 0; t <= 100; t += 10) {
        int x = plot.left + (t * (width - 1)) / 100;
        MoveToEx(hdc, x, plot.top, nullptr);
        LineTo(hdc, x, plot.bottom);
    }
    for (int p = 0; p <= 100; p += 20) {
        int y = plot.bottom - 1 - (p * (height - 1)) / 100;
        MoveToEx(hdc, plot.left, y, nullptr);
        LineTo(hdc, plot.right, y);
    }

    SelectObject(hdc, axisPen);
    Rectangle(hdc, plot.left, plot.top, plot.right, plot.bottom);

    for (int p = 0; p <= 100; p += 20) {
        char label[16] = {};
        StringCchPrintfA(label, ARRAY_COUNT(label), "%d%%", p);
        SIZE textSize = {};
        GetTextExtentPoint32A(hdc, label, (int)strlen(label), &textSize);
        int y = plot.bottom - 1 - (p * (height - 1)) / 100 - textSize.cy / 2;
        y = nvmax(graph.top, nvmin(graph.bottom - textSize.cy, y));
        int x = nvmax(graph.left, plot.left - dp(6) - textSize.cx);
        TextOutA(hdc, x, y, label, (int)strlen(label));
    }

    for (int t = 0; t <= 100; t += 10) {
        WCHAR label[16] = {};
        StringCchPrintfW(label, ARRAY_COUNT(label), L"%d\x00B0" L"C", t);
        int labelLen = (int)wcslen(label);
        SIZE textSize = {};
        GetTextExtentPoint32W(hdc, label, labelLen, &textSize);
        int x = plot.left + (t * (width - 1)) / 100 - textSize.cx / 2;
        x = nvmax(graph.left, nvmin(graph.right - textSize.cx, x));
        TextOutW(hdc, x, plot.bottom + dp(6), label, labelLen);
    }

    FanCurveConfig preview = {};
    if (!fan_curve_dialog_capture_working(false, false, &preview, nullptr, 0)) {
        preview = g_fanCurveDialog.working;
    }

    FanCurvePoint active[FAN_CURVE_MAX_POINTS] = {};
    int activeCount = 0;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
        if (preview.points[i].enabled) active[activeCount++] = preview.points[i];
    }
    for (int i = 0; i < activeCount; i++) {
        for (int j = i + 1; j < activeCount; j++) {
            if (active[j].temperatureC < active[i].temperatureC) {
                FanCurvePoint temp = active[i];
                active[i] = active[j];
                active[j] = temp;
            }
        }
    }

    if (activeCount > 0) {
        POINT points[FAN_CURVE_MAX_POINTS] = {};
        for (int i = 0; i < activeCount; i++) {
            points[i].x = plot.left + (active[i].temperatureC * (width - 1)) / 100;
            points[i].y = plot.bottom - 1 - (active[i].fanPercent * (height - 1)) / 100;
        }
        draw_curve_polyline_smooth(hdc, points, activeCount, 2, COL_CURVE);
        draw_curve_points_ringed(hdc, points, activeCount, pointRadius, pointRadius + 2);
    }

    char summary[128] = {};
    fan_curve_format_summary(&preview, summary, sizeof(summary));
    WCHAR summaryW[160] = {};
    int summaryLen = gui_utf8_to_wide_buf(summary, summaryW, ARRAY_COUNT(summaryW));
    TextOutW(hdc, graph.left, graph.bottom + dp(6), summaryW, summaryLen);

    if (hFont) {
        DeleteObject(SelectObject(hdc, oldFont));
    }
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(axisPen);
    DeleteObject(gridPen);
}

static bool fan_curve_dialog_commit(HWND hwnd) {
    FanCurveConfig validated = {};
    char err[256] = {};
    if (!fan_curve_dialog_capture_working(true, true, &validated, err, sizeof(err))) {
        gc_message_box(hwnd, err, "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }

    copy_fan_curve(&g_app.guiFanCurve, &validated);
    ensure_valid_fan_curve_config(&g_app.guiFanCurve);
    g_app.guiHasUserModifiedValues = true;
    set_gui_state_dirty(true);
    fan_recovery_choice_make(&g_app.guiFanChoice);
    refresh_fan_curve_button_text();
    update_fan_controls_enabled_state();
    // The fan curve is not part of GuiDraft, so the draft mutators cannot see
    // this edit; re-evaluate the pending state here instead.
    gui_pending_changes_refresh();
    return true;
}

static LRESULT CALLBACK FanCurveDialogProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            apply_system_titlebar_theme(hwnd);
            allow_dark_mode_for_window(hwnd);

            CreateWindowExA(0, "STATIC", "Enable", WS_CHILD | WS_VISIBLE | SS_LEFT,
                dp(18), dp(252), dp(52), dp(18), hwnd, nullptr, g_app.hInst, nullptr);
            CreateWindowExW(0, L"STATIC", L"Temp \x00B0" L"C", WS_CHILD | WS_VISIBLE | SS_LEFT,
                dp(110), dp(252), dp(58), dp(18), hwnd, nullptr, g_app.hInst, nullptr);
            CreateWindowExA(0, "STATIC", "Fan %", WS_CHILD | WS_VISIBLE | SS_LEFT,
                dp(198), dp(252), dp(58), dp(18), hwnd, nullptr, g_app.hInst, nullptr);

            for (int i = 0; i < FAN_CURVE_MAX_POINTS; i++) {
                int y = dp(276 + i * 28);
                char label[16] = {};
                StringCchPrintfA(label, ARRAY_COUNT(label), "P%d", i + 1);
                g_fanCurveDialog.enableChecks[i] = CreateWindowExA(
                    0, "BUTTON", label,
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                    dp(18), y, dp(70), dp(22),
                    hwnd, (HMENU)(INT_PTR)(FAN_DIALOG_ENABLE_BASE + i), g_app.hInst, nullptr);
                g_fanCurveDialog.tempEdits[i] = CreateWindowExA(
                    0, "EDIT", "",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER,
                    dp(104), y - dp(2), dp(68), dp(22),
                    hwnd, (HMENU)(INT_PTR)(FAN_DIALOG_TEMP_BASE + i), g_app.hInst, nullptr);
                g_fanCurveDialog.percentEdits[i] = CreateWindowExA(
                    0, "EDIT", "",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER,
                    dp(192), y - dp(2), dp(68), dp(22),
                    hwnd, (HMENU)(INT_PTR)(FAN_DIALOG_PERCENT_BASE + i), g_app.hInst, nullptr);
                style_input_control(g_fanCurveDialog.tempEdits[i]);
                style_input_control(g_fanCurveDialog.percentEdits[i]);
                apply_ui_font(g_fanCurveDialog.enableChecks[i]);
                // F-CHECKBOX-HIT  The "Pn" caption toggles the point too, so the
                // BUTTON must end with it -- the creation width is only an upper
                // bound before the UI font is known.
                fit_themed_checkbox_to_label(g_fanCurveDialog.enableChecks[i]);
                apply_ui_font(g_fanCurveDialog.tempEdits[i]);
                apply_ui_font(g_fanCurveDialog.percentEdits[i]);
                SendMessageA(g_fanCurveDialog.tempEdits[i], EM_SETLIMITTEXT, 3, 0);
                SendMessageA(g_fanCurveDialog.percentEdits[i], EM_SETLIMITTEXT, 3, 0);
            }

            CreateWindowExA(0, "STATIC", "Poll interval", WS_CHILD | WS_VISIBLE | SS_LEFT,
                dp(304), dp(276), dp(90), dp(18), hwnd, nullptr, g_app.hInst, nullptr);
            g_fanCurveDialog.intervalCombo = CreateWindowExA(
                0, "COMBOBOX", "",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                dp(304), dp(296), dp(150), dp(180),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_INTERVAL_ID, g_app.hInst, nullptr);
            style_combo_control(g_fanCurveDialog.intervalCombo);
            const int intervals[] = { 250, 500, 750, 1000, 1500, 2000, 3000, 4000, 5000 };
            for (int value : intervals) {
                char text[32] = {};
                StringCchPrintfA(text, ARRAY_COUNT(text), "%.2fs", (double)value / 1000.0);
                int index = (int)SendMessageA(g_fanCurveDialog.intervalCombo, CB_ADDSTRING, 0, (LPARAM)text);
                SendMessageA(g_fanCurveDialog.intervalCombo, CB_SETITEMDATA, (WPARAM)index, (LPARAM)value);
            }

            CreateWindowExA(0, "STATIC", "Curve downshift", WS_CHILD | WS_VISIBLE | SS_LEFT,
                dp(304), dp(334), dp(150), dp(18), hwnd, nullptr, g_app.hInst, nullptr);
            g_fanCurveDialog.hysteresisCombo = CreateWindowExW(
                0, L"COMBOBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                dp(304), dp(354), dp(150), dp(180),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_HYSTERESIS_ID, g_app.hInst, nullptr);
            style_combo_control(g_fanCurveDialog.hysteresisCombo);
            for (int value = 0; value <= FAN_CURVE_MAX_HYSTERESIS_C; value++) {
                WCHAR text[16] = {};
                StringCchPrintfW(text, ARRAY_COUNT(text), L"%d\x00B0" L"C", value);
                int index = (int)SendMessageW(g_fanCurveDialog.hysteresisCombo, CB_ADDSTRING, 0, (LPARAM)text);
                SendMessageW(g_fanCurveDialog.hysteresisCombo, CB_SETITEMDATA, (WPARAM)index, (LPARAM)value);
            }

            g_fanCurveDialog.zeroRpmCheck = CreateWindowExA(
                0, "BUTTON", "Native zero-RPM",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                dp(304), dp(FAN_ZERO_RPM_GUI_CHECK_Y), dp(174),
                dp(FAN_ZERO_RPM_GUI_CHECK_HEIGHT),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_ZERO_RPM_ID,
                g_app.hInst, nullptr);
            apply_ui_font(g_fanCurveDialog.zeroRpmCheck);
            fit_themed_checkbox_to_label(g_fanCurveDialog.zeroRpmCheck);

            CreateWindowExA(0, "STATIC", "Zero-RPM fan-off gap", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                dp(304), dp(FAN_ZERO_RPM_GUI_GAP_LABEL_Y), dp(178),
                dp(FAN_ZERO_RPM_GUI_GAP_LABEL_HEIGHT), hwnd, nullptr, g_app.hInst, nullptr);
            g_fanCurveDialog.zeroRpmHysteresisCombo = CreateWindowExW(
                0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                dp(304), dp(FAN_ZERO_RPM_GUI_GAP_COMBO_Y), dp(150), dp(240),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_ZERO_RPM_HYSTERESIS_ID, g_app.hInst, nullptr);
            style_combo_control(g_fanCurveDialog.zeroRpmHysteresisCombo);
            for (int value = FAN_ZERO_RPM_MIN_HYSTERESIS_C; value <= FAN_ZERO_RPM_MAX_HYSTERESIS_C; ++value) {
                WCHAR text[16] = {};
                StringCchPrintfW(text, ARRAY_COUNT(text), L"%d\x00B0" L"C", value);
                int index = (int)SendMessageW(g_fanCurveDialog.zeroRpmHysteresisCombo,
                    CB_ADDSTRING, 0, (LPARAM)text);
                SendMessageW(g_fanCurveDialog.zeroRpmHysteresisCombo,
                    CB_SETITEMDATA, (WPARAM)index, (LPARAM)value);
            }

            g_fanCurveDialog.zeroRpmDescription = CreateWindowExW(0, L"STATIC", L"",
                WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_NOPREFIX,
                dp(304), dp(FAN_ZERO_RPM_GUI_DESCRIPTION_Y), dp(178),
                dp(FAN_ZERO_RPM_GUI_DESCRIPTION_HEIGHT), hwnd, nullptr,
                g_app.hInst, nullptr);

            g_fanCurveDialog.okButton = CreateWindowExA(
                0, "BUTTON", "OK",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                dp(304), dp(FAN_ZERO_RPM_GUI_BUTTON_Y), dp(72),
                dp(FAN_ZERO_RPM_GUI_BUTTON_HEIGHT),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_OK_ID, g_app.hInst, nullptr);
            g_fanCurveDialog.cancelButton = CreateWindowExA(
                0, "BUTTON", "Close",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                dp(384), dp(FAN_ZERO_RPM_GUI_BUTTON_Y), dp(72),
                dp(FAN_ZERO_RPM_GUI_BUTTON_HEIGHT),
                hwnd, (HMENU)(INT_PTR)FAN_DIALOG_CANCEL_ID, g_app.hInst, nullptr);

            apply_ui_font_to_children(hwnd);
            fan_curve_dialog_sync_controls();
            return 0;
        }

        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE:
            apply_system_titlebar_theme(hwnd);
            allow_dark_mode_for_window(hwnd);
            break;

        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* dis = (const DRAWITEMSTRUCT*)lParam;
            if (dis && dis->CtlType == ODT_BUTTON) {
                if (is_themed_button_id(dis->CtlID) ||
                    is_fan_dialog_checkbox_id(dis->CtlID)) {
                    draw_themed_button(dis);
                    return TRUE;
                }
            }
            return FALSE;
        }

        case WM_GETMINMAXINFO: {
            MINMAXINFO* mmi = (MINMAXINFO*)lParam;
            if (mmi) {
                SIZE minSize = fan_curve_dialog_min_size();
                mmi->ptMinTrackSize.x = minSize.cx;
                mmi->ptMinTrackSize.y = minSize.cy;
            }
            return 0;
        }

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int notification = HIWORD(wParam);

            if (id >= FAN_DIALOG_ENABLE_BASE && id < FAN_DIALOG_ENABLE_BASE + FAN_CURVE_MAX_POINTS && notification == BN_CLICKED) {
                // Flip the model first, then repaint from it: the owner-draw
                // handler reads working.points[].enabled, so repainting before
                // the toggle would only work by accident of asynchronous
                // invalidation ordering.
                fan_curve_dialog_toggle_point(id - FAN_DIALOG_ENABLE_BASE, hwnd);
                InvalidateRect(g_fanCurveDialog.enableChecks[id - FAN_DIALOG_ENABLE_BASE], nullptr, FALSE);
                return 0;
            }
            if (id == FAN_DIALOG_ZERO_RPM_ID && notification == BN_CLICKED) {
                g_fanCurveDialog.working.zeroRpmEnabled = gc_bool8_from_bool(
                    !g_fanCurveDialog.working.zeroRpmEnabled);
                fan_curve_dialog_sync_controls();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (((id >= FAN_DIALOG_TEMP_BASE && id < FAN_DIALOG_TEMP_BASE + FAN_CURVE_MAX_POINTS) ||
                 (id >= FAN_DIALOG_PERCENT_BASE && id < FAN_DIALOG_PERCENT_BASE + FAN_CURVE_MAX_POINTS)) &&
                notification == EN_CHANGE) {
                fan_curve_dialog_update_working_from_controls(hwnd);
                return 0;
            }
            if (id >= FAN_DIALOG_TEMP_BASE && id < FAN_DIALOG_TEMP_BASE + FAN_CURVE_MAX_POINTS && notification == EN_KILLFOCUS) {
                fan_curve_dialog_sanitize_temperature_edit(id - FAN_DIALOG_TEMP_BASE);
                return 0;
            }
            if (id >= FAN_DIALOG_PERCENT_BASE && id < FAN_DIALOG_PERCENT_BASE + FAN_CURVE_MAX_POINTS && notification == EN_KILLFOCUS) {
                fan_curve_dialog_sanitize_percent_edit(id - FAN_DIALOG_PERCENT_BASE);
                return 0;
            }
            if ((id == FAN_DIALOG_INTERVAL_ID ||
                 id == FAN_DIALOG_HYSTERESIS_ID ||
                 id == FAN_DIALOG_ZERO_RPM_HYSTERESIS_ID) &&
                notification == CBN_SELCHANGE) {
                fan_curve_dialog_update_working_from_controls(hwnd);
                return 0;
            }
            if (id == FAN_DIALOG_OK_ID && notification == BN_CLICKED) {
                if (!fan_curve_dialog_commit(hwnd)) return 0;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == FAN_DIALOG_CANCEL_ID && notification == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps = {};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT client = {};
            GetClientRect(hwnd, &client);
            HBRUSH bg = CreateSolidBrush(COL_BG);
            FillRect(hdc, &client, bg);
            DeleteObject(bg);
            fan_curve_dialog_draw_preview(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            SetTextColor(hdcEdit, COL_TEXT);
            SetBkColor(hdcEdit, COL_INPUT);
            if (!g_fanCurveDialog.hEditBrush) g_fanCurveDialog.hEditBrush = CreateSolidBrush(COL_INPUT);
            return (LRESULT)g_fanCurveDialog.hEditBrush;
        }

        case WM_CTLCOLORLISTBOX: {
            HDC hdcList = (HDC)wParam;
            SetTextColor(hdcList, COL_TEXT);
            SetBkColor(hdcList, COL_INPUT);
            if (!g_fanCurveDialog.hListBrush) g_fanCurveDialog.hListBrush = CreateSolidBrush(COL_INPUT);
            return (LRESULT)g_fanCurveDialog.hListBrush;
        }

        case WM_CTLCOLORSTATIC: {
            HDC hdcStatic = (HDC)wParam;
            HWND hCtl = (HWND)lParam;
            char className[16] = {};
            if (hCtl) GetClassNameA(hCtl, className, ARRAY_COUNT(className));
            LONG_PTR style = hCtl ? GetWindowLongPtrA(hCtl, GWL_STYLE) : 0;
            bool isEditInput = strcmp(className, "Edit") == 0 &&
                (((style & ES_READONLY) != 0) || !IsWindowEnabled(hCtl));
            if (isEditInput || hCtl == g_fanCurveDialog.intervalCombo ||
                hCtl == g_fanCurveDialog.hysteresisCombo ||
                hCtl == g_fanCurveDialog.zeroRpmHysteresisCombo) {
                SetTextColor(hdcStatic, COL_TEXT);
                SetBkColor(hdcStatic, COL_INPUT);
                if (!g_fanCurveDialog.hInputBrush) g_fanCurveDialog.hInputBrush = CreateSolidBrush(COL_INPUT);
                return (LRESULT)g_fanCurveDialog.hInputBrush;
            }
            SetTextColor(hdcStatic, COL_LABEL);
            SetBkColor(hdcStatic, COL_BG);
            if (!g_fanCurveDialog.hStaticBrush) g_fanCurveDialog.hStaticBrush = CreateSolidBrush(COL_BG);
            return (LRESULT)g_fanCurveDialog.hStaticBrush;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            if (g_fanCurveDialog.hEditBrush) { DeleteObject(g_fanCurveDialog.hEditBrush); g_fanCurveDialog.hEditBrush = nullptr; }
            if (g_fanCurveDialog.hListBrush) { DeleteObject(g_fanCurveDialog.hListBrush); g_fanCurveDialog.hListBrush = nullptr; }
            if (g_fanCurveDialog.hInputBrush) { DeleteObject(g_fanCurveDialog.hInputBrush); g_fanCurveDialog.hInputBrush = nullptr; }
            if (g_fanCurveDialog.hStaticBrush) { DeleteObject(g_fanCurveDialog.hStaticBrush); g_fanCurveDialog.hStaticBrush = nullptr; }
            g_fanCurveDialog.hwnd = nullptr;
            if (g_app.hMainWnd) {
                EnableWindow(g_app.hMainWnd, TRUE);
                SetForegroundWindow(g_app.hMainWnd);
            }
            memset(&g_fanCurveDialog, 0, sizeof(g_fanCurveDialog));
            return 0;
        default:
            break;
    }

    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static void open_fan_curve_dialog() {
    if (g_fanCurveDialog.hwnd) {
        ShowWindow(g_fanCurveDialog.hwnd, SW_SHOW);
        SetForegroundWindow(g_fanCurveDialog.hwnd);
        return;
    }

    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = FanCurveDialogProc;
    wc.hInstance = g_app.hInst;
    wc.lpszClassName = "GreenCurveFanCurveDialog";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hIcon = (HICON)SendMessageA(g_app.hMainWnd, WM_GETICON, ICON_SMALL, 0);
    WNDCLASSEXA existing = {};
    if (!GetClassInfoExA(g_app.hInst, wc.lpszClassName, &existing)) {
        RegisterClassExA(&wc);
    }

    ensure_valid_fan_curve_config(&g_app.guiFanCurve);
    copy_fan_curve(&g_fanCurveDialog.working, &g_app.guiFanCurve);

    RECT ownerRect = {};
    GetWindowRect(g_app.hMainWnd, &ownerRect);
    const SIZE size = fan_curve_dialog_default_size();
    // Keep OK and Close on screen when the main window sits low.
    const int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - (int)size.cx) / 2, y = ownerRect.top + dp(40);
    const RECT place = clamp_window_rect_to_work_area({x, y, x + size.cx, y + size.cy}, main_window_work_area(g_app.hMainWnd));

    g_fanCurveDialog.hwnd = CreateWindowExA(
        WS_EX_DLGMODALFRAME,
        wc.lpszClassName,
        "Custom Fan Curve",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        place.left, place.top, place.right - place.left, place.bottom - place.top,
        g_app.hMainWnd, nullptr, g_app.hInst, nullptr);

    if (!g_fanCurveDialog.hwnd) {
        return;
    }

    EnableWindow(g_app.hMainWnd, FALSE);
    ShowWindow(g_fanCurveDialog.hwnd, SW_SHOW);
    UpdateWindow(g_fanCurveDialog.hwnd);
    fan_curve_dialog_sync_controls();
    InvalidateRect(g_fanCurveDialog.hwnd, nullptr, FALSE);
}
