// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included inside linux_tui_actions.cpp's anonymous namespace.

// Writes `saved` into `slot`.  The record is the draft as it was when the user
// asked to save; tui_request_profile_save() froze it if it had to ask first.
void save_record_to_slot(TuiState* state, int slot, const DesiredSettings& saved) {
    char error[256] = {};
    if (!save_profile_to_config_path(state->configPath, slot, &saved,
                                     error, sizeof(error))) {
        set_daemon_failure(state, "Profile save failed", error);
        return;
    }
    // A draft without curve intent saves no curve.  Say so when the
    // GPU carries one Green Curve did not set, instead of reporting a
    // plain save over the curve the table shows (profile_save_policy.h).
    bool draftHasCurve = saved.hasLock && saved.lockMHz > 0;
    for (int ci = 0; ci < VF_NUM_POINTS && !draftHasCurve; ++ci)
        draftHasCurve = (saved.hasCurvePoint[ci] && saved.curvePointMHz[ci] > 0) ||
            saved.curvePointCaptured[ci] != 0;
    int omitted = 0;
    int firstOmitted = -1;
    if (!draftHasCurve && state->serviceOnline) {
        int componentKHz[VF_NUM_POINTS] = {};
        int ordinal = 0;
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            if (state->service.snapshot.curve[ci].freq_kHz == 0) continue;
            if (saved.hasGpuOffset && ordinal >= saved.gpuOffsetExcludeLowCount)
                componentKHz[ci] = saved.gpuOffsetMHz * 1000;
            ++ordinal;
        }
        omitted = profile_save_count_unsaved_programmed_points(
            state->service.snapshot.curve, state->service.snapshot.freqOffsets,
            componentKHz, &firstOmitted);
    }
    // The editor now matches what the slot holds: switching away
    // loses nothing, even before an Apply.
    tui_slot_record_note(&state->slotRecord, slot, saved);
    linux_debug_logf("profile-save: slot=%d source=staged-draft draftCurve=%d"
                     " omittedProgrammedPoints=%d firstOmitted=ci%d\n",
                     slot, draftHasCurve ? 1 : 0, omitted, firstOmitted);
    if (omitted > 0) {
        snprintf(state->status, sizeof(state->status),
            "Saved slot %d without the GPU's current VF curve: it was not set by"
            " Green Curve (%d programmed points); use Import current GPU settings",
            slot, omitted);
    } else {
        snprintf(state->status, sizeof(state->status),
                 "Saved staged values to profile slot %d", slot);
    }
    sync_startup_snapshot_after_profile_write(state, slot, true);
}
