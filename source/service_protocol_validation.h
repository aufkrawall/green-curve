// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// service_protocol_validation.h — trust-boundary validation for a request, the
// published state envelope, and the response.
//
// Split out of service_protocol.h to keep that file inside the source-size
// ratchet; included from its bottom, not directly. Everything here is pure and
// header-only, so the regression harness asserts it on both hosts.
//
// The rule these functions encode: a request and a response are each either
// wholly coherent or rejected (partial acceptance let a half-populated envelope
// be read as READY).

#ifndef GREEN_CURVE_SERVICE_PROTOCOL_VALIDATION_H
#define GREEN_CURVE_SERVICE_PROTOCOL_VALIDATION_H
#include "hardware_capture_wire_validation.h"
#include "service_update_state_validation.h"
#include "service_gpu_route.h"
static inline bool service_desired_settings_is_zero(const DesiredSettings& desired);

static inline const char* service_control_preconditions_reject_reason(const ServiceRequest& r) {
    if (!r.expectedControlFingerprint && !r.expectedControlDomains) return nullptr;
    if (!r.expectedControlFingerprint || r.expectedControlDomains != 511u)
        return "control preconditions require a complete review token and all domains";
    if (r.command != SERVICE_CMD_APPLY || r.desired.applicationScope == DESIRED_SCOPE_LEGACY ||
        !service_apply_origin_is_explicit((ServiceApplyOrigin)r.applyOrigin) ||
        !(r.flags & SERVICE_REQUEST_FLAG_INTERACTIVE) || !r.targetGpu.valid ||
        !r.expectedServiceInstanceId || !r.expectedGpuGeneration || !r.operationId)
        return "control preconditions require an explicitly reviewed scoped Apply";
    return nullptr;
}

