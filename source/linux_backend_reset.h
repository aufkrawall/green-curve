// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_backend_mutation.cpp after the shared rollback helpers.
#pragma once

struct LinuxResetTransactionContext {
    LinuxGpuState* gpu;
    const LinuxHardwareSnapshot* snapshot;
    LinuxApplyCeilingTransaction* ceiling;
    bool preserveCurveAcrossMemoryReset;
    unsigned int expectedFanCount;
    gc_u64 expectedTopologySignature;
    gc_u64 capturedTopologySignature;
    unsigned int refusedBeforeWritePhases;
    unsigned int plannedPhases;
    // Raised points were already taken down by the offset phase.
    bool curveTouchedEarly;
};

// Taking a negative offset back raises every point.  Raised points of the
// user's own would run above both settings until the curve phase, so they come
// down first.  Lowered points stay: they are what holds the curve down.
static void linux_reset_lower_raised_points(LinuxResetTransactionContext* context) {
    LinuxGpuState* g = context->gpu;
    if (!(context->plannedPhases & LINUX_MUTATION_CURVE) || !context->snapshot->gpuOffsetValid ||
        context->snapshot->gpuOffsetMHz >= 0 || !linux_rollback_refresh_vf(g)) return;
    int zeros[VF_NUM_POINTS] = {}, count = 0;
    bool raised[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        raised[ci] = g->curve[ci].freq_kHz != 0 && g->freqOffsets[ci] > 0 &&
            (g->vfMask[ci / 8] & (1u << (ci % 8))) != 0;
        count += raised[ci] ? 1 : 0;
    }
    if (!count) return;
    context->curveTouchedEarly = true;
    const bool ok = apply_curve_offsets_verified(g, zeros, raised, 25);
    lb_log("reset: lowered %d raised point(s) before the %d MHz offset is taken back ok=%d\n",
           count, context->snapshot->gpuOffsetMHz, ok ? 1 : 0);
}

