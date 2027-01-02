// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "nvml_adapter_uuid_policy.h"  // the v42 adapter UUID inventory

struct ImmutablePublishedServiceState {
    ServiceStateEnvelope state;
    ServiceSnapshot snapshot;
    DesiredSettings desired;
    ControlState controlState;
};

static SRWLOCK g_servicePublishedStateLock = SRWLOCK_INIT;
static ImmutablePublishedServiceState g_servicePublishedState = {};

static bool service_initialize_state_identity() {
#ifdef _WIN32
    gc_u64 instanceId = 0;
    for (int attempt = 0; attempt < 4 && instanceId == 0; ++attempt) {
        if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&instanceId),
                sizeof(instanceId), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
            instanceId = 0;
            break;
        }
    }
    if (!instanceId) return false;
    g_serviceInstanceId = instanceId;
    InterlockedExchange64(&g_serviceStateRevision, 0);
    InterlockedExchange64(&g_serviceGpuGeneration, 1);
    InterlockedExchange(&g_serviceGpuPhase, SERVICE_GPU_PHASE_STARTING);
    AcquireSRWLockExclusive(&g_servicePublishedStateLock);
    memset(&g_servicePublishedState, 0, sizeof(g_servicePublishedState));
    g_servicePublishedState.state.serviceInstanceId = instanceId;
    g_servicePublishedState.state.gpuGeneration = 1;
    g_servicePublishedState.state.gpuPhase = SERVICE_GPU_PHASE_STARTING;
    ReleaseSRWLockExclusive(&g_servicePublishedStateLock);
    return true;
#else
    return false;
#endif
}

static void service_publish_gpu_phase(ServiceGpuPhase phase,
    bool advanceGeneration, const char* reason) {
    AcquireSRWLockExclusive(&g_servicePublishedStateLock);
    if (advanceGeneration) InterlockedIncrement64(&g_serviceGpuGeneration);
    LONG previous = InterlockedExchange(&g_serviceGpuPhase, (LONG)phase);
    gc_u64 revision = (gc_u64)InterlockedIncrement64(
        &g_serviceStateRevision);
    gc_u64 generation = (gc_u64)InterlockedCompareExchange64(
        &g_serviceGpuGeneration, 0, 0);
    g_servicePublishedState.state.serviceInstanceId = g_serviceInstanceId;
    g_servicePublishedState.state.stateRevision = revision;
    g_servicePublishedState.state.gpuGeneration = generation;
    g_servicePublishedState.state.gpuPhase = (gc_u32)phase;
    // The selected card's v42 summary carries the same phase as its envelope.
    ServiceSnapshot& published = g_servicePublishedState.snapshot;
    if (published.selectedAdapterIndex < published.adapterCount &&
        published.selectedAdapterIndex < MAX_GPU_ADAPTERS &&
        (published.adapterSummaries[published.selectedAdapterIndex].flags & SERVICE_ADAPTER_RUNTIME))
        published.adapterSummaries[published.selectedAdapterIndex].gpuPhase = (gc_u32)phase;
    if (phase != SERVICE_GPU_PHASE_READY) {
        g_servicePublishedState.state.validSections &=
            SERVICE_STATE_SECTION_ADAPTER_IDENTITY |
            SERVICE_STATE_SECTION_ACTIVE_INTENT;
        g_servicePublishedState.state.topologySignature = 0;
        g_servicePublishedState.snapshot.initialized = false;
        g_servicePublishedState.snapshot.loaded = false;
        g_servicePublishedState.controlState.valid = false;
    }
    ReleaseSRWLockExclusive(&g_servicePublishedStateLock);
    if (previous != (LONG)phase || advanceGeneration) {
        debug_log("service state: phase %ld -> %u instance=%llu gpuGeneration=%llu (%s)\n",
            (long)previous, (unsigned int)phase,
            (unsigned long long)g_serviceInstanceId,
            (unsigned long long)InterlockedCompareExchange64(
                &g_serviceGpuGeneration, 0, 0),
            reason && reason[0] ? reason : "state transition");
    }
}

