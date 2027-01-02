// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The virtual driver's NvAPI functions, backed by VirtualOsWorld, in the binary
// layout the services parse.

#ifndef GREEN_CURVE_TESTS_SIM_DRIVER_NVAPI_H
#define GREEN_CURVE_TESTS_SIM_DRIVER_NVAPI_H

#include "sim_driver_nvml.h"

namespace gc_sim {

namespace xbar_abi {
constexpr unsigned int kGetControl = 0xF58938F5u;
constexpr unsigned int kSetControl = 0xD14B69CFu;
constexpr unsigned int kVersionV2 = 0x000261A4u;
constexpr unsigned int kClkMeasure = 0x527FC458u;
constexpr unsigned int kVoltRailsGet = 0x465F9BCFu;
constexpr int kIncompatibleVersion = -9;
constexpr unsigned int kMaskOffset = 8u;
constexpr unsigned int kDomainMask = 0xFFu;
constexpr unsigned int kDomainMarker = 0x0Fu;
constexpr unsigned int kEntryBase = 0x124u;
constexpr unsigned int kEntryStride = 0x304u;
constexpr unsigned int kDomainCount = 8u;
constexpr unsigned int kMsvddEntry = 0u;
constexpr unsigned int kXbarEntry = 1u;
constexpr unsigned int kSysEntry = 3u;
constexpr unsigned int kVideoEntry = 4u;
constexpr unsigned int kFreqField = 0x114u;
constexpr unsigned int kMsvddField = 0x118u;
constexpr unsigned int kMeasureDomainXbar = 1u;
constexpr unsigned int kMeasureDomainSys = 2u;
constexpr unsigned int kMeasureValueOffset = 8u;
constexpr unsigned int kVoltRailsValueOffset = 40u;
}  // namespace xbar_abi

// ---------------------------------------------------------------------------
// Virtual NvAPI callbacks
// ---------------------------------------------------------------------------
// One NvAPI call for one GPU.  `err` is 0 when the card answers.
struct SimNvapiCall {
    VirtualOsWorld* world = active_world();
    VirtualGpuDevice* gpu = nullptr;
    unsigned int gpuIdx = 0;
    SimFaultDecision fault{};
    int err = -5;

