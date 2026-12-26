// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// xbar_dialog.cpp -- Advanced XBAR clock domain controls.  Availability is
// decided by the driver's reported ClkDomains schema, not by GPU family.
// Properly themed dialog integrated with the service pending model.
// Included by main_shell.cpp after fan_curve_dialog.cpp.


#define XBAR_DIALOG_CLASS "GreenCurveXbarDialog"
#define XBAR_OFFSET_EDIT_ID    3200
#define XBAR_MSVDD_EDIT_ID     3201
#define XBAR_SYS_EDIT_ID       3208
#define XBAR_VIDEO_EDIT_ID     3209
#define XBAR_LIVE_TIMER_ID     1
#define XBAR_OK_BTN_ID         3202
#define XBAR_CANCEL_BTN_ID     3203
#define XBAR_RESET_BTN_ID      3204
#define XBAR_CURRENT_LABEL_ID  3205
#define XBAR_MEASURED_LABEL_ID 3206
#define XBAR_HINT_LABEL_ID     3207

struct XbarDialogState {
    HWND hwnd;
    HWND hOffsetEdit;
    HWND hMsvddEdit;
    HWND hSysEdit;
    HWND hVideoEdit;
    HWND hXbarNowLabel;
    HWND hMsvddNowLabel;
    HWND hSysNowLabel;
    HWND hVideoNowLabel;
    HWND hCurrentLabel;
    HWND hMeasuredLabel;
    HWND hHintLabel;
    HWND hOkBtn;
    HWND hCancelBtn;
    HWND hResetBtn;
    HBRUSH hEditBrush;
    HBRUSH hBgBrush;
    HBRUSH hInputBrush;
    bool active;
    int shownXbarMHz, shownMsvddMv, shownSysMHz, shownVideoMHz;
};

static XbarDialogState g_xbarDialog = {};
static void xbar_dialog_update_live_values();

