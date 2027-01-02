// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#pragma once

// Pure, platform-neutral lifecycle reducer.  Windows control handlers feed
// events into this state machine, while deterministic unit tests use it with a
// fake clock/hardware writer.  It deliberately contains no waits, allocation,
// filesystem access, or hardware calls.

static inline bool service_intent_owns_vf_cleanup(
    const DesiredSettings* intent) {
    if (!intent) return false;
    if (intent->hasLock || intent->hasGpuOffset) return true;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (desired_curve_point_present(intent, ci)) return true;
    }
    return false;
}

static inline bool service_request_replaces_lock_domain(
    const DesiredSettings* request) {
    if (!request) return false;
    if (request->applicationScope != DESIRED_SCOPE_LEGACY)
        return request->hasLock != 0;
    if (request->resetOcBeforeApply || request->hasGpuOffset ||
        request->hasLock) return true;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (desired_curve_point_present(request, ci)) return true;
    }
    return false;
}

static inline bool service_build_full_restore_request(
    const DesiredSettings* activeIntent,
    DesiredSettings* requestOut)
{
    if (!activeIntent || !requestOut) return false;
    *requestOut = *activeIntent;
    if (activeIntent->applicationScope != DESIRED_SCOPE_LEGACY) {
        requestOut->resetOcBeforeApply = false;
        return true;
    }
    // Reset-to-stock is part of replaying Green Curve-owned VF/GPU-offset
    // policy, because those writes are derived from a clean curve baseline.
    // Never reset unrelated OC state for a sparse memory-, power-, or fan-only
    // intent: missing fields may belong to another tool.
    //
    // A lock counts as owned VF policy. Every lock mode composes a VF
    // anchor/tail write (see service_project_desired_to_available_domains),
    // so replaying one on top of a curve this process did not write stacks a
    // pin onto an unknown baseline -- the exact "apply on top of apply" case
    // that produces drifted boost behaviour. The sibling predicate
    // service_intent_owns_vf_cleanup() has always counted it; this function
    // did not, so a lock-only profile reset its baseline when it *replaced*
    // another profile but not when standby restored it.
    requestOut->resetOcBeforeApply = service_intent_owns_vf_cleanup(activeIntent);
    return true;
}

