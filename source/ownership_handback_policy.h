// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// What a freshly started Green Curve service/daemon must hand back to the
// driver because a PREVIOUS instance of itself exited without doing so.
//
// A graceful stop returns what Green Curve owned: the Windows service resets
// the GPU to stock (main_service_host.cpp), the Linux daemon returns the fan to
// the driver (daemon_release_fan_to_driver).  A crash, a Task Manager kill, a
// SIGKILL or a wedged-runtime exit skips that step, and the restarted instance
// was deliberately non-mutating -- so a custom fan curve stayed frozen at its
// last duty with nothing tracking temperature, and overclock settings stayed
// applied with nobody owning them.
//
// The startup rule this file implements is:
//
//     Startup never REPLAYS settings.  It HANDS BACK, once, what a previous
//     instance in the same boot provably owned and did not return.
//
// "Provably owned" is an ownership marker written durably BEFORE the first
// hardware write and removed only once a graceful stop (or an explicit Reset)
// has returned that state.  Its presence at start is the crash evidence.
//
// "Same boot" matters: a reboot re-initializes the driver, so the hardware is
// already at stock and another tool may have taken the fan since.  A marker
// from another boot is discarded without a write.
//
// "Bounded": the marker counts handback attempts, and the count is stored
// BEFORE each attempt writes and reset once an attempt returns.  A nonzero
// count at start therefore means an attempt died -- crashed, or hung and was
// killed by the Windows wedge watchdog or systemd's start timeout.  One more
// attempt runs in the fresh process (fresh driver DLLs are the documented way
// out of a wedged nvml.dll); after OWNERSHIP_HANDBACK_MAX_ATTEMPTS the start
// gives up and says so instead of looping (SCM and systemd both restart us
// indefinitely).
//
// Scope is platform policy, chosen to match what that platform's graceful stop
// already does:
//   - Windows ordinary start       -> FULL: fan to driver auto first, then the
//                                     whole GPU back to stock (the graceful-stop
//                                     reset).
//   - Windows validated controlled -> FAN_ONLY: the recovery write will replay
//     driver recovery                 the full intent after its stability proof;
//                                     until then the fan must not sit frozen.
//   - Linux daemon start           -> FAN_ONLY: a graceful Linux stop keeps the
//                                     clocks by design (restore-last) and hands
//                                     back only the fan.

#ifndef GREEN_CURVE_OWNERSHIP_HANDBACK_POLICY_H
#define GREEN_CURVE_OWNERSHIP_HANDBACK_POLICY_H

#include <string.h>
#include "gpu_core.h"
#include "service_recovery_policy.h"
#include "service_session_note_policy.h"
#include "linux_gpu_uuid.h"
#include "graphics_scalar_recovery.h"

// Attempts per boot, counting the one that died.  Two: a wedge caused by a
// stale driver image is cured by the restart, and a second death is not.
#define OWNERSHIP_HANDBACK_MAX_ATTEMPTS 2u

enum OwnershipHandbackScope : gc_u32 {
    OWNERSHIP_HANDBACK_SCOPE_NONE = 0,
    OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY = 1,
    OWNERSHIP_HANDBACK_SCOPE_FULL = 2,
};

enum OwnershipHandbackVerdict : gc_u32 {
    // No marker: the previous instance stopped cleanly or never wrote.
    OWNERSHIP_HANDBACK_NO_MARKER = 0,
    // Hand back now, with the plan's scope.
    OWNERSHIP_HANDBACK_RUN = 1,
    // The marker belongs to another boot: the driver was re-initialized.
    OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT = 2,
    // Unreadable/corrupt marker, or the current boot cannot be identified.
    // Unproven is never authorization to write.
    OWNERSHIP_HANDBACK_DISCARD_UNPROVEN = 3,
    // Every allowed attempt died inside the handback: do not loop.
    OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED = 4,
};

