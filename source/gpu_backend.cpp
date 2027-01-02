// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#include "nvapi_loader.cpp"
#include "gpu_backend_apply.cpp"
#include "vf_point_mask_policy.h"
#include "memory_clock_evidence.h"
#include "vf_control_offsets_decode.h"
static bool apply_desired_settings(const DesiredSettings* desired, bool interactive,
    ServiceApplyOrigin origin, ServiceProfileSource profileSource, int profileSlot,
    char* result, size_t resultSize) {
    if (!app_is_service_process()) {
        refresh_background_service_state();
        if (!g_app.backgroundServiceAvailable) {
            set_message(result, resultSize,
                g_app.backgroundServiceInstalled
                    ? "Background service is not responding. Live GPU control is unavailable until it starts responding again."
                    : "Background service is not installed. Install it to enable live GPU control.");
            return false;
        }
        ServiceSnapshot snapshot = {};
        bool ok = service_client_apply_desired(desired,
            g_pendingOperationSource[0] ? g_pendingOperationSource : "client apply",
            interactive, origin, profileSource, profileSlot,
            result, resultSize, &snapshot);
        if (snapshot.initialized || snapshot.loaded) {
            bool fanOnlyApply = desired_is_fan_only_apply_request(desired);
            // service_client_apply_desired() projected this response's intent.
            apply_service_snapshot_to_app(&snapshot, g_app.serviceActiveDesiredValid,
                &g_app.serviceActiveDesired);
            // Record the drift-free curve intent we just applied so the editor/graph,
            // fan-only detection, and saves use it instead of live boost/temperature
            // drift. Only a request that replaces curve intent may do that: a sparse
            // fan/power/memory request carries no curve points, and the service
            // keeps the curve it already holds, so capturing it would clear the
            // baseline of a curve that is still applied.
            if (ok && desired_updates_curve_or_gpu_offset_state(desired))
                capture_applied_curve_baseline(desired);
            if (desired && desired->hasLock && desired->lockCi >= 0 && desired->lockCi < VF_NUM_POINTS && desired->lockMHz > 0) {
                g_app.lockedCi = desired->lockCi; g_app.lockedFreq = desired->lockMHz; g_app.lockMode = desired->lockMode; g_app.guiLockTracksAnchor = desired->lockTracksAnchor; g_app.lockedVi = -1;
                for (int vi = 0; vi < g_app.numVisible; vi++) {
                    if (g_app.visibleMap[vi] == desired->lockCi) {
                        g_app.lockedVi = vi;
                        break;
                    }
                }
                g_app.appliedLockVi = g_app.lockedVi; g_app.appliedLockCi = g_app.lockedCi; g_app.appliedLockFreq = g_app.lockedFreq; g_app.appliedLockMode = g_app.lockMode;
                debug_log("service apply client lock sync: ci=%d requestedMHz=%u trackAnchor=%d\n", g_app.lockedCi, g_app.lockedFreq, g_app.guiLockTracksAnchor ? 1 : 0);
            }
            if (g_app.hMainWnd) {
                populate_global_controls(); if (g_app.loaded && !fanOnlyApply) populate_edits();
                else if (fanOnlyApply) debug_log("service apply client: skipped VF edit repaint for fan-only apply to preserve sparse curve intent\n");
                invalidate_main_window(); update_tray_icon();
            }
        }
        return ok;
    }
    return apply_desired_settings_service(desired, interactive, result, resultSize);
}
// ============================================================================
// NvAPI Interface
// ============================================================================

static bool nvapi_init() {
    typedef int (*init_t)();
    auto init = (init_t)nvapi_qi(NVAPI_INIT_ID);
    if (!init) {
        debug_log("nvapi_init: FAILED — nvapi_QueryInterface(id=NVAPI_INIT_ID) returned null"
            " (dll=%s)\n",
            g_app.hNvApi ? (GetProcAddress(g_app.hNvApi, "nvapi_QueryInterface") ? "loaded" : "qi-missing") : "not-loaded");
        return false;
    }
    int r = init();
    debug_log("nvapi_init: result=%d dll=%s\n",
        r,
        g_app.hNvApi ? "loaded" : "none");
    return r == 0;
}

static void close_nvapi() {
    g_applyScalarShiftEvidence.clear();
    if (g_app.hNvApi) {
        FreeLibrary(g_app.hNvApi);
        g_app.hNvApi = nullptr;
    }
    g_app.nvapiImageVersionMs = 0;
    g_app.nvapiImageVersionLs = 0;
    // Invalidate the nvapi_qi() module-level cache so the next call reloads the
    // architecture-selected NVAPI module with fresh pointers.  Without this,
    // after a GPU driver restart (VEH crash), the cached pointer points
    // to unmapped memory and causes an access violation.
    g_nvapiQi = nullptr;
    // Clear adapter cache under g_appLock so concurrent route and snapshot
    // readers never observe a half-cleared inventory.
    EnterCriticalSection(&g_appLock);
    g_app.selectedGpuIndex = 0;
    g_app.selectedNvmlIndex = 0;
    memset(&g_app.selectedGpu, 0, sizeof(g_app.selectedGpu));
    g_app.selectedGpuIdentityValid = false;
    g_app.selectedGpuExplicit = false;
    g_app.selectedGpuOrdinalFallback = false;
    memset(g_app.adapters, 0, sizeof(g_app.adapters));
    g_app.adapterCount = 0;
    memset(g_app.adapterNvmlUuidIdentity, 0, sizeof(g_app.adapterNvmlUuidIdentity));
    memset(g_app.adapterNvmlUuid, 0, sizeof(g_app.adapterNvmlUuid));
    LeaveCriticalSection(&g_appLock);
    // Clear GPU handle and hardware-init guards so the next call to
    // hardware_initialize() fully re-enumerates GPUs instead of returning
    // early with stale handles from the previous driver session.
    g_app.gpuHandle = nullptr;
    g_app.vfInfoCached = false;  // the editable points belong to that GPU

    g_app.loaded = false;
    g_app.vfBackend = nullptr;
    g_app.vfFrequenciesHzValid = g_app.vfOffsetsHzValid = false;
    debug_log("nvapi: closed DLL, cleared adapter cache, and invalidated nvapi_qi cache\n");
}