static GpuAdapterInfo g_servicePublishedSelectedGpu = {};
static bool g_servicePublishedSelectedGpuObserved = false;
static volatile LONG g_servicePublishedSelectedGpuAuthority = 0;

static bool service_gpu_identity_equal(const GpuAdapterInfo* a,
    const GpuAdapterInfo* b) {
    if (!a || !b || !a->valid || !b->valid) return false;
    return a->deviceId == b->deviceId &&
        a->subSystemId == b->subSystemId &&
        a->pciRevisionId == b->pciRevisionId &&
        a->extDeviceId == b->extDeviceId &&
        a->pciDomain == b->pciDomain && a->pciBus == b->pciBus &&
        a->pciDevice == b->pciDevice &&
        a->pciFunction == b->pciFunction;
}

static void service_mark_selected_gpu_authority_lost(
    ServiceGpuPhase phase, const char* reason) {
    InterlockedExchange(&g_servicePublishedSelectedGpuAuthority, 0);
    service_publish_gpu_phase(phase, true, reason);
}

static void service_mark_selected_gpu_recovering(const char* reason) {
    bool authorityWasLive = InterlockedExchange(
        &g_servicePublishedSelectedGpuAuthority, 0) != 0;
    service_publish_gpu_phase(SERVICE_GPU_PHASE_RECOVERING,
        authorityWasLive, reason);
}

static ServiceGpuPhase service_effective_gpu_phase_locked() {
    ServiceGpuPhase phase = (ServiceGpuPhase)InterlockedCompareExchange(
        &g_serviceGpuPhase, 0, 0);
    if (InterlockedExchangeAdd(&g_serviceReapplyInProgress, 0) != 0)
        return SERVICE_GPU_PHASE_REAPPLYING;
    if (g_serviceControlledRecoveryValidated ||
        InterlockedExchangeAdd(&g_serviceRestartPreparing, 0) != 0 ||
        InterlockedExchangeAdd(&g_serviceRestartRequested, 0) != 0) {
        return SERVICE_GPU_PHASE_RECOVERING;
    }
    if (phase == SERVICE_GPU_PHASE_READY && (!g_app.loaded || !g_app.gpuHandle))
        return SERVICE_GPU_PHASE_DEGRADED;
    return phase;
}

