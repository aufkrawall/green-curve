"""Build-state and size-ratchet helpers split out of build.py.

build.py remains the only entry point; this module is one of the one-way
tools dependencies (it never imports build.py).  The helpers moved here are
pure and have no toolchain dependency, so ``python build.py --test`` covers
them on every host.
"""

import hashlib
import os
import subprocess
import sys

# build.py is by far the largest file in the project and was exempt from the
# rule it enforces on everything else.  It is ratcheted here so it can only
# shrink; the target is to get it under the ~800-line guideline by moving the
# test harness and source guards into real files.
# 8994 before the harness moved to tests/regression_main.cpp; lower this as the
# remaining source guards move into a build_checks/ package.
# 5648 before the deterministic icon renderer moved to tools/icon_render.py.
# 5304 before the transition-safe IPC throttling gates replaced the retired
# recycle-event/single-thread gates and pinned the worker-slot close contract.
# 5309 before the debug-log size-cap rotation gates (2026-08-23).
# 5321 after the IPC-admission/probe-publication review gates moved into
# security_gates.check_ipc_transport_and_probe_gates() (one call line remains).
# 5338 after the Zig cache poisoning fix: cache-root constant, the audited
# _run_compiler/_run_zig_link split, and locked/repairing Zig link calls.
# 5313 after the Windows resource generation moved into
# build_state.compile_windows_resources() (GUI + service identities).
# 5312 after the MinGW link merged .buildid into .rdata (comment tightened).
# 5316 after the MSVC-ABI-only CRT import shim and its text gates were removed.
BUILD_SCRIPT_SIZE_RATCHET = 5316

SOURCE_SIZE_RATCHET = {
    "config_profiles.cpp": 903,  # 889 before the VIDEO profile save key  # 883 before the SYS profile save key
    "entry.cpp": 885,  # 865 before F-01-001 gave the GUI-subsystem CLI a console sink (the sink itself lives in cli_console.cpp)  # 863 before the GUI started/stopped the debug log writer thread
    "gpu_backend.cpp": 775,  # 891 before uniform_curve_offset_khz moved to vf_live_offset_policy.h  # 884 before the F-APPLY-CEILING clock-witness poll in the settle loop  # 972 before the power read/write pair moved to gpu_backend_power.cpp
    "gpu_backend_apply.cpp": 1476,  # 1486 before the first-batch flatten tally moved to gpu_backend_apply_tail_floor.h  # 1470 before the apply-clock witness sample points  # 1424 before F-APPLY-CEILING wired the transition clock clamp (the guard itself lives in gpu_backend_apply_ceiling.h)  # 1414 before power writes name a missing control surface instead of failing anonymously  # 1407 before the core/advanced rollback boundary was made explicit
    "gpu_core.h": 829,  # 910 before validate_desired_settings_for_ipc moved to desired_settings_ipc.h  # 896 before F-01-002 gave the IPC boundary the fan curve's own validity rule  # 881 before the NVML utilisation/power-usage load witnesses  # 862 before POWER_LIMIT_DEFAULT_PCT and the IPC unknown-power sentinel  # 842 before the mem effective/display parity helpers
    "gui_service_state.cpp": 827,  # 820 before the VIDEO draft projection
    "main_fan_runtime.cpp": 700,  # 913 before the fan apply step moved to main_fan_apply.h  # 929 before the tray menu moved to gui_tray_menu.cpp
    "main_gpu_front.cpp": 845,
    "main_gpu_state.cpp": 765,  # 932 before live VF offset detection moved to vf_live_offset_policy.h  # 928 before VIDEO live-state ownership
    "main_runtime_nvml.cpp": 732,  # 827 before nvml_read_fans moved to main_runtime_nvml_fans.cpp  # 860 before the VF-info cache moved to main_vf_info_cache.cpp  # 907 before fan_setting_matches_current moved to main_fan_apply.h  # 903 before resolving the NVML load witnesses  # 901 before the XBAR telemetry call moved to its own header
    "linux_main.cpp": 812,  # 799 before F-03-003 made the generated .desktop/unit paths escape per format (the escapers live in linux_asset_escaping_policy.h)
    "main.cpp": 796,  # 801 before the wedge-watchdog heartbeats moved to service_gate_progress.h  # 800 before F-03-001 made the log tokenizers visible to every shard
    "main_service_persist.cpp": 908,
    "main_service_pipe.cpp": 796,  # 828 before the file-write commands moved out
    "main_state_sync.cpp": 923,  # 921 before the v41 flatten-tail depth record  # 919 before the v40 live sensor record  # 915 before the snapshot projection took its envelope's active intent  # 890 before the VIDEO GUI adoption block
     # 859 before truthful XBAR readback validity
        "ui_main_window.cpp": 1279,
    "service_protocol.h": 838,  # 818 before v22 video-clk carriage
}