// Why a request is refused, or nullptr when it is well formed.
//
// This IS the rule set; validate_service_request_for_ipc() below is exactly
// "no rule is broken", so a log line and the accept/refuse decision cannot
// drift apart.  The reason exists because the first two live rejections of this
// contract -- an installer settings restore and the reset that --service-remove
// performs -- logged only "malformed request", naming neither the field nor the
// caller's mistake, and both were mis-read as transport faults for weeks.
static inline const char* service_request_reject_reason(
    const ServiceRequest* r) {
    if (!r) return "no request";
    if (r->magic != SERVICE_PROTOCOL_MAGIC) return "wrong protocol magic";
    if (r->version != SERVICE_PROTOCOL_VERSION) return "wrong protocol version";
    if (const char* reason = service_control_preconditions_reject_reason(*r)) return reason;
    if (r->command < SERVICE_CMD_PING ||
        r->command > SERVICE_CMD_CAPTURE_CURRENT)
        return "unknown command";
    if (r->command == SERVICE_CMD_CAPTURE_CURRENT) {
        if (!r->captureDomains || (r->captureDomains & ~511u)) return "invalid capture domains";
        if (r->flags || r->operationId || r->resetOcBeforeApply || r->applyOrigin || r->profileSource ||
            r->profileSlot || r->startupMode || r->updateAutoCheck || r->updateIntervalSeconds || r->path[0] ||
            r->expectedServiceInstanceId || r->expectedGpuGeneration || r->expectedTopologySignature ||
            !service_desired_settings_is_zero(r->desired)) return "passive capture carries mutation or file fields";
    } else if (r->captureDomains) return "capture domains on another command";
    if (r->startupMode >= SERVICE_STARTUP_POLICY_MODE_COUNT)
        return "unknown startup policy mode";
    if (!r->callerPid) return "missing caller pid";
    if (r->resetOcBeforeApply > 1u) return "non-boolean resetOcBeforeApply";
    if (r->applyOrigin > SERVICE_APPLY_ORIGIN_DRIVER_RECOVERY)
        return "unknown apply origin";
    if (r->profileSource > SERVICE_PROFILE_SOURCE_AD_HOC)
        return "unknown profile source";
    if (r->profileSlot > 255u) return "profile slot out of range";
    if (!service_wire_string_is_terminated(
            r->source, (unsigned int)sizeof(r->source)))
        return "unterminated source string";
    // Termination is not enough: `source` is client-chosen and reaches the
    // service log AND the crash breadcrumb, so a CR/LF in it would forge lines
    // in artifacts a standard user can write and the maintainer later trusts.
    if (!service_wire_string_is_log_safe(
            r->source, (unsigned int)sizeof(r->source)))
        return "control character in source string";
    if (!service_wire_string_is_terminated(
            r->path, (unsigned int)sizeof(r->path)))
        return "unterminated path string";
    if (!service_wire_string_is_log_safe(
            r->path, (unsigned int)sizeof(r->path)))
        return "control character in path string";
    if (!service_wire_string_is_terminated(r->targetGpu.name,
            (unsigned int)sizeof(r->targetGpu.name)))
        return "unterminated target GPU name";
    if (!service_wire_string_is_log_safe(r->targetGpu.name,
            (unsigned int)sizeof(r->targetGpu.name)))
        return "control character in target GPU name";
    if (!service_gpu_bool_fields_valid(&r->targetGpu))
        return "non-boolean target GPU flags";
    if (!desired_scalar_intent_valid(&r->desired))
        return "invalid precise scalar intent";
    if (!desired_authoring_valid(&r->desired)) return "invalid bound authoring intent";
    if (!desired_authoring_runtime_ready(&r->desired)) return "bound authoring replay requires destination review";
    if (!service_desired_bool_fields_valid(&r->desired))
        return "non-boolean desired settings flags";
    if ((r->desired.memOffsetPrecise || r->desired.powerLimitRatio) &&
        r->desired.applicationScope == DESIRED_SCOPE_LEGACY)
        return "precise scalar intent requires an explicit application scope";
    if ((!desired_authoring_is_zero(r->desired.authoring) || desired_curve_captured_any(&r->desired)) &&
        r->desired.applicationScope == DESIRED_SCOPE_LEGACY)
        return "captured or exact authoring intent requires an explicit application scope";
    if (r->desired.applicationScope != DESIRED_SCOPE_LEGACY) {
        if (r->command != SERVICE_CMD_APPLY && r->command != SERVICE_CMD_SET_STARTUP_POLICY &&
            r->command != SERVICE_CMD_REFRESH_STARTUP_PROFILE)
            return "application scope is only valid for profile intent operations";
        if (r->desired.resetOcBeforeApply || r->resetOcBeforeApply)
            return "explicit application scope cannot request a global baseline reset";
        if (!service_scoped_values_valid(r->desired)) return "scoped intent requires numeric conversion or correction";
        if (r->command != SERVICE_CMD_APPLY &&
            desired_application_scope_kind(r->desired.applicationScope) == DESIRED_SCOPE_EXPLICIT_RELEASE)
            return "release operations cannot be assigned for automatic replay";
    }
    const gc_u32 allowedFlags = SERVICE_REQUEST_FLAG_INTERACTIVE |
        SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY | SERVICE_REQUEST_FLAG_FAN_RECOVERY |
        SERVICE_REQUEST_FLAG_SHARED_SLOT |
        (SERVICE_REQUEST_SHARED_SLOT_MASK <<
            SERVICE_REQUEST_SHARED_SLOT_SHIFT);
    if ((r->flags & ~allowedFlags) != 0) return "unknown request flags";
    if ((r->flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY) != 0 &&
        (r->command != SERVICE_CMD_APPLY || !r->desired.hasFan))
        return "fan recovery mark without a fan setting to apply";
    if (r->expectedFanFaultSerial && (r->flags & SERVICE_REQUEST_FLAG_FAN_RECOVERY) == 0)
        return "fan failure named without a fan recovery mark";
    if (r->expectedControlRevision && r->command != SERVICE_CMD_APPLY)
        return "control revision on another command";
    // Explicit state reads may retry backend discovery, and GET_SNAPSHOT may
    // carry coherent shared-slot selection flags. No other read-only verb
    // consumes these flags.
    const gc_u32 allowedReadFlags =
        r->command == SERVICE_CMD_GET_SNAPSHOT ||
        r->command == SERVICE_CMD_GET_TELEMETRY
            ? SERVICE_REQUEST_FLAG_INTERACTIVE : 0u;
    bool anyPrecondition = r->expectedServiceInstanceId ||
        r->expectedGpuGeneration || r->expectedTopologySignature;
    bool basePreconditions = r->expectedServiceInstanceId &&
        r->expectedGpuGeneration;
    if (anyPrecondition && !basePreconditions)
        return "incomplete reconnect preconditions";
    if (anyPrecondition && !r->targetGpu.valid)
        return "reconnect preconditions without an exact target GPU";
    if (r->command == SERVICE_CMD_APPLY) {
        gc_u32 mutationDomains = service_desired_mutation_domains(&r->desired);
        if (!r->operationId) return "apply without an operation id";
        // The failure this names is the one that silently cost two upgrades
        // their settings: a client that read a READY envelope but never carried
        // its identity onto the request it built from it.
        if (!basePreconditions)
            return "apply without service instance / GPU generation preconditions";
        if (!r->targetGpu.valid) return "apply without an exact target GPU";
        if (service_mutation_domains_require_vf(mutationDomains) &&
            !r->expectedTopologySignature)
            return "VF apply without a curve topology signature";
        if ((desired_application_scope_kind(r->desired.applicationScope) == DESIRED_SCOPE_REPLACE_PROFILE ||
             (r->desired.applicationScope & DESIRED_SCOPE_REPLACE_VF_POINTS)) &&
            !r->expectedTopologySignature)
            return "scoped replacement without a curve topology signature";
        if (!service_apply_origin_is_client_apply(
                (ServiceApplyOrigin)r->applyOrigin))
            return "apply origin is not a client apply";
        if ((r->flags & SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY) != 0)
            return "apply carries reset-only flag";
        if ((r->flags & SERVICE_REQUEST_FLAG_SHARED_SLOT) != 0 &&
            !service_request_shared_slot_coherent(r))
            return "shared-slot apply disagrees with its encoded slot";
    } else if (r->command == SERVICE_CMD_RESET) {
        const bool ownedOnly = (r->flags & SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY) != 0;
        if (!r->operationId) return "reset without an operation id";
        if (!basePreconditions || (!ownedOnly && !r->expectedTopologySignature))
            return "reset without complete reconnect preconditions";
        if (!r->targetGpu.valid) return "reset without an exact target GPU";
        if ((r->flags & ~(gc_u32)SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY) ||
            r->resetOcBeforeApply || r->profileSource || r->profileSlot)
            return "reset carries settings or profile fields";
    } else if (r->command == SERVICE_CMD_GET_OPERATION_RESULT) {
        if (!r->operationId) return "operation query without an operation id";
        if (r->flags || anyPrecondition)
            return "operation query carries mutation fields";
    } else if (r->command == SERVICE_CMD_LOGON_HANDOFF) {
        if (r->applyOrigin != SERVICE_APPLY_ORIGIN_LOGON)
            return "logon handoff without the logon origin";
        if (r->flags || r->operationId || anyPrecondition)
            return "logon handoff carries mutation fields";
    } else if (r->command == SERVICE_CMD_SET_STARTUP_POLICY) {
        // A boot-apply policy is configuration, not a mutation: it carries no
        // operation id and no live-state preconditions, because it is allowed
        // while the GPU is degraded or not yet selected. PROFILE must name a
        // real slot and an exact GPU; the other modes must carry neither, so a
        // stale target cannot ride along on a "none" request.
        if (r->operationId || r->flags || r->resetOcBeforeApply ||
            r->applyOrigin || r->profileSource || anyPrecondition)
            return "startup policy carries mutation fields";
        if (r->startupMode == SERVICE_STARTUP_POLICY_PROFILE) {
            if (!r->profileSlot || r->profileSlot > (gc_u32)CONFIG_NUM_SLOTS)
                return "startup profile policy without a real slot";
            if (!r->targetGpu.valid)
                return "startup profile policy without an exact target GPU";
        } else if (r->profileSlot || r->targetGpu.valid) {
            return "non-profile startup policy carries a slot or GPU";
        }
    } else if (r->command == SERVICE_CMD_REFRESH_STARTUP_PROFILE) {
        // Content-only update of an already-bound policy naming its slot; mapped
        // content carries the complete topology attachment. A target names the
        // card the stored binding must be, checked by the daemon; never a re-bind.
        if (r->operationId || r->flags || r->resetOcBeforeApply ||
            r->applyOrigin || r->profileSource || r->startupMode ||
            (anyPrecondition && r->expectedTopologySignature == 0))
            return "startup profile refresh requires a complete topology attachment";
        if (!r->profileSlot || r->profileSlot > (gc_u32)CONFIG_NUM_SLOTS)
            return "startup profile refresh without a real slot";
    } else if (r->command == SERVICE_CMD_RESUME_RESTORE) {
        // A resume notification carries nothing at all. The settings, the write
        // target and the decision to write are the daemon's; this command is
        // only the edge that says the machine is back. Accepting a target GPU
        // or a settings payload here would turn a group-reachable socket
        // message into an apply nobody typed.
        if (r->operationId || r->flags || r->resetOcBeforeApply ||
            r->applyOrigin || r->profileSource || r->profileSlot ||
            r->startupMode || r->targetGpu.valid || anyPrecondition)
            return "resume restore carries mutation fields";
        // The daemon never reads `desired` for this command, but refusing a
        // populated one keeps the contract checkable at the boundary instead of
        // resting on a handler that happens not to look.
        if (service_desired_mutation_domains(&r->desired) != 0)
            return "resume restore carries settings";
    } else if (r->command == SERVICE_CMD_GET_UPDATE_STATE ||
               r->command == SERVICE_CMD_CHECK_FOR_UPDATE ||
               r->command == SERVICE_CMD_INSTALL_UPDATE ||
               r->command == SERVICE_CMD_SET_UPDATE_POLICY) {
        // THE UPDATER'S TRUST BOUNDARY, stated as a wire rule.
        //
        // The service ends a successful update by launching an installer with
        // SYSTEM rights. Everything that decides WHICH file that is -- the URL,
        // the release version, the asset name, the digest, the staging path --
        // is resolved by the service from constants compiled into the binary
        // and from a manifest whose signature it verified against a key that
        // has never been in GitHub Actions. None of it may come from the
        // caller, because the caller is an unprivileged GUI: a command that
        // accepted "which file" would be a local privilege escalation however
        // carefully the named file were checked afterwards.
        //
        // So these commands carry NO path, NO settings, NO GPU, NO profile
        // identity and NO preconditions. Refusing them here rather than
        // ignoring them in the handler keeps the contract checkable at the
        // boundary instead of resting on four handlers that happen not to look.
        if (r->operationId || r->flags || r->resetOcBeforeApply ||
            r->applyOrigin || r->profileSource || r->profileSlot ||
            r->startupMode || r->targetGpu.valid || anyPrecondition)
            return "update command carries mutation fields";
        if (service_desired_mutation_domains(&r->desired) != 0)
            return "update command carries settings";
        if (r->path[0]) return "update command carries a path";
        if (r->command == SERVICE_CMD_SET_UPDATE_POLICY) {
            // The only update command with client data, and it is two integers.
            // An out-of-range interval is refused rather than clamped: the
            // clamp exists for a hand-edited config file, whereas a request is
            // machine-written and a bad one means the client is confused.
            if (r->updateAutoCheck > GC_UPDATE_AUTO_CHECK_ON)
                return "unknown update auto-check mode";
            if (r->updateIntervalSeconds < GC_UPDATE_INTERVAL_MIN_SECONDS ||
                r->updateIntervalSeconds > GC_UPDATE_INTERVAL_MAX_SECONDS)
                return "update interval out of range";
        } else if (r->updateAutoCheck || r->updateIntervalSeconds) {
            return "update command carries policy fields";
        }
    } else {
        const bool sharedSnapshotSelect = r->command == SERVICE_CMD_GET_SNAPSHOT &&
            service_request_shared_slot_coherent(r);
        const gc_u32 readFlags = sharedSnapshotSelect
            ? (allowedReadFlags | SERVICE_REQUEST_FLAG_SHARED_SLOT |
               (SERVICE_REQUEST_SHARED_SLOT_MASK << SERVICE_REQUEST_SHARED_SLOT_SHIFT))
            : allowedReadFlags;
        if (r->operationId || (r->flags & ~readFlags) || r->resetOcBeforeApply ||
            r->applyOrigin || (!sharedSnapshotSelect && (r->profileSource || r->profileSlot)) ||
            r->startupMode || r->updateAutoCheck || r->updateIntervalSeconds ||
            anyPrecondition) {
            return "read-only command carries mutation fields";
        }
    }
    // One route rule for every command (service_gpu_route.h).
    if (r->targetGpu.valid && !service_command_accepts_target(r->command))
        return r->command == SERVICE_CMD_GET_STARTUP_POLICY
            ? "startup policy query carries a target GPU"
            : "machine-wide command carries a target GPU";
    return nullptr;
}

