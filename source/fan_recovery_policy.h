// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Who may restart manual fan control after a safety failure.
//
// When a fan could not be returned to the driver, Green Curve holds it at the
// emergency duty.  The Fixed or Curve setting that ran before is DORMANT from
// then on: it may still sit in an open editor or a profile, but showing it is
// not a decision to run it again.  `hasFan` alone cannot tell the two apart,
// because an editor sends every value it shows.
//
//   * A client marks a request with SERVICE_REQUEST_FLAG_FAN_RECOVERY only when
//     the user chose the fan setting itself: a fan edit made after the failure
//     became visible, a profile selected for Apply, or an explicit command.
//   * The mark names the failure the user saw (its serial). The service refuses
//     manual fan control during a hold without a mark, and with one that answers
//     an earlier failure: only the service knows which failure is the current one.
//   * An editor leaves an unmarked fan out, so an unrelated edit still applies
//     and the emergency duty stays.
//   * Auto needs no mark: it only ever returns the fan to the driver.
//
// Pure; shared by both services, both editors and the regression harness.

#ifndef GREEN_CURVE_FAN_RECOVERY_POLICY_H
#define GREEN_CURVE_FAN_RECOVERY_POLICY_H

#include "gpu_core.h"
#include "fan_request_policy.h"

// The published fault says a fan is still under manual control because the
// driver did not take it back.
static inline bool fan_recovery_hold_published(const ServiceFanFault& fault) {
    return fault.kind != SERVICE_FAN_FAULT_NONE &&
           fault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO;
}

static inline bool fan_request_is_manual(const DesiredSettings& desired) {
    return desired.hasFan &&
        fan_request_effective_mode(desired.fanMode, desired.fanAuto != 0) != FAN_MODE_AUTO;
}

enum FanRecoveryVerdict {
    FAN_RECOVERY_ALLOWED = 0,
    FAN_RECOVERY_NOT_CHOSEN,   // nobody chose this fan setting since the failure
    FAN_RECOVERY_OUTDATED,     // chosen for an earlier failure than the current one
};

static inline FanRecoveryVerdict fan_recovery_request_verdict(bool hold, gc_u32 holdSerial,
    const DesiredSettings& desired, gc_u32 requestFlags, gc_u32 answeredSerial) {
    if (!hold || !fan_request_is_manual(desired)) return FAN_RECOVERY_ALLOWED;
    if ((requestFlags & SERVICE_REQUEST_FLAG_FAN_RECOVERY) == 0) return FAN_RECOVERY_NOT_CHOSEN;
    return answeredSerial == holdSerial ? FAN_RECOVERY_ALLOWED : FAN_RECOVERY_OUTDATED;
}

static inline const char* fan_recovery_refusal_text(FanRecoveryVerdict verdict = FAN_RECOVERY_NOT_CHOSEN) {
    if (verdict == FAN_RECOVERY_OUTDATED)
        return "the fan failed after this setting was chosen and is held at its emergency"
               " speed; check the new failure and choose a fan setting again. Nothing was changed.";
    return "the fan is held at its emergency speed after a failure; choose a fan"
           " setting explicitly, select Auto, or Reset. Nothing was changed.";
}

// The ownership a held fan has: the emergency duty, never the setting that failed.
static inline void fan_intent_hold_emergency(DesiredSettings* desired, int emergencyPercent) {
    if (!desired) return;
    desired->hasFan = true;
    desired->fanAuto = false;
    desired->fanMode = FAN_MODE_FIXED;
    desired->fanPercent = emergencyPercent;
}

// Leaves the request or intent without any fan claim.
static inline void fan_intent_strip(DesiredSettings* desired) {
    if (!desired) return;
    desired->hasFan = false;
    desired->fanAuto = true;
    desired->fanMode = FAN_MODE_AUTO;
    desired->fanPercent = 0;
    desired->fanCurve = FanCurveConfig{};
}

// The editor's record of a deliberate fan choice.  Every newly published hold
// (another fault serial, or another service or GPU behind the same serial)
// withdraws a choice made before it.
struct FanRecoveryChoice {
    gc_u32 holdSerial;
    bool chosen;
    gc_u64 authority;
};

static inline gc_u64 fan_recovery_authority(const ServiceStateEnvelope& state) {
    return (state.serviceInstanceId ^ state.gpuGeneration) * 1099511628211ull + state.gpuGeneration;
}

static inline void fan_recovery_choice_observe(FanRecoveryChoice* choice,
                                               const ServiceFanFault& fault, gc_u64 authority) {
    if (!choice) return;
    const gc_u32 serial = fan_recovery_hold_published(fault) ? fault.serial : 0;
    const bool sameAuthority = authority == choice->authority;
    choice->authority = authority;
    if (serial == choice->holdSerial && (sameAuthority || !serial)) return;
    if (serial) choice->chosen = false;
    choice->holdSerial = serial;
}

static inline void fan_recovery_choice_make(FanRecoveryChoice* choice) {
    if (choice) choice->chosen = true;
}

static inline void fan_recovery_choice_clear(FanRecoveryChoice* choice) {
    if (choice) choice->chosen = false;
}

// The failure a client that chooses a fan setting right now can have seen.
static inline gc_u32 fan_recovery_shown_serial(const ServiceFanFault& fault) {
    return fan_recovery_hold_published(fault) ? fault.serial : 0;
}

// Prepares the fan part of an editor's Apply.  Returns true when the fan was
// left out because the user did not choose it since the failure.
static inline bool fan_recovery_prepare_request(const FanRecoveryChoice& choice,
    const ServiceFanFault& fault, DesiredSettings* desired) {
    if (!desired || !desired->hasFan || !fan_recovery_hold_published(fault) ||
        choice.chosen) return false;
    fan_intent_strip(desired);
    return true;
}

static inline void fan_recovery_mark_request(ServiceRequest* request, bool chosen, gc_u32 shownSerial) {
    if (!request || !chosen || !fan_request_is_manual(request->desired)) return;
    request->flags |= (gc_u32)SERVICE_REQUEST_FLAG_FAN_RECOVERY;
    request->expectedFanFaultSerial = shownSerial;
}

// What became of a fan setting an Apply left out, from the state the Apply
// returned: a suspend or a driver reset may have ended the hold meanwhile.
static inline const char* fan_recovery_left_out_note(const ServiceFanFault& after) {
    return fan_recovery_hold_published(after)
        ? "fan stays at its emergency speed until you choose a fan setting"
        : "the driver controls the fan again; choose a fan setting to use yours";
}

static inline void fan_recovery_unmark_request(ServiceRequest* request) {
    request->flags &= ~(gc_u32)SERVICE_REQUEST_FLAG_FAN_RECOVERY;
    request->expectedFanFaultSerial = 0;
}

#endif  // GREEN_CURVE_FAN_RECOVERY_POLICY_H
