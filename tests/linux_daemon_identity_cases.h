// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: identity-transition,
// rediscovery-generation, marker-UUID propagation, and uncertain-rollback
// recovery cases (15800-15808, 15817-15820, 15823-15827).
#pragma once

static int run_linux_daemon_identity_cases(LinuxGpuController& ctl, ServiceRequest& req,
                                           ServiceResponse& resp) {
    const auto setup = [&](const LinuxDaemonStateRecord* journal) {
        fixture = DaemonFixture{};
        fixture_controller(ctl);
        ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 2;
        ctl.gpu.adapters[1] = ctl.gpu.adapters[0];
        ctl.gpu.adapters[1].pciBus = 2;
        ctl.gpu.adapters[1].deviceId = 0x220410deu;
        if (journal) { fixture.diskPresent = true; fixture.disk = *journal; }
    };
    const auto send = [&](gc_u32 command, gc_u64 operationId) {
        fixture_request(req, ctl, command, operationId, fixture_observe(ctl));
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
    };
    const auto holdIntent = [&](const GpuAdapterInfo& owner) {
        ctl.hasActiveDesired = true;
        ctl.activeTarget = owner;
        ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
        ctl.activeDesired = DesiredSettings{};
        ctl.activeDesired.hasGpuOffset = 1;
        ctl.activeDesired.gpuOffsetMHz = 45;
    };
    setup(nullptr);
    const LinuxDaemonStateRecord own = fixture_journal(ctl.gpu.adapters[0], LINUX_DAEMON_RECORD_ACTIVE);
    LinuxDaemonStateRecord boundA = own;
    boundA.targetUuid = linux_gpu_uuid_parse("GPU-aaaaaaaa-1111-2222-3333-444444444444");
    boundA.checksum = linux_daemon_record_checksum(&boundA);
    const LinuxGpuUuid uuidB = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    const LinuxGpuUuid uuidC = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");

    // 15800: successful rollback with active in-memory intent restores the
    // pinned disk preimage intact (preserving operationId).
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    send(SERVICE_CMD_APPLY, 9);
    if (resp.status != SERVICE_STATUS_OK || fixture.disk.operationId != 9) return 15800;
    fixture.activeStoreFailures = 1;
    send(SERVICE_CMD_APPLY, 10);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE || fixture.disk.operationId != 9)
        return 15800;

    // 15801: single-GPU untargeted and fingerprint-reviewed select_request_gpu
    // paths reject a live handle UUID contradiction, revoke writeIdentityResolved
    // and bump gpuGeneration.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0x1);
    ctl.gpu.getUuid = [](nvmlDevice_t, char* out, unsigned int len) -> nvmlReturn_t {
        std::snprintf(out, len, "GPU-bbbbbbbb-1111-2222-3333-444444444444");
        return NVML_SUCCESS;
    };
    const gc_u64 genBefore = ctl.gpuGeneration;
    char swapErr[128] = {};
    if (select_request_gpu(ctl, nullptr, swapErr, sizeof(swapErr)) ||
        ctl.gpu.writeIdentityResolved || ctl.gpuGeneration == genBefore) return 15801;
    ctl.gpu.writeIdentityResolved = true;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const gc_u64 genFpBefore = ctl.gpuGeneration;
    req = ServiceRequest{};
    req.targetGpu = ctl.gpu.adapters[0];
    req.expectedControlFingerprint = 1;
    if (select_request_gpu(ctl, &req, swapErr, sizeof(swapErr)) ||
        ctl.gpu.writeIdentityResolved || ctl.gpuGeneration == genFpBefore) return 15801;
    ctl.gpu.getUuid = nullptr;
    ctl.gpu.nvmlDevice = nullptr;

    // 15802: path-aware fixture removal keeps active.bin when retiring fan-owned.bin.
    setup(&own);
    fixture.fanMarkerPresent = true;
    char removeErr[64] = {};
    if (!linux_daemon_state_remove(GC_DAEMON_FAN_MARKER_FILE, removeErr, sizeof(removeErr)) ||
        fixture.fanMarkerPresent || !fixture.diskPresent) return 15802;

    // 15803: Reset dropping UUID binding on partial multi-GPU reads records
    // REQUIRED (never ADVISORY), and an adapter lacking PCI info also forces REQUIRED.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.failStateRemove = fixture.failRestoreSnapshot = true;
    send(SERVICE_CMD_RESET, 80);
    if (fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        linux_gpu_uuid_valid(&fixture.disk.targetUuid) ||
        fixture.disk.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED) return 15803;
    setup(nullptr);
    ctl.gpu.adapters[1].pciInfoValid = false;
    ctl.gpu.adapters[1].deviceId = 0;
    send(SERVICE_CMD_APPLY, 81);
    if (resp.status != SERVICE_STATUS_OK ||
        fixture.disk.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED) return 15803;

    // 15804: passive capture on card B never leaks card A's owned fan intent.
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.hasFan = 1;
    ctl.activeDesired.fanMode = FAN_MODE_FIXED;
    ctl.activeDesired.fanPercent = 67;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = uuidB;
    ctl.gpu.adapterUuids[1] = uuidC;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_CAPTURE_CURRENT;
    req.callerPid = (gc_u32)getpid();
    req.targetGpu = ctl.gpu.selectedGpu;
    req.captureDomains = 1;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (fixture.captureCalls != 1 || fixture.lastCaptureHadOwnedFan) return 15804;

    // 15805: stale Reset queued before writeIdentityResolved was revoked is
    // refused by mutation_preconditions_match (STALE_STATE, no hardware write).
    setup(nullptr);
    const ServiceStateEnvelope beforeRevoke = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 82, beforeRevoke);
    ctl.gpu.writeIdentityResolved = false;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.mutated) return 15805;

    // 15806: explicit Apply on a swapped card B does not inherit card A's
    // in-memory activeDesired (e.g., memOffsetMHz).
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.hasMemOffset = 1;
    ctl.activeDesired.memOffsetMHz = 177;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = uuidB;
    ctl.gpu.adapterUuids[1] = uuidC;
    send(SERVICE_CMD_APPLY, 83);
    if (resp.status != SERVICE_STATUS_OK || fixture.disk.desired.hasMemOffset ||
        std::strcmp(fixture.disk.targetUuid.text, uuidB.text)) return 15806;

    // 15807: Reset on card B releases missing card A's journal (1st remove) and
    // retires A's in-memory intent immediately: when B's commit remove fails (2nd
    // remove) and rolls back cleanly (3rd remove deletes PREPARED), neither disk
    // nor memory keeps A, and reconnecting A + RESUME_RESTORE does not resurrect A.
    setup(&boundA);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = uuidB;
    ctl.gpu.adapterUuids[1] = uuidC;
    fixture.removeFailOnCall = 2;
    send(SERVICE_CMD_RESET, 85);
    if (resp.status == SERVICE_STATUS_OK || fixture.diskPresent || ctl.hasActiveDesired ||
        fixture.removeCalls != 3) return 15807;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    fixture.applyCalls = 0;
    fixture.removeFailOnCall = 0;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_RESUME_RESTORE;
    req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.applyCalls != 0 ||
        fixture.diskPresent || ctl.hasActiveDesired) return 15807;

    // 15808: rollback with a moved owner whose disk preimage carries its old
    // PCI location (matching UUID) still restores the preimage's operationId.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    send(SERVICE_CMD_APPLY, 30);
    if (resp.status != SERVICE_STATUS_OK || fixture.disk.operationId != 30) return 15808;
    fixture.disk.targetGpu.pciBus = 7;
    fixture.disk.checksum = linux_daemon_record_checksum(&fixture.disk);
    fixture.activeStoreFailures = 1;
    send(SERVICE_CMD_APPLY, 31);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE || fixture.disk.operationId != 30)
        return 15808;

    // 15817: rediscovery during select_request_gpu() swapping GPU A for GPU B
    // OR losing A's known UUID bumps gpuGeneration and refuses Apply/Reset
    // (and select_mutation_gpu() directly refuses zero-precondition calls too).
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = uuidC;
    const ServiceStateEnvelope genBeforeSwap = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 86, genBeforeSwap);
    fixture.selectReplacesUuid = true; fixture.selectReplacementUuid = uuidB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls ||
        fixture.mutated || ctl.gpuGeneration == genBeforeSwap.gpuGeneration) return 15817;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = uuidC;
    const ServiceStateEnvelope genBeforeResetSwap = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_RESET, 87, genBeforeResetSwap);
    fixture.selectReplacesUuid = true; fixture.selectReplacementUuid = uuidB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.mutated ||
        ctl.gpuGeneration == genBeforeResetSwap.gpuGeneration) return 15817;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = uuidC;
    const ServiceStateEnvelope genBeforeLoss = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 92, genBeforeLoss);
    fixture.selectLosesUuid = true;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls ||
        fixture.mutated || ctl.gpuGeneration == genBeforeLoss.gpuGeneration) return 15817;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 93, ServiceStateEnvelope{});
    fixture.selectLosesUuid = true;
    resp = ServiceResponse{};
    if (select_mutation_gpu(ctl, &req, &resp) || resp.status != SERVICE_STATUS_STALE_STATE) return 15817;

    // 15818: lone GPU manual-fan Apply retains journal UUID A (or pending fan
    // marker's own UUID A when journal/live have none) in fan marker; shutdown
    // handback refuses to touch replacement GPU B when A is known.
    setup(&boundA);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = LinuxGpuUuid{};
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 88, fixture_observe(ctl));
    req.desired.hasFan = 1; req.desired.fanAuto = 0;
    req.desired.fanMode = FAN_MODE_FIXED; req.desired.fanPercent = 65;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.fanOwnershipMarkerCommitted ||
        std::strcmp(ctl.fanOwnershipRecord.targetUuid.text, boundA.targetUuid.text)) return 15818;
    ctl.fanOwnershipRecord.targetUuid = LinuxGpuUuid{};
    ctl.gpu.adapterUuids[0] = uuidB;
    fixture.fanAutoCalls = 0;
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls || !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent) return 15818;
    daemon_fan_report_unproven(ctl);
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls || !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent) return 15818;

    // 15819: clean rollback from uncertainty on a partially UUID-readable
    // multi-GPU host keeps REQUIRED + empty UUID so the next Reset is admitted.
    setup(nullptr);
    ctl.stateUncertain = true;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.failStateRemove = true;
    send(SERVICE_CMD_RESET, 89);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED ||
        linux_gpu_uuid_valid(&fixture.disk.targetUuid)) return 15819;
    fixture.failStateRemove = false;
    send(SERVICE_CMD_RESET, 90);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent || ctl.stateUncertain) return 15819;

    // 15820: clean rollback from uncertainty on replacement GPU B after A's
    // ACTIVE withdrawal must not inherit A's 177 MHz memOffset into B's UNCERTAIN record.
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.hasMemOffset = 1; ctl.activeDesired.memOffsetMHz = 177;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.stateUncertain = true;
    ctl.gpu.adapterUuids[0] = uuidB;
    ctl.gpu.adapterUuids[1] = uuidC;
    fixture.failActiveStore = true;
    send(SERVICE_CMD_APPLY, 91);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.desired.hasMemOffset || fixture.disk.desired.memOffsetMHz != 0 ||
        std::strcmp(fixture.disk.targetUuid.text, uuidB.text)) return 15820;

    // 15823: intervening telemetry UUID loss, NVML session reinit, and scoped
    // Apply ownership-refresh UUID loss all advance gpuGeneration and refuse
    // a stale Apply before any hardware write.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const ServiceStateEnvelope envTele = fixture_observe(ctl);
    fixture.refreshCalls = 0; fixture.refreshLoseUuidOnCall = 1;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_TELEMETRY; req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (ctl.gpuGeneration == envTele.gpuGeneration) return 15823;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 97, envTele);
    ctl.gpu.adapterUuids[0] = uuidB;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls || fixture.mutated) return 15823;
    // NVML session reinit between observe and Apply advances gpuGeneration.
    setup(nullptr);
    LinuxDriverContext fakeDriver = {};
    fakeDriver.nvmlSessions = 1;
    ctl.gpu.driver = &fakeDriver;
    ctl.gpu.uuidSession = 1;
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const ServiceStateEnvelope envSession = fixture_observe(ctl);
    fakeDriver.nvmlSessions = 2;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_TELEMETRY; req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (ctl.gpuGeneration == envSession.gpuGeneration) return 15823;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 98, envSession);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    ctl.gpu.driver = nullptr;
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls || fixture.mutated) return 15823;
    // Scoped Apply: refresh inside daemon_resolve_scoped_ownership losing A's
    // UUID bumps gpuGeneration and aborts before pinning or writing hardware.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const ServiceStateEnvelope envScoped = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 99, envScoped);
    req.desired = DesiredSettings{};
    req.desired.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    req.desired.hasPowerLimit = 1;
    req.desired.powerLimitPct = 95;
    fixture.refreshCalls = 0; fixture.refreshLoseUuidOnCall = 2;  // 1st: precondition, 2nd: scoped ownership
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls || fixture.mutated ||
        ctl.gpuGeneration == envScoped.gpuGeneration) return 15823;

    // 15824: marker-only UUID A propagates into transaction pin, ACTIVE journal,
    // ctl.activeTargetUuid, and fan/snapshot identity checks (refusing B everywhere).
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = LinuxGpuUuid{};
    ctl.fanOwnershipMarkerCommitted = ctl.fanOwnershipHandbackPending = fixture.fanMarkerPresent = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "fixture-boot",
        &ctl.gpu.adapters[0], GPU_LOCATION_ROLE_ADVISORY, &boundA.targetUuid);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 100, fixture_observe(ctl));
    req.desired.hasFan = 1; req.desired.fanAuto = 0;
    req.desired.fanMode = FAN_MODE_FIXED; req.desired.fanPercent = 65;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || !ctl.fanOwnershipMarkerCommitted ||
        ctl.fanOwnershipHandbackPending ||
        std::strcmp(ctl.fanOwnershipRecord.targetUuid.text, boundA.targetUuid.text) ||
        std::strcmp(fixture.lastApplyPinnedUuid.text, boundA.targetUuid.text) ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text) ||
        std::strcmp(ctl.activeTargetUuid.text, boundA.targetUuid.text)) return 15824;
    // Even if activeTargetUuid were cleared, marker UUID A still blocks B from
    // daemon_active_intent_on_served(), snapshot ACTIVE, and shutdown handback.
    ctl.activeTargetUuid = LinuxGpuUuid{};
    ctl.gpu.adapterUuids[0] = uuidB;
    if (daemon_active_intent_on_served(ctl)) return 15824;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT; req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.state.activeDesiredValid ||
        (resp.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_ACTIVE)) return 15824;
    fixture.fanAutoCalls = 0;
    daemon_release_fan_to_driver(ctl);
    if (fixture.fanAutoCalls || !ctl.fanOwnershipMarkerCommitted || !fixture.fanMarkerPresent) return 15824;

    // 15825: Reset clean rollback from uncertainty with matching previous owner A
    // stays retryable for A on partial multi-GPU inventory, while refusing
    // replacement B on both partial multi-GPU AND lone-GPU (even after restart).
    const auto setupUncertainA = [&](unsigned int count, const LinuxGpuUuid& u0) {
        setup(nullptr);
        ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = count;
        holdIntent(ctl.gpu.adapters[0]);
        ctl.activeTargetRole = GPU_LOCATION_ROLE_ADVISORY;
        ctl.activeTargetUuid = boundA.targetUuid;
        ctl.stateUncertain = true;
        ctl.gpu.adapterUuids[0] = u0;
        if (count > 1) ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
        fixture.failStateRemove = true;
        send(SERVICE_CMD_RESET, 101);
        fixture.failStateRemove = false;
    };
    // Row 1: multi-GPU partial reads -> retry on A succeeds (and pins A during Reset #1).
    setupUncertainA(2, boundA.targetUuid);
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.disk.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED ||
        linux_gpu_uuid_valid(&fixture.disk.targetUuid) ||
        std::strcmp(fixture.lastResetPinnedUuid.text, boundA.targetUuid.text)) return 15825;
    send(SERVICE_CMD_RESET, 102);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent || ctl.stateUncertain) return 15825;
    // Row 2: multi-GPU partial reads -> replacement B is REFUSED, keeping A's UNCERTAIN.
    setupUncertainA(2, boundA.targetUuid);
    ctl.gpu.adapterUuids[0] = uuidB;
    fixture.mutated = nullptr;
    send(SERVICE_CMD_RESET, 103);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN) return 15825;
    // Row 3: lone GPU with transient UUID loss -> disk UNCERTAIN retains A,
    // so replacement B is REFUSED both in-process and after simulated restart.
    setupUncertainA(1, LinuxGpuUuid{});
    if (resp.status == SERVICE_STATUS_OK || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text)) return 15825;
    ctl.gpu.adapterUuids[0] = uuidB;
    fixture.mutated = nullptr;
    send(SERVICE_CMD_RESET, 104);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN) return 15825;
    ctl.hasActiveDesired = false; ctl.activeTargetUuid = LinuxGpuUuid{};
    fixture.mutated = nullptr;
    send(SERVICE_CMD_RESET, 105);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !fixture.diskPresent ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN) return 15825;

    // 15826: backend-internal refresh inside Apply losing A's UUID on an
    // early-failing request still advances ctl.gpuGeneration before returning,
    // so a second queued Apply for A is refused with STALE_STATE once B appears.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const ServiceStateEnvelope envQueued = fixture_observe(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 106, envQueued);
    fixture.failApply = true;
    fixture.applyLosesUuidKeepResolved = true;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status == SERVICE_STATUS_OK || ctl.gpuGeneration == envQueued.gpuGeneration) return 15826;
    fixture.failApply = false;
    fixture.applyLosesUuidKeepResolved = false;
    fixture.applyCalls = 0; fixture.mutated = nullptr;
    ctl.gpu.adapterUuids[0] = uuidB;
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 107, envQueued);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_STALE_STATE || fixture.applyCalls || fixture.mutated) return 15826;

    // 15827: a moved ADVISORY fan marker (previous bus 1, UUID A) authorizing a
    // lone same-model card now at bus 5 with temporarily unreadable live UUID
    // supplies UUID A to both explicit Apply and auto-restore transactions.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    GpuAdapterInfo prevBus = ctl.gpu.adapters[0];
    prevBus.pciBus = 1;
    ctl.gpu.adapters[0].pciBus = 5;
    ctl.gpu.selectedGpu = ctl.gpu.adapters[0];
    ctl.gpu.adapterUuids[0] = LinuxGpuUuid{};
    ctl.fanOwnershipMarkerCommitted = ctl.fanOwnershipHandbackPending = fixture.fanMarkerPresent = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "fixture-boot",
        &prevBus, GPU_LOCATION_ROLE_ADVISORY, &boundA.targetUuid);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, 108, fixture_observe(ctl));
    req.desired.hasFan = 1; req.desired.fanAuto = 0;
    req.desired.fanMode = FAN_MODE_FIXED; req.desired.fanPercent = 65;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK ||
        std::strcmp(fixture.lastApplyPinnedUuid.text, boundA.targetUuid.text) ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text) ||
        std::strcmp(ctl.activeTargetUuid.text, boundA.targetUuid.text) ||
        std::strcmp(ctl.fanOwnershipRecord.targetUuid.text, boundA.targetUuid.text)) return 15827;
    // Same moved ADVISORY marker supplies UUID A to daemon_automatic_restore_write().
    ctl.activeTargetUuid = LinuxGpuUuid{};
    fixture.disk.targetUuid = LinuxGpuUuid{};
    fixture.disk.checksum = linux_daemon_record_checksum(&fixture.disk);
    ctl.fanOwnershipRecord.targetGpu = prevBus;
    ctl.fanOwnershipRecord.targetLocationRole = GPU_LOCATION_ROLE_ADVISORY;
    ctl.fanOwnershipRecord.targetUuid = boundA.targetUuid;
    fixture.lastApplyPinnedUuid = LinuxGpuUuid{};
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC; req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_RESUME_RESTORE; req.callerPid = (gc_u32)getpid();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK ||
        std::strcmp(fixture.lastApplyPinnedUuid.text, boundA.targetUuid.text) ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text) ||
        std::strcmp(ctl.activeTargetUuid.text, boundA.targetUuid.text)) return 15827;
    return 0;
}