// Memory-only owned Reset must not silently erase an unrelated programmed VF
// curve: capture exact VF offsets before resetting memory, re-read afterward,
// and restore/verify if the driver clobbered any editable point. Any change
// to a populated non-editable point or live topology/mask fails closed.
static bool linux_reset_memory_preserving_curve(LinuxGpuState* g,
                                                const LinuxHardwareSnapshot* snapshot,
                                                unsigned long long deadline,
                                                gc_u64 expectedTopologySignature,
                                                gc_u64 capturedTopologySignature,
                                                bool* refusedBeforeWriteOut) {
    if (refusedBeforeWriteOut) *refusedBeforeWriteOut = false;
    char why[192] = {};
    if (!snapshot || !snapshot->curveValid || !g->backend || !g->nvapiQi ||
        !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid) {
        lb_log("reset memory: VF preimage unavailable to preserve unrelated curve\n");
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    const gc_u64 liveTopology = linux_backend_topology_signature(g);
    if ((expectedTopologySignature != 0 && liveTopology != expectedTopologySignature) ||
        (capturedTopologySignature != 0 && liveTopology != capturedTopologySignature)) {
        lb_log("reset memory: VF topology changed on final pre-write read (%llu vs expected=%llu captured=%llu)\n",
               (unsigned long long)liveTopology, (unsigned long long)expectedTopologySignature,
               (unsigned long long)capturedTopologySignature);
        if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
        return false;
    }
    gc_i64 heldHz[VF_NUM_POINTS] = {};
    unsigned int heldVoltage[VF_NUM_POINTS] = {};
    bool populated[VF_NUM_POINTS] = {};
    bool mask[VF_NUM_POINTS] = {};
    unsigned char membership[32] = {};
    memcpy(membership, g->vfMask, sizeof(membership));
    const VfBackendSpec* backend = g->backend;
    void* handle = g->gpuHandle;
    const GpuAdapterInfo binding = g->selectedGpu;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        heldHz[i] = g->freqOffsetsHz[i];
        heldVoltage[i] = g->curve[i].volt_uV;
        populated[i] = g->curve[i].freq_kHz != 0;
        mask[i] = populated[i] && (membership[i / 8] & (1u << (i % 8))) != 0;
        if ((snapshot->curveTopologyCaptured &&
             (populated[i] != snapshot->curvePopulated[i] ||
              (populated[i] && heldVoltage[i] != snapshot->curveVoltages[i]))) ||
            mask[i] != snapshot->curveMask[i]) {
            lb_log("reset memory: VF populated/editable mask changed on final pre-write read at point %d\n", i);
            if (refusedBeforeWriteOut) *refusedBeforeWriteOut = true;
            return false;
        }
    }
    if (!linux_write_reset_memory(g, {snapshot->resetMemory.validMask, 0, 0}))
        return false;
    if (g->gpuHandle != handle || g->backend != backend ||
        !gpu_adapter_info_equal(&binding, &g->selectedGpu) ||
        !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid ||
        memcmp(membership, g->vfMask, sizeof(membership)) != 0) {
        lb_log("reset memory: VF topology/binding changed during curve preservation check\n");
        return false;
    }
    bool clobbered = false;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        const bool livePopulated = g->curve[i].freq_kHz != 0;
        if (livePopulated != populated[i] || (populated[i] && heldVoltage[i] != g->curve[i].volt_uV)) {
            lb_log("reset memory: VF point %d topology changed after memory write\n", i);
            return false;
        }
        if (!populated[i]) continue;
        if (g->freqOffsetsHz[i] != heldHz[i]) {
            if (!mask[i]) {
                lb_log("reset memory: driver modified non-editable VF point %d (%lld -> %lld Hz)\n",
                       i, (long long)heldHz[i], (long long)g->freqOffsetsHz[i]);
                return false;
            }
            clobbered = true;
        }
    }
    if (!clobbered) return true;
    if (!backend->writeSupported) {
        lb_log("reset memory: driver clobbered unrelated VF curve and VF writes are unsupported\n");
        return false;
    }
    using Function = int (*)(void*, void*);
    struct IO {
        void* handle;
        Function get, set;
        unsigned long long deadline;
        bool read(unsigned char* bytes, size_t) { return get(handle, bytes) == 0; }
        bool write(unsigned char* bytes, size_t) { return set(handle, bytes) == 0; }
        bool mayWrite() { return !deadline || pl_monotonic_ms() < deadline; }
    } io{handle, (Function)g->nvapiQi(backend->getControlId),
         (Function)g->nvapiQi(backend->setControlId), deadline};
    if (!io.get || !io.set) return false;
    const auto result = vf_exact_control_write(backend, membership, mask, heldHz, 3, io);
    if (result.status != VF_EXACT_VERIFIED ||
        !nvapi_read_vf_snapshot(g, why, sizeof(why)) || !g->vfOffsetsHzValid)
        return false;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        const bool livePopulated = g->curve[i].freq_kHz != 0;
        if (livePopulated != populated[i] || (populated[i] && heldVoltage[i] != g->curve[i].volt_uV))
            return false;
        if (populated[i] && g->freqOffsetsHz[i] != heldHz[i]) return false;
    }
    return true;
}