struct OwnershipHandbackInputs {
    bool markerPresent;
    bool markerValid;
    bool currentBootKnown;
    bool sameBoot;
    // Attempts that started and never returned (the marker's count).
    unsigned int previousAttempts;
};

struct OwnershipHandbackPlan {
    OwnershipHandbackVerdict verdict;
    OwnershipHandbackScope scope;
    // Non-RUN verdicts discard the marker by default. Linux retains an
    // exhausted fan binding for explicit recovery without retrying it.
    // A RUN keeps it until the handback has returned the state.
    bool deleteMarker;
    // RUN after an attempt that died: the retry in a fresh process.
    bool retry;
};

static inline OwnershipHandbackPlan ownership_handback_plan(
    const OwnershipHandbackInputs& in, OwnershipHandbackScope startScope) {
    OwnershipHandbackPlan plan = {};
    plan.verdict = OWNERSHIP_HANDBACK_NO_MARKER;
    plan.scope = OWNERSHIP_HANDBACK_SCOPE_NONE;
    if (!in.markerPresent) return plan;
    plan.deleteMarker = true;
    if (!in.markerValid || !in.currentBootKnown) {
        plan.verdict = OWNERSHIP_HANDBACK_DISCARD_UNPROVEN;
        return plan;
    }
    if (!in.sameBoot) {
        plan.verdict = OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT;
        return plan;
    }
    if (in.previousAttempts >= OWNERSHIP_HANDBACK_MAX_ATTEMPTS) {
        plan.verdict = OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED;
        return plan;
    }
    if (startScope == OWNERSHIP_HANDBACK_SCOPE_NONE) {
        // A platform that hands nothing back has nothing to do with the marker
        // except retire it.
        plan.verdict = OWNERSHIP_HANDBACK_DISCARD_UNPROVEN;
        return plan;
    }
    plan.verdict = OWNERSHIP_HANDBACK_RUN;
    plan.scope = startScope;
    plan.deleteMarker = false;
    plan.retry = in.previousAttempts > 0;
    return plan;
}

// Windows: which scope an ordinary start versus a validated controlled
// driver-recovery start hands back.  See the header comment for why.
static inline OwnershipHandbackScope ownership_handback_windows_start_scope(
    bool controlledRecoveryValidated) {
    return controlledRecoveryValidated ? OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY
                                       : OWNERSHIP_HANDBACK_SCOPE_FULL;
}

// Windows: whether a marker from ANOTHER boot pauses automatic restore.
//
// A graceful stop returns what the service owned and retires the marker, and
// the SCM sends every Windows shutdown and restart through that stop (each
// one in the field log retired it about a second later). Where a session ends
// in order and the marker stays anyway -- a shutdown with a predecessor's
// handback still waiting for the GPU or cut short by Windows, a suspended or
// Fast Startup session that is never resumed -- the service noted that end
// beforehand (service_session_note_policy.h). A marker that turns up in
// another boot WITHOUT such a note therefore means that boot ended -- a
// bugcheck, a power loss, a forced reset -- while Green Curve's settings were
// applied. The next logon
// would apply them again without asking; if they were what ended the boot, it
// would do so on every boot. So the start discards the marker as before (a
// reboot re-initialized the driver, there is nothing to hand back) and also
// latches the sticky lockout, which only an explicit Apply clears.
//
// Only a marker bound to a per-boot token proves it came from another boot; a
// record bound to the old, boot-invariant identity proves nothing either way
// and is discarded without a pause. `endNote` is what the service noted about
// the boot the marker belongs to.
static inline bool ownership_handback_other_boot_pauses_auto_restore(
    const OwnershipHandbackPlan& plan, bool markerBoundToBootToken,
    ServiceSessionNote endNote) {
    return plan.verdict == OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT &&
        markerBoundToBootToken && endNote == SERVICE_SESSION_NOTE_NONE;
}

