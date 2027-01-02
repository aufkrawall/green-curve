# Linux Backend

## PR #25 review hardening: TUI draft scope, lost intent, and power-less defaults (2027-01-02)

- `tui_draft_rebase()` (`source/linux_tui_draft_rebase.h`) promotes `DESIRED_SCOPE_LEGACY` to
  `DESIRED_SCOPE_UPDATE_INCLUDED` whenever precise scalar, captured, or authoring fields remain
  set, keeping rebased drafts accepted by `service_request_reject_reason()`.
- `desired_from_live_response()` (`source/linux_tui_desired_runtime.cpp`) promotes
  `UPDATE_INCLUDED` to `DESIRED_SCOPE_REPLACE_PROFILE` after stripping lost graphics domains,
  and `linux_tui_mutation_actions.cpp` does the same for a non-loaded editor graphics Apply while
  `VF_CURVE` uncertainty remains.
- `linux_daemon_owned_domains_mask()` (`source/linux_gpu_controller.h`) intersects the default
  mask with probed `availableMutationDomains` so power-less laptops do not mark `POWER` uncertain.
- `daemon_fan_ownership_can_release_on_apply()` (`source/linux_fan_ownership_marker.h`) ignores
  non-fan `REPLACE_PROFILE` requests during an active emergency hold, and
  `daemon_enter_uncertain_state()` clears `hasActiveDesired` and target bindings when stripping
  a fan-only intent leaves no owned domain.

## Daemon persistence, crash-log fd safety, service removal, and TUI input guards (2026-12-26)

Source anchors: `source/linux_daemon.cpp`, `source/linux_crash_breadcrumb.h`,
`source/linux_debug_log.cpp`, `source/linux_daemon_serve.h`,
`source/linux_daemon_state.cpp`, `source/linux_port.cpp`,
`source/linux_backend_vf_write.h`, `source/linux_backend_clock_offsets.h`,
`source/linux_service_install.cpp`, `source/linux_service_install_files.h`,
`source/linux_daemon_record_recovery.h`, `source/linux_tui_input_read.h`,
`tools/greencurve-setup.sh`,
`source/linux_systemd_notify.cpp`, `source/linux_daemon_transport.cpp`,
`source/linux_crash_report.cpp`, `source/linux_tui_input_policy.h`,
`source/linux_tui_render.cpp`, `source/linux_tui_actions.cpp`,
`source/linux_tui_mutation_actions.cpp`.

- **The rollback result picks the record, before anything is written:**
  `settle_failed_operation_record()` settles every explicit Apply/Reset that did
  not commit. After a failed hardware rollback `linux_failed_operation_record()`
  answers `MARK_UNCERTAIN`, and the PREPARED journal is replaced by UNCERTAIN
  directly. Invariant: no ACTIVE record is published once a rollback has failed,
  not even for the moment before UNCERTAIN replaces it, so a failed write or a
  daemon death at any point leaves PREPARED or UNCERTAIN, and the next start
  replays neither. If UNCERTAIN cannot be stored and an ACTIVE record is on disk
  (its store failed after the rename), that record is removed. Log line:
  `daemon state: failed <operation> settled as uncertain rollback= marked=
  withdrawn=`.
- **Exact operation reads:** `linux_daemon_operation_load()` requires
  `status.st_size == (off_t)sizeof(loaded)` to reject trailing bytes, and
  `getrandom()` retries `EINTR`.
- **Crash-log descriptor with process lifetime:** the fatal-signal handler writes
  to the debug log through one descriptor number that `linux_debug_log.cpp` opens
  once, publishes once and never closes. `dup3()` points it at the open log, at
  the fresh file after a rotation, and at `/dev/null` while no log is open.
  Clearing the published slot before a close is not enough and must not come
  back: a handler on another thread may already hold the number, and its write
  would land in whatever reused it. Only the log publishes it (gated). Breadcrumb
  slots are process-wide inline storage, the log mutex uses
  `PTHREAD_MUTEX_INITIALIZER`, and crash-report rotation removes the oldest file
  via `unlinkat(dirfd(dir), oldest, 0)`.
- **Daemon loop, backend, and service-removal hardening:** an unrecoverable
  `EMFILE`/`ENFILE` in the accept loop without a reserve fd exits cleanly
  non-zero instead of spinning; `linux_backend_vf_write.h` returns `false` on
  control-table bounds overflow; `setGpcClkVfOffset` verifies via
  `nvml_exact_clock_read(..., CLOCK_OFFSET_SURFACE_GLOBAL)`; systemd watchdog
  ping failures deduplicate via `g_watchdogPingFailed`;
  `process_has_supplementary_group()` checks `getegid()`; startup topology
  refresh populates `result` on incomplete refreshes; and group advice redacts
  account names.
- **One setup lock per installation or removal:** `/run/greencurve-setup.lock`
  (root-owned, 0600, never deleted) covers the whole transaction, the script's
  own steps included. `greencurve-setup.sh` takes it with `flock` on descriptor 9
  and holds it until it exits; the binary gets the number in
  `GREENCURVE_SETUP_LOCK_FD`, checks that it is that file, and locks the same open
  file description, which neither conflicts with the script nor releases its
  lock. Run on its own, the binary opens the file itself. A lock that cannot be
  taken exits 75 (`GC_SETUP_LOCK_UNAVAILABLE_EXIT`) with nothing changed, and the
  script then cleans up nothing; any other `--service-remove` failure still falls
  back to the script's own removal of the three units and the install directory.
  Commands run as another account close descriptor 9. Rejected: locking the
  install directory, because uninstall deletes it (the lock would end early) and
  because `flock` needs only read access. `flock` (util-linux) is required.
- **Linux TUI input and editing guards:** `tui_read_input_from()`
  (`linux_tui_input_read.h`) stops the loop on end of input and on fatal
  `read`/`select` errors instead of spinning. `linux_tui_input_policy.h` ends an
  escape sequence by its grammar (0x20-0x3F continue, 0x40-0x7E end, anything else
  aborts and is read again as input), and discards a malformed one as a unit: no
  byte of it may reach the key handler, where `g` applies settings and a digit
  switches slots. Past 64 bytes the payload is dropped but the sequence stays open
  (`ESC [ ?`) until its final byte. X10 mouse reports (`ESC [ M` + 3 bytes) and
  console function keys (`ESC [ [` + 1) are consumed whole. Limit: after a
  truncated sequence the next letter cannot be told from its final byte and is
  lost with it. `linux_tui_actions.cpp` refuses `TUI_FIELD_FAN_TEMPERATURE` edits
  when `minimum > maximum` and refuses disabling fan points below 2 enabled
  points; `export_live()` checks `ferror(file)` before `fflush()`/`fclose()`.
- **Verification:** `15084`, `15139-15153`, `15160-15166`, `14234-14235`, `9209`,
  `14883-14888`, state fixture `12`, `39-46`, the two crash-descriptor cases and
  `tools/linux_setup_tests.py` (which runs the shipped script in a sandbox) were
  executed natively under WSL. Live GPU hardware and live systemd activation were
  not run.

## Fanless Reset and failed daemon upgrades (2026-11-21)

Reset schedules no fan phase on a GPU whose driver answered with zero fans.
The TUI requires the published absent capability and a zero count. An unknown
fan count or a detected fan with failed readback still blocks Reset.
See `source/linux_backend_reset.h`, `source/linux_transaction.h` and
`source/linux_tui_mutation_actions.cpp`.

The Linux installer stages the daemon and both unit files beside their targets
and preserves existing files before replacing any target. Activation failure
restores the previous files, reloads systemd and starts the old daemon if it was
previously running and the attempted activation reached restart. The setup lock
(above) serializes installations and removals. Recovery failure is surfaced
and an unrestored backup is retained. `source/linux_service_install.cpp` owns
the activation sequence and `source/linux_service_install_files.h` owns the
file transaction. The Linux state fixture exercises real files and an injected
publish failure. Staged files get an explicit root owner and group
(`LinuxInstallFile` takes the owner so the unprivileged fixture can stage); after
publishing, `service_install_verify_published()` re-checks every live file and
the parent chains before any systemctl step, rolling the files back on failure.
`systemctl enable` always runs, even for an already enabled unit, so an upgraded
`[Install]` section is re-linked; rollback follows the pure
`linux_service_rollback_plan()` (`source/linux_service_install_policy.h`),
disabling units the failed install newly enabled and running `systemctl reenable`
on previously enabled units after restoring their prior unit files and running
`daemon-reload`. Pre-upgrade `systemctl is-active` and `is-enabled` probes pass
`--quiet` (`service_install_unit_state()`) so installation stdout stays clean.
Live systemd activation and abrupt host interruption remain unverified.

## Cross-platform profile interchange, curve correction loop and shaped-baseline reset (2026-11-20)

Source anchors: `source/linux_backend_curve_correction.h`,
`source/linux_backend_curve_correction_runtime.h`,
`source/linux_vf_baseline_policy.h`, `source/linux_cli_profile_load.h`,
`source/linux_backend_curve_build.h`, `source/linux_backend_apply_context.h`,
`source/linux_backend_mutation.cpp`, `source/linux_curve_targets.h`,
`source/linux_curve_authoring_targets.h`, `source/linux_graphics_offset_control.h`,
`source/linux_profile_document_load.h`, `source/linux_port_profiles.cpp`,
`source/linux_profile_output.cpp`, `source/linux_main.cpp`,
`source/linux_startup_sync.cpp`, `source/linux_tui_layout.cpp`,
`source/linux_tui_profile_load.h`, `source/linux_tui_actions.cpp`,
`source/linux_tui_mutation_actions.cpp`, `source/linux_tui_startup_actions.cpp`,
`tests/linux_vf_write_tests.cpp`
(`12630-12648`), `tests/regression_main.cpp` (`12650-12651`),
`tests/linux_gpu_selection_store_regression.cpp`, `tools/linux_gates.py`.

Three cross-platform profile parity gaps on Linux were root-caused and fixed:

1. **Post-write VF curve correction loop.** On Blackwell, applying a selective
   graphics offset together with a `-1000 MHz` flattened tail pulls the anchor
   point below its requested target by driver cross-talk (e.g., `2947 MHz` vs
   `2957 MHz`, exceeding the `8 MHz` verification tolerance). Linux previously
   performed only a single VF write pass and rolled back on cross-talk mismatch.
   `linux_backend_curve_correction.h` / `linux_backend_curve_correction_runtime.h`
   now run the shared `apply_correction_policy.h` correction loop on the legacy
   path and a budget-bounded exact-Hz correction loop on the authoring path
   (budget derived from `GC_DAEMON_HARDWARE_WRITE_BUDGET_MS` minus a `2000 ms`
   reserve; flat-tail monotonicity verified via
   `linux_verify_authoring_flatten_monotonicity()`). Both paths check shape
   agreement before re-writing and log pass count, elapsed ms, and actual vs
   requested Hz on failure.
