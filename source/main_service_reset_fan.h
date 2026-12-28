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
    char fanDetail[192] = {};
    if (service_reset_fan_to_driver(fanDetail, sizeof(fanDetail))) return true;
    char emergencyDetail[192] = {};
    const bool emergencyOk = nvml_set_fan_manual(FAN_RUNTIME_EMERGENCY_PERCENT,
        nullptr, emergencyDetail, sizeof(emergencyDetail));
    debug_log("service_main: shutdown fan Auto failed (%s); emergency %d%% ok=%d (%s)\n",
        fanDetail, FAN_RUNTIME_EMERGENCY_PERCENT, emergencyOk ? 1 : 0, emergencyDetail);
    return emergencyOk;
}

// Called with the runtime lock when a failed Apply is about to retire active
// ownership and stop the fan worker (service_disable_automatic_restore).
// Without this handback, an active manual curve or fixed duty would stay
// stranded on the GPU with no worker left to adjust it as load rises.
static void service_release_owned_fan_on_write_failure(const char* origin) {
    const bool running = g_app.fanCurveRuntimeActive || g_app.fanFixedRuntimeActive;
    const bool ownedNonAuto = service_owned_fan_is_non_auto();
    if (!running && !ownedNonAuto) return;
    const char* where = (origin && origin[0]) ? origin : "failed apply";
    if (g_app.deviceRemoved || nvml_crash_recovery_active()) {
        debug_log("apply failure fan handback: skipping NVML release during %s"
                  " (deviceRemoved=%d crashRecovery=%d)\n",
            where, g_app.deviceRemoved ? 1 : 0,
            nvml_crash_recovery_active() ? 1 : 0);
        return;
    }
    char fanDetail[192] = {};
    if (service_reset_fan_to_driver(fanDetail, sizeof(fanDetail))) {
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
        debug_log("apply failure fan handback: returned owned manual fan to driver Auto (%s)\n",
            where);
        return;
    }
    char emergencyDetail[192] = {};
    const bool emergencyOk = nvml_set_fan_manual(FAN_RUNTIME_EMERGENCY_PERCENT,
        nullptr, emergencyDetail, sizeof(emergencyDetail));
    stop_fan_curve_runtime();
    populate_control_state(&g_serviceControlState);
    g_serviceControlStateValid = true;
    debug_log("apply failure fan handback: driver Auto failed during %s (%s);"
              " emergency %d%% ok=%d (%s)\n",
        where, fanDetail[0] ? fanDetail : "unknown",
        FAN_RUNTIME_EMERGENCY_PERCENT, emergencyOk ? 1 : 0,
        emergencyDetail[0] ? emergencyDetail : "none");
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