def read_int_file(path, default=0):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            text = handle.read().strip()
        return int(text) if text else default
    except (OSError, ValueError):
        return default


def write_text_if_changed(path, text):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            if handle.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def iter_build_fingerprint_inputs(script_dir, source_dir):
    for name in ("build.py", "VERSION"):
        path = os.path.join(script_dir, name)
        if os.path.exists(path):
            yield path
    for root, _dirs, files in os.walk(source_dir):
        for name in sorted(files):
            if name.endswith((".cpp", ".h")):
                yield os.path.join(root, name)
    tools_dir = os.path.join(script_dir, "tools")
    for root, _dirs, files in os.walk(tools_dir):
        for name in sorted(files):
            if name.endswith(".py") or (name.endswith(".ps1") and not name.startswith("discover-")):
                yield os.path.join(root, name)


def compute_build_fingerprint(script_dir, source_dir):
    digest = hashlib.sha256()
    for path in sorted(iter_build_fingerprint_inputs(script_dir, source_dir)):
        rel = os.path.relpath(path, script_dir).replace("\\", "/")
        digest.update(rel.encode("utf-8"))
        digest.update(b"\0")
        with open(path, "rb") as handle:
            for chunk in iter(lambda: handle.read(65536), b""):
                digest.update(chunk)
        digest.update(b"\0")
    return digest.hexdigest()


def any_newer(sources, target):
    """Return True if any source file is newer than the target, or if target is missing."""
    if not os.path.exists(target):
        return True
    target_mtime = os.path.getmtime(target)
    for src in sources:
        if os.path.exists(src) and os.path.getmtime(src) > target_mtime:
            return True
    return False


def parse_version_parts(version, build_number):
    """Return (major, minor, patch, build) from a version string and build number."""
    parts = version.split(".")
    major = int(parts[0]) if len(parts) > 0 else 0
    minor = int(parts[1]) if len(parts) > 1 else 0
    patch = int(parts[2]) if len(parts) > 2 else 0
    return major, minor, patch, build_number


