// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_tui_mutation_actions.cpp -- the TUI actions that change something
// outside the editor: the GPU (Apply/Reset), startup snapshots after profile
// writes, and the live exports written to disk.
//
// Split out of linux_tui_actions.cpp for the source-size ratchet, along the
// seam that already existed: everything before it edits a draft in memory,
// everything here leaves the process.  That is also why the outcome wording
// lives here -- an Apply whose outcome could not be read back is reported as
// UNKNOWN, never as failed, because the write may well have committed.
//
// Included inside linux_tui_actions.cpp's anonymous namespace; do not compile
// separately.

// A refused or failed mutation: show the state it left first, then say why.  A
// fan failure that this refresh announced is about cooling and stays visible.
static void tui_report_mutation_failure(TuiState* state, const char* fallback, const char* detail,
                                       const ServiceResponse& response) {
    const gc_u32 faultBefore = state->service.snapshot.fanFault.serial;
    const bool refreshed = tui_refresh_service(state, false);
    const TuiDraftRebase rebase = state->lastRebase;
    if (refreshed && state->service.snapshot.fanFault.serial != faultBefore &&
        fan_recovery_hold_published(state->service.snapshot.fanFault)) {
        linux_debug_logf("tui-apply: %s: %s", fallback, detail ? detail : "");
        return;
    }
    // Only a request the daemon refused as outdated is known to have written nothing.
    // The settings can also have moved because this very one failed half-way.
    if (response.status == SERVICE_STATUS_STALE_STATE && (rebase.moved || rebase.conflicts)) {
        const std::string merged = state->status;
        snprintf(state->status, sizeof(state->status), "%s: nothing was written. %s",
                 fallback, merged.c_str());
        return;
    }
    set_daemon_failure(state, fallback, detail);
}

