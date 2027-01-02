// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_backend.h — native Linux GPU control backend.
//
// Drives the NVIDIA driver on Linux (NvAPI via libnvidia-api.so.1 + NVML via
// libnvidia-ml.so.1) to read and apply the voltage-frequency curve, clock/mem
// offsets, power limit, locked clocks and fan control.  It reuses the shared
// data model (gpu_core.h) and the shared per-family layout tables
// (vf_backends.h), and faithfully ports the apply/correction algorithm from the
// Windows backend (gpu_backend.cpp / gpu_backend_apply.cpp / main_runtime_gpu.cpp
// / main_runtime_nvml.cpp) — each ported function names its Windows counterpart
// so the two stay in sync.  Self-contained: holds its own LinuxGpuState instead
// of the Win32-coupled AppData, so it compiles and links without the GUI/service
// glue.

#ifndef GREEN_CURVE_LINUX_BACKEND_H
#define GREEN_CURVE_LINUX_BACKEND_H

#include "gpu_core.h"
#include "graphics_scalar_recovery.h"
#include "gpu_selection_policy.h"
#include "gpu_capability_policy.h"
#include "linux_architecture_policy.h"
#include "linux_gpu_binding_policy.h"
#include "linux_gpu_uuid.h"
#include "linux_transaction.h"
#include "linux_driver_context.h"
#include "linux_apply_ceiling_transaction.h"
#include "linux_vf_layout_summary.h"
#include "vf_writable_point_policy.h"
#include "fan_fixed_maintenance_policy.h"
#include "fan_stall_policy.h"
#include "fan_request_policy.h"
#include "service_inert_request_domains.h"
#include "debug_log_steady_state_policy.h"
#include "linux_backend_reselect_log.h"
#include "nvapi_client_lock_table.h"
#include "platform.h"

struct LinuxGpuState {
    GraphicsScalarRecoveryState graphicsRecovery;
    // The process-wide libraries this state is bound against (not owned).
    // nvml, getUuid and nvapiQi are copies of its resolved entry points.
    LinuxDriverContext* driver;
    // NvAPI
    void* (*nvapiQi)(unsigned int);
    GPU_HANDLE gpuHandle;
    // NvAPI was initialized for this binding (not merely for another GPU on
    // the same context); capture treats it as this GPU's usability.
    bool nvapiReady;

    // NVML
    NvmlApi nvml;
    // Optional physical-identity query: targeted requests re-check the
    // selected GPU's UUID on every call.
    LinuxGetGpuUuid getUuid;
    nvmlDevice_t nvmlDevice;
    bool nvmlReady;

    // Identity / capability
    unsigned int architecture;
    GpuFamily family;
    const VfBackendSpec* backend;
    char gpuName[96];
    unsigned int nvapiIndex;
    unsigned int nvmlIndex;
    unsigned int adapterCount;
    unsigned int selectedAdapterIndex;
    GpuAdapterInfo adapters[MAX_GPU_ADAPTERS];
    GpuAdapterInfo selectedGpu;
    LinuxGpuUuid adapterUuids[MAX_GPU_ADAPTERS];
    unsigned int adapterReportedCount;  // LinuxGpuDiscovery::reportedCount
    LinuxGpuUuidVerdict uuidVerdict;
    unsigned int uuidSession;  // the NVML session adapterUuids were read in
    LinuxGpuUuid pinnedTransactionUuid;  // pinned by an in-flight Apply/Reset/auto-restore
    bool recoveryInventoryStale;  // recovery saw an unmatched or changed device list
    bool writeIdentityResolved;
    gc_u64 identityChangeCount;   // incremented whenever selected-GPU identity is lost or changed
    unsigned int lastObservedFanCount;  // last positive NVML fan count observed on this GPU
    unsigned int ownedFanCount;         // highest fan count under manual fan ownership until verified Auto
    unsigned int persistedOwnedFanCount; // durable fan count committed in fan-owned.bin (0 when unmanaged)
    bool fanOwnershipMarkerActive;      // true whenever a durable fan ownership marker is committed
    void (*onEmergencyFanCount)(unsigned int count, void* opaque); // optional pre-setter hook during emergency cooling
    void* onEmergencyFanCountOpaque;
    gc_u32 memoryControlSurfaces;       // bitmask of NVML memory surfaces written since last Reset (P0/GLOBAL)
    gc_u32 observedWritableMemSurfaces; // bitmask of NVML memory surfaces observed writable on this physical GPU
    gc_u32 memoryAttemptedSurfaces;     // bitmask of NVML memory surfaces attempted in the active Apply transaction
    unsigned int permittedApplyMemMask; // resetMemory.validMask captured for Apply; 0 outside Apply
    LinuxGpuMatchMethod nvapiMatchMethod;
    unsigned int architectureSource;
    unsigned int cachedArchitecture;
    GpuFamily cachedFamily;
    GpuAdapterInfo cachedArchitectureGpu;
    bool cachedArchitectureValid;

