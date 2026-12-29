# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Defects in the production clients, and in what the services keep for them.

Used by sim_mutation_check.py.  The first ones are negative controls: small
errors in how an edit becomes a request, on settings other checks passed over.
"part" names the session part that has to notice (see PART_INDEX).
"""

FAN_POLICY = "source/fan_recovery_policy.h"
GUI_CAPTURE = "source/main_runtime_control.cpp"
TUI_ACTIONS = "source/linux_tui_actions.cpp"
UNMARKED_FAN_ACCEPTED = (
    "    return hold && fan_request_is_manual(desired) &&",
    "    return false && hold && fan_request_is_manual(desired) &&",
)
DORMANT_FAN_SENT = (
    "    if (!desired || !desired->hasFan || !fan_recovery_hold_published(fault) ||",
    "    if (true || !desired || !desired->hasFan || !fan_recovery_hold_published(fault) ||",
)
CHAINS = ("setting chains",)
AFTER_FAILURE = ("unrelated edit after a fan failure",)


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
    {"id": "M49_win_unmarked_fan_accepted", "suite": "win_sim", "expect": ("17410", "17411"),
     "file": FAN_POLICY, "old": UNMARKED_FAN_ACCEPTED[0], "new": UNMARKED_FAN_ACCEPTED[1],
     "desc": "The service restarts a dormant manual fan during the emergency duty"},
    {"id": "M50_win_hold_not_carried", "suite": "win_sim", "expect": ("17403", "17404", "17407"),
     "file": "source/main_service_fan_fault.cpp",
     "old": "        g_serviceFanHoldCarried = hold && !request->desired.hasFan;",
     "new": "        g_serviceFanHoldCarried = false && hold && !request->desired.hasFan;",
     "desc": "An Apply without a fan ends the emergency duty"},
    {"id": "M51_win_stale_offset_reading", "suite": "win_sim", "expect": ("17421", "17422"),
     "file": "source/main_service_apply_runtime.cpp",
     "old": "    if (desired->hasGpuOffset && !desired->resetOcBeforeApply) {",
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
    # --- Linux daemon ---
    {"id": "M57_lnx_unmarked_fan_accepted", "suite": "linux_sim", "expect": ("16303",),
     "file": FAN_POLICY, "old": UNMARKED_FAN_ACCEPTED[0], "new": UNMARKED_FAN_ACCEPTED[1],
     "desc": "The daemon restarts a dormant manual fan during the emergency duty"},
    {"id": "M58_lnx_marker_retired_unproven", "suite": "linux_sim", "expect": ("16031", "16305", "16309"),
     "file": "source/linux_apply_settlement.h",
     "old": "    const bool driverOwned = linux_backend_fans_are_auto(&ctl.gpu) ||",
     "new": "    const bool driverOwned = true || linux_backend_fans_are_auto(&ctl.gpu) ||",
     "desc": "An Apply without a fan retires the marker of a fan still under manual control"},
    {"id": "M59_lnx_partial_apply_vouches_for_all", "suite": "linux_sim", "expect": ("16037",),
     "file": "source/linux_gpu_controller.h",
     "old": "    gc_u32 rem = unverified & ~written;",
     "new": "    gc_u32 rem = 0; (void)unverified; (void)written;",
     "desc": "A partial Apply declares settings verified that it never wrote"},
)


def part_index(scenario_header):
    """Name -> number, in the order the fixture declares its parts."""
    import re
    with open(scenario_header, encoding="utf-8") as handle:
        text = handle.read()
    body = text[re.search(r"const Part parts\[", text).start():]
    names = re.findall(r"^\s*\{\"([^\"]+)\",", body, re.M)
    return {name: number for number, name in enumerate(names)}