2. **Shaped-VF baseline reset and replacement-scope preparation.** When a new
   curve or lock replaces an already-shaped VF curve (non-zero active offsets)
   without `resetOcBeforeApply` (such as explicit-scope updates or legacy slots
   upgraded by `service_upgrade_legacy_scalar_scope()`), computing target deltas
   from monotonically clamped tail bases or cross-talked neighbors produced
   out-of-range offsets or false pre-tail violations.
   `linux_vf_baseline_policy.h` now detects shaped-baseline conflicts
   (`linux_apply_needs_vf_baseline_reset()`), arms the scoped transition
   ceiling (`LINUX_MUTATION_LOCK_CEILING`) before zeroing the transaction's
   VF write set inside `LINUX_MUTATION_CURVE`, and re-runs
   `curve_plan_evaluate()` on the fresh VF sample before writing targets.
   See [scoped Linux preparation](clock-transition-audit.md#scoped-linux-vf-preparation-and-correction-2026-11-20).
   Both Linux CLI (`--apply-config`) and
   TUI (`linux_tui_prepare_apply_request()`) now call
   `desired_prepare_replacement_request()` on loaded profile replacement so
   legacy profiles do not inherit prior explicit-scope captured points.
3. **Voltage-bound profile loading and preview.** Destination-aware loaders
   (`load_profile_from_config_path_for_destination()`,
   `load_default_or_selected_profile_for_destination()`) report `needsLive=true`
   offline when a slot is voltage-bound, and `linux_cli_profile_load.h` falls
   back to querying the live daemon VF topology once across CLI (`--dump`,
   `--json`, `--apply-config`, `--startup-profile`), startup sync, and TUI
   startup-policy bind. In `linux_main.cpp`, the configured GPU target is
   resolved lazily inside `linux_cli_profile_load.h` only after `needsLive` is
   confirmed (`requireWriteTarget` distinguishes `linux_gpu_target_for_write()`
   from `linux_gpu_target_for_read()`), so offline ordinary profiles never fail
   on malformed/unrelated `[gpu]` state while write verbs still refuse malformed
   write targets before querying live state. `linux_main.cpp` also defers slot
   materialization for verbs that do not require a profile (`--tui`, `--probe`,
   `--reset --apply-config`) using `load_selected_profile_slot()`. `--dump` prints lock mode
   (`(flatten)`/`(hard)`) and `captured(+X Hz)` points, `--json` emits
   `captured_offset_hz`, and `linux_tui_layout.cpp` previews captured and
   projected points against the live base curve, displays the real flatten-tail
   floor offset (`vf_offset_range_flatten_floor_khz`, typically `-1000 MHz`) in
   `DELTA` instead of `targetMHz - clampedBaseMHz`, reports live driver offsets
   on untouched rows and the selected-point header, and keeps excluded low
   points at `0 MHz`.
4. **Linux -> Windows export, legacy INI auto-detection, and capture memory-clock invariant.**
   Unlocked INI savers (`linux_port_profiles.cpp`, `config_profiles.cpp`,
   `main_runtime_capture.cpp`) now write `lock_tracks_anchor=0` when no lock is
   present, and `profile_legacy_ini.h` accepts an explicit no-lock triple
   (`lock_ci=-1`, `lock_mhz=0`, `lock_mode=0`) with a leftover
   `lock_tracks_anchor=1` from earlier files so unlocked profiles export cleanly
   on both platforms. `profile_editor_transfer.h` auto-detects legacy Linux
   `config.ini` files (via `[meta] linux_mem_migrated` or bare `pointN=` keys)
   so Windows imports them without manual format switching.
   **Linux capture invariant (hardware-verified 2026-11-20):**
   `linux_backend_capture.h` must keep `memoryClockReader == nullptr` (gated in
   `tools/linux_gates.py`). Unlike Windows, the Linux NVIDIA driver's
   `nvmlDeviceGetMaxClockInfo(NVML_CLOCK_MEM)` includes the active NVML memory
   offset (`17001 MHz == Pstates20 17001 MHz` under `+3000 MHz` OC), so
   `pstates20 - maxClock` falsely computes `0 Hz` and would clobber the truthful
   NVML offset getter.

Verified live on Linux x86_64 with an RTX 5070 (Blackwell, NVIDIA driver
620.73.04): five Windows-exported profiles (legacy flatten, selective offset +
flatten, hard lock, and voltage-bound captured curve + flatten) applied cleanly
across CLI, interactive TUI, startup-policy bind, and repeated cross-profile
transitions with pass-1 correction converging in 10-22 ms and zero failed
phases.

## Exact authoring curve targets (2026-11-13)

Source anchors: `source/linux_backend_curve_build.h`,
`source/linux_curve_authoring_targets.h`, `source/linux_backend_apply_context.h`.

The transaction selects the shared exact-Hz compiler for authored point-table
work and retains the legacy builder for older intent. Rebuilds replace exact
verification metadata as well as target arrays, and failed/deferred results
cannot reach a VF write. Focused native fixtures and Linux cross-compiles cover
this path (runtime authoring replay and explicit update/replacement scopes were
later activated alongside extended persistence; see [profile-document.md](profile-document.md)). See
[profile-document.md](profile-document.md#shared-exact-target-compiler-and-linux-adapter-2026-11-13).

## Apply baseline memory ownership (2026-11-12)

Source anchors: `source/linux_apply_baseline.h`,
`source/linux_backend_mutation.cpp`, `source/linux_backend_rollback.h`,
`source/service_desired_mutation_policy.h`, `tests/clock_transition_tests.cpp`.

Apply baseline preparation resets graphics/VF and explicitly included auxiliary
controls. It never writes memory; a requested memory change goes directly to
its final target in the memory phase, matching Windows. Baseline availability
therefore no longer requires memory readback or a memory setter. Baseline-only
durable intent merging retains memory ownership/value. Explicit Reset still
requests its separate memory phase and retains full reset behavior.

Rollback restores memory only when the memory phase was attempted. A baseline
phase itself can zero VF offsets, so rollback restores the captured curve even
when failure prevented the later curve phase from starting. Existing clock
protection and write-attempt accounting remain in force.

The transition fixture executes the production baseline and rollback helpers
with counted driver functions: memory is untouched with or without an included
memory request during baseline preparation, a baseline-only failure restores
the curve, and an explicit memory rollback still writes memory. Source gates pin the phase/helper connection (explicit update/replacement scopes were later wired in `ac1a118`). No physical Linux load test has been run on this Windows host.

Desktop-entry removal in `tools/greencurve-setup.sh` uses the target account's
`runuser` context, matching desktop-entry installation. A missing or failed
user switch reports a warning and has no root deletion fallback. Machine
service cleanup, retained settings and explicit purge behavior are unchanged.
`tools/linux_setup_tests.py` verifies helper wiring on both hosts and executes
success/failure/unavailable shell fixtures on native Linux, including a home
directory containing spaces. Verified 2026-10-21.

## Arch recipe source verification (verified 2026-10-01)

Source anchors: `packaging/arch/PKGBUILD`, `packaging/arch/PKGBUILD.bin`,
`tools/arch_recipe_checks.py`, `tools/arch_recipe_checks_tests.py`,
`tools/linux_gates.py:check_release_packaging`.
Both recipes must pin every source SHA-256, including source and binary remote
archives, and each local asset's digest must match its current bytes. The
source archive pin for 0.27.0 was established by fetching the published archive
and comparing all 505 regular-file payloads with `git archive` of the reviewed
local 0.27.0 tag (`2acdcad`). It is not inferred from the release filename.
The post-release resume-unit sandbox change left stale local checksums in both
recipes; these are corrected. The source recipe's fail-on-SKIP guard is retained
but its placeholder is replaced with a verified pin, so it is usable again.

The portable gate parses the restricted source/checksum arrays without running
recipe code, enforces counts and real pins, and hashes local inputs. Remote
delivery integrity remains makepkg's job. Focused fixtures exercise stale unit
digests, unpinned remote source/architecture payloads, and missing checksums.
Native `makepkg --verifysource --nodeps` was run in WSL Arch against isolated
copies of both recipes. Source and binary recipes now pass; the latter was
checked with both CARCH=x86_64 and CARCH=aarch64. The published Linux binary
pins previously disagreed with the released archives; each replacement was
established from the actual published bytes, matching its sidecar and verified
by `gh attestation verify` against reviewed commit `2acdcad` and the release
workflow. Never substitute hashes of current local builds for a published tag.
Remote-pin accuracy is verified by this native reproducible command rather
than a network-dependent unit test; deterministic gates verify shape and local
inputs. Packages were inspected for the exact resume-unit bytes/mode 0644.

Release ordering (2026-10-28): `pkgver` must equal `VERSION` from the bump on
(`tools/linux_gates.py`), but remote digests can only come from the published
tag archive and release assets. A recipe with remote sources therefore carries
`# Remote digests verified for release: <version>`. `check_recipe()` rejects a
recipe without it and returns the drift when it differs from `pkgver`;
`check_all()` prints a NOTICE for each drifting recipe on every build instead
of failing, because the drift is expected between the bump and publication.
The post-publication repin updates every remote digest and this line together.
Fixtures cover matching, drifting, missing and local-only recipes.

## Admission, persistence, and trust follow-up (verified 2026-10-01)

Source anchors: `source/linux_daemon_serve.h`, `source/linux_daemon_transport.cpp`,
`source/record_read.h`, `source/linux_daemon_state.cpp`,
`source/linux_service_sandbox.h`, `packaging/arch/greencurve.service`, `packaging/arch/greencurve-resume.service`, `packaging/arch/greencurve-boot-end.service`.
SO_PEERCRED UID is the account quota key; the previous group-key code actually
reset/duplicated the UID string, so the old UID+primary-group description was
incorrect. Changing primary groups intentionally does not buy a new quota.
Missing peer credentials fail closed. Refused peers get one best-effort
nonblocking busy response before any frame read; neither read nor write gets
a refusal deadline in the serialized accept loop. Completed expensive requests
are still serialized and are not claimed to have round-robin fairness.

The shared token policy now refills on admission and saturates overspending to
zero. Refusals cost zero and quiet peers recover from elapsed monotonic time;
refusal traffic is not required to refill. All record reads retry EINTR and
assemble short reads; genuine I/O errors do not prove an active record corrupt
and do not unlink it. EOF/truncation and validated corruption still fail closed.
The portable injected-read fixture exercises EINTR between partial reads,
hard error, and EOF on this Windows host. Linux socket fixtures are cross-linked
here and execute on native Linux CI, not on the Windows host.

Generated daemon and resume units use ONE sandbox header; packaging gates
require matching directives in both packaged units. Resume has no daemon-owned
RuntimeDirectory declaration that could remove a live daemon socket. NVIDIA
device/driver-state access remains intact. The greencurve group means trusted
GPU administrator, including persistent boot settings; revoking membership
does not revoke that saved policy. Clear it separately before revocation.
README, the native installer, and setup output now state this contract.
Desktop Exec output from BOTH the native C++ escaper and Bash setup now
accounts for string decoding before argument decoding: backslash becomes four
backslashes; quote/dollar/backtick receive two. Literal percent remains doubled.
The audit had treated the old native escaper as correct, but the primary Desktop
Entry specification requires this additional layer. Existing C++ expectations
were corrected; source gates execute the real Bash assignments with controlled
metacharacter paths via stdin (avoiding Windows Bash argv quote loss).
Source anchor: `source/linux_asset_escaping_policy.h`.

Root-only startup-policy commands were rejected as an incompatible feature
change. No live GPU or systemd installation was exercised; WSL package-input
verification is described above.

## Current state

Linux is a **native GPU control port**, not a scaffold. It drives the NVIDIA
driver through the same private NvAPI `nvapi_QueryInterface` path the Windows
backend uses — on Linux via `libnvidia-api.so.1` (proprietary driver ≥ 555) —
plus NVML via `libnvidia-ml.so.1`. It reads and applies the full VF curve,
clock/memory offsets, power limit, locked clocks and fan control. A root daemon
owns the GPU; unprivileged TUI/CLI clients talk to it over a Unix socket.

> Write-path correctness is validated on real Linux NVIDIA hardware by the user;
> the code is cross-compiled and link-verified on Windows. The apply pipeline's
> post-write readback verification is the in-built safety check.

## Build

```bash
python build.py --target linux            # build + package linux x64/arm64 payloads under dist/
python build.py --target linux --check    # compile-only verification
```

**glibc-dynamic, not static musl.** A fully static musl binary cannot `dlopen`
(musl's static `dlopen` is a failing stub) and the NVIDIA libs are glibc shared
objects, so the target is `x86_64-linux-gnu`, dynamically linked, `-ldl
-lpthread`. Hardening retained (PIE, RELRO/BIND_NOW, noexecstack, stack
protector, stripped).

## Architecture

Single multi-role binary (mirrors the Windows one-source-set, two-roles model):

- **client** (default / `--tui` / CLI): no driver libs; talks to the daemon.
- **daemon** (`--daemon`, run by systemd as root): owns NvAPI/NVML, applies
  settings, runs the fan-curve reassertion thread, does startup restart-reapply.
- **installer** (`--service-install` / `--service-remove`): stages the daemon
  binary to root-owned `/usr/local/libexec/greencurve/greencurve`, validates
  root-owned non-writable parents, creates/verifies the `greencurve` admin
  group, symlinks `/usr/local/bin/greencurve`, writes the systemd unit, and
  deterministically reloads, enables, restarts, verifies the filesystem socket
  authorization, and verifies the daemon build/protocol (root).

## Command Symlink and User Configuration Policy

- **Command Symlink**: When installed via `tools/greencurve-setup.sh install` or `--service-install`, a symlink `/usr/local/bin/greencurve -> /usr/local/libexec/greencurve/greencurve` is created. This ensures `greencurve` is in `$PATH` system-wide and directly callable from any working directory.
- **Config Path Policy (`source/linux_config_path_policy.h`)**:
  Previously, default Linux configuration was resolved relative to the executable path (`/proc/self/exe`). For system installs (`/usr/local/libexec/...` or `/usr/bin/...`), this directory is root-owned, preventing unprivileged users from saving profiles, settings, or debug logs.
  The pure policy `linux_resolve_default_config_path` checks:
  1. If `config.ini` exists beside the binary in a non-system directory (i.e. not in `/usr`, `/bin`, `/sbin`, `/opt`), it stays beside the binary (preserving portable mode).
  2. Otherwise, for system installs or non-system directories without a local `config.ini`, configuration defaults to `$XDG_CONFIG_HOME/greencurve/config.ini` or `$HOME/.config/greencurve/config.ini`. The directory is created with `0700` permissions.
  This allows non-root users in the `greencurve` group to run `greencurve` from any working directory, save and manage per-user profiles, and generate logs without permission issues.

## Distribution packages (Arch, Debian/Ubuntu, Fedora, openSUSE; verified 2026-11-28)

Source anchors: `tools/linux_payload.py` (shared payload, names, glibc floor),
`tools/arch_package.py`, `tools/deb_package.py`, `tools/rpm_package.py`,
`tools/rpm_header.py`, `tools/release_manifest.py:build_linux_distro_packages`,
`tools/linux_packages_tests.py` (run by `python build.py --test` through
`security_gates.check_linux_distro_packages`).

- **Every Linux release build produces four packages per architecture**, each
  with a `.sha256`, and every file name names its distribution:
  `greencurve-<v>-1-arch-<x86_64|aarch64>.pkg.tar.zst`,
  `greencurve-<v>-1-debian-<amd64|arm64>.deb`,
  `greencurve-<v>-1-fedora-<x86_64|aarch64>.rpm`,
  `greencurve-<v>-1-suse-<x86_64|aarch64>.rpm`. Package managers read identity
  from metadata, never from the file name, so the distro tag is free to add.
  The Arch builder deletes the legacy untagged `greencurve-<v>-1-<carch>.pkg.tar.*`
  outputs so an old-named copy cannot ship beside the new one.
- **One payload, four containers.** `linux_payload.payload_files()` is the single
  list of installed files and modes (binary, both units, sysusers, desktop entry,
  icons, LICENSE, README); all builders install exactly it. rpm owns only
  `usr/share/{doc,licenses}/greencurve`, never shared system directories; the
  tar-based formats carry every directory as a member.
- **One lifecycle.** The deb maintainer scripts and rpm scriptlets embed
  `packaging/arch/greencurve.install` verbatim and add only a dispatcher for
  their argument scheme (dpkg `configure <old>` / `remove`; rpm `$1` counts),
  plus a `systemctl daemon-reload` after install/upgrade. Scripts are POSIX sh
  and best-effort (no `set -e`), like the pacman scriptlet.
- **No distro tooling needed.** deb (ar + `control.tar.xz` + `data.tar.xz`) and
  rpm (v4 lead, signature header, immutable main header, xz `newc` cpio with
  `./` names) are written with the standard library, byte-identical from Windows
  or Linux hosts. xz is used for deb/rpm because every supported dpkg/rpm reads
  it.
- **Read-back gates.** Each builder re-parses its output before writing the
  checksum. `rpm_header.parse_header()` enforces rpm's own header layout rules
  (region trailer last and covering every entry, increasing offsets, type
  alignment, registered tag types in the main header); `verify_rpm_package()`
  recomputes the SHA-1/SHA-256 header digests, MD5, sizes and the SHA-256
  payload digest and matches the cpio against the header file list.
- **Dependencies:** deb `libc6 (>= 2.27)`, rpm `glibc >= 2.27` plus `rpmlib()`
  feature requirements; 2.27 is the newest `GLIBC_` symbol version the Linux
  binary references (measured 2026-11-28; update `GLIBC_FLOOR` if the binary
  starts needing a newer one). Fedora and openSUSE rpms currently differ only in
  the `Distribution` tag; the profile table (`RPM_DISTROS`) is where a real
  divergence goes.
- **Real package-manager check** (`tools/linux_package_install_check.sh
  <old-dir> <new-dir>`, as root on Linux/WSL with rpm, dpkg and pacman): installs,
  upgrades and removes every x86_64 package inside a throwaway overlay of the
  host root, so maintainer scripts run for real (chrooted) and nothing persists.
  It checks registration, installed files, group creation, user enrollment
  (`GREENCURVE_USER`), `rpm -V`/`dpkg -V`, single-instance upgrade and clean
  removal. Bind mounts into the overlay are `rslave`: a shared rbind lets an
  unmount propagate to the host's `/dev`/`/sys` submounts (observed 2026-11-28;
  it broke the WSL instance until restarted). Passed 2026-11-28 with rpm 6.0.1,
  dpkg 1.23.11 and pacman 7.1.
- **Group creation invariant:** dpkg and rpm have no sysusers hook, so the
  shared scriptlet runs `systemd-sysusers greencurve.conf` and then re-checks
  `getent`; `groupadd -r` runs whenever the group is still missing, because
  sysusers can exit 0 without creating it (chroot, container, file not
  visible). The earlier `sysusers || groupadd` skipped the fallback on that exit
  status; the real dpkg chroot install exposed it. Pinned by
  `GroupEnrollmentTests` (stubbed `getent`/`systemd-sysusers`/`groupadd`).
- **Native distro container check** (`tools/linux_package_container_check.py`
  driving `tools/linux_package_container_inner.sh`): installs, upgrades and
  removes the packages with each distro's own front end (apt on Debian 12/13 and
  Ubuntu 22.04/24.04/26.04, dnf on Fedora 44/45, zypper on openSUSE Leap
  15.6/16.0 and Tumbleweed, pacman on Arch) in containers pinned by multi-arch
  index digest. The upgrade set is built on the fly as `<VERSION>.1`. CI runs it
  on every push (x64 in the `linux` job; arm64 natively in
  `linux-packages-arm64`, fed by an artifact because the pinned toolchains are
  x86_64-only; Arch has no arm64 image and is skipped there). The Arch image's
  `NoExtract` doc stripping is disabled inside the test so `pacman -Qkk` sees a
  stock install. Passed 11/11 locally with podman (unsigned and signed), and a
  signed-mode run fed unsigned rpms fails on dnf and zypper as intended.
- **rpm signing** (`tools/rpm_sign.py`): an OpenPGP v4 signature over the main
  header bytes in RPMSIGTAG_RSA (268; RPMSIGTAG_DSA 267 for non-RSA keys),
  SHA-256 or stronger only. The header already carries the payload digest, so
  this covers the payload. Each signature is checked with `gpgv` against
  `packaging/greencurve-packages.asc` before the package is accepted. rpm 6.0
  verified it (`Header OpenPGP V4 RSA/SHA256 signature ... OK`) and installed
  under its strict default policy. Local builds without
  `GREENCURVE_RPM_SIGNING_KEY` stay unsigned; `GREENCURVE_REQUIRE_RPM_SIGNATURE=1`
  turns a missing key into a build failure. On Windows, GnuPG for Windows is
  preferred over Git's MSYS gpg, which cannot use a native GNUPGHOME.
- **Release path:** one release step imports the signing key from a workflow
  secret into a throwaway GNUPGHOME, requires its fingerprint to equal the
  published key's, builds with signing required, runs the container check with
  `--signed` (rpm -K must pass, dnf forced to check local-file signatures,
  zypper without `--allow-unsigned-rpm`), and removes the key on exit. A
  missing secret fails the release. The public key is attested and attached to
  each release. `tools/distro_package_gates.py` pins all of this and refuses a
  committed key file containing private material.
- **Release key:** RSA 4096, no expiry (rpm 4.14 on Leap 15 needs RSA),
  fingerprint `3398 3571 B8BE 81C7 8BF3  286A C852 B47E 8D7D D9D7`, provisioned 2026-11-28; public half at
  `packaging/greencurve-packages.asc`, private half only as the release
  workflow secret plus an offline maintainer backup. A dry run of the release
  step with this key passed the signed container gate on all 11 distros.
  Rotation replaces the file and the secret in one change and must be announced
  in the release notes (users re-import).
- **Open questions / stale-risk:** the release gate
  install-tests x64 only; arm64 release bytes rely on the per-push arm64 CI
  job, which runs the same builder code. The CI jobs have not yet run on
  GitHub (no push since they were added). Image digests are deliberate pins:
  bump them when a distro release goes out of support.

### Arch package details

- Implemented in `tools/arch_package.py`, called from `build.py:package_release_archive` through `build_linux_distro_packages`.
  - Assembles all standard directories (`usr/bin`, `usr/lib/systemd/system`, `usr/lib/sysusers.d`, `usr/share/...`), file permissions (mode `0755` for binary and dirs, `0644` for unit/desktop/config files), metadata (`.PKGINFO`, `.BUILDINFO`, `.INSTALL`, and gzip-compressed `.MTREE`).
  - Supports zstandard compression directly on Windows and Linux via Python `zstandard` or system `zstd`, with fallback to `lzma`/`.pkg.tar.xz`.
  - Can be installed directly via `sudo pacman -U greencurve-<version>-1-arch-x86_64.pkg.tar.zst`.
  - **`.PKGINFO` key allowlist (2026-09-06)**: the generated metadata may only use keys pacman's install-time parser (`be_package.c parse_descfile`) accepts — `makepkgopt` was removed from .PKGINFO in pacman 5.0 and there was never an `install` key (the scriptlet is the `.INSTALL` tar member); both warned "unknown key ... in package description" on every install. `validate_pkginfo_keys()` now fails the build on any other key, self-tested from `security_gates.run_build_script_regression_tests()` with a source guard. No `xdata = pkgtype=pkg` is emitted either: valid per the PKGINFO v2 spec, but pacman < 6.1 would warn about it.

Arch Linux packaging template files are provided under `packaging/arch/`:
- `PKGBUILD`: Builds `greencurve` from source using `python build.py --target linux --arch <arch> --no-package`, installs binaries to `/usr/bin/greencurve`, and exports hicolor icons.
- `PKGBUILD.bin`: Packages official release tarballs (`greencurve-<ver>-linux-<arch>.tar.xz`) verified against exact sha256 checksums.
- `greencurve.service`: Hardened systemd daemon unit running `/usr/bin/greencurve --daemon` with sandboxing matching the internal installer (`ProtectSystem=full`, `ProtectHome=yes`, `NoNewPrivileges=yes`, `UMask=0077`, etc.).
- `greencurve-resume.service`: Standby-resume restore unit running `/usr/bin/greencurve --resume-restore`.
- `greencurve-boot-end.service`: Static unit the daemon unit requires; its stop at shutdown runs `/usr/bin/greencurve --boot-end-shutdown` (see "A boot that ended with settings applied").
- `greencurve.sysusers`: Declarative group registration for `systemd-sysusers`: `g greencurve -`.
- `greencurve.desktop`: Desktop launcher executing `greencurve --tui --from-desktop` with `Terminal=true` and `Icon=greencurve`.
- `greencurve.png`: 256x256 high-resolution application icon rendered deterministically by `tools/icon_render.py`.
- `greencurve.install`: Scriptlet with automatic user detection (`$SUDO_USER`, `logname`) and group enrollment into `greencurve`, instructions to enable both `greencurve.service` and `greencurve-resume.service`, desktop entry notification, `post_upgrade` automatic service restart, and `pre_remove` clean daemon shutdown.
- `README.md`: Step-by-step instructions for `makepkg -si`.

IPC: Unix socket `/run/greencurve/greencurve.sock`. The daemon creates it under
`umask(0077)`, then changes and proves the **filesystem pathname created by
`bind()`** is a root-owned socket with `root:greencurve` mode `0660`; if the
group is absent it deliberately proves root-only `0600`. The socket descriptor
names a separate sockfs inode and is never used as proof of pathname access.
Path operations are relative to an already-proven root-owned mode-`0755`
runtime-directory descriptor. Ownership/mode/type failures abort startup, and
systemd uses matching `UMask=0077` plus `RuntimeDirectoryMode=0755`. The binary
`ServiceRequest`/`ServiceResponse` protocol
from `service_protocol.h` is version 18 on both ends. The fixed eight-byte
magic/version prefix is read before the version-specific body, so an upgraded
client diagnoses an old daemon precisely instead of reporting its short reply
as generic I/O failure. The daemon supplies its version, build, protocol, PID,
a nonzero per-process service instance, and monotonic revisions/generation in
the complete response envelope. The snapshot publisher stamps adapter
identity, active intent, curve topology, applied controls, fan telemetry, and
typed GPU health atomically. `READY` requires a complete fresh VF/control
snapshot; `DEGRADED` can advertise independently safe mutation domains.
Protocol v14 marks every scalar GPU/memory/power/fan readback valid or
unavailable explicitly; a failed read is never filled from configured intent.
Successful partial applies replace their requested domain atomically while
preserving durable intent in every unrequested domain.
The transaction's first phase is `LINUX_MUTATION_LOCK_CEILING` (F-APPLY-CEILING,
added 2026-09-13): when the request declares a lock target, that target is armed
as an NVML locked-clock ceiling *before* anything that can raise a clock, and
`LINUX_MUTATION_RESET_BASELINE` no longer releases the locked clocks it is
supposed to be running under. The previous order — reset (which released the
pin outright), offsets, curve, then lock — left the newly raised curve uncapped
between the curve and lock phases, which is the Windows-measured TDR shape
documented in `llm-wiki/gpu-backend.md`. Arming is best-effort and never fails
the apply; rollback releases a clamp the transaction armed. See
`source/linux_apply_ceiling.h` and `source/apply_clock_ceiling_policy.h`.
For a VF-domain replacement, the hardware transaction is built from the
post-merge committed intent. Any point owned by the previous curve intent but
not by the replacement is included as an explicit zero-offset write in the
same rollback-capable curve phase; durable intent can therefore never forget a
sparse point while its old offset remains active and untracked.
On a multi-GPU system the backend may use adapter 0 for read-only telemetry,
but it does not publish `ADAPTER_IDENTITY` or `READY` until an exact write
target has been selected. The daemon currently owns one selected backend and
one active desired intent. A request cannot switch that backend to another GPU
while intent is active; the user must Reset the owning GPU first. The fan
worker independently checks that the active-intent identity still matches the
selected backend before any reassertion write.
The installer deliberately creates the group but does **not** add the invoking
account: an administrator must grant non-root control explicitly with
`sudo usermod -aG greencurve "$USER"`, then the user must sign out/in (or run
`newgrp greencurve`) before the new membership is effective. Client connection
errors distinguish this permission-denied state from an unavailable daemon.
Peer creds logged via `SO_PEERCRED`; every request clamped by
`validate_desired_settings_for_ipc()`. Socket I/O is nonblocking and bounded by
an **absolute deadline derived per role** in `linux_daemon_deadline_policy.h`
(see "Request deadlines" below): one deadline spans a whole exchange rather than
each transfer, the daemon keeps a small per-peer stall bound, and a client waits
for an answer as long as the daemon is allowed to take producing one.
APPLY/RESET carry a nonzero 64-bit operation ID; the latest 16 outcomes are
deduplicated and queryable, so a client timeout queries the original operation
instead of issuing another hardware write. The
latest correlation is checksummed and atomically persisted to
`/var/lib/greencurve/operation.bin` (record v2); a restart changes an
in-progress result to `OUTCOME_UNKNOWN`. That record carries the answer's
`ServiceOutcomeSeverity` alongside its status, because a
deduplicated retry is answered *from* it and must not report the original
outcome as cleaner than it was; a v1 file fails its version check and is
discarded, which is the pre-existing "no valid persisted result" path. The
severity itself is derived once, at the end of `handle_request()`, by
`service_response_resolve_outcome_severity()` — the daemon's counterpart of the
Windows write-out stamp — so no command handler can forget it. **The Linux
hardware mutation backend has no partial-verify WARNING class**: it is
transactional, so a phase either commits or the whole apply rolls back. Linux
does produce one non-hardware warning when an explicit Apply/Reset commits but
its separate automatic-restore guard cannot be durably re-armed. The Windows
apply backend remains the only producer of partial-verify warnings (see
windows-architecture.md). Committed intent is persisted to
`/var/lib/greencurve/active.bin` as a root-owned, checksummed schema record with
state, size, exact GPU identity, operation correlation, and desired settings.
The current reader accepts the previous schema. Writes use same-directory
temp + file fsync + atomic rename + directory fsync. `prepared`, corrupt, legacy,
uncertain, or GPU-mismatched records never trigger startup writes; only an exact
`active` record can replay. Reset removes the record only after every reset
phase succeeds, and its in-memory merge clears prior curve/VF ownership before
preserving unrelated power/fan domains or adding points from a downstream
request.

The unit is `Type=notify`. Without linking libsystemd, the daemon sends
`READY=1` to `NOTIFY_SOCKET` only after persisted-state replay and successful
socket listening. Installation treats group and `daemon-reload` failures as
fatal, runs `systemctl enable` followed by unconditional `systemctl restart`,
then requires `is-active`, exact `root:greencurve 0660` metadata on the real
socket pathname, and an exact version/build/protocol ping. GPU degradation is
reported as a warning, not an installation failure. Permission
diagnostics show the actual socket owner/group/mode and whether the process has
the supplementary `greencurve` group; peer-credential logs correctly label the
reported GID as the primary GID.

## Stored-unit migration (Linux VRAM offset, 2026-09-07)

Pre-parity builds stored `mem_offset_mhz` in NVML effective MHz (2x display);
the parity fix reinterpreted the field as display MHz, so a stored +2500 would
apply as +5000 effective without conversion. `source/linux_profile_mem_migration.h`
halves every stored value under `[profile1..5]` + legacy `[controls]` exactly
once, stamped by `[meta] linux_mem_migrated`:

- Marker absent = pre-fix effective units (safe: the parity fix shipped
  unreleased after 0.25.0). Marker present = strict no-op, an already-display
  bank can never be halved twice.
- Runs in all three INI load paths AND in `save_profile_to_config_path()`
  before that save stamps the marker — a save must not declare other slots
  display-unit while they still hold effective values. The pure function of
  the file contents makes a failed rewrite fail open (same conversion retried
  next load, same result). A doc without any profile section is untouched
  (loads never fabricate a config).
- Hand-edited unparseable values are left for the load path's strict parse to
  report; the marker still stamps.
- Daemon records migrate in `linux_daemon_state.{h,cpp}`. The unit conversion
  is now a step INSIDE the schema widening rather than an in-place version
  bump, because 0.26.0 changed the record layouts as well — see
  [persistence-schema](persistence-schema.md) for the size-selects-layout rule
  and the current version numbers (`active.bin` v4, `startup.bin` v3). What has
  not changed: a stored checksum is validated over the stored bytes before
  anything mutates, versions at or below `*_PRE_DISPLAY_MEM_UNITS_VERSION`
  are halved exactly once, startup records rewrite eagerly after migration
  (fail-open dlog), and committed state records stay read-only on load (the
  next state transition rewrites them).
- Windows profile code must never read or stamp the marker (gate-enforced);
  the marker lives in `[meta]` rather than a shared-format bump.
- Coverage: F-MEM-MIGRATION returns 5000-5017 in `tests/regression_main.cpp`,
  continued by F-PERSIST-SCHEMA 5018-5057 in
  `run_persistence_schema_tests()`; source gates in
  `tools/linux_gates.py::check_mem_offset_migration` and
  `tools/persistence_gates.py`.

## Source files

| File | Responsibility |
|------|---------------|
| `source/gpu_core.h` | Platform-neutral data model: NVML `nvmlPciInfo_t` matches the real driver ABI (`busIdLegacy[16]` first, `busId[32]` at offset 36) with `offsetof` asserts, plus `nvml_pci_bus_id_text()` and `nvml_resolve_pci_info()`. Also: NVAPI IDs/struct layouts, NVML typedefs, `VfBackendSpec`, `DesiredSettings` + IPC validator, `ServiceRequest/Response`, `NvmlApi`. Shared with Windows. |
| `source/vf_backends.{h,cpp}` | The six per-family `VfBackendSpec` tables + `vf_backend_for_architecture()`. Shared with Windows (one copy). |
| `source/platform.{h}` / `platform_posix.cpp` | OS shim: `pl_lib_open/sym/close`, `pl_open_driver_library` (NvAPI/NVML sonames), `pl_sleep_ms`, atomics, mutex, threads, `gc_*` bounded strings, `pl_run_capture` (POSIX-only since 2026-09-23; Windows has no subprocess capture). |
| `source/win32_compat.h` | Linux opaque stand-ins for the Win32 types in shared headers (so `app_shared.h`/`AppData` compile on Linux). |
| `source/linux_backend.{h,cpp}`, `source/linux_driver_context.{h,cpp}`, `source/linux_backend_nvml_write.cpp`, `source/linux_backend_discovery.cpp`, `source/linux_backend_mutation.cpp`, `source/linux_gpu_binding_policy.h`, `source/linux_architecture_policy.h`, `source/linux_vf_validation.h`, `source/linux_backend_vf_read.h`, `source/linux_vf_layout_summary.h`, `source/linux_curve_targets.h` | Stable NVML/NvAPI PCI discovery and same-PCI recovery, architecture retention/fallback, atomic VF validation/publication with a per-read layout summary, pure curve-target composition, and transactional mutation. |
| `source/linux_daemon.{h,cpp}`, `source/linux_daemon_transport.cpp`, `source/linux_daemon_identity.cpp`, `source/linux_daemon_snapshot_runtime.cpp`, `source/linux_mutation_authority.h`, `source/linux_operation_runtime.h`, `source/linux_fan_runtime.h`, `source/linux_socket_permissions.h`, `source/linux_socket_path_permissions.h` | Root daemon socket/dispatch/header-first transport, coherent health/state publication, domain-scoped mutation authority, bounded operation deduplication/query, interruptible fan runtime, and fail-closed filesystem-socket permission configuration/verification. |
| `source/linux_auto_restore_policy.h`, `source/linux_auto_restore_runtime.h` | The pure crash-loop/lockout rule and the single unattended-write path (guard, backend re-preparation, shared reset-to-stock request builder, resume handler). Both boot-apply modes and the resume restore go through the runtime; nothing else may call `linux_backend_apply()` for an automatic write. |
| `source/linux_boot_end_policy.h`, `source/linux_boot_end_runtime.h`, `source/linux_daemon_boot_end_store.cpp` | The cross-boot pause: the pure record/decision and shutdown plan, the daemon's three hooks (start check with arm, pre-write, Reset), and the record's I/O plus the `--boot-end-shutdown` verb run by `greencurve-boot-end.service` (an included `.cpp` shard of `linux_daemon_state.cpp`, which owns the private atomic-store helpers). See "A boot that ended with settings applied". |
| `source/linux_standby_fan_stash_policy.h`, `source/linux_standby_fan_stash.h` | The suspend window (kernel suspended-time offset since the last resume restore) and the intent a fan runtime lockout inside it keeps for one resume replay, with only that lockout's uncertainty waived. See "A fan lockout between suspend and the resume restore". |
| `source/linux_daemon_client.h` | The client half's shared machinery — which adapter a response is authoritative about, and how a request is built, sent, and its outcome recovered after a transport failure. Split out of `linux_daemon.cpp` for the source-size ratchet. |
| `source/linux_daemon_client_verbs.cpp` | The individual client request verbs (`linux_daemon_apply/reset/resume_restore/..._checked`, `get_state`, `get_state_ex`, `resolve_write_target`), each deciding what its request must be attached to before it is sent. Split out of `linux_daemon.cpp` along the seam the file already had: unprivileged client code before the include site, root GPU ownership after it. An included `.cpp` rather than a header because the definitions are externally linked, the same rule `linux_startup_policy.h` follows. |
| `source/linux_daemon_deadline_policy.h` | **The ONE place Linux client deadlines and daemon bounds are written down** (F-DAEMON-DEADLINE). Per-role budgets, the four command classes, the derived response deadlines with `static_assert`s, the recovery-retry and connect-reachability rules. The Linux counterpart of `service_request_deadline_policy.h`, and it reuses that header's `service_phase_remaining_ms()` rather than reimplementing the phase/total arithmetic. |
| `source/linux_tui_mutation_actions.cpp` | TUI Apply/Reset, startup snapshot sync after profile writes, and live exports. Included by `linux_tui_actions.cpp`. An Apply/Reset whose outcome could not be read back is reported as unknown. |
| `source/linux_tui_startup_actions.cpp` | Reads the saved slots when the startup picker opens and binds the explicit selection. Included by `linux_tui_actions.cpp`. |
| `source/linux_daemon_lifecycle.h`, `source/linux_daemon_serve.h` | Daemon run state, monotonic fan wake condition, async-signal-safe SIGTERM/SIGINT stop handling, listener construction, the poll-driven shutdown-aware accept loop with classified `accept()` failures, and the shutdown fan handback. Included by `linux_daemon.cpp`; guards address them as one logical surface via `require_text_in_surface`. |
| `source/linux_service_install.cpp`, `source/linux_service_install_policy.h`, `source/linux_systemd_notify.cpp` | Protected binary staging, injected deterministic systemd sequencing/verification, and dependency-free readiness notification. |
| `source/linux_daemon_state.{h,cpp}` | Backward-readable checksummed active-state and operation-result records with root-owned atomic persistence. |
| `source/linux_gpu_selection.h` | Pure exact-BDF plus PCI device/subsystem matching, ambiguity rejection, active-intent ownership, and explicit first-selection policy. |
| `source/linux_gpu.{h,cpp}` | `--probe` driver report (NvAPI+NVML enumeration, family, VF read, OC offset range). |
| `source/linux_main.cpp`, `source/linux_cli_options.cpp`, `source/linux_live_output.cpp`, `source/intent_readback_status.h` | CLI dispatch/role selection, argument/help parsing, complete live VF text/JSON export, and the pure configured-intent versus hardware-readback comparison. |
| `source/linux_debug_log.{h,cpp}` | File-backed debug log for every role. Path resolution and the enable rule are pure inline functions; the sink owns the descriptor, rotation, and the session banner. |
| `source/linux_terminal_policy.h`, `source/linux_terminal_launch.{h,cpp}` | Pure terminal-emulator selection table plus the POSIX relaunch used when the binary is started from a graphical file manager. |
| `source/linux_startup_policy.h` | Daemon-side boot-policy handlers, startup write, and once-per-start record load. Client request implementations live in `linux_daemon_transport.cpp` so externally linked functions are not defined in a header. |
| `source/service_protocol_validation.h` | Envelope/response trust-boundary validation, split out of `service_protocol.h` purely for the source-size ratchet and included from it. |
| `source/linux_port*.cpp` | Config/profile INI. Now use the shared `gpu_core.h` `DesiredSettings`. |
| `source/linux_port_internal.h` | Shared INI model plus byte/section/entry limits so malformed input is rejected rather than expanded without bound. |
| `source/linux_tui.cpp`, `source/linux_tui_render.cpp`, `source/linux_tui_actions.cpp` | Parent terminal supervisor plus raw input/diff renderer, spatial keyboard focus, numeric editing, live refresh, and profile/tools actions. Reconnect-safe Apply/Reset, the boot-policy cycle and the live exports moved to `linux_tui_mutation_actions.cpp` (2026-09-12, source-size ratchet). |
| `source/linux_tui_authority_runtime.cpp`, `source/linux_tui_refresh.cpp`, `source/linux_tui_authority.h`, `source/linux_tui_diagnostic_policy.h` | Domain-aware draft attachment, offline/degraded/recovering/ready authority, health remediation, and first-error preservation. |
| `source/linux_tui_layout*.{h,cpp}` | Pure POSIX-free cell-grid layout split across shared, VF, and fan/profile shards. The same grid owns paint cells and non-overlapping hitboxes at compact/medium/wide breakpoints. Included directly by the `build.py` regression harness. |

