#include "auto_profile.h"   // auto-profile driver API used by the tray menu
#include "gui_tray_callback_policy.h"
#include "ui_control_projection.h"

static void copy_fan_curve(FanCurveConfig* destination, const FanCurveConfig* source) {
    if (!destination || !source) return;
    memcpy(destination, source, sizeof(*destination));
}
static void ensure_valid_fan_curve_config(FanCurveConfig* curve) {
    if (!curve) return;
    if (curve->pollIntervalMs == 0) {
        fan_curve_set_default(curve);
        if (g_app.fanRangeKnown) {
            fan_curve_clamp_percentages(curve, (int)g_app.fanMinPct, (int)g_app.fanMaxPct);
        }
        return;
    }
    fan_curve_normalize(curve);
    if (g_app.fanRangeKnown) {
        fan_curve_clamp_percentages(curve, (int)g_app.fanMinPct, (int)g_app.fanMaxPct);
    }
    char err[256] = {};
    if (!fan_curve_validate(curve, err, sizeof(err))) {
        fan_curve_set_default(curve);
        if (g_app.fanRangeKnown) {
            fan_curve_clamp_percentages(curve, (int)g_app.fanMinPct, (int)g_app.fanMaxPct);
        }
    }
}
static int get_effective_live_fan_mode() {
    if (g_app.fanCurveRuntimeActive) return FAN_MODE_CURVE;
    return g_app.fanIsAuto ? FAN_MODE_AUTO : FAN_MODE_FIXED;
}
static void initialize_gui_fan_settings_from_live_state(bool syncGuiCurve) {
    ensure_valid_fan_curve_config(&g_app.guiFanCurve);
    ensure_valid_fan_curve_config(&g_app.activeFanCurve);
    if (app_is_service_process()) {
        // The service's activeFanMode mirrors its own runtime, which only the
        // fan apply, runtime start/stop and failure escalation change.  It is
        // never re-derived from the owned intent: a refresh in the middle of an
        // Apply still sees the OUTGOING intent and would resurrect a mode the
        // Apply just released (the F-RESET-INTENT class, fan_intent_policy.h).
        const int driven = fan_runtime_driven_mode(g_app.fanCurveRuntimeActive,
            g_app.fanFixedRuntimeActive);
        if (g_app.activeFanMode != driven) {
            debug_log("fan intent: service activeFanMode %s -> %s (follows the running fan runtime)\n",
                fan_mode_label(g_app.activeFanMode), fan_mode_label(driven));
        }
        g_app.activeFanMode = driven;
    } else if (!g_app.serviceSnapshotAuthoritative) {
        int liveMode = get_effective_live_fan_mode();
        int intentMode = current_green_curve_fan_intent_mode();
        if (intentMode == FAN_MODE_AUTO && liveMode != FAN_MODE_AUTO &&
            !g_app.fanCurveRuntimeActive && !g_app.fanFixedRuntimeActive &&
            live_fan_policy_readback_complete()) {
            debug_log("fan intent: live fan policy reads %s while Green Curve intent is Auto (not this process's fan runtime); preserving Auto\n",
                fan_mode_label(liveMode));
        }
        g_app.activeFanMode = intentMode;
    }
    if (g_app.activeFanMode == FAN_MODE_FIXED) {
        int intentPct = current_green_curve_fan_intent_fixed_percent();
        g_app.activeFanFixedPercent = service_fixed_fan_target(
            app_is_service_process() && g_app.fanFixedRuntimeActive,
            g_app.activeFanFixedPercent, intentPct, current_manual_fan_target_percent());
    }
    if (g_app.guiFanMode < FAN_MODE_AUTO || g_app.guiFanMode > FAN_MODE_CURVE) {
        g_app.guiFanMode = g_app.activeFanMode;
    }
    if (g_app.guiFanMode == FAN_MODE_FIXED) {
        if (g_app.guiFanFixedPercent <= 0) {
            g_app.guiFanFixedPercent = g_app.activeFanFixedPercent > 0 ? g_app.activeFanFixedPercent : 50;
        }
    } else {
        g_app.guiFanFixedPercent = current_displayed_fan_percent();
    }
    g_app.guiFanFixedPercent = clamp_percent(g_app.guiFanFixedPercent);
    if (syncGuiCurve && g_app.activeFanMode == FAN_MODE_CURVE) {
        copy_fan_curve(&g_app.guiFanCurve, &g_app.activeFanCurve);
    }
}
#include "main_fan_telemetry.cpp"
static bool is_start_on_logon_enabled(const char* path) {
    return get_config_int(path, "startup", "start_program_on_logon", 0) != 0;
}
static bool set_start_on_logon_enabled(const char* path, bool enabled) {
    return set_config_int(path, "startup", "start_program_on_logon", enabled ? 1 : 0);
}

