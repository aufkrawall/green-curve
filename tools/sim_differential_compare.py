# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""Strict cross-platform differential simulation comparison (Findings K & M).

Validates a mandatory scenario manifest and expanded field schema, rejects
missing, duplicate, malformed, or wrong-platform records, checks semantic
expected outcomes on BOTH platforms (failing even when both platforms share
the same wrong value), and verifies every non-platform-specific field matches
identically.

Modes:
  python tools/sim_differential_compare.py
      Build & run both Windows and Linux simulators (via WSL on Windows) and compare.
  python tools/sim_differential_compare.py --compare-files <win.txt> <linux.txt>
      Compare previously captured DIFF_SUMMARY outputs (used in split-OS CI jobs).
  python tools/sim_differential_compare.py --self-test
      Run negative-control tests proving bad rollbacks, duplicates, missing
      scenarios/fields, wrong platforms, and shared-wrong values are rejected.
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_DIR = os.path.join(ROOT, "source")
TESTS_DIR = os.path.join(ROOT, "tests")

REQUIRED_FIELDS = (
    "ok", "scalarGpu", "lastVf", "vfMin", "vfMax", "vfHash",
    "lock", "excl", "memEff", "powerMw", "pin",
    "fan0", "fan1", "fan2", "activeMode", "faultKind", "faultHb",
    "active", "actGpu", "actPwr",
)

REQUIRED_SCENARIOS = (
    "selective_gpu_excl10",
    "selective_to_uniform_pos",
    "mem_preserves_fan",
    "sparse_fan_only_auto",
    "flatten_to_hard_pin",
    "flatten_scalar_uniform",
    "emergency_handback_3fan",
    "handback_emg_unsup",
    "multi_gpu_isolation",
    "failed_apply_rollback",
)

# Semantic expected values enforced on BOTH platforms (catches shared-wrong
# bugs where both OSes agree on a broken result!).
EXPECTED_COMMON = {
    "selective_gpu_excl10": {
        "ok": "1", "scalarGpu": "0", "lastVf": "90000", "vfMin": "0", "vfMax": "90000",
        "lock": "0/-1/0", "excl": "10", "activeMode": "0", "faultKind": "0", "faultHb": "0",
        "active": "1", "actGpu": "1", "actPwr": "0",
    },
    "selective_to_uniform_pos": {
        "ok": "1", "scalarGpu": "66", "lastVf": "0", "vfMin": "0", "vfMax": "0",
        "lock": "0/-1/0", "excl": "0", "activeMode": "0", "faultKind": "0", "faultHb": "0",
        "active": "1", "actGpu": "1", "actPwr": "0",
    },
    "mem_preserves_fan": {
        "ok": "1", "memEff": "400", "fan0": "1/60", "fan1": "1/60", "fan2": "1/60",
        "activeMode": "1", "faultKind": "0", "faultHb": "0", "active": "1",
    },
    "sparse_fan_only_auto": {
        "ok": "1", "memEff": "400", "fan0": "0/60", "fan1": "0/60", "fan2": "0/60",
        "activeMode": "0", "faultKind": "0", "faultHb": "0", "active": "1",
    },
    "flatten_to_hard_pin": {
        "ok": "1", "scalarGpu": "0", "activeMode": "0", "faultKind": "0", "faultHb": "0",
        "active": "1", "pin": "1/1635",
    },
    "emergency_handback_3fan": {
        "ok": "0", "fan0": "0/35", "fan1": "0/35", "fan2": "1/100",
        "activeMode": "1", "faultHb": "2", "active": "1",
    },
    "handback_emg_unsup": {
        "ok": "0", "fan0": "0/35", "fan1": "0/35", "fan2": "1/100",
        "activeMode": "1", "faultHb": "2", "active": "1",
    },
    "multi_gpu_isolation": {
        "ok": "1", "fan0": "1/60", "fan1": "1/60", "fan2": "1/60",
        "activeMode": "1", "faultKind": "0", "faultHb": "0", "active": "1",
    },
}

