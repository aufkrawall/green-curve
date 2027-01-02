# Fan Control

## Emergency hold: who may end it (2026-12-29)

- **State:** after a failed write the driver may refuse to take a fan back. It then
  runs at 100 %, the fault is published with a handback other than driver Auto, and
  the ownership marker stays.
- **A manual fan setting needs an answer to that very failure.** The request carries
  `SERVICE_REQUEST_FLAG_FAN_RECOVERY` and `expectedFanFaultSerial`; the service and the
  daemon compare it under the runtime lock before any write
  (`fan_recovery_request_verdict()`, `source/fan_recovery_policy.h`). A newer failure,
  another service instance or another GPU withdraws the choice in the editor, too
  (`fan_recovery_choice_observe()`). Auto and Reset never need an answer.
- **An Apply without a fan keeps the hold and never touches the fan.** On Windows that
  decision is a parameter of this one Apply (`service_fan_hold_kept_locked()`), never
  shared state. The plan is built on the owned settings *without* the held fan
  (`service_intent_without_held_fan()`), so it cannot rewrite, restart or release it;
  ownership of the emergency duty is put back afterwards. An empty request stays an empty
  request (`22603-22609`, `M122`, `M123`).
- **The hold is a fact about the fan, not about its record.** Linux sets `fanRecoveryHold`
  whenever the driver did not take the fan back, also when the ownership marker could not
  be written (`22514`, `M133`). A committed Apply ends hold and fault only once its manual
  fan runs or the driver confirmed Auto (`daemon_settle_committed_fan()`, `22517`, `M134`).
- **A fan failure puts only the fan in doubt.** Clocks, memory and power keep the
  confirmation they had (`daemon_enter_uncertain_after_fan_lockout()`, `22511`, `M132`).
- **The hold ends when the driver has the fan**, whoever gave it back (a suspend, a
  driver restart): `daemon_fan_reconcile_driver_auto()` on Linux and
  `service_fan_hold_reconcile_locked()` on Windows retire hold, marker, fault,
  unconfirmed fan and the stopped manual setting together. Only a policy readback of
  Auto on every fan counts; without that getter the hold stays. A Windows standby
  restore that may still replay the older setting goes first.
- **On Linux the hold retires the marker before updating `active.bin`**
  (`daemon_fan_reconcile_driver_auto()`, `source/linux_fan_driver_return.h`,
  `daemon_record_fan_returned()`): requires `ctl.gpu.writeIdentityResolved` and matching
  GPU/UUID identity before trusting Auto, and retires `fan-owned.bin` before settling or
  removing `active.bin` so a failed retirement never leaves `active.bin` cleared while the
  hold remains active. A resume without any saved settings does this too (`22520-22523`,
  `M157`, `M158`).
- **Windows automatic restores and explicit holds (2027-01-02):** automatic logon refuses to
  write while a fan emergency hold remains active after reconciling Auto; standby resume (outside
  a standby-stash replay) and driver recovery reconcile Auto first or keep `fanHoldKept = true`
  with the held fan stripped so the fault record stays intact and normal manual fan runtime does
  not restart. An explicit non-fan Apply that keeps a hold leaves auto-restore lockout and restart
  history intact. `guiFanChoice.chosen && holdSerial` counts as a pending/changed fan setting in
  Windows pending-change evaluation and capture so confirming `FIXED 100%` can exit a hold.
- **Windows owned fan count and fallback (2027-01-02):** `nvml_read_fans_for_count()` records a
  GPU-matched `lastKnownFanCount` before any later failure clears `g_app.fanCount`,
  `service_ownership_handback_run_locked()` always invokes `nvml_emergency_fan_handback()` instead
  of gating on `g_app.fanSupported`, and `ServiceOwnershipMarker` v3 (232 B, still decoding v1/v2)
  persists `ownedFanCount` so undercounted multi-fan cards pass `coolEveryFan = true` and return
  `PARTIAL`. If `getNumFans` returns `NOT_SUPPORTED`/`FUNCTION_NOT_FOUND` with no owned or known
  fans, handback reports `ABSENT`; if `getNumFans` fails with `ownedFloor > 0`, it falls back to
  `ownedFloor` (`12930`, `12931`). A resume while auto-restore is paused marks pre-sleep settings
  not-in-force, re-reads controls, and reconciles a held fan if sleep returned it to Auto. In
  `fan_emergency_handback_execute_ex2()`, `coolEveryFan` suppresses `VERIFIED_AUTO`
  classification so visible Auto fans still take the bounded emergency retry.
- **Choosing the duty a held fan already runs at is a choice.** It changes no value, so
  both editors keep it apart from the values: the TUI across its refresh, the window across
  Save, releasing a lock and another window's Apply (`M154`, `M159`, `M160`).
- **Windows publishes a hold found at start**, when the handback after an unexpected
  stop is refused, like the Linux daemon. When the Reset that follows returns the fan, the
  first refusal is history (`22616`, `M126`).
- **A returned stall stays reported, not held:** the handback of a `STALL` record becomes
  driver Auto, the kind stays (`22613`, `M125`).
- **Text follows the answer:** clients describe the fan from the state the Apply
  returned (`fan_recovery_left_out_note()`), not from the one before it.
- An editor that withdraws a setting changes its own controls inside a programmatic
  update; otherwise the change counts as a choice.

## Pause of the Linux fan worker (2026-12-31)

- The worker pauses while the fan itself is in doubt or held, not because some other
  setting is (`linux_daemon_fan_dormant()`, `source/linux_gpu_controller.h`). Entering the
  uncertain state after a failed write hands the fan back and drops the setting, so there
  is nothing left to run. A partial Apply after an incomplete resume also marks the state
  uncertain, without a handback: a general pause there would leave the fan standing at
  its last manual speed. Pinned by `21427-21429`, mutation `M106`.

## Critical temperature under a user's fan setting (2026-12-31)

- The configured fan is obeyed at any temperature. Both clients show a notice when the
  sensor reaches 90 °C while that setting holds a fan below its maximum, and withdraw it
  below 85 °C (`source/fan_heat_notice_policy.h`). Taking the fan away instead was decided
  against: it would change what the user configured.
- The duty compared is the one the setting asks for at this temperature, not the driver's
  target readback: that one is missing on some GPUs and 0 while fans start (`22200-22205`).
- One episode belongs to one GPU; another card starts its own (`22215`, `M152`).
- On Windows the heat warning and the fan-failure notice wait for the tray icon apart from
  each other. Neither replaces the other, and a waiting heat warning is only dropped when
  its episode ends (`22206-22212`, `M151`).

## What an emergency handback may count as safe (2026-12-31)

- **No fan-policy control is not a conflict.** Some GPUs export the policy entry points and
  answer `NOT_SUPPORTED`. `fan_policy_api_absent()` treats that like a missing entry point:
  an accepted default-speed write is Auto. Any other error still counts against it
  (`22500`, `22501`, `M128`).
- **A fan out of reach.** When the driver lists fewer fans than Green Curve owns, the listed
  ones cool at the emergency duty instead of returning to Auto, and the outcome is
  `PARTIAL` whatever they reached (`22503-22506`, `M129`, `M130`).
- **The count to compare with** is remembered on every successful reading and survives a
  rebuilt backend for the same GPU (`linux_backend_note_fan_count()`, `22507`, `22508`,
  `M131`).
- **Windows shows what runs now.** After a loss of settings the cached control state is not
  served until the controls were read again (`g_serviceControlsNeedRead`,
  `source/service_control_state.h`, `22621`, `M127`); after a failed Apply it is published
  again once the old settings are retired (`22612`, `M124`).

## Shared non-transactional emergency fan handback (2026-12-29)

Source anchors: `source/fan_emergency_handback_policy.h`,
`source/main_runtime_nvml_fans.cpp` (`nvml_emergency_fan_handback()`),
`source/main_service_lifecycle_apply.cpp` (`service_release_owned_fan_on_write_failure()`),
`source/main_service_recovery.cpp` (`service_disable_automatic_restore()`),
`source/main_service_pipe_switch.cpp`,
`source/main_service_reset_fan.h`,
`source/main_service_ownership_handback.cpp`,
`source/main_fan_runtime_failure.cpp`,
`source/main_gpu_rollback.h`,
`source/linux_backend_fan_control.h` (`linux_backend_emergency_fan_handback()`),
`source/linux_fan_ownership.h`,
`source/linux_fan_runtime.h`,
`tests/windows_full_sim_scenarios_ext.h` (Suite 9A/9B, `20820-20831`),
`tests/linux_full_sim_scenarios_ext.h` (`20905-20909`),
`tests/sim_virtual_world_tests.cpp` (`20580-20583`),
`tools/sim_gates.py`.

- **Why transactional fan writes failed emergency cooling:** ordinary manual
  fan writes (`nvml_set_fan_manual()`) abort on the first failing fan and roll
  back earlier fans. On a 3-fan GPU where one fan refuses manual writes and
  another refuses driver Auto, calling transactional `nvml_set_fan_manual(100)`
  aborted emergency cooling and left the Auto-refusing fan stranded at low
  manual duty while clearing ownership and publishing no fault.
