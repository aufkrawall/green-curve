// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once

#include "linux_backend.h"
#include "nvml_exact_clock_control.h"

// Global first: a driver may update the P0 value as a side effect. The
// final read validates both controls even when they are coupled.
static constexpr gc_u32 LINUX_RESET_MEMORY_SURFACES[] = {
    CLOCK_OFFSET_SURFACE_GLOBAL, CLOCK_OFFSET_SURFACE_P0
};

static inline unsigned int linux_reset_memory_bit(gc_u32 surface) {
    return 1u << surface;
}

static inline int& linux_reset_memory_value(LinuxResetMemoryPreimage& preimage, gc_u32 surface) {
    return surface == CLOCK_OFFSET_SURFACE_GLOBAL ? preimage.globalMHz : preimage.p0MHz;
}

static inline gc_u32 linux_reset_memory_surfaces_mask(unsigned int validMask) {
    return nvml_reset_memory_surfaces_mask(validMask);
}

static inline unsigned int linux_reset_memory_valid_mask_for_surfaces(gc_u32 surfaces) {
    unsigned int mask = 0u;
    if (surfaces & GRAPHICS_SCALAR_RECOVERY_P0)
        mask |= linux_reset_memory_bit(CLOCK_OFFSET_SURFACE_P0);
    if (surfaces & GRAPHICS_SCALAR_RECOVERY_GLOBAL)
        mask |= linux_reset_memory_bit(CLOCK_OFFSET_SURFACE_GLOBAL);
    return mask;
}

static inline bool linux_capture_reset_memory(LinuxGpuState* g, gc_u32 requiredSurfaceMask,
    LinuxResetMemoryPreimage* preimage,
    gc_u32 observedSurface = CLOCK_OFFSET_SURFACE_UNSPECIFIED) {
    *preimage = {};
    for (gc_u32 surface : LINUX_RESET_MEMORY_SURFACES) {
        const bool required = (requiredSurfaceMask & graphics_scalar_recovery_bit(surface)) != 0;
        const bool observed = surface == observedSurface;
        const auto read = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
        if (!read.valid && read.status == NVML_ERROR_NOT_SUPPORTED && !required && !observed)
            continue;
        if (!read.valid || ((read.value != 0 || required) &&
            !nvml_exact_clock_surface_available(g->nvml, NVML_CLOCK_MEM, surface))) {
            lb_log("reset memory: preimage unavailable surface=%u required=%d observed=%d status=%d valid=%d\n",
                   surface, required ? 1 : 0, observed ? 1 : 0, (int)read.status, read.valid ? 1 : 0);
            return false;
        }
        preimage->validMask |= linux_reset_memory_bit(surface);
        linux_reset_memory_value(*preimage, surface) = read.value;
    }
    return preimage->validMask != 0;
}

