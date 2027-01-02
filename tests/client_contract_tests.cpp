// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// client_contract_tests.cpp -- the pure decisions between what a user edited
// and what a request may change (17300-17399): fan choice after a failure,
// drafts that follow or resist the live settings, and what a client may ask for.

#include "gpu_core.h"
#include "platform.h"
#include "service_protocol_validation.h"
#include "fan_recovery_policy.h"
#include "fan_intent_policy.h"
#include "gpu_lock_ownership_policy.h"
#include "gui_draft_policy.h"
#include "linux_curve_targets.h"
#include "linux_daemon_deadline_policy.h"
#include "linux_tui_draft_rebase.h"
#include "service_scoped_apply_policy.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace {

DesiredSettings blank() {
    DesiredSettings d{};
    d.lockCi = -1;
    d.fanAuto = true;
    d.fanMode = FAN_MODE_AUTO;
    return d;
}

DesiredSettings with_fan(int mode, int percent) {
    DesiredSettings d = blank();
    d.hasFan = true;
    d.fanAuto = mode == FAN_MODE_AUTO;
    d.fanMode = mode;
    d.fanPercent = percent;
    return d;
}

int fan_after_a_failure() {
    ServiceFanFault fault{};
    fault.kind = SERVICE_FAN_FAULT_NONE;
    if (fan_recovery_hold_published(fault)) return 17300;
    fault.kind = SERVICE_FAN_FAULT_NONE + 1;
    fault.serial = 7;
    fault.handback = SERVICE_FAN_HANDBACK_DRIVER_AUTO;
    if (fan_recovery_hold_published(fault)) return 17301;  // the driver has the fan again
    fault.handback = SERVICE_FAN_HANDBACK_DRIVER_AUTO + 1;
    if (!fan_recovery_hold_published(fault)) return 17302;

    // A fan setting that was already in the draft is not a choice.
    FanRecoveryChoice choice{};
    fan_recovery_choice_make(&choice);
    fan_recovery_choice_observe(&choice, fault, 1);
    if (choice.chosen) return 17303;
    DesiredSettings d = with_fan(FAN_MODE_FIXED, 40);
    d.hasMemOffset = true;
    d.memOffsetMHz = 100;
    if (!fan_recovery_prepare_request(choice, fault, &d) || d.hasFan || !d.hasMemOffset) return 17304;
    // One made while the hold is shown is, and seeing the same hold again
    // does not take it back.  A new failure does.
    fan_recovery_choice_make(&choice);
    fan_recovery_choice_observe(&choice, fault, 1);
    d = with_fan(FAN_MODE_FIXED, 40);
    if (!choice.chosen || fan_recovery_prepare_request(choice, fault, &d) || !d.hasFan) return 17305;
    std::unique_ptr<ServiceRequest> r(new ServiceRequest{});
    r->desired = with_fan(FAN_MODE_AUTO, 0);
    fan_recovery_mark_request(r.get(), true, 7);
    if (r->flags || r->expectedFanFaultSerial) return 17306;
    r->desired = d;
    fan_recovery_mark_request(r.get(), false, 7);
    if (r->flags || r->expectedFanFaultSerial) return 17306;
    fan_recovery_mark_request(r.get(), true, 7);
    if (r->flags != SERVICE_REQUEST_FLAG_FAN_RECOVERY || r->expectedFanFaultSerial != 7) return 17306;
    fan_recovery_unmark_request(r.get());
    if (r->flags || r->expectedFanFaultSerial) return 17306;
    fault.serial = 8;
    fan_recovery_choice_observe(&choice, fault, 1);
    if (choice.chosen) return 17307;
    // The same serial from another service or GPU is another failure.
    fan_recovery_choice_make(&choice);
    fan_recovery_choice_observe(&choice, fault, 2);
    if (choice.chosen) return 17307;

    // The service itself refuses an unmarked manual fan, never Auto or an
    // Apply without a fan.
    const gc_u32 marked = SERVICE_REQUEST_FLAG_FAN_RECOVERY;
    if (fan_recovery_request_verdict(true, 8, d, 0, 0) != FAN_RECOVERY_NOT_CHOSEN ||
        fan_recovery_request_verdict(true, 8, d, 0, 8) != FAN_RECOVERY_NOT_CHOSEN ||
        fan_recovery_request_verdict(true, 8, d, marked, 7) != FAN_RECOVERY_OUTDATED ||
        fan_recovery_request_verdict(true, 8, d, marked, 9) != FAN_RECOVERY_OUTDATED ||
        fan_recovery_request_verdict(true, 8, d, marked, 0) != FAN_RECOVERY_OUTDATED ||
        fan_recovery_request_verdict(true, 8, d, marked, 8) != FAN_RECOVERY_ALLOWED ||
        fan_recovery_request_verdict(false, 0, d, 0, 0) != FAN_RECOVERY_ALLOWED ||
        fan_recovery_request_verdict(true, 8, with_fan(FAN_MODE_AUTO, 0), 0, 0) != FAN_RECOVERY_ALLOWED ||
        fan_recovery_request_verdict(true, 8, blank(), 0, 0) != FAN_RECOVERY_ALLOWED) return 17308;
    if (!std::strstr(fan_recovery_left_out_note(fault), "emergency")) return 17308;
    fault.handback = SERVICE_FAN_HANDBACK_DRIVER_AUTO;
    if (std::strstr(fan_recovery_left_out_note(fault), "emergency")) return 17308;

    // During an Apply the running fixed duty counts, not the outgoing intent.
    if (service_fixed_fan_target(true, 61, 40, 38) != 61 || service_fixed_fan_target(false, 61, 40, 38) != 40 ||
        service_fixed_fan_target(false, 0, 0, 38) != 38) return 17309;
    return 0;
}