// Whether a completed handback retires the marker.  FULL returned everything
// the marker vouches for.  FAN_ONLY on Windows leaves a controlled recovery
// that still owns intent (its own writes re-stamp the marker), so the marker
// stays with the in-flight flag cleared; on Linux the fan IS everything the
// marker vouches for.
static inline bool ownership_handback_retires_marker(
    OwnershipHandbackScope scope, bool markerCoversFanOnly) {
    return scope == OWNERSHIP_HANDBACK_SCOPE_FULL ||
        (scope == OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY && markerCoversFanOnly);
}

// Why a graceful Windows stop returns the GPU to stock, if it does.
enum OwnershipGracefulStopReset : gc_u32 {
    // Nothing this process wrote is outstanding: stay non-mutating.
    OWNERSHIP_STOP_RESET_NONE = 0,
    // The established rule: settings this process applied are returned.
    OWNERSHIP_STOP_RESET_OWNED_INTENT = 1,
    // No intent is active any more (a failed Apply disabled it, or a Reset
    // did not complete), but this process committed the ownership marker and
    // nothing has proven the state returned.  Returning it now is what the
    // marker vouches for; leaving it made the NEXT start in this boot run a
    // crash handback for a stop that was not a crash -- and, if another tool
    // had taken the GPU in between, overwrite that tool's settings.
    OWNERSHIP_STOP_RESET_UNRETURNED_WRITE = 2,
};

// A merely started/installed/repaired service never commits the marker (it is
// written only immediately before a hardware write), so this keeps that
// instance non-mutating.  A marker inherited from a crashed predecessor whose
// handback is still pending is NOT "committed by this process"; it stays on
// disk for the next start in this boot, which is where that handback belongs.
// When Windows is shutting down there is no such start: the session note says
// so and the next boot discards the marker (service_session_note_policy.h).
static inline OwnershipGracefulStopReset ownership_graceful_stop_reset(
    bool ownsActiveIntent, bool markerCommittedByThisProcess) {
    if (ownsActiveIntent) return OWNERSHIP_STOP_RESET_OWNED_INTENT;
    if (markerCommittedByThisProcess) return OWNERSHIP_STOP_RESET_UNRETURNED_WRITE;
    return OWNERSHIP_STOP_RESET_NONE;
}

static inline const char* ownership_graceful_stop_reset_name(
    OwnershipGracefulStopReset reset) {
    switch (reset) {
        case OWNERSHIP_STOP_RESET_NONE: return "none";
        case OWNERSHIP_STOP_RESET_OWNED_INTENT: return "owned-intent";
        case OWNERSHIP_STOP_RESET_UNRETURNED_WRITE: return "unreturned-write";
    }
    return "unknown";
}

static inline const char* ownership_handback_verdict_name(
    OwnershipHandbackVerdict verdict) {
    switch (verdict) {
        case OWNERSHIP_HANDBACK_NO_MARKER: return "no-marker";
        case OWNERSHIP_HANDBACK_RUN: return "run";
        case OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT: return "discard-other-boot";
        case OWNERSHIP_HANDBACK_DISCARD_UNPROVEN: return "discard-unproven";
        case OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED:
            return "give-up-previous-attempt-died";
    }
    return "unknown";
}

static inline const char* ownership_handback_scope_name(
    OwnershipHandbackScope scope) {
    switch (scope) {
        case OWNERSHIP_HANDBACK_SCOPE_NONE: return "none";
        case OWNERSHIP_HANDBACK_SCOPE_FAN_ONLY: return "fan-only";
        case OWNERSHIP_HANDBACK_SCOPE_FULL: return "full";
    }
    return "unknown";
}

// --- Windows on-disk marker --------------------------------------------------

#define SERVICE_OWNERSHIP_MARKER_MAGIC 0x4B424347u  // "GCBK"
#define SERVICE_OWNERSHIP_MARKER_VERSION 3u

