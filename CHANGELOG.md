<!--
  HOW TO WRITE A SECTION HERE.  These notes become the GitHub release page
  verbatim: release.yml extracts the "## <VERSION>" section with awk.

  Write to be SCANNED.  Reading only the bold lead of each bullet must tell you
  what area changed, with the description in regular font.

  - One bullet per user-visible change; one line where possible, never > two.
  - Use topic-lead bolding: "- **Topic:** description.", or a bold sentence
    followed by regular-font detail. Avoid all-bold bullets where nothing stands out.
  - Under ~400 words per release.  No nested bullets, no paragraphs of prose.
  - Group user-visible changes under category subheadings: "### New",
    "### Improved", "### Fixed", "### Removed" (and "### Changed" / "### Security"
    when needed).
  - Every release ends with: "### Compatibility notes",
    "### Downloads and verification", then the "**Full changelog:**" compare
    link.  Do not invent arbitrary subheads.
  - Say what changed FOR THE USER, not how the code changed.  No internal
    symbol/file names, no F-XXX codes, no story of how a bug was found -- that
    belongs in the commit message.
  - Copy the last release's "Compatibility notes" and "Downloads and
    verification" and adjust; update both versions in the compare link.

  0.24.0-0.25.2 are the reference shape.  0.26.0 was first written at 2824
  words against a ~400 word budget, which is why this note exists.
-->

# Changelog

## Unreleased

Safer automatic restore after Windows or Linux stops unexpectedly, and clearer Windows service logs when the GPU driver stalls.

### Improved

- **Service log when a read waits:** a state read that has to fall back to cached values now names what held the service up and for how long, instead of always blaming a recovery.
- **Config file:** the background service no longer writes its own records into your `config.ini`; it keeps them in its own data folder.
- **Service restart diagnostics:** when the service restarts itself after a driver hang, its last log lines are kept in its crash notes instead of being lost.
- **Linux restore status:** `--status` no longer says an automatic write failed when automatic restore was paused for another safety reason.

### Fixed

- **Driver hang recovery:** the service could stop with automatic restore switched off, instead of restarting itself, when a stuck driver call returned during its recovery.
- **Restart detection:** the background service could treat a new Windows boot as the previous one; recovery and crash-handback records now expire with every restart.
- **Windows fan curve hysteresis:** periodic 15-second fan checks no longer override hysteresis and drop fan speed before temperature passes the threshold.
- **Fan after a failed Apply:** a fan that has to stay at 100% keeps that speed until you choose a fan setting, select Auto or reset; changing another setting no longer brings the old fan setting back.
- **Windows failed-Apply fan handback:** fans return to Auto one by one with retries, and undone clock or power settings no longer come back.
- **Windows resume from sleep:** saved power limits and uniform GPU offsets are put back instead of only being shown.
- **Windows locks and GPU offset:** applying a lock keeps the GPU offset that is still shown, and releasing one keeps the points you set below it.
- **Windows memory offset after a failed lock:** GTX 10 cards no longer refuse memory changes until Reset.
- **Windows profiles:** Save after Load stores what the window shows, loaded profiles no longer pick up points from the running settings, and slots with a fixed fan always load again.
- **Edits during an Apply:** changes made while Windows is still applying are kept.
- **Small fan changes on Windows:** a new fixed speed only 1-2% away is applied.
- **Windows service answers:** an occasional false "not responding" is gone, and a request that never arrived is reported as unchanged.
- **Linux after a failed write:** only settings that were written again count as confirmed; everything else stays marked until you apply or reset it.
- **Linux shutdown fan handback:** shutdown leaves Auto fans alone and retries emergency cooling that did not take effect.
- **Cold-boot profile refusal on Windows:** an unreachable saved profile is refused before anything is changed.
- **Switching GPU offset modes:** uniform, selective and locked settings no longer stack or leave old offsets behind.
- **Auxiliary clock display:** SYS and VIDEO clock offsets now sync into the Windows app and appear in the Auxiliary Clocks dialog alongside XBAR.
- **Windows driver recovery:** an Apply or Reset during a recovery restart no longer stops the service or switches automatic restore off.
- **Windows profile saves:** large profiles and configs without a final line break are preserved.
- **Linux Apply and Reset:** a failure that could not be rolled back no longer reapplies settings at the next start.
- **Linux setup:** install and uninstall no longer overlap, and uninstall removes all three systemd units. Needs `flock`.
- **Linux TUI:** an open draft follows outside changes without losing your edits, broken mouse or escape input can no longer block the keyboard or trigger Apply, a closed terminal exits cleanly, and invalid fan-curve edits are refused.

### Changed

- **Automatic restore after an unexpected shutdown:** if Windows crashed, lost power or was reset while your settings were applied, they are no longer applied again at the next logon until you press Apply.
- **Linux automatic restore after an unexpected shutdown:** if the machine crashed, hung or lost power while your settings were applied (also after stopping the daemon by hand), the daemon no longer re-applies them at the next boot until you Apply or Reset; normal reboots are unaffected.
- **Matching versions:** the app and its background service or daemon must be updated together; an older one is refused.

