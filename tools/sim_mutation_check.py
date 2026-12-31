# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""Isolated mutation-testing runner for Green Curve's headless simulation suite.

Copies `source/` and `tests/` into a temporary scratch workspace (NEVER mutates
the working tree), requires a passing unmodified baseline under the identical
toolchain and timeout BEFORE scoring any mutation (even with --only), injects
targeted safety-critical production defects one at a time, checks that each
mutation fails with its EXPECTED detecting assertion code or diagnostic, and
classifies results strictly:

  KILLED         - Failed with expected assertion code / diagnostic.
  UNRELATED_FAIL - Failed, but NOT with the expected assertion (scoring error).
  CRASH          - Terminated by signal / fatal exception (not a clean assertion).
  TIMEOUT        - Exceeded bounded execution timeout.
  COMPILE_FAIL   - Mutation failed to compile.
  SURVIVED       - Test suite passed despite the injected defect.
  UNSUPPORTED    - Host platform lacks the required pinned toolchain.

Usage:
    python tools/sim_mutation_check.py [--only=M12,M13] [--platform=win|linux] [--timeout=120] [--jobs=N]
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

from sim_build import LINUX_SUITE_PARTS, WINDOWS_LIBS, WINDOWS_SOURCES, WINDOWS_SUITE_PARTS
from sim_client_mutations import CLIENT_MUTATIONS, part_index
from sim_extended_mutations import EXTENDED_MUTATIONS
from sim_safety_mutations import SAFETY_MUTATIONS

SCRIPT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_DIR = os.path.join(SCRIPT_DIR, "source")
TESTS_DIR = os.path.join(SCRIPT_DIR, "tests")

MUTATIONS = (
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
            ("    if (!vf_curve_global_gpu_offset_supported() &&\n"
             "        g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz != 0) {\n"
             "        g_app.appliedGpuOffsetMHz = g_app.gpuClockOffsetkHz / 1000;",
             "    if (false && !vf_curve_global_gpu_offset_supported() &&\n"
             "        g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz != 0) {\n"
             "        g_app.appliedGpuOffsetMHz = g_app.gpuClockOffsetkHz / 1000;"),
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
               "        if (rd.readOk && rd.policyKnown && rd.isAuto) {\n"
               "            report.perFan[f] = FAN_HANDBACK_FAN_VERIFIED_AUTO;\n"
               "        } else if (rd.readOk &&",
        "new": "        if (!emergencyWriteAttempted[f]) continue;\n"
               "        const FanHandbackReadResult rd = readFan(f);\n"
               "        if (rd.readOk && rd.policyKnown && rd.isAuto) {\n"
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
        "file": "tests/sim_reference_model.h",
        "old": "        for (int ci = req.gpuOffsetExcludeLowCount; ci < upperBoundCi; ++ci) {",
        "new": "        for (int ci = req.gpuOffsetExcludeLowCount; ci < upperBoundCi; ci += (ci == req.gpuOffsetExcludeLowCount ? 30 : 1000)) {",
        "suite": "win_reg",
        "expect": ("20588",),
        "desc": "Fourth review I: verify ref model catches a single corrupted unsampled VF point",
    },
    {
        "id": "M34_ref_model_miss_retained_flatten",
        "file": "tests/sim_reference_model.h",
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
        "old": "        if (curveBuild.pointCount > 0 && !d->resetOcBeforeApply &&\n"
               "            linux_curve_targets_conflict_with_absolute_intent(",
        "new": "        if (false && curveBuild.pointCount > 0 && !d->resetOcBeforeApply &&\n"
               "            linux_curve_targets_conflict_with_absolute_intent(",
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
        "file": "tests/sim_virtual_world.h",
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
) + CLIENT_MUTATIONS + EXTENDED_MUTATIONS + SAFETY_MUTATIONS


def find_pinned_win_clang():
    """Strict pinned toolchain discovery — NEVER falls back to global clang++."""
    pinned = os.path.join(SCRIPT_DIR, "llvm-mingw", "bin", "clang++.exe")
    return pinned if os.path.isfile(pinned) else None


def find_linux_clang():
    # On Linux CI/WSL, clang++ is the declared compiler for ASan/sim fixtures.
    return shutil.which("clang++")


def read_version():
    with open(os.path.join(SCRIPT_DIR, "VERSION"), "r", encoding="utf-8") as fh:
        return fh.read().strip()


