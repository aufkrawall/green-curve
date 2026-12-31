// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Shared fan-fault publication helper for linux_fan_ownership.h and
// linux_fan_runtime.h, so both record faults under one monotonic serial.
#pragma once

// Monotonic per-daemon fault counter (service_fan_fault.h). Guarded by g_lock.
// Kept process-wide rather than per controller because GcFanFaultObserver
// deduplicates client announcements on (serial, kind) without GPU identity.
static gc_u32 g_daemonFanFaultSerial = 0;

static void daemon_fan_fault_clear(LinuxGpuController& ctl, const char* why) {
    if (ctl.fanFault.kind == SERVICE_FAN_FAULT_NONE) return;
    dlog("daemon fan fault: record kind=%u serial=%u cleared by %s\n",
         (unsigned int)ctl.fanFault.kind, (unsigned int)ctl.fanFault.serial,
         why ? why : "unspecified");
    ctl.fanFault = ServiceFanFault{};
}

// The v39 record clients announce (service_fan_fault.h).  Caller holds g_lock.
static void daemon_fan_fault_record(LinuxGpuController& ctl, gc_u32 kind, gc_u8 handback,
                                    unsigned int fanIndex, int commandedPercent,
                                    unsigned long long stalledForMs, const char* detail) {
    ServiceFanFault record = {};
    record.kind = kind;
    record.handback = handback;
    if (kind == SERVICE_FAN_FAULT_STALL) {
        record.fanIndex = fanIndex < MAX_GPU_FANS ? fanIndex : 0u;
        record.commandedPercent = commandedPercent < 0 ? 0u
            : (commandedPercent > 100 ? 100u : (gc_u32)commandedPercent);
        record.stalledForMs = stalledForMs > 0xFFFFFFFFull ? 0xFFFFFFFFu
                                                           : (gc_u32)stalledForMs;
    }
    gc_strlcpy(record.detail, sizeof(record.detail), detail ? detail : "");
    if (g_daemonFanFaultSerial == 0xFFFFFFFFu) g_daemonFanFaultSerial = 0;
    record.serial = ++g_daemonFanFaultSerial;
    ctl.fanFault = record;
    dlog("daemon fan fault: recorded for clients kind=%u serial=%u fan=%u pct=%u stalledMs=%u handback=%u\n",
         (unsigned int)record.kind, (unsigned int)record.serial,
         (unsigned int)record.fanIndex, (unsigned int)record.commandedPercent,
         (unsigned int)record.stalledForMs, (unsigned int)record.handback);
}
