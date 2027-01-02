// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included inside linux_tui_actions.cpp's anonymous namespace.

// What the GPU itself says about the controls of `domains`.
static void desired_from_controls(const ControlState& controls, gc_u32 domains, DesiredSettings* desired) {
    if (!controls.valid) return;
    if (domains & SERVICE_MUTATION_DOMAIN_GPU_OFFSET) {
        desired->hasGpuOffset = controls.hasGpuOffset;
        desired->gpuOffsetMHz = controls.gpuOffsetMHz;
        desired->gpuOffsetExcludeLowCount = controls.gpuOffsetExcludeLowCount;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) {
        desired->hasMemOffset = controls.hasMemOffset;
        desired->memOffsetMHz = controls.memOffsetMHz;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_POWER) {
        desired->hasPowerLimit = controls.hasPowerLimit;
        desired->powerLimitPct = controls.powerLimitPct;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_FAN) {
        desired->hasFan = controls.hasFan;
        desired->fanMode = controls.fanMode;
        desired->fanAuto = controls.fanMode == FAN_MODE_AUTO;
        desired->fanPercent = controls.fanFixedPercent;
        desired->fanCurve = controls.fanCurve;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_XBAR) {
        desired->hasXbarOffsetKhz = controls.hasXbarOffset;
        desired->xbarOffsetKhz = controls.xbarOffsetKhz;
        desired->hasXbarMsvddOffsetUv = controls.hasXbarMsvddOffset;
        desired->xbarMsvddOffsetUv = controls.xbarMsvddOffsetUv;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_SYS_CLK) {
        desired->hasSysClkOffsetKhz = controls.hasSysClkOffset;
        desired->sysClkOffsetKhz = controls.sysClkOffsetKhz;
    }
    if (domains & SERVICE_MUTATION_DOMAIN_VIDEO_CLK) {
        desired->hasVideoClkOffsetKhz = controls.hasVideoClkOffset;
        desired->videoClkOffsetKhz = controls.videoClkOffsetKhz;
    }
}

// The wanted settings the GPU does not run.  All unconfirmed ones after a resume
// that restored nothing.  After a failed write the daemon put the previous settings
// back as far as it could, so there only what the readback contradicts is missing.
gc_u32 tui_domains_not_in_force(const ServiceResponse& response) {
    if (!response.state.activeDesiredValid || !response.state.unverifiedDomains) return 0u;
    if (response.state.gpuPhase == SERVICE_GPU_PHASE_READY) return response.state.unverifiedDomains;
    return response.state.unverifiedDomains & compare_intent_to_readback(&response).divergedDomains;
}

void desired_from_live_response(const ServiceResponse& response,
                                DesiredSettings* desired) {
    if (response.state.activeDesiredValid) {
        // Shown as active, a missing setting would come back unseen with any other edit.
        const gc_u32 lost = tui_domains_not_in_force(response);
        *desired = intent_in_force(response.desired, lost);
        // Never keep UPDATE_INCLUDED after stripping lost graphics intent, or a
        // later Power/Mem edit would merge back the hidden curve points and lock.
        if ((lost & UNVERIFIED_GRAPHICS_DOMAINS) != 0 &&
            desired_application_scope_kind(desired->applicationScope) == DESIRED_SCOPE_UPDATE_INCLUDED) {
            desired->applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
        }
        desired_from_controls(response.controlState, lost, desired);
    } else {
        initialize_desired_settings_defaults(desired);
        desired_from_controls(response.controlState, ~(gc_u32)0, desired);
    }
    normalize_desired_settings_for_ui(desired);
    // An emergency hold has no active fan setting; show what the fan does.
    if (fan_recovery_hold_published(response.snapshot.fanFault)) {
        const int held = response.snapshot.activeFanFixedPercent;
        desired->hasFan = true;
        desired->fanAuto = false;
        desired->fanMode = FAN_MODE_FIXED;
        desired->fanPercent = held > 0 ? held : response.controlState.fanFixedPercent;
    }
    service_project_desired_to_available_domains(desired,
        response.snapshot.health.availableMutationDomains);
}
