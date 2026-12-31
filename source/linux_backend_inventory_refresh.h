// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_backend_discovery.cpp: explicit Refresh inventory recovery.
#pragma once

bool linux_backend_refresh_inventory(LinuxGpuState* g, char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!g || !g->nvmlReady || g->selectedAdapterIndex >= g->adapterCount ||
        g->selectedAdapterIndex >= MAX_GPU_ADAPTERS) {
        gc_strlcpy(err, errSize, "GPU backend inventory is unavailable");
        return false;
    }
    linux_backend_expire_session_uuids(g);
    const bool wasResolved = g->writeIdentityResolved;
    const LinuxGpuUuid priorUuid = linux_gpu_uuid_retain(linux_backend_selected_uuid(g), nullptr);
    const bool hadUuid = linux_gpu_uuid_valid(&priorUuid);
    const unsigned int count = g->adapterCount < MAX_GPU_ADAPTERS ? g->adapterCount : MAX_GPU_ADAPTERS;
    bool allPciValid = count > 0;
    for (unsigned int i = 0; i < count; ++i) {
        if (!g->adapters[i].valid || !g->adapters[i].pciInfoValid) {
            allPciValid = false;
            break;
        }
    }
    // Fast path: when topology is intact and only UUID reads are missing or
    // duplicated, re-enumerate NVML in place with the same identity checks as
    // VF recovery (catching swapped cards, lost handles, and duplicate UUIDs).
    if (!g->recoveryInventoryStale && g->adapterReportedCount == g->adapterCount && allPciValid) {
        bool nvmlReinitialized = false;
        if (!linux_backend_reenumerate_same_nvml_gpu(g, err, errSize, &nvmlReinitialized))
            return false;
        if (nvmlReinitialized) {
            nvml_query_ranges(g);
            char bindErr[192] = {};
            linux_backend_bind_nvapi(g, true, bindErr, sizeof(bindErr), true);
        }
        if ((!g->recoveryInventoryStale && g->adapterReportedCount == g->adapterCount) ||
            (wasResolved && !g->writeIdentityResolved))
            return true;
    }
    if (!g->driver || !g->selectedGpu.valid) {
        if (err && !err[0])
            gc_strlcpy(err, errSize, "GPU inventory rebuild requires an initialized driver context");
        return false;
    }
    // Stale or incomplete topology: rebuild full discovery pinned to the same
    // PCI location and prior physical UUID (if known) so a replacement GPU at
    // the same slot is never silently adopted.
    const LinuxGpuUuid* pinnedUuid = hadUuid ? &priorUuid : nullptr;
    LinuxGpuState replacement = {};
    if (!linux_backend_init(&replacement, g->driver, &g->selectedGpu, err, errSize,
                            GPU_LOCATION_ROLE_REQUIRED, pinnedUuid)) {
        if (wasResolved && (replacement.uuidVerdict == LINUX_GPU_UUID_MISMATCH ||
                            replacement.uuidVerdict == LINUX_GPU_UUID_AMBIGUOUS)) {
            g->writeIdentityResolved = false;
            ++g->identityChangeCount;
            if (g->selectedAdapterIndex < MAX_GPU_ADAPTERS)
                g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{};
        }
        linux_backend_shutdown(&replacement);
        return false;
    }
    if (wasResolved && !replacement.writeIdentityResolved) {
        if (g->selectedAdapterIndex < MAX_GPU_ADAPTERS)
            g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{};
        linux_backend_shutdown(&replacement);
        g->writeIdentityResolved = false;
        ++g->identityChangeCount;
        if (err && !err[0])
            gc_strlcpy(err, errSize, "selected GPU could not be verified during inventory refresh");
        return false;
    }
    LinuxGpuUuidVerdict merged = LINUX_GPU_UUID_FALLBACK;
    unsigned int carried = 0;
    if (!linux_gpu_uuid_confirm_rediscovery(&g->selectedGpu, GPU_LOCATION_ROLE_REQUIRED,
            pinnedUuid, LINUX_GPU_UUID_FALLBACK,
            g->adapters, g->adapterUuids, g->adapterCount,
            replacement.adapters, replacement.adapterUuids, replacement.adapterCount,
            replacement.adapterReportedCount, (int)replacement.selectedAdapterIndex,
            &merged, &carried)) {
        linux_backend_shutdown(&replacement);
        if (g->selectedAdapterIndex < MAX_GPU_ADAPTERS)
            g->adapterUuids[g->selectedAdapterIndex] = LinuxGpuUuid{};
        if (wasResolved) {
            g->writeIdentityResolved = false;
            ++g->identityChangeCount;
        }
        gc_strlcpy(err, errSize, merged == LINUX_GPU_UUID_AMBIGUOUS
            ? "UUID evidence cannot tell which GPU this is during inventory refresh"
            : "a UUID read earlier shows this location holds a different physical GPU");
        return false;
    }
    if (!wasResolved) replacement.writeIdentityResolved = false;
    if (g->graphicsRecovery.covered) {
        if (!linux_backend_recovery_binding_matches(g, &replacement)) {
            linux_backend_shutdown(&replacement);
            gc_strlcpy(err, errSize, "Inventory refresh cannot discard named graphics recovery");
            return false;
        }
        replacement.graphicsRecovery = g->graphicsRecovery;
    }
    linux_backend_preserve_same_gpu_log_state(g, &replacement);
    linux_backend_shutdown(g);
    *g = replacement;
    return true;
}
