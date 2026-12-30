// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_LINUX_MEMORY_CURVE_PRESERVATION_H
#define GREEN_CURVE_LINUX_MEMORY_CURVE_PRESERVATION_H
#include "vf_exact_control_write.h"
#include "linux_memory_curve_policy.h"
#include "linux_daemon_deadline_policy.h"

static bool linux_apply_memory_preserving_curve(LinuxGpuState* g, const DesiredSettings* d,
    const LinuxHardwareSnapshot* snapshot, unsigned long long deadline,
    bool* refusedBeforeWriteOut = nullptr) {
    if (refusedBeforeWriteOut) *refusedBeforeWriteOut = false;
    if (!d->hasMemOffset) { if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true; return false; }
    char why[192]{};
    if (!linux_memory_curve_precheck(g, d, snapshot, why, sizeof(why))) {
        lb_log("mem-curve: refused before memory write: %s\n", why);
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    const bool preserve = snapshot->curveValid && !d->resetOcBeforeApply;
    gc_i64 heldHz[VF_NUM_POINTS]{};
    unsigned int heldVoltage[VF_NUM_POINTS]{};
    bool mask[VF_NUM_POINTS]{};
    unsigned char membership[32]{};
    const VfBackendSpec* backend = g->backend;
    void* handle = g->gpuHandle;
    const GpuAdapterInfo binding = g->selectedGpu;
    if (preserve) {
        if (!nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid) {
            lb_log("mem-curve: fresh exact pre-write controls unavailable\n");
            if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
            return false;
        }
        memcpy(membership, g->vfMask, sizeof(membership));
        auto fresh = std::make_unique<LinuxHardwareSnapshot>(*snapshot);
        for (int i = 0; i < VF_NUM_POINTS; ++i) {
            heldHz[i] = g->freqOffsetsHz[i]; heldVoltage[i] = g->curve[i].volt_uV;
            const bool pop = g->curve[i].freq_kHz != 0;
            mask[i] = pop && (membership[i / 8] & (1u << (i % 8)));
            if (snapshot->curveTopologyCaptured &&
                (pop != snapshot->curvePopulated[i] ||
                 (pop && heldVoltage[i] != snapshot->curveVoltages[i]) ||
                 mask[i] != snapshot->curveMask[i])) {
                lb_log("mem-curve: topology or editable mask changed before memory write ci=%d\n", i);
                if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
                return false;
            }
            fresh->curveMask[i] = pop; fresh->curveOffsetsHz[i] = heldHz[i];
        }
        if (!linux_memory_curve_precheck(g, d, fresh.get(), why, sizeof(why))) {
            lb_log("mem-curve: fresh controls refused before memory write: %s\n", why);
            if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
            return false;
        }
    }
    int effective = nvml_mem_effective_mhz_from_display_mhz(d->memOffsetMHz);
    if (d->memOffsetPrecise && !memory_offset_effective_mhz_from_hz(d->memOffsetHz, &effective)) {
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    lb_log("offset: apply domain=%u display=%d effective=%d preserveVF=%d\n",
        (unsigned)NVML_CLOCK_MEM, d->memOffsetMHz, effective, preserve ? 1 : 0);
    const gc_u32 exactSurface = d->memOffsetPrecise
        ? (d->memOffsetSurface ? d->memOffsetSurface : snapshot->memOffsetSurface)
        : (gc_u32)CLOCK_OFFSET_SURFACE_UNSPECIFIED;
    if (!nvml_set_clock_offset(g, NVML_CLOCK_MEM, effective, exactSurface)) return false;
    if (!preserve) return true;
    if (g->gpuHandle != handle || g->backend != backend || !gpu_adapter_info_equal(&binding, &g->selectedGpu) ||
        !nvapi_read_vf_snapshot(g, why, sizeof(why)) || memcmp(membership, g->vfMask, sizeof(membership))) {
        lb_log("mem-curve: binding or membership changed before preservation\n"); return false;
    }
    for (int i = 0; i < VF_NUM_POINTS; ++i) if (heldVoltage[i] != g->curve[i].volt_uV) {
        lb_log("mem-curve: topology changed before preservation ci=%d\n", i); return false;
    }
    using Function = int (*)(void*, void*);
    struct IO {
        void* handle;
        Function get, set;
        unsigned long long deadline;
        bool read(unsigned char* bytes, size_t) { return get(handle, bytes) == 0; }
        bool write(unsigned char* bytes, size_t) { return set(handle, bytes) == 0; }
        bool mayWrite() { return !deadline || pl_monotonic_ms() < deadline; }
    } io{handle, (Function)g->nvapiQi(backend->getControlId), (Function)g->nvapiQi(backend->setControlId), deadline};
    if (!io.get || !io.set) return false;
    const auto result = vf_exact_control_write(backend, membership, mask, heldHz, 3, io);
    lb_log("mem-curve: status=%d points=%d writes=%d firstCi=%d targetHz=%lld actualHz=%lld\n",
        (int)result.status, result.points, result.writes, result.firstCi, result.targetHz, result.actualHz);
    if (result.status != VF_EXACT_VERIFIED || !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid) return false;
    for (int i = 0; i < VF_NUM_POINTS; ++i) if (mask[i] && g->freqOffsetsHz[i] != heldHz[i]) return false;
    return true;
}

template <typename WriteFn, typename VerifyFn>
static bool linux_memory_release_preserving_curve(LinuxGpuState* g, const DesiredSettings* d,
    const LinuxHardwareSnapshot* snapshot, unsigned long long deadline, WriteFn&& writeMemory,
    VerifyFn&& verifyMemory, bool* refusedBeforeWriteOut = nullptr) {
    if (refusedBeforeWriteOut) *refusedBeforeWriteOut = false;
    char why[192] = {};
    const bool preserve = snapshot && snapshot->curveValid && (!d || !d->resetOcBeforeApply);
    gc_i64 heldHz[VF_NUM_POINTS] = {};
    unsigned int heldVoltage[VF_NUM_POINTS] = {};
    bool populated[VF_NUM_POINTS] = {};
    bool mask[VF_NUM_POINTS] = {};
    unsigned char membership[32] = {};
    const VfBackendSpec* backend = g->backend;
    void* handle = g->gpuHandle;
    const GpuAdapterInfo binding = g->selectedGpu;
    if (preserve) {
        if (!g->backend || !g->nvapiQi || !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid) {
            if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
            return false;
        }
        memcpy(membership, g->vfMask, sizeof(membership));
        for (int i = 0; i < VF_NUM_POINTS; ++i) {
            heldHz[i] = g->freqOffsetsHz[i]; heldVoltage[i] = g->curve[i].volt_uV;
            populated[i] = g->curve[i].freq_kHz != 0;
            mask[i] = populated[i] && (membership[i / 8] & (1u << (i % 8))) != 0;
            if ((snapshot->curveTopologyCaptured && (populated[i] != snapshot->curvePopulated[i] ||
                 (populated[i] && heldVoltage[i] != snapshot->curveVoltages[i]))) || mask[i] != snapshot->curveMask[i]) {
                if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
                return false;
            }
        }
    }
    if (!writeMemory()) return false;
    if (!preserve) return verifyMemory();
    if (g->gpuHandle != handle || g->backend != backend || !gpu_adapter_info_equal(&binding, &g->selectedGpu) ||
        !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid ||
        memcmp(membership, g->vfMask, sizeof(membership)) != 0)
        return false;
    bool clobbered = false;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        const bool livePop = g->curve[i].freq_kHz != 0;
        if (livePop != populated[i] || (populated[i] && heldVoltage[i] != g->curve[i].volt_uV)) return false;
        if (populated[i] && g->freqOffsetsHz[i] != heldHz[i]) { if (!mask[i]) return false; clobbered = true; }
    }
    if (!clobbered) return verifyMemory();
    if (!backend->writeSupported) return false;
    using Function = int (*)(void*, void*);
    struct IO {
        void* handle; Function get, set; unsigned long long deadline;
        bool read(unsigned char* bytes, size_t) { return get(handle, bytes) == 0; }
        bool write(unsigned char* bytes, size_t) { return set(handle, bytes) == 0; }
        bool mayWrite() { return !deadline || pl_monotonic_ms() < deadline; }
    } io{handle, (Function)g->nvapiQi(backend->getControlId), (Function)g->nvapiQi(backend->setControlId), deadline};
    if (!io.get || !io.set) return false;
    const auto r = vf_exact_control_write(backend, membership, mask, heldHz, 3, io);
    if (r.status != VF_EXACT_VERIFIED || !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid)
        return false;
    for (int i = 0; i < VF_NUM_POINTS; ++i)
        if ((g->curve[i].freq_kHz != 0) != populated[i] ||
            (populated[i] && (heldVoltage[i] != g->curve[i].volt_uV || g->freqOffsetsHz[i] != heldHz[i])))
            return false;
    return verifyMemory();
}
#endif
