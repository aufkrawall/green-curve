# SPDX-License-Identifier: MIT
# Copyright (c) 2026 aufkrawall
"""Build one headless simulation program and run it, the same way everywhere.

    python tools/sim_build.py [--sanitize=address,undefined] [--coverage] FIXTURE [-- ARGS...]

FIXTURE is the stem of a file in tests/, such as integrated_sim_fuzz.  It is
built with the pinned llvm-mingw on Windows and with the host clang++ on Linux.
Every group of ARGS separated by "--" is one run; the runs go on side by side.
Without ARGS the program runs once.  The exit status is that of the first run
that failed.

--coverage prints, after the runs, which functions of the write path no run
entered and how much of each file was covered.
"""
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

WINDOWS_SOURCES = (
    "app_shared.cpp", "config_utils.cpp", "config_text_utils.cpp", "fan_curve.cpp",
    "ssp_glue.cpp", "process_hardening.cpp", "service_acl.cpp", "service_path_chain.cpp",
    "service_acl_handle.cpp", "service_install_location.cpp", "service_acl_claim.cpp",
    "platform_win32.cpp", "vf_backends.cpp",
)
WINDOWS_LIBS = (
    "-luser32", "-lgdi32", "-ladvapi32", "-lshell32", "-lole32", "-lwtsapi32", "-luserenv",
    "-luuid", "-ldbghelp", "-lversion", "-lcomctl32", "-lsetupapi", "-lcfgmgr32", "-lbcrypt",
    "-lwinhttp",
)
LINUX_SOURCES = ("fan_curve.cpp", "config_text_utils.cpp", "app_shared.cpp", "vf_backends.cpp",
                 "platform_posix.cpp")
# The Windows service simulation in parts; the first two take most of the time.
WINDOWS_SUITE_PARTS = ("--suites=8-8", "--suites=12-12", "--suites=1-7", "--suites=9-11", "--suites=13-13", "--suites=14-14", "--suites=15-15",
                       "--suites=16-16", "--suites=17-17", "--suites=18-18")

# The same for the Linux daemon simulation.
LINUX_SUITE_PARTS = tuple(f"--suites={number}-{number}" for number in range(1, 11))


def version(root=ROOT):
    with open(os.path.join(root, "VERSION"), encoding="utf-8") as handle:
        return handle.read().strip()


def compile_command(fixture, out, root=ROOT, clang=None, extra=()):
    """The command that builds tests/FIXTURE.cpp from the tree at ROOT."""
    windows = sys.platform == "win32"
    if clang is None:
        clang = os.path.join(ROOT, "llvm-mingw", "bin", "clang++.exe") if windows else "clang++"
    source, tests = os.path.join(root, "source"), os.path.join(root, "tests")
    command = [clang, "-std=c++17", "-O1", "-DNDEBUG", f'-DAPP_VERSION="{version(root)}"',
               "-DAPP_BUILD_NUMBER=1", "-fno-exceptions", "-fno-rtti", f"-I{source}", f"-I{tests}",
               *extra, "-o", out, os.path.join(tests, fixture + ".cpp")]
    names = WINDOWS_SOURCES if windows else LINUX_SOURCES
    command += [os.path.join(source, name) for name in names]
    if windows:
        return command + ["-DGREEN_CURVE_SERVICE_BINARY=1", *WINDOWS_LIBS]
    return command + ["-pthread", "-ldl"]


def run_environment():
    env = os.environ.copy()
    if sys.platform == "win32":
        env["PATH"] = os.path.join(ROOT, "llvm-mingw", "bin") + os.pathsep + env.get("PATH", "")
    return env


def run_side_by_side(program, runs, cwd, env):
    """Run PROGRAM once per argument list; print each output whole.  First failure wins."""
    if len(runs) == 1:
        return subprocess.run([program, *runs[0]], cwd=cwd, env=env).returncode
    with ThreadPoolExecutor(max_workers=max(2, os.cpu_count() or 2)) as pool:
        done = list(pool.map(lambda args: subprocess.run(
            [program, *args], cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT), runs))
    for result in done:
        sys.stdout.write(result.stdout.decode("utf-8", "replace"))
    sys.stdout.flush()
    return next((result.returncode for result in done if result.returncode), 0)