static bool linux_reset_transaction_step(void* opaque, unsigned int phase) {
    LinuxResetTransactionContext* context = (LinuxResetTransactionContext*)opaque;
    LinuxGpuState* g = context->gpu;
    switch (phase) {
        case LINUX_MUTATION_LOCK: {
            if (context->snapshot->resetMemory.validMask != 0 &&
                !linux_reset_memory_matches(g, {context->snapshot->resetMemory.validMask, 0, 0}))
                return false;
            bool noControl = linux_clock_control_proven_absent(g, *context->ceiling);
            bool ok = linux_finalize_named_graphics_reset(g, [&] {
                return noControl || linux_release_locked_clocks(g, *context->ceiling);
            });
            if (noControl)
                lb_log("reset: NVML locked-clock domain absent on Pascal;"
                       " continuing with mutable domains\n");
            if (ok) g->retainedTransitionCeilingMHz = 0;
            return ok;
        }
        case LINUX_MUTATION_GPU_OFFSET:
            linux_reset_lower_raised_points(context);
            if (g->graphicsRecovery.covered) return linux_reset_named_graphics(g, false);
            return nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, 0);
        case LINUX_MUTATION_MEM_OFFSET:
            if (context->preserveCurveAcrossMemoryReset) {
                bool refusedBeforeWrite = false;
                if (linux_reset_memory_preserving_curve(g, context->snapshot,
                        pl_monotonic_ms() + GC_DAEMON_HARDWARE_WRITE_BUDGET_MS,
                        context->expectedTopologySignature,
                        context->capturedTopologySignature, &refusedBeforeWrite))
                    return true;
                if (refusedBeforeWrite)
                    context->refusedBeforeWritePhases |= LINUX_MUTATION_MEM_OFFSET;
                return false;
            }
            return linux_write_reset_memory(g, {context->snapshot->resetMemory.validMask, 0, 0});
        case LINUX_MUTATION_POWER: {
            unsigned int expectedDefaultmW = g->powerLimitDefaultmW > 0
                ? (unsigned int)g->powerLimitDefaultmW : 0;
            bool ok = expectedDefaultmW > 0 && g->nvml.setPowerLimit &&
                g->nvml.setPowerLimit(g->nvmlDevice, expectedDefaultmW) == NVML_SUCCESS;
            unsigned int currentmW = 0;
            unsigned int defaultmW = 0;
            bool pairValid = ok &&
                linux_read_power_limit_pair(g, &currentmW, &defaultmW);
            g->powerLimitCurrentmW = currentmW > 0 ? (int)currentmW : 0;
            g->powerLimitDefaultmW = defaultmW > 0 ? (int)defaultmW : 0;
            return pairValid && currentmW == expectedDefaultmW &&
                   defaultmW == expectedDefaultmW;
        }
        case LINUX_MUTATION_CURVE: {
            char why[192] = {};
            if (!g->backend || !g->nvapiQi ||
                !nvapi_read_vf_snapshot(g, why, sizeof(why))) {
                lb_log("reset curve: live VF snapshot unavailable before curve reset (%s)\n", why);
                context->refusedBeforeWritePhases |= LINUX_MUTATION_CURVE;
                return false;
            }
            const gc_u64 liveTopology = linux_backend_topology_signature(g);
            if ((context->expectedTopologySignature != 0 &&
                 liveTopology != context->expectedTopologySignature) ||
                (context->capturedTopologySignature != 0 &&
                 liveTopology != context->capturedTopologySignature)) {
                lb_log("reset curve: VF topology changed before curve write (%llu vs expected=%llu captured=%llu)\n",
                       (unsigned long long)liveTopology,
                       (unsigned long long)context->expectedTopologySignature,
                       (unsigned long long)context->capturedTopologySignature);
                context->refusedBeforeWritePhases |= LINUX_MUTATION_CURVE;
                return false;
            }
            if (context->snapshot && context->snapshot->curveValid) {
                for (int i = 0; i < VF_NUM_POINTS; ++i) {
                    const bool liveMask = g->curve[i].freq_kHz != 0 &&
                        (g->vfMask[i / 8] & (1u << (i % 8))) != 0;
                    if (liveMask != context->snapshot->curveMask[i]) {
                        lb_log("reset curve: VF editable mask changed before curve write at point %d\n", i);
                        context->refusedBeforeWritePhases |= LINUX_MUTATION_CURVE;
                        return false;
                    }
                }
            }
            int targets[VF_NUM_POINTS] = {};
            gc_i64 targetsHz[VF_NUM_POINTS] = {};
            bool mask[VF_NUM_POINTS] = {};
            (void)linux_vf_baseline_reset_mask(g->curve, nullptr, mask, g->vfMask);
            return apply_curve_offsets_verified(g, targets, mask, 25, targetsHz, mask);
        }
        case LINUX_MUTATION_FAN:
            return nvml_set_fan(g, FAN_MODE_AUTO, true, 0, context->expectedFanCount);
        case LINUX_MUTATION_XBAR:
            return linux_xbar_write_owned(g, 0, 0, true, true);
        case LINUX_MUTATION_SYS_CLK:
            return linux_xbar_write_entry(g, XBAR_PINNED_SYS_ENTRY_INDEX, 0);
        case LINUX_MUTATION_VIDEO_CLK:
            return linux_xbar_write_entry(g, XBAR_PINNED_VIDEO_ENTRY_INDEX, 0);
        default:
            return false;
    }
}