static inline bool validate_service_request_for_ipc(ServiceRequest* r) {
    if (service_request_reject_reason(r) != nullptr) return false;
    validate_gpu_adapter_info_for_ipc(&r->targetGpu);
    if (r->command != SERVICE_CMD_CAPTURE_CURRENT) validate_desired_settings_for_ipc(&r->desired);
    return true;
}

static inline bool service_snapshot_bool_fields_valid(
    const ServiceSnapshot* snapshot) {
    if (!snapshot) return false;
    const gc_bool8* flags[] = {
        &snapshot->initialized, &snapshot->loaded, &snapshot->fanSupported,
        &snapshot->fanRangeKnown, &snapshot->fanIsAuto,
        &snapshot->fanCurveRuntimeActive, &snapshot->fanFixedRuntimeActive,
        &snapshot->gpuOffsetRangeKnown, &snapshot->memOffsetRangeKnown,
        &snapshot->curveOffsetRangeKnown, &snapshot->gpuTemperatureValid,
        &snapshot->vfReadSupported, &snapshot->vfWriteSupported,
        &snapshot->vfBestGuess, &snapshot->hasLock,
        &snapshot->lockTracksAnchor,
        &snapshot->selectedAdapterOrdinalFallback,
        &snapshot->lastApplyUsedGpuOffset, &snapshot->serviceInRecovery,
        &snapshot->serviceReapplyInProgress,
        &snapshot->health.vfSnapshotFresh,
        &snapshot->health.recoveryAttempted,
        &snapshot->health.recoverySucceeded,
        &snapshot->autoApplyFailure.coreRecovered,
    };
    for (const gc_bool8* flag : flags)
        if (*flag > 1) return false;
    for (unsigned int i = 0; i < snapshot->adapterCount &&
            i < MAX_GPU_ADAPTERS; ++i) {
        const GpuAdapterInfo& gpu = snapshot->adapters[i];
        if (gpu.valid > 1 || gpu.pciInfoValid > 1 ||
            gpu.vfReadSupported > 1 || gpu.vfWriteSupported > 1 ||
            gpu.vfBestGuess > 1) return false;
    }
    return fan_curve_wire_flags_valid(&snapshot->activeFanCurve);
}

