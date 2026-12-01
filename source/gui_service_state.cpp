// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// Main-thread reducer/application layer for protocol-v12 service envelopes.
// This is the only runtime path that turns service responses into AppData/HWND
// state.  The service-I/O worker above posts immutable completions here.

#include "gui_draft_policy.h"
#include "gui_draft_desired_policy.h"
#include "gui_service_io_queue_policy.h"
#include "gui_service_resync_policy.h"
#include "gui_fan_fault_notice.h"  // includes gui_auto_restore_notice.h

static bool g_guiRenderTransactionActive = false;
static bool g_guiRebuildPreserveDraft = false;

static const char* gui_service_phase_name(GuiServicePhase phase) {
    switch (phase) {
        case GUI_SERVICE_DISCONNECTED: return "disconnected";
        case GUI_SERVICE_SYNCING: return "syncing";
        case GUI_SERVICE_DEVICE_MISSING: return "device missing";
        case GUI_SERVICE_RECOVERING: return "recovering";
        case GUI_SERVICE_DEGRADED: return "degraded";
        case GUI_SERVICE_READY: return "ready";
        default: return "unknown";
    }
}

static const char* gui_service_envelope_decision_name(
    GuiServiceEnvelopeDecision decision) {
    switch (decision) {
        case GUI_SERVICE_ENVELOPE_ACCEPTED: return "accepted";
        case GUI_SERVICE_ENVELOPE_REJECTED_CONNECTION: return "old connection";
        case GUI_SERVICE_ENVELOPE_REJECTED_INSTANCE: return "retired instance";
        case GUI_SERVICE_ENVELOPE_REJECTED_GENERATION: return "old GPU generation";
        case GUI_SERVICE_ENVELOPE_REJECTED_REVISION: return "old revision";
        case GUI_SERVICE_ENVELOPE_REJECTED_INVALID: return "invalid envelope";
        default: return "unknown decision";
    }
}

static bool gui_gpu_identity_equal(const GpuAdapterInfo* a,
    const GpuAdapterInfo* b) {
    if (!a || !b || !a->valid || !b->valid) return false;
    return a->deviceId == b->deviceId &&
        a->subSystemId == b->subSystemId &&
        a->pciRevisionId == b->pciRevisionId &&
        a->extDeviceId == b->extDeviceId &&
        a->pciDomain == b->pciDomain &&
        a->pciBus == b->pciBus &&
        a->pciDevice == b->pciDevice &&
        a->pciFunction == b->pciFunction;
}

static gc_u64 gui_render_topology_signature() {
    gc_u64 hash = g_app.guiServiceModel.topologySignature;
    if (!hash) hash = 1469598103934665603ULL;
    hash = service_state_hash_u32(hash, (gc_u32)g_app.numVisible);
    for (int vi = 0; vi < g_app.numVisible && vi < VF_NUM_POINTS; ++vi)
        hash = service_state_hash_u32(hash, (gc_u32)g_app.visibleMap[vi]);
    return hash ? hash : 1;
}

static void gui_draft_bind_current_ready_state() {
    g_app.guiDraft.gpu = g_app.selectedGpu;
    g_app.guiDraft.topologySignature = gui_render_topology_signature();
    g_app.guiDraft.attached = g_app.selectedGpu.valid &&
        gui_service_model_ready(&g_app.guiServiceModel);
    g_app.guiDraft.detached = false;
}

static void gui_draft_capture_clean_projection() {
    gui_editor_base_clear_typed();
    memset(g_app.guiDraft.curveMHz, 0, sizeof(g_app.guiDraft.curveMHz));
    memset(g_app.guiDraft.curveValueValid, 0,
        sizeof(g_app.guiDraft.curveValueValid));
    memset(g_app.guiDraft.curveText, 0, sizeof(g_app.guiDraft.curveText));
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        int ci = g_app.visibleMap[vi];
        if (ci < 0 || ci >= VF_NUM_POINTS) continue;
        unsigned int value = g_app.appliedCurveMHz[ci];
        if (!value) value = displayed_curve_mhz(g_app.curve[ci].freq_kHz);
        if (!value) continue;
        g_app.guiDraft.curveMHz[ci] = value;
        g_app.guiDraft.curveValueValid[ci] = true;
        StringCchPrintfA(g_app.guiDraft.curveText[ci],
            ARRAY_COUNT(g_app.guiDraft.curveText[ci]), "%u", value);
    }
    StringCchPrintfA(g_app.guiDraft.gpuOffsetText,
        ARRAY_COUNT(g_app.guiDraft.gpuOffsetText), "%d",
        g_app.guiGpuOffsetMHz);
    StringCchPrintfA(g_app.guiDraft.gpuOffsetExcludeLowText,
        ARRAY_COUNT(g_app.guiDraft.gpuOffsetExcludeLowText), "%d",
        g_app.guiGpuOffsetExcludeLowCount);
    StringCchPrintfA(g_app.guiDraft.memOffsetText,
        ARRAY_COUNT(g_app.guiDraft.memOffsetText), "%d",
        g_app.guiMemOffsetMHz);
    StringCchPrintfA(g_app.guiDraft.powerLimitText,
        ARRAY_COUNT(g_app.guiDraft.powerLimitText), "%d",
        g_app.guiPowerLimitPct);
    StringCchPrintfA(g_app.guiDraft.fanFixedText,
        ARRAY_COUNT(g_app.guiDraft.fanFixedText), "%d",
        g_app.guiFanFixedPercent);
    StringCchPrintfA(g_app.guiDraft.xbarOffsetText,
        ARRAY_COUNT(g_app.guiDraft.xbarOffsetText), "%d",
        g_app.guiXbarOffsetKhz / 1000);
    StringCchPrintfA(g_app.guiDraft.xbarMsvddOffsetText,
        ARRAY_COUNT(g_app.guiDraft.xbarMsvddOffsetText), "%d",
        g_app.guiXbarMsvddOffsetUv / 1000);
    StringCchPrintfA(g_app.guiDraft.sysClkOffsetText,
        ARRAY_COUNT(g_app.guiDraft.sysClkOffsetText), "%d",
        g_app.guiSysClkOffsetKhz / 1000);
    StringCchPrintfA(g_app.guiDraft.videoClkOffsetText,
        ARRAY_COUNT(g_app.guiDraft.videoClkOffsetText), "%d",
        g_app.guiVideoClkOffsetKhz / 1000);
    gui_draft_bind_current_ready_state();
}