// Build one complete version locally, then atomically replace the immutable
// published version. Readers copy exactly one version; no response can combine
// topology, controls, intent, or phase from different publications.
// Protocol v42 adapter summaries (service_adapter_summary.h), stamped with the
// final phase of this same publication. The service runs the selected GPU;
// each adapter's UUID comes from the identity-bound NVML inventory
// (nvml_refresh_adapter_uuids). Caller holds g_appLock.
static void service_publish_adapter_summaries_locked(ServiceSnapshot& snapshot, gc_u32 phase) {
    const unsigned int count = snapshot.adapterCount < MAX_GPU_ADAPTERS
        ? snapshot.adapterCount : MAX_GPU_ADAPTERS;
    ServiceGpuUuid uuids[MAX_GPU_ADAPTERS] = {};
    const int served = g_app.selectedGpuIdentityValid && snapshot.selectedAdapterIndex < count
        ? (int)snapshot.selectedAdapterIndex : -1;
    for (unsigned int i = 0; i < count; ++i)
        if (nvml_adapter_uuid_identity_equal(g_app.adapterNvmlUuidIdentity[i], snapshot.adapters[i]))
            memcpy(uuids[i].bytes, g_app.adapterNvmlUuid[i], sizeof(uuids[i].bytes));
    ServiceAdapterSummaryInputs in = {};
    in.uuids = uuids;
    in.count = count;
    // The owner identity may predate NVML's location enrichment of the
    // selected adapter: match by PCI identity (BDF only where both carry it),
    // and only a unique match counts.
    in.ownerIndex = -1;
    for (unsigned int i = 0; g_serviceHasActiveDesired && i < count; ++i)
        if (gpu_adapter_has_same_pci_identity(&g_serviceActiveDesiredGpu, &snapshot.adapters[i]))
            in.ownerIndex = in.ownerIndex == -1 ? (int)i : -2;
    if (in.ownerIndex < 0) in.ownerIndex = -1;
    in.servedIndex = served;
    // Not published on Windows yet: its crash handback worker is not tied to a
    // summary entry, so a clear flag here does not prove nothing is pending.
    in.fanHandbackIndex = -1;
    in.fanOwned = snapshot.fanCurveRuntimeActive || snapshot.fanFixedRuntimeActive;
    in.fanFault = snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE;
    in.gpuPhase = phase;
    in.healthReason = snapshot.health.reason;
    in.autoRestoreLockoutReason = snapshot.autoRestoreLockoutReason;
    in.activeProfileSource = snapshot.activeProfileSource;
    in.activeProfileSlot = snapshot.activeProfileSlot;
    const unsigned int withheld = service_adapter_summaries_build(in, snapshot.adapterSummaries);
    static unsigned int lastWithheld = 0;
    if (withheld != lastWithheld) {
        debug_log("service adapters: %u shared UUID(s) withheld; owner=%d served=%d\n",
            withheld, in.ownerIndex, in.servedIndex);
        lastWithheld = withheld;
    }
}