static void xbar_dialog_sync_controls() {
    if (!g_xbarDialog.hwnd) return;

    // Effective current values come from the service control state when available,
    // otherwise from the live snapshot. This matches the pending model's applied side.
    ControlState control = {};
    bool haveControl = get_effective_control_state(&control);
    int appliedKhz = 0;
    int appliedUv = 0;
    bool xbarSupported = false;
    if (haveControl) {
        appliedKhz = control.hasXbarOffset ? control.xbarOffsetKhz : 0;
        appliedUv = control.hasXbarMsvddOffset ? control.xbarMsvddOffsetUv : 0;
        xbarSupported = control.hasXbarOffset || control.hasXbarMsvddOffset || g_app.xbarProbeValid;
    } else {
        appliedKhz = g_app.xbarFreqOffsetKhz;
        appliedUv = g_app.xbarMsvddOffsetUv;
        xbarSupported = g_app.xbarProbeValid;
    }
    // Pending values: draft text if dirty, otherwise guiXbar fields.
    int pendingKhz = appliedKhz;
    int pendingUv = appliedUv;
    if (gui_state_dirty()) {
        if (g_app.guiDraft.xbarOffsetText[0]) {
            int v = 0;
            if (parse_int_strict(g_app.guiDraft.xbarOffsetText, &v)) pendingKhz = v * 1000;
        } else {
            pendingKhz = g_app.guiXbarOffsetKhz;
        }
        if (g_app.guiDraft.xbarMsvddOffsetText[0]) {
            int v = 0;
            if (parse_int_strict(g_app.guiDraft.xbarMsvddOffsetText, &v)) pendingUv = v * 1000;
        } else {
            pendingUv = g_app.guiXbarMsvddOffsetUv;
        }
    } else {
        pendingKhz = g_app.guiXbarOffsetKhz;
        pendingUv = g_app.guiXbarMsvddOffsetUv;
        // If guiXbar is still zero-initialized and applied has a value (e.g. after service reconnect),
        // show the applied value rather than 0.
        if (pendingKhz == 0 && appliedKhz != 0) pendingKhz = appliedKhz;
        if (pendingUv == 0 && appliedUv != 0) pendingUv = appliedUv;
    }

    char buf[128] = {};
    const bool anyAuxSupported =
        xbarSupported || g_app.sysClkProbeValid || g_app.videoClkProbeValid;
    if (!anyAuxSupported) {
        StringCchPrintfA(buf, 128, "Auxiliary clocks not available on this GPU / driver");
        SetWindowTextA(g_xbarDialog.hCurrentLabel, buf);
        SetWindowTextA(g_xbarDialog.hMeasuredLabel, "");
        EnableWindow(g_xbarDialog.hOffsetEdit, FALSE);
        EnableWindow(g_xbarDialog.hMsvddEdit, FALSE);
        if (g_xbarDialog.hSysEdit) EnableWindow(g_xbarDialog.hSysEdit, FALSE);
        if (g_xbarDialog.hVideoEdit) EnableWindow(g_xbarDialog.hVideoEdit, FALSE);
        EnableWindow(g_xbarDialog.hOkBtn, FALSE);
        EnableWindow(g_xbarDialog.hResetBtn, FALSE);
        return;
    }
    EnableWindow(g_xbarDialog.hOffsetEdit, xbarSupported ? TRUE : FALSE);
    EnableWindow(g_xbarDialog.hMsvddEdit, xbarSupported ? TRUE : FALSE);
    EnableWindow(g_xbarDialog.hSysEdit, g_app.sysClkProbeValid ? TRUE : FALSE);
    if (g_xbarDialog.hVideoEdit)
        EnableWindow(g_xbarDialog.hVideoEdit, g_app.videoClkProbeValid ? TRUE : FALSE);
    EnableWindow(g_xbarDialog.hOkBtn, TRUE);
    EnableWindow(g_xbarDialog.hResetBtn, TRUE);

    // Populate edits with pending values (what the user will apply next).
    g_xbarDialog.shownXbarMHz = pendingKhz / 1000;
    g_xbarDialog.shownMsvddMv = pendingUv / 1000;
    begin_programmatic_edit_update();
    StringCchPrintfA(buf, 32, "%d", pendingKhz / 1000);
    SetWindowTextA(g_xbarDialog.hOffsetEdit, buf);
    StringCchPrintfA(buf, 32, "%d", pendingUv / 1000);
    SetWindowTextA(g_xbarDialog.hMsvddEdit, buf);
    end_programmatic_edit_update();

    // SYS clock pending value: applied side from control/live, draft text wins
    // when dirty.  Mirrors the XBAR population above.
    int appliedSysKhz = g_app.sysClkProbeValid ? g_app.sysClkFreqOffsetKhz : 0;
    if (haveControl && control.hasSysClkOffset) appliedSysKhz = control.sysClkOffsetKhz;
    int pendingSysKhz = appliedSysKhz;
    if (gui_state_dirty()) {
        if (g_app.guiDraft.sysClkOffsetText[0]) {
            int v = 0;
            if (parse_int_strict(g_app.guiDraft.sysClkOffsetText, &v)) pendingSysKhz = v * 1000;
        } else {
            pendingSysKhz = g_app.guiSysClkOffsetKhz;
        }
    } else {
        pendingSysKhz = g_app.guiSysClkOffsetKhz;
        if (pendingSysKhz == 0 && appliedSysKhz != 0) pendingSysKhz = appliedSysKhz;
    }
    begin_programmatic_edit_update();
    StringCchPrintfA(buf, 32, "%d", pendingSysKhz / 1000);
    g_xbarDialog.shownSysMHz = pendingSysKhz / 1000;
    SetWindowTextA(g_xbarDialog.hSysEdit, buf);
    end_programmatic_edit_update();

    // VIDEO clock pending value (same rules as SYS).
    if (g_xbarDialog.hVideoEdit) {
        int appliedVideoKhz = g_app.videoClkProbeValid ? g_app.videoClkFreqOffsetKhz : 0;
        if (haveControl && control.hasVideoClkOffset) appliedVideoKhz = control.videoClkOffsetKhz;
        int pendingVideoKhz = appliedVideoKhz;
        if (gui_state_dirty()) {
            if (g_app.guiDraft.videoClkOffsetText[0]) {
                int v = 0;
                if (parse_int_strict(g_app.guiDraft.videoClkOffsetText, &v)) pendingVideoKhz = v * 1000;
            } else {
                pendingVideoKhz = g_app.guiVideoClkOffsetKhz;
            }
        } else {
            pendingVideoKhz = g_app.guiVideoClkOffsetKhz;
            if (pendingVideoKhz == 0 && appliedVideoKhz != 0) pendingVideoKhz = appliedVideoKhz;
        }
        char vbuf[32] = {};
        begin_programmatic_edit_update();
        StringCchPrintfA(vbuf, 32, "%d", pendingVideoKhz / 1000);
        g_xbarDialog.shownVideoMHz = pendingVideoKhz / 1000;
        SetWindowTextA(g_xbarDialog.hVideoEdit, vbuf);
        end_programmatic_edit_update();
    }

    // Populate live and measured summary labels with the latest state.
    xbar_dialog_update_live_values();
}

