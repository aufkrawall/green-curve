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
from sim_core_mutations import CORE_MUTATIONS
from sim_extended_mutations import EXTENDED_MUTATIONS
from sim_safety_mutations import SAFETY_MUTATIONS

SCRIPT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_DIR = os.path.join(SCRIPT_DIR, "source")
TESTS_DIR = os.path.join(SCRIPT_DIR, "tests")

MUTATIONS = CORE_MUTATIONS + CLIENT_MUTATIONS + EXTENDED_MUTATIONS + SAFETY_MUTATIONS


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
        r = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, errors="replace", timeout=timeout_s)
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
                     'int run_fan_stall_tests();\nint run_gui_auto_restore_notice_tests();\n'
                     'int run_apply_correction_tests();\n'
                     'int main(){ int rc = run_scoped_apply_tests(); if (!rc) rc = run_apply_correction_tests(); if (!rc) rc = run_sim_virtual_world_tests(); '
                     'if (!rc) rc = run_gui_auto_restore_notice_tests(); if (!rc) rc = run_fan_stall_tests(); '
                     'if(rc) std::fprintf(stderr,"rc=%d\\n",rc); return rc; }\n')
        cmd = [
            clang, "-std=c++17", "-O1", "-DNDEBUG",
            f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
            "-fno-exceptions", "-fno-rtti",
            f"-I{src}", f"-I{tst}",
            "-o", out_exe, probe,
            os.path.join(tst, "sim_virtual_world_tests.cpp"),
            os.path.join(tst, "scoped_apply_tests.cpp"),
            os.path.join(tst, "fan_stall_tests.cpp"),
            os.path.join(tst, "gui_auto_restore_notice_tests.cpp"),
            os.path.join(tst, "apply_correction_tests.cpp"),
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
