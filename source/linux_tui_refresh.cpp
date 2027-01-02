// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_tui_actions.cpp; do not compile separately.
#include "linux_tui_capture_binding.h"
#include "live_sensor_strip.h"

static const GpuAdapterInfo* tui_shown_gpu(const TuiState* state) {
    return state->targetGpu.valid ? &state->targetGpu : nullptr;
}

static bool tui_refresh_from_daemon(TuiState* state, bool userRequested,
                                    const GpuAdapterInfo* requestedTarget,
                                    LinuxDaemonSendOutcome* outcomeOut,
                                    char* errorOut, size_t errorOutSize);

static LinuxTuiGpuAdoption tui_gpu_adoption_step(const TuiState* state) {
    const LinuxConfiguredGpu* gpu = &state->configuredGpu;
    return linux_tui_gpu_adoption(gpu, tui_shown_gpu(state),
        state->service.state.activeDesiredValid != 0, state->dirty,
        linux_tui_switch_refusal_matches(&state->switchRefusal, &gpu->target,
                                         &state->service));
}

static bool tui_gpu_adoption_blocks(LinuxTuiGpuAdoption step) {
    return step != LINUX_TUI_GPU_ADOPTION_NONE &&
           step != LINUX_TUI_GPU_ADOPTION_SWITCH;
}

// Both automatic adoption and an explicit selector step remember an answered
// refusal. Busy requests remain retryable on the next answered refresh.
static bool tui_switch_to_configured_gpu(TuiState* state, bool userRequested) {
    const GpuAdapterInfo target = state->configuredGpu.target;
    LinuxDaemonSendOutcome outcome = {};
    char error[192] = {};
    const bool refreshed = tui_refresh_from_daemon(state, userRequested,
        &target, &outcome, error, sizeof(error));
    if (!refreshed && outcome.answered) {
        state->switchRefusal = linux_tui_switch_refusal(&target, &state->service);
        snprintf(state->switchRefusalReason, sizeof(state->switchRefusalReason),
                 "%s", error[0] ? error : "no reason given");
        linux_debug_logf("tui: switch to the selected GPU refused: %s "
                         "(instance=%llu generation=%llu activeSettings=%d); "
                         "asked again when the daemon's state changes",
                         state->switchRefusalReason,
                         (unsigned long long)state->service.state.serviceInstanceId,
                         (unsigned long long)state->service.state.gpuGeneration,
                         state->service.state.activeDesiredValid ? 1 : 0);
    }
    return refreshed && state->targetGpu.valid &&
        linux_gpu_identity_matches(&target, &state->targetGpu);
}

// A daemon whose GPU backend did not come up publishes no adapters, so
// config.ini's GPU stays unchecked, and only a request that names a GPU makes
// it try the backend again.  Ask once per daemon instance (again after an
// explicit Refresh) with the stored record, then check the adapters it now
// publishes; writes still wait for that check.
static void tui_bring_up_daemon_backend(TuiState* state, bool userRequested) {
    LinuxConfiguredGpu* gpu = &state->configuredGpu;
    if (userRequested) state->backendBringUpAsked = false;
    const GpuAdapterInfo* stored = linux_configured_gpu_bring_up_target(gpu,
        state->service.snapshot.adapterCount);
    if (!stored) return;
    const gc_u64 instance = state->service.state.serviceInstanceId;
    if (state->backendBringUpAsked && state->backendBringUpInstance == instance)
        return;
    state->backendBringUpAsked = true;
    state->backendBringUpInstance = instance;
    const GpuAdapterInfo request = *stored;
    LinuxDaemonSendOutcome outcome = {};
    char error[192] = {};
    const bool refreshed = tui_refresh_from_daemon(state, false, &request,
        &outcome, error, sizeof(error));
    linux_debug_logf("tui: asked the daemon (instance=%llu) to bring its GPU "
                     "backend up for config.ini's GPU: ok=%d answered=%d "
                     "adapters=%u%s%s",
                     (unsigned long long)instance, refreshed ? 1 : 0,
                     outcome.answered ? 1 : 0,
                     state->service.snapshot.adapterCount,
                     error[0] ? " error=" : "", error);
    if (refreshed && state->service.snapshot.adapterCount > 0)
        linux_configured_gpu_resolve_against(state->configPath, gpu,
            state->service.snapshot.adapters,
            state->service.snapshot.adapterCount);
}