    // VF curve state
    VFCurvePoint curve[VF_NUM_POINTS];
    int freqOffsets[VF_NUM_POINTS];
    gc_i64 freqOffsetsHz[VF_NUM_POINTS];
    bool vfOffsetsHzValid;
    gc_i64 curveFrequencyHz[VF_NUM_POINTS];
    bool vfFrequenciesHzValid;
    unsigned char vfMask[32];
    bool vfInfoCached;
    int numPopulated;
    bool vfInfoFresh;
    bool vfStatusFresh;
    bool vfControlFresh;
    bool vfStructureValid;
    bool vfSnapshotFresh;
    bool vfEverObserved;  // true once a live VF curve has been read for this physical GPU
    int vfInfoStatus;
    int vfStatusStatus;
    int vfControlStatus;
    // Shape of the last VF read, also when it was refused (diagnostics only).
    LinuxVfLayoutSummary vfLayout;
    // Flat low-voltage floor, decided once per topology binding; lock anchors
    // and explicit targets must be writable (vf_writable_point_policy.h).
    VfFloorBinding vfFloor;
    ServiceGpuHealth health;
    ServiceGpuHealth lastLoggedHealth;
    bool healthLogged;
    // Per-domain control surface, mirroring the Windows probe so both platforms
    // report the same thing.  DERIVED from health.availableMutationDomains and
    // the same per-domain read validity that produced it — never re-probed — so
    // the two representations cannot disagree.  See gpu_capability_policy.h.
    GpuCapabilityProbe capability;
    // The status table's graphics-domain boundary is structural driver state,
    // not per-poll telemetry. Log it on first observation and on a boundary
    // transition only, so a 1 Hz refresh cannot flood the journal.
    int lastLoggedGraphicsDomainEnd;
    bool graphicsDomainBoundaryLogged;
    bool xbarProbeValid;
    unsigned int xbarSchemaStatus;
    // Repeat suppression for the per-refresh ClkDomains read; reset on rebind.
    gc_log_steady::Tracker xbarReadLog;
    // Repeat suppression for routine same-adapter re-selection without a
    // stored UUID (every client state poll); reset on rebind.
    gc_log_steady::Tracker reselectLog;
    // Repeat gate for passive-capture client-lock lines; per GPU, and
    // mutable because capture reads a const state.
    mutable NvapiClientLocksLogGate clientLocksLog;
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
    bool videoClkProbeValid;
    bool videoClkFreqReadbackValid;
    int videoClkFreqOffsetKhz;
    unsigned int videoClkMeasuredClockKhz;

    // Offset ranges (kHz for curve; MHz for clock domains). Memory values are
    // display/actual MHz: NVML reports effective MHz and the backend halves on
    // the way in (nvml_query_ranges), matching Windows.
    int curveOffsetMinKHz;
    int curveOffsetMaxKHz;
    bool curveOffsetRangeKnown;
    int gpuOffsetMinMHz, gpuOffsetMaxMHz;
    int memOffsetMinMHz, memOffsetMaxMHz;
    int offsetReadPstate;

    // Survives transaction cleanup after failed recovery; scoped to this GPU.
    unsigned int retainedTransitionCeilingMHz;
    // Set for one Apply: an earlier one failed and may have left curve offsets.
    bool curveInDoubt;

    // Power
    int powerLimitMinmW, powerLimitMaxmW, powerLimitDefaultmW, powerLimitCurrentmW;

    // Fan duty range the driver will actually honor (nvmlDeviceGetMinMaxFanSpeed).
    // A write below the minimum is silently clamped by the driver, so the range
    // has to be known before a manual duty can be verified — and before the UI
    // can advertise a percentage it cannot deliver.
    int fanMinPct, fanMaxPct;
    bool fanRangeKnown;
    unsigned int lastKnownFanCount;
    bool lastKnownFanCountValid;
    GpuAdapterInfo lastKnownFanCountGpu;
    // Curve mode re-asserts the duty every poll interval, so the manual-write
    // outcome is logged only on a transition (F-15-011).  A line per poll would
    // push several thousand identical entries an hour into the journal and bury
    // the failures that matter.
    int lastLoggedFanPercent;
    bool lastLoggedFanOk;
    bool fanWriteLogged;
};

