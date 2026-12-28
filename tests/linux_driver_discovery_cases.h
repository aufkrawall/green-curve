// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Session-loss and capture cases (assertion codes 14247-14249, 14251-14252,
// 14255-14257, 14271, 14280), included by
// tests/linux_nvml_lifetime_tests.cpp after its fake driver: a driver reset
// must recover in the same init as before the shared context, a cold start
// keeps its single attempt, and passive capture judges each binding.
#ifndef GREEN_CURVE_LINUX_DRIVER_DISCOVERY_CASES_H
#define GREEN_CURVE_LINUX_DRIVER_DISCOVERY_CASES_H

#include "linux_journal_owner_policy.h"
#include "linux_reset_safety_cases.h"

// The selected handle's UUID now reads as another card (15962).
static nvmlReturn_t discovery_fixture_other_uuid(nvmlDevice_t, char* out, unsigned int size) {
    snprintf(out, size, "%s", "GPU-44444444-4444-4444-4444-444444444444");
    return NVML_SUCCESS;
}

// 15830/15831 fake NVML callbacks for real linux_backend_refresh_inventory()
// and real limited-capability linux_backend_reset().
struct RecoveryBackendMock {
    int uuidBMode;  // 0: fail, 1: uuidB, 2: duplicate uuidA
    unsigned int powerLimitmW;
    unsigned int powerDefaultmW;
    bool failSetPower;
    int setPowerCalls;
    unsigned int fanCount;
    unsigned int fanDropAfterCalls;
    unsigned int fanCountCalls;
    unsigned int fanPolicy[2];
    int fanAutoCalls;
};
static RecoveryBackendMock g_recMock = {};
static nvmlReturn_t rec_get_num_fans_mock(nvmlDevice_t, unsigned int* n) {
    ++g_recMock.fanCountCalls;
    *n = (g_recMock.fanDropAfterCalls > 0 && g_recMock.fanCountCalls >= g_recMock.fanDropAfterCalls)
        ? 1u : g_recMock.fanCount;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_fan_policy_mock(nvmlDevice_t, unsigned int f, unsigned int* p) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    *p = g_recMock.fanPolicy[f];
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_fan_speed_mock(nvmlDevice_t, unsigned int, unsigned int* s) {
    *s = 65u;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_set_default_fan_mock(nvmlDevice_t, unsigned int f) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    ++g_recMock.fanAutoCalls;
    g_recMock.fanPolicy[f] = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_set_fan_speed_mock(nvmlDevice_t, unsigned int f, unsigned int) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    g_recMock.fanPolicy[f] = NVML_FAN_POLICY_MANUAL;
    return NVML_SUCCESS;
}
static nvmlDevice_t rec_dev_a() { return reinterpret_cast<nvmlDevice_t>(0xA101); }
static nvmlDevice_t rec_dev_b() { return reinterpret_cast<nvmlDevice_t>(0xB202); }
static nvmlReturn_t rec_get_count(unsigned int* n) { *n = 2; return NVML_SUCCESS; }
static nvmlReturn_t rec_get_handle(unsigned int i, nvmlDevice_t* d) {
    if (i == 0) { *d = rec_dev_a(); return NVML_SUCCESS; }
    if (i == 1) { *d = rec_dev_b(); return NVML_SUCCESS; }
    return NVML_ERROR_INVALID_ARGUMENT;
}
static nvmlReturn_t rec_get_pci(nvmlDevice_t d, nvmlPciInfo_t* p) {
    memset(p, 0, sizeof(*p));
    p->pciDeviceId = 0x268410DEu;
    p->pciSubSystemId = 0x100010DEu;
    p->bus = (d == rec_dev_a()) ? 1u : 2u;
    snprintf(p->busId, sizeof(p->busId), "0000:%02x:00.0", p->bus);
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_uuid(nvmlDevice_t d, char* out, unsigned int size) {
    if (d == rec_dev_a()) {
        snprintf(out, size, "%s", "GPU-11111111-1111-1111-1111-111111111111");
        return NVML_SUCCESS;
    }
    if (g_recMock.uuidBMode == 1) {
        snprintf(out, size, "%s", "GPU-22222222-2222-2222-2222-222222222222");
        return NVML_SUCCESS;
    }
    if (g_recMock.uuidBMode == 2) {
        snprintf(out, size, "%s", "GPU-11111111-1111-1111-1111-111111111111");
        return NVML_SUCCESS;
    }
    return NVML_ERROR_UNKNOWN;
}
static nvmlReturn_t rec_get_power(nvmlDevice_t, unsigned int* mw) {
    *mw = g_recMock.powerLimitmW;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_power_default(nvmlDevice_t, unsigned int* mw) {
    *mw = g_recMock.powerDefaultmW;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_power_constraints(nvmlDevice_t, unsigned int* lo, unsigned int* hi) {
    *lo = 100000u; *hi = 300000u; return NVML_SUCCESS;
}
static nvmlReturn_t rec_set_power(nvmlDevice_t, unsigned int mw) {
    ++g_recMock.setPowerCalls;
    if (g_recMock.failSetPower) return NVML_ERROR_UNKNOWN;
    g_recMock.powerLimitmW = mw;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_get_clock_offsets_unsupported(nvmlDevice_t, nvmlClockOffset_t*) {
    return NVML_ERROR_NOT_SUPPORTED;
}
static nvmlReturn_t rec_get_clock_offsets_mem_only(nvmlDevice_t, nvmlClockOffset_t* info) {
    if (!info || info->type != NVML_CLOCK_MEM) return NVML_ERROR_NOT_SUPPORTED;
    info->clockOffsetMHz = 0;
    return NVML_SUCCESS;
}
static nvmlReturn_t rec_set_clock_offsets_mem_only(nvmlDevice_t, nvmlClockOffset_t* info) {
    return (info && info->type == NVML_CLOCK_MEM) ? NVML_SUCCESS : NVML_ERROR_NOT_SUPPORTED;
}
static nvmlReturn_t rec_get_num_fans_zero(nvmlDevice_t, unsigned int* n) {
    *n = 0; return NVML_SUCCESS;
}

static int linux_driver_discovery_cases(char* err, size_t errSize) {
    // 14247, 14255: a driver reset also invalidates the NvAPI session. The next
    // init's binding initializes NvAPI again (as every binding does) and binds
    // in the same call, as a fresh per-state initialization did before.
    library = {};
    library.provideNvapi = true;
    LinuxDriverContext nvapiCtx = {};
    LinuxGpuState first = {}, afterReset = {};
    if (!lifetime_backend_init(&first, &nvapiCtx, nullptr, err, errSize) ||
        !first.nvapiReady || library.nvapiInits != 1) return 14247;
    library.nvapiSessionLost = true;
    if (!lifetime_backend_init(&afterReset, &nvapiCtx, nullptr, err, errSize) ||
        !afterReset.nvapiReady || library.nvapiInits != 2 ||
        !nvapiCtx.nvapiInitialized) return 14255;
    lifetime_driver_close(&nvapiCtx);

    // 14248: a cold start whose first enumeration finds NVML uninitialized
    // keeps its single init attempt (only a cached session is retried).
    library = {};
    library.loseInit = true;
    LinuxDriverContext coldCtx = {};
    LinuxGpuState cold = {};
    if (lifetime_backend_init(&cold, &coldCtx, nullptr, err, errSize) ||
        library.initCalls != 1) return 14248;
    lifetime_driver_close(&coldCtx);

    // 14249, 14256-14257: passive capture judges each binding: a state whose
    // binding failed is refused even though another state initialized the
    // shared session, and each bound GPU updates only its own lock-log gate.
    library = {};
    library.provideNvapi = true;
    library.providePci = true;
    LinuxDriverContext captureCtx = {};
    static LinuxGpuState boundX, boundY, unboundZ;
    static HardwareCaptureObservation observation;
    if (!lifetime_backend_init(&boundX, &captureCtx, nullptr, err, errSize) ||
        !lifetime_backend_init(&boundY, &captureCtx, nullptr, err, errSize)) return 14249;
    unboundZ = boundX;
    unboundZ.nvmlReady = false;
    unboundZ.nvapiReady = false;
    unboundZ.clientLocksLog = {};
    boundX.clientLocksLog = {};
    boundY.clientLocksLog = {};
    char why[192] = {};
    if (!captureCtx.nvapiInitialized ||
        lifetime_backend_capture_current(&unboundZ, 1, PROFILE_DOMAIN_LOCK, nullptr,
            &observation, why, sizeof(why))) return 14256;
    if (!lifetime_backend_capture_current(&boundX, 1, PROFILE_DOMAIN_LOCK, nullptr,
            &observation, why, sizeof(why)) ||
        !boundX.clientLocksLog.seen || boundY.clientLocksLog.seen ||
        unboundZ.clientLocksLog.seen) return 14257;
    // 14251: per-GPU states never hold nvmlInit_v2 or nvmlShutdown pointers,
    // even indirectly; only the process-wide context owns them.
    if (!captureCtx.nvml.init || !captureCtx.nvml.shutdown ||
        boundX.nvml.init || boundX.nvml.shutdown ||
        boundY.nvml.init || boundY.nvml.shutdown) return 14251;
    // 14252: a replacement rebind of the same GPU preserves its client-lock
    // log gate so unchanged lock state does not repeat in the journal.
    boundX.writeIdentityResolved = false;
    GpuAdapterInfo sameTarget = boundX.selectedGpu;
    if (!lifetime_backend_select_target(&boundX, &sameTarget, err, errSize) ||
        !boundX.clientLocksLog.seen) return 14252;
    // 14271, 14280: lock-log carry-over honors GPU UUID when both are valid so a
    // same-model card swapped into the same PCI slot gets a fresh log gate.
    static LinuxGpuState uuidA, uuidB;
    uuidA = boundX;
    uuidB = boundX;
    uuidB.clientLocksLog = {};
    uuidA.adapterUuids[uuidA.selectedAdapterIndex] =
        linux_gpu_uuid_parse("GPU-11111111-1111-1111-1111-111111111111");
    uuidB.adapterUuids[uuidB.selectedAdapterIndex] =
        linux_gpu_uuid_parse("GPU-22222222-2222-2222-2222-222222222222");
    linux_backend_preserve_same_gpu_log_state(&uuidA, &uuidB);
    if (uuidB.clientLocksLog.seen) return 14271;
    uuidB.adapterUuids[uuidB.selectedAdapterIndex] =
        linux_gpu_uuid_parse("GPU-11111111-1111-1111-1111-111111111111");
    linux_backend_preserve_same_gpu_log_state(&uuidA, &uuidB);
    if (!uuidB.clientLocksLog.seen) return 14280;
    // Pristine bound states for 15964 and 15969 below, before the cases that follow
    // reshape boundX.
    static LinuxGpuState pristine, sessionSource;
    pristine = boundX;
    sessionSource = boundX;
    // 15958: the selected-GPU fast path keeps the UUID discovery learned when
    // a fresh UUID query fails (this fake driver has no UUID getter), so the
    // evidence that would expose a replacement card is never erased.
    boundX.writeIdentityResolved = true;
    boundX.getUuid = nullptr;
    const LinuxGpuUuid learned = linux_gpu_uuid_parse("GPU-33333333-3333-3333-3333-333333333333");
    boundX.adapterUuids[boundX.selectedAdapterIndex] = learned;
    if (!lifetime_backend_select_target(&boundX, &sameTarget, err, errSize,
            GPU_LOCATION_ROLE_REQUIRED, &learned) ||
        strcmp(boundX.adapterUuids[boundX.selectedAdapterIndex].text, learned.text)) return 15958;
    // 15960: and when that known UUID contradicts the stored binding, the
    // rediscovery that follows keeps it as evidence (a second failed query
    // cannot erase it), so the selection is refused as a mismatch.
    const LinuxGpuUuid other = linux_gpu_uuid_parse("GPU-44444444-4444-4444-4444-444444444444");
    LinuxGpuUuidVerdict mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &sameTarget, err, errSize,
            GPU_LOCATION_ROLE_REQUIRED, &other, &mismatchVerdict) ||
        mismatchVerdict != LINUX_GPU_UUID_MISMATCH ||
        strcmp(boundX.adapterUuids[boundX.selectedAdapterIndex].text, learned.text)) return 15960;
    // 15962: a fresh read on the selected handle that contradicts the cached
    // UUID is the newest evidence; rediscovery (whose reads fail here) must
    // not bring the older, matching UUID back and accept the card.
    boundX.getUuid = discovery_fixture_other_uuid;
    boundX.adapterUuids[boundX.selectedAdapterIndex] = learned;
    mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &sameTarget, err, errSize,
            GPU_LOCATION_ROLE_REQUIRED, &learned, &mismatchVerdict) ||
        mismatchVerdict != LINUX_GPU_UUID_MISMATCH) return 15962;
    // 15924: the earlier discovery saw the requested UUID on two adapters; when
    // rediscovery cannot read UUIDs at all, that known ambiguity still refuses
    // instead of becoming a match by location.
    boundX.getUuid = nullptr;
    boundX.writeIdentityResolved = true;
    boundX.adapterCount = 2;
    boundX.adapters[1] = boundX.adapters[0];
    boundX.adapters[1].pciBus = boundX.adapters[0].pciBus + 1;
    boundX.adapterUuids[0] = learned;
    boundX.adapterUuids[1] = learned;
    mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &sameTarget, err, errSize,
            GPU_LOCATION_ROLE_REQUIRED, &learned, &mismatchVerdict) ||
        mismatchVerdict != LINUX_GPU_UUID_AMBIGUOUS) return 15924;
    // 15925: two adapters earlier reported the same UUID, a different one from
    // the stored binding: the old slot is a known mismatch, and losing both
    // readings does not make it a match by location.
    const LinuxGpuUuid shared = linux_gpu_uuid_parse("GPU-55555555-5555-5555-5555-555555555555");
    boundX.adapterUuids[0] = shared;
    boundX.adapterUuids[1] = shared;
    mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &sameTarget, err, errSize,
            GPU_LOCATION_ROLE_REQUIRED, &learned, &mismatchVerdict) ||
        mismatchVerdict == LINUX_GPU_UUID_MATCHED) return 15925;
    // 15928: a mismatch already known stands when nothing ties it to a
    // location (no BDF on either side) and rediscovery cannot read UUIDs: a
    // failed read never turns it into a match by model.
    boundX.adapterCount = 1;
    boundX.adapters[0].pciDomain = boundX.adapters[0].pciBus = 0;
    boundX.adapters[0].pciDevice = boundX.adapters[0].pciFunction = 0;
    boundX.adapterUuids[0] = shared;
    GpuAdapterInfo modelOnly = boundX.adapters[0];
    mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &modelOnly, err, errSize,
            GPU_LOCATION_ROLE_UNRECORDED, &learned, &mismatchVerdict) ||
        mismatchVerdict != LINUX_GPU_UUID_MISMATCH) return 15928;
    // 15963: with nothing cached and no BDF, a contradiction first read on the
    // selected handle is known evidence: rediscovery that cannot read UUIDs
    // does not accept the card by model.
    boundX.adapterUuids[0] = LinuxGpuUuid{};
    boundX.getUuid = discovery_fixture_other_uuid;
    mismatchVerdict = LINUX_GPU_UUID_FALLBACK;
    if (lifetime_backend_select_target(&boundX, &modelOnly, err, errSize,
            GPU_LOCATION_ROLE_UNRECORDED, &learned, &mismatchVerdict) ||
        mismatchVerdict != LINUX_GPU_UUID_MISMATCH) return 15963;
    // 15964: a UUID carried from the earlier discovery only vetoes. A
    // rediscovered card whose own read failed is bound without it, so it is
    // never published or journaled as that card's physical identity.
    pristine.writeIdentityResolved = false;
    pristine.getUuid = nullptr;
    pristine.adapterUuids[pristine.selectedAdapterIndex] = learned;
    GpuAdapterInfo pristineTarget = pristine.selectedGpu;
    if (!lifetime_backend_select_target(&pristine, &pristineTarget, err, errSize) ||
        linux_gpu_uuid_valid(&pristine.adapterUuids[pristine.selectedAdapterIndex])) return 15964;
    GpuAdapterInfo sessionTarget = sessionSource.selectedGpu;
    // 15969: the bound fast path in a newer NVML session drops the older
    // session's reads before its own fresh read, which then stays current.
    static LinuxGpuState renewed;
    renewed = sessionSource;
    renewed.writeIdentityResolved = true;
    renewed.getUuid = discovery_fixture_other_uuid;
    renewed.adapterUuids[renewed.selectedAdapterIndex] = learned;
    renewed.uuidSession = captureCtx.nvmlSessions;
    ++captureCtx.nvmlSessions;
    const bool renewedBound = lifetime_backend_select_target(&renewed, &sessionTarget, err, errSize,
        GPU_LOCATION_ROLE_REQUIRED, &other);
    linux_backend_expire_session_uuids(&renewed);
    if (!renewedBound || strcmp(renewed.adapterUuids[renewed.selectedAdapterIndex].text, other.text)) return 15969;
    // 15828: same-PCI recovery replacing the NVML handle with an unreadable UUID
    // increments identityChangeCount even on a lone GPU where writeIdentityResolved
    // stays true, so the controller advances gpuGeneration after backend-internal refresh.
    static LinuxGpuState rebindLoss;
    rebindLoss = sessionSource;
    rebindLoss.uuidSession = captureCtx.nvmlSessions;
    rebindLoss.writeIdentityResolved = true;
    rebindLoss.getUuid = nullptr;
    rebindLoss.adapterUuids[rebindLoss.selectedAdapterIndex] = learned;
    rebindLoss.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xDEADBEEF);
    const gc_u64 changesBefore = rebindLoss.identityChangeCount;
    char rebindErr[192] = {};
    if (!linux_backend_reenumerate_same_nvml_gpu(&rebindLoss, rebindErr, sizeof(rebindErr)) ||
        linux_gpu_uuid_valid(&rebindLoss.adapterUuids[rebindLoss.selectedAdapterIndex]) ||
        rebindLoss.identityChangeCount == changesBefore) return 15828;
    // 15829: replacement preservation accumulates identityChangeCount (never
    // overwriting changes recorded during replacement init), counts a UUID
    // change or loss against the outgoing state's latest known UUID, and
    // preserves retainedTransitionCeilingMHz on the same GPU only.
    static LinuxGpuState prevState, nextState;
    prevState = sessionSource;
    nextState = sessionSource;
    prevState.identityChangeCount = 2;
    prevState.retainedTransitionCeilingMHz = 1950;
    nextState.identityChangeCount = 1;
    nextState.retainedTransitionCeilingMHz = 0;
    prevState.adapterUuids[prevState.selectedAdapterIndex] = learned;
    nextState.adapterUuids[nextState.selectedAdapterIndex] = learned;
    linux_backend_preserve_same_gpu_log_state(&prevState, &nextState);
    if (nextState.identityChangeCount != 3 || nextState.retainedTransitionCeilingMHz != 1950)
        return 15829;
    nextState = sessionSource;
    nextState.selectedGpu.pciBus = prevState.selectedGpu.pciBus + 7;
    nextState.retainedTransitionCeilingMHz = 0;
    linux_backend_preserve_same_gpu_log_state(&prevState, &nextState);
    if (nextState.retainedTransitionCeilingMHz != 0) return 15829;
    nextState = sessionSource;
    nextState.identityChangeCount = 0;
    nextState.adapterUuids[nextState.selectedAdapterIndex] = other;
    linux_backend_preserve_same_gpu_log_state(&prevState, &nextState);
    if (nextState.identityChangeCount != 3) return 15829;
    nextState = sessionSource;
    nextState.identityChangeCount = 0;
    nextState.adapterUuids[nextState.selectedAdapterIndex] = LinuxGpuUuid{};
    linux_backend_preserve_same_gpu_log_state(&prevState, &nextState);
    if (nextState.identityChangeCount != 3) return 15829;

    // 15830: real linux_backend_refresh_inventory() recovers a sibling's
    // one-shot UUID read failure (clearing LINUX_JOURNAL_OWNER_UNPROVEN ->
    // SERVED), stays UNPROVEN on persistent failure, and revokes write
    // identity + clears stale selected UUID + advances identityChangeCount
    // on duplicate UUID or full-rebuild mismatch.
    {
        g_recMock = {};
        static LinuxGpuState inv;
        inv = LinuxGpuState{};
        inv.nvmlReady = true;
        inv.writeIdentityResolved = true;
        inv.nvmlDevice = rec_dev_a();
        inv.nvmlIndex = 0;
        inv.adapterCount = inv.adapterReportedCount = 2;
        inv.selectedAdapterIndex = 0;
        inv.nvml.getCount = rec_get_count;
        inv.nvml.getHandleByIndex = rec_get_handle;
        inv.nvml.getPciInfo = rec_get_pci;
        inv.getUuid = rec_get_uuid;
        for (unsigned int i = 0; i < 2; ++i) {
            inv.adapters[i].valid = inv.adapters[i].pciInfoValid = true;
            inv.adapters[i].deviceId = 0x268410DEu;
            inv.adapters[i].subSystemId = 0x100010DEu;
            inv.adapters[i].pciBus = i + 1u;
            inv.adapters[i].nvmlIndex = inv.adapters[i].nvapiIndex = i;
        }
        inv.selectedGpu = inv.adapters[0];
        const LinuxGpuUuid uuidA = linux_gpu_uuid_parse("GPU-11111111-1111-1111-1111-111111111111");
        const LinuxGpuUuid uuidB = linux_gpu_uuid_parse("GPU-22222222-2222-2222-2222-222222222222");
        inv.adapterUuids[0] = uuidA;
        inv.adapterUuids[1] = LinuxGpuUuid{};
        const auto checkOwner = [&]() {
            LinuxJournalEvidence ev = {inv.adapters, inv.adapterUuids, inv.adapterCount,
                inv.adapterReportedCount, inv.writeIdentityResolved ? 0 : -1, inv.recoveryInventoryStale};
            return linux_journal_owner(inv.adapters[0], GPU_LOCATION_ROLE_REQUIRED, uuidA, ev, nullptr);
        };
        if (!linux_backend_inventory_incomplete(&inv) ||
            checkOwner() != LINUX_JOURNAL_OWNER_UNPROVEN) return 15830;
        char invErr[192] = {};
        // Persistent failure keeps B empty and journal owner UNPROVEN.
        g_recMock.uuidBMode = 0;
        if (!lifetime_backend_refresh_inventory(&inv, invErr, sizeof(invErr)) ||
            !linux_backend_inventory_incomplete(&inv) ||
            linux_gpu_uuid_valid(&inv.adapterUuids[1]) ||
            checkOwner() != LINUX_JOURNAL_OWNER_UNPROVEN) return 15830;
        // One-shot recovery populates B's UUID and makes A's journal SERVED.
        g_recMock.uuidBMode = 1;
        if (!lifetime_backend_refresh_inventory(&inv, invErr, sizeof(invErr)) ||
            linux_backend_inventory_incomplete(&inv) ||
            !inv.writeIdentityResolved ||
            strcmp(inv.adapterUuids[1].text, uuidB.text) != 0 ||
            checkOwner() != LINUX_JOURNAL_OWNER_SERVED) return 15830;
        // Duplicate UUID (B reports A's UUID) revokes writeIdentityResolved,
        // keeps both duplicate readings visible so inventory stays incomplete,
        // advances identityChangeCount, and leaves journal owner UNPROVEN.
        inv.adapterUuids[1] = LinuxGpuUuid{};
        g_recMock.uuidBMode = 2;
        const gc_u64 beforeDup = inv.identityChangeCount;
        if (!lifetime_backend_refresh_inventory(&inv, invErr, sizeof(invErr)) ||
            inv.writeIdentityResolved ||
            inv.identityChangeCount <= beforeDup ||
            !linux_backend_inventory_incomplete(&inv) ||
            checkOwner() != LINUX_JOURNAL_OWNER_UNPROVEN) return 15830;
        // Full-rebuild path (recoveryInventoryStale=true) when linux_backend_init
        // returns true with !replacement.writeIdentityResolved (target missing at
        // required slot) revokes writeIdentityResolved AND clears stale
        // adapterUuids[selected] (Neon S1).
        static LinuxGpuState staleInv;
        staleInv = sessionSource;
        staleInv.uuidSession = captureCtx.nvmlSessions;
        staleInv.writeIdentityResolved = true;
        staleInv.recoveryInventoryStale = true;
        staleInv.selectedGpu.pciBus = 9;
        staleInv.adapters[staleInv.selectedAdapterIndex].pciBus = 9;
        staleInv.adapterUuids[staleInv.selectedAdapterIndex] = learned;
        const gc_u64 beforeStale = staleInv.identityChangeCount;
        const bool staleOk = lifetime_backend_refresh_inventory(&staleInv, invErr, sizeof(invErr));
        if (staleOk || staleInv.writeIdentityResolved ||
            linux_gpu_uuid_valid(&staleInv.adapterUuids[staleInv.selectedAdapterIndex]) ||
            staleInv.identityChangeCount <= beforeStale) return 15830;
    }

    // 15831: real limited-capability linux_backend_capture_reset_snapshot() +
    // linux_backend_reset() + rollback preimage enforcement:
    // - full Reset without owned fallback stays refused;
    // - requiredOwnedDomains is enforced on BOTH full and owned-only Reset
    //   (missing power or 0-fan read with owned fan fails closed);
    // - pre-PREPARED rollbackSnapshot lacking preimage for planned phases
    //   refuses before hardware writes, and restore_snapshot fails closed on
    //   missing preimages;
    // - verifiedEmptyRelease succeeds with zero hardware writes;
    // - memory-only owned Reset refuses without a readable VF curve.
    {
        g_recMock = {};
        g_recMock.powerDefaultmW = 200000u;
        g_recMock.powerLimitmW = 170000u;
        static LinuxGpuState lim;
        lim = LinuxGpuState{};
        lim.nvmlReady = true;
        lim.writeIdentityResolved = true;
        lim.nvmlDevice = rec_dev_a();
        lim.adapterCount = lim.adapterReportedCount = 1;
        lim.selectedAdapterIndex = 0;
        lim.adapters[0].valid = lim.adapters[0].pciInfoValid = true;
        lim.adapters[0].deviceId = 0x268410DEu;
        lim.adapters[0].pciBus = 1u;
        lim.selectedGpu = lim.adapters[0];
        lim.powerLimitDefaultmW = 200000;
        lim.powerLimitCurrentmW = 170000;
        lim.nvml.getPowerLimit = rec_get_power;
        lim.nvml.getPowerDefaultLimit = rec_get_power_default;
        lim.nvml.getPowerConstraints = rec_get_power_constraints;
        lim.nvml.setPowerLimit = rec_set_power;
        lim.nvml.getClockOffsets = rec_get_clock_offsets_unsupported;
        lim.nvml.getNumFans = rec_get_num_fans_zero;
        LinuxHardwareSnapshot snap = {};
        LinuxApplyCeilingTransaction ceiling = {};
        char rErr[256] = {};
        const LinuxResetOwnershipPlan noFallback = {};
        if (lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), noFallback))
            return 15831;
        LinuxMutationResult fullFail = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr), noFallback);
        if (fullFail.success || g_recMock.setPowerCalls != 0) return 15831;
        // Missing owned domain (MEM_OFFSET or FAN on 0-fan read) fails closed.
        const LinuxResetOwnershipPlan powerAndMem = {
            SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, false, 0u, 0u};
        if (lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), powerAndMem))
            return 15831;
        const LinuxResetOwnershipPlan ownedFan = {SERVICE_MUTATION_DOMAIN_FAN, true, false, false, 0u, 0u};
        if (lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), ownedFan))
            return 15831;
        // Owned POWER capture succeeds with current 170000 mW.
        const LinuxResetOwnershipPlan ownedPow = {SERVICE_MUTATION_DOMAIN_POWER, true, false, false, 0u, 0u};
        if (!lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), ownedPow) ||
            !snap.powerValid || snap.powerLimitmW != 170000u) return 15831;
        // Rollback snapshot lacking powerValid refuses BEFORE any write, and
        // restore_snapshot returns false when a requested phase preimage is missing.
        LinuxHardwareSnapshot badRollback = snap;
        badRollback.powerValid = false;
        LinuxMutationResult badSnapRes = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedPow, &badRollback);
        if (badSnapRes.success || g_recMock.setPowerCalls != 0) return 15831;
        if (lifetime_backend_restore_snapshot(&lim, ceiling, &badRollback,
                LINUX_MUTATION_POWER, rErr, sizeof(rErr))) return 15831;
        // Memory-only owned Reset refuses when VF curve is unreadable (must
        // prove unrelated VF curve was not erased) — including in
        // capture_reset_snapshot() even when NVML memory offset capture itself
        // succeeds, and non-fallback capture also fails closed before PREPARED
        // or gone-card journal release.
        LinuxHardwareSnapshot memOnlySnap = snap;
        memOnlySnap.availableMutationDomains |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
        memOnlySnap.curveValid = false;
        const LinuxResetOwnershipPlan ownedMem = {SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, false, 0u, 0u};
        if (linux_reset_owned_fallback_allowed(&lim, &memOnlySnap, ownedMem)) return 15831;
        lim.nvml.getClockOffsets = rec_get_clock_offsets_mem_only;
        lim.nvml.setClockOffsets = rec_set_clock_offsets_mem_only;
        if (lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), noFallback) ||
            lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), ownedMem) ||
            lifetime_backend_capture_reset_snapshot(&lim, nullptr, &snap, rErr, sizeof(rErr), ownedFan))
            return 15831;
        lim.nvml.getClockOffsets = rec_get_clock_offsets_unsupported;
        lim.nvml.setClockOffsets = nullptr;
        // Verified empty inert release succeeds with zero hardware writes.
        const LinuxResetOwnershipPlan emptyRelease = {0u, true, true, false, 0u, 0u};
        LinuxMutationResult okEmpty = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            emptyRelease, &snap);
        if (!okEmpty.success || g_recMock.setPowerCalls != 0) return 15831;
        // Failed power write rolls back and returns failure.
        g_recMock.failSetPower = true;
        LinuxMutationResult badPow = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedPow, &snap);
        if (badPow.success || g_recMock.powerLimitmW != 170000u) return 15831;
        // Verified power write restores 200000 mW default and succeeds.
        g_recMock.failSetPower = false;
        LinuxMutationResult okPow = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedPow, &snap);
        if (!okPow.success || g_recMock.powerLimitmW != 200000u) return 15831;

        // Per-control rollback coverage, sustained fan-undercount protection,
        // disappearing memory surface check, memory-only VF mask expansion, and
        // post-PREPARED topology re-verification (Astra B1/B2/B3/B4):
        g_recMock = {};
        g_recMock.powerDefaultmW = 200000u;
        g_recMock.powerLimitmW = 200000u;
        g_recMock.fanCount = 2u;
        g_recMock.fanPolicy[0] = NVML_FAN_POLICY_MANUAL;
        g_recMock.fanPolicy[1] = NVML_FAN_POLICY_MANUAL;
        lim.nvml.getNumFans = rec_get_num_fans_mock;
        lim.nvml.getFanControlPolicy = rec_get_fan_policy_mock;
        lim.nvml.getFanSpeed = rec_get_fan_speed_mock;
        lim.nvml.setDefaultFanSpeed = rec_set_default_fan_mock;
        lim.nvml.setFanSpeed = rec_set_fan_speed_mock;
        lim.ownedFanCount = 2u;
        LinuxHardwareSnapshot twoFanSnap = {};
        if (!lifetime_backend_capture_reset_snapshot(&lim, nullptr, &twoFanSnap, rErr, sizeof(rErr), ownedFan) ||
            !twoFanSnap.fanValid || twoFanSnap.fanCount != 2u) return 15831;
        // Sustained fan undercount (1 fan reported throughout Reset & handback
        // while ownedFanCount==2) fails closed in capture, reset, rollback, and
        // Auto handback without clearing ownedFanCount (Astra B1).
        g_recMock.fanCount = 1u;
        g_recMock.fanAutoCalls = 0;
        LinuxHardwareSnapshot underSnap = {};
        if (lifetime_backend_capture_reset_snapshot(&lim, nullptr, &underSnap, rErr, sizeof(rErr), ownedFan))
            return 15831;
        LinuxMutationResult underRes = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedFan, &twoFanSnap);
        if (underRes.success || g_recMock.fanAutoCalls != 0 || lim.ownedFanCount != 2u) return 15831;
        if (lifetime_backend_set_fan_auto(&lim) || g_recMock.fanAutoCalls != 0 || lim.ownedFanCount != 2u)
            return 15831;
        // Mid-Reset fan count drop from 2 to 1 also fails closed.
        g_recMock.fanCount = 2u;
        g_recMock.fanCountCalls = 0;
        g_recMock.fanDropAfterCalls = 2u;
        g_recMock.fanAutoCalls = 0;
        LinuxMutationResult droppedFan = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedFan, &twoFanSnap);
        if (droppedFan.success || lim.ownedFanCount != 2u) return 15831;
        // 1-fan rollback snapshot against live 2-fan GPU refuses before any write.
        g_recMock.fanDropAfterCalls = 0;
        g_recMock.fanAutoCalls = 0;
        g_recMock.fanPolicy[0] = g_recMock.fanPolicy[1] = NVML_FAN_POLICY_MANUAL;
        LinuxHardwareSnapshot oneFanSnap = twoFanSnap;
        oneFanSnap.fanCount = 1u;
        LinuxMutationResult fanMismatch = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            ownedFan, &oneFanSnap);
        if (fanMismatch.success || g_recMock.fanAutoCalls != 0) return 15831;
        if (lifetime_backend_restore_snapshot(&lim, ceiling, &oneFanSnap,
                LINUX_MUTATION_FAN, rErr, sizeof(rErr))) return 15831;
        // Manual fan rollback restores ownedFanCount=2 even if a preceding Auto
        // write cleared it (Astra B1a).
        lim.ownedFanCount = 0;
        g_recMock.fanCount = 2u;
        g_recMock.fanPolicy[0] = g_recMock.fanPolicy[1] = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
        twoFanSnap.fanPolicy[0] = twoFanSnap.fanPolicy[1] = NVML_FAN_POLICY_MANUAL;
        twoFanSnap.fanTargetPercent[0] = twoFanSnap.fanTargetPercent[1] = 65u;
        if (!lifetime_backend_restore_snapshot(&lim, ceiling, &twoFanSnap,
                LINUX_MUTATION_FAN, rErr, sizeof(rErr)) ||
            lim.ownedFanCount != 2u) return 15831;
        lim.ownedFanCount = 0;
        // Memory surface mask mismatch in BOTH directions (newly appearing P0 OR
        // disappearing P0) is rejected by linux_reset_snapshot_covers_phases (B2).
        LinuxHardwareSnapshot memBoth = twoFanSnap;
        memBoth.memOffsetValid = true;
        memBoth.resetMemory.validMask =
            (1u << CLOCK_OFFSET_SURFACE_GLOBAL) | (1u << CLOCK_OFFSET_SURFACE_P0);
        LinuxHardwareSnapshot memGlobalOnly = memBoth;
        memGlobalOnly.resetMemory.validMask = (1u << CLOCK_OFFSET_SURFACE_GLOBAL);
        if (linux_reset_snapshot_covers_phases(&memGlobalOnly, &memBoth, LINUX_MUTATION_MEM_OFFSET) ||
            linux_reset_snapshot_covers_phases(&memBoth, &memGlobalOnly, LINUX_MUTATION_MEM_OFFSET) ||
            !linux_reset_snapshot_covers_phases(&memBoth, &memBoth, LINUX_MUTATION_MEM_OFFSET))
            return 15831;
        // Memory-only Reset requires exact bidirectional VF curve mask coverage
        // whenever live curve is valid (catching BOTH 0x7f->0xff expansion AND
        // 0xff->0x7f shrink after PREPARED, Astra B3).
        LinuxHardwareSnapshot vfCur = memBoth;
        vfCur.curveValid = true;
        vfCur.curveMask[0] = vfCur.curveMask[7] = true;
        LinuxHardwareSnapshot vfOld = vfCur;
        vfOld.curveMask[7] = false;
        if (linux_reset_snapshot_covers_phases(&vfOld, &vfCur, LINUX_MUTATION_MEM_OFFSET) ||
            linux_reset_snapshot_covers_phases(&vfCur, &vfOld, LINUX_MUTATION_MEM_OFFSET) ||
            !linux_reset_snapshot_covers_phases(&vfCur, &vfCur, LINUX_MUTATION_MEM_OFFSET))
            return 15831;
        // Unattached forceOwnedOnly memory Reset refused even with curveValid.
        LinuxHardwareSnapshot unattachedMemSnap = twoFanSnap;
        unattachedMemSnap.availableMutationDomains |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
        unattachedMemSnap.curveValid = true;
        const LinuxResetOwnershipPlan unattachedMemPlan = {
            SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, true, 0u, 0u};
        if (linux_reset_owned_fallback_allowed(&lim, &unattachedMemSnap, unattachedMemPlan))
            return 15831;
        // Stale nonzero expectedTopologySignature after a VF voltage grid shift
        // is rejected inside linux_backend_reset() before any hardware write (B4).
        lim.vfSnapshotFresh = true;
        lim.numPopulated = 2;
        lim.curve[0].freq_kHz = 1200000u; lim.curve[0].volt_uV = 700000u;
        lim.curve[1].freq_kHz = 1215000u; lim.curve[1].volt_uV = 725000u;
        const gc_u64 topoBefore = linux_backend_topology_signature(&lim);
        lim.curve[1].volt_uV += 6250u;
        const gc_u64 topoAfter = linux_backend_topology_signature(&lim);
        if (topoBefore == 0 || topoAfter == topoBefore) return 15831;
        g_recMock.setPowerCalls = 0;
        const LinuxResetOwnershipPlan staleTopoPlan = {
            SERVICE_MUTATION_DOMAIN_POWER, true, false, false, topoBefore, 0u};
        LinuxMutationResult staleTopoRes = lifetime_backend_reset(&lim, ceiling, nullptr, rErr, sizeof(rErr),
            staleTopoPlan, &snap);
        if (staleTopoRes.success || g_recMock.setPowerCalls != 0) return 15831;
        if (const int rs = run_linux_reset_safety_cases(lim)) return rs;
    }

    lifetime_driver_close(&captureCtx);
    return 0;
}

#endif