- **Invariant:** every emergency handback path on both OSes (failed Apply,
  runtime escalation/stall, ownership handback, shutdown, GPU rollback, and
  Linux uncertain/lockout paths) executes `fan_emergency_handback_execute_ex()`
  (via `fan_emergency_handback_execute()` wrapper):
  pass 1 tries driver Auto independently on every controllable fan and reads
  back; pass 2 tries clamped emergency maximum (`FAN_RUNTIME_EMERGENCY_PERCENT`)
  independently only on fans not verified Auto; it never aborts on one fan's
  failure, never rolls back a fan that reached Auto or emergency cooling, and
  **never reuses pass-1 Auto write success as evidence after an intervening
  pass-2 manual policy attempt** when policy readback returns unsupported.
  When an emergency attempt achieves neither verified Auto nor verified
  emergency cooling (including explicit write failure, `SILENT_NOOP`, clamping
  below target, or contradictory/missing readback), one bounded recovery runs:
  if `autoWriteOk[f] && emgRes[f].policyWriteAttempted`, one Auto-restore
  attempt runs and counts as Auto only when live policy readback explicitly
  confirms Auto; if `!autoWriteOk[f]`, one bounded emergency duty retry
  (`recoveryEmergencyAttemptedCount` / `recoveryEmergencyVerifiedCount`) runs
  so a transient error or one-shot `SILENT_NOOP` recovers to protective duty
  when the manual emergency path works (`20587`, `20980-20981`, `21020`,
  `M29`).
  Mixed-fan `unsupportedAutoCount` is tracked explicitly, and compact summary
  tags (`rec-auto-unverified`, `auto+emg-fail`, `emg-pol+duty-fail`,
  `emg-duty-fail`, `unverified`) distinguish unresolved states. Outcomes
  distinguish `ABSENT`, `VERIFIED_AUTO`, `EMERGENCY_COOLING`, `PARTIAL`,
  `FAILED`, and `UNKNOWN`; `PARTIAL`/`FAILED`/`UNKNOWN` map to
  `SERVICE_FAN_HANDBACK_FAILED`, preserve active/marker ownership until
  verified Auto or Reset, and put the compact per-fan summary
  (`auto=... emg=... fail=... [f3:...]`) first in the 104-byte
  `ServiceFanFault::detail` buffer so per-fan fault tags are not truncated.
  On verified Auto handback, stale `SERVICE_FAN_FAULT_REPEATED_FAILURES`
  records with `handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO` are cleared
  (preserving confirmed stalls and standby stashes): Windows via
  `service_fan_fault_clear_stale_handback()` (`source/main_service_fan_fault.cpp`,
  `21025-21026`, `M35`) and Linux in `source/linux_fan_ownership.h` (`21022`,
  `M32`).
- **First-Apply fan mutation tracking & rollback Auto dedup (Windows):**
  `AppData` tracks `fanMutationAttempted`,
  `lastRollbackFanHandbackAutoVerified`, `lastRollbackFanHandbackIncomplete`,
  `lastRollbackFanHandbackOutcome`, and `lastRollbackFanHandbackSummary`
  (`source/app_shared.h`, `source/main_runtime_nvml.cpp`,
  `source/main_gpu_rollback.h`, `source/main_service_apply_runtime.cpp`,
  `source/main_service_lifecycle_apply.cpp`). Rollback runs
  `nvml_emergency_fan_handback()` whenever `!fanIsAuto || activeFanMode !=
  AUTO || fanMutationAttempted` and records both verified Auto and incomplete
  outcomes instead of discarding them;
  `service_release_owned_fan_on_write_failure()` skips a duplicate second
  handback pass when rollback already verified Auto (`M28`, `20981`), or
  consumes an incomplete rollback record directly and publishes the non-Auto
  `ServiceFanFault` even when no prior manual fan intent existed.
  Verified by Suite 10F-1 (`20980-20981`, fail-after-mutation, 1-shot
  `SILENT_NOOP` recovery to 100%, persistent `SILENT_NOOP` at 35% with fault
  and ownership, and `defaultFanCalls == 3` dedup), `10F-1c` (`21025-21026`),
  and `M21`/`M28`/`M29`/`M35`.
- **Emergency ownership separation (Windows):** both
  `service_fan_runtime_handback_publish(..., retireNonFanIntent = true)`
  (`source/main_service_fan_fault.cpp`) and
  `service_disable_automatic_restore(..., keepEmergencyOwnership = true)`
  (`source/main_service_recovery.cpp`) strip all non-fan tuning domains (OC,
  memory, power, locks, VF points, advanced domains, profile slot attribution)
  while retaining only physical GPU binding and unresolved/emergency fan
  ownership, so a subsequent fan-only Apply and standby/resume cannot resurrect
  rolled-back settings.
- **Linux shutdown & fault propagation:** graceful shutdown
  (`daemon_release_fan_to_driver()` in `source/linux_daemon_serve.h`) routes
  through `linux_backend_emergency_fan_handback()` instead of all-fan manual
  fallback, preserving fans already verified Auto and retiring the ownership
  marker only when `autoOk`. Incomplete emergency outcomes in
  `source/linux_fan_ownership.h` publish client-visible `ctl.fanFault` records
  through `daemon_fan_fault_record()` (`source/linux_fan_fault_record.h`), with one
  monotonic serial counter shared with `source/linux_fan_runtime.h`. `LinuxGpuState` caches
  `lastKnownFanCount` bound to `lastKnownFanCountGpu` on successful
  `getNumFans` queries (`source/linux_backend.h`,
  `source/linux_backend_nvml_write.cpp`,
  `source/linux_backend_fan_control.h`); transient `getNumFans` failure during
  emergency handback falls back only when `lastKnownFanCount > 0` and
  `linux_gpu_identity_matches(&lastKnownFanCountGpu, &selectedGpu)`.
  `daemon_release_fan_to_driver()` also publishes `ctl.fanFault` when shutdown
  handback is incomplete. In `source/linux_daemon_snapshot_runtime.cpp`,
  `populate_snapshot()` reports `FAN_MODE_FIXED` (with emergency duty and
  dormant worker flags) whenever the ownership marker matches the selected GPU
  and `fanFault` holds non-Auto emergency/unresolved ownership (`21021`,
  `M30`), so snapshots never claim `AUTO` while manual emergency cooling holds
  a fan. Covered by Linux Suite 8b (`20986`), 8c (`20987`), 8j (`21020-21022`),
  and `M23`/`M30`/`M32`.
- **Watchdog coverage:** `service_release_owned_fan_on_write_failure()`,
  `service_shutdown_owned_fan()`, `escalate_fan_runtime_handback()`, and the
  post-lock bodies of `SERVICE_CMD_APPLY` and `SERVICE_CMD_RESET` execute under
  `ServiceHardwareWorkScope` so hung recovery or preparation driver calls remain
  visible to the hardware wedge watchdog even when no fan worker runs.
- **Windows failed-Apply handback history:** the original gap where
  `service_disable_automatic_restore()` retired ownership without releasing an
  owned manual fan was caught by Suite 8 random-walk exploration and fixed via
  `service_release_owned_fan_on_write_failure()`. Ordinary Reset continues to
  use `service_reset_fan_to_driver()`.
- **Verification:** Suite 9A/9B (`20820-20831`, including standalone
  no-worker watchdog check), Linux Suite 6 (`20905-20909`), virtual-world
  policy permutations (`20580-20583`), `stateful_sim` libFuzzer (20,000 runs),
  mutation checks (`M1`-`M4`, `M8` all killed), and source gates in
  `tools/sim_gates.py`, `tools/fan_gates.py`, and `tools/apply_ceiling_gates.py`.
  Software-simulated only; physical multi-fan partial-refusal hardware remains
  unverified.

## Windows fan hysteresis re-verify and Linux fan-ownership hardening (2026-12-26)

Source anchors: `source/fan_runtime_policy.h` (`fan_curve_windows_tick_target()`),
`source/main_fan_runtime.cpp`, `source/linux_fan_ownership.h`,
`source/linux_auto_restore_runtime.h`, `source/linux_fan_runtime.h`,
`tests/fan_intent_tests.cpp` (`12770-12772`),
`tests/linux_fan_ownership_tests.cpp` (`14234-14235`),
`tests/fan_handback_runtime_tests.cpp`.

- **Windows 15 s re-verify preserves hysteresis:** periodic fan-curve re-verify
  ticks previously evaluated raw curve duty and replaced `fanCurveLastAppliedTempC`
  even when temperature had not dropped by the hysteresis margin, overriding
  hysteresis early. `fan_curve_windows_tick_target()` now holds
  `targetPercent = lastAppliedPercent` and keeps `nextAppliedTempC = lastAppliedTempC`
  while hysteresis blocks a drop, updating the duty/anchor only when hysteresis
  allows movement or temperature rises.
- **Windows fan runtime locking:** `stop_fan_curve_runtime()` state resets and
  fixed-fan `fanRuntimeLastApplyTickMs` updates execute under `g_appLock` so
  concurrent pipe snapshot readers observe coherent state.
- **Linux fan ownership and timed-wait safety:** when a fan-ownership handback
  fails to store its in-flight attempt marker on disk,
  `daemon_fan_ownership_handback_at_start()` now latches `HANDBACK_INCOMPLETE`
  instead of proceeding without a persisted attempt count; successful return
  synchronizes `ctl.fanOwnershipRecord = inFlight` after resetting
  `handbackAttempts = 0`. Scoped `bootProfile` auto-restore that omits the fan
  domain retires any inherited fan ownership marker once hardware commits. The
  Linux fan worker timed-wait loop checks `waitResult == 0` and logs unexpected
  non-`ETIMEDOUT` `pthread_cond_timedwait()` errors.
- **Verification:** pure/native tests `12770-12772` and `14234-14235`, ASan/UBSan,
  WSL Linux regression harness, and source gates (`build.py` pinning
  `fan_curve_windows_tick_target`). No live GPU fan hardware replay was run.

## Windows verified fan handback (2026-11-21)

Source anchors: `source/control_readback_policy.h` (`FanReadbackValidity::policyUnsupported`),
`source/main_runtime_nvml_fans.cpp`, `source/main_fan_zero_rpm.cpp`,
`source/main_service_reset_fan.h`, `source/main_service_apply_runtime.cpp`,
`source/fan_intent_policy.h` (`fan_fault_should_clear_after_apply()`),
`source/main_service_host.cpp`, `tests/fan_handback_runtime_tests.cpp` (`12889`, `12900-12910`, `12920-12926`),
`tests/fan_intent_tests.cpp` (`12737`), `tools/fan_gates.py`.

