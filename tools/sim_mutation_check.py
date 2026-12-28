# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""Isolated mutation-testing runner for Green Curve's headless simulation suite.

Copies `source/` and `tests/` into a temporary scratch workspace (NEVER mutates
the working tree), injects targeted safety-critical production defects one at a
time, compiles and executes the relevant native simulation fixture using the
repository's pinned toolchain, and reports killed vs surviving mutations.

Usage:
    python tools/sim_mutation_check.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_DIR = os.path.join(SCRIPT_DIR, "source")
TESTS_DIR = os.path.join(SCRIPT_DIR, "tests")

MUTATIONS = (
    {
        "id": "M1_drop_failed_apply_handback",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": "    const bool autoVerified = nvml_emergency_fan_handback(\n"
               "        &report, fanDetail, sizeof(fanDetail));",
        "new": "    report.outcome = FAN_HANDBACK_OUTCOME_VERIFIED_AUTO;\n"
               "    const bool autoVerified = true;",
        "suite": "win_sim",
        "desc": "Suppress failed-Apply fan handback and falsely claim Auto",
    },
    {
        "id": "M2_abort_emergency_on_first_fan",
        "file": "source/fan_emergency_handback_policy.h",
        "old": "    for (unsigned int f = 0; f < fanCount; ++f) {\n"
               "        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO) continue;\n"
               "        emergencyWriteAttempted[f] = true;\n"
               "        emergencyWriteOk[f] = tryEmergency(f, report.emergencyPercent);\n"
               "    }",
        "new": "    for (unsigned int f = 0; f < fanCount; ++f) {\n"
               "        if (report.perFan[f] == FAN_HANDBACK_FAN_VERIFIED_AUTO) continue;\n"
               "        emergencyWriteAttempted[f] = true;\n"
               "        emergencyWriteOk[f] = tryEmergency(f, report.emergencyPercent);\n"
               "        if (!emergencyWriteOk[f]) break;\n"
               "    }",
        "suite": "win_sim",
        "desc": "Abort emergency fan cooling after the first failing fan",
    },
    {
        "id": "M3_drop_failed_apply_watchdog_scope",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": '    ServiceHardwareWorkScope hardwareWork("failed-apply fan handback");',
        "new": '    /* mutated: watchdog scope omitted */',
        "suite": "win_sim",
        "desc": "Run failed-Apply fan handback outside ServiceHardwareWorkScope",
    },
    {
        "id": "M4_drop_emergency_ownership_retention",
        "file": "source/main_service_lifecycle_apply.cpp",
        "old": "    return true;\n}\n\n// A failed automatic hardware write:",
        "new": "    return false;\n}\n\n// A failed automatic hardware write:",
        "suite": "win_sim",
        "desc": "Clear active ownership even when emergency handback failed/partial",
    },
    {
        "id": "M5_thermal_oracle_ignores_degraded_fan",
        "file": "tests/sim_invariants.h",
        "old": "    if (healthyFans == 0) return true;",
        "new": "    if (deadFans > 0 || healthyFans == 0) return true;",
        "suite": "win_reg",
        "desc": "Disable thermal oracle whenever any single fan is degraded",
    },
    {
        "id": "M6_exit_code_truncation",
        "file": "tests/test_exit_status.h",
        "old": "    const int low8 = diagnosticCode & 0xFF;",
        "new": "    return diagnosticCode & 0xFF;\n    const int low8 = diagnosticCode & 0xFF;",
        "suite": "exit_test",
        "desc": "Reintroduce POSIX exit-code truncation for multiples of 256",
    },
    {
        "id": "M7_drop_apply_ceiling_lock",
        "file": "source/apply_clock_ceiling_policy.h",
        "old": "    plan.arm = nvmlLockedClocksAvailable;",
        "new": "    plan.arm = false;",
        "suite": "win_sim",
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
        "desc": "Use AGREEMENT instead of LIVE_BASE on proven unshaped stock curves",
    },
    {
        "id": "M10_drop_clear_pos_vf_before_scalar",
        "file": "source/gpu_backend_apply_scalar_shift_runtime.h",
        "old": "    if (posCount == 0) return true;",
        "new": "    return true;\n    if (posCount == 0) return true;",
        "suite": "win_sim",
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
        "desc": "Let stale selective VF state mask a live non-zero NVML scalar on split backends",
    },
)


def find_win_clang():
    pinned = os.path.join(SCRIPT_DIR, "llvm-mingw", "bin", "clang++.exe")
    if os.path.isfile(pinned):
        return pinned
    return shutil.which("clang++")


def read_version():
    with open(os.path.join(SCRIPT_DIR, "VERSION"), "r", encoding="utf-8") as fh:
        return fh.read().strip()


def compile_and_run_win_sim(work_root, clang, ver, out_exe):
    src = os.path.join(work_root, "source")
    tst = os.path.join(work_root, "tests")
    service_sources = [
        os.path.join(src, name) for name in (
            "app_shared.cpp", "config_utils.cpp", "config_text_utils.cpp",
            "fan_curve.cpp", "ssp_glue.cpp", "process_hardening.cpp",
            "service_acl.cpp", "service_path_chain.cpp",
            "service_acl_handle.cpp", "service_install_location.cpp",
            "service_acl_claim.cpp", "platform_win32.cpp", "vf_backends.cpp",
        )
    ]
    libs = [
        "-luser32", "-lgdi32", "-ladvapi32", "-lshell32", "-lole32",
        "-lwtsapi32", "-luserenv", "-luuid", "-ldbghelp", "-lversion",
        "-lcomctl32", "-lsetupapi", "-lcfgmgr32", "-lbcrypt", "-lwinhttp",
    ]
    cmd = [
        clang, "-std=c++17", "-O1", "-DNDEBUG",
        "-DGREEN_CURVE_SERVICE_BINARY=1",
        f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
        "-fno-exceptions", "-fno-rtti",
        f"-I{src}", f"-I{tst}",
        "-o", out_exe,
        os.path.join(tst, "windows_full_sim_fixture.cpp"),
        *service_sources, *libs,
    ]
    comp = subprocess.run(cmd, cwd=work_root, capture_output=True, text=True)
    if comp.returncode != 0:
        return "COMPILE_FAIL", comp.stderr[-400:]
    env = os.environ.copy()
    env["PATH"] = os.path.dirname(clang) + os.pathsep + env.get("PATH", "")
    run = subprocess.run([out_exe], cwd=work_root, env=env, capture_output=True, text=True)
    if run.returncode != 0:
        return "KILLED", f"exit={run.returncode}"
    return "SURVIVED", "passed"


def compile_and_run_sim_world(work_root, clang, ver, out_exe):
    src = os.path.join(work_root, "source")
    tst = os.path.join(work_root, "tests")
    probe = os.path.join(work_root, "sim_world_probe.cpp")
    with open(probe, "w", encoding="utf-8") as fh:
        fh.write('#include <cstdio>\nint run_sim_virtual_world_tests();\n'
                 'int main(){ int rc = run_sim_virtual_world_tests(); '
                 'if(rc) std::fprintf(stderr,"rc=%d\\n",rc); return rc; }\n')
    cmd = [
        clang, "-std=c++17", "-O1", "-DNDEBUG",
        f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
        "-fno-exceptions", "-fno-rtti",
        f"-I{src}", f"-I{tst}",
        "-o", out_exe, probe,
        os.path.join(tst, "sim_virtual_world_tests.cpp"),
        os.path.join(src, "fan_curve.cpp"),
        os.path.join(src, "config_text_utils.cpp"),
        os.path.join(src, "vf_backends.cpp"),
    ]
    comp = subprocess.run(cmd, cwd=work_root, capture_output=True, text=True)
    if comp.returncode != 0:
        return "COMPILE_FAIL", comp.stderr[-400:]
    env = os.environ.copy()
    env["PATH"] = os.path.dirname(clang) + os.pathsep + env.get("PATH", "")
    run = subprocess.run([out_exe], cwd=work_root, env=env, capture_output=True, text=True)
    if run.returncode != 0:
        return "KILLED", f"exit={run.returncode}"
    return "SURVIVED", "passed"


def compile_and_run_exit_test(work_root, clang, ver, out_exe):
    tst = os.path.join(work_root, "tests")
    probe = os.path.join(work_root, "exit_probe.cpp")
    with open(probe, "w", encoding="utf-8") as fh:
        fh.write('#include <cstdio>\n#undef _WIN32\n'
                 '#define GREEN_CURVE_POSIX_TEST_ENVIRONMENT_H\n'
                 '#define GC_TEST_EXIT_ENVIRONMENT_BLOCKED 120\n'
                 '#include "test_exit_status.h"\n'
                 'int main(){ return (gc_test_exit_code(15616)==0 || gc_test_exit_code(15872)==0) ? 1 : 0; }\n')
    cmd = [clang, "-std=c++17", "-O1", f"-I{tst}", "-o", out_exe, probe]
    comp = subprocess.run(cmd, cwd=work_root, capture_output=True, text=True)
    if comp.returncode != 0:
        return "COMPILE_FAIL", comp.stderr[-400:]
    env = os.environ.copy()
    env["PATH"] = os.path.dirname(clang) + os.pathsep + env.get("PATH", "")
    run = subprocess.run([out_exe], cwd=work_root, env=env, capture_output=True, text=True)
    return ("KILLED", f"exit={run.returncode}") if run.returncode != 0 else ("SURVIVED", "passed")


def main():
    if sys.platform != "win32":
        print("sim_mutation_check: currently targets native Windows pinned llvm-mingw toolchain")
        return 0
    clang = find_win_clang()
    if not clang:
        print("ERROR: pinned llvm-mingw clang++ not found", file=sys.stderr)
        return 2
    ver = read_version()
    survived = 0
    killed = 0
    errors = 0

    only = set()
    for arg in sys.argv[1:]:
        if arg.startswith("--only="):
            only.update(x.strip() for x in arg[7:].split(",") if x.strip())
    selected = [m for m in MUTATIONS if not only or m["id"] in only]
    if not selected:
        print("ERROR: --only matched no mutations", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="gc_sim_mut_") as work:
        shutil.copytree(SOURCE_DIR, os.path.join(work, "source"))
        shutil.copytree(TESTS_DIR, os.path.join(work, "tests"))

        if not only:
            # Baseline sanity check: unmutated win_sim and win_reg must pass!
            st, info = compile_and_run_sim_world(work, clang, ver, os.path.join(work, "base_world.exe"))
            if st != "SURVIVED":
                print(f"BASELINE sim_world FAILED ({st}): {info}", file=sys.stderr)
                return 2
            st2, info2 = compile_and_run_win_sim(work, clang, ver, os.path.join(work, "base_win_sim.exe"))
            if st2 != "SURVIVED":
                print(f"BASELINE win_sim FAILED ({st2}): {info2}", file=sys.stderr)
                return 2

        for mut in selected:
            target = os.path.join(work, mut["file"].replace("/", os.sep))
            with open(target, "r", encoding="utf-8", errors="replace") as fh:
                orig = fh.read()
            pairs = mut.get("edits") or ((mut["old"], mut["new"]),)
            mutated = orig
            anchor_ok = True
            for old_txt, new_txt in pairs:
                if mutated.count(old_txt) != 1:
                    print(f"[ERROR] {mut['id']}: anchor matched {mutated.count(old_txt)} times in {mut['file']}")
                    errors += 1
                    anchor_ok = False
                    break
                mutated = mutated.replace(old_txt, new_txt, 1)
            if not anchor_ok:
                continue
            with open(target, "w", encoding="utf-8") as fh:
                fh.write(mutated)
            try:
                exe = os.path.join(work, mut["id"] + ".exe")
                if mut["suite"] == "win_sim":
                    status, detail = compile_and_run_win_sim(work, clang, ver, exe)
                elif mut["suite"] == "win_reg":
                    status, detail = compile_and_run_sim_world(work, clang, ver, exe)
                else:
                    status, detail = compile_and_run_exit_test(work, clang, ver, exe)
            finally:
                with open(target, "w", encoding="utf-8") as fh:
                    fh.write(orig)
            print(f"[{status}] {mut['id']}: {mut['desc']} ({detail})")
            if status == "KILLED":
                killed += 1
            elif status == "SURVIVED":
                survived += 1
            else:
                errors += 1

    print(f"Mutation summary: {killed} killed, {survived} survived, {errors} errors (total={len(selected)})")
    return 1 if (survived > 0 or errors > 0) else 0


if __name__ == "__main__":
    sys.exit(main())