static void xbar_dialog_update_live_values() {
    if (!g_xbarDialog.hwnd || !g_xbarDialog.hCurrentLabel) return;

    // Applied/active values: service control state when available, otherwise
    // the live snapshot scalars (both arrive via the ~1 Hz telemetry envelope).
    ControlState control = {};
    bool haveControl = get_effective_control_state(&control);
    int xbarKhz = haveControl && control.hasXbarOffset
        ? control.xbarOffsetKhz : g_app.xbarFreqOffsetKhz;
    int xbarUv = haveControl && control.hasXbarMsvddOffset
        ? control.xbarMsvddOffsetUv : g_app.xbarMsvddOffsetUv;
    int sysKhz = haveControl && control.hasSysClkOffset
        ? control.sysClkOffsetKhz : g_app.sysClkFreqOffsetKhz;
    int videoKhz = haveControl && control.hasVideoClkOffset
        ? control.videoClkOffsetKhz : g_app.videoClkFreqOffsetKhz;

    char buf[128] = {};
    StringCchPrintfA(buf, 128,
        "Now: XBAR %+d MHz | SYS %+d MHz | VIDEO %+d MHz | MSVDD %+d mV",
        xbarKhz / 1000, sysKhz / 1000, videoKhz / 1000, xbarUv / 1000);
    SetWindowTextA(g_xbarDialog.hCurrentLabel, buf);

    // All three clocks come from in-app sources now: XBAR/SYS from private
    // CLK_MEASURE domains, VIDEO from the documented public frequency query.
    // MSVDD voltage comes from private ClientVoltRailsGetStatus.
    unsigned int measuredXbar = g_app.xbarMeasuredClockKhz;
    unsigned int measuredSys = g_app.sysClkMeasuredClockKhz;
    unsigned int measuredVideo = g_app.videoClkMeasuredClockKhz;
    unsigned int measuredVolt = g_app.xbarMeasuredVoltageUv;
    char xbarTxt[16] = "---", sysTxt[16] = "---", videoTxt[16] = "---", voltTxt[16] = "---";
    if (measuredXbar) StringCchPrintfA(xbarTxt, 16, "%u MHz", measuredXbar / 1000);
    if (measuredSys) StringCchPrintfA(sysTxt, 16, "%u MHz", measuredSys / 1000);
    if (measuredVideo) StringCchPrintfA(videoTxt, 16, "%u MHz", measuredVideo / 1000);
    if (measuredVolt) StringCchPrintfA(voltTxt, 16, "%.2fV", (double)measuredVolt / 1000000.0);
    StringCchPrintfA(buf, 128, "Measured now: XBAR %s | SYS %s | VIDEO %s | MSVDD %s",
                     xbarTxt, sysTxt, videoTxt, voltTxt);
    SetWindowTextA(g_xbarDialog.hMeasuredLabel, buf);

    // Per-row live columns.
    StringCchPrintfA(buf, 32, "%+d MHz", xbarKhz / 1000);
    SetWindowTextA(g_xbarDialog.hXbarNowLabel, buf);
    if (measuredVolt > 0) {
        StringCchPrintfA(buf, 32, "%.2fV (%+d mV)", (double)measuredVolt / 1000000.0, xbarUv / 1000);
    } else {
        StringCchPrintfA(buf, 32, "%+d mV", xbarUv / 1000);
    }
    SetWindowTextA(g_xbarDialog.hMsvddNowLabel, buf);
    StringCchPrintfA(buf, 32, "%+d MHz", sysKhz / 1000);
    SetWindowTextA(g_xbarDialog.hSysNowLabel, buf);
    StringCchPrintfA(buf, 32, "%+d MHz", videoKhz / 1000);
    SetWindowTextA(g_xbarDialog.hVideoNowLabel, buf);
}

