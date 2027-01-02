// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Request-level fixture (assertion codes 14260-14270, 14400-14415): the
// production Linux daemon request handler (linux_daemon.cpp, compiled whole)
// over fake backend, persistence and log functions. Covers commit/rollback
// ceiling transaction fidelity (14260-14270) and SERVICE_CMD_RESUME_RESTORE
// standby fan stash replay, uncertainty waiver, explicit Apply/Reset window
// closing and stall exclusion (14400-14415), the boot-end record's
// request-level hooks (15080-15083), and the record a failed hardware rollback
// leaves on disk (15084, 15140-15153). No driver, socket or GPU is used.
// Codes 15630-15636, 15639-15640 (linux_daemon_route_cases.h) test routed requests;
// 15730-15733 test adapter summaries; linux_daemon_journal_cases.h (15930-15999)
// and linux_daemon_identity_cases.h (15800-15808, 15817-15820, 15823-15827) test
// the saved-journal interlock and identity guards.
#if !defined(_WIN32)
#include <ctime>
#include <new>
#include <time.h>
#include <type_traits>
// Rename the two symbols another fixture (linux_tui_gpu_target_tests.cpp)
// also defines, so both can link into the one regression binary.
#define linux_daemon_get_state_ex commit_fixture_daemon_get_state_ex
#define linux_debug_logf commit_fixture_debug_logf
static unsigned long long commit_fixture_monotonic_ns = 5000000000ull;
static unsigned long long commit_fixture_suspended_ns = 0;
static int commit_fixture_clock_gettime(clockid_t clockId, struct timespec* ts) {
    if (!ts) return -1;
    unsigned long long ns = commit_fixture_monotonic_ns;
    if (clockId == CLOCK_BOOTTIME) ns += commit_fixture_suspended_ns;
    ts->tv_sec = (time_t)(ns / 1000000000ull);
    ts->tv_nsec = (long)(ns % 1000000000ull);
    commit_fixture_monotonic_ns += 1000ull;
    return 0;
}
#define clock_gettime commit_fixture_clock_gettime
#include "linux_daemon.cpp"
#undef clock_gettime
#include <cstdio>
#include <cstring>

namespace {
struct DaemonFixture {
    // The transaction each backend mutation received, and what it recorded.
    const LinuxApplyCeilingTransaction* mutated;
    const LinuxApplyCeilingTransaction* restored;
    // Every field linux_backend_restore_snapshot() reads, as it received them.
    LinuxApplyCeilingTransaction restoredValues;
    int restoreCalls;
    int applyCalls;
    DesiredSettings lastApplied;
    // Persistence: which commit fails.
    bool failActiveStore;
    bool failStateRemove;
    bool failRestoreSnapshot;
    int stateStores;
    gc_u32 lastStoredState;
    bool failUncertainStore;
    // An ACTIVE store that fails after its rename: the record is on disk
    // although the caller was told it is not.
    bool failActiveStoreAfterRename;
    // The state file as the next daemon start would find it, and whether an
    // ACTIVE record was ever published after a hardware rollback had failed.
    LinuxDaemonStateRecord disk;
    bool diskPresent;
    bool activePublishedAfterFailedRollback;
    // The boot-end record (linux_boot_end_runtime.h): stores, the last state,
    // how many hardware applies preceded the first store, and a failing store.
    int bootEndStores;
    int applyCallsAtFirstBootEndStore;
    gc_u32 bootEndState;
    bool failBootEndStore;
    // Emergency fan handback mock controls.
    bool failEmergencyHandback;
    bool partialEmergencyHandback;
    int emergencyHandbackCalls;
    int startupStores;
    int selectCalls;
    int captureCalls;
    bool failApply;  // the hardware write fails without a rollback
    bool failApplyNoWrite;  // backend refuses pre-write with anyWrite=false
    bool applyVerifyOnlySuccess;  // verify-only release succeeds with attemptedPhases=0, anyWrite=false
    bool loseUuidAfterWrite;  // the write's own refresh loses the UUID and write identity
    bool selectLosesUuid;     // the selection's rediscovery cannot read the selected card's UUID
    // The last record stored over disk (15930-15939, 15950-15954) and failure knobs.
    LinuxDaemonStateRecord lastStored;
    int activeStoreFailures;  // fail only this many ACTIVE stores (0: failActiveStore rules)
    bool journalUnreadable;   // the loader refuses and removes the journal
    bool removeUnlinksThenFails;  // unlink happens, the directory sync fails
    bool failAllStores, fanMarkerPresent, lastResetHadPrevious, lastCaptureHadOwnedFan, selectReplacesUuid, applyLosesUuidKeepResolved;
    bool limitedCapNoFullReset, failReset, failFanAuto, refreshInventoryDuplicateA, refreshInventoryRecoverB;
    int removeCalls, removeFailOnCall, fanAutoCalls, refreshCalls, refreshLoseUuidOnCall, refreshInventoryCalls;
    LinuxResetOwnershipPlan lastResetCapturePlan, lastResetPlan;
    bool lastResetHadRollbackSnap;
    LinuxGpuUuid selectReplacementUuid, lastApplyPinnedUuid, lastResetPinnedUuid, refreshInventoryRecoveredUuid;
};
static DaemonFixture fixture;
// Distinct values for every transaction field the rollback reads, so a
// rollback that receives another (or a cleared) transaction is visible.
static void fixture_record(LinuxApplyCeilingTransaction& t, unsigned int planMHz,
                           unsigned int outgoingMHz, bool hardPin) {
    t.armed = true;
    t.armResult = APPLY_CEILING_ARM_INSTALLED;
    t.plan.ceilingMHz = planMHz;
    t.outgoingCeilingMHz = outgoingMHz;
    t.outgoingHadHardPin = hardPin;
}
static bool fixture_restored_matches(unsigned int planMHz, unsigned int outgoingMHz, bool hardPin) {
    const LinuxApplyCeilingTransaction& r = fixture.restoredValues;
    return r.armed && r.armResult == APPLY_CEILING_ARM_INSTALLED &&
           r.plan.ceilingMHz == planMHz && r.outgoingCeilingMHz == outgoingMHz &&
           r.outgoingHadHardPin == hardPin;
}
}