static bool linux_reset_transaction_rollback(void* opaque, unsigned int phases) {
    LinuxResetTransactionContext* context = (LinuxResetTransactionContext*)opaque;
    const unsigned int writtenPhases = (phases & ~context->refusedBeforeWritePhases) |
        (context->curveTouchedEarly ? (unsigned int)LINUX_MUTATION_CURVE : 0u);
    if (writtenPhases == 0) return true;
    char rollback[256] = {};
    return linux_backend_restore_snapshot(context->gpu, *context->ceiling, context->snapshot,
                                          writtenPhases, rollback, sizeof(rollback));
}

static bool linux_reset_required_owned_supported(const LinuxGpuState* g,
                                                 const LinuxHardwareSnapshot* snapshot,
                                                 gc_u32 requiredOwnedDomains) {
    if (!requiredOwnedDomains) return true;
    if (!g || !snapshot) return false;
    if (!linux_reset_owned_domains_supported(requiredOwnedDomains,
            snapshot->availableMutationDomains, g->powerLimitDefaultmW))
        return false;
    if ((requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_FAN) &&
        ((snapshot->fanCountReported && snapshot->fanCount == 0) ||
         (g->ownedFanCount > 0 && (!snapshot->fanValid || snapshot->fanCount < g->ownedFanCount))))
        return false;
    if ((requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) &&
        (!g->backend || !g->backend->writeSupported))
        return false;
    return true;
}

// A driver that cannot say who controls its fans gives Reset nothing to restore
// there.  That must not block the other controls when this daemon never drove a
// fan; the fan phase is then left out.
static bool linux_reset_fan_was_never_ours(const LinuxGpuState* g, const LinuxHardwareSnapshot* snapshot,
                                           const LinuxResetOwnershipPlan& plan) {
    const bool never = !snapshot->fanValid && !g->fanOwnershipMarkerActive &&
        g->ownedFanCount == 0 && g->persistedOwnedFanCount == 0 &&
        !(plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_FAN);
    if (never && !(snapshot->fanCountReported && snapshot->fanCount == 0))
        lb_log("reset: the driver does not report who controls the fans and none was taken; leaving them alone\n");
    return never;
}

static bool linux_reset_owned_fallback_allowed(const LinuxGpuState* g,
                                               const LinuxHardwareSnapshot* snapshot,
                                               LinuxResetOwnershipPlan plan) {
    if (!g || !snapshot || !plan.allowOwnedOnlyFallback) return false;
    if (plan.verifiedEmptyRelease) return plan.requiredOwnedDomains == 0u;
    if (!plan.requiredOwnedDomains ||
        !linux_reset_required_owned_supported(g, snapshot, plan.requiredOwnedDomains))
        return false;
    // Memory-only owned release must be able to read the VF curve to prove
    // no unrelated VF programming was erased by the memory setter, and an
    // unattached owned-only Reset must never perform VF-preserving writes.
    if ((plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) &&
        !(plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) &&
        ((plan.forceOwnedOnly && plan.expectedTopologySignature == 0) ||
         !snapshot->curveValid || !g->backend || !g->nvapiQi))
        return false;
    return true;
}