# Exact per-platform expected values for documented intentional OS differences.
PLATFORM_EXPECTATIONS = {
    "failed_apply_rollback": {
        "win": {
            "ok": "0", "scalarGpu": "0", "powerMw": "320000",
            "fan0": "0/35", "fan1": "0/35", "fan2": "1/100",
            "activeMode": "1", "faultKind": "1", "faultHb": "2",
            "active": "1", "actGpu": "0", "actPwr": "0",
        },
        "linux": {
            "ok": "0", "scalarGpu": "95", "powerMw": "288000",
            "fan0": "1/35", "fan1": "1/35", "fan2": "1/35",
            "activeMode": "1", "faultKind": "0", "faultHb": "0",
            "active": "1", "actGpu": "1", "actPwr": "1",
        },
    },
    "flatten_to_hard_pin": {
        # Linux writes negative tail offsets alongside HARD pin (skipVerify=true);
        # Windows leaves tail offsets at 0 and relies on the hardware clock pin.
        "win": {"lastVf": "0", "vfMin": "0", "vfMax": "30000", "vfHash": "a5285995"},
        "linux": {"lastVf": "-1170000", "vfMin": "-1170000", "vfMax": "30000", "vfHash": "b8cbea2d"},
    },
    "flatten_scalar_uniform": {
        # Intentional legacy difference:
        # - Windows legacy GPU-offset Apply replaces prior FLATTEN/curve intent
        #   (clearLockAndPoints=true), so scalar +20 MHz runs unlocked with zero VF.
        # - Linux legacy GPU-offset Apply retains prior FLATTEN (service_merge_desired),
        #   composing +20 MHz into VF below the 1365 MHz ceiling with scalar=0.
        "win": {
            "ok": "1", "scalarGpu": "20", "lastVf": "0", "vfMin": "0", "vfMax": "0",
            "vfHash": "e5464095",
            "lock": "0/-1/0", "activeMode": "0", "faultHb": "0", "active": "1", "actGpu": "1",
        },
        "linux": {
            "ok": "1", "scalarGpu": "0", "lastVf": "-2500000", "vfMin": "-2500000", "vfMax": "45000",
            "vfHash": "922a1b4d",
            "lock": "1/55/1365", "activeMode": "0", "faultHb": "0", "active": "1", "actGpu": "1",
        },
    },
}

WIN_SERVICE_SOURCES = (
    "app_shared.cpp", "config_utils.cpp", "config_text_utils.cpp",
    "fan_curve.cpp", "ssp_glue.cpp", "process_hardening.cpp",
    "service_acl.cpp", "service_path_chain.cpp",
    "service_acl_handle.cpp", "service_install_location.cpp",
    "service_acl_claim.cpp", "platform_win32.cpp", "vf_backends.cpp",
)
WIN_LIBS = (
    "-luser32", "-lgdi32", "-ladvapi32", "-lshell32", "-lole32",
    "-lwtsapi32", "-luserenv", "-luuid", "-ldbghelp", "-lversion",
    "-lcomctl32", "-lsetupapi", "-lcfgmgr32", "-lbcrypt", "-lwinhttp",
)
LINUX_SOURCES = (
    "fan_curve.cpp", "config_text_utils.cpp", "app_shared.cpp",
    "vf_backends.cpp", "platform_posix.cpp",
)


def read_version():
    with open(os.path.join(ROOT, "VERSION"), "r", encoding="utf-8") as fh:
        return fh.read().strip()


def parse_diff_lines(text, expected_os):
    records = {}
    errors = []
    for lineno, line in enumerate(text.splitlines(), 1):
        if not line.startswith("DIFF_SUMMARY "):
            continue
        fields = {}
        bad_tok = False
        for tok in line.split()[1:]:
            if "=" not in tok:
                errors.append(f"line {lineno}: malformed token '{tok}'")
                bad_tok = True
                break
            k, v = tok.split("=", 1)
            if not k or not v or k in fields:
                errors.append(f"line {lineno}: empty or duplicate key '{k}'")
                bad_tok = True
                break
            fields[k] = v
        if bad_tok:
            continue
        name = fields.pop("name", None)
        got_os = fields.pop("os", None)
        if not name:
            errors.append(f"line {lineno}: missing scenario name")
            continue
        if got_os != expected_os:
            errors.append(f"{name}: expected os={expected_os}, got os={got_os}")
            continue
        if name in records:
            errors.append(f"{name}: duplicate DIFF_SUMMARY record")
            continue
        missing = [f for f in REQUIRED_FIELDS if f not in fields]
        if missing:
            errors.append(f"{name} ({expected_os}): missing required field(s) {missing}")
            continue
        records[name] = fields
    return records, errors