## NvAPI Linux specifics (handled)

- **Probe telemetry commands (2026-10-28).** `linux_main.cpp` requests
  `POWER,CLOCK,PERFORMANCE` from `nvidia-smi -q -d` and obtains fan speed
  separately with `--query-gpu=name,fan.speed --format=csv`. `FAN` is not an
  accepted display category. The prior command reproduces a parser failure;
  both corrected read-only commands were checked with the installed CLI.
  This command correction needs no duplicate unit test: verification invokes
  the real parser, while VF read behavior has an executing regression fixture.

- **Driver-pinned placeholder entries (2026-09-23).** The Linux VF writer
  (`apply_curve_offsets_verified()` in `linux_backend.cpp`) now shares the
  Windows rule `vf_offset_zero_readback_is_benign()`: a point below
  `VF_PLACEHOLDER_MAX_FREQ_MHz` that was asked for a positive offset and reads back
  exactly 0 is accepted as non-offsettable instead of being rewritten for every
  remaining pass (~1 s each) and failing the phase. On the RTX 5070 the Windows
  placeholder (ci=127) lies outside the Linux graphics domain (see below), so
  whether any Linux entry actually triggers this is **unverified**; the rule is
  a no-op for any point the driver does move.

- **The status table concatenates EVERY clock domain**, not just the graphics
  curve, and domains are not padded to a fixed stride. Reading a fixed
  `VF_NUM_POINTS` window therefore runs past the graphics curve into foreign
  domains, whose points break the ordered-voltage invariant and used to fail
  the entire snapshot closed (no VF read, no writes at all).
  `linux_vf_graphics_domain_length()` in `linux_vf_validation.h` takes the
  leading non-decreasing-voltage run as the graphics curve; everything past it
  is zeroed, so validation and `apply_curve_offsets_verified()` both skip it.
  Verified on an RTX 5070, driver 610.43.03:

  | Entries | Domain | Values |
  |---|---|---|
  | 0..126 | graphics (127 points) | 180 MHz @ 450 mV .. 3187 MHz @ 1240 mV |
  | 127 | second domain | 405 MHz @ 540 mV |
  | 128 | third domain | 810 MHz @ 560 mV |
  | 129..131 | memory | 7001 / 13801 / 14001 MHz (GDDR7 28 Gbps) |

  VF-info and VF-status V1 have no clock-count field. The info word at `0x14`
  belongs to the active-point mask; the observed value 15 selects points
  128..131 rather than counting domains. Lower mask bits were all-ones and
  did **not** discriminate the boundary,
  and the trailing per-entry dword is not a domain terminator either (it is set
  on entries 126/127/128 but clear on 131, the last memory point).