// PCI identity predicates live in gpu_adapter_identity.h (pure, tested).

static void format_gpu_adapter_label(const GpuAdapterInfo* adapter, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    const char* name = adapter && adapter->name[0] ? adapter->name : "NVIDIA GPU";
    if (!adapter || !adapter->valid) {
        StringCchCopyA(out, outSize, name);
        return;
    }
    if (adapter->pciInfoValid) {
        StringCchPrintfA(out, outSize, "%u: %s [%08X/%08X]",
            adapter->nvapiIndex,
            name,
            adapter->deviceId,
            adapter->subSystemId);
    } else {
        StringCchPrintfA(out, outSize, "%u: %s", adapter->nvapiIndex, name);
    }
}

#include "gpu_selection_config.cpp"
#include "gpu_selection_write_evidence.h"

static void reset_gpu_runtime_selection() {
    g_applyScalarShiftEvidence.clear();
    debug_log("gpu selection reset: discarding previous GPU write evidence"
              " memUncertain=%d powerUncertain=%d memReadback=%d powerReadback=%d\n",
        g_app.memOffsetWriteUncertain ? 1 : 0,
        g_app.powerLimitWriteUncertain ? 1 : 0,
        g_app.readback.memOffset ? 1 : 0, g_app.readback.powerLimit ? 1 : 0);
    g_app.transitionClockCapActive = false;
    g_app.transitionClockCapMHz = 0;
    g_app.gpuHandle = nullptr;
    g_app.vfInfoCached = false;  // the editable points belong to that GPU
    g_app.loaded = false;
    g_app.nvmlReady = false;
    g_app.nvmlDevice = nullptr;
    g_app.vfBackend = nullptr;
    g_app.vfFrequenciesHzValid = g_app.vfOffsetsHzValid = false;
    g_app.gpuName[0] = 0;
    EnterCriticalSection(&g_appLock);
    g_app.adapterCount = 0;
    memset(g_app.adapters, 0, sizeof(g_app.adapters));
    memset(g_app.adapterNvmlUuidIdentity, 0, sizeof(g_app.adapterNvmlUuidIdentity));
    memset(g_app.adapterNvmlUuid, 0, sizeof(g_app.adapterNvmlUuid));
    memset(&g_app.selectedGpu, 0, sizeof(g_app.selectedGpu));
    g_app.selectedGpuIdentityValid = false;
    g_app.selectedGpuOrdinalFallback = false;
    LeaveCriticalSection(&g_appLock);
    service_clear_lock_markers(&g_app);
    g_app.observedLockValid = false;
    g_app.observedLockCi = -1;
    g_app.observedLockMHz = 0;
    reset_selected_gpu_write_evidence(&g_app);
}