`source/main_runtime_nvml_fans.cpp` reads a fresh controllable fan count before
issuing Auto writes and initializes `g_app.fanIsAuto = false` on read start so
failed reads or operational policy-read errors never masquerade as Auto.
Success requires positive Auto policy from each fan and the same count on
verification, except on older drivers/GPUs where `nvmlDeviceGetFanControlPolicy_v2`
is absent or returns `NVML_ERROR_NOT_SUPPORTED` for every fan
(`live_fan_policy_readback_unsupported()`), in which case every per-fan Auto
write returning `NVML_SUCCESS` plus a consistent fan-count readback confirms
Auto. Partial readback failures or partial `NOT_SUPPORTED` responses still fail.
`source/main_service_reset_fan.h` explicitly skips fanless GPUs via
`app_fan_control_known_absent()`, short-circuits Reset handback only when no
runtime is active, no non-Auto fan intent is owned (`service_owned_fan_is_non_auto()`),
and `live_fan_policy_readback_complete() && g_app.fanIsAuto` holds, and retains
either the running runtime (`service_reset_retain_running_fan()`) or unreturned
emergency manual fan intent (`service_reset_retain_owned_fan()`) if Reset
handback fails. During graceful service stop, `source/main_service_host.cpp`
closes the request lane, serializes handback with the fan worker (covering both
active runtimes and emergency-owned manual fan intent), and attempts emergency
maximum if Auto fails before full GPU Reset runs. Post-Apply fan fault
retirement (`source/main_service_apply_runtime.cpp`) goes through
`fan_fault_should_clear_after_apply()`, preserving any active fan fault when
post-Apply fan-intent invariant repair fails. The scripted driver in
`tests/fan_handback_runtime_tests.cpp` covers count loss, unknown policy,
unsupported policy readback, fanless Reset, post-emergency Reset/shutdown
handback, and emergency ownership retention.

## Fan stall evidence and safe Reset handoff (2026-11-21)

Source anchors: `source/fan_stall_policy.h`, `source/main_fan_stall.cpp`,
`source/main_runtime_nvml_fans.cpp`, `source/main_fan_runtime_failure.cpp`
(`escalate_fan_runtime_handback()`), `source/main_service_fan_fault.cpp`,
`source/service_fan_fault.h`, `source/fan_fault_notice_policy.h`,
`source/gui_fan_fault_notice.h`, `source/linux_fan_runtime.h`
(`daemon_fan_stall_check()`, `daemon_fan_runtime_lockout()`),
`source/linux_backend_fan_control.h` (`linux_backend_fan_stall_sample()`),
`tests/fan_stall_tests.cpp`, `tests/fan_handback_runtime_tests.cpp`,
`tests/fan_runtime_followup_tests.cpp`, `tests/gui_auto_restore_notice_tests.cpp`,
`tools/fan_gates.py` (`check_fan_fault_reporting()`, `check_fan_stall_detection()`).

Windows standby (2026-11-28): a repeated-failure service handback between
suspend and the standby restore's write keeps the intent it replaced, and that
restore replays it once; confirmed fan stalls (`SERVICE_FAN_FAULT_STALL`) are
excluded and drop any prior stash. See "A fan handback inside the standby
window" in [auto-restore-policy](auto-restore-policy.md).

The failure ladder below reacts to a refused write or temperature read. It
cannot see a fan that accepts every write and does not turn (seized bearing,
unplugged fan, a duty that never reaches the motor). Under a manual duty the
driver's own control is out of the loop, so both runtimes now run a shared
stall check after every successful tick.

**Decision (`fan_stall_policy.h`).** Per fan, from readings the runtime takes
at most every 2 s:

- Judged only while the runtime commands a manual duty (not a zero-RPM curve's
  driver-automatic phase), the driver reports MANUAL policy for that fan, and
  the duty (the driver's intent when it answers, else the command) is at least
  the advertised minimum and never below 30%. Each of these is its own gate;
  the fixtures break each one alone.
- The per-fan RPM channel counts only after a nonzero reading for that fan on
  this GPU in this process. The duty percentage is context in the diagnostic.
  A nonzero duty from NVML can be intended speed even when the fan is stopped.
  It cannot open, close or substitute for an RPM observation.
- Zero RPM opens the window after proof. Confirmation needs 20 s and at least
  3 consecutive stopped readings no more than 12 s apart. Motion, a missing
  RPM reading, a failed read, a new command or a gap closes the window. A GPU
  change also drops proof. Confirmation clears all windows.
- The NVML RPM API may also report an intended speed on some driver and board
  combinations. A device that lacks a usable RPM signal has no stall verdict
  from this check. The ordinary fan failure ladder remains available.

**Windows Reset handoff.** Reset holds the runtime lock across the handoff.
It stops custom cooling after the driver accepts Auto and every fan's policy
is verified. On failure it keeps the live fan runtime and only its fan intent,
demotes profile attribution to ad hoc and clears restart replay. Explicit
Reset lockout disables automatic profile restoration while preserving live
cooling. See `source/main_service_reset_fan.h`,
`source/main_service_apply_runtime.cpp` and `source/main_service_recovery.cpp`.
The fixture checks both refusal and incomplete policy readback followed by
successful handoff.

**Reaction.** The existing handback, entered directly: driver automatic
control, forced 100% if the driver refuses, runtime stopped. Driver auto, not
100%, because it fixes the case where the manual duty never reaches the motor,
is no worse for a physically dead fan, and is the validated default if a tach
lies. Linux also writes the UNCERTAIN record and enters uncertainty (worker
idles until an explicit Apply/Reset). Windows enters no lockout, matching its
repeated-failure escalation; a re-Apply restarts the runtime and the retained
proof re-detects a fan that is still stopped.

**Reporting (protocol v39).** `ServiceSnapshot.fanFault` (`ServiceFanFault`,
128 bytes): kind (repeated failures or stall), per-producer serial, fan, duty,
stalled-for, and the outcome (driver auto, emergency 100%, or neither
confirmed). Both trust paths validate it; a stateless refusal carries none.
The GUI (status line plus an audible tray balloon), the TUI and the Linux
status/JSON output announce each fault once (`gc_fan_fault_observe()`); a
record that returns to NONE re-arms the observer. Both the Windows service and
the Linux daemon clear it on a committed Apply that owns the fan domain or a
Reset (non-fan Applies preserve `ctl.fanFault` on Linux).

**Honest state after a handback (Windows and Linux).** Both escalations used to
leave the curve in the owned intent, so clients kept showing it and later
non-fan Applies revived it. On Windows, `service_fan_runtime_handback_publish()`
drops the fan from `g_serviceActiveDesired` on driver-auto handback (retiring
the ownership marker, `g_serviceActiveDesiredGpu`, and profile metadata to
`NONE/0` if nothing else is owned, or demoting to `AD_HOC/0` when other domains
remain) or owns Fixed 100% with canonical defaults (`lockCi = -1`,
`powerLimitPct = POWER_LIMIT_DEFAULT_PCT`) when the driver refused, and clears
or re-persists the restart-reapply snapshot outside `g_appLock` so a controlled
restart cannot replay the handed-back fan. On Linux,
`daemon_fan_runtime_lockout()` applies the same owned-intent update to
`ctl.activeDesired` / `ctl.hasActiveDesired` / `ctl.activeTarget` before writing
`LINUX_DAEMON_RECORD_UNCERTAIN`; `populate_snapshot()` gates `activeFanMode`,
`fanCurveRuntimeActive`, `fanFixedRuntimeActive`, and `control->fanMode` on
`intentMatchesSelected`, `!ctl.stateUncertain`, and shared
`linux_daemon_fan_runtime_active()` (`fan_intent_policy.h`).

**Not done: a periodic runtime-vs-intent check.** Every deliberate runtime stop
now updates the owned intent (handback) or happens inside a transaction that
publishes one (Apply/Reset, checked by the post-Apply invariant); the
update-install handback precedes the service's replacement. Either divergence
direction leaves the fan under active control (driver or runtime), so a
periodic check would be diagnostics only and was left out.

Diagnostics: `fan stall: fan N RPM channel proven`, `fan stall: fan N reads stopped
under a manual P% duty ...; confirming over 20 s`, `... stall window closed:
<reason>` (per-fan, at most one per 30 s with a suppressed count), `FAN STALL:
Fan N did not turn at P% for S s (tach ..., measured ...)`, `fan fault:
recorded for clients ...`, `fan fault: owned fan intent Curve -> Auto after the
driver-auto handback`; Linux uses the `daemon fan stall:` / `daemon FAN STALL:`
/ `daemon fan fault:` prefixes; clients log `GUI: fan fault notice` / `tui: fan
fault notice`.

Verified by fixtures only: policy table 12800-12831, record and notice
12832-12855, Windows handback 12856-12869, Windows stall check 12870-12879 and
12887-12888, GUI notice 12880-12884, Linux worker 12890-12899; scratch-copy
mutations of each gate failed the matching case. No stalled fan on hardware.

Last verified: 2026-11-20.

## A profile switch never releases an owned fan curve (2026-11-20)

Source anchors: `source/service_scoped_apply_policy.h`
(`service_upgrade_legacy_scalar_scope()`, `ServiceLegacyUpgradeKept`),
`source/main_runtime_capture.cpp` + `source/gui_apply_shape_policy.h`
(`gui_full_apply_carries_fan()`), `source/fan_intent_policy.h`,
`source/main_gpu_state.cpp` (`current_green_curve_fan_intent_mode()`),
`source/main_fan_runtime.cpp` (`initialize_gui_fan_settings_from_live_state()`),
`source/main_service_fan_intent.cpp`, `source/main_service_apply_runtime.cpp`,
`source/profile_ownership_policy.h`, `source/linux_daemon_scoped_apply.h`,
`source/linux_backend_mutation.cpp`, `source/linux_daemon_snapshot_runtime.cpp`,
`tests/fan_intent_tests.cpp` (12720-12769), `tools/fan_gates.py`
(`check_fan_intent_consistency()`).

Observed on Windows: Profile 4 (fan curve) applied, then Profile 3 (same
curve, zero-RPM off) applied from the GUI. The fan stopped at idle while the GUI
and tray showed Profile 3 and its curve as active. The debug log showed
`fan ownership differs profile=1 active=0`, `apply-scope: scope=2`,
`service_apply_desired_settings: ... fanMode=0`, `apply fan auto: restored
driver auto, runtime stopped` and then `service response APPLY: ... fanMode=2`.

Four faults combined:

1. **Contract change in the scope upgrade (both platforms).** The GUI's full
   (reset-before-apply) request omitted an unchanged fan; in a LEGACY request
   that means "keep". `service_upgrade_legacy_scalar_scope()` turned the
   request into `DESIRED_SCOPE_REPLACE_PROFILE` whenever the previous intent
   held exact memory/power/authoring, and an explicit replacement reads an
   omitted owned domain as a release: the scoped plan wrote driver Auto and
   dropped the fan from the owned intent. The upgrade now copies omitted
   memory, power and fan ownership from the previous intent for a
   non-replacement reset request, which is what both legacy backends always
   did (`service_merge_desired_after_mutation()`, `reset_oc_before_gui_apply()`
   never touch those domains). A verified named-profile replacement still
   releases omitted domains.
2. **GUI request shape.** A full GUI Apply now always carries an owned
   Fixed/Curve fan (`gui_full_apply_carries_fan()`); only an unchanged Auto is
   omitted, so an external fan controller is not disturbed. The service writes
   nothing when the selection already holds (`fan_setting_matches_current()`).
3. **Stale reported mode (Windows service).** The post-write
   `refresh_global_state()` ran `initialize_gui_fan_settings_from_live_state()`,
   which set `g_app.activeFanMode` from the still-published OUTGOING intent
   (Curve). `current_green_curve_fan_intent_mode()` then fell back to that
   mirror once the new intent no longer claimed the fan. Same class as
   F-RESET-INTENT, now removed structurally: in the service the mirror follows
   the running runtime (`fan_runtime_driven_mode()`) and the reported mode comes
   from the owned intent, else the runtime (`service_reported_fan_intent_mode()`).
4. **Relaxed profile match.** The post-write identity check and the tray
   indicator accepted any profile fan against an unclaimed active fan. Only an
   Auto profile may now match an unclaimed fan
   (`profile_ownership_fan_mismatch_allowed()`).

**Invariant (Windows service, every successful Apply):** after the intent is
published, the fan runtime drives exactly what it owns: a Fixed/Curve intent
has its runtime running with the same duty or normalized/clamped curve, and an
Auto or unclaimed fan has none (`fan_runtime_intent_verdict()`). A violation is
logged, repaired through the same `apply_fan_settings()` step, and raises the
outcome to WARNING (repaired) or ERROR (not repaired) with a message, so it is
never silent. Linux needs no separate check: its worker derives its state from
`ctl.activeDesired` on every cycle. Its snapshot now reports Auto for an
unclaimed fan instead of a stale `fanMode` field.

Diagnostics: `apply-scope: legacy request upgraded to scope=N replacement=R kept
mem=M power=P fan=F`, `capture_gui_apply_settings: OC reset-before-apply ...
fanChanged=C fanCarried=F fanMode=N`, `fan intent: service activeFanMode X -> Y
(follows the running fan runtime)`, `FAN INVARIANT VIOLATION: origin=apply
verdict=...`, `fan intent invariant: apply repair SUCCEEDED|FAILED`, Linux
`daemon apply: legacy request upgraded ...` and `apply: legacy request upgraded
...`.

Open questions / stale-risk: the invariant runs at transaction boundaries only.
Failure and stall handbacks update the owned intent directly (above), while an
update-install handback immediately precedes service replacement. Verified by
fixtures and the executable Windows fan step; the exact GUI sequence was not
replayed on hardware.

Last verified: 2026-11-20.

## GPUs without a controllable fan (F-FANLESS, 2026-11-18)

Source anchors: `source/fan_request_policy.h` (the rule),
`source/main_fan_apply.h` (`fan_setting_matches_current()`,
`validate_desired_fan_settings_for_apply()`, `apply_fan_settings()`,
`app_fan_control_known_absent()`), `source/main_runtime_control.cpp` (GUI
capture), `source/config_profiles_gui_state.cpp` (profile load),
`source/linux_backend.h` (`linux_fan_request_disposition()`,
`LinuxHardwareSnapshot::fanCountReported`), `source/linux_backend_mutation.cpp`
(capability derivation, fan phase), `source/linux_backend_preflight.h`,
`source/service_inert_request_domains.h` (snapshot-based missing-domain mask
shared by the daemon precondition gate in
`source/linux_daemon_snapshot_runtime.cpp` and the TUI gates in
`source/linux_tui_authority.h`, `linux_tui_actions.cpp`,
`linux_tui_mutation_actions.cpp`, `linux_tui_profile_load.h`),
`source/linux_backend_fan_control.h` (fan setters moved out of
`linux_backend_mutation.cpp` to keep it under the size limit),
`tests/fan_request_apply_tests.cpp` (12100-12136),
`tests/linux_scope_preflight_tests.cpp` (12140-12145),
`tests/regression_main.cpp` (TUI draft binding, 12150-12154),
`tools/fan_gates.py` (`check_fanless_request_rule()`).

Notebook boards leave cooling to the platform embedded controller, so the
driver reports zero fans (or refuses the fan-count query) and the fan controls
are disabled. The fan domain still travels in requests: the GUI selection
defaults to Auto and every saved profile carries the mandatory fan keys.
Reported against an RTX 4080 Laptop GPU: no undervolt could be applied.

- **Windows root cause:** `fan_setting_matches_current()` answered "never
  matches" whenever `fanSupported` was false, so GUI capture always attached a
  fan-auto request and the apply path called `nvml_set_fan_auto()`, which
  refuses without a fan ("Fan auto unsupported"). That counted as a core
  failure and the whole transaction, VF curve included, rolled back.
- **Linux root cause:** the TUI draft binding/edit/Apply checks, the daemon
  precondition gate and `linux_backend_preflight()` all treated any `hasFan`
  request as needing the fan domain, which a fanless board never advertises
  ("requested GPU domains are unavailable", detached TUI drafts), so every
  profile apply was refused. The TUI also blocked switching a loaded Fixed/Curve
  profile back to Auto ("Fan editing disabled"); Auto now stays selectable when
  fan control is known absent.

**The rule** (fan counterpart of the inert power request, F-POWER-SURFACE in
[gpu-backend.md](gpu-backend.md)): without a controllable fan, Auto is the only
fan state that exists. An Auto request there is **inert**: it keeps fan
ownership for profile equality and active intent, writes nothing, takes no part
in the rollback decision and is never an unavailable domain. Fixed or Curve
there is **refused by name before any write** (`fan_request_refusal_text()`).

Invariants:

- "No controllable fan" needs positive evidence: no fan reported this session
  (`fanSupported` on Windows, the snapshot's fan count on Linux) **and** the
  capability probe classifies the fan domain ABSENT or REFUSED. An UNPROBED
  domain keeps the hardware path.
- A reported fan is never inert, even with a stale "missing" capability.
- Linux now classifies a reported zero-fan board ABSENT (was REFUSED), matching
  the Windows probe. A reported fan whose policy read failed keeps the old
  refusal "fan state cannot be snapshotted safely".
- Windows prevalidation refreshes the fan read once (read-only) when no fan has
  been reported; with still no fan and no evidence of absence it refuses the
  fan request before any write instead of failing after the VF writes.
- The Windows GUI never captures or adopts a non-Auto fan mode on a fanless GPU:
  the controls are disabled, so such a mode could not be changed back.

Diagnostics: `apply fan prevalidation: Auto on a GPU without a controllable
fan ... is inert`, `apply fan prevalidation: REFUSED before any write`,
`apply fan: Auto on a GPU without a controllable fan; nothing to write`,
`capture_gui_desired_settings: GPU has no controllable fan`, `profile load: fan
mode N not adopted`, Linux `fan: Auto on a GPU without a controllable fan ...
is inert`, `fan: REFUSED before any write`, `apply: fan Auto ... no fan phase`
and `daemon mutation gate: fan Auto ... is inert`.

Open questions / stale-risk: not run on notebook hardware; whether a given
notebook driver answers the fan-count query with zero or with NOT_SUPPORTED is
unverified (both classify as missing). Linux intent readback still reports an
inert fan request as unverifiable (`READBACK PARTIAL`), as it does for an inert
power request.

Last verified: 2026-11-18 (fixture and preflight cases; no hardware run).

## Uncertain state returns the owned fan (2026-10-27)

Source anchors: `source/linux_fan_ownership.h`
(`daemon_enter_uncertain_state()`), `source/linux_daemon.cpp`,
`source/linux_auto_restore_runtime.h`, `source/linux_startup_policy.h`,
`tests/linux_fan_ownership_tests.cpp`, `tools/fan_gates.py`.

The Linux fan worker idles while the daemon state is uncertain. Every failure
that enters that state after a hardware write therefore returns a fan this
daemon owns to driver automatic control first, with emergency maximum duty
when the driver refuses. Covered entries: failed Apply/Reset persistence,
failed rollback or record restore, and failed automatic or startup restores.
A verified handback retires the ownership marker; a refused one keeps it.

The rule matches Windows rollback, which already returns the fan to driver
automatic control. Before it, a curve's last manual duty stayed pinned
without temperature tracking until a later explicit operation succeeded.
Ownership binding still applies: another adapter's ownership or an
unavailable backend is logged and left untouched. Startup state loads and the
worker's own escalation retires the marker only when driver automatic control
was restored; a failed handback retains it. Diagnostics:
`daemon state: entering uncertain state` and `uncertain state (...) returned
the fan`. Fake-driver cases cover these paths; hardware is unverified.

The worker's own repeated-failure lockout between a suspend and the resume
restore is the one uncertainty the resume restore may pass, once, to replay the
curve it replaced (2026-11-28; confirmed stalls remain excluded;
[linux-scaffold](linux-scaffold.md), "A fan lockout between suspend and the
resume restore").

Last verified: 2026-11-28 (Linux resume waiver; earlier paths 2026-10-27).

## State reads never run deferred fan recovery (2026-10-27)

Source anchors: `source/linux_daemon.cpp`,
`source/linux_daemon_snapshot_runtime.cpp`, `source/linux_gpu_selection.h`,
`source/linux_fan_runtime.h`, `source/linux_auto_restore_policy.h`,
`source/linux_auto_restore_runtime.h`, `tests/fan_runtime_followup_tests.cpp`,
`tests/linux_fan_ownership_tests.cpp`, `tests/linux_tui_gpu_target_tests.cpp`.

An untargeted snapshot or telemetry read may initialize the Linux backend once
when the daemon started without a GPU. An automatic tick gets that one
read-only discovery attempt; an explicit TUI Refresh may request another
through the existing interactive request flag. The request only publishes the
new backend state and wakes the fan worker. `select_request_gpu()` no longer
performs deferred fan handback as part of a state read.

The worker performs the deferred handback under `g_lock` before normal fan
maintenance. If recovery moves ownership to another adapter, it increments the
daemon GPU generation before capturing the worker's observation generation.
Case 7631 executes this ordering; case 7630 covers the explicit read-time
discovery rule.

Automatic restore remains mutation-class: backend preparation may run the
deferred handback before selecting its restore target. It then rechecks the
automatic-restore guard, daemon uncertainty, pending ownership recovery, and
the selected target's fan ownership before the first profile write. Cases
7632-7633 execute the pure post-preparation authority predicate. The startup
policy no longer enters uncertainty itself; `daemon_automatic_restore_write()`
owns that transition and its fan handback on every path that reached a write.

Live GPU scheduling and physical multi-GPU handback remain hardware-unverified.

Last verified: 2026-10-27.

## Crash handback target (2026-10-27)

Source anchors: `source/ownership_handback_policy.h`,
`source/linux_fan_ownership.h`, `source/linux_daemon_state.cpp`,
`source/linux_daemon.cpp`, `source/linux_daemon_serve.h`,
`source/linux_auto_restore_runtime.h`,
`tests/linux_fan_ownership_tests.cpp`.

The Linux fan marker v2 records the written adapter, its location role and
optional physical UUID. Startup resolves that record before its first fan
write, including emergency cooling. Unavailable or ambiguous targets retain
the marker, publish handback-incomplete lockout and perform no write. A
committed marker cannot be replaced with another adapter's ownership.

Loaded ownership retains its complete binding in memory until verified recovery.
Apply and Reset check that binding before mutation; another adapter cannot
replace or retire it. A same-target manual-fan Apply durably assumes ownership,
and a verified fan-auto Apply or Reset retires it. A sparse Apply without a fan
write keeps inherited recovery pending and cannot clear its restore lockout.
Shutdown leaves inherited pending handback for startup; ownership assumed by
this process is returned even after a failed Apply clears active intent.
Exhausted startup attempts retain the binding for explicit recovery without
retrying automatically. A start whose GPU backend was unusable defers the
handback. An untargeted state read may bring the backend up and wake the worker,
which performs the counted handback on its own adapter before normal
maintenance. Automatic-restore re-initialization performs it during backend
preparation and then rechecks ownership before selecting and writing its target
(`daemon_fan_ownership_resume_deferred_handback()`, 2026-10-27). Legacy multi-adapter ownership still allows an explicit
Reset to name its target. Diagnostics distinguish loaded ownership, refused
cross-adapter writes, preserved markers and pending lockout re-arm.

The frozen v1 layout widens without inventing target evidence. Its handback
may bind the sole resolved GPU; multiple GPUs require explicit recovery.
The in-flight v2 record is durable before the write. The two-attempt limit,
same-boot check, unsupported-device compatibility and optional-UUID fallback
remain in effect. Diagnostics distinguish target resolution from driver
handback failures. Fake-driver tests execute the orchestration and decoder;
physical multi-GPU handback remains hardware-unverified.

Last verified: 2026-10-27.

## Worker state and verification authority (2026-10-27)

Source anchors: `source/linux_fan_runtime.h`, `source/fan_runtime_policy.h`,
`tests/fan_runtime_followup_tests.cpp`.

The Linux worker captures its wake generation while holding the state lock,
using the same state-lock then wake-lock order as Apply. It rejects a changed
generation both before waiting and after reacquiring state for a poll. A
notification cannot be consumed with an older inactive snapshot, and a new
curve cannot inherit the previous curve's hysteresis on an already-due poll.
Each rejected snapshot emits one generation-labelled diagnostic.

A known intended fan duty is authoritative, including a mismatch and zero.
Windows passes the per-fan target validity bit independently of the numeric
value: zero may be valid, and a nonzero cached value may be stale.
Measured-duty fallback is used only when intent is unavailable. The executing
worker fixture covers both Apply interleavings, idle and normal operation,
lock order, contradictory intent and legacy fallback without sleeps.
Live GPU scheduling remains hardware-unverified. Last verified: 2026-10-27.

## Fan modes

Defined in `source/gpu_core.h`:

| Mode | ID | Description |
|------|-----|-------------|
| `FAN_MODE_AUTO` | 0 | Driver-controlled automatic fan |
| `FAN_MODE_FIXED` | 1 | Fixed percentage manual fan |
| `FAN_MODE_CURVE` | 2 | Temperature-to-fan% curve with runtime enforcement |

## Fan curve data model

`FanCurveConfig` (`source/gpu_core.h`):

| Field | Type | Description |
|-------|------|-------------|
| `points` | `FanCurvePoint[8]` | Up to 8 temperature/fan% points |
| `pollIntervalMs` | int | Polling interval (normalized to 250ms min) |
| `hysteresisC` | int | Ordinary curve-downshift hysteresis (0-10C) |
| `zeroRpmEnabled` | `gc_bool8` | Opt-in native zero-RPM handoff below the first enabled point |
| `zeroRpmHysteresisC` | `gc_u8` | Independent zero-RPM fan-off gap (2-30C, default 5C) |

`FanCurvePoint`: `{ enabled, temperatureC, fanPercent }`

## Fan curve math (`source/fan_curve.cpp`)

- `fan_curve_set_default()`: 5-point default curve (30C→20%, 45C→35%, 60C→55%, 72C→72%, 84C→90%)
- `fan_curve_normalize()`: sorts enabled points by temperature, clamps poll interval to 250ms minimum
- Normalization clamps ordinary curve-downshift hysteresis to 0-10C and the
  separate zero-RPM fan-off gap to 2-30C. Enabling zero-RPM never rewrites the
  ordinary downshift value.
- If normalization sees fewer than two enabled points, it resets to the safe
  default curve while preserving normalized poll interval, both hysteresis
  values, and zero-RPM intent. This avoids the old out-of-bounds write risk
  from trying to append defaults while keeping all disabled points.
- `fan_curve_validate()`: ensures monotonically non-decreasing fan%, temperature gaps, enabled count
- `fan_curve_interpolate_percent()`: linear interpolation between adjacent enabled points
- `fan_curve_clamp_percentages()`: clamps all fan% to hardware min/max range

## Fan curve dialog (`source/fan_curve_dialog.cpp`)

- Modal Win32 dialog with temperature/fan% combo boxes per point
- Up to 8 editable points, enable/disable toggle per point
- Live preview of the curve shape
- Owner-drawn **Native zero-RPM** checkbox plus a dedicated **Zero-RPM
  fan-off gap** combo. **Curve downshift** remains a separate combo.
- A dynamic two-line, non-wrapping readout shows the actual ON temperature
  (first point) and OFF temperature (ON minus fan-off gap). Its 48dp region,
  expanded 580dp minimum client height, shared font, and `COL_LABEL`/`COL_BG`
  rendering keep the text unclipped and visually seamless with the dialog.
- The main-window curve button says **zero-RPM enabled** and describes **fan
  stop/start** thresholds. It does not use `zero-RPM off`, which could be read
  as the feature being disabled rather than the fan currently being stopped.
- Min dialog size: 500x580 dp

## Runtime enforcement

Fan curve mode runs a periodic worker in the service process:

1. Reads current GPU temperature via NVML
2. Interpolates target fan% from the curve
3. Applies via NVML manual fan speed
4. Tracks consecutive NVML failures; falls back to driver auto fan after repeated failures
5. Reasserts manual fan settings periodically (not just on temperature change)
6. Hysteresis prevents rapid oscillation around temperature boundaries

Linux and Windows share the pure transition contract in
`fan_runtime_policy.h`: input is current temperature, prior applied percentage,
hysteresis, curve, and force-refresh state; output is the next percentage and
whether a write is required. Rising demand applies immediately. A falling
target is held until temperature crosses the configured hysteresis threshold.
The Linux daemon computes the initial percentage during Apply, waits
interruptibly for the normalized `pollIntervalMs`, and wakes immediately on new
desired state, reset, shutdown, or repeated NVML failure. After repeated
failures it restores driver automatic control and records an uncertain outcome.
The worker keys its hysteresis memory to `ctl.fanWakeGeneration`: a newly applied
curve discards the prior curve's percentage/auto state and observes the policy
that the transaction just established. Without that reset, the next poll could
reassert an old target over a successful new Apply. Daemon fan-fault serials
stay process-wide (`g_daemonFanFaultSerial` in `linux_fan_runtime.h`) so client
`GcFanFaultObserver` deduplication on `(serial, kind)` keeps faults from
separate future GPU controllers distinct.

### Linux fixed-duty maintenance (2026-09-24)

The Linux fan worker used to run for **curve** mode only: a fixed duty was
written once by the Apply and never observed again, although the daemon's
startup comment claimed the worker kept "a curve or fixed duty" asserted. After a
GPU reset or anything else that handed the fan back to the driver, the snapshot
still reported `Fixed N%` (it is intent, not readback). Windows re-asserts fixed
duty on its own 5 s cadence. Now `linux_fan_runtime.h` also runs for
`FAN_MODE_FIXED` every `LINUX_FAN_FIXED_MAINTENANCE_INTERVAL_MS` (5 s):
`linux_backend_fixed_fan_check()` reads each fan's control policy and intent
(`getTargetFanSpeed`) and the pure `fan_fixed_maintenance_policy.h` decides:
policy not manual or intent more than 1% off the driver-clamped target ->
re-write; policy unreadable -> telemetry failure (never a blind write). The
outcome feeds the same `fan_runtime_observe_result()` escalation as curve mode
(driver auto after 3 failures, 100% if auto is refused, record UNCERTAIN). Logs:
`daemon: fixed fan re-asserted at N% (<reason>) ok=`, `daemon: fixed fan
maintenance failed (n/3)`. Tests 6460-6467. Not run on Linux hardware.

### When the controller dies (2026-09-23)

The runtime above only protects the fan while its process lives. Both
platforms now record fan (Windows: all GPU) ownership durably before the first
write and, on the next start in the same boot, hand it back once if the
previous instance died without doing so: driver auto first, forced 100% if the
driver refuses. Windows additionally returns the rest of the GPU to stock,
matching its graceful stop; Linux leaves clocks, matching its own. See
[auto-restore-policy](auto-restore-policy.md#once-per-crash-ownership-handback-2026-09-23)
and [linux-scaffold](linux-scaffold.md). The fan is the one owned domain that is
unsafe without a controller, which is why it always goes first.

### Windows service fan worker lifecycle (2026-09-24)

The service drives curve/fixed fans from one worker thread
(`main_service_fan_worker.cpp`). Its start/stop and its runtime-mutex wait are
decided by the pure `fan_worker_lifecycle_policy.h` (tests 6300-6317):

- **A stop requested by the worker itself only signals.** Repeated failures
  escalate through `report_fan_runtime_failure()` ->
  `escalate_fan_runtime_failure()` (`main_fan_runtime_failure.cpp`), which stops
  the runtime and therefore the worker, from inside the worker. It used to be a
  self-join (always a 5 s timeout) that released the runtime mutex and re-took
  it while the escalation still held `g_appLock`; a telemetry request taking the
  mutex and then `g_appLock` in that window deadlocked the service (ABBA) until
  the fan-pulse wedge watchdog forced an emergency restart.
- **Escalation never holds `g_appLock`.** Counting is
  `note_fan_runtime_failure_locked()`; the NVML handback (auto, else 100%) and
  the runtime stop run after the lock is released, as `apply_fan_curve_tick()`
  already required for every other NVML call (a VEH-killed thread would orphan
  the lock).
- **Stopping never releases the caller's runtime mutex.** The worker acquires
  it with `lock_service_runtime_unless_signaled(g_serviceFanStopEvent)`
  (`WaitForMultipleObjects({stop, mutex})`, stop first), so a stop reaches it
  wherever it waits. Before, `stop_service_fan_runtime_thread()` dropped the
  mutex for up to 5 s in the middle of an Apply/Reset, letting a logon/resume
  restore or the updater (which serialize on the mutex only, not the pipe
  dispatch lock) run a whole hardware transaction inside it.
- **Ensure joins a retiring worker** (alive but stop signalled) instead of
  calling it "already running", then creates a fresh one.
- **The worker handle is owned under the runtime mutex.** The service main
  thread's startup/shutdown/watchdog paths now take it (the watchdog with
  `try_lock_service_runtime(0)` so it never blocks behind a long Apply).
  `service_fan_worker_note_unserialized()` logs any remaining unlocked caller.

Gated by `fan_gates.check_service_fan_worker_serialization()`. Not reproduced on
hardware: the deadlock was established by reading the lock order, not observed.

**Native fixture (2026-09-24).** The cancellable wait itself is
`fan_worker_wait_for_runtime_lock()` in `fan_worker_lock_wait_win32.h`, free of
service globals; `lock_service_runtime_unless_signaled()` calls it.
`tests/fan_worker_lock_tests.cpp` (6550-6569, Windows only) runs it against
real threads, events and mutexes: free mutex -> acquired and owned; stop plus
free mutex -> stop wins and the mutex is NOT taken; the deadlock contract (the
stopper holds the mutex, signals and joins a queued worker without releasing,
still owns it afterwards); a queued worker acquires when the holder releases;
a dead owner -> ABANDONED with ownership transferred. Outcomes are forced by
ownership, not timing; the 10 s bounded joins are hang detectors only. Not
covered: the service's own ABBA ordering between `g_appLock` and the runtime
mutex, and fan pulse age during a long Apply (needs a hardware trace).

## Native zero-RPM curve mode (protocol v24)

`zeroRpmEnabled` is opt-in, preserving the old all-manual curve for existing
profiles. It does **not** write manual 0%, because that bypasses the driver's
advertised minimum and is clamped or unsupported on many boards. Instead it
uses the portable NVIDIA operation: restore automatic fan policy below the
user's threshold, allowing VBIOS/firmware to stop the fans when the board
supports native fan stop. Firmware can still keep them spinning for its own
thermal reasons; Green Curve never claims it can force a stop.

The user retains full temperature control:

- **Fan ON temperature:** the temperature of the first enabled curve point.
- **Fan OFF temperature:** ON minus `zeroRpmHysteresisC`. This independent
  anti-cycle gap is 2-30C (5C default); it does not affect ordinary fan-speed
  curve updates.
- **Speeds above ON:** the ordinary editable curve. Manual percentages are
  clamped to `nvmlDeviceGetMinMaxFanSpeed`, but temperatures are not tied to
  the firmware duty minimum.

Example: first point 45C/30%, zero-RPM fan-off gap 12C, and curve-downshift
hysteresis 1C. The driver owns the fan below 45C; at 45C Green Curve takes
manual ownership at the curve target; after starting, it does not hand back
until 33C. In the 33–45C Schmitt band, automatic stays
automatic and manual stays manual according to the previous state. This avoids
repeated bearing/motor starts when temperature hovers around the boundary.
The 1C value still controls ordinary target reductions above the stop band.

`fan_runtime_next_action()` owns this state machine for both platforms. Windows
implements the automatic side in `main_fan_zero_rpm.cpp`; Linux uses
`linux_backend_fans_are_auto()` / `linux_backend_set_fan_auto()` in its worker
and can also start the initial Apply transaction in automatic mode. Both paths
periodically verify/reassert ownership and retain the normal failure ladder.
Green Curve's active intent remains `FAN_MODE_CURVE` while the live driver
policy is automatic.

Readback comparison in `intent_readback_status.h` understands the Schmitt band:
automatic is required below OFF, manual is required at/above ON, and either is
valid inside the band. Current temperature is required to evaluate this dynamic
expectation; without it, fan readback is unavailable rather than falsely
matched. Windows GUI profiles and Linux profiles persist strict
`zero_rpm_enabled=0|1` plus `zero_rpm_hysteresis_c=2..30`. The Linux CLI
exposes `--fan-zero-rpm 0|1` and `--fan-zero-rpm-hysteresis C`; the TUI has
separate **Curve downshift** and **Off gap** controls and shows computed
OFF/ON temperatures.
Linux fan CLI edits are field-masked partial overrides: toggling zero-RPM keeps
the profile's existing points, ON temperature, both hysteresis values, and
polling interval. A gap-only override likewise leaves the ordinary downshift
value and points untouched.
The merged curve is normalized and validated transactionally; conflicting
point temperatures fail with an explicit error instead of silently replacing
the user's curve with defaults.

### Shared failure escalation ladder

`fan_runtime_observe_result()` in `fan_runtime_policy.h` is the single pure
reducer for *both* platforms. It takes the previous consecutive-failure count,
one `FanRuntimeOutcome`, and a limit; it returns the new count, whether to log,
and an escalation:

| Escalation | Meaning |
|---|---|
| `NONE` | keep re-asserting |
| `RESTORE_AUTO` | limit reached; hand the fan back to the driver and mark state uncertain |
| `EMERGENCY_MAX` | driver refused the handback; force `FAN_RUNTIME_EMERGENCY_PERCENT` (100%) |

Two invariants this encodes, both previously violated on Linux only:

- **Telemetry loss escalates exactly like a refused write.** The runtime holds
  the GPU at a manual duty, so a failed *temperature read* strands that duty
  just as surely as a failed *fan write*. The Linux worker used to skip its
  whole body when `nvmlDeviceGetTemperature` failed — no counter, no lockout,
  no journal line — leaving the fan pinned indefinitely and silently.
- **A failed auto-restore escalates to maximum cooling.**
  `fan_runtime_escalation_after_auto_restore()` makes this explicit; Windows
  already did it, Linux only logged `auto=0` and gave up.

The counter saturates at `UINT_MAX` rather than wrapping, so a long-lived
failure can never roll back into an apparently healthy state.

On Windows, GUI telemetry is intentionally deferred while that GUI owns an
active Apply/Reset. The service uses a serialized pipe listener, so a telemetry
timeout during the known mutation means busy rather than unavailable. Cached fan
state remains visible and the operation response re-proves service health.

## Apply safety

- Fan settings are pre-validated before GPU clock, memory, power, or VF writes mutate hardware.
- On a GPU without a controllable fan an Auto request is inert and Fixed/Curve is refused before any write (F-FANLESS, top of this page).
- Fan runtime transitions are staged: the previous runtime state is preserved until the requested driver/runtime state verifies. Auto mode applies the driver write before stopping the runtime. Fixed mode validates the percent before stopping the runtime. Curve mode validates the curve before mutating `g_app.activeFanCurve`.
- Multi-fan manual writes track which fans changed, require exact readback for success, and roll changed fans back to driver auto/default on partial failure. Rollback failures are tracked and logged individually (`rollbackFailures`). Pre-write fan policy is snapshotted for rollback.
- If fan settings are applied together with OC/UV/power, OC reset/apply happens first and fan changes use the transactional fan path afterward. If fan apply fails after earlier hardware writes succeeded, rollback to safe defaults is triggered.
- Fan-only GUI applies do not trigger OC/VF/memory/power reset or reapply.
- Fan runtime worker shutdown on timeout preserves the thread handle to prevent a new thread starting while the original may still reference shared events or runtime state.

## NVML fan API surface

Key functions used (see the NVML typedef table in `source/gpu_core.h`):

- `nvmlDeviceGetNumFans` / `nvmlDeviceGetMinMaxFanSpeed`
- `nvmlDeviceGetFanControlPolicy_v2` / `nvmlDeviceSetFanControlPolicy`
- `nvmlDeviceGetFanSpeed_v2` / `nvmlDeviceSetFanSpeed_v2`
- `nvmlDeviceGetTargetFanSpeed` (intended duty — the write readback)
- `nvmlDeviceSetDefaultFanSpeed_v2` (reset to auto)
- `nvmlDeviceGetFanSpeedRPM` (telemetry)
- `nvmlDeviceGetCoolerInfo` (fan target masks, control signals)

### Measured duty vs. intended duty (F-FAN-READBACK)

The two fan percentages are **not** interchangeable, and confusing them broke
manual fan control on Linux outright:

| Entry point | Meaning | Suitable as a write readback |
|---|---|---|
| `nvmlDeviceGetFanSpeed_v2` | measured/actual duty | **no** |
| `nvmlDeviceGetTargetFanSpeed` | duty the driver intends to hold | yes |

Measured on an RTX 5070 (driver 610.43.03), immediately after
`nvmlDeviceSetFanSpeed_v2(35)` returned `NVML_SUCCESS`:

```
readback getFanSpeed_v2    -> pct=0     (fan stopped; zero-RPM fan stop)
readback getTargetFanSpeed -> pct=35    (exactly what was written)
readback policy            -> 1         (MANUAL; the speed write flips it)
```

The measured value stays 0 while a zero-RPM fan stop is in effect and
overshoots during spin-up (a settled 55% duty measured 59%), so an equality
gate on it can never pass. `fan_manual_write_confirmed()` in
`fan_runtime_policy.h` is the one shared verifier: intent within ±2 confirms;
without an intent getter it falls back to a ±2 window on the measured value,
and a 0% request then requires an exact measured 0 (a stopped fan reads 0 under
driver auto too).

### The driver clamps a manual duty into its advertised range

`nvmlDeviceGetMinMaxFanSpeed` reports **30..100** on the RTX 5070. Writing 10%
returns `NVML_SUCCESS` and reports an intent of **30**. Green Curve therefore
clamps through `fan_manual_effective_percent()` before writing and verifies
against the clamped value — same "the driver snapped our request, that is not a
failure" contract as the memory-offset grid. The Linux daemon publishes the real
range in `ServiceSnapshot.fanMinPct/fanMaxPct` (it used to hardcode 0..100).

### Logging is transition-gated

Curve mode re-asserts the duty every poll interval (250 ms minimum), so
`nvml_set_fan()` logs `fan: set fixed N%% ...` only when the *effective* duty or
the ok/fail state changes (`LinuxGpuState::fanWriteLogged`), and
`nvml_query_ranges()` logs the duty range only on a transition. Gating on the
effective duty means a curve wandering across 27/28/29% while the driver floor
pins all three at 30% produces no lines at all. Verified: two fan lines in a
full minute of 500 ms-interval curve mode.

## Invariants

- Fan state is tracked in both GUI (`guiFanMode`, `guiFanCurve`, `guiFanFixedPercent`) and service (`activeFanMode`, `activeFanCurve`, `activeFanFixedPercent`).
- `activeFanMode` / `ServiceSnapshot.activeFanMode` represent **Green Curve-owned fan intent**, not arbitrary live driver fan policy. If an external fan controller makes NVML report manual fan policy while Green Curve intent is Default/Auto, Green Curve preserves Auto in the GUI/profile and logs the external policy instead of adopting Fixed Custom.
- The "external policy" log lines claim only what was observed (2026-10-17). A manual policy counts as observed only after a fan policy readback has answered for every fan (`live_fan_policy_readback_complete()`); `fanIsAuto` starts false, so before that readback (service boot) nothing is logged. A runtime stopped without its own auto restore logs the manual fan as Green Curve's own (`... still manual from Green Curve's own runtime`), because every caller follows with its own fan write (driver auto, a new runtime, or the failure fallback). The 0.28 log called both of these external policy.
- Live fan telemetry remains separate: current fan percent, RPM, target policy, and `fanIsAuto` still come from NVML snapshots/telemetry. Control-state fan mode is intent; do not derive `fanIsAuto` from it.
- Profile Save preserves the visible GUI fan mode on the no-user-edits path. This prevents an external manual fan policy from being saved as Fixed Custom when the GUI/profile intent is Auto.
- Fan modes are mutually exclusive; switching modes stops the previous runtime
- `fanSupported` / `fanRangeKnown` must be true before fan controls are enabled.
  `fanRangeKnown` gates on fan *presence*, not on `nvmlDeviceGetMinMaxFanSpeed`
  succeeding — a driver without the range getter can still be driven manually
  over the full 0..100 span, and tying the gate to the getter would disable the
  controls outright.
- **A known driver intent is authoritative for a manual fan write; measured
  speed is only a fallback when intent is unavailable.** See "Measured duty vs.
  intended duty" above. Both the forward
  write and the rollback snapshot/restore in `linux_backend_mutation.cpp` use
  `nvml_read_fan_intent()`; the snapshot records `fanTargetKnown[]` so a missing
  intent getter is distinguishable from an intent of 0. Guarded by
  `tools/fan_gates.py`, including `forbid_text` on the two exact-equality
  expressions that caused the bug.
- **Native zero-RPM never writes manual 0%.** It restores NVIDIA automatic
  policy with `nvmlDeviceSetDefaultFanSpeed_v2`; VBIOS/firmware owns the actual
  stop decision. `tools/fan_gates.py` pins both platform paths, UI/profile/CLI
  carriage, the shared 2C Schmitt policy, and forbids manual-zero shortcuts.
- **No exit path may strand a manual fan duty.** Nothing re-asserts the curve
  once the controlling process is gone, so the Linux daemon hands the fan back
  to the driver in `daemon_release_fan_to_driver()` after the worker is joined,
  escalating to 100% if the driver refuses. This is only reachable because the
  daemon now installs SIGTERM/SIGINT handlers; before that `systemctl stop`
  killed it at default disposition and the whole teardown path was dead code.
- **The fan poll deadline must not follow the wall clock.**
  `g_fanWakeCondition` is initialized with
  `pthread_condattr_setclock(CLOCK_MONOTONIC)` and the deadline is computed
  from `CLOCK_MONOTONIC`. With the default realtime clock, a backwards NTP
  step or manual date change stalled re-assertion for the size of the step
  while a manual duty stayed pinned. Guarded by a `forbid_text` on the
  realtime clock token in `linux_fan_runtime.h`.
- Up to `MAX_GPU_FANS` (8) fans tracked per GPU
- **Windows fan escalation runs outside `g_appLock`, and nothing that stops the
  fan worker releases the runtime mutex.** See "Windows service fan worker
  lifecycle" above; `fan_worker_lifecycle_policy.h` is the decision, the fan
  gates pin the call sites.
- **An update install never freezes a manual duty.** The install reservation
  blocks the fan pulse, so it hands a curve/fixed runtime to driver auto first
  and restores it if the reservation is released without setup stopping the
  service (`update_install_fan_policy.h`, [updates](updates.md)).
- **Reset ordering (build 351, `F-RESET-INTENT`):** `service_reset_all()` must clear the active-desired intent (`g_serviceHasActiveDesired`/`g_serviceActiveDesired`) **before** `refresh_global_state()` + `initialize_gui_fan_settings_from_live_state()` + `populate_control_state()`. Fan intent is derived by `current_green_curve_fan_intent_mode()`, which returns the active-desired `fanMode` (or `activeFanMode`) — so if the clear runs *after* those (as it used to), the RESET re-reads the stale profile's Curve mode into `g_app.activeFanMode` and reports it, and `detect_locked_tail_from_curve()` (via `should_auto_detect_locked_tail_from_live_curve()`) preserves the old lock. Symptom of the old ordering: after Reset the GUI still shows "Custom Curve" fan mode and re-adopts the lock instead of Auto/stock. Guarded by `require_order` in `build.py`. This was NOT caused by the build-350 drift-isolation work (that touched no fan/reset code); the reset ordering was latent since the fan-intent-ownership change (build 321).

## Source of truth

- `source/fan_curve.h` / `source/fan_curve.cpp`: curve math, validation, interpolation
- `source/fan_zero_rpm_policy.h`: first-point threshold discovery, minimum
  Schmitt gap, and wire-flag canonicalization
- `source/linux_cli_fan_override_policy.h`: transactional field-masked Linux
  CLI fan overrides that preserve the rest of a saved custom curve
- `source/fan_runtime_policy.h`: platform-neutral hysteresis/next-action reducer,
  the shared `fan_runtime_observe_result()` failure escalation ladder, and the
  shared manual-write verifier `fan_manual_write_confirmed()` /
  `fan_manual_effective_percent()`
- `source/linux_backend_nvml_write.cpp`: the Linux NVML write helpers (clock
  offsets, power limit, fan policy/duty) plus `nvml_query_ranges()`; `#include`d
  by `linux_backend.cpp`, not compiled separately
- `tools/fan_gates.py`: fan source guards (manual-write verification, runtime
  failsafe/lifecycle, native zero-RPM, power-limit range), invoked from
  `run_source_regression_checks()`
- `source/fan_curve_dialog.cpp`: curve editor dialog
- `source/main_fan_runtime.cpp` / `source/main_fan_zero_rpm.cpp`: fan runtime
  timer, fan apply helpers, fixed/curve orchestration, and the Windows automatic
  handoff
- `source/main_fan_telemetry.cpp`: GUI/service telemetry refresh, including
  mutation-aware Windows probe deferral
- `source/linux_fan_runtime.h`: Linux interruptible fan worker and failure lockout
- `source/fan_worker_lifecycle_policy.h`, `source/main_service_fan_worker.cpp`:
  Windows fan worker stop/ensure plans and the cancellable runtime-mutex wait
- `source/main_fan_runtime_failure.cpp`: Windows failure counting (under
  `g_appLock`) and escalation (outside it)
- `source/linux_daemon_lifecycle.h`: daemon run state, monotonic fan wake
  condition, and async-signal-safe stop handling
- `source/linux_daemon_serve.h`: listener construction, the shutdown-aware
  accept loop, and the shutdown fan handback
- `source/main_gpu_state.cpp`: `current_green_curve_fan_intent_mode()` / fixed-percent / curve helpers used by snapshots, profile save, and tray state
- `source/main_state_sync.cpp` and `source/main_data_paths.cpp`: service snapshot/control-state fan intent projection and runtime bootstrap; live telemetry stays separate
- `source/main_gpu_front.cpp`: rollback helper that returns fan state to driver auto during partial-apply recovery
- `source/gpu_backend.cpp` / `source/gpu_backend_apply.cpp`: NVML fan write operations and the service-side apply pipeline that invokes the fan helpers
- `source/gpu_core.h`: fan mode enums, fan structs, NVML fan function types

## The Linux daemon ran a diverged copy of the curve math (fixed 2026-07-28)

Until 2026-07-28 `linux_port.cpp` carried its own `fan_curve_set_default`,
`fan_curve_normalize`, `fan_curve_validate`, `fan_curve_interpolate_percent` and
`fan_curve_format_summary`. `fan_curve.cpp` was **not** in `LINUX_SOURCE_FILES`,
so every fan-curve assertion in the harness validated code the Linux binary did
not execute. The two copies had diverged in the degenerate branch
(`enabledCount < 2`), in two ways:

| | `fan_curve.cpp` (tested) | `linux_port.cpp` (shipped on Linux) |
|---|---|---|
| Degenerate reset | full 5-point default, then `return` | keeps `defaults.points[0..1]`, falls through |
| Active points | 5 | 2 |
| Fan at 85 °C | 90% | **35%** |
| Fan at 95 °C | 90% | **35%** |
| Array writes | in bounds | `points[8]`, `points[9]` — **out of bounds** |

The overflow: falling through with `enabledCount = 2` reaches the disabled-point
loop, which writes `config->points[enabledCount + i]` for `i < disabledCount`.
One enabled point (7 disabled) reaches `points[8]`; none (8 disabled) reaches
`points[9]`. `FAN_CURVE_MAX_POINTS` is 8. Reproduced under ASan as a 12-byte
stack-buffer-overflow. Every path that normalizes a user-supplied curve
reached it (daemon request handling, profile load in `linux_port_profiles.cpp`,
TUI apply); `validate_service_request_for_ipc()` canonicalizes the `enabled`
flags but never requires two of them, so the invariant has to hold in the
normalizer itself.

Why nothing caught it: the harness tested `fan_curve.cpp`, and the
`service_request` fuzz target stops at the IPC validator, which *accepts* this
input — the defect is one step downstream in the daemon's own normalize call.

Fix: `fan_curve.cpp` is in `LINUX_SOURCE_FILES` and the duplicates are deleted.
A source guard forbids `linux_port.cpp` from defining any of them again.
Assertions 1930-1946 cover the degenerate branch with canary bytes around the
config, the 5-point/90% expectations, and preservation of the user's poll
interval and hysteresis; they fail against the old implementation (UBSan traps
the overflow outright).

**Degree sign:** the shared text now uses `GC_DEGREE` from `platform.h`, because
Windows writes captions through the ANSI (CP-1252) entry points where U+00B0 is
one `0xB0` byte, while the Linux TUI writes UTF-8 where it is `0xC2 0xB0`. A
bare `0xB0` is an invalid continuation byte and renders as a replacement glyph.
A guard forbids the hardcoded form in `fan_curve.cpp`, and assertion 1946
validates every byte of the summary as UTF-8 on Linux.

## Open questions

- The fan pulse cannot run while an Apply holds the runtime mutex (up to the
  ~20 s handler budget); the fan keeps its last duty for that time.
- Stall detection needs sensor proof from this process: after a service or
  daemon restart, a fan that never turns again is never proven and never
  judged. Persisting proof per GPU would close that; not done.
- Stall detection is fixture-verified only. If a board's advertised minimum
  duty does not actually turn its fan while the tach reads 0, the check hands
  that fan to the driver after 20 s with a notice (safe, but the custom
  setting is lost); not observed on hardware.

## Last Verified

- 2026-12-29: Round 5 emergency fan hold, per-domain uncertainty, and handback
  setter-conflict/final-retry policy (PR #25):
  - `LinuxGpuController` separates `fanRecoveryHold` (emergency/unresolved fan
    hold) from `uncertainDomains` (`source/linux_gpu_controller.h`,
    `source/linux_daemon.cpp`, `source/linux_daemon_snapshot_runtime.cpp`,
    `source/linux_fan_runtime.h`, `source/linux_fan_ownership.h`,
    `source/linux_auto_restore_runtime.h`). Unrelated non-fan Applies strip
    dormant `hasFan` intent and keep `fanRecoveryHold = true` so emergency
    cooling never drops back to 35% or a custom curve (`21030-21034`, `M36`);
    fan-only Auto Applies clear only `SERVICE_MUTATION_DOMAIN_FAN` while
    leaving untouched uncertain domains uncertain (`21035-21039`, `M38`), and
    the daemon stores its record as `LINUX_DAEMON_RECORD_UNCERTAIN`
    when uncertainty remains so crash/restart preserves recovery gating.
    Partial manual-fan Applies while other domains remain uncertain refuse
    pre-write.
  - `fan_emergency_handback_execute_ex2()`
    (`source/fan_emergency_handback_policy.h`, wired in
    `source/main_runtime_nvml_fans.cpp` and `source/linux_backend_fan_control.h`)
    adds `FanHandbackAutoResult` and `assumedAutoCount`: when policy readback
    is unsupported and `setDefaultFanSpeed` succeeded silently while
    `setFanControlPolicy(AUTO)` explicitly failed, it tags
    `auto-setter-conflict` instead of assuming Auto (`20590`, `21045`, `21050`,
    `M41`). When initial Auto succeeded, emergency cooling failed/no-oped, and
    bounded Auto recovery failed or stayed unverified, it executes one bounded
    final emergency duty retry (`20591`, `21046`, `21051`, `M42`).
  - No live GPU hardware run.
- 2026-11-20: Fan stall detection and the v39 fan fault record (top of page).
  Native Windows `python build.py --test` and `--gates` passed after each
  commit; mutations of the policy's proof, driver-policy and gap rules, the
  Windows runtime-phase, driver-policy and read-reuse rules, the service
  publish call, and the Linux command key, zero-RPM phase and stall call each
  failed their case; plain `python build.py` rebuilt every package. No stalled
  fan on hardware.
- 2026-11-20: Profile-switch fan release fix (top of page). Native Windows
  `python build.py --test` and `--gates` passed; scratch-copy negative controls
  failed at 12741 (scope upgrade), 12760 (invariant repair) and 12736 (profile
  match) and passed once restored; the first commit's tree passed the pure
  suite on its own; plain `python build.py` rebuilt all twelve 0.31.0 packages
  with changed digests and the new diagnostics present in the service, GUI and
  Linux binaries. No hardware replay of the GUI sequence.
- 2026-11-18: Fanless-GPU fan requests (F-FANLESS, top of page). Windows fan
  step executed against a scripted driver (12120-12136, 12123 fails on the
  pre-fix predicate), Linux preflight cases 12140-12145, source gates and the
  full build. No notebook hardware run.
- 2026-10-27: State reads no longer perform deferred fan handback. Untargeted
  reads can rediscover a late backend, the worker runs pending recovery before
  maintenance, and automatic restore rechecks guard, uncertainty, ownership and
  selected-target authority after preparation. Cases 7630-7633; full native
  Windows regressions, source gates and the full build passed. Physical GPU
  handback remains unverified.
- 2026-09-24: Windows fan worker self-stop/deadlock and runtime-mutex release
  fixed; update-install fan handback added. `python build.py --test` (new tests
  6300-6332, mutation-checked: breaking the self-stop rule fails 6300) and the
  full `python build.py` matrix passed. No hardware run of either path.
- 2026-08-24 (build 118): Split ordinary curve-downshift hysteresis from the
  zero-RPM fan-off gap, added a 2-30C dedicated profile/wire/CLI/GUI/TUI field,
  migrated v23 profiles by inheriting their prior effective gap, and bumped the
  protocol to v24 without changing wire sizes. Dynamic two-line Windows ON/OFF
  text and expanded geometry replace the clipped three-line description; the
  main summary now explicitly says `zero-RPM enabled` and `fan stop/start`.
  Compiled regressions, clang-tidy, ASan, 20k `service_request` fuzz iterations,
  packaged Linux round-trip/migration/error cases, and the complete x64/ARM64
  Windows/Linux release build passed. No live zero-RPM hardware pass was
  available; firmware stop behavior remains board-dependent.
- 2026-07-28 (build 26): Deduplicated the fan-curve math (above). Not yet
  re-verified against hardware — the fix changes what the daemon runs in the
  degenerate-config path, so a fan-curve hardware pass is worth repeating.
- 2026-07-27: Manual fan control verified working on RTX 5070 / Arch / driver
  610.43.03 after fixing the measured-vs-intended readback confusion. Hardware
  acceptance: fixed 35% (`nvidia-smi` reports 35%), fixed 55%, curve mode
  tracking temperature at a 500 ms interval, driver-range clamp (27% -> 30%),
  reset handing the fan back to driver auto (`policy=0`, 0%), and
  `systemctl stop` handback. `python build.py --test` passes; Linux x64/arm64
  build; all Windows TUs cross-compile clean (a full Windows link cannot run on
  this Linux host — llvm-mingw ships PE tools).
- 2026-07-13: Added the shared deterministic runtime reducer and Linux
  temperature-derived initial write, configured interruptible interval,
  immediate wake events, downward hysteresis, and repeated-failure transition
  back to driver automatic control. Covered by compiled pure tests and Linux
  x64/ARM64 checks.
- 2026-07-13: Fixed a runtime-log-confirmed false "service not responding"
  transition by deferring Windows fan telemetry and health pings while the GUI's
  own serialized mutation occupies the pipe. Added pure policy/source guards.
- 2026-06-28: Fan intent ownership documented after fixing a Save bug where an external controller's manual NVML policy could be adopted as Fixed Custom. Verified `python build.py --test` and full `python build.py` (build 321).
- 2026-05-20: Cross-checked degenerate fan-curve normalization fix and regression tests. Broader staged fan runtime and multi-fan rollback behavior last cross-checked 2026-04-29.