enum ConfigEnablementState {
    CONFIG_ENABLEMENT_INDETERMINATE = -1,
    CONFIG_ENABLEMENT_DISABLED = 0,
    CONFIG_ENABLEMENT_ENABLED = 1,
};

// Caller holds the recursive config storage lock.  Unlike get_config_int(),
// this distinguishes a missing key (coherent default) from malformed/truncated
// input, which background synchronization must never interpret as permission
// to delete a task or registry value.
static bool read_config_int_strict_locked(const char* path,
    const char* section, const char* key, int defaultValue, int* valueOut) {
    if (!path || !section || !key || !valueOut) return false;
    char text[32] = {};
    DWORD length = gc_GetPrivateProfileStringUtf8(
        section, key, "", text, ARRAY_COUNT(text), path);
    if (length >= ARRAY_COUNT(text) - 1) return false;
    trim_ascii(text);
    if (!text[0]) {
        *valueOut = defaultValue;
        return true;
    }
    return parse_int_strict(text, valueOut);
}

static ConfigEnablementState startup_task_config_state(const char* path) {
    if (!path || !path[0]) return CONFIG_ENABLEMENT_INDETERMINATE;
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        return CONFIG_ENABLEMENT_INDETERMINATE;
    }
    ConfigEnablementState state = CONFIG_ENABLEMENT_INDETERMINATE;
    DWORD userAttrs = gc_GetFileAttributesUtf8(path);
    if (userAttrs != INVALID_FILE_ATTRIBUTES &&
        (userAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        int perUserSlot = 0;
        int sharedSlot = 0;
        if (read_config_int_strict_locked(path, "profiles", "logon_slot", 0,
                &perUserSlot) &&
            read_config_int_strict_locked(path, "profiles", "logon_shared_slot", 0,
                &sharedSlot) &&
            perUserSlot >= 0 && perUserSlot <= CONFIG_NUM_SLOTS &&
            sharedSlot >= 0 && sharedSlot <= CONFIG_NUM_SLOTS &&
            !(perUserSlot > 0 && sharedSlot > 0)) {
            if (perUserSlot > 0 || sharedSlot > 0) {
                state = CONFIG_ENABLEMENT_ENABLED;
            } else {
                char machinePath[MAX_PATH] = {};
                if (resolve_machine_config_path(machinePath,
                        sizeof(machinePath))) {
                    DWORD machineAttrs = gc_GetFileAttributesUtf8(machinePath);
                    if (machineAttrs != INVALID_FILE_ATTRIBUTES &&
                        (machineAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        int machineSlot = 0;
                        if (read_config_int_strict_locked(machinePath,
                                "profiles", "logon_slot", 0,
                                &machineSlot) && machineSlot >= 0 &&
                            machineSlot <= CONFIG_NUM_SLOTS) {
                            state = machineSlot > 0
                                ? CONFIG_ENABLEMENT_ENABLED
                                : CONFIG_ENABLEMENT_DISABLED;
                        }
                    }
                    // A temporarily absent shared bank is indeterminate.  An
                    // explicit profile/default clear synchronizes the task in
                    // its own successful transaction; background repair must
                    // preserve an existing task through an atomic rename gap.
                }
            }
        }
    }
    leave_config_storage_lock(configMutex);
    return state;
}

static ConfigEnablementState tray_autostart_config_state(const char* path) {
    if (!path || !path[0]) return CONFIG_ENABLEMENT_INDETERMINATE;
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        return CONFIG_ENABLEMENT_INDETERMINATE;
    }
    ConfigEnablementState state = CONFIG_ENABLEMENT_INDETERMINATE;
    DWORD attrs = gc_GetFileAttributesUtf8(path);
    int value = 0;
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
        read_config_int_strict_locked(path, "startup",
            "start_program_on_logon", 0, &value)) {
        state = value != 0
            ? CONFIG_ENABLEMENT_ENABLED
            : CONFIG_ENABLEMENT_DISABLED;
    }
    leave_config_storage_lock(configMutex);
    return state;
}