static bool nvapi_enum_gpu() {
    g_applyScalarShiftEvidence.clear();
    typedef int (*enum_t)(GPU_HANDLE*, int*);
    typedef int (*bus_id_t)(GPU_HANDLE, unsigned int*);
    auto enumGpu = (enum_t)nvapi_qi(NVAPI_ENUM_GPU_ID);
    if (!enumGpu) return false;
    auto getBusId = (bus_id_t)nvapi_qi(NVAPI_GPU_GET_BUS_ID_ID);
    auto getBusSlotId =
        (bus_id_t)nvapi_qi(NVAPI_GPU_GET_BUS_SLOT_ID_ID);
    int count = 0;
    GPU_HANDLE handles[64] = {};
    int ret = enumGpu(handles, &count);
    if (ret != 0 || count < 1 || count > 64) {
        debug_log("nvapi_enum_gpu: rejected enum result ret=%d count=%d\n", ret, count);
        return false;
    }
    EnterCriticalSection(&g_appLock);
    unsigned int selectedIndex = g_app.selectedGpuIndex;
    bool unresolved = g_app.configuredGpuSelectionUnresolved;
    bool selectedExplicit = g_app.selectedGpuExplicit;
    LeaveCriticalSection(&g_appLock);
    ConfiguredGpuSelection configured = {};
    bool selectionCoherent = load_selected_gpu_from_config(&configured,
        &selectedIndex, &selectedExplicit, &unresolved);
    unsigned int adapterCount = (unsigned int)nvmin(count, MAX_GPU_ADAPTERS);
    GpuAdapterInfo enumerated[MAX_GPU_ADAPTERS] = {};
    for (unsigned int i = 0; i < adapterCount; i++) {
        g_app.gpuHandle = handles[i];
        GpuAdapterInfo* adapter = &enumerated[i];
        adapter->valid = true;
        adapter->nvapiIndex = i;
        adapter->nvmlIndex = i;
        nvapi_get_name();
        StringCchCopyA(adapter->name, ARRAY_COUNT(adapter->name), g_app.gpuName[0] ? g_app.gpuName : "NVIDIA GPU");
        nvapi_read_gpu_metadata();
        adapter->pciInfoValid = g_app.gpuPciInfoValid;
        adapter->deviceId = g_app.gpuDeviceId;
        adapter->subSystemId = g_app.gpuSubSystemId;
        adapter->pciRevisionId = g_app.gpuPciRevisionId;
        adapter->extDeviceId = g_app.gpuExtDeviceId;
        unsigned int bus = 0;
        unsigned int slot = 0;
        if (getBusId && getBusSlotId &&
            getBusId(handles[i], &bus) == 0 &&
            getBusSlotId(handles[i], &slot) == 0 &&
            bus <= 255u && slot <= 31u) {
            adapter->pciDomain = 0;
            adapter->pciBus = bus;
            adapter->pciDevice = slot;
            adapter->pciFunction = 0;
            debug_log("gpu enumeration: nvapi=%u PCI location 0000:%02X:%02X.0\n",
                i, bus, slot);
        } else {
            debug_log("gpu enumeration: nvapi=%u PCI location unavailable; identical multi-GPU identity will fail closed\n",
                i);
        }
        adapter->family = g_app.gpuFamily;
        adapter->vfReadSupported = g_app.vfBackend && g_app.vfBackend->readSupported;
        adapter->vfWriteSupported = g_app.vfBackend && g_app.vfBackend->writeSupported;
        adapter->vfBestGuess = vf_backend_is_best_guess(g_app.vfBackend);
    }
    if (selectionCoherent) {
        unsigned int resolved = configured.legacyIndex;
        ConfiguredGpuResolveResult resolution = resolve_configured_gpu_selection(
            &configured, enumerated, adapterCount, &resolved);
        char resolutionDetail[256] = {};
        format_configured_gpu_resolution_detail(&configured, enumerated,
            adapterCount, resolutionDetail, sizeof(resolutionDetail));
        if (resolution == CONFIGURED_GPU_RESOLVE_STABLE) {
            selectedIndex = resolved;
            unresolved = false;
            if (configured_gpu_selection_location_moved(
                    &configured, &enumerated[resolved])) {
                debug_log("gpu selection: resolved durable identity to nvapi=%u (saved ordinal=%u) after the model moved from its stored PCI location (%s)\n",
                    resolved, configured.legacyIndex, resolutionDetail);
            } else {
                debug_log("gpu selection: resolved durable PCI identity to nvapi=%u (saved ordinal=%u)\n",
                    resolved, configured.legacyIndex);
            }
        } else if (resolution == CONFIGURED_GPU_RESOLVE_LEGACY_ORDINAL &&
                   adapterCount > 1) {
            unresolved = true;
            selectedExplicit = false;
            debug_log("gpu selection: legacy ordinal %u is unsafe with %u adapters; automatic writes are blocked until explicit reselection\n",
                configured.legacyIndex, adapterCount);
        } else if (resolution == CONFIGURED_GPU_RESOLVE_NOT_FOUND ||
                   resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS) {
            unresolved = true;
            selectedIndex = 0;
            selectedExplicit = false;
            debug_log("gpu selection: durable identity %s; automatic writes are blocked until the user selects a GPU (%s)\n",
                resolution == CONFIGURED_GPU_RESOLVE_AMBIGUOUS
                    ? "is ambiguous" : "is not present",
                resolutionDetail);
        }
    }
    if (selectedIndex >= adapterCount) {
        debug_log("gpu selection: requested index %u outside adapter count %u, falling back to 0\n",
            selectedIndex,
            adapterCount);
        selectedIndex = 0;
    }
    // Publish the full adapter inventory and selection atomically under
    // g_appLock so route and snapshot readers observe one coherent view.
    EnterCriticalSection(&g_appLock);
    memset(g_app.adapters, 0, sizeof(g_app.adapters));
    memcpy(g_app.adapters, enumerated, sizeof(enumerated[0]) * adapterCount);
    g_app.adapterCount = adapterCount;
    g_app.configuredGpuSelectionUnresolved = unresolved;
    g_app.selectedGpuExplicit = selectedExplicit;
    g_app.selectedGpuIndex = selectedIndex;
    g_app.selectedNvmlIndex = selectedIndex;
    g_app.selectedGpu = g_app.adapters[selectedIndex];
    g_app.selectedGpuIdentityValid = g_app.selectedGpu.valid;
    LeaveCriticalSection(&g_appLock);
    g_app.gpuHandle = handles[selectedIndex];
    g_app.vfInfoCached = false;
    nvapi_get_name();
    nvapi_read_gpu_metadata();
    return true;
}
static bool nvapi_get_name() {
    typedef int (*name_t)(GPU_HANDLE, char*);
    auto getName = (name_t)nvapi_qi(NVAPI_GET_NAME_ID);
    if (!getName) return false;
    return getName(g_app.gpuHandle, g_app.gpuName) == 0;
}
static bool nvapi_read_curve() {
    g_app.vfFrequenciesHzValid = false;
    const VfBackendSpec* backend = g_app.vfBackend;
    if (!backend || !backend->readSupported) return false;
    auto getStatus = (NvApiFunc)nvapi_qi(backend->getStatusId);
    if (!getStatus) return false;
    unsigned char mask[32] = {};
    if (!nvapi_get_vf_info_cached(mask)) return false;
    // Only the points this table can hold (vf_point_mask_policy.h).
    unsigned char statusMask[sizeof(mask)] = {};
    const unsigned int leftOut = vf_status_request_mask(mask, statusMask,
        (unsigned int)sizeof(mask), VF_NUM_POINTS);
    HeapBuffer buf(backend->statusBufferSize > 0 ? backend->statusBufferSize : 0x4000);
    if (!buf) return false;
    memset(buf, 0, backend->statusBufferSize);
    {
        const unsigned int version = (backend->statusVersion << 16) | backend->statusBufferSize;
        buf.write_at(0, &version, sizeof(version));
    }
    if (backend->statusMaskOffset + sizeof(statusMask) > backend->statusBufferSize) return false;
    buf.write_at(backend->statusMaskOffset, statusMask, sizeof(statusMask));
    int ret = getStatus(g_app.gpuHandle, buf);
    if (ret != 0) {
        char errText[96] = {};
        nvapi_get_error_message(ret, errText, sizeof(errText));
        debug_log_on_change("nvapi_read_curve: GetStatus(0x%08X) refused ret=%d%s%s "
                            "(requested %u points, %u advertised points past %d left out)\n",
            backend->getStatusId, ret, errText[0] ? " " : "", errText,
            vf_mask_point_count(statusMask, (unsigned int)sizeof(statusMask)),
            leftOut, VF_NUM_POINTS - 1);
        return false;
    }
    debug_log_on_change("nvapi_read_curve: GetStatus(0x%08X) ok (requested %u points, "
                        "%u advertised points past %d left out)\n",
        backend->getStatusId,
        vf_mask_point_count(statusMask, (unsigned int)sizeof(statusMask)),
        leftOut, VF_NUM_POINTS - 1);
    g_app.numPopulated = 0;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        unsigned int freq = 0, volt = 0;
        unsigned int entryOffset = backend->statusEntriesOffset + (unsigned int)i * backend->statusEntryStride;
        if (entryOffset + 8 > backend->statusBufferSize) {
            g_app.curve[i].freq_kHz = 0;
            g_app.curve[i].volt_uV = 0;
            continue;
        }
        buf.read_at(entryOffset, &freq, sizeof(freq));
        buf.read_at(entryOffset + 4, &volt, sizeof(volt));
        g_app.curve[i].freq_kHz = freq;
        g_app.curve[i].volt_uV = volt;
    }
    const int graphicsEnd = vf_normalize_graphics_status(backend, g_app.curve,
        VF_NUM_POINTS, g_app.curveFrequencyHz, &g_app.vfFrequenciesHzValid);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        if (i >= graphicsEnd) g_app.curve[i] = {};
        if (g_app.curve[i].freq_kHz) ++g_app.numPopulated;
    }
    debug_log_on_change("vf units: backend=%s graphicsScale=%u graphicsPoints=%d "
                        "status and control use physical kHz internally; frequencyHzValid=%d\n",
        backend->name, vf_graphics_frequency_scale(backend), graphicsEnd, g_app.vfFrequenciesHzValid ? 1 : 0);
    g_app.loaded = true;
    return true;
}

