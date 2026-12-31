// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once
// Included after the daemon state store; preserves pending recovery before a new journal.

// Capture before PREPARED replaces the durable record. An I/O failure does
// not justify discarding evidence; abort the operation before a hardware write.
static bool capture_uncertain_record(LinuxGpuController& ctl, bool uncertain, LinuxDaemonStateRecord* record,
                                     bool* captured, char* err, size_t errSize, bool forReset = false) {
    *captured = false;
    if (!uncertain) return true;
    bool migrated = false;
    const LinuxDaemonStateLoadResult result = linux_daemon_state_load(
        GC_DAEMON_STATE_FILE, record, err, errSize, &migrated);
    if (result == LINUX_DAEMON_STATE_IO_ERROR) {
        dlog("daemon state: cannot preserve uncertain intent before mutation: %s\n",
             err[0] ? err : "state read failed");
        return false;
    }
    *captured = result == LINUX_DAEMON_STATE_LOADED;
    if (*captured && record->graphicsControlSurfaces) {
        if (!linux_graphics_adopt_pending_record(&ctl.gpu, record, forReset)) {
            gc_strlcpy(err, errSize, "Pending named graphics recovery requires Reset on its bound GPU");
            dlog("graphics-offset: recovery adoption refused reset=%d mask=%u\n",
                forReset ? 1 : 0, record->graphicsControlSurfaces);
            return false;
        }
    }
    dlog("daemon state: prior uncertain intent captured=%d load=%d\n",
         *captured ? 1 : 0, (int)result);
    return true;
}

// A store that failed after its rename can have left ACTIVE behind. Without an
// UNCERTAIN record in its place, no record is the only state the next start
// does not replay.
static bool withdraw_leftover_active_record() {
    LinuxDaemonStateRecord left = {};
    char loadErr[256] = {};
    bool migrated = false;
    return linux_daemon_state_load(GC_DAEMON_STATE_FILE, &left, loadErr, sizeof(loadErr),
                                   &migrated) == LINUX_DAEMON_STATE_LOADED &&
           left.state == LINUX_DAEMON_RECORD_ACTIVE &&
           linux_daemon_state_remove(GC_DAEMON_STATE_FILE, loadErr, sizeof(loadErr));
}

// Settles the durable record of an explicit Apply/Reset that did not commit.
// The rollback result picks the record before anything is written: after a
// failed rollback the PREPARED journal is replaced by UNCERTAIN directly, so a
// failed write or a daemon death at any point leaves PREPARED or UNCERTAIN on
// disk, and the next start replays neither. Returns whether the record from
// before the operation is back.
static bool settle_failed_operation_record(LinuxGpuController& ctl, const char* operation,
    bool rollbackOk, bool wasUncertain, bool hadPrevious,
    const GpuAdapterInfo* previousTarget, const DesiredSettings* previousDesired,
    const LinuxDaemonStateRecord* uncertainRecord, const DesiredSettings* attempted,
    const LinuxDaemonStateRecord* diskPreimage,
    GpuLocationRole role, const LinuxGpuUuid* uuid) {
    if (restore_committed_record(ctl, rollbackOk, wasUncertain, hadPrevious,
                                 previousTarget, previousDesired, uncertainRecord,
                                 diskPreimage, role, uuid)) return true;
    char err[256] = {};
    const bool marked = store_daemon_record(ctl, LINUX_DAEMON_RECORD_UNCERTAIN,
        &ctl.gpu.selectedGpu, attempted, err, sizeof(err),
        0, SERVICE_OPERATION_NONE, role, uuid);
    const bool withdrawn = !marked && withdraw_leftover_active_record();
    dlog("daemon state: failed %s settled as uncertain rollback=%d marked=%d withdrawn=%d%s%s\n",
         operation, rollbackOk ? 1 : 0, marked ? 1 : 0, withdrawn ? 1 : 0,
         err[0] ? ": " : "", err);
    return false;
}
