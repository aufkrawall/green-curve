// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The window thread's announcement of a fan the service handed back (protocol
// v39 ServiceFanFault, fan_fault_notice_policy.h).  Called after each READY
// adoption, after the automatic-restore notice, so the fan -- the one domain
// that is unsafe without a controller -- has the last word on the status line.
#ifndef GREEN_CURVE_GUI_FAN_FAULT_NOTICE_H
#define GREEN_CURVE_GUI_FAN_FAULT_NOTICE_H

#include "gui_auto_restore_notice.h"
#include "fan_fault_notice_policy.h"
#include "fan_heat_notice_policy.h"

// Window thread only.  A notice composed before the tray icon exists waits for
// it, like the automatic-restore balloon.
static GcFanFaultObserver g_guiFanFaultObserver = {};
static GcFanHeatObserver g_guiFanHeatObserver = {};
// One each: neither may drop or replace the other while it waits.
struct GuiFanBalloon {
    bool pending;
    char title[64];
    char body[256];
};
static GuiFanBalloon g_guiFanFaultBalloon = {};
static GuiFanBalloon g_guiFanHeatBalloon = {};

static void gui_fan_flush_balloon(GuiFanBalloon* balloon, const char* what) {
    if (!balloon->pending || !g_app.trayIconAdded) return;
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_app.hMainWnd;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    // Audible on purpose: unlike a paused automation, this is about cooling.
    nid.dwInfoFlags = NIIF_WARNING;
    StringCchCopyA(nid.szInfoTitle, ARRAY_COUNT(nid.szInfoTitle), balloon->title);
    StringCchCopyA(nid.szInfo, ARRAY_COUNT(nid.szInfo), balloon->body);
    if (Shell_NotifyIconA(NIM_MODIFY, &nid)) {
        balloon->pending = false;
        debug_log("GUI: %s tray notice shown\n", what);
    } else {
        debug_log_on_change("GUI: %s tray notice refused by the shell (error %lu); will retry\n",
                            what, GetLastError());
    }
}

static void gui_announce_fan_fault() {
    const ServiceFanFault* fault = &g_app.serviceFanFault;
    if (gc_fan_fault_observe(&g_guiFanFaultObserver, fault)) {
        char status[256] = {};
        if (gc_fan_fault_compose(fault, status, sizeof(status),
                g_guiFanFaultBalloon.title, sizeof(g_guiFanFaultBalloon.title),
                g_guiFanFaultBalloon.body, sizeof(g_guiFanFaultBalloon.body))) {
            debug_log("GUI: fan fault notice (kind=%s serial=%u fan=%u pct=%u handback=%s tray=%d): %s\n",
                gc_fan_fault_kind_name(fault->kind), (unsigned int)fault->serial,
                (unsigned int)fault->fanIndex, (unsigned int)fault->commandedPercent,
                gc_fan_fault_handback_name(fault->handback),
                g_app.trayIconAdded ? 1 : 0, status);
            set_profile_status_text("%s", status);
            g_guiFanFaultBalloon.pending = true;
        }
    } else if (fault->kind == SERVICE_FAN_FAULT_NONE) {
        // Cleared by an Apply or Reset: a balloon still waiting is no longer true.
        g_guiFanFaultBalloon.pending = false;
    }
    // Critically hot while the user's own setting holds the fan down.  The
    // setting stays; saying so is the point (fan_heat_notice_policy.h).
    GcFanHeatInput heat = {};
    heat.gpu = gc_fan_heat_gpu_key(g_app.selectedGpu);
    heat.temperatureValid = g_app.gpuTemperatureValid;
    heat.temperatureC = g_app.gpuTemperatureC;
    heat.fanMode = g_app.activeFanMode;
    heat.faultPublished = fault->kind != SERVICE_FAN_FAULT_NONE;
    heat.fanCount = g_app.fanCount;
    heat.fanMinPct = g_app.fanMinPct;
    heat.fanMaxPct = g_app.fanMaxPct;
    heat.fixedPercent = g_app.activeFanFixedPercent;
    heat.curve = &g_app.activeFanCurve;
    if (gc_fan_heat_observe(&g_guiFanHeatObserver, heat)) {
        char status[256] = {};
        gc_fan_heat_compose(heat, status, sizeof(status),
            g_guiFanHeatBalloon.title, sizeof(g_guiFanHeatBalloon.title),
            g_guiFanHeatBalloon.body, sizeof(g_guiFanHeatBalloon.body));
        debug_log("GUI: fan heat notice (temp=%d mode=%d setting=%d%% tray=%d)\n",
            heat.temperatureC, heat.fanMode, gc_fan_heat_limited_percent(heat),
            g_app.trayIconAdded ? 1 : 0);
        set_profile_status_text("%s", status);
        g_guiFanHeatBalloon.pending = true;
    } else if (!g_guiFanHeatObserver.active) {
        g_guiFanHeatBalloon.pending = false;  // cooled down, or a new setting
    }
    gui_fan_flush_balloon(&g_guiFanHeatBalloon, "fan heat");
    gui_fan_flush_balloon(&g_guiFanFaultBalloon, "fan fault");  // the last word
}

#endif // GREEN_CURVE_GUI_FAN_FAULT_NOTICE_H
