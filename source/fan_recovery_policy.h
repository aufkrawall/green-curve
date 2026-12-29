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
//   * Without the mark the service refuses manual fan control during a hold.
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

static inline bool fan_recovery_request_refused(bool hold, const DesiredSettings& desired,
                                                gc_u32 requestFlags) {
    return hold && fan_request_is_manual(desired) &&
        (requestFlags & SERVICE_REQUEST_FLAG_FAN_RECOVERY) == 0;
}

static inline const char* fan_recovery_refusal_text() {
    return "the fan is held at its emergency speed after a failure; choose a fan"
           " setting explicitly, select Auto, or Reset. Nothing was changed.";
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
// (or another fault serial) withdraws a choice made before it.
struct FanRecoveryChoice {
    gc_u32 holdSerial;
    bool chosen;
};

static inline void fan_recovery_choice_observe(FanRecoveryChoice* choice,
                                               const ServiceFanFault& fault) {
    if (!choice) return;
    const gc_u32 serial = fan_recovery_hold_published(fault) ? fault.serial : 0;
    if (serial == choice->holdSerial) return;
    if (serial) choice->chosen = false;
    choice->holdSerial = serial;
}

static inline void fan_recovery_choice_make(FanRecoveryChoice* choice) {
    if (choice) choice->chosen = true;
}

static inline void fan_recovery_choice_clear(FanRecoveryChoice* choice) {
    if (choice) choice->chosen = false;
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

static inline gc_u32 fan_recovery_request_flag(bool chosen, const DesiredSettings& desired) {
    return chosen && fan_request_is_manual(desired)
        ? (gc_u32)SERVICE_REQUEST_FLAG_FAN_RECOVERY : 0u;
}

#endif  // GREEN_CURVE_FAN_RECOVERY_POLICY_H
