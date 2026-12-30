// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_NVML_EXACT_CLOCK_CONTROL_H
#define GREEN_CURVE_NVML_EXACT_CLOCK_CONTROL_H

#include "gpu_core.h"
#include "graphics_scalar_recovery.h"

struct NvmlExactClockRead {
    bool valid, rangeValid;
    int value, minimum, maximum;
    nvmlReturn_t status, rangeStatus;
};

static inline bool nvml_exact_clock_surface_available(const NvmlApi& a,
    unsigned int domain, gc_u32 surface) {
    if (domain != NVML_CLOCK_MEM && domain != NVML_CLOCK_GRAPHICS) return false;
    if (surface == CLOCK_OFFSET_SURFACE_P0) return a.getClockOffsets && a.setClockOffsets;
    if (surface != CLOCK_OFFSET_SURFACE_GLOBAL) return false;
    return domain == NVML_CLOCK_MEM ? a.getMemClkVfOffset && a.setMemClkVfOffset
        : a.getGpcClkVfOffset && a.setGpcClkVfOffset;
}

// A named observation never falls back to another API. Capture can read a
// surface without having a setter; mutation separately requires both.
static inline NvmlExactClockRead nvml_exact_clock_read(const NvmlApi& a,
    nvmlDevice_t device, unsigned int domain, gc_u32 surface) {
    NvmlExactClockRead r{};
    r.status = NVML_ERROR_NOT_SUPPORTED;
    r.rangeStatus = NVML_ERROR_NOT_SUPPORTED;
    if (domain != NVML_CLOCK_MEM && domain != NVML_CLOCK_GRAPHICS) return r;
    if (surface == CLOCK_OFFSET_SURFACE_P0 && a.getClockOffsets) {
        nvmlClockOffset_t info{};
        info.version = nvmlClockOffset_v1; info.type = domain;
        info.pstate = nvml_configured_clock_offset_pstate();
        r.status = a.getClockOffsets(device, &info);
        r.rangeStatus = r.status;
        r.valid = r.status == NVML_SUCCESS && info.version == nvmlClockOffset_v1 &&
            info.type == domain && info.pstate == nvml_configured_clock_offset_pstate();
        r.value = info.clockOffsetMHz; r.minimum = info.minClockOffsetMHz;
        r.maximum = info.maxClockOffsetMHz;
        r.rangeValid = r.valid && r.minimum <= r.maximum;
    } else if (surface == CLOCK_OFFSET_SURFACE_GLOBAL) {
        auto get = domain == NVML_CLOCK_MEM ? a.getMemClkVfOffset : a.getGpcClkVfOffset;
        auto range = domain == NVML_CLOCK_MEM ? a.getMemClkMinMaxVfOffset : a.getGpcClkMinMaxVfOffset;
        if (get) r.status = get(device, &r.value);
        r.valid = r.status == NVML_SUCCESS;
        if (range) r.rangeStatus = range(device, &r.minimum, &r.maximum);
        r.rangeValid = r.rangeStatus == NVML_SUCCESS && r.minimum <= r.maximum;
    }
    return r;
}

struct NvmlExactClockWrite {
    bool attempted, verified;
    nvmlReturn_t writeStatus;
    NvmlExactClockRead after;
};

static inline NvmlExactClockWrite nvml_exact_clock_write(const NvmlApi& a,
    nvmlDevice_t device, unsigned int domain, gc_u32 surface, int value) {
    NvmlExactClockWrite r{};
    r.writeStatus = NVML_ERROR_NOT_SUPPORTED;
    r.after.status = NVML_ERROR_NOT_SUPPORTED;
    r.after.rangeStatus = NVML_ERROR_NOT_SUPPORTED;
    if (!nvml_exact_clock_surface_available(a, domain, surface)) return r;
    r.attempted = true;
    if (surface == CLOCK_OFFSET_SURFACE_P0) {
        nvmlClockOffset_t info{};
        info.version = nvmlClockOffset_v1; info.type = domain;
        info.pstate = nvml_configured_clock_offset_pstate(); info.clockOffsetMHz = value;
        r.writeStatus = a.setClockOffsets(device, &info);
    } else {
        auto set = domain == NVML_CLOCK_MEM ? a.setMemClkVfOffset : a.setGpcClkVfOffset;
        r.writeStatus = set(device, value);
    }
    // A setter may mutate and then fail. Do not try an alternative interface.
    if (r.writeStatus != NVML_SUCCESS) return r;
    r.after = nvml_exact_clock_read(a, device, domain, surface);
    r.verified = r.after.valid && r.after.value == value;
    return r;
}

// Resolves the exact NVML memory surface for a scoped plan, honoring a
// pre-bound surface or single-surface ownership before falling back to the
// snapshot's readable surface. Never selects a surface lacking both getter
// and setter.
static inline gc_u32 nvml_resolve_scoped_memory_surface(const NvmlApi& a,
    nvmlDevice_t device, gc_u32 requestedSurface, gc_u32 ownedSurfaceMask,
    gc_u32 snapshotSurface) {
    auto writable = [&](gc_u32 s) {
        return s >= CLOCK_OFFSET_SURFACE_P0 && s <= CLOCK_OFFSET_SURFACE_GLOBAL &&
            nvml_exact_clock_surface_available(a, NVML_CLOCK_MEM, s) &&
            nvml_exact_clock_read(a, device, NVML_CLOCK_MEM, s).valid;
    };
    if (requestedSurface != CLOCK_OFFSET_SURFACE_UNSPECIFIED)
        return writable(requestedSurface) ? requestedSurface : (gc_u32)CLOCK_OFFSET_SURFACE_UNSPECIFIED;
    if (ownedSurfaceMask == GRAPHICS_SCALAR_RECOVERY_P0 && writable(CLOCK_OFFSET_SURFACE_P0))
        return CLOCK_OFFSET_SURFACE_P0;
    if (ownedSurfaceMask == GRAPHICS_SCALAR_RECOVERY_GLOBAL && writable(CLOCK_OFFSET_SURFACE_GLOBAL))
        return CLOCK_OFFSET_SURFACE_GLOBAL;
    if (writable(snapshotSurface)) return snapshotSurface;
    if (writable(CLOCK_OFFSET_SURFACE_P0)) return CLOCK_OFFSET_SURFACE_P0;
    if (writable(CLOCK_OFFSET_SURFACE_GLOBAL)) return CLOCK_OFFSET_SURFACE_GLOBAL;
    return CLOCK_OFFSET_SURFACE_UNSPECIFIED;
}