static void populate_service_state_response(ServiceResponse* response) {
    if (!response) return;
    DWORD snapshotLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    service_auto_restore_is_locked_out(&snapshotLockoutReason);

    ImmutablePublishedServiceState candidate = {};
    EnterCriticalSection(&g_appLock);
    populate_service_snapshot_locked(&candidate.snapshot, snapshotLockoutReason);
    populate_control_state_locked(&candidate.controlState);
    if (g_serviceHasActiveDesired) candidate.desired = g_serviceActiveDesired;
    AcquireSRWLockExclusive(&g_servicePublishedStateLock);

    ServiceStateEnvelope& state = candidate.state;
    state.serviceInstanceId = g_serviceInstanceId;
    ServiceGpuPhase effectivePhase = service_effective_gpu_phase_locked();
    if (g_servicePublishedState.state.gpuPhase == SERVICE_GPU_PHASE_READY &&
        effectivePhase != SERVICE_GPU_PHASE_READY) {
        InterlockedIncrement64(&g_serviceGpuGeneration);
        InterlockedExchange(&g_serviceGpuPhase, (LONG)effectivePhase);
        debug_log("service state: READY authority lost while publishing response; gpuGeneration=%llu phase=%u\n",
            (unsigned long long)InterlockedCompareExchange64(
                &g_serviceGpuGeneration, 0, 0),
            (unsigned int)effectivePhase);
    }
    state.gpuGeneration = (gc_u64)InterlockedCompareExchange64(
        &g_serviceGpuGeneration, 0, 0);
    state.gpuPhase = (gc_u32)effectivePhase;
    state.activeDesiredValid = g_serviceHasActiveDesired;
    state.controlRevision = service_control_revision_locked();
    state.unverifiedDomains = service_unverified_domains_locked();
    state.validSections = SERVICE_STATE_SECTION_ACTIVE_INTENT;

    bool adapterValid = candidate.snapshot.adapterCount > 0 &&
        candidate.snapshot.selectedAdapterIndex < candidate.snapshot.adapterCount &&
        candidate.snapshot.selectedAdapterIndex < MAX_GPU_ADAPTERS &&
        candidate.snapshot.adapters[candidate.snapshot.selectedAdapterIndex].valid;
    if (adapterValid) {
        const GpuAdapterInfo& selected = candidate.snapshot.adapters[
            candidate.snapshot.selectedAdapterIndex];
        if (g_servicePublishedSelectedGpuObserved &&
            !service_gpu_identity_equal(&g_servicePublishedSelectedGpu, &selected)) {
            InterlockedIncrement64(&g_serviceGpuGeneration);
            debug_log("service state: authoritative selected GPU identity changed; gpuGeneration=%llu\n",
                (unsigned long long)InterlockedCompareExchange64(
                    &g_serviceGpuGeneration, 0, 0));
        }
        g_servicePublishedSelectedGpu = selected;
        g_servicePublishedSelectedGpuObserved = true;
        // A cached selected identity remains useful while the device is
        // missing/recovering, but it is not live hardware authority.  Restoring
        // this flag from a non-READY response would make the later arrival look
        // like a missed removal and advance the generation a second time.
        InterlockedExchange(&g_servicePublishedSelectedGpuAuthority,
            state.gpuPhase == SERVICE_GPU_PHASE_READY ? 1 : 0);
        state.validSections |= SERVICE_STATE_SECTION_ADAPTER_IDENTITY;
    } else {
        bool hadIdentityAuthority = InterlockedExchange(
            &g_servicePublishedSelectedGpuAuthority, 0) != 0;
        if (hadIdentityAuthority ||
            state.gpuPhase == SERVICE_GPU_PHASE_READY) {
            InterlockedIncrement64(&g_serviceGpuGeneration);
            debug_log("service state: authoritative selected GPU identity became unavailable; gpuGeneration=%llu\n",
                (unsigned long long)InterlockedCompareExchange64(
                    &g_serviceGpuGeneration, 0, 0));
        }
        if (state.gpuPhase == SERVICE_GPU_PHASE_READY) {
            state.gpuPhase = SERVICE_GPU_PHASE_DEGRADED;
            InterlockedExchange(&g_serviceGpuPhase,
                SERVICE_GPU_PHASE_DEGRADED);
        }
    }
    state.gpuGeneration = (gc_u64)InterlockedCompareExchange64(
        &g_serviceGpuGeneration, 0, 0);
    if (state.gpuPhase == SERVICE_GPU_PHASE_READY && candidate.snapshot.loaded) {
        state.validSections |= SERVICE_STATE_SECTION_CURVE_TOPOLOGY |
            SERVICE_STATE_SECTION_FAN_TELEMETRY;
        if (candidate.controlState.valid)
            state.validSections |= SERVICE_STATE_SECTION_APPLIED_CONTROLS;
    }
    if ((state.validSections & SERVICE_STATE_SECTION_CURVE_TOPOLOGY) != 0)
        state.topologySignature =
            service_snapshot_topology_signature(&candidate.snapshot);
    service_publish_adapter_summaries_locked(candidate.snapshot, state.gpuPhase);
    state.stateRevision = (gc_u64)InterlockedIncrement64(
        &g_serviceStateRevision);
    g_servicePublishedState = candidate;
    response->state = g_servicePublishedState.state;
    response->snapshot = g_servicePublishedState.snapshot;
    response->desired = g_servicePublishedState.desired;
    response->controlState = g_servicePublishedState.controlState;
    // Every read builds an envelope and every build bumps the revision, so the
    // revision is the tracked value, not part of the key: the key is what a
    // reader acts on (debug_log_steady_state_policy.h).  Decided under the
    // publication lock, which serializes the static tracker; logged after.
    static gc_log_steady::Tracker s_envelopeLog = {};
    char key[192] = {};
    StringCchPrintfA(key, ARRAY_COUNT(key),
        "instance=%llu gpuGeneration=%llu phase=%u valid=0x%02X topology=%llu desired=%d notInForce=0x%x",
        (unsigned long long)response->state.serviceInstanceId,
        (unsigned long long)response->state.gpuGeneration,
        // Explicit width: gc_u32 is `unsigned long`, 64-bit on MinGW/LP64 and
        // 32-bit on clang-cl/LLP64, and the value is a small enum.
        (unsigned int)response->state.gpuPhase,
        (unsigned int)response->state.validSections,
        (unsigned long long)response->state.topologySignature,
        response->state.activeDesiredValid ? 1 : 0,
        (unsigned int)response->state.unverifiedDomains);
    gc_log_steady::Decision logDecision = gc_log_steady::observe(
        &s_envelopeLog, key, GetTickCount64(),
        (unsigned long long)response->state.stateRevision, g_debug_log_verbose);
    ReleaseSRWLockExclusive(&g_servicePublishedStateLock);
    LeaveCriticalSection(&g_appLock);

    if (gc_log_steady::wants_summary(logDecision)) {
        char window[128] = {};
        gc_log_steady::format_window(window, sizeof(window),
            logDecision.pending, "revision");
        debug_log("service envelope: steady %s %s\n",
            logDecision.action == gc_log_steady::LOG_CHANGE
                ? "(previous state)" : key, window);
    }
    if (gc_log_steady::wants_full_line(logDecision)) {
        debug_log("service envelope: %s revision=%llu\n", key,
            (unsigned long long)response->state.stateRevision);
    }
}