void apply_to_gpu(TuiState* state) {
    if (!state->serviceOnline) {
        snprintf(state->status, sizeof(state->status),
                 "Apply blocked: daemon is offline");
        return;
    }
    if (!tui_configured_gpu_allows_write(state, "Apply")) return;
    if (!state->draftAttached ||
        !linux_tui_draft_binding_matches(&state->draftBinding,
                                         &state->service,
                                         &state->desired)) {
        state->draftAttached = false;
        snprintf(state->status, sizeof(state->status),
                 "Apply blocked: this draft is detached from the current daemon/GPU generation; reload or restage it after review");
        return;
    }
    DesiredSettings normalized = state->desired;
    if (normalized.hasFan && normalized.fanMode == FAN_MODE_CURVE)
        fan_curve_normalize(&normalized.fanCurve);
    if (linux_tui_prepare_apply_request(state->loadedProfile, &state->acceptedDesired, &normalized)) {
        linux_debug_logf("tui-apply: prepared replacement loadedProfile=%d scope=%u reset=%d",
            state->loadedProfile ? 1 : 0, (unsigned)normalized.applicationScope,
            normalized.resetOcBeforeApply ? 1 : 0);
    }
    // A failed write can have left any offset behind.  Build the graphics
    // settings from the stock curve so this Apply confirms all of it.
    const gc_u32 graphics = SERVICE_MUTATION_DOMAIN_GPU_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE |
                            SERVICE_MUTATION_DOMAIN_LOCK;
    if (normalized.applicationScope == DESIRED_SCOPE_LEGACY && !normalized.resetOcBeforeApply &&
        (state->service.state.unverifiedDomains & graphics) != 0 &&
        (service_desired_mutation_domains(&normalized) & graphics) != 0) {
        // Asking for what this GPU cannot do would only block the Apply here.
        const bool canReset = (state->service.snapshot.health.availableMutationDomains &
            SERVICE_MUTATION_DOMAIN_RESET_BASELINE) != 0;
        normalized.resetOcBeforeApply = canReset;
        linux_debug_logf("tui-apply: unconfirmed graphics settings (0x%x); %s",
                         (unsigned)state->service.state.unverifiedDomains,
                         canReset ? "rebuilding from stock" : "no baseline reset on this GPU, applying over them");
    } else if (!state->loadedProfile &&
               desired_application_scope_kind(normalized.applicationScope) == DESIRED_SCOPE_UPDATE_INCLUDED &&
               (state->service.state.unverifiedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) != 0 &&
               (service_desired_mutation_domains(&normalized) & graphics) != 0) {
        // unverified_after_apply() preserves VF_CURVE uncertainty on
        // UPDATE_INCLUDED; promote a full editor graphics Apply to replacement.
        normalized.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
        linux_debug_logf("tui-apply: unconfirmed VF curve (0x%x); promoting editor Apply to REPLACE_PROFILE",
                         (unsigned)state->service.state.unverifiedDomains);
    }
    const bool fanHeld = fan_recovery_prepare_request(state->fanChoice,
        state->service.snapshot.fanFault, &normalized);
    if (fanHeld)
        linux_debug_logf("tui-apply: fan left out; held at its emergency speed (serial=%u handback=%s)",
            (unsigned)state->service.snapshot.fanFault.serial,
            gc_fan_fault_handback_name(state->service.snapshot.fanFault.handback));
    gc_u32 requestedDomains = service_desired_mutation_domains(&normalized);
    gc_u32 missingDomains = service_snapshot_missing_mutation_domains(
        &normalized, &state->service.snapshot);
    if (service_snapshot_fan_request_disposition(&normalized, &state->service.snapshot) ==
            FAN_REQUEST_REFUSED_NO_FAN) {
        snprintf(state->status, sizeof(state->status),
            "Apply blocked before write: fan mode %s cannot be applied: %s",
            fan_request_mode_name(fan_request_effective_mode(
                normalized.fanMode, normalized.fanAuto != 0)),
            fan_request_refusal_text());
        linux_debug_logf("tui-apply: refused fan mode %d on a GPU without a controllable fan",
            normalized.fanMode);
        return;
    }
    if (requestedDomains == 0 || missingDomains != 0) {
        snprintf(state->status, sizeof(state->status),
            requestedDomains == 0
                ? (fanHeld ? "Apply blocked: the fan is held at its emergency speed; edit the fan, select Auto, or Reset"
                           : "Apply blocked: the draft contains no GPU mutation")
                : "Apply blocked before write: requested domains=0x%02x available=0x%02x missing=0x%02x",
            (unsigned int)requestedDomains,
            (unsigned int)state->service.snapshot.health.availableMutationDomains,
            (unsigned int)missingDomains);
        return;
    }
    char fanError[160] = {};
    if (normalized.hasFan && normalized.fanMode == FAN_MODE_CURVE &&
        !fan_curve_validate(&normalized.fanCurve, fanError, sizeof(fanError))) {
        set_daemon_failure(state, "Fan curve is invalid", fanError);
        return;
    }
    snprintf(state->status, sizeof(state->status), "Applying staged settings...");
    tui_render(state);
    ServiceResponse response = {};
    char result[512] = {};
    bool ok = linux_daemon_apply_checked(
        state->targetGpu.valid ? &state->targetGpu : nullptr,
        &normalized, true, &state->service.state, &response,
        result, sizeof(result), 0, state->fanChoice.chosen, state->fanChoice.holdSerial);
    if (!ok) {
        // An unrecovered operation is NOT a failed one.  The write may have
        // committed; reporting it as "Apply failed" with the draft still dirty
        // is what invited a duplicate hardware write with a fresh operation ID.
        // Refresh either way, so the user sees what the GPU actually holds.
        if (response.operationId != 0 &&
            response.operationState == SERVICE_OPERATION_OUTCOME_UNKNOWN) {
            tui_refresh_service(state, false);
            set_daemon_failure(state, "Apply outcome unknown", result);
            return;
        }
        // Even a refused or rolled-back Apply can have changed what the daemon
        // vouches for, so the next one must be based on a fresh answer.
        tui_report_mutation_failure(state, "Apply failed", result, response);
        return;
    }
    state->service = response;
    fan_recovery_choice_observe(&state->fanChoice, response.snapshot.fanFault, fan_recovery_authority(response.state));
    fan_recovery_choice_clear(&state->fanChoice);
    state->serviceOnline = true;
    desired_from_live_response(response, &state->desired);
    state->acceptedDesired = state->desired;
    bind_current_draft(state);
    state->dirty = false;
    state->loadedProfile = false;
    tui_slot_record_forget(&state->slotRecord);
    snprintf(state->status, sizeof(state->status), "%s%s%s",
             result[0] ? result : "Applied staged settings", fanHeld ? " • " : "",
             fanHeld ? fan_recovery_left_out_note(response.snapshot.fanFault) : "");
}

