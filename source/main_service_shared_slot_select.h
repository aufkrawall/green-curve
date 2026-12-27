// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows service helpers for administrator-published shared-slot GPU
// selection and pre-supersession Apply binding validation. Included by
// main_service_snapshot_request.cpp (and tests/gpu_selection_sync_tests.cpp).
#include "hardware_capture_runtime.h"

// Validate a restricted shared-slot Apply's target against the authoritative
// published GPU binding under the runtime lock, BEFORE superseding automatic
// work so a refused request cannot cancel pending recovery. On success (for
// non-fingerprint Applies), binds `request->targetGpu` to the resolved target.
static bool service_check_published_gpu_binding_before_apply_locked(
    ServiceRequest* request, const ConfiguredGpuSelection* publishedGpuBinding,
    gc_u32* statusOut, char* err, size_t errSize) {
    if (statusOut) *statusOut = SERVICE_STATUS_ERROR;
    if (!request || !publishedGpuBinding) {
        set_message(err, errSize, "Published GPU binding is missing");
        return false;
    }
    const bool fingerprintReviewed = request->expectedControlFingerprint != 0;
    const bool existingSessionOnly = fingerprintReviewed ||
        nvml_crash_recovery_active() || g_app.adapterCount > 0;
    GpuAdapterInfo publishedTarget = {};
    if (!service_resolve_configured_gpu_target(publishedGpuBinding,
            &publishedTarget, err, errSize, existingSessionOnly)) {
        if (fingerprintReviewed) {
            if (statusOut) *statusOut = SERVICE_STATUS_STALE_STATE;
            set_message(err, errSize,
                "Published profile GPU binding changed; capture and review again before Apply");
        }
        return false;
    }
    const bool bindingMatches = fingerprintReviewed
        ? hardware_capture_target_matches(publishedTarget, request->targetGpu)
        : service_gpu_route_matches_published_binding(
            request->targetGpu, publishedTarget,
            g_app.adapters, g_app.adapterCount);
    if (!bindingMatches) {
        if (statusOut) *statusOut = SERVICE_STATUS_STALE_STATE;
        set_message(err, errSize, fingerprintReviewed
            ? "Published profile GPU binding changed; capture and review again before Apply"
            : "Shared profile is bound to a different GPU; select that GPU before Apply");
        debug_log("service APPLY rejected before supersession: restricted shared slot %u published GPU differs from requested target\n",
            (unsigned int)request->profileSlot);
        return false;
    }
    if (!fingerprintReviewed) request->targetGpu = publishedTarget;
    return true;
}