// --- backend -------------------------------------------------------------
LinuxMutationResult linux_backend_apply(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* requested, const DesiredSettings* previous,
                                        const DesiredSettings* committed, char* result, size_t resultSize,
                                        const LinuxHardwareSnapshot*) {
    ++fixture.applyCalls;
    fixture.lastApplied = committed ? *committed : DesiredSettings{};
    fixture.lastApplyPinnedUuid = g->pinnedTransactionUuid; fixture.mutated = &ceiling;
    if (fixture.failApplyNoWrite) {
        gc_strlcpy(result, resultSize, "fixture apply refused pre-write");
        return LinuxMutationResult{};
    }
    if (fixture.applyVerifyOnlySuccess) {
        gc_strlcpy(result, resultSize, "fixture verify-only apply");
        LinuxMutationResult r = {};
        r.success = true;
        r.anyWrite = false;
        r.attemptedPhases = 0u;
        r.completedPhases = LINUX_MUTATION_MEM_OFFSET;
        r.memoryReleased = true;
        return r;
    }
    if (fixture.loseUuidAfterWrite) { g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{}; g->writeIdentityResolved = false; }
    if (fixture.applyLosesUuidKeepResolved) { g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{}; ++g->identityChangeCount; }
    fixture_record(ceiling, 1777, 1888, true);
    gc_strlcpy(result, resultSize, "fixture apply");
    LinuxMutationResult r = {};
    r.anyWrite = true;
    r.success = !fixture.failApply;
    const bool fanWrite = (requested && requested->hasFan) ||
        (previous && previous->hasFan && (!committed || !committed->hasFan));
    r.attemptedPhases = r.completedPhases = 1u | (fanWrite ? LINUX_MUTATION_FAN : 0u);
    if (r.success && fanWrite && (!committed || !committed->hasFan || committed->fanMode == FAN_MODE_AUTO))
        g->ownedFanCount = 0u;
    r.memoryReleased = r.success && (!committed || !committed->hasMemOffset) &&
        ((requested && requested->hasMemOffset) || (previous && previous->hasMemOffset));
    return r;
}
LinuxMutationResult linux_backend_reset(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* previous, char* result, size_t resultSize,
                                        LinuxResetOwnershipPlan plan,
                                        const LinuxHardwareSnapshot* rollbackSnapshot) {
    fixture.mutated = &ceiling; fixture.lastResetPinnedUuid = g->pinnedTransactionUuid;
    fixture.lastResetHadPrevious = previous != nullptr;
    fixture.lastResetPlan = plan;
    fixture.lastResetHadRollbackSnap = rollbackSnapshot != nullptr;
    if (fixture.limitedCapNoFullReset &&
        (!plan.allowOwnedOnlyFallback ||
         (!plan.verifiedEmptyRelease && plan.requiredOwnedDomains == 0u))) {
        gc_strlcpy(result, resultSize, "Reset preflight failed: every mutable domain must support snapshot and restore");
        return LinuxMutationResult{};
    }
    if (fixture.loseUuidAfterWrite) g->writeIdentityResolved = false;  // the post-write refresh revoked it
    // Production Reset bounds its rollback by outgoingCeilingMHz; the state it
    // leaves was a HARD pin, which the rollback must still know.
    fixture_record(ceiling, 1666, 1555, true);
    gc_strlcpy(result, resultSize, fixture.failReset ? "fixture reset failed" : "fixture reset");
    LinuxMutationResult r = {};
    r.anyWrite = true;
    r.success = !fixture.failReset;
    r.rollbackAttempted = fixture.failReset;
    r.rollbackSucceeded = fixture.failReset && !fixture.failRestoreSnapshot;
    r.attemptedPhases = r.completedPhases = 1u;
    return r;
}
bool linux_backend_restore_snapshot(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                    const LinuxHardwareSnapshot*, unsigned int, char*, size_t) {
    ++fixture.restoreCalls;
    fixture.restored = &ceiling;
    fixture.restoredValues = ceiling;
    return !fixture.failRestoreSnapshot && g->writeIdentityResolved;  // the real rollback refuses a revoked binding
}
bool linux_backend_capture_apply_snapshot(LinuxGpuState* g, const DesiredSettings*,
    LinuxHardwareSnapshot* snapshot, char*, size_t, const DesiredSettings*, const DesiredSettings*) {
    *snapshot = LinuxHardwareSnapshot{};
    if (g && gpu_capability_get(&g->capability, SERVICE_MUTATION_DOMAIN_FAN) != GPU_DOMAIN_CAP_ABSENT) {
        snapshot->fanValid = true;
        snapshot->fanCount = 2;
    }
    return true;
}
bool linux_backend_capture_reset_snapshot(LinuxGpuState*, const DesiredSettings*,
    LinuxHardwareSnapshot* snapshot, char* err, size_t errSize, LinuxResetOwnershipPlan plan) {
    fixture.lastResetCapturePlan = plan;
    *snapshot = LinuxHardwareSnapshot{};
    if (fixture.limitedCapNoFullReset &&
        (!plan.allowOwnedOnlyFallback ||
         (!plan.verifiedEmptyRelease && plan.requiredOwnedDomains == 0u))) {
        gc_strlcpy(err, errSize, "Reset cannot read and restore the available memory offset controls");
        return false;
    }
    return true;
}
bool linux_backend_capture_snapshot(LinuxGpuState* g, LinuxHardwareSnapshot* snapshot, char*, size_t) {
    *snapshot = LinuxHardwareSnapshot{};
    if (g && (g->nvml.getClockOffsets || g->nvml.getMemClkVfOffset)) {
        snapshot->memOffsetValid = true;
        snapshot->memOffsetExact = true;
        snapshot->memOffsetSurface = g->nvml.getClockOffsets
            ? CLOCK_OFFSET_SURFACE_P0 : CLOCK_OFFSET_SURFACE_GLOBAL;
    }
    return true;
}
bool linux_backend_capture_current(const LinuxGpuState*, gc_u64, gc_u32, const DesiredSettings* ownedFan,
    HardwareCaptureObservation*, char* why, size_t size) {
    ++fixture.captureCalls;
    fixture.lastCaptureHadOwnedFan = ownedFan != nullptr;
    gc_strlcpy(why, size, "fixture");
    return false;
}
bool linux_backend_init(LinuxGpuState*, LinuxDriverContext*, const GpuAdapterInfo*, char*, size_t,
                        GpuLocationRole, const LinuxGpuUuid*) { return false; }