static inline bool nvml_scoped_apply_releases_memory(const DesiredSettings* requested,
    const DesiredSettings* plannedHardware, const DesiredSettings* plannedOwned) {
    if (!requested || !plannedHardware || !plannedOwned ||
        requested->applicationScope == DESIRED_SCOPE_LEGACY || plannedOwned->hasMemOffset)
        return false;
    const gc_u32 scope = desired_application_scope_kind(requested->applicationScope);
    return plannedHardware->hasMemOffset || scope == DESIRED_SCOPE_REPLACE_PROFILE;
}

static inline void nvml_note_observed_writable_memory_surfaces(const NvmlApi& a,
    nvmlDevice_t device, bool snapshotValid, gc_u32 snapshotSurface,
    gc_u32* observedWritableOut) {
    if (!observedWritableOut) return;
    for (gc_u32 s = CLOCK_OFFSET_SURFACE_P0; s <= CLOCK_OFFSET_SURFACE_GLOBAL; ++s) {
        const gc_u32 bit = graphics_scalar_recovery_bit(s);
        if ((*observedWritableOut & bit) != 0u ||
            !nvml_exact_clock_surface_available(a, NVML_CLOCK_MEM, s))
            continue;
        if ((snapshotValid && snapshotSurface == s) ||
            nvml_exact_clock_read(a, device, NVML_CLOCK_MEM, s).valid)
            *observedWritableOut |= bit;
    }
}

static inline bool nvml_resolve_unrecorded_memory_release(const NvmlApi& a,
    nvmlDevice_t device, gc_u32* releaseSurfacesOut, char* why, size_t whySize,
    bool* verifyOnlyOut = nullptr, gc_u32* observedWritableOut = nullptr) {
    if (releaseSurfacesOut) *releaseSurfacesOut = 0u;
    if (verifyOnlyOut) *verifyOnlyOut = false;
    const auto p0 = nvml_exact_clock_read(a, device, NVML_CLOCK_MEM, CLOCK_OFFSET_SURFACE_P0);
    const auto gl = nvml_exact_clock_read(a, device, NVML_CLOCK_MEM, CLOCK_OFFSET_SURFACE_GLOBAL);
    const bool p0W = p0.valid && nvml_exact_clock_surface_available(a, NVML_CLOCK_MEM, CLOCK_OFFSET_SURFACE_P0);
    const bool glW = gl.valid && nvml_exact_clock_surface_available(a, NVML_CLOCK_MEM, CLOCK_OFFSET_SURFACE_GLOBAL);
    if (observedWritableOut) {
        if (p0W) *observedWritableOut |= GRAPHICS_SCALAR_RECOVERY_P0;
        if (glW) *observedWritableOut |= GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    }
    const gc_u32 prevObs = observedWritableOut ? *observedWritableOut : 0u;
    const bool p0Absent = !p0.valid && p0.status == NVML_ERROR_NOT_SUPPORTED &&
        (prevObs & GRAPHICS_SCALAR_RECOVERY_P0) == 0u;
    const bool glAbsent = !gl.valid && gl.status == NVML_ERROR_NOT_SUPPORTED &&
        (prevObs & GRAPHICS_SCALAR_RECOVERY_GLOBAL) == 0u;
    const bool p0RoZero = p0.valid && !p0W && p0.value == 0;
    const bool glRoZero = gl.valid && !glW && gl.value == 0;
    if (p0W && (glAbsent || glRoZero)) {
        if (releaseSurfacesOut) *releaseSurfacesOut = GRAPHICS_SCALAR_RECOVERY_P0;
        return true;
    }
    if (glW && (p0Absent || p0RoZero)) {
        if (releaseSurfacesOut) *releaseSurfacesOut = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
        return true;
    }
    if (p0W && glW && p0.value == 0 && gl.value == 0) {
        if (releaseSurfacesOut) *releaseSurfacesOut = GRAPHICS_SCALAR_RECOVERY_ALL;
        if (verifyOnlyOut) *verifyOnlyOut = true;
        return true;
    }
    if (why && whySize) {
        const char* msg = ((!p0.valid && !p0Absent) || (!gl.valid && !glAbsent))
            ? "Memory offset control surface could not be read; explicit Reset required"
            : "Migrated memory offset ownership surface is ambiguous; explicit Reset required";
        size_t i = 0;
        for (; i + 1 < whySize && msg[i]; ++i) why[i] = msg[i];
        why[i] = '\0';
    }
    return false;
}

static inline gc_u32 nvml_reset_memory_surfaces_mask(unsigned int validMask) {
    gc_u32 mask = 0u;
    if (validMask & (1u << CLOCK_OFFSET_SURFACE_P0))
        mask |= GRAPHICS_SCALAR_RECOVERY_P0;
    if (validMask & (1u << CLOCK_OFFSET_SURFACE_GLOBAL))
        mask |= GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    return mask;
}
#endif