static bool service_mutation_preconditions_match(const ServiceRequest* request,
    char* err, size_t errSize) {
    if (!request) return false;
    bool any = request->expectedServiceInstanceId ||
        request->expectedGpuGeneration || request->expectedTopologySignature;
    if (!any) return true;
    if (!request->expectedServiceInstanceId ||
        !request->expectedGpuGeneration ||
        (!request->expectedTopologySignature && !request->expectedControlFingerprint)) {
        set_message(err, errSize,
            "Mutation has an incomplete reconnect-safety precondition");
        return false;
    }

    gc_u64 currentGeneration = (gc_u64)InterlockedCompareExchange64(
        &g_serviceGpuGeneration, 0, 0);
    if (request->expectedServiceInstanceId != g_serviceInstanceId ||
        request->expectedGpuGeneration != currentGeneration) {
        set_message(err, errSize,
            "GPU state changed while the operation was queued; refresh and retry");
        return false;
    }

    ImmutablePublishedServiceState published = {};
    AcquireSRWLockShared(&g_servicePublishedStateLock);
    published = g_servicePublishedState;
    ReleaseSRWLockShared(&g_servicePublishedStateLock);
    bool selectedIdentityMatches = false;
    if (request->targetGpu.valid && published.snapshot.adapterCount > 0 &&
        published.snapshot.selectedAdapterIndex <
            published.snapshot.adapterCount &&
        published.snapshot.selectedAdapterIndex < MAX_GPU_ADAPTERS) {
        const GpuAdapterInfo& selected =
            published.snapshot.adapters[
                published.snapshot.selectedAdapterIndex];
        selectedIdentityMatches = selected.nvapiIndex ==
            request->targetGpu.nvapiIndex &&
            service_gpu_identity_equal(&selected, &request->targetGpu);
    }
    if (published.state.serviceInstanceId !=
            request->expectedServiceInstanceId ||
        published.state.gpuGeneration != request->expectedGpuGeneration ||
        published.state.gpuPhase != SERVICE_GPU_PHASE_READY ||
        !selectedIdentityMatches ||
        (request->expectedTopologySignature && published.state.topologySignature !=
            request->expectedTopologySignature)) {
        set_message(err, errSize,
            "Selected GPU identity, topology, or recovery state changed while the operation was queued; refresh and retry");
        return false;
    }
    return true;
}

static void service_copy_active_state_for_response(ServiceResponse* response) {
    if (!response) return;
    EnterCriticalSection(&g_appLock);
    if (g_serviceHasActiveDesired) response->desired = g_serviceActiveDesired;
    if (g_serviceControlStateValid) response->controlState = g_serviceControlState;
    LeaveCriticalSection(&g_appLock);
}