    SimNvapiCall(void* handle, const void* argument, const char* api, SimFaultOpClass op = SIM_FAULT_OP_READ) {
        if (!world || !argument) return;
        world->enter_driver(api);
        gpu = world->gpu_from_handle(handle, &gpuIdx);
        fault = world->faultScheduler.evaluate(api, op, gpu ? (int)gpuIdx : -1, -1, world->monotonicMs);
        // These calls return a code and a buffer, so a failed read has one form only.
        const bool fails = op == SIM_FAULT_OP_READ ? fault.kind != SIM_FAULT_NONE
            : fault.kind == SIM_FAULT_FAIL_BEFORE_MUTATION || fault.kind == SIM_FAULT_TEMP_UNAVAILABLE ||
              fault.kind == SIM_FAULT_GPU_LOST || fault.kind == SIM_FAULT_NO_PROGRESS;
        if (fails) {
            applied();
            if (fault.kind == SIM_FAULT_NO_PROGRESS) world->advance_time(fault.value > 0 ? (unsigned long long)fault.value : 5000ull);
            err = fault.kind == SIM_FAULT_GPU_LOST ? -6 : -1;
            sim_trace_nvml(world, (int)gpuIdx, -1, api, op != SIM_FAULT_OP_READ, 0, 0, err, fault);
            return;
        }
        err = !gpu || !gpu->present || gpu->nvapiHandleInvalidated ? -6 : 0;
    }
    void applied() const { world->faultScheduler.note_applied(fault.ruleId); }
};

inline int sim_nvapi_init() {
    VirtualOsWorld* w = active_world();
    if (!w || !w->nvapiInstalled) return -1;
    w->enter_driver("NvAPI_Initialize");
    w->nvapiInitialized = true;
    w->nvapiSessionLost = false;
    return 0;
}

inline int sim_nvapi_enum_gpus(GPU_HANDLE* handles, int* count) {
    VirtualOsWorld* w = active_world();
    if (!w || !handles || !count) return -5;
    w->enter_driver("NvAPI_EnumPhysicalGPUs");
    if (!w->nvapiInitialized || w->nvapiSessionLost) return -4;
    int n = 0;
    for (unsigned int i = 0; i < w->gpuCount && n < MAX_GPU_ADAPTERS; ++i) {
        const unsigned int phys = w->nvapiOrder[i];
        if (!w->gpus[phys].present) continue;
        handles[n++] = w->handle_for_gpu(phys);
    }
    *count = n;
    return 0;
}

inline int sim_nvapi_get_name(GPU_HANDLE h, char* out) {
    const SimNvapiCall call(h, out, "NvAPI_GPU_GetFullName");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    std::snprintf(out, 64, "%s", g->profile.name);
    return 0;
}

inline int sim_nvapi_get_pci_ids(GPU_HANDLE h, unsigned int* dev, unsigned int* sub,
                                 unsigned int* rev, unsigned int* ext) {
    const SimNvapiCall call(h, h, "NvAPI_GPU_GetPCIIdentifiers");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (dev) *dev = g->profile.deviceId;
    if (sub) *sub = g->profile.subSystemId;
    if (rev) *rev = g->profile.pciRevisionId;
    if (ext) *ext = g->profile.deviceId >> 16;
    return 0;
}

inline int sim_nvapi_get_bus_id(GPU_HANDLE h, unsigned int* bus) {
    const SimNvapiCall call(h, bus, "NvAPI_GPU_GetBusId");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *bus = g->profile.pciBus;
    return 0;
}

inline int sim_nvapi_get_bus_slot_id(GPU_HANDLE h, unsigned int* slot) {
    const SimNvapiCall call(h, slot, "NvAPI_GPU_GetBusSlotId");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    *slot = g->profile.pciDevice;
    return 0;
}

inline int sim_nvapi_get_arch_info(GPU_HANDLE h, nvapiGpuArchInfo_t* info) {
    const SimNvapiCall call(h, info, "NvAPI_GPU_GetArchInfo");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    info->architecture = g->profile.nvapiArch;
    info->implementation = 1;
    info->revision = g->profile.pciRevisionId;
    return 0;
}

inline int sim_nvapi_vf_read(void* h, void* buffer, int kind) {
    const SimNvapiCall call(h, buffer, kind == 0 ? "vfGetInfo" : kind == 1 ? "vfGetStatus" : "vfGetControl");
    if (call.err) return call.err;
    const VirtualGpuDevice* g = call.gpu;
    if (g->gpuLost) return -6;
    if (kind == 1 && g->vfStatusFails) return -1;
    if (kind == 2 && g->vfControlFails) return -1;
    const VfBackendSpec& b = *g->profile.backend;
    const unsigned int sizes[] = {b.infoBufferSize, b.statusBufferSize, b.controlBufferSize};
    const unsigned int masks[] = {b.infoMaskOffset, b.statusMaskOffset, b.controlMaskOffset};
    const unsigned int versions[] = {b.infoVersion, b.statusVersion, b.controlVersion};
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int version = 0;
    std::memcpy(&version, bytes, 4);
    if (version != ((versions[kind] << 16) | sizes[kind])) return -9;
    std::memset(bytes, 0, sizes[kind]);
    std::memcpy(bytes, &version, 4);

    VFCurvePoint live[VF_NUM_POINTS]{};
    g->evaluate_live_curve(live, nullptr, nullptr);
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if (!g->notEditable[i])
            bytes[masks[kind] + (unsigned int)(i / 8)] |= (unsigned char)(1u << (i % 8));
        if (kind == 1) {
            const unsigned int at = b.statusEntriesOffset + (unsigned int)i * b.statusEntryStride;
            if (g->vfStatusFilledPoints >= 0 && i >= g->vfStatusFilledPoints) continue;
            const unsigned int rawFreq = live[i].freq_kHz * b.graphicsFrequencyScale;
            const unsigned int volt = live[i].volt_uV;
            std::memcpy(bytes + at, &rawFreq, 4);
            std::memcpy(bytes + at + 4, &volt, 4);
        } else if (kind == 2) {
            const unsigned int at = b.controlEntryBaseOffset +
                (unsigned int)i * b.controlEntryStride + b.controlEntryDeltaOffset;
            std::memcpy(bytes + at, &g->rawControlDelta[i], 4);
        }
    }
    return 0;
}

inline int sim_nvapi_vf_info(void* h, void* b) { return sim_nvapi_vf_read(h, b, 0); }
inline int sim_nvapi_vf_status(void* h, void* b) { return sim_nvapi_vf_read(h, b, 1); }
inline int sim_nvapi_vf_control_get(void* h, void* b) { return sim_nvapi_vf_read(h, b, 2); }