- **Pascal VF-info validation (2026-10-28).** A valid point mask can have
  zero at `0x14`. `linux_backend_vf_read.h` and the probe validate the mask
  without inventing a clock count, and status requests leave reserved header
  words zero. The full atomic reader runs against a fake Pascal driver in
  `tests/linux_vf_read_tests.cpp` (7680-7697); invalid versions, masks, points,
  offsets and incomplete reads still refuse publication. A later hardware
  report confirms successful Pascal VF reads. See [GPU backend](gpu-backend.md#vf-info-point-mask-layout-verified-2026-10-28).

- **Pascal VF units (2026-10-29).** Graphics status and control use scale 2
  at the driver boundary; cached values and targets use physical kHz. Other
  families retain scale 1, and foreign domains/NVML scalar offsets are not
  rescaled. The console probe, report and self-test identify the scale.
  `linux_backend_vf_write.h` executes with fake driver dependencies in
  `tests/linux_vf_write_tests.cpp`; normalized readback never overwrites a raw
  control block. See [GPU backend](gpu-backend.md#vf-graphics-frequency-units-verified-2026-10-29)
  for invariants. Correct physical frequencies and VF edits are now reported
  working on GP102 with driver 580.196.07; advanced domains remain unverified.

- **Per-request daemon lines summarized (2026-12-01).** Every client request
  is one socket connection, and every state read naming a GPU re-selects it,
  so an open TUI (1 Hz poll) logged `daemon: connection from pid=...` and
  `linux_backend: restore identity uuid=fallback` once per second each. The
  peer line now goes through a per-peer table owned by the accept loop
  (`linux_daemon_peer_log.h`: first connection in full, `steady`/`idle`/
  `evicted`/`final` summaries with connection gaps); the routine re-selection
  without a stored UUID goes through a per-binding steady-state tracker
  (`LinuxGpuState::reselectLog`, `linux_backend_reselect_log.h`), whose pending
  count `linux_backend_shutdown()` reports as `final` before it clears the
  binding (rebind, re-init, daemon exit; 2026-12-11). The old
  `uuid=fallback` there only meant "the request carried no UUID", not a failed
  identity check. Restores with a stored UUID keep logging every time as
  `restore identity uuid=<verdict> stored=1 observed=<0|1>`. Table in
  [debug tools](debug-tools.md#steady-state-summaries-and-verbose-mode-added-2026-10-17);
  tests `14900-14921`; gates in `check_debug_log()` (`tools/linux_gates.py`).

- **ClkDomains refusals logged once (2026-10-29).** Every daemon state read
  refreshes XBAR/SYS/VIDEO through `linux_xbar_refresh()`. Pascal answers the
  V2 ClkDomains request without the pinned entry markers, so the journal used
  to repeat `xbar_read: pinned schema ... did not match` on every read. The
  refresh now reads silently and logs through a per-GPU steady-state tracker
  (`LinuxGpuState::xbarReadLog`, invalidated on rebind): first refusal and
  every change in full, repeats as `unchanged refusal repeated n=...` per
  10 minutes, and the first clean read reports the unlogged count. The read
  and the capability outcome are unchanged. See
  [debug tools](debug-tools.md#steady-state-summaries-and-verbose-mode-added-2026-10-17).

- **VF layout diagnostics (2026-10-28).** A refused snapshot publishes zero
  points and one reason, which cannot show how a new family's table is shaped.
  Every atomic read now records `LinuxVfLayoutSummary`
  (`linux_vf_layout_summary.h`): mask bit count and extent, raw populated
  points before the graphics-run trim, the kept run's first/last point,
  populated points outside the mask, and the first dropped point. It is reset
  per read and kept when validation refuses. The probe report (`- VF layout:`),
  `--self-test` (`VF layout`) and the health-transition debug log print one
  line such as `mask=83[0..82] status=83 graphics=80[0..79]
  600MHz@650mV..1785MHz@1045mV unmasked=0 dropped=3[first 80=405MHz@540mV]`;
  `status=not-read` marks a refusal before the status table. The console probe
  reports the peak of the graphics run instead of the last point in the window.
  Open question: a populated foreign point with zero voltage does not end the
  run (cases 7701-7702), so such a table is refused; behavior is unchanged
  until a real table shows it.

- **Error codes are negative** on Linux (`-1` generic, `-9`
  INCOMPATIBLE_STRUCT_VERSION) vs Windows `0x8000xxxx`. Success is `0` both;
  `linux_backend.cpp` uses `nvapi_ok(s) = (s == 0)`.
- **Single-bit-mask** per `SetControl` call — `apply_curve_offsets_verified`
  builds a per-point write mask and the verify loop converges via repeated
  single-changed-point passes.
- Version field `(ver << 16) | size`; NvAPI/NVML write the same VF state (single
  writer discipline kept).
- **Modern NVML clock offsets always target P0.** `nvmlDeviceGet/SetClockOffsets`
  is P-state-scoped, while Green Curve exposes one configured value per domain.
  Reading/writing whichever transient state was current could succeed at idle
  P8 while leaving performance P0 unchanged. Both platforms now read, write,
  verify, and roll back P0; Linux snapshot/range capture prefers the modern API
  and falls back to the deprecated global getters only for older drivers.
  Offset apply logs domain, P-state, request, API, and readback.
- **Advanced XBAR/SYS/VIDEO clocks use the shared version-keyed NvAPI
  ClkDomains transaction.** Linux resolves the same GET/SET/measure query IDs,
  reads a fresh complete control block, changes only owned fields, requires
  exact offset readback, and carries the preimage values in the rollback
  snapshot. Unknown response schemas remain fail-closed and their diagnostic
  is latched until a driver/GPU rebind instead of flooding the 1 Hz telemetry
  path. The daemon publishes all three support/readback/live-clock fields, and
  its Reset includes only advanced domains whose exact readback and writable
  surface are both proven. A readable-but-unwritable or unknown optional
  schema cannot make core Reset fail.
- `linux_backend_curve_build.h` selects exact authoring compilation or the legacy
  `linux_curve_targets.h` composition before any write.
  Explicit point targets win at those points; selective GPU offset covers the
  remaining eligible populated pre-lock points; exclusion counts populated
  points rather than sparse array indices; flatten/hard-lock owns the tail.
  A replacement also compares the previous and committed ownership masks and
  adds zero-offset cleanup targets for points owned only by the previous mask.
  The backend logs the cleanup-point count, and rollback restores the complete
  pre-transaction curve snapshot if any phase fails.
  NVML pinning happens only after the curve commit. A global NVML offset is used
  only when the requested result is truly global; selective/explicit/lock
  compositions use the curve path and region-aware readback verification, and
  zero an NVML offset left by an earlier global apply in the same transaction
  (then rebuild the curve targets from a fresh readback); see
  clock-transition-audit.md.
- Unrecognized GPU families keep the best-effort VF backend and write support by
  default. A failed transaction rolls back instead of globally disabling this
  fallback.
- Multi-GPU matching requires a unique compatible PCI match. Exactly one NVML
  GPU and one NvAPI handle can use an explicitly logged sole-handle fallback
  when identifiers do not conflict, even if reported bus/slot values differ.
  Device matching recognizes the NVIDIA vendor/device pair in either 16-bit
  word order or a device-only form, and accepts either NvAPI's internal or
  external PCI device ID as corroboration; subsystem matching recognizes
  compatible full, swapped-word, or 16-bit forms. Genuine conflicts remain
  fail-closed and publish both APIs' raw IDs plus the conflicting component.
- NvAPI architecture is queried once and retained. A failed query falls back to
  NVML's documented Pascal/Turing/Ampere/Ada/Blackwell architecture values or a
  same-PCI cached backend; architecture alone never authorizes a write.
- VF refresh reads info, status, and control tables into temporary storage,
  records all driver statuses, validates versions/masks/counts/ranges/ordered
  voltage topology, and commits only a complete result. Live frequencies need
  not be monotonic. A failed refresh invalidates freshness and performs one
  immediate read-only same-PCI re-enumeration/rebind/re-read, with no sleeps.

## Fan runtime

- `fan_runtime_policy.h` is the platform-neutral reducer for current
  temperature, prior percentage, hysteresis, configured curve, and next action.
- Apply interpolates and writes the initial percentage from the current
  temperature; it does not use a fixed fallback percentage.
- The daemon worker waits interruptibly for `pollIntervalMs` and wakes
  immediately on new desired state, reset, shutdown, or repeated NVML failure.
  Rising demand applies immediately; hysteresis holds only a downward
  transition until its threshold. Repeated failures return the fan to automatic
  control and mark the runtime outcome uncertain.
- The wait deadline is `CLOCK_MONOTONIC`, and `g_fanWakeCondition` is created
  with `pthread_condattr_setclock(CLOCK_MONOTONIC)`. `PTHREAD_COND_INITIALIZER`
  implies the realtime clock, under which a backwards wall-clock step stalled
  re-assertion for the size of the step while a manual duty stayed pinned.
- Failed **temperature reads** escalate on the same ladder as failed fan
  writes, through the shared `fan_runtime_observe_result()` reducer. The old
  worker skipped its entire body when `nvmlDeviceGetTemperature` failed, so a
  persistent telemetry fault pinned the fan silently and forever.
- If the driver refuses the automatic-control handback, the worker forces
  `FAN_RUNTIME_EMERGENCY_PERCENT` (100%), matching Windows.
- **Crash handback (2026-09-23, `source/linux_fan_ownership.h`).** The shutdown
  handback only runs on an orderly exit; a SIGSEGV/SIGKILL/OOM kill left the
  fan at its last manual duty, and with startup policy `none` (or a guard
  lockout / failed replay) nothing ever took it back. `fan-owned.bin` is
  written before any write whose committed intent takes manual fan control
  (explicit apply and the unattended-write path; fail closed) and retired after
  a confirmed shutdown handback, a committed Reset, or a committed intent that
  leaves the fan to the driver. At start, before the startup policy and the fan
  worker, a same-boot marker is handed back once (auto, 100% if refused).
  Marker v2 records adapter/location-role/optional UUID and resolves that
  target before any write; unresolved targets retain the marker and latch
  handback-incomplete. Frozen v1 records bind only a sole resolved adapter.
  See `fan-control.md`, "Crash handback target" (2026-10-27). The
  in-flight flag stops a handback that kills the daemon from looping under
  `Restart=always`. Clocks are left alone, exactly as the graceful stop leaves
  them. Log prefix `daemon fan ownership:`. Unverified on hardware.
- **The write is verified against `nvmlDeviceGetTargetFanSpeed` (intent), never
  against `nvmlDeviceGetFanSpeed_v2` (measured).** The measured value reads 0
  while a zero-RPM fan stop holds, so the old equality gate failed every
  accepted write and rolled the whole apply back — manual fan control simply did
  not work on Linux until 2026-07-27. See `fan-control.md` for the driver dump
  and the shared `fan_manual_write_confirmed()` contract.
- The requested duty is clamped into `nvmlDeviceGetMinMaxFanSpeed`'s range
  before the write (30..100 on an RTX 5070), because the driver clamps it
  anyway and then reports the clamped intent.
- Write-outcome and duty-range logging is transition-gated on the *effective*
  duty; curve mode re-asserts every poll interval and would otherwise emit a
  journal line per poll.

## Daemon lifecycle and serve loop

- Per-GPU controller (2026-11-25, `source/linux_gpu_controller.h`): everything
  the daemon knows or owns about its GPU (bound backend, committed intent and
  target, uncertainty, operation tracker, startup policy, auto-restore guard
  and failure, fan ownership/fault/failure count, GPU generation) is one
  `LinuxGpuController`. `daemon_run_owned()` owns the single instance and
  passes it as `LinuxGpuController& ctl` to the serve loop, request handlers,
  boot/resume and restore paths; the fan worker receives it as its thread
  argument; `LinuxOperationRequestGuard` takes the controller's tracker.
  Process-wide state stays outside: `g_driver`, `g_lock`, the fan wake signal,
  `g_daemonFanFaultSerial` (kept process-wide so client `GcFanFaultObserver`
  deduplication on `(serial, kind)` stays distinct across future multi-GPU
  controllers), the shutdown pipe, socket admission and the service
  identity/revision. `LinuxGpuController` gives every member an explicit default
  initializer, and `linux_gpu_controller_init()` placement-news directly from
  those NSDMI defaults at daemon boot only (no stack temporary, no duplicated
  default assignments). `check_gpu_controller()` in `tools/linux_gates.py`
  forbids file-scope per-GPU statics, the 21 retired global names and
  `thread_local` (outside comments, with string-literal-aware comment stripping)
  across the daemon amalgamation and requires exactly one
  `static LinuxGpuController controller;` (or `= {}`) instance in
  `daemon_run_owned()`. The daemon still binds one GPU and keeps the
  single-owner switch guard; nothing on disk or on the wire changed. The fan
  worker's command generation (`fanWakeGeneration`) is per controller: it resets
  curve hysteresis and is the stall detector's command identity, so another
  GPU's wake must not restart a stall window; the wake mutex/condition and
  shutdown broadcast stay process-wide. The gate allowlists the daemon's 16
  process-wide file-scope variables and rejects any other (static or not), any
  global or function-local static of a per-GPU type (value or pointer) other
  than that one controller instance in `linux_daemon.cpp`, and the retired
  names. Namespaces (named or anonymous, outside comments) are rejected too:
  they would hide state from the column-0 checks, and the daemon files use none.
  Two-controller isolation: `tests/linux_fan_ownership_tests.cpp` `14230-14233`
  (distinct adapters) and `tests/fan_runtime_followup_tests.cpp` `14234`,
  `14250`. `tests/linux_daemon_commit_rollback_tests.cpp` (`14260-14270`)
  compiles the production `linux_daemon.cpp` over fake backend, persistence
  and log functions and drives `handle_request()`: a failed durable commit
  after a successful Apply, Reset or `SERVICE_CMD_RESUME_RESTORE` rolls back
  once with the very transaction the mutation recorded its clamp in (every field
  the rollback reads arrives intact); a successful commit never rolls back.
  Deferred follow-up: `tools/linux_gates.py` and `tools/apply_ceiling_gates.py`
  exceed the `AGENTS.md` 600-800 line file-size guideline; splitting them is
  deferred until after the multi-GPU step 3-4 series lands to avoid rebase
  churn.
- `linux_daemon_lock_instance()` locks the protected persistent state directory
  before GPU initialization, replay or socket setup. The descriptor stays open
  through fan and socket teardown, independently of systemd's runtime directory.
- Worker, listener and readiness failures share the orderly fan handback before
  the backend unloads. If Auto cannot be confirmed, teardown uses emergency
  cooling and leaves the durable fan ownership record available for recovery.
- `linux_daemon_lifecycle.h` installs `SIGTERM`/`SIGINT` handlers that set
  `g_running` and poke a self-pipe; `SIGHUP` is ignored. Before this the daemon
  had no handlers at all, so `systemctl stop` killed it at default disposition
  and the teardown block — worker join, socket unlink, NVML shutdown, and the
  fan handback — was unreachable code.
- `linux_daemon_serve.h` owns listener construction, the accept loop, and
  `daemon_release_fan_to_driver()`. The loop `poll()`s the listener together
  with the shutdown self-pipe, so shutdown is event-driven with no timeout and
  a peer that connects without sending cannot hold the loop before `accept()`.
- `accept()` failures are classified by `daemon_accept_disposition()` in
  `linux_daemon_transport_policy.h`:
  - retry — `EINTR`, `ECONNABORTED`, `EAGAIN`, `EPROTO`, `ENOBUFS`, `ENOMEM`, `EPERM`
  - reclaim — `EMFILE`/`ENFILE`, handled with a reserved `/dev/null` descriptor
    that is closed, used to drain one pending connection, then reopened (no
    sleeps, no spinning)
  - fatal — everything else, which exits **non-zero**
- The non-zero exit matters: the unit restarts on a failed exit. The old loop
  treated every non-`EINTR` errno as fatal *and* returned 0, so a transient
  condition permanently removed GPU control with systemd declining to restart.
- **Failing to start the fan worker is fatal** (2026-07-31). `pl_thread_start`
  failure used to be recorded in a `fanThreadOk` flag and otherwise ignored, so
  the daemon served happily while a curve or fixed duty was written once and
  never re-asserted — the driver takes the fan back at the next opportunity and
  nothing says so. Windows stops startup when its lifecycle worker cannot be
  created; this now matches, and the non-zero exit lets `Restart=` try again.
- The accept loop grows a `poll()` timeout **only** when systemd asked for a
  watchdog (`linux_systemd_watchdog_interval_ms()` returns 0 otherwise, and the
  timeout stays `-1`). Every wakeup pings, not just the timeout branch: a busy
  daemon would otherwise never reach that branch and would be killed for doing
  its job.

## Explicit state-read retry flag (verified 2026-10-29)

Source anchors: `source/service_protocol.h`, `source/service_protocol_validation.h`,
`source/linux_daemon_client_verbs.cpp`, `source/linux_daemon.cpp`,
`tests/linux_read_request_tests.cpp`.

The interactive bit on snapshot/telemetry requests permits an explicit
unavailable-backend discovery retry. The shared validator accepts that bit only
on those state reads and Apply; state reads still reject mutation fields and
shared-slot flags. The client flag builder emits zero for all other verbs.
Previously the generic read-only validation branch rejected the very flag that
explicit Refresh sent. The daemon includes the validator's fixed rejection
reason in the reply and debug log. Cases 7710-7716 cover this boundary together
with the client builder; TUI case 7630 covers the explicit/automatic decision.

## Request deadlines (F-DAEMON-DEADLINE, 2026-09-12)

`source/linux_daemon_deadline_policy.h` is canonical; this is the summary.

**What was wrong.** `linux_daemon_transport.cpp` used ONE literal,
`GC_DAEMON_IO_TIMEOUT_MS 2000`, for four roles that ask different questions: the
daemon reading a request, the daemon writing a response, the client writing a
request, and **the client waiting for the daemon to compute an answer**. Only
the first two are stall questions a small fixed number answers correctly. For a
mutation the fourth was an order of magnitude short — Windows gives the same
operation 20000 ms (`SERVICE_APPLY_CLIENT_TIMEOUT_MS`) for strictly *less* work,
while the Linux APPLY handler additionally performs up to four `fsync`-ed record
writes inline and a second full hardware pass on the rollback path.

**The worse half.** On a transport timeout `send_simple()` queries the original
operation ID instead of writing the GPU again — but that query carried the same
2000 ms, and the daemon is single-threaded: `handle_request()` runs to
completion under `g_lock` before the accept loop accepts anything else, so while
the mutation is still running the query cannot be accepted either. It expired
too, in exactly the case the recovery exists to cover. The TUI then showed a
**committed** Apply as "Apply failed" with the draft still dirty, and nothing
stopped the user from pressing Apply again with a fresh operation ID.

**The contract now.**

- Deadlines are *derived*, never picked. Daemon-side budgets (fan-thread
  `g_lock` hold, live refresh, one durable record, one hardware pass, the
  rollback pass, the record count) compose into four command classes:
  `STATE_READ`, `RECORD_WRITE`, `MUTATION`, `OPERATION_RECOVERY`.
- `linux_daemon_send()` derives its deadline from `request->command`, so no call
  site names a number. `linux_daemon_send_deadline()` is the explicit form.
- **The serialization term is worse than Windows on purpose.** Windows
  serializes dispatch but still accepts and reads; the Linux accept loop is
  blocked outright, so a queued request sees the whole handler ahead of it with
  nothing overlapped. A concurrent *mutation* is still excluded from the read
  and record-write lanes — one stale frame is the right degradation — which only
  works because of the reachability rule below.
- **The recovery query is a MUTATION-class wait**, because it is queued behind
  the mutation it asks about. A read-class deadline there could only ever
  recover the rare lost-response case, never the slow mutation. Asserted at
  compile time.
- The recovery **loops**, bounded by `linux_daemon_recovery_remaining_ms()`
  (which reuses `service_phase_remaining_ms()`), so retrying cannot double the
  client's worst case. `linux_daemon_recovery_may_retry()` permits another
  attempt **only** after a deadline expiry against a daemon that owns the
  socket: every failure that returns promptly (unreachable, saturated backlog,
  protocol mismatch) stops the loop, because retrying those would burn the
  budget in a spin rather than waiting on a descriptor. No sleeps, no intervals.
- An unrecovered mutation is reported as **outcome UNKNOWN**, not as a failure:
  the response is stamped with `SERVICE_OPERATION_OUTCOME_UNKNOWN` and the
  operation ID, and the TUI says "Apply/Reset outcome unknown" and refreshes.
- **One deadline spans a whole exchange.** Previously prefix and body each took
  a fresh relative timeout, so a "2000 ms" budget cost up to 4000 ms in practice
  in both directions; a peer that stalled after the header bought a second full
  window against a single-threaded server.
- **`client_connect()` is non-blocking before `connect()`, not after.** A
  blocking AF_UNIX `connect()` against a full listen backlog waits for the
  daemon to drain it with no bound at all — the one client wait no deadline
  covered. Non-blocking turns it into `EAGAIN`, which the kernel returns only
  when the pathname *is* a listening socket whose backlog is full, i.e. positive
  evidence that the daemon exists and is merely saturated.
- **Reachability**: only a failed `connect()` classified as `UNREACHABLE`
  (`ENOENT`/`ECONNREFUSED`/`EACCES`/`EPERM`) means "offline". A request the
  daemon *accepted* and then failed to answer proves it is busy and nothing
  else. `tui_refresh_service()` therefore keeps `serviceOnline`, the draft
  attachment and the last published state on such a miss, and says "Daemon is
  busy; showing the last state it published" — instead of the Linux shape of the
  2026-09-11 Windows incident, where a long mutation on another client tore live
  authority down and restored it a second later, once per slow tick.
- **Instrumentation**: `note_exchange_duration()` logs a per-class high-water
  mark once an exchange passes half its budget. Its absence is why these
  deadlines could only be argued about rather than measured; the Windows
  incident was diagnosable because its log carried real turnaround percentiles.

**Not verified on hardware.** The budgets are derived from what the handlers do,
not measured on a live daemon; the high-water logging exists to supply real
numbers. Open question: whether `GC_DAEMON_HARDWARE_WRITE_BUDGET_MS` (6000) and
`GC_DAEMON_STATE_REFRESH_BUDGET_MS` (2500) match a real RTX 5070 apply.

## Per-peer admission control (F-LNX-ADMISSION, 2026-10-01)

The serve loop is single-threaded — one connection is accepted, read, handled to
completion and answered before the next `accept()` — with a backlog of 8 and, as
of this change, a per-peer budget. `linux_daemon_serve.h` reuses
`service_ipc_throttle_policy.h`, the same pure policy the Windows pipe transport
runs: monotonic milliseconds in, a decision out, no OS types, no allocation. A
port of an existing tested control, not a second design.

- **Metered before the request is read**, so a flood spends its own budget
  rather than the shared backlog.
- **Charged after the outcome**: success 1, connect-without-frame 10, refusal 0.
  Refused peers get one best-effort nonblocking busy response before any read;
  no send/read deadline is spent on them.
- **Identity is the kernel-authenticated UID** from SO_PEERCRED. Missing identity
  fails closed. A fork or primary-group change cannot buy a new quota.
- Resume restores retain their separate limit of 8 per 60 seconds.

Admission materializes refill itself, so passage of monotonic time suffices to
recover; no refusal charge is needed. Overspending saturates tokens to zero.
Regression cases 5980-5987, the security audit fixture and native transport
fixture cover independent peers, quiet recovery and silent refusal.

### Stall rationing (F-LNX-STALL, 2026-10-22)

Tokens alone cannot ration a stall on a one-thread loop: a stall costs 10
tokens, the bucket refills 40 during one 2000 ms stall window, and admission
needs one token, so a peer stalling every connection kept the loop busy
almost all the time. `linux_daemon_stall_policy.h` repays a stall in time.

- Every admitted exchange is settled once by `gc_daemon_exchange_account()`:
  the outcome prices the tokens (completed 1, failed read or failed response
  write 10), and the TRANSPORT time -- request read plus response write,
  whatever the outcome -- earns a hold of `2 x` that time
  (`GC_DAEMON_PEER_STALL_HOLD_FACTOR`) during which that account is refused.
  One account's transport gets at most a third of the loop.
- Success is not an exemption. The first version held only a failed phase, so
  a peer whose request always completed just inside its deadline kept the loop
  busy 100% of the time, and a slow read followed by a write timeout was held
  for the write alone (~49%). Both are now ~33%.
- Transport under 100 ms (a prompt local client, EOF, reset) earns no hold.
  Holds are capped at 8000 ms (both phases at their deadline), below the 60 s
  idle expiry (`static_assert`), and never shortened.
- Handler time is never transport: the read's clock stops before
  `handle_request()` and the write's starts after it, and the settlement has
  no handler parameter (order gates in `tools/linux_gates.py`).
- `service_ipc_hold()` lives in the shared throttle header, but only the Linux
  loop calls it; Windows bounds stalls with per-account worker leases, so its
  decisions are unchanged.
- Log line: `daemon: peer held the loop <n> ms in transport (request read <r>
  ms, response write <w> ms, <outcome>); refusing that account for <m> ms
  (stall rationing)`, with no identity in it.

Tests 7240-7270 (`tests/peer_stall_tests.cpp`) settle simulated peers through
the daemon's own `gc_daemon_exchange_account()`: a read timeout, a request
completing 100 ms before its deadline, and that request followed by a write
timeout each take about 100% (or ~49%) of the loop on the bucket alone or the
old rule, and at most a third with the hold; a prompt client with a 5 s
handler is never refused.

Design limit: handler time is not rationed. An account issuing back-to-back
legitimate mutations (an APPLY can take up to ~18.7 s) keeps other clients
waiting, and several accounts acting together add up. Every account the
daemon admits is in the `greencurve` group and may change GPU settings
anyway; no fairness between accounts is claimed.

**Client side of a refusal (review fix 2026-10-01).** Because the daemon answers
and closes before reading, the client's request write races that close. If the
close wins, `send()` fails with EPIPE (or poll reports only error bits, EIO)
while the busy answer is ALREADY queued in the client's receive buffer -- Linux
delivers queued AF_UNIX data before a reset. The client used to give up at the
write and report a transport fault, so the same refusal surfaced two different
ways depending on scheduling. `daemon_read_refusal_after_failed_write()` now
reads it (only a complete, valid, NON-OK response counts; `requestSubmitted`
stays false). `tests/linux_transport_regression.cpp` 67-75 constructs both
orders explicitly plus a peer that vanished without answering; executed under
WSL Arch on 2026-10-01 in addition to the Windows cross-link.

## CLI/TUI atomic text writer (verified 2026-11-21)

Source anchors: `source/linux_port.cpp`, `source/linux_output_directory.h`,
`source/linux_atomic_write_policy.h`,
`tests/linux_gpu_selection_store_regression.cpp`, `tools/linux_gates.py`.

`write_text_file_atomic()` pins its directory through
`linux_open_output_directory()`. Each path component is opened with `openat()`
relative to the already-held directory; missing components are created with
`mkdirat()` through that same handle. Privileged callers require `O_NOFOLLOW`
for every component and refuse user-supplied parent traversal. A root-owned link
in a root-owned, non-writable directory is expanded component by component;
every subsequent link must independently satisfy the same rule. Link expansion
is bounded. Ordinary users retain
redirected configuration directories and normal relative paths. The walk
accepts bare output names, repeated separators and current-directory components.
Failures return the failing operation's errno through the existing bounded
output-path diagnostic. A refused ancestor creates nothing through that path.

A CSPRNG `O_CREAT|O_EXCL|O_NOFOLLOW` temporary file and `renameat()` remain
relative to the pinned directory. A leaf symlink is replaced without following
its target. Temp names fit NAME_MAX; retries cover collisions only. Actual
write, sync or rename errors stop and report their own errno. The final
directory fsync remains best effort after replacement.

Create-only exports publish through `renameat2(RENAME_NOREPLACE)` or a
same-directory hard link. Filesystems lacking both primitives report a save
failure. An explicit overwrite uses the ordinary atomic rename path.

The native filesystem fixture covers directory links at final and ancestor
positions, refusal before directory creation, ordinary-user redirects, nested
creation, parent traversal, bare names and non-directory ancestors. Pure
path/name cases 6260-6267 remain in the host-neutral harness. The fixture is
cross-linked by the Windows suite and also executed in native Linux. Trusted
link chains, untrusted nested links and cycles have native filesystem cases.

## GPU selection across PCI bus renumbering (2026-10-22)

Firmware assigns PCI bus numbers at boot, so a stored BDF goes stale when an
upstream device appears or disappears (the Windows report: an on-board NIC
disabled in the firmware setup moved a single GPU from bus 07 to bus 06). The
Linux port now applies the Windows rule (config-profiles.md, "The PCI location
is a tiebreaker, not the identity") to every STORED target; live-to-live
comparisons (fan worker ownership, mutation authority, TUI binding, the same-
boot recovery rebind) keep the exact `linux_gpu_identity_matches()`.

- `linux_resolve_stored_gpu_target()` (`linux_gpu_selection.h`): a known model
  (device, subsystem; NvAPI word order tolerated) must match; one adapter at
  the stored BDF wins, two are ambiguous; otherwise the model is followed to
  its one live adapter when `configured_gpu_location_may_move()` allows it. A
  bare BDF without a model never moves. `linux_resolve_gpu_identity()` is gone;
  the old assertions 614-618 run against the new resolver with the `required`
  role, which is the old exact rule.
- Backend init (`linux_gpu_init_selection()`): automatic restores pass the
  durable location role through `linux_backend_select_target()` and any
  replacement init. Requests carry no role and default to `UNRECORDED`
  (follow a move only with one adapter present). A targeted init resolves
  writes only for the adapter its target and role resolve to. The old
  `writeIdentityResolved = adapterCount == 1 || ...` shortcut resolved writes
  for ANY target on a one-GPU system, so a swapped-in different model would
  have received the committed or startup intent at boot; it now gets nothing.
  An untargeted init still writes to a lone adapter.
- Daemon requests: `select_request_gpu()` resolves the request target against
  the live adapters before the active-intent check, so a stale config.ini no
  longer gets "GPU X has active Green Curve settings; Reset it before selecting
  Y" for the very GPU that is active. `linux_backend_select_target()` keeps the
  selected backend when the target resolves to it instead of re-initializing
  on every request.
- Records (2026-10-24): state v5 and startup v4 persist `targetLocationRole`
  (state v6 / startup v5: same layout, first-generation `required` re-read).
  State v7 / startup v6 add optional physical GPU UUIDs; the outgoing role
  layouts are frozen as schema 3. UUID-matched restores can follow the same
  card across a bus move among identical GPUs; a positively different UUID
  refuses the write. Absent or unreadable UUIDs retain the previous resolver.
  UUIDs stay out of the client wire and diagnostics. See persistence-schema.md,
  "Optional physical GPU UUID", for capture, retention and legacy limits.
  Apply and startup binding capture the role from the daemon's adapter list;
  automatic restore and resume retain a required role (used without UUID evidence) even with one twin
  remaining. Content-only startup refresh preserves it. Successful restore
  re-commits the live BDF and role; startup rebinding also persists a role
  strengthened by newly present twins. Legacy records migrate as
  `unrecorded` (the role-less rule: exact location wins, a moved model is
  followed only while it is the one adapter present), the same reading
  Windows gives a role-less `[gpu]` record; the first successful restore then
  records the real role. Migrating them as `required` (briefly, 2026-10-24)
  stopped the boot profile of a single GPU whose bus had moved; records that
  build wrote are re-read on load, so the update heals them unattended. An
  aborted
  automatic restore logs `[stored=<bdf> role=<role> remedy=<...>]`
  (`linux_auto_restore_rebind_hint()`: a boot profile needs a startup re-bind,
  restore-last/resume an Apply, a backend that was not ready nothing). See
  persistence-schema.md for frozen layouts and migration diagnostics.
- Client (`linux_gpu_target_config.cpp`): config.ini `[gpu]` gains
  `selected_pci_location_role` (same spellings and parser,
  `configured_gpu_location_role_parse()`, as Windows). An unknown role
  spelling, an unparsable or all-zero BDF, a role without a BDF, or a
  config.ini that exists but cannot be read makes the record MALFORMED
  (`linux_gpu_selection_record_parse()`, 2026-10-24), never "no record".
  `save_linux_gpu_selection()` refuses to write into a config.ini it cannot
  read (2026-10-24): it used to start from an empty document, so `--gpu` --
  the MALFORMED remedy -- replaced every profile in an over-limit or
  unreadable file. It now fails with "it was not overwritten". The
  client holds the selection as a
  `LinuxConfiguredGpu` (`linux_gpu_selection.h`: record, role, status).
  Before the first CLI request that names it (`linux_gpu_target_for_read()` /
  `linux_gpu_target_for_write()` in `linux_main.cpp`: dump-live, startup-policy
  bind, apply, reset) the client resolves it against an untargeted snapshot
  with the recorded role, rewrites a moved or role-less record (never as
  root: an unasked rewrite could hand the file to root), and sends the live
  adapter. `--gpu` records the role
  (`linux_gpu_location_role_for_selection()`). The in-process `--self-test`
  keeps the raw stored target and the init rule.
  If that snapshot publishes no adapters, an UNVALIDATED stored record is
  named once on a targeted read so the daemon can retry its deferred backend
  initialization. The client then resolves the record against the fresh list;
  the stored identity is never sent as write authority. The TUI asks once per
  daemon instance or explicit Refresh, while telemetry ticks do not repeat the
  request. TUI cases 7437-7439 and the native store fixture cover success,
  repeated ticks and a backend that stays unavailable.
- **An unresolved selection stops every client write** (2026-10-23,
  `linux_configured_gpu_request_target()`). Invariant: config.ini's GPU
  reaches the daemon only as the live adapter it resolved to. The daemon
  resolves request targets without the role (`UNRECORDED` follows a moved
  model to the one adapter left) and an untargeted write reaches a lone
  adapter, so sending the stale record, or dropping it, let a `required`
  record whose card was removed write the remaining identical card. Not
  present, ambiguous, malformed, or unchecked (snapshot failed, no adapters)
  now ends Apply/Reset/bind with "Not sent to the daemon: ..." and exit 1; a
  read goes untargeted (the daemon's current GPU) with a stderr warning. Same
  rule as Windows `validate_configured_gpu_selection_for_client()`. Not
  present, ambiguous and malformed are final for the process; only an
  explicit selection replaces them (`--gpu` also rewrites the record). Until
  2026-10-24 a malformed record loaded as no record and wrote untargeted,
  which reaches a lone remaining twin. Every writer since the first Linux
  selection (v0.19) stores the BDF of a live adapter chosen by a parsable,
  non-zero `--gpu`, so no legitimate record lacks a location.
- TUI: `linux_run_tui()` takes the loaded `LinuxConfiguredGpu`, and
  `tui_adopt_configured_gpu()` runs at the end of every answered UNTARGETED
  refresh. It resolves a pending record (at start, or on the reconnect after
  a start without the daemon; the stored record is never adopted as
  `targetGpu`), then switches to the resolved or explicit (`--gpu`) GPU with
  one targeted refresh until that GPU is the one shown
  (`linux_tui_gpu_adoption()`, `linux_tui_authority.h`). It does not switch,
  and says why once per transition (one status line, one log line), when the
  daemon holds active settings and keeps the shown GPU (HELD), a staged draft
  belongs to the shown GPU (DEFERRED, the selector's own rule), the daemon
  answered the last switch with a refusal and nothing it reports has changed
  (REFUSED), or the selection did not resolve (BLOCKED, including a malformed
  record). Every step is re-evaluated after each answered refresh. A REFUSED
  switch is asked again only when the daemon's instance, GPU generation,
  topology, adapter count or active-settings flag changes, the selection
  changes, or the user refreshes (`linux_tui_switch_refusal_matches()`); an
  unanswered (busy) switch is asked again on the next tick. A disconnect
  resets the step, so a reconnect repeats the reason. It never runs inside a
  targeted refresh, so the switch does not recurse and the selector's choice
  is not undone.
- Busy versus refused: `LinuxDaemonSendOutcome::answered` is set once the
  daemon's complete, valid response arrived, whatever its status. A failed
  refresh with it set says "Daemon refused the request" with the daemon's
  reason; only an unanswered one says "Daemon is busy".
- **The TUI writes only to the selected GPU once it is shown** (2026-10-24).
  Invariant: the TUI sends the shown GPU (`TuiState::targetGpu`), so Apply,
  Reset and a startup-profile bind need the selection resolved AND equal to
  the shown GPU (`tui_configured_gpu_allows_write()` ->
  `linux_tui_shown_gpu_write()`). Before, `--gpu` was marked EXPLICIT but never
  switched to, and a record marked RESOLVED before its switch was answered
  stayed RESOLVED when the switch was refused (active settings) or failed
  (busy): the TUI showed and wrote the daemon's previous GPU. Clicking the GPU
  name selects one explicitly for the session and lifts the block; the TUI
  selection is not persisted (`--gpu` is).
- **A hold stays recoverable from the TUI** (2026-10-24). The selector
  (`tui_select_gpu_step()`) steps from the SELECTED GPU when it names a listed
  adapter (`linux_tui_selector_origin()`), otherwise from the daemon's
  selection. Stepping from the daemon's selection made a HELD state a dead
  end: the daemon refuses every GPU but the one with active settings, that GPU
  was not selected (so Reset was blocked), and one step from it is always
  another GPU. The selector now advances its explicit choice before asking
  the daemon to adopt it, including when an intermediate adapter is refused
  (2026-10-27). Repeated forward steps can reach the held GPU with three or
  more adapters; its Reset is allowed once it is selected and shown. The choice
  also survives busy responses and disconnects. Explicit and automatic switches
  share answered-refusal tracking, so telemetry does not repeat refused switches
  to the selection. Diagnostic: `tui: selector choice advanced to adapter=`.
- Diagnostics: `linux_format_stored_gpu_detail()` (stored model@BDF, role,
  first four live adapters) in the backend's "stored GPU target ..." line, the
  client's "gpu selection:" lines and the persist line; the daemon logs a moved
  request target on the first occurrence and every 100th after.
- Tests: `tests/linux_gpu_location_tests.cpp` (7340-7379, pure; run natively
  and in the Linux cross-link) and `tests/linux_tui_gpu_target_tests.cpp`
  (7400-7409 and 7430-7439: the real `tui_refresh_service()` and
  `tui_select_gpu_step()` against a scripted daemon). Guards:
  `check_gpu_location()` in `tools/linux_gates.py` (no `clientTarget()`, every
  CLI verb through the write gate, TUI writes gated on the shown GPU, adoption
  only after untargeted refreshes, the TUI never adopts the stored record, the
  selector steps from the selection, refusals are recorded and not reported as
  busy).

## Automatic restore: crash-loop guard, resume, and reset-before-apply

Everything that writes the GPU **without a user asking** goes through
`daemon_automatic_restore_write()` in `linux_auto_restore_runtime.h`. There are
exactly three callers, all typed as a `LinuxAutoRestoreTrigger`: the
`restore-last` boot replay, the `profile N` boot apply, and the standby-resume
restore. Two defects made that consolidation necessary.

### 1. Automatic writes did not reset the OC baseline first

`service_merge_desired_after_mutation()` clears `resetOcBeforeApply` before the
intent is persisted — correctly, because it is a one-shot transaction
instruction and not durable state. Both boot paths then applied the persisted
`DesiredSettings` **directly**, so `resetOcBeforeApply` was always false and
every automatic Linux write laid a curve on top of whatever the driver was
already holding. That is exactly the "apply on top of apply" case Windows
resets the baseline to avoid (drifted boost behaviour, stacked offsets).

Restore-last and resume build through `service_build_full_restore_request()`,
which Windows also uses. The boot profile path in `linux_daemon_boot.h` reads
and classifies the incoming journal before scheduling any replay. A prepared,
uncertain or unreadable journal requires explicit recovery. For a valid ACTIVE
record, startup selection uses `service_build_profile_transition_request()`
with the prior intent after proving both target bindings resolve to the same
GPU. The previous profile informs clock protection and omitted-control cleanup.
A successful apply commits and publishes its own ownership directly. The
startup code does not reinterpret the new record as an incoming recovery record.

**The shared builder was itself wrong about locks.** It derived "owns VF
policy" from `hasGpuOffset || any hasCurvePoint`, while its sibling
`service_intent_owns_vf_cleanup()` in the same header has always counted
`hasLock` as well. Every lock mode composes a VF anchor/tail write, so a
lock-only profile reset its baseline when it *replaced* another profile but not
when standby restored it. Both functions now use the one predicate; this
changed Windows behaviour too, and regression case 2 of the restore matrix flipped
from `false` to `true`. A memory-, power- or fan-only intent still does **not**
reset: those fields may belong to another tool.

### 2. `restore-last` plus a restart net is a replay loop

Windows can afford a strict "an ordinary service start never writes" rule
because a logon coordinator applies settings instead. Linux has no such thing,
so `restore-last` is how settings survive a reboot at all — which means a
setting that hangs the driver was replayed by every `Restart=` restart, forever.

`linux_auto_restore_policy.h` is the pure guard. It holds no clock: a crash loop
is defined by repetition, and a deadline would be a timing assumption.

| Event | Effect |
|---|---|
| Daemon start, new `boot_id` | attempt counter reset; sticky lockout **and its reason kept** |
| Daemon start, the previous boot ended with settings applied | lockout latched as `LOCKOUT_AUTOMATIC_APPLY_FAILED` before any write (see "A boot that ended with settings applied") |
| Start-time write authorized | counter incremented **and persisted before the write** |
| 4th start-time write in one boot | refused; lockout latched as `LOCKOUT_UNSTABLE_APPLY` |
| Failed unattended hardware write or ACTIVE-record commit | hardware rollback attempted, uncertain record written, and lockout latched as `LOCKOUT_AUTOMATIC_APPLY_FAILED` |
| Resume restore | never rationed — a machine event cannot repeat by itself |
| Orderly stop | counter cleared; lockout untouched |
| Successful **explicit** Apply/Reset | counter, lockout **and reason** cleared only when the guard record commits; otherwise the prior guard stays authoritative and the successful mutation returns a warning |

### Durable state is part of automatic success

An unattended hardware write is not successful merely because the backend
accepted it. `daemon_automatic_restore_write()` captures a rollback snapshot,
applies the request, and then commits the corresponding ACTIVE record. Only
after that store succeeds does it set `outcome.success`, publish the intent in
memory, or wake the fan runtime as active. If the ACTIVE store fails, the
hardware snapshot is restored, the daemon writes an UNCERTAIN record, latches
automatic restoration off, and returns failure. The resume CLI therefore
cannot exit zero while the daemon has already locked itself out over an
uncommitted record.

Explicit Apply/Reset has a separate secondary transaction: clearing the
automatic-restore guard. The helper keeps the previous in-memory guard until
the cleared record commits. A persistence failure restores that previous guard
and leaves the hardware/active-state operation committed, so the response is
`SERVICE_STATUS_OK` with `SERVICE_OUTCOME_SEVERITY_WARNING` and a precise
message. This avoids both false claims: the mutation did succeed, but automatic
restoration was not durably re-armed.

A failed explicit Apply/Reset never clears an uncertain state it started in
(`linux_failed_operation_leaves_uncertain()` in `linux_daemon_state.h`,
2026-10-27). Its record restore keeps UNCERTAIN instead of rewriting the last
intent as ACTIVE (`linux_failed_operation_record()`; a failed hardware rollback
outranks both, see the 2026-12-26 section). Before PREPARED replaces
the record, the prior durable intent and GPU binding are captured and restored
as UNCERTAIN; a read error aborts the mutation. This means a clean rollback to
an unproven state cannot re-enable fan reassertion, automatic restores or a
boot replay. Diagnostics include `prior uncertain intent captured` and `restored prior uncertain intent`. The
mutation deadline counts eight durable writes, including the fan ownership
marker and its removal after an uncertainty handback. Cases 7590-7594.

### Read-time backend discovery and post-prepare authority (2026-10-27)

Source anchors: `source/linux_daemon.cpp`,
`source/linux_daemon_snapshot_runtime.cpp`, `source/linux_gpu_selection.h`,
`source/linux_daemon_client_verbs.cpp`, `source/linux_tui_refresh.cpp`,
`source/linux_auto_restore_policy.h`,
`source/linux_auto_restore_runtime.h`, `source/linux_fan_runtime.h`,
`tools/linux_gates.py`, `tools/fan_gates.py`.

An untargeted snapshot or telemetry request may initialize the backend once
when the daemon has none. Automatic ticks do not retry that expensive
discovery forever; an explicit TUI Refresh sets the existing interactive
request flag and may ask for another attempt. The read does not select write
authority, perform deferred fan handback, or write the ownership marker. It
replaces the unavailable backend state, bumps the GPU generation when the
identity changes, publishes the result, and wakes the fan worker.

Process-wide driver context (2026-11-25, `source/linux_driver_context.{h,cpp}`):
one `LinuxDriverContext` per process owns the NVML/NvAPI library handles, the
process's single `nvmlInit_v2` reference, the NvAPI initialization and the
optional name/driver-version queries. `linux_backend_init(g, driver, ...)` is
open + `linux_driver_discover()` (one NVML enumeration into
`driver->discovery`) + bind, and the bind enumerates and matches NvAPI itself
(`linux_driver_enumerate_nvapi()` then `linux_backend_match_nvapi()`), exactly
the sequence a fresh per-state init ran before; a recovery rebind
(`linux_backend_refresh()`) enumerates NvAPI afresh for its own GPU as before.
`LinuxGpuState` keeps a non-owning `driver` pointer, copies of the resolved
entry points (`nvml` with `init`/`shutdown` nulled so per-GPU states cannot
invoke NVML lifecycle entry points even indirectly, `getUuid`, `nvapiQi`, the
latter also after a refused NvAPI init, for diagnostics), its own device
handles, its own `nvapiReady` (capture usability; another GPU's init does not
count) and its own passive-capture lock-log gate (preserved via
`linux_backend_preserve_same_gpu_log_state()` across `select_target`, read-retry
and auto-restore rebinds only when physical identity — UUID when both are valid,
falling back to PCI+model — matches, so unchanged client-lock state does not
repeat while a swapped card starts clean); `linux_backend_shutdown()` releases
only per-GPU state. The owner closes the context after its last state: the
daemon's `g_driver` at exit; the self-test, diagnostics report and
clock-domain dump use a local context. A failed startup or replacement init
can never release the live backend's reference (2026-11-24 rule): the
reference is the context's. `linux_driver_open_nvml()` refuses a library
lacking `nvmlInit_v2` or `nvmlShutdown` before acquiring a reference. NVML reporting `NVML_ERROR_UNINITIALIZED` during discovery clears the
context's init; when that session was a cached one, `linux_backend_init()`
initializes again within the same call, as a fresh per-state init did before,
so a one-shot caller (read retry, resume) recovers on its first attempt, while
a cold start keeps its single attempt. During live same-GPU recovery (`linux_backend_reenumerate_same_nvml_gpu()`),
`NVML_ERROR_UNINITIALIZED` clears any stale init and attempts
`linux_driver_open_nvml()` immediately on the first observation, then backs off
deterministically to powers of two up to 64 refreshes (`nvmlRecoveryMisses`: 1,
2, 4, 8, 16, 32, 64) and every 64 refreshes thereafter while NVML remains
uninitialized so a dead driver neither hot-loops `nvmlInit_v2`/journald nor
stalls recovery after a long outage. If `nvmlInit_v2`
succeeds yet the immediate `getCount` retry still reports
`NVML_ERROR_UNINITIALIZED`, `linux_driver_release_nvml()` releases the newly
acquired reference explicitly so no reference leaks. When NVML recovers in
place, `linux_backend_refresh()` re-queries NVML ranges and passes
`initializeSession = true` to `linux_backend_bind_nvapi()` so a modeled
driver-reset session loss heals in one refresh instead of stranding a ready
backend until daemon restart (modeled/fake-driver verified only; real Linux
NVML returning `NVML_ERROR_UNINITIALIZED` to an already-initialized process
after a reset is hardware-unverified).
Every binding initializes NvAPI before it enumerates, as each new GPU state
did before the shared context, so a session a driver reset invalidated (even
one that still enumerates) is renewed; a normal recovery rebind (where NVML
did not re-initialize) keeps the current session, as before. Logs:
`linux_driver: NVML initialized attempts=N`, `NvAPI initialized attempts=N`,
`discovery N adapters=A reported=R`, `NVML reports uninitialized during
discovery`, and on close
`nvmlShutdown status=` or `close skips nvmlShutdown`. `tools/linux_gates.py`
forbids library load/init/release and NvAPI init calls anywhere in the
backend amalgamation except the context (token patterns over comment-stripped
code). The separate `--probe` raw-library probe (`linux_gpu.cpp`) is
deliberately independent. Covered by `tests/linux_nvml_lifetime_tests.cpp`
(`14200-14215`, `14217-14219`, `14235-14249`, `14251-14259`, `14271-14280`;
`14247-14249`, `14251-14252`, `14255-14257`, `14271`, `14280` in
`tests/linux_driver_discovery_cases.h`).
Deferred to the multi-GPU step (2026-11-26 decision, after six review rounds
found edge cases only that step needs): binding several GPUs from one shared
discovery and NvAPI inventory, and the bind-time proof that cached NVML/NvAPI
handles still address their cards (uniqueness of live evidence across both
drivers' possibly partial lists, absent evidence never a mismatch, lone-card
fallback only for one NVML adapter and at most one NvAPI handle, retiring a
discovery a recovery proved stale). Design that with the multi-GPU daemon and
real multi-GPU tests, not as an unused API.

Design limit (2026-10-28): this discovery runs inside the state-read deadline,
the same way a targeted read that switches GPU already re-initializes through
`linux_backend_select_target()`. The read budget does not reserve time for a
backend init, so a slow driver start can make that one read time out; the
next read finds the backend ready. The retry logs `initMs` and a separate line
when discovery exceeds `GC_DAEMON_STATE_REFRESH_BUDGET_MS`, so a client
timeout can be matched to a slow init rather than guessed. Moving discovery
off the request path would change GPU switching as well and is not planned.

Deferred fan handback now belongs to the worker, which runs it under `g_lock`
before normal maintenance and records an adapter change. Automatic restore
may also run it during backend preparation, because that caller is already a
mutation-class operation. After preparation it rechecks the restore guard,
uncertainty, pending fan recovery and selected-target ownership before the
first profile write. A failed check returns without mutation.

Startup policy no longer makes its own uncertainty transition after a failed
startup profile. The single unattended-write function owns that transition and
the fan handback, avoiding a duplicate enter/exit sequence.

Cases 7630-7633 cover one-shot read discovery, explicit Refresh, worker
ordering and post-preparation authority. The full daemon sequence remains
cross-linked and source-gated rather than executed on Linux hardware.

### The published lockout (fixed 2026-07-31, v0.22.1)

`ServiceSnapshot::autoRestoreLockoutReason` is what the TUI, `--status` and the
JSON export read. The daemon derived it from `ctl.stateUncertain` alone, which is
a proxy for only **one** of the two latching arms:

- a failed hardware write sets both the flag and the guard, so that case looked
  right;
- the crash-loop arm (`DENY_ATTEMPTS_EXHAUSTED`) latches the guard **without
  ever issuing a write**, so nothing set `ctl.stateUncertain`.

A machine that tripped the crash-loop guard therefore published `LOCKOUT_NONE`,
reported a healthy GPU everywhere, and silently never restored settings at boot
again — the lockout is sticky across boots — with a `dlog` line as the only
evidence. Windows has always fed the same field from its real lockout state
(`service_auto_restore_is_locked_out()`).

- `linux_auto_restore_published_lockout_reason()` is the pure decision; the
  snapshot calls it and nothing else. `tools/linux_gates.py` forbids the old
  `s->autoRestoreLockoutReason = ctl.stateUncertain` spelling outright.
- An **uncertain state with a clear guard still reports a lockout**: the
  rollback or the record did not settle, so no unattended write may run until a
  user resolves it, which is exactly what the field means. Since 2026-08-01 the
  runtime enforces it: `linux_auto_restore_decide()` takes `ctl.stateUncertain`
  and returns the new `LINUX_AUTO_RESTORE_DENY_STATE_UNCERTAIN` verdict, so
  every automatic trigger — including the otherwise unrationed resume — is
  refused while the daemon state is unsettled (a latched guard outranks it,
  and an exhausted boot is reported only after it).
- **A pre-write "GPU not available" failure sets neither the lockout nor the
  uncertain flag** (`F-PREP-NO-UNCERTAIN`): nothing was written and no state
  was disturbed, so the attempt is spent but the daemon stays healthy, the fan
  reassertion thread keeps its authority, and the next resume is allowed to
  try again. `apply_startup_profile_policy()` adds no transition of its own;
  `daemon_automatic_restore_write()` marks uncertainty only after a hardware
  write failed or its durable result did not commit.
- The reason is **persisted**, not just logged: it is published in every
  snapshot, so losing it across a restart would report the generic failed-write
  reason for a lockout no write ever caused. `LINUX_DAEMON_GUARD_VERSION` is
  therefore 2; a version-1 file is read as corrupt and fails closed to locked
  out, which is the safe direction on upgrade.
- **First cause wins.** A later automatic refusal is a consequence of the
  original latch and must not overwrite the reason that explains it.
- The record is coherent or rejected: locked out always names a reason, clear
  never carries one. `linux_daemon_guard_initialize()` enforces the same rule on
  the way out, so a guard mutated field-by-field cannot produce a file the
  validator would refuse to read back.
- Surfaced in `linux_live_output.cpp` as an `Automatic restore:` line and an
  `auto_restore` JSON object, because a latched lockout is the one daemon state
  that makes settings silently stop applying.

- Persisted to `/var/lib/greencurve/restore-guard.bin` through the same
  `store_record_atomic()` path as `active.bin` (root-owned 0600, temp + fsync +
  atomic rename + directory fsync). It authorizes an unattended hardware write,
  so it must not be forgeable or half-written.
- **A corrupt or unreadable guard fails closed to locked out**, matching the
  Windows rule that an unreadable lockout fallback is treated as locked out.
  Treating a damaged counter as "no attempts yet" would hand a crash loop
  unlimited retries exactly when the filesystem is already misbehaving. An
  *absent* record is the ordinary first-run state.
- The attempt is persisted **before** the write; a guard that cannot be
  committed refuses the write. Windows aborts before touching the GPU when its
  protected proof invalidation cannot be committed — same reasoning.
- Boot identity is `/proc/sys/kernel/random/boot_id`, the counterpart of the
  Windows per-kernel-session boot token (auto-restore-policy.md, "The boot
  identity"; the Windows `BootIdentifier` used before 2026-12-24 repeated
  across reboots): stable for one real boot and unaffected by a wall-clock
  correction. If it cannot be read the counter deliberately
  carries over rather than resetting — over-counting stops an unattended write,
  under-counting authorizes one.
- `LINUX_AUTO_RESTORE_MAX_START_ATTEMPTS` is 3, matching the Windows SCM's
  `SC_ACTION_RESTART` count rather than being invented.

### A boot that ended with settings applied (2026-12-24)

The guard above resets its attempt counter at every new `boot_id`, so it only
stops a loop *inside* a boot. A setting that panicked or hung the machine soon
after the start-time replay was applied again at every boot, and the way out
was a recovery boot. Windows closes this with its ownership marker, which every
graceful stop retires because a Windows stop always resets to stock
(auto-restore-policy.md, "A boot that ended with settings applied"). A graceful
Linux stop deliberately keeps the clocks, so the daemon's own stop proves
nothing about how the boot ends: after `systemctl stop` the settings stay
applied and the boot can still end in a hang. The record therefore tracks the
**boot**, in `/var/lib/greencurve/boot-end.bin` (`linux_boot_end_policy.h`;
same `store_record_atomic()` protection as the guard, checksummed,
`{state, boot_id, guard boot_id}`), and its clean end is written by the boot's own orderly
shutdown:

| Event | Record |
|---|---|
| Before an explicit Apply or any automatic restore writes (beside the fan ownership marker and the PREPARED journal) | `APPLIED` for this boot, once per process; a record that cannot be stored refuses the write |
| The daemon stops (any way) | nothing: the clocks stay applied |
| `greencurve-boot-end.service` stops (only on the way down) with no daemon holding the instance lock | `SHUTDOWN`, only over this boot's `APPLIED` |
| Committed Reset | `RELEASED` |
| Start finds `APPLIED` from another boot (or one of the two boot ids is unknown, or the record is unreadable) | lockout latched and **persisted first**, then the record is consumed to `RELEASED` for this boot |
| Start finds `SHUTDOWN` of this same boot (the unit was stopped while the boot went on) | re-armed to `APPLIED` at once |
| Start finds `APPLIED` from another boot, but the guard names a third boot (an older build ran since) | the record counts as absent (verdict `record-superseded-by-an-older-build`): the next two rows decide, and it is replaced |
| Start finds no record: an older build's guard shows a start-time restore in another boot whose daemon never stopped in order | pause as above (verdict `no-record-but-guard-shows-an-unclean-boot`) |
| Start finds no record and the active-settings record exists (or its presence cannot be established) | armed to `APPLIED` at once |
| Start finds `SHUTDOWN`/`RELEASED` from another boot, `APPLIED`/`RELEASED` of this boot, or nothing at all | no pause |

- **The shutdown unit** (`stage_boot_end_unit()`, `packaging/arch/greencurve-boot-end.service`):
  static (no `[Install]`), pulled in by the daemon unit's `Requires=` and ordered
  before it with `After=`, so it is active whenever the daemon ran in this boot
  and stops after the daemon. `DefaultDependencies=no`, `After=local-fs.target`,
  `Before=sysinit.target shutdown.target`, `Conflicts=shutdown.target`,
  `RequiresMountsFor=/var/lib/greencurve`: the early-boot ordering of systemd's
  own shutdown-time recorders, so at shutdown every regular service stops first
  (the daemon, the display manager, nvidia-persistenced) and this one still runs
  before the local filesystems unmount. `IgnoreOnIsolate=yes`: a rescue or
  emergency isolate is not the end of the boot. `Type=oneshot` +
  `RemainAfterExit=yes` and no `ExecStart=`, so starting it cannot fail.
  `ExecStop=greencurve --boot-end-shutdown` (`linux_boot_end_shutdown_main()` →
  `linux_boot_end_mark_shutdown()`, root only, no GPU, no socket) takes the
  daemon's instance lock without waiting: busy (`EWOULDBLOCK`, which
  `linux_daemon_lock_instance()` now leaves in `errno`) means a daemon still runs,
  so nothing is recorded. `--service-install` writes and verifies it,
  `--service-remove` and the package `pre_remove` stop it after the daemon and
  remove it, and the deb/rpm payloads ship it.
- **What counts as a clean end:** every reboot, poweroff, halt or kexec that
  gets through the regular service stops. A manual `systemctl stop greencurve`
  does **not**: the record keeps saying `APPLIED` until the boot's shutdown, so a
  hang later in that boot pauses the next start, and a normal reboot after it
  records the end although no daemon is running. A normal reboot therefore never
  pauses.
- **Not a clean end:** a panic, a hang, a power loss, `reboot -f`, a SIGKILL or
  crash that the machine does not survive. A daemon crash inside the boot is a
  same-boot restart (the per-boot guard's case), not a pause. A fresh boot that
  discards a hibernation image pauses (that boot never reached its shutdown); a
  resume from hibernation keeps the `boot_id` and is not a new boot. A daemon
  that survives its own stop (stuck in the driver) keeps the lock, so the end is
  not recorded and the next start pauses.
- **The pause** latches `LOCKOUT_AUTOMATIC_APPLY_FAILED` with no
  `ServiceAutoApplyFailure` (no write failed), the reason the Windows service
  latches for the same event. The TUI announces the neutral "Automatic profile
  restore is paused for safety. Press Apply to re-enable it." and `--status`
  prints `Automatic restore: paused for safety until an explicit Apply or Reset`
  (the reason's Linux name used to claim "an automatic write failed at the
  hardware", untrue for this arm and for the unreadable-guard and
  uncertain-state arms). The boot replay is then refused as `DENY_LOCKED_OUT`;
  an explicit Apply or Reset clears it as for every lockout. It latches whatever
  the startup policy is, like Windows: with `none` it only costs the notice.
- **Upgrades:** the first start of a build that writes the record finds none.
  Every package upgrade path restarts a running daemon inside the boot, so that
  start arms the record when the active-settings record exists (presence only,
  `lstat()`; the loader removes records it cannot use and must not run twice).
  When that first start comes in a new boot instead, the older build's guard is
  the evidence: its start-attempt count is cleared on the daemon's orderly stop,
  so a count for another boot means a replay ran there and its daemon never
  stopped in order. The guard load captures that (`ctl.bootEndGuardShowsUncleanBoot`)
  before `linux_auto_restore_guard_adopt_boot()` resets it.
- **Going back to an older build:** such a build neither settles nor consumes
  the record, so an `APPLIED` left behind would name a boot long gone. Two rules:
  - A failed `--service-install` whose previous installation had no boot-end unit
    (`LinuxServiceRollbackPlan::retireBootEnd`) stops `greencurve-boot-end.service`
    after the daemon, then removes `boot-end.bin`
    (`linux_boot_end_record_remove()`), both before the old files return. With a
    unit in the previous installation, the old daemon owns the record again.
  - A package downgrade runs no such step, so the start recognises the record
    (`linux_boot_end_record_superseded()`). Every build stores the guard with the
    boot it was written in, and the record keeps the boot the guard named when
    the recording daemon started (`ctl.bootEndGuardBootId`, captured before the
    adopt). A guard that names neither that boot nor the recorded one was
    written since, and only by a build that does not know the record: this one
    consumes an `APPLIED` record of another boot at its start, and until then
    stores only the guard that carries the pause's lockout.
  - An unknown id proves nothing and keeps the pause. An older build that never
    stored its guard (no start-time restore) leaves no evidence, so the next
    update can still pause once.
- **Fail closed:** an unreadable record, or an `APPLIED` record whose boot
  cannot be told apart from this one (an empty or unreadable `boot_id`),
  pauses; the shutdown never claims a record either id leaves unidentified. If
  the lockout cannot be persisted the record is kept, so the next start pauses
  again, and the shutdown keeps another boot's `APPLIED`. A failed arm is logged
  only; the next write records or is refused. If the shutdown unit is missing or
  never ran (the daemon started outside systemd), every next boot with settings
  applied pauses: over-pausing costs one Apply.
- **Known limits:** a panic in the last moments of a shutdown, after the unit
  recorded the end (filesystems unmounting, the final kill, the reboot call), is
  read as clean; nothing can be recorded later while `/var` is writable. The next
  boot starts from a GPU the reboot reset, and if the replay ends that boot too,
  its record says `APPLIED`. Stopping `greencurve-boot-end.service` by hand while
  no daemon runs records an end mid-boot; the next daemon start in that boot
  re-arms it. An older build's explicit Apply (no start-time replay) followed by
  a crash, with the upgrade's first start in the next boot, leaves no evidence.
- Debug lines: `daemon boot end: verdict=... recorded=<state>/<boot> current=... pause= arm= guardUncleanBoot= guardBoot= activeSettings=`,
  `service-install: rollback to a build without the boot-end record; record removed`,
  `daemon boot end: record stored (<origin>) state=...`, on a pause
  `... automatic restore paused until an explicit Apply or Reset (lockout reason=3 persisted=1)`,
  and in the journal at shutdown `greencurve boot end: <detail> (<outcome>, boot=<id>)`
  with outcome `recorded`, `nothing-applied`, `record-of-another-boot-kept`,
  `record-unreadable`, `daemon-still-running` or `failed` (exit 1).
- Tests `tests/linux_boot_end_tests.cpp` (15040-15079, 15084-15097,
  15120-15125), the rollback plan in `tests/regression_main.cpp` (1276-1279), the
  request-level cases in `tests/linux_daemon_commit_rollback_tests.cpp`
  (15080-15083), the native store round trip and the shutdown verb over the real
  lock and store in `tests/linux_daemon_state_regression.cpp` (25-38), gate
  `check_boot_end_record()` in `tools/linux_gates.py`. Software-verified only
  (the Linux fixtures ran under WSL); no daemon was run on a Linux machine.

### 3. Standby resume

`SERVICE_CMD_RESUME_RESTORE` (protocol v17) is the Linux counterpart of the
Windows `PBT_APMRESUME*` path: restore the complete in-memory intent exactly
once, with no proof gate.

- **The request carries nothing** — no settings, no target GPU, no operation id,
  no flags, no preconditions; `service_request_reject_reason()` refuses all of
  them. The daemon replays the intent it is already holding for the adapter it
  is holding it for, so a group-reachable socket message can never become an
  apply nobody typed.
- The edge comes from `greencurve-resume.service`, written and enabled by
  `--service-install`. A unit that is both `WantedBy=` and `After=` the sleep
  targets runs on the way back **up** — systemd walks the ordering in reverse on
  the way down.
- **Readiness is answered by ordering, not by waiting.** The unit is also
  `After=nvidia-resume.service`, the driver's own "the GPU is usable again"
  unit, so there is no sleep and no retry loop. `auto_restore_prepare_backend()`
  does one `linux_backend_init` retry (the character devices are torn down and
  rebuilt across a suspend), runs deferred fan handback, performs the existing
  same-PCI rebind, and refuses to write if the GPU still is not there. A
  post-preparation check revalidates the guard, uncertainty, pending ownership
  and selected fan target before the profile write.
- `ConditionPathExists=/run/greencurve/greencurve.sock` means a machine whose
  daemon is not running **skips** the unit rather than failing it once per wake.
- No active intent is reported as success, not failure: a machine with no Green
  Curve settings has nothing to lose across a suspend.
- A resume restore while `ctl.stateUncertain` is set is refused with the new
  `DENY_STATE_UNCERTAIN` verdict until an explicit Apply/Reset resolves the
  state — the flag is a gate, not just a published label (2026-08-01). The one
  exception is the fan lockout below.

#### A fan lockout between suspend and the resume restore (2026-11-28)

Source anchors: `source/linux_standby_fan_stash_policy.h` (pure rules),
`source/linux_standby_fan_stash.h` (daemon side),
`daemon_fan_runtime_lockout()` in `source/linux_fan_runtime.h`,
`daemon_handle_resume_restore()` and `auto_restore_state_uncertain()` in
`source/linux_auto_restore_runtime.h`, tests 14370-14399, 14424-14426
(`tests/linux_standby_fan_stash_tests.cpp`,
`tests/fan_runtime_followup_tests.cpp`) and 14400-14415
(`tests/linux_daemon_commit_rollback_tests.cpp`), gate
`check_linux_standby_fan_stash` in `tools/fan_gates.py`. Windows counterpart:
[auto-restore-policy](auto-restore-policy.md), "A fan handback inside the
standby window".

The fan worker keeps its place across a suspend (its waits use
`CLOCK_MONOTONIC`, which stops during sleep), so its first polls after the wake
can reach a driver that `nvidia-resume.service` has not finished restoring;
the resume unit is ordered after that service, the worker is not. Three failed
polls (a failed temperature or fan call, or a bound GPU UUID that cannot be read)
lock the worker out: driver auto fan, the curve leaves the owned intent,
UNCERTAIN record, uncertain state. The uncertain gate then refused the resume
restore, so clocks stayed at stock too until an explicit Apply/Reset.

- **Window without a suspend edge:** the kernel's suspended-time offset
  (`CLOCK_BOOTTIME - CLOCK_MONOTONIC`) grows only while the system sleeps and
  is unaffected by clock steps or NTP slewing. The daemon records it (as a
  bracket of two monotonic reads around one boot-time read) at start, at every
  resume restore command, and on explicit Apply or Reset; a lockout whose
  offset provably grew since is inside the window. Not a timer: no duration,
  sleep or poll decides anything.
- **Stash:** a repeated-failure lockout (`SERVICE_FAN_FAULT_REPEATED_FAILURES`)
  inside the window keeps the replaced intent, its target, location role and
  UUID, and the intent it left, tagged with `ctl.uncertainSerial` (bumped by
  every entry into uncertainty). Confirmed fan stalls (`SERVICE_FAN_FAULT_STALL`)
  are never captured and explicitly drop any prior stash. Captured only when
  the replaced intent owned a manual fan (curve or fixed), the daemon was
  settled before, the driver took the fan back (no emergency-duty case) and the
  UNCERTAIN record landed. The lockout itself is unchanged.
- **Replay and the gate:** the next resume restore replays the stash once. Only
  that restore treats the daemon as settled, and only while the serial is
  unchanged, the daemon is still uncertain and the owned intent equals what the
  lockout left; it is re-evaluated after backend preparation. The guard
  lockout, resume rate limit, pending ownership recovery and target ownership
  still apply. Success clears the uncertainty (as any committed restore) and the
  fan fault record. A restore that reached the hardware uses the stash up; a
  refusal before any write keeps it for the next wake. A failing curve is
  handed back again, now outside the window.
- **Dropped by:** any explicit Apply or Reset (whatever the outcome, which also
  closes the suspend window), a confirmed fan stall, a later uncertainty cause,
  a changed intent, or a lockout outside the window.
- **Why not simply exempt fan-lockout uncertainty:** a lockout outside a wake
  is evidence about the fan or driver, and the gate exists so nothing
  unattended re-takes a fan that just failed. The window limits the waiver to
  the case the resume unit exists for.
- Diagnostics: `daemon standby fan stash:` (window closed by, lockout
  window/kind/captured/inputs, not replayed and why, dropped by, used up),
  `daemon resume: replaying the intent a fan lockout replaced`,
  `daemon auto-restore: resume replays a standby fan stash ... waived=` and the
  `daemon resume: result ... fanStashReplay=` line.
- Limits: a lockout that completes before the freeze (after
  `nvidia-suspend.service`, before the kernel suspends) is outside the window,
  because the daemon only sees the resume; a pre-freeze failure that completes
  after the wake is inside. Because `greencurve-resume.service` is
  user-enabled (`packaging/arch/greencurve.install`), if that unit is disabled
  or does not run on wake (for example when `nvidia-resume.service` fails), no
  `SERVICE_CMD_RESUME_RESTORE` reaches the daemon and the suspend window stays
  open until an explicit Apply or Reset closes it (repeated-failure lockouts in
  between are treated as inside that wake's window; confirmed stalls remain
  excluded). The stash is in memory only: a daemon restart before the restore
  keeps the old refusal. Not observed on hardware; whether NVML fan calls fail
  after a real wake is unverified.

## Startup-apply policy (introduced in protocol v13; current protocol v29)

What the daemon writes to the GPU when it starts is administrator-configurable,
not hard-coded. `RESTORE_LAST` is **zero**, so an absent or zero-filled record
behaves exactly as every pre-v13 build did.

| Mode | Behaviour at daemon start |
|---|---|
| `restore-last` (default) | Replay the committed `active.bin` intent, as before |
| `none` | Leave the GPU untouched; `active.bin` stays on disk, unreplayed |
| `profile` | Apply a stored snapshot bound to one exact GPU identity |

- **The daemon cannot resolve "slot N" itself.** `ProtectHome=yes` hides the
  user's `config.ini`, so the *client* loads the profile and sends a snapshot
  plus the exact `targetGpu`; `SERVICE_CMD_SET_STARTUP_POLICY` carries it in the
  existing `desired`/`targetGpu`/`profileSlot`/`source` fields plus a new
  `startupMode`.
- **The snapshot follows the profile it names** (v15). Because it is a
  snapshot, editing slot N used to leave the daemon writing the values captured
  when the policy was bound, forever, while the control still said "PROFILE N".
  The invariant now enforced by `source/startup_snapshot_policy.h` is: *while
  the policy is `profile N`, the stored snapshot equals the on-disk content of
  slot N, or the client says out loud that it does not.*
  - `SERVICE_CMD_REFRESH_STARTUP_PROFILE` replaces only the settings of an
    already-bound policy. It carries a slot and settings and is rejected if it
    carries a `targetGpu` or a `startupMode`: the mode, slot, display name and
    GPU binding are the daemon's. A refresh can therefore neither create a
    boot-apply nor move one to another slot or GPU — which is why saving a
    profile while a *different* GPU is selected cannot silently re-bind it.
  - The client pushes it after every write to the bound slot: the TUI's Save,
    and `--save-config`. Both reload the slot from disk rather than reusing the
    in-memory draft, so what boots is what the file says.
  - **Clearing the bound slot unbinds the policy** (client sets `none`) instead
    of leaving a deleted profile applying at every boot.
  - An offline daemon cannot be told, so the save reports that the boot-apply
    snapshot is now stale rather than reporting plain success.
  - Divergence is still *detected*, not assumed away: hand-editing `config.ini`
    is outside every push path. `linux_startup_snapshot_report()` reads the
    stored snapshot back with `GET_STARTUP_POLICY` and compares it with the
    profile using the shared `desired_settings_equal()`. The TUI evaluates it at
    start and after any write/policy change (never on the 1 Hz tick), renders
    `PROFILE N STALE` in red, and `--show-startup` prints both sides field by
    field.
  - **The snapshot travels in `ServiceResponse.startupProfile`, gated by
    `startupProfileValid` (v16)** — not in `desired`. v15 returned it in
    `desired`, which is the member the envelope defines as the *active* intent
    and which `daemon_stamp_state_envelope()` rewrites at the end of **every**
    request. The snapshot was therefore overwritten before it left the daemon,
    and the staleness check compared whatever was applied right now against the
    profile: applying anything other than profile N painted `PROFILE N STALE`
    for a snapshot that was perfectly in sync, and a genuinely stale snapshot
    read as fine whenever the applied intent happened to match. The whole
    detector was reporting on the wrong data.
    - The stamp owns `snapshot`, `controlState` and `desired`. A handler with
      something else to publish needs its own response member; there is no
      ordering that makes borrowing one safe.
    - Coherence is enforced at the trust boundary
      (`service_response_startup_profile_is_coherent`): the flag is a boolean,
      an unset flag means byte-zero settings, and a set flag is only accepted
      while the published policy really is `profile N` with a nonzero slot.
    - `daemon_publish_startup_snapshot()` fills it from `ctl.startupPolicy` — the
      *committed* record — for all three startup commands, so a set or refresh
      that failed to reach disk still answers with what will actually boot.
  - Client half: `source/linux_startup_sync.{h,cpp}`, shared by the TUI and the
    CLI. Daemon half: `daemon_handle_refresh_startup_profile()`.
- Persisted to `/var/lib/greencurve/startup.bin` through the same
  `store_record_atomic()` path as `active.bin`/`operation.bin` (same-directory
  temp, file fsync, atomic rename, directory fsync, root-owned 0600).
- The validator refuses a `profile` record without a real slot and an exact
  `pciInfoValid` GPU, and refuses a `none`/`restore-last` record that still
  carries a slot, a target or settings.
- **A corrupt/unreadable record fails closed to `none`**, never back to
  `restore-last`: a policy the administrator cannot read back is a reason to
  leave the GPU alone rather than write under a guess.
- The set path **and** the refresh path assign the in-memory copy **only after**
  the store succeeds, so a policy that never reached disk is never advertised as
  committed.
- `startupPolicyMode`/`startupPolicySlot` ride on every `ServiceStateEnvelope`,
  so a client renders the control with no extra round trip. Both are zero on
  Windows, which has its own logon coordinator. The stored *settings* are not in
  the envelope; reading them back is the deliberate extra round trip that the
  staleness check makes only when something can have moved.
- CLI: `--show-startup` (also reports snapshot-vs-profile divergence),
  `--startup-profile N|last|none`. **Startup apply** on the TUI's Profiles &
  Tools tab opens a picker for Last applied, Nothing, and each populated slot.
  `load_saved_profile_slots()` reads the bank once at open and shares the
  explicit slot loader's section presence check, including curve-only and
  fan-curve-only slots, unnumbered legacy slot 1, and imported documents.
  Selecting a slot reloads that slot from disk and resolves portable profiles
  against the shown GPU before binding. The editor's current slot, its draft,
  and active GPU settings are independent of the choice. The control shows
  `PROFILE N STALE` when the saved slot and daemon snapshot diverge.
- Diagnostics: the daemon logs the boot-applied snapshot's own values
  (`fanMode`/`fanPct`/`pollMs`/`hysteresisC`/offsets/power) on every set,
  refresh and boot apply. The client logs slot load failures and update
  results with the requested mode or slot, as well as refreshes and detected
  divergence.

## Debug log and crash breadcrumbs

`linux_debug_log.{h,cpp}` gives Linux the durable log Windows always had.

- Client/TUI write `greencurve_debug.txt` **next to the resolved `config.ini`**
  (the binary's folder by default). The daemon writes it into
  `/var/lib/greencurve/` — `ProtectSystem=full` mounts `/usr` read-only for the
  unit, so it cannot log beside its own binary.
- On by default (`LINUX_DEBUG_DEFAULT_ENABLED`, matching Windows). `[debug]
  enabled=0` in `config.ini` disables it; `GREEN_CURVE_DEBUG=0` wins over the
  config, any other value forces it on. `save_profile_to_config_path()`
  materializes the key so it is discoverable.
- Creates and reopens logs mode `0600` (and tightens an older permissive file on
  open), because they carry applied settings and diagnostic fingerprints.
- Rotates at 4 MB keeping one `.1` generation. Rotation **preserves the
  descriptor number** with `dup2()`, because the fatal-signal breadcrumb writes
  to that fd from a handler and a reallocated number could be the control
  socket.
- `dlog()` (daemon + client transport) routes through the same sink. Only the
  daemon mirrors to stderr; clients keep stderr clean, because it is the
  terminal the TUI is about to take over. This removed the
  `daemon client: connected ...` line that used to print over the user's shell.

### Diagnosing "I cannot reach the daemon"

The permission diagnostic itself is old, but it only ever reached the *caller*,
where the TUI shows it truncated in a status row for a single frame. It now
reaches the log as well:

- `linux_daemon_log_client_environment()` runs once per client process, before
  anything can fail: euid/primary gid, whether the `greencurve` group exists,
  whether this process actually has it, and the socket's type/owner/group/mode.
  It answers "was this user in the group" even for runs that succeeded.
- The remedy line (`sudo usermod -aG greencurve "$USER"`, then sign out/in) is
  printed **only when `access()` really fails**, and it is chosen by cause:
  missing membership, missing group (daemon never installed), or correct
  membership with wrong socket permissions. Advertising a remedy on a healthy
  run would send someone chasing a non-problem.
- Every failure path in `linux_daemon_send()` — connect, request write, header
  read, bad magic, version mismatch, body read, response validation, and a
  daemon-side rejection — logs its full message through
  `log_client_failure()`, **deduplicated on the message text** because the TUI
  polls at 1 Hz and would otherwise bury the first occurrence under hundreds of
  identical copies.
- Permission facts own copies of both error strings. `strerror()` storage may
  be reused by the next call; retaining two returned pointers could make the
  connect reason silently turn into the later metadata reason.
- Daemon side: a protocol mismatch logs the caller's pid, command, magic and
  version, and a malformed request logs the exact fields that failed
  validation (flags, operation id, origin, slot, startup mode, target validity,
  preconditions) rather than only setting `invalid protocol fields`.

## Crash diagnostics

`linux_crash_breadcrumb.h` gives the Linux binary the diagnosability Windows
already had from `SetUnhandledExceptionFilter` + the vectored handler. This
matters because the Linux build uses `-fexceptions -frtti` and `std::string`
(the INI parser in `linux_port.cpp` calls `substr`), while the tree contains no
`try`/`catch` at all — so a `bad_alloc` or `length_error` used to abort the
*root daemon* with nothing in the journal.

- `linux_install_crash_breadcrumbs(role)` installs handlers for `SIGSEGV`,
  `SIGBUS`, `SIGILL`, `SIGFPE`, and `SIGABRT`, plus a `std::set_terminate`
  handler. `main()` installs it as `cli` before parsing; the daemon relabels
  itself `daemon`.
- `linux_set_crash_phase()` records a static string (`daemon-init`,
  `daemon-serving`, `daemon-shutdown`) that appears in the breadcrumb.
- Handlers use `SA_RESETHAND` and then `raise()`, so the breadcrumb **never
  suppresses the crash** — core dumps and systemd crash accounting are
  unchanged.
- Handlers take `SA_SIGINFO` (F-LNX-CRASH, 2026-07-31), so the report carries
  `si_code`, `si_addr` and the fault's PC/SP from `ucontext_t` — x86_64 and
  aarch64 are read explicitly and any other architecture reports zeroes rather
  than a wrong struct offset. Without these the report named a signal but not a
  location.
- **There is still no in-process minidump writer on Linux, deliberately.** The
  binary artifact stays the kernel core (`core_pattern` / `systemd-coredump`),
  which the kernel writes correctly for a process whose own memory may already
  be corrupt. What Green Curve adds is everything needed to act on an address
  *without* the core: fault address, `si_code`, PC/SP, and the full
  `/proc/self/maps` (streamed with `read`/`write`), so a PIE address can be
  reduced to module+offset and resolved with
  `llvm-symbolizer --obj=greencurve.debug`. The report emits that command
  itself. `--probe` still reports `core_pattern` and whether `coredumpctl` is
  present.
- **`RLIMIT_CORE` is deliberately never raised.** Overriding a user's own
  `ulimit -c 0` to force a core is a side effect this program has no business
  having; a gate forbids `setrlimit(` in both files so it does not get "fixed"
  back in.
- **A crash report file lands next to `config.ini`** — which on Linux *is* the
  binary's directory by default (`default_linux_config_path`). The daemon uses
  `GC_DAEMON_STATE_DIR` instead, for the same reason its log does: systemd
  mounts `/usr` read-only for the unit (`ProtectSystem=full`). The rule is the
  pure `gc_linux_crash_dir()` in `crash_artifact_policy.h`, shared with Windows
  and asserted by the regression harness on either host; a config path with no
  directory component (i.e. `/proc/self/exe` was unreadable, so the CWD) is
  **refused** rather than used.
  - `source/linux_crash_report.{h,cpp}` is the startup half — it may format,
    read directories and unlink; `linux_crash_breadcrumb.h` is the handler half
    and may not. The split sits exactly on the async-signal-safety line: the
    **path** is formatted up front, and the **file is created by the handler**
    (`gc_crash_report_open_on_demand()`, `O_CLOEXEC`, `0600`) on the first byte
    it emits, because `open()` is async-signal-safe while formatting is not.
  - **Invariant (F-LNX-CRASH-LAZY): a report file exists ⇔ a crash wrote bytes
    into it.** Arming creates nothing. This is structural, not a cleanup step —
    a 0-byte-report spam bug (recorded in the engineering log) made it so, and
    why "close it on exit" cannot work (`execve` from the TUI relaunch, `_exit`,
    `SIGKILL`). Guards: `O_CREAT` is *forbidden* in `linux_crash_report.cpp`,
    `gc_crash_report_open_on_demand` and the zero-length-emit early return are
    *required* in `linux_crash_breadcrumb.h`.
  - `gc_signal_safe_emit()` returns before opening anything when
    `length == 0`, since creating the file is a side effect of emitting.
  - A `/dev/null` descriptor is reserved at arm time
    (`gc_crash_report_reserve_slot()`) and closed immediately before the real
    `open()`, so a crash *caused by* descriptor exhaustion can still write its
    report. System-wide `ENFILE` is still lost; stderr and the debug log carry
    the breadcrumb either way.
  - The fd slot is tri-state: `>= 0` open, `-1` not yet attempted,
    `GC_CRASH_REPORT_FD_FAILED` (`-2`) sticky failure, so a dying process does
    not retry a doomed `open()` once per emitted fragment. Re-arming clears it.
  - Rotation reuses the shared policy: 10 reports kept, ordered by the embedded
    timestamp. It runs at arm time and now counts only real reports —
    placeholders used to consume the budget and push genuine evidence out.
  - `linux_crash_report_close()` is **optional**; it only exists so
    `configure()` can re-arm onto another directory. Correctness never depends
    on a caller running it.
  - Arming logs `directory writable`/`directory NOT writable` from an
    `access(W_OK)` probe. Diagnostics only — `access()` answers for the real uid
    and misreads ACLs, so it must never gate the report.
- The report also appends to the debug log, because a desktop-launched TUI has no
  stderr anyone can read. All breadcrumb state sits in non-static `inline`
  functions whose local statics have one instance across the whole program, so
  one publication covers every TU: `linux_debug_log.cpp` publishes its crash
  descriptor (2026-12-26 section), `main()` publishes the report path. Gates
  forbid a second publication of either.
- Output goes to `STDERR_FILENO` through `write(2)` only. Guards forbid
  `snprintf`/`fprintf`/`strsignal` (build.py) and `malloc(`/`backtrace`
  (linux_gates.py) in this header — the latter pair because a `backtrace()`
  helper would drag in allocating, lazily loaded stack-walking machinery. Integers and
  hex are formatted by hand; the integer formatter was verified against `printf`
  across `LONG_MIN`/`LONG_MAX` under UBSan.

### Debug symbols (F-LNX-SYMBOLS, 2026-07-31)

Until this, `LINUX_FLAGS` carried a bare `-s` and **nothing was extracted**: the
shipped binary had neither `.symtab` nor DWARF, and no file anywhere matched it.
A systemd-coredump core — and the PC in the crash report — were correct and
completely unsymbolizable.

- The Linux build now compiles with `-g -gdwarf-4` plus the same
  `-ffile-prefix-map`/`-fdebug-prefix-map`/`-fdebug-compilation-dir` the Windows
  ARM64 path uses, and links with `-Wl,--build-id=sha1`.
- `crash_artifacts.extract_linux_symbols()` runs post-link:
  `zig objcopy --strip-all --extract-to` writes
  `dist/symbols/linux-<arch>/greencurve.debug`, adds a `.gnu_debuglink` to the
  shipped binary, and strips it. Input and output paths must differ — objcopy
  opens the output first and truncates its own input otherwise (`TRUNCATED_ELF`).
  `zig objcopy` rather than `llvm-objcopy` so the Linux build does not depend on
  the Windows toolchain being downloaded.
- Verification is a hard build failure, not a warning: the symbol file must
  exist, be ≥ 4 KiB, and carry the **same GNU build-id** as the shipped binary —
  a mismatched `.debug` is one `coredumpctl`/gdb silently refuse to use, which
  looks exactly like having no symbols.
- Extraction and stripping happen **before** `verify_release_binary()`, so the
  private-workspace-path scan still runs strictly against the bytes that ship.
  Symbols live outside the release payload and are not packaged.

## systemd unit: persistence directives

`--service-install` writes two units. Parity target is the Windows service's
`SERVICE_AUTO_START` plus `SC_ACTION_RESTART` x3 at 2s/5s/10s with
`dwResetPeriod` 600 (`main_service_install.cpp`).

| Directive | Why |
|---|---|
| `Restart=always` | The daemon exits **0** for any stop signal, so under the old `Restart=on-failure` an out-of-band `kill -TERM` left the machine with no GPU control and systemd declining to act — while the same thing on Windows (`TerminateProcess`) is precisely what the SCM restart actions cover. `systemctl stop` still wins: systemd never restarts a unit it stopped. |
| `RestartSec=2` | Matches the SCM's first restart delay. The 2s/5s/10s escalation is deliberately **not** reproduced: `RestartSteps=`/`RestartMaxDelaySec=` need systemd ≥ 254 and would emit "Unknown key name" on older managers for a benefit the start limit already covers. |
| `StartLimitIntervalSec=600` / `StartLimitBurst=5` (in `[Unit]`) | systemd's 5-in-10s default is tripped almost immediately by a service with a 2s `RestartSec=`, and **once tripped the unit stays `failed` until someone runs `systemctl reset-failed`** — the SCM's reset period re-arms by itself. A ten-minute window gives the same shape: spaced-out driver events each get a fresh restart, a tight crash loop still stops. Note these keys belong in `[Unit]`, not `[Service]`. |
| `WatchdogSec=120` | A wedged serve loop used to sit there `active` while nothing re-asserted the fan. Generous on purpose: a VF apply with per-point readback verification is the longest thing that runs between two pings. |
| `After=nvidia-persistenced.service` | Ordering only, no `Wants=`, so a machine without it is unaffected rather than having a service started for it. |
| ~~`After=multi-user.target`~~ | **Removed.** The unit is `WantedBy=` that same target, so ordering after it scheduled Green Curve dead last in boot, behind every other service that might touch the GPU — plausibly a contributor to the boot-time race with another GPU tuning daemon described in the open questions below. |

`--service-remove` disables and deletes both units and runs `systemctl
reset-failed` on them, because a unit that spent its start-limit budget stays
`failed` until someone clears it and an uninstall is exactly when that
bookkeeping stops being useful.

### Watchdog protocol

`linux_systemd_notify.cpp` resolves `NOTIFY_SOCKET` **into a static** and then
unsets the variable, instead of re-reading it per send. The unset is what stops
a child process from notifying the manager on our behalf, but the watchdog has
to keep sending long after it — reading the env var per ping would have made
`WatchdogSec=` silently dead.

- `WATCHDOG_USEC` is the full deadline; the ping goes at half of it, clamped to
  `[20 ms, 1 h]` so a manager-configured sub-millisecond interval cannot turn
  the serve loop into a spin.
- `WATCHDOG_PID`, when present and not this process, disables pings entirely
  rather than keeping a unit alive from the wrong process.

## systemd sandboxing

The generated unit adds `ProtectSystem=full`, `ProtectHome=yes`,
`PrivateTmp=yes`, `ProtectControlGroups=yes`, `ProtectKernelLogs=yes`,
`RestrictSUIDSGID=yes`, `RestrictNamespaces=yes`, `RestrictRealtime=yes`,
`RestrictAddressFamilies=AF_UNIX`, `SystemCallArchitectures=native`, and
`LockPersonality=yes`.

Deliberately **not** applied, each pinned by a `forbid_text` guard so a future
"harden everything" pass cannot silently break the driver:

| Directive | Why not |
|---|---|
| `PrivateDevices=yes` | hides `/dev/nvidia*` |
| `MemoryDenyWriteExecute=yes` | the NVIDIA user-mode stack maps W+X pages |
| `ProtectSystem=strict` | the driver resolves libraries and state under `/usr` and `/sys` |
| `ProtectKernelTunables` / `ProtectKernelModules` | driver state lives under `/proc/driver/nvidia` |

**Verified on hardware 2026-07-27** (RTX 5070, Arch, driver 610.43.03): the
daemon reaches `READY=1` and publishes `healthy` with the full directive set
applied. `systemctl status` reports active/running with a fresh VF snapshot, so
none of the retained directives block the driver.

## Usage

```bash
greencurve --probe                  # confirm NvAPI+NVML, GPU, family, OC range
greencurve --self-test              # read-only validation of the apply path (arm64 pre-flight)
greencurve --clk-domain-dump        # raw read-only clock-domain report to stdout
sudo ./greencurve-setup.sh install  # install + verify + group enrollment + desktop entry
sudo greencurve --service-install   # the privileged step on its own
greencurve --tui                    # edit + apply via the daemon
greencurve --apply-config           # apply the selected profile
greencurve --reset --apply-config   # reset OC/UV to driver defaults
greencurve --show-startup           # what the daemon applies at startup
greencurve --startup-profile 3      # ... make that saved profile 3
greencurve --resume-restore         # re-apply after suspend (the resume unit does this)
sudo greencurve --service-remove
```

The standalone clock-domain capture needs no daemon and does not persist GPU
selection or change settings. It retains raw responses that normal tuning
cannot interpret. See [GPU backend capture](gpu-backend.md#raw-clock-domain-capture-2026-10-29)
for the one-command reporter request, read-only argument contract and fixtures.

`tools/greencurve-setup.sh` ships inside the Linux archive (a `.tar.xz`, see
[build.md](build.md)) next to the binary, LF-terminated and mode `0755`. Both
properties are load-bearing and both were once host-dependent: the script is
copied out of a working tree that is CRLF on Windows, and neither `os.chmod` nor
7-Zip can put a Unix executable bit into an archive on that host. A CRLF copy
does not run at all (`env: 'bash\r': No such file or directory`), and a
non-executable `greencurve` fails the wrapper's own `require_binary`
(`[ -x "$BINARY" ]`) before anything is installed. Packaging now normalizes the
text and writes the mode into the tar header; `verify_linux_tarball()` reads
both back.

It defers everything privileged to `--service-install` (which owns staging, the
group, the unit, and the socket/protocol verification) and adds only the two
things the binary deliberately refuses to do itself: `usermod -aG greencurve`
for the invoking `$SUDO_USER`, and a per-user `.desktop` entry. `uninstall`
keeps `/var/lib/greencurve` and the group unless `--purge` is given, because a
reinstall is the common case and a discarded tuned curve is unrecoverable.
The root wrapper performs desktop-directory creation and the atomic
temp-file/rename entirely through `runuser`; root never follows a path or
desktop-file symlink in the user-controlled home tree.
The generated `Exec=` value quotes and escapes the installed binary path, so a
path containing spaces remains one argument under Desktop-entry parsing.

`--service-install` registers systemd with `ExecStart=/usr/local/libexec/greencurve/greencurve --daemon`; it no longer points the root daemon at the caller's current executable path. Upgrades are in-place and do not require `--service-remove` first.

## TUI (`--tui`)

Dependency-free raw-terminal editor for configured intent plus hardware
readback. The design
invariant now lives in the full `linux_tui_layout*` family:

- **Pseudo-GUI workflow:** four fixed tabs expose VF Curve, Fan Curve,
  Profiles & Tools, and Advanced clocks. The Advanced tab edits XBAR clock,
  XBAR MSVDD, SYS clock, and video clock with live readback/measurement and
  domain-aware disabled states. Unsupported online rows never fabricate zero
  readback or expose edit actions; offline profile-only editing remains
  available. The VF tab has a Braille graph, selected-point card,
  absolute target-MHz fields, live/base/delta/rule columns, GPU offset, excluded
  low-point count, memory offset, power limit, and Windows-compatible
  OFF -> tick/FLATTEN -> dot/PIN tail semantics. Graph clicks select the nearest
  voltage point; deliberate graph dragging is not accepted as an editing source.
  The fan tab provides Auto/Fixed/Curve modes, live telemetry, a fan graph,
  poll/**Curve downshift** fields, eight enabled temperature/percent points,
  a Native zero-RPM toggle, and an independent 2-30C **Off gap** field. The
  first point is the fan-ON temperature, ON minus Off gap is fan-OFF, and the
  panel shows both computed temperatures plus the firmware-minimum duty caveat.
  Profiles
  provides Load/Save/Clear/Reset Draft plus Probe, Assets, and live text/JSON
  exports.
- **Scripted fan edits are partial and transactional.** Linux CLI parsing keeps
  an explicit fan-field mask, so `--fan-zero-rpm 1` selects Curve mode but
  preserves the selected profile's custom points, ON/OFF temperatures, both
  hysteresis values, and polling interval. `--fan-zero-rpm-hysteresis` changes
  only the OFF gap. After merging, an invalid curve is rejected without
  changing the profile instead of being normalized back to defaults.
- **The VF graph carries labelled axes** (2026-07-30). Clock (MHz) runs down the
  left margin, right-aligned on the gridline rows plus the bottom row; voltage
  (mV) runs along the row directly below the plot, with the unit riding on the
  highest tick. The panel previously ended with a single centred
  `450-1240 mV  •  180-3187 MHz` summary, so the two endpoints were the only
  numbers on it and nothing in between could be read off the trace.
  - The clock margin is taken out of the **plot's own width**
    (`TUI_GRAPH_Y_LABEL_WIDTH`, 5) and only when the plot still clears
    `TUI_GRAPH_MIN_PLOT_WIDTH` (12) afterwards, so a narrow terminal drops the
    labels rather than the graph. The MHz unit sits on the free row between the
    panel title and the plot, so naming the axis costs no plot row — the graph
    is 4 rows tall at the medium breakpoint and cannot spare one.
  - `graph_column_voltage()` is the inverse of the mapping the trace **and**
    `tui_nearest_graph_point()` use, so a tick cannot name a different voltage
    than a click on that column selects. Assertion 2076 checks exactly that.
  - Ticks are placed **right to left** and each needs a blank column on either
    side or it is dropped. Highest-voltage-first is deliberate: an earlier
    version reserved the right edge for a standalone `mV` and silently
    suppressed the maximum voltage, which is the number a reader looks for.
- **A numeric field's contents are pre-selected on entry** (2026-07-30).
  `tui_begin_edit()` seeds the buffer with the current value, and the character
  handler used to append unconditionally — so clicking a field showing `100` and
  typing `50` produced `10050`, and the value had to be cleared by hand first.
  The rule is `linux_tui_edit_policy.h`:
  - entering a field selects the whole value, so the first accepted keystroke
    replaces it; the selection renders in `TUI_STYLE_FIELD_SELECTED` (inverted
    against `FIELD_ACTIVE`) so the state is visible rather than discovered by
    typing;
  - clicking again into the field that is **already open** drops the selection
    and keeps the buffer, so typing amends the number. That path deliberately
    does **not** commit and reopen: a commit would push the value through the
    field's clamping and discard a partially typed number;
  - a rejected keystroke (a letter, a sign after the first position) leaves both
    buffer and selection untouched — it must not be the thing that silently
    discards a value the user can still see highlighted;
  - backspace over a selection clears the whole value, as in any GUI field.
- **One exact cell grid owns paint and input.** Every cell has one display glyph
  and style, and every action rectangle is registered against those same cells.
  `tui_layout_actions_valid()` rejects any out-of-bounds or overlapping hitbox.
  UTF-8 display-column helpers keep degree/check/dot glyphs one terminal cell.
  There is no independent printed-line or mouse-row counter to drift.
- **A graph is the rightmost panel on its rows** (2026-12-01). The grid is
  exact, but the terminal's DRAWING is not: the VF graph's Braille cells
  (U+2800..U+28FF) and the fan graph's diagonals (U+2571/U+2572) are missing
  from many monospace fonts, and a terminal that draws the fallback glyph at
  its own advance instead of snapping it to the cell shifts the rest of that
  row on screen, while SGR mouse reports keep naming grid columns. Observed on
  a Pop!_OS notebook with the window maximized (wide breakpoint): the row
  holding a flattened VF trace drew the controls panel about 20 columns right
  of its hitboxes, about a quarter cell per Braille glyph, so steppers and
  tail-mode buttons "could not be clicked". The wide VF and fan tabs therefore
  place controls left and the graph right (`tui_draw_vf_tab()`,
  `tui_draw_fan_tab()`); compact/medium already stack the graph above the
  controls. Invariant, checked over a 72x24..320x90 matrix on every tab: no
  action rectangle has a graph glyph to its left on any of its rows
  (`tests/tui_graph_row_hit_tests.cpp`, 14530-14538; 14531 fails on the old
  wide layout). The graph's own click-to-select still maps grid columns, so in
  such a terminal it may select a point slightly left of the drawn trace; that
  is cosmetic and limited to the graph. The renderer logs one
  `tui: layout WxH breakpoint=old->new actions=N` line per breakpoint change.
- **Live sensor strip** (2026-12-01): header row 2, right of the GPU
  selector, shows what the driver is doing now (`draw_sensor_strip()`,
  formatter `live_sensor_strip.h`, readings from protocol v40, see
  gpu-backend.md "Live sensors and the estimated core voltage"): graphics
  clock, the ESTIMATED core voltage with its VF point (cyan, always "est"),
  temperature, power draw (`/limit` only when the board has one), fan %/rpm or
  `no fan control`, memory clock, load. Why there: it is visible on every tab
  and costs no row (the 72x24 minimum has none to spare), and it holds plain
  ASCII plus the degree sign only, so no new fallback-font glyph and no graph
  on that row. With the strip on, the selector shrinks to 28/36/48 columns
  (compact/medium/wide), leaving 35/55/83+ columns; segments are dropped whole
  (load, memory, fan, power, temperature, voltage; the clock last), and at
  72x24 clock, estimate, temperature and power remain. `i` or a click on the
  row switches between the strip and the old `N VF pts | phase | generation`
  line (`ACTION_SENSOR_TOGGLE`, remembered as `[ui] live_sensors` in
  config.ini through `save_linux_ui_int()`); offline it falls back to that
  line instead of stale numbers. Unread values show as `--`. One
  `tui: live sensors available=...` debug line per change of which readings
  work or of the estimate's state. Tests 14600-14624
  (`tests/tui_sensor_strip_tests.cpp`); the graph-row matrix
  (`tests/tui_graph_row_hit_tests.cpp`) now runs with the strip on.
- **Responsive sizing:** 72x24 is the minimum of the full interface. Compact (<100), medium
  (100..139, or wider but under 36 rows), and wide (>=140x36, typically a
  maximized window) layouts reflow controls, graph/table
  widths, and virtualization while preserving a fixed header, tabs, action bar,
  and status row. The compiled layout matrix covers 72x24 through 220x70 on all
  tabs and checks exact cell count plus disjoint in-bounds controls.
- **Below 72x24 (2026-12-11):** rule: a key acts only when the screen shows
  what it acts on. From 40x8 up the mini view (`linux_tui_layout_mini.cpp`,
  `TUI_BREAKPOINT_MINI`) shows GPU, state, sensors, the slot label, Load,
  Apply, Refresh, Quit and a word-wrapped status; it draws the two-button
  questions itself and names `Esc` for a dialog it cannot draw. Save is
  refused there because the draft's values are not shown
  (`linux_tui_small_terminal.h`). Below 40x8 `layout.tooSmall` is set, no
  control exists, and `tui_handle_event()` drops everything but `Esc` and `q`
  before any dialog, edit or shortcut sees it; those keys used to stay live
  behind the resize notice. The ignored-input and refused-Save paths log one
  line each. Tests 14860-14882 (`tests/tui_mini_view_tests.cpp`).
- **Mouse:** SGR mouse (`?1000h`/`?1006h`) accepts left-button press for every
  interactive control. Wheel events are handled separately as scrolling and
  can never activate a control. Mouse hit testing consumes the same layout that
  was rendered.
- **Keyboard:** Tab/Shift+Tab are linear focus traversal; arrows are spatial
  traversal; Enter/Space edits or activates; Page Up/Down virtual-scrolls the
  current table; Ctrl+Page Up/Down switches tabs; Home/End selects the first/last
  VF point; F1 opens help; `g`, `s`, `l`, `r`, `1`..`5`, `q` provide direct
  actions, and `[`/`]` select the previous/next saved slot without loading it
  (the footer's `[<] SLOT n [>]`, config-profiles.md "Linux TUI slot
  selection, Load, Save and the editor's slot"). Numeric fields accept direct typing plus arrow stepping.
- **Intent and hardware are separate:** startup adopts the daemon's active
  Green Curve intent for editable target fields, but active intent is ownership
  metadata, not evidence that another controller has not overwritten hardware.
  `compare_intent_to_readback()` independently compares P0 GPU/memory offsets,
  power, fan policy/target, and owned VF/lock points. Under a HARD pin the
  anchor and every point above it are **not** owned for this comparison
  (`intent_point_is_hard_pin_tail()`), matching the apply-time verifier's
  tail skip: the pin's locked clock range owns that frequency, and its
  offset-programmed tail drifts with the driver's temperature-dependent base
  curve (observed on an RTX 5070: +35 MHz at the anchor and +103 MHz at the
  top point after cooling from 69 C to 35 C, with the clock still held at the
  pin). Holding those points to the pin frequency was a false
  `HARDWARE OVERRIDDEN`. A FLATTEN tail is still compared with its lock MHz.
  Design limit: NVML has no locked-clock getter, so a hard pin with no other
  owned VF point reports partial readback, and the pin itself is evidenced
  only by the apply's clock witness. **Inert requests are satisfied, not
  unavailable** (2026-12-01): a saved profile always carries
  `power_limit_pct` and `fan_mode`, and on a board with no power target or no
  controllable fan the board-default power and Auto fan request nothing the
  board could hold differently. Apply, the daemon gate and the TUI gates
  already treated them as inert (`service_inert_request_domains.h`); the
  comparator now uses the same helpers and reports them in
  `IntentReadbackStatus::inertDomains`, so a Pascal notebook (available
  domains `0x37`) no longer reads `READBACK PARTIAL` (`unavailable=0x48`)
  after every clean apply. Non-default power, Fixed/Curve fan, an unprobed fan
  domain, and a board that does expose a power surface keep the ordinary
  comparison. Invariant: a READABLE power target is compared before the inert
  rule is consulted, even when the power domain is not writable, so a limit
  another tool changed reads as overridden (14525-14526); inert applies only
  when nothing can be read. The fan rule cannot shadow a readback (inert needs
  `fanCount == 0`, readback needs `fanCount > 0`; 14527). The TUI logs one
  `tui: intent readback diverged=...` line per change of the readback state
  (masks with domain names, inert mask, max VF delta, first diverged point,
  skipped hard-pin points, GPU temperature); regression codes 14500-14509
  (`tests/intent_readback_hard_pin_tests.cpp`) and 14510-14527 (`tests/intent_readback_inert_tests.cpp`). The header and panel titles
  show `INTENT MATCHES HW`, `READBACK PARTIAL`, or `HARDWARE OVERRIDDEN`;
  the header's connection banner appends the affected domains in the
  self-test vocabulary (`READBACK PARTIAL: vf-curve,clock-lock`,
  `tui_readback_banner()`), falling back to the bare label when the names
  would not fit;
  configured fields are explicitly labeled targets and actual scalar values
  remain visible. An override preserves the draft/intent for review and is
  **never automatically reapplied**; only explicit Apply writes again.
- **Live authority:** startup adopts the daemon's control/active-intent
  state before consulting the saved GPU target, not a profile. A saved target
  is selected only when it does not conflict with another GPU's active intent;
  otherwise the active owner remains attached so Reset is reachable. On a
  previously unselected multi-GPU daemon, the first forward/backward action
  explicitly selects the first/last adapter rather than inheriting the
  telemetry fallback. Loading a profile is explicit. Every draft binds to the
  accepted service instance, GPU generation, and exact GPU identity; only
  VF-dependent drafts also bind to topology. A daemon restart detaches every
  draft, while a topology change detaches only VF-dependent drafts. Offline,
  recovering, degraded, and ready states render separately with the typed
  health reason and remediation. VF editing is disabled without fresh VF data,
  while drafts limited to advertised independent NVML domains remain usable.
- **Profile fidelity:** Linux profile save/load round-trips `lock_mode` and
  `lock_tracks_anchor`. Older locks that omitted the mode, plus contradictory
  affected records with an enabled lock and `NONE`, recover as `FLATTEN`;
  explicit `HARD` remains hard-pin intent. Clearing a slot also removes
  selected/applied/app-launch/logon references to it and updates the legacy
  startup mirror.
- **Live curve dump:** `--dump-live` and `--json-live` also report the live
  sensors (`Live sensors:` / `Live fans:` / `Estimated core voltage:` lines;
  JSON `live_sensors` with `null` for unread values and
  `estimated_voltage.measured: false`). They report configured intent,
  actual GPU/memory/power/fan readback, checked/overridden/unavailable/inert
  domain masks (text adds a `Readback domains:` line with the names whenever
  one is non-zero; JSON adds `inert_domains`), maximum owned-VF delta, and
  every populated point with
  voltage/base/live/offset/target MHz, ownership, match state, mode, and rule.
  The TUI exposes equivalent local exports from Profiles & Tools. `--dump` and
  `--json` remain saved-profile exports.
- Graphics-domain boundary diagnostics are state transitions, not telemetry:
  the backend logs the first observed/truncated boundary and any later boundary
  change, never one identical line per one-second refresh.
- **Rendering:** changed-row diffing avoids whole-screen repaint during the
  one-second live refresh. Supported terminals additionally receive the
  synchronized-update escape around each batch, preventing partial frames.
  Truncated UTF-8 is consumed as one byte, so malformed terminal/status input
  cannot advance the renderer beyond the string terminator.
- **Crash-safe restoration:** a small parent process owns the original termios
  and terminal presentation state while the child runs the TUI. Fatal signals
  terminate the child normally; after `waitpid`, the parent restores termios,
  cursor, mouse mode, and alternate screen using normal APIs. SIGINT/SIGTERM
  handlers only set `sig_atomic_t` state; no stdio/terminal API runs in a signal
  handler. The parent restores **only when the child left the terminal
  modified** (termios compared against the pre-fork copy; the child is already
  reaped, so nothing races).
- **Exit hands the terminal back in one write.** `TUI_PRESENTATION_RESTORE` is
  the single definition of the restore sequence and ends with `\r\n`. Three
  behaviours were removed together because each was wasteful on its own and the
  combination produced the reported "needs one extra keypress" symptom on
  Konsole: an empty synchronized-update batch on an unchanged diff (the usual
  case during the 1 s live refresh), a render after `q` had already cleared
  `running`, and the supervisor's unconditional duplicate restore. Measured
  cause: a write ending *exactly* at `ESC[?1049l` left Konsole not painting the
  next write until further output arrived.
- **Scrolling stops at both list ends and stays where the user put it.** Three
  independent defects had to be fixed before the wheel behaved; fixing only the
  first left it looking like the list "wrapped back to the beginning":
  1. Both scroll paths clamped to `VF_NUM_POINTS - 1` instead of the last page
     of *populated* points. `tui_vf_max_first_visible()` is the pure bound (the
     index of the `visibleRows`-th populated point counted from the end, since
     the table skips unpopulated indices); the wheel and Page Up/Down share it
     through `tui_clamp_vf_scroll()`. The fan list uses
     `FAN_CURVE_MAX_POINTS - layout.fanVisibleRows`.
  2. `reveal_selected_point()` ran on **every** render, so any scroll that moved
     the selection off screen was undone on the next frame. It is now gated by
     `tui_selection_needs_reveal(selectedPoint, revealedPoint)` — reveal on
     *select*, never on render. `TuiState::revealedPoint` starts at -1 so the
     first frame still reveals.
  3. `tui_refresh_service()` clamped `vfScroll` down to `selectedPoint` once a
     second, which snapped the view back on the live-refresh tick. It now
     re-clamps against the end of the list instead.

  Measured before the fix (selected point 76, 16 visible rows): the view walked
  61 -> 64 -> ... -> 76 and jumped straight back to 61, forever. After: it runs
  to 111 (last page, point 126 on screen) and holds there, and wheel-up holds
  at 0.
- **The driver's flat low-voltage floor is not listed.** On this RTX 5070
  points 0..44 are every one of them 180 MHz at rising voltage: 45 identical
  rows that cannot be meaningfully edited, because a target written there is
  clamped straight back to the floor. `tui_vf_first_listed_point()` is the pure
  lower bound used by the table, both scroll clamps and the reveal, so the floor
  cannot be reached by scrolling either. Three safeguards keep this from being
  data loss: the count is stated in the panel header (`45 flat pts hidden`); a
  selection inside the floor (a profile lock, a graph click) *lowers* the bound
  so what the user points at is never invisible; and a run shorter than
  `VF_MIN_FLAT_FLOOR_RUN` (4) is not a floor at all, so an ordinary rising
  curve is never trimmed and a wholly flat curve never produces an empty
  table. Since 2026-11-12 the floor comes from the shared
  `vf_floor_topology_compute()` (`source/vf_writable_point_policy.h`, the rule
  the Windows editor and both planners use; the TUI-local constant is gone),
  and the daemon binds it per topology in `LinuxGpuState::vfFloor`.
- **Curve requests are planned before the transaction (2026-11-12).**
  `linux_backend_curve_plan()` (`source/linux_backend_curve_plan.h`) runs the
  shared planner over the daemon's snapshot before
  `linux_execute_transaction()`; a proven refusal returns with the planner's
  message and no phase runs (`apply: curve plan refused before any write`).
  Points the request cleans up are judged at stock, HARD locks check each tail
  point's absolute target, and the prefix is not checked for HARD locks.
- **Linux VF baseline reset and post-write verification now match Windows
  (2026-11-12).** `LINUX_MUTATION_RESET_BASELINE` used to clear the NVML
  graphics/memory scalars but never the per-point VF curve offsets, so a
  point the next profile does not re-boost kept the PREVIOUS profile's raw
  offset (it never appears in that transaction's write set at all).
  `linux_apply_reset_baseline_vf_curve()` (`source/linux_backend_apply_context.h`)
  now zeroes every populated point whenever `resetOcBeforeApply` is
  requested, matching Windows' unconditional `reset_oc_before_gui_apply()`
  contract, then re-reads the settled curve so the following build measures
  the fresh stock baseline; `linux_curve_rebuild_keeps_shape()` still gates the
  curve phase on an unchanged write set. `apply_curve_offsets_verified()`
  (`source/linux_backend_vf_write.h`) no longer silently clamps a write-time
  target into the surface's own range: the shared planner already proved
  representability before any setter ran, so an out-of-range target now
  refuses outright instead of landing on a different value than planned.
  `linux_build_curve_targets()` tags each written point as absolute-intent
  (a flatten/hard-lock anchor, a flatten tail point under the uniform-minimum
  strategy, or an explicit non-offset-derived typed point) or offset-intent
  (everything else, including a hard-lock tail -- the pin is the safety
  contract there, not a flat raw table), and `linux_apply_verify_curve_write()`
  re-reads the curve after a successful offset write and checks every
  absolute-intent point's resulting frequency against its target with the
  same quantization-aware tolerance Windows uses
  (`source/curve_point_verify_policy.h`, shared by both platforms). Because
  `LINUX_MUTATION_LOCK` -- which releases the F-APPLY-CEILING transition
  ceiling -- only runs if the curve phase returned true, this also closes the
  gap where the ceiling could be released on an offset-converged but
  frequency-wrong curve. No fake-driver harness exercises the complete
  `linux_backend_apply()` transaction yet (open follow-up); the new behavior
  is covered at the pure-function level in `tests/linux_vf_write_tests.cpp`
  (7940-7948).
- **Save names an omitted external curve (2026-11-12).** A staged draft with
  no curve or lock intent saves no curve; when the GPU carries programmed
  points Green Curve did not set, the status line says so instead of a plain
  "Saved" (config-profiles.md, "Save names what it leaves out").
- **A layout with no VF table carries no scroll information.** `draw_vf_table()`
  is the only writer of `layout.vfVisibleRows` and `build_tui_layout()` zeroes
  the layout every frame, so on the Fan or Profiles tab it reads zero. Treating
  that as "the maximum offset is 0" made the 1 Hz refresh rewind the list to the
  start of the curve *every time the user visited another tab*; coming back then
  showed the floor, because the selection had already been revealed once and so
  was not revealed again. `tui_clamp_vf_scroll()` now returns the candidate
  unchanged when there are no rows to clamp against.
- **The reveal top-aligns the selection with bounded context.**
  `tui_vf_reveal_first_visible()` starts the view `visibleRows / 4` populated
  points above the selection, clamped to the end of the list. The old rule
  walked back a *whole page*, putting the selection on the last row: on this
  RTX 5070 points 0..44 are all 180 MHz (the driver's flat low-voltage floor),
  so a tall terminal filled its entire table with identical rows and pushed the
  part of the curve being edited off the bottom. Measured at 77 rows: the list
  used to open at point 29, now it opens at 64.
- `reveal_selected_point()` returns whether it could act. A reveal attempted
  while offline or before the table has been laid out must **not** be recorded
  as done, or the selection would never be brought on screen once the daemon
  arrives.

## Desktop launch

Double-clicking the binary in a file manager gives it no controlling terminal,
and the TUI used to print "requires an interactive terminal" to a stderr nobody
could see and exit 1.

- `linux_terminal_should_relaunch()` requires **both** stdin and stdout to be
  non-tty plus a live `WAYLAND_DISPLAY`/`DISPLAY`. A single redirected stream
  (`greencurve --tui > log`) is still a terminal launch, and a headless session
  keeps the old error.
- `linux_terminal_select()` walks the colon-separated `XDG_CURRENT_DESKTOP`
  tokens (KDE -> konsole, GNOME -> ptyxis/kgx/gnome-terminal, XFCE, MATE, LXQt,
  LXDE, Deepin, COSMIC, sway/Hyprland -> foot/alacritty/kitty) and then a
  generic fallback list headed by `x-terminal-emulator`.
- Only emulators with a documented argv flag are listed, so the launcher
  `execvp()`s a fixed vector and **never builds a shell string**: `-e`, `-x`
  (xfce4/mate/terminator, whose `-e` takes one string), `--`, bare, and
  `start --` for wezterm.
- The relaunch appends `--from-desktop`, which both prevents recursion and makes
  a non-zero exit hold the window open ("Press Enter to close"); a clean `q`
  exits immediately so the terminal window closes. The generated `.desktop`
  entries quote/escape their executable path and pass the same flag.

## ARM64 support + robustness (no arm64 hardware to test on)

The build is fully cross-compiled + link-verified for `aarch64-linux-gnu`; these
measures maximize the odds it works on real arm64 NVIDIA hardware:

- **Compile-time layout proof.** `gpu_core.h` has `offsetof`/`sizeof`
  `static_assert`s on every private NVAPI/NVML struct (incl. the bitfields) + a
  little-endian assert. Because the arm64 binary is cross-compiled here, any
  AAPCS64 layout divergence **fails `python build.py`** — verified identical on
  x64 and arm64.
- **Read-only self-test** (`--self-test`, `linux_backend_self_test`): exercises
  getInfo + getStatus (curve) + **getControl (the same struct writes use, read
  without writing)** + NVML ranges, and reports whether the write struct version
  is accepted — a safe pre-flight that needs no GPU changes.
- **Write fail-safe:** atomic info/status/control reads validate accepted buffer
  versions, masks/counts, sane MHz/mV, and ordered voltage topology; a valid
  applied curve may have non-monotonic live frequency. A stale or malformed
  snapshot makes the entire relevant request fail in preflight with zero
  writes. NvAPI negative error codes (`-9` =
  INCOMPATIBLE_STRUCT_VERSION) are named in logs.
- **Driver inspection (no hardware):** `python build.py --inspect-aarch64-driver
  <extracted-driver-dir>` confirms a given aarch64 driver ships
  `libnvidia-ml.so` / `libnvidia-api.so` and exports the symbols we resolve
  (reads aarch64 ELF with the bundled `llvm-nm`).

### Support matrix
| Platform | Status |
|----------|--------|
| Linux **aarch64 + discrete NVIDIA GPU** (Grace, Altra+RTX, ARM workstation) | Target; NVML present, NvAPI VF path likely (verify per driver with `--inspect-aarch64-driver`) |
| Linux **Tegra/Jetson** | **Unsupported** — integrated GPU / L4T stack, no NVML; probe detects `/etc/nv_tegra_release` and says so |
| **Windows arm64** | Builds/runs, but no NVIDIA Windows-on-ARM dGPU driver yet → `--probe` reports "not found" (future-proofing) |

## Group enrollment and the messaging that goes with it

`greencurve-setup.sh install` **does** enroll the invoking account
(`usermod -aG greencurve`); that has always been the wrapper's job, since the
binary deliberately refuses to modify accounts on its own.

Two things were wrong around it, fixed 2026-07-28:

- **Account resolution gave up too early.** `target_user()` documented a
  fallback to "the owner of the login session" that was never implemented — it
  checked `GREENCURVE_USER` and `SUDO_USER`, then returned empty. A plain root
  shell (`su -`, `sudo -i`, a root console) therefore enrolled nobody and
  printed the manual command instead. The chain is now
  `GREENCURVE_USER` → `SUDO_USER` → `logname` → sole non-root `loginctl`
  session, with every candidate filtered through `usable_account()`: it must
  exist, not be root, and have UID ≥ 1000. Enrollment grants GPU
  overclock/undervolt control, so ambiguity (two logged-in users) deliberately
  yields nothing rather than a guess.
- **The install summary prescribed `usermod` unconditionally.** It told users
  who were already enrolled to fix a non-problem, and in the wrapper flow it
  printed the command on the line immediately before the script ran it. This is
  the same rule `linux_daemon_transport.cpp` already stated for the client
  diagnostic — *"advertising usermod on a run that works would send someone
  chasing a non-problem"* — now applied to the installer.

The decision is pure and testable (`linux_group_enrollment_advice` /
`linux_format_group_enrollment_advice` in `linux_service_install_policy.h`,
assertions 1950-1965):

| Situation | Message |
|---|---|
| Account already in the group | `Account 'x' is already in the greencurve group…` — no command |
| Known account, not enrolled | names it: `sudo usermod -aG greencurve x` |
| No account resolved | generic `"$USER"` form |

Membership is read from `/etc/group` **plus** the account's primary GID, because
a user whose primary group is `greencurve` never appears in `gr_mem`.

Ordering constraint: the group cannot exist until `--service-install` creates
it, so the wrapper must enroll *after* that step. The wrapper therefore sets
`GREENCURVE_SETUP_OWNS_GROUP=1` when it has resolved an account, which
suppresses the binary's group paragraph entirely — whoever performs the
enrollment owns the message about it. A manual `sudo greencurve
--service-install` is unaffected and still gets the tailored advice.

`greencurve --help` still lists the group requirement under "Daemon (root)".
That is a reference listing, not a post-install instruction, so it stays
unconditional.

## Generated asset files escape per format (F-03-003)

`--write-assets` (and the TUI's asset action) generates three files whose values
land in three DIFFERENT grammars, and exactly ONE escaping routine used to serve
all of them — `shell_quote_single()`, which is correct for the
POSIX shell and knows nothing about the other two:

```
Exec=sh -lc "exec '<path>' --tui --from-desktop --config '<cfg>'"
ExecStart=/bin/sh -lc "exec '<path>' --apply-config --config '<cfg>'"
ConditionPathExists=<cfg>            <- not escaped at all
```

- **Desktop Entry Specification:** inside a quoted argument, `"`, `` ` ``, `$`
  and `\` each need a preceding backslash, and a literal `%` must be `%%` or it
  is a field code (`%f`, `%U`).
- **systemd unit files:** `$` is `$$`, `%` is `%%`, and — the one that cannot be
  escaped — a **newline ENDS the directive**, so a path containing one has no
  representation at all and must be refused. The generated unit is meant to be
  installed with `sudo install -Dm644 ... /etc/systemd/system/`, so its
  contents are trusted input to a privileged step.

`--config` is copied straight from `argv` with `snprintf`, so the escaping and
refusal must happen at generation time rather than upstream.

`source/linux_asset_escaping_policy.h` is now the single gate, in two halves:
**refuse** what no grammar can represent (a newline or control character — the
same refuse-rather-than-sanitize argument `gc_archive_name_is_safe()` makes for
payload names), then **escape per format** (`linux_desktop_exec_escape()`,
`linux_systemd_value_escape()`; the shell quoter keeps its own job for the inner
`sh -lc` layer). `linux_asset_prepare_paths()` is the only entry point, because
the two halves must not be separable — escaping a path that should have been
refused is precisely the bug. Assertions 5286-5314; every escaper fails closed
on overflow rather than emitting a truncated value that would still parse.

The wiki's 2026-08-22 note that "setup-generated desktop paths are quoted and
escaped" was true only of the shell layer; read it that way.

## Open questions / stale-risk

- **Identical boards remain location-bound** (design limit). Two GPUs with
  the same device and subsystem IDs are told apart only by their BDF, so all
  their locations changing fails closed, and an unrelated identical board that
  lands exactly on a stale stored BDF matches it. Only a per-board ID (the NVML
  UUID) could close this; the client refresh and the daemon's re-commits keep
  the window to the first run after the move. Also unexercised on hardware:
  the renumbering itself on Linux (fixtures 7340-7379 only), and the TUI
  write block (source-guarded; no harness drives the TUI state machine).
- **The daemon cannot enforce a `required` role** (design limit). Requests
  carry no role, so the daemon resolves every stored request target as
  `UNRECORDED`; the guarantee rests on the client sending only live adapters.
  A client binary from before this rule that speaks the same protocol
  version would still send the stale record. Carrying the role would need a
  shared protocol field.

- **Profile boot apply is hardware-exercised.** On the RTX 5070 (2026-07-28),
  a configured profile startup applied and verified its five phases and the
  immediate post-apply readback still showed the custom VF tail. A separately
  enabled external tuning daemon initialized about 100 ms later; its NVIDIA startup
  path resets clocks before applying its own configuration, which had no
  offsets/curve, so it replaced Green Curve's GPU/memory/VF settings. The first
  later TUI observation was not the reset time. Still unobserved on hardware:
  `none` suppressing replay, corrupt-record fail-closed behavior, and the TUI
  cycle control.
- **The snapshot refresh is unexercised against a live daemon** (as of
  2026-07-29). Its decisions, the wire contract and the record identity across a
  refresh are covered by F-LNX-STARTUP-SYNC, but no `REFRESH_STARTUP_PROFILE`
  has yet crossed a real socket, and the unbind-on-clear path in particular has
  only pure coverage. Exercising it needs a matched client+daemon reinstall,
  since an older daemon rejects a newer client outright.
- **The v16 `startupProfile` read-back is likewise unexercised on hardware.**
  The wire coherence rules are pinned (2026-2035) and the client's read is
  pinned by a source gate, but "the TUI shows PROFILE N STALE only when the
  snapshot really is stale" has not been watched on a live daemon. That is the
  first thing to check on the next Linux install: apply something other than the
  bound profile and confirm the row stays green.
- The terminal table is asserted against a fake probe, not against the real
  emulators. Konsole (`-e`) is confirmed on hardware; the argv flags for
  ptyxis, cosmic-term, deepin-terminal and lxterminal are **unverified**.

- New unrecognized GPU families use the future fallback backend and should be
  validated with `--probe` plus `--self-test` before trusting write behaviour.
- **RTX 5070 (GB205) acceptance passed 2026-07-27** on Arch/610.43.03: socket
  pathname verified `root:greencurve 0660`, single-GPU binding reaches a fresh
  127-point VF snapshot, and apply/reset/power/per-point/memory-offset all
  verified against the raw driver tables. The RTX 5080 report is likely the same
  two defects (NVML pciInfo ABI, per-domain VF status) and should be re-tested
  on this build.
- Memory offsets are quantized by the driver to a 2 MHz grid; graphics offsets
  are exact. See `nvml_clock_offset_grid_step()`. Whether the memory grid is
  2 MHz on every board/driver is **unverified** — only the RTX 5070 was measured.
- Fan behaviour **is** now exercised on hardware (2026-07-27): fixed 35%/55%,
  curve mode tracking temperature, the driver-range clamp, reset-to-auto and the
  shutdown handback all verified against `nvidia-smi` and the NVML policy
  readback. The fan *tab*'s live telemetry/graph rendering was still not
  observed in a captured frame — **unverified**.
- The Linux host now builds the complete Windows x64/ARM64 release matrix with
  a pinned native llvm-mingw bundle plus Zig. Resources, links, PE hardening,
  private symbols, archives, and setup executables are all verified. Keep the
  `llvm-mingw-linux/` cache separate from the Windows-hosted `llvm-mingw/`
  cache; the generic Linux `clang++` selects the wrong target, so x64 must use
  the target-prefixed `x86_64-w64-mingw32-clang++` wrapper.
- Multi-GPU telemetry remains available, but writes require a unique exact PCI
  identity selected by `--gpu` or the TUI. Ordinal fallback is single-GPU-only.
  The current daemon has one active-intent owner, so Reset is required before
  selecting a different GPU after Apply; per-GPU simultaneous intent would
  require a future runtime ownership model.

## Last verified

- 2026-12-30: Unreadable GPU UUID counted as a failed fan poll, and saved
  settings of an earlier boot kept out of a partial Apply. Cases 15833,
  16080-16087 executed in the complete Linux harness under WSL; each fix undone
  fails them (16081, 16084). Not run across a real suspend.
- 2026-11-28: Resume restore after a fan lockout during the wake (suspended-time
  window, one-shot stash, waiver of only that lockout's uncertainty; follow-up
  fixes closing the suspend window on explicit Apply/Reset, excluding confirmed
  stalls, and exercising `SERVICE_CMD_RESUME_RESTORE` stash replay end-to-end).
  Cases 14370-14399, 14400-14415, 14424-14426, gates
  `check_linux_standby_fan_stash` and the updated unattended-write/identity
  checks, full native Windows regressions, Linux cross-links and the full build
  passed. Not run on a Linux machine or across a real suspend.
- 2026-10-27: Untargeted state reads may initialize or explicitly retry an
  unavailable backend without performing deferred fan work. The worker owns
  that handback, and automatic restore revalidates recovery authority after
  backend preparation. Cases 7630-7633; full native Windows regressions, Linux
  cross-links, source gates and the full build passed. Live daemon execution
  and physical GPU recovery remain unverified.
- 2026-09-05: **Linux PATH command symlink, XDG config policy, Arch Linux packaging.**
  Installed binary symlinked to `/usr/local/bin/greencurve` so running `greencurve`
  works from any terminal directory. Non-root user configuration resolved via
  pure `linux_config_path_policy.h` to `$XDG_CONFIG_HOME/greencurve/config.ini`
  (or `~/.config/greencurve/config.ini`) while preserving portable mode beside binary.
  Arch Linux PKGBUILD (source) and PKGBUILD.bin (binary) with systemd services,
  sysusers, and desktop integration added under `packaging/arch/`. Verified via
  `tests/regression_main.cpp` (F-LNX-CONFIG-PATH assertions 4860-4882),
  `tools/linux_gates.py`, `python build.py --test`, `python build.py --target linux --check`,
  and full release build.
- 2026-08-24 (build 118): Independent ordinary curve-downshift and 2-30C
  zero-RPM fan-off gaps, v23 profile migration, and field-masked Linux CLI/TUI
  editing passed pure/ASan regressions, 20k IPC fuzz iterations, packaged x64
  save/load/migration/error checks, and the full x64/ARM64 Windows/Linux release
  build. Live zero-RPM hardware behavior is unverified.
- 2026-08-24: Linux advanced-clock parity, rollback, sparse intent, override
  detection, capability publication, and the four-tab TUI layout passed the
  pure regression suite plus Linux x64 warning-as-error build. Live hardware
  application remains unverified.
- 2026-08-22: Linux logs are forced owner-only, malformed INIs are bounded by
  size/section/entry limits, and setup-generated desktop paths are quoted and
  escaped. Source gates cover all three; Windows-hosted Linux x64 cross-build,
  regression/ASan suites, and toolchain verification passed. Live desktop launch
  with a space-bearing install path and real NVIDIA hardware remain runtime
  checks.
- 2026-08-01 (pre-ship targeted fixes): the uncertain flag now gates every
  unattended write (`LINUX_AUTO_RESTORE_DENY_STATE_UNCERTAIN`, assertions
  3228-3235), and the pre-write GPU-not-available arm no longer sets it — one
  transient resume failure previously disabled fan reassertion and published a
  lockout until an explicit Apply/Reset. `python build.py --test` (including
  the installer/native suites), `--check --target all --arch x64`, `--tidy`
  (no new findings) and a full `python build.py` at build 535 pass. Still not
  verified on hardware: no suspend/resume or boot replay has been watched
  through the new gate, and no transient GPU-not-ready edge has been provoked
  on a real machine.
- 2026-07-29: Sparse Linux VF replacement now releases omitted old points in
  the same transaction that applies the committed replacement. Pure assertions
  2051-2053 cover a point moving from index 3 to 5 (index 3 must receive an
  explicit zero offset) and replacement inside a composed selective/lock
  policy. The backend logs the number of cleanup writes. `python build.py
  --test`, both sanitizer spellings, `--tidy`, `--check --target all`,
  `--fuzz --fuzz-runs 5000`, and the full build/package matrix pass at build
  480. Hardware transition behavior has not been re-run on the RTX 5070.
- 2026-07-29: **The boot-apply snapshot reaches the client (protocol v16).**
  Found in the pre-ship review of 7248a75..HEAD: the v15 entry below shipped a
  correct push path and a detector that read the wrong field. The snapshot rode
  in `ServiceResponse.desired`, which `daemon_stamp_state_envelope()` rewrites
  with the active intent at the end of every request, so `PROFILE N STALE` fired
  whenever the user had applied anything other than the bound profile, and a
  genuinely stale snapshot read as in-sync whenever the applied intent matched.
  Fixed with a dedicated `startupProfile`/`startupProfileValid` pair rather than
  by reordering, so `desired` keeps exactly one meaning and no handler/stamp
  ordering remains to get wrong. `python build.py --test`, `--check` (all four
  targets), `--fuzz` and a full `python build.py` pass; assertions 2026-2035 and
  source gates in `tools/linux_gates.py` cover it, with negative controls run on
  both. **Not yet exercised on hardware:** no `GET_STARTUP_POLICY` has crossed a
  real socket since the field moved, and the protocol bump again means client
  and daemon must be reinstalled together.
- 2026-07-29: **The boot-apply snapshot follows its profile (protocol v15).**
  `python build.py --test` (pure + Linux socket transport), `--tidy` (no new
  findings over the 42 baselined) and `--fuzz` all pass; Linux x64 + arm64 build
  and archive. Root cause established from the live machine before any code
  change: `/var/lib/greencurve/startup.bin` dated 2026-07-28 21:12 held
  `pollIntervalMs=1000`/`hysteresisC=2` while `config.ini` held `2000`/`4`, and
  the daemon's own log showed `startup profile 1 (profile 1) applied` at
  00:35:56 rewriting `active.bin` from that stale record. **Not yet exercised on
  hardware:** the new refresh command has no live daemon round trip yet — the
  protocol bump means the client and daemon must be reinstalled together
  (`sudo ./greencurve-setup.sh install`), and a v14 daemon rejects a v15 client
  with the header-first mismatch message.
- 2026-07-28: **Desktop integration, debug log, boot policy, scroll clamp.**
  `python build.py --test` passes; Linux x64 + arm64 build and archive; every
  Windows TU (GUI, service, arm64, installer) cross-compiles clean with
  `-Werror`. Verified on hardware in a real KDE Konsole: the TUI exit now shows
  the shell prompt with no extra keypress, a no-tty launch with a live Wayland
  display opens Konsole and closes it again on `q`, and the debug log appears
  next to the binary. The v13 daemon (build 17) was then installed and observed
  starting healthy, writing its log to `/var/lib/greencurve/`, replaying the
  committed intent under the default policy, and committing both a `none` and a
  `profile 1` policy. A restart *under* a non-default policy is still
  unobserved — see the open questions.
- 2026-09-09: **A board-default power request on a board with no power control
  surface no longer refuses the whole apply.** `linux_backend_preflight()` and
  the `unavailableDomains` gate both rejected `hasPowerLimit` when
  `snapshot->powerValid` was false, and a saved profile always carries the
  mandatory `power_limit_pct` key, so on such hardware every profile apply was
  blocked by a domain the user never touched — VF curve included.
  `linux_power_request_is_inert()` exempts a `POWER_LIMIT_DEFAULT_PCT` request
  there from both gates and from the write phase. **Ownership is deliberately
  not dropped**, so profile equality and active-intent recording are unchanged,
  and a non-default request still fails loudly. Parity fix for the Windows
  F-POWER-SURFACE bug; see [gpu-backend.md](gpu-backend.md).
  *Unverified on hardware* — reasoned from a Windows user log,
  covered by source gates in `tools/readback_gates.py`.
- 2026-07-27: **Fan control and the power-limit display fixed and accepted on
  hardware.** Manual fan writes were gated on `nvmlDeviceGetFanSpeed_v2`
  (measured, reads 0 under a zero-RPM fan stop) instead of
  `nvmlDeviceGetTargetFanSpeed` (intent), so every fixed/curve apply failed and
  rolled back; and `normalize_desired_settings_for_ui()` clamped the power limit
  to 0..100, rewriting a 105% target to 100% on load, on save, and on every TUI
  refresh. Verified: fixed 35%/55%, curve tracking at 500 ms, 27%->30% driver
  clamp, 105% -> 262.50 W with the TUI reading `[ 105 ]`, reset-to-auto, and the
  `systemctl stop` handback. `python build.py --test` passes; Linux x64 + arm64
  build; all Windows TUs cross-compile clean. See `fan-control.md`.
- 2026-07-27: **RTX 5070 (GB205, driver 610.43.03) hardware acceptance on Arch
  Linux — `--probe` and `--self-test` now PASS.** Two real defects were found
  and fixed, both of which had made the GPU completely uncontrollable:
  1. `nvmlPciInfo_t` declared a leading `busId[32]`, but the real NVML ABI puts
     `busIdLegacy[16]` first and `busId[32]` at offset 36. Every integer field
     was read 16 bytes early, so `pciDeviceId`/`pciSubSystemId` decoded as ASCII
     out of the trailing bus-id string (`0x3a37303a` = `":07:"`,
     `0x302e3030` = `"00.0"`). Identity matching then failed closed with
     `sole GPU identity conflict`. Confirmed byte-exact against the live driver
     before fixing; NvAPI's `2f0410de`/`89e71043` match NVML's once corrected.
     Windows also resolved only the v1 entry point, which never fills
     `pciSubSystemId`; it now prefers `_v3`.
  2. The VF status table concatenates all clock domains (see above); the
     graphics curve is 127 points on this GPU, so index 127 pulled in a foreign
     domain and failed the whole snapshot on `point 127 voltage topology is not
     ordered`.
  Covered by new pure suites F-LNX-PCI (byte-exact driver capture; mutation-
  verified — the old struct exits 1670) and F-LNX-VFDOMAIN.
- 2026-07-27: `python build.py --test` now builds and runs natively on a Linux
  host; it previously could not run at all there. See `testing.md`.
- 2026-07-16: Follow-up build 433 configures/verifies the real filesystem
  socket pathname, makes installer success depend on exact socket metadata,
  normalizes NvAPI/NVML internal/external PCI-ID representations, preserves
  stable NVML identity, and emits raw conflict diagnostics. Pure and ASan/UBSan
  tests, the cross-compiled native path fixture, Linux x64/ARM64 warning-as-
  error checks, and the full four-target/package build passed. RTX 5080 hardware
  acceptance remains pending.
- 2026-07-16: Protocol v12 daemon identity/health, deterministic restart and
  readiness verification, same-PCI discovery recovery, atomic VF freshness,
  domain-scoped degraded mutations, and TUI authority were covered by pure and
  socket-pair regressions plus Windows-hosted ASan/UBSan and Linux x64/ARM64
  warning-as-error check builds. Full release build 432 verified every
  Windows/Linux target and archive; RTX 5080 hardware acceptance remains
  pending.
- 2026-07-15: Release review pinned Linux lock-mode/anchor persistence, slot-
  reference cleanup, malformed UTF-8 bounds, and single-owner multi-GPU
  selection/fan-runtime behavior. `python build.py --test`, ASan+UBSan, warning-
  as-error Linux x64/ARM64 checks, and full build 425 passed; live hardware
  validation remains needed.
- 2026-07-15: Release 0.20 pseudo-GUI TUI, coherent Linux READY envelopes,
  reconnect-safe checked mutations, live absolute VF text/JSON export, and
  compact/medium/wide layout matrix were covered by `python build.py --test`
  and cross-compiled/verified for Linux x64 and ARM64. Live hardware behavior
  still requires release-machine validation.
- 2026-07-13: Protocol v10 mutation deduplication/query and operation journal;
  deterministic selective/explicit/lock curve composition; configured,
  interruptible hysteretic fan runtime; the then-intended socket permission
  proof; and parent-supervised TUI restoration were cross-compiled for x64/ARM64
  and covered by expanded compiled/source regression gates. The 2026-07-16
  follow-up proved that descriptor check targeted sockfs rather than the bound
  pathname and replaced it with pathname-relative verification. Live hardware
  behavior still requires release-machine validation.
- 2026-07-10: Linux daemon access onboarding now prints and documents the
  manual `greencurve`-group enrollment step; client `EACCES`/`EPERM` errors
  show the same remedy without claiming the daemon is stopped. Verified
  `python build.py --test` and `python build.py --target linux --check`.
- 2026-07-03: TUI mouse-offset root-cause fix (`linux_tui_layout.{h,cpp}`),
  keyboard focus navigation, left-button-only mouse filter, and live daemon
  Apply/Reset added. New F-LNX-TUI compiled test (hitbox lands on the drawn
  bracket + display-column X) and source guards. Verified `python build.py
  --test`, `python build.py --target linux --check`, and full `python build.py`
  (all 6 targets, build 349).
- 2026-06-28: daemon hardening verified by `python build.py --target linux
  --check` and full `python build.py`: staged
  `/usr/local/libexec/greencurve/greencurve` systemd path, root-owned
  non-writable parent validation, socket I/O deadlines, stale `active.bin`
  deletion on reset, and response bool canonicalization.
- 2026-06-20: full Linux binary compiles+links (`python build.py --target linux
  --check`); Windows + `python build.py --test` pass with the new Linux
  source-invariant checks (F-LNX).