// config.ini's GPU is resolved against the daemon's own adapter list the first
// time one is available: at start, or on the reconnect after a start without
// the daemon.  Only the live adapter it resolved to is ever sent; the stored
// record is not, because the daemon would follow it to a GPU its location role
// rules out (linux_configured_gpu_request_target).  The resolved GPU, or one
// chosen with `--gpu`, is then switched to with one targeted refresh after
// every answered refresh until it is the GPU shown: the TUI writes to the GPU
// it shows, so until then every write is blocked (linux_tui_shown_gpu_write).
// linux_tui_gpu_adoption() says when not to switch (held, deferred, refused,
// unresolved); each of those states says why once, on the transition.
// Runs only at the end of an untargeted refresh, so the switch below does not
// recurse and the selector's own choice is not undone within its refresh.
static void tui_adopt_configured_gpu(TuiState* state, bool userRequested) {
    LinuxConfiguredGpu* gpu = &state->configuredGpu;
    const LinuxConfiguredGpuStatus before = gpu->status;
    if (gpu->status == LINUX_CONFIGURED_GPU_PENDING ||
        gpu->status == LINUX_CONFIGURED_GPU_UNVALIDATED)
        linux_configured_gpu_resolve_against(state->configPath, gpu,
            state->service.snapshot.adapters,
            state->service.snapshot.adapterCount);
    tui_bring_up_daemon_backend(state, userRequested);
    // An explicit Refresh asks a refused switch again.
    if (userRequested && state->switchRefusal.valid) {
        linux_debug_logf("tui: refresh asks the refused GPU switch again");
        state->switchRefusal = LinuxTuiSwitchRefusal{};
    }
    LinuxTuiGpuAdoption step = tui_gpu_adoption_step(state);
    if (step == LINUX_TUI_GPU_ADOPTION_SWITCH) {
        tui_switch_to_configured_gpu(state, false);
        step = tui_gpu_adoption_step(state);
    }
    // A blocked selection whose problem changed (unchecked -> not present)
    // says so again even though the step stayed the same.
    const bool problemChanged = step == LINUX_TUI_GPU_ADOPTION_BLOCKED &&
                                gpu->status != before;
    if (step == state->gpuAdoption && !problemChanged) return;
    char selected[32] = {}, shown[32] = {};
    format_linux_gpu_bdf(&gpu->target, selected, sizeof(selected));
    format_linux_gpu_bdf(&state->targetGpu, shown, sizeof(shown));
    linux_debug_logf("tui: selected GPU adoption %s -> %s (selected=%s "
                     "status=%s shown=%s activeSettings=%d dirty=%d)",
                     linux_tui_gpu_adoption_name(state->gpuAdoption),
                     linux_tui_gpu_adoption_name(step), selected,
                     linux_configured_gpu_status_name(gpu->status), shown,
                     state->service.state.activeDesiredValid ? 1 : 0,
                     state->dirty ? 1 : 0);
    switch (step) {
    case LINUX_TUI_GPU_ADOPTION_BLOCKED:
        snprintf(state->status, sizeof(state->status),
                 "Writes blocked: %s; click the GPU name to select one, or "
                 "save one with --gpu", linux_configured_gpu_problem(gpu->status));
        break;
    case LINUX_TUI_GPU_ADOPTION_HELD:
        snprintf(state->status, sizeof(state->status),
                 "Writes blocked: GPU %s has active settings, so the daemon "
                 "keeps it instead of the selected GPU %s; select %s with the "
                 "GPU name and Reset it to switch", shown, selected, shown);
        break;
    case LINUX_TUI_GPU_ADOPTION_DEFERRED:
        snprintf(state->status, sizeof(state->status),
                 "Writes blocked: this window shows GPU %s, not the selected "
                 "GPU %s; reset or save staged changes to switch to it",
                 shown, selected);
        break;
    case LINUX_TUI_GPU_ADOPTION_REFUSED:
        snprintf(state->status, sizeof(state->status),
                 "Writes blocked: the daemon refused to switch to the selected "
                 "GPU %s (%s); click the GPU name to choose one, or Refresh to "
                 "ask again", selected, state->switchRefusalReason);
        break;
    case LINUX_TUI_GPU_ADOPTION_NONE:
        if (tui_gpu_adoption_blocks(state->gpuAdoption))
            snprintf(state->status, sizeof(state->status),
                     "GPU %s is shown; writes reach it again", shown);
        break;
    case LINUX_TUI_GPU_ADOPTION_SWITCH:
        // Not answered (busy): the refresh's own status line says so, and the
        // next answered refresh asks again.
        break;
    }
    state->gpuAdoption = step;
}