// UUIDs a binding read are current reads only in the NVML session they were
// read in; once the shared session was replaced they are dropped, and only a
// new read proves a card again.
static inline bool linux_backend_expire_session_uuids(LinuxGpuState* g) {
    if (!g || !g->driver || g->uuidSession == g->driver->nvmlSessions) return false;
    const bool hadSelected = g->selectedAdapterIndex < g->adapterCount &&
        g->selectedAdapterIndex < MAX_GPU_ADAPTERS &&
        linux_gpu_uuid_valid(&g->adapterUuids[g->selectedAdapterIndex]);
    for (unsigned int i = 0; i < MAX_GPU_ADAPTERS; ++i) g->adapterUuids[i] = LinuxGpuUuid{};
    g->uuidSession = g->driver->nvmlSessions;
    if (hadSelected) ++g->identityChangeCount;
    return hadSelected;
}

// What a same-PCI recovery read: every enumerated device's UUID (a device
// discovery never listed may still report the selected card's UUID), the same
// reads by listed adapter row, and NVML's count before this recovery.
struct LinuxRecoveredUuids {
    LinuxGpuUuid read[MAX_GPU_ADAPTERS];
    LinuxGpuUuid listed[MAX_GPU_ADAPTERS];
    unsigned int reportedBefore;
    unsigned int observedCount;
    bool unmatchedDevice;
};

// A grown host is never judged as one GPU; only a full discovery, which
// rebuilds adapters[], may lower the count.
static inline LinuxRecoveredUuids linux_backend_recovery_begin(LinuxGpuState* g, unsigned int count) {
    LinuxRecoveredUuids seen = {};
    seen.reportedBefore = g->adapterReportedCount;
    if (count > g->adapterReportedCount) g->adapterReportedCount = count;
    return seen;
}

static inline void linux_backend_note_recovered_uuid(const LinuxGpuState* g, const GpuAdapterInfo& device,
    const LinuxGpuUuid& uuid, unsigned int index, LinuxRecoveredUuids* seen) {
    if (index < MAX_GPU_ADAPTERS) seen->read[index] = uuid;
    ++seen->observedCount;
    bool matchedRow = false;
    for (unsigned int k = 0; k < g->adapterCount && k < MAX_GPU_ADAPTERS; ++k) {
        if (linux_gpu_bdf_valid(&device) && linux_gpu_bdf_equal(&device, &g->adapters[k]) &&
            linux_gpu_same_pci_nonconflicting(&g->adapters[k], &device)) {
            seen->listed[k] = uuid;
            matchedRow = true;
        }
    }
    if (!matchedRow) seen->unmatchedDevice = true;
}

// A recovery that could not re-establish the selected card leaves stale
// session reads dropped and marks the inventory stale; on a multi-GPU host it
// revokes write identity so no write goes through the old handle.
static inline void linux_backend_recovery_unproven(LinuxGpuState* g) {
    const bool wasResolved = g->writeIdentityResolved;
    linux_backend_expire_session_uuids(g);
    g->recoveryInventoryStale = true;
    if (g->adapterCount > 1 || g->adapterReportedCount > 1) g->writeIdentityResolved = false;
    if (wasResolved && !g->writeIdentityResolved) ++g->identityChangeCount;
}

static inline const LinuxGpuUuid* linux_backend_selected_uuid(const LinuxGpuState* g) {
    return g && g->selectedAdapterIndex < g->adapterCount &&
        g->selectedAdapterIndex < MAX_GPU_ADAPTERS
        ? &g->adapterUuids[g->selectedAdapterIndex] : nullptr;
}

static inline bool linux_backend_uuid_matches_binding(const LinuxGpuState* g,
                                                      const LinuxGpuUuid* observed) {
    if (!g) return false;
    return linux_gpu_uuid_compatible(linux_backend_selected_uuid(g), observed) &&
        linux_gpu_uuid_compatible(&g->pinnedTransactionUuid, observed);
}