void reset_gpu(TuiState* state) {
    if (!state->serviceOnline) {
        snprintf(state->status, sizeof(state->status),
                 "Reset blocked: daemon is offline");
        return;
    }
    if (!tui_configured_gpu_allows_write(state, "Reset")) return;
    if (!linux_tui_reset_phase_allows_recovery(&state->service, &state->targetGpu)) {
        snprintf(state->status, sizeof(state->status),
                 "Reset blocked: GPU is not ready for Reset (phase=%s, reason=%s)",
                 linux_tui_gpu_phase_name(state->service.state.gpuPhase),
                 service_gpu_health_reason_name(state->service.snapshot.health.reason));
        return;
    }
    const ServiceSnapshot& snapshot = state->service.snapshot;
    GpuCapabilityProbe capability = {};
    gpu_capability_unpack_domains(&capability, snapshot.health.capabilityDomainsPacked,
        snapshot.health.capabilityMemoryTopology);
    const bool fanKnownAbsent = snapshot.fanCount == 0 &&
        gpu_capability_get(&capability, SERVICE_MUTATION_DOMAIN_FAN) == GPU_DOMAIN_CAP_ABSENT;
    if (!linux_tui_reset_domains_allow_attempt(&state->service, fanKnownAbsent)) {
        snprintf(state->status, sizeof(state->status),
                 "Reset blocked: core mutation domains unavailable (available=0x%02x required=0x%02x)",
                 (unsigned int)state->service.snapshot.health.availableMutationDomains,
                 linux_reset_required_mutation_domains(fanKnownAbsent));
        return;
    }
    snprintf(state->status, sizeof(state->status), "Resetting GPU controls...");
    tui_render(state);
    ServiceResponse response = {};
    char result[512] = {};
    bool ok = linux_daemon_reset_checked(
        state->targetGpu.valid ? &state->targetGpu : nullptr,
        &state->service.state, &response, result, sizeof(result));
    if (!ok) {
        // Same rule as Apply: an unrecovered outcome is unknown, not failed.
        if (response.operationId != 0 &&
            response.operationState == SERVICE_OPERATION_OUTCOME_UNKNOWN) {
            tui_refresh_service(state, false);
            set_daemon_failure(state, "Reset outcome unknown", result);
            return;
        }
        tui_report_mutation_failure(state, "GPU reset failed", result, response);
        return;
    }
    state->service = response;
    fan_recovery_choice_observe(&state->fanChoice, response.snapshot.fanFault, fan_recovery_authority(response.state));
    fan_recovery_choice_clear(&state->fanChoice);
    desired_from_live_response(response, &state->desired);
    state->acceptedDesired = state->desired;
    bind_current_draft(state);
    state->dirty = false;
    state->loadedProfile = false;
    tui_slot_record_detach(&state->slotRecord);
    snprintf(state->status, sizeof(state->status), "%s",
             result[0] ? result : "GPU reset to driver defaults");
}

// A profile write is only half the job while the daemon boot-applies that same
// slot: the daemon holds a snapshot of it and cannot read config.ini itself, so
// an un-pushed edit silently reverts at the next boot.  Called after every path
// that changes the *content* of a slot; it never re-binds the policy.
void sync_startup_snapshot_after_profile_write(TuiState* state, int slot,
                                               bool slotStillHasContent) {
    if (!state) return;
    LinuxStartupSyncResult sync = linux_startup_sync_after_profile_write(
        state->configPath, slot, slotStillHasContent, state->serviceOnline,
        state->serviceOnline ? state->service.state.startupPolicyMode
                             : (unsigned int)SERVICE_STARTUP_POLICY_RESTORE_LAST,
        state->serviceOnline ? state->service.state.startupPolicySlot : 0u);
    if (sync.action == STARTUP_SNAPSHOT_SYNC_NONE) return;
    size_t used = strlen(state->status);
    if (used + 1 < sizeof(state->status)) {
        snprintf(state->status + used, sizeof(state->status) - used, " • %s",
                 sync.message);
    }
    if (sync.action != STARTUP_SNAPSHOT_SYNC_UNREACHABLE) {
        tui_refresh_service(state, false);
        tui_refresh_startup_snapshot(state);
    }
}

void export_live(TuiState* state, bool json) {
    if (!state->serviceOnline) {
        snprintf(state->status, sizeof(state->status),
                 "Live export requires a daemon snapshot");
        return;
    }
    char path[LINUX_PATH_MAX] = {};
    const char* slash = strrchr(state->configPath, '/');
    int directoryLength = slash ? (int)(slash - state->configPath) : 0;
    if (directoryLength > 0) {
        snprintf(path, sizeof(path), "%.*s/%s", directoryLength,
                 state->configPath,
                 json ? "greencurve-live.json" : "greencurve-live.txt");
    } else {
        snprintf(path, sizeof(path), "%s",
                 json ? "greencurve-live.json" : "greencurve-live.txt");
    }
    FILE* file = fopen(path, "wb");
    if (!file) {
        snprintf(state->status, sizeof(state->status),
                 "Cannot create live export: %s", path);
        return;
    }
    if (json) print_linux_live_state_json(file, &state->service);
    else print_linux_live_state_text(file, &state->service);
    bool writeOk = !ferror(file);
    bool flushed = fflush(file) == 0;
    bool closed = fclose(file) == 0;
    bool ok = writeOk && flushed && closed;
    snprintf(state->status, sizeof(state->status), "%s: %s",
             ok ? "Live VF export written" : "Live VF export failed", path);
}
