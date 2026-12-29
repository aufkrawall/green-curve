// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_gpu_controller.h -- the Linux daemon's state for one physical GPU.
//
// Everything the daemon knows or owns about a GPU lives here: the bound
// backend, the committed intent and its target, uncertainty, the operation
// journal tracker, startup policy, the crash-loop guard, fan ownership and
// fault, and the identity generation.  Functions that read or change any of
// it, or touch the GPU, take the controller explicitly
// (`LinuxGpuController& ctl`); only the daemon's entry points name the
// instance.  There is no implicit "current GPU".
//
// Process-wide state stays outside: the driver libraries
// (LinuxDriverContext), the request/hardware lock, the fan worker's wake
// signal, the shutdown pipe, socket admission and the service identity.
//
// The daemon still binds one GPU; this is the per-GPU unit a later change can
// instantiate once per card.

#ifndef GREEN_CURVE_LINUX_GPU_CONTROLLER_H
#define GREEN_CURVE_LINUX_GPU_CONTROLLER_H

#include <new>
#include <stdio.h>
#include <type_traits>
#include "linux_backend.h"
#include "linux_daemon_state.h"
#include "linux_auto_restore_policy.h"
#include "linux_standby_fan_stash_policy.h"
#include "ownership_handback_policy.h"
#include "service_auto_apply_failure.h"
#include "service_fan_fault.h"
#include "service_operation_tracker.h"

struct LinuxGpuController {
    // The bound backend; gpuReady once an init succeeded.
    LinuxGpuState gpu = {};
    bool gpuReady = false;
    // A read-time retry may initialize an unavailable backend once per
    // automatic attempt (linux_daemon_snapshot_runtime.cpp).
    bool backendReadInitAttempted = false;
    // Bumped whenever the bound GPU identity changes; clients compare it.
    gc_u64 gpuGeneration = 1;

    // The committed intent and the GPU it belongs to.
    DesiredSettings activeDesired = {};
    bool hasActiveDesired = false;
    GpuAdapterInfo activeTarget = {};
    LinuxGpuUuid activeTargetUuid = {};
    GpuLocationRole activeTargetRole = GPU_LOCATION_ROLE_REQUIRED;
    bool stateUncertain = false;
    // Bitmask of domains whose hardware/intent agreement is uncertain.
    // Partial Applies clear only the domains they explicitly wrote and verified;
    // stateUncertain stays true while any domain remains uncertain.
    gc_u32 uncertainDomains = 0;
    // Domains whose retained intent a suspend took off the GPU and no restore
    // put back (linux_apply_settlement.h).  Not an uncertain state by itself.
    gc_u32 lifecycleLostDomains = 0;
    // True when an emergency/unresolved fan handback holds manual control;
    // unrelated non-fan Applies must never clear this or wake the old fan intent.
    bool fanRecoveryHold = false;
    // Bumped by every entry into the uncertain state, so a later cause is
    // never mistaken for the fan lockout a standby stash waives.
    unsigned long long uncertainSerial = 0;
    // linux_standby_fan_stash_policy.h: the suspended-time offset at daemon
    // start or the last resume restore command, and the intent a fan runtime
    // lockout after a later suspend replaced.  In memory only.
    LinuxSuspendMark resumeRestoreSuspendMark = {};
    LinuxStandbyFanStash standbyFanStash = {};
    ServiceOperationTracker operationTracker = {};

    // The committed startup-apply policy.  Zero-initialized means
    // RESTORE_LAST, which is exactly what every build before protocol v13 did.
    LinuxDaemonStartupRecord startupPolicy = {};
    // Whether an unattended write is still allowed.  See
    // linux_auto_restore_policy.h; the persisted copy lives in
    // GC_DAEMON_GUARD_FILE.
    LinuxAutoRestoreGuard autoRestoreGuard = {};
    // The protocol-v29 cause of an AUTOMATIC_APPLY_FAILED latched by THIS
    // daemon process (linux_auto_restore_runtime.h).  In memory only, like
    // Windows: after a restart the persisted lockout is published without a
    // cause.
    ServiceAutoApplyFailure autoApplyFailure = {};
    // Whether this boot has Green Curve's settings applied without its orderly
    // shutdown recorded (linux_boot_end_policy.h); the persisted copy lives in
    // GC_DAEMON_BOOT_END_FILE.  Never touched by the fan worker.
    LinuxBootEndTracker bootEnd = {};
    // Captured by the guard load before it adopts this boot: the guard an
    // older build left shows an unclean boot (linux_boot_end_guard_shows_unclean_boot).
    bool bootEndGuardShowsUncleanBoot = false;
    // Captured with it: the boot that guard names, or empty.
    char bootEndGuardBootId[LINUX_BOOT_ID_MAX] = {};