struct ServiceOwnershipMarker {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    // Handback attempts that started and have not returned; see the header.
    gc_u32 handbackAttempts;
    ServiceBootIdentity bootIdentity;
    // The adapter the owning instance wrote, so a multi-GPU handback targets it.
    GpuAdapterInfo targetGpu;
    gc_u32 graphicsControlSurfaces;
    gc_u32 reserved;
    gc_u32 ownedFanCount;
    gc_u32 reservedFan;
};
static_assert(sizeof(ServiceOwnershipMarker) == 232, "version-3 ownership marker layout changed");

// FROZEN: version 2 carried named graphics-control recovery evidence without ownedFanCount.
struct ServiceOwnershipMarkerV2 {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 handbackAttempts;
    ServiceBootIdentity bootIdentity;
    GpuAdapterInfo targetGpu;
    gc_u32 graphicsControlSurfaces;
    gc_u32 reserved;
};
static_assert(sizeof(ServiceOwnershipMarkerV2) == 224, "version-2 ownership marker is frozen");

// FROZEN: version 1 carried no named graphics-control recovery evidence.
struct ServiceOwnershipMarkerV1 {
    gc_u32 magic, version, size, handbackAttempts;
    ServiceBootIdentity bootIdentity;
    GpuAdapterInfo targetGpu;
};
static_assert(sizeof(ServiceOwnershipMarkerV1) == 216, "version-1 ownership marker is frozen");

static inline void service_ownership_marker_initialize(
    ServiceOwnershipMarker* marker, const ServiceBootIdentity& boot,
    const GpuAdapterInfo* target) {
    memset(marker, 0, sizeof(*marker));
    marker->magic = SERVICE_OWNERSHIP_MARKER_MAGIC;
    marker->version = SERVICE_OWNERSHIP_MARKER_VERSION;
    marker->size = (gc_u32)sizeof(*marker);
    marker->bootIdentity = boot;
    if (target) marker->targetGpu = *target;
}

static inline bool service_ownership_marker_valid(
    const ServiceOwnershipMarker* marker) {
    return marker && marker->magic == SERVICE_OWNERSHIP_MARKER_MAGIC &&
        marker->version == SERVICE_OWNERSHIP_MARKER_VERSION &&
        marker->size == (gc_u32)sizeof(*marker) &&
        graphics_scalar_recovery_mask_valid(marker->graphicsControlSurfaces) &&
        !marker->reserved && !marker->reservedFan &&
        marker->ownedFanCount <= MAX_GPU_FANS &&
        ((!marker->graphicsControlSurfaces && !marker->ownedFanCount) ||
         marker->targetGpu.valid == 1) &&
        marker->handbackAttempts <= OWNERSHIP_HANDBACK_MAX_ATTEMPTS &&
        service_boot_identity_valid(marker->bootIdentity);
}

static inline bool service_ownership_marker_decode(const void* bytes, size_t size, ServiceOwnershipMarker* output) {
    if (!bytes || !output) return false;
    ServiceOwnershipMarker next{};
    if (size == sizeof(next)) memcpy(&next, bytes, size);
    else if (size == sizeof(ServiceOwnershipMarkerV2)) {
        ServiceOwnershipMarkerV2 old{}; memcpy(&old, bytes, size);
        if (old.magic != SERVICE_OWNERSHIP_MARKER_MAGIC || old.version != 2u || old.size != size ||
            !graphics_scalar_recovery_mask_valid(old.graphicsControlSurfaces) || old.reserved ||
            (old.graphicsControlSurfaces && old.targetGpu.valid != 1)) return false;
        service_ownership_marker_initialize(&next, old.bootIdentity, &old.targetGpu);
        next.handbackAttempts = old.handbackAttempts;
        next.graphicsControlSurfaces = old.graphicsControlSurfaces;
    } else if (size == sizeof(ServiceOwnershipMarkerV1)) {
        ServiceOwnershipMarkerV1 old{}; memcpy(&old, bytes, size);
        if (old.magic != SERVICE_OWNERSHIP_MARKER_MAGIC || old.version != 1u || old.size != size) return false;
        service_ownership_marker_initialize(&next, old.bootIdentity, &old.targetGpu);
        next.handbackAttempts = old.handbackAttempts;
    } else return false;
    if (!service_ownership_marker_valid(&next)) return false;
    *output = next; return true;
}