static inline bool service_control_bool_fields_valid(
    const ControlState* control) {
    if (!control || control->valid > 1 || control->hasGpuOffset > 1 ||
        control->gpuOffsetReadbackValid > 1 ||
        control->hasMemOffset > 1 || control->memOffsetReadbackValid > 1 ||
        control->hasPowerLimit > 1 || control->powerLimitReadbackValid > 1 ||
        control->hasFan > 1 || control->fanPolicyReadbackValid > 1 ||
        control->fanTargetReadbackValid > 1) return false;
    return fan_curve_wire_flags_valid(&control->fanCurve);
}

// Canonicalize every boolean and bounded field a published snapshot carries.
//
// Moved here from service_protocol.h (2026-08-14) when the v19 updater pushed
// that file past its size limit; a snapshot validator belongs next to the
// request, envelope and response rules rather than the wire declaration.
static inline void validate_service_snapshot_for_ipc(ServiceSnapshot* s) {
    if (!s) return;
    canonicalize_gc_bool8(&s->initialized);
    canonicalize_gc_bool8(&s->loaded);
    canonicalize_gc_bool8(&s->fanSupported);
    canonicalize_gc_bool8(&s->fanRangeKnown);
    canonicalize_gc_bool8(&s->fanIsAuto);
    canonicalize_gc_bool8(&s->fanCurveRuntimeActive);
    canonicalize_gc_bool8(&s->fanFixedRuntimeActive);
    canonicalize_gc_bool8(&s->gpuOffsetRangeKnown);
    canonicalize_gc_bool8(&s->memOffsetRangeKnown);
    canonicalize_gc_bool8(&s->curveOffsetRangeKnown);
    canonicalize_gc_bool8(&s->gpuTemperatureValid);
    canonicalize_gc_bool8(&s->vfReadSupported);
    canonicalize_gc_bool8(&s->vfWriteSupported);
    canonicalize_gc_bool8(&s->vfBestGuess);
    canonicalize_gc_bool8(&s->hasLock);
    canonicalize_gc_bool8(&s->lockTracksAnchor);
    canonicalize_gc_bool8(&s->selectedAdapterOrdinalFallback);
    canonicalize_gc_bool8(&s->lastApplyUsedGpuOffset);
    canonicalize_gc_bool8(&s->serviceInRecovery);
    canonicalize_gc_bool8(&s->serviceReapplyInProgress);
    canonicalize_gc_bool8(&s->health.vfSnapshotFresh);
    canonicalize_gc_bool8(&s->health.recoveryAttempted);
    canonicalize_gc_bool8(&s->health.recoverySucceeded);
    if (s->activeProfileSource > SERVICE_PROFILE_SOURCE_AD_HOC) {
        s->activeProfileSource = SERVICE_PROFILE_SOURCE_NONE;
        s->activeProfileSlot = 0;
    }
    if (s->activeProfileSlot > 255u) s->activeProfileSlot = 0;
    if (s->lastLifecycleTrigger > SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY) {
        s->lastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
    }
    if (s->lastLifecycleResult > SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE) {
        s->lastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NONE;
    }
    if (s->autoRestoreLockoutReason > SERVICE_AUTO_RESTORE_LOCKOUT_MAX) {
        s->autoRestoreLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED;
    }
    // v29 failure record: an out-of-range trigger voids the whole record (its
    // text would be attributed to nothing), and the detail is always a string.
    canonicalize_gc_bool8(&s->autoApplyFailure.coreRecovered);
    if (s->autoApplyFailure.trigger > SERVICE_LIFECYCLE_TRIGGER_DAEMON_START) {
        s->autoApplyFailure = ServiceAutoApplyFailure{};
    }
    for (gc_u8& reservedByte : s->autoApplyFailure.reserved) reservedByte = 0;
    s->autoApplyFailure.detail[sizeof(s->autoApplyFailure.detail) - 1] = '\0';
    if (!service_fan_fault_wire_valid(&s->fanFault)) s->fanFault = ServiceFanFault{};  // v39: void, never misattribute
    if (!service_live_sensors_wire_valid(&s->liveSensors)) s->liveSensors = ServiceLiveSensors{};  // v40: unread, never 0
    if (!service_vf_tail_floor_wire_valid(&s->vfTailFloor)) s->vfTailFloor = ServiceVfTailFloor{};  // v41: nothing measured
    if (s->adapterCount > MAX_GPU_ADAPTERS) s->adapterCount = MAX_GPU_ADAPTERS;
    if (s->selectedAdapterIndex >= MAX_GPU_ADAPTERS) s->selectedAdapterIndex = 0;
    for (unsigned int i = 0; i < s->adapterCount && i < MAX_GPU_ADAPTERS; i++) {
        validate_gpu_adapter_info_for_ipc(&s->adapters[i]);
    }
    validate_fan_curve_flags_for_ipc(&s->activeFanCurve);
}

