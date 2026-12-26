# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Setup script contract; native Linux also executes the shipped script."""
from pathlib import Path
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile


# Every system path the script writes, moved under the sandbox. A constant that
# is renamed or added without an entry here fails the run instead of letting the
# test touch the real path.
SANDBOXED = {
    "UNIT_PATH": "etc/greencurve.service",
    "RESUME_UNIT_PATH": "etc/greencurve-resume.service",
    "BOOT_END_UNIT_PATH": "etc/greencurve-boot-end.service",
    "INSTALL_DIR": "libexec/greencurve",
    "BIN_DIR": "bin",
    "STATE_DIR": "state",
    "SOCKET_PATH": "run/greencurve.sock",
    "SETUP_LOCK_PATH": "run/setup.lock",
}
# Commands that would act on the host; each records its name and whether the
# setup lock was held by somebody else than itself while it ran.
RECORDED = ("systemctl", "groupadd", "groupdel", "usermod", "runuser")


def _write_executable(path, text):
    path.write_text(text, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


def sandbox_script(source, base):
    """The shipped script with only its path constants redirected."""
    for name, relative in SANDBOXED.items():
        source, count = re.subn(rf'^{name}="[^"]*"$', f'{name}="{base / relative}"',
                                source, flags=re.M)
        if count != 1:
            raise RuntimeError(f"Linux setup script no longer defines {name} exactly once")
    outside = re.findall(r'^[A-Z_]+="(/(?!.*\$)[^"]*)"$', source, re.M)
    outside = [path for path in outside if not path.startswith(str(base))]
    if outside:
        raise RuntimeError(f"Linux setup script has an unsandboxed path: {outside}")
    return source


class SetupSandbox:
    """One installed copy, the redirected script and recording stand-ins."""

    def __init__(self, source, base, bash, binary_status):
        self.base, self.bash = base, bash
        self.log = base / "calls"
        self.lock = base / SANDBOXED["SETUP_LOCK_PATH"]
        tools = base / "tools"
        for directory in ("etc", "libexec/greencurve", "bin", "state", "run", "tools"):
            (base / directory).mkdir(parents=True)
        self.units = [base / SANDBOXED[name] for name in
                      ("UNIT_PATH", "RESUME_UNIT_PATH", "BOOT_END_UNIT_PATH")]
        self.staged = base / "libexec/greencurve/greencurve"
        self.link = base / "bin/greencurve"
        self.state = base / "state/active-state.bin"
        for path in [*self.units, self.staged, self.state]:
            path.write_text("installed", encoding="utf-8")
        self.link.symlink_to(self.staged)
        record = (f'#!{bash}\nif flock -n "{self.lock}" true; then held=free; else held=held; fi\n'
                  f'printf "%s %s %s\\n" "$(basename "$0")" "$held" "$*" >> "{self.log}"\n')
        for name in RECORDED:
            _write_executable(tools / name, record)
        _write_executable(tools / "id", f'#!{bash}\n[ "$*" = "-u" ] && {{ echo 0; exit 0; }}\nexit 1\n')
        _write_executable(tools / "getent", f'#!{bash}\n[ "$1" = group ]\n')
        for name in ("logname", "loginctl"):
            _write_executable(tools / name, f"#!{bash}\nexit 1\n")
        # The binary proves the descriptor it was handed carries the lock.
        self.binary = base / "greencurve-binary"
        _write_executable(self.binary, record +
                          'flock -n "$GREENCURVE_SETUP_LOCK_FD" && echo "descriptor holds" >> ' +
                          f'"{self.log}"\nexit {binary_status}\n')
        self.script = base / "greencurve-setup.sh"
        _write_executable(self.script, sandbox_script(source, base))

    def run(self, *arguments):
        environment = {"PATH": f"{self.base / 'tools'}:{os.environ.get('PATH', '/usr/bin:/bin')}",
                       "GREENCURVE_BINARY": str(self.binary), "LC_ALL": "C"}
        return subprocess.run([self.bash, "--noprofile", "--norc", str(self.script), *arguments],
                              env=environment, capture_output=True, text=True, timeout=30)

    def calls(self):
        return self.log.read_text(encoding="utf-8").splitlines() if self.log.exists() else []

    def installed(self):
        return all(path.exists() for path in [*self.units, self.staged, self.link, self.state])

    def removed(self):
        return not any(path.exists() or path.is_symlink()
                       for path in [*self.units, self.staged.parent, self.link])


def run_setup_transaction_tests(source, directory, bash):
    """The lock covers the script's own steps, and a refusal cleans up nothing."""
    import fcntl  # POSIX only, like everything below

    def check(condition, what, sandbox, result):
        if condition:
            return
        raise RuntimeError(f"Linux setup transaction: {what}\n  calls={sandbox.calls()}\n"
                           f"  exit={result.returncode} stderr={result.stderr.strip()}")

    def sandbox(name, binary_status=0):
        return SetupSandbox(source, directory / name, bash, binary_status)

    for command in (("uninstall", "--purge"), ("install",)):
        box = sandbox("busy-" + command[0])
        with open(box.lock, "w", encoding="utf-8") as other:
            fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = box.run(*command)
        check(result.returncode != 0 and "in progress" in result.stderr,
              f"{command[0]} must refuse while another setup runs", box, result)
        check(box.installed() and not box.calls(),
              f"a refused {command[0]} must change nothing and start nothing", box, result)
        result = box.run(*command)
        check(result.returncode == 0, f"{command[0]} must succeed once the lock is free", box, result)

    box = sandbox("removed")
    result = box.run("uninstall", "--purge")
    calls = box.calls()
    check(result.returncode == 0 and box.removed() and not box.state.exists(),
          "a successful purge removes every installed path", box, result)
    check("descriptor holds" in calls and
          any(call.startswith("greencurve-binary ") for call in calls) and
          any(call.startswith("groupdel ") for call in calls) and
          all(call.split()[1] in ("held", "holds") for call in calls),
          "the lock is held from the binary to the last cleanup command", box, result)

    box = sandbox("kept")
    result = box.run("uninstall")
    check(result.returncode == 0 and box.removed() and box.state.exists(),
          "an ordinary uninstall keeps the saved settings", box, result)

    # The binary may find the lock unusable even though the script holds one.
    box = sandbox("binary-refused", binary_status=75)
    result = box.run("uninstall", "--purge")
    check(result.returncode != 0 and box.installed(),
          "a lock refusal by the binary must not start the cleanup", box, result)

    # Any other failure of the binary leaves the script's own cleanup to do it.
    box = sandbox("binary-failed", binary_status=1)
    result = box.run("uninstall")
    check(result.returncode == 0 and box.removed(),
          "the fallback removes the daemon, resume and boot-end units", box, result)
    print("Linux setup transaction fixtures passed")


def run_self_tests(root):
    source = (Path(root) / "tools" / "greencurve-setup.sh").read_text(encoding="utf-8")
    match = re.search(r"^remove_user_desktop_entry\(\) \{\n.*?^\}\n", source, re.M | re.S)
    if not match or 'remove_user_desktop_entry "$user" "$home"' not in source:
        raise RuntimeError("Linux desktop cleanup helper is not wired")
    helper = match.group()
    if 'runuser -u "$user" -- rm -f --' not in helper or re.search(r"^\s*rm\b", helper, re.M):
        raise RuntimeError("Linux desktop cleanup must use the account's privileges")
    # A command run as another account inherits every open descriptor, and could
    # release the setup lock through this one.
    for line in re.findall(r"^.*\brunuser -u .*$", source, re.M):
        if "sh -c" not in line and "9>&-" not in line:
            raise RuntimeError(f"Linux setup hands its lock to another account: {line.strip()}")
    if "' sh \"$apps\" 9>&- <<EOF" not in source:
        raise RuntimeError("Linux setup hands its lock to the desktop-entry writer")
    if not sys.platform.startswith("linux"):
        print("Linux desktop cleanup: source checks passed; shell execution requires Linux")
        return
    bash = shutil.which("bash")
    if not bash:
        raise RuntimeError("Bash is required to verify the shipped Linux setup helper")
    with tempfile.TemporaryDirectory(prefix="gc-desktop-cleanup-") as temporary:
        directory = Path(temporary)
        home = directory / "home with spaces"
        for scenario in ("success", "failure", "unavailable"):
            captured = directory / "arguments"
            root_rm = directory / "root-rm"
            captured.unlink(missing_ok=True)
            root_rm.unlink(missing_ok=True)
            environment = dict(os.environ, PATH="", CAPTURE=str(captured), ROOT_RM=str(root_rm))
            environment.pop("BASH_ENV", None)
            mock = '' if scenario == "unavailable" else (
                'runuser() { printf "%s\\0" "$@" > "$CAPTURE"; return ' +
                ('1' if scenario == "failure" else '0') + '; }\n')
            harness = ('warn() { printf "%s\\n" "$*"; }\n'
                       'info() { printf "%s\\n" "$*"; }\n'
                       'rm() { printf root > "$ROOT_RM"; return 1; }\n' + mock +
                       helper + '\nremove_user_desktop_entry "$1" "$2"\n')
            result = subprocess.run([bash, "--noprofile", "--norc", "-c", harness,
                                     "fixture", "fixture-user", str(home)],
                                    env=environment, capture_output=True, text=True, timeout=10)
            if result.returncode or root_rm.exists():
                raise RuntimeError(f"Linux cleanup used a root fallback: {scenario}")
            if scenario != "unavailable":
                expected = ["-u", "fixture-user", "--", "rm", "-f", "--",
                            str(home / ".local/share/applications/greencurve.desktop")]
                if captured.read_bytes().split(b"\0")[:-1] != [x.encode() for x in expected]:
                    raise RuntimeError("Linux cleanup arguments were not preserved")
            elif captured.exists() or "unavailable" not in result.stdout:
                raise RuntimeError("Linux cleanup did not report an unavailable user switch")
    print("Linux desktop cleanup shell fixtures passed")
    if not shutil.which("flock"):
        raise RuntimeError("flock (util-linux) is required to verify the shipped Linux setup script")
    with tempfile.TemporaryDirectory(prefix="gc-setup-") as temporary:
        run_setup_transaction_tests(source, Path(temporary), bash)
