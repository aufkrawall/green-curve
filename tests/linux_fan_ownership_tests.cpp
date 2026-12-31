// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Production ownership orchestration with in-memory records and driver calls.
#include "app_shared.h"
#include "fan_curve.h"
#include "fan_runtime_policy.h"
#include "linux_backend.h"
#include "linux_daemon_state.h"
#include "linux_gpu_controller.h"
#include <cstdio>
#include <cstring>

#define linux_fan_ownership_marker_load fixture_marker_load
#define linux_fan_ownership_marker_store fixture_marker_store
#define linux_daemon_guard_store fixture_guard_store
#define linux_backend_select_target fixture_select_target
#define linux_backend_set_fan_auto fixture_fan_auto
#define linux_backend_set_curve_fan_percent fixture_fan_percent
#define linux_backend_emergency_fan_handback fixture_emergency_handback
namespace linux_fan_ownership_fixture {
// The daemon's per-GPU state, passed explicitly like the daemon does.
static LinuxGpuController fixture;
static bool removed, removeFails, removeUnlinksOnFail, loadFails, storeFails, storeWritesDiskOnFail, autoFails, lockedOut, markerPresent;
static int writtenAdapter, stores, writes, autoWrites, emergencyPercent;
static unsigned int emergencyMidJumpTo, emergencyMarkerFansAtWrite;
static LinuxFanOwnershipMarker saved;
static void dlog(const char*, ...) {}
static void gc_strlcpy(char* out, size_t size, const char* text) {
    if (out && size) std::snprintf(out, size, "%s", text);
}
static bool linux_read_boot_id(char* out, size_t size) {
    gc_strlcpy(out, size, "fixture-boot"); return true;
}
static int linux_fan_ownership_marker_load(const char*, LinuxFanOwnershipMarker* out, char*, size_t) {
    if (loadFails) return -1;
    if (!markerPresent) return 0;
    *out = saved; return 1;
}
static bool linux_fan_ownership_marker_store(const char*, const LinuxFanOwnershipMarker* value, char* err, size_t errSize) {
    ++stores;
    if (storeFails) {
        if (storeWritesDiskOnFail) { saved = *value; markerPresent = true; }
        gc_strlcpy(err, errSize, "injected marker store failure");
        return false;
    }
    saved = *value;
    markerPresent = true;
    return true;
}
static bool linux_daemon_state_remove(const char*, char* err, size_t errSize) {
    if (removeFails) {
        if (removeUnlinksOnFail) markerPresent = false;
        gc_strlcpy(err, errSize, "injected remove failure");
        return false;
    }
    removed = true; markerPresent = false; return true;
}
static bool linux_daemon_guard_store(const char*, const LinuxAutoRestoreGuard*, char*, size_t) {
    lockedOut = true; return true;
}
static bool linux_backend_select_target(LinuxGpuState* gpu, const GpuAdapterInfo* target,
    char*, size_t, GpuLocationRole role, const LinuxGpuUuid* uuid) {
    auto selected = linux_gpu_restore_selection(target, role, gpu->adapters,
        gpu->adapterCount, uuid, gpu->adapterUuids, nullptr);
    if (!selected.writeResolved) return false;
    gpu->selectedAdapterIndex = (unsigned int)selected.index;
    gpu->selectedGpu = gpu->adapters[selected.index];
    gpu->writeIdentityResolved = true;
    return true;
}
#include "fan_emergency_handback_policy.h"
static bool linux_backend_set_fan_auto(LinuxGpuState* gpu) {
    ++writes;
    ++autoWrites;
    writtenAdapter = (int)gpu->selectedAdapterIndex;
    return !autoFails;
}
static bool linux_backend_set_curve_fan_percent(LinuxGpuState* gpu, unsigned int percent) {
    unsigned int liveFans = emergencyMidJumpTo;
    if (!liveFans && gpu->nvml.getNumFans) gpu->nvml.getNumFans(gpu->nvmlDevice, &liveFans);
    if (liveFans > 0 && gpu->onEmergencyFanCount)
        gpu->onEmergencyFanCount(liveFans, gpu->onEmergencyFanCountOpaque);
    emergencyMarkerFansAtWrite = saved.ownedFanCount;
    ++writes;
    emergencyPercent = (int)percent;
    writtenAdapter = (int)gpu->selectedAdapterIndex;
    return true;
}
static bool linux_backend_emergency_fan_handback(LinuxGpuState* gpu, FanEmergencyHandbackReport* out) {
    const bool autoOk = linux_backend_set_fan_auto(gpu);
    FanEmergencyHandbackReport rep = {};
    if (autoOk) {
        rep.outcome = FAN_HANDBACK_OUTCOME_VERIFIED_AUTO;
    } else {
        const bool emgOk = linux_backend_set_curve_fan_percent(gpu, (unsigned int)FAN_RUNTIME_EMERGENCY_PERCENT);
        rep.outcome = emgOk ? FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING : FAN_HANDBACK_OUTCOME_FAILED;
    }
    if (out) *out = rep;
    return autoOk;
}
#define GC_DAEMON_FAN_MARKER_FILE "fixture-marker"
#define GC_DAEMON_GUARD_FILE "fixture-guard"
#include "linux_fan_ownership.h"
#undef GC_DAEMON_FAN_MARKER_FILE
#undef GC_DAEMON_GUARD_FILE
#undef linux_fan_ownership_marker_load
#undef linux_fan_ownership_marker_store
#undef linux_daemon_guard_store
#undef linux_backend_select_target
#undef linux_backend_set_fan_auto
#undef linux_backend_set_curve_fan_percent
#undef linux_backend_emergency_fan_handback

static void initialize(unsigned int count = 2) {
    fixture.gpu = {};
    fixture.gpu.adapterCount = fixture.gpu.adapterReportedCount = count;
    for (unsigned int i = 0; i < count; ++i) {
        auto& gpu = fixture.gpu.adapters[i];
        gpu.valid = gpu.pciInfoValid = true;
        gpu.deviceId = 0x1234;
        gpu.pciBus = i + 1;
        // Every card's UUID reads back (none is a marker's UUID below).
        char text[48] = {};
        std::snprintf(text, sizeof(text), "GPU-0000000f-0000-0000-0000-%012u", i + 1);
        fixture.gpu.adapterUuids[i] = linux_gpu_uuid_parse(text);
    }
    fixture.gpu.selectedGpu = fixture.gpu.adapters[0];
    fixture.gpu.writeIdentityResolved = count == 1;
    fixture.gpuReady = true;
    fixture.autoRestoreGuard = {};
    fixture.fanOwnershipMarkerCommitted = false;
    fixture.fanOwnershipHandbackPending = false;
    fixture.fanOwnershipHandbackDeferred = false;
    fixture.fanOwnershipRecord = {};
    fixture.hasActiveDesired = false;
    fixture.activeTarget = {};
    fixture.activeTargetUuid = {};
    removed = removeFails = removeUnlinksOnFail = loadFails = storeFails = storeWritesDiskOnFail = autoFails = lockedOut = fixture.stateUncertain = false;
    fixture.fanOwnershipMarkerDirty = false;
    markerPresent = true;
    stores = writes = autoWrites = emergencyPercent = 0;
    emergencyMidJumpTo = emergencyMarkerFansAtWrite = 0u;
    writtenAdapter = -1;
    linux_fan_ownership_marker_initialize(&saved, "fixture-boot",
        &fixture.gpu.adapters[count - 1]);
}
static int run() {
    LinuxAutoRestoreGuard gate = {};
    if (!linux_auto_restore_may_write_after_prepare(
            &gate, false, false, true)) return 7632;
    gate.lockedOut = 1;
    gate.lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE;
    if (linux_auto_restore_may_write_after_prepare(
            &gate, false, false, true) ||
        linux_auto_restore_may_write_after_prepare(
            &gate, false, true, true))
        return 7633;
    gate = {};
    if (linux_auto_restore_may_write_after_prepare(
            &gate, true, false, true) ||
        linux_auto_restore_may_write_after_prepare(
            &gate, false, true, true) ||
        linux_auto_restore_may_write_after_prepare(
            &gate, false, false, false)) return 7633;

    initialize();
    daemon_fan_ownership_handback_at_start(fixture);
    if (writtenAdapter != 1 || writes != 1 || !removed || !fixture.gpu.writeIdentityResolved) return 7530;
    initialize();
    saved.targetGpu.deviceId++;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || stores || !lockedOut) return 7531;
    initialize();
    saved.targetGpu.pciBus = 9;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || !lockedOut) return 7532;
    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000002");
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || !lockedOut) return 7533;
    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[0] = saved.targetUuid;
    fixture.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000002");
    daemon_fan_ownership_handback_at_start(fixture);
    if (writtenAdapter != 0 || !removed) return 7534;
    // 15985: handing the fan back is not blocked by another card's unread
    // UUID: the served card reading the marker's UUID, unique among the cards
    // read, proves it.
    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[0] = saved.targetUuid;
    fixture.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.gpu.writeIdentityResolved = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writtenAdapter != 0 || !removed) return 15985;
    initialize();
    storeFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed) return 7535;
    initialize();
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes != 2 || writtenAdapter != 1 || removed || !lockedOut || saved.handbackAttempts) return 7536;
    initialize();
    std::memset(&saved.targetGpu, 0, sizeof(saved.targetGpu));
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || !lockedOut) return 7537;
    initialize(1);
    std::memset(&saved.targetGpu, 0, sizeof(saved.targetGpu));
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes != 1 || writtenAdapter != 0 || !removed || !saved.targetGpu.valid) return 7538;
    initialize();
    DesiredSettings desired = {};
    desired.hasFan = true;
    desired.fanMode = FAN_MODE_CURVE;
    char error[128] = {};
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7539;
    fixture.gpu.writeIdentityResolved = true;
    // 15975: with several GPUs a manual fan is taken only while the card's own
    // UUID reads back (the worker could not keep tracking it otherwise).
    const LinuxGpuUuid readBack = fixture.gpu.adapterUuids[0];
    fixture.gpu.adapterUuids[0] = LinuxGpuUuid{};
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        !std::strstr(error, "UUID readable")) return 15975;
    fixture.gpu.adapterUuids[0] = fixture.gpu.adapterUuids[1];  // two cards report one UUID
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        !std::strstr(error, "UUID readable")) return 15975;
    fixture.gpu.adapterUuids[0] = readBack;
    // ...nor while another card's UUID is unread: Reset, shutdown and the next
    // start could not prove the marker's card to hand its fan back.
    const LinuxGpuUuid siblingRead = fixture.gpu.adapterUuids[1];
    fixture.gpu.adapterUuids[1] = LinuxGpuUuid{};
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        !std::strstr(error, "UUID readable")) return 15975;
    fixture.gpu.adapterUuids[1] = siblingRead;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        !linux_gpu_identity_matches(&saved.targetGpu, &fixture.gpu.selectedGpu)) return 7540;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    fixture.gpu.selectedAdapterIndex = 1;
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7541;
    LinuxFanOwnershipMarker decoded = {};
    if (!linux_fan_ownership_marker_decode(&saved, sizeof(saved), &decoded) ||
        !linux_gpu_identity_matches(&decoded.targetGpu, &saved.targetGpu)) return 7542;
    LinuxFanOwnershipMarkerV1 old = {};
    old.magic = LINUX_FAN_OWNERSHIP_MARKER_MAGIC;
    old.version = 1;
    old.size = sizeof(old);
    old.handbackAttempts = 1;
    std::snprintf(old.bootId, sizeof(old.bootId), "fixture-boot");
    if (!linux_fan_ownership_marker_decode(&old, sizeof(old), &decoded) ||
        decoded.targetGpu.valid || decoded.handbackAttempts != 1) return 7543;
    old.bootId[sizeof(old.bootId) - 1] = 'x';
    if (linux_fan_ownership_marker_decode(&old, sizeof(old), &decoded)) return 7544;
    saved.targetLocationRole = 99;
    if (linux_fan_ownership_marker_decode(&saved, sizeof(saved), &decoded)) return 7545;
    // A failed startup handback keeps the original GPU's durable ownership.
    // A later manual Apply on another adapter must not replace that record.
    initialize();
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    const LinuxFanOwnershipMarker outstanding = saved;
    fixture.gpu.selectedAdapterIndex = 0;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[0];
    if (daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        std::memcmp(&saved, &outstanding, sizeof(saved))) return 7560;
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error), true)) return 7561;
    daemon_fan_ownership_retire(fixture, "unrelated reset", true);
    if (removed || std::memcmp(&saved, &outstanding, sizeof(saved))) return 7561;
    if (daemon_fan_ownership_shutdown_should_release(fixture)) return 7562;
    fixture.gpu.selectedAdapterIndex = 1;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    if (!daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error), true)) return 7563;
    daemon_fan_ownership_retire(fixture, "owned GPU reset", true);
    if (!removed || fixture.fanOwnershipMarkerCommitted || fixture.fanOwnershipHandbackPending) return 7563;

    initialize();
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    const int startupStores = stores;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error)) ||
        stores != startupStores + 1 || saved.handbackAttempts ||
        fixture.fanOwnershipHandbackPending || !daemon_fan_ownership_shutdown_should_release(fixture)) return 7564;

    initialize();
    saved.targetGpu.deviceId++;
    daemon_fan_ownership_handback_at_start(fixture);
    fixture.gpu.writeIdentityResolved = true;
    if (!fixture.fanOwnershipMarkerCommitted || !fixture.fanOwnershipHandbackPending ||
        daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error))) return 7565;
    // A recorded GPU missing from enumeration keeps the binding (even for an
    // explicit Reset elsewhere) and says how the user gets out of it.
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error), true) ||
        !std::strstr(error, "not present") || removed) return 7548;
    initialize();
    fixture.gpuReady = false;
    daemon_fan_ownership_handback_at_start(fixture);
    if (!fixture.fanOwnershipMarkerCommitted || !fixture.fanOwnershipHandbackPending ||
        daemon_fan_ownership_shutdown_should_release(fixture) || removed || writes) return 7566;

    initialize();
    saved.handbackAttempts = OWNERSHIP_HANDBACK_MAX_ATTEMPTS;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || stores || removed || !lockedOut ||
        !fixture.fanOwnershipMarkerCommitted || !fixture.fanOwnershipHandbackPending) return 7567;

    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000002");
    daemon_fan_ownership_handback_at_start(fixture);
    fixture.gpu.selectedAdapterIndex = 1;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    fixture.gpu.writeIdentityResolved = true;
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error), true)) return 7568;

    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[0] = saved.targetUuid;
    fixture.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000002");
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (!daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error)) ||
        !linux_gpu_bdf_equal(&fixture.fanOwnershipRecord.targetGpu, &fixture.gpu.selectedGpu)) return 7569;

    initialize();
    saved.targetGpu = {};
    daemon_fan_ownership_handback_at_start(fixture);
    fixture.gpu.writeIdentityResolved = true;
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error)) ||
        !daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error), true)) return 7570;
    daemon_fan_ownership_retire(fixture, "explicit legacy recovery", true);
    if (!removed || fixture.fanOwnershipMarkerCommitted) return 7570;

    // Uncertainty idles the worker: an owned manual fan returns to the driver
    // first. Before this, the curve's last duty stayed pinned untracked.
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7580;
    writes = 0;
    daemon_enter_uncertain_state(fixture, "fixture apply rollback failed");
    if (!fixture.stateUncertain || writes != 1 || autoWrites != 1 || writtenAdapter != 0 ||
        !removed || fixture.fanOwnershipMarkerCommitted) return 7581;
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7582;
    writes = autoWrites = 0;
    autoFails = true;
    daemon_enter_uncertain_state(fixture, "fixture refused handback");
    if (writes != 2 || autoWrites != 1 || emergencyPercent != FAN_RUNTIME_EMERGENCY_PERCENT ||
        removed || !fixture.fanOwnershipMarkerCommitted) return 7583;
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    daemon_enter_uncertain_state(fixture, "fixture without manual fan");
    if (!fixture.stateUncertain || writes || removed) return 7584;
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7585;
    writes = 0;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    fixture.gpu.selectedAdapterIndex = 1;
    daemon_enter_uncertain_state(fixture, "fixture other adapter selected");
    if (writes || removed || !fixture.fanOwnershipMarkerCommitted) return 7586;
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7587;
    writes = 0;
    fixture.gpuReady = false;
    daemon_enter_uncertain_state(fixture, "fixture backend unavailable");
    if (writes || removed || !fixture.fanOwnershipMarkerCommitted) return 7588;
    // The fan worker's own lockout already wrote the fan: uncertainty follows
    // without a second write, and a fan the driver took back is not owned.
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7549;
    writes = 0;
    daemon_enter_uncertain_after_fan_lockout(fixture, "fixture worker lockout", true);
    if (!fixture.stateUncertain || writes || !removed || fixture.fanOwnershipMarkerCommitted) return 7549;
    initialize();
    fixture.gpu.writeIdentityResolved = true;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7549;
    writes = 0;
    daemon_enter_uncertain_after_fan_lockout(fixture, "fixture worker lockout refused", false);
    if (!fixture.stateUncertain || writes || removed || !fixture.fanOwnershipMarkerCommitted) return 7549;
    // Inherited recovery on its own adapter is returned too.
    initialize();
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    autoFails = false;
    writes = autoWrites = 0;
    daemon_enter_uncertain_state(fixture, "fixture inherited ownership");
    if (autoWrites != 1 || writtenAdapter != 1 || fixture.fanOwnershipMarkerCommitted ||
        fixture.fanOwnershipHandbackPending) return 7589;

    // A handback deferred for an unusable backend runs once the backend comes
    // up later in the same process. Before, it waited for the next start.
    initialize();
    fixture.gpuReady = false;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || daemon_fan_ownership_resume_deferred_handback(fixture)) return 7595;
    fixture.gpuReady = true;
    if (!daemon_fan_ownership_resume_deferred_handback(fixture) || writes != 1 ||
        writtenAdapter != 1 || !removed || fixture.fanOwnershipMarkerCommitted) return 7596;
    if (daemon_fan_ownership_resume_deferred_handback(fixture) || writes != 1) return 7597;
    initialize();
    fixture.gpuReady = false;
    daemon_fan_ownership_handback_at_start(fixture);
    fixture.gpuReady = true;
    fixture.gpu.writeIdentityResolved = true;
    fixture.gpu.selectedAdapterIndex = 1;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    if (!daemon_fan_ownership_ensure_before_write(fixture, &desired, error, sizeof(error))) return 7598;
    writes = 0;
    if (daemon_fan_ownership_resume_deferred_handback(fixture) || writes) return 7599;

    // 14230-14233: two GPU controllers are independent. They select different
    // adapters (fixture: 1, other: 0), so a fan write reaching the wrong card
    // is visible. Uncertainty entered on one changes only its own state and
    // hands back only the fan it owns, on its own adapter.
    initialize();
    static LinuxGpuController other;
    linux_gpu_controller_init(&other);
    other.gpu = fixture.gpu;
    other.gpu.writeIdentityResolved = true;
    other.gpu.selectedAdapterIndex = 0;
    other.gpu.selectedGpu = other.gpu.adapters[0];
    other.gpuReady = true;
    fixture.gpu.writeIdentityResolved = true;
    fixture.gpu.selectedAdapterIndex = 1;
    fixture.gpu.selectedGpu = fixture.gpu.adapters[1];
    fixture.gpuReady = true;
    fixture.stateUncertain = false;
    fixture.fanOwnershipMarkerCommitted = true;
    fixture.fanOwnershipRecord.targetGpu = fixture.gpu.adapters[1];
    fixture.fanOwnershipRecord.targetLocationRole = GPU_LOCATION_ROLE_REQUIRED;
    writes = 0;
    writtenAdapter = -1;
    daemon_enter_uncertain_state(other, "fixture: other GPU owns no fan");
    if (!other.stateUncertain || fixture.stateUncertain || writes ||
        !fixture.fanOwnershipMarkerCommitted) return 14230;
    other.stateUncertain = false;
    other.fanOwnershipMarkerCommitted = true;
    other.fanOwnershipRecord.targetGpu = other.gpu.adapters[0];
    other.fanOwnershipRecord.targetLocationRole = GPU_LOCATION_ROLE_REQUIRED;
    removed = false;
    daemon_enter_uncertain_state(other, "fixture: other GPU owns its fan");
    if (writes != 1 || writtenAdapter != 0 || !removed ||
        other.fanOwnershipMarkerCommitted) return 14231;
    if (fixture.stateUncertain || !fixture.fanOwnershipMarkerCommitted) return 14232;
    other.fanOwnershipMarkerCommitted = true;
    writes = 0;
    writtenAdapter = -1;
    daemon_enter_uncertain_state(fixture, "fixture: first GPU owns its fan");
    if (!fixture.stateUncertain || writes != 1 || writtenAdapter != 1 ||
        !other.fanOwnershipMarkerCommitted || !other.stateUncertain) return 14233;

    // 14234: if storing the in-flight handback marker fails, fail closed by
    // latching HANDBACK_INCOMPLETE without attempting an unguarded fan write.
    initialize();
    storeFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes != 0 || !lockedOut ||
        fixture.autoRestoreGuard.lockoutReason !=
            SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE) return 14234;

    // 14235: when startup driver-Auto fails and the attempt counter is reset on
    // disk, the in-memory fanOwnershipRecord stays in sync (handbackAttempts=0).
    initialize();
    autoFails = true;
    daemon_fan_ownership_handback_at_start(fixture);
    if (!lockedOut || saved.handbackAttempts != 0u ||
        fixture.fanOwnershipRecord.handbackAttempts != 0u) return 14235;

    // 15955-15957: NVML reported two cards but only one opened. A marker
    // bound to the missing card's other location must not follow its model
    // to the twin that did open: no handback write, the claim is kept, and
    // ordinary writes stay blocked; a target-less marker is not "one card".
    initialize(1);
    fixture.gpu.adapterReportedCount = 2;
    fixture.gpu.writeIdentityResolved = true;
    saved.targetGpu = fixture.gpu.adapters[0];
    saved.targetGpu.pciBus = 9;
    saved.targetLocationRole = GPU_LOCATION_ROLE_ADVISORY;
    saved.targetUuid = {};
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || !lockedOut || !fixture.fanOwnershipMarkerCommitted) return 15955;
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error))) return 15956;
    initialize(1);
    fixture.gpu.adapterReportedCount = 2;
    fixture.gpu.writeIdentityResolved = true;
    fixture.fanOwnershipMarkerCommitted = true;
    fixture.fanOwnershipRecord = {};
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error))) return 15957;
    // 15961: a bound marker with no recorded location matches the twin's
    // model only; that is no proof while a reported device was not opened.
    initialize(1);
    fixture.gpu.adapterReportedCount = 2;
    fixture.gpu.writeIdentityResolved = true;
    saved.targetGpu = fixture.gpu.adapters[0];
    saved.targetGpu.pciDomain = saved.targetGpu.pciBus = saved.targetGpu.pciDevice = 0;
    saved.targetGpu.pciFunction = 0;
    saved.targetLocationRole = GPU_LOCATION_ROLE_UNRECORDED;
    saved.targetUuid = {};
    daemon_fan_ownership_handback_at_start(fixture);
    if (writes || removed || !fixture.fanOwnershipMarkerCommitted) return 15961;
    // 15949: a marker naming a UUID is not proven by a read from an NVML
    // session since replaced: no handback write, the claim is kept.
    static LinuxDriverContext replacedSession;
    replacedSession = LinuxDriverContext{};
    replacedSession.nvmlSessions = 2;
    initialize();
    saved.targetUuid = linux_gpu_uuid_parse("GPU-00000000-0000-0000-0000-000000000001");
    fixture.gpu.adapterUuids[0] = saved.targetUuid;
    fixture.gpu.driver = &replacedSession;
    fixture.gpu.uuidSession = 1;
    daemon_fan_ownership_handback_at_start(fixture);
    fixture.gpu.driver = nullptr;
    if (writes || removed || !fixture.fanOwnershipMarkerCommitted) return 15949;
    // 15815: daemon_fan_ownership_allows_selected_write expires stale-session
    // UUIDs on entry, and uncertain-release on an unproven card latches
    // pending handback, HANDBACK_INCOMPLETE lockout and fan fault.
    initialize(1);
    fixture.gpu.driver = &replacedSession;
    fixture.gpu.uuidSession = 1;
    fixture.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-ffffffff-0000-0000-0000-000000000001");
    fixture.fanOwnershipMarkerCommitted = true;
    linux_fan_ownership_marker_initialize(&fixture.fanOwnershipRecord, "fixture-boot",
        &fixture.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &saved.targetUuid);
    const bool staleExpiredOk = daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error));
    fixture.gpu.driver = nullptr;
    if (!staleExpiredOk || linux_gpu_uuid_valid(&fixture.gpu.adapterUuids[0])) return 15815;
    initialize(2);
    fixture.gpu.writeIdentityResolved = false;
    fixture.fanOwnershipMarkerCommitted = true;
    linux_fan_ownership_marker_initialize(&fixture.fanOwnershipRecord, "fixture-boot",
        &fixture.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &saved.targetUuid);
    daemon_enter_uncertain_state(fixture, "fixture lost identity after fan write");
    if (writes || removed || !fixture.fanOwnershipMarkerCommitted ||
        !fixture.fanOwnershipHandbackPending || !lockedOut ||
        fixture.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE ||
        fixture.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        fixture.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED) return 15815;
    // 15816: marker with a conflicting PCI model does not match via the UUID
    // shortcut, and !gpuReady uncertain-release records backend-unavailable detail.
    initialize(2);
    fixture.gpu.writeIdentityResolved = true;
    GpuAdapterInfo wrongModel = fixture.gpu.adapters[0];
    wrongModel.deviceId = 0x2684u;
    fixture.fanOwnershipMarkerCommitted = true;
    linux_fan_ownership_marker_initialize(&fixture.fanOwnershipRecord, "fixture-boot",
        &wrongModel, GPU_LOCATION_ROLE_REQUIRED, &fixture.gpu.adapterUuids[0]);
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error)) ||
        daemon_fan_marker_owner_index(fixture, fixture.fanOwnershipRecord) != -1) return 15816;
    initialize(1);
    fixture.fanOwnershipMarkerCommitted = true;
    linux_fan_ownership_marker_initialize(&fixture.fanOwnershipRecord, "fixture-boot",
        &fixture.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &fixture.gpu.adapterUuids[0]);
    fixture.gpuReady = false;
    daemon_enter_uncertain_state(fixture, "fixture backend offline");
    if (!std::strstr(fixture.fanFault.detail, "unavailable")) return 15816;
    // 15822: fan marker preserves pinned transaction UUID when live UUID is
    // unavailable on a lone GPU, and a contradicting active UUID blocks writes
    // even when a location-only marker lacks a stored UUID.
    initialize(1);
    fixture.gpu.adapterUuids[0] = LinuxGpuUuid{};
    const LinuxGpuUuid uuidA = linux_gpu_uuid_parse("GPU-aaaaaaaa-0000-0000-0000-000000000001");
    const LinuxGpuUuid uuidB = linux_gpu_uuid_parse("GPU-bbbbbbbb-0000-0000-0000-000000000002");
    DesiredSettings manualFan = {};
    manualFan.hasFan = 1;
    manualFan.fanMode = FAN_MODE_FIXED;
    manualFan.fanPercent = 65;
    if (!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error), &uuidA) ||
        std::strcmp(saved.targetUuid.text, uuidA.text) ||
        std::strcmp(fixture.fanOwnershipRecord.targetUuid.text, uuidA.text)) return 15822;
    fixture.hasActiveDesired = true;
    fixture.activeTarget = fixture.gpu.adapters[0];
    fixture.activeTargetUuid = uuidA;
    fixture.fanOwnershipRecord.targetUuid = LinuxGpuUuid{};
    fixture.gpu.adapterUuids[0] = uuidB;
    if (daemon_fan_ownership_allows_selected_write(fixture, error, sizeof(error))) return 15822;
    // Pending marker carrying UUID A preserves A across renewal even with no
    // pinned/active/live UUID.
    initialize(1);
    fixture.gpu.adapterUuids[0] = LinuxGpuUuid{};
    fixture.fanOwnershipMarkerCommitted = fixture.fanOwnershipHandbackPending = true;
    linux_fan_ownership_marker_initialize(&fixture.fanOwnershipRecord, "fixture-boot",
        &fixture.gpu.adapters[0], GPU_LOCATION_ROLE_ADVISORY, &uuidA);
    if (!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) ||
        fixture.fanOwnershipHandbackPending ||
        std::strcmp(saved.targetUuid.text, uuidA.text) ||
        std::strcmp(fixture.fanOwnershipRecord.targetUuid.text, uuidA.text)) return 15822;
    // 15838..15845 + 15859..15874 (fan-count expansion, undercount, emergency
    // hook, unwritten marker cleanup & post-failure disk reconciliation).
    auto foCheck = [](bool ok, int code, const char* label) -> int {
        if (ok) return 0;
        std::fprintf(stderr, "linux_fan_ownership_tests failure (%d): %s\n", code, label);
        return code;
    };
    initialize(1);
    static unsigned int mockFans = 1u;
    auto getFansFn = [](nvmlDevice_t, unsigned int* out) -> nvmlReturn_t {
        *out = mockFans; return NVML_SUCCESS;
    };
    fixture.gpu.nvml.getNumFans = getFansFn;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u && fixture.gpu.persistedOwnedFanCount == 1u &&
        fixture.gpu.ownedFanCount == 1u, 15838, "initial 1-fan marker commit")) return r;
    mockFans = 2u;
    storeFails = true;
    const char* workerErr = nullptr;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        saved.ownedFanCount == 1u && fixture.gpu.persistedOwnedFanCount == 1u,
        15859, "worker 1->2 expansion fails closed on marker store error")) return r;
    if (int r = foCheck(!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u && fixture.gpu.persistedOwnedFanCount == 1u &&
        fixture.gpu.ownedFanCount == 1u,
        15860, "apply 1->2 expansion fails closed on marker store error")) return r;
    storeFails = false;
    if (int r = foCheck(daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        saved.ownedFanCount == 2u && fixture.gpu.persistedOwnedFanCount == 2u &&
        fixture.gpu.ownedFanCount == 2u,
        15861, "worker 1->2 expansion succeeds durably")) return r;
    DesiredSettings autoFan = {};
    autoFan.hasFan = 1; autoFan.fanMode = FAN_MODE_AUTO; autoFan.fanAuto = 1;
    LinuxHardwareSnapshot beforeSnap = {};
    beforeSnap.fanValid = false; beforeSnap.fanCount = 0;
    if (int r = foCheck(!daemon_fan_ownership_can_release_on_apply(fixture, &autoFan, &autoFan, &beforeSnap,
                                                  error, sizeof(error)),
        15862, "auto release refused when 0 fans reported")) return r;
    beforeSnap.fanValid = true; beforeSnap.fanCount = 1;
    if (int r = foCheck(!daemon_fan_ownership_can_release_on_apply(fixture, &autoFan, &autoFan, &beforeSnap,
                                                  error, sizeof(error)),
        15863, "auto release refused when fan count undercounted")) return r;
    beforeSnap.fanCount = 2;
    if (int r = foCheck(daemon_fan_ownership_can_release_on_apply(fixture, &autoFan, &autoFan, &beforeSnap,
                                                   error, sizeof(error)),
        15864, "auto release allowed when full fan count matches")) return r;
    mockFans = 1u;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        workerErr && std::strstr(workerErr, "below owned"),
        15865, "worker manual undercount fails closed")) return r;
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u, 15866, "emergency precondition 1-fan marker")) return r;
    mockFans = 2u;
    FanEmergencyHandbackReport cooled = {};
    autoFails = true;
    if (int r = foCheck(!daemon_fan_ownership_return_or_cool(fixture, &cooled) &&
        cooled.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING &&
        saved.ownedFanCount == 2u && fixture.fanOwnershipRecord.ownedFanCount == 2u &&
        fixture.gpu.persistedOwnedFanCount == 2u,
        15867, "emergency 100% durably expands ownedFanCount 1->2")) return r;
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 1u;
    const LinuxFanMarkerSnapshot beforeNoMarker = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        fixture.fanOwnershipMarkerCommitted, 15868, "setup newly created marker before revert")) return r;
    removed = false;
    daemon_fan_ownership_revert_unwritten(fixture, beforeNoMarker);
    if (int r = foCheck(removed && !fixture.fanOwnershipMarkerCommitted && !fixture.gpu.fanOwnershipMarkerActive &&
        fixture.gpu.ownedFanCount == 0u && fixture.gpu.persistedOwnedFanCount == 0u,
        15869, "unwritten Apply refusal reverts newly created marker")) return r;
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        15870, "setup handback pending marker")) return r;
    fixture.fanOwnershipHandbackPending = true;
    const LinuxFanMarkerSnapshot beforePending = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        !fixture.fanOwnershipHandbackPending, 15871, "ensure clears handbackPending before abort")) return r;
    daemon_fan_ownership_revert_unwritten(fixture, beforePending);
    if (int r = foCheck(fixture.fanOwnershipHandbackPending && fixture.fanOwnershipMarkerCommitted &&
        fixture.gpu.ownedFanCount == 2u && fixture.gpu.persistedOwnedFanCount == 2u,
        15839, "revert_unwritten restores handbackPending on byte-identical rewrite")) return r;
    initialize(1);
    markerPresent = false;
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 1u;
    const LinuxFanMarkerSnapshot beforeDirSync = daemon_fan_ownership_snapshot_marker(fixture);
    storeFails = true; storeWritesDiskOnFail = true;
    if (int r = foCheck(!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        !fixture.fanOwnershipMarkerCommitted && markerPresent,
        15840, "failed rename+dirsync leaves marker on disk")) return r;
    storeFails = false; storeWritesDiskOnFail = false;
    char revErr[128] = {};
    if (int r = foCheck(daemon_fan_ownership_revert_unwritten(fixture, beforeDirSync, revErr, sizeof(revErr)) &&
        !markerPresent && !fixture.fanOwnershipMarkerCommitted,
        15841, "revert_unwritten removes leaked marker from failed dirsync")) return r;
    storeFails = true; storeWritesDiskOnFail = true;
    const LinuxFanMarkerSnapshot beforeRemFail = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        15842, "setup marker before failing remove")) return r;
    storeFails = false; storeWritesDiskOnFail = false; removeFails = true; removeUnlinksOnFail = false;
    revErr[0] = 0;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, beforeRemFail, revErr, sizeof(revErr)) &&
        revErr[0] && fixture.fanOwnershipMarkerCommitted && fixture.gpu.persistedOwnedFanCount == 1u &&
        fixture.fanOwnershipMarkerDirty,
        15843, "failed remove reconciles with disk and marks dirty")) return r;
    // Astra R9 B3a: unlink succeeds then dirsync fails -> re-read sees file gone
    // (committed==false, dirty==true), so next manual Apply MUST re-store marker!
    removeUnlinksOnFail = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, beforeRemFail, revErr, sizeof(revErr)) &&
        !markerPresent && !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipMarkerDirty,
        15872, "unlink+failed-dirsync clears committed flag via post-op re-read")) return r;
    removeFails = removeUnlinksOnFail = false;
    const int storesBefore = stores;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        stores == storesBefore + 1 && markerPresent && fixture.fanOwnershipMarkerCommitted &&
        !fixture.fanOwnershipMarkerDirty,
        15873, "subsequent manual Apply durably creates fresh marker after unlink+dirsync failure")) return r;
    // Astra R9 B3b: existing 1-fan marker upgraded to 2, then revert rewrite
    // publishes 1 on disk and fails dirsync -> re-read reconciles persisted=1
    // and marks dirty so next 2-fan Apply MUST store 2 durably!
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u, 15874, "setup 1-fan marker for rewrite-dirsync case")) return r;
    const LinuxFanMarkerSnapshot beforeTwoFan = daemon_fan_ownership_snapshot_marker(fixture);
    mockFans = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 2u, 15875, "expand marker to 2 before failing rewrite")) return r;
    storeFails = true; storeWritesDiskOnFail = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, beforeTwoFan, revErr, sizeof(revErr)) &&
        saved.ownedFanCount == 1u && fixture.fanOwnershipRecord.ownedFanCount == 1u &&
        fixture.gpu.persistedOwnedFanCount == 1u && fixture.fanOwnershipMarkerDirty,
        15876, "rewrite+failed-dirsync reconciles persistedOwnedFanCount=1 via post-op re-read")) return r;
    storeFails = storeWritesDiskOnFail = false;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 2u && fixture.gpu.persistedOwnedFanCount == 2u &&
        !fixture.fanOwnershipMarkerDirty,
        15877, "subsequent 2-fan Apply durably restores count=2 after rewrite-dirsync failure")) return r;
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn;
    mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u, 15844, "setup 1-fan marker for mid-emergency jump")) return r;
    emergencyMidJumpTo = 2u; emergencyMarkerFansAtWrite = 0u;
    autoFails = true;
    if (int r = foCheck(!daemon_fan_ownership_return_or_cool(fixture, &cooled) &&
        cooled.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING &&
        emergencyMarkerFansAtWrite == 2u && saved.ownedFanCount == 2u &&
        fixture.fanOwnershipRecord.ownedFanCount == 2u,
        15845, "mid-emergency 1->2 jump persists count=2 before setter")) return r;
    // R10 regressions (Astra B1/B2/SF1 + Neon B1):
    // 1) Worker refuses writes when dirty+uncommitted (failed rewrite + failed read)
    //    or dirty+committed (same fan count after failed dirsync), and clears dirty on durable store.
    initialize(1);
    fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16030, "R10-B1 setup 1-fan marker")) return r;
    const LinuxFanMarkerSnapshot beforeB1 = daemon_fan_ownership_snapshot_marker(fixture);
    mockFans = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16031, "R10-B1 expand to 2 before failed rewrite")) return r;
    storeFails = true; loadFails = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, beforeB1, revErr, sizeof(revErr)) &&
        !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipMarkerDirty,
        16032, "R10-B1 failed rewrite+read clears committed and marks dirty")) return r;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr),
        16033, "R10-B1 worker refuses write while dirty+uncommitted and storage fails")) return r;
    storeFails = loadFails = false;
    if (int r = foCheck(daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        fixture.fanOwnershipMarkerCommitted && !fixture.fanOwnershipMarkerDirty &&
        saved.ownedFanCount == 2u && fixture.gpu.persistedOwnedFanCount == 2u,
        16034, "R10-B1 worker recreates durable 2-fan marker once storage recovers")) return r;
    // Dirty + committed with live==owned must still re-persist before worker write.
    fixture.fanOwnershipMarkerDirty = true; storeFails = true;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr),
        16035, "R10-B1b worker refuses write while dirty+committed and store fails")) return r;
    storeFails = false; const int stB1b = stores;
    if (int r = foCheck(daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        stores == stB1b + 1 && !fixture.fanOwnershipMarkerDirty,
        16036, "R10-B1b worker durably re-persists dirty committed marker")) return r;
    // 2) Normal retire() with unlink+failed-dirsync clears committed and forces fresh store on next Apply.
    removeFails = removeUnlinksOnFail = true;
    daemon_fan_ownership_retire(fixture, "auto handback");
    if (int r = foCheck(!markerPresent && !fixture.fanOwnershipMarkerCommitted &&
        fixture.fanOwnershipMarkerDirty && fixture.gpu.ownedFanCount == 0u,
        16037, "R10-B2 retire unlink+dirsync failure clears committed and marks dirty")) return r;
    removeFails = removeUnlinksOnFail = false; storeFails = true;
    if (int r = foCheck(!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16038, "R10-B2 next manual Apply refuses while store fails after unlinked retire")) return r;
    storeFails = false; const int stB2 = stores;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        stores == stB2 + 1 && markerPresent && fixture.fanOwnershipMarkerCommitted &&
        !fixture.fanOwnershipMarkerDirty,
        16039, "R10-B2 next manual Apply creates fresh durable marker")) return r;
    // 3) Astra SF1: failed remove with confirmed file absence restores ownedFanCount=0 (no phantom 2-fan floor).
    initialize(1); markerPresent = false;
    fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 2u;
    const LinuxFanMarkerSnapshot beforeSf1 = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        fixture.gpu.ownedFanCount == 2u, 16040, "R10-SF1 setup unwritten 2-fan marker")) return r;
    removeFails = removeUnlinksOnFail = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, beforeSf1, revErr, sizeof(revErr)) &&
        !markerPresent && fixture.gpu.ownedFanCount == 0u,
        16041, "R10-SF1 failed remove with confirmed absence restores ownedFanCount=0")) return r;
    removeFails = removeUnlinksOnFail = false; mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u && fixture.gpu.ownedFanCount == 1u,
        16042, "R10-SF1 subsequent 1-fan Apply succeeds without phantom 2-fan floor")) return r;
    // R11 regressions (Astra B1 + Neon B2):
    // 1) Second aborted Apply after failed rewrite+read must keep dirty=true and worker must refuse while store fails.
    initialize(1); fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 1u;
    fixture.hasActiveDesired = true; fixture.activeDesired = manualFan;
    fixture.activeTarget = fixture.gpu.adapters[0]; fixture.activeTargetUuid = fixture.gpu.adapterUuids[0];
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16043, "R11-B1 setup 1-fan marker")) return r;
    const LinuxFanMarkerSnapshot snapR11a = daemon_fan_ownership_snapshot_marker(fixture);
    mockFans = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16044, "R11-B1 expand to 2 before failed rewrite")) return r;
    storeFails = loadFails = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, snapR11a, revErr, sizeof(revErr)) &&
        !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipMarkerDirty,
        16045, "R11-B1 failed rewrite+read leaves committed=false dirty=true")) return r;
    storeFails = loadFails = false;
    const LinuxFanMarkerSnapshot snapR11b = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        fixture.fanOwnershipMarkerCommitted && !fixture.fanOwnershipMarkerDirty,
        16046, "R11-B1 second Apply recreates durable marker")) return r;
    if (int r = foCheck(daemon_fan_ownership_revert_unwritten(fixture, snapR11b, revErr, sizeof(revErr)) &&
        markerPresent && fixture.fanOwnershipMarkerCommitted && !fixture.fanOwnershipMarkerDirty &&
        saved.ownedFanCount == 2u,
        16047, "R12-B1 second aborted Apply preserves durable marker while active manual intent holds")) return r;
    // Simulate failed rewrite+read without a second Apply: worker must still refuse while store fails.
    fixture.fanOwnershipMarkerCommitted = false; fixture.fanOwnershipMarkerDirty = true; markerPresent = false;
    storeFails = true;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr),
        16048, "R11-B1 worker refuses write without durable marker while active manual intent holds")) return r;
    // Even if dirty were false, active manual intent without committed marker still refuses while store fails!
    fixture.fanOwnershipMarkerDirty = false;
    if (int r = foCheck(!daemon_fan_ownership_ensure_live_count(fixture, &workerErr),
        16049, "R11-B1 active manual intent alone blocks worker write without committed marker")) return r;
    storeFails = false;
    if (int r = foCheck(daemon_fan_ownership_ensure_live_count(fixture, &workerErr) &&
        fixture.fanOwnershipMarkerCommitted && !fixture.fanOwnershipMarkerDirty && saved.ownedFanCount == 2u,
        16060, "R11-B1 worker recreates durable 2-fan marker once storage recovers")) return r;
    // When NO manual fan intent is active, second aborted Apply removes unwritten marker while preserving before.dirty.
    fixture.hasActiveDesired = false; fixture.activeDesired = {};
    fixture.fanOwnershipMarkerCommitted = false; fixture.fanOwnershipMarkerDirty = true; markerPresent = false;
    const LinuxFanMarkerSnapshot snapNoAct = daemon_fan_ownership_snapshot_marker(fixture);
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        daemon_fan_ownership_revert_unwritten(fixture, snapNoAct, revErr, sizeof(revErr)) &&
        !markerPresent && !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipMarkerDirty,
        16064, "R12-B1 non-active unwritten cleanup removes marker while preserving prior dirty flag")) return r;
    // 2) Neon B2: failed rewrite with postLoad==-1 must preserve before.handbackPending!
    initialize(1); fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)),
        16061, "R11-N2 setup 1-fan marker")) return r;
    fixture.fanOwnershipHandbackPending = true;
    const LinuxFanMarkerSnapshot snapN2 = daemon_fan_ownership_snapshot_marker(fixture);
    mockFans = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        !fixture.fanOwnershipHandbackPending, 16062, "R11-N2 ensure clears handbackPending before abort")) return r;
    storeFails = loadFails = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, snapN2, revErr, sizeof(revErr)) &&
        !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipHandbackPending,
        16063, "R11-N2 failed rewrite+read preserves fanOwnershipHandbackPending")) return r;
    // R13-SF1: unwritten 1->2 expansion failure (with stale lastObservedFanCount=2)
    // followed by live fan count returning to 1 must repair durable marker at 1, not phantom 2!
    initialize(1); fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 1u;
    fixture.hasActiveDesired = true; fixture.activeDesired = manualFan;
    fixture.activeTarget = fixture.gpu.adapters[0]; fixture.activeTargetUuid = fixture.gpu.adapterUuids[0];
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 1u, 16065, "R13-SF1 setup 1-fan active ownership")) return r;
    const LinuxFanMarkerSnapshot snapSf1 = daemon_fan_ownership_snapshot_marker(fixture);
    mockFans = 2u; fixture.gpu.lastObservedFanCount = 2u;
    if (int r = foCheck(daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error)) &&
        saved.ownedFanCount == 2u, 16066, "R13-SF1 unwritten 1->2 expansion")) return r;
    storeFails = loadFails = true;
    if (int r = foCheck(!daemon_fan_ownership_revert_unwritten(fixture, snapSf1, revErr, sizeof(revErr)) &&
        fixture.gpu.ownedFanCount == 1u && !fixture.fanOwnershipMarkerCommitted && fixture.fanOwnershipMarkerDirty,
        16067, "R13-SF1 failed rewrite+read restores ownedFanCount=1 (not phantom 2)")) return r;
    storeFails = loadFails = false; mockFans = 1u;
    if (int r = foCheck(daemon_fan_ownership_repair_if_needed(fixture, &workerErr) &&
        fixture.fanOwnershipMarkerCommitted && !fixture.fanOwnershipMarkerDirty &&
        saved.ownedFanCount == 1u && fixture.gpu.ownedFanCount == 1u &&
        daemon_fan_ownership_ensure_live_count(fixture, &workerErr),
        16068, "R13-SF1 holding-duty repair persists count=1 despite stale lastObservedFanCount=2")) return r;
    // R14-B1: current Apply snapshot seeing 2 fans refuses 2->1 drop before marker store!
    initialize(1); fixture.gpu.nvml.getNumFans = getFansFn; mockFans = 1u;
    const int storesBeforeDrop = stores;
    if (int r = foCheck(!daemon_fan_ownership_ensure_before_write(fixture, &manualFan, error, sizeof(error), nullptr, 2u) &&
        stores == storesBeforeDrop && !fixture.fanOwnershipMarkerCommitted,
        16069, "R14-B1 ensure_before_write refuses 2->1 fan drop against pre-write snapshot")) return r;
    return 0;
}
} // namespace linux_fan_ownership_fixture

int run_linux_fan_ownership_tests() {
    linux_gpu_controller_init(&linux_fan_ownership_fixture::fixture);
    int result = linux_fan_ownership_fixture::run();
    if (result) std::fprintf(stderr, "regression assertion failed: %d\n", result);
    return result;
}
#ifdef GC_FAN_OWNERSHIP_FIXTURE_MAIN
int main() { return run_linux_fan_ownership_tests(); }
#endif
