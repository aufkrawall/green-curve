// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once

static bool service_owned_fan_is_non_auto() {
    return g_serviceHasActiveDesired && g_serviceActiveDesired.hasFan &&
        fan_owned_intent_mode(true, g_serviceActiveDesired.fanMode,
            g_serviceActiveDesired.fanAuto != 0) != FAN_MODE_AUTO;
}

// Reset holds the service runtime lock, so the worker cannot reassert its
// duty during handoff. Keep it available if the handoff fails partway.
static bool service_reset_fan_to_driver(char* detail, size_t detailSize) {
    const bool running = g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive;
    const bool ownedNonAuto = service_owned_fan_is_non_auto();
    if (!running && !ownedNonAuto && app_fan_control_known_absent()) {
        debug_log("reset fan: GPU has no controllable fan; no driver handoff needed\n");
        return true;
    }
    if (!running && !ownedNonAuto && g_app.activeFanMode == FAN_MODE_AUTO &&
        live_fan_policy_readback_complete() && g_app.fanIsAuto)
        return true;
    if (!nvml_set_fan_auto(detail, detailSize) ||
        (!live_fan_policy_readback_complete() && !live_fan_policy_readback_unsupported())) {
        if (!detail[0]) set_message(detail, detailSize, "Driver Auto could not be verified");
        debug_log("reset fan: driver handoff failed, runtime retained=%d ownedNonAuto=%d (%s)\n",
            running ? 1 : 0, ownedNonAuto ? 1 : 0, detail);
        return false;
    }
    stop_fan_curve_runtime();
    g_app.activeFanMode = FAN_MODE_AUTO;
    g_app.activeFanFixedPercent = 0;
    debug_log("reset fan: driver handoff verified, previous runtime=%d ownedNonAuto=%d policyReadback=%s\n",
        running ? 1 : 0, ownedNonAuto ? 1 : 0,
        live_fan_policy_readback_complete() ? "verified" : "unsupported");
    return true;
}

// Called with the runtime lock after the pipe workers have drained. Cooling
// handback is independent of the clock Reset and its VF preflight.
static bool service_shutdown_owned_fan() {
    if (!g_app.fanCurveRuntimeActive && !g_app.fanFixedRuntimeActive &&
        !service_owned_fan_is_non_auto())
        return true;
    ServiceHardwareWorkScope hardwareWork("shutdown fan handback");
    FanEmergencyHandbackReport report = {};
    char fanDetail[192] = {};
    const bool autoVerified = nvml_emergency_fan_handback(
        &report, fanDetail, sizeof(fanDetail));
    if (autoVerified) {
        stop_fan_curve_runtime();
        g_app.activeFanMode = FAN_MODE_AUTO;
        g_app.activeFanFixedPercent = 0;
        debug_log("service_main: shutdown fan handback verified Auto (%s)\n",
            fanDetail[0] ? fanDetail : "ok");
        return true;
    }
    debug_log("service_main: shutdown fan handback outcome=%s (%s)\n",
        fan_emergency_handback_outcome_name(report.outcome),
        report.summary[0] ? report.summary : (fanDetail[0] ? fanDetail : "unknown"));
    return fan_emergency_handback_is_safe(report.outcome);
}

static void service_reset_retain_owned_fan(int fanMode, int fanPercent, const FanCurveConfig* fanCurve) {
    EnterCriticalSection(&g_appLock);
    initialize_desired_settings_defaults(&g_serviceActiveDesired);
    g_serviceActiveDesired.lockCi = -1;
    g_serviceActiveDesired.hasFan = true;
    g_serviceActiveDesired.fanAuto = false;
    g_serviceActiveDesired.fanMode = fanMode == FAN_MODE_CURVE ? FAN_MODE_CURVE : FAN_MODE_FIXED;
    g_serviceActiveDesired.fanPercent = fanPercent;
    if (fanCurve) g_serviceActiveDesired.fanCurve = *fanCurve;
    else g_serviceActiveDesired.fanCurve = g_app.activeFanCurve;
    g_serviceHasActiveDesired = true;
    g_serviceActiveDesiredGpu = g_app.selectedGpu;
    LeaveCriticalSection(&g_appLock);
}

static void service_reset_retain_running_fan() {
    service_reset_retain_owned_fan(
        g_app.fanCurveRuntimeActive ? FAN_MODE_CURVE : FAN_MODE_FIXED,
        g_app.activeFanFixedPercent, &g_app.activeFanCurve);
}
