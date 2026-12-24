// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Who holds the Windows service's runtime lock (service_runtime_lock_holder.h),
// assertion codes 14940-14959.
//
// The 2026-12-24 log: a telemetry read gave up after 1125 ms (budget 250 ms)
// and logged "runtime lock busy (recovery reapply in progress)", while the
// holder was a fan pulse stuck in nvml.dll during a driver reset and nothing
// was being recovered. These cases pin the replacement: the lock records its
// holder, a consistent read names it, a read during a write says so, and the
// busy line reports what was read instead of a cause. Host-neutral; the
// service wiring is pinned by check_runtime_lock_holder() in tools/log_gates.py.

#include <stdio.h>
#include <string.h>

// service_protocol.h needs the core types first, as in every harness file.
#include "fan_curve.h"
#include "service_protocol.h"
#include "service_runtime_lock_holder.h"

namespace {

// The 2026-12-24 numbers: the pulse took the lock 825 ms before the read's
// wait began and still held it when the 1125 ms wait gave up.
const uint64_t kAcquiredMs = 4319703;
const uint64_t kNowMs = kAcquiredMs + 1950;
const uint32_t kFanTid = 5232;

bool contains(const char* text, const char* needle) {
    return text && needle && strstr(text, needle) != nullptr;
}

}  // namespace