int recovery_marks_on_the_wire() {
    std::unique_ptr<ServiceRequest> r(new ServiceRequest{});
    r->magic = SERVICE_PROTOCOL_MAGIC;
    r->version = SERVICE_PROTOCOL_VERSION;
    r->command = SERVICE_CMD_APPLY;
    r->callerPid = 1;
    r->operationId = 5;
    r->applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
    r->expectedServiceInstanceId = 11;
    r->expectedGpuGeneration = 1;
    r->targetGpu.valid = true;
    r->desired = with_fan(FAN_MODE_FIXED, 50);
    r->flags = SERVICE_REQUEST_FLAG_FAN_RECOVERY;
    r->expectedControlRevision = 3;
    const char* why = service_request_reject_reason(r.get());
    if (why) {
        std::fprintf(stderr, "a marked fan choice was rejected: %s\n", why);
        return 17310;
    }
    r->flags = 0;
    r->expectedFanFaultSerial = 4;  // an answer without the mark
    why = service_request_reject_reason(r.get());
    if (!why || !std::strstr(why, "fan recovery")) return 17313;
    r->flags = SERVICE_REQUEST_FLAG_FAN_RECOVERY;
    r->expectedFanFaultSerial = 0;
    r->desired = blank();
    r->desired.hasMemOffset = true;
    why = service_request_reject_reason(r.get());
    if (!why || !std::strstr(why, "fan recovery")) return 17311;
    r->flags = 0;
    r->desired = blank();
    r->command = SERVICE_CMD_RESET;
    why = service_request_reject_reason(r.get());
    if (!why || !std::strstr(why, "control revision")) return 17312;
    return 0;
}