// Build the hardware transition for selecting a complete named profile. Any
// controls omitted by the new profile but owned by the previous Green Curve
// intent are returned to defaults exactly once. The caller must publish
// `nextIntent`, not this cleanup request, as the new ownership declaration.
static inline bool service_build_profile_transition_request(
    const DesiredSettings* previousIntent,
    const DesiredSettings* nextIntent,
    DesiredSettings* requestOut) {
    if (!nextIntent || !requestOut) return false;
    *requestOut = *nextIntent;
    if (nextIntent->applicationScope == DESIRED_SCOPE_LEGACY && previousIntent &&
        (previousIntent->memOffsetPrecise || previousIntent->powerLimitRatio ||
            !desired_authoring_is_zero(previousIntent->authoring) || desired_curve_captured_any(previousIntent))) {
        requestOut->applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
        requestOut->resetOcBeforeApply = false;
        return true; // the scoped compiler retains exact cleanup authority
    }
    if (nextIntent->applicationScope != DESIRED_SCOPE_LEGACY) {
        requestOut->resetOcBeforeApply = false;
        return true; // the shared scoped planner resolves ownership and cleanup
    }
    // Same ownership predicate on both sides of the transition: a lock-only
    // profile writes a VF anchor/tail just as a curve does, so arriving at one
    // needs the clean baseline that leaving one already forced.
    bool nextOwnsVf = service_intent_owns_vf_cleanup(nextIntent);
    bool previousOwnedVf = service_intent_owns_vf_cleanup(previousIntent);
    requestOut->resetOcBeforeApply = nextOwnsVf || previousOwnedVf;
    if (!previousIntent) return true;
    if (previousIntent->hasGpuOffset && !nextIntent->hasGpuOffset) {
        requestOut->hasGpuOffset = true;
        requestOut->gpuOffsetMHz = 0;
        requestOut->gpuOffsetExcludeLowCount = 0;
    }
    if (previousIntent->hasMemOffset && !nextIntent->hasMemOffset) {
        requestOut->hasMemOffset = true;
        requestOut->memOffsetMHz = 0;
        desired_memory_precision_clear(requestOut);
    }
    if (previousIntent->hasPowerLimit && !nextIntent->hasPowerLimit) {
        requestOut->hasPowerLimit = true;
        requestOut->powerLimitPct = 100;
        desired_power_precision_clear(requestOut);
    }
    if (previousIntent->hasFan && !nextIntent->hasFan) {
        requestOut->hasFan = true;
        requestOut->fanAuto = true;
        requestOut->fanMode = FAN_MODE_AUTO;
        requestOut->fanPercent = 0;
        memset(&requestOut->fanCurve, 0, sizeof(requestOut->fanCurve));
    }
    // XBAR clock and MSVDD are independently owned scalar fields.  Clean up
    // exactly the fields the previous profile owned and the next one omits; a
    // partial next declaration preserves the other live field.
    if (previousIntent->hasXbarOffsetKhz && !nextIntent->hasXbarOffsetKhz) {
        requestOut->hasXbarOffsetKhz = true;
        requestOut->xbarOffsetKhz = 0;
    }
    if (previousIntent->hasXbarMsvddOffsetUv &&
        !nextIntent->hasXbarMsvddOffsetUv) {
        requestOut->hasXbarMsvddOffsetUv = true;
        requestOut->xbarMsvddOffsetUv = 0;
    }
    // SYS clock cleanup mirrors XBAR: omitted owned field restores stock.
    if (previousIntent->hasSysClkOffsetKhz && !nextIntent->hasSysClkOffsetKhz) {
        requestOut->hasSysClkOffsetKhz = true;
        requestOut->sysClkOffsetKhz = 0;
    }
    // The video knob is not part of portable profiles, so ANY profile
    // selection clears it - a manual experiment must never silently survive
    // into a named profile's ownership.
    if (previousIntent->hasVideoClkOffsetKhz && !nextIntent->hasVideoClkOffsetKhz) {
        requestOut->hasVideoClkOffsetKhz = true;
        requestOut->videoClkOffsetKhz = 0;
    }
    return true;
}

struct ServiceLifecycleIdentity {
    gc_bool8 valid;
    gc_u32 sessionId;
    gc_u64 authenticationId;
    char sid[184];
};

static inline bool service_lifecycle_identity_equal(
    const ServiceLifecycleIdentity* a,
    const ServiceLifecycleIdentity* b)
{
    if (!a || !b || !a->valid || !b->valid) return false;
    return a->sessionId == b->sessionId &&
           a->authenticationId == b->authenticationId &&
           a->sid[0] && b->sid[0] && strcmp(a->sid, b->sid) == 0;
}

static inline bool service_lifecycle_identity_equal_session_and_user(
    const ServiceLifecycleIdentity* a,
    const ServiceLifecycleIdentity* b)
{
    // ------------------------------------------------------------------
    // Security rationale: ignores authentication LUID deliberately.
    //
    // The authenticationId (TOKEN_STATISTICS.AuthenticationId) extracted
    // from OpenProcessToken at handoff time can differ from the one
    // obtained via WTSQueryUserToken at apply time on the same session
    // (early-boot token refresh, Fast Startup, specific Windows configs).
    //
    // Comparing only sessionId + user SID is safe because:
    //   1. WTS_SESSION_LOGOFF already cancels pending logon state when
    //      the logon session ends — the auth LUID check was redundant.
    //   2. The reducer's LOGON event sequencing replaces old pending
    //      state when a new LOGON arrives for the same session/user.
    //   3. sessionId + SID still prevent cross-user and cross-session
    //      misapplication (Fast User Switch, different user, etc.).
    //
    // Without this relaxed check, scheduled-task handoffs silently fail
    // on early boot when the task process token and the live session
    // token report different authentication LUIDs for the same user.
    // ------------------------------------------------------------------
    if (!a || !b || !a->valid || !b->valid) return false;
    return a->sessionId == b->sessionId &&
           a->sid[0] && b->sid[0] && strcmp(a->sid, b->sid) == 0;
}