### Security

- **Background service:** hardened the service's internal synchronization objects and the permissions of its connection to the app.
- **Windows service and installer:** pipe startup rejects squatted names, failed impersonation revert exits immediately, installer temp folders inherit admin-only ACLs, and post-update relaunch drops elevated tokens.

## 0.34.0

Flat-tail locks now say which clocks work instead of leaving you to guess, and Linux TUI profile switching is explicit: select, load, apply, down to very small terminals.

### New

- **Linux TUI mini view:** terminals below 72x24 (down to 40x8) show GPU state and sensors and can select, load and apply a profile.

### Improved

- **Lock clock guidance:** a lock that cannot apply names the working clock range and offers to set one, or switch to Pin; suggestions keep room for temperature drift and Apply warns at a limit.
- **Curve points beyond the offset limit:** the error now names each such point with the clock that works there, and Apply offers to move them (with or without a lock).
- **Offers on a tuned curve:** when a profile is already applied, Apply now offers estimated working clocks (or Pin when no flat tail fits), or applies as asked; a service-side lock refusal also offers the fix directly.
- **Lock tooltips:** hovering a lock checkbox shows the clocks that point can be flattened or pinned at.
- **Quieter Linux daemon log:** an open TUI no longer writes two journal lines per second; repeated client connections are summarized every 10 minutes.

### Fixed

- **Low-clock flat tails:** Green Curve learns how far the driver really lowers the curve and refuses an impossible flat tail before changing anything, instead of applying and rolling back.
- **Flat-tail error messages:** a failed lock reports clocks in MHz against the real stock clock instead of misleading kHz offsets.
- **Linux TUI profile switching:** loading the profile the GPU already runs no longer says the values differ or enables Apply.
- **Linux TUI in tiny terminals:** keys no longer load, save or apply while the screen only asks for a larger window.
- **Linux TUI unsaved-edit prompt:** switching away from a loaded profile only asks when it was actually edited, and the status line says a loaded profile is not applied yet.

### Changed

- **Linux TUI slot arrows:** the arrows and `[` `]` only select a saved slot; `L` loads it and `G` applies it. Both are buttons at every size, and the footer names the slot in the editor.
- **Linux TUI Save:** asks before replacing a saved slot other than the one in the editor.

### Compatibility notes

Existing configuration and profiles remain compatible. App and background service (Linux daemon) move to protocol v41; update them together.

### Downloads and verification

