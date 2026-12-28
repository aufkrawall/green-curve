# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""Automated cross-platform differential simulation comparison.

Compiles and runs BOTH the native Windows service headless simulator and the
native Linux daemon headless simulator (via host clang++ on Linux or WSL from
Windows) with GC_SIM_DUMP_DIFF=1, parses every DIFF_SUMMARY record, asserts
exact normalized hardware/outcome parity across the scenario corpus, and
documents intentional platform-specific differences explicitly.

Exits nonzero on any unexpected difference, missing scenario, or build error.
"""
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_DIR = os.path.join(ROOT, "source")
TESTS_DIR = os.path.join(ROOT, "tests")

# Intentional, documented platform differences allowed per scenario.
# Every other field MUST match identically between Windows and Linux.
INTENTIONAL_DIFFS = {
    "failed_apply_rollback": {
        # On a failed MEM Apply with fan 2 refusing Auto:
        # - Windows rolls back to core defaults, forces emergency 100% on fan 2,
        #   retires non-fan intent, and keeps emergency-only ownership + fault.
        # - Linux rolls back hardware to the PREVIOUS committed profile (+95 MHz,
        #   90% power, 35% manual fan) and keeps previousDesired active.
        "scalarGpu", "powerMw", "fan0", "fan1", "fan2", "activeMode",
        "faultHb", "actGpu", "actPwr",
    },
    "selective_to_uniform_pos": {
        # Windows leaves an outgoing positive scalar cleared and may differ on
        # fan activeMode only when prior step didn't touch fans.
        "activeMode",
    },
    "emergency_handback_3fan": {
        # Windows emits activeMode from last unrelated Apply response in test.
        "activeMode",
    },
    "handback_emg_unsup": {
        "activeMode",
    },
    "flatten_to_hard_pin": {
        # Linux writes negative tail offsets down to lockMHz alongside HARD pin
        # (with skipVerify=true, see source/linux_curve_targets.h); Windows
        # leaves the tail at stock (0) and relies on the hardware clock pin
        # (see source/gpu_backend_apply_targets.h).
        "lastVf",
    },
    "sparse_fan_only_auto": {
        # Legacy sparse fan-only Auto behaves identically on hardware; both
        # return ok=1, fan0/1/2 Auto, activeMode=0.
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


def parse_diff_lines(text):
    records = {}
    for line in text.splitlines():
        if not line.startswith("DIFF_SUMMARY "):
            continue
        fields = {}
        for tok in line.split()[1:]:
            if "=" in tok:
                k, v = tok.split("=", 1)
                fields[k] = v
        name = fields.pop("name", None)
        fields.pop("os", None)
        if name:
            records[name] = fields
    return records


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
    return parse_diff_lines(r.stdout)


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
    return parse_diff_lines(r.stdout)


def main():
    ver = read_version()
    win = run_windows_diff(ver)
    lnx = run_linux_diff(ver)
    if win is None or lnx is None:
        return 2
    if not win or not lnx:
        print("ERROR: empty DIFF_SUMMARY corpus", file=sys.stderr)
        return 2
    all_names = sorted(set(win) | set(lnx))
    mismatches = 0
    for name in all_names:
        if name not in win or name not in lnx:
            print(f"[MISSING] {name}: win={'yes' if name in win else 'no'} linux={'yes' if name in lnx else 'no'}")
            mismatches += 1
            continue
        allowed = INTENTIONAL_DIFFS.get(name, set())
        keys = sorted(set(win[name]) | set(lnx[name]))
        diffs = []
        for k in keys:
            wv = win[name].get(k)
            lv = lnx[name].get(k)
            if wv != lv:
                if k in allowed:
                    continue
                diffs.append(f"{k}: win={wv} linux={lv}")
        if diffs:
            print(f"[DIVERGED] {name}: " + ", ".join(diffs))
            mismatches += 1
        else:
            note = f" (allowed OS diff: {','.join(sorted(allowed))})" if allowed else ""
            print(f"[MATCH] {name}{note}")
    print(f"Differential compare: {len(all_names) - mismatches}/{len(all_names)} matched, {mismatches} diverged")
    return 1 if mismatches else 0


if __name__ == "__main__":
    sys.exit(main())