void linux_backend_shutdown(LinuxGpuState*) {}
bool linux_backend_select_target(LinuxGpuState* g, const GpuAdapterInfo* target, char*, size_t,
                                 GpuLocationRole, const LinuxGpuUuid*, LinuxGpuUuidVerdict* verdict) {
    if (verdict) *verdict = LINUX_GPU_UUID_FALLBACK;
    ++fixture.selectCalls;
    // Binds the adapter it was asked for, as the real backend does.
    for (unsigned int i = 0; target && g->writeIdentityResolved && i < g->adapterCount; ++i)
        if (linux_gpu_identity_matches(target, &g->adapters[i])) {
            g->selectedAdapterIndex = i;
            g->selectedGpu = g->adapters[i];
            if (fixture.selectLosesUuid) g->adapterUuids[i] = LinuxGpuUuid{};
            if (fixture.selectReplacesUuid) g->adapterUuids[i] = fixture.selectReplacementUuid;
        }
    return g->writeIdentityResolved;
}
LinuxBackendRefreshResult linux_backend_refresh(LinuxGpuState* g) {
    if (++fixture.refreshCalls == fixture.refreshLoseUuidOnCall) g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{};
    LinuxBackendRefreshResult r{}; r.nvmlReady = g->nvmlReady; r.health = g->health; return r;
}
bool linux_backend_refresh_inventory(LinuxGpuState* g, char*, size_t) {
    ++fixture.refreshInventoryCalls;
    if (fixture.refreshInventoryDuplicateA && g->adapterCount > 1) {
        g->adapterUuids[1] = g->adapterUuids[0];
        g->writeIdentityResolved = false;
        ++g->identityChangeCount;
        return true;
    }
    if (fixture.refreshInventoryRecoverB && g->adapterCount > 1) {
        g->adapterUuids[1] = fixture.refreshInventoryRecoveredUuid;
        return true;
    }
    return true;
}
bool linux_backend_set_curve_fan_percent(LinuxGpuState*, unsigned int) { return true; }
bool linux_backend_set_fan_auto(LinuxGpuState*) { ++fixture.fanAutoCalls; return !fixture.failFanAuto; }
bool linux_backend_emergency_fan_handback(LinuxGpuState*, FanEmergencyHandbackReport* reportOut) {
    ++fixture.emergencyHandbackCalls;
    ++fixture.fanAutoCalls;  // the handback offers every fan to the driver first
    FanEmergencyHandbackReport r = {};
    if (fixture.partialEmergencyHandback) {
        r.outcome = FAN_HANDBACK_OUTCOME_PARTIAL;
        r.fanCount = 2;
        r.autoVerifiedCount = 1;
        r.failedCount = 1;
        r.perFan[0] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
        r.perFan[1] = FAN_HANDBACK_FAN_FAILED;
        gc_strlcpy(r.summary, sizeof(r.summary),
                   "auto=1/2 emg=0/2 fail=1 unk=0 [f2:auto+emg-fail]");
    } else if (fixture.failEmergencyHandback || fixture.failFanAuto) {
        r.outcome = FAN_HANDBACK_OUTCOME_FAILED;
        r.fanCount = 1;
        r.failedCount = 1;
        r.perFan[0] = FAN_HANDBACK_FAN_FAILED;
        gc_strlcpy(r.summary, sizeof(r.summary),
                   "auto=0/1 emg=0/1 fail=1 unk=0 [f1:auto+emg-fail]");
    } else {
        r.outcome = FAN_HANDBACK_OUTCOME_VERIFIED_AUTO;
        r.fanCount = 1;
        r.autoVerifiedCount = 1;
        r.perFan[0] = FAN_HANDBACK_FAN_VERIFIED_AUTO;
        gc_strlcpy(r.summary, sizeof(r.summary),
                   "auto=1/1 emg=0/1 fail=0 unk=0");
    }
    if (reportOut) *reportOut = r;
    return fan_emergency_handback_is_fully_auto(r.outcome);
}
bool linux_backend_fans_are_auto(LinuxGpuState*) { return true; }
FanFixedMaintenanceDecision linux_backend_fixed_fan_check(LinuxGpuState*, int) {
    return {false, false, "fixture"};
}
bool linux_backend_fan_stall_sample(LinuxGpuState*, FanStallFanSample*, unsigned int* count) {
    *count = 0;
    return true;
}
void linux_driver_close(LinuxDriverContext*) {}