static void gui_draft_begin_user_edit() {
    if (gui_state_dirty()) return;
    gui_draft_capture_clean_projection();
    debug_log("GUI draft: began for topology=%llu GPU=%04X:%02X:%02X.%u\n",
        (unsigned long long)g_app.guiDraft.topologySignature,
        g_app.selectedGpu.pciDomain, g_app.selectedGpu.pciBus,
        g_app.selectedGpu.pciDevice, g_app.selectedGpu.pciFunction);
}

static void gui_draft_capture_curve_value(int ci, const char* text) {
    if (ci < 0 || ci >= VF_NUM_POINTS) return;
    gui_draft_begin_user_edit();
    int value = 0;
    bool valid = text && parse_int_strict(text, &value) && value > 0;
    g_app.guiDraft.curveValueValid[ci] = valid;
    g_app.guiDraft.curveMHz[ci] = valid ? (unsigned int)value : 0;
    StringCchCopyA(g_app.guiDraft.curveText[ci],
        ARRAY_COUNT(g_app.guiDraft.curveText[ci]), text ? text : "");
    // Every genuine editor edit funnels through here and gui_draft_capture_text,
    // so this is the one place F-PENDING has to re-evaluate for typed input.
    gui_pending_changes_refresh();
}

static void gui_draft_capture_text(char* destination,
    size_t destinationCount, const char* text) {
    gui_draft_begin_user_edit();
    if (!destination || destinationCount == 0) return;
    StringCchCopyA(destination, destinationCount, text ? text : "");
    gui_pending_changes_refresh();
}

static void gui_draft_capture_desired(const DesiredSettings* desired) {
    if (!desired) return;
    gui_draft_begin_user_edit();
    if (!g_app.guiDraft.gpu.valid) {
        g_app.guiDraft.pendingDesired = *desired;
        g_app.guiDraft.pendingDesiredValid = true;
    }
    // Explicit points AND the lock anchor at the lock's target: Apply reads
    // the lock target from the draft's anchor (gui_draft_desired_policy.h).
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        bool fromLock = false;
        const unsigned int mhz = resolved_desired_point_mhz_for_gui(desired, ci, &fromLock);
        if (!mhz) continue;
        if (fromLock && desired->lockCi == ci && g_app.guiDraft.curveMHz[ci] != mhz) {
            debug_log("GUI draft: lock anchor ci=%d set to the record's lock %u MHz (was %u%s)\n",
                ci, mhz, g_app.guiDraft.curveMHz[ci],
                desired->hasCurvePoint[ci] ? ", explicit point" : ", live/applied projection");
        }
        g_app.guiDraft.curveValueValid[ci] = true;
        g_app.guiDraft.curveMHz[ci] = mhz;
        StringCchPrintfA(g_app.guiDraft.curveText[ci],
            ARRAY_COUNT(g_app.guiDraft.curveText[ci]), "%u", mhz);
    }
    if (desired->hasGpuOffset) {
        StringCchPrintfA(g_app.guiDraft.gpuOffsetText,
            ARRAY_COUNT(g_app.guiDraft.gpuOffsetText), "%d",
            desired->gpuOffsetMHz);
        StringCchPrintfA(g_app.guiDraft.gpuOffsetExcludeLowText,
            ARRAY_COUNT(g_app.guiDraft.gpuOffsetExcludeLowText), "%d",
            desired->gpuOffsetExcludeLowCount);
    }
    if (desired->hasMemOffset)
        StringCchPrintfA(g_app.guiDraft.memOffsetText,
            ARRAY_COUNT(g_app.guiDraft.memOffsetText), "%d",
            desired->memOffsetMHz);
    if (desired->hasPowerLimit)
        StringCchPrintfA(g_app.guiDraft.powerLimitText,
            ARRAY_COUNT(g_app.guiDraft.powerLimitText), "%d",
            desired->powerLimitPct);
    if (desired->hasFan && desired->fanMode == FAN_MODE_FIXED)
        StringCchPrintfA(g_app.guiDraft.fanFixedText,
            ARRAY_COUNT(g_app.guiDraft.fanFixedText), "%d",
            desired->fanPercent);
    if (desired->hasXbarOffsetKhz)
        StringCchPrintfA(g_app.guiDraft.xbarOffsetText,
            ARRAY_COUNT(g_app.guiDraft.xbarOffsetText), "%d",
            desired->xbarOffsetKhz / 1000);
    if (desired->hasXbarMsvddOffsetUv)
        StringCchPrintfA(g_app.guiDraft.xbarMsvddOffsetText,
            ARRAY_COUNT(g_app.guiDraft.xbarMsvddOffsetText), "%d",
            desired->xbarMsvddOffsetUv / 1000);
    if (desired->hasSysClkOffsetKhz)
        StringCchPrintfA(g_app.guiDraft.sysClkOffsetText,
            ARRAY_COUNT(g_app.guiDraft.sysClkOffsetText), "%d",
            desired->sysClkOffsetKhz / 1000);
    if (desired->hasVideoClkOffsetKhz)
        StringCchPrintfA(g_app.guiDraft.videoClkOffsetText,
            ARRAY_COUNT(g_app.guiDraft.videoClkOffsetText), "%d",
            desired->videoClkOffsetKhz / 1000);
}

