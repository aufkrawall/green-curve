// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// service_control_state.h -- what the Windows service knows about its own
// intent beyond the values: which settings are wanted but not in force on the
// GPU, and a fingerprint of all of it that an editor's Apply is checked
// against (the Linux counterpart is linux_control_revision.h).
// Included after main_service_fan_fault.cpp.

#ifndef GREEN_CURVE_SERVICE_CONTROL_STATE_H
#define GREEN_CURVE_SERVICE_CONTROL_STATE_H

#include "intent_readback_status.h"
#include "service_control_review_revision.h"
#include "unverified_domains_policy.h"

// Written with the runtime lock and g_appLock; either one is enough to read.
// Only meaningful for domains the active intent still owns.
static gc_u32 g_serviceUnverifiedDomains = 0;

// An Apply failed after writing: curve offsets nobody owns may still be on the
// GPU.  Ends with a Reset or an Apply that replaces everything.
static bool g_serviceCurveInDoubt = false;

static gc_u32 service_unverified_domains_locked() {
    return g_serviceHasActiveDesired
        ? g_serviceUnverifiedDomains & unverified_request_domains(g_serviceActiveDesired) : 0;
}

static void service_set_unverified_domains(gc_u32 domains, const char* why) {
    EnterCriticalSection(&g_appLock);
    const gc_u32 before = service_unverified_domains_locked();
    g_serviceUnverifiedDomains = domains;
    const gc_u32 after = service_unverified_domains_locked();
    g_serviceUnverifiedDomains = after;
    LeaveCriticalSection(&g_appLock);
    if (before == after) return;
    char names[96] = {};
    intent_readback_domain_list(after, names, sizeof(names));
    debug_log("service state: settings not in force 0x%x -> 0x%x [%s] (%s)\n",
        (unsigned int)before, (unsigned int)after, names, why ? why : "unspecified");
}

// The GPU lost its settings after the last reading, so clients must not be shown
// that reading as what it runs.  Runtime lock held, like every reading.
static bool g_serviceControlsNeedRead = false;

static void service_publish_control_state() {
    if (g_serviceControlsNeedRead) {
        g_serviceControlStateValid = false;
        memset(&g_serviceControlState, 0, sizeof(g_serviceControlState));
        return;
    }
    populate_control_state(&g_serviceControlState);
    g_serviceControlStateValid = true;
}

// Reads the controls again after such a loss; tried until it works.
static bool service_read_controls_after_loss(const char* why) {
    if (!g_serviceControlsNeedRead) return true;
    bool offsetsOk = false;
    char detail[128] = {};
    if (!g_app.gpuHandle || !g_app.loaded || g_app.deviceRemoved || nvml_crash_recovery_active()) return false;
    const bool read = read_live_curve_snapshot_settled(3, 20, &offsetsOk) && offsetsOk &&
        refresh_global_state(detail, sizeof(detail));
    if (read) g_serviceControlsNeedRead = false;
    debug_log_on_change("service state: controls %s read again (%s; offsets=%d)%s%s\n",
        read ? "were" : "could NOT be", why, offsetsOk ? 1 : 0, detail[0] ? ": " : "", detail);
    service_publish_control_state();
    return read;
}

// The GPU lost its settings and the restore has not run (yet). The fan runtime
// reasserts and verifies an owned fan by itself.
static void service_mark_settings_not_in_force(const char* why) {
    service_set_unverified_domains(unverified_request_domains(g_serviceActiveDesired) &
        ~(gc_u32)SERVICE_MUTATION_DOMAIN_FAN, why);
    g_serviceControlsNeedRead = true;
    service_publish_control_state();
}

// After a successful Apply: what it did not write is still not in force. Says so
// in the result, because "applied" would otherwise read as "all is well".
static void service_settle_unverified_after_apply(gc_u32 before, const DesiredSettings& written,
    char* result, size_t resultSize) {
    // Also without anything unverified before: marks left by an intent that is
    // gone must not come back with the new one.
    service_set_unverified_domains(before ? unverified_after_apply(before, 0, written) : 0, "successful Apply");
    const gc_u32 remaining = service_unverified_domains_locked();
    if (!remaining || !result || !resultSize) return;
    char names[96] = {}, note[224] = {};
    intent_readback_domain_list(remaining, names, sizeof(names));
    StringCchPrintfA(note, ARRAY_COUNT(note),
        "%sStill not restored since the GPU lost its settings: %s. Apply them again or Reset.",
        result[0] ? " " : "", names);
    StringCchCatA(result, resultSize, note);
}

// Moves with the settings and with everything that decides what a request on
// top of them means. g_appLock held.
static gc_u64 service_control_revision_locked() {
    gc_u64 basis = 14695981039346656037ull;
    const auto feed = [&](gc_u64 value) { basis = (basis ^ value) * 1099511628211ull; };
    feed(service_unverified_domains_locked());
    feed(fan_recovery_shown_serial(g_serviceFanFault));
    return service_control_review_revision(basis,
        g_serviceHasActiveDesired ? &g_serviceActiveDesired : nullptr);
}

// Runtime lock held, before any write.
static bool service_control_revision_matches_locked(const ServiceRequest* request,
    char* result, size_t resultSize) {
    if (!request->expectedControlRevision) return true;
    EnterCriticalSection(&g_appLock);
    const gc_u64 current = service_control_revision_locked();
    const gc_u32 unverified = service_unverified_domains_locked();
    const unsigned int serial = g_serviceFanFault.serial;
    LeaveCriticalSection(&g_appLock);
    if (current == request->expectedControlRevision) return true;
    set_message(result, resultSize,
        "The active settings changed since this window read them. Nothing was changed.");
    debug_log("service APPLY rejected before write: control revision expected=%016llx current=%016llx"
              " unverified=0x%x fanSerial=%u operation=%llu\n",
        (unsigned long long)request->expectedControlRevision, (unsigned long long)current,
        (unsigned int)unverified, serial, (unsigned long long)request->operationId);
    return false;
}

#endif  // GREEN_CURVE_SERVICE_CONTROL_STATE_H