static void xbar_dialog_adopt_edit(int entered, int& value, bool& fromProfile,
    char (&text)[32]) {
    value = entered * 1000;
    fromProfile = false;
    StringCchPrintfA(text, ARRAY_COUNT(text), "%d", entered);
}

static bool xbar_dialog_commit(HWND hwnd) {
    char offsetBuf[64] = {};
    char msvddBuf[64] = {};
    GetWindowTextA(g_xbarDialog.hOffsetEdit, offsetBuf, 64);
    GetWindowTextA(g_xbarDialog.hMsvddEdit, msvddBuf, 64);
    trim_ascii(offsetBuf);
    trim_ascii(msvddBuf);
    if (!offsetBuf[0]) StringCchCopyA(offsetBuf, 64, "0");
    if (!msvddBuf[0]) StringCchCopyA(msvddBuf, 64, "0");
    int offsetMhz = 0;
    int msvddMv = 0;
    if (!parse_int_strict(offsetBuf, &offsetMhz)) {
        gc_message_box(hwnd, "Invalid XBAR clock offset. Use integer MHz.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    if (!parse_int_strict(msvddBuf, &msvddMv)) {
        gc_message_box(hwnd, "Invalid XBAR voltage offset. Use integer mV.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    if (offsetMhz < -1000 || offsetMhz > 1000) {
        gc_message_box(hwnd, "XBAR clock offset must be between -1000 and 1000 MHz.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    if (msvddMv < -100 || msvddMv > 100) {
        gc_message_box(hwnd, "XBAR voltage offset must be between -100 and 100 mV.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    char sysBuf[64] = {};
    GetWindowTextA(g_xbarDialog.hSysEdit, sysBuf, 64);
    trim_ascii(sysBuf);
    if (!sysBuf[0]) StringCchCopyA(sysBuf, 64, "0");
    int sysMhz = 0;
    if (!parse_int_strict(sysBuf, &sysMhz)) {
        gc_message_box(hwnd, "Invalid SYS clock offset. Use integer MHz.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    if (sysMhz < -1000 || sysMhz > 1000) {
        gc_message_box(hwnd, "SYS clock offset must be between -1000 and 1000 MHz.", "Green Curve", MB_OK | MB_ICONERROR);
        return false;
    }
    int videoMhz = 0;
    const bool videoEnabled = g_xbarDialog.hVideoEdit && IsWindowEnabled(g_xbarDialog.hVideoEdit);
    if (videoEnabled) {
        char videoBuf[64] = {};
        GetWindowTextA(g_xbarDialog.hVideoEdit, videoBuf, 64);
        trim_ascii(videoBuf);
        if (!videoBuf[0]) StringCchCopyA(videoBuf, 64, "0");
        if (!parse_int_strict(videoBuf, &videoMhz)) {
            gc_message_box(hwnd, "Invalid VIDEO clock offset. Use integer MHz.", "Green Curve", MB_OK | MB_ICONERROR);
            return false;
        }
        if (videoMhz < -1000 || videoMhz > 1000) {
            gc_message_box(hwnd, "VIDEO clock offset must be between -1000 and 1000 MHz.", "Green Curve", MB_OK | MB_ICONERROR);
            return false;
        }
    }

    // Write into draft and gui fields. This marks the editor dirty and makes
    // the Advanced button show pending orange until the user presses Apply.
    const bool xbarChanged = offsetMhz != g_xbarDialog.shownXbarMHz;
    const bool msvddChanged = msvddMv != g_xbarDialog.shownMsvddMv;
    const bool sysChanged = g_app.sysClkProbeValid && sysMhz != g_xbarDialog.shownSysMHz;
    const bool videoChanged = videoEnabled && videoMhz != g_xbarDialog.shownVideoMHz;
    if (!xbarChanged && !msvddChanged && !sysChanged && !videoChanged) return true;
    g_app.guiHasUserModifiedValues = true;
    set_gui_state_dirty(true);
    if (xbarChanged) xbar_dialog_adopt_edit(offsetMhz, g_app.guiXbarOffsetKhz,
        g_app.guiXbarOffsetFromProfileLoad, g_app.guiDraft.xbarOffsetText);
    if (msvddChanged) xbar_dialog_adopt_edit(msvddMv, g_app.guiXbarMsvddOffsetUv,
        g_app.guiXbarMsvddOffsetFromProfileLoad, g_app.guiDraft.xbarMsvddOffsetText);
    if (sysChanged) xbar_dialog_adopt_edit(sysMhz, g_app.guiSysClkOffsetKhz,
        g_app.guiSysClkOffsetFromProfileLoad, g_app.guiDraft.sysClkOffsetText);
    if (videoChanged) xbar_dialog_adopt_edit(videoMhz, g_app.guiVideoClkOffsetKhz,
        g_app.guiVideoClkOffsetFromProfileLoad, g_app.guiDraft.videoClkOffsetText);
    debug_log("advanced editor: committed edited fields xbar=%d msvdd=%d sys=%d video=%d\n",
        xbarChanged ? 1 : 0, msvddChanged ? 1 : 0, sysChanged ? 1 : 0, videoChanged ? 1 : 0);
    gui_pending_changes_refresh();
    return true;
}

static void xbar_draw_button(const DRAWITEMSTRUCT* dis) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    bool focused = (dis->itemState & ODS_FOCUS) != 0;
    HFONT controlFont = dis->hwndItem ? (HFONT)SendMessageA(dis->hwndItem, WM_GETFONT, 0, 0) : nullptr;
    HFONT oldFont = (HFONT)SelectObject(hdc, controlFont ? controlFont : get_ui_font());
    HBRUSH bg = CreateSolidBrush(COL_BG);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);
    SetBkMode(hdc, TRANSPARENT);
    COLORREF fill = disabled ? COL_BUTTON_DISABLED : (pressed ? COL_BUTTON_PRESSED : COL_BUTTON);
    HBRUSH fillBr = CreateSolidBrush(fill);
    FillRect(hdc, &rc, fillBr);
    DeleteObject(fillBr);
    COLORREF border = disabled ? COL_DISABLED_BORDER : COL_BUTTON_BORDER;
    HPEN borderPen = CreatePen(PS_SOLID, 1, border);
    HPEN oldPen = (HPEN)SelectObject(hdc, borderPen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldBrush);
    DeleteObject(SelectObject(hdc, oldPen));
    char text[64] = {};
    GetWindowTextA(dis->hwndItem, text, 64);
    RECT textRc = rc;
    if (pressed) OffsetRect(&textRc, 0, 1);
    SetTextColor(hdc, disabled ? COL_LABEL : COL_BUTTON_LABEL);
    DrawTextA(hdc, text, -1, &textRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (focused) {
        RECT focus = rc;
        InflateRect(&focus, -3, -3);
        DrawFocusRect(hdc, &focus);
    }
    SelectObject(hdc, oldFont);
}

static LRESULT CALLBACK XbarDialogProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        apply_system_titlebar_theme(hwnd);
        allow_dark_mode_for_window(hwnd);
        SetTimer(hwnd, XBAR_LIVE_TIMER_ID, 1000, nullptr);
        return 0;
    }
    case WM_TIMER:
        if (wParam == XBAR_LIVE_TIMER_ID) xbar_dialog_update_live_values();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, XBAR_LIVE_TIMER_ID);
        if (g_xbarDialog.hEditBrush) { DeleteObject(g_xbarDialog.hEditBrush); g_xbarDialog.hEditBrush = nullptr; }
        if (g_xbarDialog.hBgBrush) { DeleteObject(g_xbarDialog.hBgBrush); g_xbarDialog.hBgBrush = nullptr; }
        if (g_xbarDialog.hInputBrush) { DeleteObject(g_xbarDialog.hInputBrush); g_xbarDialog.hInputBrush = nullptr; }
        if (g_xbarDialog.hwnd == hwnd) {
            g_xbarDialog.hwnd = nullptr;
            g_xbarDialog.active = false;
            if (g_app.hMainWnd) {
                EnableWindow(g_app.hMainWnd, TRUE);
                SetForegroundWindow(g_app.hMainWnd);
            }
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, COL_LABEL);
        SetBkColor(hdc, COL_BG);
        if (!g_xbarDialog.hBgBrush) g_xbarDialog.hBgBrush = CreateSolidBrush(COL_BG);
        return (LRESULT)g_xbarDialog.hBgBrush;
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, COL_TEXT);
        SetBkColor(hdc, COL_INPUT);
        if (!g_xbarDialog.hInputBrush) g_xbarDialog.hInputBrush = CreateSolidBrush(COL_INPUT);
        return (LRESULT)g_xbarDialog.hInputBrush;
    }
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, COL_TEXT);
        SetBkColor(hdc, COL_BG);
        if (!g_xbarDialog.hBgBrush) g_xbarDialog.hBgBrush = CreateSolidBrush(COL_BG);
        return (LRESULT)g_xbarDialog.hBgBrush;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT* dis = (const DRAWITEMSTRUCT*)lParam;
        if (dis && dis->CtlType == ODT_BUTTON) {
            if (dis->CtlID == XBAR_OK_BTN_ID || dis->CtlID == XBAR_CANCEL_BTN_ID || dis->CtlID == XBAR_RESET_BTN_ID) {
                xbar_draw_button(dis);
                return TRUE;
            }
        }
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case XBAR_OK_BTN_ID:
            if (HIWORD(wParam) == BN_CLICKED) {
                if (xbar_dialog_commit(hwnd)) {
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            break;
        case XBAR_CANCEL_BTN_ID:
            if (HIWORD(wParam) == BN_CLICKED) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case XBAR_RESET_BTN_ID:
            if (HIWORD(wParam) == BN_CLICKED) {
                begin_programmatic_edit_update();
                SetWindowTextA(g_xbarDialog.hOffsetEdit, "0");
                SetWindowTextA(g_xbarDialog.hMsvddEdit, "0");
                if (g_xbarDialog.hSysEdit) SetWindowTextA(g_xbarDialog.hSysEdit, "0");
                if (g_xbarDialog.hVideoEdit) SetWindowTextA(g_xbarDialog.hVideoEdit, "0");
                end_programmatic_edit_update();
                return 0;
            }
            break;
        default:
            // The dialog owns only these three command IDs; native edit/control
            // notifications fall through to DefWindowProcA.
            break;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(COL_BG);
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static void open_xbar_dialog() {
    if (g_xbarDialog.hwnd) {
        ShowWindow(g_xbarDialog.hwnd, SW_SHOW);
        SetForegroundWindow(g_xbarDialog.hwnd);
        xbar_dialog_sync_controls();
        return;
    }
    // Register the window class once per process. Re-registering an existing
    // class fails harmlessly, but a flag keeps every open deterministic and
    // lets a genuine first-registration failure fail loudly.
    static bool xbarDialogClassRegistered = false;
    if (!xbarDialogClassRegistered) {
        WNDCLASSEXA wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = XbarDialogProc;
        wc.hInstance = g_app.hInst;
        wc.lpszClassName = XBAR_DIALOG_CLASS;
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        if (!RegisterClassExA(&wc)) {
            debug_log("xbar dialog: RegisterClassExA failed (error %lu)\n",
                      GetLastError());
            return;
        }
        xbarDialogClassRegistered = true;
    }

    // dlgW/dlgH below are CLIENT coordinates.  CreateWindowExA takes the outer
    // frame size; passing the client height directly cut off the bottom row by
    // exactly the caption plus border.
    int clientW = dp(540);
    int clientH = dp(388);
    const DWORD dialogStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD dialogExStyle = WS_EX_DLGMODALFRAME;
    SIZE outerSize = adjusted_window_size_for_client(
        clientW, clientH, dialogStyle, dialogExStyle);
    RECT work = {};
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + (work.right - work.left - (int)outerSize.cx) / 2;
    int y = work.top + (work.bottom - work.top - (int)outerSize.cy) / 2;

    // Disable main window while dialog is open (modal-like) to match license dialog behavior.
    if (g_app.hMainWnd) EnableWindow(g_app.hMainWnd, FALSE);

    g_xbarDialog.hwnd = CreateWindowExA(
        dialogExStyle, XBAR_DIALOG_CLASS, "Advanced",
        dialogStyle,
        x, y, (int)outerSize.cx, (int)outerSize.cy,
        g_app.hMainWnd, nullptr, g_app.hInst, nullptr);
    if (!g_xbarDialog.hwnd) {
        if (g_app.hMainWnd) EnableWindow(g_app.hMainWnd, TRUE);
        return;
    }
    g_xbarDialog.active = true;
    HFONT hFont = get_ui_font();

    // Labels and edits
    int margin = dp(16);
    int labelW = dp(170);
    int editW = dp(80);
    int rowH = dp(22);
    int y0 = dp(16);

    HWND lblOffset = CreateWindowExA(0, "STATIC", "XBAR Clock Offset (MHz):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y0 + dp(2), labelW, dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_CURRENT_LABEL_ID, g_app.hInst, nullptr);
    g_xbarDialog.hXbarNowLabel = CreateWindowExA(0, "STATIC", "---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin + labelW + dp(8) + editW + dp(10), y0 + dp(2),
        clientW - margin*2 - labelW - editW - dp(18), dp(18),
        g_xbarDialog.hwnd, nullptr, g_app.hInst, nullptr);
    g_xbarDialog.hOffsetEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "0",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        margin + labelW + dp(8), y0, editW, rowH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_OFFSET_EDIT_ID, g_app.hInst, nullptr);

    int y1 = y0 + rowH + dp(12);
    HWND lblMsvdd = CreateWindowExA(0, "STATIC", "XBAR Voltage Offset (mV):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y1 + dp(2), labelW, dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_HINT_LABEL_ID, g_app.hInst, nullptr);
    g_xbarDialog.hMsvddEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "0",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        margin + labelW + dp(8), y1, editW, rowH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_MSVDD_EDIT_ID, g_app.hInst, nullptr);
    g_xbarDialog.hMsvddNowLabel = CreateWindowExA(0, "STATIC", "---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin + labelW + dp(8) + editW + dp(10), y1 + dp(2),
        clientW - margin*2 - labelW - editW - dp(18), dp(18),
        g_xbarDialog.hwnd, nullptr, g_app.hInst, nullptr);


    int y2 = y1 + rowH + dp(12);
    HWND lblSys = CreateWindowExA(0, "STATIC", "SYS Clock Offset (MHz):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y2 + dp(2), labelW, dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_HINT_LABEL_ID, g_app.hInst, nullptr);
    g_xbarDialog.hSysEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "0",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        margin + labelW + dp(8), y2, editW, rowH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_SYS_EDIT_ID, g_app.hInst, nullptr);
    g_xbarDialog.hSysNowLabel = CreateWindowExA(0, "STATIC", "---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin + labelW + dp(8) + editW + dp(10), y2 + dp(2),
        clientW - margin*2 - labelW - editW - dp(18), dp(18),
        g_xbarDialog.hwnd, nullptr, g_app.hInst, nullptr);
    (void)lblSys;

    int y2b = y2 + rowH + dp(12);
    HWND lblVideo = CreateWindowExA(0, "STATIC", "Video Clock Offset (MHz):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y2b + dp(2), labelW + dp(30), dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_HINT_LABEL_ID, g_app.hInst, nullptr);
    g_xbarDialog.hVideoEdit = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", "0",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        margin + labelW + dp(38), y2b, editW, rowH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_VIDEO_EDIT_ID, g_app.hInst, nullptr);
    g_xbarDialog.hVideoNowLabel = CreateWindowExA(0, "STATIC", "---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin + labelW + dp(8) + editW + dp(10) + dp(30), y2b + dp(2),
        clientW - margin*2 - labelW - editW - dp(48), dp(18),
        g_xbarDialog.hwnd, nullptr, g_app.hInst, nullptr);

    int y3 = y2b + rowH + dp(16);
    g_xbarDialog.hCurrentLabel = CreateWindowExA(0, "STATIC", "Current: ---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y3, clientW - margin*2, dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_CURRENT_LABEL_ID, g_app.hInst, nullptr);
    int y3b = y3 + dp(20);
    g_xbarDialog.hMeasuredLabel = CreateWindowExA(0, "STATIC", "Measured XBAR: ---",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        margin, y3b, clientW - margin*2, dp(18),
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_MEASURED_LABEL_ID, g_app.hInst, nullptr);

    int y4 = y3b + dp(24);
    const char* hintLines[] = {
        "Requires driver support. Background service required.",
        "Clock offset moves the XBAR domain; voltage offset",
        "adjusts its MSVDD rail. Start with small values",
        "(e.g. +50 MHz / +10 mV) and test stability.",
        "Click Apply Changes in the main window to apply.",
    };
    for (int i = 0; i < 5; i++) {
        HWND hintLbl = CreateWindowExA(0, "STATIC", hintLines[i],
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            margin, y4 + i*dp(16), clientW - margin*2, dp(16),
            g_xbarDialog.hwnd, nullptr, g_app.hInst, nullptr);
        if (hintLbl) SendMessageA(hintLbl, WM_SETFONT, (WPARAM)hFont, TRUE);
    }

    // Buttons at bottom
    int btnW = dp(80);
    int btnH = dp(26);
    int btnY = clientH - dp(48);
    g_xbarDialog.hOkBtn = CreateWindowExA(0, "BUTTON", "OK",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        clientW - margin - btnW*2 - dp(8), btnY, btnW, btnH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_OK_BTN_ID, g_app.hInst, nullptr);
    g_xbarDialog.hCancelBtn = CreateWindowExA(0, "BUTTON", "Cancel",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        clientW - margin - btnW, btnY, btnW, btnH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_CANCEL_BTN_ID, g_app.hInst, nullptr);
    g_xbarDialog.hResetBtn = CreateWindowExA(0, "BUTTON", "Reset",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        margin, btnY, btnW, btnH,
        g_xbarDialog.hwnd, (HMENU)(INT_PTR)XBAR_RESET_BTN_ID, g_app.hInst, nullptr);

    // Apply fonts
    HWND ctrls[] = { lblOffset, g_xbarDialog.hOffsetEdit, lblMsvdd, g_xbarDialog.hMsvddEdit,
        lblSys, g_xbarDialog.hSysEdit, lblVideo, g_xbarDialog.hVideoEdit,
        g_xbarDialog.hXbarNowLabel, g_xbarDialog.hMsvddNowLabel, g_xbarDialog.hSysNowLabel, g_xbarDialog.hVideoNowLabel,
        g_xbarDialog.hCurrentLabel, g_xbarDialog.hMeasuredLabel, g_xbarDialog.hOkBtn, g_xbarDialog.hCancelBtn, g_xbarDialog.hResetBtn };
    for (HWND c : ctrls) if (c) SendMessageA(c, WM_SETFONT, (WPARAM)hFont, TRUE);

    // Hint lines fonts
    // Apply to all static children (already covered for labels; hint lines will inherit via parent font enumeration)
    // Ensure edits are styled like other inputs (border etc.)
    if (g_xbarDialog.hOffsetEdit) style_input_control(g_xbarDialog.hOffsetEdit);
    if (g_xbarDialog.hMsvddEdit) style_input_control(g_xbarDialog.hMsvddEdit);
    if (g_xbarDialog.hSysEdit) style_input_control(g_xbarDialog.hSysEdit);
    if (g_xbarDialog.hVideoEdit) style_input_control(g_xbarDialog.hVideoEdit);

    xbar_dialog_sync_controls();
    ShowWindow(g_xbarDialog.hwnd, SW_SHOW);
    SetForegroundWindow(g_xbarDialog.hwnd);
    UpdateWindow(g_xbarDialog.hwnd);
}