- **Windows:** use the setup installer to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the package for your distribution, or extract `.tar.xz` and run `greencurve-setup.sh`.
- **Verification:** packages include SHA-256 files and [GitHub build attestations](https://github.com/aufkrawall/green-curve/attestations); verify with `gh attestation verify <artifact> --repo aufkrawall/green-curve`.

**Full changelog:** [0.33.0...0.34.0](https://github.com/aufkrawall/green-curve/compare/0.33.0...0.34.0)

## 0.33.0

Live sensors and quick profile switching while tuning, Linux readback warnings that are accurate on hard pins and on notebooks without power or fan control, and a maximized TUI that is clickable everywhere.

### New

- **Live sensors:** clocks, temperature, power, fan and an estimated core voltage stay visible while editing (Windows graph header, Linux TUI header; toggleable), and `--dump-live`/`--json-live` include them.
- **Quick profile switching in the Linux TUI:** `<` and `>` beside the slot in the footer (or the `[` and `]` keys) load the previous or next saved profile in one step.

### Improved

- **Linux readback warnings name the domain:** the TUI header and the live dump now say which settings are partial or overridden.

### Fixed

- **Windows power limit changes on an applied profile:** changing only the power limit no longer reapplies the whole curve or nudges the lock to the live boost clock, so the tray keeps the profile ticked.
- **Windows Apply after loading a profile:** Apply applies the loaded slot when it is not exactly what is running; a true no-change is reported on the status line instead of an error dialog.
- **Linux hard pin status:** the TUI and live dump no longer report "HW OVERRIDDEN" when the GPU's temperature changes after a hard-pinned profile is applied.
- **Linux notebooks without power or fan control:** applying a saved profile no longer leaves the TUI showing "READBACK PARTIAL".
- **Linux TUI in a maximized window:** buttons next to the VF and fan graphs click where they are drawn again, also in terminals that render graph characters with a fallback font.

### Compatibility notes

Existing configuration and profiles remain compatible. App and background service (Linux daemon) move to protocol v40; update them together.

### Downloads and verification

- **Windows:** use the setup installer to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the package for your distribution, or extract `.tar.xz` and run `greencurve-setup.sh`.
- **Verification:** packages include SHA-256 files and [GitHub build attestations](https://github.com/aufkrawall/green-curve/attestations); verify with `gh attestation verify <artifact> --repo aufkrawall/green-curve`.

**Full changelog:** [0.32.0...0.33.0](https://github.com/aufkrawall/green-curve/compare/0.32.0...0.33.0)

## 0.32.0

Profiles can be captured, checked and moved between platforms; curves, cooling and Linux recovery are safer.

### New

- **Profile capture:** save the GPU's current curve, locks and memory as a profile.
- **Profile transfer:** move slots between Windows and Linux or import older configurations, without a GPU.
- **Profile checks:** preview profiles and curve adjustments without touching the GPU.
- **Low-voltage points:** edit curve points below 700 mV.
- **Fan stall protection:** custom cooling hands the fan back when a confirmed RPM reading drops to zero.
- **CMP cards:** experimental modified-driver support.
- **Dialog copying:** Ctrl+C copies message text.
- **Linux packages:** signed RPM, Debian/Ubuntu and Arch packages with distribution-tagged names.

### Improved

- **Curve safety:** clearer conflicts and stronger clock-transition protection.
- **External changes:** curves flattened elsewhere are kept; the window refreshes on activation.
- **Profile matching:** exact values are stored and the active profile is recognized reliably.
- **Linux switching:** flattened and locked curves are verified; curve-only edits keep memory.
- **Laptop GPUs:** system-managed fans and power limits are accepted.
- **Idle disk activity:** Windows background monitoring no longer polls configuration on every tick.

### Fixed

- **Deep undervolting:** per-point undervolts may exceed narrow global limits.
- **Partial profiles:** omitted controls stay untouched, including at logon and after upgrade.
- **Cooling handback:** Reset, shutdown and failed Linux starts reliably return every fan to Auto.
- **Fan curves:** survive profile switches, standby and wake errors without stale active attribution.
- **Reset:** restores memory/power changed elsewhere and works on fanless GPUs.
- **Linux recovery:** the daemon survives an NVIDIA driver that starts late or loses its session.
- **Linux startup and upgrades:** duplicate daemons are prevented and failed upgrades roll back.
- **Scoped curves:** unrelated offsets, locked tails and read-only points survive Reset and rollback.
- **External offsets:** live core offsets are detected immediately on startup before any Apply.
- **Profile capture:** level stock tops and uniform core offsets stay exact curves.
- **Profile files:** keep scope and bindings and never overwrite without confirmation.
- **Curve editing:** no preview spikes; typed values and drafts are kept.
- **Memory changes:** keep the curve, and fractional offsets restore exactly.
- **Invalid requests:** unavailable points, locks and out-of-range targets are refused clearly.
- **Multi-GPU:** views and writes switch together; ambiguous GPU bindings are refused.
- **Windows text:** °C and Unicode display correctly in non-Western locales.
- **Probe reports:** `--probe` writes to the user data folder by default.
- **Tray:** no crash when minimizing after profile actions.
- **Installer:** recovers from locked temporary files.

### Compatibility notes

Profiles remain compatible. Update the app and service together. After downgrading to 0.31.0, re-apply your profile once.

### Downloads and verification

- **Windows:** use the setup installer to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the package for your distribution, or extract `.tar.xz` and run `greencurve-setup.sh`.
- **Verification:** packages include SHA-256 files and [GitHub build attestations](https://github.com/aufkrawall/green-curve/attestations); verify with `gh attestation verify <artifact> --repo aufkrawall/green-curve`.

**Full changelog:** [0.31.0...0.32.0](https://github.com/aufkrawall/green-curve/compare/0.31.0...0.32.0)

## 0.31.0

GPU selection, fan control and recovery improve across hardware changes and failures.

### Improved

- **Linux GPU identity:** saved settings follow the same physical GPU across PCI bus changes, including among identical cards.
- **Profiles across GPUs:** advanced clock settings a GPU does not offer are skipped instead of failing the whole profile.
- **Windows dumps:** notices explain successful driver recovery; documentation clarifies local crash capture.
- **Clock-domain diagnostics:** Windows and Linux can capture advanced-domain descriptions, raw responses and measurements, including unrecognized layouts, without changing GPU settings.

### Fixed

- **Pascal curves:** GTX 10-series curve frequencies and edits use the correct clock units; Linux curve reads no longer fail validation.
- **Linux probe:** power, clock and fan queries work; probe and self-test show the voltage/frequency table layout.
- **Windows multi-GPU systems:** fan, power and clock changes stay on the selected GPU; the power-limit fallback no longer changes other GPUs.
- **Windows failed Apply:** memory, power and fan changes are recovered and reported; unverified ones require Reset before unrelated settings apply.
- **Windows power limit:** a change counts only once the driver reports the requested limit.
- **Clock safety:** unsafe curve raises are refused before any write, with recovery attempted on failure.
- **Voltage/frequency grid:** curve points remain visible as GPU temperature changes.
- **GPU selection:** adding or disabling unrelated devices no longer hides the GPU, and failed saved-location updates retry automatically.
- **Fan control verification:** a conflicting driver target still fails a fan-speed write.
- **Linux late driver start:** clients can reconnect, and explicit Refresh requests are accepted to find a GPU whose driver loaded after the service.
- **Linux fan recovery:** after a crash, failed operation or failed handback, a manual fan is returned to the driver on the GPU that had it.
- **Linux failed operations:** unconfirmed settings stay uncertain instead of being replayed, and automatic restore rechecks before writing.
- **Linux fan curves:** curve tracking starts reliably and cannot be overwritten by a stale poll.
- **Linux GPU replacement:** another model no longer receives the previous card's boot settings.
- **Linux GPU selector:** cycling reaches GPUs that first require Reset.
- **Linux output folders:** privileged saves accept trusted redirected system directories.

### Compatibility notes

Existing configuration and profiles remain compatible. Identical GPUs without a recorded physical identity may still need selection after a bus move. Legacy Linux fan recovery with multiple GPUs may require selecting the GPU and running Reset.

### Downloads and verification

- **Windows:** use the setup installer to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the Arch package, or extract `.tar.xz` and run `greencurve-setup.sh`.
- **Verification:** packages include SHA-256 files and [GitHub build attestations](https://github.com/aufkrawall/green-curve/attestations); verify with `gh attestation verify <artifact> --repo aufkrawall/green-curve`.

**Full changelog:** [0.30.0...0.31.0](https://github.com/aufkrawall/green-curve/compare/0.30.0...0.31.0)

## 0.30.0

Driver-update recovery, diagnostic privacy and local protections improve while existing installations and GPU support remain compatible.

### New

- **Crash dump notice:** when the background service has crash dumps, `greencurve_service_crash_dumps.txt` in your Green Curve folder says where they are and how to copy them.

### Improved

- **Support logs:** Personal paths, including Linux root entries and folders with spaces, are redacted consistently while command results stay readable.
- **Driver and update details in logs:** the debug log names the graphics driver version behind each automatic restore and notes when Green Curve was installed or updated.
- **Automatic restore notices:** Green Curve now also says when a profile was not restored because the graphics driver restarted soon after it was applied, or restarted repeatedly.

### Fixed

- **Driver updates:** the background service no longer crashes while the graphics driver is updated or restarted, so your active profile is restored afterwards instead of the GPU being left at stock.
- **GPU reconnecting:** the status no longer stays on "GPU reconnecting" after a driver recovery that was not allowed to restore the profile.
- **Driver updates without a fan curve:** your profile is now restored after a driver update even when no fan curve is running and the Green Curve window is closed.
- **Driver updates soon after applying:** a profile applied less than 10 minutes before a driver update is now restored too; a driver crash in that window still pauses automatic restore.
- **Driver recovery restart:** overlapping service restarts preserve the saved state needed to restore your profile.

### Security

- **Windows setup:** Improved protection when running setup or portable helpers from Downloads and shared folders.
- **Desktop shortcuts:** Safer shortcut creation and removal preserve support for redirected desktop folders.
- **Setup folder warning:** the suggested administrator command keeps folder names with `$` or backticks intact, so it can no longer act on a different folder.
- **Linux service:** a slow or unresponsive client no longer holds up other clients.

### Compatibility notes

Existing installation paths, service-location choices, GPU support and update settings are retained.

### Downloads and verification

- **Windows:** use the setup installer to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the Arch package, or extract `.tar.xz` and run `greencurve-setup.sh`.
- **Verification:** packages include SHA-256 files and [GitHub build attestations](https://github.com/aufkrawall/green-curve/attestations); verify with `gh attestation verify <artifact> --repo aufkrawall/green-curve`.

**Full changelog:** [0.29.0...0.30.0](https://github.com/aufkrawall/green-curve/compare/0.29.0...0.30.0)

## 0.29.0

Apply reliability, diagnostics and the in-app updater's local protections improve in this release.

### Improved

- **Automatic apply failures:** when a profile fails to apply automatically at logon, after standby or after a driver restart, Green Curve now says so in the window and the tray (on Linux in the TUI and `status`), with the cause and a prompt to press Apply.
- **Crash diagnostics:** installing the background service now also enables Windows crash dumps for Green Curve, so crashes that bypass its own crash handler still leave a dump for diagnosis.
- **Debug log:** routine background activity, including fan-curve speed steps under load, is now summarized every 10 minutes, so the log keeps weeks of history instead of about two days; set `GREEN_CURVE_DEBUG=verbose` for full per-tick detail.

### Fixed

- **Logon profile:** a profile with a selective GPU offset and an undervolt lock no longer fails to apply at logon on a cold GPU, which previously left the GPU at stock and paused automatic restore.
- **In-app update:** an update refused because its signed metadata expired no longer closes your Green Curve window first.
- **CLI log:** signing in no longer erases the earlier entries of `greencurve_cli_log.txt`, including the record of a failed logon handoff.
- **GTX 10 to RTX 40 series profiles:** curve points saved from a uniform GPU offset are now set by measuring how far the offset already moved each point, and repeated curve applies retain that measurement so the offset is never counted twice.
- **CLI dump:** `--dump` no longer fails with "error 5"; it now writes the VF curve to `greencurve_vf_dump.txt` beside the CLI log.
- **RTX 50 series lock validation:** a lock is no longer wrongly refused, or wrongly accepted, because a saved curve point's base moved since the profile was saved.
- **Apply summary:** the "N of M boost points matched" note and the warning level now reflect the final curve after correction.
- **Apply validation:** an out-of-range GPU offset is refused before any reset or offset write, and sparse curve applies that keep an existing offset now follow its real NVML or VF route.
- **Restore notices:** when a safety pause has no recorded automatic-apply cause, Green Curve now says automation is paused rather than falsely claiming an automatic apply failed.
- **RTX 50 series stored lock:** applying from the editor with an inherited lock now places the lock where the saved point really runs today.
- **Linux:** curve and lock applies clear a GPU offset left by an earlier offset-only apply and refuse unexpected changes to the curve's points.

### Security

- **Machine-wide folders:** the service now uses its folders under ProgramData only when it can prove it created them, and otherwise moves them aside and creates fresh ones.
- **Update install:** the installer now runs from a fresh, administrators-only folder holding only the verified copy, checked again right before launch.

### Compatibility notes

- Existing configuration and profiles remain fully compatible.
- App and background service move to protocol v29. They update together, so this needs nothing from you.

### Downloads and verification

- **Windows:** use `setup.exe` to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the Arch package, or extract `.tar.xz` and run `greencurve-setup.sh`.
- Packages include SHA-256 files and GitHub build attestations:
  [![Attestation](https://img.shields.io/badge/GitHub-Attestation_Verified-brightgreen?logo=github)](https://github.com/aufkrawall/green-curve/attestations)

  Verify with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.28...0.29.0](https://github.com/aufkrawall/green-curve/compare/0.28...0.29.0)

## 0.28

Security, updater resilience, and background service hardening improve in this release.

### New

- **Release simulation:** developers can now simulate multi-hop in-app updater runs on a test repository before public release.

### Improved

- **Settings restoration:** updates installed through background services now delegate settings transfer to the active desktop session, preventing lost profiles or unapplied clocks after an upgrade.
- **Upgrade recovery:** interrupted or cancelled installations now clean up stale temporary files automatically, avoiding wedged future upgrades or rollbacks.
- **Service admission:** the background service and Linux daemon now meter client connections per account, preventing resource starvation and lock contention.
- **Clock diagnostics:** update check failures now clearly distinguish expired update manifests from local system clock desynchronization.
- **Profile reload:** background configuration proof checks no longer latch transient read errors permanently, allowing dynamic recovery without a service restart.

### Security

- **Update freshness checks:** update checks now verify cryptographic freshness envelopes to protect clients against replay or freeze attacks.
- **Update origin validation:** the installer requires verified updater origin parameters before skipping redundant settings capture.
- **Staging folder ownership:** update cache and staging directories enforce administrative ownership checks before running downloaded installers.
- **Release provenance:** update manifest signing requires verified build workflow provenance before manifests can be published.

### Compatibility notes

- Existing configuration and profiles remain fully compatible.

### Downloads and verification

- **Windows:** use `setup.exe` to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the Arch package, or extract `.tar.xz` and run `greencurve-setup.sh`.
- Packages include SHA-256 files and GitHub build attestations:
  [![Attestation](https://img.shields.io/badge/GitHub-Attestation_Verified-brightgreen?logo=github)](https://github.com/aufkrawall/green-curve/attestations)

  Verify with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.27.0...0.28](https://github.com/aufkrawall/green-curve/compare/0.27.0...0.28)

## 0.27.0

Setup, crash recovery, and Apply reliability improve in this release.

### New

- **Custom install paths:** setup now supports installation paths across any drive. Custom locations are allowed with fewer restrictions, prompting for security acknowledgment if a chosen path has weak permissions.
- **Dual compiler builds:** running `build.py` locally on Windows now builds both MSVC-ABI and release toolchain artifacts in separate folders (does not affect release packages).

### Improved

- **Antivirus heuristics:** Windows binaries now omit several patterns that contribute to false alarms. Heuristic detections remain possible, and exclusions may still be needed.
- **MSVC optimization:** binaries built with the Visual Studio toolchain now use link-time optimization and omit a debugger-detection import (local and CI builds only).
- **Service management:** service install and removal failures now explain why they failed.
- **Update warnings:** updates now warn if applied settings could not be saved for restoration.
- **GPU telemetry:** the selected GPU now supplies its own memory offset reading.
- **Uninstaller footprint:** uninstaller is now smaller and named `greencurve-uninstall.exe`.

### Fixed

- **Pascal GPUs:** profile switching and curve limits no longer fail due to unsupported hardware clock locks.
- **Power limit:** changing only the power limit no longer resets other GPU settings.
- **Apply reliability:** slow applies under load no longer end with an unknown outcome.
- **Stock reset:** reset no longer reports success while a clock lock may remain.
- **Curve validation:** profiles with a lock below an earlier curve point are refused before anything changes.
- **Auto-profile matching:** rules with non-English characters keep matching after a restart.
- **Auto-profile retry:** a failing automatic profile switch now backs off instead of retrying every second.
- **Linux fans:** daemon now holds a fixed fan speed when the driver takes the fan back.
- **Crash recovery:** a crashed service now returns custom fans to driver control (and returns the GPU to stock on Windows).
- **Service watchdog:** a service stuck in the GPU driver now restarts itself.
- **Fan control:** repeated hardware errors no longer hang the service.
- **Update safety:** custom fans return to driver control during updates.
- **Service lifecycle:** slow service starts and stops are no longer mistaken for failures.
- **Driver recovery:** more driver-update crashes are now recovered, including on Windows on Arm.
- **System tray:** icon and tooltip now keep the applied profile's name.
- **Upgrade rollback:** a failed upgrade now restores the previous installation.
- **Install rollback:** a failed fresh install now removes the folder it created.
- **Move cleanup:** moving an installation now removes its old folder when empty.
- **In-place upgrades:** now remove the legacy `uninstall.exe` left behind by older versions.

### Compatibility notes

- Existing installations update in place without prompting, even when in a custom folder.
- Protected Windows locations and folders holding other files are refused.
- Existing installs in a now-refused folder keep working until moved or reinstalled.
- FAT/exFAT and network folders work with a warning.
- Registering the background service from a portable archive (.7z / .tar.xz) requires an elevated terminal; setup.exe prompts for elevation automatically.
- Uninstalling removes the program folder at the next restart.

### Downloads and verification

- **Windows:** use `setup.exe` to install or upgrade, or `.7z` for a portable copy.
- **Linux:** install the Arch package, or extract `.tar.xz` and run `greencurve-setup.sh`.
- Packages include SHA-256 files and GitHub build attestations:
  [![Attestation](https://img.shields.io/badge/GitHub-Attestation_Verified-brightgreen?logo=github)](https://github.com/aufkrawall/green-curve/attestations)

  Verify with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.26.0...0.27.0](https://github.com/aufkrawall/green-curve/compare/0.26.0...0.27.0)

## 0.26.0

A reliability release: hardening around Apply, plus fixes from a full code audit.

**Updating is recommended.** These changes proactively harden against edge cases
identified during the audit — a failed Apply, the background service restarting
mid-write, or a card left on settings neither profile asked for.

### Fixes & Hardening

- **Profile switches under 3D load no longer fail or take the driver down.**
- **A profile switch can no longer briefly run the card above both profiles.**
  It stays capped at the lower of the two limits throughout.
- **A failed Apply no longer reports success, and now rolls back.**
- **Verification no longer passes a curve it never checked.**
- **Reset to stock no longer hides failures, or clears XBAR and MSVDD offsets it
  does not own.**
- **Hand-edited curve points keep their meaning when you save and reload.**
- **Linux: upgrading no longer makes the daemon forget its settings and start-up
  policy.**
- **Windows: CLI commands now print to your terminal.** Every one of them,
  `--help` included, previously printed nothing at all.
- **The debug log no longer contains your Windows account name.**
- **Machine-wide update settings now require an administrator.**
- **The high-overclock warning now covers XBAR voltage**, at +25 mV and up.
- **Smaller:** uniform fan-curve validation; Linux `--probe` now agrees with the
  daemon; generated Linux `.desktop` and systemd files handle unusual paths;
  mistyped commands report an error instead of failing silently.

### Compatibility notes

- Existing configuration and profiles remain fully compatible.
- A profile written by 0.26.0 and opened by an older version reads as plain
  frequencies — what that version would have done with it anyway.
- App and background service move to protocol v27. They update together, so this
  needs nothing from you.

### Downloads and verification

- **Windows:** use the `setup.exe` for a normal install or upgrade; use the
  `.7z` archive for a portable copy.
- **Linux:** use the ready-to-install Arch Linux `.pkg.tar.zst` on pacman-based
  systems, or extract the `.tar.xz` archive and run `greencurve-setup.sh`.
- Every program package has a matching SHA-256 file and a GitHub
  build-provenance attestation. Verify an artifact with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.25.2...0.26.0](https://github.com/aufkrawall/green-curve/compare/0.25.2...0.26.0)

## 0.25.2

Green Curve 0.25.2 is a reliability and hardening release, featuring
a transition clock ceiling during Apply to prevent profile-switch driver
resets under load, asynchronous log routing across Windows user sessions,
full Linux TUI support for surfaceless/laptop GPU reset, role-derived transport
deadlines on both platforms, and build pipeline enhancements.

### Fixes & Hardening

- **Transition clock ceiling during Apply (F-APPLY-CEILING).** An Apply operation
  raising the VF curve now arms the request's own lock target as a transition
  clock clamp before the first clock-affecting write and reset-to-stock baseline,
  holding the GPU capped across intermediate curve writes until the final lock
  step completes. This eliminates transient high-clock spikes and driver TDRs
  when switching to higher or pinned profiles under 3D load. Also adds an
  apply-clock witness sampling live GPU clock and load across transitions.
- **Cross-session log isolation (F-LOG-ASYNC).** Debug log records are now
  bound to their destination route generation upon enqueue. Session transitions
  advance the route generation and update the target path under thread-safe
  synchronization, preventing records queued during high I/O latency from
  spilling into a different user's profile. File path mutation and log draining
  are decoupled, eliminating data races on session switches.
- **Linux TUI Reset on surfaceless/laptop and non-Blackwell GPUs (F-POWER-RESET).**
  Aligned the terminal UI's preflight check with backend mutation policy: Reset
  now requires only core mutation domains (clocks, VF curve, locks, and fan).
  Power and advanced clock domains (XBAR, SYS_CLK, VIDEO_CLK) are optional,
  enabling Reset on mobile GPUs lacking power surfaces and discrete GPUs without
  auxiliary clock domains.
- **Linux Unix-socket request deadlines (F-DAEMON-DEADLINE).** Replaced
  monolithic socket timeouts with role-derived budgets under compile-time static
  assertions. Operation-result recovery queries now carry mutation-class
  budgets, eliminating false-positive "Apply failed" reports on lengthy writes.
- **Windows named-pipe request deadlines (F-PIPE-DEADLINE).** Client deadlines
  are derived from the background service's serialized dispatch, lock acquisition,
  and hardware refresh bounds.
- **Stale-read preservation (F-READ-MISS).** A missed state read from a busy
  service no longer tears down GUI presentation or treats the service as disconnected.
- **In-flight Apply button greying (F-INFLIGHT-APPLY).** The Apply button is
  greyed while hardware writes run, preventing duplicate submissions, while
  Reset remains immediately accessible as an escape hatch.
- **Updates dialog offloading.** Update commands run on detached worker threads
  with main-window message posting, preventing message-loop hangs.
- **Parallel multi-architecture build PDB collision fix.** Architecture-scoped
  scratch PDB naming in `build.py` eliminates parallel link collisions between
  x64 and ARM64 MSVC toolchain jobs.
- **Packaging and documentation templates.** Synchronized Arch Linux `PKGBUILD`,
  `PKGBUILD.bin`, and `README.md` documentation to current release versions.

### Compatibility notes

- Existing configuration and profiles remain fully compatible.
- Both Windows and Linux service transports remain on protocol v25.

### Downloads and verification

- **Windows:** use the `setup.exe` for a normal install or upgrade; use the
  `.7z` archive for a portable copy.
- **Linux:** use the ready-to-install Arch Linux `.pkg.tar.zst` on pacman-based
  systems, or extract the `.tar.xz` archive and run `greencurve-setup.sh`.
- Every program package has a matching SHA-256 file and a GitHub
  build-provenance attestation. Verify an artifact with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.25.1...0.25.2](https://github.com/aufkrawall/green-curve/compare/0.25.1...0.25.2)

## 0.25.1

Green Curve 0.25.1 is a bug-fix release for power-limit handling and Linux
memory-clock-offset profiles after 0.25.0.

### Fixes

- **An unreadable power target is no longer treated as 0%.** Boards whose
  driver answers the power-limit constraints but refuses to report the limit
  itself (reported on an RTX 3060 Laptop GPU) could capture `0`, turn it into a
  silent request to halve the power limit, and then fail every Apply with
  "Power target did not reset". The power surface is now reported as partial,
  the untouched field stays neutral, and Apply, reset and rollback require a
  complete current/default readback pair on both Windows and Linux. A
  non-default power request on such a board still fails loudly and by name.
- **Linux memory-clock offsets now match Windows effective/display
  semantics.** Linux NVML offsets are converted at every boundary and capped at
  +/-3000 display MHz. Profiles and daemon records written before the change
  are converted once from stored effective units to display units, with
  checksum validation before mutation, so a pre-fix +2500 effective is applied
  as the same effective offset instead of being doubled to +5000.
- **Linux profile migration hardened.** Migration loads are read-only, and the
  migration marker parser rejects malformed records instead of guessing.

### Compatibility notes

- Existing profiles remain compatible. Linux profiles written before 0.25.1
  are migrated once on load; Windows profile handling is unchanged.
- The unreadable-power-target fix was driven by a reported 0.25.0 debug log and
  has regression and source-gate coverage, but no live laptop-GPU pass yet.
- No service-protocol or updater-path change since 0.25.0.

### Downloads and verification

- **Windows:** use the `setup.exe` for a normal install or upgrade; use the
  `.7z` archive for a portable copy.
- **Linux:** use the ready-to-install Arch Linux `.pkg.tar.zst` on pacman-based
  systems, or extract the `.tar.xz` archive and run `greencurve-setup.sh`.
- x64 and ARM64 packages are attached below. ARM64 remains compile- and
  binary-inspection-only; Windows x64 and Linux x64 are the hardware-tested
  targets.
- Every program package has a matching SHA-256 file and a GitHub
  build-provenance attestation. Verify an artifact with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.25.0...0.25.1](https://github.com/aufkrawall/green-curve/compare/0.25.0...0.25.1)

## 0.25.0

Green Curve 0.25.0 strengthens release packaging, Windows hardening, update
security, and mixed-apply rollback behavior while extending Blackwell telemetry
and shipping ready-to-install Arch Linux packages.

### Highlights

- **Ready-to-install Arch Linux packages.** Normal builds now produce native
  pacman packages for x86_64 and aarch64 alongside the existing Linux tarballs.
  The package provisions the service/group, desktop integration and icons, and
  its generated metadata is validated against pacman's accepted `.PKGINFO`
  keys before it can ship.
- **Blackwell MSVDD writes and telemetry corrected.** The XBAR MSVDD field is
  now resolved from its actual domain entry rather than the XBAR frequency
  entry, fixing rejected voltage-offset writes on Blackwell. Active XBAR
  voltage plus the applied offset are published on Windows and Linux; the
  service protocol is now v25. The corrected write/readback path was validated
  live on an RTX 5070 and restored to its original state afterwards.
- **Transactional apply rollback is stricter.** Core clock/power, advanced
  clock and fan failures now follow an explicit mixed-apply rollback contract,
  with transaction boundaries and partial-apply reporting kept consistent so a
  rolled-back request cannot be republished as live state.
- **Windows builds are hardened on both supported toolchain paths.** Stable
  GitHub release binaries are cross-compiled on Linux with pinned llvm-mingw
  for x64 and Zig/LLD for ARM64, with verified CFG/CET and PAC/BTI metadata.
  Native Windows builds additionally prefer verified clang-cl/lld-link and the
  MSVC ABI, while retaining a loud, verified llvm-mingw fallback.
- **Updater and service trust paths are harder to subvert.** The update path now
  fails closed when transport security policy cannot be applied, strengthens
  atomic-write and directory-handle pinning against reparse/TOCTOU attacks,
  tightens signature encoding/verification, and fixes named-pipe lifetime and
  cancellation races.
- **Build and diagnostic reliability improved.** Shared Zig-cache poisoning can
  now be detected and repaired safely, Windows pipe/signer regressions are
  covered, invalid clock-probe selectors are rejected, and several static
  analysis findings and self-test defects were fixed.

### Compatibility notes

- **Windows GUI/service protocol is now v25.** Keep the GUI and service from the
  same release together; mixed-version peers intentionally reject one another.
- The direct Arch packages are new in this release. ARM64 remains a compile- and
  binary-inspection-only target; Windows x64 and Linux x64 are the hardware-
  tested targets.
- The Blackwell MSVDD correction changes where the private driver control field
  is written. The corrected path has live RTX 5070 validation with exact
  readback.

### Downloads and verification

- **Windows:** use the `setup.exe` for a normal install or upgrade; use the
  `.7z` archive for a portable copy.
- **Linux:** use the ready-to-install Arch Linux `.pkg.tar.zst` on pacman-based
  systems, or extract the `.tar.xz` archive and run `greencurve-setup.sh`.
- x64 and ARM64 packages are attached below. ARM64 remains compile- and
  binary-inspection-only.
- Every program package has a matching SHA-256 file and a GitHub
  build-provenance attestation. Verify an artifact with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.24.0...0.25.0](https://github.com/aufkrawall/green-curve/compare/0.24.0...0.25.0)

## 0.24.0

Green Curve 0.24.0 brings advanced auxiliary-clock tuning, native zero-RPM
custom fan curves, and a more resilient Windows service.

### Highlights

- **Advanced clocks on Windows and Linux.** The new Advanced Clocks dialog on
  Windows and Advanced tab on Linux can tune XBAR, SYS, and VIDEO clock offsets
  plus XBAR MSVDD voltage, with live readback and full profile support. Controls
  are available only when the installed NVIDIA driver exposes a validated
  interface.
- **Native zero-RPM fan curves.** A custom curve can now hand fan control back
  to NVIDIA below your chosen temperature so supported cards can stop their
  fans at idle, then resume the custom curve above it. The fan start/stop gap
  and ordinary curve-downshift hysteresis are independently adjustable.
- **More resilient Windows service communication.** The service can now handle
  several local requests independently, so one stalled client no longer blocks
  GPU controls. Reconnects and user-session transitions are also more reliable.
- **Safer, bounded diagnostics.** Debug logs are capped automatically, and
  account, session, and path details are recorded as opaque fingerprints rather
  than plain text.
- **Profile, Linux, and update-path fixes.** Advanced-clock settings now
  round-trip through profiles on both platforms, reset and restore paths are more
  consistent, and updater failure recovery is more robust.

### Compatibility notes

- Existing profiles remain compatible. Native zero-RPM mode is opt-in.
- Advanced clocks have been validated on a Windows RTX 5070. Linux
  advanced-clock writes have automated test and build coverage but have not had a
  live-hardware pass.
- Native zero-RPM uses the GPU firmware's automatic fan policy. Whether the
  fans physically stop is board- and firmware-dependent, and the new mode has
  not yet had a live-board validation.

### Downloads and verification

- **Windows:** use the `setup.exe` for a normal install or upgrade; use the
  `.7z` archive for a portable copy.
- **Linux:** extract the `.tar.xz` archive and run the included
  `greencurve-setup.sh`.
- x64 and ARM64 packages are attached below. ARM64 remains compile- and
  binary-inspection-only; Windows x64 and Linux x64 are the hardware-tested
  targets.
- Every program package has a matching SHA-256 file and a GitHub
  build-provenance attestation. Verify an artifact with:

  ```bash
  gh attestation verify <artifact> --repo aufkrawall/green-curve
  ```

**Full changelog:** [0.23.1...0.24.0](https://github.com/aufkrawall/green-curve/compare/0.23.1...0.24.0)