// Verifies the selected handle's live UUID (when readable) agrees with both
// the current session's cached reading and any transaction-pinned UUID. A
// positive contradiction revokes writeIdentityResolved immediately so no
// setter, rollback or commit touches a swapped card. A failed read contradicts
// nothing: `liveUuidUnreadable` reports it when a UUID is bound, for callers
// that count it as a failed poll.
static inline bool linux_backend_confirm_write_identity(LinuxGpuState* g,
                                                        char* err = nullptr,
                                                        size_t errSize = 0,
                                                        bool* liveUuidUnreadable = nullptr) {
    if (liveUuidUnreadable) *liveUuidUnreadable = false;
    if (!g || !g->writeIdentityResolved) {
        if (err && errSize) gc_strlcpy(err, errSize, "GPU write target is unavailable or not uniquely resolved");
        return false;
    }
    linux_backend_expire_session_uuids(g);
    const unsigned int sel = g->selectedAdapterIndex;
    const LinuxGpuUuid* cached = sel < g->adapterCount && sel < MAX_GPU_ADAPTERS
        ? &g->adapterUuids[sel] : nullptr;
    if (!linux_gpu_uuid_compatible(&g->pinnedTransactionUuid, cached)) {
        g->writeIdentityResolved = false;
        ++g->identityChangeCount;
        if (sel < MAX_GPU_ADAPTERS) g->adapterUuids[sel] = LinuxGpuUuid{};
        if (err && errSize) gc_strlcpy(err, errSize, "selected GPU physical identity contradicts the transaction binding");
        return false;
    }
    if (g->getUuid && g->nvmlDevice) {
        const LinuxGpuUuid fresh = linux_gpu_read_uuid(g->getUuid, g->nvmlDevice);
        if (!linux_backend_uuid_matches_binding(g, &fresh)) {
            g->writeIdentityResolved = false;
            ++g->identityChangeCount;
            if (sel < MAX_GPU_ADAPTERS) g->adapterUuids[sel] = LinuxGpuUuid{};
            if (err && errSize) gc_strlcpy(err, errSize, "selected GPU physical identity changed; refresh and retry");
            return false;
        }
        const bool hasBoundUuid = linux_gpu_uuid_valid(&g->pinnedTransactionUuid) ||
            (cached && linux_gpu_uuid_valid(cached));
        if (liveUuidUnreadable) *liveUuidUnreadable = hasBoundUuid && !linux_gpu_uuid_valid(&fresh);
        if (sel < g->adapterCount && sel < MAX_GPU_ADAPTERS && linux_gpu_uuid_valid(&fresh))
            g->adapterUuids[sel] = fresh;
    }
    return true;
}

struct ScopedLinuxTransactionUuid {
    LinuxGpuState* gpu;
    LinuxGpuUuid previous;
    ScopedLinuxTransactionUuid(LinuxGpuState* g, const LinuxGpuUuid* pinned)
        : gpu(g), previous(g ? g->pinnedTransactionUuid : LinuxGpuUuid{}) {
        if (gpu) gpu->pinnedTransactionUuid = pinned ? *pinned : LinuxGpuUuid{};
    }
    ~ScopedLinuxTransactionUuid() {
        if (gpu) gpu->pinnedTransactionUuid = previous;
    }
};

// Incomplete or stale discovery (including any adapter lacking PCI identity)
// must never record ADVISORY, which would let a later boot follow the model
// onto a previously unopened or unidentified twin.
static inline GpuLocationRole linux_gpu_selection_location_role(
    const LinuxGpuState& gpu, const GpuAdapterInfo* target) {
    if (gpu.adapterReportedCount > gpu.adapterCount || gpu.recoveryInventoryStale)
        return GPU_LOCATION_ROLE_REQUIRED;
    for (unsigned int i = 0; i < gpu.adapterCount && i < MAX_GPU_ADAPTERS; ++i)
        if (!gpu.adapters[i].valid || !gpu.adapters[i].pciInfoValid)
            return GPU_LOCATION_ROLE_REQUIRED;
    return linux_gpu_location_role_for_selection(target, gpu.adapters, gpu.adapterCount);
}