def extract_diag_codes(text):
    codes = set()
    for pat in (
        r"\[(\d{4,5})\]",
        r"\bcode\s+(\d{4,5})\b",
        r"\brc=(\d{4,5})\b",
        r"\bfailed\s*\((\d{4,5})\)",
        r"\bFAIL\s+\[(\d{4,5})\]",
    ):
        for m in re.finditer(pat, text):
            codes.add(m.group(1))
    return codes


def classify_run(rc, stdout, stderr, expect_tokens):
    if rc == 0:
        return "SURVIVED", "passed"
    # Environment-blocked exit code (120) must NEVER count as a mutant kill.
    if rc == 120:
        return "UNRELATED_FAIL", "exit=120 (environment blocked)"
    combined = f"{stdout}\n{stderr}"
    if "race" in expect_tokens and "WARNING: ThreadSanitizer: data race" in combined:
        return "KILLED", f"exit={rc} matched=data race"
    if "ThreadSanitizer:" in combined or "AddressSanitizer:" in combined or "UndefinedBehaviorSanitizer:" in combined:
        return "CRASH", f"sanitizer failure exit={rc}"
    # Negative exit code on POSIX is signal crash; large NTSTATUS on Windows is crash.
    if rc < 0 or rc >= 0xC0000000 or rc == 3:
        return "CRASH", f"exit={rc}"
    found_codes = extract_diag_codes(combined)
    exact_exit = f"exit={rc}"
    for tok in expect_tokens:
        if tok.startswith("exit="):
            if tok == exact_exit:
                return "KILLED", f"{exact_exit} matched={tok}"
        elif tok.startswith("part:"):
            if f"session part '{tok[5:]}' failed" in combined:
                return "KILLED", f"{exact_exit} matched={tok}"
        elif tok in found_codes:
            return "KILLED", f"{exact_exit} matched={tok}"
    seen = sorted(found_codes)[0] if found_codes else (
        stderr.strip().splitlines()[-1][:100] if stderr.strip() else exact_exit
    )
    return "UNRELATED_FAIL", f"expected={expect_tokens} got={seen}"


def resolve_only_ids(only_tokens, available):
    resolved = []
    missing = []
    for tok in only_tokens:
        matches = [m for m in available if m["id"] == tok or m["id"].startswith(tok + "_")]
        if not matches:
            missing.append(tok)
        else:
            for m in matches:
                if m not in resolved:
                    resolved.append(m)
    return resolved, missing


def run_self_tests():
    # Reviewer negative control: exit=120 MUST NOT match "exit=1" via substring!
    st, det = classify_run(120, "", "", ("exit=1",))
    assert st != "KILLED", f"exit=120 falsely killed: {st} {det}"
    # Exit=10 MUST NOT match "exit=1"!
    st, _ = classify_run(10, "", "", ("exit=1",))
    assert st != "KILLED", "exit=10 falsely matched exit=1"
    # Exact diagnostic code matches cleanly.
    st, _ = classify_run(1, "", "WIN_FULL_SIM FAIL [20981]: msg", ("20981",))
    assert st == "KILLED", f"exact code failed: {st}"
    # Partial digit prefix MUST NOT match.
    st, _ = classify_run(1, "", "WIN_FULL_SIM FAIL [209810]: msg", ("20981",))
    assert st != "KILLED", "prefix code falsely matched"
    # Abbreviated ID resolution works and unknown IDs fail loudly.
    res, miss = resolve_only_ids(["M12", "M999"], list(MUTATIONS))
    assert len(res) == 1 and res[0]["id"].startswith("M12_") and miss == ["M999"], (res, miss)
    # Sanitizer failure classified as CRASH, not KILLED.
    st, _ = classify_run(1, "", "ERROR: AddressSanitizer: stack-overflow", ("20981",))
    assert st == "CRASH", f"asan not CRASH: {st}"
    # A data race counts only where one is expected.
    race = "WARNING: ThreadSanitizer: data race (pid=1)"
    st, _ = classify_run(66, "", race, ("race",))
    assert st == "KILLED", f"expected race: {st}"
    st, _ = classify_run(66, "", race, ("20981",))
    assert st == "CRASH", f"unexpected race: {st}"
    # A session part counts only when that very part reports the failure.
    st, _ = classify_run(1, "", "GUI session part 'setting chains' failed (359)", ("part:setting chains",))
    assert st == "KILLED", f"named part failed: {st}"
    st, _ = classify_run(1, "", "GUI session part 'edit orders' failed (12)", ("part:setting chains",))
    assert st != "KILLED", "another part falsely matched"
    for header in ("windows_gui_session_scenarios.h", "linux_tui_session_scenarios.h"):
        known = part_index(os.path.join(TESTS_DIR, header))
        suite = "win_gui" if header.startswith("windows") else "linux_tui"
        for mut in MUTATIONS:
            if mut["suite"] == suite:
                # Without a part the runner would run nothing and call it survived.
                assert mut.get("parts") and all(name in known for name in mut["parts"]), (mut["id"], header)
    ids = [m["id"].split("_")[0] for m in MUTATIONS]
    assert len(ids) == len(set(ids)), "duplicate mutation number"
    # Moved code must not quietly retire a mutation: every anchor exists once.
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    moved = []
    for mut in MUTATIONS:
        for edit in mut.get("edits") or ((mut["old"], mut["new"]),):
            path, old = (edit[0], edit[1]) if len(edit) == 3 else (mut["file"], edit[0])
            with open(os.path.join(root, path), encoding="utf-8") as fh:
                found = fh.read().count(old)
            if found != 1:
                moved.append(f"{mut['id']}: anchor matched {found} times in {path}")
    assert not moved, "\n".join(moved)
    for bad in (["--onyl=M12"], ["M12"], ["--jobs=x"]):
        assert parse_arguments(bad)[1], f"{bad} was accepted"
    print("sim_mutation_check self-tests passed (10/10)")
    return 0


