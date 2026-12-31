// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// NVML offset controls and verification, included after backend dependencies.
#ifndef GREEN_CURVE_LINUX_BACKEND_CLOCK_OFFSETS_H
#define GREEN_CURVE_LINUX_BACKEND_CLOCK_OFFSETS_H
#include "nvml_clock_observation.h"

// NVML units: physical graphics MHz, effective memory MHz (twice display MHz).
// Shared readback gate: accepts the driver's grid-snapped value (see
// nvml_clock_offset_readback_matches) and logs it, so a snap is diagnosable
// instead of surfacing as an unexplained rolled-back apply.
static bool nvml_clock_offset_verified(unsigned int domain, int requested,
                                       int readback, const char* via) {
    int step = nvml_clock_offset_grid_step(domain);
    if (!nvml_clock_offset_readback_matches(requested, readback, step)) {
        lb_log("offset: %s domain=%u requested=%d readback=%d rejected "
               "(grid step %d)\n", via, domain, requested, readback, step);
        return false;
    }
    if (readback != requested)
        lb_log("offset: %s domain=%u requested=%d snapped by driver to %d "
               "(grid step %d); accepted\n", via, domain, requested, readback,
               step);
    return true;
}

struct NvmlClockOffsetReadback {
    bool offsetValid;
    bool rangeValid;
    bool modernApi;
    int offsetMHz;
    int minMHz;
    int maxMHz;
};

// Prefer the current NVML P-state-scoped API at the configured P0 slot. The
// deprecated domain-global getters remain a compatibility fallback for older
// drivers, but are no longer required for capture/rollback availability.
static NvmlClockOffsetReadback nvml_read_clock_offset(
    LinuxGpuState* g, unsigned int domain) {
    NvmlClockOffsetReadback readback{};
    if (!g) return readback;
    const NvmlClockObservation observed = nvml_clock_observe(g->nvml, g->nvmlDevice, domain);
    readback.offsetValid = observed.control.valid;
    readback.rangeValid = observed.control.rangeValid;
    readback.modernApi = observed.surface == CLOCK_OFFSET_SURFACE_P0 && observed.control.valid;
    readback.offsetMHz = observed.control.value;
    readback.minMHz = observed.control.minimum;
    readback.maxMHz = observed.control.maximum;
    if (domain == NVML_CLOCK_MEM && observed.control.valid &&
        nvml_exact_clock_surface_available(g->nvml, NVML_CLOCK_MEM, observed.surface))
        g->observedWritableMemSurfaces |= graphics_scalar_recovery_bit(observed.surface);
    if (readback.modernApi) g->offsetReadPstate = (int)nvml_configured_clock_offset_pstate();
    return readback;
}