static void gui_draft_mark_clean() {
    gui_editor_base_reset("draft clean");
    g_app.guiDraft.detached = false;
    g_app.guiDraft.pendingDesiredValid = false;
    memset(&g_app.guiDraft.pendingDesired, 0,
        sizeof(g_app.guiDraft.pendingDesired));
    if (gui_service_model_ready(&g_app.guiServiceModel))
        gui_draft_capture_clean_projection();
    gui_pending_changes_refresh();
}

static void gui_draft_discard() {
    gui_editor_base_reset("draft discarded");
    set_gui_state_dirty(false);
    g_app.guiHasUserModifiedValues = false;
    g_app.loadedSharedSlot = 0;
    g_app.guiDraft.attached = false;
    g_app.guiDraft.detached = false;
    g_app.guiDraft.pendingDesiredValid = false;
    memset(&g_app.guiDraft.pendingDesired, 0,
        sizeof(g_app.guiDraft.pendingDesired));
    memset(&g_app.guiDraft.gpu, 0, sizeof(g_app.guiDraft.gpu));
    g_app.guiDraft.topologySignature = 0;
    memset(g_app.guiDraft.curveMHz, 0, sizeof(g_app.guiDraft.curveMHz));
    memset(g_app.guiDraft.curveValueValid, 0,
        sizeof(g_app.guiDraft.curveValueValid));
    memset(g_app.guiDraft.curveText, 0, sizeof(g_app.guiDraft.curveText));
    debug_log("GUI draft: explicitly discarded by user\n");
    gui_pending_changes_refresh();
}

static void gui_set_editor_enabled(bool ready) {
    gui_profile_tools_service_changed();
    // `ready` is supplied by the caller rather than re-derived, because the
    // phase-only render path deliberately forces it false.
    GuiServiceActionability actionable = gui_service_actionability_from_app();
    actionable.ready = ready;
    const bool allowLive = gui_service_capability_enabled(
        &actionable, GUI_SERVICE_CAP_EDITOR);
    const bool allowDraft = allowLive && !gui_profile_capture_active();
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        bool tailDisabled = g_app.lockedVi >= 0 && vi > g_app.lockedVi;
        if (g_app.hEditsMhz[vi])
            EnableWindow(g_app.hEditsMhz[vi],
                allowDraft && !tailDisabled ? TRUE : FALSE);
        if (g_app.hLocks[vi])
            EnableWindow(g_app.hLocks[vi],
                allowDraft && !tailDisabled ? TRUE : FALSE);
    }
    HWND liveControls[] = {
        g_app.hGpuOffsetEdit, g_app.hGpuOffsetExcludeLowEdit,
        g_app.hMemOffsetEdit, g_app.hPowerLimitEdit, g_app.hFanEdit,
        g_app.hFanModeCombo, g_app.hFanCurveBtn, g_app.hXbarAdvancedBtn,
    };
    for (HWND control : liveControls) {
        if (control) EnableWindow(control, allowDraft ? TRUE : FALSE);
    }
    if (g_app.hResetBtn) EnableWindow(g_app.hResetBtn, allowLive ? TRUE : FALSE);
    // Apply additionally needs something to apply (F-PENDING).  Reset stays
    // ungated: returning the GPU to stock is meaningful with a clean editor.
    if (g_app.hApplyBtn)
        EnableWindow(g_app.hApplyBtn,
            gui_pending_apply_button_enabled(allowDraft, gui_pending_summary())
                ? TRUE : FALSE);
    // Keep GPU selection available in READY, DEGRADED, and DEVICE_MISSING so
    // neither a detached draft nor a degraded target GPU traps the user.
    if (g_app.hGpuSelectCombo) {
        const GuiServicePhase phase = g_app.guiServiceModel.phase;
        const bool canSelectGpu = gpu_selector_combo_enabled(ready, g_app.backgroundServiceAvailable,
            phase == GUI_SERVICE_DEGRADED || phase == GUI_SERVICE_DEVICE_MISSING,
            g_app.adapterCount, g_app.configuredGpuSelectionUnresolved);
        EnableWindow(g_app.hGpuSelectCombo, canSelectGpu ? TRUE : FALSE);
    }
    if (g_app.hRefreshBtn) EnableWindow(g_app.hRefreshBtn, TRUE);
    // The profile row is gated on service reachability, not on readiness, so it
    // has to be re-projected here: this is the one function every phase change,
    // transport failure and READY adoption passes through. It reads only cached
    // state, so running on the non-READY retry cadence costs nothing.
    update_profile_action_buttons();
}