def run_bounded(cmd, cwd, env, timeout_s):
    try:
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout_s)
        return r.returncode, r.stdout, r.stderr, False
    except subprocess.TimeoutExpired:
        return 0, "", f"timed out after {timeout_s}s", True


def run_parts_until_failure(command, cwd, env, numbers, expect, timeout_s):
    for number in numbers:
        rc, out, err, timed = run_bounded([*command, str(number)], cwd, env, timeout_s)
        if timed:
            return "TIMEOUT", f"part {number} timeout ({timeout_s}s)"
        if rc != 0:
            return classify_run(rc, out, err, expect)
    return "SURVIVED", "passed"


def run_parts_side_by_side(command, cwd, env, parts, expect, timeout_s):
    """All parts at once.  The expected assertion in any part is the kill."""
    with ThreadPoolExecutor(max_workers=max(2, min(len(parts), os.cpu_count() or 2))) as pool:
        done = list(pool.map(lambda part: run_bounded([*command, part], cwd, env, timeout_s), parts))
    results = [("TIMEOUT", f"run timeout ({timeout_s}s)") if timed else classify_run(rc, out, err, expect)
               for rc, out, err, timed in done]
    for wanted in ("KILLED", "CRASH", "TIMEOUT", "UNRELATED_FAIL"):
        for result in results:
            if result[0] == wanted:
                return result
    return "SURVIVED", "passed"


