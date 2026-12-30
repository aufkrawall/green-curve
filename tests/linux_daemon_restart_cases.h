// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: a single GPU whose UUID is
// briefly unreadable while a manual fan runs, also right after a wake
// (16082-16083), and which saved settings a later partial Apply may take over
// (16084-16086).
#pragma once

static bool restart_case_uuid_fails = false;
static nvmlReturn_t restart_case_get_uuid(nvmlDevice_t, char* out, unsigned int size) {
    if (restart_case_uuid_fails) return NVML_ERROR_UNKNOWN;
    gc_strlcpy(out, size, "GPU-aaaaaaaa-1111-2222-3333-444444444444");
    return NVML_SUCCESS;
}

static int run_linux_daemon_restart_cases(LinuxGpuController& ctl, ServiceRequest& req,
                                          ServiceResponse& resp) {
    const auto uuidA = linux_gpu_uuid_parse("GPU-aaaaaaaa-1111-2222-3333-444444444444");
    const auto makeSingleGpu = [&]() {
        restart_case_uuid_fails = false;
        commit_fixture_monotonic_ns = 5000000000ull;
        commit_fixture_suspended_ns = 0;
        fixture = DaemonFixture{};
        fixture_controller(ctl);
        ctl.gpu.adapterCount = ctl.gpu.adapterReportedCount = 1;
        ctl.gpu.adapterUuids[0] = uuidA;
        ctl.gpu.nvmlDevice = reinterpret_cast<nvmlDevice_t>(0xA101);
        ctl.gpu.getUuid = restart_case_get_uuid;
        daemon_standby_window_close(ctl, "daemon start");
    };
    const auto runCurveThenSuspend = [&]() {
        makeSingleGpu();
        req = fixture_curve_apply_req(ctl, 200, fixture_observe(ctl));
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        commit_fixture_suspended_ns += 30ull * 1000000000ull;
        restart_case_uuid_fails = true;
        fixture.applyCalls = fixture.fanAutoCalls = 0;
        return resp.status == SERVICE_STATUS_OK && linux_gpu_uuid_valid(&ctl.activeTargetUuid);
    };
    // One due poll as the worker runs it while the UUID is unreadable.
    const auto failedPoll = [&]() {
        bool unreadable = false;
        const bool active = daemon_fan_worker_evaluate_state(ctl, nullptr, &unreadable);
        if (active && unreadable) daemon_fan_note_unreadable_uuid(ctl);
        return active && unreadable;
    };
    const auto resumeRestores = [&]() {
        restart_case_uuid_fails = false;
        req = fixture_resume_req();
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        return resp.status == SERVICE_STATUS_OK && fixture.applyCalls == 1 &&
            !ctl.stateUncertain && !ctl.autoRestoreGuard.lockedOut && ctl.activeDesired.hasFan &&
            ctl.activeDesired.fanMode == FAN_MODE_CURVE &&
            ctl.fanFault.kind == SERVICE_FAN_FAULT_NONE &&
            daemon_fan_worker_evaluate_state(ctl, nullptr);
    };
    // 16082: a wake whose first poll cannot read the UUID leaves the curve owned,
    // and the resume restore runs.
    if (!runCurveThenSuspend() || !failedPoll()) return 16082;
    if (ctl.stateUncertain || ctl.autoRestoreGuard.lockedOut || ctl.fanFailureCount != 1 ||
        fixture.fanAutoCalls || !ctl.activeDesired.hasFan) return 16082;
    if (!resumeRestores()) return 16082;
    // 16083: enough of them hand the fan back, and the resume restore replays the
    // curve that lockout replaced.
    if (!runCurveThenSuspend()) return 16083;
    for (unsigned int i = 0; i < FAN_RUNTIME_DEFAULT_FAILURE_LIMIT; ++i)
        if (!failedPoll()) return 16083;
    if (failedPoll() || !ctl.stateUncertain || fixture.fanAutoCalls != 1 ||
        ctl.autoRestoreGuard.lockedOut || !ctl.standbyFanStash.valid) return 16083;
    if (!resumeRestores()) return 16083;

    DesiredSettings saved = {};
    saved.hasPowerLimit = 1; saved.powerLimitPct = 85;
    saved.hasMemOffset = 1; saved.memOffsetMHz = 900;
    const auto startWithSaved = [&](bool earlierBoot) {
        makeSingleGpu();
        fixture.diskPresent = true;
        linux_daemon_record_initialize(&fixture.disk, LINUX_DAEMON_RECORD_ACTIVE,
            &ctl.gpu.adapters[0], &saved, 210, SERVICE_OPERATION_SUCCEEDED,
            GPU_LOCATION_ROLE_REQUIRED, &uuidA, 0u, GRAPHICS_SCALAR_RECOVERY_P0);
        ctl.savedIntentFromEarlierBoot = earlierBoot;
    };
    const auto applyPowerOnly = [&](gc_u64 operationId) {
        fixture_request(req, ctl, SERVICE_CMD_APPLY, operationId, fixture_observe(ctl));
        req.desired = {};
        req.desired.hasPowerLimit = 1;
        req.desired.powerLimitPct = 90;
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        return resp.status == SERVICE_STATUS_OK;
    };
    // 16084: settings of an earlier boot are not on the GPU any more: a
    // power-only Apply owns power alone, and a resume writes nothing else.
    startWithSaved(true);
    if (!applyPowerOnly(211) || ctl.activeDesired.hasMemOffset || fixture.disk.desired.hasMemOffset ||
        fixture.disk.memoryControlSurfaces || fixture.disk.desired.powerLimitPct != 90 ||
        ctl.savedIntentFromEarlierBoot) return 16084;
    req = fixture_resume_req();
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK || fixture.lastApplied.hasMemOffset ||
        fixture.lastApplied.powerLimitPct != 90) return 16084;
    // 16085: a daemon restart within the boot still keeps what is applied.
    startWithSaved(false);
    if (!applyPowerOnly(212) || !ctl.activeDesired.hasMemOffset ||
        fixture.disk.desired.memOffsetMHz != 900 ||
        fixture.disk.memoryControlSurfaces != GRAPHICS_SCALAR_RECOVERY_P0) return 16085;
    // 16086: a failed Apply puts the earlier boot's record back, and the next
    // Apply still does not take it over.
    startWithSaved(true);
    fixture.activeStoreFailures = 1;  // the commit; putting the old record back succeeds
    if (applyPowerOnly(213) || !fixture.diskPresent || !fixture.disk.desired.hasMemOffset ||
        !ctl.savedIntentFromEarlierBoot) return 16086;
    if (!applyPowerOnly(214) || ctl.activeDesired.hasMemOffset ||
        fixture.disk.desired.hasMemOffset) return 16086;
    return 0;
}