static bool should_enable_startup_task_from_config(const char* path) {
    return startup_task_config_state(path) == CONFIG_ENABLEMENT_ENABLED;
}
static void refresh_fan_curve_button_text() {
    if (!g_app.hFanCurveBtn) return;
    ensure_valid_fan_curve_config(&g_app.guiFanCurve);
    char summary[96] = {};
    if (g_app.guiFanMode == FAN_MODE_CURVE) {
        fan_curve_format_summary(&g_app.guiFanCurve, summary, sizeof(summary));
        char text[128] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text), "Curve: %s", summary);
        gui_set_window_text_if_changed(g_app.hFanCurveBtn, text);
    } else {
        gui_set_window_text_if_changed(g_app.hFanCurveBtn, "Edit Curve...");
    }
}
static void update_fan_controls_enabled_state() {
    // Every control below is a child of the main window.
    if (!app_main_window()) return;
    bool serviceReady = gui_service_model_ready(&g_app.guiServiceModel) &&
        g_app.guiDraft.attached && !g_app.guiDraft.detached;
    if (g_app.hFanModeCombo) {
        bool dropdownOpen = SendMessageA(g_app.hFanModeCombo, CB_GETDROPPEDSTATE, 0, 0) != 0;
        if (!dropdownOpen && SendMessageA(g_app.hFanModeCombo,
                CB_GETCURSEL, 0, 0) != g_app.guiFanMode) {
            SendMessageA(g_app.hFanModeCombo, CB_SETCURSEL, (WPARAM)g_app.guiFanMode, 0);
        }
        gui_set_window_enabled_if_changed(g_app.hFanModeCombo,
            serviceReady && g_app.fanSupported);
    }
    if (g_app.hFanEdit) {
        if (!gui_state_dirty()) {
            char buf[32] = {};
            StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d",
                clamp_percent(g_app.guiFanFixedPercent));
            gui_set_window_text_if_changed(g_app.hFanEdit, buf);
        }
        gui_set_window_enabled_if_changed(g_app.hFanEdit,
            serviceReady && g_app.fanSupported &&
            g_app.guiFanMode == FAN_MODE_FIXED);
    }
    if (g_app.hFanCurveBtn) {
        gui_set_window_enabled_if_changed(g_app.hFanCurveBtn,
            serviceReady && g_app.fanSupported &&
            g_app.guiFanMode == FAN_MODE_CURVE);
        refresh_fan_curve_button_text();
    }
}
static void update_tray_icon() {
    if (!app_main_window()) return;
#ifndef GREEN_CURVE_SERVICE_BINARY
    // The tray refresh is the one thing that already runs on every poll tick in
    // both window states, so it is where the main window's Updates button
    // learns that its orange outline is owed.  Deliberately ahead of the early
    // return below: the button must repaint whether or not a tray icon exists.
    gui_update_refresh_alert_presentation();
#endif
    // Only report OC/fan as active when the GPU live state is actually available.
    // When the driver is disabled in Device Manager (or the GPU is removed, or the
    // service is down), there is NO OC/fan in effect — the snapshot reflects the
    // pending DESIRED profile, not live hardware.  Reporting OC/fan-active then
    // would be false; show the default icon.  tray_hardware_live() is shared with
    // build_tray_tooltip() so the icon theme and the tooltip stay consistent.
    bool hardwareLive = tray_hardware_live();
    bool hasCustomOc = hardwareLive && live_state_has_custom_oc();
    bool hasCustomFan = hardwareLive && live_state_has_custom_fan();
    // A write in flight outranks both: until the service reports the result,
    // neither the old nor the new OC/fan state is truthfully what the GPU has.
    int state = gui_apply_in_flight_tray_icon_state(tray_apply_in_flight(),
        hasCustomOc, hasCustomFan);
    g_app.trayIconState = state;
    char tip[128] = {};
    build_tray_tooltip(tip, sizeof(tip));
    if (!g_app.trayIconAdded) return;
    if (g_app.trayLastRenderedValid &&
        g_app.trayLastRenderedState == state &&
        strcmp(g_app.trayLastRenderedTip, tip) == 0) {
        return;
    }
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_app.hMainWnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = g_app.trayIcons[state] ? g_app.trayIcons[state] : LoadIcon(nullptr, IDI_APPLICATION);
    StringCchCopyA(nid.szTip, ARRAY_COUNT(nid.szTip), tip);
    if (Shell_NotifyIconA(NIM_MODIFY, &nid)) {
        g_app.trayLastRenderedValid = true;
        g_app.trayLastRenderedState = state;
        StringCchCopyA(g_app.trayLastRenderedTip, ARRAY_COUNT(g_app.trayLastRenderedTip), tip);
    } else {
        g_app.trayLastRenderedValid = false;
    }
}
static bool ensure_tray_icon() {
    if (!g_app.hMainWnd) return false;
    if (g_app.trayIconAdded) {
        update_tray_icon();
        return true;
    }
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_app.hMainWnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = APP_WM_TRAYICON;
    nid.hIcon = g_app.trayIcons[g_app.trayIconState] ? g_app.trayIcons[g_app.trayIconState] : LoadIcon(nullptr, IDI_APPLICATION);
    StringCchCopyA(nid.szTip, ARRAY_COUNT(nid.szTip), "Green Curve");
    if (!Shell_NotifyIconA(NIM_ADD, &nid)) return false;
    nid.uVersion = NOTIFYICON_VERSION_4;
    g_app.trayUsesNotificationVersion4 =
        Shell_NotifyIconA(NIM_SETVERSION, &nid) != FALSE;
    g_app.trayIconAdded = true;
    debug_log("tray icon: added callbackVersion=%s\n",
        g_app.trayUsesNotificationVersion4 ? "4" : "legacy");
    update_tray_icon();
    return true;
}
static void remove_tray_icon() {
    if (!g_app.trayIconAdded || !g_app.hMainWnd) return;
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_app.hMainWnd;
    nid.uID = 1;
    Shell_NotifyIconA(NIM_DELETE, &nid);
    g_app.trayIconAdded = false;
    g_app.trayUsesNotificationVersion4 = false;
    g_app.trayLastRenderedValid = false;
}
static void hide_main_window_to_tray() {
    if (!g_app.hMainWnd) return;
    g_app.trayWindowHiddenIntent = true;
    ensure_tray_icon();
    ShowWindow(g_app.hMainWnd, SW_HIDE);
    debug_log_on_change("tray window: hidden (visible=%d intent=%d)\n",
        IsWindowVisible(g_app.hMainWnd) ? 1 : 0,
        g_app.trayWindowHiddenIntent ? 1 : 0);
    update_fan_telemetry_timer();
}
static void show_main_window_from_tray() {
    if (!g_app.hMainWnd) return;
    // This function is reached only from a real tray/single-instance user
    // activation. Clear the durable intent before any ShowWindow request so
    // WM_WINDOWPOSCHANGING can distinguish it from a driver-induced show.
    g_app.trayWindowHiddenIntent = false;
    if (IsWindowVisible(g_app.hMainWnd)) {
        // Shell notification version changes and double-click sequences can
        // yield more than one activation callback.  Never restart the sync/GDI
        // transaction for an already-visible window.
        SetForegroundWindow(g_app.hMainWnd);
        debug_log_on_change("tray window: duplicate open ignored while already visible\n");
        return;
    }
#ifndef GREEN_CURVE_SERVICE_BINARY
    reset_gui_gdi_generation("tray window reopened");
    if (gui_service_model_ready(&g_app.guiServiceModel)) {
        // A coherent cached model is sufficient for the first visible frame.
        // The telemetry response still detects a restarted service, changed GPU
        // generation, active intent, or topology and promotes that adoption to
        // a full transaction without first flashing a synchronizing overlay.
        gui_service_io_queue_telemetry(false);
    } else {
        gui_service_retry_full_sync("tray window reopened");
    }
#endif
    ShowWindow(g_app.hMainWnd, SW_RESTORE);
    ShowWindow(g_app.hMainWnd, SW_SHOW);
    update_fan_telemetry_timer();
    SetForegroundWindow(g_app.hMainWnd);
    g_app.startHiddenToTray = false;
    debug_log_on_change("tray window: reopened (visible=%d intent=%d)\n",
        IsWindowVisible(g_app.hMainWnd) ? 1 : 0,
        g_app.trayWindowHiddenIntent ? 1 : 0);
}
// Build the shared "Profiles" popup: per-slot apply (checkmark on the active
// slot, greyed when empty) + the auto-switch toggle + "Configure...".  Used by
// both the tray context menu (as a submenu) and the main-window Profiles button.
// Menu commands post WM_COMMAND to the main window (handled in ui_main_window).
static HMENU build_auto_profile_menu() {
    HMENU sub = CreatePopupMenu();
    if (!sub) return nullptr;
#ifndef GREEN_CURVE_SERVICE_BINARY
    // Verify config.ini on disk when the user opens the tray or Profiles menu
    // after READY authority is established so external edits are reflected
    // without clobbering applied_slot=0 during pre-READY startup.
    if (gc_menu_open_should_sync_applied_profile(
            g_app.serviceSnapshotAuthoritative,
            gui_service_model_ready(&g_app.guiServiceModel))) {
        sync_applied_profile_from_service_metadata();
    }
#endif
    int activeSlot = auto_profile_active_slot();
    for (int s = 1; s <= CONFIG_NUM_SLOTS; s++) {
        bool saved = is_profile_slot_saved(g_app.configPath, s);
        char label[48] = {};
        StringCchPrintfA(label, ARRAY_COUNT(label), "Apply Slot %d%s", s, saved ? "" : " (empty)");
        UINT flags = MF_STRING;
        if (!saved) flags |= MF_GRAYED;
        if (s == activeSlot) flags |= MF_CHECKED;
        AppendMenuA(sub, flags, AUTO_PROFILE_MENU_SLOT_BASE + s, label);
    }
    AppendMenuA(sub, MF_SEPARATOR, 0, nullptr);
    UINT toggleFlags = MF_STRING;
    if (auto_profile_is_enabled()) toggleFlags |= MF_CHECKED;
    AppendMenuA(sub, toggleFlags, AUTO_PROFILE_MENU_TOGGLE_ID,
        auto_profile_is_manual_pinned() ? "Auto-switch profiles (manually pinned)" : "Auto-switch profiles");
    AppendMenuA(sub, MF_STRING, AUTO_PROFILE_MENU_CONFIGURE_ID, "Configure auto-profiles...");
    return sub;
}