# Files that decide what is written to a GPU.  The report names what is never run in them.
WRITE_PATH = ("gpu_backend", "linux_backend", "linux_apply", "linux_daemon", "linux_fan", "main_fan",
              "main_service_", "service_", "fan_", "apply_", "vf_")


def llvm_tool(name):
    if sys.platform == "win32":
        return os.path.join(ROOT, "llvm-mingw", "bin", name + ".exe")
    # Debian installs only versioned names next to the matching clang.
    return shutil.which(name) or os.path.join(os.path.dirname(os.path.realpath(shutil.which("clang++"))), name)


def uncovered_functions(export):
    """{file: [functions no run entered]} of a parsed llvm-cov export."""
    seen = {}
    for function in export["data"][0]["functions"]:
        path = function["filenames"][0].replace("\\", "/")
        if "/source/" not in path:
            continue
        # Static functions carry their file name in front; template instances share a name.
        key = (os.path.basename(path), function["name"].split(":")[-1].split(";")[-1])
        seen[key] = max(seen.get(key, 0), function["count"])
    result = {}
    for (name, function), count in sorted(seen.items()):
        if count == 0 and name.startswith(WRITE_PATH):
            result.setdefault(name, []).append(function)
    return result


def coverage_report(program, profile_dir):
    profiles = [os.path.join(profile_dir, name) for name in os.listdir(profile_dir) if name.endswith(".profraw")]
    merged = os.path.join(profile_dir, "merged.profdata")
    subprocess.run([llvm_tool("llvm-profdata"), "merge", "-sparse", "-o", merged, *profiles], check=True)
    done = subprocess.run([llvm_tool("llvm-cov"), "export", "-instr-profile=" + merged, program],
                          check=True, stdout=subprocess.PIPE)
    export = json.loads(done.stdout)
    for entry in sorted(export["data"][0]["files"], key=lambda item: item["filename"]):
        path = entry["filename"].replace("\\", "/")
        name = os.path.basename(path)
        if "/source/" in path and name.startswith(WRITE_PATH):
            lines = entry["summary"]["lines"]
            print(f"coverage {lines['percent']:5.1f}% of {lines['count']:5d} lines  {name}")
    for name, functions in uncovered_functions(export).items():
        print(f"never run in {name}: {', '.join(functions)}")


def main(argv):
    extra = []
    coverage = False
    while argv and argv[0].startswith("--"):
        option = argv.pop(0)
        if option.startswith("--sanitize="):
            extra += ["-g", "-fno-omit-frame-pointer", "-fsanitize=" + option.split("=", 1)[1]]
        elif option == "--coverage":
            extra += ["-fprofile-instr-generate", "-fcoverage-mapping"]
            coverage = True
        else:
            print(f"sim_build: unknown option {option}", file=sys.stderr)
            return 2
    if not argv:
        print(__doc__, file=sys.stderr)
        return 2
    fixture, rest = argv[0], argv[1:]
    runs, current = [], None
    for item in rest:
        if item == "--":
            current = []
            runs.append(current)
        elif current is None:
            print("sim_build: put -- before the program's arguments", file=sys.stderr)
            return 2
        else:
            current.append(item)
    os.makedirs(os.path.join(ROOT, "build-tmp"), exist_ok=True)
    out = os.path.join(ROOT, "build-tmp", "sim_" + fixture + (".exe" if sys.platform == "win32" else ""))
    env = run_environment()
    built = subprocess.run(compile_command(fixture, out, extra=extra), cwd=ROOT, env=env)
    if built.returncode:
        print(f"sim_build: {fixture} did not compile", file=sys.stderr)
        return built.returncode
    sys.stdout.flush()
    profile_dir = os.path.join(ROOT, "build-tmp", "coverage_" + fixture)
    if coverage:
        shutil.rmtree(profile_dir, ignore_errors=True)
        os.makedirs(profile_dir)
        env["LLVM_PROFILE_FILE"] = os.path.join(profile_dir, "%p.profraw")
    failed = run_side_by_side(out, runs or [[]], ROOT, env)
    if coverage:
        coverage_report(out, profile_dir)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
