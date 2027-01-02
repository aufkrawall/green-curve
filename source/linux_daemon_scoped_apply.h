// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included after daemon state and backend helpers; no setters are called here.
#ifndef GREEN_CURVE_LINUX_DAEMON_SCOPED_APPLY_H
#define GREEN_CURVE_LINUX_DAEMON_SCOPED_APPLY_H

#include "nvml_exact_clock_control.h"

static bool daemon_resolve_scoped_ownership(LinuxGpuController& ctl, const DesiredSettings* previous,
    DesiredSettings* requested, DesiredSettings* owned, char* why, size_t whySize,
    DesiredSettings* hardware = nullptr) {
    daemon_refresh_gpu(ctl);
    vf_floor_binding_update(&ctl.gpu.vfFloor, ctl.gpu.curve, ctl.gpu.freqOffsets, VF_NUM_POINTS, 0);
    ServiceScopedApplyPlan plan{};
    if (!service_build_scoped_apply_plan(previous, *requested, ctl.gpu.curve, ctl.gpu.vfFloor.floor,
            false, &plan, why, whySize, true)) return false;
    const bool releasingMem = nvml_scoped_apply_releases_memory(requested, &plan.hardware, &plan.owned);
    const bool prevHasMemSurface = previous && previous->hasMemOffset && previous->memOffsetPrecise &&
        graphics_scalar_recovery_bit(previous->memOffsetSurface) != 0u;
    gc_u32 requiredReleaseMem = releasingMem
        ? (ctl.gpu.memoryControlSurfaces |
           (prevHasMemSurface ? graphics_scalar_recovery_bit(previous->memOffsetSurface) : 0u))
        : 0u;
    const bool unrecordedRelease = releasingMem && requiredReleaseMem == 0u &&
        plan.hardware.hasMemOffset &&
        (plan.hardware.memOffsetSurface == CLOCK_OFFSET_SURFACE_UNSPECIFIED ||
         (previous && previous->hasMemOffset && !prevHasMemSurface));
    if (unrecordedRelease &&
        !nvml_resolve_unrecorded_memory_release(ctl.gpu.nvml, ctl.gpu.nvmlDevice,
            &requiredReleaseMem, why, whySize, nullptr, &ctl.gpu.observedWritableMemSurfaces))
        return false;
    if (requiredReleaseMem != 0) {
        for (gc_u32 s = CLOCK_OFFSET_SURFACE_P0; s <= CLOCK_OFFSET_SURFACE_GLOBAL; ++s) {
            if (!(requiredReleaseMem & graphics_scalar_recovery_bit(s))) continue;
            if (!nvml_exact_clock_surface_available(ctl.gpu.nvml, NVML_CLOCK_MEM, s) ||
                !nvml_exact_clock_read(ctl.gpu.nvml, ctl.gpu.nvmlDevice, NVML_CLOCK_MEM, s).valid) {
                if (why && whySize) gc_strlcpy(why, whySize,
                    "Previously applied memory offset surface is unavailable; cannot release memory ownership");
                return false;
            }
        }
    }
    if (plan.hardware.memOffsetPrecise) {
        LinuxHardwareSnapshot snapshot{};
        if (!linux_backend_capture_snapshot(&ctl.gpu, &snapshot, why, whySize) ||
            !snapshot.memOffsetExact) return false;
        const gc_u32 activeMem = releasingMem ? requiredReleaseMem : ctl.gpu.memoryControlSurfaces;
        const gc_u32 bindSurface = nvml_resolve_scoped_memory_surface(
            ctl.gpu.nvml, ctl.gpu.nvmlDevice, plan.hardware.memOffsetSurface,
            activeMem, snapshot.memOffsetSurface);
        if (!service_bind_scoped_memory_surface(&plan, bindSurface, why, whySize)) return false;
        if (!releasingMem && ctl.gpu.memoryControlSurfaces != 0 &&
            (ctl.gpu.memoryControlSurfaces & ~graphics_scalar_recovery_bit(plan.hardware.memOffsetSurface)) != 0) {
            if (why && whySize) gc_strlcpy(why, whySize,
                "Release the previous memory control surface before changing it");
            return false;
        }
        // The independently refreshed backend must use the same resolved API
        // as the ownership record prepared before its transaction. Leave an
        // unrecorded release unbound so the backend re-verifies ambiguity too.
        if (requested->hasMemOffset && !unrecordedRelease)
            desired_memory_intent_copy(requested, &plan.hardware);
    }
    *owned = plan.owned;
    if (hardware) *hardware = plan.hardware;
    return true;
}