bool tui_configured_gpu_allows_write(TuiState* state, const char* action) {
    const LinuxTuiShownGpuWrite verdict = linux_tui_shown_gpu_write(
        &state->configuredGpu, tui_shown_gpu(state));
    if (verdict == LINUX_TUI_SHOWN_GPU_WRITE_ALLOWED) return true;
    char selected[32] = {}, shown[32] = {};
    format_linux_gpu_bdf(&state->configuredGpu.target, selected,
                         sizeof(selected));
    format_linux_gpu_bdf(&state->targetGpu, shown, sizeof(shown));
    if (verdict == LINUX_TUI_SHOWN_GPU_WRITE_NOT_SHOWN)
        snprintf(state->status, sizeof(state->status),
                 "%s blocked: this window shows GPU %s, not the selected GPU "
                 "%s; click the GPU name to choose one", action, shown,
                 selected);
    else
        snprintf(state->status, sizeof(state->status),
                 "%s blocked: %s; click the GPU name to select one first",
                 action,
                 linux_configured_gpu_problem(state->configuredGpu.status));
    linux_debug_logf("tui: %s blocked; verdict=%s config.ini GPU status=%s "
                     "selected=%s shown=%s", action,
                     linux_tui_shown_gpu_write_name(verdict),
                     linux_configured_gpu_status_name(state->configuredGpu.status),
                     selected, shown);
    return false;
}

// The GPU selector (a click on the GPU name).  It steps from the selected GPU,
// not the shown one (linux_tui_selector_origin), so a GPU the daemon keeps for
// its active settings can itself be selected -- and Reset -- while another one
// is selected.  An explicit choice replaces config.ini's GPU for this session
// and lifts its write block once the daemon shows it; `--gpu` persists one.
bool tui_select_gpu_step(TuiState* state, int delta) {
    if (!state) return false;
    if (state->dirty) {
        snprintf(state->status, sizeof(state->status),
                 "Reset or save staged changes before switching GPUs");
        return false;
    }
    const unsigned int count = state->service.snapshot.adapterCount;
    if (!state->serviceOnline || count == 0) {
        snprintf(state->status, sizeof(state->status),
                 "No daemon GPU list is available");
        return false;
    }
    bool hasSelectedTarget = (state->service.state.validSections &
        SERVICE_STATE_SECTION_ADAPTER_IDENTITY) != 0;
    unsigned int origin = state->service.snapshot.selectedAdapterIndex;
    if (linux_tui_selector_origin(&state->configuredGpu,
            state->service.snapshot.adapters, count, &origin))
        hasSelectedTarget = true;
    const int next = linux_next_gpu_selection_index(hasSelectedTarget, origin,
                                                    count, delta);
    linux_debug_logf("tui: GPU selector step=%d origin=%u daemonSelected=%u "
                     "next=%d adapters=%u adoption=%s", delta, origin,
                     state->service.snapshot.selectedAdapterIndex, next, count,
                     linux_tui_gpu_adoption_name(state->gpuAdoption));
    if (next < 0) {
        snprintf(state->status, sizeof(state->status),
                 "GPU selection state is invalid; refresh the daemon");
        return false;
    }
    const GpuAdapterInfo chosen = state->service.snapshot.adapters[next];
    // The choice advances even when the daemon must keep showing another GPU.
    // The shown-GPU write gate remains responsible for mutation authority.
    state->configuredGpu.target = chosen;
    tui_reconcile_capture(*state, "selected GPU changed");
    state->configuredGpu.status = LINUX_CONFIGURED_GPU_EXPLICIT;
    state->configuredGpu.role = linux_gpu_location_role_for_selection(
        &chosen, state->service.snapshot.adapters, count);
    state->switchRefusal = LinuxTuiSwitchRefusal{};
    state->switchRefusalReason[0] = 0;
    linux_debug_logf("tui: selector choice advanced to adapter=%d; waiting for the shown GPU to match",
                     next);
    return tui_switch_to_configured_gpu(state, true);
}