// After a successful recovery every other row becomes exactly what recovery
// read (absent when unread). On a host with several GPUs the selected card is
// proven only by a UUID that no other device recovery read reports; a card
// that had a UUID loses its write identity without that proof, and a host that
// only now shows several GPUs always does (its single-GPU binding never named
// the card by UUID), until a full rebind (every write path, preflight
// included, checks it). Any unmatched device or count mismatch marks the
// cached inventory stale so absence proof stays disabled until full discovery.
static inline void linux_backend_adopt_recovered_uuids(LinuxGpuState* g, const LinuxRecoveredUuids* seen,
                                                       int match, bool hadUuid,
                                                       unsigned int enumeratedCount = 0,
                                                       const LinuxGpuUuid* priorUuid = nullptr) {
    const bool wasResolved = g->writeIdentityResolved;
    const unsigned int sel = g->selectedAdapterIndex;
    for (unsigned int i = 0; i < MAX_GPU_ADAPTERS; ++i)
        if (i != sel) g->adapterUuids[i] = seen->listed[i];
    if (seen->unmatchedDevice ||
        (enumeratedCount > 0 && (seen->observedCount != enumeratedCount || enumeratedCount != g->adapterCount)))
        g->recoveryInventoryStale = true;
    const LinuxGpuUuid* selectedUuid = sel < MAX_GPU_ADAPTERS ? &g->adapterUuids[sel] : nullptr;
    if (!linux_gpu_uuid_compatible(&g->pinnedTransactionUuid, selectedUuid)) {
        g->writeIdentityResolved = false;
        ++g->identityChangeCount;
        if (sel < MAX_GPU_ADAPTERS) g->adapterUuids[sel] = LinuxGpuUuid{};
        return;
    }
    bool proven = selectedUuid && linux_gpu_uuid_valid(selectedUuid);
    for (unsigned int j = 0; proven && j < MAX_GPU_ADAPTERS; ++j)
        proven = (int)j == match || !linux_gpu_uuid_valid(&seen->read[j]) ||
            strcmp(seen->read[j].text, g->adapterUuids[sel].text) != 0;
    const bool several = g->adapterCount > 1 || g->adapterReportedCount > 1;
    const bool wasSeveral = g->adapterCount > 1 || seen->reportedBefore > 1;
    const bool hasUuid = hadUuid || (selectedUuid && linux_gpu_uuid_valid(selectedUuid));
    if (several && (!wasSeveral || (hasUuid && !proven))) g->writeIdentityResolved = false;
    const bool lostOrChanged = hadUuid &&
        (!selectedUuid || !linux_gpu_uuid_valid(selectedUuid) ||
         (priorUuid && linux_gpu_uuid_valid(priorUuid) && strcmp(priorUuid->text, selectedUuid->text) != 0));
    if ((wasResolved && !g->writeIdentityResolved) || lostOrChanged) ++g->identityChangeCount;
}
static inline bool linux_backend_recovery_binding_matches(const LinuxGpuState* before, const LinuxGpuState* after) {
    if (!before || !after) return false;
    const LinuxGpuUuid* const oldUuid = linux_backend_selected_uuid(before);
    const LinuxGpuUuid* const newUuid = linux_backend_selected_uuid(after);
    if (oldUuid && newUuid && linux_gpu_uuid_valid(oldUuid) && linux_gpu_uuid_valid(newUuid))
        return strcmp(oldUuid->text, newUuid->text) == 0;
    return linux_gpu_identity_matches(&before->selectedGpu, &after->selectedGpu);
}
// The fan count an emergency handback falls back on while the driver cannot say.
static inline void linux_backend_note_fan_count(LinuxGpuState* g, unsigned int count) {
    g->lastKnownFanCount = count;
    g->lastKnownFanCountValid = true;
    g->lastKnownFanCountGpu = g->selectedGpu;
}
static inline void linux_backend_preserve_same_gpu_log_state(const LinuxGpuState* before, LinuxGpuState* after) {
    if (!before || !after) return;
    after->identityChangeCount += before->identityChangeCount;
    const LinuxGpuUuid* oldUuid = linux_backend_selected_uuid(before);
    const LinuxGpuUuid* newUuid = linux_backend_selected_uuid(after);
    if (linux_gpu_uuid_valid(oldUuid) &&
        (!newUuid || !linux_gpu_uuid_valid(newUuid) || strcmp(oldUuid->text, newUuid->text) != 0))
        ++after->identityChangeCount;
    if (!before->selectedGpu.valid || !after->selectedGpu.valid) return;
    if (linux_backend_recovery_binding_matches(before, after)) {
        after->clientLocksLog = before->clientLocksLog;
        after->retainedTransitionCeilingMHz = before->retainedTransitionCeilingMHz;
        after->lastObservedFanCount = before->lastObservedFanCount;
        if (!after->lastKnownFanCountValid && before->lastKnownFanCountValid) {
            linux_backend_note_fan_count(after, before->lastKnownFanCount);
        }
        after->ownedFanCount = before->ownedFanCount;
        after->persistedOwnedFanCount = before->persistedOwnedFanCount;
        after->fanOwnershipMarkerActive = before->fanOwnershipMarkerActive;
        after->memoryControlSurfaces = before->memoryControlSurfaces;
        after->observedWritableMemSurfaces |= before->observedWritableMemSurfaces;
        after->vfEverObserved = after->vfEverObserved || before->vfEverObserved;
    }
}

