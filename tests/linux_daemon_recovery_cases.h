// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: PR #23 follow-up recovery
// regressions (15832-15834) covering explicit Refresh inventory retry, worker-level
// lost-PCI/different-GPU fan ownership accounting, and mixed-capability owner
// release across restart.
#pragma once

static int run_linux_daemon_recovery_cases(LinuxGpuController& ctl, ServiceRequest& req,
                                           ServiceResponse& resp) {
    const auto uuidA = linux_gpu_uuid_parse("GPU-aaaaaaaa-1111-2222-3333-444444444444");
    const auto uuidB = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    const auto fakeGetUuid = +[](nvmlDevice_t, char*, unsigned int) -> nvmlReturn_t {
        return NVML_ERROR_UNKNOWN;
    };
    const auto makeTwoGpu = [&]() {
        fixture = DaemonFixture{};
        fixture_controller(ctl);
        ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 2;
        ctl.gpu.adapters[0].pciDomain = 0;
        ctl.gpu.adapters[0].pciBus = 1;
        ctl.gpu.adapters[0].pciDevice = 0;
        ctl.gpu.adapters[0].pciFunction = 0;
        ctl.gpu.adapters[1] = ctl.gpu.adapters[0];
        ctl.gpu.adapters[1].pciBus = 2;
        ctl.gpu.adapters[1].nvapiIndex = ctl.gpu.adapters[1].nvmlIndex = 1;
        ctl.gpu.selectedAdapterIndex = 0;
        ctl.gpu.selectedGpu = ctl.gpu.adapters[0];
        ctl.gpu.adapterUuids[0] = uuidA;
        ctl.gpu.adapterUuids[1] = uuidB;
        ctl.gpu.getUuid = fakeGetUuid;
    };

    // 15832: transient sibling UUID failure on B blocks Reset on A with a
    // refusal naming B (0000:02:00.0); non-interactive reads do not re-probe,
    // explicit interactive Refresh retries incomplete inventory (persistent
    // failure keeps B blocked, one-shot recovery publishes B's UUID and lets
    // Reset on A succeed, duplicate UUID revokes write identity and blocks).
    makeTwoGpu();
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.diskPresent = true;
    DesiredSettings activePower = {};
    activePower.hasPowerLimit = 1;
    activePower.powerLimitPct = 85;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &activePower, 1, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    ctl.hasActiveDesired = true;
    ctl.activeDesired = activePower;
    ctl.activeTarget = ctl.gpu.adapters[0];
    ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = uuidA;

    // Non-interactive telemetry and snapshot do not invoke inventory refresh.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_TELEMETRY; req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    req.command = SERVICE_CMD_GET_SNAPSHOT;
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (fixture.refreshInventoryCalls != 0) return 15832;
    const ServiceStateEnvelope envBefore = resp.state;

    // Reset on A is refused and names unreadable adapter B (0000:02:00.0);
    // Apply tailors wording to "retry Apply", and when getUuid == nullptr we do
    // not falsely blame an unreadable UUID on a specific card.
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 109, envBefore);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK ||
        !std::strstr(resp.message, "0000:02:00.0") ||
        !std::strstr(resp.message, "retry Apply")) return 15832;
    ctl.gpu.getUuid = nullptr;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 108, envBefore);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK ||
        std::strstr(resp.message, "did not report a UUID") != nullptr) return 15832;
    ctl.gpu.getUuid = fakeGetUuid;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 110, envBefore);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK ||
        !std::strstr(resp.message, "0000:02:00.0") ||
        !std::strstr(resp.message, "retry Reset")) return 15832;

    // Explicit interactive Refresh with persistent failure retries inventory
    // but leaves B unreadable and Reset refused.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.flags = SERVICE_REQUEST_FLAG_INTERACTIVE;
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.refreshInventoryCalls != 1 ||
        (resp.snapshot.adapterSummaries[1].flags & SERVICE_ADAPTER_UUID)) return 15832;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 111, resp.state);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK || !std::strstr(resp.message, "0000:02:00.0"))
        return 15832;

    // Explicit interactive Refresh with one-shot recovery populates B's UUID,
    // publishes it in adapterSummaries[1], and unblocks Reset on A.
    fixture.refreshInventoryRecoverB = true;
    fixture.refreshInventoryRecoveredUuid = uuidB;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.flags = SERVICE_REQUEST_FLAG_INTERACTIVE;
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.refreshInventoryCalls != 2 ||
        !(resp.snapshot.adapterSummaries[1].flags & SERVICE_ADAPTER_UUID) ||
        resp.snapshot.adapterSummaries[1].uuid.bytes[0] != 0xbb) return 15832;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 112, resp.state);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent) return 15832;

    // Duplicate UUID on explicit Refresh revokes write identity, bumps
    // generation, and keeps Reset blocked.
    makeTwoGpu();
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &activePower, 2, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    ctl.hasActiveDesired = true;
    ctl.activeDesired = activePower;
    ctl.activeTarget = ctl.gpu.adapters[0];
    ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = uuidA;
    const gc_u64 genBeforeDup = ctl.gpuGeneration;
    fixture.refreshInventoryDuplicateA = true;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.flags = SERVICE_REQUEST_FLAG_INTERACTIVE;
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (ctl.gpu.writeIdentityResolved || ctl.gpuGeneration <= genBeforeDup) return 15832;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 113, resp.state);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent) return 15832;

    // 15833: worker-level and shutdown-handback accounting when an owned manual
    // fan loses PCI match — both (a) lost PCI metadata on the same BDF+UUID
    // and (b) genuinely different GPU B — retain the marker, publish fault +
    // uncertain + lockout, and issue ZERO hardware fan writes.
    const auto armManualFan = [&](int fanMode) {
        makeTwoGpu();
        fixture_request(req, ctl, SERVICE_CMD_APPLY, 114, fixture_observe(ctl));
        req.desired = {};
        req.desired.hasFan = 1;
        req.desired.fanAuto = 0;
        req.desired.fanMode = fanMode;
        req.desired.fanPercent = 65;
        fan_curve_set_default(&req.desired.fanCurve);
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        return resp.status == SERVICE_STATUS_OK && ctl.fanOwnershipMarkerCommitted &&
               fixture.fanMarkerPresent && !ctl.stateUncertain;
    };
    // Subcase A1: worker evaluates after recovery loses PCI metadata (deviceId=0, pciInfoValid=false).
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    ctl.gpu.selectedGpu.deviceId = 0;
    ctl.gpu.selectedGpu.pciInfoValid = false;
    ctl.gpu.adapters[0] = ctl.gpu.selectedGpu;
    fixture.fanAutoCalls = 0;
    unsigned int pollMs = 999u;
    if (daemon_fan_worker_evaluate_state(ctl, &pollMs) || pollMs != 0 ||
        fixture.fanAutoCalls != 0 || !ctl.stateUncertain ||
        !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent ||
        !ctl.fanOwnershipHandbackPending ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE)
        return 15833;
    // Subcase A2: shutdown handback directly after lost PCI metadata (before worker ran).
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    ctl.gpu.selectedGpu.deviceId = 0;
    ctl.gpu.selectedGpu.pciInfoValid = false;
    ctl.gpu.adapters[0] = ctl.gpu.selectedGpu;
    fixture.fanAutoCalls = 0;
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls != 0 || !ctl.stateUncertain ||
        !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent ||
        !ctl.fanOwnershipHandbackPending ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE)
        return 15833;
    // Subcase B1: worker evaluates when selected GPU is genuinely different GPU B (curve fan).
    if (!armManualFan(FAN_MODE_CURVE)) return 15833;
    ctl.gpu.selectedAdapterIndex = 1;
    ctl.gpu.selectedGpu = ctl.gpu.adapters[1];
    fixture.fanAutoCalls = 0;
    pollMs = 999u;
    if (daemon_fan_worker_evaluate_state(ctl, &pollMs) || pollMs != 0 ||
        fixture.fanAutoCalls != 0 || !ctl.stateUncertain ||
        !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent ||
        !ctl.fanOwnershipHandbackPending ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE)
        return 15833;
    // Subcase B2: shutdown handback on different GPU B issues zero writes to B.
    if (!armManualFan(FAN_MODE_CURVE)) return 15833;
    ctl.gpu.selectedAdapterIndex = 1;
    ctl.gpu.selectedGpu = ctl.gpu.adapters[1];
    fixture.fanAutoCalls = 0;
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls != 0 || !ctl.stateUncertain ||
        !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent ||
        !ctl.fanOwnershipHandbackPending ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE)
        return 15833;
    // Subcase C (B1): intervening targeted non-interactive snapshot naming the
    // incomplete adapter after lost PCI metadata does NOT weaken activeTarget
    // or restore fan authority; worker stays blocked with zero fan writes.
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    ctl.gpu.selectedGpu.deviceId = 0;
    ctl.gpu.selectedGpu.pciInfoValid = false;
    ctl.gpu.adapters[0] = ctl.gpu.selectedGpu;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    fixture.fanAutoCalls = 0;
    pollMs = 999u;
    if (!ctl.activeTarget.pciInfoValid ||
        daemon_fan_worker_evaluate_state(ctl, &pollMs) || pollMs != 0 ||
        fixture.fanAutoCalls != 0 || !ctl.stateUncertain ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES) return 15833;
    // Subcase D (S2): live NVML handle reporting swapped UUID B (even when
    // cached adapterUuids[0] still says A or is empty) blocks BOTH worker
    // evaluation and shutdown handback with zero fan writes.
    const auto liveUuidB = +[](nvmlDevice_t, char* out, unsigned int size) -> nvmlReturn_t {
        gc_strlcpy(out, size, "GPU-bbbbbbbb-1111-2222-3333-444444444444");
        return NVML_SUCCESS;
    };
    for (int singleEmptyCache = 0; singleEmptyCache < 2; ++singleEmptyCache) {
        if (!armManualFan(FAN_MODE_FIXED)) return 15833;
        ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xA101);
        ctl.gpu.getUuid = liveUuidB;
        if (singleEmptyCache) {
            ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
            ctl.gpu.adapterUuids[0] = LinuxGpuUuid{};
        }
        fixture.fanAutoCalls = 0;
        pollMs = 999u;
        if (daemon_fan_worker_evaluate_state(ctl, &pollMs) || pollMs != 0 ||
            ctl.gpu.writeIdentityResolved || fixture.fanAutoCalls != 0 ||
            !ctl.stateUncertain) return 15833;
        if (!armManualFan(FAN_MODE_FIXED)) return 15833;
        ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xA101);
        ctl.gpu.getUuid = liveUuidB;
        if (singleEmptyCache) {
            ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
            ctl.gpu.adapterUuids[0] = LinuxGpuUuid{};
        }
        fixture.fanAutoCalls = 0;
        daemon_release_fan_to_driver(ctl);
        if (ctl.gpu.writeIdentityResolved || fixture.fanAutoCalls != 0 ||
            !ctl.stateUncertain || !fixture.fanMarkerPresent) return 15833;
    }
    // A live UUID that cannot be read contradicts nothing: the worker keeps its
    // authority and reports a failed poll (16082 follows it to the lockout), and
    // the shutdown still returns the fan to the driver.
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xA101);
    ctl.gpu.getUuid = fakeGetUuid;
    fixture.fanAutoCalls = 0;
    pollMs = 0;
    bool uuidUnreadable = false;
    if (!daemon_fan_worker_evaluate_state(ctl, &pollMs, &uuidUnreadable) || !uuidUnreadable ||
        pollMs == 0 || fixture.fanAutoCalls != 0 || ctl.stateUncertain ||
        ctl.autoRestoreGuard.lockedOut) return 15833;
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xA101);
    ctl.gpu.getUuid = fakeGetUuid;
    fixture.fanAutoCalls = 0;
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls != 1 || ctl.stateUncertain || fixture.fanMarkerPresent ||
        ctl.autoRestoreGuard.lockedOut) return 15833;
    // Failed uncertainty handback (e.g. sustained fan undercount) retains the
    // marker, latches fanOwnershipHandbackPending + lockout, and publishes the
    // fan fault instead of silently idling the worker (Astra Should-fix).
    if (!armManualFan(FAN_MODE_FIXED)) return 15833;
    fixture.failFanAuto = true;
    daemon_fan_ownership_release_for_uncertain(ctl, "fixture undercount");
    fixture.failFanAuto = false;
    if (!ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent ||
        !ctl.fanOwnershipHandbackPending ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE)
        return 15833;

    // 15834: mixed-capability pair across daemon restart with startup policy
    // `none`: limited-capability A (power only, no writable memory offset)
    // commits settled ACTIVE record -> restart clears in-memory intent -> B is
    // blocked -> failed owned-control Reset on A keeps active.bin and keeps B
    // blocked -> verified owned-control Reset on A releases active.bin and
    // unblocks B -> unfinished recovery (UNCERTAIN/PREPARED/graphics/uncertain
    // controller) is never eligible for owned-control fallback.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.limitedCapNoFullReset = true;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 120, fixture_observe(ctl));
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE) return 15834;

    // Simulate daemon restart with startup policy `none`.
    ctl.hasActiveDesired = false;
    ctl.activeDesired = {};
    ctl.activeTarget = {};
    ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = {};
    ctl.stateUncertain = false;

    // Switch to full-capability GPU B: Apply and Reset are blocked by A's saved journal.
    const GpuAdapterInfo cardA = ctl.gpu.adapters[0];
    const GpuAdapterInfo cardB = ctl.gpu.adapters[1];
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = cardB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || ctl.gpu.selectedAdapterIndex != 1) return 15834;
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 121, fixture_observe(ctl));
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK || !std::strstr(resp.message, "0000:01:00.0")) return 15834;

    // Switch back to limited-capability A: failed Reset restores active.bin and keeps B blocked.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = cardA;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || ctl.gpu.selectedAdapterIndex != 0) return 15834;
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.failReset = true;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 122, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK ||
        fixture.lastResetCapturePlan.requiredOwnedDomains != SERVICE_MUTATION_DOMAIN_POWER ||
        !fixture.lastResetCapturePlan.allowOwnedOnlyFallback ||
        fixture.lastResetPlan.requiredOwnedDomains != SERVICE_MUTATION_DOMAIN_POWER ||
        !fixture.lastResetHadRollbackSnap ||
        !fixture.diskPresent || fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE) return 15834;

    // B is still blocked after A's failed Reset.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = cardB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 123, fixture_observe(ctl));
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK) return 15834;

    // Verified owned-control Reset on limited-capability A clears active.bin and unblocks B.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = cardA;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.failReset = false;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 124, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        fixture.lastResetPlan.requiredOwnedDomains != SERVICE_MUTATION_DOMAIN_POWER) return 15834;

    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    req.targetGpu = cardB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_ALL;
    fixture.limitedCapNoFullReset = false;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 125, fixture_observe(ctl));
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.diskPresent) return 15834;

    // Unfinished recovery on limited-capability A (UNCERTAIN, PREPARED,
    // graphicsControlSurfaces, or ctl.stateUncertain) never gets ownedReleaseDomains.
    for (int mode = 0; mode < 4; ++mode) {
        makeTwoGpu();
        ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
        fixture.limitedCapNoFullReset = true;
        fixture.diskPresent = true;
        const LinuxDaemonRecordState st = mode == 0 ? LINUX_DAEMON_RECORD_UNCERTAIN
            : mode == 1 ? LINUX_DAEMON_RECORD_PREPARED : LINUX_DAEMON_RECORD_ACTIVE;
        const gc_u32 gfxMask = mode == 2 ? 1u : 0u;
        linux_daemon_record_initialize(&fixture.disk, st, &ctl.gpu.adapters[0], &activePower,
            (gc_u64)(130 + mode), SERVICE_OPERATION_IN_PROGRESS, GPU_LOCATION_ROLE_REQUIRED,
            &uuidA, gfxMask);
        if (mode == 3) ctl.stateUncertain = true;
        fixture_request(req, ctl, SERVICE_CMD_RESET, (gc_u64)(130 + mode), fixture_observe(ctl));
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        if (resp.status == SERVICE_STATUS_OK ||
            fixture.lastResetCapturePlan.allowOwnedOnlyFallback)
            return 15834;
    }

    // 15834b (B2): partial Apply (fan-only) after restart with policy `none`
    // preserves previously applied power ownership from active.bin so Reset
    // requires BOTH POWER and FAN.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains =
        SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_FAN;
    fixture.limitedCapNoFullReset = true;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 140, fixture_observe(ctl));
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.diskPresent) return 15834;
    ctl.hasActiveDesired = false;
    ctl.activeDesired = {};
    ctl.activeTarget = {};
    ctl.activeTargetUuid = {};
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 141, fixture_observe(ctl));
    req.desired = {};
    req.desired.hasFan = 1;
    req.desired.fanAuto = 0;
    req.desired.fanMode = FAN_MODE_FIXED;
    req.desired.fanPercent = 65;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.disk.desired.hasPowerLimit ||
        fixture.disk.desired.powerLimitPct != 85 || !fixture.disk.desired.hasFan)
        return 15834;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 142, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        fixture.lastResetPlan.requiredOwnedDomains !=
            (SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_FAN))
        return 15834;

    // 15834c (S3 / Neon S2): no-VF limited-capability GPU (vfSnapshotFresh=false,
    // topologySignature=0) commits power-only ACTIVE -> restart policy `none` ->
    // Reset with SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY and topologySignature=0
    // succeeds and unblocks B; refuses RESET_OWNED_ONLY on VF/UNCERTAIN records.
    makeTwoGpu();
    ctl.gpu.vfSnapshotFresh = false;
    ctl.gpu.numPopulated = 0;
    ctl.gpu.health.reason = SERVICE_GPU_HEALTH_NVAPI_LIBRARY_UNAVAILABLE;
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.limitedCapNoFullReset = true;
    const ServiceStateEnvelope noVfEnv = fixture_observe(ctl);
    if (noVfEnv.topologySignature != 0) return 15834;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 143, noVfEnv);
    req.desired = activePower;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.diskPresent) return 15834;
    ctl.hasActiveDesired = false;
    ctl.activeDesired = {};
    ctl.activeTarget = {};
    ctl.activeTargetUuid = {};
    fixture_request(req, ctl, SERVICE_CMD_RESET, 144, fixture_observe(ctl));
    req.flags |= SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        !fixture.lastResetPlan.forceOwnedOnly ||
        fixture.lastResetPlan.requiredOwnedDomains != SERVICE_MUTATION_DOMAIN_POWER)
        return 15834;
    // RESET_OWNED_ONLY on a VF-owning or UNCERTAIN record stays refused.
    fixture.diskPresent = true;
    DesiredSettings vfDesired = {};
    vfDesired.hasGpuOffset = 1;
    vfDesired.gpuOffsetMHz = 50;
    vfDesired.hasCurvePoint[0] = 1;
    vfDesired.curvePointMHz[0] = 1230;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &vfDesired, 145, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 146, fixture_observe(ctl));
    req.flags |= SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent) return 15834;

    // RESET_OWNED_ONLY rejects topology-less (0) requests once VF topology
    // returns without changing gpuGeneration, and rejects any wrong nonzero
    // topology signature (Astra B3).
    makeTwoGpu();
    ctl.gpu.vfSnapshotFresh = false;
    ctl.gpu.numPopulated = 0;
    ctl.gpu.health.reason = SERVICE_GPU_HEALTH_NVAPI_LIBRARY_UNAVAILABLE;
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.limitedCapNoFullReset = true;
    const ServiceStateEnvelope envNoVf = fixture_observe(ctl);
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &activePower, 1460, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    // VF topology returns without bumping gpuGeneration.
    ctl.gpu.vfSnapshotFresh = true;
    ctl.gpu.numPopulated = 4;
    ctl.gpu.health.reason = SERVICE_GPU_HEALTH_NONE;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 1461, envNoVf);
    req.flags |= SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || !fixture.diskPresent) return 15834;
    // Wrong nonzero topology signature is also rejected.
    ServiceStateEnvelope envWrongTopo = fixture_observe(ctl);
    envWrongTopo.topologySignature += 1;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 1462, envWrongTopo);
    req.flags |= SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || !fixture.diskPresent) return 15834;

    // 15834d (S4): entirely inert settled ACTIVE journal (Auto fan on fanless
    // GPU, no fan marker) yields verifiedEmptyRelease and clears cleanly.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    gpu_capability_set(&ctl.gpu.capability, SERVICE_MUTATION_DOMAIN_FAN, GPU_DOMAIN_CAP_ABSENT);
    fixture.limitedCapNoFullReset = true;
    fixture.diskPresent = true;
    DesiredSettings inertAuto = {};
    inertAuto.hasFan = 1;
    inertAuto.fanAuto = 1;
    inertAuto.fanMode = FAN_MODE_AUTO;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &inertAuto, 147, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 148, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        !fixture.lastResetPlan.verifiedEmptyRelease ||
        fixture.lastResetPlan.requiredOwnedDomains != 0u) return 15834;

    // 15834e: after a policy-`none` restart with a settled ACTIVE journal that
    // contains a retired manual fan (!fanOwnershipMarkerCommitted), an
    // unrelated power-only Apply must NOT resurrect the manual fan, create a
    // fan marker, or activate the fan worker; if a fan marker IS still
    // committed (stranded manual fan), it IS preserved.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains =
        SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_FAN;
    fixture.diskPresent = true;
    DesiredSettings retiredFanJournal = activePower;
    retiredFanJournal.hasFan = 1;
    retiredFanJournal.fanAuto = 0;
    retiredFanJournal.fanMode = FAN_MODE_FIXED;
    retiredFanJournal.fanPercent = 65;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &retiredFanJournal, 149, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    ctl.fanOwnershipMarkerCommitted = false;
    fixture.fanMarkerPresent = false;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 150, fixture_observe(ctl));
    req.desired = {};
    req.desired.hasPowerLimit = 1;
    req.desired.powerLimitPct = 90;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    pollMs = 999u;
    if (resp.status != SERVICE_STATUS_OK || ctl.fanOwnershipMarkerCommitted ||
        fixture.fanMarkerPresent || ctl.activeDesired.hasFan ||
        fixture.disk.desired.hasFan || !fixture.disk.desired.hasPowerLimit ||
        fixture.disk.desired.powerLimitPct != 90 ||
        daemon_fan_worker_evaluate_state(ctl, &pollMs) || pollMs != 0)
        return 15834;
    // With a still-committed fan marker (stranded manual fan), power-only Apply
    // keeps the manual fan ownership instead of dropping it.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains =
        SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_FAN;
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &retiredFanJournal, 151, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    ctl.fanOwnershipMarkerCommitted = true;
    fixture.fanMarkerPresent = true;
    ctl.fanOwnershipRecord = LinuxFanOwnershipMarker{};
    ctl.fanOwnershipRecord.targetGpu = ctl.gpu.adapters[0];
    ctl.fanOwnershipRecord.targetLocationRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.fanOwnershipRecord.targetUuid = uuidA;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 152, fixture_observe(ctl));
    req.desired = {};
    req.desired.hasPowerLimit = 1;
    req.desired.powerLimitPct = 90;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.fanOwnershipMarkerCommitted ||
        !ctl.activeDesired.hasFan || ctl.activeDesired.fanMode != FAN_MODE_FIXED ||
        !fixture.disk.desired.hasFan || fixture.disk.desired.powerLimitPct != 90)
        return 15834;
    // Consistent retired-fan Reset (Astra S1): after confirmed shutdown handback
    // and policy-`none` restart (!fanOwnershipMarkerCommitted), Reset does NOT
    // require FAN for the retired manual fan — so power-only release succeeds
    // even when FAN control is unavailable and leaves external fan untouched.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    fixture.limitedCapNoFullReset = true;
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &retiredFanJournal, 153, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA);
    ctl.fanOwnershipMarkerCommitted = false;
    fixture.fanMarkerPresent = false;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 154, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        fixture.lastResetPlan.requiredOwnedDomains != SERVICE_MUTATION_DOMAIN_POWER)
        return 15834;

    // 15834f (Astra R5 B1c/B2): daemon refuses inert Auto Apply on 0-fan report
    // while manual fan ownership is committed, and forwards persisted
    // memoryControlSurfaces across policy-`none` restart & intervening Apply.
    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    gpu_capability_set(&ctl.gpu.capability, SERVICE_MUTATION_DOMAIN_FAN, GPU_DOMAIN_CAP_ABSENT);
    ctl.fanOwnershipMarkerCommitted = fixture.fanMarkerPresent = true;
    ctl.gpu.ownedFanCount = ctl.gpu.persistedOwnedFanCount = 2u;
    ctl.gpu.fanOwnershipMarkerActive = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "boot-1",
        &ctl.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &uuidA, 2u);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 155, fixture_observe(ctl));
    req.desired = {}; req.desired.hasFan = 1; req.desired.fanAuto = 1; req.desired.fanMode = FAN_MODE_AUTO;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || !ctl.fanOwnershipMarkerCommitted ||
        !fixture.fanMarkerPresent) return 15834;

    makeTwoGpu();
    ctl.gpu.health.availableMutationDomains =
        SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
    fixture.limitedCapNoFullReset = true;
    fixture.diskPresent = true;
    DesiredSettings memJournal = activePower;
    memJournal.hasMemOffset = 1; memJournal.memOffsetMHz = 100;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &memJournal, 156, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, GRAPHICS_SCALAR_RECOVERY_P0);
    // Intervening power-only Apply after policy-`none` restart preserves P0 surface!
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 157, fixture_observe(ctl));
    req.desired = {}; req.desired.hasPowerLimit = 1; req.desired.powerLimitPct = 90;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_P0) return 15834;
    // Simulate second policy-`none` restart: Reset plan still carries P0 surface!
    ctl.hasActiveDesired = false; ctl.activeDesired = {}; ctl.gpu.memoryControlSurfaces = 0;
    fixture_request(req, ctl, SERVICE_CMD_RESET, 158, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent ||
        fixture.lastResetCapturePlan.requiredMemorySurfaces != GRAPHICS_SCALAR_RECOVERY_P0 ||
        (fixture.lastResetCapturePlan.requiredOwnedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) == 0)
        return 15834;

    // 16050-16054 (R10 request-level regressions: Astra SF3 / B3 + Neon B2):
    // 16050: no-write resume failure preserves prior ACTIVE journal + memoryControlSurfaces.
    makeTwoGpu();
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &memJournal, 159, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, GRAPHICS_SCALAR_RECOVERY_P0);
    ctl.hasActiveDesired = true; ctl.activeDesired = memJournal;
    ctl.activeTarget = ctl.gpu.adapters[0]; ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = uuidA; ctl.gpu.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_P0;
    fixture.failApplyNoWrite = true; fixture.removeCalls = 0;
    req = fixture_resume_req(); resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_P0 ||
        fixture.removeCalls != 0 || ctl.stateUncertain)
        return 16050;
    // 16051: no-write resume standby-stash failure preserves prior UNCERTAIN journal and stash.
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_UNCERTAIN,
        &ctl.gpu.adapters[0], &memJournal, 159, SERVICE_OPERATION_FAILED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, GRAPHICS_SCALAR_RECOVERY_P0);
    ctl.stateUncertain = true; ++ctl.uncertainSerial;
    ctl.standbyFanStash = {}; ctl.standbyFanStash.valid = true;
    ctl.standbyFanStash.replaced = memJournal; ctl.standbyFanStash.replacedTarget = ctl.gpu.adapters[0];
    ctl.standbyFanStash.replacedRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.standbyFanStash.replacedUuid = uuidA; ctl.standbyFanStash.uncertainSerial = ctl.uncertainSerial;
    ctl.standbyFanStash.handbackHasIntent = true; ctl.standbyFanStash.handbackIntent = memJournal;
    fixture.removeCalls = 0;
    req = fixture_resume_req(); resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_P0 ||
        fixture.removeCalls != 0 || !ctl.standbyFanStash.valid)
        return 16051;
    // 16052: fan-only EXPLICIT_RELEASE while memoryControlSurfaces!=0 persists UNCERTAIN (never deletes active.bin).
    makeTwoGpu();
    DesiredSettings fanOnly = {}; fanOnly.hasFan = 1; fanOnly.fanMode = FAN_MODE_FIXED; fanOnly.fanPercent = 65;
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &fanOnly, 160, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, GRAPHICS_SCALAR_RECOVERY_ALL);
    ctl.hasActiveDesired = true; ctl.activeDesired = fanOnly;
    ctl.activeTarget = ctl.gpu.adapters[0]; ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = uuidA; ctl.gpu.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_ALL;
    ctl.fanOwnershipMarkerCommitted = fixture.fanMarkerPresent = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "boot-1",
        &ctl.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &uuidA, 1u);
    ctl.gpu.ownedFanCount = 0u;
    fixture.removeCalls = 0;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 161, fixture_observe(ctl));
    req.desired = {}; req.desired.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    req.desired.hasFan = 1; req.desired.fanAuto = 1; req.desired.fanMode = FAN_MODE_AUTO;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_ALL ||
        ctl.hasActiveDesired || !ctl.stateUncertain || fixture.fanMarkerPresent)
        return 16052;
    // 16053: empty-intent automatic restore with unreleased memoryControlSurfaces persists UNCERTAIN on disk.
    makeTwoGpu();
    ctl.gpu.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_ALL;
    DesiredSettings emptyIntent = {};
    LinuxAutoRestoreOutcome arUnc = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &emptyIntent,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, nullptr, false);
    if (!arUnc.success || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_ALL ||
        ctl.hasActiveDesired || !ctl.stateUncertain)
        return 16053;
    // 16054: empty-intent automatic restore losing post-write identity fails closed and rolls back.
    makeTwoGpu();
    ctl.gpu.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_ALL;
    fixture.loseUuidAfterWrite = true;
    LinuxAutoRestoreOutcome arId = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &emptyIntent,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, nullptr, false);
    if (arId.success || fixture.restoreCalls != 1 || !ctl.stateUncertain ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN)
        return 16054;
    // 16055-16056 (Astra R11 B2 + Neon R11 B1): migrated v11 EXPLICIT_RELEASE
    // with ambiguous writable P0=10 and GLOBAL=200 refuses in daemon_resolve_scoped_ownership
    // on both interactive handle_request() and automatic restore, with zero applyCalls.
    makeTwoGpu();
    static int r11P0Val = 10, r11GlVal = 200;
    r11P0Val = 10; r11GlVal = 200;
    ctl.gpu.nvml.getClockOffsets = +[](nvmlDevice_t, nvmlClockOffset_t* info) -> nvmlReturn_t {
        if (!info || info->type != NVML_CLOCK_MEM) return NVML_ERROR_NOT_SUPPORTED;
        info->clockOffsetMHz = r11P0Val; info->minClockOffsetMHz = -2000; info->maxClockOffsetMHz = 2000;
        return NVML_SUCCESS;
    };
    ctl.gpu.nvml.setClockOffsets = +[](nvmlDevice_t, nvmlClockOffset_t*) -> nvmlReturn_t { return NVML_SUCCESS; };
    ctl.gpu.nvml.getMemClkVfOffset = +[](nvmlDevice_t, int* out) -> nvmlReturn_t { *out = r11GlVal; return NVML_SUCCESS; };
    ctl.gpu.nvml.setMemClkVfOffset = +[](nvmlDevice_t, int) -> nvmlReturn_t { return NVML_SUCCESS; };
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &memJournal, 162, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, 0u); // v11 migrated: mask==0
    ctl.hasActiveDesired = true; ctl.activeDesired = memJournal;
    ctl.activeTarget = ctl.gpu.adapters[0]; ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    ctl.activeTargetUuid = uuidA; ctl.gpu.memoryControlSurfaces = 0u;
    fixture.applyCalls = 0;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 163, fixture_observe(ctl));
    req.desired = {}; req.desired.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    req.desired.hasMemOffset = 1;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 || !fixture.diskPresent ||
        !std::strstr(resp.message, "ambiguous"))
        return 16055;
    DesiredSettings autoRel = {}; autoRel.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    autoRel.hasMemOffset = 1;
    LinuxAutoRestoreOutcome arAmb = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &autoRel,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, &fixture.disk, true);
    if (arAmb.success || arAmb.attempted || fixture.applyCalls != 0 || !fixture.diskPresent ||
        !std::strstr(arAmb.message, "ambiguous"))
        return 16056;
    // 16057 (Astra R12 SF1): precise-but-unbound migrated record (memOffsetPrecise=1,
    // memOffsetSurface=UNSPECIFIED, mask==0) refuses explicitly named P0 release as ambiguous.
    ctl.activeDesired.memOffsetPrecise = 1;
    ctl.activeDesired.memOffsetHz = 100000000LL;
    ctl.activeDesired.memOffsetSurface = CLOCK_OFFSET_SURFACE_UNSPECIFIED;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &ctl.activeDesired, 164, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, 0u);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 164, fixture_observe(ctl));
    req.desired = {}; req.desired.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    req.desired.hasMemOffset = 1; req.desired.memOffsetPrecise = 1;
    req.desired.memOffsetSurface = CLOCK_OFFSET_SURFACE_P0;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.applyCalls != 0 || !fixture.diskPresent ||
        !std::strstr(resp.message, "ambiguous"))
        return 16057;
    // 16058 (Astra R13 SF2): automatic restore with verify-only success (anyWrite==false)
    // followed by persistence failure restores prior journal cleanly without UNCERTAIN or lockout.
    makeTwoGpu();
    fixture.diskPresent = true;
    linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
        &ctl.gpu.adapters[0], &memJournal, 165, SERVICE_OPERATION_SUCCEEDED,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, 0u);
    ctl.gpu.nvml.getClockOffsets = +[](nvmlDevice_t, nvmlClockOffset_t* info) -> nvmlReturn_t {
        if (!info || info->type != NVML_CLOCK_MEM) return NVML_ERROR_NOT_SUPPORTED;
        info->clockOffsetMHz = 0; info->minClockOffsetMHz = -2000; info->maxClockOffsetMHz = 2000;
        return NVML_SUCCESS;
    };
    ctl.gpu.nvml.setClockOffsets = +[](nvmlDevice_t, nvmlClockOffset_t*) -> nvmlReturn_t { return NVML_SUCCESS; };
    ctl.gpu.nvml.getMemClkVfOffset = +[](nvmlDevice_t, int* out) -> nvmlReturn_t { *out = 0; return NVML_SUCCESS; };
    ctl.gpu.nvml.setMemClkVfOffset = +[](nvmlDevice_t, int) -> nvmlReturn_t { return NVML_SUCCESS; };
    fixture.applyVerifyOnlySuccess = true;
    fixture.failStateRemove = true;
    DesiredSettings emptyBoot = {};
    const LinuxDaemonStateRecord priorDisk = fixture.disk;
    LinuxAutoRestoreOutcome arVoFail = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &emptyBoot,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, &priorDisk, true);
    if (arVoFail.success || arVoFail.attempted || fixture.restoreCalls != 0 ||
        ctl.stateUncertain || ctl.autoRestoreGuard.lockedOut != 0 ||
        !fixture.diskPresent || fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE)
        return 16058;
    // 16059 (Astra R14 SF1): (a) verify-only automatic restore success reports attempted==false;
    // (b) when both commit and prior-journal restore fail on a zero-write transaction, stays
    // fail-closed (UNCERTAIN + lockout) while reporting no hardware write and the restore error.
    fixture.failStateRemove = false;
    LinuxAutoRestoreOutcome arVoOk = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &emptyBoot,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, &priorDisk, true);
    if (!arVoOk.success || arVoOk.attempted || fixture.diskPresent)
        return 16059;
    fixture.diskPresent = true;
    fixture.disk = priorDisk;
    fixture.failStateRemove = true;
    fixture.activeStoreFailures = 1; // let PREPARED succeed, fail prior-ACTIVE restore!
    fixture.restoreCalls = 0;
    LinuxAutoRestoreOutcome arVoBothFail = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &emptyBoot,
        GPU_LOCATION_ROLE_REQUIRED, &uuidA, &priorDisk, true);
    if (arVoBothFail.success || arVoBothFail.attempted || fixture.restoreCalls != 0 ||
        !ctl.stateUncertain || ctl.autoRestoreGuard.lockedOut == 0 ||
        !std::strstr(arVoBothFail.message, "no hardware write") ||
        !std::strstr(arVoBothFail.message, "fixture: state not removed") ||
        !std::strstr(arVoBothFail.message, "fixture: record not stored") ||
        std::strstr(arVoBothFail.message, "after hardware write") != nullptr ||
        std::strstr(arVoBothFail.message, "rollback") != nullptr ||
        !std::strstr(ctl.autoApplyFailure.detail, "no hardware write") ||
        !std::strstr(ctl.autoApplyFailure.detail, "fixture: state not removed") ||
        !std::strstr(ctl.autoApplyFailure.detail, "fixture: record not stored") ||
        std::strstr(ctl.autoApplyFailure.detail, "rollback") != nullptr)
        return 16070;

    return 0;
}