// --- persistence -----------------------------------------------------------
int linux_daemon_lock_instance(const char*, char*, size_t) { return -1; }
LinuxDaemonStateLoadResult linux_daemon_state_load(const char*, LinuxDaemonStateRecord* out,
                                                   char*, size_t, bool*) {
    if (fixture.journalUnreadable) {
        fixture.journalUnreadable = false;
        fixture.diskPresent = false;
        return LINUX_DAEMON_STATE_INVALID_REMOVED;
    }
    if (!fixture.diskPresent) return LINUX_DAEMON_STATE_MISSING;
    if (out) *out = fixture.disk;
    return LINUX_DAEMON_STATE_LOADED;
}
bool linux_daemon_state_store(const char*, const LinuxDaemonStateRecord* record,
                              char* err, size_t errSize) {
    ++fixture.stateStores;
    if (fixture.failAllStores) {
        gc_strlcpy(err, errSize, "fixture: storage unavailable");
        return false;
    }
    const bool active = record->state == LINUX_DAEMON_RECORD_ACTIVE;
    const bool activeFail = active &&
        (fixture.activeStoreFailures > 0 ? fixture.activeStoreFailures-- > 0 : fixture.failActiveStore);
    if (activeFail ||
        (fixture.failUncertainStore && record->state == LINUX_DAEMON_RECORD_UNCERTAIN)) {
        gc_strlcpy(err, errSize, "fixture: record not stored");
        return false;
    }
    if (active && fixture.restoreCalls != 0 && fixture.failRestoreSnapshot)
        fixture.activePublishedAfterFailedRollback = true;
    fixture.disk = *record;
    fixture.diskPresent = true;
    fixture.lastStoredState = record->state;
    fixture.lastStored = *record;
    if (fixture.failActiveStoreAfterRename && active) {
        gc_strlcpy(err, errSize, "fixture: directory not synced");
        return false;
    }
    return true;
}
bool linux_daemon_state_remove(const char* path, char* err, size_t errSize) {
    if (path && std::strcmp(path, GC_DAEMON_FAN_MARKER_FILE) == 0) {
        fixture.fanMarkerPresent = false;
        return true;
    }
    if (fixture.removeUnlinksThenFails) {
        fixture.diskPresent = false;
        gc_strlcpy(err, errSize, "fixture: directory sync failed");
        return false;
    }
    ++fixture.removeCalls;
    if (fixture.failStateRemove || (fixture.removeFailOnCall > 0 && fixture.removeCalls == fixture.removeFailOnCall)) {
        gc_strlcpy(err, errSize, "fixture: state not removed");
        return false;
    }
    fixture.diskPresent = false;
    return true;
}
bool linux_daemon_operation_store(const char*, const LinuxDaemonOperationRecord*, char*, size_t) { return true; }
bool linux_daemon_operation_load(const char*, LinuxDaemonOperationRecord*, char*, size_t) { return false; }
bool linux_daemon_startup_load(const char*, LinuxDaemonStartupRecord*, bool*, char*, size_t, bool*) { return false; }
bool linux_daemon_startup_store(const char*, const LinuxDaemonStartupRecord*, char*, size_t) {
    ++fixture.startupStores;
    return true;
}
bool linux_daemon_guard_load(const char*, LinuxAutoRestoreGuard*, bool*, char*, size_t) { return false; }
bool linux_daemon_guard_store(const char*, const LinuxAutoRestoreGuard*, char*, size_t) { return true; }
bool linux_read_boot_id(char* out, size_t size) { gc_strlcpy(out, size, "fixture-boot"); return true; }
bool linux_fan_ownership_marker_store(const char*, const LinuxFanOwnershipMarker*, char*, size_t) {
    fixture.fanMarkerPresent = true;
    return true;
}
int linux_fan_ownership_marker_load(const char*, LinuxFanOwnershipMarker*, char*, size_t) { return 0; }
bool linux_boot_end_record_store(const char*, const LinuxBootEndRecord* record, char* err, size_t errSize) {
    if (fixture.failBootEndStore || !linux_boot_end_record_valid(record)) {
        gc_strlcpy(err, errSize, "fixture: boot-end record not stored");
        return false;
    }
    if (fixture.bootEndStores++ == 0) fixture.applyCallsAtFirstBootEndStore = fixture.applyCalls;
    fixture.bootEndState = record->state;
    return true;
}
int linux_boot_end_record_load(const char*, LinuxBootEndRecord*, char*, size_t) { return 0; }
// No active-settings record: the start arms nothing, so these cases see only
// the request handlers' own boot-end stores.  The shutdown verb is its own
// process and never runs here (linux_daemon_state_regression.cpp drives it).
bool linux_boot_end_active_settings_recorded(const char*) { return false; }
// Only an install rollback calls it.
bool linux_boot_end_record_remove(const char*, char*, size_t) { return true; }
LinuxBootEndShutdownOutcome linux_boot_end_mark_shutdown(const char*, const char*, const char*,
                                                         char*, size_t) {
    return LINUX_BOOT_END_SHUTDOWN_FAILED;
}

