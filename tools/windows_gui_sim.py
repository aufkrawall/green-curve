# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Build and run the Windows GUI session simulation.

Two programs next to each other: windows_gui_client_process.exe is the
production GUI, windows_gui_session_sim_fixture.exe hosts the production service
on a simulated GPU, starts the GUI and talks to it over a real named pipe.  The
service sources differ between the two builds, so nothing is shared.
"""

import os
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor

SUPPORT_SOURCES = (
    "app_shared.cpp", "config_utils.cpp", "config_text_utils.cpp",
    "fan_curve.cpp", "ssp_glue.cpp", "process_hardening.cpp",
    "service_acl.cpp", "service_path_chain.cpp", "service_acl_handle.cpp",
    "service_install_location.cpp", "service_acl_claim.cpp",
    "platform_win32.cpp", "vf_backends.cpp",
)
LIBRARIES = (
    "-luser32", "-lgdi32", "-ladvapi32", "-lshell32", "-lole32", "-lwtsapi32",
    "-luserenv", "-luuid", "-ldbghelp", "-lversion", "-lcomctl32",
    "-lsetupapi", "-lcfgmgr32", "-lbcrypt", "-lwinhttp", "-luxtheme",
    "-ldwmapi", "-lcomdlg32", "-loleaut32",
)
FIXTURE = "windows_gui_session_sim_fixture"
CLIENT = "windows_gui_client_process"
# GUI windows share one window manager, so more at once only slows them down.
PARALLEL_PARTS = 2
# Every part runs on a small screen, where the window has to be scrolled.  The
# parts that use the whole editor also run on one that shows all of it.
SMALL_SCREEN = "1024x728"
LARGE_SCREEN = "2560x1400"
# Lower than where the fan curve dialog opens by itself: it has to move up.
LOW_SCREEN = "1024x660"
LOW_SCREEN_PARTS = (2,)
LARGE_SCREEN_PARTS = (0, 1, 2, 3, 5)
PART_TIMEOUT_SECONDS = 900
BUILD_TIMEOUT_SECONDS = 300


def part_count(tests_dir):
    """The number of parts the fixture declares."""
    path = os.path.join(tests_dir, "windows_gui_session_scenarios.h")
    with open(path, encoding="utf-8") as handle:
        match = re.search(r"kPartCount\s*=\s*(\d+)", handle.read())
    if not match:
        raise RuntimeError("windows_gui_session_scenarios.h: kPartCount is missing")
    return int(match.group(1))


def build(clang, source_dir, tests_dir, out_dir, version="0", build_number=1,
          extra_flags=(), cwd=None):
    """Compile both programs into out_dir; return the fixture path or raise."""
    os.makedirs(out_dir, exist_ok=True)
    common = [
        clang, "-std=c++17", "-O1", "-DNDEBUG", f'-DAPP_VERSION="{version}"',
        f"-DAPP_BUILD_NUMBER={build_number}", "-fno-exceptions", "-fno-rtti",
        "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter",
        "-Werror", f"-I{source_dir}", f"-I{tests_dir}", *extra_flags,
    ]
    programs = {
        FIXTURE: ["-DGREEN_CURVE_SERVICE_BINARY=1"],
        CLIENT: [],
    }
    jobs = []
    objects = {name: [] for name in programs}
    for name, defines in programs.items():
        sources = [os.path.join(tests_dir, name + ".cpp")]
        sources += [os.path.join(source_dir, item) for item in SUPPORT_SOURCES]
        for source in sources:
            stem = os.path.splitext(os.path.basename(source))[0]
            obj = os.path.join(out_dir, f"{name}-{stem}.o")
            objects[name].append(obj)
            jobs.append([*common, *defines, "-c", source, "-o", obj])
    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 2)) as pool:
        results = list(pool.map(
            lambda cmd: subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                                       errors="replace", timeout=BUILD_TIMEOUT_SECONDS), jobs))
    for result in results:
        if result.returncode != 0:
            raise RuntimeError((result.stdout + result.stderr)[-4000:])
    for name in programs:
        exe = os.path.join(out_dir, name + ".exe")
        linked = subprocess.run([clang, *extra_flags, "-o", exe, *objects[name], *LIBRARIES],
                                cwd=cwd, capture_output=True, text=True, errors="replace",
                                timeout=BUILD_TIMEOUT_SECONDS)
        if linked.returncode != 0:
            raise RuntimeError((linked.stdout + linked.stderr)[-4000:])
    return os.path.join(out_dir, FIXTURE + ".exe")


def part_runs(count):
    """What --test runs: [(part, screen)]."""
    return [(part, SMALL_SCREEN) for part in range(count)] + [
        (part, LARGE_SCREEN) for part in LARGE_SCREEN_PARTS] + [
        (part, LOW_SCREEN) for part in LOW_SCREEN_PARTS]


def run_parts(fixture, env, parts, cwd=None, timeout=PART_TIMEOUT_SECONDS):
    """Run parts, given as numbers or (number, screen); return
    [(part, returncode, output)] in order."""
    def one(entry):
        part, screen = entry if isinstance(entry, tuple) else (entry, SMALL_SCREEN)
        env_part = dict(os.environ if env is None else env, GC_GUI_SCREEN=screen)
        try:
            done = subprocess.run([fixture, str(part)], cwd=cwd, env=env_part, timeout=timeout,
                                  capture_output=True, text=True, errors="replace")
            return entry, done.returncode, done.stdout + done.stderr
        except subprocess.TimeoutExpired as exc:
            text = "".join(out.decode("utf-8", "replace") if isinstance(out, bytes) else out
                           for out in (exc.stdout, exc.stderr) if out)
            return entry, -1, text + f"\npart {part}: no result after {timeout} s"
    with ThreadPoolExecutor(max_workers=PARALLEL_PARTS) as pool:
        return list(pool.map(one, parts))


def run_fixture(ctx, tmp_dir, env, extra_flags):
    """--test entry point: every part, all failures shown."""
    tests_dir = os.path.join(ctx.SCRIPT_DIR, "tests")
    out_dir = os.path.join(tmp_dir, "gui_sim")
    print("Compiling the production GUI and service for the GUI session simulation")
    try:
        fixture = build(ctx.LLVM_MINGW_CLANG, ctx.SOURCE_DIR, tests_dir, out_dir,
                        ctx.APP_VERSION, ctx.APP_BUILD_NUMBER, tuple(extra_flags or ()),
                        cwd=ctx.SCRIPT_DIR)
    except RuntimeError as exc:
        print(f"GUI session simulation compilation FAILED\n{exc}")
        return 1
    count = part_count(tests_dir)
    runs = part_runs(count)
    print(f"Running the GUI session simulation ({count} parts, {len(runs)} runs)")
    failed = 0
    for (part, screen), code, output in run_parts(fixture, env, runs, cwd=ctx.SCRIPT_DIR):
        if code != 0:
            failed += 1
            print(f"GUI session simulation part {part} on {screen} FAILED ({code})\n{output[-4000:]}")
    if not failed:
        print(f"GUI session simulation: all {count} parts passed (production window, queue, pipe"
              " and service; simulated GPU)")
    return 1 if failed else 0
