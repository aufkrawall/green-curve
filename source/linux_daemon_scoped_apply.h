// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included after daemon state and backend helpers; no setters are called here.
#ifndef GREEN_CURVE_LINUX_DAEMON_SCOPED_APPLY_H
#define GREEN_CURVE_LINUX_DAEMON_SCOPED_APPLY_H

static bool daemon_resolve_scoped_ownership(LinuxGpuController& ctl, const DesiredSettings* previous,
    DesiredSettings* requested, DesiredSettings* owned, char* why, size_t whySize,
    DesiredSettings* hardware = nullptr) {
    linux_backend_refresh(&ctl.gpu);
    vf_floor_binding_update(&ctl.gpu.vfFloor, ctl.gpu.curve, ctl.gpu.freqOffsets, VF_NUM_POINTS, 0);
    ServiceScopedApplyPlan plan{};
    if (!service_build_scoped_apply_plan(previous, *requested, ctl.gpu.curve, ctl.gpu.vfFloor.floor,
            false, &plan, why, whySize, true)) return false;
    if (plan.hardware.memOffsetPrecise) {
        LinuxHardwareSnapshot snapshot{};
        if (!linux_backend_capture_snapshot(&ctl.gpu, &snapshot, why, whySize) ||
            !snapshot.memOffsetExact || !service_bind_scoped_memory_surface(
                &plan, snapshot.memOffsetSurface, why, whySize)) return false;
        // The independently refreshed backend must use the same resolved API
        // as the ownership record prepared before its transaction.
        if (requested->hasMemOffset) desired_memory_intent_copy(requested, &plan.hardware);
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
#endif