static bool nvml_set_clock_offset_legacy(LinuxGpuState* g, unsigned int domain, int offsetMHz,
                                         unsigned int permittedMemMask = 0) {
    NvmlApi* a = &g->nvml;
    const bool allowP0 = a->setClockOffsets != nullptr &&
        (domain != NVML_CLOCK_MEM ||
         (permittedMemMask
             ? (permittedMemMask & (1u << CLOCK_OFFSET_SURFACE_P0)) != 0
             : nvml_exact_clock_read(*a, g->nvmlDevice, NVML_CLOCK_MEM, CLOCK_OFFSET_SURFACE_P0).valid));
    if (allowP0) {
        nvmlClockOffset_t info = {};
        info.version = nvmlClockOffset_v1;
        info.type = domain;
        info.pstate = nvml_configured_clock_offset_pstate();
        info.clockOffsetMHz = offsetMHz;
        nvmlReturn_t result = a->setClockOffsets(g->nvmlDevice, &info);
        // Wire units are effective MHz for MEM; also log display MHz so a bug
        // report reads the same number the TUI shows.
        int displayMHz = domain == NVML_CLOCK_MEM
            ? nvml_mem_display_mhz_from_effective_mhz(offsetMHz) : offsetMHz;
        lb_log("offset: write domain=%u pstate=P%u requested=%d display=%d "
               "via=setClockOffsets nvml=%d\n",
               domain, info.pstate, offsetMHz, displayMHz, (int)result);
        if (domain == NVML_CLOCK_MEM && result != NVML_ERROR_NOT_SUPPORTED) {
            g->memoryAttemptedSurfaces |= GRAPHICS_SCALAR_RECOVERY_P0;
            g->memoryControlSurfaces |= GRAPHICS_SCALAR_RECOVERY_P0;
        }
        if (result == NVML_SUCCESS) {
            if (domain == NVML_CLOCK_MEM) {
                const auto verify = nvml_exact_clock_read(*a, g->nvmlDevice, NVML_CLOCK_MEM,
                                                          CLOCK_OFFSET_SURFACE_P0);
                if (!verify.valid) {
                    lb_log("offset: verify domain=%u pstate=P%u requested=%d readback=unavailable\n",
                           domain, info.pstate, offsetMHz);
                    return false;
                }
                lb_log("offset: verify domain=%u pstate=P%u requested=%d readback=%d display=%d via=getClockOffsets\n",
                       domain, info.pstate, offsetMHz, verify.value,
                       nvml_mem_display_mhz_from_effective_mhz(verify.value));
                return nvml_clock_offset_verified(domain, offsetMHz, verify.value, "setClockOffsets");
            }
            NvmlClockOffsetReadback verify = nvml_read_clock_offset(g, domain);
            if (!verify.offsetValid) {
                lb_log("offset: verify domain=%u pstate=P%u requested=%d readback=unavailable\n",
                       domain, info.pstate, offsetMHz);
                return false;
            }
            lb_log("offset: verify domain=%u pstate=P%u requested=%d readback=%d display=%d via=%s\n",
                   domain, info.pstate, offsetMHz, verify.offsetMHz, verify.offsetMHz,
                   verify.modernApi ? "getClockOffsets" : "legacy");
            return nvml_clock_offset_verified(domain, offsetMHz, verify.offsetMHz, "setClockOffsets");
        }
        // Only fall through to legacy global setters when the modern API is
        // unsupported on this driver/GPU; an operational error must not
        // silently write a different P-state surface.
        if (result != NVML_ERROR_NOT_SUPPORTED &&
            result != NVML_ERROR_FUNCTION_NOT_FOUND) {
            return false;
        }
    }
    if (domain == NVML_CLOCK_GRAPHICS && a->setGpcClkVfOffset) {
        if (a->setGpcClkVfOffset(g->nvmlDevice, offsetMHz) != NVML_SUCCESS) return false;
        const auto verify = nvml_exact_clock_read(*a, g->nvmlDevice, domain, CLOCK_OFFSET_SURFACE_GLOBAL);
        lb_log("offset: write domain=%u pstate=global requested=%d "
               "readback=%s%d via=setGpcClkVfOffset\n",
               domain, offsetMHz, verify.valid ? "" : "unavailable:",
               verify.value);
        return !verify.valid ||
               nvml_clock_offset_verified(domain, offsetMHz, verify.value,
                                          "setGpcClkVfOffset");
    }
    const bool allowGlobalMem = domain == NVML_CLOCK_MEM && a->setMemClkVfOffset != nullptr &&
        (permittedMemMask == 0 || (permittedMemMask & (1u << CLOCK_OFFSET_SURFACE_GLOBAL)) != 0);
    if (allowGlobalMem) {
        g->memoryAttemptedSurfaces |= GRAPHICS_SCALAR_RECOVERY_GLOBAL;
        g->memoryControlSurfaces |= GRAPHICS_SCALAR_RECOVERY_GLOBAL;
        if (a->setMemClkVfOffset(g->nvmlDevice, offsetMHz) != NVML_SUCCESS) return false;
        const auto verify = nvml_exact_clock_read(*a, g->nvmlDevice, domain, CLOCK_OFFSET_SURFACE_GLOBAL);
        lb_log("offset: write domain=%u pstate=global requested=%d display=%d "
               "readback=%s%d via=setMemClkVfOffset\n",
               domain, offsetMHz,
               nvml_mem_display_mhz_from_effective_mhz(offsetMHz),
               verify.valid ? "" : "unavailable:",
               verify.value);
        return (permittedMemMask == 0 && !verify.valid) ||
               (verify.valid && nvml_clock_offset_verified(domain, offsetMHz, verify.value,
                                                           "setMemClkVfOffset"));
    }
    return false;
}

// Exact replay/recovery uses the same control surface that supplied the
// observation. A failed modern write cannot fall through to a second setter,
// and a different getter or a tolerated grid snap cannot prove restoration.
static bool nvml_set_clock_offset(LinuxGpuState* g, unsigned int domain, int offsetMHz,
    gc_u32 exactSurface = CLOCK_OFFSET_SURFACE_UNSPECIFIED) {
    if (!g) return false;
    if (!exactSurface)
        return nvml_set_clock_offset_legacy(g, domain, offsetMHz,
            domain == NVML_CLOCK_MEM ? g->permittedApplyMemMask : 0u);
    if (domain == NVML_CLOCK_MEM && g->permittedApplyMemMask != 0u &&
        (g->permittedApplyMemMask & (1u << exactSurface)) == 0u) {
        lb_log("offset: precise domain=%u surface=%u refused (outside permittedApplyMemMask=0x%x)\n",
            domain, (unsigned)exactSurface, g->permittedApplyMemMask);
        return false;
    }
    const NvmlExactClockWrite r = nvml_exact_clock_write(g->nvml, g->nvmlDevice,
        domain, exactSurface, offsetMHz);
    if (domain == NVML_CLOCK_MEM && r.attempted) {
        g->memoryAttemptedSurfaces |= graphics_scalar_recovery_bit(exactSurface);
        g->memoryControlSurfaces |= graphics_scalar_recovery_bit(exactSurface);
    }
    lb_log("offset: precise domain=%u surface=%u requested=%d attempted=%d write=%d read=%d valid=%d actual=%d verified=%d\n",
        domain, (unsigned)exactSurface, offsetMHz, r.attempted ? 1 : 0,
        (int)r.writeStatus, (int)r.after.status, r.after.valid ? 1 : 0,
        r.after.value, r.verified ? 1 : 0);
    return r.verified;
}

#endif