int run_service_runtime_lock_holder_tests() {
    // 14940: a record nobody has written reads consistent and unheld.
    {
        ServiceRuntimeLockHolderRecord record = {};
        ServiceRuntimeLockHolderView view = service_runtime_lock_holder_read(&record);
        if (!view.consistent || view.held || view.role || view.threadId)
            return 14940;
        char text[64] = {};
        service_runtime_lock_holder_describe(text, sizeof(text), view, kNowMs);
        if (strcmp(text, "none") != 0) return 14940;
    }

    // 14941: a published holder reads back whole and is described with its
    // hold time.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, "fan pulse", kFanTid, kAcquiredMs);
        ServiceRuntimeLockHolderView view = service_runtime_lock_holder_read(&record);
        if (!view.consistent || !view.held || view.threadId != kFanTid ||
            view.acquiredMs != kAcquiredMs || !view.role ||
            strcmp(view.role, "fan pulse") != 0)
            return 14941;
        char text[64] = {};
        service_runtime_lock_holder_describe(text, sizeof(text), view, kNowMs);
        if (strcmp(text, "fan pulse tid=5232 for 1950 ms") != 0) return 14941;
    }

    // 14942: a read while a write is under way is not trusted, and becomes
    // trustworthy again once the write ends.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, "fan pulse", kFanTid, kAcquiredMs);
        service_runtime_lock_holder_begin_write(&record);
        ServiceRuntimeLockHolderView torn = service_runtime_lock_holder_read(&record);
        if (torn.consistent || torn.held || torn.role || torn.threadId || torn.acquiredMs)
            return 14942;
        char text[64] = {};
        service_runtime_lock_holder_describe(text, sizeof(text), torn, kNowMs);
        if (strcmp(text, "changing hands") != 0) return 14942;
        service_runtime_lock_holder_end_write(&record);
        if (!service_runtime_lock_holder_read(&record).consistent) return 14942;
    }

    // 14943: the final release clears the holder.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, "pipe apply", 77, kAcquiredMs);
        service_runtime_lock_holder_clear(&record);
        ServiceRuntimeLockHolderView view = service_runtime_lock_holder_read(&record);
        if (!view.consistent || view.held || view.role || view.threadId || view.acquiredMs)
            return 14943;
    }

    // 14944: the next owner replaces every field; nothing of the previous
    // holder survives into the new view.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, "fan pulse", kFanTid, kAcquiredMs);
        service_runtime_lock_holder_clear(&record);
        service_runtime_lock_holder_publish(&record, "logon apply", 900, kNowMs);
        ServiceRuntimeLockHolderView view = service_runtime_lock_holder_read(&record);
        if (!view.consistent || view.threadId != 900 || view.acquiredMs != kNowMs ||
            strcmp(view.role, "logon apply") != 0)
            return 14944;
    }

    // 14945: a stamp newer than the reader's clock is a hold of 0 ms, never a
    // wrapped huge number; so is a zero stamp.
    {
        ServiceRuntimeLockHolderView view = {};
        view.consistent = true;
        view.held = true;
        view.role = "pipe reset";
        view.threadId = 12;
        view.acquiredMs = kNowMs + 5;
        char text[64] = {};
        service_runtime_lock_holder_describe(text, sizeof(text), view, kNowMs);
        if (strcmp(text, "pipe reset tid=12 for 0 ms") != 0) return 14945;
        view.acquiredMs = 0;
        service_runtime_lock_holder_describe(text, sizeof(text), view, kNowMs);
        if (strcmp(text, "pipe reset tid=12 for 0 ms") != 0) return 14945;
    }

    // 14946: a thread nobody named is still identified by its id.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, nullptr, 31, kAcquiredMs);
        char text[64] = {};
        service_runtime_lock_holder_describe(text, sizeof(text),
            service_runtime_lock_holder_read(&record), kAcquiredMs + 40);
        if (strcmp(text, "unnamed thread tid=31 for 40 ms") != 0) return 14946;
    }

    // 14947: the 2026-12-24 telemetry miss, as the service now logs it: the
    // holder it read, and no cause it did not check.
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_publish(&record, "fan pulse", kFanTid, kAcquiredMs);
        char line[384] = {};
        service_state_read_format_lock_busy(line, sizeof(line), "service telemetry",
            1125, 250, service_runtime_lock_holder_read(&record), kNowMs,
            "serving cached telemetry");
        if (strcmp(line,
                "service telemetry: runtime lock not acquired after 1125 ms "
                "(budget 250 ms; holder: fan pulse tid=5232 for 1950 ms), "
                "serving cached telemetry\n") != 0)
            return 14947;
        if (contains(line, "recovery") || contains(line, "reapply")) return 14947;
    }

    // 14948: a holder that let go between the timeout and the read is
    // reported as such; the read still served cached state, as it gave up.
    {
        ServiceRuntimeLockHolderRecord record = {};
        char line[384] = {};
        service_state_read_format_lock_busy(line, sizeof(line), "service snapshot",
            251, 250, service_runtime_lock_holder_read(&record), kNowMs,
            "serving cached globals");
        if (strcmp(line,
                "service snapshot: runtime lock not acquired after 251 ms "
                "(budget 250 ms; holder: none, released after the wait ended), "
                "serving cached globals\n") != 0)
            return 14948;
    }

    // 14949: a read that met a write in progress says only that, followed by
    // the caller's own fallback (the capture refuses instead of serving).
    {
        ServiceRuntimeLockHolderRecord record = {};
        service_runtime_lock_holder_begin_write(&record);
        char line[384] = {};
        service_state_read_format_lock_busy(line, sizeof(line), "service telemetry",
            300, 250, service_runtime_lock_holder_read(&record), kNowMs,
            "refusing the capture");
        if (!contains(line, "(budget 250 ms; holder: changing hands), refusing the capture\n"))
            return 14949;
        if (contains(line, "released")) return 14949;
    }

    // 14950: a missing prefix or fallback still yields a complete line, and a
    // short buffer is cut, terminated, never overrun.
    {
        ServiceRuntimeLockHolderView none = {};
        none.consistent = true;
        char line[384] = {};
        service_state_read_format_lock_busy(line, sizeof(line), nullptr, 260, 250,
            none, kNowMs, nullptr);
        const char kDefaultLead[] = "service state read: runtime lock not acquired after 260 ms";
        if (strncmp(line, kDefaultLead, sizeof(kDefaultLead) - 1) != 0 ||
            !contains(line, "serving cached state\n"))
            return 14950;
        char small[16];
        memset(small, 'x', sizeof(small));
        service_state_read_format_lock_busy(small, 12, "service telemetry", 1125, 250,
            none, kNowMs, "serving cached telemetry");
        if (small[11] != '\0' || strlen(small) != 11 || small[12] != 'x') return 14950;
        char tiny[8];
        memset(tiny, 'x', sizeof(tiny));
        service_runtime_lock_holder_describe(tiny, 4, none, kNowMs);
        if (strcmp(tiny, "non") != 0 || tiny[4] != 'x') return 14950;
    }

    // 14951: a pipe request holds the lock under its command's name; an
    // unknown command under a generic one, never null.
    {
        struct Case { unsigned int command; const char* role; };
        const Case cases[] = {
            {SERVICE_CMD_PING, "pipe ping"},
            {SERVICE_CMD_GET_SNAPSHOT, "pipe snapshot read"},
            {SERVICE_CMD_GET_TELEMETRY, "pipe telemetry read"},
            {SERVICE_CMD_APPLY, "pipe apply"},
            {SERVICE_CMD_RESET, "pipe reset"},
            {SERVICE_CMD_GET_ACTIVE_DESIRED, "pipe active-intent read"},
            {SERVICE_CMD_WRITE_LOG_SNAPSHOT, "pipe diagnostics file"},
            {SERVICE_CMD_WRITE_JSON_SNAPSHOT, "pipe diagnostics file"},
            {SERVICE_CMD_WRITE_PROBE_REPORT, "pipe diagnostics file"},
            {SERVICE_CMD_LOGON_HANDOFF, "pipe logon handoff"},
            {SERVICE_CMD_GET_OPERATION_RESULT, "pipe operation result"},
            {SERVICE_CMD_GET_UPDATE_STATE, "pipe update command"},
            {SERVICE_CMD_CHECK_FOR_UPDATE, "pipe update command"},
            {SERVICE_CMD_INSTALL_UPDATE, "pipe update command"},
            {SERVICE_CMD_SET_UPDATE_POLICY, "pipe update command"},
            {SERVICE_CMD_CAPTURE_CURRENT, "pipe capture"},
            {SERVICE_CMD_NONE, "pipe request"},
            {SERVICE_CMD_RESUME_RESTORE, "pipe request"},
            {999u, "pipe request"},
        };
        for (const Case& c : cases) {
            const char* role = service_runtime_lock_role_for_command(c.command);
            if (!role || strcmp(role, c.role) != 0) return 14951;
        }
    }

    // 14952: null record and null/empty buffers are inert.
    {
        ServiceRuntimeLockHolderView view = service_runtime_lock_holder_read(nullptr);
        if (view.consistent || view.held) return 14952;
        service_runtime_lock_holder_publish(nullptr, "x", 1, 1);
        service_runtime_lock_holder_describe(nullptr, 16, view, kNowMs);
        char untouched[4] = {'a', 'b', 'c', 0};
        service_runtime_lock_holder_describe(untouched, 0, view, kNowMs);
        service_state_read_format_lock_busy(untouched, 0, "p", 1, 1, view, kNowMs, "s");
        if (strcmp(untouched, "abc") != 0) return 14952;
    }

    return 0;
}