enum ServiceLifecycleEventType {
    SERVICE_LIFECYCLE_EVENT_NONE = 0,
    SERVICE_LIFECYCLE_EVENT_WTS_LOGON,
    SERVICE_LIFECYCLE_EVENT_TASK_HANDOFF,
    SERVICE_LIFECYCLE_EVENT_LOGOFF,
    SERVICE_LIFECYCLE_EVENT_PREREQUISITE_SIGNAL,
    SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_STARTED,
    SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_FINISHED,
    SERVICE_LIFECYCLE_EVENT_SUSPEND,
    SERVICE_LIFECYCLE_EVENT_RESUME,
    SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_STARTED,
    SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_FINISHED,
    SERVICE_LIFECYCLE_EVENT_DRIVER_RECOVERY,
    // No "proof ready" event: the worker re-attempts the driver restore on
    // every wake (driver_recovery_flow.h), and DRIVER_WRITE_STARTED carries the
    // proof and validation it was attempted with.
    SERVICE_LIFECYCLE_EVENT_DRIVER_WRITE_STARTED,
    SERVICE_LIFECYCLE_EVENT_DRIVER_WRITE_FINISHED,
    SERVICE_LIFECYCLE_EVENT_DEVNODES_CHANGED,
    SERVICE_LIFECYCLE_EVENT_EXPLICIT_SUPERSEDE,
    SERVICE_LIFECYCLE_EVENT_LOCKOUT,
    SERVICE_LIFECYCLE_EVENT_STOP,
};

struct ServiceLifecycleEvent {
    ServiceLifecycleEventType type;
    ServiceLifecycleIdentity identity;
    gc_bool8 success;
    gc_bool8 writeAttempted;
    gc_bool8 notPossible;  // refused before any write; the same retry fails again
    gc_bool8 driverProofReady;
    gc_bool8 controlledRecoveryValidated;
};

struct ServiceLifecycleState {
    gc_bool8 stopped;
    gc_bool8 lockedOut;
    gc_bool8 logonPending;
    gc_bool8 logonWriteIssued;
    gc_bool8 standbyPending;
    gc_bool8 standbyWriteIssued;
    gc_bool8 driverPending;
    gc_bool8 driverWriteIssued;
    gc_bool8 suspendArmed;
    gc_u64 logonGeneration;
    gc_u64 suspendGeneration;
    gc_u64 resumedSuspendGeneration;
    // Bumped by every event after which an intent kept by a fan handback during
    // standby must no longer be replayed (service_standby_fan_stash_policy.h):
    // an attempted automatic write, an explicit supersede, a lockout.  A further
    // suspend before the standby restore writes does NOT bump it.
    gc_u64 standbyStashEpoch;
    ServiceLifecycleTrigger pendingLogonTrigger;
    ServiceLifecycleIdentity pendingLogonIdentity;
    ServiceLifecycleIdentity lastAppliedLogonIdentity;
};

struct ServiceLifecycleDecision {
    gc_bool8 wakeWorker;
    gc_bool8 attemptLogonPrerequisites;
    gc_bool8 authorizeLogonWrite;
    gc_bool8 authorizeStandbyWrite;
    gc_bool8 authorizeDriverWrite;
    gc_bool8 readOnlyReenumerate;
    gc_bool8 coalesced;
    gc_bool8 cancelled;
    ServiceLifecycleTrigger trigger;
    ServiceLifecycleResult result;
};