// Standalone popup for the main-window "Profiles" button.
static void show_profiles_popup(HWND hwnd) {
    if (!hwnd) return;
    refresh_menu_theme_cache();
    HMENU menu = build_auto_profile_menu();
    if (!menu) return;
#ifndef GREEN_CURVE_SERVICE_BINARY
    if (!gui_service_model_ready(&g_app.guiServiceModel) || g_app.applyInFlight) {
        const int count = GetMenuItemCount(menu);
        for (int i = 0; i < count; ++i) EnableMenuItem(menu, (UINT)i, MF_BYPOSITION | MF_GRAYED);
    }
    gui_profile_tools_append_menu(menu);
#endif
    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_LEFTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

// show_tray_menu() lives in gui_tray_menu.cpp: unlike this popup, which is
// opened from a button on the already-foreground main window, the tray menu
// must not raise that window, so it owns a neutral foreground window instead.

static bool acquire_single_instance_mutex() {
    if (g_singleInstanceMutex) return true;
    g_singleInstanceMutex = CreateMutexA(nullptr, TRUE, APP_SINGLE_INSTANCE_MUTEX_NAME);
    if (!g_singleInstanceMutex) return false;
    if (GetLastError() != ERROR_ALREADY_EXISTS) return true;
    CloseHandle(g_singleInstanceMutex);
    g_singleInstanceMutex = nullptr;
    if (g_app.startHiddenToTray) {
        debug_log("single instance: duplicate tray-autostart process exited without reopening the resident window\n");
    } else {
        activate_existing_instance_window();
    }
    return false;
}
static void release_single_instance_mutex() {
    if (!g_singleInstanceMutex) return;
    ReleaseMutex(g_singleInstanceMutex);
    CloseHandle(g_singleInstanceMutex);
    g_singleInstanceMutex = nullptr;
}
// The runtime's own duty writes.  Under load a curve steps every poll, one
// write per fan, and logging each was the largest remaining steady-state line
// (up to ~340 KB/h at a 2 s poll on two fans).  The mode/fan count is the key
// and logs at once; the duty is the summarized value.  A failed tick logs from
// report_fan_runtime_failure() and invalidates this, so recovery is a change.
// Fan worker (service) or fan timer (GUI) thread only.  Called after g_appLock
// is released (debug_log can block), so the caller passes the g_app values it
// read while holding it.
static gc_log_steady::Tracker g_fanRuntimeWriteLog = {};
static void log_fan_runtime_write(const char* mode, unsigned int fanCount, int pct, int tempC) {
    char key[64] = {};
    StringCchPrintfA(key, ARRAY_COUNT(key), "mode=%s fans=%u", mode, fanCount);
    gc_log_steady::Decision d = gc_log_steady::observe(&g_fanRuntimeWriteLog,
        key, GetTickCount64(), (unsigned long long)(pct > 0 ? pct : 0),
        g_debug_log_verbose);
    if (gc_log_steady::wants_summary(d)) {
        char window[128] = {};
        gc_log_steady::format_window(window, sizeof(window), d.pending, "pct");
        debug_log("fan runtime writes: steady %s %s lastTempC=%d\n",
            d.action == gc_log_steady::LOG_CHANGE ? "(previous mode)" : key,
            window, tempC);
    }
    if (gc_log_steady::wants_full_line(d)) {
        debug_log("fan runtime write: %s pct=%d tempC=%d\n", key, pct, tempC);
    }
}
#include "main_fan_runtime_failure.cpp"
#include "main_fan_stall.cpp"
static void stop_fan_curve_runtime(bool restoreFanAutoOnExit) {
    if (restoreFanAutoOnExit && (g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive)) {
        char detail[128] = {};
        if (g_app.fanSupported && !g_app.fanIsAuto && nvml_set_fan_auto(detail, sizeof(detail))) {
            g_app.fanIsAuto = true;
        }
    }
    if (HWND mainWnd = app_main_window()) {
        KillTimer(mainWnd, FAN_CURVE_TIMER_ID);
    }
    bool hadRuntime = false;
    int previousFanMode = FAN_MODE_AUTO;
    bool wasManualWithoutRestore = false;
    EnterCriticalSection(&g_appLock);
    hadRuntime = g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive;
    g_app.fanCurveRuntimeActive = false;
    g_app.fanFixedRuntimeActive = false;
    g_app.fanCurveDriverAutoActive = false;
    g_app.fanCurveHasLastAppliedTemp = false;
    g_app.fanRuntimeConsecutiveFailures = 0;
    g_app.fanRuntimeLastApplyTickMs = 0;
    if (hadRuntime && (g_app.activeFanMode == FAN_MODE_CURVE || g_app.activeFanMode == FAN_MODE_FIXED)) {
        previousFanMode = g_app.activeFanMode;
        wasManualWithoutRestore = !restoreFanAutoOnExit && !g_app.fanIsAuto;
        g_app.activeFanMode = FAN_MODE_AUTO;
        g_app.activeFanFixedPercent = 0;
    }
    LeaveCriticalSection(&g_appLock);
    if (wasManualWithoutRestore) {
        // The manual policy is this runtime's own write, not another
        // controller's: every caller follows with its own fan write (driver
        // auto in Reset/rollback/handback, a new runtime, or the failure path).
        debug_log("fan intent: runtime stopped (previous mode=%s) with the driver fan still manual from Green Curve's own runtime; intent returns to Auto until the caller's next fan write\n",
            fan_mode_label(previousFanMode));
    }
    if (app_is_service_process() && hadRuntime) {
        stop_service_fan_runtime_thread();
    }
    if (g_app.hMainWnd) {
        refresh_live_fan_telemetry(true);
    }
    boost_fan_telemetry_for_ms(3000);
    update_fan_telemetry_timer();
    update_tray_icon();
}
static bool nvml_read_temperature(int* temperatureC, char* detail, size_t detailSize) {
    if (temperatureC) *temperatureC = 0;
    g_app.gpuTemperatureValid = false;
    if (!nvml_ensure_ready() || !g_nvml_api.getTemperature) {
        set_message(detail, detailSize, "GPU temperature unsupported");
        return false;
    }
    unsigned int value = 0;
    nvmlReturn_t r = g_nvml_api.getTemperature(g_app.nvmlDevice, NVML_TEMPERATURE_GPU, &value);
    if (r != NVML_SUCCESS) {
        set_message(detail, detailSize, "%s", nvml_err_name(r));
        return false;
    }
    g_app.gpuTemperatureC = (int)value;
    g_app.gpuTemperatureValid = true;
    if (temperatureC) *temperatureC = (int)value;
    return true;
}
#include "main_fan_zero_rpm.cpp"
static void apply_fan_curve_tick_once();
// Every runtime tick ends with the stall check (main_fan_stall.cpp).
static void apply_fan_curve_tick() {
    const unsigned long long readSerialBefore = g_app.fanReadSerial;
    apply_fan_curve_tick_once();
    fan_stall_check_after_tick(readSerialBefore);
}
static void apply_fan_curve_tick_once() {
    // Phase 1: snapshot mode flags and configuration under CS, then release
    // before any NVML calls (which can crash in nvml.dll and kill this thread
    // via VEH, corrupting the CS if held across the crash).
    bool fixedActive = false;
    bool curveActive = false;
    ULONGLONG backoffMs = FAN_RUNTIME_REAPPLY_INTERVAL_MS;
    ULONGLONG now = 0;
    ULONGLONG fixedLastApplyTickMs = 0;
    int fixedTargetPercent = 0;
    EnterCriticalSection(&g_appLock);
    fixedActive = g_app.fanFixedRuntimeActive;
    curveActive = g_app.fanCurveRuntimeActive;
    now = GetTickCount64();
    if (fixedActive) {
        fixedTargetPercent = clamp_percent(g_app.activeFanFixedPercent);
        fixedLastApplyTickMs = g_app.fanRuntimeLastApplyTickMs;
        if (g_app.fanRuntimeConsecutiveFailures > 0) {
            unsigned int factor = 1u << (g_app.fanRuntimeConsecutiveFailures > 4 ? 4 : g_app.fanRuntimeConsecutiveFailures);
            backoffMs *= factor;
            if (backoffMs > 120000) backoffMs = 120000;
        }
    }
    LeaveCriticalSection(&g_appLock);
    if (!fixedActive && !curveActive) return;

    // Phase 2a: fixed-fan mode — NVML calls are made WITHOUT holding g_appLock.
    if (fixedActive) {
        bool needsReapply = (fixedLastApplyTickMs == 0) ||
            ((now - fixedLastApplyTickMs) >= backoffMs);
        bool matches = false;
        char detail[128] = {};
        // Not needed to hold a fixed speed, but clients show this reading and
        // warn about it, and while a fan runtime is active nothing else polls it.
        if (!nvml_read_temperature(nullptr, detail, sizeof(detail)))
            debug_log_on_change("fan runtime: fixed fan temperature not readable: %s\n", detail);
        detail[0] = 0;
        // nvml_manual_fan_matches_target can crash in nvml.dll — NO CS held.
        if (nvml_manual_fan_matches_target(fixedTargetPercent, &matches, detail, sizeof(detail))) {
            // A new target is written even when the old duty is within the
            // readback tolerance of it.
            if (matches && fixedLastApplyTickMs != 0) {
                EnterCriticalSection(&g_appLock);
                if (needsReapply) {
                    mark_fan_runtime_success(now);
                }
                g_app.activeFanMode = FAN_MODE_FIXED;
                g_app.activeFanFixedPercent = fixedTargetPercent;
                g_app.fanRuntimeConsecutiveFailures = 0;
                sync_fan_ui_from_cached_state(window_should_redraw_fan_controls());
                LeaveCriticalSection(&g_appLock);
                return;
            }
        } else if (!needsReapply) {
            report_fan_runtime_failure("Fixed fan runtime verify failed", detail);
            return;
        }
        bool exact = false;
        // nvml_set_fan_manual can crash in nvml.dll — NO CS held.
        if (!nvml_set_fan_manual(fixedTargetPercent, &exact, detail, sizeof(detail), true) || !exact) {
            if (!detail[0] && !exact) {
                set_message(detail, sizeof(detail), "Fan readback did not confirm %d%%", fixedTargetPercent);
            }
            report_fan_runtime_failure("Fixed fan runtime apply failed", detail);
            return;
        }
        EnterCriticalSection(&g_appLock);
        g_app.activeFanMode = FAN_MODE_FIXED;
        g_app.activeFanFixedPercent = fixedTargetPercent;
        mark_fan_runtime_success(now);
        if (app_is_service_process()) {
            populate_control_state(&g_serviceControlState);
            g_serviceControlStateValid = true;
        }
        sync_fan_ui_from_cached_state(window_should_redraw_fan_controls());
        const unsigned int logFanCount = (unsigned int)g_app.fanCount;
        const int logTempC = g_app.gpuTemperatureValid ? g_app.gpuTemperatureC : 0;
        LeaveCriticalSection(&g_appLock);
        log_fan_runtime_write("fixed", logFanCount, fixedTargetPercent, logTempC);
        return;
    }

    // Phase 2b: curve-fan mode — read temperature first (NVML call, no CS).
    int currentTempC = 0;
    char detail[128] = {};
    // nvml_read_temperature can crash in nvml.dll — NO CS held.
    if (!nvml_read_temperature(&currentTempC, detail, sizeof(detail))) {
        report_fan_runtime_failure("Fan curve temperature poll failed", detail);
        return;
    }

    // Phase 3: process temperature and decide whether to apply.
    // Re-acquire CS for g_app reads/writes.
    bool shouldApply = false;
    bool hasLastAppliedTemp = false;
    int lastAppliedPercent = 0;
    int lastAppliedTempC = 0;
    ULONGLONG lastApplyTickMs = 0;
    int consecutiveFailures = 0;
    bool driverAutoActive = false;
    FanCurveConfig activeCurve = {};
    EnterCriticalSection(&g_appLock);
    if (!g_app.fanCurveRuntimeActive) {
        LeaveCriticalSection(&g_appLock);
        return;
    }
    activeCurve = g_app.activeFanCurve;
    hasLastAppliedTemp = g_app.fanCurveHasLastAppliedTemp;
    lastAppliedPercent = g_app.fanCurveLastAppliedPercent;
    lastAppliedTempC = g_app.fanCurveLastAppliedTempC;
    lastApplyTickMs = g_app.fanRuntimeLastApplyTickMs;
    consecutiveFailures = g_app.fanRuntimeConsecutiveFailures;
    driverAutoActive = g_app.fanCurveDriverAutoActive;
    LeaveCriticalSection(&g_appLock);

    if (apply_fan_curve_zero_rpm_tick(&activeCurve, currentTempC,
            hasLastAppliedTemp, lastAppliedTempC, lastAppliedPercent,
            driverAutoActive, lastApplyTickMs, consecutiveFailures, now,
            detail, sizeof(detail))) return;

    const FanCurveTickTarget tickTarget = fan_curve_windows_tick_target(
        &activeCurve, currentTempC, driverAutoActive,
        hasLastAppliedTemp, lastAppliedTempC, lastAppliedPercent);
    const int targetPercent = tickTarget.targetPercent;
    const int nextAppliedTempC = tickTarget.nextAppliedTempC;
    shouldApply = tickTarget.shouldApplyImmediately;
    if (!shouldApply) {
        backoffMs = FAN_RUNTIME_REAPPLY_INTERVAL_MS;
        if (consecutiveFailures > 0) {
            unsigned int factor = 1u << (consecutiveFailures > 4 ? 4 : consecutiveFailures);
            backoffMs *= factor;
            if (backoffMs > 120000) backoffMs = 120000;
        }
        bool timerExpired = (lastApplyTickMs == 0) ||
            ((now - lastApplyTickMs) >= backoffMs);
        if (timerExpired) {
            bool matches = false;
            // nvml_manual_fan_matches_target can crash — NO CS held.
            // Verify against the effective targetPercent (which stays at
            // lastAppliedPercent while hysteresis holds) and preserve
            // nextAppliedTempC so 15 s checks neither drop speed early nor
            // walk the hysteresis anchor downward.
            if (nvml_manual_fan_matches_target(targetPercent, &matches, detail, sizeof(detail))) {
                if (matches) {
                    EnterCriticalSection(&g_appLock);
                    g_app.fanCurveLastAppliedPercent = targetPercent;
                    g_app.fanCurveLastAppliedTempC = nextAppliedTempC;
                    g_app.fanCurveHasLastAppliedTemp = true;
                    mark_fan_runtime_success(now);
                    LeaveCriticalSection(&g_appLock);
                    return;
                }
                debug_log("fan curve tick: timed re-apply needed (speed drifted from %d%%, temp=%d, hysteresisHeld=%d)\n",
                    targetPercent, currentTempC, tickTarget.hysteresisHeld ? 1 : 0);
                shouldApply = true;
            } else {
                debug_log("fan curve tick: timed re-apply forced (verify read failed, target=%d%%, hysteresisHeld=%d)\n",
                    targetPercent, tickTarget.hysteresisHeld ? 1 : 0);
                shouldApply = true;
            }
        }
    }
    if (!shouldApply) return;

    // Phase 4: apply fan speed — nvml_set_fan_manual can crash, NO CS held.
    bool exact = false;
    if (!nvml_set_fan_manual(targetPercent, &exact, detail, sizeof(detail), true) || !exact) {
        if (!detail[0] && !exact) {
            set_message(detail, sizeof(detail), "Fan readback did not confirm %d%%", targetPercent);
        }
        report_fan_runtime_failure("Fan curve runtime apply failed", detail);
        return;
    }

    // Phase 5: write results under CS.
    EnterCriticalSection(&g_appLock);
    g_app.activeFanMode = FAN_MODE_CURVE;
    g_app.activeFanFixedPercent = targetPercent;
    g_app.fanCurveLastAppliedPercent = targetPercent;
    g_app.fanCurveLastAppliedTempC = nextAppliedTempC;
    g_app.fanCurveHasLastAppliedTemp = true;
    bool transitionedFromDriverAuto = g_app.fanCurveDriverAutoActive;
    g_app.fanCurveDriverAutoActive = false;
    mark_fan_runtime_success(now);
    if (transitionedFromDriverAuto) {
        debug_log("fan curve transition: temp=%dC control=manual target=%d%% start=%dC\n",
            currentTempC, targetPercent,
            fan_curve_first_enabled_temperature(&activeCurve));
    }
    if (app_is_service_process()) {
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
    }
    sync_fan_ui_from_cached_state(window_should_redraw_fan_controls());
    const unsigned int logFanCount = (unsigned int)g_app.fanCount;
    LeaveCriticalSection(&g_appLock);
    log_fan_runtime_write("curve", logFanCount, targetPercent, currentTempC);
}
// Fan request validation and the fan step of an apply.
#include "main_fan_apply.h"
#include "single_instance_win32.cpp"