// Matches service_snapshot_topology_signature() bit-for-bit against the live
// backend VF curve and selected adapter, without allocating a ServiceSnapshot.
static inline gc_u64 linux_backend_topology_signature(const LinuxGpuState* g) {
    if (!g || !g->vfSnapshotFresh || g->numPopulated <= 0) return 0;
    gc_u64 hash = 1469598103934665603ULL;
    if (g->selectedAdapterIndex < g->adapterCount &&
        g->selectedAdapterIndex < MAX_GPU_ADAPTERS) {
        const GpuAdapterInfo* gpu = &g->selectedGpu;
        hash = service_state_hash_u32(hash, gpu->deviceId);
        hash = service_state_hash_u32(hash, gpu->subSystemId);
        hash = service_state_hash_u32(hash, gpu->pciRevisionId);
        hash = service_state_hash_u32(hash, gpu->extDeviceId);
        hash = service_state_hash_u32(hash, gpu->pciDomain);
        hash = service_state_hash_u32(hash, gpu->pciBus);
        hash = service_state_hash_u32(hash, gpu->pciDevice);
        hash = service_state_hash_u32(hash, gpu->pciFunction);
    }
    hash = service_state_hash_u32(hash, (gc_u32)g->numPopulated);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        bool populated = g->curve[i].freq_kHz != 0;
        hash = service_state_hash_u32(hash, populated ? 1u : 0u);
        if (populated) {
            hash = service_state_hash_u32(hash, (gc_u32)i);
            hash = service_state_hash_u32(hash, g->curve[i].volt_uV);
        }
    }
    return hash ? hash : 1;
}

// Whether cached adapter inventory is incomplete or ambiguous (stale recovery,
// unenumerated devices, missing PCI identity, or missing/duplicate UUIDs when
// the driver exposes nvmlDeviceGetUUID) so an explicit Refresh should re-probe.
static inline bool linux_backend_inventory_incomplete(const LinuxGpuState* g) {
    if (!g || !g->nvmlReady) return false;
    if (g->recoveryInventoryStale || g->adapterReportedCount > g->adapterCount ||
        g->adapterCount == 0)
        return true;
    const unsigned int count = g->adapterCount < MAX_GPU_ADAPTERS ? g->adapterCount : MAX_GPU_ADAPTERS;
    for (unsigned int i = 0; i < count; ++i) {
        if (!g->adapters[i].valid || !g->adapters[i].pciInfoValid) return true;
        if (!g->getUuid) continue;
        if (!linux_gpu_uuid_valid(&g->adapterUuids[i])) return true;
        for (unsigned int j = 0; j < i; ++j) {
            if (linux_gpu_uuid_valid(&g->adapterUuids[j]) &&
                strcmp(g->adapterUuids[j].text, g->adapterUuids[i].text) == 0)
                return true;
        }
    }
    return false;
}

bool linux_backend_capture_current(const LinuxGpuState* gpu, gc_u64 generation, gc_u32 domains,
    const DesiredSettings* ownedFan, HardwareCaptureObservation* output, char* why, size_t size);

struct LinuxResetMemoryPreimage {
    unsigned int validMask;
    int p0MHz;
    int globalMHz;
};

struct LinuxHardwareSnapshot {
    GraphicsScalarPreimage graphicsPreimage;
    bool valid;
    gc_u32 availableMutationDomains;
    bool gpuOffsetValid;
    bool memOffsetValid;
    bool powerValid;
    bool curveValid;
    bool fanValid;
    bool xbarValid;
    bool sysClkValid;
    bool videoClkValid;
    int gpuOffsetMHz;
    bool gpuOffsetExact;
    gc_u32 gpuOffsetSurface;
    HardwareCaptureComposition composition;
    // Display/actual MHz (NVML effective MHz halved at capture, as on Windows).
    int memOffsetMHz;
    // The exact control preserves odd effective values across rollback.
    bool memOffsetExact;
    gc_u32 memOffsetSurface;
    int memOffsetEffectiveMHz;
    LinuxResetMemoryPreimage resetMemory;
    unsigned int verifyOnlyMemoryMask;
    gc_u32 memoryControlSurfaces;
    unsigned int powerLimitmW;
    unsigned int powerDefaultmW;
    int xbarOffsetKhz;
    int xbarMsvddOffsetUv;
    int sysClkOffsetKhz;
    int videoClkOffsetKhz;
    int curveOffsets[VF_NUM_POINTS];
    gc_i64 curveOffsetsHz[VF_NUM_POINTS];
    bool curveOffsetsExact;
    bool curveMask[VF_NUM_POINTS];
    bool curvePopulated[VF_NUM_POINTS];
    unsigned int curveVoltages[VF_NUM_POINTS];
    bool curveTopologyCaptured;
    unsigned int fanCount;
    // The driver answered nvmlDeviceGetNumFans (fanCount is its answer).  Zero
    // fans with this set is positive evidence the platform owns cooling and
    // classifies the fan domain ABSENT, exactly like the Windows probe.
    bool fanCountReported;
    unsigned int fanPolicy[MAX_GPU_FANS];
    // The *intended* duty per fan, not the measured one.  Rollback has to
    // restore what the driver was told to hold; restoring a measured 0% from a
    // stopped fan would strand the GPU at a duty nobody asked for.
    unsigned int fanTargetPercent[MAX_GPU_FANS];
    bool fanTargetKnown[MAX_GPU_FANS];
};