// A full state read that names a GPU (or an admin-published shared slot) asks
// the service to show that GPU (gpu_selection_sync_policy.h); the Linux daemon
// honours the same targetGpu field. Called under the runtime lock. Switching
// follows the same rules as an Apply retarget: validated identity and
// gpu_intent_owner_policy.h. A caller restricted by the shared-only policy may
// not pick an arbitrary GPU, but may request an authorized read-only selection
// for an administrator-published shared slot so it can obtain a fresh snapshot
// for that slot's GPU before Apply. Returns false with the reason in `err`
// when the service keeps its current GPU. Never writes hardware.
static bool service_snapshot_select_requested_gpu(const ServiceRequest* request,
    bool callerIsAdmin, char* err, size_t errSize) {
    const bool sharedSlotRequested = request &&
        (request->flags & SERVICE_REQUEST_FLAG_SHARED_SLOT) != 0;
    if (!request || (!request->targetGpu.valid && !sharedSlotRequested))
        return true;
    const GpuAdapterInfo before = service_current_runtime_gpu();
    auto transition_active = [&]() {
        return service_update_install_reserved() || nvml_crash_recovery_active() ||
            InterlockedExchangeAdd(&g_serviceRestartRequested, 0) != 0 ||
            InterlockedExchangeAdd(&g_serviceRestartPreparing, 0) != 0;
    };
    ServiceRequest effectiveRequest = *request;
    if (sharedSlotRequested) {
        if (!service_request_shared_slot_coherent(request)) {
            set_message(err, errSize, "Shared profile selection request is invalid.");
            return false;
        }
        // Check transitional states before resolving the slot (which may call
        // hardware_initialize) so a switch never touches a transitional driver.
        if (transition_active()) {
            set_message(err, errSize, "%s", GPU_SELECTION_TRANSITION_MESSAGE);
            return false;
        }
        const int sharedSlot = (int)request->profileSlot;
        ConfiguredGpuSelection publishedBinding = {};
        bool bindingLoaded = false;
        {
            ServicePolicyConfigLockGuard policyLock;
            if (!policyLock.locked()) {
                set_message(err, errSize,
                    "The machine profile policy is temporarily unavailable; the GPU selection was not changed.");
                return false;
            }
            bindingLoaded = service_load_published_shared_slot_binding(
                sharedSlot, &publishedBinding, err, errSize);
        }
        if (!bindingLoaded) {
            debug_log("service snapshot: shared slot %d GPU binding unavailable: %s\n",
                sharedSlot, err && err[0] ? err : "unknown");
            return false;
        }
        GpuAdapterInfo publishedTarget = {};
        if (!service_resolve_configured_gpu_target(
                &publishedBinding, &publishedTarget, err, errSize))
            return false;
        if (request->targetGpu.valid &&
            !service_gpu_route_matches_published_binding(
                request->targetGpu, publishedTarget,
                g_app.adapters, g_app.adapterCount)) {
            set_message(err, errSize,
                "Shared profile is bound to a different GPU; the GPU selection was not changed.");
            debug_log("service snapshot: requested GPU nvapi=%u disagrees with shared slot %d published target nvapi=%u\n",
                request->targetGpu.nvapiIndex, sharedSlot, publishedTarget.nvapiIndex);
            return false;
        }
        effectiveRequest.targetGpu = publishedTarget;
    }
    // Asking for the GPU already shown is not a switch: no policy applies.
    if (gpu_selection_sync_accepted(&effectiveRequest.targetGpu, &before,
            g_app.adapterCount))
        return true;
    if (!callerIsAdmin && !sharedSlotRequested) {
        bool restrictShared = true;
        bool policyReadable = false;
        {
            ServicePolicyConfigLockGuard policyLock;
            policyReadable = policyLock.locked() &&
                get_machine_restrict_policy(&restrictShared);
        }
        if (!policyReadable || restrictShared) {
            set_message(err, errSize, policyReadable
                ? "Your administrator restricts this PC to shared profiles; the GPU follows the shared profile."
                : "The machine profile policy is temporarily unavailable; the GPU selection was not changed.");
            debug_log("service snapshot: requested GPU nvapi=%u not selected for a non-admin caller (policyReadable=%d restricted=%d)\n",
                request->targetGpu.nvapiIndex, policyReadable ? 1 : 0,
                restrictShared ? 1 : 0);
            return false;
        }
    }
    // The same transitional states that defer an automatic Apply: a switch
    // re-enumerates and re-reads the driver, which those owners need alone.
    if (transition_active()) {
        set_message(err, errSize, "%s", GPU_SELECTION_TRANSITION_MESSAGE);
        debug_log("service snapshot: requested GPU nvapi=%u deferred (update=%d nvmlRecovery=%d restart=%ld preparing=%ld)\n",
            effectiveRequest.targetGpu.nvapiIndex,
            service_update_install_reserved() ? 1 : 0,
            nvml_crash_recovery_active() ? 1 : 0,
            (long)InterlockedExchangeAdd(&g_serviceRestartRequested, 0),
            (long)InterlockedExchangeAdd(&g_serviceRestartPreparing, 0));
        return false;
    }
    if (!service_prepare_requested_gpu(&effectiveRequest, false, err, errSize)) {
        debug_log("service snapshot: requested GPU nvapi=%u not selected: %s\n",
            effectiveRequest.targetGpu.nvapiIndex, err && err[0] ? err : "refused");
        return false;
    }
    const GpuAdapterInfo after = service_current_runtime_gpu();
    if (!gpu_adapter_is_same_write_target(&before, &after,
            g_app.adapterCount)) {
        service_refresh_selected_gpu_notification_best_effort(
            &after, "snapshot-selected GPU");
        debug_log("service snapshot: selected requested GPU nvapi=%u (was nvapi=%u valid=%d) adapters=%u\n",
            after.nvapiIndex, before.nvapiIndex, before.valid ? 1 : 0,
            g_app.adapterCount);
    }
    return true;
}