static bool parse_mhz_value_prefix(const char* text, unsigned int* valueOut) {
    if (valueOut) *valueOut = 0;
    if (!text) return false;
    while (*text == ' ' || *text == '\t') text++;
    char digits[16] = {};
    size_t count = 0;
    while (text[count] >= '0' && text[count] <= '9') {
        if (count + 1 >= ARRAY_COUNT(digits)) return false;
        digits[count] = text[count];
        count++;
    }
    if (count == 0) return false;
    int parsed = 0;
    if (!parse_int_strict(digits, &parsed) || parsed <= 0) return false;
    if (valueOut) *valueOut = (unsigned int)parsed;
    return true;
}

// The memory offset is derived as the Pstates20 maximum (offset included)
// minus the board's maximum memory clock (offset excluded).  That maximum is
// nvmlDeviceGetMaxClockInfo(NVML_CLOCK_MEM) -- the same value `nvidia-smi -q
// -d CLOCK` prints under "Max Clocks", because nvidia-smi is an NVML client.
// Reading it directly, for the selected device, replaces spawning a hidden
// nvidia-smi with redirected output from the SYSTEM service, which also took
// the LAST GPU's value on a multi-GPU system.  Re-read on every detection so a
// GPU switch or driver reload never leaves a stale baseline; 0 means unknown
// and skips the derivation exactly like a failed nvidia-smi read did.
static void read_nvml_max_mem_clock() {
    unsigned int maxMHz = 0;
    nvmlReturn_t r = NVML_ERROR_NOT_SUPPORTED;
    if (nvml_ensure_ready() && g_nvml_api.getMaxClock) {
        r = g_nvml_api.getMaxClock(g_app.nvmlDevice, NVML_CLOCK_MEM, &maxMHz);
        if (r != NVML_SUCCESS) maxMHz = 0;
    }
    g_app.nvmlMemMaxMHz = maxMHz;
    debug_log_on_change("nvml max memory clock: %u MHz (%s)\n", maxMHz,
        !g_app.nvmlReady ? "NVML not ready"
            : !g_nvml_api.getMaxClock ? "nvmlDeviceGetMaxClockInfo unavailable"
            : nvml_err_name(r));
}
static int uniform_curve_offset_khz() {
    if (!vf_curve_global_gpu_offset_supported()) return 0;
    VfOffsetTailBoundary tail = {};
    const int ownedLockCi = vf_live_offset_owned_lock_ci(
        g_app.lockedCi, (int)g_app.lockMode, g_app.lockedFreq);
    const int offsetKHz = vf_uniform_curve_offset_khz(
        g_app.curve, g_app.freqOffsets, &g_app.vfFloorBinding.floor, ownedLockCi, &tail);
    if (tail.fromObservedTail) {
        debug_log_on_change(
            "uniform_curve_offset: excluded observed flat tail anchor=ci%d plateau=%u MHz (ownedLock=ci%d) -> %d kHz\n",
            tail.tailStartCi, tail.observedPlateauMHz, ownedLockCi, offsetKHz);
    }
    return offsetKHz;
}
static void detect_clock_offsets(bool freshMemoryGetter) {
    // Detect global offsets from generic driver-visible sources.
    // GPU: only use uniform VF control deltas on write-supported backends where
    // the control-table layout is validated. Probe-only/read-only backends may
    // expose non-user-visible baseline deltas that do not map to a global offset.
    // Memory: prefer public Pstates20 memory clocks vs VBIOS max clocks.
    // This reflects the currently active offset and avoids stale NVML/Pstates delta fields
    // surviving after another tool resets memory to default.
    read_nvml_max_mem_clock();
    const bool globalOffsetBackend = vf_curve_global_gpu_offset_supported();
    const bool nvmlGpuRead = !globalOffsetBackend && g_app.readback.gpuOffset;
    const int nvmlGpuOffsetkHz = nvmlGpuRead ? g_app.gpuClockOffsetkHz : 0;
    int gpuOffsetkHz = resolve_detected_scalar_gpu_offset_khz(
        globalOffsetBackend, uniform_curve_offset_khz(),
        g_app.pstateGpuOffsetkHz, nvmlGpuRead, nvmlGpuOffsetkHz);
    if (gpuOffsetkHz != 0 && !g_app.gpuOffsetRangeKnown) {
        int gpuOffsetMHz = gpuOffsetkHz / 1000;
        g_app.gpuClockOffsetMinMHz = gpuOffsetMHz;
        g_app.gpuClockOffsetMaxMHz = gpuOffsetMHz;
    }
    g_app.gpuClockOffsetkHz = gpuOffsetkHz;
    // Detection replaces the GPU scalar unconditionally, so it owns that
    // scalar's protocol-v14 provenance; see control_readback_policy.h.
    g_app.readback.gpuOffset = gpu_offset_readback_after_detection(
        globalOffsetBackend, g_app.numPopulated, g_app.readback.pstate, nvmlGpuRead);
    // Same running-clock rule passive capture uses (memory_clock_evidence.h).
    int memOffsetkHz = 0;
    if (memory_clock_effective_offset_khz(g_app.pstateMemMaxMHz, g_app.nvmlMemMaxMHz, &memOffsetkHz)) {
        memOffsetkHz = memory_clock_resolve_live_khz(memOffsetkHz, freshMemoryGetter, g_app.memClockOffsetkHz);
        g_app.memClockOffsetkHz = memOffsetkHz;
        g_app.readback.memOffset = true;  // upgrade only; NVML's read survives
        if (!g_app.memOffsetRangeKnown && memOffsetkHz != 0) {
            int memOffsetMHz = mem_display_mhz_from_driver_khz(memOffsetkHz);
            g_app.memClockOffsetMinMHz = memOffsetMHz;
            g_app.memClockOffsetMaxMHz = memOffsetMHz;
        }
    }
}
static bool nvapi_read_offsets() {
    g_app.vfOffsetsHzValid = false;
    const VfBackendSpec* backend = g_app.vfBackend;
    if (!backend || !backend->readSupported) return false;
    HeapBuffer buf(backend->controlBufferSize > 0 ? backend->controlBufferSize : 0x4000);
    if (!buf) return false;
    memset(buf, 0, backend->controlBufferSize);
    if (backend->controlBufferSize > 0x4000) return false;
    if (!nvapi_read_control_table(buf, backend->controlBufferSize)) return false;
    // Same decoder the verified writer adopts its entry table with.
    g_app.vfOffsetsHzValid = vf_control_offsets_decode(backend, buf,
        backend->controlBufferSize, g_app.freqOffsets, g_app.freqOffsetsHz);
    return true;
}
static bool nvapi_set_point(int pointIndex, int freqDelta_kHz) {
    if (pointIndex < 0 || pointIndex >= VF_NUM_POINTS) return false;
    unsigned char vfMaskByte = g_app.vfMask[pointIndex / 8];
    if (!(vfMaskByte & (1u << (pointIndex % 8)))) {
        debug_log("set_point: point %d not in vfMask, skipping\n", pointIndex);
        return false;
    }
    freqDelta_kHz = clamp_freq_delta_khz(freqDelta_kHz);
    const VfBackendSpec* backend = g_app.vfBackend;
    if (!backend || !backend->writeSupported) return false;
    auto func = (NvApiFunc)nvapi_qi(backend->setControlId);
    if (!func) return false;
    HeapBuffer buf(backend->controlBufferSize > 0 ? backend->controlBufferSize : 0x4000);
    if (!buf) return false;
    memset(buf, 0, backend->controlBufferSize);
    if (backend->controlBufferSize > 0x4000) return false;
    if (!nvapi_read_control_table(buf, backend->controlBufferSize)) return false;
    memset(&buf[backend->controlMaskOffset], 0, 32);
    buf[backend->controlMaskOffset + pointIndex / 8] = (unsigned char)(1 << (pointIndex % 8));
    unsigned int deltaOffset = backend->controlEntryBaseOffset + (unsigned int)pointIndex * backend->controlEntryStride + backend->controlEntryDeltaOffset;
    int rawDelta = 0;
    if (!vf_graphics_offset_driver_units(backend, freqDelta_kHz, &rawDelta)) {
        debug_log("set_point: point %d offset %d kHz exceeds driver unit range\n",
            pointIndex, freqDelta_kHz);
        return false;
    }
    if (deltaOffset + sizeof(rawDelta) > backend->controlBufferSize || !buf.write_at(deltaOffset, &rawDelta, sizeof(rawDelta))) {
        return false;
    }
    char phase[128] = {};
    StringCchPrintfA(phase, ARRAY_COUNT(phase), "VF point write: point=%d delta=%d", pointIndex, freqDelta_kHz);
    set_last_apply_phase(phase);
    int ret = func(g_app.gpuHandle, buf);
    debug_log("set_point idx=%d delta=%d ret=%d\n", pointIndex, freqDelta_kHz, ret);
    return ret == 0;
}
// Pstates20 struct size and version for Blackwell
// NVML-based OC/PL functions
#include "gpu_backend_power.cpp"
static bool nvapi_read_pstates() {
    // Read clock data from public NvAPI Pstates20.
    auto func = (NvApiFunc)nvapi_qi(0x6FF81213u);
    g_app.pstateGpuOffsetkHz = 0;
    g_app.pstateMemMaxMHz = 0;
    g_app.readback.pstate = false;
    if (!func) return false;
    nvapiPerfPstates20Info_t info = {};
    info.version = NVAPI_PERF_PSTATES20_INFO_VER3;
    int ret = func(g_app.gpuHandle, &info);
    if (ret != 0) {
        info = {};
        info.version = NVAPI_PERF_PSTATES20_INFO_VER2;
        ret = func(g_app.gpuHandle, &info);
    }
    if (ret != 0) return false;
    g_app.readback.pstate = true;
    unsigned int numPstates = info.numPstates;
    if (numPstates > NVAPI_MAX_GPU_PSTATE20_PSTATES) numPstates = NVAPI_MAX_GPU_PSTATE20_PSTATES;
    unsigned int numClocks = info.numClocks;
    if (numClocks > NVAPI_MAX_GPU_PSTATE20_CLOCKS) numClocks = NVAPI_MAX_GPU_PSTATE20_CLOCKS;
    bool curveRangeAnyFound = false, curveRangeP0Found = false;
    int curveRangeAnyMinkHz = 0, curveRangeAnyMaxkHz = 0;
    int curveRangeP0MinkHz = 0, curveRangeP0MaxkHz = 0;
    auto update_curve_range = [](bool* found, int* minOut, int* maxOut, int minValue, int maxValue) {
        if (!found || !minOut || !maxOut) return;
        if (!*found) {
            *minOut = minValue;
            *maxOut = maxValue;
            *found = true;
            return;
        }
        if (minValue < *minOut) *minOut = minValue;
        if (maxValue > *maxOut) *maxOut = maxValue;
    };
    for (unsigned int pi = 0; pi < numPstates; pi++) {
        const nvapiPstate20Entry_t* pstate = &info.pstates[pi];
        for (unsigned int ci = 0; ci < numClocks; ci++) {
            const nvapiPstate20ClockEntry_t* clock = &pstate->clocks[ci];
            if (clock->domainId == NVAPI_GPU_PUBLIC_CLOCK_GRAPHICS) {
                if (abs(clock->freqDelta_kHz.value) > abs(g_app.pstateGpuOffsetkHz)) {
                    g_app.pstateGpuOffsetkHz = clock->freqDelta_kHz.value;
                }
                if (clock->bIsEditable) {
                    if (pstate->pstateId == NVML_PSTATE_0) {
                        update_curve_range(&curveRangeP0Found, &curveRangeP0MinkHz, &curveRangeP0MaxkHz,
                            clock->freqDelta_kHz.valueRange.min, clock->freqDelta_kHz.valueRange.max);
                    } else {
                        update_curve_range(&curveRangeAnyFound, &curveRangeAnyMinkHz, &curveRangeAnyMaxkHz,
                            clock->freqDelta_kHz.valueRange.min, clock->freqDelta_kHz.valueRange.max);
                    }
                }
            }
        }
    }
    g_app.pstateMemMaxMHz = pstates20_memory_max_mhz(info);
    if (curveRangeP0Found) set_curve_offset_range_khz(curveRangeP0MinkHz, curveRangeP0MaxkHz);
    else if (curveRangeAnyFound) set_curve_offset_range_khz(curveRangeAnyMinkHz, curveRangeAnyMaxkHz);
    return true;
}
// `writtenAgain`: the points a curve write sets anew after this change.
static bool nvapi_set_gpu_offset(int offsetkHz, bool forceWrite, const bool* writtenAgain) {
    if (!vf_curve_global_gpu_offset_supported()) {
        if (!forceWrite && g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz == offsetkHz) return true;
        g_applyScalarShiftEvidence.clear();
        if (writtenAgain && nvapi_offset_rises_to(offsetkHz / 1000, 0) &&
            !nvapi_lower_raised_points(writtenAgain, nullptr)) return false;
        bool exact = false;
        char detail[128] = {};
        set_last_apply_phase("GPU offset NVML write");
        bool ok = nvml_set_clock_offset_domain(NVML_CLOCK_GRAPHICS, offsetkHz / 1000, &exact, detail, sizeof(detail));
        if (!ok) return false;
        nvml_read_clock_offsets(detail, sizeof(detail));
        const bool freshGpuMatch = g_app.readback.gpuOffset &&
            g_app.gpuClockOffsetkHz == offsetkHz;
        nvapi_read_pstates();
        detect_clock_offsets(g_app.readback.memOffset);
        nvapi_read_offsets();
        if (nvapi_read_curve()) rebuild_visible_map();
        return exact || freshGpuMatch;
    }
    int currentGlobalkHz = uniform_curve_offset_khz();
    if (currentGlobalkHz == offsetkHz) return true;
    debug_log("set_gpu_offset current=%d target=%d\n", currentGlobalkHz, offsetkHz);
    int targetOffsets[VF_NUM_POINTS] = {};
    bool pointMask[VF_NUM_POINTS] = {};
    int held = 0;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (g_app.curve[i].freq_kHz == 0) continue;
        // A point the outgoing selective offset left out never had that component.
        const bool leftOut = g_app.appliedGpuOffsetExcludeLowCount > 0 && g_app.appliedGpuOffsetMHz * 1000 == currentGlobalkHz &&
            gpu_offset_component_mhz_for_point(i, 1, g_app.appliedGpuOffsetExcludeLowCount) == 0;
        targetOffsets[i] = clamp_freq_delta_khz(g_app.freqOffsets[i] - (leftOut ? 0 : currentGlobalkHz) + offsetkHz);
        // The curve write that follows sets this one anyway; until then it does not rise.
        if (writtenAgain && writtenAgain[i] && targetOffsets[i] > g_app.freqOffsets[i]) {
            ++held;
            continue;
        }
        pointMask[i] = true;
    }
    if (held) {
        debug_log("set_gpu_offset: %d point(s) keep their offset until the curve write sets them\n", held);
        bool any = false;
        for (int i = 0; i < VF_NUM_POINTS; ++i)
            any |= pointMask[i] && (g_app.vfMask[i / 8] & (1u << (i % 8))) != 0;
        if (!any) return true;
    }
    set_last_apply_phase("GPU offset VF curve write");
    bool exactOk = apply_curve_offsets_verified(targetOffsets, pointMask, 2);
    int uniformkHz = uniform_curve_offset_khz();
    detect_clock_offsets();
    bool functionalOk = (uniformkHz == offsetkHz) || (g_app.gpuClockOffsetkHz == offsetkHz);
    debug_log("set_gpu_offset result exact=%d uniform=%d detected=%d\n",
        exactOk ? 1 : 0, uniformkHz, g_app.gpuClockOffsetkHz);
    return exactOk || functionalOk;
}
#include "gpu_backend_memory_offset.h"
static void rebuild_visible_map() {
    // The flat floor is decided once per topology binding: its end moves with
    // temperature, and the grid must not (vf_writable_point_policy.h).
    if (vf_floor_binding_update(&g_app.vfFloorBinding, g_app.curve,
            g_app.freqOffsets, VF_NUM_POINTS, 0)) {
        const VfFloorTopology& floor = g_app.vfFloorBinding.floor;
        debug_log("vf floor: bound topology key=%08x graphicsEnd=%d first=ci%d"
                  " floorEnd=ci%d floorRun=%d floorMHz=%d\n",
            g_app.vfFloorBinding.topologyKey, floor.graphicsEnd,
            floor.firstPopulated, floor.floorEnd, floor.floorRun, floor.floorMHz);
    }
    g_app.numVisible = 0;
    int populatedOrdinal = 0;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        g_app.populatedOrdinal[i] = -1;
        if (g_app.curve[i].freq_kHz == 0) continue;
        g_app.populatedOrdinal[i] = populatedOrdinal++;
        // Voltage at or above 700 mV, or writable below it -- never the live
        // frequency, which drifts with temperature.
        if (vf_point_listed(g_app.vfFloorBinding.floor, g_app.curve, i)) {
            g_app.visibleMap[g_app.numVisible++] = i;
        }
    }
    // One line per change of the grid's topology, so a layout shift between
    // two reads can be matched to the read that caused it.
    static int lastCount = -1, lastFirstCi = -1, lastLastCi = -1, lastPopulated = -1;
    int firstCi = g_app.numVisible > 0 ? g_app.visibleMap[0] : -1;
    int lastCi = g_app.numVisible > 0 ? g_app.visibleMap[g_app.numVisible - 1] : -1;
    if (g_app.numVisible != lastCount || firstCi != lastFirstCi ||
        lastCi != lastLastCi || populatedOrdinal != lastPopulated) {
        debug_log("vf visibility: visible=%d first=ci%d last=ci%d populated=%d (was visible=%d first=ci%d last=ci%d) minVoltMv=%d\n",
            g_app.numVisible, firstCi, lastCi, populatedOrdinal,
            lastCount, lastFirstCi, lastLastCi, MIN_VISIBLE_VOLT_mV);
        lastCount = g_app.numVisible;
        lastFirstCi = firstCi;
        lastLastCi = lastCi;
        lastPopulated = populatedOrdinal;
    }
}
static bool restore_locked_tail_from_curve_index_exact(int preferredCi) {
    if (preferredCi < 0 || preferredCi >= VF_NUM_POINTS) return false;
    if (g_app.numVisible < 2) return false;
    if (g_app.curve[preferredCi].freq_kHz == 0) return false;
    int preferredVi = -1;
    for (int vi = 0; vi < g_app.numVisible; vi++) {
        if (g_app.visibleMap[vi] == preferredCi) {
            preferredVi = vi;
            break;
        }
    }
    if (preferredVi < 0 || preferredVi >= g_app.numVisible - 1) return false;
    unsigned int lockFreqkHz = g_app.curve[preferredCi].freq_kHz;
    bool hasTail = false;
    for (int j = preferredVi + 1; j < g_app.numVisible; j++) {
        int cj = g_app.visibleMap[j];
        if (g_app.curve[cj].freq_kHz == 0) return false;
        hasTail = true;
        if (g_app.curve[cj].freq_kHz != lockFreqkHz) return false;
    }
    if (!hasTail) return false;
    g_app.lockedVi = preferredVi;
    g_app.lockedCi = preferredCi;
    g_app.lockedFreq = displayed_curve_mhz(lockFreqkHz);
    g_app.lockMode = LOCK_MODE_FLATTEN;
    g_app.guiLockTracksAnchor = true;
    return true;
}
static bool restore_locked_tail_from_curve_index_tolerant(int preferredCi, int minTailPoints) {
    if (preferredCi < 0 || preferredCi >= VF_NUM_POINTS) return false;
    if (g_app.numVisible < 2) return false;
    if (g_app.curve[preferredCi].freq_kHz == 0) return false;
    int preferredVi = -1;
    for (int vi = 0; vi < g_app.numVisible; vi++) {
        if (g_app.visibleMap[vi] == preferredCi) {
            preferredVi = vi;
            break;
        }
    }
    if (preferredVi < 0 || preferredVi >= g_app.numVisible - 1) return false;
    static const int LOCK_TAIL_TOLERANCE_MHZ = 1;
    unsigned int anchorMHz = displayed_curve_mhz(g_app.curve[preferredCi].freq_kHz);
    unsigned int summedMHz = anchorMHz;
    int pointCount = 1;
    int tailPoints = 0;
    for (int j = preferredVi + 1; j < g_app.numVisible; j++) {
        int cj = g_app.visibleMap[j];
        if (g_app.curve[cj].freq_kHz == 0) return false;
        unsigned int pointMHz = displayed_curve_mhz(g_app.curve[cj].freq_kHz);
        if (abs((int)pointMHz - (int)anchorMHz) > LOCK_TAIL_TOLERANCE_MHZ) return false;
        summedMHz += pointMHz;
        pointCount++;
        tailPoints++;
    }
    if (tailPoints < minTailPoints) return false;
    g_app.lockedVi = preferredVi;
    g_app.lockedCi = preferredCi;
    g_app.lockedFreq = (summedMHz + (unsigned int)(pointCount / 2)) / (unsigned int)pointCount;
    g_app.lockMode = LOCK_MODE_FLATTEN;
    g_app.guiLockTracksAnchor = true;
    return true;
}
static void sync_applied_lock_state_from_curve() {
    if (!gui_state_dirty()) {
        g_app.appliedLockVi = g_app.lockedVi;
        g_app.appliedLockCi = g_app.lockedCi;
        g_app.appliedLockFreq = g_app.lockedFreq;
        // Keep the intent invariant: detection never creates pending user
        // intent, so appliedLockMode must track lockMode here.  A divergent
        // pair (lockMode != appliedLockMode) is reserved for real user intent
        // and blocks the snapshot lockMode sync (lock_mode_sync_allowed).
        g_app.appliedLockMode = g_app.lockMode;
    }
}