def run_suite_win(suite, work_root, clang, ver, out_exe, expect, timeout_s, parts=()):
    src = os.path.join(work_root, "source")
    tst = os.path.join(work_root, "tests")
    env = os.environ.copy()
    env["PATH"] = os.path.dirname(clang) + os.pathsep + env.get("PATH", "")

    if suite == "win_gui":
        import windows_gui_sim
        known = part_index(os.path.join(tst, "windows_gui_session_scenarios.h"))
        try:
            fixture = windows_gui_sim.build(clang, src, tst, os.path.splitext(out_exe)[0], ver, cwd=work_root)
        except RuntimeError as exc:
            return "COMPILE_FAIL", str(exc)[-300:]
        return run_parts_until_failure([fixture], work_root, env, [known[p] for p in parts], expect, timeout_s)
    if suite in ("win_sim", "win_fuzz"):
        program = "windows_full_sim_fixture.cpp" if suite == "win_sim" else "integrated_sim_fuzz.cpp"
        service_sources = [os.path.join(src, name) for name in WINDOWS_SOURCES]
        libs = WINDOWS_LIBS
        cmd = [
            clang, "-std=c++17", "-O1", "-DNDEBUG",
            "-DGREEN_CURVE_SERVICE_BINARY=1",
            f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
            "-fno-exceptions", "-fno-rtti",
            f"-I{src}", f"-I{tst}",
            "-o", out_exe,
            os.path.join(tst, program),
            *service_sources, *libs,
        ]
    elif suite == "win_reg":
        probe = os.path.join(work_root, "sim_world_probe.cpp")
        with open(probe, "w", encoding="utf-8") as fh:
            fh.write('#include <cstdio>\nint run_sim_virtual_world_tests();\nint run_scoped_apply_tests();\n'
                     'int main(){ int rc = run_scoped_apply_tests(); if (!rc) rc = run_sim_virtual_world_tests(); '
                     'if(rc) std::fprintf(stderr,"rc=%d\\n",rc); return rc; }\n')
        cmd = [
            clang, "-std=c++17", "-O1", "-DNDEBUG",
            f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
            "-fno-exceptions", "-fno-rtti",
            f"-I{src}", f"-I{tst}",
            "-o", out_exe, probe,
            os.path.join(tst, "sim_virtual_world_tests.cpp"),
            os.path.join(tst, "scoped_apply_tests.cpp"),
            os.path.join(src, "fan_curve.cpp"),
            os.path.join(src, "config_text_utils.cpp"),
            os.path.join(src, "vf_backends.cpp"),
        ]
    elif suite == "exit_test":
        probe = os.path.join(work_root, "exit_probe.cpp")
        with open(probe, "w", encoding="utf-8") as fh:
            fh.write('#include <cstdio>\n#undef _WIN32\n'
                     '#define GREEN_CURVE_POSIX_TEST_ENVIRONMENT_H\n'
                     '#define GC_TEST_EXIT_ENVIRONMENT_BLOCKED 120\n'
                     '#include "test_exit_status.h"\n'
                     'static_assert(20480 % 256 == 0 && 20736 % 256 == 0, "codes that truncate to 0");\n'
                     'int main(){ return (gc_test_exit_code(20480)==0 || gc_test_exit_code(20736)==0) ? 1 : 0; }\n')
        cmd = [clang, "-std=c++17", "-O1", f"-I{tst}", "-o", out_exe, probe]
    else:
        return "UNSUPPORTED", f"unknown win suite {suite}"

    rc, out, err, timed = run_bounded(cmd, work_root, env, timeout_s)
    if timed:
        return "TIMEOUT", "compile timeout"
    if rc != 0:
        return "COMPILE_FAIL", err[-300:]
    if suite == "win_sim":
        return run_parts_side_by_side([out_exe], work_root, env, parts or WINDOWS_SUITE_PARTS, expect, timeout_s)
    rc, out, err, timed = run_bounded([out_exe], work_root, env, timeout_s)
    if timed:
        return "TIMEOUT", f"run timeout ({timeout_s}s)"
    return classify_run(rc, out, err, expect)