inline int sim_nvapi_vf_control_set(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "vfSetControl", SIM_FAULT_OP_WRITE);
    if (call.err) return call.err;
    VirtualOsWorld* const w = call.world;
    VirtualGpuDevice* const g = call.gpu;
    const unsigned int gpuIdx = call.gpuIdx;
    const SimFaultDecision& fd = call.fault;
    if (g->gpuLost) return -6;
    if (g->vfSetFails) return -1;
    const VfBackendSpec& b = *g->profile.backend;
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    unsigned int version = 0;
    std::memcpy(&version, bytes, 4);
    if (version != ((b.controlVersion << 16) | b.controlBufferSize)) return -9;

    ++g->vfWriteCount;
    ++g->totalHardwareWrites;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        call.applied();
        sim_trace_nvml(w, (int)gpuIdx, -1, "vfSetControl", true, 0, 0, 0, fd);
        return 0;
    }
    int selected = 0;
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if ((bytes[b.controlMaskOffset + (unsigned int)(i / 8)] & (1u << (i % 8))) != 0)
            ++selected;
    }
    if (g->ignoreBatchWrites && selected > 1) return 0;
    bool wroteOne = false;
    for (int i = 0; i < g->profile.pointCount && i < VF_NUM_POINTS; ++i) {
        if ((bytes[b.controlMaskOffset + (unsigned int)(i / 8)] & (1u << (i % 8))) == 0)
            continue;
        if (g->ignoreVfMask[i] || g->notEditable[i]) continue;
        if (g->onePointPerBatchWrite && wroteOne) continue;
        const unsigned int at = b.controlEntryBaseOffset +
            (unsigned int)i * b.controlEntryStride + b.controlEntryDeltaOffset;
        int rawDelta = 0;
        std::memcpy(&rawDelta, bytes + at, 4);
        if (g->vfOffsetStepKHz || g->vfOffsetHighestKHz) {
            int kHz = vf_graphics_offset_khz(&b, rawDelta);
            if (g->vfOffsetHighestKHz && kHz > g->vfOffsetHighestKHz) kHz = g->vfOffsetHighestKHz;
            const int step = g->vfOffsetStepKHz ? g->vfOffsetStepKHz : 1;
            kHz = (kHz >= 0 ? kHz : kHz - step + 1) / step * step;
            rawDelta = kHz * (int)vf_graphics_frequency_scale(&b);
        }
        g->rawControlDelta[i] = rawDelta;
        wroteOne = true;
    }
    g->check_overdrive(gpuIdx, "vfSetControl");
    const int rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION ? -1 : 0;
    if (rc) call.applied();
    sim_trace_nvml(w, (int)gpuIdx, -1, "vfSetControl", true, selected, 0, rc, fd);
    return rc;
}

inline int sim_nvapi_client_locks_get(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "clientLocksGet");
    if (call.err) return call.err;
    if (call.gpu->gpuLost) return -6;
    const VirtualGpuDevice* g = call.gpu;
    if (!g->profile.supportsClientLockTable) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int ver = 0;
    std::memcpy(&ver, bytes, 4);
    if (ver != NVAPI_CLIENT_LOCK_TABLE_VERSION_WORD) return -9;
    std::memset(bytes, 0, NVAPI_CLIENT_LOCK_TABLE_SIZE);
    std::memcpy(bytes, &ver, 4);
    const unsigned int count = 8u;
    std::memcpy(bytes + NVAPI_CLIENT_LOCK_TABLE_COUNT_OFFSET, &count, 4);
    for (unsigned int i = 0; i < count; ++i) {
        const unsigned int at = NVAPI_CLIENT_LOCK_TABLE_ENTRIES_OFFSET +
            i * NVAPI_CLIENT_LOCK_TABLE_ENTRY_STRIDE;
        std::memcpy(bytes + at, &i, 4);
        unsigned int mode = NVAPI_CLIENT_LOCK_MODE_NONE;
        unsigned int value = 0;
        if (g->pinActive && i == NVAPI_CLIENT_LOCK_ENTRY_GRAPHICS_MAX && g->pinMaxMHz > 0) {
            mode = NVAPI_CLIENT_LOCK_MODE_FREQUENCY;
            value = g->pinMaxMHz * 1000u;
        } else if (g->pinActive && i == NVAPI_CLIENT_LOCK_ENTRY_GRAPHICS_MIN && g->pinMinMHz > 0) {
            mode = NVAPI_CLIENT_LOCK_MODE_FREQUENCY;
            value = g->pinMinMHz * 1000u;
        } else if (g->voltageLockActive && i == NVAPI_CLIENT_LOCK_ENTRY_VOLTAGE) {
            mode = NVAPI_CLIENT_LOCK_MODE_VOLTAGE;
            value = g->voltageLockUv;
        }
        std::memcpy(bytes + at + NVAPI_CLIENT_LOCK_ENTRY_MODE_OFFSET, &mode, 4);
        std::memcpy(bytes + at + NVAPI_CLIENT_LOCK_ENTRY_VALUE_OFFSET, &value, 4);
    }
    return 0;
}