static void gui_project_attached_draft_to_controls() {
    begin_programmatic_edit_update();
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        int ci = g_app.visibleMap[vi];
        if (ci < 0 || ci >= VF_NUM_POINTS) continue;
        const char* curveText = g_app.guiDraft.curveText[ci];
        if (g_app.hEditsMhz[vi]) SetWindowTextA(g_app.hEditsMhz[vi],
            curveText && curveText[0] ? curveText : "");
        if (g_app.hEditsMv[vi])
            set_edit_value(g_app.hEditsMv[vi],
                g_app.curve[ci].volt_uV / 1000);
        // No lock-checkbox update here on purpose: draw_lock_checkbox() derives
        // the tick from g_app.lockedVi/lockMode, which this snapshot projection
        // does not change.  The paths that DO change them repaint themselves,
        // and invalidating every lock checkbox on each service tick would be the
        // background-probe flicker this projection exists to avoid.
    }
    if (g_app.hGpuOffsetEdit)
        SetWindowTextA(g_app.hGpuOffsetEdit, g_app.guiDraft.gpuOffsetText);
    if (g_app.hGpuOffsetExcludeLowEdit)
        SetWindowTextA(g_app.hGpuOffsetExcludeLowEdit,
            g_app.guiDraft.gpuOffsetExcludeLowText);
    if (g_app.hMemOffsetEdit)
        SetWindowTextA(g_app.hMemOffsetEdit, g_app.guiDraft.memOffsetText);
    if (g_app.hPowerLimitEdit)
        SetWindowTextA(g_app.hPowerLimitEdit,
            g_app.guiDraft.powerLimitText);
    if (g_app.hFanEdit)
        SetWindowTextA(g_app.hFanEdit, g_app.guiDraft.fanFixedText);
    end_programmatic_edit_update();
    gui_set_editor_enabled(true);
}

// Defined in gui_service_stale_read.cpp, which is included after this file
// because it needs everything below. It owns the question this file used
// to answer implicitly: whether a read that did not come back means the
// service is GONE, or only that it was too busy to answer this one.
static void gui_service_handle_read_miss(
    const GuiServiceIoCompletion* completion);
static void gui_service_note_read_answered();

static void gui_invalidate_live_authority(const char* reason) {
    g_app.serviceSnapshotAuthoritative = false;
    g_app.loaded = false;
    g_app.serviceControlStateValid = false;
    memset(&g_app.serviceControlState, 0, sizeof(g_app.serviceControlState));
    g_app.serviceActiveDesiredValid = false;
    memset(&g_app.serviceActiveDesired, 0, sizeof(g_app.serviceActiveDesired));
    g_app.serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_NONE;
    g_app.serviceActiveProfileSlot = 0;
    g_app.gpuTemperatureValid = false;
    g_app.fanCurveRuntimeActive = false;
    g_app.fanFixedRuntimeActive = false;
    if (!gui_state_dirty()) {
        begin_programmatic_edit_update();
        for (int vi = 0; vi < g_app.numVisible; ++vi) {
            if (g_app.hEditsMhz[vi])
                SetWindowTextA(g_app.hEditsMhz[vi], "");
            if (g_app.hEditsMv[vi])
                SetWindowTextA(g_app.hEditsMv[vi], "");
        }
        HWND liveValueControls[] = {
            g_app.hGpuOffsetEdit, g_app.hGpuOffsetExcludeLowEdit,
            g_app.hMemOffsetEdit, g_app.hPowerLimitEdit,
            g_app.hFanEdit,
        };
        for (HWND control : liveValueControls)
            if (control) SetWindowTextA(control, "");
        end_programmatic_edit_update();
    }
    debug_log_on_change("GUI service state: live authority invalid (%s), draftDirty=%d attached=%d detached=%d\n",
        reason && reason[0] ? reason : "unknown",
        gui_state_dirty() ? 1 : 0,
        g_app.guiDraft.attached ? 1 : 0,
        g_app.guiDraft.detached ? 1 : 0);
}

static const char* gui_service_overlay_title() {
    switch (g_app.guiServiceModel.phase) {
        case GUI_SERVICE_SYNCING: return "Synchronizing GPU state";
        case GUI_SERVICE_DEVICE_MISSING: return "Selected GPU disconnected";
        case GUI_SERVICE_RECOVERING: return "GPU reconnecting";
        case GUI_SERVICE_DEGRADED: return "Live GPU state unavailable";
        case GUI_SERVICE_DISCONNECTED:
        default: return "Background service unavailable";
    }
}