def run_suite_linux(suite, work_root, clang, ver, out_exe, expect, timeout_s, parts=()):
    src = os.path.join(work_root, "source")
    tst = os.path.join(work_root, "tests")
    env = os.environ.copy()
    common_src = [
        os.path.join(src, name) for name in (
            "fan_curve.cpp", "config_text_utils.cpp", "app_shared.cpp",
            "vf_backends.cpp", "platform_posix.cpp",
        )
    ]
    if suite == "linux_tui":
        from security_gates import LINUX_FIXTURE_EXTRA_SOURCES
        fixture = "linux_tui_session_sim_fixture"
        sources = [os.path.join(tst, fixture + ".cpp")]
        for name in LINUX_FIXTURE_EXTRA_SOURCES[fixture]:
            sources.append(os.path.join(work_root, name) if name.startswith("tests/") else os.path.join(src, name))
        base = [clang, "-std=c++17", "-O1", "-fno-exceptions", "-fno-rtti",
                f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1", f"-I{src}", f"-I{tst}"]
        objects = [f"{out_exe}-{index}.o" for index in range(len(sources))]
        with ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
            built = list(pool.map(lambda pair: run_bounded(
                [*base, "-c", pair[0], "-o", pair[1]], work_root, env, timeout_s), zip(sources, objects)))
        for rc, _, err, timed in built:
            if timed:
                return "TIMEOUT", "compile timeout"
            if rc != 0:
                return "COMPILE_FAIL", err[-300:]
        rc, _, err, timed = run_bounded([clang, "-o", out_exe, *objects, "-pthread", "-ldl"], work_root, env, timeout_s)
        if timed:
            return "TIMEOUT", "link timeout"
        if rc != 0:
            return "COMPILE_FAIL", err[-300:]
        known = part_index(os.path.join(tst, "linux_tui_session_scenarios.h"))
        return run_parts_until_failure([out_exe], work_root, env, [known[p] for p in parts], expect, timeout_s)
    if suite in ("linux_sim", "linux_fuzz", "linux_race"):
        program = {"linux_sim": "linux_full_sim_fixture.cpp", "linux_fuzz": "integrated_sim_fuzz.cpp",
                   "linux_race": "linux_race_fixture.cpp"}[suite]
        sanitize = ["-g", "-fsanitize=thread"] if suite == "linux_race" else []
        cmd = [
            clang, "-std=c++17", "-O1", "-fno-exceptions", "-fno-rtti",
            f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
            f"-I{src}", f"-I{tst}",
            "-o", out_exe, *sanitize,
            os.path.join(tst, program),
            *common_src, "-pthread", "-ldl",
        ]
    elif suite == "linux_commit_rb":
        probe = os.path.join(work_root, "lnx_crb_probe.cpp")
        with open(probe, "w", encoding="utf-8") as fh:
            fh.write('#include <cstdio>\n'
                     'int run_linux_daemon_commit_rollback_tests();\n'
                     'int run_linux_nvml_lifetime_tests();\n'
                     'int main(){ int r1 = run_linux_daemon_commit_rollback_tests();'
                     ' int r2 = run_linux_nvml_lifetime_tests();'
                     ' int rc = r1 ? r1 : r2;'
                     ' if(rc) std::fprintf(stderr,"rc=%d\\n",rc); return rc; }\n')
        cmd = [
            clang, "-std=c++17", "-O1", "-fno-exceptions", "-fno-rtti",
            f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
            f"-I{src}", f"-I{tst}",
            "-o", out_exe, probe,
            os.path.join(tst, "linux_daemon_commit_rollback_tests.cpp"),
            os.path.join(tst, "linux_nvml_lifetime_tests.cpp"),
            *common_src, "-pthread", "-ldl",
        ]
    else:
        return "UNSUPPORTED", f"unknown linux suite {suite}"

    rc, out, err, timed = run_bounded(cmd, work_root, env, timeout_s)
    if timed:
        return "TIMEOUT", "compile timeout"
    if rc != 0:
        return "COMPILE_FAIL", err[-300:]
    if suite == "linux_sim":
        return run_parts_side_by_side([out_exe], work_root, env, parts or LINUX_SUITE_PARTS, expect, timeout_s)
    rc, out, err, timed = run_bounded([out_exe], work_root, env, timeout_s)
    if timed:
        return "TIMEOUT", f"run timeout ({timeout_s}s)"
    return classify_run(rc, out, err, expect)


def apply_mutation(mut, tree):
    """Edit the copy at TREE.  Every anchor has to match exactly once; else returns why."""
    for edit in mut.get("edits") or ((mut["old"], mut["new"]),):
        rel_file, old_txt, new_txt = edit if len(edit) == 3 else (mut["file"], *edit)
        target = os.path.join(tree, rel_file.replace("/", os.sep))
        with open(target, "r", encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        if text.count(old_txt) != 1:
            return f"anchor matched {text.count(old_txt)} times in {rel_file}"
        with open(target, "w", encoding="utf-8") as fh:
            fh.write(text.replace(old_txt, new_txt, 1))
    return ""


def parse_arguments(argv):
    """(options, problem).  A mistyped option must not run something else and pass."""
    host = "win" if sys.platform == "win32" else ("linux" if sys.platform.startswith("linux") else "other")
    options = {"platform": host, "timeout": 120, "jobs": max(1, (os.cpu_count() or 2) // 4), "only": []}
    for arg in argv:
        name, equals, value = arg.partition("=")
        key, value = name[2:], value.strip()
        if not name.startswith("--") or key not in options or not equals or not value:
            return options, f"unknown or incomplete option {arg}"
        if key == "only":
            options["only"].extend(x.strip() for x in value.split(",") if x.strip())
        elif key == "platform":
            options["platform"] = value
        elif not value.isdigit() or int(value) < 1:
            return options, f"{name} needs a positive number"
        else:
            options[key] = int(value)
    return options, ""


def main():
    if sys.argv[1:] == ["--self-test"]:
        return run_self_tests()
    options, problem = parse_arguments(sys.argv[1:])
    if problem:
        print(f"ERROR: {problem}", file=sys.stderr)
        return 2
    plat, timeout_s, jobs, only = (options[key] for key in ("platform", "timeout", "jobs", "only"))

    if plat == "win":
        if sys.platform != "win32":
            print("UNSUPPORTED: Windows mutation run requested on non-Windows host", file=sys.stderr)
            return 2
        clang = find_pinned_win_clang()
        if not clang:
            print("ERROR: pinned llvm-mingw/bin/clang++.exe not found (refusing global fallback)", file=sys.stderr)
            return 2
        allowed_suites = {"win_sim", "win_fuzz", "win_reg", "exit_test", "win_gui"}
        runner = run_suite_win
    elif plat == "linux":
        if not sys.platform.startswith("linux"):
            print("UNSUPPORTED: Linux mutation run requested on non-Linux host", file=sys.stderr)
            return 2
        clang = find_linux_clang()
        if not clang:
            print("ERROR: clang++ not found on Linux host", file=sys.stderr)
            return 2
        allowed_suites = {"linux_sim", "linux_fuzz", "linux_race", "linux_commit_rb", "linux_tui"}
        runner = run_suite_linux
    else:
        print(f"UNSUPPORTED: platform '{plat}' is not supported by sim_mutation_check", file=sys.stderr)
        return 2

    plat_muts = [m for m in MUTATIONS if m["suite"] in allowed_suites]
    if only:
        selected, missing = resolve_only_ids(only, plat_muts)
        if missing:
            print(f"ERROR: unknown/unmatched mutation ID(s) for platform={plat}: {missing}", file=sys.stderr)
            return 2
    else:
        selected = plat_muts
    if not selected:
        print(f"ERROR: no mutations matched platform={plat}", file=sys.stderr)
        return 2

    ver = read_version()
    needed_suites = sorted({m["suite"] for m in selected})
    killed = survived = unrelated = errors = 0

    with tempfile.TemporaryDirectory(prefix="gc_sim_mut_") as work:
        shutil.copytree(SOURCE_DIR, os.path.join(work, "source"))
        shutil.copytree(TESTS_DIR, os.path.join(work, "tests"))

        # MANDATORY passing unmodified baseline for EVERY suite we will score (even with --only!).
        for suite in needed_suites:
            base_exe = os.path.join(work, f"base_{suite}" + (".exe" if plat == "win" else ""))
            named = [m.get("parts", ()) for m in selected if m["suite"] == suite]
            # One mutation without named parts needs the whole suite as its baseline.
            parts = sorted({name for names in named for name in names}) if all(named) else ()
            st, info = runner(suite, work, clang, ver, base_exe, (), timeout_s, parts)
            if st != "SURVIVED":
                print(f"BASELINE FAILED [{suite}] ({st}): {info}", file=sys.stderr)
                return 2
            print(f"[BASELINE OK] {suite}")

        def score(mut):
            # Every mutation gets its own copy, so several can be built at once.
            tree = os.path.join(work, mut["id"])
            shutil.copytree(os.path.join(work, "source"), os.path.join(tree, "source"))
            shutil.copytree(os.path.join(work, "tests"), os.path.join(tree, "tests"))
            try:
                problem = apply_mutation(mut, tree)
                if problem:
                    return "ERROR", problem
                exe = os.path.join(tree, "mutant" + (".exe" if plat == "win" else ""))
                return runner(mut["suite"], tree, clang, ver, exe, mut["expect"], timeout_s, mut.get("parts", ()))
            finally:
                shutil.rmtree(tree, ignore_errors=True)

        with ThreadPoolExecutor(max_workers=jobs) as pool:
            for mut, (status, detail) in zip(selected, pool.map(score, selected)):
                print(f"[{status}] {mut['id']}: {mut['desc']} ({detail})", flush=True)
                if status == "KILLED":
                    killed += 1
                elif status == "SURVIVED":
                    survived += 1
                elif status == "UNRELATED_FAIL":
                    unrelated += 1
                else:
                    errors += 1

    print(f"Mutation summary ({plat}): {killed} killed, {survived} survived, "
          f"{unrelated} unrelated, {errors} errors (total={len(selected)})")
    return 1 if (survived > 0 or unrelated > 0 or errors > 0) else 0


if __name__ == "__main__":
    sys.exit(main())