static void detect_locked_tail_from_curve() {
    const GpuLiveLockOwnershipContext ownershipCtx{
        app_is_service_process(), g_serviceHasActiveDesired,
        g_serviceHasActiveDesired && g_serviceActiveDesired.hasLock,
        g_serviceHasActiveDesired ? g_serviceActiveDesired.lockCi : -1,
        g_serviceHasActiveDesired ? g_serviceActiveDesired.lockMHz : 0u,
        g_app.usingBackgroundService, g_app.appliedLockCi,
        g_app.appliedLockFreq, (int)g_app.appliedLockMode};
    if (!gpu_live_lock_ownership_proven(ownershipCtx)) {
        // Never adopt an unowned live flat tail as appliedLock* or locked* (§5.3 / §8.5).
        // Log read-only recognition for diagnostics; external curves enter intent only via Capture.
        const VfFlatTailRecognition rec = (g_app.numVisible >= 2)
            ? vf_recognize_programmed_flat_tail(g_app.curve, g_app.freqOffsets, g_app.vfFloorBinding.floor, 1, 3)
            : VfFlatTailRecognition{};
        debug_log_on_change("lock detect: ownership=external found=%d anchor=ci%d mv=%u plateau=%u MHz (ignored for applied lock state)\n",
            rec.found ? 1 : 0, rec.found ? rec.anchorCi : -1,
            (rec.found && rec.anchorCi >= 0) ? g_app.curve[rec.anchorCi].volt_uV / 1000u : 0u,
            rec.found ? rec.plateauMHz : 0u);
        return;
    }
    int preferredCi = gpu_live_lock_preferred_ci(ownershipCtx);
    if (!should_auto_detect_locked_tail_from_live_curve()) {
        if (g_app.lockedCi >= 0) debug_log("detect_locked_tail_from_curve: live lock detection suppressed; preserving intent ci=%d mhz=%u\n", g_app.lockedCi, g_app.lockedFreq);
        return;
    }
    if (g_app.numVisible < 2 || preferredCi < 0) return;
    g_app.lockedVi = -1;
    g_app.lockedCi = -1;
    g_app.lockedFreq = 0;
    g_app.lockMode = LOCK_MODE_NONE;
    g_app.guiLockTracksAnchor = true;
    sync_applied_lock_state_from_curve();
    if (restore_locked_tail_from_curve_index_exact(preferredCi)) {
        sync_applied_lock_state_from_curve();
        return;
    }
    if (restore_locked_tail_from_curve_index_tolerant(preferredCi, 1)) {
        sync_applied_lock_state_from_curve();
        return;
    }
    debug_log_on_change("lock detect: ownership=proven preferred=ci%d restore failed\n", preferredCi);
}

#include "gpu_backend_snapshot.h"