// --- Linux on-disk marker ----------------------------------------------------

#define LINUX_FAN_OWNERSHIP_MARKER_MAGIC 0x4E414647u  // "GFAN"
#define LINUX_FAN_OWNERSHIP_MARKER_VERSION 3u
#define LINUX_FAN_OWNERSHIP_BOOT_ID_MAX 40u

struct LinuxFanOwnershipMarkerV1 {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 handbackAttempts;
    char bootId[LINUX_FAN_OWNERSHIP_BOOT_ID_MAX];
};
static_assert(sizeof(LinuxFanOwnershipMarkerV1) == 56,
              "the legacy fan marker layout is frozen");

// FROZEN: version 2 carried adapter identity and UUID without ownedFanCount.
struct LinuxFanOwnershipMarkerV2 {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 handbackAttempts;
    char bootId[LINUX_FAN_OWNERSHIP_BOOT_ID_MAX];
    GpuAdapterInfo targetGpu;
    LinuxGpuUuid targetUuid;
    gc_u32 targetLocationRole;
};
static_assert(sizeof(LinuxFanOwnershipMarkerV2) == 336,
              "the version-2 fan marker layout is frozen");

struct LinuxFanOwnershipMarker {
    gc_u32 magic;
    gc_u32 version;
    gc_u32 size;
    gc_u32 handbackAttempts;
    char bootId[LINUX_FAN_OWNERSHIP_BOOT_ID_MAX];
    GpuAdapterInfo targetGpu;
    LinuxGpuUuid targetUuid;
    gc_u32 targetLocationRole;
    gc_u32 ownedFanCount;
};
// The loader admits a marker by its size, and GpuAdapterInfo is embedded, so
// this covers a change to either struct.  A changed layout must be frozen as
// LinuxFanOwnershipMarkerV3 and decoded, or an in-flight handback is dropped.
static_assert(sizeof(LinuxFanOwnershipMarker) == 340,
              "LinuxFanOwnershipMarker changed size: freeze the outgoing layout "
              "and teach linux_fan_ownership_marker_decode() its size");

static inline bool linux_fan_ownership_marker_size_known(size_t size) {
    return size == sizeof(LinuxFanOwnershipMarker) ||
        size == sizeof(LinuxFanOwnershipMarkerV2) ||
        size == sizeof(LinuxFanOwnershipMarkerV1);
}

static inline void linux_fan_ownership_marker_initialize(
    LinuxFanOwnershipMarker* marker, const char* bootId,
    const GpuAdapterInfo* target = nullptr,
    GpuLocationRole role = GPU_LOCATION_ROLE_REQUIRED,
    const LinuxGpuUuid* uuid = nullptr,
    unsigned int ownedFanCount = 0) {
    memset(marker, 0, sizeof(*marker));
    marker->magic = LINUX_FAN_OWNERSHIP_MARKER_MAGIC;
    marker->version = LINUX_FAN_OWNERSHIP_MARKER_VERSION;
    marker->size = (gc_u32)sizeof(*marker);
    if (target) marker->targetGpu = *target;
    marker->targetLocationRole = (gc_u32)role;
    marker->targetUuid = linux_gpu_uuid_retain(uuid, nullptr);
    marker->ownedFanCount = (gc_u32)ownedFanCount;
    if (bootId) {
        size_t length = strlen(bootId);
        if (length < sizeof(marker->bootId))
            memcpy(marker->bootId, bootId, length);
    }
}