def compare_records(win, lnx, win_errors=(), lnx_errors=(), required_scenarios=REQUIRED_SCENARIOS):
    mismatches = []
    for e in (*win_errors, *lnx_errors):
        mismatches.append(f"[SCHEMA] {e}")
    if not win or not lnx:
        mismatches.append("[SCHEMA] empty DIFF_SUMMARY corpus")
        return mismatches, 0
    matched = 0
    all_names = sorted(set(required_scenarios) | set(win) | set(lnx))
    for name in all_names:
        if name not in required_scenarios:
            mismatches.append(f"[UNEXPECTED] {name}: not in REQUIRED_SCENARIOS manifest")
            continue
        if name not in win or name not in lnx:
            mismatches.append(
                f"[MISSING] {name}: win={'yes' if name in win else 'no'} linux={'yes' if name in lnx else 'no'}"
            )
            continue
        common_exp = EXPECTED_COMMON.get(name, {})
        exp_map = PLATFORM_EXPECTATIONS.get(name, {})
        win_exp = dict(common_exp)
        win_exp.update(exp_map.get("win", {}))
        lnx_exp = dict(common_exp)
        lnx_exp.update(exp_map.get("linux", {}))
        diffs = []
        # Verify explicit semantic expectations strictly on both platforms.
        for k, ev in sorted(win_exp.items()):
            av = win[name].get(k)
            if av != ev:
                diffs.append(f"win.{k}={av} (expected {ev})")
        for k, ev in sorted(lnx_exp.items()):
            av = lnx[name].get(k)
            if av != ev:
                diffs.append(f"linux.{k}={av} (expected {ev})")
        # Every field NOT pinned separately per platform must match identically.
        checked_platform_keys = set(exp_map.get("win", {})) | set(exp_map.get("linux", {}))
        keys = sorted(set(win[name]) | set(lnx[name]))
        for k in keys:
            if k in checked_platform_keys:
                continue
            wv = win[name].get(k)
            lv = lnx[name].get(k)
            if wv != lv:
                diffs.append(f"{k}: win={wv} linux={lv}")
        if diffs:
            mismatches.append(f"[DIVERGED] {name}: " + ", ".join(diffs))
        else:
            matched += 1
    return mismatches, matched