static inline bool validate_service_state_envelope_for_ipc(
    ServiceStateEnvelope* state, ServiceSnapshot* snapshot,
    DesiredSettings* desired, ControlState* controlState) {
    if (!state || !snapshot || !desired || !controlState) return false;
    if (state->activeDesiredValid > 1 ||
        state->startupPolicyMode >= SERVICE_STARTUP_POLICY_MODE_COUNT ||
        state->startupPolicySlot > (gc_u32)CONFIG_NUM_SLOTS ||
        // A published slot is meaningful only for the PROFILE mode; anything
        // else reporting one is an incoherent envelope, not a benign extra.
        ((state->startupPolicyMode == SERVICE_STARTUP_POLICY_PROFILE) !=
         (state->startupPolicySlot != 0)) ||
        !service_snapshot_bool_fields_valid(snapshot) ||
        !service_desired_bool_fields_valid(desired) ||
        !service_control_bool_fields_valid(controlState)) return false;
    for (unsigned int i = 0; i < sizeof(state->reservedBool); ++i)
        if (state->reservedBool[i] != 0) return false;
    if (state->reservedEnvelope != 0 ||
        (state->unverifiedDomains & ~(gc_u32)SERVICE_MUTATION_DOMAIN_ALL) != 0) return false;
    if (snapshot->adapterCount > MAX_GPU_ADAPTERS ||
        snapshot->numPopulated < 0 || snapshot->numPopulated > VF_NUM_POINTS ||
        snapshot->fanCount > MAX_GPU_FANS ||
        (snapshot->adapterCount > 0 &&
         snapshot->selectedAdapterIndex >= snapshot->adapterCount) ||
        snapshot->gpuFamily < GPU_FAMILY_UNKNOWN ||
        snapshot->gpuFamily > GPU_FAMILY_BLACKWELL ||
        snapshot->lockMode < LOCK_MODE_NONE ||
        snapshot->lockMode > LOCK_MODE_HARD ||
        snapshot->activeFanMode < FAN_MODE_AUTO ||
        snapshot->activeFanMode > FAN_MODE_CURVE ||
        snapshot->activeProfileSource > SERVICE_PROFILE_SOURCE_AD_HOC ||
        snapshot->activeProfileSlot > 255u ||
        snapshot->lastLifecycleTrigger >
            SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY ||
        snapshot->lastLifecycleResult > SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE ||
        snapshot->autoRestoreLockoutReason >
            SERVICE_AUTO_RESTORE_LOCKOUT_MAX ||
        snapshot->health.reason > SERVICE_GPU_HEALTH_STATE_UNCERTAIN ||
        service_adapter_summaries_reject_reason(snapshot->adapterSummaries, snapshot->adapterCount,
            snapshot->selectedAdapterIndex, state->gpuPhase, snapshot->health.reason) ||
        snapshot->health.architectureSource >
            SERVICE_GPU_ARCH_SOURCE_FUTURE_GUESS ||
        (snapshot->health.availableMutationDomains &
            ~SERVICE_MUTATION_DOMAIN_ALL) != 0 ||
        snapshot->health.capabilityMemoryTopology >
            SERVICE_GPU_MEMORY_TOPOLOGY_MAX ||
        (snapshot->health.capabilityDomainsPacked &
            ~SERVICE_GPU_CAPABILITY_PACKED_MASK) != 0 ||
        !service_wire_string_is_terminated(snapshot->health.detail,
            (unsigned int)sizeof(snapshot->health.detail)) ||
        !service_wire_string_is_terminated(snapshot->gpuName,
            (unsigned int)sizeof(snapshot->gpuName)) ||
        !service_wire_string_is_terminated(snapshot->ownerUser,
            (unsigned int)sizeof(snapshot->ownerUser)) ||
        !service_auto_apply_failure_wire_valid(&snapshot->autoApplyFailure) ||
        !service_fan_fault_wire_valid(&snapshot->fanFault)) return false;
    if (!service_live_sensors_wire_valid(&snapshot->liveSensors)) return false;  // v40
    if (!service_vf_tail_floor_wire_valid(&snapshot->vfTailFloor)) return false;  // v41
    for (unsigned int i = 0; i < snapshot->adapterCount; ++i) {
        if (!service_wire_string_is_terminated(snapshot->adapters[i].name,
                (unsigned int)sizeof(snapshot->adapters[i].name)) ||
            snapshot->adapters[i].family < GPU_FAMILY_UNKNOWN ||
            snapshot->adapters[i].family > GPU_FAMILY_BLACKWELL) return false;
    }
    if ((controlState->hasFan &&
         (controlState->fanMode < FAN_MODE_AUTO ||
          controlState->fanMode > FAN_MODE_CURVE ||
          controlState->fanFixedPercent < 0 ||
          controlState->fanFixedPercent > 100 ||
          controlState->fanCurrentPercent < 0 ||
          controlState->fanCurrentPercent > 100))) return false;
    canonicalize_gc_bool8(&state->activeDesiredValid);
    validate_service_snapshot_for_ipc(snapshot);
    validate_desired_settings_for_ipc(desired);
    validate_control_state_for_ipc(controlState);
    if (state->gpuPhase > SERVICE_GPU_PHASE_DEGRADED) return false;
    if ((state->validSections & ~SERVICE_STATE_SECTION_ALL) != 0) return false;
    if (state->serviceInstanceId == 0 || state->stateRevision == 0 ||
        state->gpuGeneration == 0) return false;
    if (state->gpuPhase == SERVICE_GPU_PHASE_READY &&
        (state->validSections & SERVICE_STATE_SECTION_READY_REQUIRED) !=
            SERVICE_STATE_SECTION_READY_REQUIRED) return false;
    if (state->gpuPhase == SERVICE_GPU_PHASE_READY &&
        (!snapshot->initialized || !snapshot->loaded ||
         snapshot->numPopulated <= 0)) return false;
    if ((state->validSections & SERVICE_STATE_SECTION_CURVE_TOPOLOGY) != 0 &&
        state->topologySignature == 0) return false;
    if ((state->validSections & SERVICE_STATE_SECTION_CURVE_TOPOLOGY) == 0 &&
        state->topologySignature != 0) return false;
    if (state->activeDesiredValid &&
        (state->validSections & SERVICE_STATE_SECTION_ACTIVE_INTENT) == 0)
        return false;
    if ((state->validSections & SERVICE_STATE_SECTION_APPLIED_CONTROLS) != 0 &&
        !controlState->valid) return false;
    if ((state->validSections & SERVICE_STATE_SECTION_ADAPTER_IDENTITY) != 0 &&
        (snapshot->adapterCount == 0 ||
         !snapshot->adapters[snapshot->selectedAdapterIndex].valid))
        return false;
    if ((state->validSections & SERVICE_STATE_SECTION_CURVE_TOPOLOGY) != 0) {
        int populated = 0;
        for (int i = 0; i < VF_NUM_POINTS; ++i)
            if (snapshot->curve[i].freq_kHz != 0) ++populated;
        if (populated != snapshot->numPopulated || populated == 0 ||
            state->topologySignature !=
                service_snapshot_topology_signature(snapshot)) return false;
    }
    return true;
}

