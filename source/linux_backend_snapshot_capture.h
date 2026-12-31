// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_backend_snapshot_capture.h -- reading every control an Apply, Reset or
// rollback may touch, with whether each read is good enough to roll back to.
// Included by linux_backend_mutation.cpp.

#ifndef GREEN_CURVE_LINUX_BACKEND_SNAPSHOT_CAPTURE_H
#define GREEN_CURVE_LINUX_BACKEND_SNAPSHOT_CAPTURE_H

bool linux_backend_capture_snapshot(LinuxGpuState* g, LinuxHardwareSnapshot* snapshot,
                                    char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!g || !snapshot || !g->nvmlReady) {
        gc_strlcpy(err, errSize, "GPU backend is not ready for snapshot");
        return false;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->memoryControlSurfaces = g->memoryControlSurfaces;
    linux_capture_graphics_recovery_snapshot(g, snapshot);
    NvmlClockOffsetReadback gpuOffset =
        nvml_read_clock_offset(g, NVML_CLOCK_GRAPHICS);
    if (gpuOffset.offsetValid) {
        snapshot->gpuOffsetMHz = gpuOffset.offsetMHz;
        snapshot->gpuOffsetValid = true;
    }
    if (!snapshot->gpuOffsetValid && snapshot->graphicsPreimage.validMask) {
        const bool p0 = (snapshot->graphicsPreimage.validMask & GRAPHICS_SCALAR_RECOVERY_P0) != 0;
        snapshot->gpuOffsetValid = snapshot->gpuOffsetExact = true;
        snapshot->gpuOffsetSurface = p0 ? CLOCK_OFFSET_SURFACE_P0 : CLOCK_OFFSET_SURFACE_GLOBAL;
        snapshot->gpuOffsetMHz = p0 ? snapshot->graphicsPreimage.p0MHz : snapshot->graphicsPreimage.globalMHz;
    }
    NvmlClockOffsetReadback memOffset =
        nvml_read_clock_offset(g, NVML_CLOCK_MEM);
    if (memOffset.offsetValid) {
        // Keep the exact programmable effective-MHz value for rollback; the
        // integer display-MHz field is a legacy projection. Snapshot polling
        // stays quiet.
        snapshot->memOffsetMHz =
            nvml_mem_display_mhz_from_effective_mhz(memOffset.offsetMHz);
        snapshot->memOffsetEffectiveMHz = memOffset.offsetMHz;
        snapshot->memOffsetExact = true;
        snapshot->memOffsetSurface = memOffset.modernApi ? CLOCK_OFFSET_SURFACE_P0 : CLOCK_OFFSET_SURFACE_GLOBAL;
        snapshot->memOffsetValid = true;
    }
    nvml_note_observed_writable_memory_surfaces(g->nvml, g->nvmlDevice,
        snapshot->memOffsetValid, snapshot->memOffsetSurface, &g->observedWritableMemSurfaces);
    // An unknown response schema cannot become safe without a rebind/driver
    // transition.  Avoid repeating the same large diagnostic on every 1 Hz
    // telemetry snapshot; linux_backend_bind_nvapi() clears this latch.
    if (g->xbarSchemaStatus != XBAR_SCHEMA_STATUS_UNKNOWN_VERSION)
        linux_xbar_refresh(g);
    if (g->xbarProbeValid && g->xbarFreqReadbackValid &&
        g->xbarMsvddReadbackValid) {
        snapshot->xbarValid = true;
        snapshot->xbarOffsetKhz = g->xbarFreqOffsetKhz;
        snapshot->xbarMsvddOffsetUv = g->xbarMsvddOffsetUv;
    }
    if (g->sysClkProbeValid && g->sysClkFreqReadbackValid) {
        snapshot->sysClkValid = true;
        snapshot->sysClkOffsetKhz = g->sysClkFreqOffsetKhz;
    }
    if (g->videoClkProbeValid && g->videoClkFreqReadbackValid) {
        snapshot->videoClkValid = true;
        snapshot->videoClkOffsetKhz = g->videoClkFreqOffsetKhz;
    }
    unsigned int powerDefaultmW = 0;
    snapshot->powerValid = linux_read_power_limit_pair(
        g, &snapshot->powerLimitmW, &powerDefaultmW);
    snapshot->powerDefaultmW = powerDefaultmW;
    g->powerLimitCurrentmW = snapshot->powerLimitmW > 0
        ? (int)snapshot->powerLimitmW : 0;
    g->powerLimitDefaultmW = powerDefaultmW > 0 ? (int)powerDefaultmW : 0;
    if (g->gpuHandle && g->backend && g->backend->writeSupported &&
        linux_vf_snapshot_authoritative(
            g->vfInfoFresh, g->vfStatusFresh, g->vfControlFresh,
            g->vfStructureValid, g->vfSnapshotFresh) &&
        g->numPopulated > 0) {
        snapshot->curveValid = true;
        g->vfEverObserved = true;
        snapshot->curveOffsetsExact = g->vfOffsetsHzValid;
        snapshot->curveTopologyCaptured = true;
        for (int i = 0; i < VF_NUM_POINTS; ++i) {
            snapshot->curveOffsets[i] = g->freqOffsets[i];
            snapshot->curveOffsetsHz[i] = g->freqOffsetsHz[i];
            snapshot->curvePopulated[i] = g->curve[i].freq_kHz != 0;
            snapshot->curveVoltages[i] = g->curve[i].volt_uV;
            snapshot->curveMask[i] = g->curve[i].freq_kHz != 0 &&
                (g->vfMask[i / 8] & (1u << (i % 8))) != 0;
        }
    }
    unsigned int fans = 0;
    if (g->nvml.getNumFans && g->nvml.getNumFans(g->nvmlDevice, &fans) == NVML_SUCCESS) {
        if (fans > MAX_GPU_FANS) fans = MAX_GPU_FANS;
        snapshot->fanCountReported = true;
        snapshot->fanCount = fans;
        if (fans > 0) {
            g->lastObservedFanCount = fans;
            linux_backend_note_fan_count(g, fans);
        }
        snapshot->fanValid = fans > 0;
        for (unsigned int i = 0; i < fans; ++i) {
            int intended = 0;
            if (nvml_read_fan_intent(g, i, &intended)) {
                snapshot->fanTargetPercent[i] = (unsigned int)(intended < 0 ? 0 : intended);
                snapshot->fanTargetKnown[i] = true;
            } else {
                // No intent getter: fall back to the measured duty so rollback
                // still has something to aim at, but remember it is a guess so
                // verification does not demand an exact match against telemetry.
                int measured = nvml_read_fan_measured(g, i);
                if (measured < 0) snapshot->fanValid = false;
                else snapshot->fanTargetPercent[i] = (unsigned int)measured;
                snapshot->fanTargetKnown[i] = false;
            }
            if (!g->nvml.getFanControlPolicy ||
                g->nvml.getFanControlPolicy(g->nvmlDevice, i, &snapshot->fanPolicy[i]) != NVML_SUCCESS)
                snapshot->fanValid = false;
        }
    }
    snapshot->valid = snapshot->gpuOffsetValid || snapshot->memOffsetValid ||
                       snapshot->powerValid || snapshot->curveValid ||
                       snapshot->fanValid || snapshot->xbarValid ||
                       snapshot->sysClkValid || snapshot->videoClkValid;
    bool gpuOffsetWritable = g->nvml.setGpcClkVfOffset ||
        g->nvml.setClockOffsets;
    bool memOffsetWritable = g->nvml.setMemClkVfOffset ||
        g->nvml.setClockOffsets;
    bool fanAutoWritable = g->nvml.setDefaultFanSpeed ||
        g->nvml.setFanControlPolicy;
    LinuxXbarApi xbarApi = linux_xbar_api(g);
    bool xbarWritable = xbarApi.getControl && xbarApi.setControl;
    if (g->writeIdentityResolved) {
        if (snapshot->gpuOffsetValid && gpuOffsetWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
        if (snapshot->memOffsetValid && memOffsetWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
        if (snapshot->powerValid && g->nvml.setPowerLimit)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_POWER;
        if (snapshot->curveValid)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_VF_CURVE;
        if (g->nvml.setGpuLockedClocks && g->nvml.resetGpuLockedClocks)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_LOCK;
        if (snapshot->fanValid && g->nvml.setFanSpeed && fanAutoWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_FAN;
        if (snapshot->xbarValid && xbarWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_XBAR;
        if (snapshot->sysClkValid && xbarWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_SYS_CLK;
        if (snapshot->videoClkValid && xbarWritable)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_VIDEO_CLK;
        if (snapshot->gpuOffsetValid && gpuOffsetWritable &&
            g->nvml.resetGpuLockedClocks)
            snapshot->availableMutationDomains |=
                SERVICE_MUTATION_DOMAIN_RESET_BASELINE;
    }
    g->health.availableMutationDomains = snapshot->availableMutationDomains;

    // Mirror the same facts into the per-domain capability probe the Windows
    // side reports, deriving rather than re-probing so the two cannot diverge.
    //
    // The UNPROBED-vs-REFUSED split follows the same conservatism as
    // gpu_capability_classify(): a domain we could READ but cannot WRITE only
    // because the driver lacks the setter is an older driver, not absent
    // hardware, so it stays UNPROBED and raises no warning.  A domain whose
    // read itself failed is positive evidence and becomes REFUSED.
    {
        struct {
            gc_u32 mask;
            bool readValid;
            bool writable;
        } domains[] = {
            { SERVICE_MUTATION_DOMAIN_GPU_OFFSET, snapshot->gpuOffsetValid, gpuOffsetWritable },
            { SERVICE_MUTATION_DOMAIN_MEM_OFFSET, snapshot->memOffsetValid, memOffsetWritable },
            { SERVICE_MUTATION_DOMAIN_POWER, snapshot->powerValid, g->nvml.setPowerLimit != nullptr },
            { SERVICE_MUTATION_DOMAIN_VF_CURVE, snapshot->curveValid, true },
            { SERVICE_MUTATION_DOMAIN_LOCK, true,
              g->nvml.setGpuLockedClocks != nullptr && g->nvml.resetGpuLockedClocks != nullptr },
            { SERVICE_MUTATION_DOMAIN_FAN, snapshot->fanValid,
              g->nvml.setFanSpeed != nullptr && fanAutoWritable },
            { SERVICE_MUTATION_DOMAIN_XBAR, snapshot->xbarValid,
              xbarWritable },
            { SERVICE_MUTATION_DOMAIN_SYS_CLK, snapshot->sysClkValid,
              xbarWritable },
            { SERVICE_MUTATION_DOMAIN_VIDEO_CLK, snapshot->videoClkValid,
              xbarWritable },
        };
        for (size_t i = 0; i < sizeof(domains) / sizeof(domains[0]); ++i) {
            gc_u32 cap;
            if (snapshot->availableMutationDomains & domains[i].mask) {
                cap = GPU_DOMAIN_CAP_AVAILABLE;
            } else if (domains[i].mask == SERVICE_MUTATION_DOMAIN_FAN &&
                       snapshot->fanCountReported && snapshot->fanCount == 0) {
                // The driver answered and reported no fan: the platform owns
                // cooling.  Same positive evidence the Windows probe classifies
                // ABSENT (gpu_capability_probe.cpp), independent of setters.
                cap = GPU_DOMAIN_CAP_ABSENT;
            } else if (!g->writeIdentityResolved || !domains[i].writable ||
                       (((domains[i].mask &
                          (SERVICE_MUTATION_DOMAIN_XBAR |
                           SERVICE_MUTATION_DOMAIN_SYS_CLK |
                           SERVICE_MUTATION_DOMAIN_VIDEO_CLK)) != 0) &&
                        g->xbarSchemaStatus ==
                            XBAR_SCHEMA_STATUS_UNKNOWN_VERSION)) {
                cap = GPU_DOMAIN_CAP_UNPROBED;
            } else {
                cap = domains[i].readValid ? GPU_DOMAIN_CAP_UNPROBED
                                           : GPU_DOMAIN_CAP_REFUSED;
            }
            gpu_capability_set(&g->capability, domains[i].mask, cap);
        }
        g->capability.memoryTopology = linux_platform_is_integrated_soc()
            ? GPU_MEMORY_TOPOLOGY_UNIFIED
            : GPU_MEMORY_TOPOLOGY_UNKNOWN;
    }
    g->health.capabilityMemoryTopology =
        (gc_u8)g->capability.memoryTopology;
    g->health.capabilityDomainsPacked =
        gpu_capability_pack_domains(&g->capability);
    linux_backend_publish_health(g, g->health.reason,
        g->health.driverStatus, g->health.detail);
    if (!snapshot->valid) gc_strlcpy(err, errSize, "no rollback-capable GPU state could be captured");
    return snapshot->valid;
}

#endif  // GREEN_CURVE_LINUX_BACKEND_SNAPSHOT_CAPTURE_H