// --- debug log -------------------------------------------------------------
bool linux_debug_log_is_enabled() { return false; }
const char* linux_debug_log_path() { return ""; }
void linux_debug_logf(const char*, ...) {}

namespace {
// One bound GPU with write authority, as after a successful daemon start.
static void fixture_controller(LinuxGpuController& ctl) {
    linux_gpu_controller_init(&ctl);
    LinuxGpuState& gpu = ctl.gpu;
    gpu.adapterCount = 1;
    GpuAdapterInfo& adapter = gpu.adapters[0];
    adapter.valid = adapter.pciInfoValid = true;
    adapter.deviceId = 0x1e0410deu;
    adapter.pciBus = 1;
    gpu.selectedGpu = adapter;
    gpu.selectedAdapterIndex = 0;
    gpu.adapterReportedCount = 1;
    gpu.writeIdentityResolved = true;
    gpu.nvmlReady = true;
    // A fresh VF read of a small curve, as after a successful binding.
    gpu.vfSnapshotFresh = true;
    gpu.numPopulated = 4;
    for (int i = 0; i < 4; ++i) {
        gpu.curve[i].freq_kHz = 1200000u + 15000u * (unsigned int)i;
        gpu.curve[i].volt_uV = 700000u + 25000u * (unsigned int)i;
    }
    // A healthy binding publishes every control surface it can mutate.
    gpu.health.reason = SERVICE_GPU_HEALTH_NONE;
    gpu.health.availableMutationDomains = 0x1FFu;
    ctl.gpuReady = true;
}
static void fixture_request(ServiceRequest& req, const LinuxGpuController& ctl,
                            gc_u32 command, gc_u64 operationId,
                            const ServiceStateEnvelope& observed) {
    // Built like the CLI client's send_simple() (linux_daemon_client.h).
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = command;
    req.flags = service_request_flags_for_command(command, true);
    req.callerPid = (gc_u32)getpid();
    if (command == SERVICE_CMD_APPLY) req.applyOrigin = SERVICE_APPLY_ORIGIN_CLI;
    req.operationId = operationId;
    req.targetGpu = ctl.gpu.selectedGpu;
    req.desired.hasGpuOffset = 1;
    req.desired.gpuOffsetMHz = 50;
    // The freshness preconditions a client copies from its last state read.
    req.expectedServiceInstanceId = observed.serviceInstanceId;
    req.expectedGpuGeneration = observed.gpuGeneration;
    req.expectedTopologySignature = observed.topologySignature;
}
// Reads state the way a client does before it mutates.
static ServiceStateEnvelope fixture_observe(LinuxGpuController& ctl) {
    static ServiceRequest read;
    static ServiceResponse state;
    read = ServiceRequest{};
    read.magic = SERVICE_PROTOCOL_MAGIC;
    read.version = SERVICE_PROTOCOL_VERSION;
    read.command = SERVICE_CMD_GET_SNAPSHOT;
    read.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
    read.callerPid = (gc_u32)getpid();
    read.targetGpu = ctl.gpu.selectedGpu;
    handle_request(ctl, &read, &state);
    return state.state;
}
static ServiceRequest fixture_curve_apply_req(const LinuxGpuController& ctl,
                                              gc_u64 operationId,
                                              const ServiceStateEnvelope& observed) {
    ServiceRequest r = {};
    fixture_request(r, ctl, SERVICE_CMD_APPLY, operationId, observed);
    r.desired.hasFan = 1;
    r.desired.fanAuto = 0;
    r.desired.fanMode = FAN_MODE_CURVE;
    fan_curve_set_default(&r.desired.fanCurve);
    return r;
}
static ServiceRequest fixture_resume_req() {
    ServiceRequest r = {};
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.command = SERVICE_CMD_RESUME_RESTORE;
    r.flags = service_request_flags_for_command(SERVICE_CMD_RESUME_RESTORE, false);
    r.callerPid = (gc_u32)getpid();
    return r;
}
}

