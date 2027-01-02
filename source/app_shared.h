// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_APP_SHARED_H
#define GREEN_CURVE_APP_SHARED_H

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef _WIN32_IE
#define _WIN32_IE 0x0600
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
// Set the target Windows version above before any CRT header, and load C++
// headers before strsafe installs its C-runtime replacement macros.
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

#include <commctrl.h>
#include <setupapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <strsafe.h>
#include <wtsapi32.h>
#include "win32_utf8_paths.h"
#else
// Linux: opaque stand-ins for the few Win32 types/macros in the shared
// declarations below.  The GPU backend reaches the same nvapi64.dll/NVML logic
// through libnvidia-api.so.1 / libnvidia-ml.so.1; only the UI/service handle
// fields of AppData are unused here.
#include "win32_compat.h"
#endif
// Host-neutral path-protection classification (the F-SEC-1 property and its
// fail-safe rule); the Win32 gatherer lives in service_path_chain.cpp.
#include "service_path_chain_policy.h"
// May we rewrite a folder's permissions to register a service out of it? A
// different question from how protected the folder already is, and the one the
// portable path never asked.
#include "service_install_location_policy.h"
// Why did installing/removing the background service fail, and what does the
// user do about it? Carried across the elevation boundary by exit code.
#include "service_admin_reason_policy.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_checkbox_state.h"

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

// Platform-neutral GPU/IPC data model (NVAPI IDs + structs, NVML typedefs,
// VfBackendSpec, DesiredSettings + IPC validator, ServiceRequest/Response,
// NvmlApi).  Shared verbatim with the Linux backend.
#include "gpu_core.h"
#include "desired_settings_ui_policy.h"
#include "gpu_capability_policy.h"
#include "fan_request_policy.h"
#include "fan_recovery_policy.h"
#include "fan_intent_policy.h"
#include "nvapi_module_policy.h"
// The in-app updater's pure policy and its trust root.  gpu_core.h has already
// pulled in service_protocol.h, which needs update_schedule_policy.h for the
// request validator's bounds; the rest are needed by both ends -- the service
// to fetch/verify/install, the GUI and tray to render what it found.
//
// update_verify_keys.h holds PUBLIC keys only.  Their private halves live
// offline and never enter CI, which is the property that makes them worth more
// than the build-provenance attestation: an attacker who can push a commit can
// mint a valid attestation, but cannot sign with a key GitHub has never held.
#include "update_version_policy.h"
#include "update_manifest_policy.h"
#include "update_url_policy.h"
#include "update_verify_keys.h"
#include "update_install_policy.h"
// The two response read loops, behind a transport seam so the mid-transfer
// size abort -- which regresses silently, because a late check still refuses
// the update -- can be driven by a fake.
#include "update_transport_policy.h"
// How an available update reaches the user without them going looking for it:
// the orange Updates button, the tray tooltip suffix, the tray menu caption,
// and the once-per-machine question that resolves the UNSET auto-check state.
#include "update_presentation_policy.h"
#include "update_channel_policy.h"
#include "machine_dir_policy.h"
// Protocol-v14 readback provenance carried in AppData below.
#include "control_readback_policy.h"
// ProfileReadMode (how a stored profile is decoded) plus the applied-profile
// tick's decision table.  Needed before the profile I/O declared further down.
#include "applied_profile_indicator_policy.h"
// The service-side counterpart: which claimed profile identity a successful
// APPLY is allowed to record, and which proof of it may replace ownership.
#include "service_profile_identity_policy.h"
// Tray icon themes (including the transitional one) plus the tray/main-window
// wording while a hardware write is in flight.  Needed before the tray icon
// array declared further down.
#include "gui_apply_in_flight_policy.h"
// The identity every APPLY/RESET must name; the window path carries it in
// GuiServiceModel, the synchronous path in the record below it.
#include "service_client_precondition_policy.h"
// The single deadline contract shared by both halves of the pipe: what the
// service may spend answering a state read, and the client deadline derived
// from it.  Consumed by the service read handlers, the transport, and the GUI
// coordinator, so none of them can pick a number the others disagree with.
#include "service_request_deadline_policy.h"
#include "gui_service_model.h"
// Which control groups are actionable for a given service/draft state; needs
// gui_service_model.h above for the phase model the glue below reads.
#include "gui_service_actionability_policy.h"
#include "service_lifecycle_policy.h"
// F-APPLY-CEILING: the transition clock ceiling an Apply holds while it
// rewrites the VF curve, so a profile switch can never run the new (raised)
// curve uncapped between the curve write and the lock write.
#include "apply_clock_ceiling_policy.h"
// THE VF offset range, in one place.  Consumed by the FLATTEN tail floor, the
// apply's out-of-range refusal and the low-level write clamp, which used to
// carry three different and mutually contradictory fallbacks.
#include "vf_offset_range_policy.h"
// Which VF points the editor shows: by voltage only, never by a frequency the
// driver moves with temperature.
#include "vf_point_visibility_policy.h"
#include "vf_writable_point_policy.h"
#include "vf_flat_tail_recognition.h"
#include "vf_stock_base_policy.h"
#include "vf_live_offset_policy.h"
#include "vf_tail_floor_policy.h"
// OS-abstraction shim (dynamic loading, sleep, atomics, threads, bounded
// strings, subprocess capture) used by the shared backend.
#include "platform.h"
#include "service_operation_tracker.h"
// Per-tick log lines: log state changes at once, steady repeats as a periodic
// summary, full per-tick detail only with g_debug_log_verbose.
#include "debug_log_steady_state_policy.h"
// Steady-state config.ini read/probe gates (service telemetry + GUI sync).
#include "config_steady_state_policy.h"
// What the GUI says about a new automatic-restore lockout, and the apply's
// recovery sentence the service matches to fill the v29 failure record.
#include "auto_apply_failure_notice_policy.h"