// Check arrays of scalar wire fields without inspecting the padding between
// fields in their enclosing structures. Padding is not part of the payload's
// meaning and may be indeterminate after ordinary C++ member initialization.
template <typename T, size_t N>
static inline bool service_scalar_array_is_zero(const T (&values)[N]) {
    for (size_t i = 0; i < N; ++i)
        if (values[i] != 0) return false;
    return true;
}

#define GC_SERVICE_PROTOCOL_REQUIRE_ZERO(value) \
    do { if ((value) != 0) return false; } while (0)

static inline bool service_fan_curve_config_is_zero(
    const FanCurveConfig& curve) {
    for (size_t i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
        if (curve.points[i].enabled != 0 ||
            curve.points[i].temperatureC != 0 ||
            curve.points[i].fanPercent != 0) return false;
    }
    return curve.pollIntervalMs == 0 && curve.hysteresisC == 0 &&
        curve.zeroRpmEnabled == 0 && curve.zeroRpmHysteresisC == 0 &&
        service_scalar_array_is_zero(curve.zeroRpmReserved);
}

static inline bool service_gpu_adapter_info_is_zero(
    const GpuAdapterInfo& adapter) {
    return adapter.valid == 0 && adapter.pciInfoValid == 0 &&
        adapter.vfReadSupported == 0 && adapter.vfWriteSupported == 0 &&
        adapter.vfBestGuess == 0 && adapter.nvapiIndex == 0 &&
        adapter.nvmlIndex == 0 && adapter.deviceId == 0 &&
        adapter.subSystemId == 0 && adapter.pciRevisionId == 0 &&
        adapter.extDeviceId == 0 && adapter.pciDomain == 0 &&
        adapter.pciBus == 0 && adapter.pciDevice == 0 &&
        adapter.pciFunction == 0 && adapter.family == 0 &&
        service_scalar_array_is_zero(adapter.name);
}

static inline bool service_desired_settings_is_zero(
    const DesiredSettings& desired) {
    if (!service_scalar_array_is_zero(desired.hasCurvePoint) ||
        !service_scalar_array_is_zero(desired.curvePointMHz) ||
        !service_scalar_array_is_zero(desired.curvePointFromGpuOffset) ||
        !service_scalar_array_is_zero(desired.curvePointCaptured) ||
        !service_scalar_array_is_zero(desired.curvePointCapturedOffsetHz))
        return false;
    return desired_authoring_is_zero(desired.authoring) &&
        desired.memOffsetPrecise == 0 && desired.powerLimitRatio == 0 &&
        desired.memOffsetSurface == 0 && desired.memOffsetHz == 0 &&
        desired.powerRatioNumerator == 0 && desired.powerRatioDenominator == 0 &&
        desired.applicationScope == 0 && desired.hasLock == 0 && desired.lockCi == 0 &&
        desired.lockMHz == 0 && desired.lockMode == 0 &&
        desired.lockTracksAnchor == 0 && desired.hasGpuOffset == 0 &&
        desired.gpuOffsetMHz == 0 && desired.gpuOffsetExcludeLowCount == 0 &&
        desired.hasMemOffset == 0 && desired.memOffsetMHz == 0 &&
        desired.hasPowerLimit == 0 && desired.powerLimitPct == 0 &&
        desired.hasFan == 0 && desired.fanAuto == 0 && desired.fanMode == 0 &&
        desired.fanPercent == 0 &&
        service_fan_curve_config_is_zero(desired.fanCurve) &&
        desired.resetOcBeforeApply == 0 &&
        desired.hasXbarOffsetKhz == 0 && desired.xbarOffsetKhz == 0 &&
        desired.hasXbarMsvddOffsetUv == 0 &&
        desired.xbarMsvddOffsetUv == 0 &&
        desired.hasSysClkOffsetKhz == 0 && desired.sysClkOffsetKhz == 0 &&
        desired.hasVideoClkOffsetKhz == 0 &&
        desired.videoClkOffsetKhz == 0;
}