def run_self_tests():
    def line(name, os_name, **kw):
        base = {
            "ok": "1", "scalarGpu": "0", "lastVf": "0", "vfMin": "0", "vfMax": "0",
            "vfHash": "00000000", "lock": "0/-1/0", "excl": "0",
            "memEff": "0", "powerMw": "320000", "pin": "0/0",
            "fan0": "0/0", "fan1": "0/0", "fan2": "0/0",
            "activeMode": "0", "faultKind": "0", "faultHb": "0",
            "active": "1", "actGpu": "0", "actPwr": "0",
        }
        base.update(kw)
        toks = " ".join(f"{k}={v}" for k, v in base.items())
        return f"DIFF_SUMMARY name={name} os={os_name} {toks}"

    # 1. Valid rollback passes.
    w_good = line("failed_apply_rollback", "win", ok="0", fan0="0/35", fan1="0/35",
                  fan2="1/100", activeMode="1", faultKind="1", faultHb="2")
    l_good = line("failed_apply_rollback", "linux", ok="0", scalarGpu="95", powerMw="288000",
                  fan0="1/35", fan1="1/35", fan2="1/35", activeMode="1", actGpu="1", actPwr="1")
    wr, we = parse_diff_lines(w_good, "win")
    lr, le = parse_diff_lines(l_good, "linux")
    mm, ok_n = compare_records(wr, lr, we, le, ("failed_apply_rollback",))
    assert not mm and ok_n == 1, f"valid rollback failed: {mm}"

    # 2. Reviewer negative control: win stranded at 35%, linux emergency 100% -> MUST FAIL!
    w_bad = line("failed_apply_rollback", "win", ok="0", fan0="0/35", fan1="0/35",
                 fan2="1/35", activeMode="1", faultKind="1", faultHb="2")
    l_bad = line("failed_apply_rollback", "linux", ok="0", scalarGpu="95", powerMw="288000",
                 fan0="1/100", fan1="1/100", fan2="1/100", activeMode="1", actGpu="1", actPwr="1")
    wr, we = parse_diff_lines(w_bad, "win")
    lr, le = parse_diff_lines(l_bad, "linux")
    mm, _ = compare_records(wr, lr, we, le, ("failed_apply_rollback",))
    assert mm and "win.fan2=1/35" in mm[0] and "linux.fan0=1/100" in mm[0], f"bad rollback passed: {mm}"

    # 3. Duplicate record rejected.
    wr, we = parse_diff_lines(w_good + "\n" + w_good, "win")
    assert we and "duplicate" in we[0], f"duplicate accepted: {we}"

    # 4. Wrong os= tag rejected.
    wr, we = parse_diff_lines(w_good.replace("os=win", "os=linux"), "win")
    assert we and "expected os=win" in we[0], f"wrong os accepted: {we}"

    # 5. Missing required field rejected.
    bad_field = w_good.replace(" memEff=0", "")
    wr, we = parse_diff_lines(bad_field, "win")
    assert we and "missing required field" in we[0], f"missing field accepted: {we}"

    # 6. Missing scenario from manifest rejected.
    wr, we = parse_diff_lines(w_good, "win")
    lr, le = parse_diff_lines(l_good, "linux")
    mm, _ = compare_records(wr, lr, we, le, ("failed_apply_rollback", "mem_preserves_fan"))
    assert mm and any("MISSING" in m for m in mm), f"missing scenario accepted: {mm}"

    # 7. Shared-wrong outcome on semantic common field (memEff clobbered on BOTH OSes!).
    wb = line("mem_preserves_fan", "win", memEff="0", fan0="1/60", fan1="1/60", fan2="1/60", activeMode="1")
    lb = line("mem_preserves_fan", "linux", memEff="0", fan0="1/60", fan1="1/60", fan2="1/60", activeMode="1")
    wr, we = parse_diff_lines(wb, "win")
    lr, le = parse_diff_lines(lb, "linux")
    mm, _ = compare_records(wr, lr, we, le, ("mem_preserves_fan",))
    assert mm and "win.memEff=0" in mm[0] and "linux.memEff=0" in mm[0], f"shared-wrong memEff accepted: {mm}"

    # 8. Shared-wrong outcome on selective_to_uniform_pos (both leave residual VF!).
    wb2 = line("selective_to_uniform_pos", "win", scalarGpu="66", lastVf="90000", vfMax="90000", actGpu="1")
    lb2 = line("selective_to_uniform_pos", "linux", scalarGpu="66", lastVf="90000", vfMax="90000", actGpu="1")
    wr, we = parse_diff_lines(wb2, "win")
    lr, le = parse_diff_lines(lb2, "linux")
    mm, _ = compare_records(wr, lr, we, le, ("selective_to_uniform_pos",))
    assert mm and "win.lastVf=90000" in mm[0] and "linux.lastVf=90000" in mm[0], f"shared-wrong stacking accepted: {mm}"

    # 9. Shared-wrong outcome on emergency_handback_3fan (both report Auto=0!).
    wb3 = line("emergency_handback_3fan", "win", ok="0", fan2="1/100", activeMode="0", faultHb="2")
    lb3 = line("emergency_handback_3fan", "linux", ok="0", fan2="1/100", activeMode="0", faultHb="2")
    wr, we = parse_diff_lines(wb3, "win")
    lr, le = parse_diff_lines(lb3, "linux")
    mm, _ = compare_records(wr, lr, we, le, ("emergency_handback_3fan",))
    assert mm and "win.activeMode=0" in mm[0] and "linux.activeMode=0" in mm[0], f"shared-wrong Auto mode accepted: {mm}"

    print("sim_differential_compare self-tests passed (9/9)")
    return 0