int drafts_and_live_changes() {
    const DesiredSettings before = with_fan(FAN_MODE_FIXED, 50);
    DesiredSettings after = before;
    after.hasMemOffset = true;
    after.memOffsetMHz = 300;
    after.fanPercent = 60;
    // Untouched settings follow, edited ones stay, and only an edited one
    // whose live value moved too is a conflict.
    DesiredSettings draft = before;
    draft.hasPowerLimit = true;
    draft.powerLimitPct = 90;
    TuiDraftRebase r = tui_draft_rebase(before, after, &draft);
    if (r.moved != (unsigned)(TUI_DRAFT_GROUP_MEMORY | TUI_DRAFT_GROUP_FAN) || r.conflicts) return 17320;
    if (draft.memOffsetMHz != 300 || draft.fanPercent != 60 || draft.powerLimitPct != 90) return 17321;
    draft = before;
    draft.fanPercent = 45;
    r = tui_draft_rebase(before, after, &draft);
    if (r.conflicts != (unsigned)TUI_DRAFT_GROUP_FAN || draft.fanPercent != 45 || draft.memOffsetMHz != 300) return 17322;
    draft = before;
    draft.fanPercent = 60;  // the same edit on both sides
    if (tui_draft_rebase(before, after, &draft).conflicts) return 17323;
    // Precise scalar flags never end up under DESIRED_SCOPE_LEGACY after rebase.
    {
        DesiredSettings b = blank();
        DesiredSettings a = blank();
        a.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
        a.hasPowerLimit = 1;
        a.powerLimitRatio = 1;
        a.powerRatioNumerator = 9;
        a.powerRatioDenominator = 10;
        DesiredSettings d = b;
        d.hasGpuOffset = 1;
        d.gpuOffsetMHz = 50;
        a.hasGpuOffset = 1;
        a.gpuOffsetMHz = 25;
        r = tui_draft_rebase(b, a, &d);
        if (!(r.conflicts & TUI_DRAFT_GROUP_GRAPHICS) ||
            !d.powerLimitRatio ||
            d.applicationScope != DESIRED_SCOPE_UPDATE_INCLUDED) return 17326;

        b = a;
        b.hasGpuOffset = 0;
        b.gpuOffsetMHz = 0;
        a = blank();
        a.hasGpuOffset = 1;
        a.gpuOffsetMHz = 25;
        d = b;
        d.powerRatioNumerator = 8;
        r = tui_draft_rebase(b, a, &d);
        if (!(r.conflicts & TUI_DRAFT_GROUP_POWER) ||
            !d.powerLimitRatio ||
            d.applicationScope != DESIRED_SCOPE_UPDATE_INCLUDED) return 17327;
    }
    // Values without their flag mean nothing.
    DesiredSettings noise = blank();
    noise.lockMHz = 1500;
    noise.curvePointMHz[40] = 900;
    if (!tui_draft_settings_equal(blank(), noise)) return 17324;

    if (gui_mutation_draft_is_newer(false, true, 1, 2) || gui_mutation_draft_is_newer(true, false, 1, 2) ||
        gui_mutation_draft_is_newer(true, true, 2, 2) || !gui_mutation_draft_is_newer(true, true, 1, 2)) return 17325;
    return 0;
}

int editor_curve_rules() {
    // Points of the running settings: below the running lock only, and never
    // into an editor that shows a loaded profile.
    if (!gui_pre_tail_retention_applies(false, -1, 90) || !gui_pre_tail_retention_applies(false, 60, 59) ||
        gui_pre_tail_retention_applies(false, 60, 60) || gui_pre_tail_retention_applies(false, 60, 80) ||
        gui_pre_tail_retention_applies(true, -1, 10)) return 17330;

    const auto set = [](int mhz) { return gui_curve_order_point(mhz, true, 0); };
    const auto unset = [](int mhz, int projected) { return gui_curve_order_point(mhz, false, projected); };
    // Two set points are compared exactly.
    if (!gui_curve_order_violated(set(1000), set(999), 16) || gui_curve_order_violated(set(1000), set(1000), 16)) return 17331;
    // A point nobody set still shows the old offset; it may move up to its
    // projection, so it only conflicts when neither value fits.
    if (gui_curve_order_violated(set(1100), unset(1000, 1100), 15) ||
        gui_curve_order_violated(set(1100), unset(1000, 1085), 15) ||
        !gui_curve_order_violated(set(1100), unset(1000, 1084), 15)) return 17332;
    if (gui_curve_order_violated(unset(1100, 1000), set(1000), 15) ||
        !gui_curve_order_violated(unset(1100, 1050), set(1000), 15)) return 17333;
    // Two unset points are the driver's business.
    if (gui_curve_order_violated(unset(1200, 1200), unset(900, 900), 15)) return 17334;
    return 0;
}