static bool linux_reset_snapshot_covers_phases(const LinuxHardwareSnapshot* rollbackSnapshot,
                                               const LinuxHardwareSnapshot* currentSnapshot,
                                               unsigned int phases,
                                               unsigned int ownedFanCount = 0) {
    if (!rollbackSnapshot || !rollbackSnapshot->valid) return false;
    if ((phases & LINUX_MUTATION_POWER) && !rollbackSnapshot->powerValid) return false;
    if ((phases & LINUX_MUTATION_FAN)) {
        if (!rollbackSnapshot->fanValid || rollbackSnapshot->fanCount == 0 ||
            (ownedFanCount > 0 && rollbackSnapshot->fanCount < ownedFanCount)) return false;
        if (currentSnapshot && currentSnapshot->fanValid &&
            rollbackSnapshot->fanCount != currentSnapshot->fanCount) return false;
    }
    const bool needsCurveCoverage = (phases & LINUX_MUTATION_CURVE) != 0 ||
        ((phases & LINUX_MUTATION_MEM_OFFSET) != 0 && currentSnapshot && currentSnapshot->curveValid);
    if (needsCurveCoverage) {
        if (!rollbackSnapshot->curveValid) return false;
        if (currentSnapshot && currentSnapshot->curveValid) {
            for (int i = 0; i < VF_NUM_POINTS; ++i) {
                if (currentSnapshot->curveMask[i] != rollbackSnapshot->curveMask[i]) return false;
                if (rollbackSnapshot->curveTopologyCaptured && currentSnapshot->curveTopologyCaptured &&
                    (currentSnapshot->curvePopulated[i] != rollbackSnapshot->curvePopulated[i] ||
                     (currentSnapshot->curvePopulated[i] &&
                      currentSnapshot->curveVoltages[i] != rollbackSnapshot->curveVoltages[i])))
                    return false;
            }
        }
    }
    if ((phases & LINUX_MUTATION_GPU_OFFSET)) {
        if (!rollbackSnapshot->gpuOffsetValid && !rollbackSnapshot->graphicsPreimage.validMask)
            return false;
        if (currentSnapshot &&
            rollbackSnapshot->graphicsPreimage.validMask != currentSnapshot->graphicsPreimage.validMask)
            return false;
    }
    if ((phases & LINUX_MUTATION_MEM_OFFSET)) {
        if (!rollbackSnapshot->memOffsetValid && !rollbackSnapshot->resetMemory.validMask)
            return false;
        if (currentSnapshot &&
            rollbackSnapshot->resetMemory.validMask != currentSnapshot->resetMemory.validMask)
            return false;
    }
    if ((phases & LINUX_MUTATION_XBAR) && !rollbackSnapshot->xbarValid) return false;
    if ((phases & LINUX_MUTATION_SYS_CLK) && !rollbackSnapshot->sysClkValid) return false;
    if ((phases & LINUX_MUTATION_VIDEO_CLK) && !rollbackSnapshot->videoClkValid) return false;
    return true;
}

bool linux_backend_capture_reset_snapshot(LinuxGpuState* g, const DesiredSettings* previous,
    LinuxHardwareSnapshot* snapshot, char* err, size_t errSize,
    LinuxResetOwnershipPlan plan) {
    if (!linux_backend_capture_snapshot(g, snapshot, err, errSize)) return false;
    const bool fanKnownAbsent = snapshot->fanCountReported && snapshot->fanCount == 0;
    const bool fullSupported = !plan.forceOwnedOnly &&
        linux_reset_preflight_domains_supported(
            snapshot->availableMutationDomains, g->powerLimitDefaultmW,
            fanKnownAbsent || linux_reset_fan_was_never_ours(g, snapshot, plan)) &&
        g->backend && g->backend->writeSupported;
    const bool ownedOnly = !fullSupported &&
        linux_reset_owned_fallback_allowed(g, snapshot, plan);
    if (!fullSupported && !ownedOnly) {
        gc_strlcpy(err, errSize,
            "Reset preflight failed: every mutable domain must support snapshot and restore");
        return false;
    }
    if (fullSupported &&
        !linux_reset_required_owned_supported(g, snapshot, plan.requiredOwnedDomains)) {
        gc_strlcpy(err, errSize,
            "Reset preflight failed: one or more owned controls are currently unavailable");
        return false;
    }
    if (ownedOnly && !(plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) &&
        plan.requiredMemorySurfaces == 0)
        return true;
    gc_u32 requiredMemSurfaces = plan.requiredMemorySurfaces;
    if (previous && previous->hasMemOffset && previous->memOffsetPrecise)
        requiredMemSurfaces |= graphics_scalar_recovery_bit(previous->memOffsetSurface);
    const gc_u32 observedMemSurface = snapshot->memOffsetExact
        ? snapshot->memOffsetSurface : (gc_u32)CLOCK_OFFSET_SURFACE_UNSPECIFIED;
    if (!linux_capture_reset_memory(g, requiredMemSurfaces, &snapshot->resetMemory,
                                    observedMemSurface)) {
        gc_strlcpy(err, errSize, "Reset cannot read and restore the available memory offset controls");
        return false;
    }
    if (observedMemSurface != CLOCK_OFFSET_SURFACE_UNSPECIFIED &&
        !(snapshot->resetMemory.validMask & linux_reset_memory_bit(observedMemSurface))) {
        gc_strlcpy(err, errSize,
            "Reset cannot capture the active memory offset surface reported by the driver");
        return false;
    }
    return true;
}