static inline ServiceLifecycleDecision service_lifecycle_reduce(
    ServiceLifecycleState* state,
    const ServiceLifecycleEvent* event)
{
    ServiceLifecycleDecision decision = {};
    if (!state || !event) return decision;

    if (event->type == SERVICE_LIFECYCLE_EVENT_STOP) {
        state->stopped = true;
        state->logonPending = false;
        state->standbyPending = false;
        state->driverPending = false;
        state->pendingLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
        memset(&state->pendingLogonIdentity, 0, sizeof(state->pendingLogonIdentity));
        decision.cancelled = true;
        return decision;
    }
    if (state->stopped) return decision;

    if (event->type == SERVICE_LIFECYCLE_EVENT_LOCKOUT) {
        state->standbyStashEpoch++;
        state->lockedOut = true;
        state->logonPending = false;
        state->standbyPending = false;
        state->driverPending = false;
        state->pendingLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
        memset(&state->pendingLogonIdentity, 0, sizeof(state->pendingLogonIdentity));
        decision.cancelled = true;
        decision.result = SERVICE_LIFECYCLE_RESULT_LOCKED_OUT;
        return decision;
    }
    if (event->type == SERVICE_LIFECYCLE_EVENT_EXPLICIT_SUPERSEDE) {
        state->standbyStashEpoch++;
        state->logonPending = false;
        state->standbyPending = false;
        state->driverPending = false;
        state->logonWriteIssued = false;
        state->standbyWriteIssued = false;
        state->driverWriteIssued = false;
        state->pendingLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
        memset(&state->pendingLogonIdentity, 0, sizeof(state->pendingLogonIdentity));
        decision.cancelled = true;
        decision.result = SERVICE_LIFECYCLE_RESULT_SUPERSEDED;
        return decision;
    }

    switch (event->type) {
        case SERVICE_LIFECYCLE_EVENT_WTS_LOGON:
        case SERVICE_LIFECYCLE_EVENT_TASK_HANDOFF: {
            decision.trigger = event->type == SERVICE_LIFECYCLE_EVENT_TASK_HANDOFF
                ? SERVICE_LIFECYCLE_TRIGGER_TASK_HANDOFF
                : SERVICE_LIFECYCLE_TRIGGER_WTS_LOGON;
            if (state->lockedOut) {
                decision.result = SERVICE_LIFECYCLE_RESULT_LOCKED_OUT;
                break;
            }
            if (!event->identity.valid) {
                decision.result = SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY;
                break;
            }
            if (service_lifecycle_identity_equal(
                    &state->lastAppliedLogonIdentity, &event->identity)) {
                decision.coalesced = true;
                decision.result = SERVICE_LIFECYCLE_RESULT_APPLIED;
                break;
            }
            if (state->logonPending && service_lifecycle_identity_equal(
                    &state->pendingLogonIdentity, &event->identity)) {
                decision.coalesced = true;
            } else {
                state->logonPending = true;
                state->logonWriteIssued = false;
                state->pendingLogonIdentity = event->identity;
                state->pendingLogonTrigger = decision.trigger;
                state->logonGeneration++;
                if (state->logonGeneration == 0) state->logonGeneration = 1;
            }
            decision.wakeWorker = true;
            decision.attemptLogonPrerequisites = !state->logonWriteIssued;
            decision.result = SERVICE_LIFECYCLE_RESULT_PENDING;
            break;
        }

        case SERVICE_LIFECYCLE_EVENT_LOGOFF:
            if (service_lifecycle_identity_equal(
                    &state->pendingLogonIdentity, &event->identity)) {
                state->logonPending = false;
                state->logonWriteIssued = false;
                memset(&state->pendingLogonIdentity, 0, sizeof(state->pendingLogonIdentity));
                state->pendingLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
                decision.cancelled = true;
            }
            // Clear completed identity too: a later authentication using a
            // reused numeric session (and even the same account) is a new login.
            if (service_lifecycle_identity_equal(
                    &state->lastAppliedLogonIdentity, &event->identity)) {
                memset(&state->lastAppliedLogonIdentity, 0, sizeof(state->lastAppliedLogonIdentity));
            }
            decision.result = decision.cancelled
                ? SERVICE_LIFECYCLE_RESULT_CANCELLED_LOGOFF
                : SERVICE_LIFECYCLE_RESULT_NONE;
            break;

        case SERVICE_LIFECYCLE_EVENT_PREREQUISITE_SIGNAL:
            if (state->logonPending && !state->logonWriteIssued && !state->lockedOut) {
                decision.wakeWorker = true;
                decision.attemptLogonPrerequisites = true;
                decision.result = SERVICE_LIFECYCLE_RESULT_PENDING;
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_STARTED:
            if (state->logonPending && !state->logonWriteIssued &&
                service_lifecycle_identity_equal(
                    &state->pendingLogonIdentity, &event->identity) &&
                !state->lockedOut) {
                state->logonWriteIssued = true;
                decision.authorizeLogonWrite = true;
                decision.trigger = state->pendingLogonTrigger;
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_LOGON_WRITE_FINISHED:
            if (state->logonPending && state->logonWriteIssued &&
                service_lifecycle_identity_equal(
                    &state->pendingLogonIdentity, &event->identity)) {
                state->logonWriteIssued = false;
                if (!event->writeAttempted) {
                    decision.result = SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY;
                } else {
                    state->standbyStashEpoch++;
                    if (event->success) {
                        state->lastAppliedLogonIdentity = state->pendingLogonIdentity;
                        decision.result = SERVICE_LIFECYCLE_RESULT_APPLIED;
                    } else {
                        decision.result = SERVICE_LIFECYCLE_RESULT_FAILED;
                    }
                    // A real hardware write is terminal and never retried.
                    state->logonPending = false;
                    memset(&state->pendingLogonIdentity, 0, sizeof(state->pendingLogonIdentity));
                    state->pendingLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
                }
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_SUSPEND:
            state->suspendGeneration++;
            if (state->suspendGeneration == 0) state->suspendGeneration = 1;
            state->suspendArmed = true;
            break;

        case SERVICE_LIFECYCLE_EVENT_RESUME:
            if (!state->lockedOut && state->suspendArmed &&
                state->resumedSuspendGeneration != state->suspendGeneration) {
                state->resumedSuspendGeneration = state->suspendGeneration;
                state->suspendArmed = false;
                if (state->driverPending) {
                    decision.coalesced = true; // confirmed recovery dominates
                } else {
                    state->standbyPending = true;
                    state->standbyWriteIssued = false;
                    decision.wakeWorker = true;
                    decision.trigger = SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
                    decision.result = SERVICE_LIFECYCLE_RESULT_PENDING;
                }
            } else if (state->lockedOut && state->suspendArmed) {
                // The machine is awake again.  A lockout skips the restore,
                // but must not leave the suspend armed: a later explicit Apply
                // clears the lockout, and a late duplicate resume would then
                // run a standby restore for a wake long past (and keep the
                // standby fan-handback window open while awake).
                state->resumedSuspendGeneration = state->suspendGeneration;
                state->suspendArmed = false;
                decision.result = SERVICE_LIFECYCLE_RESULT_LOCKED_OUT;
            } else if (!state->lockedOut && state->standbyPending &&
                !state->standbyWriteIssued) {
                // Windows commonly sends AUTOMATIC first and SUSPEND later for
                // one resume. Coalesce them into one generation/write, but use
                // the later notification as a real readiness cue if the first
                // serialized probe found the driver not ready.
                decision.coalesced = true;
                if (!state->driverPending) {
                    decision.wakeWorker = true;
                    decision.trigger =
                        SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
                    decision.result = SERVICE_LIFECYCLE_RESULT_PENDING;
                }
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_STARTED:
            if (state->standbyPending && !state->standbyWriteIssued &&
                !state->driverPending && !state->lockedOut) {
                state->standbyWriteIssued = true;
                decision.authorizeStandbyWrite = true;
                decision.trigger = SERVICE_LIFECYCLE_TRIGGER_STANDBY_RESUME;
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_STANDBY_WRITE_FINISHED:
            if (state->standbyPending && state->standbyWriteIssued) {
                state->standbyWriteIssued = false;
                if (!event->writeAttempted && event->notPossible) {
                    // Not a readiness problem: later signals of this resume would
                    // only repeat it.  The next suspend starts a new attempt.
                    state->standbyPending = false;
                    decision.result = SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE;
                } else if (!event->writeAttempted) {
                    decision.result = SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY;
                } else {
                    state->standbyStashEpoch++;
                    state->standbyPending = false;
                    decision.result = event->success
                        ? SERVICE_LIFECYCLE_RESULT_APPLIED
                        : SERVICE_LIFECYCLE_RESULT_FAILED;
                }
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_DRIVER_RECOVERY:
            if (!state->lockedOut) {
                if (state->driverPending) {
                    decision.coalesced = true;
                } else {
                    state->driverPending = true;
                    state->driverWriteIssued = false;
                }
                state->standbyPending = false;
                state->standbyWriteIssued = false;
                decision.wakeWorker = event->driverProofReady && !state->driverWriteIssued;
                decision.trigger = SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY;
                decision.result = SERVICE_LIFECYCLE_RESULT_PENDING;
            } else {
                decision.result = SERVICE_LIFECYCLE_RESULT_LOCKED_OUT;
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_DRIVER_WRITE_STARTED:
            if (state->driverPending && !state->driverWriteIssued &&
                event->driverProofReady && event->controlledRecoveryValidated &&
                !state->lockedOut) {
                state->driverWriteIssued = true;
                decision.authorizeDriverWrite = true;
                decision.trigger = SERVICE_LIFECYCLE_TRIGGER_DRIVER_RECOVERY;
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_DRIVER_WRITE_FINISHED:
            if (state->driverPending && state->driverWriteIssued) {
                state->driverWriteIssued = false;
                if (!event->writeAttempted) {
                    decision.result = SERVICE_LIFECYCLE_RESULT_TRANSIENT_NOT_READY;
                } else {
                    state->standbyStashEpoch++;
                    state->driverPending = false;
                    decision.result = event->success
                        ? SERVICE_LIFECYCLE_RESULT_APPLIED
                        : SERVICE_LIFECYCLE_RESULT_FAILED;
                }
            }
            break;

        case SERVICE_LIFECYCLE_EVENT_DEVNODES_CHANGED:
            decision.readOnlyReenumerate = true;
            // Global devnode churn is diagnostic only.  It never sets a
            // restore-pending bit or authorizes a write.
            break;

        default:
            break;
    }
    return decision;
}

// Coalesced event inbox drained by the Windows lifecycle worker.
struct ServiceLifecycleInbox {
    bool sessionEventPending;
    gc_u32 sessionEventType;
    gc_u32 sessionEventSessionId;
    // Preserve the latest real LOGON independently from generic readiness or
    // LOGOFF traffic. Without this, LOGON(B) followed by LOGOFF(A) before the
    // worker drains the inbox loses B and defeats the WTS redundancy path.
    bool logonSessionEventPending;
    gc_u32 logonSessionEventSessionId;
    bool logoffPending;
    gc_u32 logoffSessionId;
    bool unresolvedLogonPending;
    gc_u32 unresolvedLogonSessionId;
    ServiceLifecycleTrigger unresolvedLogonTrigger;
    bool taskHandoffPending;
    ServiceLifecycleIdentity taskHandoffIdentity;
    bool prerequisiteSignalPending;
    bool devnodesChangedPending;
    bool selectedGpuRemovalPending;
    bool selectedGpuArrivalPending;
    bool suspendDiagnosticPending;
    bool resumeDiagnosticPending;
    gc_u32 suspendDiagnosticEventType;
    gc_u32 resumeDiagnosticEventType;
    gc_u64 suspendDiagnosticGeneration;
    gc_u64 resumeDiagnosticGeneration;
    bool resumeDiagnosticWake;
    bool resumeDiagnosticCoalesced;
    char prerequisiteReason[64];
};

// Clear only automatic logon/readiness inbox entries when an explicit request
// supersedes pending automatic work. Non-automatic events (selected-GPU PnP
// removal/arrival, suspend/resume diagnostics & session-note sync, and session
// logoff) must survive so hardware transitions and session-note cleanup are
// never silently dropped.
static inline void service_lifecycle_inbox_cancel_automatic_work(
    ServiceLifecycleInbox* inbox, gc_u32 logoffEventType) {
    if (!inbox) return;
    if (inbox->sessionEventPending && inbox->sessionEventType != logoffEventType) {
        inbox->sessionEventPending = false;
        inbox->sessionEventType = 0;
        inbox->sessionEventSessionId = 0;
    }
    inbox->logonSessionEventPending = false;
    inbox->logonSessionEventSessionId = 0;
    inbox->unresolvedLogonPending = false;
    inbox->unresolvedLogonSessionId = 0;
    inbox->unresolvedLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
    inbox->taskHandoffPending = false;
    memset(&inbox->taskHandoffIdentity, 0, sizeof(inbox->taskHandoffIdentity));
    inbox->prerequisiteSignalPending = false;
    inbox->prerequisiteReason[0] = 0;
    inbox->devnodesChangedPending = false;
}
