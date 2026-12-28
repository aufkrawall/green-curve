// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: routed-request cases
// (15630-15636, 15639-15640) driven through handle_request().
#pragma once

static int run_linux_daemon_route_cases(LinuxGpuController& ctl, ServiceRequest& req,
                                        ServiceResponse& resp) {
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 2;
    ctl.gpu.adapters[1] = ctl.gpu.adapters[0];
    ctl.gpu.adapters[1].pciBus = 2;
    ctl.gpu.adapters[1].nvapiIndex = ctl.gpu.adapters[1].nvmlIndex = 1;
    const GpuAdapterInfo served = ctl.gpu.selectedGpu;
    const GpuAdapterInfo other = ctl.gpu.adapters[1];
    const gc_u64 generation = ctl.gpuGeneration;
    const auto routed = [&](gc_u32 command, const GpuAdapterInfo& target) {
        req = ServiceRequest{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = command;
        req.callerPid = (gc_u32)getpid();
        req.targetGpu = target;
        if (command == SERVICE_CMD_CAPTURE_CURRENT) req.captureDomains = 1;
        if (command == SERVICE_CMD_SET_STARTUP_POLICY) {
            req.startupMode = SERVICE_STARTUP_POLICY_PROFILE;
            req.profileSlot = 1;
        }
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        return resp.status;
    };
    const gc_u32 refused[] = {SERVICE_CMD_GET_TELEMETRY, SERVICE_CMD_GET_ACTIVE_DESIRED,
        SERVICE_CMD_CAPTURE_CURRENT};
    for (gc_u32 command : refused) {
        if (routed(command, other) != SERVICE_STATUS_STALE_STATE ||
            std::strcmp(resp.message, SERVICE_GPU_ROUTE_NOT_SERVED_MESSAGE)) {
            std::fprintf(stderr, "daemon route command=%u: status=%u %s\n",
                         (unsigned int)command, (unsigned int)resp.status, resp.message);
            return 15630;
        }
        if (fixture.selectCalls || fixture.startupStores ||
            !linux_gpu_identity_matches(&ctl.gpu.selectedGpu, &served) ||
            ctl.gpuGeneration != generation) return 15631;
    }
    // The same commands routed to the served GPU, or not routed, are answered.
    if (routed(SERVICE_CMD_GET_ACTIVE_DESIRED, served) != SERVICE_STATUS_OK) return 15632;
    // Routed to the served card, capture reaches its own handler.
    if (routed(SERVICE_CMD_CAPTURE_CURRENT, served) == SERVICE_STATUS_STALE_STATE ||
        fixture.captureCalls != 1) return 15633;
    // The daemon-wide boot policy may bind a card the daemon is not serving,
    // as before: its target is the stored binding, not a route.
    if (routed(SERVICE_CMD_SET_STARTUP_POLICY, other) != SERVICE_STATUS_OK ||
        fixture.startupStores != 1 ||
        !linux_gpu_identity_matches(&ctl.startupPolicy.targetGpu, &other)) return 15634;
    // A refresh may name the card it expects; one naming another card than the
    // binding is refused, and the binding never moves (15639-15640).
    const auto refresh = [&](const GpuAdapterInfo& expected) {
        req = ServiceRequest{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_REFRESH_STARTUP_PROFILE;
        req.callerPid = (gc_u32)getpid();
        req.profileSlot = 1;
        req.targetGpu = expected;
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        return resp.status;
    };
    if (refresh(served) != SERVICE_STATUS_STALE_STATE || fixture.startupStores != 1 ||
        !linux_gpu_identity_matches(&ctl.startupPolicy.targetGpu, &other)) return 15639;
    if (refresh(other) != SERVICE_STATUS_OK || fixture.startupStores != 2 ||
        !linux_gpu_identity_matches(&ctl.startupPolicy.targetGpu, &other)) return 15640;
    if (routed(SERVICE_CMD_GET_TELEMETRY, GpuAdapterInfo{}) != SERVICE_STATUS_OK ||
        fixture.selectCalls) return 15635;
    // Only the full state read moves the daemon to another GPU.
    if (routed(SERVICE_CMD_GET_SNAPSHOT, other) != SERVICE_STATUS_OK ||
        fixture.selectCalls != 1) return 15636;
    // 15653: Linux daemon refuses Windows shared-slot GPU selection flags cleanly.
    req = ServiceRequest{};
    req.magic = SERVICE_PROTOCOL_MAGIC;
    req.version = SERVICE_PROTOCOL_VERSION;
    req.command = SERVICE_CMD_GET_SNAPSHOT;
    req.callerPid = (gc_u32)getpid();
    service_request_set_shared_slot_select(&req, 2, &served);
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || fixture.selectCalls != 1) return 15653;

    // 15730-15733: the v42 adapter summaries the production stamp publishes.
    // Both UUIDs, the runtime summary on the served card only, agreeing with
    // the envelope; the card holding the intent marked ACTIVE.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 2;
    ctl.gpu.adapters[1] = other;
    ctl.gpu.adapterUuids[0] = linux_gpu_uuid_parse("GPU-aaaaaaaa-1111-2222-3333-444444444444");
    ctl.gpu.adapterUuids[1] = linux_gpu_uuid_parse("GPU-bbbbbbbb-1111-2222-3333-444444444444");
    ctl.hasActiveDesired = true;
    ctl.activeTarget = served;
    if (routed(SERVICE_CMD_GET_SNAPSHOT, served) != SERVICE_STATUS_OK) return 15730;
    const ServiceAdapterSummary* summary = resp.snapshot.adapterSummaries;
    if (!(summary[0].flags & SERVICE_ADAPTER_UUID) || !(summary[1].flags & SERVICE_ADAPTER_UUID) ||
        summary[0].uuid.bytes[0] != 0xaa || summary[1].uuid.bytes[0] != 0xbb) return 15731;
    if (!(summary[0].flags & SERVICE_ADAPTER_RUNTIME) || !(summary[0].flags & SERVICE_ADAPTER_ACTIVE) ||
        summary[1].flags != SERVICE_ADAPTER_UUID ||
        summary[0].gpuPhase != resp.state.gpuPhase) return 15732;
    if (!validate_service_state_envelope_for_ipc(&resp.state, &resp.snapshot, &resp.desired,
                                                 &resp.controlState)) return 15733;
    return 0;
}