// fan_request_policy.h on Linux.  "Fans reported" is the driver's fan COUNT,
// not fanValid: a fan whose policy read failed is still a fan and keeps the
// ordinary refusal ("fan state cannot be snapshotted safely").  The capability
// is the one capture derived alongside availableMutationDomains.
static inline FanRequestDisposition linux_fan_request_disposition(
    const DesiredSettings* d, unsigned int reportedFanCount,
    const GpuCapabilityProbe* capability) {
    if (!d) return FAN_REQUEST_NOT_OWNED;
    return fan_request_disposition(d->hasFan != 0, d->fanMode, d->fanAuto != 0,
        reportedFanCount > 0,
        gpu_capability_domain_is_missing(
            gpu_capability_get(capability, SERVICE_MUTATION_DOMAIN_FAN)));
}

struct LinuxBackendRefreshResult {
    bool nvmlReady;
    bool vfFresh;
    ServiceGpuHealth health;
};
bool linux_backend_capture_apply_snapshot(LinuxGpuState* g, const DesiredSettings* d,
    LinuxHardwareSnapshot* snapshot, char* err, size_t errSize,
    const DesiredSettings* previous = nullptr, const DesiredSettings* committed = nullptr);

// Ownership plan supplied by the daemon to Reset:
// - requiredOwnedDomains: every non-inert domain owned by active intent, the
//   settled journal, or a committed fan marker; MUST be available and verified
//   on BOTH full Reset and limited owned-control Reset.
// - allowOwnedOnlyFallback: true only for a settled ACTIVE journal (!uncertain,
//   no named graphics recovery) when full Reset preflight is unavailable.
// - verifiedEmptyRelease: true only when a settled ACTIVE journal owns zero
//   non-inert hardware controls (e.g. board-default power without power surface
//   or Auto fan on a fanless GPU).
// - forceOwnedOnly: true when the client requested SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY.
// - expectedTopologySignature: client-attached VF topology signature to re-verify
//   against the fresh pre-write curve after PREPARED (0 means unattached / no-VF).
// - requiredMemorySurfaces: bitmask of NVML memory surfaces (P0/GLOBAL)
//   previously written to this GPU; Reset must capture and zero every required
//   surface instead of silently treating sustained unavailability as absent.
struct LinuxResetOwnershipPlan {
    gc_u32 requiredOwnedDomains;
    bool allowOwnedOnlyFallback;
    bool verifiedEmptyRelease;
    bool forceOwnedOnly;
    gc_u64 expectedTopologySignature;
    gc_u32 requiredMemorySurfaces;
};

bool linux_backend_capture_reset_snapshot(LinuxGpuState* g, const DesiredSettings* previous,
    LinuxHardwareSnapshot* snapshot, char* err, size_t errSize,
    LinuxResetOwnershipPlan plan = {});

// Open the process-wide driver libraries in `driver` if needed, enumerate,
// and bind `g` to the selected GPU.  On success the curve, masks and ranges
// are read.  Returns false + message on failure (no driver, no GPU, etc.).
// `driver` must outlive `g`; `g` never releases it.
bool linux_backend_init(LinuxGpuState* g, LinuxDriverContext* driver,
                        const GpuAdapterInfo* target,
                        char* err, size_t errSize,
                        GpuLocationRole role = GPU_LOCATION_ROLE_UNRECORDED,
                        const LinuxGpuUuid* uuid = nullptr);
// Releases only per-GPU state; the driver context stays open for its owner.
void linux_backend_shutdown(LinuxGpuState* g);

// Rebind `g` to `target` (fast-pathing when `g` already holds that exact GPU).
// `g` must already carry a live LinuxDriverContext* from a prior
// linux_backend_init() call (even a failed one); a freshly zeroed or shut-down
// state has no driver context and fails closed.
bool linux_backend_select_target(LinuxGpuState* g, const GpuAdapterInfo* target,
                                 char* err, size_t errSize,
                                 GpuLocationRole role = GPU_LOCATION_ROLE_UNRECORDED,
                                 const LinuxGpuUuid* uuid = nullptr,
                                 LinuxGpuUuidVerdict* uuidVerdict = nullptr);