LinuxMutationResult linux_backend_reset(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,
                                        const DesiredSettings* previous,
                                        char* result, size_t resultSize,
                                        LinuxResetOwnershipPlan plan,
                                        const LinuxHardwareSnapshot* rollbackSnapshot) {
    linux_apply_ceiling_begin(ceiling, nullptr);
    LinuxMutationResult mutation = {};
    LinuxHardwareSnapshot snapshot = {};
    char detail[256] = {};
    linux_backend_refresh(g);
    if (g->graphicsRecovery.covered & ~g->graphicsRecovery.prepared) {
        if (result) gc_strlcpy(result, resultSize, "Reset requires durable preparation for every named graphics control");
        return mutation;
    }
    if (!linux_backend_capture_reset_snapshot(g, previous, &snapshot, detail, sizeof(detail), plan) ||
        !linux_backend_confirm_write_identity(g, detail, sizeof(detail))) {
        if (result) gc_strlcpy(result, resultSize, detail[0] ? detail : "Reset preflight failed");
        return mutation;
    }
    if (!linux_graphics_recovery_snapshot_complete(g, &snapshot)) {
        if (result) gc_strlcpy(result, resultSize, "Reset cannot read every named graphics recovery control");
        lb_log("graphics-offset: Reset preimage incomplete covered=%u readable=%u\n",
            g->graphicsRecovery.covered, snapshot.graphicsPreimage.validMask);
        return mutation;
    }
    const gc_u64 liveTopology = linux_backend_topology_signature(g);
    if (plan.expectedTopologySignature != 0 && liveTopology != plan.expectedTopologySignature) {
        gc_strlcpy(detail, sizeof(detail),
                   "Reset preflight failed: VF curve topology changed before write; refresh and retry");
        if (result) gc_strlcpy(result, resultSize, detail);
        lb_log("reset: refused before write; live topology %llu != attached %llu\n",
               (unsigned long long)liveTopology, (unsigned long long)plan.expectedTopologySignature);
        return mutation;
    }
    if (plan.forceOwnedOnly && plan.expectedTopologySignature == 0 && liveTopology != 0) {
        gc_strlcpy(detail, sizeof(detail),
                   "Reset preflight failed: VF curve topology became available; refresh and retry");
        if (result) gc_strlcpy(result, resultSize, detail);
        return mutation;
    }
    const bool fanKnownAbsent = snapshot.fanCountReported && snapshot.fanCount == 0;
    const bool fullSupported = !plan.forceOwnedOnly &&
        linux_reset_preflight_domains_supported(
            snapshot.availableMutationDomains, g->powerLimitDefaultmW,
            fanKnownAbsent || linux_reset_fan_was_never_ours(g, &snapshot, plan)) &&
        g->backend && g->backend->writeSupported;
    const bool ownedOnly = !fullSupported &&
        linux_reset_owned_fallback_allowed(g, &snapshot, plan);
    if (!fullSupported && !ownedOnly) {
        gc_strlcpy(detail, sizeof(detail),
                   "Reset preflight failed: every mutable domain must support snapshot and restore");
        if (result) gc_strlcpy(result, resultSize, detail);
        return mutation;
    }
    if (fullSupported &&
        !linux_reset_required_owned_supported(g, &snapshot, plan.requiredOwnedDomains)) {
        gc_strlcpy(detail, sizeof(detail),
                   "Reset preflight failed: one or more owned controls are currently unavailable");
        if (result) gc_strlcpy(result, resultSize, detail);
        return mutation;
    }
    if (ownedOnly && plan.verifiedEmptyRelease) {
        mutation.success = true;
        if (result) gc_strlcpy(result, resultSize,
            "Released settled inert GPU state (no hardware controls owned)");
        lb_log("reset: released verified empty inert ownership set\n");
        return mutation;
    }
    if (!ownedOnly && !(snapshot.availableMutationDomains & SERVICE_MUTATION_DOMAIN_POWER)) {
        lb_log("reset: skipping power reset — board exposes no power control surface\n");
    }
    linux_reset_capture_rollback_ceiling(g, ceiling, previous);
    lb_log("reset: rollback bound=%u MHz outgoingHardPin=%d fanAbsent=%d ownedOnly=%d\n",
        ceiling.outgoingCeilingMHz, ceiling.outgoingHadHardPin ? 1 : 0,
        fanKnownAbsent ? 1 : 0, ownedOnly ? 1 : 0);
    unsigned int requested = linux_reset_phases_for_available_domains(
        snapshot.availableMutationDomains);
    if (ownedOnly) {
        requested = linux_reset_phases_for_owned_domains(plan.requiredOwnedDomains);
        lb_log("reset: limited-capability owned-control release domains=0x%02x phases=0x%02x\n",
               (unsigned int)plan.requiredOwnedDomains, requested);
    }
    if (rollbackSnapshot &&
        !linux_reset_snapshot_covers_phases(rollbackSnapshot, &snapshot, requested, g->ownedFanCount)) {
        gc_strlcpy(detail, sizeof(detail),
                   "Reset preflight failed: rollback snapshot lacks preimages for planned phases");
        if (result) gc_strlcpy(result, resultSize, detail);
        lb_log("reset: refused before write; pre-PREPARED rollback snapshot lacks preimage for phases=0x%02x\n",
               requested);
        return mutation;
    }
    const bool preserveCurve = ownedOnly &&
        (plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) != 0 &&
        (plan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) == 0;
    unsigned int expectedFanCount = snapshot.fanValid ? snapshot.fanCount : 0u;
    if (g->ownedFanCount > expectedFanCount) expectedFanCount = g->ownedFanCount;
    LinuxResetTransactionContext context = {
        g, &snapshot, &ceiling, preserveCurve, expectedFanCount,
        plan.expectedTopologySignature, liveTopology, 0u, requested, false};
    // Retain the outgoing power budget and pin until the stock VF curve
    // and earlier clock reset phases have been verified.
    mutation = linux_execute_transaction(requested, linux_reset_transaction_step,
                                         linux_reset_transaction_rollback, &context, true);
    mutation.attemptedPhases &= ~context.refusedBeforeWritePhases;
    if (context.curveTouchedEarly) mutation.attemptedPhases |= LINUX_MUTATION_CURVE;
    if (mutation.attemptedPhases == 0) {
        mutation.anyWrite = false;
        mutation.rollbackAttempted = false;
        mutation.rollbackSucceeded = false;
    }
    if (result) gc_strlcpy(result, resultSize, mutation.success
        ? (ownedOnly ? "Reset owned GPU controls to defaults" : "Reset to defaults")
        : (!mutation.anyWrite ? "Reset aborted before hardware write: live VF state changed; refresh and retry"
           : (mutation.rollbackSucceeded ? "Reset failed and was rolled back"
                                         : "Reset failed; rollback uncertain")));
    linux_backend_refresh(g);
    return mutation;
}