def run_windows_diff(ver):
    clang = os.path.join(ROOT, "llvm-mingw", "bin", "clang++.exe")
    if not os.path.isfile(clang):
        print(f"ERROR: pinned toolchain missing: {clang}", file=sys.stderr)
        return None
    out = os.path.join(ROOT, "build-tmp", "diff_win_sim.exe")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    cmd = [
        clang, "-std=c++17", "-O1", "-DNDEBUG",
        "-DGREEN_CURVE_SERVICE_BINARY=1",
        f'-DAPP_VERSION="{ver}"', "-DAPP_BUILD_NUMBER=1",
        "-fno-exceptions", "-fno-rtti",
        f"-I{SOURCE_DIR}", f"-I{TESTS_DIR}",
        "-o", out,
        os.path.join(TESTS_DIR, "windows_full_sim_fixture.cpp"),
        *(os.path.join(SOURCE_DIR, s) for s in WIN_SERVICE_SOURCES),
        *WIN_LIBS,
    ]
    c = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=180)
    if c.returncode != 0:
        print("Windows diff compile failed:\n" + c.stderr[-1500:], file=sys.stderr)
        return None
    env = os.environ.copy()
    env["PATH"] = os.path.dirname(clang) + os.pathsep + env.get("PATH", "")
    env["GC_SIM_DUMP_DIFF"] = "1"
    r = subprocess.run([out], cwd=ROOT, env=env, capture_output=True, text=True, timeout=180)
    if r.returncode != 0:
        print("Windows diff run failed:\n" + r.stderr[-1500:], file=sys.stderr)
        return None
    return r.stdout


def run_linux_diff(ver):
    helper = os.path.join(ROOT, "build-tmp", "_diff_linux_runner.py")
    os.makedirs(os.path.dirname(helper), exist_ok=True)
    with open(helper, "w", encoding="utf-8") as fh:
        fh.write(
            "import os, subprocess, sys\n"
            f"ver = {ver!r}\n"
            "out = '/tmp/gc_diff_linux_sim'\n"
            "cmd = ['clang++', '-std=c++17', '-O1', '-fno-exceptions', '-fno-rtti',\n"
            "       f'-DAPP_VERSION=\"{ver}\"', '-DAPP_BUILD_NUMBER=1',\n"
            "       '-Isource', '-Itests', '-o', out,\n"
            "       'tests/linux_full_sim_fixture.cpp',\n"
            + ",\n".join(f"       'source/{s}'" for s in LINUX_SOURCES) + ",\n"
            "       '-pthread', '-ldl']\n"
            "c = subprocess.run(cmd, capture_output=True, text=True)\n"
            "if c.returncode != 0:\n"
            "    sys.stderr.write(c.stderr[-1500:])\n"
            "    sys.exit(2)\n"
            "env = os.environ.copy(); env['GC_SIM_DUMP_DIFF'] = '1'\n"
            "r = subprocess.run([out], env=env, capture_output=True, text=True)\n"
            "sys.stdout.write(r.stdout)\n"
            "sys.stderr.write(r.stderr)\n"
            "sys.exit(r.returncode)\n"
        )
    if sys.platform == "win32":
        if not shutil.which("wsl"):
            print("ERROR: WSL unavailable for cross-OS differential compare", file=sys.stderr)
            return None
        r = subprocess.run(["wsl", "python3", "build-tmp/_diff_linux_runner.py"],
                           cwd=ROOT, capture_output=True, text=True, timeout=180)
    else:
        r = subprocess.run([sys.executable, helper],
                           cwd=ROOT, capture_output=True, text=True, timeout=180)
    if r.returncode != 0:
        print("Linux diff run failed:\n" + r.stderr[-1500:], file=sys.stderr)
        return None
    return r.stdout


def main():
    if "--self-test" in sys.argv:
        return run_self_tests()
    if "--compare-files" in sys.argv:
        idx = sys.argv.index("--compare-files")
        if idx + 2 >= len(sys.argv):
            print("usage: sim_differential_compare.py --compare-files <win.txt> <linux.txt>", file=sys.stderr)
            return 2
        with open(sys.argv[idx + 1], "r", encoding="utf-8") as fh:
            win_text = fh.read()
        with open(sys.argv[idx + 2], "r", encoding="utf-8") as fh:
            lnx_text = fh.read()
    else:
        ver = read_version()
        win_text = run_windows_diff(ver)
        lnx_text = run_linux_diff(ver)
        if win_text is None or lnx_text is None:
            return 2
    win, we = parse_diff_lines(win_text, "win")
    lnx, le = parse_diff_lines(lnx_text, "linux")
    mismatches, matched = compare_records(win, lnx, we, le)
    for m in mismatches:
        print(m)
    print(f"Differential compare: {matched}/{len(REQUIRED_SCENARIOS)} matched, {len(mismatches)} diverged")
    return 1 if mismatches else 0


if __name__ == "__main__":
    sys.exit(main())
