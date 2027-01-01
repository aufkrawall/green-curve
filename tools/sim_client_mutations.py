# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Defects in the production clients, and in what the services keep for them.

Used by sim_mutation_check.py.  The first ones are negative controls: small
errors in how an edit becomes a request, on settings other checks passed over.
"part" names the session part that has to notice (see PART_INDEX).
"""

FAN_POLICY = "source/fan_recovery_policy.h"
DOMAINS = "source/unverified_domains_policy.h"
GUI_CAPTURE = "source/main_runtime_control.cpp"
TUI_ACTIONS = "source/linux_tui_actions.cpp"
UNMARKED_FAN_ACCEPTED = (
    "    if (!hold || !fan_request_is_manual(desired)) return FAN_RECOVERY_ALLOWED;",
    "    if (true || !hold || !fan_request_is_manual(desired)) return FAN_RECOVERY_ALLOWED;",
)
OLDER_FAILURE_ANSWERED = (
    "    return answeredSerial == holdSerial ? FAN_RECOVERY_ALLOWED : FAN_RECOVERY_OUTDATED;",
    "    return answeredSerial || holdSerial ? FAN_RECOVERY_ALLOWED : FAN_RECOVERY_OUTDATED;",
)
EVERYTHING_CONFIRMED = (
    "    return unverified & ~written;",
    "    (void)written; return unverified & 0u;",
)
DORMANT_FAN_SENT = (
    "    if (!desired || !desired->hasFan || !fan_recovery_hold_published(fault) ||",
    "    if (true || !desired || !desired->hasFan || !fan_recovery_hold_published(fault) ||",
)
CHAINS = ("setting chains",)
AFTER_FAILURE = ("unrelated edit after a fan failure",)
EARLIER_FAILURE = ("fan choice for an earlier failure",)
TWO_WINDOWS = ("concurrent windows",)
ON_SCREEN = ("controls on the screen",)
FAILED_RESTORE = ("failed restore after a suspend",)
FAILED_RESUME = ("settings lost in a resume",)
DRIVER_AUTO = ("driver takes the fan back",)
HELD_DUTY = ("choosing the held duty",)
FAILED_APPLY = ("what a failed Apply says",)
NO_BASELINE = ("unconfirmed without a baseline reset",)
WINDOW_CHOICE = ("fan choice survives the window",)
FAN_ROW = ("fan row after a merge",)
DETACHED = ("draft stays with its GPU",)


def _part(names):
    return tuple(f"part:{name}" for name in names)


CLIENT_MUTATIONS = (
    # --- Windows window, queue and pipe client ---
    {"id": "M44_gui_ignores_offset_150", "suite": "win_gui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": GUI_CAPTURE,
     "old": "        desired->gpuOffsetMHz = gpuOffsetMHz;",
     "new": "        desired->gpuOffsetMHz = gpuOffsetMHz == 150 ? currentGpuOffsetMHz : gpuOffsetMHz;",
     "desc": "The window sends the previous offset for one intermediate value (+150)"},
    {"id": "M45_gui_ignores_lock_move", "suite": "win_gui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": GUI_CAPTURE,
     "old": "        desired->lockCi = lockCi;",
     "new": "        static int firstLockCi = lockCi; desired->lockCi = firstLockCi;",
     "desc": "The window keeps sending the first lock point after the lock was moved"},
    {"id": "M46_gui_ignores_hysteresis_4", "suite": "win_gui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": "source/fan_curve_dialog.cpp",
     "old": "    preview.hysteresisC = fan_curve_dialog_combo_value(g_fanCurveDialog.hysteresisCombo, preview.hysteresisC);",
     "new": "    const int chosenHysteresisC = fan_curve_dialog_combo_value(g_fanCurveDialog.hysteresisCombo, preview.hysteresisC);\n"
            "    if (chosenHysteresisC != 4) preview.hysteresisC = chosenHysteresisC;",
     "desc": "The fan curve dialog ignores one hysteresis value (4)"},
    {"id": "M47_gui_sends_dormant_fan", "suite": "win_gui", "parts": AFTER_FAILURE, "expect": _part(AFTER_FAILURE),
     "file": FAN_POLICY, "old": DORMANT_FAN_SENT[0], "new": DORMANT_FAN_SENT[1],
     "desc": "An unrelated edit carries the fan setting from before the failure"},
    {"id": "M48_gui_newer_draft_lost", "suite": "win_gui", "parts": ("writes in progress",),
     "expect": _part(("writes in progress",)),
     "file": "source/gui_draft_policy.h",
     "old": "    return dirty && startedByUserHere && revisionAtStart != revisionNow;",
     "new": "    return false && dirty && startedByUserHere && revisionAtStart != revisionNow;",
     "desc": "A finishing write throws away what was edited meanwhile"},
    # --- Windows service ---
    {"id": "M49_win_unmarked_fan_accepted", "suite": "win_sim", "expect": ("17410", "17411", "17441"),
     "file": FAN_POLICY, "old": UNMARKED_FAN_ACCEPTED[0], "new": UNMARKED_FAN_ACCEPTED[1],
     "desc": "The service restarts a dormant manual fan during the emergency duty"},
    {"id": "M50_win_hold_not_carried", "suite": "win_sim", "expect": ("17403", "17404", "17407"),
     "file": "source/main_service_fan_fault.cpp",
     "old": "    if (!hold || desired.hasFan) return false;",
     "new": "    if (true || !hold || desired.hasFan) return false;",
     "desc": "An Apply without a fan ends the emergency duty"},
    {"id": "M51_win_stale_offset_reading", "suite": "win_sim", "expect": ("17421", "17422", "17463"),
     "file": "source/main_service_apply_runtime.cpp",
     "old": "    if ((desired->hasGpuOffset && !desired->resetOcBeforeApply) || unverifiedBefore) {",
     "new": "    if (false && desired->hasGpuOffset && !desired->resetOcBeforeApply) {",
     "desc": "An offset lost in a suspend is taken for present"},
    {"id": "M52_win_reset_drops_vf_offset", "suite": "win_sim", "expect": ("17425",),
     "file": "source/service_scoped_apply_policy.h",
     "old": "    if (!viaVf) return false;",
     "new": "    if (viaVf || !viaVf) return false;",
     "desc": "A lock-only reset drops an offset the service still reports"},
    {"id": "M60_win_lock_marker_survives_recovery", "suite": "win_sim", "expect": ("17432",),
     "file": "source/gpu_backend_apply_failure.h",
     "old": "        service_clear_lock_markers(&g_app);",
     "new": "",
     "desc": "A lock undone by recovery still blocks memory changes"},
    {"id": "M61_win_older_failure_answered", "suite": "win_sim", "expect": ("17441",),
     "file": FAN_POLICY, "old": OLDER_FAILURE_ANSWERED[0], "new": OLDER_FAILURE_ANSWERED[1],
     "desc": "A fan choice made for an earlier failure ends the hold of a newer one"},
    {"id": "M62_win_editor_revision_ignored", "suite": "win_sim", "expect": ("17453",),
     "file": "source/service_control_state.h",
     "old": "    if (!request->expectedControlRevision) return true;",
     "new": "    if (true || !request->expectedControlRevision) return true;",
     "desc": "The service writes a draft that was built on settings which changed since"},
    {"id": "M63_win_fan_apply_vouches_for_all", "suite": "win_sim", "expect": ("17468",),
     "file": DOMAINS, "old": EVERYTHING_CONFIRMED[0], "new": EVERYTHING_CONFIRMED[1],
     "desc": "A fan-only Apply confirms graphics settings a failed restore left out"},
    {"id": "M64_win_lost_lock_shown_active", "suite": "win_sim", "expect": ("17466",),
     "file": "source/main_state_sync.cpp",
     "old": "    if (lockNotInForce) {",
     "new": "    if (false && lockNotInForce) {",
     "desc": "A lock that could not be restored is published as running"},
    {"id": "M65_win_hold_outlives_driver_auto", "suite": "win_sim", "expect": ("17483",),
     "file": "source/main_service_fan_worker.cpp",
     "old": "    if (!live_fan_policy_readback_complete() || !g_app.fanIsAuto) return false;",
     "new": "    if (true || !live_fan_policy_readback_complete() || !g_app.fanIsAuto) return false;",
     "desc": "A fan is reported as held although the driver controls it again"},
    {"id": "M66_win_hold_carry_leaks", "suite": "win_sim", "expect": ("17443", "17493"),
     "file": "source/main_service_pipe_switch.cpp",
     "old": "        const bool fanHoldKept = service_fan_hold_kept_locked(request->desired);",
     "new": "        static bool fanHoldKept = false;\n"
            "        if (service_fan_hold_kept_locked(request->desired)) fanHoldKept = true;",
     "desc": "Whether one Apply keeps a held fan leaks into the next one"},
    {"id": "M67_gui_restores_old_draft", "suite": "win_gui", "parts": TWO_WINDOWS, "expect": _part(TWO_WINDOWS),
     "file": "source/gui_draft_rebase.h",
     "old": "    if (!settingsMoved || !gui_state_dirty() || !g_guiEditorCleanImage.valid ||",
     "new": "    if (true || !settingsMoved || !gui_state_dirty() || !g_guiEditorCleanImage.valid ||",
     "desc": "A draft puts back everything another window changed or reset"},
    {"id": "M68_gui_chooses_the_fan_itself", "suite": "win_gui", "parts": EARLIER_FAILURE, "expect": _part(EARLIER_FAILURE),
     "file": "source/gui_fan_recovery.h",
     "old": "        gui_set_window_text_if_changed(g_app.hFanEdit, g_app.guiDraft.fanFixedText);\n"
            "        end_programmatic_edit_update();",
     "new": "        end_programmatic_edit_update();\n"
            "        gui_set_window_text_if_changed(g_app.hFanEdit, g_app.guiDraft.fanFixedText);",
     "desc": "Withdrawing an outdated fan setting counts as the user choosing 100 %"},
    {"id": "M69_gui_shows_lost_settings", "suite": "win_gui", "parts": FAILED_RESTORE, "expect": _part(FAILED_RESTORE),
     "file": DOMAINS,
     "old": "    if (unverified & UNVERIFIED_GRAPHICS_DOMAINS) {",
     "new": "    if (false && (unverified & UNVERIFIED_GRAPHICS_DOMAINS)) {",
     "desc": "The window shows a lock and an offset the GPU lost as running"},
    {"id": "M77_gui_control_hidden", "suite": "win_gui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": "source/ui_main_layout.cpp",
     "old": "    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);",
     "new": "    show = show && hwnd != g_app.hMemOffsetEdit;\n"
            "    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);",
     "desc": "The memory field exists but no user can see it"},
    {"id": "M78_gui_control_misrouted", "suite": "win_gui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": "source/ui_main_controls.cpp",
     "old": "(HMENU)(INT_PTR)(LOCK_BASE_ID + vi)",
     "new": "(HMENU)(INT_PTR)(LOCK_BASE_ID + vi + 1)",
     "desc": "A lock box locks the neighbouring point"},
    # --- Linux terminal editor ---
    {"id": "M53_tui_ignores_offset_150", "suite": "linux_tui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": TUI_ACTIONS,
     "old": "            desired.gpuOffsetMHz = clamp_int(value, -1000, 1000);",
     "new": "            if (value != 150) desired.gpuOffsetMHz = clamp_int(value, -1000, 1000);",
     "desc": "The editor keeps the previous offset for one intermediate value (+150)"},
    {"id": "M54_tui_ignores_lock_move", "suite": "linux_tui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": TUI_ACTIONS,
     "old": "        state->desired.lockCi = index;",
     "new": "        static int firstLockCi = index; state->desired.lockCi = firstLockCi;",
     "desc": "The editor keeps the first lock point after the lock was moved"},
    {"id": "M55_tui_ignores_hysteresis_4", "suite": "linux_tui", "parts": CHAINS, "expect": _part(CHAINS),
     "file": TUI_ACTIONS,
     "old": "            desired.fanCurve.hysteresisC = clamp_int(",
     "new": "            if (value != 4) desired.fanCurve.hysteresisC = clamp_int(",
     "desc": "The editor ignores one hysteresis value (4)"},
    {"id": "M56_tui_sends_dormant_fan", "suite": "linux_tui", "parts": AFTER_FAILURE, "expect": _part(AFTER_FAILURE),
     "file": FAN_POLICY, "old": DORMANT_FAN_SENT[0], "new": DORMANT_FAN_SENT[1],
     "desc": "An unrelated edit carries the fan setting from before the failure"},
    {"id": "M70_tui_control_not_drawn", "suite": "linux_tui", "parts": ON_SCREEN, "expect": _part(ON_SCREEN),
     "file": "source/linux_tui_layout_fan_profiles.cpp",
     "old": "            c->register_action(TuiRect{zeroX, y + 2, 22, 1},\n                ACTION_FAN_ZERO_RPM_TOGGLE);",
     "new": "",
     "desc": "A control is on no screen although its action still works"},
    {"id": "M71_tui_control_misrouted", "suite": "linux_tui", "parts": ON_SCREEN, "expect": _part(ON_SCREEN),
     "file": "source/linux_tui_layout_fan_profiles.cpp",
     "old": "\"Fixed fan\", TUI_FIELD_FAN_FIXED,",
     "new": "\"Fixed fan\", TUI_FIELD_FAN_POLL,",
     "desc": "The fan duty field opens another setting"},
    {"id": "M72_tui_emergency_after_driver_auto", "suite": "linux_tui", "parts": DRIVER_AUTO, "expect": _part(DRIVER_AUTO),
     "file": FAN_POLICY,
     "old": "    return fan_recovery_hold_published(after)\n        ?",
     "new": "    return fan_recovery_hold_published(after) || true\n        ?",
     "desc": "The editor says the fan runs at its emergency speed although the driver has it"},
    # --- Linux daemon ---
    {"id": "M73_lnx_older_failure_answered", "suite": "linux_sim", "expect": ("21452",),
     "file": FAN_POLICY, "old": OLDER_FAILURE_ANSWERED[0], "new": OLDER_FAILURE_ANSWERED[1],
     "desc": "A fan choice made for an earlier failure ends the hold of a newer one"},
    {"id": "M74_lnx_editor_revision_ignored", "suite": "linux_sim", "expect": ("21436",),
     "file": "source/linux_control_revision.h",
     "old": "    if (!req->expectedControlRevision) return true;",
     "new": "    if (true || !req->expectedControlRevision) return true;",
     "desc": "The daemon writes a draft that was built on settings which changed since"},
    {"id": "M75_lnx_hold_outlives_driver_auto", "suite": "linux_sim", "expect": ("21447", "21448"),
     "file": "source/linux_fan_driver_return.h",
     "old": "    if (!linux_daemon_fan_in_emergency_hold(ctl) || !ctl.gpuReady ||",
     "new": "    if (true || !linux_daemon_fan_in_emergency_hold(ctl) || !ctl.gpuReady ||",
     "desc": "The daemon keeps reporting a held fan although the driver controls it again"},
    {"id": "M76_lnx_repair_refused", "suite": "linux_tui", "parts": FAILED_RESUME, "expect": _part(FAILED_RESUME),
     "file": "source/linux_daemon.cpp",
     "old": "            const gc_u32 unverifiedAfter = linux_daemon_remaining_unverified_after_apply(",
     "new": "            if (unverifiedBefore) { resp->status = SERVICE_STATUS_ERROR; break; }\n"
            "            const gc_u32 unverifiedAfter = linux_daemon_remaining_unverified_after_apply(",
     "desc": "Applying lost settings again is refused; only Reset works"},
    {"id": "M57_lnx_unmarked_fan_accepted", "suite": "linux_sim", "expect": ("21303",),
     "file": FAN_POLICY, "old": UNMARKED_FAN_ACCEPTED[0], "new": UNMARKED_FAN_ACCEPTED[1],
     "desc": "The daemon restarts a dormant manual fan during the emergency duty"},
    {"id": "M58_lnx_marker_retired_unproven", "suite": "linux_sim", "expect": ("21031", "21305", "21309"),
     "file": "source/linux_apply_settlement.h",
     "old": "    const bool driverOwned = linux_backend_fans_are_auto(&ctl.gpu) ||",
     "new": "    const bool driverOwned = true || linux_backend_fans_are_auto(&ctl.gpu) ||",
     "desc": "An Apply without a fan retires the marker of a fan still under manual control"},
    {"id": "M59_lnx_partial_apply_vouches_for_all", "suite": "linux_sim", "expect": ("21037",),
     "file": DOMAINS, "old": EVERYTHING_CONFIRMED[0], "new": EVERYTHING_CONFIRMED[1],
     "desc": "A partial Apply declares settings verified that it never wrote"},
    {"id": "M153_lnx_lost_settings_shown_as_active", "suite": "linux_tui", "parts": FAILED_RESUME, "expect": _part(FAILED_RESUME),
     "file": "source/linux_tui_desired_runtime.cpp",
     "old": "    if (response.state.gpuPhase == SERVICE_GPU_PHASE_READY) return response.state.unverifiedDomains;",
     "new": "    if (response.state.gpuPhase == SERVICE_GPU_PHASE_READY) return 0u;",
     "desc": "The editor shows settings a failed resume lost, and the next edit writes them unseen"},
    {"id": "M154_lnx_refresh_drops_a_held_choice", "suite": "linux_tui", "parts": HELD_DUTY, "expect": _part(HELD_DUTY),
     "file": TUI_ACTIONS,
     "old": "    if (!state->dirty && state->fanChoice.chosen && fan_recovery_hold_published",
     "new": "    if (false && !state->dirty && state->fanChoice.chosen && fan_recovery_hold_published",
     "desc": "Choosing the duty a held fan runs at is forgotten a second later"},
    {"id": "M155_lnx_failed_apply_called_unwritten", "suite": "linux_tui", "parts": FAILED_APPLY, "expect": _part(FAILED_APPLY),
     "file": "source/linux_tui_mutation_actions.cpp",
     "old": "    if (response.status == SERVICE_STATUS_STALE_STATE && (rebase.moved",
     "new": "    if ((rebase.moved",
     "desc": "A half-written Apply is reported as 'nothing was written'"},
    {"id": "M156_lnx_missing_reset_blocks_the_apply", "suite": "linux_tui", "parts": NO_BASELINE, "expect": _part(NO_BASELINE),
     "file": "source/linux_tui_mutation_actions.cpp",
     "old": "        normalized.resetOcBeforeApply = canReset;",
     "new": "        normalized.resetOcBeforeApply = true;",
     "desc": "The editor asks for a baseline reset the GPU does not offer"},
    {"id": "M157_lnx_hold_survives_a_resume", "suite": "linux_sim", "parts": ("--suites=9-9",), "expect": ("22521",),
     "file": "source/linux_auto_restore_runtime.h",
     "old": "        // A fan held since before the suspend is the driver's again all the same.\n"
            "        daemon_fan_reconcile_driver_auto(ctl, \"after the resume\");\n",
     "new": "",
     "desc": "Without saved settings a held fan stays reported as held after a suspend"},
    {"id": "M158_lnx_returned_fan_not_on_record", "suite": "linux_sim", "parts": ("--suites=9-9",), "expect": ("22522",),
     "file": "source/linux_fan_driver_return.h",
     "old": "    if (ctl.stateUncertain && !daemon_record_fan_returned(",
     "new": "    if (false && !daemon_record_fan_returned(",
     "desc": "The saved record keeps claiming a fan the driver took back"},
    {"id": "M159_win_save_takes_the_choice_back", "suite": "win_gui", "parts": WINDOW_CHOICE, "expect": _part(WINDOW_CHOICE),
     "file": "source/main_gpu_state.cpp",
     "old": "    if (!dirty && !programmatic_edit_update_active()) fan_recovery_choice_clear",
     "new": "    if (!dirty) fan_recovery_choice_clear",
     "desc": "Saving or releasing a lock takes back how the user answered a fan failure"},
    {"id": "M160_win_merge_takes_the_choice_back", "suite": "win_gui", "parts": WINDOW_CHOICE, "expect": _part(WINDOW_CHOICE),
     "file": "source/gui_draft_rebase.h",
     "old": "    if (g_guiDraftRebase.draft.fanChoice.chosen && g_guiDraftRebase.draft.fanChoice.holdSerial)",
     "new": "    if (false && g_guiDraftRebase.draft.fanChoice.chosen)",
     "desc": "Another window's Apply takes back how the user answered a fan failure"},
    {"id": "M161_win_every_fan_field_enabled", "suite": "win_gui", "parts": FAN_ROW, "expect": _part(FAN_ROW),
     "file": "source/gui_service_state.cpp",
     "old": "        begin_programmatic_edit_update();\n        update_fan_controls_enabled_state();\n        end_programmatic_edit_update();\n",
     "new": "        for (HWND control : {g_app.hFanModeCombo, g_app.hFanEdit, g_app.hFanCurveBtn}) EnableWindow(control, TRUE);\n",
     "desc": "After a merge the fan row shows the other mode and takes input for both"},
    {"id": "M162_win_draft_on_another_gpu", "suite": "win_gui", "parts": DETACHED, "expect": _part(DETACHED),
     "file": "source/gui_service_state.cpp",
     "old": "            if (gui_state_dirty() && g_app.guiDraft.attached) gui_project_attached",
     "new": "            if (gui_state_dirty()) gui_project_attached",
     "desc": "The curve drafted for one GPU stands in the fields of another"},
)


def part_index(scenario_header):
    """Name -> number, in the order the fixture declares its parts."""
    import re
    with open(scenario_header, encoding="utf-8") as handle:
        text = handle.read()
    body = text[re.search(r"const Part parts\[", text).start():]
    names = re.findall(r"^\s*\{\"([^\"]+)\",", body, re.M)
    return {name: number for number, name in enumerate(names)}