// One debug line per change of WHICH live readings work and of the voltage
// estimate's state (ok / above-curve / no-clock / no-curve), never per tick:
// the values themselves change every second.
static void tui_log_live_sensor_transition(TuiState* state, const ServiceSnapshot& snapshot) {
    const LiveSensorReadout r = live_sensor_readout(&snapshot);
    const ServiceLiveSensors& s = snapshot.liveSensors;
    const unsigned long long key = (1ull << 40) | (unsigned long long)s.validMask |
        ((unsigned long long)(s.fanPercentValidMask & 0xFFu) << 8) |
        ((unsigned long long)(s.fanRpmValidMask & 0xFFu) << 16) |
        ((unsigned long long)r.volt.result << 24) | ((unsigned long long)r.fan << 32);
    if (key == state->sensorLogKey) return;
    state->sensorLogKey = key;
    linux_debug_logf("tui: live sensors available=0x%02x fanPct=0x%02x fanRpm=0x%02x fan=%d"
                     " voltage-estimate=%s point=%d gfx=%u",
                     (unsigned int)s.validMask, (unsigned int)s.fanPercentValidMask,
                     (unsigned int)s.fanRpmValidMask, (int)r.fan,
                     vf_voltage_estimate_result_name(r.volt.result), r.volt.pointIndex, r.gfxMHz);
}

bool tui_refresh_service(TuiState* state, bool userRequested,
                         const GpuAdapterInfo* requestedTarget) {
    return tui_refresh_from_daemon(state, userRequested, requestedTarget,
                                   nullptr, nullptr, 0);
}

// Untouched settings of a staged draft follow a change made by another client.
static void tui_rebase_staged_draft(TuiState* state, const DesiredSettings& accepted) {
    state->lastRebase = tui_draft_rebase(state->acceptedDesired, accepted, &state->desired);
    if (state->lastRebase.moved || state->lastRebase.conflicts)
        linux_debug_logf("tui-draft: live intent changed under a staged draft; moved=0x%x conflicts=0x%x",
                         state->lastRebase.moved, state->lastRebase.conflicts);
    // An Apply whose answer was lost can turn out to have been committed.
    if (!desired_settings_equal(&state->desired, &accepted) &&
        tui_draft_settings_equal(state->desired, accepted)) {
        state->desired = accepted;
        linux_debug_logf("tui-draft: the staged draft is what the daemon runs now");
    }
}