// A reset that leaves an owned offset out keeps it on the GPU as well.
int baseline_reset_keeps_the_offset() {
    DesiredSettings owned = blank();
    owned.hasGpuOffset = true;
    owned.gpuOffsetMHz = -30;
    DesiredSettings request = blank();
    request.resetOcBeforeApply = true;
    DesiredSettings r = request;
    if (service_legacy_reset_keeps_offset(&owned, &r, false, false) || r.hasGpuOffset) return 17340;  // the scalar survives by itself
    r = request;
    if (!service_legacy_reset_keeps_offset(&owned, &r, true, false) || r.gpuOffsetMHz != -30) return 17341;
    owned.gpuOffsetExcludeLowCount = 12;
    r = request;
    if (!service_legacy_reset_keeps_offset(&owned, &r, false, false) || r.gpuOffsetExcludeLowCount != 12) return 17342;
    r = request;
    r.hasGpuOffset = true;  // a new offset, zero included, is what was asked for
    if (service_legacy_reset_keeps_offset(&owned, &r, true, false) || r.gpuOffsetMHz) return 17343;
    r = request;
    r.resetOcBeforeApply = false;
    if (service_legacy_reset_keeps_offset(&owned, &r, true, false)) return 17344;
    r = request;
    r.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
    r.resetOcBeforeApply = false;
    if (service_legacy_reset_keeps_offset(&owned, &r, true, false)) return 17345;  // a real profile releases it
    if (!service_legacy_reset_keeps_offset(&owned, &r, false, true)) return 17346;
    if (service_legacy_reset_keeps_offset(nullptr, &r, true, true)) return 17347;
    return 0;
}

// A flattened tail may read back one clock step above its target.  That is
// not a lower point pushing up the ones above it.
int flattened_tail_within_its_step() {
    VFCurvePoint curve[VF_NUM_POINTS]{};
    int offsets[VF_NUM_POINTS]{};
    bool mask[VF_NUM_POINTS]{};
    std::unique_ptr<LinuxCurveTargetBuildResult> build(new LinuxCurveTargetBuildResult{});
    const auto put = [&](int ci, unsigned int khz) {
        curve[ci].freq_kHz = khz;
        curve[ci].volt_uV = 700000u + (unsigned)ci * 6250u;
        mask[ci] = build->pointMask[ci] = build->pointAbsoluteIntent[ci] = true;
        build->pointTargetMHz[ci] = 1500;
    };
    put(50, 1507000);
    put(51, 1500000);
    put(52, 1500000);
    mask[50] = false;  // already there, not written again
    char why[256] = {};
    if (linux_curve_targets_conflict_with_absolute_intent(curve, offsets, offsets, mask, *build,
            -1000000, 1000000, true, why, sizeof(why))) {
        std::fprintf(stderr, "a tail within its clock step was refused: %s\n", why);
        return 17350;
    }
    curve[50].freq_kHz = 1540000;
    if (!linux_curve_targets_conflict_with_absolute_intent(curve, offsets, offsets, mask, *build,
            -1000000, 1000000, true, why, sizeof(why))) return 17351;
    return 0;
}

int journal_answers() {
    if (!linux_daemon_recovery_answer_is_record(true, true, SERVICE_STATUS_ERROR) ||
        !linux_daemon_recovery_answer_is_record(true, true, SERVICE_STATUS_OK) ||
        linux_daemon_recovery_answer_is_record(false, true, SERVICE_STATUS_OK) ||
        linux_daemon_recovery_answer_is_record(true, false, SERVICE_STATUS_ERROR) ||
        linux_daemon_recovery_answer_is_record(true, true, SERVICE_STATUS_VERSION_MISMATCH)) return 17360;
    return 0;
}

}  // namespace

int run_client_contract_tests() {
    int rc = fan_after_a_failure();
    if (!rc) rc = recovery_marks_on_the_wire();
    if (!rc) rc = drafts_and_live_changes();
    if (!rc) rc = editor_curve_rules();
    if (!rc) rc = baseline_reset_keeps_the_offset();
    if (!rc) rc = flattened_tail_within_its_step();
    if (!rc) rc = journal_answers();
    if (rc) std::fprintf(stderr, "client contract regression failed: %d\n", rc);
    return rc;
}
