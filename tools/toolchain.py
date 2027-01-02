"""Pinned build toolchain: local resolution, offline enforcement, verification.

build.py has always pinned every compiler archive by SHA-256.  This module is
what turns those pins into an enforceable policy:

  * archives are resolved from the vendored ``compilers/`` tree before any
    network fetch, and the attested release build runs with the network path
    refused outright (``GREENCURVE_TOOLCHAIN_LOCAL_ONLY``), so a release can
    only ever be compiled by tools this repository already vouches for;
  * an extracted toolchain is re-checked against every digest recorded in
    ``compilers/<tool>-<version>/manifest.json``, not just the one driver
    binary.  That matters on the CI cache path: a restored cache is attacker-
    writable in a way a pinned archive is not, and llvm-mingw's Linux
    ``x86_64-w64-mingw32-clang++`` is a symlink to a 3 KB wrapper script that
    is byte-identical across upstream releases -- verifying only that file
    would accept a wholesale toolchain swap.

The manifests are the single source of truth for the digests.  build.py keeps
its own copies of the few constants its own gates assert on; check_pins()
fails the build if the two ever drift apart.
"""

import hashlib
import io
import json
import os
import re
import shutil
import sys
import tarfile
import tempfile
from contextlib import redirect_stdout
import urllib.request
import zipfile

# Symlink chains in a real toolchain are two or three hops; ten leaves room
# for an upstream layout change without leaving room for a cycle.
_MAX_SYMLINK_HOPS = 10

LOCAL_ONLY_ENV = "GREENCURVE_TOOLCHAIN_LOCAL_ONLY"

_MANIFEST_CACHE = {}


def local_only():
    """True when the build may not fetch a toolchain over the network."""
    value = os.environ.get(LOCAL_ONLY_ENV, "").strip().lower()
    return value in ("1", "true", "yes", "on")


def host_key(platform=None):
    """Manifest key for the build host ('windows' or 'linux')."""
    platform = platform if platform is not None else sys.platform
    return "windows" if platform == "win32" else "linux"


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest().lower()


def component_dir(compilers_dir, tool, version):
    return os.path.join(compilers_dir, f"{tool}-{version}")