// Captures rollback preimages for every memory surface an Apply (legacy
// fallback, exact replay, or scoped memory release) is permitted to attempt.
static inline bool linux_capture_apply_memory_preimage(LinuxGpuState* g, const DesiredSettings* d,
    LinuxHardwareSnapshot* snapshot, gc_u32 releaseSurfaces = 0u,
    char* err = nullptr, size_t errSize = 0) {
    if (!g || !snapshot) return false;
    if (releaseSurfaces != 0u) {
        snapshot->resetMemory = {};
        for (gc_u32 surface : LINUX_RESET_MEMORY_SURFACES) {
            if (!(releaseSurfaces & graphics_scalar_recovery_bit(surface))) continue;
            const auto read = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
            if (!read.valid || !nvml_exact_clock_surface_available(g->nvml, NVML_CLOCK_MEM, surface)) {
                if (err && errSize)
                    gc_strlcpy(err, errSize, "Previously applied memory offset surface is unavailable for release");
                return false;
            }
            snapshot->resetMemory.validMask |= linux_reset_memory_bit(surface);
            linux_reset_memory_value(snapshot->resetMemory, surface) = read.value;
        }
        return snapshot->resetMemory.validMask != 0u;
    }
    if (!d || !d->hasMemOffset) return true;
    snapshot->resetMemory = {};
    if (d->memOffsetPrecise) {
        const gc_u32 surface = d->memOffsetSurface ? d->memOffsetSurface : snapshot->memOffsetSurface;
        const auto read = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
        if (!surface || !read.valid || !nvml_exact_clock_surface_available(g->nvml, NVML_CLOCK_MEM, surface)) {
            if (err && errSize)
                gc_strlcpy(err, errSize, "exact memory control surface cannot be snapshotted and written safely");
            return false;
        }
        snapshot->resetMemory.validMask = linux_reset_memory_bit(surface);
        linux_reset_memory_value(snapshot->resetMemory, surface) = read.value;
        return true;
    }
    // Legacy memory Apply may attempt P0 and fall back to GLOBAL: capture
    // every surface with both getter and setter, and forbid touching any
    // surface without a verified preimage.
    for (gc_u32 surface : LINUX_RESET_MEMORY_SURFACES) {
        if (!nvml_exact_clock_surface_available(g->nvml, NVML_CLOCK_MEM, surface)) continue;
        const auto read = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
        if (!read.valid) continue;
        snapshot->resetMemory.validMask |= linux_reset_memory_bit(surface);
        linux_reset_memory_value(snapshot->resetMemory, surface) = read.value;
    }
    if (snapshot->resetMemory.validMask == 0u) {
        if (err && errSize)
            gc_strlcpy(err, errSize, "memory offset cannot be snapshotted and written safely");
        return false;
    }
    return true;
}

static inline bool linux_apply_prepare_memory_snapshot(LinuxGpuState* g, const DesiredSettings* d,
    LinuxHardwareSnapshot* snapshot, gc_u32 releaseSurfaces, bool releaseVerifyOnly,
    char* err = nullptr, size_t errSize = 0) {
    if (!snapshot) return false;
    if (releaseVerifyOnly) {
        snapshot->resetMemory = {};
        snapshot->verifyOnlyMemoryMask = linux_reset_memory_valid_mask_for_surfaces(releaseSurfaces);
        return snapshot->verifyOnlyMemoryMask != 0u;
    }
    snapshot->verifyOnlyMemoryMask = 0u;
    return linux_capture_apply_memory_preimage(g, d, snapshot, releaseSurfaces, err, errSize);
}

static inline bool linux_reset_memory_matches(LinuxGpuState* g, LinuxResetMemoryPreimage targets) {
    bool ok = true;
    for (gc_u32 surface : LINUX_RESET_MEMORY_SURFACES) {
        if (!(targets.validMask & linux_reset_memory_bit(surface))) continue;
        const auto final = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
        const int target = linux_reset_memory_value(targets, surface);
        if (!final.valid || final.value != target) {
            lb_log("reset memory: final mismatch surface=%u target=%d actual=%d status=%d\n",
                   surface, target, final.value, (int)final.status);
            ok = false;
        }
    }
    return ok;
}

static inline bool linux_write_reset_memory(LinuxGpuState* g, LinuxResetMemoryPreimage targets) {
    bool ok = true;
    for (gc_u32 surface : LINUX_RESET_MEMORY_SURFACES) {
        if (!(targets.validMask & linux_reset_memory_bit(surface))) continue;
        const auto current = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface);
        const int target = linux_reset_memory_value(targets, surface);
        if (current.valid && current.value == target) continue;
        const auto write = nvml_exact_clock_write(g->nvml, g->nvmlDevice, NVML_CLOCK_MEM, surface, target);
        ok &= write.verified;
        lb_log("reset memory: surface=%u target=%d write=%d verified=%d\n",
               surface, target, (int)write.writeStatus, write.verified ? 1 : 0);
    }
    return linux_reset_memory_matches(g, targets) && ok;
}