    // Fan ownership (linux_fan_ownership.h) and the worker's failure count.
    bool fanOwnershipMarkerCommitted = false;
    bool fanOwnershipHandbackPending = false;
    // Startup found inherited ownership but no usable backend.
    bool fanOwnershipHandbackDeferred = false;
    LinuxFanOwnershipMarker fanOwnershipRecord = {};
    unsigned int fanFailureCount = 0;
    // This GPU's fan command generation: bumped (under g_fanWakeMutex) by
    // every Apply/Reset/state change that wakes its fan worker. It resets the
    // curve hysteresis and is the stall detector's command identity, so
    // another GPU's wake must not advance it.
    unsigned long long fanWakeGeneration = 0;
    // v39: the last fan the worker handed back (linux_fan_runtime.h).  In
    // memory only; guarded by the daemon lock.  An explicit Apply or Reset
    // clears it, as it clears the uncertainty the lockout entered.  Its
    // monotonic serial counter stays process-wide (g_daemonFanFaultSerial)
    // because clients deduplicate announcements on (serial, kind).
    ServiceFanFault fanFault = {};
};

static_assert(std::is_trivially_destructible<LinuxGpuController>::value,
              "LinuxGpuController must stay trivially destructible");

// Boot-only initialization into canonical defaults (fail-closed target role,
// first generation). Call only on an unbound controller, never over a live
// GPU state without shutting it down first. Placement-new constructs directly
// in place from the struct's member initializers without a large stack
// temporary or duplicated default assignments.
static inline void linux_gpu_controller_init(LinuxGpuController* ctl) {
    if (!ctl) return;
    new (ctl) LinuxGpuController{};
}

static inline gc_u32* linux_daemon_fan_fault_serial_ptr() {
    static gc_u32 s_serial = 0;
    return &s_serial;
}

static inline gc_u32 linux_daemon_fan_fault_next_serial() {
    gc_u32* p = linux_daemon_fan_fault_serial_ptr();
    if (*p == 0xFFFFFFFFu) *p = 0;
    return ++(*p);
}

static inline void linux_daemon_fan_fault_set(LinuxGpuController& ctl, gc_u32 kind,
    gc_u8 handback, unsigned int fanIndex, int commandedPercent,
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
    if (detail) {
        snprintf(record.detail, sizeof(record.detail), "%s", detail);
    }
    record.serial = linux_daemon_fan_fault_next_serial();
    ctl.fanFault = record;
}

static inline gc_u32 linux_daemon_owned_domains_mask(const LinuxGpuController& ctl) {
    if (!ctl.hasActiveDesired) {
        return (gc_u32)(SERVICE_MUTATION_DOMAIN_GPU_OFFSET |
                        SERVICE_MUTATION_DOMAIN_MEM_OFFSET |
                        SERVICE_MUTATION_DOMAIN_POWER |
                        SERVICE_MUTATION_DOMAIN_VF_CURVE |
                        SERVICE_MUTATION_DOMAIN_LOCK |
                        SERVICE_MUTATION_DOMAIN_FAN);
    }
    return service_desired_mutation_domains(&ctl.activeDesired) |
           (ctl.activeDesired.hasGpuOffset ? (gc_u32)SERVICE_MUTATION_DOMAIN_GPU_OFFSET : 0u);
}

static inline bool linux_daemon_fan_in_emergency_hold(const LinuxGpuController& ctl) {
    return ctl.fanRecoveryHold ||
           (ctl.fanOwnershipMarkerCommitted &&
            ctl.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
            ctl.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO);
}

static inline gc_u32 linux_daemon_unverified_domains(const LinuxGpuController& ctl) {
    return ctl.uncertainDomains | ctl.lifecycleLostDomains;
}

// Every domain a request writes: with a GPU offset that rides on the curve, and
// the graphics settings a baseline reset clears (never memory).
static inline gc_u32 linux_daemon_request_domains(const DesiredSettings& d) {
    gc_u32 domains = service_desired_mutation_domains(&d) &
        ~(gc_u32)SERVICE_MUTATION_DOMAIN_RESET_BASELINE;
    if (d.hasGpuOffset) domains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
    if (d.resetOcBeforeApply)
        domains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE |
                   SERVICE_MUTATION_DOMAIN_LOCK;
    return domains;
}

// What stays unverified once `d`, the request as written to the hardware, has
// succeeded.  A sparse point update rewrites the points it owns, which settles a curve a
// suspend cleared but not one a failed write may have left at any value.
static inline gc_u32 linux_daemon_remaining_unverified_after_apply(gc_u32 unverified,
    gc_u32 uncertain, const DesiredSettings& d, bool fanHoldBefore) {
    gc_u32 written = linux_daemon_request_domains(d);
    if (!d.resetOcBeforeApply && (uncertain & SERVICE_MUTATION_DOMAIN_VF_CURVE) != 0 &&
             d.applicationScope == DESIRED_SCOPE_UPDATE_INCLUDED)
        written &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_VF_CURVE;
    gc_u32 rem = unverified & ~written;
    if (fanHoldBefore && !d.hasFan) rem |= (gc_u32)SERVICE_MUTATION_DOMAIN_FAN;
    return rem;
}

static inline void linux_daemon_clear_stale_handback_fault(LinuxGpuController& ctl) {
    if (ctl.fanFault.kind == SERVICE_FAN_FAULT_REPEATED_FAILURES &&
        ctl.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO) {
        ctl.fanFault = ServiceFanFault{};
    }
}

#endif