inline int sim_nvapi_xbar_get(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "xbarGetControl");
    if (call.err) return call.err;
    if (call.gpu->gpuLost) return -6;
    const VirtualGpuDevice* g = call.gpu;
    if (!g->profile.supportsXbarV2) return xbar_abi::kIncompatibleVersion;
    auto* bytes = static_cast<unsigned char*>(buffer);
    // The buffer is as large as its version word says; only then it may be filled.
    unsigned int ver = 0;
    std::memcpy(&ver, bytes, 4);
    if (ver != xbar_abi::kVersionV2) return xbar_abi::kIncompatibleVersion;
    std::memset(bytes, 0, ver & 0xFFFFu);
    std::memcpy(bytes, &ver, 4);
    unsigned int mask = xbar_abi::kDomainMask;
    std::memcpy(bytes + xbar_abi::kMaskOffset, &mask, 4);
    for (unsigned int i = 0; i < xbar_abi::kDomainCount; ++i) {
        const unsigned int at = xbar_abi::kEntryBase + i * xbar_abi::kEntryStride;
        unsigned int marker = xbar_abi::kDomainMarker;
        std::memcpy(bytes + at, &marker, 4);
    }
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kXbarEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->xbarOffsetKhz, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kMsvddEntry * xbar_abi::kEntryStride + xbar_abi::kMsvddField,
                &g->xbarMsvddOffsetUv, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kSysEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->sysClkOffsetKhz, 4);
    std::memcpy(bytes + xbar_abi::kEntryBase + xbar_abi::kVideoEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField,
                &g->videoClkOffsetKhz, 4);
    return 0;
}

inline int sim_nvapi_xbar_set(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "xbarSetControl", SIM_FAULT_OP_WRITE);
    if (call.err) return call.err;
    VirtualOsWorld* const w = call.world;
    VirtualGpuDevice* const g = call.gpu;
    const unsigned int gpuIdx = call.gpuIdx;
    const SimFaultDecision& fd = call.fault;
    if (g->gpuLost) return -6;
    if (!g->profile.supportsXbarV2) return xbar_abi::kIncompatibleVersion;
    if (fd.kind == SIM_FAULT_SILENT_NOOP) {
        w->faultScheduler.note_applied(fd.ruleId);
        sim_trace_nvml(w, (int)gpuIdx, -1, "xbarSetControl", true, 0, 0, 0, fd);
        return 0;
    }
    if (fd.kind == SIM_FAULT_RESET_HARDWARE) {
        g->reset_hardware_to_stock();
        w->faultScheduler.note_applied(fd.ruleId);
    }
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    std::memcpy(&g->xbarOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kXbarEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    std::memcpy(&g->xbarMsvddOffsetUv,
                bytes + xbar_abi::kEntryBase + xbar_abi::kMsvddEntry * xbar_abi::kEntryStride + xbar_abi::kMsvddField, 4);
    std::memcpy(&g->sysClkOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kSysEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    std::memcpy(&g->videoClkOffsetKhz,
                bytes + xbar_abi::kEntryBase + xbar_abi::kVideoEntry * xbar_abi::kEntryStride + xbar_abi::kFreqField, 4);
    ++g->xbarWriteCount;
    ++g->totalHardwareWrites;
    const int rc = fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION ? -1 : 0;
    if (fd.kind == SIM_FAULT_FAIL_AFTER_MUTATION) w->faultScheduler.note_applied(fd.ruleId);
    sim_trace_nvml(w, (int)gpuIdx, -1, "xbarSetControl", true, g->xbarOffsetKhz, g->sysClkOffsetKhz, rc, fd);
    return rc;
}

inline int sim_nvapi_clk_measure(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "clockMeasure");
    if (call.err) return call.err;
    if (call.gpu->gpuLost) return -6;
    const VirtualGpuDevice* g = call.gpu;
    if (!g->profile.supportsXbarV2) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int domain = 0;
    std::memcpy(&domain, bytes + 4, 4);
    unsigned int khz = 1800000u;
    if (domain == xbar_abi::kMeasureDomainXbar) khz = (unsigned int)(2100000 + g->xbarOffsetKhz);
    else if (domain == xbar_abi::kMeasureDomainSys) khz = (unsigned int)(1900000 + g->sysClkOffsetKhz);
    std::memcpy(bytes + xbar_abi::kMeasureValueOffset, &khz, 4);
    return 0;
}

inline int sim_nvapi_volt_rails_get(void* h, void* buffer) {
    const SimNvapiCall call(h, buffer, "voltRailsGet");
    if (call.err) return call.err;
    if (call.gpu->gpuLost) return -6;
    const VirtualGpuDevice* g = call.gpu;
    if (!g->profile.supportsVoltRails) return -9;
    auto* bytes = static_cast<unsigned char*>(buffer);
    unsigned int uv = (unsigned int)(850000 + g->xbarMsvddOffsetUv);
    std::memcpy(bytes + xbar_abi::kVoltRailsValueOffset, &uv, 4);
    return 0;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_DRIVER_NVAPI_H
