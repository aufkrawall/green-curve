// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows client/service GPU selection agreement (gpu_selection_sync_policy.h),
// assertion codes 7090-7099. A selector choice used to be saved while the next
// snapshot put the service's GPU back on screen, and config-driven actions
// then acted on a GPU that was not shown.

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "gpu_adapter_identity.h"
#include "gpu_selection_policy.h"
#include "gpu_intent_owner_policy.h"

#include "app_shared.h"
#include "gpu_selection_sync_policy.h"
#include "hardware_capture_runtime.h"
#if defined(_WIN32)
#include "gui_mutation_queue_policy.h"
#include "gui_service_io_types.h"
#endif

namespace {

GpuAdapterInfo gpu(unsigned int index, unsigned int deviceId,
                   unsigned int bus) {
    GpuAdapterInfo adapter = {};
    adapter.valid = true;
    adapter.pciInfoValid = true;
    adapter.nvapiIndex = index;
    adapter.nvmlIndex = index;
    adapter.deviceId = deviceId;
    adapter.subSystemId = 0x89E71043u;
    adapter.pciRevisionId = 0xA1u;
    adapter.extDeviceId = deviceId >> 16;
    adapter.pciBus = bus;
    return adapter;
}

GpuSelectionAttemptKey key(gc_u64 instance, gc_u64 generation, bool intent,
                           unsigned int target) {
    GpuSelectionAttemptKey k = {};
    k.valid = true;
    k.serviceInstanceId = instance;
    k.gpuGeneration = generation;
    k.serviceHoldsIntent = intent;
    k.targetIndex = target;
    return k;
}

int accepted_tests() {
    const GpuAdapterInfo a = gpu(0, 0x2F0410DEu, 1);
    const GpuAdapterInfo twin = gpu(1, 0x2F0410DEu, 2);
    GpuAdapterInfo aMovedIndex = a;
    aMovedIndex.nvapiIndex = 1;
    // 7090: honoured only when the service shows the exact requested adapter.
    if (!gpu_selection_sync_accepted(&a, &a, 2)) return 7090;
    if (gpu_selection_sync_accepted(&a, &twin, 2)) return 7090;
    if (gpu_selection_sync_accepted(&a, &aMovedIndex, 2)) return 7090;
    if (gpu_selection_sync_accepted(&a, nullptr, 2)) return 7090;
    if (gpu_selection_sync_accepted(nullptr, &a, 2)) return 7090;
    return 0;
}

int selector_tests() {
    // 7091: choosing the shown, already saved GPU does nothing.
    if (gpu_selector_choice_verdict(0, 0, 2, true, false) !=
        GPU_SELECTOR_CHOICE_NO_CHANGE) return 7091;
    // 7092: choosing the shown GPU while the saved one differs (or is
    // unresolved) still asks, so the choice gets saved.
    if (gpu_selector_choice_verdict(0, 0, 2, false, false) !=
        GPU_SELECTOR_CHOICE_REQUEST) return 7092;
    if (gpu_selector_choice_verdict(0, 0, 2, false, true) !=
        GPU_SELECTOR_CHOICE_REQUEST) return 7092;
    // 7093: the defect. Another GPU is requested instead of saved blindly;
    // while the shown GPU holds the intent the choice is refused up front.
    if (gpu_selector_choice_verdict(1, 0, 2, true, false) !=
        GPU_SELECTOR_CHOICE_REQUEST) return 7093;
    if (gpu_selector_choice_verdict(1, 0, 2, true, true) !=
        GPU_SELECTOR_CHOICE_REFUSE_INTENT_HELD) return 7093;
    // 7094: an index outside the adapter list is invalid.
    if (gpu_selector_choice_verdict(2, 0, 2, true, false) !=
        GPU_SELECTOR_CHOICE_INVALID) return 7094;
    if (gpu_selector_choice_verdict(0, 0, MAX_GPU_ADAPTERS + 1, true, false) !=
        GPU_SELECTOR_CHOICE_INVALID) return 7094;
    return 0;
}

int reconcile_tests() {
    const GpuSelectionAttemptKey current = key(7, 3, true, 1);
    const GpuSelectionAttemptKey none = {};
    // 7095: nothing to reconcile on one adapter, an unresolved saved GPU, or
    // when saved and shown agree.
    if (gpu_selection_reconcile_decide(1, true, 0, 0, &current, &none) !=
        GPU_SELECTION_RECONCILE_NONE) return 7095;
    if (gpu_selection_reconcile_decide(2, false, 1, 0, &current, &none) !=
        GPU_SELECTION_RECONCILE_NONE) return 7095;
    if (gpu_selection_reconcile_decide(2, true, 1, 1, &current, &none) !=
        GPU_SELECTION_RECONCILE_NONE) return 7095;
    if (gpu_selection_reconcile_decide(2, true, 5, 0, &current, &none) !=
        GPU_SELECTION_RECONCILE_NONE) return 7095;
    // 7096: a saved GPU that is not shown is requested once...
    if (gpu_selection_reconcile_decide(2, true, 1, 0, &current, &none) !=
        GPU_SELECTION_RECONCILE_REQUEST) return 7096;
    // ...and held after a refusal of the same attempt, so syncs cannot loop.
    if (gpu_selection_reconcile_decide(2, true, 1, 0, &current, &current) !=
        GPU_SELECTION_RECONCILE_HELD) return 7096;
    // 7097: a changed service, GPU generation, intent or target retries.
    const GpuSelectionAttemptKey changed[] = {
        key(8, 3, true, 1), key(7, 4, true, 1), key(7, 3, false, 1),
        key(7, 3, true, 2)};
    for (const GpuSelectionAttemptKey& refused : changed) {
        if (gpu_selection_reconcile_decide(2, true, 1, 0, &current, &refused) !=
            GPU_SELECTION_RECONCILE_REQUEST) return 7097;
    }
    if (gpu_selection_attempt_key_equal(&none, &none)) return 7097;
    return 0;
}

int saved_matches_shown_tests() {
    // 7098: config-driven actions refuse a saved GPU that is not shown on a
    // multi-adapter system with authoritative state.
    if (gpu_selection_saved_matches_shown(true, 2, 1, 0)) return 7098;
    if (!gpu_selection_saved_matches_shown(true, 2, 1, 1)) return 7098;
    // 7099: single-GPU systems and non-authoritative state keep the old rule.
    if (!gpu_selection_saved_matches_shown(true, 1, 0, 0)) return 7099;
    if (!gpu_selection_saved_matches_shown(false, 2, 1, 0)) return 7099;
    // 7100: transient busy/update deferrals are distinguished from real
    // policy refusals so reconciliation does not latch them permanently.
    if (!gpu_selection_refusal_is_transient(GPU_SELECTION_BUSY_MESSAGE)) return 7100;
    if (!gpu_selection_refusal_is_transient(GPU_SELECTION_TRANSITION_MESSAGE)) return 7100;
    if (gpu_selection_refusal_is_transient("GPU 0 still holds Green Curve settings.")) return 7100;
    if (gpu_selection_refusal_is_transient(nullptr) ||
        gpu_selection_refusal_is_transient("")) return 7100;
    // 7101: GPU selector stays enabled when the service is reachable in
    // DEGRADED/DEVICE_MISSING so selecting a broken GPU never traps the user.
    if (!gpu_selector_combo_enabled(true, true, false, 2, false)) return 7101;
    if (!gpu_selector_combo_enabled(false, true, true, 2, false)) return 7101;
    if (!gpu_selector_combo_enabled(false, true, true, 1, true)) return 7101;
    if (gpu_selector_combo_enabled(false, false, true, 2, false)) return 7101;
    if (gpu_selector_combo_enabled(false, true, false, 2, false)) return 7101;
    if (gpu_selector_combo_enabled(true, true, false, 1, false)) return 7101;
    return 0;
}

#if defined(_WIN32)
AppData g_app{};
NvmlApi g_nvml_api{};
unsigned int nvmlAdapterCount;
nvmlPciInfo_t pciInfo[2]{};

void debug_log(const char*, ...) {}
const char* nvml_err_name(nvmlReturn_t) { return "scripted response"; }
void set_message(char* out, size_t size, const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(out, size, format, args);
    va_end(args);
}
#include "main_runtime_nvml_selection.h"
#include "main_service_route.cpp"

bool g_serviceControlStateValid = false;
ControlState g_serviceControlState{};
bool fixtureFileInitRetarget = false;
bool fixtureFileInitResult = true;
int fixtureFileWrites = 0;
int fixtureFileLocks = 0;

void lock_service_runtime() { ++fixtureFileLocks; }
void unlock_service_runtime() { --fixtureFileLocks; }
bool hardware_initialize(char*, size_t) {
    if (fixtureFileInitRetarget && g_app.adapterCount > 1) {
        EnterCriticalSection(&g_appLock);
        g_app.selectedGpuIndex = 1;
        g_app.selectedGpu = g_app.adapters[1];
        g_app.selectedGpuIdentityValid = true;
        LeaveCriticalSection(&g_appLock);
    }
    return fixtureFileInitResult;
}
bool read_live_curve_snapshot_settled(int, unsigned int, bool* ok) {
    if (ok) *ok = true;
    return true;
}
void refresh_global_state(char*, size_t) {}
struct ScopedServiceClientImpersonation {
    explicit ScopedServiceClientImpersonation(HANDLE) {}
    bool active() const { return true; }
};
bool service_validate_file_write_path(const char*, char*, size_t) { return true; }
bool write_log_snapshot(const char*, char*, size_t) { ++fixtureFileWrites; return true; }
bool write_json_snapshot(const char*, char*, size_t) { ++fixtureFileWrites; return true; }
bool write_probe_report(const char*, char*, size_t) { ++fixtureFileWrites; return true; }
bool service_verify_written_file_path(const char*, char*, size_t) { return true; }
void populate_service_snapshot(ServiceSnapshot* out) { if (out) *out = {}; }
#include "main_service_pipe_file_commands.cpp"

// Fixture stubs for production main_service_shared_slot_select.h (15654-15655):
// exercises restricted non-admin published-slot selection (idle A and active A),
// the real active-owner guard, and pre-supersession Apply binding validation.
static bool fixtureRestrictPolicy = true;
static bool fixturePolicyLockOk = true;
static bool fixtureHasActiveIntent = false;
static GpuAdapterInfo fixtureActiveOwnerGpu{};
static ConfiguredGpuSelection fixturePublishedSlotBinding{};
static int fixturePublishedSlotId = 0;
static int fixtureSupersedeCalls = 0;
static volatile LONG g_serviceRestartRequested = 0;
static volatile LONG g_serviceRestartPreparing = 0;

struct ServicePolicyConfigLockGuard {
    bool locked() const { return fixturePolicyLockOk; }
};
static bool get_machine_restrict_policy(bool* out) {
    if (out) *out = fixtureRestrictPolicy;
    return true;
}
static bool service_update_install_reserved() { return false; }
static bool nvml_crash_recovery_active() { return false; }
static void service_refresh_selected_gpu_notification_best_effort(const GpuAdapterInfo*, const char*) {}
static GpuAdapterInfo service_current_runtime_gpu() {
    return g_app.selectedGpu.valid ? g_app.selectedGpu
        : (g_app.selectedGpuIndex < g_app.adapterCount ? g_app.adapters[g_app.selectedGpuIndex] : GpuAdapterInfo{});
}
static bool service_load_published_shared_slot_binding(int sharedSlot,
    ConfiguredGpuSelection* out, char* err, size_t errSize, bool* present = nullptr) {
    if (out) memset(out, 0, sizeof(*out));
    if (present) *present = false;
    if (sharedSlot != fixturePublishedSlotId || !out) {
        set_message(err, errSize, "That shared profile is no longer available.");
        return false;
    }
    *out = fixturePublishedSlotBinding;
    if (present) *present = true;
    return true;
}
static bool service_resolve_configured_gpu_target(const ConfiguredGpuSelection* cfg,
    GpuAdapterInfo* out, char* err, size_t errSize, bool = false) {
    if (!cfg || !out) return false;
    unsigned int idx = cfg->legacyIndex;
    const ConfiguredGpuResolveResult r = resolve_configured_gpu_selection(
        cfg, g_app.adapters, g_app.adapterCount, &idx);
    if (r == CONFIGURED_GPU_RESOLVE_NOT_FOUND || r == CONFIGURED_GPU_RESOLVE_AMBIGUOUS ||
        idx >= g_app.adapterCount) {
        set_message(err, errSize, "Published GPU binding is missing or ambiguous.");
        return false;
    }
    *out = g_app.adapters[idx];
    return true;
}
static bool service_prepare_requested_gpu(const ServiceRequest* request,
    bool releasesIntent, char* err, size_t errSize) {
    if (!request || !request->targetGpu.valid ||
        request->targetGpu.nvapiIndex >= g_app.adapterCount) {
        set_message(err, errSize, "Requested GPU is invalid.");
        return false;
    }
    const GpuAdapterInfo live = g_app.adapters[request->targetGpu.nvapiIndex];
    const GpuAdapterInfo current = service_current_runtime_gpu();
    const bool change = g_app.selectedGpuIndex != live.nvapiIndex ||
        !gpu_adapter_has_same_pci_identity(&current, &live);
    const GpuIntentOwnerVerdict ownerVerdict = gpu_intent_owner_verdict(
        fixtureHasActiveIntent, &fixtureActiveOwnerGpu, &live,
        g_app.adapters, g_app.adapterCount, change, releasesIntent);
    if (!gpu_intent_owner_verdict_allows(ownerVerdict)) {
        set_message(err, errSize, "Active GPU holds Green Curve settings; Reset it before switching.");
        return false;
    }
    if (change) {
        EnterCriticalSection(&g_appLock);
        g_app.selectedGpuIndex = live.nvapiIndex;
        g_app.selectedNvmlIndex = live.nvmlIndex;
        g_app.selectedGpu = live;
        g_app.selectedGpuIdentityValid = true;
        LeaveCriticalSection(&g_appLock);
    }
    return true;
}
#include "main_service_shared_slot_select.h"

// Collaborators for production gui_gpu_selection_sync.cpp (15657-15658).
static int fixtureGuiFullSyncCalls = 0;
static int fixtureGuiFullSyncSharedSlot = 0;
static GpuAdapterInfo fixtureGuiFullSyncTarget{};
static int fixtureGuiLoadSharedCalls = 0;
static int fixtureGuiPopulateSelectorCalls = 0;
static int fixtureGuiPendingRefreshCalls = 0;
static int fixtureGuiEditorEnabledCalls = 0;
static bool fixtureGuiDirty = false;
static bool fixtureGuiBindMatches = true;
static DesiredSettings fixtureGuiLoadedDesired{};

static bool gui_gpu_identity_equal(const GpuAdapterInfo* a, const GpuAdapterInfo* b) {
    return a && b && a->valid && b->valid && a->deviceId == b->deviceId &&
        a->pciBus == b->pciBus && a->pciDevice == b->pciDevice;
}
static bool save_configured_gpu_selection_atomic(unsigned int, char*, size_t) { return true; }
static void populate_gpu_selector() { ++fixtureGuiPopulateSelectorCalls; }
static void gui_draft_bind_current_ready_state() {
    g_app.guiDraft.gpu = g_app.selectedGpu;
    g_app.guiDraft.attached = g_app.selectedGpu.valid &&
        gui_service_model_ready(&g_app.guiServiceModel);
    g_app.guiDraft.detached = false;
}
static void populate_edits() {}
static void gui_draft_capture_clean_projection() {}
static void populate_desired_into_gui(const DesiredSettings*) { g_app.loadedSharedSlot = 0; }
static void set_gui_state_dirty(bool dirty) { fixtureGuiDirty = dirty; }
static int fixtureFanChoices;
static void gui_fan_choice_made(const char*) { ++fixtureFanChoices; }
static void gui_draft_capture_desired(const DesiredSettings*) {}
static void gui_editor_base_attach(const DesiredSettings*, gc_u64, const char*) {}
static void populate_global_controls() {}
static void gui_pending_changes_refresh() { ++fixtureGuiPendingRefreshCalls; }
static void gui_set_editor_enabled(bool) { ++fixtureGuiEditorEnabledCalls; }
static void set_profile_status_text(const char*, ...) {}
static void invalidate_main_window() {}
static void gui_service_io_set_full_sync_target(const GpuAdapterInfo* target, int sharedSlot = 0) {
    fixtureGuiFullSyncTarget = target ? *target : GpuAdapterInfo{};
    fixtureGuiFullSyncSharedSlot = sharedSlot;
}
static void gui_mutation_advance_gpu_epoch(const char*, bool = true) {}
static void gui_service_begin_full_sync(const char*) { ++fixtureGuiFullSyncCalls; }
static int fixture_gc_message_box(HWND, const char*, const char*, UINT) { return IDOK; }
static bool validate_published_shared_slot_gpu_for_client(int slot, char* err, size_t errSize) {
    if (!fixtureGuiBindMatches || slot != fixturePublishedSlotId) {
        set_message(err, errSize, "Shared profile is bound to another GPU.");
        return false;
    }
    return true;
}
static bool resolve_machine_config_path(char* out, size_t size) {
    set_message(out, size, "C:\\ProgramData\\GreenCurve\\shared_profiles.ini");
    return true;
}
static bool load_profile_from_config(const char*, int slot, DesiredSettings* out,
    char* err, size_t errSize) {
    if (slot != fixturePublishedSlotId || !out) {
        set_message(err, errSize, "Shared profile missing.");
        return false;
    }
    ++fixtureGuiLoadSharedCalls;
    *out = fixtureGuiLoadedDesired;
    return true;
}
static void write_error_report_log_for_user_failure(const char*, const char*) {}
#define gc_message_box fixture_gc_message_box
#include "gui_gpu_selection_sync.cpp"
#undef gc_message_box

int windows_gui_selection_sync_cases() {
    constexpr unsigned int model = 0x2F0410DEu;
    auto resetGui = [&]() {
        g_app = {};
        g_app.adapterCount = 2;
        g_app.adapters[0] = gpu(0, model, 1);
        g_app.adapters[1] = gpu(1, model, 2);
        g_app.selectedGpuIndex = 0;
        g_app.selectedGpu = g_app.adapters[0];
        g_app.selectedGpuIdentityValid = true;
        g_app.serviceSnapshotAuthoritative = true;
        g_app.guiServiceModel.phase = GUI_SERVICE_READY;
        g_app.guiServiceModel.hasAcceptedEnvelope = true;
        g_guiSelectionChoicePending = false;
        g_guiSharedSlotSelectPending = false;
        g_guiSharedSlotSelectSlot = 0;
        g_guiSelectionReconcilePending = false;
        g_guiSelectionLastRefused = {};
        fixtureGuiFullSyncCalls = fixtureGuiLoadSharedCalls = 0;
        fixtureGuiPopulateSelectorCalls = fixtureGuiPendingRefreshCalls = fixtureGuiEditorEnabledCalls = 0;
        fixtureGuiDirty = false;
        fixtureGuiBindMatches = true;
        fixturePublishedSlotId = 2;
        fixtureGuiLoadedDesired = {};
        fixtureGuiLoadedDesired.hasPowerLimit = 1;
        fixtureGuiLoadedDesired.powerLimitPct = 85;
    };

    // 15657a: terminal non-READY completion with requestedTarget.valid == false
    // and requestedSharedSlot > 0 while reconcile pending must NOT deref null.
    resetGui();
    g_app.guiServiceModel.phase = GUI_SERVICE_DEGRADED;
    g_guiSelectionReconcilePending = true;
    GuiServiceIoCompletion comp{};
    comp.kind = GUI_SERVICE_IO_FULL_SYNC;
    comp.requestedSharedSlot = 2;
    gui_gpu_selection_after_read(&comp, true);
    if (!g_guiSelectionReconcilePending) return 15657;

    // 15657b: manual gui_gpu_selection_choose() works even when an unmodified
    // shared slot is loaded, and clears stale g_guiSharedSlotSelectPending so
    // the choice completion is never wedged.
    resetGui();
    g_app.loadedSharedSlot = 2;
    g_app.guiHasUserModifiedValues = false;
    g_guiSharedSlotSelectPending = true;
    g_guiSharedSlotSelectSlot = 2;
    gui_gpu_selection_choose(1);
    if (!g_guiSelectionChoicePending || g_guiSharedSlotSelectPending ||
        g_guiSharedSlotSelectSlot != 0 || fixtureGuiFullSyncCalls != 1) return 15657;
    g_app.selectedGpuIndex = 1;
    g_app.selectedGpu = g_app.adapters[1];
    comp = {};
    comp.kind = GUI_SERVICE_IO_FULL_SYNC;
    comp.requestedTarget = g_app.adapters[1];
    gui_gpu_selection_after_read(&comp, true);
    if (g_guiSelectionChoicePending) return 15657;

    // 15658: switching from a dirty draft on A to shared slot 2 (bound to B)
    // re-binds guiDraft cleanly (attached=1, detached=0), reloads the profile
    // fresh against B without depending on literal "snapshot ready" text, and
    // refreshes pending/editor state.
    resetGui();
    gui_gpu_selection_request_shared_slot(2, &g_app.adapters[1]);
    if (!g_guiSharedSlotSelectPending || g_guiSharedSlotSelectSlot != 2 ||
        !gui_gpu_selection_switch_expected() ||
        fixtureGuiLoadSharedCalls != 0) return 15658;
    // Simulate gui_apply_ready_envelope() detaching the old dirty draft on A->B.
    g_app.selectedGpuIndex = 1;
    g_app.selectedGpu = g_app.adapters[1];
    g_app.guiDraft.attached = false;
    g_app.guiDraft.detached = true;
    g_app.guiDraft.gpu = g_app.adapters[0];
    comp = {};
    comp.kind = GUI_SERVICE_IO_FULL_SYNC;
    comp.requestedTarget = g_app.adapters[1];
    comp.requestedSharedSlot = 2;
    comp.response.status = SERVICE_STATUS_OK;
    set_message(comp.response.message, sizeof(comp.response.message), "custom ok");
    gui_gpu_selection_after_read(&comp, true);
    if (g_guiSharedSlotSelectPending || gui_gpu_selection_switch_expected() ||
        fixtureGuiLoadSharedCalls != 1 ||
        g_app.loadedSharedSlot != 2 || !fixtureGuiDirty ||
        !g_app.guiDraft.attached || g_app.guiDraft.detached ||
        g_app.guiDraft.gpu.pciBus != 2 ||
        fixtureGuiPendingRefreshCalls == 0 || fixtureGuiEditorEnabledCalls == 0)
        return 15658;
    // Loading a profile answers an open fan question only if it has a fan setting.
    if (fixtureFanChoices != 0) return 15659;
    fixtureGuiLoadedDesired.hasFan = 1;
    gui_apply_loaded_shared_slot_to_editor(2, &fixtureGuiLoadedDesired);
    if (fixtureFanChoices != 1) return 15659;
    return 0;
}

static int restricted_shared_slot_flow_cases() {
    constexpr unsigned int model = 0x2F0410DEu;
    g_app = {};
    g_app.adapterCount = 2;
    g_app.adapters[0] = gpu(0, model, 1);  // A
    g_app.adapters[1] = gpu(1, model, 2);  // B
    g_app.selectedGpuIndex = 0;
    g_app.selectedGpu = g_app.adapters[0];
    g_app.selectedGpuIdentityValid = true;
    fixtureRestrictPolicy = true;
    fixturePolicyLockOk = true;
    fixtureHasActiveIntent = false;
    fixtureActiveOwnerGpu = {};
    fixtureSupersedeCalls = 0;
    fixturePublishedSlotId = 2;
    fixturePublishedSlotBinding = {};
    fixturePublishedSlotBinding.legacyIndex = 1;
    fixturePublishedSlotBinding.stableIdentityPresent = true;
    fixturePublishedSlotBinding.identity = g_app.adapters[1];
    fixturePublishedSlotBinding.locationRole = GPU_LOCATION_ROLE_REQUIRED;

    auto simulate_apply_binding_then_supersede = [&](ServiceRequest* applyReq,
            gc_u32* statusOut, char* msg, size_t msgSize) -> bool {
        if (!service_check_published_gpu_binding_before_apply_locked(
                applyReq, &fixturePublishedSlotBinding, statusOut, msg, msgSize))
            return false;
        ++fixtureSupersedeCalls;
        return service_prepare_requested_gpu(applyReq, false, msg, msgSize);
    };

    // 15654: Idle A, restricted non-admin user loads admin shared slot 2 (bound to B):
    // 1) Apply built while A is shown fails BEFORE superseding automatic work.
    ServiceRequest applyA{};
    applyA.command = SERVICE_CMD_APPLY;
    service_request_set_shared_slot_select(&applyA, 2, &g_app.adapters[0]);
    gc_u32 status = SERVICE_STATUS_OK;
    char msg[256] = {};
    if (simulate_apply_binding_then_supersede(&applyA, &status, msg, sizeof(msg)) ||
        status != SERVICE_STATUS_STALE_STATE || fixtureSupersedeCalls != 0) return 15654;
    // 2) Plain non-admin GET_SNAPSHOT for B (without shared slot) is still refused.
    ServiceRequest plainSnap{};
    plainSnap.command = SERVICE_CMD_GET_SNAPSHOT;
    plainSnap.targetGpu = g_app.adapters[1];
    msg[0] = 0;
    if (service_snapshot_select_requested_gpu(&plainSnap, false, msg, sizeof(msg)) ||
        g_app.selectedGpuIndex != 0) return 15654;
    // 3) Shared-slot GET_SNAPSHOT naming wrong target A is refused.
    ServiceRequest badSnap{};
    badSnap.command = SERVICE_CMD_GET_SNAPSHOT;
    service_request_set_shared_slot_select(&badSnap, 2, &g_app.adapters[0]);
    msg[0] = 0;
    if (service_snapshot_select_requested_gpu(&badSnap, false, msg, sizeof(msg)) ||
        g_app.selectedGpuIndex != 0) return 15654;
    // 4) Authorized shared-slot GET_SNAPSHOT for slot 2 switches idle A -> B!
    ServiceRequest authSnap{};
    authSnap.command = SERVICE_CMD_GET_SNAPSHOT;
    service_request_set_shared_slot_select(&authSnap, 2, nullptr);
    msg[0] = 0;
    if (!service_snapshot_select_requested_gpu(&authSnap, false, msg, sizeof(msg)) ||
        g_app.selectedGpuIndex != 1) return 15654;
    // 5) Apply built from B's fresh snapshot matches binding and succeeds.
    ServiceRequest applyB{};
    applyB.command = SERVICE_CMD_APPLY;
    service_request_set_shared_slot_select(&applyB, 2, &g_app.adapters[1]);
    status = SERVICE_STATUS_ERROR;
    msg[0] = 0;
    if (!simulate_apply_binding_then_supersede(&applyB, &status, msg, sizeof(msg)) ||
        fixtureSupersedeCalls != 1 || g_app.selectedGpuIndex != 1) return 15654;

    // 15655: Active A (A holds active settings), restricted non-admin user tries
    // shared slot 2 (bound to B):
    // 1) Shared-slot GET_SNAPSHOT is refused by the active-owner guard; A stays shown.
    g_app.selectedGpuIndex = 0;
    g_app.selectedGpu = g_app.adapters[0];
    fixtureHasActiveIntent = true;
    fixtureActiveOwnerGpu = g_app.adapters[0];
    fixtureSupersedeCalls = 0;
    msg[0] = 0;
    if (service_snapshot_select_requested_gpu(&authSnap, false, msg, sizeof(msg)) ||
        g_app.selectedGpuIndex != 0) return 15655;
    // 2) Apply while A is shown still fails BEFORE supersession (supersedeCalls == 0).
    status = SERVICE_STATUS_OK;
    msg[0] = 0;
    if (simulate_apply_binding_then_supersede(&applyA, &status, msg, sizeof(msg)) ||
        status != SERVICE_STATUS_STALE_STATE || fixtureSupersedeCalls != 0 ||
        g_app.selectedGpuIndex != 0) return 15655;
    return 0;
}

int windows_route_cases() {
    constexpr unsigned int model = 0x2F0410DEu;
    g_app = {};
    g_app.adapterCount = 2;
    g_app.adapters[0] = gpu(0, model, 1);
    g_app.adapters[1] = gpu(1, model, 2);
    g_app.selectedGpuIndex = 0;
    g_app.selectedGpu = g_app.adapters[0];
    g_app.selectedGpuIdentityValid = true;
    ServiceRequest req{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_TELEMETRY;
    req.targetGpu = g_app.adapters[1];
    ServiceResponse resp{};
    if (service_route_admits(&req, &resp) || resp.status != SERVICE_STATUS_STALE_STATE ||
        strcmp(resp.message, SERVICE_GPU_ROUTE_NOT_SERVED_MESSAGE)) return 15647;
    req.targetGpu = g_app.adapters[0];
    resp = {};
    if (!service_route_admits(&req, &resp)) return 15647;
    // Unresolved selection refuses routed commands.
    g_app.selectedGpuIdentityValid = false;
    resp = {};
    if (service_route_admits(&req, &resp) || resp.status != SERVICE_STATUS_STALE_STATE) return 15648;
    g_app.selectedGpuIdentityValid = true;
    // Published-answer guard refuses a routed OK answer whose selected adapter
    // moved before publication, while leaving file-write commands alone.
    resp = {};
    resp.status = SERVICE_STATUS_OK;
    resp.state.validSections = SERVICE_STATE_SECTION_ADAPTER_IDENTITY;
    resp.snapshot.adapterCount = 2;
    resp.snapshot.adapters[0] = g_app.adapters[0];
    resp.snapshot.adapters[1] = g_app.adapters[1];
    resp.snapshot.selectedAdapterIndex = 1;
    service_route_check_published(&req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE) return 15649;
    req.command = SERVICE_CMD_WRITE_LOG_SNAPSHOT;
    resp.status = SERVICE_STATUS_OK;
    service_route_check_published(&req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 15649;
    // 15650: file-command handler rechecks route after hardware_initialize();
    // a retarget during init must refuse before writing the log snapshot.
    fixtureFileInitRetarget = true;
    fixtureFileInitResult = true;
    fixtureFileWrites = fixtureFileLocks = 0;
    req.command = SERVICE_CMD_WRITE_LOG_SNAPSHOT;
    req.targetGpu = g_app.adapters[0];
    StringCchCopyA(req.path, ARRAY_COUNT(req.path), "C:\\temp\\snap.log");
    resp = {};
    service_handle_file_write_command(req, resp, nullptr, 1);
    if (resp.status != SERVICE_STATUS_STALE_STATE ||
        strcmp(resp.message, SERVICE_GPU_ROUTE_NOT_SERVED_MESSAGE) ||
        fixtureFileWrites != 0 || fixtureFileLocks != 0) return 15650;
    // 15651: probe report continues past a failed hardware_initialize(), so
    // the second route check must still stop the write after an init retarget,
    // while an unchanged target succeeds and writes once.
    g_app.selectedGpuIndex = 0;
    g_app.selectedGpu = g_app.adapters[0];
    fixtureFileInitRetarget = true;
    fixtureFileInitResult = false;
    fixtureFileWrites = 0;
    req.command = SERVICE_CMD_WRITE_PROBE_REPORT;
    resp = {};
    service_handle_file_write_command(req, resp, nullptr, 1);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixtureFileWrites != 0 ||
        fixtureFileLocks != 0) return 15651;
    g_app.selectedGpuIndex = 0;
    g_app.selectedGpu = g_app.adapters[0];
    fixtureFileInitRetarget = false;
    fixtureFileInitResult = true;
    fixtureFileWrites = 0;
    req.command = SERVICE_CMD_WRITE_JSON_SNAPSHOT;
    resp = {};
    service_handle_file_write_command(req, resp, nullptr, 1);
    if (resp.status != SERVICE_STATUS_OK || fixtureFileWrites != 1 ||
        fixtureFileLocks != 0) return 15651;
    return restricted_shared_slot_flow_cases();
}

int nvml_binding_cases() {
    constexpr unsigned int model = 0x2F0410DEu;
    g_app = {};
    g_app.adapterCount = 2;
    g_app.selectedGpu = gpu(0, model, 0);
    g_app.adapters[0] = g_app.selectedGpu;
    g_app.adapters[1] = gpu(1, model, 2);
    nvmlAdapterCount = 2;
    pciInfo[0].pciDeviceId = pciInfo[1].pciDeviceId = model;
    pciInfo[0].bus = 1;
    pciInfo[1].bus = 2;
    g_nvml_api.getCount = [](unsigned int* count) -> nvmlReturn_t {
        *count = nvmlAdapterCount;
        return NVML_SUCCESS;
    };
    g_nvml_api.getHandleByIndex = [](unsigned int index, nvmlDevice_t* device) -> nvmlReturn_t {
        *device = reinterpret_cast<nvmlDevice_t>(&pciInfo[index]);
        return NVML_SUCCESS;
    };
    g_nvml_api.getPciInfo = [](nvmlDevice_t device, nvmlPciInfo_t* pci) -> nvmlReturn_t {
        *pci = *reinterpret_cast<const nvmlPciInfo_t*>(device);
        return NVML_SUCCESS;
    };
    char detail[192]{};
    if (nvml_select_device_for_selected_gpu(detail, sizeof(detail)) ||
        g_app.nvmlDevice || g_app.selectedGpu.pciBus || g_app.adapters[0].pciBus) return 7102;
    nvmlAdapterCount = 1;
    if (nvml_select_device_for_selected_gpu(detail, sizeof(detail)) || g_app.nvmlDevice) return 7106;
    pciInfo[0].pciDeviceId = 0x278210DEu;
    if (nvml_select_device_for_selected_gpu(detail, sizeof(detail)) || g_app.nvmlDevice) return 7103;
    // A valid location makes identical model IDs distinguishable.
    nvmlAdapterCount = 2;
    pciInfo[0].pciDeviceId = model;
    g_app.selectedGpu = g_app.adapters[1];
    g_app.selectedGpuIndex = 1;
    if (!nvml_select_device_for_selected_gpu(detail, sizeof(detail)) ||
        g_app.selectedNvmlIndex != 1 || g_app.selectedGpuOrdinalFallback) return 7104;
    // Keep the compatibility path for a single device with no PCI query.
    g_nvml_api.getPciInfo = nullptr;
    g_app.adapterCount = nvmlAdapterCount = 1;
    g_app.selectedGpu = g_app.adapters[0];
    g_app.selectedGpuIndex = 0;
    if (!nvml_select_device_for_selected_gpu(detail, sizeof(detail)) ||
        g_app.selectedNvmlIndex != 0 || g_app.selectedGpuOrdinalFallback) return 7105;

    // 15734-15736: nvml_refresh_adapter_uuids() end-to-end with scripted
    // getUuid: matches by PCI identity in reverse NVML order, rejects a
    // different PCI domain/function, and fails closed on an unidentified device.
    static const char* uuids[2] = {};
    g_app = {};
    g_app.adapterCount = 2;
    g_app.adapters[0] = gpu(0, model, 1);
    g_app.adapters[1] = gpu(1, model, 2);
    g_app.selectedGpu = g_app.adapters[0];
    g_app.selectedGpuIndex = 0;
    nvmlAdapterCount = 2;
    pciInfo[0] = {};
    pciInfo[1] = {};
    pciInfo[0].pciDeviceId = pciInfo[1].pciDeviceId = model;
    pciInfo[0].bus = 2;
    pciInfo[1].bus = 1;
    snprintf(pciInfo[0].busId, sizeof(pciInfo[0].busId), "0000:02:00.0");
    snprintf(pciInfo[1].busId, sizeof(pciInfo[1].busId), "0000:01:00.0");
    uuids[0] = "GPU-bbbbbbbb-1111-2222-3333-444444444444";
    uuids[1] = "GPU-aaaaaaaa-1111-2222-3333-444444444444";
    g_nvml_api.getPciInfo = [](nvmlDevice_t device, nvmlPciInfo_t* pci) -> nvmlReturn_t {
        *pci = *reinterpret_cast<const nvmlPciInfo_t*>(device);
        return NVML_SUCCESS;
    };
    g_nvml_api.getUuid = [](nvmlDevice_t device, char* out, unsigned int length) -> nvmlReturn_t {
        const size_t idx = (size_t)(reinterpret_cast<const nvmlPciInfo_t*>(device) - pciInfo);
        if (idx >= 2 || !uuids[idx]) return NVML_ERROR_UNKNOWN;
        snprintf(out, length, "%s", uuids[idx]);
        return NVML_SUCCESS;
    };
    nvml_refresh_adapter_uuids();
    if (g_app.adapterNvmlUuid[0][0] != 0xaa || g_app.adapterNvmlUuid[1][0] != 0xbb ||
        !nvml_adapter_uuid_identity_equal(g_app.adapterNvmlUuidIdentity[0], g_app.adapters[0]) ||
        !nvml_adapter_uuid_identity_equal(g_app.adapterNvmlUuidIdentity[1], g_app.adapters[1]))
        return 15734;
    // Different PCI function or domain refuses the match.
    snprintf(pciInfo[1].busId, sizeof(pciInfo[1].busId), "0000:01:00.1");
    nvml_refresh_adapter_uuids();
    if (g_app.adapterNvmlUuid[0][0] != 0 || g_app.adapterNvmlUuid[1][0] != 0xbb) return 15735;
    snprintf(pciInfo[1].busId, sizeof(pciInfo[1].busId), "0000:01:00.0");
    // Any unidentified NVML device fails closed and clears all cached UUIDs.
    pciInfo[0].pciDeviceId = 0;
    nvml_refresh_adapter_uuids();
    if (g_app.adapterNvmlUuid[0][0] != 0 || g_app.adapterNvmlUuid[1][0] != 0) return 15736;
    g_nvml_api.getUuid = nullptr;
    if (int r = windows_route_cases()) return r;
    return windows_gui_selection_sync_cases();
}

// PCI-identity selection, UUID refresh and routing synchronize adapter fields
// under g_appLock, which the harness, unlike the app, does not initialize.
int nvml_binding_tests() {
    InitializeCriticalSection(&g_appLock);
    const int result = nvml_binding_cases();
    DeleteCriticalSection(&g_appLock);
    return result;
}
#endif

}  // namespace

int run_gpu_selection_sync_tests() {
    {
        const AppData fresh{};
        if (fresh.lockedVi != -1 || fresh.lockedCi != -1 ||
            fresh.appliedLockVi != -1 || fresh.appliedLockCi != -1 ||
            fresh.observedLockCi != -1 || !fresh.guiLockTracksAnchor)
            return 7107;
    }
#if defined(_WIN32)
    if (int r = nvml_binding_tests()) return r;
#endif
    if (int r = accepted_tests()) return r;
    if (int r = selector_tests()) return r;
    if (int r = reconcile_tests()) return r;
    if (int r = saved_matches_shown_tests()) return r;
    // 15656: Reset targets the authoritative shown service GPU for restricted
    // non-admin callers and active shared-profile owners, while keeping
    // personal [gpu] validation for ordinary personal sessions.
    if (!gpu_reset_uses_shown_shared_owner(true, false, false, SERVICE_PROFILE_SOURCE_NONE) ||
        gpu_reset_uses_shown_shared_owner(true, true, false, SERVICE_PROFILE_SOURCE_NONE) ||
        gpu_reset_uses_shown_shared_owner(false, false, false, SERVICE_PROFILE_SOURCE_NONE) ||
        gpu_reset_uses_shown_shared_owner(false, true, true, SERVICE_PROFILE_SOURCE_USER_SLOT) ||
        !gpu_reset_uses_shown_shared_owner(false, true, true, SERVICE_PROFILE_SOURCE_SHARED_SLOT))
        return 15656;
    return 0;
}