static inline bool service_control_state_is_zero(const ControlState& controls) {
    return controls.valid == 0 && controls.hasGpuOffset == 0 &&
        controls.gpuOffsetReadbackValid == 0 && controls.gpuOffsetMHz == 0 &&
        controls.gpuOffsetExcludeLowCount == 0 &&
        controls.hasMemOffset == 0 && controls.memOffsetReadbackValid == 0 &&
        controls.memOffsetMHz == 0 && controls.hasPowerLimit == 0 &&
        controls.powerLimitReadbackValid == 0 && controls.powerLimitPct == 0 &&
        controls.hasFan == 0 && controls.fanPolicyReadbackValid == 0 &&
        controls.fanTargetReadbackValid == 0 && controls.fanMode == 0 &&
        controls.fanFixedPercent == 0 && controls.fanCurrentPercent == 0 &&
        controls.fanCurrentTemperatureC == 0 &&
        service_fan_curve_config_is_zero(controls.fanCurve) &&
        controls.hasXbarOffset == 0 && controls.xbarOffsetReadbackValid == 0 &&
        controls.xbarOffsetKhz == 0 && controls.hasXbarMsvddOffset == 0 &&
        controls.xbarMsvddOffsetReadbackValid == 0 &&
        controls.xbarMsvddOffsetUv == 0 && controls.hasSysClkOffset == 0 &&
        controls.sysClkOffsetReadbackValid == 0 && controls.sysClkOffsetKhz == 0 &&
        controls.hasVideoClkOffset == 0 &&
        controls.videoClkOffsetReadbackValid == 0 &&
        controls.videoClkOffsetKhz == 0;
}

static inline bool service_gpu_health_is_zero(const ServiceGpuHealth& health) {
    return health.reason == 0 && health.driverStatus == 0 &&
        health.architectureSource == 0 &&
        health.availableMutationDomains == 0 &&
        health.vfSnapshotFresh == 0 && health.recoveryAttempted == 0 &&
        health.recoverySucceeded == 0 && health.capabilityMemoryTopology == 0 &&
        health.capabilityDomainsPacked == 0 &&
        service_scalar_array_is_zero(health.detail);
}

static inline bool service_snapshot_is_zero(const ServiceSnapshot& snapshot) {
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.initialized);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.loaded);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanRangeKnown);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanIsAuto);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanCurveRuntimeActive);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanFixedRuntimeActive);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuOffsetRangeKnown);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.memOffsetRangeKnown);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.curveOffsetRangeKnown);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuTemperatureValid);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.vfReadSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.vfWriteSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.vfBestGuess);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.hasLock);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lockCi);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lockMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lockMode);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lockTracksAnchor);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.adapterCount);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.selectedAdapterIndex);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.selectedAdapterOrdinalFallback);
    for (size_t i = 0; i < MAX_GPU_ADAPTERS; ++i)
        if (!service_gpu_adapter_info_is_zero(snapshot.adapters[i])) return false;
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuFamily);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.numPopulated);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuClockOffsetkHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.memClockOffsetkHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuClockOffsetMinMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuClockOffsetMaxMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.memOffsetMinMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.memOffsetMaxMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.curveOffsetMinkHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.curveOffsetMaxkHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.powerLimitPct);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.powerLimitDefaultmW);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.powerLimitCurrentmW);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.powerLimitMinmW);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.powerLimitMaxmW);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.appliedGpuOffsetMHz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.appliedGpuOffsetExcludeLowCount);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lastApplyUsedGpuOffset);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.activeFanMode);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.activeFanFixedPercent);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.gpuTemperatureC);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanCount);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanMinPct);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.fanMaxPct);
    if (!service_scalar_array_is_zero(snapshot.fanPercent) ||
        !service_scalar_array_is_zero(snapshot.fanTargetPercent) ||
        !service_scalar_array_is_zero(snapshot.fanRpm) ||
        !service_scalar_array_is_zero(snapshot.fanPolicy) ||
        !service_scalar_array_is_zero(snapshot.fanControlSignal) ||
        !service_scalar_array_is_zero(snapshot.fanTargetMask)) return false;
    for (size_t i = 0; i < VF_NUM_POINTS; ++i) {
        if (snapshot.curve[i].freq_kHz != 0 ||
            snapshot.curve[i].volt_uV != 0 || snapshot.freqOffsets[i] != 0)
            return false;
    }
    if (!service_fan_curve_config_is_zero(snapshot.activeFanCurve) ||
        !service_scalar_array_is_zero(snapshot.gpuName) ||
        !service_scalar_array_is_zero(snapshot.ownerUser)) return false;
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.ownerSessionId);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.ownerUtcMs);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.serviceInRecovery);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lastRecoveryTickMs);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.serviceReapplyInProgress);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.activeProfileSource);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.activeProfileSlot);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lastLifecycleTrigger);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.lastLifecycleResult);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.autoRestoreLockoutReason);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarOffsetReadbackValid);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarOffsetKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarMsvddOffsetReadbackValid);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarMsvddOffsetUv);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarMeasuredClockKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.xbarMeasuredVoltageUv);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.sysClkSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.sysClkOffsetReadbackValid);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.sysClkOffsetKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.sysClkMeasuredClockKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.videoClkSupported);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.videoClkOffsetReadbackValid);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.videoClkOffsetKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.videoClkMeasuredClockKhz);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.autoApplyFailure.trigger);
    GC_SERVICE_PROTOCOL_REQUIRE_ZERO(snapshot.autoApplyFailure.coreRecovered);
    if (!service_scalar_array_is_zero(snapshot.autoApplyFailure.reserved) ||
        !service_scalar_array_is_zero(snapshot.autoApplyFailure.detail)) return false;
    if (!service_fan_fault_is_zero(snapshot.fanFault)) return false;
    if (!service_live_sensors_is_zero(snapshot.liveSensors)) return false;
    if (!service_vf_tail_floor_is_zero(snapshot.vfTailFloor)) return false;
    if (!service_adapter_summaries_are_zero(snapshot.adapterSummaries)) return false;
    return service_gpu_health_is_zero(snapshot.health);
}

