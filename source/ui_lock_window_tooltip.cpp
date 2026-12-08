// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Hover text for the lock checkboxes: how the tri-state lock works, plus the
// clocks that point can be flattened or pinned at on this GPU, so a lock is
// chosen from a known range instead of by trial Apply.  Included from
// ui_main_window.cpp after the context menus (lock_index_from_hwnd).
//
// The text is built when the tooltip asks for it (TTN_GETDISPINFO, registered
// with LPSTR_TEXTCALLBACK in create_lock_tooltips()), never per snapshot.  The
// window comes from curve_anchor_window_khz() over the GUI's thermally aligned
// stock-base estimate (vf_stock_base_policy.h), the advertised VF range and the
// flatten depth the service published (vf_tail_floor_runtime.h).  It is an
// estimate for choosing; Apply still plans over a fresh read.

#include "curve_plan_suggestion.h"

static const char kLockTipHowTo[] =
    "Lock this point's GPU clock.\r\n"
    "Left-click cycles: off -> flatten -> pin.\r\n"
    "Right-click to choose the mode directly.\r\n"
    "Flatten (check) caps the tail; Pin (dot) hard-locks via NVML.";

static char s_lockTipText[768] = {};

GC_NOINLINE static void gui_lock_tooltip_window_text(int vi, char* out, size_t outSize) {
    out[0] = 0;
    if (vi < 0 || vi >= g_app.numVisible || !g_app.loaded) return;
    const int ci = g_app.visibleMap[vi];
    if (ci < 0 || ci >= VF_NUM_POINTS ||
        vf_point_target_status(g_app.vfFloorBinding.floor, g_app.curve, ci) != VF_POINT_TARGET_OK)
        return;
    long long baseKHz[VF_NUM_POINTS] = {};
    for (int i = 0; i < VF_NUM_POINTS; ++i) baseKHz[i] = curve_stock_base_khz_for_point(i);
    const VfOffsetRange range = vf_offset_range_current();
    const int tailFloorKHz = vf_tail_floor_current_khz();  // no I/O on hover
    CurveAnchorWindow w = curve_anchor_window_khz(baseKHz, g_app.curve,
        g_app.vfFloorBinding.floor.graphicsEnd, ci, range.minKHz, range.maxKHz, tailFloorKHz);
    // Over a curve that carries offsets (or a separate scalar offset) the base
    // is an estimate: keep the estimate margin, and distinguish an aligned
    // stock-snapshot base from an interpolated/scalar-shifted one.
    w.estimated = (g_app.stockBaseEstimate.valid && g_app.stockBaseEstimate.shaped) ||
        g_app.gpuClockOffsetkHz != 0;
    w.interpolated = w.estimated &&
        (g_app.gpuClockOffsetkHz != 0 ||
         (g_app.stockBaseEstimate.valid && g_app.stockBaseEstimate.guessed[ci]));
    curve_anchor_window_describe(w, g_app.curve[ci].volt_uV, out, outSize);
    debug_log_on_change("lock tooltip: ci=%d base=%lld kHz range=%d..%d tailFloor=%d kHz"
                        " measured=%d estimated=%d interpolated=%d flattenLow=%lld high=%lld kHz\n",
        ci, baseKHz[ci], range.minKHz, range.maxKHz, tailFloorKHz, w.tailMeasured ? 1 : 0,
        w.estimated ? 1 : 0, w.interpolated ? 1 : 0, w.flattenLowKHz, w.highKHz);
}

// WM_NOTIFY from the lock tooltip.  Returns true when handled.
GC_NOINLINE static bool gui_lock_tooltip_notify(LPARAM lParam) {
    const NMHDR* hdr = (const NMHDR*)lParam;
    if (!hdr || !g_app.hLockTooltip || hdr->hwndFrom != g_app.hLockTooltip ||
        hdr->code != TTN_GETDISPINFOA) return false;
    NMTTDISPINFOA* info = (NMTTDISPINFOA*)lParam;
    const int vi = lock_index_from_hwnd((HWND)info->hdr.idFrom);
    char window[384] = {};
    gui_lock_tooltip_window_text(vi, window, sizeof(window));
    StringCchCopyA(s_lockTipText, ARRAY_COUNT(s_lockTipText), kLockTipHowTo);
    if (window[0]) {
        StringCchCatA(s_lockTipText, ARRAY_COUNT(s_lockTipText), "\r\n\r\n");
        StringCchCatA(s_lockTipText, ARRAY_COUNT(s_lockTipText), window);
    }
    info->lpszText = s_lockTipText;
    info->hinst = nullptr;
    return true;
}