// `hardware` receives what the backend will write: the request plus the release
// of settings it replaces and the retained settings that depend on it.
static bool daemon_prepare_apply_ownership(LinuxGpuController& ctl, const DesiredSettings* previous,
    DesiredSettings* requested, DesiredSettings* owned, DesiredSettings* hardware,
    char* why, size_t whySize) {
    const gc_u32 legacyScope = requested->applicationScope;
    const gc_u32 kept = service_upgrade_legacy_scalar_scope(previous, requested);
    if (legacyScope != requested->applicationScope)
        dlog("daemon apply: legacy request upgraded to scope=%u kept mem=%d power=%d fan=%d (fanMode=%d)\n",
             (unsigned)requested->applicationScope, (kept & SERVICE_LEGACY_UPGRADE_KEPT_MEM) ? 1 : 0,
             (kept & SERVICE_LEGACY_UPGRADE_KEPT_POWER) ? 1 : 0, (kept & SERVICE_LEGACY_UPGRADE_KEPT_FAN) ? 1 : 0,
             requested->hasFan ? requested->fanMode : -1);
    *owned = service_merge_desired_after_mutation(previous, requested);
    if (requested->applicationScope != DESIRED_SCOPE_LEGACY &&
        !daemon_resolve_scoped_ownership(ctl, previous, requested, owned, why, whySize, hardware)) return false;
    if (requested->applicationScope == DESIRED_SCOPE_LEGACY) *hardware = *requested;
    if (requested->resetOcBeforeApply)
        dlog("daemon apply: reset baseline intent merge previousCurvePoints=%d requestedCurvePoints=%d "
             "committedCurvePoints=%d preservedPower=%d preservedFan=%d\n",
             service_desired_curve_point_count(previous), service_desired_curve_point_count(requested),
             service_desired_curve_point_count(owned), owned->hasPowerLimit ? 1 : 0, owned->hasFan ? 1 : 0);
    return true;
}

// Explicit Apply preserves its reviewed physical UUID across scoped ownership
// preparation (whose refresh can rebind NVML) and rechecks mutation authority
// before pinning the journal or writing hardware.
static bool daemon_prepare_explicit_apply_ownership(LinuxGpuController& ctl, const ServiceRequest* req,
    const DesiredSettings* previous, DesiredSettings* requested, DesiredSettings* owned,
    DesiredSettings* hardware, ServiceResponse* resp) {
    char why[256] = {};
    const LinuxGpuUuid* reviewedPtr = linux_backend_selected_uuid(&ctl.gpu);
    const LinuxGpuUuid reviewedUuid = reviewedPtr ? *reviewedPtr : LinuxGpuUuid{};
    {
        ScopedLinuxTransactionUuid prePin(&ctl.gpu,
            linux_gpu_uuid_valid(&reviewedUuid) ? &reviewedUuid : nullptr);
        if (!daemon_prepare_apply_ownership(ctl, previous, requested, owned, hardware, why, sizeof(why))) {
            resp->status = SERVICE_STATUS_ERROR;
            gc_strlcpy(resp->message, sizeof(resp->message), why);
            return false;
        }
    }
    return mutation_preconditions_match(ctl, req, resp, false);
}

static bool daemon_validate_apply_desired(DesiredSettings* d, ServiceResponse* resp) {
    if (d->applicationScope == DESIRED_SCOPE_LEGACY && d->hasLock && d->lockMode == LOCK_MODE_NONE) {
        resp->status = SERVICE_STATUS_ERROR;
        gc_strlcpy(resp->message, sizeof(resp->message),
            "lock mode is required when a VF lock is enabled");
        dlog("daemon apply: rejected enabled lock without a mode\n");
        return false;
    }
    if (d->hasFan && d->fanMode == FAN_MODE_CURVE) {
        fan_curve_normalize(&d->fanCurve);
        char fanValidation[160] = {};
        if (!fan_curve_validate(&d->fanCurve, fanValidation, sizeof(fanValidation))) {
            resp->status = SERVICE_STATUS_ERROR;
            gc_snprintf(resp->message, sizeof(resp->message),
                "fan curve rejected at daemon boundary: %s",
                fanValidation[0] ? fanValidation : "invalid curve");
            return false;
        }
    }
    return true;
}

// After a restart under startup policy "none", carry a settled on-disk ACTIVE
// journal into sparse Apply merging so partial Applies do not drop earlier
// domains. Strip a retired manual fan when no fan-ownership marker is active
// (graceful stop, crash handback, or reboot already returned the fan to Auto).
// Only for a restart within the boot that applied them: a reboot returned the
// GPU to stock, and claiming those settings again would let the next resume
// write what the user has not asked for since.
static const DesiredSettings* daemon_effective_apply_previous(
    const LinuxGpuController& ctl, bool hadPrevious,
    const DesiredSettings* previousDesired, const LinuxJournalPin& journal,
    DesiredSettings* diskPreviousOut) {
    if (hadPrevious) return previousDesired;
    if (!journal.present || journal.owner != LINUX_JOURNAL_OWNER_SERVED ||
        journal.record.state != LINUX_DAEMON_RECORD_ACTIVE)
        return nullptr;
    if (ctl.savedIntentFromEarlierBoot) {
        dlog("daemon apply: saved settings are from an earlier boot; not merged into this Apply\n");
        return nullptr;
    }
    *diskPreviousOut = journal.record.desired;
    daemon_strip_retired_manual_fan(ctl, diskPreviousOut);
    return diskPreviousOut;
}

// Memory surfaces the served card's journal says are written stay tracked until
// released, except a settled record of an earlier boot: the reboot cleared them.
static void daemon_adopt_journal_memory_surfaces(LinuxGpuController& ctl,
                                                 const LinuxJournalPin& journal) {
    if (!journal.present || journal.owner != LINUX_JOURNAL_OWNER_SERVED) return;
    if (ctl.savedIntentFromEarlierBoot && journal.record.state == LINUX_DAEMON_RECORD_ACTIVE) return;
    ctl.gpu.memoryControlSurfaces |= journal.record.memoryControlSurfaces;
}
#endif