bool linux_backend_capture_snapshot(LinuxGpuState* g, LinuxHardwareSnapshot* snapshot,
                                    char* err, size_t errSize);
// `ceiling` is the transaction whose phases are being undone; a rollback after
// a failed commit passes the same value the apply/reset just used.
bool linux_backend_restore_snapshot(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                    const LinuxHardwareSnapshot* snapshot,
                                    unsigned int phaseMask, char* err, size_t errSize);

// Refresh the live curve + offsets + ranges from the driver.
LinuxBackendRefreshResult linux_backend_refresh(LinuxGpuState* g);
// Re-probe incomplete adapter inventory (UUIDs / stale recovery / missing PCI
// metadata) on an explicit user Refresh without weakening identity invariants.
bool linux_backend_refresh_inventory(LinuxGpuState* g, char* err, size_t errSize);

// Sanity-check the VF curve read so a struct-layout / ABI mismatch on a new
// driver/arch can't be mistaken for real data (and can't drive garbage writes).
// Returns false + a reason when the read looks implausible.
bool linux_backend_curve_plausible(const LinuxGpuState* g, char* why, size_t whySize);

// Read-only validation that exercises every NVAPI/NVML struct used by apply —
// including the CONTROL struct that writes use (read via getControl, without
// writing) — and the curve plausibility check.  Safe to run on any GPU; it does
// not modify GPU state.  Intended as an arm64/driver pre-flight.  Writes a report
// to `out` (stdout when null) and returns true when the apply path should work.
bool linux_backend_self_test(LinuxGpuState* g, FILE* out);

// Standalone read-only raw clock-domain capture; initializes and releases its
// own backend. Unknown layouts are captured, never enabled for tuning.
int linux_backend_clk_domain_dump(const GpuAdapterInfo* target, FILE* out);

// Apply a desired settings request (validated by the caller).  Mirrors the
// Windows apply_desired_settings_service() ordering: reset baseline (optional),
// GPU clock offset, memory clock offset, power limit, VF curve, locked clocks,
// fan.  For a VF-domain replacement, previousIntent and committedIntent let
// the transaction release points that are no longer owned.  Startup replay
// passes no previous intent.  Writes a human-readable summary to `result`.
// `ceiling` is reset on entry and left describing this transaction, for a
// later linux_backend_restore_snapshot() of the same operation.
LinuxMutationResult linux_backend_apply(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* d,
                                        const DesiredSettings* previousIntent,
                                        const DesiredSettings* committedIntent,
                                        char* result, size_t resultSize,
                                        const LinuxHardwareSnapshot* rollbackSnapshot = nullptr);

// Reset OC/UV to driver defaults (curve offsets 0, clock offsets 0, power
// default, locked clocks released, fan auto). Every non-inert owned domain in
// `plan` must be proven available and reset; when full Reset preflight is
// unavailable (or forceOwnedOnly is set), settled ACTIVE records may verify
// and release strictly their owned controls. When `rollbackSnapshot` is
// supplied, Reset refuses to execute any phase lacking a rollback preimage.
LinuxMutationResult linux_backend_reset(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* previous,
                                        char* result, size_t resultSize,
                                        LinuxResetOwnershipPlan plan = {},
                                        const LinuxHardwareSnapshot* rollbackSnapshot = nullptr);
#include "fan_emergency_handback_policy.h"
bool linux_backend_set_curve_fan_percent(LinuxGpuState* g, unsigned int percent);
bool linux_backend_set_fan_auto(LinuxGpuState* g);
bool linux_backend_emergency_fan_handback(LinuxGpuState* g, FanEmergencyHandbackReport* reportOut);
bool linux_backend_fans_are_auto(LinuxGpuState* g);
// Whether a committed FIXED duty is still what every fan holds
// (fan_fixed_maintenance_policy.h).  Read-only.
FanFixedMaintenanceDecision linux_backend_fixed_fan_check(LinuxGpuState* g,
                                                          int requestedPercent);
// One stall-check sample per fan (policy, intent, tach, measured duty, each
// with whether its getter answered).  Returns false when the fan count itself
// is unreadable.  Read-only.
bool linux_backend_fan_stall_sample(LinuxGpuState* g, FanStallFanSample* samples,
                                    unsigned int* fanCountOut);

#endif // GREEN_CURVE_LINUX_BACKEND_H