def load_manifest(compilers_dir, tool, version):
    """Read (and cache) compilers/<tool>-<version>/manifest.json."""
    path = os.path.join(component_dir(compilers_dir, tool, version),
                        "manifest.json")
    cached = _MANIFEST_CACHE.get(path)
    if cached is not None:
        return cached
    try:
        with open(path, "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
    except (OSError, ValueError) as exc:
        print(f"ERROR: cannot read pinned toolchain manifest {path}: {exc}")
        sys.exit(1)
    _MANIFEST_CACHE[path] = manifest
    return manifest


def archive_record(manifest, host=None):
    """The archive entry for *host* in a manifest, or exit if absent."""
    host = host or host_key()
    for entry in manifest.get("archives", []):
        if entry.get("host_platform") == host:
            # Presence is not enough: an entry without a digest is the silent
            # fail-open that lets an unpinned archive be downloaded and used.
            # Refuse here, where the caller is about to fetch it, rather than
            # deep inside resolve_archive() where the message is less specific.
            if not entry.get("sha256"):
                print(f"ERROR: {manifest.get('tool')} {manifest.get('version')} "
                      f"records no sha256 for host '{host}'")
                sys.exit(1)
            return entry
    print(f"ERROR: {manifest.get('tool')} {manifest.get('version')} has no "
          f"pinned archive for host '{host}'")
    sys.exit(1)


def verify_pinned_executable(label, path, expected_sha256):
    """Verify an explicitly-overridden tool against its pinned digest, or exit.

    The override path exists so a developer can point the build at a toolchain
    they already have.  That is legitimate; using it to smuggle in a DIFFERENT
    binary is not.  We cannot "refresh" a path someone else owns, so a mismatch
    is a hard refusal rather than a silent re-extract into a directory the
    override is not pointing at.

    Lives here rather than in build.py so every digest decision for a shipped
    compiler sits in one file, and so build.py stays inside its size ratchet.
    """
    if not expected_sha256:
        print(f"ERROR: {label} has no pinned executable digest for this host; "
              f"refusing to use the override")
        sys.exit(1)
    try:
        actual = sha256_file(path)
    except OSError as exc:
        print(f"ERROR: {label} cannot be read for integrity verification: {exc}")
        sys.exit(1)
    if actual != expected_sha256.lower():
        print(f"ERROR: the {label} override is not the pinned compiler")
        print(f"  override:          {path}")
        print(f"  expected (pinned): {expected_sha256.lower()}")
        print(f"  actual:            {actual}")
        sys.exit(1)
    print(f"{label} override accepted (pinned digest matched): {path}")
    return True


def resolve_archive(label, archive_name, local_dir, url, sha256, dest_path):
    """Copy *archive_name* out of *local_dir*, or download it, into *dest_path*.

    The vendored copy always wins, so a machine that has run
    ``fetch-toolchain`` never touches the network again.  Either way the
    result is verified against *sha256* before the caller extracts it.

    A missing *sha256* is a refusal, not a skip.  The guard used to read
    ``if sha256 and not _verify(...)``, so an empty pin silently meant "do not
    check" in the one function whose entire job is checking.
    """
    if not sha256:
        print(f"ERROR: {label} has no pinned sha256; refusing to use it")
        sys.exit(1)
    local_path = os.path.join(local_dir, archive_name)

    if os.path.exists(local_path):
        print(f"Using local {label} archive: {local_path}")
        shutil.copy2(local_path, dest_path)
        if not _verify(dest_path, sha256):
            os.remove(dest_path)
            print(f"ERROR: local {label} archive failed SHA-256 verification")
            sys.exit(1)
        return dest_path

    if local_only():
        print(f"ERROR: {LOCAL_ONLY_ENV} is set and {label} is not vendored")
        print(f"  expected: {local_path}")
        print(f"  This build may only use toolchains from compilers/;")
        print(f"  run 'python build.py --fetch-toolchain' first.")
        sys.exit(1)

    print(f"Downloading {label} {archive_name}...")
    try:
        urllib.request.urlretrieve(url, dest_path)
    except Exception as exc:  # noqa: BLE001 - any failure is fatal and reported
        print(f"Failed to download {label}: {exc}")
        print(f"Please obtain from: {url}")
        sys.exit(1)

    if not _verify(dest_path, sha256):
        os.remove(dest_path)
        print(f"ERROR: {label} archive SHA-256 verification failed")
        sys.exit(1)
    return dest_path


def _verify(path, expected):
    actual = sha256_file(path)
    if actual == expected.lower():
        return True
    print(f"  expected: {expected.lower()}")
    print(f"  actual:   {actual}")
    return False


def fetch_into_compilers(compilers_dir, tool, version, hosts=None):
    """Populate compilers/<tool>-<version>/ with the pinned archive(s).

    This is the one place that is *allowed* to reach the network under a
    local-only policy, because it is the explicit "go get the pinned bytes"
    step rather than a silent fallback inside a build.
    """
    manifest = load_manifest(compilers_dir, tool, version)
    target_dir = component_dir(compilers_dir, tool, version)
    os.makedirs(target_dir, exist_ok=True)
    wanted = hosts or [host_key()]
    for entry in manifest.get("archives", []):
        if entry.get("host_platform") not in wanted:
            continue
        name = entry["filename"]
        dest = os.path.join(target_dir, name)
        if os.path.exists(dest) and sha256_file(dest) == entry["sha256"].lower():
            print(f"  have {name}")
            continue
        print(f"  get  {name}")
        try:
            urllib.request.urlretrieve(entry["url"], dest + ".part")
        except Exception as exc:  # noqa: BLE001 - reported and fatal
            print(f"ERROR: cannot fetch {name}: {exc}")
            print(f"  from {entry['url']}")
            sys.exit(1)
        if not _verify(dest + ".part", entry["sha256"]):
            os.remove(dest + ".part")
            print(f"ERROR: {name} failed SHA-256 verification")
            sys.exit(1)
        os.replace(dest + ".part", dest)
    return target_dir


def verify_tree(label, root, manifest, host=None):
    """Re-verify an extracted toolchain against its manifest.

    Returns True when every recorded entry matches.  A mismatch is printed and
    reported as False so the caller can refresh from the pinned archive rather
    than build with something it cannot account for.
    """
    host = host or host_key()
    entries = (manifest.get("extracted_binaries") or {}).get(host) or []
    if not entries:
        print(f"WARNING: {label} manifest records no binaries for '{host}'; "
              f"cannot verify the extracted toolchain")
        return False
    by_path = {entry["path"].replace("/", os.sep): entry for entry in entries}
    checked = 0
    # A manifest entry with no digest is an entry this build cannot account
    # for.  Skipping it used to look conservative and was the opposite: a
    # silently-unverified compiler in the tree is exactly what this function
    # exists to prevent, and "no digest" is indistinguishable from "the digest
    # was dropped".  Refuse the tree instead.
    unpinned = [entry["path"] for entry in entries
                if not entry.get("symlink") and not entry.get("sha256")]
    if unpinned:
        print(f"ERROR: {label} manifest has {len(unpinned)} entr(y/ies) with no "
              f"pinned sha256; refusing to verify the tree")
        for path in unpinned[:5]:
            print(f"  unpinned: {path}")
        if len(unpinned) > 5:
            print(f"  ... and {len(unpinned) - 5} more")
        return False
    root_abs = os.path.abspath(root)
    for entry in entries:
        relative = entry["path"].replace("/", os.sep)
        path = os.path.join(root_abs, relative)
        link = entry.get("symlink")
        if link:
            if not os.path.islink(path):
                print(f"ERROR: {label} pinned symlink is not a symlink: {entry['path']}")
                return False
            actual_link = None
            try:
                actual_link = os.readlink(path)
            except OSError as exc:
                print(f"ERROR: {label} cannot read symlink {entry['path']}: {exc}")
                return False
            if os.path.normpath(actual_link) != os.path.normpath(link):
                print(f"ERROR: {label} symlink text mismatch for {entry['path']}")
                print(f"  pinned: {link}")
                print(f"  actual: {actual_link}")
                return False
            target = os.path.abspath(os.path.join(os.path.dirname(path), actual_link))
            target_rel = os.path.relpath(target, root_abs)
            if target_rel.startswith("..") or os.path.isabs(target_rel):
                print(f"ERROR: {label} symlink escapes the toolchain: {entry['path']}")
                return False
            # Follow the chain.  Real toolchains alias in more than one hop --
            # llvm-mingw's Linux archive has 72 of them, e.g.
            # aarch64-w64-mingw32-addr2line -> llvm-addr2line -> llvm-symbolizer
            # -- and demanding that a symlink resolve to a non-symlink in ONE
            # hop rejects the upstream archive outright.  That is what blocked
            # the 0.23.1 release: the Windows archive has no symlinks at all, so
            # only the Linux-hosted CI path ever reached it.
            #
            # The security property is unchanged and is the reason this walks
            # rather than trusts: EVERY hop must itself be a pinned entry whose
            # link text matches the manifest, and the chain must terminate at a
            # pinned regular file whose digest is checked by this same loop. A
            # hop that is missing from the manifest, or that escapes the
            # toolchain root, is still a hard failure -- so no byte reachable
            # through a symlink is unpinned.
            #
            # The hop budget refuses a cycle as a failure rather than a hang.
            hops = 0
            walk_rel = target_rel
            while True:
                if hops >= _MAX_SYMLINK_HOPS:
                    print(f"ERROR: {label} symlink chain is too long (possible cycle): "
                          f"{entry['path']}")
                    return False
                target_entry = by_path.get(walk_rel)
                if not target_entry:
                    print(f"ERROR: {label} symlink target is not independently pinned: "
                          f"{entry['path']} -> {walk_rel}")
                    return False
                next_link = target_entry.get("symlink")
                if not next_link:
                    break  # a pinned regular file; its digest is verified above
                next_abs = os.path.abspath(os.path.join(
                    os.path.dirname(os.path.join(root_abs, walk_rel)), next_link))
                next_rel = os.path.relpath(next_abs, root_abs)
                if next_rel.startswith("..") or os.path.isabs(next_rel):
                    print(f"ERROR: {label} symlink chain escapes the toolchain: "
                          f"{entry['path']} -> {next_rel}")
                    return False
                walk_rel = next_rel
                hops += 1
            checked += 1
            continue
        if os.path.islink(path):
            print(f"ERROR: {label} pinned regular file is a symlink: {entry['path']}")
            return False
        expected = entry.get("sha256")
        if not expected:
            continue
        try:
            actual = sha256_file(path)
        except OSError as exc:
            print(f"ERROR: {label} cannot read {entry['path']}: {exc}")
            return False
        if actual != expected.lower():
            print(f"ERROR: {label} digest mismatch for {entry['path']}")
            print(f"  expected (pinned): {expected.lower()}")
            print(f"  actual:            {actual}")
            return False
        checked += 1
    print(f"  {label}: {checked} pinned binaries verified")
    return True


def safe_extract_target(base_dir, archive_name):
    """Resolve an archive member under base_dir and reject traversal.

    Also strips the archive's single root folder, which is what lets a
    ``zig-windows-x86_64-<version>/`` payload land directly in ``zig/`` --
    upstream renames that folder every release (and reordered the name entirely
    in 0.14.1), so the build must not depend on what it is called.
    """
    relative = archive_name.replace("\\", "/")
    parts = relative.split("/", 1)
    if len(parts) != 2 or not parts[1]:
        return None
    relative = os.path.normpath(parts[1])
    if os.path.isabs(relative) or relative == ".." or relative.startswith(".." + os.sep):
        raise RuntimeError(f"Unsafe archive member: {archive_name}")
    base_abs = os.path.abspath(base_dir)
    target = os.path.abspath(os.path.join(base_abs, relative))
    if os.path.commonpath([base_abs, target]) != base_abs:
        raise RuntimeError(f"Unsafe archive member: {archive_name}")
    return target


def extract_archive(archive_path, dest_dir, is_zip, materialize_links=False):
    """Unpack a pinned toolchain archive into *dest_dir*, root folder stripped.

    *materialize_links* recreates symlinks and hard links instead of dropping
    them.  llvm-mingw needs it -- every ``<triple>-clang++`` driver is a symlink
    to a shared wrapper, so skipping links would leave the toolchain with no
    usable compiler at all.  Zig's archives contain no links and are extracted
    without it.
    """
    os.makedirs(dest_dir, exist_ok=True)
    if is_zip:
        with zipfile.ZipFile(archive_path, "r") as archive:
            for member in archive.namelist():
                target = safe_extract_target(dest_dir, member)
                if not target:
                    continue
                if member.endswith("/"):
                    os.makedirs(target, exist_ok=True)
                else:
                    os.makedirs(os.path.dirname(target), exist_ok=True)
                    with open(target, "wb") as handle:
                        handle.write(archive.read(member))
        return

    links = []
    with tarfile.open(archive_path, "r:xz") as archive:
        for member in archive.getmembers():
            target = safe_extract_target(dest_dir, member.name)
            if not target:
                continue
            if member.isdir():
                os.makedirs(target, exist_ok=True)
            elif member.isfile():
                os.makedirs(os.path.dirname(target), exist_ok=True)
                source = archive.extractfile(member)
                if source:
                    with source, open(target, "wb") as handle:
                        handle.write(source.read())
                    if member.mode:
                        os.chmod(target, member.mode & 0o777)
            elif member.issym() or member.islnk():
                links.append((member, target))
        if not materialize_links:
            return
        for member, target in links:
            source = (safe_extract_target(dest_dir, member.linkname)
                      if member.islnk() else
                      os.path.abspath(os.path.join(os.path.dirname(target),
                                                   member.linkname)))
            if (not source or os.path.commonpath(
                    [os.path.abspath(dest_dir), source]) != os.path.abspath(dest_dir)):
                raise RuntimeError(
                    f"Unsafe archive link: {member.name} -> {member.linkname}")
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if member.islnk():
                os.link(source, target)
            else:
                os.symlink(member.linkname, target)


def extract_flat_tar(archive_path, dest_dir, members):
    """Extract named top-level files from a tarball that has no root folder.

    The 7-Zip Linux tarball unpacks straight into the current directory, so the
    strip-one-component logic used for Zig and llvm-mingw cannot be applied to
    it.
    """
    os.makedirs(dest_dir, exist_ok=True)
    found = set()
    with tarfile.open(archive_path, "r:xz") as archive:
        for member in archive:
            name = member.name.lstrip("./")
            if name not in members or not member.isfile():
                continue
            target = os.path.join(dest_dir, os.path.basename(name))
            source = archive.extractfile(member)
            if not source:
                continue
            with source, open(target, "wb") as handle:
                handle.write(source.read())
            if member.mode:
                os.chmod(target, member.mode & 0o777)
            found.add(name)
    missing = sorted(set(members) - found)
    if missing:
        print(f"ERROR: {os.path.basename(archive_path)} is missing {missing}")
        sys.exit(1)


# --- 7-Zip -----------------------------------------------------------------
#
# The Windows release archives are written by 7-Zip, which makes it part of the
# toolchain that shapes a published artifact -- not an incidental helper.  It is
# pinned and vendored exactly like the compilers instead of being installed from
# a distribution repository at whatever version happens to be current.

SEVEN_ZIP_VERSION = "26.02"
SEVEN_ZIP_DIR_NAME = "seven-zip"


def seven_zip_dir(script_dir):
    return os.path.join(script_dir, SEVEN_ZIP_DIR_NAME)


def seven_zip_exe(script_dir, platform=None):
    name = "7zr.exe" if host_key(platform) == "windows" else "7zz"
    return os.path.join(seven_zip_dir(script_dir), name)


def find_pinned_seven_zip(script_dir):
    """Path to the vendored 7-Zip, or None when it has not been unpacked."""
    path = seven_zip_exe(script_dir)
    return path if os.path.exists(path) else None


def ensure_seven_zip(script_dir, compilers_dir):
    """Unpack the pinned 7-Zip into <repo>/seven-zip/ if it is not there yet."""
    manifest = load_manifest(compilers_dir, "7zip", SEVEN_ZIP_VERSION)
    host = host_key()
    target_dir = seven_zip_dir(script_dir)
    exe = seven_zip_exe(script_dir)
    if os.path.exists(exe) and verify_tree("7-Zip", target_dir, manifest, host):
        return exe

    entry = archive_record(manifest, host)
    local_dir = component_dir(compilers_dir, "7zip", SEVEN_ZIP_VERSION)
    os.makedirs(target_dir, exist_ok=True)
    staged = os.path.join(target_dir, entry["filename"])
    resolve_archive("7-Zip", entry["filename"], local_dir, entry["url"],
                    entry["sha256"], staged)

    if entry["format"] == "raw":
        os.replace(staged, exe)
    else:
        extract_flat_tar(staged, target_dir, {"7zz", "License.txt"})
        os.remove(staged)
        os.chmod(exe, 0o755)

    if not verify_tree("7-Zip", target_dir, manifest, host):
        print("ERROR: extracted 7-Zip failed pinned digest verification")
        sys.exit(1)
    print(f"7-Zip {SEVEN_ZIP_VERSION} installed at {exe}")
    return exe


# --- Reporting -------------------------------------------------------------


def check_pins(compilers_dir, pins):
    """Assert build.py's inline digests match the manifests.

    *pins* maps a human label to (tool, version, host, field, value), where
    field is 'archive' or an extracted binary path.  Any drift is fatal: the
    two copies exist so the gates can assert on build.py's constants, not so
    they can disagree.
    """
    problems = []
    for label, (tool, version, host, field, value) in sorted(pins.items()):
        manifest = load_manifest(compilers_dir, tool, version)
        if field == "archive":
            recorded = archive_record(manifest, host).get("sha256", "")
        else:
            recorded = ""
            for entry in (manifest.get("extracted_binaries") or {}).get(host, []):
                if entry.get("path") == field:
                    recorded = entry.get("sha256", "")
                    break
        if recorded.lower() != (value or "").lower():
            problems.append(f"  {label}: build.py has {value}, "
                            f"{tool}-{version} manifest has {recorded or '(absent)'}")
    if problems:
        print("Regression source check FAILED: toolchain pins disagree with "
              "compilers/ manifests")
        for problem in problems:
            print(problem)
        sys.exit(1)


_SHA1_REF = re.compile(r"^[0-9a-f]{40}$")


def unpinned_actions(workflow_paths):
    """Report every `uses:` in a workflow that is not pinned to a commit SHA.

    A tag like @v4 is a moving target the action's owner can repoint at any
    time, which would let the workflow that signs our attestations change
    underneath a release without a single commit in this repository.
    """
    problems = []
    for path in workflow_paths:
        if not path or not os.path.exists(path):
            continue
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            for number, line in enumerate(handle, 1):
                stripped = line.strip()
                if not stripped.startswith(("uses:", "- uses:")):
                    continue
                ref = stripped.split("uses:", 1)[1].split("#", 1)[0].strip()
                if ref.startswith("./"):
                    continue  # this repository's own action, from the same commit
                if "@" not in ref:
                    problems.append(f"{os.path.basename(path)}:{number}: {ref} has no ref")
                    continue
                if not _SHA1_REF.match(ref.rsplit("@", 1)[1]):
                    problems.append(
                        f"{os.path.basename(path)}:{number}: {ref} is not pinned to a commit SHA")
    return problems


def report(compilers_dir, components, path=None):
    """Print, and optionally write, the toolchain this build actually used.

    The release workflow attests the written file alongside the binaries, so a
    consumer can see exactly which compilers produced them.
    """
    host = host_key()
    doc = {"host_platform": host, "components": []}
    print("=== Pinned toolchain ===")
    print(f"  local-only: {'yes' if local_only() else 'no'}")
    for tool, version, root in components:
        manifest = load_manifest(compilers_dir, tool, version)
        entry = archive_record(manifest, host)
        doc["components"].append({
            "tool": manifest.get("tool", tool),
            "version": version,
            "archive": entry["filename"],
            "archive_sha256": entry["sha256"],
            "mirror_url": entry.get("url"),
            "upstream_url": entry.get("upstream_url"),
            "installed_at": os.path.relpath(root, os.path.dirname(compilers_dir)),
        })
        print(f"  {manifest.get('tool', tool)} {version}")
        print(f"    archive {entry['filename']}")
        print(f"    sha256  {entry['sha256']}")
        if not verify_tree(f"{tool} {version}", root, manifest, host):
            print(f"ERROR: {tool} {version} failed verification")
            sys.exit(1)
    if path:
        with open(path, "w", encoding="utf-8", newline="\n") as handle:
            json.dump(doc, handle, indent=2)
            handle.write("\n")
        print(f"  manifest written to {path}")
    return doc


def run_self_tests():
    """Regression self-tests for verify_tree's symlink handling.

    The CI-cache threat model depends on every restored tool being the exact
    pinned file.  A symlink entry must therefore verify the link text, the link
    type, and the target, and an ordinary file substituted where a symlink was
    pinned must be rejected.
    """
    with tempfile.TemporaryDirectory(prefix="greencurve-toolchain-") as temp:
        root = os.path.join(temp, "root")
        os.makedirs(os.path.join(root, "bin"))
        target = os.path.join(root, "bin", "real.exe")
        with open(target, "wb") as handle:
            handle.write(b"pinned bytes")
        digest = sha256_file(target)
        manifest = {
            "extracted_binaries": {
                "windows": [
                    {"path": "bin/real.exe", "sha256": digest},
                    {"path": "bin/tool.exe", "symlink": "real.exe"},
                ]
            }
        }
        try:
            os.symlink("real.exe", os.path.join(root, "bin", "tool.exe"))
        except OSError:
            # No symlink privilege on this host: still prove the substitution
            # arm, which is the actual cache-tampering case.
            with open(os.path.join(root, "bin", "tool.exe"), "wb") as handle:
                handle.write(b"attacker bytes")
            with redirect_stdout(io.StringIO()):
                accepted = verify_tree(
                    "toolchain-test", root, manifest, host="windows")
            if accepted:
                raise RuntimeError("verify_tree accepted a regular file where a "
                                   "symlink was pinned")
            return
        if not verify_tree("toolchain-test", root, manifest, host="windows"):
            raise RuntimeError("verify_tree rejected a correct pinned symlink")
        os.remove(os.path.join(root, "bin", "tool.exe"))
        with open(os.path.join(root, "bin", "tool.exe"), "wb") as handle:
            handle.write(b"attacker replacement")
        with redirect_stdout(io.StringIO()):
            accepted = verify_tree(
                "toolchain-test", root, manifest, host="windows")
        if accepted:
            raise RuntimeError("verify_tree accepted a tampered symlink path")

    # A CHAIN: alias -> middle -> real. llvm-mingw's Linux archive ships 72 of
    # these and the release build refused all of them, because the rule was
    # "resolve to a non-symlink in one hop". Every hop must still be pinned;
    # what changed is that the walk continues instead of failing.
    with tempfile.TemporaryDirectory(prefix="greencurve-toolchain-chain-") as temp:
        root = os.path.join(temp, "root")
        os.makedirs(os.path.join(root, "bin"))
        real = os.path.join(root, "bin", "real.exe")
        with open(real, "wb") as handle:
            handle.write(b"pinned bytes")
        digest = sha256_file(real)
        try:
            os.symlink("real.exe", os.path.join(root, "bin", "middle.exe"))
            os.symlink("middle.exe", os.path.join(root, "bin", "alias.exe"))
        except OSError:
            return  # no symlink privilege; the one-hop arms above still ran
        chained = {
            "extracted_binaries": {
                "windows": [
                    {"path": "bin/real.exe", "sha256": digest},
                    {"path": "bin/middle.exe", "symlink": "real.exe"},
                    {"path": "bin/alias.exe", "symlink": "middle.exe"},
                ]
            }
        }
        if not verify_tree("toolchain-test", root, chained, host="windows"):
            raise RuntimeError("verify_tree rejected a fully pinned symlink chain")

        # The security property the walk must NOT lose: an intermediate hop that
        # is absent from the manifest is still a hard failure, because its
        # target is then unpinned.
        unpinned = {
            "extracted_binaries": {
                "windows": [
                    {"path": "bin/real.exe", "sha256": digest},
                    {"path": "bin/alias.exe", "symlink": "middle.exe"},
                ]
            }
        }
        with redirect_stdout(io.StringIO()):
            accepted = verify_tree("toolchain-test", root, unpinned, host="windows")
        if accepted:
            raise RuntimeError("verify_tree accepted a chain through an unpinned hop")

        # A cycle terminates as a refusal rather than a hang.
        os.remove(os.path.join(root, "bin", "middle.exe"))
        os.remove(os.path.join(root, "bin", "alias.exe"))
        os.symlink("alias.exe", os.path.join(root, "bin", "middle.exe"))
        os.symlink("middle.exe", os.path.join(root, "bin", "alias.exe"))
        cyclic = {
            "extracted_binaries": {
                "windows": [
                    {"path": "bin/real.exe", "sha256": digest},
                    {"path": "bin/middle.exe", "symlink": "alias.exe"},
                    {"path": "bin/alias.exe", "symlink": "middle.exe"},
                ]
            }
        }
        with redirect_stdout(io.StringIO()):
            accepted = verify_tree("toolchain-test", root, cyclic, host="windows")
        if accepted:
            raise RuntimeError("verify_tree accepted a symlink cycle")