# Windows .rc VERSIONINFO and manifest templates.  They moved here with the
# version builders; build.py still owns the generated file paths.
#
# The GUI and the service get SEPARATE resource scripts so each binary's
# VERSIONINFO names the file it actually ships as.  Sharing one script made
# greencurve-service.exe claim OriginalFilename "greencurve.exe", which is the
# "renamed executable" signal antivirus heuristics look for.
# tools/pe_verify.verify_version_identity() gates it on every build.
VERSION_COMPANY_NAME = "aufkrawall"
# One neutral sentence shared by every shipped PE's VERSIONINFO Comments field.
# Antivirus/reputation tooling scores an incomplete version resource as mildly
# suspicious, so all four binaries (GUI, service, setup stub, uninstaller) carry
# the same value.  installer_build.py reuses this constant so the two generators
# can never drift apart.
VERSION_COMMENTS = "Open-source GPU fan and overclock control"
WINDOWS_BINARY_IDENTITIES = {
    # service flag -> (FileDescription, InternalName, OriginalFilename)
    False: ("NVIDIA GPU VF Curve Editor", "GreenCurve", "greencurve.exe"),
    True: ("Green Curve background service", "GreenCurveService", "greencurve-service.exe"),
}
# Only the GUI owns a notification-area icon (entry.cpp loads 111-115).  The
# service has no window, so its image carries just the file icon: five unused
# PNG-compressed icon groups would otherwise be a large high-entropy resource
# blob in a SYSTEM service.  pe_verify.verify_service_resources() gates it.
TRAY_ICON_RC_LINES = """111 ICON "greencurve_tray_default.ico"
112 ICON "greencurve_tray_oc.ico"
113 ICON "greencurve_tray_fan.ico"
114 ICON "greencurve_tray_oc_fan.ico"
115 ICON "greencurve_tray_pending.ico"
"""
ICON_RC_CONTENT = """// Generated by build.py. Do not edit by hand.
101 ICON "greencurve.ico"
GC_TRAY_ICONS

1 VERSIONINFO
FILEVERSION     VER_MAJOR,VER_MINOR,VER_PATCH,VER_BUILD
PRODUCTVERSION  VER_MAJOR,VER_MINOR,VER_PATCH,VER_BUILD
FILEFLAGSMASK   0x3fL
#ifdef _DEBUG
FILEFLAGS       0x1L
#else
FILEFLAGS       0x0L
#endif
FILEOS          0x40004L
FILETYPE        0x1L
FILESUBTYPE     0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904B0"
        BEGIN
            VALUE "Comments", "GC_COMMENTS"
            VALUE "CompanyName", "GC_COMPANY_NAME"
            VALUE "FileDescription", "GC_FILE_DESCRIPTION"
            VALUE "FileVersion", "VER_STR"
            VALUE "InternalName", "GC_INTERNAL_NAME"
            VALUE "LegalCopyright", "Copyright (c) 2026 aufkrawall. MIT License."
            VALUE "OriginalFilename", "GC_ORIGINAL_FILENAME"
            VALUE "ProductName", "Green Curve"
            VALUE "ProductVersion", "VER_STR"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x409, 1200
    END
END

1 24 "GC_MANIFEST_NAME"
"""

APP_MANIFEST_CONTENT = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity
    type="win32"
     name="ASSEMBLY_NAME"
     version="VER_STR"
     processorArchitecture="*"/>
  <description>ASSEMBLY_DESCRIPTION</description>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v2">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <asmv3:application xmlns:asmv3="urn:schemas-microsoft-com:asm.v3">
    <asmv3:windowsSettings
      xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">
      <dpiAware>true</dpiAware>
    </asmv3:windowsSettings>
    <asmv3:windowsSettings
      xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">
      <dpiAwareness>PerMonitorV2,PerMonitor</dpiAwareness>
    </asmv3:windowsSettings>
  </asmv3:application>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
      <supportedOS Id="{1f676c76-80e1-4239-95bb-83d0f6d0da78}"/>
      <supportedOS Id="{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}"/>
      <supportedOS Id="{35138b9a-5d96-4fbd-8e2d-a2440225f93a}"/>
    </application>
  </compatibility>
