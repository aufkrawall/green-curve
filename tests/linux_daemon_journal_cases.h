// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: per-GPU journal,
// fan-handback and auto-restore request-level cases
// (15930-15939, 15942-15946, 15948, 15950-15954, 15959, 15974, 15977-15999).
#pragma once

static LinuxDaemonStateRecord fixture_journal(const GpuAdapterInfo& target, gc_u32 state) {
    DesiredSettings desired = {};
    desired.hasGpuOffset = 1;
    desired.gpuOffsetMHz = 35;
    LinuxDaemonStateRecord record = {};
    linux_daemon_record_initialize(&record, (LinuxDaemonRecordState)state, &target, &desired,
        0, SERVICE_OPERATION_NONE, GPU_LOCATION_ROLE_UNRECORDED, nullptr, 0);
    return record;
}

static int run_linux_daemon_journal_cases(LinuxGpuController& ctl, ServiceRequest& req,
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
    // Another present card's journal: neither Apply nor Reset writes anything.
    setup(nullptr);
    const LinuxDaemonStateRecord otherCard = fixture_journal(ctl.gpu.adapters[1], LINUX_DAEMON_RECORD_ACTIVE);
    for (gc_u32 command : {SERVICE_CMD_APPLY, SERVICE_CMD_RESET}) {
        setup(&otherCard);
        send(command, 40 + command);
        if (resp.status == SERVICE_STATUS_OK || fixture.mutated || fixture.stateStores ||
            !std::strstr(resp.message, "select it and Reset it")) {
            std::fprintf(stderr, "daemon journal other card command=%u: %s\n",
                         (unsigned int)command, resp.message);
            return 15930;
        }
        if (memcmp(&fixture.disk, &otherCard, sizeof(otherCard))) return 15931;
    }
    // A card that is not present: Apply refuses; an explicit Reset of the
    // served card releases its journal.
    GpuAdapterInfo absent = ctl.gpu.adapters[0];
    absent.pciBus = 9;
    absent.deviceId = 0x268410deu;
    const LinuxDaemonStateRecord gone = fixture_journal(absent, LINUX_DAEMON_RECORD_ACTIVE);
    setup(&gone);
    send(SERVICE_CMD_APPLY, 50);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated ||
        !std::strstr(resp.message, "Reset this GPU to release it")) return 15932;
    setup(&gone);
    send(SERVICE_CMD_RESET, 51);
    if (resp.status != SERVICE_STATUS_OK || !fixture.mutated || fixture.diskPresent ||
        fixture.stateStores != 1 || fixture.lastStored.targetGpu.pciBus != ctl.gpu.selectedGpu.pciBus) {
        std::fprintf(stderr, "daemon journal release: status=%u %s\n",
                     (unsigned int)resp.status, resp.message);
        return 15933;
    }
    setup(&gone);
    fixture.failStateRemove = true;
    send(SERVICE_CMD_RESET, 52);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !fixture.diskPresent ||
        memcmp(&fixture.disk, &gone, sizeof(gone))) return 15934;
    // 15959: release whose unlink happened but could neither sync nor undo.
    setup(&gone);
    fixture.removeUnlinksThenFails = true;
    fixture.failAllStores = true;
    send(SERVICE_CMD_RESET, 57);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || fixture.diskPresent ||
        !ctl.journalHoldActive || !std::strstr(resp.message, "may already be gone")) return 15959;
    fixture.removeUnlinksThenFails = false;
    send(SERVICE_CMD_APPLY, 58);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated ||
        !std::strstr(resp.message, "could not be made durable")) return 15959;
    fixture.failAllStores = false;
    send(SERVICE_CMD_APPLY, 59);
    if (fixture.mutated || ctl.journalHoldActive || !fixture.diskPresent ||
        memcmp(&fixture.disk, &gone, sizeof(gone)) ||
        !std::strstr(resp.message, "Reset this GPU to release it")) return 15959;
    // 15937 / 15952: unfinished recovery of an absent card is never released.
    const LinuxDaemonStateRecord goneUncertain = fixture_journal(absent, LINUX_DAEMON_RECORD_UNCERTAIN);
    setup(&goneUncertain);
    send(SERVICE_CMD_RESET, 54);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || fixture.stateStores ||
        !std::strstr(resp.message, "reconnect it and Reset it")) return 15937;
    setup(&goneUncertain);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    send(SERVICE_CMD_RESET, 56);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || fixture.stateStores) return 15952;
    // 15938: transient UUID read failure preserves learned UUID on single GPU.
    LinuxDaemonStateRecord bound = fixture_journal(ctl.gpu.adapters[0], LINUX_DAEMON_RECORD_ACTIVE);
    bound.targetUuid = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    bound.checksum = linux_daemon_record_checksum(&bound);
    setup(&bound);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    send(SERVICE_CMD_APPLY, 55);
    if (resp.status != SERVICE_STATUS_OK ||
        std::strcmp(fixture.lastStored.targetUuid.text, bound.targetUuid.text)) return 15938;
    const LinuxDaemonStateRecord own = fixture_journal(ctl.gpu.adapters[0], LINUX_DAEMON_RECORD_ACTIVE);
    const auto resume = [&]() {
        req = ServiceRequest{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_RESUME_RESTORE;
        req.callerPid = (gc_u32)getpid();
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
    };
    const auto holdIntent = [&](const GpuAdapterInfo& target) {
        ctl.hasActiveDesired = true;
        ctl.activeTarget = target;
        ctl.activeDesired = DesiredSettings{};
        ctl.activeDesired.hasGpuOffset = 1;
        ctl.activeDesired.gpuOffsetMHz = 35;
    };
    // 15939: resume refused when another present card owns the journal.
    setup(&otherCard);
    holdIntent(ctl.gpu.adapters[0]);
    resume();
    if (fixture.mutated || fixture.stateStores ||
        !std::strstr(resp.message, "automatic restore refused")) return 15939;
    // 15950: failed unattended write journals the resolved card.
    setup(&own);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    GpuAdapterInfo oldLocation = ctl.gpu.adapters[0];
    oldLocation.pciBus = 7;
    holdIntent(oldLocation);
    ctl.activeTargetRole = GPU_LOCATION_ROLE_ADVISORY;
    fixture.failApply = true;
    resume();
    if (!fixture.mutated || fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        fixture.lastStored.targetGpu.pciBus != ctl.gpu.selectedGpu.pciBus) return 15950;
    // 15954: incomplete discovery blocks model-following on resume.
    setup(nullptr);
    ctl.gpu.adapterCount = 1;
    ctl.gpu.adapterReportedCount = 2;
    GpuAdapterInfo elsewhere = ctl.gpu.adapters[0];
    elsewhere.pciBus = 5;
    holdIntent(elsewhere);
    ctl.activeTargetRole = GPU_LOCATION_ROLE_ADVISORY;
    resume();
    if (fixture.mutated || !std::strstr(resp.message, "proven on the bound card (unproven)")) return 15954;
    // 15942-15943: multi-GPU UUID proof vs single-GPU location fallback.
    LinuxDaemonStateRecord boundA = fixture_journal(ctl.gpu.adapters[0], LINUX_DAEMON_RECORD_ACTIVE);
    boundA.targetUuid = linux_gpu_uuid_parse("GPU-aaaaaaaa-1111-2222-3333-444444444444");
    boundA.checksum = linux_daemon_record_checksum(&boundA);
    setup(&boundA);
    send(SERVICE_CMD_APPLY, 60);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated ||
        !std::strstr(resp.message, "cannot be identified")) return 15942;
    setup(&boundA);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    send(SERVICE_CMD_APPLY, 61);
    if (resp.status != SERVICE_STATUS_OK || !fixture.mutated) return 15942;
    setup(&boundA);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    send(SERVICE_CMD_APPLY, 62);
    if (resp.status != SERVICE_STATUS_OK || !fixture.mutated) return 15943;
    // 15946 / 15948: stale NVML session UUIDs dropped before Apply, boot, policy.
    static LinuxDriverContext sessionDriver;
    sessionDriver = LinuxDriverContext{};
    setup(&boundA);
    ctl.gpu.driver = &sessionDriver;
    sessionDriver.nvmlSessions = 2;
    ctl.gpu.uuidSession = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    send(SERVICE_CMD_APPLY, 63);
    ctl.gpu.driver = nullptr;
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || linux_gpu_uuid_valid(&ctl.gpu.adapterUuids[0]))
        return 15946;
    setup(&boundA);
    ctl.gpu.driver = &sessionDriver;
    ctl.gpu.uuidSession = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const LinuxAutoRestoreOutcome staleBoot = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST, &boundA.targetGpu, &boundA.desired,
        (GpuLocationRole)boundA.targetLocationRole, &boundA.targetUuid, &boundA);
    ctl.gpu.driver = nullptr;
    if (staleBoot.success || fixture.mutated) return 15946;
    setup(nullptr);
    ctl.gpu.driver = &sessionDriver;
    ctl.gpu.uuidSession = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_SET_STARTUP_POLICY;
    req.callerPid = (gc_u32)getpid();
    req.startupMode = SERVICE_STARTUP_POLICY_PROFILE;
    req.profileSlot = 1;
    req.targetGpu = ctl.gpu.adapters[0];
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    ctl.gpu.driver = nullptr;
    if (resp.status != SERVICE_STATUS_OK || fixture.startupStores != 1 ||
        linux_gpu_uuid_valid(&ctl.startupPolicy.targetUuid)) return 15948;
    // 15944: startup policy binding proof.
    bool topologyBound = false;
    const auto refreshBound = [&](const LinuxGpuUuid& current) {
        ctl.gpu.adapterUuids[0] = current;
        ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
        req = ServiceRequest{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_REFRESH_STARTUP_PROFILE;
        req.callerPid = (gc_u32)getpid();
        req.profileSlot = 1;
        req.targetGpu = ctl.gpu.adapters[0];
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        topologyBound = daemon_selected_startup_topology(ctl);
        return resp.status;
    };
    setup(nullptr);
    ctl.startupPolicy.mode = SERVICE_STARTUP_POLICY_PROFILE;
    ctl.startupPolicy.profileSlot = 1;
    ctl.startupPolicy.targetGpu = ctl.gpu.adapters[0];
    ctl.startupPolicy.targetLocationRole = GPU_LOCATION_ROLE_UNRECORDED;
    ctl.startupPolicy.targetUuid = boundA.targetUuid;
    if (refreshBound(LinuxGpuUuid{}) != SERVICE_STATUS_STALE_STATE || fixture.startupStores || topologyBound ||
        refreshBound(boundA.targetUuid) != SERVICE_STATUS_OK || fixture.startupStores != 1 || !topologyBound)
        return 15944;
    // 15974: in-memory intent follows UUID proof (fan worker, snapshot, summary).
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.hasFan = 1;
    ctl.activeDesired.fanMode = FAN_MODE_FIXED;
    ctl.activeDesired.fanPercent = 60;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    ServiceSnapshot ownedSnapshot{};
    populate_snapshot(ctl, &ownedSnapshot, nullptr);
    const bool ownedBefore = daemon_active_intent_on_served(ctl) && ownedSnapshot.fanFixedRuntimeActive;
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    ServiceSnapshot otherSnapshot{};
    populate_snapshot(ctl, &otherSnapshot, nullptr);
    ServiceResponse otherSummary{};
    populate_snapshot(ctl, &otherSummary.snapshot, nullptr);
    daemon_publish_adapter_summaries(ctl, &otherSummary);
    if (!ownedBefore || daemon_active_intent_on_served(ctl) || otherSnapshot.fanFixedRuntimeActive ||
        otherSnapshot.activeFanFixedPercent ||
        (otherSummary.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_ACTIVE)) return 15974;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    ServiceResponse ownedSummary{};
    populate_snapshot(ctl, &ownedSummary.snapshot, nullptr);
    daemon_publish_adapter_summaries(ctl, &ownedSummary);
    if (!daemon_active_intent_on_served(ctl) || !ownedSummary.snapshot.fanFixedRuntimeActive ||
        !(ownedSummary.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_ACTIVE)) return 15974;
    ctl.gpu.adapterUuids[1] = boundA.targetUuid;
    ServiceSnapshot duplicateSnapshot{};
    populate_snapshot(ctl, &duplicateSnapshot, nullptr);
    if (daemon_active_intent_on_served(ctl) || duplicateSnapshot.fanFixedRuntimeActive) return 15974;
    // 15978: post-write identity loss refuses commit and pins UUID in UNCERTAIN.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    fixture.loseUuidAfterWrite = true;
    send(SERVICE_CMD_APPLY, 64);
    fixture.loseUuidAfterWrite = false;
    if (resp.status == SERVICE_STATUS_OK || fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        !ctl.stateUncertain || std::strcmp(fixture.lastStored.targetUuid.text, boundA.targetUuid.text))
        return 15978;
    // 15979: intent follows its UUID across PCI renumbering.
    const auto selectGpu = [&](const GpuAdapterInfo& target) {
        ServiceRequest select = {};
        select.targetGpu = target;
        char selectErr[256] = {};
        return select_request_gpu(ctl, &select, selectErr, sizeof(selectErr));
    };
    const auto movedIntent = [&](const LinuxGpuUuid& atNewLocation, const LinuxGpuUuid& sibling) {
        setup(nullptr);
        holdIntent(ctl.gpu.adapters[0]);
        ctl.activeDesired.hasFan = 1;
        ctl.activeDesired.fanMode = FAN_MODE_FIXED;
        ctl.activeDesired.fanPercent = 60;
        ctl.activeTarget.pciBus = 7;
        ctl.activeTargetUuid = boundA.targetUuid;
        ctl.gpu.adapterUuids[0] = atNewLocation;
        ctl.gpu.adapterUuids[1] = sibling;
        ctl.gpu.selectedAdapterIndex = 1;
        ctl.gpu.selectedGpu = ctl.gpu.adapters[1];
    };
    movedIntent(boundA.targetUuid, LinuxGpuUuid{});
    if (!selectGpu(ctl.gpu.adapters[0]) ||
        !linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu) ||
        !daemon_active_intent_on_served(ctl) || ctl.stateUncertain) return 15979;
    movedIntent(linux_gpu_uuid_parse("GPU-dddddddd-1111-2222-3333-444444444444"), LinuxGpuUuid{});
    if (selectGpu(ctl.gpu.adapters[0])) return 15979;
    movedIntent(boundA.targetUuid, LinuxGpuUuid{});
    ctl.activeTargetUuid = LinuxGpuUuid{};
    if (selectGpu(ctl.gpu.adapters[0])) return 15979;
    movedIntent(boundA.targetUuid, boundA.targetUuid);
    if (selectGpu(ctl.gpu.adapters[0])) return 15979;
    movedIntent(boundA.targetUuid, LinuxGpuUuid{});
    fixture.selectLosesUuid = true;
    const bool lostSelected = selectGpu(ctl.gpu.adapters[0]);
    fixture.selectLosesUuid = false;
    if (!lostSelected || linux_gpu_identity_matches(&ctl.activeTarget, &ctl.gpu.selectedGpu) ||
        !ctl.stateUncertain || ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES) return 15979;
    // 15980 / 15982: Reset and auto-restore failed rollback / lost identity.
    setup(&boundA);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    fixture.failStateRemove = true;
    fixture.failRestoreSnapshot = true;
    send(SERVICE_CMD_RESET, 65);
    fixture.failStateRemove = fixture.failRestoreSnapshot = false;
    if (fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN || !ctl.stateUncertain ||
        fixture.stateStores != 2 ||
        std::strcmp(fixture.lastStored.targetUuid.text, boundA.targetUuid.text)) return 15980;
    setup(&boundA);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    fixture.loseUuidAfterWrite = true;
    send(SERVICE_CMD_RESET, 66);
    fixture.loseUuidAfterWrite = false;
    if (resp.status == SERVICE_STATUS_OK || fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        !ctl.stateUncertain) return 15982;
    setup(&boundA);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    fixture.loseUuidAfterWrite = true;
    const LinuxAutoRestoreOutcome lostRestore = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST, &boundA.targetGpu, &boundA.desired,
        (GpuLocationRole)boundA.targetLocationRole, &boundA.targetUuid, &boundA);
    fixture.loseUuidAfterWrite = false;
    if (lostRestore.success || fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN || !ctl.stateUncertain)
        return 15982;
    // 15984: first UUID-bound Apply requires every GPU's UUID readable.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    send(SERVICE_CMD_APPLY, 67);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !std::strstr(resp.message, "save its settings"))
        return 15984;
    const LinuxDaemonStateRecord uuidLess = fixture_journal(ctl.gpu.adapters[0], LINUX_DAEMON_RECORD_ACTIVE);
    setup(&uuidLess);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    send(SERVICE_CMD_APPLY, 69);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated) return 15984;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    send(SERVICE_CMD_APPLY, 68);
    if (resp.status != SERVICE_STATUS_OK || !fixture.mutated) return 15984;
    // 15977 / 15983 / 15986 / 15987: explicit vs revoked UUID binding on store.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    char explicitErr[128] = {};
    if (!store_daemon_record(ctl, LINUX_DAEMON_RECORD_UNCERTAIN, &ctl.gpu.selectedGpu, &boundA.desired,
            explicitErr, sizeof(explicitErr), 0, SERVICE_OPERATION_NONE, GPU_LOCATION_ROLE_REQUIRED,
            &boundA.targetUuid) ||
        std::strcmp(fixture.lastStored.targetUuid.text, boundA.targetUuid.text)) return 15977;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    ctl.gpu.writeIdentityResolved = false;
    if (!store_daemon_record(ctl, LINUX_DAEMON_RECORD_UNCERTAIN, &ctl.gpu.selectedGpu, &boundA.desired,
            explicitErr, sizeof(explicitErr)) ||
        linux_gpu_uuid_valid(&fixture.lastStored.targetUuid)) return 15983;
    setup(nullptr);
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    const DesiredSettings noPrevious = {};
    restore_committed_record(ctl, true, true, false, &ctl.gpu.selectedGpu, &noPrevious, nullptr, nullptr);
    if (fixture.lastStored.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        linux_gpu_uuid_valid(&fixture.lastStored.targetUuid)) return 15987;
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    const LinuxGpuUuid pinnedNone = {};
    if (!store_daemon_record(ctl, LINUX_DAEMON_RECORD_ACTIVE, &ctl.gpu.selectedGpu, &boundA.desired,
            explicitErr, sizeof(explicitErr), 0, SERVICE_OPERATION_NONE, GPU_LOCATION_ROLE_REQUIRED, &pinnedNone) ||
        linux_gpu_uuid_valid(&fixture.lastStored.targetUuid)) return 15986;
    // 15945: named graphics coverage only joins after target & journal proof.
    LinuxDaemonStateRecord covered = boundA;
    covered.desired.authoring.graphicsPrecise = 1;
    covered.desired.authoring.graphicsSurface = DESIRED_GRAPHICS_P0;
    covered.graphicsControlSurfaces = GRAPHICS_SCALAR_RECOVERY_P0;
    covered.checksum = linux_daemon_record_checksum(&covered);
    setup(&covered);
    const LinuxAutoRestoreOutcome coveredOutcome = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_RESTORE_LAST, &covered.targetGpu, &covered.desired,
        (GpuLocationRole)covered.targetLocationRole, &covered.targetUuid, &covered);
    if (coveredOutcome.success || fixture.mutated || ctl.gpu.graphicsRecovery.covered) return 15945;
    // 15953: unreadable journal removed on load latches uncertainty across resumes.
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    fixture.journalUnreadable = true;
    resume();
    if (fixture.mutated || !ctl.stateUncertain || fixture.journalUnreadable) return 15953;
    resume();
    if (fixture.mutated) return 15953;
    // 15935 / 15988 / 15989: preimage restore, failed rollback settlement, boot-end ordering.
    setup(&own);
    fixture.activeStoreFailures = 1;
    send(SERVICE_CMD_APPLY, 53);
    if (!fixture.mutated || fixture.restoreCalls != 1 || !fixture.diskPresent ||
        memcmp(&fixture.lastStored, &own, sizeof(own))) return 15935;
    setup(&boundA);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    fixture.failActiveStore = true;
    fixture.failRestoreSnapshot = true;
    send(SERVICE_CMD_APPLY, 70);
    if (resp.status == SERVICE_STATUS_OK || !ctl.stateUncertain ||
        fixture.activePublishedAfterFailedRollback ||
        fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text)) return 15988;
    setup(&otherCard);
    send(SERVICE_CMD_APPLY, 71);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || fixture.bootEndStores != 0)
        return 15989;

    // 15990: Reset refused by fan-ownership for a missing card must NOT have
    // already deleted that card's active.bin.
    setup(&gone);
    ctl.fanOwnershipMarkerCommitted = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "fixture-boot", &absent);
    send(SERVICE_CMD_RESET, 72);
    if (resp.status == SERVICE_STATUS_OK || fixture.mutated || !fixture.diskPresent ||
        memcmp(&fixture.disk, &gone, sizeof(gone))) return 15990;

    // 15991: daemon_stamp_state_envelope expires stale NVML-session UUIDs even
    // when !ctl.hasActiveDesired (no replaced-session UUIDs on the wire).
    setup(nullptr);
    ctl.gpu.driver = &sessionDriver;
    sessionDriver.nvmlSessions = 3;
    ctl.gpu.uuidSession = 1;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    resp = ServiceResponse{};
    daemon_stamp_state_envelope(ctl, &resp);
    ctl.gpu.driver = nullptr;
    if ((resp.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_UUID) ||
        (resp.snapshot.adapterSummaries[1].flags & SERVICE_ADAPTER_UUID)) return 15991;

    // 15992: revoked write identity and swapped-UUID handle never publish
    // ACTIVE without RUNTIME, nor misattribute activeDesired/snapshot/controlState.
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.gpuOffsetMHz = 75;
    ctl.activeDesired.hasFan = 1;
    ctl.activeDesired.fanMode = FAN_MODE_FIXED;
    ctl.activeDesired.fanPercent = 60;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    ctl.gpu.writeIdentityResolved = false;
    resp = ServiceResponse{};
    daemon_stamp_state_envelope(ctl, &resp);
    if ((resp.snapshot.adapterSummaries[0].flags & (SERVICE_ADAPTER_RUNTIME | SERVICE_ADAPTER_ACTIVE)) ||
        resp.state.activeDesiredValid || resp.desired.hasGpuOffset ||
        resp.snapshot.appliedGpuOffsetMHz || resp.controlState.gpuOffsetMHz) return 15992;
    ctl.gpu.writeIdentityResolved = true;
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    resp = ServiceResponse{};
    daemon_stamp_state_envelope(ctl, &resp);
    if ((resp.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_ACTIVE) ||
        resp.state.activeDesiredValid || resp.desired.hasGpuOffset ||
        resp.snapshot.appliedGpuOffsetMHz || resp.controlState.hasGpuOffset) return 15992;

    // 15993: SERVICE_ADAPTER_FAN_HANDBACK uses the same proof rule as actual
    // marker handback (unproven multi-GPU UUID marker is never stamped).
    setup(nullptr);
    ctl.fanOwnershipMarkerCommitted = true;
    ctl.fanOwnershipHandbackPending = true;
    linux_fan_ownership_marker_initialize(&ctl.fanOwnershipRecord, "fixture-boot",
        &ctl.gpu.adapters[0], GPU_LOCATION_ROLE_REQUIRED, &boundA.targetUuid);
    resp = ServiceResponse{};
    daemon_stamp_state_envelope(ctl, &resp);
    if (resp.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_FAN_HANDBACK) return 15993;
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    resp = ServiceResponse{};
    daemon_stamp_state_envelope(ctl, &resp);
    if (!(resp.snapshot.adapterSummaries[0].flags & SERVICE_ADAPTER_FAN_HANDBACK)) return 15993;

    // 15994: Reset on a card that replaced another GPU at the same PCI address
    // does not pass the old card's activeDesired as `previous` to backend reset.
    setup(nullptr);
    holdIntent(ctl.gpu.adapters[0]);
    ctl.activeDesired.hasMemOffset = 1;
    ctl.activeDesired.memOffsetMHz = 500;
    ctl.activeTargetUuid = boundA.targetUuid;
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    send(SERVICE_CMD_RESET, 73);
    if (resp.status != SERVICE_STATUS_OK || fixture.lastResetHadPrevious) return 15994;

    // 15995: incomplete discovery (reportedCount > adapterCount) records
    // GPU_LOCATION_ROLE_REQUIRED, never ADVISORY.
    setup(nullptr);
    ctl.gpu.adapterCount = 1;
    ctl.gpu.adapterReportedCount = 2;
    send(SERVICE_CMD_APPLY, 74);
    if (resp.status != SERVICE_STATUS_OK ||
        fixture.lastStored.targetLocationRole != GPU_LOCATION_ROLE_REQUIRED) return 15995;

    // 15996: auto-restore refuses contradictory stored UUIDs even on a lone
    // GPU with unreadable live UUID, and retains the compatible journal UUID
    // when the startup profile lacks one.
    setup(&boundA);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    const LinuxGpuUuid uuidB = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    const LinuxAutoRestoreOutcome conflictBoot = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &boundA.desired,
        GPU_LOCATION_ROLE_ADVISORY, &uuidB, &boundA);
    if (conflictBoot.success || fixture.mutated ||
        std::strcmp(fixture.disk.targetUuid.text, boundA.targetUuid.text)) return 15996;
    const LinuxGpuUuid noUuid = {};
    const LinuxAutoRestoreOutcome retainBoot = daemon_automatic_restore_write(ctl,
        LINUX_AUTO_RESTORE_TRIGGER_BOOT_PROFILE, &ctl.gpu.adapters[0], &boundA.desired,
        GPU_LOCATION_ROLE_ADVISORY, &noUuid, &boundA);
    if (!retainBoot.success ||
        std::strcmp(fixture.lastStored.targetUuid.text, boundA.targetUuid.text)) return 15996;

    // 15997: auto-restore withdraws a leftover ACTIVE record after rename-before-sync
    // failure when both hardware rollback and UNCERTAIN persistence fail.
    setup(nullptr);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
    send(SERVICE_CMD_APPLY, 75);
    if (resp.status != SERVICE_STATUS_OK) return 15997;
    fixture.failActiveStoreAfterRename = true;
    fixture.failRestoreSnapshot = true;
    fixture.failUncertainStore = true;
    resume();
    if (resp.status == SERVICE_STATUS_OK || !ctl.stateUncertain || fixture_next_start_replays())
        return 15997;

    // 15998: Reset on a multi-GPU host with sibling UUID unreadable does not
    // mint an unrecoverable UUID binding; a retry Reset succeeds.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = LinuxGpuUuid{};
    fixture.failStateRemove = true;
    fixture.failRestoreSnapshot = true;
    send(SERVICE_CMD_RESET, 76);
    if (resp.status == SERVICE_STATUS_OK || fixture.disk.state != LINUX_DAEMON_RECORD_UNCERTAIN ||
        linux_gpu_uuid_valid(&fixture.disk.targetUuid)) return 15998;
    fixture.failStateRemove = false;
    fixture.failRestoreSnapshot = false;
    send(SERVICE_CMD_RESET, 77);
    if (resp.status != SERVICE_STATUS_OK || fixture.diskPresent) return 15998;

    // 15999: first manual-fan Apply that loses write identity after its write
    // latches pending handback, HANDBACK_INCOMPLETE lockout and fan fault.
    setup(nullptr);
    ctl.gpu.adapterUuids[0] = boundA.targetUuid;
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-cccccccc-1111-2222-3333-444444444444");
    req = fixture_curve_apply_req(ctl, 78, fixture_observe(ctl));
    fixture.loseUuidAfterWrite = true;
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    fixture.loseUuidAfterWrite = false;
    if (resp.status == SERVICE_STATUS_OK || !ctl.stateUncertain ||
        !ctl.fanOwnershipMarkerCommitted || !ctl.fanOwnershipHandbackPending ||
        ctl.autoRestoreGuard.lockoutReason != SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE ||
        ctl.fanFault.kind != SERVICE_FAN_FAULT_REPEATED_FAILURES ||
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_FAILED) return 15999;
    return 0;
}
