// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_commit_rollback_tests.cpp: failed hardware rollback
// persistence regressions (15140-15153).
#pragma once

// 15140-15151: no ACTIVE record may be published once a hardware rollback has
// failed, whatever happens to the UNCERTAIN write that follows. The last
// record written cannot show this: an ACTIVE record that is replaced a moment
// later is what a daemon death or a full disk in between leaves behind.
static bool fixture_next_start_replays() {
    return linux_daemon_boot_action(SERVICE_STARTUP_POLICY_RESTORE_LAST,
        fixture.diskPresent ? LINUX_DAEMON_STATE_LOADED : LINUX_DAEMON_STATE_MISSING,
        fixture.disk) == LINUX_DAEMON_BOOT_RESTORE_LAST;
}
static int run_failed_rollback_record_cases(LinuxGpuController& ctl) {
    static ServiceRequest req;
    static ServiceResponse resp;
    gc_u64 operationId = 30;
    struct Case { gc_u32 command; bool failUncertainStore; int code; };
    static const Case cases[] = {
        {SERVICE_CMD_RESET, false, 15140}, {SERVICE_CMD_RESET, true, 15143},
        {SERVICE_CMD_APPLY, false, 15146}, {SERVICE_CMD_APPLY, true, 15149},
    };
    for (const Case& c : cases) {
        fixture = DaemonFixture{};
        fixture_controller(ctl);
        fixture_request(req, ctl, SERVICE_CMD_APPLY, operationId++, fixture_observe(ctl));
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        // The committed Apply is what a replay would write.
        if (resp.status != SERVICE_STATUS_OK || !fixture_next_start_replays()) return c.code;
        const LinuxDaemonStateRecord committed = fixture.disk;
        fixture = DaemonFixture{};
        fixture.disk = committed;
        fixture.diskPresent = true;
        fixture.failRestoreSnapshot = true;
        fixture.failUncertainStore = c.failUncertainStore;
        fixture.failStateRemove = c.command == SERVICE_CMD_RESET;
        fixture.failActiveStore = c.command == SERVICE_CMD_APPLY;
        fixture_request(req, ctl, c.command, operationId++, fixture_observe(ctl));
        resp = ServiceResponse{};
        handle_request(ctl, &req, &resp);
        if (resp.status != SERVICE_STATUS_ERROR || fixture.restoreCalls != 1 ||
            !ctl.stateUncertain) return c.code + 1;
        const gc_u32 expected = c.failUncertainStore ? LINUX_DAEMON_RECORD_PREPARED
                                                     : LINUX_DAEMON_RECORD_UNCERTAIN;
        if (fixture.activePublishedAfterFailedRollback || !fixture.diskPresent ||
            fixture.disk.state != expected || fixture_next_start_replays()) {
            std::fprintf(stderr, "daemon fixture failed rollback: command=%u disk=%u active=%d\n",
                         (unsigned int)c.command, (unsigned int)fixture.disk.state,
                         fixture.activePublishedAfterFailedRollback ? 1 : 0);
            return c.code + 2;
        }
    }
    // 15152: the ACTIVE record reached the disk although its store reported a
    // failure, the rollback failed, and UNCERTAIN cannot replace it: the record
    // is withdrawn instead of left for the next start to replay.
    fixture = DaemonFixture{};
    fixture.failActiveStoreAfterRename = true;
    fixture.failRestoreSnapshot = true;
    fixture.failUncertainStore = true;
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, operationId++, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || !ctl.stateUncertain ||
        fixture_next_start_replays()) return 15152;
    // 15153: a rollback that succeeded still puts the committed record back.
    fixture = DaemonFixture{};
    fixture_controller(ctl);
    fixture_request(req, ctl, SERVICE_CMD_APPLY, operationId++, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_OK) return 15153;
    fixture.failStateRemove = true;
    fixture_request(req, ctl, SERVICE_CMD_RESET, operationId++, fixture_observe(ctl));
    resp = ServiceResponse{};
    handle_request(ctl, &req, &resp);
    if (resp.status != SERVICE_STATUS_ERROR || ctl.stateUncertain ||
        fixture.disk.state != LINUX_DAEMON_RECORD_ACTIVE || !fixture_next_start_replays())
        return 15153;
    return 0;
}