</assembly>
"""


def build_rc_content(version, build_number, service=False, manifest_name=None):
    """Build RC content with version numbers and binary identity substituted."""
    major, minor, patch, build = parse_version_parts(version, build_number)
    ver_str = f"{major}.{minor}.{patch}.{build}"
    description, internal_name, original_name = WINDOWS_BINARY_IDENTITIES[bool(service)]
    if manifest_name is None:
        manifest_name = "greencurve-service.manifest" if service else "greencurve.exe.manifest"
    content = ICON_RC_CONTENT
    content = content.replace("GC_TRAY_ICONS\n", "" if service else TRAY_ICON_RC_LINES)
    content = content.replace("GC_COMMENTS", VERSION_COMMENTS)
    content = content.replace("GC_COMPANY_NAME", VERSION_COMPANY_NAME)
    content = content.replace("GC_FILE_DESCRIPTION", description)
    content = content.replace("GC_MANIFEST_NAME", manifest_name)
    content = content.replace("GC_INTERNAL_NAME", internal_name)
    content = content.replace("GC_ORIGINAL_FILENAME", original_name)
    content = content.replace("VER_MAJOR", str(major))
    content = content.replace("VER_MINOR", str(minor))
    content = content.replace("VER_PATCH", str(patch))
    content = content.replace("VER_BUILD", str(build))
    content = content.replace("VER_STR", ver_str)
    return content


def _write_if_changed(path, content):
    current = None
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            current = handle.read()
    if current != content:
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(content)


def compile_windows_resources(rc_tool, version, build_number, manifest_path,
                              icon_sources, variants, cwd):
    """Generate the manifests and one .rc per binary, then compile stale ones."""
    service_manifest_path = os.path.join(
        os.path.dirname(manifest_path), "greencurve-service.manifest")
    _write_if_changed(manifest_path, build_manifest_content(version, build_number, False))
    _write_if_changed(service_manifest_path, build_manifest_content(version, build_number, True))
    for rc_path, res_path, service in variants:
        selected_manifest = service_manifest_path if service else manifest_path
        _write_if_changed(rc_path, build_rc_content(
            version, build_number, service, os.path.basename(selected_manifest)))
        if not any_newer([rc_path, selected_manifest, *icon_sources], res_path):
            continue
        if os.path.exists(res_path):
            os.remove(res_path)
        print(f"Compiling resources: {os.path.basename(rc_path)}")
        result = subprocess.run([rc_tool, "/x", f"/fo{res_path}", rc_path], cwd=cwd)
        if result.returncode != 0 or not os.path.exists(res_path):
            print("Resource compilation FAILED")
            sys.exit(1)


def build_manifest_content(version, build_number, service=False):
    """Build manifest content with version and binary identity substituted."""
    major, minor, patch, build = parse_version_parts(version, build_number)
    ver_str = f"{major}.{minor}.{patch}.{build}"
    assembly_name = "GreenCurveService" if service else "GreenCurve"
    description = "Green Curve background service" if service else "Green Curve"
    return (APP_MANIFEST_CONTENT.replace("VER_STR", ver_str)
            .replace("ASSEMBLY_NAME", assembly_name)
            .replace("ASSEMBLY_DESCRIPTION", description))


def concatenated_gate_surface(work_dir, source_dir, out_name, source_names):
    """Join shards that were split ONLY for the size ratchet into one file the
    source guards can be pointed at.

    A mechanical split moves symbols between files without changing what the
    program does, so every guard naming one of those symbols would otherwise
    have to be hunted down and re-pointed -- and a guard that is silently
    looking at the wrong file still passes for the wrong reason.  Joining the
    shards back into one surface keeps the guards addressed to the logical
    unit they were written about.

    Lives here rather than in build.py because build.py is at its own ratchet,
    which exists to push exactly this kind of helper out of it.
    """
    os.makedirs(work_dir, exist_ok=True)
    path = os.path.join(work_dir, out_name)
    with open(path, "w", encoding="utf-8", errors="ignore") as out:
        for name in source_names:
            with open(os.path.join(source_dir, name), "r",
                      encoding="utf-8", errors="ignore") as shard:
                out.write(shard.read())
                out.write("\n")
    return path


def enforce_build_script_size_ratchet(script_dir):
    path = os.path.join(script_dir, "build.py")
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            lines = sum(1 for _ in handle)
    except OSError:
        return
    if lines > BUILD_SCRIPT_SIZE_RATCHET:
        print("Regression source check FAILED: build.py size ratchet")
        print(f"  build.py: {lines} lines exceeds ratchet "
              f"{BUILD_SCRIPT_SIZE_RATCHET}")
        print("  Move test harness / source guards out rather than raising it.")
        sys.exit(1)


def enforce_source_size_ratchet(script_dir, source_dir, soft_limit=800):
    """Reject new oversized modules and growth in grandfathered modules."""
    enforce_build_script_size_ratchet(script_dir)
    exempt = {"app_shared.h"}
    oversized = []
    violations = []
    for name in sorted(os.listdir(source_dir)):
        if not (name.endswith(".cpp") or name.endswith(".h")):
            continue
        if name in exempt:
            continue
        path = os.path.join(source_dir, name)
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as handle:
                lines = sum(1 for _ in handle)
        except OSError:
            continue
        if lines > soft_limit:
            oversized.append((lines, name))
            ceiling = SOURCE_SIZE_RATCHET.get(name)
            if ceiling is None:
                violations.append(f"new oversized source/{name}: {lines} lines")
            elif lines > ceiling:
                violations.append(f"source/{name}: {lines} lines exceeds ratchet {ceiling}")
    if oversized:
        oversized.sort(reverse=True)
        print(f"NOTE: {len(oversized)} source file(s) exceed the ~{soft_limit}-line guideline (F-MAINT-1):")
        for lines, name in oversized:
            print(f"  {lines:5d}  source/{name}")
    if violations:
        print("Regression source check FAILED: source-size ratchet")
        for violation in violations:
            print(f"  {violation}")
        sys.exit(1)


def run_resource_identity_self_tests():
    """Each Windows binary's resource script names that binary and its publisher."""
    failures = []
    for service, expected, expected_manifest in (
            (False, "greencurve.exe", "greencurve.exe.manifest"),
            (True, "greencurve-service.exe", "greencurve-service.manifest")):
        rc = build_rc_content("1.2.3", 45, service)
        if f'VALUE "OriginalFilename", "{expected}"' not in rc:
            failures.append(f"service={service}: OriginalFilename is not {expected}")
        if f'VALUE "CompanyName", "{VERSION_COMPANY_NAME}"' not in rc:
            failures.append(f"service={service}: CompanyName is missing")
        if f'VALUE "Comments", "{VERSION_COMMENTS}"' not in rc:
            failures.append(f"service={service}: Comments is missing or not the shared sentence")
        if f'1 24 "{expected_manifest}"' not in rc:
            failures.append(f"service={service}: manifest resource is not {expected_manifest}")
        if "GC_" in rc or "VER_" in rc:
            failures.append(f"service={service}: an unsubstituted placeholder survived")
        if '"1.2.3.45"' not in rc:
            failures.append(f"service={service}: the version string was not substituted")
    if build_rc_content("1.2.3", 45, False) == build_rc_content("1.2.3", 45, True):
        failures.append("the GUI and the service share one VERSIONINFO")
    gui_manifest = build_manifest_content("1.2.3", 45, False)
    service_manifest = build_manifest_content("1.2.3", 45, True)
    for manifest, assembly_name, description in (
            (gui_manifest, "GreenCurve", "Green Curve"),
            (service_manifest, "GreenCurveService", "Green Curve background service")):
        if 'processorArchitecture="amd64"' in manifest or \
                'processorArchitecture="*"' not in manifest:
            failures.append(f"{assembly_name}: manifest is not architecture-neutral")
        if f'name="{assembly_name}"' not in manifest or \
                f"<description>{description}</description>" not in manifest:
            failures.append(f"{assembly_name}: manifest identity is incomplete")
    if gui_manifest == service_manifest:
        failures.append("the GUI and service manifests share one identity")
    if failures:
        raise RuntimeError("resource identity self-tests failed:\n  " + "\n  ".join(failures))
    print("resource identity self-tests passed")