static void gui_draw_service_overlay(HDC hdc, const RECT* client) {
    if (!hdc || !client ||
        gui_service_model_ready(&g_app.guiServiceModel)) return;
    RECT graph = {0, 0, client->right, main_layout_graph_height()};
    HBRUSH background = CreateSolidBrush(RGB(24, 25, 31));
    FillRect(hdc, &graph, background);
    DeleteObject(background);

    int width = nvmin(dp(560), nvmax(dp(260), graph.right - dp(40)));
    int height = gui_state_dirty() ? dp(112) : dp(82);
    RECT panel = {
        (graph.right - width) / 2,
        nvmax(dp(20), (graph.bottom - height) / 2),
        (graph.right + width) / 2,
        nvmax(dp(20), (graph.bottom - height) / 2) + height,
    };
    HBRUSH panelBrush = CreateSolidBrush(RGB(39, 41, 50));
    FillRect(hdc, &panel, panelBrush);
    DeleteObject(panelBrush);
    HBRUSH border = CreateSolidBrush(RGB(82, 86, 103));
    FrameRect(hdc, &panel, border);
    DeleteObject(border);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, COL_TEXT);
    HFONT previous = (HFONT)SelectObject(hdc,
        g_app.hCachedFont ? g_app.hCachedFont : GetStockObject(DEFAULT_GUI_FONT));
    RECT title = panel;
    title.top += dp(18);
    title.left += dp(18);
    title.right -= dp(18);
    DrawTextA(hdc, gui_service_overlay_title(), -1, &title,
        DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(hdc, COL_LABEL);
    RECT detail = title;
    detail.top += dp(30);
    DrawTextA(hdc,
        gui_state_dirty()
            ? "Hardware actions are disabled. Unsaved draft preserved."
            : "Hardware actions are disabled until one coherent READY snapshot arrives.",
        -1, &detail, DT_CENTER | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(hdc, previous);
}

static void gui_render_service_phase_only() {
    gui_set_editor_enabled(false);
    update_background_service_controls();
    update_tray_icon();
    invalidate_main_window();
}

static void gui_service_begin_full_sync(const char* reason) {
    // A visible transition is its own feedback and supersedes the silent
    // refresh's pending status line.
    g_app.guiManualResyncPending = false;
    if (g_app.guiServiceModel.phase != GUI_SERVICE_SYNCING)
        gui_service_advance_presentation_epoch(reason);
    gc_u64 epoch = gui_service_io_connection_epoch();
    gui_service_model_begin_sync(&g_app.guiServiceModel, epoch);
    gui_invalidate_live_authority(reason);
    gui_render_service_phase_only();
    if (!gui_service_io_queue_full_sync(reason)) {
        gui_service_model_disconnect(&g_app.guiServiceModel, epoch);
        g_app.backgroundServiceAvailable = false;
        g_app.backgroundServiceBroken = true;
        StringCchCopyA(g_app.backgroundServiceError,
            ARRAY_COUNT(g_app.backgroundServiceError),
            "Could not start the background service synchronization worker");
        gui_render_service_phase_only();
    }
}

// The entry point for a re-read that is NOT a connection-level event: the
// manual Refresh button.  A coherent READY model with live authority keeps its
// whole presentation -- overlay, editor, tray theme and taskbar surface -- and
// only the accepted completion (or a real transport failure) may change it.
// Anything else falls back to the visible sync transition; see
// gui_service_resync_policy.h.
static void gui_service_request_resync(const char* reason,
    bool identityMayChange) {
    bool modelReady = gui_service_model_ready(&g_app.guiServiceModel);
    bool liveAuthority = g_app.serviceSnapshotAuthoritative && g_app.loaded;
    GuiServiceResyncMode mode = gui_service_resync_decide(
        modelReady, liveAuthority, identityMayChange);
    debug_log("GUI service state: resync reason=%s mode=%s ready=%d authoritative=%d loaded=%d identityMayChange=%d\n",
        reason && reason[0] ? reason : "resync",
        mode == GUI_SERVICE_RESYNC_PRESERVE_PRESENTATION
            ? "preserve presentation" : "sync transition",
        modelReady ? 1 : 0, g_app.serviceSnapshotAuthoritative ? 1 : 0,
        g_app.loaded ? 1 : 0, identityMayChange ? 1 : 0);
    // A read the worker cannot take leaves the presentation backed by nothing
    // that will ever refresh it, so fall through to the transition.
    if (mode == GUI_SERVICE_RESYNC_PRESERVE_PRESENTATION &&
        gui_service_io_queue_full_sync(reason)) return;
    gui_service_begin_full_sync(reason);
}

static void gui_service_retry_full_sync(const char* reason) {
    // Retry/backstop probes must not churn presentation. A successful envelope
    // will transition atomically to its accepted phase; a repeated failure is
    // handled change-gated below while the current overlay remains untouched.
    if (!gui_service_io_queue_full_sync(reason)) {
        debug_log_on_change("GUI service state: silent retry queue failed (%s)\n",
            reason && reason[0] ? reason : "background retry");
    }
}

static void gui_apply_ready_envelope(const ServiceResponse* response,
    GuiServiceIoKind kind, bool redrawControls, const char* reason,
    gc_u64 oldRenderTopology, bool wasDirty,
    bool authorityOrTopologyChanged) {
    // Treat the complete authoritative adoption as one programmatic editor
    // transaction. Nested SetWindowText/selection notifications must never
    // manufacture a dirty draft that can later preserve stale OC values across
    // a service/GPU generation change.
    begin_programmatic_edit_update();
    bool rebaseUnkeyedDesired = wasDirty &&
        !g_app.guiDraft.gpu.valid &&
        g_app.guiDraft.pendingDesiredValid;
    DesiredSettings pendingDesired = {};
    int pendingSharedSlot = g_app.loadedSharedSlot;
    if (rebaseUnkeyedDesired) {
        pendingDesired = g_app.guiDraft.pendingDesired;
        // Let the coherent response establish every omitted field. The saved
        // sparse overlay is reapplied after any topology rebuild below.
        set_gui_state_dirty(false);
    }
    char intentComparison[160] = {};
    bool activeDesiredChanged =
        g_app.serviceActiveDesiredValid != response->state.activeDesiredValid ||
        (response->state.activeDesiredValid &&
         !desired_settings_match_active_service_intent(
             &g_app.serviceActiveDesired, &response->desired,
             intentComparison, sizeof(intentComparison)));
    bool controlsMissing = g_app.numVisible > 0 && !g_app.hEditsMhz[0];
    bool suppressRedraw = gui_state_adoption_requires_redraw_suppression(
        kind == GUI_SERVICE_IO_TELEMETRY, authorityOrTopologyChanged,
        activeDesiredChanged, g_guiForceFullRefresh, controlsMissing);
    GuiTopLevelRedrawTransaction redrawTransaction = {};
    if (suppressRedraw) {
        g_guiRenderTransactionActive = true;
        gui_top_level_redraw_begin(&redrawTransaction, g_app.hMainWnd,
            reason);
    }
    apply_service_snapshot_to_app(&response->snapshot,
        response->state.activeDesiredValid, &response->desired,
        kind == GUI_SERVICE_IO_FULL_SYNC);
    g_app.serviceSnapshotAuthoritative = true;
    if (!suppressRedraw && g_guiForceFullRefresh) {
        // Snapshot adoption can discover an out-of-band Reset that requires a
        // full editor/lock rebase. Start suppression before any HWND projection
        // below even though the request arrived through the telemetry lane.
        suppressRedraw = true;
        g_guiRenderTransactionActive = true;
        gui_top_level_redraw_begin(&redrawTransaction, g_app.hMainWnd,
            reason);
    }
    if (response->state.activeDesiredValid) {
        // A normal telemetry envelope updates live data and the model without
        // rewriting every edit HWND once per second.  Project active intent
        // only when it actually changed or this is a structural sync.
        if (activeDesiredChanged || kind != GUI_SERVICE_IO_TELEMETRY)
            apply_service_desired_to_gui(&response->desired);
    } else {
        applied_clear_curve_point_origins();
    }
    if ((response->state.validSections &
            SERVICE_STATE_SECTION_APPLIED_CONTROLS) != 0) {
        apply_control_state_to_gui(&response->controlState);
    }

    gc_u64 newRenderTopology = gui_render_topology_signature();
    bool topologyChanged = oldRenderTopology != newRenderTopology;
    if (wasDirty && !g_app.guiDraft.gpu.valid &&
        g_app.selectedGpu.valid) {
        // Profiles may be loaded while the service is disconnected before the
        // process has ever accepted adapter identity. Bind that unkeyed draft
        // exactly once, to the first coherent READY identity/topology.
        g_app.guiDraft.gpu = g_app.selectedGpu;
        g_app.guiDraft.topologySignature = newRenderTopology;
        debug_log("GUI draft: bound previously unkeyed reconnect draft to first READY GPU/topology=%llu\n",
            (unsigned long long)newRenderTopology);
    }
    bool sameGpu = gui_gpu_identity_equal(
        &g_app.guiDraft.gpu, &g_app.selectedGpu);
    bool sameTopology = g_app.guiDraft.topologySignature == newRenderTopology;
    GuiDraftReconcileDecision draftDecision = gui_draft_reconcile_decide(
        wasDirty, sameGpu, sameTopology);
    if (draftDecision != GUI_DRAFT_REBASE_CLEAN) {
        g_app.guiDraft.attached = draftDecision == GUI_DRAFT_ATTACH_DIRTY;
        g_app.guiDraft.detached = draftDecision == GUI_DRAFT_DETACH_DIRTY;
        debug_log("GUI draft: recovery attach=%d sameGpu=%d sameTopology=%d oldTopology=%llu newTopology=%llu\n",
            g_app.guiDraft.attached ? 1 : 0, sameGpu ? 1 : 0,
            sameTopology ? 1 : 0,
            (unsigned long long)g_app.guiDraft.topologySignature,
            (unsigned long long)newRenderTopology);
    } else {
        gui_draft_bind_current_ready_state();
    }

    bool needsFullRender = gui_state_adoption_requires_full_render(
        kind == GUI_SERVICE_IO_FULL_SYNC, authorityOrTopologyChanged,
        activeDesiredChanged, topologyChanged, rebaseUnkeyedDesired,
        g_guiForceFullRefresh, controlsMissing);
    if (needsFullRender) {
        g_guiForceFullRefresh = false;
        if (topologyChanged || (g_app.numVisible > 0 && !g_app.hEditsMhz[0])) {
            g_guiRebuildPreserveDraft = wasDirty && g_app.guiDraft.attached;
            rebuild_edit_controls();
            g_guiRebuildPreserveDraft = false;
        }
        populate_global_controls();
        if (rebaseUnkeyedDesired && g_app.guiDraft.attached) {
            // Build a complete clean baseline from this READY generation, then
            // layer the offline sparse profile over it. This prevents omitted
            // globals/points from becoming empty text or startup defaults.
            populate_edits();
            gui_draft_capture_clean_projection();
            populate_desired_into_gui(&pendingDesired);
            g_app.loadedSharedSlot = pendingSharedSlot;
            set_gui_state_dirty(true);
            gui_draft_capture_desired(&pendingDesired);
            g_app.guiDraft.pendingDesiredValid = false;
            memset(&g_app.guiDraft.pendingDesired, 0,
                sizeof(g_app.guiDraft.pendingDesired));
            debug_log("GUI draft: rebased pre-READY sparse desired overlay on coherent live baseline\n");
        } else if (wasDirty && g_app.guiDraft.attached) {
            gui_project_attached_draft_to_controls();
        } else {
            populate_edits();
            if (!wasDirty) gui_draft_capture_clean_projection();
        }
        sync_applied_profile_from_service_metadata();
        update_background_service_controls();
        // After every projection branch above -- clean rebase, attached dirty
        // draft, and the pre-READY sparse overlay -- so gui_set_editor_enabled
        // gates Apply on a summary computed from the editor it just wrote.
        gui_pending_changes_refresh();
        gui_set_editor_enabled(true);
        debug_log("GUI render transaction: reason=%s topologyChanged=%d old=%llu new=%llu dirty=%d attached=%d\n",
            reason && reason[0] ? reason : "state envelope",
            topologyChanged ? 1 : 0,
            (unsigned long long)oldRenderTopology,
            (unsigned long long)newRenderTopology,
            wasDirty ? 1 : 0, g_app.guiDraft.attached ? 1 : 0);
    } else {
        // Stable telemetry updates only the live fan projection and tray. It
        // must not re-enable/repaint the entire editor/control tree each tick.
        sync_fan_ui_from_cached_state(redrawControls);
    }
    gui_live_sensors_invalidate_if_changed();
    if (suppressRedraw) {
        UINT redrawFlags = RDW_INVALIDATE | RDW_ALLCHILDREN;
        if (needsFullRender || redrawControls)
            redrawFlags |= RDW_UPDATENOW;
        gui_top_level_redraw_end(&redrawTransaction, redrawFlags, reason);
        g_guiRenderTransactionActive = false;
    }
    update_tray_icon();
    gui_selected_gpu_notification_refresh(&g_app.selectedGpu);
    if (g_app.guiManualResyncPending && kind == GUI_SERVICE_IO_FULL_SYNC) {
        // The silent refresh landed.  This is the only feedback it produces, so
        // it is set before the more specific messages below, which may replace
        // it with something the user needs to read instead.
        g_app.guiManualResyncPending = false;
        set_profile_status_text("Live GPU state refreshed.");
        debug_log("GUI service state: manual refresh adopted a coherent READY envelope with no presentation transition\n");
    }
    if (authorityOrTopologyChanged && !wasDirty &&
        !response->state.activeDesiredValid) {
        set_profile_status_text(
            "GPU state reacquired. No Green Curve settings are currently active; showing authoritative live GPU values.");
        debug_log("GUI service state: new authority has no active desired intent; clean editor rebased to authoritative live values\n");
    }
    if (!g_app.logonServiceReadinessPending)
        KillTimer(g_app.hMainWnd, SERVICE_RECONNECT_TIMER_ID);
    end_programmatic_edit_update();
}

static bool gui_service_accept_response_on_main_thread(
    const ServiceResponse* response, gc_u64 connectionEpoch,
    GuiServiceIoKind kind, bool redrawControls, const char* reason) {
    if (!response) return false;
    GuiServicePhase previousPhase = g_app.guiServiceModel.phase;
    gc_u64 previousInstance = g_app.guiServiceModel.serviceInstanceId;
    gc_u64 previousGeneration = g_app.guiServiceModel.gpuGeneration;
    gc_u64 previousTopology = g_app.guiServiceModel.topologySignature;
    gc_u64 oldRenderTopology = gui_render_topology_signature();
    bool wasDirty = gui_state_dirty();

    GuiServiceEnvelopeDecision decision = gui_service_model_accept(
        &g_app.guiServiceModel, connectionEpoch, &response->state);
    if (decision != GUI_SERVICE_ENVELOPE_ACCEPTED) {
        debug_log("GUI service state: rejected envelope decision=%s epoch=%llu instance=%llu revision=%llu gpuGeneration=%llu phase=%u valid=0x%02X reason=%s\n",
            gui_service_envelope_decision_name(decision),
            (unsigned long long)connectionEpoch,
            (unsigned long long)response->state.serviceInstanceId,
            (unsigned long long)response->state.stateRevision,
            (unsigned long long)response->state.gpuGeneration,
            (unsigned int)response->state.gpuPhase,
            (unsigned int)response->state.validSections,
            reason && reason[0] ? reason : "completion");
        return false;
    }

    gui_profile_tools_observe_service(response);

    bool authorityChanged = previousInstance != 0 &&
        (previousInstance != response->state.serviceInstanceId ||
         previousGeneration != response->state.gpuGeneration);
    bool leftReady = previousPhase == GUI_SERVICE_READY &&
        g_app.guiServiceModel.phase != GUI_SERVICE_READY;
    if (authorityChanged || leftReady)
        gui_mutation_advance_gpu_epoch(authorityChanged ? "service/GPU generation changed" : "GPU left READY state", kind != GUI_SERVICE_IO_FULL_SYNC || leftReady);

    g_app.backgroundServiceAvailable = true;
    g_app.backgroundServiceInstalled = true;
    g_app.backgroundServiceRunning = true;
    g_app.backgroundServiceBroken = false;
    g_app.backgroundServiceError[0] = '\0';
    gui_log_service_state_adoption(gui_service_phase_name(
        g_app.guiServiceModel.phase), connectionEpoch, response);

    if (!gui_service_model_ready(&g_app.guiServiceModel)) {
        // The refresh got a real answer: it is not READY.  The phase
        // presentation below says so, so drop the pending "refreshed" line.
        g_app.guiManualResyncPending = false;
        gui_invalidate_live_authority(gui_service_phase_name(
            g_app.guiServiceModel.phase));
        gui_render_service_phase_only();
        start_service_reconnect_timer_if_needed();
        return true;
    }

    bool authorityOrTopologyChanged = authorityChanged ||
        previousTopology != response->state.topologySignature;
    gui_apply_ready_envelope(response, kind, redrawControls, reason,
        oldRenderTopology, wasDirty, authorityOrTopologyChanged);
    if (g_app.logonServiceReadinessPending)
        apply_logon_startup_behavior();
    if (g_app.appLaunchEvaluationPending) {
        g_app.appLaunchEvaluationPending = false;
        maybe_load_app_launch_profile_to_gui();
    }
    if (!g_app.logonServiceReadinessPending)
        KillTimer(g_app.hMainWnd, SERVICE_RECONNECT_TIMER_ID);
    // Last, after every other status writer: a new lockout, then a fan fault.
    gui_announce_auto_restore_lockout();
    gui_announce_fan_fault();
    return true;
}

static void gui_service_handle_admin_completion(
    const GuiServiceIoCompletion* completion) {
    end_background_service_toggle();
    g_app.backgroundServiceInstalled = completion->serviceInstalled;
    g_app.backgroundServiceRunning = completion->serviceRunning;
    g_app.backgroundServiceAvailable = false;
    g_app.backgroundServiceBroken = completion->serviceInstalled &&
        !completion->serviceRunning;
    update_background_service_controls();
    // `available` was just cleared for all three outcomes below, but only the
    // uninstall branch reaches gui_render_service_phase_only(). Re-gate the
    // profile row here, before the branch, or a completed install/repair (and a
    // failed toggle) would leave Load/Save/Shared/Auto-Profiles enabled against
    // an unreachable service until the queued full sync landed.
    update_profile_action_buttons();
    if (!completion->transportSuccess) {
        StringCchCopyA(g_app.backgroundServiceError,
            ARRAY_COUNT(g_app.backgroundServiceError),
            completion->error[0] ? completion->error :
            "Failed updating the background service");
        // The one-line status text must stay short, so it gets the reason
        // WITHOUT the log pointer; the dialog carries the full message.  A
        // declined elevation prompt (or an abandoned-at-shutdown wait) is not
        // a fault: reporting those with "failed" framing and an error icon
        // told people their PC was broken when they had simply clicked No.
        bool informational =
            gc_service_admin_reason_is_informational(completion->adminReason);
        const char* statusReason =
            gc_service_admin_reason_text(completion->adminReason);
        if (informational) {
            set_profile_status_text("Background service change not made: %s",
                statusReason);
        } else {
            set_profile_status_text("Background service change failed: %s",
                statusReason);
        }
        gc_message_box(g_app.hMainWnd, g_app.backgroundServiceError,
            "Green Curve",
            MB_OK | (informational ? MB_ICONINFORMATION : MB_ICONERROR));
    } else if (completion->adminEnable) {
        g_app.backgroundServiceError[0] = '\0';
        set_profile_status_text(completion->adminRepair
            ? "Background service repaired. Synchronizing live GPU state..."
            : "Background service installed. Synchronizing live GPU state...");
    } else {
        gui_service_model_disconnect(&g_app.guiServiceModel,
            completion->connectionEpoch);
        gui_invalidate_live_authority("background service removed");
        set_profile_status_text(
            "Background service removed. Live GPU control is unavailable until it is installed again.");
        gui_render_service_phase_only();
    }
    schedule_logon_combo_sync();
    debug_log("GUI service I/O: admin completion enable=%d repair=%d success=%d reason=%d needsUserAction=%d installed=%d running=%d epoch=%llu error=%s\n",
        completion->adminEnable ? 1 : 0,
        completion->adminRepair ? 1 : 0,
        completion->transportSuccess ? 1 : 0,
        completion->adminReason,
        gc_service_admin_reason_needs_user_action(completion->adminReason) ? 1 : 0,
        completion->serviceInstalled ? 1 : 0,
        completion->serviceRunning ? 1 : 0,
        (unsigned long long)completion->connectionEpoch,
        completion->error[0] ? completion->error : "none");
}

static void handle_gui_service_io_completion(
    GuiServiceIoCompletion* completion) {
    if (!completion) return;
    if (completion->kind == GUI_SERVICE_IO_ADMIN_TOGGLE) {
        gui_service_handle_admin_completion(completion);
        HeapFree(GetProcessHeap(), 0, completion);
        return;
    }
    if (completion->presentationEpoch !=
            gui_service_presentation_epoch()) {
        debug_log("GUI service state: dropped read completion from presentation epoch %ld (current=%ld kind=%d reason=%s)\n",
            completion->presentationEpoch,
            gui_service_presentation_epoch(), (int)completion->kind,
            completion->reason);
        HeapFree(GetProcessHeap(), 0, completion);
        return;
    }
    if (!completion->transportSuccess) {
        // NOT automatically a lost connection: a service that accepted the
        // request and then missed its deadline is busy, not gone
        // (gui_service_stale_read.cpp).
        gui_service_handle_read_miss(completion);
    } else {
        gui_service_note_read_answered();
        gui_gpu_selection_after_read(completion,
            gui_service_accept_response_on_main_thread(&completion->response,
                completion->connectionEpoch, completion->kind,
                completion->redrawControls, completion->reason));
    }
    HeapFree(GetProcessHeap(), 0, completion);
}
