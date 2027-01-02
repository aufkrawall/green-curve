# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""The first safety mutations of the simulation: fans, recovery, clocks and sleep.

Used by sim_mutation_check.py.  Each one proves that a check still notices the
defect it was written for.
"""

CORE_MUTATIONS = (
    # --- Original core safety mutations (Windows) ---
    {
        "id": "M1_drop_failed_apply_handback",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": '        else { ServiceHardwareWorkScope hardwareWork("failed-apply fan handback"); autoVerified = nvml_emergency_fan_handback(&report, fanDetail, sizeof(fanDetail)); }',
        "new": "        else { report.outcome = FAN_HANDBACK_OUTCOME_VERIFIED_AUTO; autoVerified = true; }",
        "suite": "win_sim",
        "expect": ("20823", "20824", "20826", "20501", "20831"),
        "desc": "Suppress failed-Apply fan handback and falsely claim Auto",
    },
    {
        "id": "M2_abort_emergency_on_first_fan",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "    for (unsigned int f = 0; f < fanCount; ++f) {\n"
               "        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO) continue;\n"
               "        emergencyWriteAttempted[f] = true;\n"
               "        emgRes[f] = tryEmergencyEx(f, report.emergencyPercent);",
        "new": "    for (unsigned int f = 0; f < fanCount; ++f) {\n"
               "        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO) continue;\n"
               "        emergencyWriteAttempted[f] = true;\n"
               "        emgRes[f] = tryEmergencyEx(f, report.emergencyPercent);\n"
               "        if (!emgRes[f].dutyWriteOk) break;",
        "suite": "win_sim",
        "expect": ("20823", "20826", "20829"),
        "desc": "Abort emergency fan cooling after the first failing fan",
    },
    {
        "id": "M3_drop_failed_apply_watchdog_scope",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": 'ServiceHardwareWorkScope hardwareWork("failed-apply fan handback");',
        "new": '/* mutated: watchdog scope omitted */',
        "suite": "win_sim",
        "expect": ("20831", "20822"),
        "desc": "Run failed-Apply fan handback outside ServiceHardwareWorkScope",
    },
    {
        "id": "M4_drop_emergency_ownership_retention",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": "    return true;\n}\n\n// A failed automatic hardware write:",
        "new": "    return false;\n}\n\n// A failed automatic hardware write:",
        "suite": "win_sim",
        "expect": ("20824", "20827", "20953"),
        "desc": "Clear active ownership even when emergency handback failed/partial",
    },
    {
        "id": "M5_thermal_oracle_ignores_degraded_fan",
        "file": "tests/sim_invariants.h",
        "old": "    if (effectiveCoolingFans == 0) {",
        "new": "    if (seizedFans + writeRefusedLowFans > 0 || effectiveCoolingFans == 0) {",
        "suite": "win_reg",
        "expect": ("20569", "20572", "20573", "20574", "20575"),
        "desc": "Disable thermal oracle whenever any single fan is degraded",
    },
    {
        "id": "M6_exit_code_truncation",
        "file": "tests/test_exit_status.h",
        "old": "    const int low8 = diagnosticCode & 0xFF;",
        "new": "    return diagnosticCode & 0xFF;\n    const int low8 = diagnosticCode & 0xFF;",
        "suite": "exit_test",
        "expect": ("exit=1",),
        "desc": "Reintroduce POSIX exit-code truncation for multiples of 256",
    },
    {
        "id": "M7_drop_apply_ceiling_lock",
        "file": "source/apply_clock_ceiling_policy.h",
        "old": "    plan.arm = nvmlLockedClocksAvailable;",
        "new": "    plan.arm = false;",
        "suite": "win_sim",
        "expect": ("20507", "20701", "20702", "20703", "20704", "20845", "20961"),
        "desc": "Disable F-APPLY-CEILING clamp installation before curve writes",
    },
    {
        "id": "M8_drop_partial_fault_wire_failed",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "        case FAN_HANDBACK_OUTCOME_PARTIAL:\n"
               "        case FAN_HANDBACK_OUTCOME_FAILED:\n"
               "        case FAN_HANDBACK_OUTCOME_UNKNOWN:\n"
               "            return (gc_u8)SERVICE_FAN_HANDBACK_FAILED;",
        "new": "        case FAN_HANDBACK_OUTCOME_PARTIAL:\n"
               "            return (gc_u8)SERVICE_FAN_HANDBACK_DRIVER_AUTO;\n"
               "        case FAN_HANDBACK_OUTCOME_FAILED:\n"
               "        case FAN_HANDBACK_OUTCOME_UNKNOWN:\n"
               "            return (gc_u8)SERVICE_FAN_HANDBACK_FAILED;",
        "suite": "win_sim",
        "expect": ("20827", "20829", "20966"),
        "desc": "Report partial emergency fan handback as driver Auto",
    },
    {
        "id": "M9_drop_unshaped_stock_live_base",
        "file": "source/gpu_backend_apply_lock_pretail.h",
        "old": "    route.provenance = apply_lock_pretail_provenance_mode(\n"
               "        offsetInVfTable,\n"
               "        route.evidence == CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE);",
        "new": "    route.provenance = apply_lock_pretail_provenance_mode(\n"
               "        offsetInVfTable, false);",
        "suite": "win_sim",
        "expect": ("20747", "20748", "20749"),
        "desc": "Use AGREEMENT instead of LIVE_BASE on proven unshaped stock curves",
    },
    {
        "id": "M10_drop_clear_pos_vf_before_scalar",
        "file": "source/gpu_backend_apply_scalar_shift_runtime.h",
        "old": "    if (posCount == 0) return true;",
        "new": "    return true;\n    if (posCount == 0) return true;",
        "suite": "win_sim",
        "expect": ("20845", "20961", "20556"),
        "desc": "Allow positive scalar write to stack onto positive selective VF curve",
    },
    {
        "id": "M11_allow_selective_mask_live_scalar",
        "file": "source/main_gpu_state.cpp",
        "edits": (
            ("    if (!vf_curve_global_gpu_offset_supported() &&\n"
             "        g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz != 0) {\n"
             "        int offsetMHz = g_app.gpuClockOffsetkHz / 1000;",
             "    if (false && !vf_curve_global_gpu_offset_supported() &&\n"
             "        g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz != 0) {\n"
             "        int offsetMHz = g_app.gpuClockOffsetkHz / 1000;"),
        ),
        "suite": "win_sim",
        "expect": ("20846", "20847"),
        "desc": "Let stale selective VF state mask a live non-zero NVML scalar on split backends",
    },
    # --- Second-review mutations (Windows + Linux) ---
    {
        "id": "M12_keep_old_oc_in_emergency_ownership",
        "file": "source/main_service_fan_fault.cpp",
        "edits": (
            ("source/main_service_fan_fault.cpp",
             "    if (retireNonFanIntent) {",
             "    if (false && retireNonFanIntent) {"),
            ("source/main_service_recovery.cpp",
             "    } else {\n"
             "        // Emergency fan ownership must stay completely separate from rolled-back",
             "    } else if (false) {\n"
             "        // Emergency fan ownership must stay completely separate from rolled-back"),
        ),
        "suite": "win_sim",
        "expect": ("20953", "20955", "20957"),
        "desc": "Finding C: retain rolled-back OC/power inside emergency fan ownership",
    },
    {
        "id": "M13_neg_vf_suppresses_pos_clear",
        "file": "source/gpu_backend_apply_scalar_shift_runtime.h",
        "old": "        if (originalCurveOffsets[ci] < 0) {\n"
               "            ++negCount;",
        "new": "        if (originalCurveOffsets[ci] < 0) {\n"
               "            return true;\n"
               "            ++negCount;",
        "suite": "win_sim",
        "expect": ("20961",),
        "desc": "Finding D: one negative VF point suppresses positive-offset cleanup",
    },
    {
        "id": "M14_reuse_stale_auto_after_emergency",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "        if (!emergencyWriteAttempted[f]) continue;\n"
               "        const FanHandbackReadResult rd = readFan(f);\n"
               "        if (!coolEveryFan && rd.readOk && rd.policyKnown && rd.isAuto) {\n"
               "            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;\n"
               "        } else if (rd.readOk &&",
        "new": "        if (!emergencyWriteAttempted[f]) continue;\n"
               "        const FanHandbackReadResult rd = readFan(f);\n"
               "        if (!coolEveryFan && rd.readOk && rd.policyKnown && rd.isAuto) {\n"
               "            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;\n"
               "        } else if (rd.readOk && rd.policyUnsupported && autoWriteOk[f]) {\n"
               "            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;\n"
               "        } else if (rd.readOk &&",
        "suite": "win_sim",
        "expect": ("20965", "20966", "20967"),
        "desc": "Finding F: reuse stale pass-1 Auto evidence after emergency manual write",
    },
    {
        "id": "M15_lnx_scalar_stacking_skip_clear",
        "file": "source/linux_apply_graphics_submission.h",
        "old": "    if (posCount == 0) return true;",
        "new": "    return true;\n    if (posCount == 0) return true;",
        "suite": "linux_sim",
        "expect": ("20927", "20929", "20556"),
        "desc": "Finding E: allow Linux scalar stacking over selective positive VF offsets",
    },
    {
        "id": "M16_lnx_shutdown_all_fan_emergency",
        "file": "source/linux_daemon_serve.h",
        "old": "    FanEmergencyHandbackReport report = {};\n"
               "    const bool autoOk = daemon_fan_ownership_return_or_cool(ctl, &report);",
        "new": "    FanEmergencyHandbackReport report = {};\n"
               "    const bool autoOk = linux_backend_set_fan_auto(&ctl.gpu);\n"
               "    if (!autoOk) (void)linux_backend_set_curve_fan_percent(&ctl.gpu, 100u);\n"
               "    report.outcome = autoOk ? FAN_HANDBACK_OUTCOME_VERIFIED_AUTO : FAN_HANDBACK_OUTCOME_FAILED;",
        "suite": "linux_sim",
        "expect": ("20937",),
        "desc": "Finding G: revert Linux shutdown to all-fan emergency write",
    },
    {
        "id": "M17_lnx_fault_publish_omitted",
        "file": "source/linux_fan_ownership.h",
        "old": "        char faultDetail[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};\n"
               "        snprintf(faultDetail, sizeof(faultDetail), \"%s; %s\",\n"
               "                 report.summary[0] ? report.summary : \"emergency handback incomplete\", why);\n"
               "        daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES,\n"
               "            fan_emergency_handback_to_wire(report.outcome), 0u, 0, 0ull, faultDetail);",
        "new": "        char faultDetail[SERVICE_FAN_FAULT_DETAIL_CHARS] = {};\n"
               "        snprintf(faultDetail, sizeof(faultDetail), \"%s; %s\",\n"
               "                 report.summary[0] ? report.summary : \"emergency handback incomplete\", why);\n"
               "        /* mutated: omit client-visible fan fault publication */",
        "suite": "linux_commit_rb",
        "expect": ("15085", "15086"),
        "desc": "Finding G: omit Linux uncertain-state incomplete-handback fan fault publication",
    },
    {
        "id": "M18_drop_fault_phase_attribution",
        "file": "tests/sim_fault_scheduler.h",
        "old": "        if (externalPhasePtr && externalPhasePtr[0]) return externalPhasePtr;",
        "new": "        if (false && externalPhasePtr && externalPhasePtr[0]) return externalPhasePtr;",
        "suite": "win_sim",
        "expect": ("20968",),
        "desc": "Finding J: drop external production phase attribution in fault scheduler",
    },
    {
        "id": "M19_release_ownership_on_unresolved",
        "file": "source/linux_fan_ownership.h",
        "old": "    dlog(\"daemon fan ownership: uncertain state (%s) outcome=%s %s\\n\",\n"
               "         why, fan_emergency_handback_outcome_name(report.outcome),\n"
               "         report.summary[0] ? report.summary : (emergencySafe ? \"emergency\" : \"failed\"));\n"
               "    if (autoOk) {\n"
               "        daemon_fan_ownership_retire(ctl, why);",
        "new": "    dlog(\"daemon fan ownership: uncertain state (%s) outcome=%s %s\\n\",\n"
               "         why, fan_emergency_handback_outcome_name(report.outcome),\n"
               "         report.summary[0] ? report.summary : (emergencySafe ? \"emergency\" : \"failed\"));\n"
               "    if (true) {\n"
               "        daemon_fan_ownership_retire(ctl, why);",
        "suite": "linux_commit_rb",
        "expect": ("15085", "15086"),
        "desc": "Retire Linux fan ownership marker even when handback failed/partial",
    },
    {
        "id": "M20_lnx_unlock_before_vf_baseline",
        "file": "source/linux_apply_baseline.h",
        "old": "    if (!linux_apply_reset_baseline_vf_curve(g)) return false;\n"
               "    if (!linux_apply_reset_baseline_locked_clocks(g, t, d)) return false;",
        "new": "    if (!linux_apply_reset_baseline_locked_clocks(g, t, d)) return false;\n"
               "    if (!linux_apply_reset_baseline_vf_curve(g)) return false;",
        "suite": "linux_sim",
        "expect": ("20939",),
        "desc": "Bonus defect: release locked clocks before resetting raised VF curve in baseline reset",
    },
    # --- Third-review mutations (Windows + Linux) ---
    {
        "id": "M21_drop_first_apply_fan_mutation_tracking",
        "file": "source/main_gpu_rollback.h",
        "edits": (
            ("source/main_gpu_rollback.h",
             "            g_app.lastRollbackFanHandbackIncomplete = true;",
             "            g_app.lastRollbackFanHandbackIncomplete = false;"),
            ("source/main_service_lifecycle_apply.cpp",
             "        if (!rollbackAuto && !running && !ownedNonAuto && !mutated) return false;",
             "        if (!rollbackAuto && !running && !ownedNonAuto) return false;"),
        ),
        "suite": "win_sim",
        "expect": ("20981", "20501"),
        "desc": "Third review A: discard incomplete rollback handback outcome and drop fanMutationAttempted",
    },
    {
        "id": "M22_gate_recovery_auto_on_write_error",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "            if (autoWriteOk[f] && emgRes[f].policyWriteAttempted) {",
        "new": "            if (autoWriteOk[f] && emgRes[f].policyWriteAttempted && !emgRes[f].dutyWriteOk) {",
        "suite": "win_sim",
        "expect": ("20982",),
        "desc": "Third review B: skip bounded Auto recovery on SILENT_NOOP emergency write",
    },
    {
        "id": "M23_lnx_drop_cached_fan_count_fallback",
        "file": "source/linux_backend_fan_control.h",
        "old": "    } else if (g->lastKnownFanCountValid && g->lastKnownFanCount > 0 &&",
        "new": "    } else if (false && g->lastKnownFanCountValid && g->lastKnownFanCount > 0 &&",
        "suite": "linux_sim",
        "expect": ("20987",),
        "desc": "Third review C: skip identity-verified lastKnownFanCount on transient getNumFans failure",
    },
    {
        "id": "M24_lnx_skip_superseded_vf_after_scalar",
        "file": "source/linux_apply_graphics_submission.h",
        "old": "    if (!context->composedGpuOffset && !linux_clear_superseded_vf_after_scalar(context))\n"
               "        return false;",
        "new": "    /* mutated: leave superseded negative VF offsets active after scalar */",
        "suite": "linux_sim",
        "expect": ("20991", "20992", "20993", "20556"),
        "desc": "Third review D: skip post-scalar cleanup of superseded negative VF offsets on Linux",
    },
    {
        "id": "M25_allow_zero_to_match_small_selective",
        "file": "source/vf_live_offset_policy.h",
        "edits": (
            ("source/vf_live_offset_policy.h",
             "    const long long matchTolKHz = absTargetKHz <= toleranceKHz\n"
             "        ? (absTargetKHz / 2LL)\n"
             "        : toleranceKHz;",
             "    const long long matchTolKHz = toleranceKHz;"),
            ("source/vf_live_offset_policy.h",
             "            if (actualOffsetKHz == 0 ||\n"
             "                (vf_live_offset_abs64(actualOffsetKHz) <= toleranceKHz &&\n"
             "                 absTargetKHz > toleranceKHz)) {",
             "            if (vf_live_offset_abs64(actualOffsetKHz) <= toleranceKHz &&\n"
             "                absTargetKHz > toleranceKHz) {"),
            ("source/gpu_backend_apply_targets.h",
             "                if (detected && oldComponent != 0 &&\n"
             "                    ((oldComponent < 0 && originalCurveOffsets[ci] >= 0) ||\n"
             "                     (oldComponent > 0 && originalCurveOffsets[ci] <= 0))) {\n"
             "                    oldComponent = 0;\n"
             "                }",
             "                /* mutated: allow sign-mismatch oldComponent subtraction */"),
        ),
        "suite": "win_sim",
        "expect": ("20983", "20556"),
        "desc": "Third review E: let stock 0 match small stale selective offset (-10/-7 MHz) and disable sign guard",
    },
    # --- Fourth-review mutations (Windows + Linux) ---
    {
        "id": "M26_lnx_drop_retained_curve_composition",
        "file": "source/linux_backend_mutation.cpp",
        "old": "    if (retainedCurveIntent) {",
        "new": "    if (false && retainedCurveIntent) {",
        "suite": "linux_sim",
        "expect": ("20556", "21011", "21012", "21015", "21016"),
        "desc": "Fourth review A/B: route legacy scalar over retained FLATTEN/explicit points through NVML scalar",
    },
    {
        "id": "M27_lnx_allow_unowned_vf_scalar",
        "file": "source/linux_backend_mutation.cpp",
        "old": "        snapshot.curveValid && liveCurveShaped) {",
        "new": "        false && snapshot.curveValid && liveCurveShaped) {",
        "suite": "linux_sim",
        "expect": ("21017",),
        "desc": "Fourth review C: allow non-resetting uniform scalar over unowned live VF offsets",
    },
    {
        "id": "M28_win_drop_rollback_auto_dedup",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": "    const bool rollbackAuto = g_app.lastRollbackFanHandbackAutoVerified;",
        "new": "    const bool rollbackAuto = false;",
        "suite": "win_sim",
        "expect": ("20981",),
        "desc": "Fourth review E: run duplicate fan handback pass after verified rollback Auto",
    },
    {
        "id": "M29_drop_emg_duty_retry",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "            } else if (!autoWriteOk[f]) {",
        "new": "            } else if (false && !autoWriteOk[f]) {",
        "suite": "win_sim",
        "expect": ("20981",),
        "desc": "Fourth review E: skip bounded emergency duty retry on one-shot SILENT_NOOP",
    },
    {
        "id": "M30_lnx_emg_snap_reports_auto",
        "file": "source/linux_daemon_snapshot_runtime.cpp",
        "old": "    const bool emergencyMarkerActive = markerMatchesSelected &&",
        "new": "    const bool emergencyMarkerActive = false && markerMatchesSelected &&",
        "suite": "linux_sim",
        "expect": ("21021", "20501", "20506"),
        "desc": "Fourth review F: report AUTO snapshot while emergency ownership marker holds manual fan",
    },
    {
        "id": "M31_lnx_drop_unowned_scalar_excl_refusal",
        "file": "source/linux_backend_mutation.cpp",
        "old": "        curveBuild.composedGpuOffset && clearStaleGpuOffset &&",
        "new": "        false && curveBuild.composedGpuOffset && clearStaleGpuOffset &&",
        "suite": "linux_sim",
        "expect": ("21018",),
        "desc": "Fourth review D: silently clear unowned live scalar on selective non-resetting Apply",
    },
    {
        "id": "M32_lnx_stale_emg_fault_after_auto",
        "file": "source/linux_fan_ownership.h",
        "old": "    dlog(\"daemon fan ownership: uncertain state (%s) outcome=%s %s\\n\",\n"
               "         why, fan_emergency_handback_outcome_name(report.outcome),\n"
               "         report.summary[0] ? report.summary : (emergencySafe ? \"emergency\" : \"failed\"));\n"
               "    if (autoOk) {\n"
               "        daemon_fan_ownership_retire(ctl, why);\n"
               "        linux_daemon_clear_stale_handback_fault(ctl);\n"
               "        ctl.fanRecoveryHold = false;",
        "new": "    dlog(\"daemon fan ownership: uncertain state (%s) outcome=%s %s\\n\",\n"
               "         why, fan_emergency_handback_outcome_name(report.outcome),\n"
               "         report.summary[0] ? report.summary : (emergencySafe ? \"emergency\" : \"failed\"));\n"
               "    if (autoOk) {\n"
               "        daemon_fan_ownership_retire(ctl, why);\n"
               "        /* mutated: leave stale EMERGENCY_MAX fault after verified Auto handback */\n"
               "        ctl.fanRecoveryHold = false;",
        "suite": "linux_sim",
        "expect": ("21022", "20506"),
        "desc": "Fourth review fuzz rand 709: leave stale EMERGENCY_MAX fault after verified Auto handback",
    },
    {
        "id": "M33_ref_model_miss_unsampled_vf",
        "file": "tests/sim_reference_verify.h",
        "old": "        for (int ci = req.gpuOffsetExcludeLowCount; ci < upperBoundCi; ++ci) {",
        "new": "        for (int ci = req.gpuOffsetExcludeLowCount; ci < upperBoundCi; ci += (ci == req.gpuOffsetExcludeLowCount ? 30 : 1000)) {",
        "suite": "win_reg",
        "expect": ("20588",),
        "desc": "Fourth review I: verify ref model catches a single corrupted unsampled VF point",
    },
    {
        "id": "M34_ref_model_miss_retained_flatten",
        "file": "tests/sim_reference_verify.h",
        "old": "    if (effLockMode == LOCK_MODE_FLATTEN && effLockCi >= 0 && effLockMHz > 0 &&",
        "new": "    if (req.hasLock && effLockMode == LOCK_MODE_FLATTEN && effLockCi >= 0 && effLockMHz > 0 &&",
        "suite": "win_reg",
        "expect": ("20589",),
        "desc": "Fourth review I: verify ref model catches retained FLATTEN ceiling breach on scalar-only update",
    },
    {
        "id": "M35_win_stale_emg_fault_after_auto",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": "            service_fan_fault_clear_stale_handback(where);",
        "new": "            /* mutated: leave stale EMERGENCY_MAX fault after Auto rollback */",
        "suite": "win_sim",
        "expect": ("21026", "20506"),
        "desc": "Windows fuzz rand 251: leave stale EMERGENCY_MAX fault after verified Auto rollback",
    },
    # --- Fifth-review mutations (Windows + Linux) ---
    {
        "id": "M36_lnx_emg_hold_wakes_fan",
        # Both places that make the old manual fan dormant.
        "edits": [
            ("source/linux_apply_settlement.h",
             "    if ((fanHold || linux_daemon_fan_dormant(ctl)) && daemon_desired_takes_manual_fan(&basis)) {",
             "    if (false && (fanHold || linux_daemon_fan_dormant(ctl)) && daemon_desired_takes_manual_fan(&basis)) {"),
            ("source/linux_fan_ownership.h",
             "    if (ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&ctl.activeDesired)) {",
             "    if (false && ctl.hasActiveDesired && daemon_desired_takes_manual_fan(&ctl.activeDesired)) {"),
        ],
        "suite": "linux_sim",
        "expect": ("21022", "21031", "21032", "20501"),
        "desc": "Fifth review F1: allow unrelated Apply to keep dormant manual fan intent during emergency hold",
    },
    {
        "id": "M37_lnx_drop_prewrite_target_conflict",
        "file": "source/linux_backend_mutation.cpp",
        "old": "    if (curveConflict) {\n",
        "new": "    if (false && curveConflict) {\n",
        "suite": "linux_sim",
        "expect": ("21011", "21016"),
        "desc": "Fifth review F2: skip pre-write target conflict refusal (causes writes and uncertain rollback)",
    },
    {
        "id": "M38_lnx_fan_auto_clears_uncertain",
        "file": "source/linux_gpu_controller.h",
        "old": "    gc_u32 rem = unverified_after_apply(unverified, uncertain, d);",
        "new": "    gc_u32 rem = 0; (void)unverified; (void)uncertain;",
        "suite": "linux_sim",
        "expect": ("21037", "21038", "21039"),
        "desc": "Fifth review F3: let fan-only Auto Apply clear uncertainty on untouched domains",
    },
    {
        "id": "M39_lnx_drop_unowned_prefix_scalar_guard",
        "file": "source/linux_backend_mutation.cpp",
        "old": "        const int unownedCi = linux_find_unowned_vf_scalar_conflict(",
        "new": "        const int unownedCi = -1; if (false) (void)linux_find_unowned_vf_scalar_conflict(",
        "suite": "linux_sim",
        "expect": ("21017", "21042"),
        "desc": "Fifth review F4: allow non-resetting uniform scalar over unowned excluded VF prefix",
    },
    {
        "id": "M40_drop_second_excursion_bound_check",
        "file": "tests/sim_virtual_gpu.h",
        "old": "        if (overdriveExcursionCount > 8) return false;\n"
               "        if (maxExcursion.occurred && maxExcursion.livePeakMHz > boundMHz) return false;\n"
               "        for (int i = 0; i < overdriveExcursionCount; ++i) {\n"
               "            if (excursions[i].livePeakMHz > boundMHz) return false;\n"
               "        }",
        "new": "        if (firstExcursion.livePeakMHz > boundMHz) return false;",
        "suite": "win_reg",
        "expect": ("20592", "20594"),
        "desc": "Fifth review F7: clear all excursions using only firstExcursion bound",
    },
    {
        "id": "M41_drop_auto_setter_conflict_guard",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "            if (autoRes[f].policyWriteAttempted && !autoRes[f].policyWriteOk) {",
        "new": "            if (false && autoRes[f].policyWriteAttempted && !autoRes[f].policyWriteOk) {",
        "suite": "win_reg",
        "expect": ("20590",),
        "desc": "Fifth review F8A: assume Auto on unsupported readback despite conflicting setter error",
    },
    {
        "id": "M42_drop_final_emergency_retry_after_auto_fail",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "                ++report.recoveryEmergencyAttemptedCount;\n"
               "                const FanHandbackEmergencyResult finalEmg =",
        "new": "                report.perFan[f] = FAN_HANDBACK_FAN_FAILED; continue;\n"
               "                ++report.recoveryEmergencyAttemptedCount;\n"
               "                const FanHandbackEmergencyResult finalEmg =",
        "suite": "win_reg",
        "expect": ("20591",),
        "desc": "Fifth review F8B: skip final bounded emergency retry after Auto recovery fails",
    },
    {
        "id": "M43_win_standby_stale_power_cache",
        "edits": (
            (
                "source/gpu_backend_reset_baseline.cpp",
                "    if (desired && desired->hasPowerLimit) (void)nvml_read_power_limit();",
                "    /* mutated: trust stale cached g_app.powerLimitPct across standby */",
            ),
            (
                "source/gpu_backend_apply_power.h",
                "        (void)nvml_read_power_limit();",
                "        /* mutated: trust stale cached g_app.powerLimitPct across standby */",
            ),
        ),
        "suite": "win_sim",
        "expect": ("21052",),
        "desc": "Round 5 fuzz seq 62: skip fresh power readback before reset/apply across standby",
    },
)