static inline bool linux_fan_ownership_marker_valid(
    const LinuxFanOwnershipMarker* marker) {
    if (!marker || marker->magic != LINUX_FAN_OWNERSHIP_MARKER_MAGIC ||
        marker->version != LINUX_FAN_OWNERSHIP_MARKER_VERSION ||
        marker->size != (gc_u32)sizeof(*marker) ||
        marker->handbackAttempts > OWNERSHIP_HANDBACK_MAX_ATTEMPTS ||
        marker->targetLocationRole > (gc_u32)GPU_LOCATION_ROLE_REQUIRED ||
        marker->ownedFanCount > MAX_GPU_FANS ||
        (marker->targetGpu.valid && !linux_gpu_bdf_valid(&marker->targetGpu) &&
         !linux_gpu_model_known(&marker->targetGpu)) ||
        (marker->targetUuid.text[0] && !linux_gpu_uuid_valid(&marker->targetUuid)) ||
        !marker->bootId[0])
        return false;
    // Terminated inside the field, printable, no stray bytes after it.
    bool terminated = false;
    for (size_t i = 0; i < sizeof(marker->bootId); ++i) {
        char c = marker->bootId[i];
        if (terminated) {
            if (c != 0) return false;
            continue;
        }
        if (c == 0) { terminated = true; continue; }
        if (c < 0x21 || c > 0x7e) return false;
    }
    return terminated;
}

// Frozen predecessors have no adapter evidence. Widen only the boot/attempt
// fields; runtime may bind such a record only when exactly one GPU exists.
static inline bool linux_fan_ownership_marker_decode(const void* bytes, size_t size,
                                                    LinuxFanOwnershipMarker* out) {
    if (!bytes || !out) return false;
    LinuxFanOwnershipMarker decoded = {};
    if (size == sizeof(decoded)) {
        memcpy(&decoded, bytes, size);
    } else if (size == sizeof(LinuxFanOwnershipMarkerV2)) {
        LinuxFanOwnershipMarkerV2 old = {};
        memcpy(&old, bytes, sizeof(old));
        if (old.magic != LINUX_FAN_OWNERSHIP_MARKER_MAGIC || old.version != 2u ||
            old.size != sizeof(old) || !memchr(old.bootId, 0, sizeof(old.bootId))) return false;
        linux_fan_ownership_marker_initialize(&decoded, old.bootId, &old.targetGpu,
            (GpuLocationRole)old.targetLocationRole, nullptr, 0);
        memcpy(decoded.bootId, old.bootId, sizeof(decoded.bootId));
        decoded.handbackAttempts = old.handbackAttempts;
        decoded.targetUuid = old.targetUuid;
    } else if (size == sizeof(LinuxFanOwnershipMarkerV1)) {
        LinuxFanOwnershipMarkerV1 old = {};
        memcpy(&old, bytes, sizeof(old));
        if (old.magic != LINUX_FAN_OWNERSHIP_MARKER_MAGIC || old.version != 1u ||
            old.size != sizeof(old) || !memchr(old.bootId, 0, sizeof(old.bootId))) return false;
        linux_fan_ownership_marker_initialize(&decoded, old.bootId);
        // Preserve the exact old text so trailing bytes are still validated.
        memcpy(decoded.bootId, old.bootId, sizeof(old.bootId));
        decoded.handbackAttempts = old.handbackAttempts;
    } else return false;
    // Earlier builds could persist canonical nil UUID text; treat it as absent
    // rather than invalidating the marker and discarding an active handback.
    if (linux_gpu_uuid_is_nil(&decoded.targetUuid))
        decoded.targetUuid = LinuxGpuUuid{};
    if (!linux_fan_ownership_marker_valid(&decoded)) return false;
    *out = decoded;
    return true;
}

#endif  // GREEN_CURVE_OWNERSHIP_HANDBACK_POLICY_H