static inline bool service_state_envelope_is_zero(
    const ServiceStateEnvelope& state) {
    return state.serviceInstanceId == 0 && state.stateRevision == 0 &&
        state.gpuGeneration == 0 && state.topologySignature == 0 &&
        state.gpuPhase == 0 && state.validSections == 0 &&
        state.startupPolicyMode == 0 && state.startupPolicySlot == 0 &&
        state.activeDesiredValid == 0 && state.controlRevision == 0 &&
        state.unverifiedDomains == 0 && state.reservedEnvelope == 0 &&
        service_scalar_array_is_zero(state.reservedBool);
}

#undef GC_SERVICE_PROTOCOL_REQUIRE_ZERO

// A refusal issued before the caller cleared the session/PID/integrity gates
// deliberately publishes no state: the pipe ACL admits every local user, and
// only an authorized caller receives authoritative state. Check every declared
// state field and reserved byte; compiler padding carries no payload meaning.
static inline bool service_response_payload_is_absent(
    const ServiceResponse* r) {
    return r &&
        service_state_envelope_is_zero(r->state) &&
        service_snapshot_is_zero(r->snapshot) &&
        service_desired_settings_is_zero(r->desired) &&
        service_control_state_is_zero(r->controlState) &&
        service_desired_settings_is_zero(r->startupProfile) &&
        r->startupProfileValid == 0 && r->startupTopologyBound == 0 &&
        service_scalar_array_is_zero(r->startupProfileReserved) &&
        hardware_capture_bytes_zero(&r->capture, sizeof(r->capture));
}

// The boot-apply snapshot is coherent or the response is damaged: the flag is
// a boolean, its settings pass the same field checks as any other wire
// DesiredSettings, and it may only be advertised while the published policy
// actually is `profile N`.  Without that last rule a client could be handed a
// snapshot for a policy that no longer boots anything.
static inline bool service_response_startup_profile_is_coherent(
    const ServiceResponse* r) {
    if (!r) return false;
    if (r->startupProfileValid > 1 || r->startupTopologyBound > 1) return false;
    if (r->startupTopologyBound && (!r->startupProfileValid || !r->snapshot.loaded ||
        !r->state.topologySignature || !(r->state.validSections & SERVICE_STATE_SECTION_ADAPTER_IDENTITY) ||
        !(r->state.validSections & SERVICE_STATE_SECTION_CURVE_TOPOLOGY))) return false;
    for (unsigned int i = 0; i < sizeof(r->startupProfileReserved); ++i)
        if (r->startupProfileReserved[i] != 0) return false;
    if (!r->startupProfileValid)
        return service_desired_settings_is_zero(r->startupProfile);
    return r->state.startupPolicyMode == SERVICE_STARTUP_POLICY_PROFILE &&
        r->state.startupPolicySlot != 0 &&
        service_desired_bool_fields_valid(&r->startupProfile);
}

static inline bool validate_service_response_for_ipc(ServiceResponse* r) {
    if (!r) return false;
    if (r->magic != SERVICE_PROTOCOL_MAGIC ||
        r->version != SERVICE_PROTOCOL_VERSION ||
        r->status > SERVICE_STATUS_STALE_STATE ||
        r->operationState > SERVICE_OPERATION_OUTCOME_UNKNOWN ||
        // Range AND agreement with `status` in one check: a severity that
        // disagrees is not a lesser answer to trust selectively, it means the
        // two fields describe different operations.  Checked before the
        // payload-free refusal shortcut below so it covers every response,
        // including one that carries no state at all.
        !service_outcome_severity_matches_status(r->status,
            r->outcomeSeverity) ||
        r->outcomeSeverityReserved != 0 ||
        !service_wire_string_is_terminated(r->serviceVersion,
            (unsigned int)sizeof(r->serviceVersion)) ||
        !service_wire_string_is_terminated(r->message,
            (unsigned int)sizeof(r->message))) return false;
    if (!validate_service_update_state_for_ipc(&r->update) ||
        !hardware_capture_observation_valid(r->capture)) return false;
    // A refusal that publishes no state at all is the service's answer, not a
    // damaged one.  Rejecting it here is what turned every protocol-level and
    // authorization-level refusal into "Service response contains an invalid
    // state envelope" on the client, hiding the actual reason and downgrading
    // a definitive refusal into an unknown-outcome transport failure.  A
    // successful response must still carry a coherent envelope.
    if (r->status != SERVICE_STATUS_OK && service_response_payload_is_absent(r))
        return true;
    if (!validate_service_state_envelope_for_ipc(
            &r->state, &r->snapshot, &r->desired, &r->controlState))
        return false;
    // Checked after the envelope because its coherence rule reads the published
    // policy mode out of that envelope.
    if (!service_response_startup_profile_is_coherent(r)) return false;
    if (r->capture.valid && (r->status != SERVICE_STATUS_OK ||
        r->capture.gpuGeneration != r->state.gpuGeneration)) return false;
    if (r->startupProfileValid)
        validate_desired_settings_for_ipc(&r->startupProfile);
    return true;
}

#endif // GREEN_CURVE_SERVICE_PROTOCOL_VALIDATION_H