// Emit a debug line only when its formatted text changes from the previous call
// AT THIS CALL SITE.  Cuts repetition of high-frequency idempotent state lines
// (pure capability/cache queries logged on every poll) WITHOUT losing
// information: the first occurrence and every subsequent change are still
// logged.  Each call site keeps its own static cache.  Best-effort under
// threads — a benign race can at most emit a duplicate or drop one line, never
// overflow (StringCch* is bounded).  Use ONLY for idempotent state lines, never
// for event/transition logs that must always appear.
#if defined(_WIN32)
#define debug_log_on_change(fmt, ...) \
    do { \
        if (false) debug_log(fmt, ##__VA_ARGS__); \
        static char s_dbgOnChangePrev__[256]; \
        char dbgOnChangeCur__[256]; \
        StringCchPrintfA(dbgOnChangeCur__, sizeof(dbgOnChangeCur__), fmt, ##__VA_ARGS__); \
        if (strcmp(dbgOnChangeCur__, s_dbgOnChangePrev__) != 0) { \
            StringCchCopyA(s_dbgOnChangePrev__, sizeof(s_dbgOnChangePrev__), dbgOnChangeCur__); \
            debug_log("%s", dbgOnChangeCur__); \
        } \
    } while (0)
#else
#define debug_log_on_change(fmt, ...) \
    do { \
        static char s_dbgOnChangePrev__[256]; \
        char dbgOnChangeCur__[256]; \
        gc_snprintf(dbgOnChangeCur__, sizeof(dbgOnChangeCur__), fmt, ##__VA_ARGS__); \
        if (strcmp(dbgOnChangeCur__, s_dbgOnChangePrev__) != 0) { \
            gc_strlcpy(s_dbgOnChangePrev__, sizeof(s_dbgOnChangePrev__), dbgOnChangeCur__); \
            debug_log("%s", dbgOnChangeCur__); \
        } \
    } while (0)
#endif

int nvmin(int a, int b);
int nvmax(int a, int b);

extern int g_dpi;
extern float g_scale;
extern CRITICAL_SECTION g_configLock;
extern CRITICAL_SECTION g_appLock;

int dp(int px);
// Themed replacement for MessageBox, declared here so every GUI shard can call
// it regardless of unity include order. The real implementation lives in
// ui_message_box.cpp; the service binary gets a no-UI stub in main_shell.cpp.
int gc_message_box(HWND owner, const char* text, const char* caption,
                   unsigned int type);
// Both processes need the shared config/app locks (init_dpi() takes them for
// the GUI); only the GUI has a display to scale for, so the service links no
// DPI code and calls init_app_locks() alone.
void init_app_locks();
#ifndef GREEN_CURVE_SERVICE_BINARY
void enable_best_process_dpi_awareness();
void init_dpi();
#endif

// VF_NUM_POINTS + NVAPI entry-point IDs moved to gpu_core.h

#define WINDOW_WIDTH        1180
#define WINDOW_HEIGHT       800
#define GRAPH_HEIGHT        420
#define APP_ICON_ID         101
#define TRAY_ICON_DEFAULT_ID 111
#define TRAY_ICON_OC_ID     112
#define TRAY_ICON_FAN_ID    113
#define TRAY_ICON_OC_FAN_ID 114
#define TRAY_ICON_PENDING_ID 115
#define APP_NAME            "Green Curve"
#ifndef APP_VERSION
#define APP_VERSION         "dev"
#endif
#ifndef APP_BUILD_NUMBER
#define APP_BUILD_NUMBER    0
#endif
#define APP_TITLE           APP_NAME " v" APP_VERSION
#define APP_CLASS_NAME      "GreenCurveClass"
#define APP_EXE_NAME        "greencurve.exe"
// Wide form, for the cross-session process match the updater does before an
// install (see main_service_update_worker.cpp).
#define APP_EXE_NAME_W      L"greencurve.exe"
#define APP_SERVICE_EXE_NAME "greencurve-service.exe"
#define APP_SERVICE_EXE_NAME_W L"greencurve-service.exe"
#define APP_LOG_FILE        "greencurve_log.txt"
#define APP_CLI_LOG_FILE    "greencurve_cli_log.txt"
#define APP_DEBUG_LOG_FILE  "greencurve_debug.txt"
#define APP_JSON_FILE       "greencurve_curve.json"
#define APP_VF_DUMP_FILE    "greencurve_vf_dump.txt"
#define APP_DEBUG_ENV       "GREEN_CURVE_DEBUG"
#define APP_DEBUG_DEFAULT_ENABLED 1
#define APP_WM_SYNC_STARTUP (WM_APP + 1)
#define APP_WM_TRAYICON     (WM_APP + 2)
#define APP_WM_SERVICE_STATUS (WM_APP + 3)
#define APP_WM_DEFERRED_RELAUNCH (WM_APP + 4)
#define APP_WM_ENSURE_LAYOUT_FOCUS (WM_APP + 5)
#define APP_WM_MUTATION_COMPLETE (WM_APP + 6)
#define APP_WM_SERVICE_IO_COMPLETE (WM_APP + 7)
#define APP_WM_SELECTED_GPU_PNP (WM_APP + 8)
#define APP_WM_ACTIVATE_EXISTING_INSTANCE (WM_APP + 9)
// One finished Updates-dialog service command, posted by the detached worker
// in gui_update_command_worker.cpp.  Addressed to the MAIN window rather than
// the dialog so it can never land on a destroyed or recycled dialog HWND.
#define APP_WM_UPDATE_COMMAND_COMPLETE (WM_APP + 10)
#define APP_WM_PROFILE_TRANSFER_COMPLETE (WM_APP + 11)
#define APP_SINGLE_INSTANCE_READY_NAME "Local\\GreenCurveMainWindowReady"
#define APPLY_BTN_ID        2000
#define REFRESH_BTN_ID      2001
#define RESET_BTN_ID        2003
#define LICENSE_BTN_ID      2005
#define GPU_OFFSET_EXCLUDE_LOW_LABEL_ID 2006
#define PROFILE_COMBO_ID    2020
#define PROFILE_LOAD_ID     2021
#define PROFILE_SAVE_ID     2022
#define PROFILE_CLEAR_ID    2023
#define APP_LAUNCH_COMBO_ID 2024
#define LOGON_COMBO_ID      2025
#define PROFILE_LABEL_ID    2026
#define PROFILE_STATE_ID    2027
#define APP_LAUNCH_LABEL_ID 2028
#define LOGON_LABEL_ID      2029
#define SHARE_ALL_USERS_CHECK_ID 2041
#define MACHINE_LOGON_MENU_PUBLISH_ID 2042
#define MACHINE_LOGON_MENU_CLEAR_MACHINE_SLOT_ID 2043
#define SHARED_PROFILES_BTN_ID 2044
#define PROFILE_CAPTURE_ID 2048
#define PROFILE_IMPORT_ID 2049
#define PROFILE_EXPORT_ID 2050
#define LIVE_SENSORS_CHECK_ID 2053
#define MACHINE_LOGON_MENU_RESTRICT_ID 2045
// Base for the per-slot items in the "Shared profiles" popup menu (BASE+slot).
#define SHARED_PROFILE_MENU_BASE 2400
// CB_SETITEMDATA tag for the unified "Apply profile after user log in:" combo:
// item data 0 = no personal choice (use admin default if any), 1..CONFIG_NUM_SLOTS
// = per-user logon_slot, (LOGON_COMBO_SHARED_FLAG | N) = admin shared bank slot N
// (logon_shared_slot).  The flag sits above the slot range so there is no overlap.
#define LOGON_COMBO_SHARED_FLAG 0x100
#define PROFILE_STATUS_ID   2030
#define START_ON_LOGON_CHECK_ID 2031
#define FAN_MODE_COMBO_ID   2032
#define FAN_CURVE_BTN_ID    2033
#define XBAR_ADVANCED_BTN_ID 2036
#define GPU_OFFSET_EXCLUDE_LOW_EDIT_ID 2034
#define LOGON_HINT_ID       2035
// 2036 and 2038 were the STATIC captions next to the two checkboxes below. Both
// captions now live inside their own BUTTON (F-CHECKBOX-HIT), so the ids are
// retired rather than reused.
#define SERVICE_ENABLE_CHECK_ID 2037
#define SERVICE_STATUS_ID   2039
#define GPU_SELECT_COMBO_ID 2040
#define LOCK_BASE_ID        3000
#define GPU_OFFSET_ID       2010
#define MEM_OFFSET_ID       2011
#define POWER_LIMIT_ID      2012
#define FAN_CONTROL_ID      2013
#define TRAY_MENU_SHOW_ID   2100
#define TRAY_MENU_EXIT_ID   2101
#define LOCK_CTX_NONE_ID    2110
#define LOCK_CTX_FLATTEN_ID 2111
#define LOCK_CTX_PIN_ID     2112
// Auto-profiles: main-window "Profiles" button + submenu command IDs.
#define AUTO_PROFILE_BTN_ID 2046
// Opens the Updates dialog.  One button rather than inline status text: updates
// are a rare, deliberate errand, and the main window is already dense.
#define UPDATE_BTN_ID       2047
// Shown in the tray menu only while an update is actually installable, so the
// menu does not grow a permanently disabled entry.
#define TRAY_MENU_UPDATE_ID 2102
#define AUTO_PROFILE_MENU_TOGGLE_ID 2120
#define AUTO_PROFILE_MENU_CONFIGURE_ID 2121
// Base for the per-slot "apply profile N" items in the Profiles popup / tray
// submenu (BASE + slot, slot 1..CONFIG_NUM_SLOTS).  2500..2599 is unused.
#define AUTO_PROFILE_MENU_SLOT_BASE 2500
// Global hotkey id base (RegisterHotKey ids 0..0xBFFF are app-owned); per-slot
// id = BASE + slot.  Kept clear of the WM_COMMAND control-id space.
#define AUTO_PROFILE_HOTKEY_ID_BASE 0xA000

#define FAN_CURVE_TIMER_ID  1
#define FAN_TELEMETRY_TIMER_ID 2
#define SERVICE_RECONNECT_TIMER_ID 3
#define AUTO_PROFILE_DEBOUNCE_TIMER_ID 4
#define AUTO_PROFILE_BACKSTOP_TIMER_ID 5
// Repaints the F-INFLIGHT banner's indeterminate sweep. Presentation only; it
// runs solely while a hardware write is in flight. See
// gui_apply_in_flight_policy.h.
#define APPLY_IN_FLIGHT_TIMER_ID 6
// FAN_CURVE_MAX_POINTS, FAN_CURVE_MAX_HYSTERESIS_C, MAX_GPU_FANS,
// MAX_GPU_ADAPTERS moved to gpu_core.h
#define CONFIG_FILE_NAME    "config.ini"
// Machine-wide shared profile bank + all-users default logon assignment.
// Lives under %ProgramData%\Green Curve (a fixed, all-users-readable,
// admin-write known folder) — see resolve_machine_config_path().
#define MACHINE_CONFIG_FILE_NAME "shared-profiles.ini"
// Legacy name/location: older builds stored the bank as "machine.ini" next to
// the installed service binary. migrate_legacy_machine_config() copies it into
// the %ProgramData% location on first elevated service start, then removes it.
#define LEGACY_MACHINE_CONFIG_FILE_NAME "machine.ini"
#define STARTUP_TASK_PREFIX "Green Curve Startup - "
// CONFIG_NUM_SLOTS, CONFIG_DEFAULT_SLOT, NVML_PERF_STR_LEN,
// MIN_VISIBLE_VOLT_mV, VF_PLACEHOLDER_MAX_FREQ_MHz moved to gpu_core.h

// The window palette is shared verbatim with the standalone installer, which
// cannot include this header, so it lives in its own dependency-free file.
#include "theme_palette.h"

// Button sets and geometry for the themed message box (gc_message_box below).
#include "message_box_policy.h"
// Per-domain "typed but not applied yet" decision shared by the orange field
// presentation and the Apply enable gate (F-PENDING).
#include "gui_pending_changes_policy.h"

// LockMode, NVML/NVAPI types+enums, VfBackendSpec, VFCurvePoint, fan structs,
// ControlState, GpuAdapterInfo moved to gpu_core.h
struct GuiDraft {
    bool attached;
    bool detached;
    // A sparse profile can be loaded before the first READY envelope. Keep the
    // overlay until a live baseline exists, then rebase it once and bind it to
    // that GPU/topology instead of treating omitted fields as numeric defaults.
    bool pendingDesiredValid;
    DesiredSettings pendingDesired;
    GpuAdapterInfo gpu;
    gc_u64 topologySignature;
    unsigned int curveMHz[VF_NUM_POINTS];
    bool curveValueValid[VF_NUM_POINTS];
    char curveText[VF_NUM_POINTS][16];
    char gpuOffsetText[32];
    char gpuOffsetExcludeLowText[16];
    char memOffsetText[32];
    char powerLimitText[32];
    char fanFixedText[16];
    char xbarOffsetText[32];
    char xbarMsvddOffsetText[32];
    char sysClkOffsetText[32];
    char videoClkOffsetText[32];
};

// What the GPU currently has applied, as resolved by capture_gui_apply_settings()
// while it diffs the editor against live state.  Reported back to the caller so
// the high-overclock confirmation compares against the same baseline the
// change-detection used instead of re-deriving it and drifting apart.
struct OcApplyBaseline {
    int currentGpuOffsetMHz;
    int currentMemOffsetMHz;
    // F-05-001: microvolts, the wire/state unit. The confirmation converts to
    // millivolts because that is what the XBAR dialog edits and what the user
    // typed; carrying the state unit here keeps this struct a plain mirror of
    // the change-detection baseline rather than a second representation.
    int currentXbarMsvddOffsetUv;
};

struct AppData {
    HINSTANCE hInst;
    HWND hMainWnd;
    HWND hEditsMhz[VF_NUM_POINTS];
    HWND hEditsMv[VF_NUM_POINTS];
    HWND hLocks[VF_NUM_POINTS];
    HWND hLockTooltip;
    HWND hApplyBtn;
    HWND hRefreshBtn;
    HWND hResetBtn;
    HWND hLicenseBtn;
    HWND hUpdateBtn;
    HWND hGpuOffsetEdit;
    HWND hGpuOffsetExcludeLowEdit;
    HWND hGpuOffsetExcludeLowLabel;
    HWND hMemOffsetEdit;
    HWND hPowerLimitEdit;
    HWND hFanEdit;
    HWND hFanModeCombo;
    HWND hFanCurveBtn;
    HWND hXbarAdvancedBtn;
    HWND hProfileCombo;
    HWND hProfileLoadBtn;
    HWND hProfileSaveBtn;
    HWND hProfileClearBtn;
    HWND hLiveSensorsCheck;  // graph header sensor row (gui_live_sensors.cpp)
    bool guiLiveSensorsVisible;  // config.ini [ui] live_sensors
    HWND hProfileLabel;
    HWND hProfileStateLabel;
    HWND hAppLaunchCombo;
    HWND hLogonCombo;
    HWND hShareAllUsersCheck;
    HWND hSharedProfilesBtn;
    HWND hAutoProfilesBtn;
    HWND hAppLaunchLabel;
    HWND hLogonLabel;
    HWND hProfileStatusLabel;
    HWND hStartOnLogonCheck;
    HWND hLogonHintLabel;
    HWND hServiceEnableCheck;
    // Last tick actually painted for each owner-draw main-window checkbox.
    // draw_themed_button() writes these; the control projections read them to
    // decide whether a repaint is owed.  These controls are BS_OWNERDRAW, so
    // Windows stores no native check state to ask (see ui_checkbox_state.h).
    UiCheckboxState shareAllUsersPainted;
    UiCheckboxState serviceEnablePainted;
    UiCheckboxState startOnLogonPainted;
    bool startOnLogonPaintedKnown;
    int machineLogonSlotCache;
    // Profile-slot "is saved" state, cached for every slot.  update_profile_
    // action_buttons() is called from the service-state projection now, which
    // runs about twice a second while the model is not READY, and
    // is_profile_slot_saved() costs up to six INI section reads under the
    // storage lock.  Invalidated on any config write, next to the tray cache.
    bool profileSlotSavedCache[CONFIG_NUM_SLOTS];
    bool profileSlotCacheValid;
    // Monotonic counter bumped by invalidate_tray_profile_cache() on GUI
    // profile/preference config writes, configPath changes, and profile-
    // metadata invalidations, so steady-state telemetry can validate
    // AppliedProfileSyncCache in memory without statting config.ini every
    // 1-3 s.
    gc_u64 localConfigWriteGeneration;
    // Whether each service-dependent assignment currently holds a non-default
    // value. Such a control stays enabled even with no service so the assignment
    // can be cleared -- a logon assignment keeps a Task Scheduler entry alive,
    // and clearing the profile does not remove logon_shared_slot.
    bool logonAssignmentPresentCache;
    bool appLaunchAssignmentPresentCache;
    bool startOnLogonPresentCache;
    // Number of shared-bank slots that hold a profile.  Owned by
    // update_share_all_users_check_state(), which is where the machine config is
    // already scanned; the projection re-asserts the shared button from this
    // rather than rescanning a second config file per tick.
    int sharedProfileCountCache;
    // Per-slot shared-bank presence, from the same machine-config scan. Lets the
    // service-state projection re-assert the share checkbox without reading a
    // second config file on every tick.
    bool machineProfileSlotSavedCache[CONFIG_NUM_SLOTS];
    // Shared-only policy (admin restricts non-admins to admin-published profiles).
    // restrictPolicyActive: the machine policy flag (cached from the shared bank).
    // currentUserIsLocalAdmin: whether THIS user is a machine admin (even unelevated).
    // loadedSharedSlot: the shared bank slot currently loaded into the editor
    //   (0 = none/custom); a clean apply of it is sent as an authoritative
    //   "apply shared slot N" so the service applies its own copy under policy.
    bool restrictPolicyActive;
    bool currentUserIsLocalAdmin;
    int loadedSharedSlot;
    HWND hServiceStatusLabel;
    HWND hGpuSelectCombo;

    HBRUSH hWindowClassBrush;
    HANDLE hStartupSyncThread;
    bool startupSyncInFlight;
    volatile LONG startupSyncGeneration;
    bool applyInFlight;
    HDC hMemDC;
    HBITMAP hMemBmp;
    HBITMAP hOldBmp;

    // Cached GDI objects for graph rendering
    HPEN hCachedGridPen;
    HPEN hCachedAxisPen;
    HFONT hCachedFont;
    HFONT hCachedFontSmall;

    HMODULE hNvApi;
    // Version of the mapped hNvApi image, read once at load (0/0 = unknown).
    // A driver update replaces the file on disk, never this process's mapping.
    DWORD nvapiImageVersionMs;
    DWORD nvapiImageVersionLs;
    GPU_HANDLE gpuHandle;
    unsigned int selectedGpuIndex;
    unsigned int selectedNvmlIndex;
    bool selectedGpuExplicit;
    bool selectedGpuIdentityValid;
    bool selectedGpuOrdinalFallback;
    bool configuredGpuSelectionUnresolved;
    GpuAdapterInfo adapters[MAX_GPU_ADAPTERS];
    unsigned int adapterCount;
    GpuAdapterInfo selectedGpu;
    char gpuName[256];
    char configPath[MAX_PATH];
    unsigned int gpuArchitecture;
    unsigned int gpuImplementation;
    unsigned int gpuChipRevision;
    unsigned int gpuDeviceId;
    unsigned int gpuSubSystemId;
    unsigned int gpuPciRevisionId;
    unsigned int gpuExtDeviceId;
    bool gpuArchInfoValid;
    bool gpuPciInfoValid;
    GpuFamily gpuFamily;
    const VfBackendSpec* vfBackend;
    // Per-domain control-surface capability for the selected adapter, filled by
    // the read-only probe in main_runtime_nvml.cpp.  Zero-initialized means
    // "nothing probed", which by construction reports every domain available —
    // see the core invariant in gpu_capability_policy.h.
    GpuCapabilityProbe gpuCapability;
    bool xbarProbeValid;
    bool xbarFreqReadbackValid;
    bool xbarMsvddReadbackValid;
    int xbarFreqOffsetKhz;
    int xbarMsvddOffsetUv;
    unsigned int xbarMeasuredClockKhz;
    unsigned int xbarMeasuredVoltageUv;
    bool sysClkProbeValid;
    bool sysClkFreqReadbackValid;
    int sysClkFreqOffsetKhz;
    unsigned int sysClkMeasuredClockKhz;
    // VIDEO clock domain: pinned ClkDomains entry 4 (differentially
    // identified via a +400 MHz exact single-dword control-block diff).
    bool videoClkProbeValid;
    bool videoClkFreqReadbackValid;
    int videoClkFreqOffsetKhz;
    unsigned int videoClkMeasuredClockKhz;

    bool nvmlReady;
    nvmlDevice_t nvmlDevice;
    // Each adapter's NVML UUID (binary; all zero = none) and the identity it
    // was matched against (nvml_adapter_uuid_policy.h). Rebuilt when NVML is
    // matched by PCI identity, cleared with the adapter cache, published only
    // for an adapter that is still that card. Written and read under g_appLock.
    unsigned char adapterNvmlUuid[MAX_GPU_ADAPTERS][16];
    GpuAdapterInfo adapterNvmlUuidIdentity[MAX_GPU_ADAPTERS];

    VFCurvePoint curve[VF_NUM_POINTS];
    int freqOffsets[VF_NUM_POINTS];
    gc_i64 freqOffsetsHz[VF_NUM_POINTS];
    bool vfOffsetsHzValid;
    gc_i64 curveFrequencyHz[VF_NUM_POINTS];
    bool vfFrequenciesHzValid;
    int populatedOrdinal[VF_NUM_POINTS]; // ordinal index (0-based) per populated point, -1 for unpopulated
    int numPopulated;
    bool loaded;

    int visibleMap[VF_NUM_POINTS];
    int numVisible;
    // Flat low-voltage floor, decided once per topology binding
    // (vf_writable_point_policy.h); visibleMap lists outside it below 700 mV.
    VfFloorBinding vfFloorBinding;
    // Observed unshaped stock curve cache and derived stock-base estimate for
    // GUI curve previews (vf_stock_base_policy.h).
    VfStockCurveCache stockCurveCache;
    VfStockBaseEstimate stockBaseEstimate;
    // Measured flatten-tail depth (vf_tail_floor_policy.h).  The process that
    // owns the GPU keeps the record with its topology/driver identity
    // (vf_tail_floor_runtime.h); a GUI served by the service adopts the
    // service's published value instead (v41 snapshot record).
    VfTailFloor vfTailFloor;
    bool vfTailFloorAdopted;

    int lockedVi = -1;
    int lockedCi = -1;
    unsigned int lockedFreq = 0;
    LockMode lockMode = LOCK_MODE_NONE;
    bool guiLockTracksAnchor = true;
    // The editor lock last projected from a flatten another tool set
    // (gui_observed_lock_policy.h); only meaningful while observedLockValid.
    bool observedLockValid = false;
    int observedLockCi = -1;
    unsigned int observedLockMHz = 0;

    int gpuClockOffsetkHz;
    int memClockOffsetkHz;
    // A setter may have changed memory before its verification failed.
    bool memOffsetWriteUncertain;
    gc_u32 gpuOffsetOwnedSurface;
    gc_u32 gpuOffsetUncertainSurface;
    gc_u32 gpuOffsetRecoverySurfaces;
    int gpuClockOffsetMinMHz;
    int gpuClockOffsetMaxMHz;
    int memClockOffsetMinMHz;
    int memClockOffsetMaxMHz;
    int curveOffsetMinkHz;
    int curveOffsetMaxkHz;
    int offsetReadPstate;
    bool gpuOffsetRangeKnown;
    bool memOffsetRangeKnown;
    gc_u32 memOffsetSurface; // exact programmable getter provenance
    bool curveOffsetRangeKnown;
    // Protocol v14 provenance for the scalars above; see
    // control_readback_policy.h.  Those values deliberately keep a last-known
    // or intent fallback so the editor stays populated, which means the number
    // alone cannot say whether the driver was actually reachable.
    HardwareReadbackValidity readback;
    int pstateGpuOffsetkHz;
    unsigned int pstateMemMaxMHz;
    int powerLimitPct;
    int powerLimitDefaultmW;
    int powerLimitCurrentmW;
    int powerLimitMinmW;
    int powerLimitMaxmW;
    // The setter may mutate the board before post-write verification fails.
    // Keep the last complete surface evidence separately so recovery can force
    // the board back to its default without trusting an unknown current value.
    bool powerLimitSurfaceProven;
    bool powerLimitWriteUncertain;
    int powerLimitRecoveryDefaultmW;
    int powerLimitRecoveryMinmW;
    int powerLimitRecoveryMaxmW;

    // Board maximum memory clock without the user offset (NVML "Max Clocks").
    unsigned int nvmlMemMaxMHz;

    bool vfInfoCached;
    unsigned char vfMask[32];

    bool fanSupported;
    bool fanRangeKnown;
    bool fanIsAuto;
    unsigned int fanCount;
    unsigned int lastKnownFanCount;
    bool lastKnownFanCountValid;
    GpuAdapterInfo lastKnownFanCountGpu;
    unsigned int ownedFanCount;
    GpuAdapterInfo ownedFanCountGpu;
    unsigned int persistedOwnedFanCount;
    void (*onOwnedFanCount)(unsigned int count);
    unsigned int fanMinPct;
    unsigned int fanMaxPct;
    unsigned int fanPercent[MAX_GPU_FANS];
    unsigned int fanTargetPercent[MAX_GPU_FANS];
    unsigned int fanRpm[MAX_GPU_FANS];
    unsigned int fanPolicy[MAX_GPU_FANS];
    unsigned int fanControlSignal[MAX_GPU_FANS];
    unsigned int fanTargetMask[MAX_GPU_FANS];

    int gpuTemperatureC;
    bool gpuTemperatureValid;

    bool guiCurvePointExplicit[VF_NUM_POINTS];
    // Provenance that travels with the ownership flag above.  See
    // DesiredSettings::curvePointFromGpuOffset: a point the editor owns may be a
    // typed absolute MHz or a projection of the GPU offset over a stock base,
    // and only the first may hold the driver to its number.  The VF edit fields
    // show the same digits either way, so this cannot be recovered later.
    bool guiCurvePointFromGpuOffset[VF_NUM_POINTS];
    // The user typed point ci since the editor took its current base
    // (gui_editor_base_policy.h). Projections never set it, so a point the
    // editor merely shows keeps the base record's authority.
    bool guiCurvePointTyped[VF_NUM_POINTS];
    bool guiStateDirty;
    bool guiHasUserModifiedValues;
    // A manual Refresh is waiting for its full-sync completion.  The refresh no
    // longer tears the presentation down to announce itself (that flashed the
    // sync overlay and the neutral tray theme), so this is what turns the
    // silently queued read back into visible feedback when it lands.
    bool guiManualResyncPending;
    int guiGpuOffsetMHz;
    int guiGpuOffsetExcludeLowCount;
    int guiMemOffsetMHz;
    int guiPowerLimitPct;
    // Provenance of the two offset editors, per field: true while the value on
    // screen came from a profile population (user/shared/machine slot load, the
    // pre-READY pending draft, startup, or the post-apply repopulate) and has
    // not been hand-edited since.  The high-overclock confirmation exempts
    // profile-sourced values: those are the user's own reviewed intent, so
    // re-applying them must not nag.  Cleared by the genuine EN_CHANGE edits.
    bool guiGpuOffsetFromProfileLoad;
    bool guiMemOffsetFromProfileLoad;
    int appliedGpuOffsetMHz;
    int appliedGpuOffsetExcludeLowCount;
    bool lastApplyUsedGpuOffset;
    int appliedLockVi = -1;
    int appliedLockCi = -1;
    unsigned int appliedLockFreq = 0;
    LockMode appliedLockMode = LOCK_MODE_NONE;
    // Whether GREEN CURVE is the owner of each advanced-clock domain's current
    // value, i.e. whether an apply of ours put it there.
    //
    // CT-08.  The baseline reset used to zero every nonzero probed
    // XBAR/MSVDD/SYS/VIDEO value, and Apply then restored only the fields the
    // incoming request named -- so a core-clock-only profile switch wiped an
    // advanced offset that something else had set, and never put it back.
    // These flags are what distinguishes "a previous profile of ours set this
    // and the replacement drops it, so clean it up" from "this value is not
    // ours, leave it alone".  Set on a verified advanced write, cleared when
    // the domain is reset to stock.
    bool appliedAdvancedOwnedXbar;
    bool appliedAdvancedOwnedMsvdd;
    bool transitionClockCapActive;
    unsigned int transitionClockCapMHz;
    bool appliedAdvancedOwnedSysClk;
    bool appliedAdvancedOwnedVideoClk;
    // Drift-free applied/owned VF curve intent, per point (0 = not owned; show live
    // readback instead). This is populated EXCLUSIVELY from intent (the applied or
    // service-active DesiredSettings), never from live g_app.curve readback. The
    // NVIDIA VF curve legitimately shifts under boost/temperature; that drift is
    // telemetry only and must never leak into the editor, the graph, fan-only apply
    // classification, or a saved profile. This baseline is the single source used to
    // display/compare owned points so expected drift produces no unexpected values.
    unsigned int appliedCurveMHz[VF_NUM_POINTS];
    // Provenance of appliedCurveMHz, kept for the same reason: the editor
    // repopulates owned points from this baseline, so without it a refresh
    // after an apply would turn every projected point back into an absolute.
    bool appliedCurveFromGpuOffset[VF_NUM_POINTS];

    int guiFanMode;
    int guiFanFixedPercent;
    FanCurveConfig guiFanCurve;
    FanRecoveryChoice guiFanChoice;  // fan setting chosen since a published hold
    int guiXbarOffsetKhz;
    int guiXbarMsvddOffsetUv;
    bool guiXbarOffsetFromProfileLoad;
    bool guiXbarMsvddOffsetFromProfileLoad;
    int guiSysClkOffsetKhz;
    bool guiSysClkOffsetFromProfileLoad;
    int guiVideoClkOffsetKhz;
    bool guiVideoClkOffsetFromProfileLoad;

    int activeFanMode;
    int activeFanFixedPercent;
    FanCurveConfig activeFanCurve;
    bool fanCurveRuntimeActive;
    bool fanFixedRuntimeActive;
    bool fanMutationAttempted;
    bool lastRollbackFanHandbackAutoVerified;
    bool lastRollbackFanHandbackIncomplete;
    // The last service Apply was refused because its settings cannot work on
    // this GPU as it is now: nothing was written and a retry changes nothing.
    bool lastApplyRefusedAsImpossible;
    gc_u8 lastRollbackFanHandbackOutcome;
    char lastRollbackFanHandbackSummary[128];
    // Curve intent may temporarily hand the hardware to driver automatic mode
    // for native zero-RPM.  Keep that runtime sub-state separate from
    // activeFanMode, which remains FAN_MODE_CURVE throughout.
    bool fanCurveDriverAutoActive;
    int fanCurveLastAppliedPercent;
    int fanCurveLastAppliedTempC;
    bool fanCurveHasLastAppliedTemp;
    unsigned int fanRuntimeConsecutiveFailures;
    ULONGLONG fanRuntimeLastApplyTickMs;
    // Bumped by every runtime start (a new command for the stall check) and
    // by every completed fan read (main_fan_stall.cpp).
    unsigned long long fanRuntimeGeneration;
    unsigned long long fanReadSerial;

    // --- Driver upgrade resilience ---
    bool deviceRemoved;               // GPU display adapter removed (driver uninstall in progress)
    bool pendingDeviceRecovery;       // Service has detected device removal; run recovery after arrival
    unsigned long long deviceRemoveTimeMs; // When device was last removed (tick count)

    bool launchedFromLogon;
    bool startHiddenToTray;
    // Durable presentation intent. Windows may reconstruct/show top-level
    // windows while the display driver reconnects; only an explicit user open
    // clears this and permits the main window to become visible.
    bool trayWindowHiddenIntent;
    bool trayUsesNotificationVersion4;
    bool appLaunchEvaluationPending;
    // A scheduled logon launch is only a tray/UI handoff.  The LocalSystem
    // service exclusively owns automatic profile application; the GUI keeps
    // this state only while waiting to display its first initialized service
    // snapshot, rather than treating an early SCM/pipe gap as a failed launch.
    bool logonServiceReadinessPending;
    unsigned long long logonServiceReadinessDeadlineTickMs;
    unsigned int logonServiceReadinessDeferredAttempts;
    bool isServiceProcess;
    bool usingBackgroundService;
    bool backgroundServiceInstalled;
    bool backgroundServiceRunning;
    bool backgroundServiceAvailable;
    bool backgroundServiceBroken;
    // 512, not 256: a service-install failure now carries a full remedy
    // sentence plus the pointer to the log of the account that approved the
    // elevation prompt (service_admin_reason_policy.h). At 256 the pointer --
    // the half the user cannot guess -- was the part that got truncated away.
    char backgroundServiceError[512];
    // A state read that missed its deadline against a service the transport
    // could still reach (F-READ-MISS).  Distinct from backgroundServiceBroken
    // on purpose: the live presentation stays up and keeps its last coherent
    // values, labelled stale, because the service is busy rather than gone.
    // Cleared by the next successful read.  See
    // service_request_deadline_policy.h.
    bool serviceReadStale;
    unsigned int serviceReadMissStreak;
    bool serviceSnapshotAuthoritative;
    ServiceProfileSource serviceActiveProfileSource;
    unsigned int serviceActiveProfileSlot;
    ServiceLifecycleTrigger serviceLastLifecycleTrigger;
    ServiceLifecycleResult serviceLastLifecycleResult;
    ServiceAutoRestoreLockoutReason serviceAutoRestoreLockoutReason;
    // GUI copy of the v29 snapshot record behind an AUTOMATIC_APPLY_FAILED
    // lockout (what failed, and whether the clocks were recovered to stock).
    ServiceAutoApplyFailure serviceAutoApplyFailure;
    ServiceFanFault serviceFanFault;  // v39: the last fan the service handed back
    // v40: the service's own reading (service process) or the last adopted
    // snapshot's (GUI); see main_service_live_sensors.cpp, live_sensor_strip.h.
    ServiceLiveSensors liveSensors;
    bool serviceActiveDesiredValid;
    DesiredSettings serviceActiveDesired;
    // The editor's base record (gui_editor_base.cpp): guiEditorBaseRecord is
    // the loaded slot record while guiEditorBaseMode is
    // GUI_EDITOR_BASE_LOADED_RECORD.
    int guiEditorBaseMode;
    int guiEditorBaseSlot;
    DesiredSettings guiEditorBaseRecord;
    // A legacy-loaded personal slot's drift-free ownership read
    // (PROFILE_READ_FOR_OWNERSHIP), taken once at attach so the Apply enable
    // can ask the tray tick's question on every refresh without a disk read.
    // Meaningful only in GUI_EDITOR_BASE_LOADED_LEGACY with a slot.
    bool guiEditorLegacySlotOwnershipValid;
    DesiredSettings guiEditorLegacySlotOwnership;
    bool serviceControlStateValid;
    ControlState serviceControlState;
    // Main-thread-owned authority model.  Pipe/SCM workers may only post
    // immutable completions; HWND, tray, config and these fields are updated by
    // the window thread.
    GuiServiceModel guiServiceModel;
    GuiDraft guiDraft;
    // Counts user edits. A write remembers the count it was started with, so its
    // result does not discard what the user changed in the meantime.
    gc_u32 guiDraftRevision;
    // Of the last adopted service state: its controlRevision, and which wanted
    // settings are not in force on the GPU (unverified_domains_policy.h).
    gc_u64 serviceControlRevision;
    gc_u32 serviceUnverifiedDomains;
    bool backgroundServiceToggleInFlight;
    bool backgroundServiceToggleTargetEnabled;
    bool backgroundServicePendingRelaunch;
    bool trayIconAdded;
    int trayIconState;
    HICON trayIcons[TRAY_ICON_STATE_COUNT];
    bool trayProfileCacheValid;
    bool trayLastRenderedValid;
    int trayLastRenderedState;
    char trayProfileCacheProfilePart[64];
    char trayLastRenderedTip[128];
    // GcUpdateAlert last PAINTED onto the Updates button, held as an int so
    // this header does not have to order itself against the enum's definition.
    // The button is owner-drawn and stores no state of its own, so the only way
    // to know a repaint is owed is to remember what was drawn -- the same
    // mirror ui_checkbox_state.h keeps for the owner-drawn checkboxes.
    int updateAlertPainted;
    char backgroundServiceOwnerUser[256];
    DWORD backgroundServiceOwnerSessionId;
    ULONGLONG backgroundServiceOwnerUtcMs;
};

// DesiredSettings, validate_desired_settings_for_ipc(),
// lock_mode_sync_allowed() moved to gpu_core.h
struct CliOptions {
    bool recognized;
    bool showHelp;
    bool dump;
    bool json;
    bool probe;
    // Read-only in-process driver/arch pre-flight; the Windows counterpart of
    // the Linux daemon's --self-test.  Never mutates GPU state and needs no
    // background service.
    bool selfTest;
    // Read-only raw clock-domain capture, including unrecognized layouts.
    bool clkDomainDump;
    // Opt-in ClkDomains identification probe (--clk-domain-probe): writes a
    // small, immediately-restored offset into each candidate control-block
    // entry to map entries to physical clock domains.  Transiently mutates
    // GPU clock state; needs no background service.
    bool clkDomainProbe;
    bool hasProbeOutputPath;
    bool reset;
    bool saveConfig;
    bool applyConfig;
    bool logonStart;
    bool trayStart;
    bool serviceInstall;
    bool serviceRemove;
    bool startupTaskEnable;
    bool startupTaskDisable;
    bool setMachineLogonSlot;
    bool clearMachineLogonSlot;
    int machineLogonSlotValue;
    bool publishSlotToMachine;
    bool clearMachineSlot;
    int machineSlotValue;
    bool shareSlot;
    bool unshareSlot;
    int shareSlotValue;
    bool setRestrictPolicy;
    int restrictPolicyValue;
    bool hasConfigPath;
    // Setup/updater support: capture the settings the service currently holds
    // into a standalone file, and apply such a file back as an explicit CLI
    // Apply.  Used by the installer to carry a user's live tuning across an
    // upgrade.  See main_settings_transfer.cpp.
    bool exportActiveSettings;
    bool applySettingsFile;
    char settingsFilePath[MAX_PATH];
    char configPath[MAX_PATH];
    char probeOutputPath[MAX_PATH];
    char error[256];
    DesiredSettings desired;
};

// Service protocol (magic/version/commands), ServiceSnapshot, and
// ServiceRequest/Response live in service_protocol.h (included by gpu_core.h).
extern AppData g_app;

// The service never creates a window: g_app.hMainWnd is assigned only by the
// GUI-only entry.cpp.  Shared shards test the handle through this accessor so
// the compiler can drop every window, tray, and timer branch from the service
// image instead of linking user32 UI calls a SYSTEM process can never make.
static inline HWND app_main_window() {
#ifdef GREEN_CURVE_SERVICE_BINARY
    return nullptr;
#else
    return g_app.hMainWnd;
#endif
}

// The mirror image: the GUI binary never becomes the service.
// g_app.isServiceProcess is set only by service_main and the controlled-restart
// helper, both reached solely from the service binary's WinMain.  Reading it
// through this accessor lets the GUI image drop the service runtime (SCM
// status reporting, emergency restarts, hardware writes) instead of carrying
// code it can never run.  gpu_backend_snapshot.h, which the clock-transition
// harness compiles against a stand-in g_app, keeps reading the field.
static inline bool app_is_service_process() {
#if defined(_WIN32) && !defined(GREEN_CURVE_SERVICE_BINARY)
    return false;
#else
    return g_app.isServiceProcess;
#endif
}

// Ownership and provenance move together.  Every site that records "the editor
// owns this curve point" must also record whether its MHz is a typed absolute
// or a projection of the GPU offset; recording only the first is what let a
// GUI Apply carry stale absolutes under load (2026-09-17).  One setter, so a
// new call site cannot record half of it.
static inline void gui_set_curve_point_origin(int ci, bool ownedByEditor, bool fromGpuOffset) {
    if (ci < 0 || ci >= VF_NUM_POINTS) return;
    g_app.guiCurvePointExplicit[ci] = ownedByEditor;
    g_app.guiCurvePointFromGpuOffset[ci] = ownedByEditor && fromGpuOffset;
}

static inline void gui_clear_curve_point_origins() {
    memset(g_app.guiCurvePointExplicit, 0, sizeof(g_app.guiCurvePointExplicit));
    memset(g_app.guiCurvePointFromGpuOffset, 0, sizeof(g_app.guiCurvePointFromGpuOffset));
}

static inline void applied_set_curve_point_origin(int ci, unsigned int mhz, bool fromGpuOffset) {
    if (ci < 0 || ci >= VF_NUM_POINTS) return;
    g_app.appliedCurveMHz[ci] = mhz;
    g_app.appliedCurveFromGpuOffset[ci] = mhz != 0 && fromGpuOffset;
}

static inline void applied_clear_curve_point_origins() {
    memset(g_app.appliedCurveMHz, 0, sizeof(g_app.appliedCurveMHz));
    memset(g_app.appliedCurveFromGpuOffset, 0, sizeof(g_app.appliedCurveFromGpuOffset));
}

// Snapshot the live service/draft state the actionability policy decides from.
// `static inline` matters: app_shared.h is included by translation units that
// never define g_app (the fuzz harness, config_utils.cpp, app_shared.cpp), so
// anything with external linkage here would break their link.
static inline GuiServiceActionability gui_service_actionability_from_app() {
    GuiServiceActionability state = {};
    state.installed = g_app.backgroundServiceInstalled;
    state.available = g_app.backgroundServiceAvailable;
    state.toggleInFlight = g_app.backgroundServiceToggleInFlight;
    state.ready = gui_service_model_ready(&g_app.guiServiceModel);
    state.draftAttached = g_app.guiDraft.attached;
    state.draftDetached = g_app.guiDraft.detached;
    state.loaded = g_app.loaded;
    // Set the moment a mutation is queued and cleared when the queue drains
    // (gui_mutation_worker.cpp), so it covers the pending request as well as
    // the active one.
    state.hardwareWriteInFlight = g_app.applyInFlight;
    return state;
}

extern NvmlApi g_nvml_api;
extern HMODULE g_nvml;
extern bool g_debug_logging;
// Per-tick detail for the summarized steady-state lines.  Off by default; set
// by GREEN_CURVE_DEBUG=verbose (or 2) or [debug] verbose=1, and only ever true
// while g_debug_logging is.
extern bool g_debug_log_verbose;
// F-DOM-1: the unrecognized-GPU best-effort VF warning re-shows once per GUI
// session unless the user disables it persistently; set once the warning has
// been acknowledged in this process.
extern bool g_bestGuessWarningShownThisSession;
// F-CAP-1: the limited-control-surface warning (recognized family, incomplete
// probed control surface — the integrated-SoC case) shows once per GUI session
// unless the user disables it persistently.  Tracked separately from the
// unrecognized-family flag above so the two tiers never mask each other.
extern bool g_limitedControlWarningShownThisSession;
// F-REL-2e: set when a telemetry poll detects the service reset to defaults and
// clears a stale adopted GUI lock — requests the next poll to do the same full
// visual resync the Refresh button does (the poll otherwise skips it so it never
// wipes in-progress edits).
extern bool g_guiForceFullRefresh;

typedef int (*NvApiFunc)(void*, void*);

struct HeapBuffer {
    void* ptr;
    size_t bufSize;
    HeapBuffer(size_t size) : ptr(calloc(1, size)), bufSize(size) { (void)(ptr != nullptr || size == 0); }
    ~HeapBuffer() { free(ptr); }
    HeapBuffer(const HeapBuffer&) = delete;
    HeapBuffer& operator=(const HeapBuffer&) = delete;
    operator unsigned char*() const { return (unsigned char*)ptr; }
    operator bool() const { return ptr != nullptr; }
    size_t size() const { return bufSize; }
    bool write_at(size_t offset, const void* data, size_t len) const {
        if (!ptr || !data || offset > bufSize || len > bufSize - offset) return false;
        memcpy((unsigned char*)ptr + offset, data, len);
        return true;
    }
    bool read_at(size_t offset, void* data, size_t len) const {
        if (!ptr || !data || offset > bufSize || len > bufSize - offset) return false;
        memcpy(data, (unsigned char*)ptr + offset, len);
        return true;
    }
};

void trim_ascii(char* s);
bool streqi_ascii(const char* a, const char* b);
bool parse_int_strict(const char* s, int* out);
bool parse_cli_point_arg_w(const WCHAR* arg, int* pointIndexOut);
bool gpu_family_uses_best_guess_backend(GpuFamily family);
bool gpu_requires_limited_control_warning(GpuFamily family,
                                          const GpuCapabilityProbe* probe);
// Read-only per-domain control-surface probe; fills g_app.gpuCapability and
// never writes GPU state.  Defined in the Windows shard gpu_capability_probe.cpp
// (included after the NVML shard); declared here because its caller
// hardware_initialize() is compiled earlier in the same translation unit.
void gpu_probe_control_surface();
void set_message(char* dst, size_t dstSize, const char* fmt, ...)
    __attribute__((format(printf, 3, 4)));
bool parse_fan_value(const char* text, bool* isAuto, int* pct);
bool enter_config_storage_lock(HANDLE* acquiredMutex);
void leave_config_storage_lock(HANDLE acquiredMutex);
// One account's config lock, taken by the service for that account's files
// (config_storage_lock_win32.h).  Enter the ordinary lock after it, never
// before; leave in reverse order.
struct ConfigAccountLock {
    HANDLE mutex;
    HANDLE ns;
    HANDLE boundary;
};
// A config lock whose bounded wait expired: open, not owned.  Wait on `mutex`
// from the thread that will retry; a satisfied wait owns it, so release it
// (config_lock_waiter_release) before entering the lock again.
struct ConfigLockWaiter {
    ConfigAccountLock lock;
};
// `busyOut` (optional) is set only when the bound expired, and is empty after
// every other result.
bool enter_config_storage_lock_for_account(HANDLE accountToken, HANDLE cancelEvent,
    ConfigAccountLock* lock, char* err, size_t errSize, ConfigLockWaiter* busyOut = nullptr);
void leave_config_storage_lock_for_account(ConfigAccountLock* lock);
// The same for the ordinary lock: true, with a waiter, when this thread's last
// enter_config_storage_lock() failed because its bound expired.
bool config_storage_lock_busy_waiter(ConfigLockWaiter* busyOut);
void config_lock_waiter_release(ConfigLockWaiter* waiter);  // owned by a satisfied wait
void config_lock_waiter_close(ConfigLockWaiter* waiter);    // never owned; safe when empty
// Opens the process's config lock handles now (the service, before any thread
// impersonates a client).
bool config_storage_lock_prepare(char* err, size_t errSize);
void config_storage_lock_set_test_timeout_ms(int timeoutMs);
HANDLE config_storage_lock_open_account_peer_for_test();
void* config_storage_lock_machine_descriptor_for_test();  // PSECURITY_DESCRIPTOR, LocalFree
enum ConfigSectionPresence {
    CONFIG_SECTION_PRESENCE_LOCK_FAILED = -1,
    CONFIG_SECTION_PRESENCE_ABSENT = 0,
    CONFIG_SECTION_PRESENCE_PRESENT = 1,
};
ConfigSectionPresence config_section_presence(const char* path, const char* section);
bool config_section_has_keys(const char* path, const char* section);
int get_config_int(const char* path, const char* section, const char* key, int defaultVal);
bool set_config_int(const char* path, const char* section, const char* key, int value);
bool config_section_header_matches_ascii(const char* line, const char* section);

// Which containment root a service-side file write must stay inside.
//
// Two roots exist and they are NOT interchangeable.  A path that arrived from a
// client is confined to that caller's profile, because the service must never
// be talked into writing outside the account that asked.  A path the service
// chose for its own machine-scope state is confined to the protected
// %ProgramData%\Green Curve directory instead.
//
// The distinction is not cosmetic: the update-manifest cache is the second kind
// and was written through the first rule, so every cache write was refused with
// "Path is outside the caller's profile directory" from the day the cache
// shipped.  Nothing surfaced, because a cache that never stores behaves exactly
// like a machine that has not checked yet.  Confirmed live 2026-08-17.
enum GcServiceWriteScope {
    GC_SERVICE_WRITE_CALLER_PROFILE = 0,
    GC_SERVICE_WRITE_MACHINE_CONFIG = 1,
    GC_SERVICE_WRITE_MACHINE_DATA = 2,
};

bool get_config_string(const char* path, const char* section, const char* key,
                       const char* defaultVal, char* out, size_t outSize);
bool set_config_string(const char* path, const char* section, const char* key, const char* value);
bool load_configured_gpu_selection(const char* path,
    ConfiguredGpuSelection* selectionOut, char* err, size_t errSize,
    bool* lockFailedOut = nullptr);
bool load_configured_gpu_selection_from_section(const char* path,
    const char* section, ConfiguredGpuSelection* selectionOut,
    char* err, size_t errSize, bool* lockFailedOut = nullptr);
bool format_configured_gpu_selection_section(const char* section,
    const ConfiguredGpuSelection* selection, char* out, size_t outSize,
    char* err, size_t errSize);
void invalidate_tray_profile_cache();

// Locked read/build/commit/readback transaction used for the mutually-exclusive
// per-account logon profile keys.  Production supplies an atomic whole-file
// section committer; tests can inject a deterministic failing committer and
// verify that neither key is partially changed.
typedef bool (*ConfigProfilesSectionCommitFn)(const char* path,
    const char* profilesSectionText, void* context, char* err, size_t errSize);
bool update_logon_profile_selection_transaction(const char* path,
    int perUserSlot, int sharedSlot, ConfigProfilesSectionCommitFn commit,
    void* context, char* err, size_t errSize);
int logon_profile_selection_item_data(int perUserSlot, int sharedSlot);
int applied_user_slot_from_service_profile(ServiceProfileSource source,
    unsigned int slot);

// Machine-wide default logon profile (admin-configured, applies to all users).
bool resolve_machine_config_path(char* out, size_t outSize);
bool get_machine_logon_slot(int* slotOut);
bool set_machine_logon_slot(int slot, char* err, size_t errSize);
bool clear_machine_logon_slot(char* err, size_t errSize);
bool is_machine_profile_slot_saved(int slot);
bool copy_profile_slot_to_machine_config(const char* srcPath, int slot, char* err, size_t errSize);
bool clear_machine_profile_slot(int slot, char* err, size_t errSize);
bool load_machine_profile_gpu_selection(int slot,
    ConfiguredGpuSelection* selectionOut, char* err, size_t errSize);

// One coherent "share with all users" operation: publish slot data into the
// shared bank AND set it as the all-users default logon profile. unshare
// reverses both (clearing the default only when it points at this slot). Both
// require elevation. These back the GUI "Share with all users" checkbox.
bool share_profile_slot_for_all_users(const char* srcPath, int slot, char* err, size_t errSize);
bool unshare_profile_slot_for_all_users(int slot, char* err, size_t errSize);

// Shared-only policy: when enabled, the service only honors APPLY from a
// non-admin caller when it names a shared bank slot (the service applies its own
// copy). Stored in the protected shared bank; admin-only write. Read is open.
bool get_machine_restrict_policy(bool* enabledOut);
bool set_machine_restrict_policy(bool enable, char* err, size_t errSize);
// True if the current process's user is a member of the local Administrators
// group, even when running unelevated (UAC-filtered tokens carry it deny-only).
bool current_user_is_local_admin();

// What a session's logon auto-apply should resolve to.  Decoupled from the I/O
// so the policy decision is pure and unit-testable (see
// resolve_logon_profile_source).  All logon paths (client + service) share it.
enum LogonProfileSource {
    LOGON_PROFILE_SOURCE_NONE = 0,       // nothing to apply
    LOGON_PROFILE_SOURCE_SHARED_BANK,    // user-chosen logon_shared_slot (authoritative bank copy)
    LOGON_PROFILE_SOURCE_PER_USER,       // per-user logon_slot content
    LOGON_PROFILE_SOURCE_MACHINE_DEFAULT, // machine-wide default logon profile (authoritative bank copy)
    LOGON_PROFILE_SOURCE_PENDING          // explicit choice exists but its slot is not coherently readable
};

// Pure policy decision for logon auto-apply under restrict_non_admin_to_shared.
//   policyActive    : the shared-only machine policy is enabled.
//   isAdmin         : the target user is a machine administrator.
//   logonSharedSlot : per-user "apply admin shared bank slot N at my logon" (0 = unset).
//   bankSlotSaved   : logonSharedSlot names a currently-published bank slot.
//   logonUserSlot   : per-user logon_slot selection (0 = unset).
//   hasPerUserSlot  : a saved per-user logon_slot profile is available.
//   hasMachineDefault: a published machine-wide default logon profile is available.
// A user's explicit shared-bank choice always wins (it is authoritative and
// policy-safe).  A restricted (policy && !admin) user otherwise gets ONLY the
// machine-wide shared default — never their own per-user custom OC — which both
// fixes auto-apply for restricted users and closes the service-router bypass.
LogonProfileSource resolve_logon_profile_source(bool policyActive, bool isAdmin,
    int logonSharedSlot, bool bankSlotSaved, int logonUserSlot,
    bool hasPerUserSlot, bool hasMachineDefault);

// Automatic writes are deliberately narrower than explicit GUI/CLI applies.
// A configured logon profile is an opt-in. Driver/TDR recovery additionally
// needs a previously successful setting that survived this proving period;
// ordinary standby resume is allowed immediately for the active intended
// settings, but both paths honor a persistent safety lockout (unstable apply,
// TDR spam, or failed auto-reapply) until a later explicit successful apply.
static const unsigned long long AUTO_RESTORE_STABILITY_WINDOW_MS = 600000ULL;
bool should_auto_apply_logon_profile(bool configuredLogonProfile, bool autoRestoreLockedOut);
bool should_auto_restore_after_standby_resume(bool hasActiveDesiredSettings, bool autoRestoreLockedOut);
bool should_auto_restore_after_driver_event(bool hasSuccessfulApplyStamp,
    unsigned long long successfulApplyAgeMs, bool autoRestoreLockedOut);

// True if the SCM-registered service binary directory is located under a user
// profile, which means other users may be unable to launch the GUI binary.
bool service_install_dir_is_under_user_profile();

// True if the RUNNING process's own binary directory is located under a user
// profile.  Fires pre-install / in portable use (when there is no SCM service
// dir yet), covering the case where a restricted user cannot even execute the
// GUI binary because it lives inside another user's profile.
bool running_exe_dir_is_under_user_profile();

// Classify how well the RUNNING binary's own directory is protected against
// standard-account tampering with the LocalSystem service binary (see
// service_path_chain_policy.h).  Drives the GUI's install-folder warnings.
bool running_exe_dir_protection(GcPathProtectionReport* out);
void running_exe_dir_protection_invalidate();
// GcServiceLocationVerdict for the RUNNING binary's own directory: may the
// service be registered out of it at all, given that doing so rewrites the
// folder's permissions? Returns GC_SVC_LOCATION_OK when it may. Kept beside
// the protection query so the GUI never has to reach for Win32 path details.
int running_exe_dir_install_location_verdict();
// True when a Green Curve service is registered and runs from a DIFFERENT
// folder than this copy: installing from here moves the registration, and the
// confirmation says so.  False when nothing is registered or on any lookup
// failure (the message is informational; the helper re-derives everything).
bool running_exe_dir_differs_from_registered_service();

// Service startup: log the service binary directory's protection verdict and
// warn (without blocking) when it is less protected than Program Files.
void service_log_path_protection_at_startup();
// Service startup: log once when the installed build differs from the one
// that last started here, and record the current one.
void service_log_version_change_at_startup();

#endif