static bool tui_refresh_from_daemon(TuiState* state, bool userRequested,
                                    const GpuAdapterInfo* requestedTarget,
                                    LinuxDaemonSendOutcome* outcomeOut,
                                    char* errorOut, size_t errorOutSize) {
    if (outcomeOut) *outcomeOut = LinuxDaemonSendOutcome{};
    if (errorOut && errorOutSize) errorOut[0] = 0;
    if (!state) return false;
    ServiceResponse next = {};
    char error[256] = {};
    const GpuAdapterInfo* target = requestedTarget;
    if (!target && state->targetGpu.valid) target = &state->targetGpu;
    bool wasOnline = state->serviceOnline;
    ServiceResponse previous = state->service;
    LinuxDaemonSendOutcome outcome = {};
    if (!linux_daemon_get_state_ex(target, &next, &outcome,
                                   error, sizeof(error), userRequested)) {
        if (outcomeOut) *outcomeOut = outcome;
        if (errorOut && errorOutSize)
            snprintf(errorOut, errorOutSize, "%s", error);
        state->nextTelemetryMs = tui_monotonic_ms() + 1500;
        // A read the daemon ACCEPTED and then failed to answer in time proves
        // it is busy, not absent.  Dropping serviceOnline here is the Linux
        // shape of the 2026-09-11 Windows incident: a long mutation on another
        // client would tear down live authority, detach the draft and block
        // Apply, then restore all of it one second later -- once per slow tick.
        // One stale frame with an honest status line is the correct
        // degradation; the daemon's own systemd watchdog resolves a genuinely
        // wedged daemon, and connect() starts failing when it does.  An
        // ANSWERED failure is a refusal (a GPU switch the daemon will not
        // make), not a busy daemon, and says so.
        if (wasOnline && !linux_daemon_failure_means_offline(outcome.reachability)) {
            set_daemon_failure(state, outcome.answered
                ? "Daemon refused the request; showing the last state it published"
                : "Daemon is busy; showing the last state it published", error);
            return false;
        }
        state->serviceOnline = false;
        tui_reconcile_capture(*state, "daemon disconnected");
        state->draftAttached = false;
        // A reconnect says again why writes are blocked.
        state->gpuAdoption = LINUX_TUI_GPU_ADOPTION_NONE;
        set_daemon_failure(state, "Daemon refresh failed", error);
        return false;
    }

    bool hadDirtyDraft = state->dirty;
    bool bindingStillValid = linux_tui_draft_binding_matches(
        &state->draftBinding, &next, &state->desired);
    bool healthChanged = !wasOnline ||
        previous.state.gpuPhase != next.state.gpuPhase ||
        previous.snapshot.health.reason != next.snapshot.health.reason ||
        previous.snapshot.health.driverStatus !=
            next.snapshot.health.driverStatus ||
        previous.snapshot.health.availableMutationDomains !=
            next.snapshot.health.availableMutationDomains;
    IntentReadbackStatus previousReadback = wasOnline
        ? compare_intent_to_readback(&previous) : IntentReadbackStatus{};
    IntentReadbackStatus nextReadback = compare_intent_to_readback(&next);
    bool readbackChanged = !wasOnline ||
        previousReadback.divergedDomains != nextReadback.divergedDomains ||
        previousReadback.unavailableDomains != nextReadback.unavailableDomains;
    // One line per change of the header's readback state, never per refresh:
    // the red override banner previously appeared with no trace in the log.
    if (readbackChanged) {
        // Names as well as masks: "partial" alone did not say which domain,
        // and inert domains (satisfied without a surface) are listed so a
        // notebook's board-default power and Auto fan are visibly accounted for.
        char divergedNames[96] = {}, unavailableNames[96] = {}, inertNames[96] = {};
        intent_readback_domain_list(nextReadback.divergedDomains,
                                    divergedNames, sizeof(divergedNames));
        intent_readback_domain_list(nextReadback.unavailableDomains,
                                    unavailableNames, sizeof(unavailableNames));
        intent_readback_domain_list(nextReadback.inertDomains,
                                    inertNames, sizeof(inertNames));
        linux_debug_logf("tui: intent readback diverged=0x%02x->0x%02x [%s] "
            "unavailable=0x%02x->0x%02x [%s] checked=0x%02x inert=0x%02x [%s] "
            "maxVfDelta=%dMHz vfDivergedPoints=%d firstCi=%d "
            "hardPinTailSkipped=%d temp=%dC",
            // gc_u32 is unsigned long on LLP64 hosts, where the harness
            // compiles this file; %x needs an unsigned int.
            (unsigned)previousReadback.divergedDomains,
            (unsigned)nextReadback.divergedDomains, divergedNames,
            (unsigned)previousReadback.unavailableDomains,
            (unsigned)nextReadback.unavailableDomains, unavailableNames,
            (unsigned)nextReadback.checkedDomains,
            (unsigned)nextReadback.inertDomains, inertNames,
            nextReadback.maxVfDeltaMHz,
            nextReadback.vfDivergedPoints, nextReadback.firstVfDivergedCi,
            nextReadback.hardPinTailPointsSkipped,
            next.snapshot.gpuTemperatureValid ? next.snapshot.gpuTemperatureC : -1);
    }
    state->service = next;
    state->serviceOnline = true;
    fan_recovery_choice_observe(&state->fanChoice, next.snapshot.fanFault, fan_recovery_authority(next.state));
    state->lastRebase = TuiDraftRebase{};
    const GpuAdapterInfo* active = selected_adapter(next);
    if (active) state->targetGpu = *active;

    // A clean loaded slot is one the daemon already runs.  It stays in the
    // editor as loaded rather than being swapped for the daemon's projection
    // of it, so a Save cannot silently rewrite the slot in another shape; a
    // new GPU or daemon generation still replaces it with the live state.
    const bool keepLoadedSlot = !hadDirtyDraft && state->loadedProfile && bindingStillValid;
    if (!hadDirtyDraft && !keepLoadedSlot) {
        if (state->loadedProfile || state->slotRecord.valid)
            linux_debug_logf("tui-draft: clean editor follows live state "
                             "(slot=%d loaded=%d record=%d binding=%d)", state->currentSlot,
                             state->loadedProfile ? 1 : 0, state->slotRecord.valid ? 1 : 0,
                             bindingStillValid ? 1 : 0);
        const DesiredSettings shown = state->desired;
        desired_from_live_response(next, &state->desired);
        state->acceptedDesired = state->desired;
        fan_recovery_choice_clear(&state->fanChoice);
        state->dirty = false;
        state->loadedProfile = false;
        // After an Apply the editor keeps showing the applied slot's settings;
        // only when the live state moved on does it stop descending from it.
        const int editorSlot = state->slotRecord.editorSlot;
        tui_slot_record_forget(&state->slotRecord);
        if (editorSlot && !desired_settings_equal(&shown, &state->desired)) {
            tui_slot_record_detach(&state->slotRecord);
            linux_debug_logf("tui-draft: live state replaced slot %d in the editor", editorSlot);
        }
        bind_current_draft(state);
        if (!wasOnline || state->selectedPoint < 0 ||
            state->selectedPoint >= VF_NUM_POINTS ||
            next.snapshot.curve[state->selectedPoint].freq_kHz == 0) {
            state->selectedPoint = useful_initial_point(next, state->desired);
        }
        // Keep the offset inside the list, but never drag it back to the
        // selection: this runs once a second, so it silently undid any scroll
        // that had moved past the selected point. Re-showing the selection is
        // the reveal-on-select path's job, and it fires here too whenever the
        // line above actually changed selectedPoint.
        state->vfScroll = tui_clamp_vf_scroll(*state, state->vfScroll);
    } else if (bindingStillValid) {
        DesiredSettings accepted = {};
        desired_from_live_response(next, &accepted);
        if (!state->loadedProfile) tui_rebase_staged_draft(state, accepted);
        state->acceptedDesired = accepted;
        state->draftAttached = true;
        tui_recompute_dirty(state);
    } else {
        state->draftAttached = false;
    }

    if (userRequested) {
        if (!state->draftAttached) {
            snprintf(state->status, sizeof(state->status),
                "Live state refreshed, but the staged draft is detached from this daemon/GPU/topology generation; reload or restage after review");
        } else if (nextReadback.divergedDomains) {
            snprintf(state->status, sizeof(state->status),
                "Hardware override detected: configured intent differs from live readback; Green Curve will not reapply without an explicit Apply");
        } else if (nextReadback.unavailableDomains) {
            snprintf(state->status, sizeof(state->status),
                "Live GPU state refreshed; some configured domains have no trustworthy hardware readback");
        } else if (next.state.gpuPhase == SERVICE_GPU_PHASE_READY) {
            snprintf(state->status, sizeof(state->status),
                     "Live GPU state refreshed; VF and independent domains are ready");
        } else {
            set_gpu_health_status(state,
                "Daemon online; draft is attached only to advertised safe domains");
        }
    } else if (!wasOnline) {
        if (state->draftAttached &&
            next.state.gpuPhase == SERVICE_GPU_PHASE_READY)
            snprintf(state->status, sizeof(state->status),
                     "Daemon reconnected; GPU ready");
        else if (state->draftAttached)
            set_gpu_health_status(state, "Daemon reconnected in degraded mode");
        else
            snprintf(state->status, sizeof(state->status),
                "Daemon reconnected, but the existing draft is detached and requires review");
    } else if (healthChanged &&
               next.state.gpuPhase != SERVICE_GPU_PHASE_READY) {
        set_gpu_health_status(state, "GPU health changed");
    } else if (readbackChanged && nextReadback.divergedDomains) {
        snprintf(state->status, sizeof(state->status),
            "Hardware override detected; configured intent is preserved for review and is not automatically reapplied");
    } else if (readbackChanged && previousReadback.divergedDomains &&
               !nextReadback.divergedDomains &&
               !nextReadback.unavailableDomains) {
        snprintf(state->status, sizeof(state->status),
            "Hardware readback now matches configured intent");
    }
    // Named once: the editor shows the GPU without them (desired_from_live_response()).
    const gc_u32 lostBefore = wasOnline ? tui_domains_not_in_force(previous) : 0u;
    const gc_u32 lostNow = tui_domains_not_in_force(next);
    if (lostNow && lostNow != lostBefore) {
        char names[96] = {};
        intent_readback_domain_list(lostNow, names, sizeof(names));
        snprintf(state->status, sizeof(state->status),
            "Not in force on the GPU: %s. The editor shows what it runs; apply your settings again or Reset", names);
        linux_debug_logf("tui: settings not in force 0x%x -> 0x%x [%s] unconfirmed=0x%x", (unsigned)lostBefore,
                         (unsigned)lostNow, names, (unsigned)next.state.unverifiedDomains);
    }
    // Replaces the older line that still says the fan is held.
    if (wasOnline && fan_recovery_hold_published(previous.snapshot.fanFault) &&
        !fan_recovery_hold_published(next.snapshot.fanFault)) {
        snprintf(state->status, sizeof(state->status), "Fan recovered: %s",
                 fan_recovery_left_out_note(next.snapshot.fanFault));
        linux_debug_logf("tui: fan hold ended outside this editor (serial=%u)",
                         (unsigned)previous.snapshot.fanFault.serial);
    }
    if (state->lastRebase.moved || state->lastRebase.conflicts) {
        char moved[96] = {}, conflicts[96] = {};
        tui_draft_group_names(state->lastRebase.moved, moved, sizeof(moved));
        tui_draft_group_names(state->lastRebase.conflicts, conflicts, sizeof(conflicts));
        snprintf(state->status, sizeof(state->status),
            "The active settings changed elsewhere%s%s%s%s%s",
            moved[0] ? "; now showing the new " : "", moved,
            conflicts[0] ? "; your edit differs from the new " : "", conflicts,
            conflicts[0] ? " and Apply would replace it" : "; your edits are kept");
    }
    // A new automatic-restore lockout wins the status line once, with its
    // cause (protocol v29) and the action; until 2026-10 the TUI never said
    // that automatic restore had stopped.  Same edge rule as the Windows GUI,
    // against what this TUI last observed: an offline refresh in between is
    // not a transition, so a daemon restart or socket hiccup under the same
    // lockout does not re-announce it.
    const gc_u32 observedBefore = state->noticeObservedLockout;
    GcAutoRestoreNotice lockoutNotice = gc_auto_restore_notice_observe(
        &state->noticeObservedLockout, next.snapshot.autoRestoreLockoutReason);
    if (lockoutNotice == GC_AUTO_RESTORE_NOTICE_HANDBACK_INCOMPLETE) {
        snprintf(state->status, sizeof(state->status),
            "Automatic restore is off: %s",
            linux_auto_restore_lockout_reason_name(
                next.snapshot.autoRestoreLockoutReason));
    } else if (lockoutNotice == GC_AUTO_RESTORE_NOTICE_AUTO_APPLY_FAILED) {
        char title[64] = {}, body[256] = {};
        gc_auto_apply_failure_compose(&next.snapshot.autoApplyFailure,
            state->status, sizeof(state->status), title, sizeof(title),
            body, sizeof(body));
    } else if (lockoutNotice != GC_AUTO_RESTORE_NOTICE_NONE) {
        char title[64] = {}, body[256] = {};
        gc_auto_restore_lockout_compose(lockoutNotice, state->status,
            sizeof(state->status), title, sizeof(title), body, sizeof(body));
    }
    if (lockoutNotice != GC_AUTO_RESTORE_NOTICE_NONE) {
        linux_debug_logf("tui: automatic restore lockout notice (previous=%u reason=%u trigger=%u): %s\n",
            (unsigned int)observedBefore,
            (unsigned int)next.snapshot.autoRestoreLockoutReason,
            (unsigned int)next.snapshot.autoApplyFailure.trigger, state->status);
    }
    // A fan the daemon handed back speaks last: it is about cooling.
    if (gc_fan_fault_observe(&state->fanFaultObserver, &next.snapshot.fanFault)) {
        char title[64] = {}, body[256] = {};
        if (gc_fan_fault_compose(&next.snapshot.fanFault, state->status,
                sizeof(state->status), title, sizeof(title), body, sizeof(body)))
            linux_debug_logf("tui: fan fault notice (kind=%s serial=%u handback=%s): %s\n",
                gc_fan_fault_kind_name(next.snapshot.fanFault.kind),
                (unsigned int)next.snapshot.fanFault.serial,
                gc_fan_fault_handback_name(next.snapshot.fanFault.handback),
                state->status);
    }
    const GcFanHeatInput heat = gc_fan_heat_input(next.snapshot);
    if (gc_fan_heat_observe(&state->fanHeatObserver, heat)) {
        gc_fan_heat_compose(heat, state->status, sizeof(state->status), nullptr, 0, nullptr, 0);
        linux_debug_logf("tui: fan heat notice (temp=%d mode=%d): %s\n",
            heat.temperatureC, heat.fanMode, state->status);
    }
    tui_log_live_sensor_transition(state, next.snapshot);
    state->nextTelemetryMs = tui_monotonic_ms() + 1000;
    if (!requestedTarget) tui_adopt_configured_gpu(state, userRequested);
    tui_reconcile_capture(*state, "GPU session or ownership changed");
    return true;
}

// The boot-apply snapshot is daemon-side configuration, not telemetry: it is
// re-read only where it can have moved (TUI start, a profile write, a policy
// change), never on the 1 Hz tick that tui_refresh_service() drives.
void tui_refresh_startup_snapshot(TuiState* state) {
    if (!state) return;
    LinuxStartupSnapshotReport report = linux_startup_snapshot_report(
        state->configPath, state->serviceOnline,
        state->serviceOnline ? state->service.state.startupPolicyMode
                             : (unsigned int)SERVICE_STARTUP_POLICY_RESTORE_LAST,
        state->serviceOnline ? state->service.state.startupPolicySlot : 0u);
    state->startupSnapshot = report.snapshot;
    state->startupSnapshotKnown = report.snapshotKnown;
    state->startupSnapshotState = report.state;
}