#include "linux_daemon_failed_rollback_cases.h"
#include "linux_daemon_route_cases.h"
#include "linux_daemon_journal_cases.h"
#include "linux_daemon_identity_cases.h"
#include "linux_daemon_recovery_cases.h"
#include "linux_daemon_restart_cases.h"

int run_linux_daemon_commit_rollback_tests() {
    // daemon_run_owned() initializes the request lock; this fixture is the caller.
    static bool lockReady = false;
    if (!lockReady) { pl_mutex_init(&g_lock); lockReady = true; }
    static LinuxGpuController ctl;
    static ServiceRequest req;
    static ServiceResponse resp;

    // 14260-14263: Apply succeeds on the hardware but its active record cannot
    // be stored. The daemon rolls back once, with the same transaction the
    // apply recorded its clamp in, and reports the persistence failure.
    fixture = DaemonFixture{};
    fixture.failActiveStore = true;
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 1, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (!fixture.mutated) {
        std::fprintf(stderr, "daemon fixture apply: %s\n", resp.message);
        return 14260;
    }
    if (fixture.restoreCalls != 1) return 14261;
    if (fixture.restored != fixture.mutated || !fixture_restored_matches(1777, 1888, true))
        return 14262;
    if (!std::strstr(resp.message, "Apply persistence failed; hardware rollback succeeded") ||
        ctl.hasActiveDesired) return 14263;

    // 14264-14266: Reset succeeds on the hardware but the state file cannot be
    // removed: the same rule, with the Reset's own transaction.
    fixture = DaemonFixture{};
    fixture.failStateRemove = true;
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 2, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (!fixture.mutated) {
        std::fprintf(stderr, "daemon fixture reset: %s\n", resp.message);
        return 14264;
    }
    if (fixture.restoreCalls != 1 || fixture.restored != fixture.mutated ||
        !fixture_restored_matches(1666, 1555, true)) return 14265;
    if (!std::strstr(resp.message, "Reset persistence failed; hardware rollback succeeded"))
        return 14266;

    // 14267: a commit that succeeds never rolls back.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 3, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (!fixture.mutated || fixture.restoreCalls != 0 || resp.status != SERVICE_STATUS_OK) {
        std::fprintf(stderr, "daemon fixture committed apply: status=%u %s\n",
                     (unsigned int)resp.status, resp.message);
        return 14267;
    }

    // 14268-14270: SERVICE_CMD_RESUME_RESTORE drives daemon_automatic_restore_write().
    // Self-contained setup: start from a fresh controller and commit one Apply
    // so activeDesired is populated independently of earlier cases. Resume is
    // a payload-free command (no caller-supplied target, settings, or
    // preconditions). When its ACTIVE record commit fails after the hardware
    // write, the unattended path rolls back once with that same ceiling
    // transaction and locks out further automatic restores.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 4, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.hasActiveDesired) return 14268;
    fixture = DaemonFixture{};
    fixture.failActiveStore = true;
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (!fixture.mutated) {
        std::fprintf(stderr, "daemon fixture resume: %s\n", resp.message);
        return 14268;
    }
    if (fixture.restoreCalls != 1 || fixture.restored != fixture.mutated ||
        !fixture_restored_matches(1777, 1888, true)) return 14269;
    if (resp.status != SERVICE_STATUS_ERROR ||
        !std::strstr(resp.message, "automatic restore persistence failed after hardware write; hardware rollback succeeded") ||
        !ctl.stateUncertain || !ctl.autoRestoreGuard.lockedOut) return 14270;

    // 14400-14402: Standby fan stash replay through SERVICE_CMD_RESUME_RESTORE
    // succeeds, replays the replaced fan curve, and clears stateUncertain,
    // ctl.fanFault, and ctl.standbyFanStash.
    commit_fixture_monotonic_ns = 5000000000ull;
    commit_fixture_suspended_ns = 0;
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 5, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.hasActiveDesired ||
        ctl.activeDesired.fanMode != FAN_MODE_CURVE) return 14400;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "wake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    if (!ctl.stateUncertain || ctl.activeDesired.hasFan ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        !ctl.standbyFanStash.valid ||
        ctl.standbyFanStash.replaced.fanMode != FAN_MODE_CURVE) return 14401;
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.applyCalls != 1 ||
        !fixture.lastApplied.hasFan || fixture.lastApplied.fanMode != FAN_MODE_CURVE ||
        ctl.stateUncertain || ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE ||
        ctl.standbyFanStash.valid || !ctl.hasActiveDesired ||
        !ctl.activeDesired.hasFan || ctl.activeDesired.fanMode != FAN_MODE_CURVE)
        return 14402;

    // 14403-14404: Pre-write backend prepare failure preserves the stash so
    // the next SERVICE_CMD_RESUME_RESTORE replays and clears it once ready.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 6, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14403;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "wake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    fixture = DaemonFixture{};
    ctl.gpu.writeIdentityResolved = false;
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 ||
        !ctl.standbyFanStash.valid || !ctl.stateUncertain) return 14403;
    ctl.gpu.writeIdentityResolved = true;
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.applyCalls != 1 ||
        ctl.standbyFanStash.valid || ctl.stateUncertain ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE) return 14404;

    // 14405-14406: A bumped uncertainSerial drops the stash and refuses the
    // resume restore under the uncertain gate.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 7, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14405;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "wake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    ++ctl.uncertainSerial;
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 ||
        !ctl.stateUncertain || ctl.standbyFanStash.valid) return 14406;

    // 14407-14409: Explicit Apply drops any pending stash AND closes the
    // suspend window even when no SERVICE_CMD_RESUME_RESTORE ran after wake.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 8, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14407;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "wake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    if (!ctl.standbyFanStash.valid) return 14407;
    req = fixture_curve_apply_req(ctl, 9, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || ctl.standbyFanStash.valid ||
        ctl.stateUncertain) return 14408;
    // Suspend without a resume command, then explicitly Apply while awake:
    // a later awake lockout must NOT capture a stash.
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    req = fixture_curve_apply_req(ctl, 10, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14408;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "awake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (ctl.standbyFanStash.valid || resp.status != SERVICE_STATUS_ERROR ||
        fixture.applyCalls != 0) return 14409;

    // 14410-14412: Explicit Reset drops any pending stash AND closes the
    // suspend window.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 11, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14410;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "wake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 12, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || ctl.standbyFanStash.valid ||
        ctl.stateUncertain) return 14410;
    // Suspend without resume, Reset, re-Apply curve, then awake lockout:
    // window was closed by Reset, so awake lockout must not capture a stash.
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 13, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14411;
    req = fixture_curve_apply_req(ctl, 14, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14411;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,
        "awake nvml failure", 0, 0, 0);
    pl_mutex_unlock(&g_lock);
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (ctl.standbyFanStash.valid || resp.status != SERVICE_STATUS_ERROR ||
        fixture.applyCalls != 0) return 14412;

    // 14413-14415: A confirmed fan stall inside the suspend window captures no
    // stash and SERVICE_CMD_RESUME_RESTORE refuses to replay onto it.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    daemon_standby_window_close(ctl, "daemon start");
    req = fixture_curve_apply_req(ctl, 15, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 14413;
    commit_fixture_suspended_ns += 30ull * 1000000000ull;
    pl_mutex_lock(&g_lock);
    daemon_fan_runtime_lockout(ctl, SERVICE_FAN_FAULT_STALL,
        "Fan 1 did not turn at 40% for 20 s", 0, 40, 20000);
    pl_mutex_unlock(&g_lock);
    if (!ctl.stateUncertain || ctl.standbyFanStash.valid ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_STALL) return 14414;
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 ||
        !ctl.stateUncertain || ctl.standbyFanStash.valid) return 14415;
    // 15080-15083: the boot-end record at the request level.  An explicit
    // Apply records APPLIED before its hardware write; a record that cannot be
    // stored refuses the Apply with nothing written; a committed Reset
    // releases; the resume restore after an Apply does not rewrite it.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 20, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.bootEndStores != 1 ||
        fixture.bootEndState != LINUX_BOOT_END_APPLIED ||
        fixture.applyCallsAtFirstBootEndStore != 0 || fixture.applyCalls != 1) return 15080;
    fixture = DaemonFixture{};
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (fixture.applyCalls != 1 || fixture.bootEndStores != 0) return 15081;
    fixture = DaemonFixture{};
    fixture_request(req, ctl, SERVICE_CMD_RESET, 21, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.bootEndStores != 1 ||
        fixture.bootEndState != LINUX_BOOT_END_RELEASED) return 15082;
    fixture = DaemonFixture{};
    fixture.failBootEndStore = true;
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 22, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 ||
        !std::strstr(resp.message, "could not be saved") || ctl.hasActiveDesired) {
        std::fprintf(stderr, "daemon fixture boot-end refusal: status=%u %s\n",
                     (unsigned int)resp.status, resp.message);
        return 15083;
    }

    // 15084: SERVICE_CMD_RESET persistence failure whose hardware rollback also
    // fails MUST persist LINUX_DAEMON_RECORD_UNCERTAIN on disk even when
    // restore_committed_record() succeeded, so the next start never replays.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 23, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.hasActiveDesired) return 15084;
    fixture = DaemonFixture{};
    fixture.failStateRemove = true;
    fixture.failRestoreSnapshot = true;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 24, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || !ctl.stateUncertain ||
        fixture.lastStoredState != LINUX_DAEMON_RECORD_UNCERTAIN) {
        std::fprintf(stderr, "daemon fixture reset uncertain persist: status=%u uncertain=%d lastStored=%u\n",
                     (unsigned int)resp.status, ctl.stateUncertain ? 1 : 0,
                     (unsigned int)fixture.lastStoredState);
        return 15084;
    }
    if (resp.status != SERVICE_STATUS_ERROR || !ctl.stateUncertain ||
        fixture.lastStoredState != LINUX_DAEMON_RECORD_UNCERTAIN) {
        std::fprintf(stderr, "daemon fixture reset uncertain persist: status=%u uncertain=%d lastStored=%u\n",
                     (unsigned int)resp.status, ctl.stateUncertain ? 1 : 0,
                     (unsigned int)fixture.lastStoredState);
        return 15084;
    }

    // Finding A/G: Verify failed and partial emergency handback outcomes propagate
    // into client-visible ctl.fanFault and keep the ownership marker committed.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    ctl.fanOwnershipMarkerCommitted = true;
    fixture.partialEmergencyHandback = true;
    pl_mutex_lock(&g_lock);
    daemon_enter_uncertain_state(ctl, "fixture partial emergency handback");
    pl_mutex_unlock(&g_lock);
    if (!ctl.fanOwnershipMarkerCommitted ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        !std::strstr(ctl.fanFault.detail, "f2:"))
        return 15085;

    fixture = DaemonFixture{};
    fixture_controller(ctl);
    ctl.fanOwnershipMarkerCommitted = true;
    fixture.failEmergencyHandback = true;
    pl_mutex_lock(&g_lock);
    daemon_enter_uncertain_state(ctl, "fixture failed emergency handback");
    pl_mutex_unlock(&g_lock);
    if (!ctl.fanOwnershipMarkerCommitted ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        !std::strstr(ctl.fanFault.detail, "f1:"))
        return 15086;

    if (int r = run_failed_rollback_record_cases(ctl)) return r;
    if (int r = run_linux_daemon_route_cases(ctl, req, resp)) return r;
    if (int r = run_linux_daemon_journal_cases(ctl, req, resp)) return r;
    if (int r = run_linux_daemon_identity_cases(ctl, req, resp)) return r;
    if (int failure = run_linux_daemon_recovery_cases(ctl, req, resp)) return failure;
    return run_linux_daemon_restart_cases(ctl, req, resp);
}
#else
// The Linux daemon is not built for Windows.
int run_linux_daemon_commit_rollback_tests() { return 0; }
#endif
