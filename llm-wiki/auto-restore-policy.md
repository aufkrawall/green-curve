# Automatic settings apply and restore policy

> **Scope.** The decision table below is the *Windows* service. Linux reaches
> the same place by a different route and is documented in
> [linux-scaffold.md](linux-scaffold.md) — it keeps a mutating daemon start
> (`restore-last`) because it has no logon coordinator, and pays for that with
> a persisted per-boot crash-loop guard and, since 2026-12-24, a cross-boot
> pause after a boot that ended with settings applied. The reset-to-stock rule
> below is genuinely shared code.

Last verified: 2026-12-24 (per-kernel-session boot token, pause after a boot
that ended with settings applied, poisoned-exit log drain; software fixtures and
a native volatile-key fixture, not run on hardware);
2026-11-28 (fan handback inside the standby window, software fixtures);
2026-11-13 (named graphics-control recovery, software fixtures);
2026-10-22 (driver-recovery flow extracted and sequence-tested,
wiring gates mutation-checked); 2026-10-22 (live: two NVIDIA installer runs with a mature proof
restored the profile through the VEH/controlled-restart path, see invariant 9);
2026-10-22 (snapshot retirement identity, native file fixtures);
2026-10-21 (invariant 9: a driver fault must not kill the
service; field crash root-caused, fix software-verified only); 2026-10-17
(failed automatic apply announced, protocol v29, software only); 2026-09-23 (once-per-crash ownership handback, software only);
2026-07-31 (the shared restore-request builder; the rest 2026-07-12). Source anchors: `source/service_protocol.h`,
`source/service_lifecycle_policy.h`, `source/main_service_sessions.cpp`,
`source/main_service_lifecycle_events.cpp`,
`source/main_service_dxgi_readiness.cpp`,
`source/main_service_lifecycle_apply.cpp`,
`source/driver_recovery_flow.h`, `source/main_service_driver_recovery.cpp`,
`source/main_service_logon_coordinator.cpp`,
`source/main_service_apply_runtime.cpp`, `source/gpu_backend_apply.cpp`,
`source/main_service_persist.cpp`, `source/main_service_recovery.cpp`,
`source/main_service_controlled_restart.cpp`,
`source/main_service_recovery_clock.cpp`,
`source/main_service_recovery_ledger.cpp`,
`source/main_service_selected_gpu_pnp.cpp`,
`source/main_startup_task_runtime.cpp`,
`source/main_startup_task_definition.cpp`,
`source/main_tray_autostart.cpp`, `source/service_boot_session_policy.h` and
`source/service_boot_session_win32.h`.

## Summary

Green Curve writes settings automatically only in response to an authenticated,
coalesced lifecycle event. Starting, installing, repairing, or unexpectedly
restarting the service is never an automatic-apply event. A persisted settings
snapshot is intent, not permission to write.

The service is the only automatic hardware writer. The per-user Task Scheduler
job sends a settings-free logon handoff; it never supplies a profile or GPU
settings. The service derives the caller's Windows login identity and resolves
an immutable profile context itself.

## Decision table

| Trigger | Automatic behavior |
|---|---|
| Explicit GUI/CLI/hotkey/tray Apply | Apply. On success, clear sticky automatic-restore lockout and recovery history, record the active profile source/slot when known, and start a new 10-minute proof period. |
| WTS logon or authenticated scheduled-task handoff | Apply the configured account/shared profile once unless locked out. WTS and task events for the same Windows login are coalesced. |
| Standby resume | Reapply the complete current in-memory intent once without the proof-period gate. A successful restore preserves an already mature same-boot proof; an immature or unavailable proof starts fresh. A fan handback between suspend and the restore does not drop the fan from it (see "A fan handback inside the standby window"). |
| Confirmed selected-GPU driver recovery | Reapply once only after 10 minutes of awake stability, in the same boot, and below the recovery-spam threshold. A verified driver update since the apply (stamped NvAPI image version differs from the one on disk) waives the 10 minutes; the spam threshold still applies (2026-10-21). |
| Service install/start/repair or ordinary SCM restart | Never apply or reset merely because the process started, **except** the once-per-crash ownership handback below. |
| Windows ended (bugcheck, power loss, forced reset) while settings were applied | At the next boot, discard the ownership marker without a write and latch the sticky lockout, so the next logon does not apply the settings again until an explicit Apply (2026-12-24; see "A boot that ended with settings applied"). |
| Windows ended in order but the marker stayed (shutdown with a pending handback or cut short, suspended or Fast Startup session never resumed) | The service noted that end beforehand: discard the marker without a write and without a pause (2026-12-24; see "Session note"). |
| Task Manager kill, crash, or failure-action restart | Never replay persisted settings. Hand back, once, what the dead instance still owned in this boot: fan to driver auto first, then the whole GPU to stock (the graceful-stop reset). |
| Expected VF/temperature/boost drift | Log diagnostically only. Never apply, clear ownership, or invalidate the applied-profile indicator. |

## Once-per-crash ownership handback (2026-09-23)

The old rule "startup never writes" was written against REPLAY (the settings
may have caused the crash; Task Manager must stop Green Curve; another tool may
own the GPU) and applied to every write. It therefore also forbade handing
state BACK, so a crash left a custom fan curve frozen at its last duty with
nothing tracking temperature, and left overclock settings nobody owned. A
graceful stop already reset to stock; a crash was the only exit that did not.

Current rule: **startup never replays; it hands back, once, what a previous
instance in the same boot provably owned.** Pure decision in
`source/ownership_handback_policy.h`; Windows runtime in
`source/main_service_ownership_handback.cpp`; Linux in
`source/linux_fan_ownership.h`.

- **Proof of ownership:** `service_ownership_marker.bin` (machine data dir),
  written durably at the pre-write boundary beside the proof invalidation
  (apply both paths, Reset) and removed only by a successful reset to stock.
  Fail closed: a write whose ownership cannot be recorded is refused.
- **Named graphics controls (2026-11-13):** version 2 also records control-surface
  coverage before a precise named write or owned no-op. Failed preparation
  refuses the setter. Same-boot handback restores this coverage only after GPU
  selection and epoch validation, then resets those exact controls. The union
  is conservative recovery evidence, not permission to replay settings. See
  [persistence-schema.md](persistence-schema.md#windows-graphics-control-recovery-marker-2026-11-13).
- **Graceful stop returns unreturned writes (2026-09-23 release review):** the
  stop used to reset only when intent was active, so a process whose failed
  Apply disabled the intent (`service_disable_automatic_restore`) or whose
  Reset did not complete stopped cleanly with its marker still committed. The
  next same-boot start then ran a FULL crash handback for a stop that was not a
  crash, logged "previous instance left GPU state it owned", and could
  overwrite a tool that took the GPU in between. `ownership_graceful_stop_reset()`
  now resets on owned intent OR a marker this process committed; a merely
  started instance never commits one and stays non-mutating, and an inherited
  pending handback stays on disk for the next start. Log line:
  `graceful shutdown reset decision=`. Tests 5887-5889/5995 (mutation-verified:
  dropping the marker clause fails 5889); gate at the end of
  `tools/apply_ceiling_gates.py`. Not exercised on hardware.
- **Same boot only:** the marker carries the boot token (see "The boot
  identity" below). Another boot, a corrupt marker or an unknown current boot:
  discard, no write. Another boot also pauses automatic restore (next section).
- **Bounded:** the marker counts attempts (`handbackAttempts`), stored +1
  before each attempt writes and reset to 0 when an attempt returns. A nonzero
  count at start means an attempt died (crash, or a hang the wedge watchdog
  restarted); it is retried once in the fresh process (fresh driver DLLs cure a
  stale-image wedge). At `OWNERSHIP_HANDBACK_MAX_ATTEMPTS` (2) the start gives
  up, latches lockout reason `HANDBACK_INCOMPLETE` and writes the error log
  instead of looping (SCM restarts us indefinitely: its last failure action
  repeats).
- **Hangs are detected (2026-09-23 follow-up):** Windows cannot see a thread
  hung inside `nvml.dll` in a running service (the SCM only reacts to exit or
  start/stop deadlines; kernel TDR only resets a hung GPU). The service's own
  wedge watchdog used to fire only for a queued fan pulse, so a hung handback,
  Apply or Reset with no fan curve running hung forever. Those now run inside
  `ServiceHardwareWorkScope` (`service_gate_progress.h`) and stamp progress;
  30 s without progress (`service_wedge_watchdog_policy.h`) takes the existing
  `service_emergency_restart_from_poisoned_runtime()` path. A wedged Apply
  therefore now ends, after the restart, in the crash handback to stock.
- **User-visible:** `SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE` (protocol
  v28) is announced by the Windows GUI ("Service stopped unexpectedly; GPU
  may not be at stock. Press Reset."); since v29 a failed automatic apply is
  announced too (section below). A successful Reset
  downgrades it to `AUTOMATIC_APPLY_FAILED` (automation still needs an explicit
  Apply, but the hardware is no longer unknown). Linux publishes it through the
  guard; its explicit Reset clears the guard as before.
- **Scope:** ordinary start = FULL (fan to auto, 100% if refused, then
  `service_reset_all`). Validated controlled driver recovery = FAN_ONLY; its
  own recovery write replays the full intent after the proof.
- **When:** decided synchronously before RUNNING (file I/O only); performed by
  the lifecycle worker after RUNNING, first in its loop, when the GPU is ready.
  Any other write that arrives first (explicit/logon/standby/recovery apply)
  runs it before itself; an explicit Reset takes it over.
- **Emergency stop still works:** a Task Manager kill now ends at stock after
  the SCM restart, which is what "stop" should mean.
- **Hardware-confirmed 2026-09-24 (Windows, RTX 5070):** the maintainer killed
  the service twice, once with a custom fan curve and once with a fixed fan
  duty, each over an OC profile. Both restarts logged `verdict=run scope=full
  ... previousAttempts=0/2`, `fan -> driver auto ok=1` about 3 ms into the
  handback, `reset to stock ok=1` about 1.1 s later, then `ownership marker:
  retired` and `complete scope=full`; fan and OC observed at driver defaults.
  Still unexercised on hardware: the retry/give-up branch (an attempt that
  itself dies), the controlled-recovery FAN_ONLY scope, and the Linux daemon
  handback.
- Diagnostics: `ownership handback:` and `ownership marker:` lines;
  failures also go to the Green Curve error log.
- Linux: the handback runs before `READY=1`, so systemd's start timeout kills a
  hung one; the same attempt budget applies.
- Open: never observed on hardware. A thread stuck in an uninterruptible kernel
  wait can delay process exit even after the watchdog's `ExitProcess`.

## A failed automatic apply is announced (protocol v29, 2026-10-17)

Source anchors: `source/service_auto_apply_failure.h`,
`source/main_service_auto_apply_failure.cpp`,
`source/main_service_lifecycle_apply.cpp`
(`service_lifecycle_latch_write_failure`),
`source/auto_apply_failure_notice_policy.h`, `source/apply_recovery_text.h`,
`source/gui_auto_restore_notice.h`, `tools/log_gates.py`
(`check_auto_apply_failure_notice`), tests 6750-6781.

Before this, `HANDBACK_INCOMPLETE` was the only lockout reason the GUI
announced. A logon, standby or driver-recovery write that failed latched
`AUTOMATIC_APPLY_FAILED`, the apply's recovery returned the clocks to stock,
and the user saw nothing: the GPU just ran at stock with automation off.

- **Service:** the three failed-write sites go through
  `service_lifecycle_latch_write_failure(trigger, detail, context)`: reducer
  lockout, then the cause record, then the existing disable. The record is
  written BEFORE the lockout latches, so no snapshot shows the lockout without
  its cause. `coreRecovered` is decided on the full apply result (before the
  184-char wire truncation) by matching `GC_APPLY_RECOVERY_VERIFIED_TEXT`, the
  one sentence the apply's recovery emits when the core reset verified.
- **Wire:** `ServiceSnapshot.autoApplyFailure` (192 bytes, appended last;
  snapshot 4248 -> 4440, response 7368 -> 7560). Published only while the
  lockout reason is `AUTOMATIC_APPLY_FAILED`, so a later lockout with another
  cause never inherits it. Validation rejects an out-of-range trigger, a
  non-canonical bool, nonzero reserved bytes or an unterminated detail; the
  canonicalizer voids a record with a bad trigger. Mixed v28/v29 peers refuse
  each other at the header, as for every size change.
- **Lifetime:** in memory only. An explicit successful Apply clears it BEFORE
  clearing the lockout (`main_service_pipe_switch.cpp`, gate in
  `tools/log_gates.py`): if re-arming then fails and re-latches
  `AUTOMATIC_APPLY_FAILED`, that lockout is the Apply's own and carries no
  automatic cause, and no snapshot taken while the lockout briefly read NONE
  can re-announce the old failure. After a service restart the persisted lockout has no record, and the
  GUI says only that automation is paused until Apply; it never invents a cause.
- **GUI:** on the notice-observed edge NONE -> `AUTOMATIC_APPLY_FAILED` the status line and a
  silent warning balloon say what failed and when ("at logon", "after
  standby", "after a driver restart"), whether the clocks were returned to
  stock, the action (Apply to retry; Reset as well when recovery did not
  verify), and the recorded cause, cut with "..." when it does not fit. A
  balloon composed before the tray icon exists waits for it. When no cause was
  recorded, the text says only that automatic restore is paused for safety; the
  same lockout reason is also used by explicit-write and non-apply safety
  failures, so the fallback never claims an automatic profile apply failed. The
  causeless form gets at most one balloon per GUI process. Notice observation
  has its own reason history in `gui_auto_restore_notice.h`: a synchronous
  snapshot adopted before window creation does not consume the first notice,
  and repeated READY snapshots do not repeat it. The edge rule itself is
  `gc_auto_restore_notice_observe()` (`auto_apply_failure_notice_policy.h`),
  shared with the Linux TUI: only answered snapshots move the observed reason,
  so a disconnect/reconnect under the same lockout is not news (the TUI used to
  treat every reconnect as a transition from NONE; tests 6877-6878). The call is the final step
  of `gui_service_accept_response_on_main_thread`, after generic refresh/state
  messages and both logon/app-start handlers, so those cannot replace a newly
  announced failure. `HANDBACK_INCOMPLETE` -> `AUTOMATIC_APPLY_FAILED`
  is the user's own Reset answering the handback notice and stays silent.
- **Driver-restart lockouts are announced too (2026-10-21).** Any edge into
  `UNSTABLE_APPLY` (a driver restart inside the 10-minute proof window) or
  `TDR_SPAM` (the recovery ledger threshold) now yields
  `GC_AUTO_RESTORE_NOTICE_UNSTABLE_APPLY` / `_RECOVERY_SPAM`, composed by
  `gc_auto_restore_lockout_compose()`: status line and balloon in the GUI, the
  status line in the TUI, and an `Automatic restore notice:` line in the Linux
  CLI status. Before, both were silent: the GPU ran stock with automation off
  and nothing said why. Tests 7160-7162 (`tests/diagnostics_followup_tests.cpp`;
  the old 6752 leg asserting NONE -> TDR_SPAM is silent was the gap and is
  gone). Log line: `GUI: automatic restore lockout notice (previous= reason= tray=)`.
- **A refused controlled recovery drops its provisional intent (2026-10-21).**
  Arming (`service_driver_recovery_arm()` in `driver_recovery_flow.h` since
  2026-10-22) sets REAPPLYING before queuing; when queuing failed under an
  EXISTING lockout it skipped the disable (which is what clears that state), so
  the GUI could show "GPU reconnecting" until an explicit Apply.
  `service_drop_provisional_recovery_intent()` now clears it without touching
  the lockout. Gate in `tools/log_gates.py`; sequence test 7220.
- Diagnostics: `automatic apply failure: recorded for the GUI trigger=...`
  (service), `GUI: automatic apply failure notice (previous=... trigger=... tray=...)` and
  `GUI: automatic apply failure tray notice shown` (GUI).
- Tests 6840-6851 in `tests/gui_auto_restore_notice_tests.cpp` execute the actual
  notice header with status/tray sinks: failure adopted before a window,
  repeated snapshots, delayed/refused balloon delivery, clearing a queued
  balloon, and Reset/causeless notice rules. Source gates pin the final call
  after generic adoption and both startup handlers. Last verified: 2026-10-17.
- Open: the full window/adoption and live logon failure have not been replayed;
  the original failure was reproduced only from the field log.
- **Linux (same record, 2026-10-17):** before this the TUI showed no lockout at
  all and `status` printed only the reason name. Now
  `auto_restore_note_automatic_failure(trigger, detail, rollbackOk)`
  (`linux_auto_restore_runtime.h`) records the cause before latching, with
  trigger `DAEMON_START` (v29, valid only in this record; `lastLifecycleTrigger`
  still ends at `DRIVER_RECOVERY`) for the boot replays and `STANDBY_RESUME` for
  resume. `coreRecovered` is never set on Linux: its rollback restores the
  pre-write state, not defaults, so the detail carries "rollback to the
  previous state verified / is uncertain" instead and the text asks for Reset
  as well. An explicit Apply/Reset that re-arms the guard clears it.
  `status` prints `Automatic restore notice:` plus the CLI verbs, JSON adds
  `failure_trigger(_code)`, `failure_detail`, `clocks_returned_to_stock`, and
  the TUI puts the notice on its status line on the lockout edge
  (`linux_tui_refresh.cpp`, same transition rule as the GUI). Not run on a
  Linux machine; covered by the shared policy tests and `tools/log_gates.py`.

## Reset-to-stock is part of a restore

`service_build_full_restore_request()` (`service_lifecycle_policy.h`) is the one
place that decides whether an automatic replay resets the OC baseline before
writing. Standby restore and driver recovery both build their request through
it, and as of 2026-07-31 so does every unattended Linux write — the Linux boot
replay used to apply its persisted `DesiredSettings` directly, which meant no
reset at all, because `service_merge_desired_after_mutation()` strips
`resetOcBeforeApply` before the intent is persisted.

The predicate is `service_intent_owns_vf_cleanup()`: GPU offset, any curve
point, **or a lock**. A lock was missing from this function until 2026-07-31
even though its sibling in the same header had always counted it, so a lock-only
profile reset its baseline when it *replaced* another profile but not when
standby restored it — a pin laid onto whatever curve the driver already held.
A memory-, power- or fan-only intent still does not reset: those fields may
belong to another tool.

Automatic app-launch and foreground-profile actions use the normal apply IPC,
but are typed as automatic origins: they honor sticky lockout and cannot clear
it. GUI Apply, explicit CLI Apply, a profile hotkey, and a tray profile choice
are typed explicit origins and may re-arm restoration only after a successful
write.

Once a real hardware write begins, failure is terminal for that event and
latches automatic restoration off regardless of origin. A pre-write rejection
or missing prerequisite is not a failed hardware write: it is either rejected
without mutation or remains pending on a real readiness signal.

The service invalidates the previous proof immediately before the first real
hardware write, after all zero-write validation. If that protected invalidation
cannot be committed, the operation aborts before touching the GPU. This prevents
an interrupted or failed mutation from leaving an older stability proof usable.

## Logon authorization and coalescing

Every `greencurve.exe --logon-start` invocation sends
`SERVICE_CMD_LOGON_HANDOFF` and then exits. The request contains no profile or
GPU settings. Resident tray startup is a separate per-user `HKCU` Run entry
using `--tray-start`; separating the processes prevents the task's three-minute
execution limit from terminating the tray GUI. The
pipe server uses the authenticated client process/token and queues the active
session identity.

A Windows login identity is the tuple:

- WTS session ID;
- user SID;
- `TokenStatistics.AuthenticationId` (the login authentication LUID).

The authentication LUID matters because Windows may reuse a session number for
the same account after logout/login. Logoff cancels matching pending work and
clears its debounce state. A later login with a new LUID is therefore a new
event.

The long-lived lifecycle worker owns prerequisite handling. It coalesces WTS
and task events for one identity, waits for real identity/config/PnP/DXGI readiness
signals, and keeps the intent pending until success, logoff/identity
supersession, explicit Apply/Reset, lockout, service stop, or a terminal write
failure. There is no arbitrary 30-second apply deadline and no Task Scheduler
repeat-on-failure loop. Missing prerequisites may be retried; an actual hardware
write never is.

Configuration Manager can report the selected device `STARTED` before NVIDIA's
user-mode API is usable. The service therefore also registers DXGI's adapter-set
change event before the worker reports ready and waits on it for the service's
entire lifetime. A recovery that is still not ready after PnP arrival remains
pending without a deadline; re-enabling the GPU minutes or hours later can wake
the same intent when the adapter reaches the user-mode display layer. The DXGI
registration itself performs no GPU access and uses no polling, sleep, timer,
or additional worker thread.

The service does not report `RUNNING` until the lifecycle worker and pipe
listener are ready. Worker creation failure stops startup. If the worker later
dies unexpectedly, the service latches automatic restoration off and exits;
the resulting ordinary SCM availability restart has no controlled-recovery
nonce and cannot replay settings.

The worker resolves config/profile data locally rather than using mutable global
config-path state. It arms directory watches before reading, waits
interruptibly for the cross-process config transaction, and reads the GPU
selector, profile selector, protected policy, and profile contents coherently.
An explicit eligible personal/shared selection that is unavailable remains
pending and never degrades to a machine default. The selected GPU is resolved
from its stable PCI identity; missing/ambiguous matches, and legacy ordinals on
multi-GPU systems, block all automatic writes until explicit reselection.
Temporary profile mounts/atomic replacements remain pending and background UI
repair never erases a saved selector or disables a task/Run entry from an
indeterminate read. Immediately before the sole write, while serialized by the
runtime lock, it revalidates the session identity, logoff epoch, exact selected
GPU event generation, and removal/recovery inbox. Explicit Apply or Reset
supersedes older lifecycle intent only when the selected device is not already
in a confirmed recovery transition.

The exact selected-device CM callback is allocation/file/hardware-free, but it
publishes a monotonic generation and removed flag immediately. Logon, standby,
explicit Apply, Reset, and controlled recovery all sample/recheck that state at
their final write boundary. A coincident removal therefore gives driver
recovery precedence even before the lifecycle worker drains its inbox.

Fast Startup and autologon are not inferred from service startup. They are
handled by the real scheduled-task handoff, with WTS notification retained as a
coalesced fast path. Old boot-reconcile markers are obsolete.

## Standby and driver recovery are different events

`PBT_APMSUSPEND` arms a suspend generation. Automatic, interactive, and legacy
critical resume notifications are accepted; their exact power-event value is
logged by the lifecycle worker. Duplicate resume notifications are coalesced,
and the first matching resume restores the complete in-memory
desired state exactly once: curve, GPU/memory offsets, power limit, clock lock,
and fan mode/curve. Standby does not require the 10-minute proof because it is
not evidence that the active settings caused a driver failure. Immediately
before the write, the worker snapshots a valid proof only if it is already at
least 10 awake minutes old. The normal pre-write boundary still durably deletes
the proof. Complete restore success republishes the exact mature stamp; failure
cannot resurrect it. An immature, missing, corrupt, or cross-boot proof receives
a fresh stamp only after successful standby restore.

### A fan handback inside the standby window (2026-11-28)

Source anchors: `source/service_standby_fan_stash_policy.h`,
`source/main_service_fan_fault.cpp`, `source/main_service_lifecycle_apply.cpp`
(`service_lifecycle_attempt_standby_restore`),
`source/main_service_lifecycle_events.cpp`
(`service_lifecycle_standby_fan_handback_window`), `source/service_lifecycle_policy.h`
(`standbyStashEpoch`), tests 14340-14366, 14416-14423
(`tests/standby_fan_stash_tests.cpp`, `tests/fan_handback_runtime_tests.cpp`),
gate `check_standby_fan_stash` in `tools/fan_gates.py`.

The service fan worker is not paused across suspend. A fan runtime that gives
up (repeated failures or a stall, see [fan-control](fan-control.md)) hands the
fan to the driver and rewrites the owned intent to what Green Curve still holds.
Between suspend and the standby restore's write that rewrite used to make the
restore skip the fan, so a driver still waking up could leave the custom curve
off after the wake.

- **Window:** suspended (`suspendArmed`) or resumed with the restore pending
  and not yet issued, and no lockout, driver recovery or stop. The restore's
  own write is outside it: a fan that fails while the restore starts it is a
  real failure and stays handed back.
- **Stash:** a repeated-failure handback (`SERVICE_FAN_FAULT_REPEATED_FAILURES`)
  inside the window that took a manual fan (curve or fixed) from an owned intent
  keeps the replaced intent, its GPU and profile attribution plus the intent it
  left, tagged with the reducer's `standbyStashEpoch`. Confirmed fan stalls
  (`SERVICE_FAN_FAULT_STALL`) are never captured and explicitly drop any prior
  stash (bypassing `keptForEpoch`). A later repeated-failure handback under the
  same epoch keeps the first copy only while the pre-handback intent still
  matches what that stash left (`service_standby_fan_stash_use()` ==
  `REPLAY`), so an automatic non-fan pipe Apply in the same epoch cannot leave
  stale OC/power in the stash. The handback itself is unchanged: driver auto
  (else 100%), fault record, owned intent rewritten, marker and restart snapshot
  as before.
- **Epoch:** bumped by an explicit supersede (every explicit Apply or Reset,
  successful or not), a lockout, and every attempted logon, standby or driver
  write. A further suspend before the restore writes does not bump it, so a
  copy kept on one wake survives a re-sleep while the GPU was not ready.
- **Replay:** the next standby restore builds its request from the replaced
  intent (`service_standby_restore_select`) only while the epoch is unchanged
  and the owned intent still equals what the handback left. A refusal before
  any hardware write keeps the stash for the next readiness cue; a restore that
  reached the hardware uses it up either way (`service_standby_fan_stash_used_up`,
  with `service_fan_fault_clear(..., false)` preserving the stash until
  `service_standby_fan_stash_consume()` logs and clears it). Success restores
  the profile attribution only when post-apply outcome severity is not
  `SERVICE_OUTCOME_SEVERITY_ERROR`
  (`service_standby_fan_stash_should_restore_profile()`, keeping attribution
  demoted if post-apply fan invariant repair failed) and clears the fault
  record. A curve that fails again is handed back again, now outside the
  window.
- **Dropped by:** a moved epoch, a changed intent, a confirmed fan stall, a
  successful Reset or fan Apply (`service_fan_fault_clear`), or a handback
  outside a window.
- **Resume under lockout (2026-11-28):** the reducer now disarms the suspend
  (`suspendArmed` off, resumed generation recorded) without arming a restore.
  Before, the armed suspend survived the lockout, so after an explicit Apply
  cleared it a late duplicate resume ran a standby restore for a long-past wake
  and the standby window stayed open while awake.
- Diagnostics: `standby fan stash:` (window, epoch, capture, drop reason,
  used up), `lifecycle standby: replaying the intent a fan handback replaced`
  and `fanStashReplay=` on the restore's result line.
- Open: not observed on hardware; whether NVML fan calls actually fail after a
  real wake is unverified. The Linux daemon has no suspend edge; its
  counterpart derives the window from the kernel's suspended-time offset and
  waives only that lockout's uncertainty for the resume restore (see
  [linux-scaffold](linux-scaffold.md), "A fan lockout between suspend and the
  resume restore").

A confirmed driver recovery is stricter. Its proof age is measured with
`QueryUnbiasedInterruptTime`, so suspend/hibernate time does not advance the
clock. The proof stamp, controlled-restart authorization, and recovery ledger
are bound to the boot token (see "The boot identity" below), which stays put
across wall-clock correction and a fresh service process and changes with every
restart. The former `SystemTimeOfDayInformation.BootTime` value was
wall-clock-derived and could move within one real boot, so it is forbidden as
restore authority.
Old, cross-boot, corrupt, or ambiguous formats fail closed. Explicit/client,
logon, and driver-recovery applies start a fresh 10-minute period. Standby is
the sole exception and preserves only a proof that was mature before its write.
Empty obsolete restart history is removable; non-empty legacy tick history
cannot be bound to a stable boot identity and requires explicit Apply
acknowledgement.

`DBT_DEVNODES_CHANGED` commonly arrives with null event data. It is only a
read-only re-enumeration cue and never authorizes a write by itself. A driver
recovery needs independently corroborated evidence for the selected GPU, such
as disappearance/rearrival, a validated device-generation change, the VEH
driver-crash path, or (2026-10-21) the exact selected device's CM STARTED
notification without a removal while this process holds applied intent. A
driver update stops and starts the device without removing it (one STARTED,
no REMOVED, observed on hardware); that arrival used to be "diagnostic only",
so with no fan curve running and the GUI closed nothing touched NVML, nothing
faulted, and the wiped OC stayed wiped until the next logon. The rule is
`service_selected_gpu_arrival_action()` (`service_recovery_policy.h`, tests
7135-7137): not while a validated recovery write is still pending in a fresh
process (the arrival is its readiness cue; the write re-checks the device
generation). Log line: `lifecycle PnP: selected GPU restarted without a removal
(activeIntent= recoveryPending= driverChanged=) -> ...`. A coincident confirmed
driver recovery dominates standby.

Recovery evidence is deduplicated in one protected persisted ledger. Automatic
success does not erase its history. Only a successful explicit Apply clears the
ledger and sticky lockout.

## Controlled process restart

Green Curve may need a fresh service process after a confirmed driver fault.
This uses a nonce-bound controlled-restart protocol, not a reusable marker:

1. Before committing to exit, the service launches the minimal
   `--recovery-restart-helper` with a protected snapshot, random nonce, and the
   previous process identity.
2. The old service reports `SERVICE_STOP_PENDING` and exits with the dedicated
   controlled-recovery exit code. Since 2026-12-24 it first drains queued log
   lines (its own `poisoned runtime committed` line included) to the
   write-through crash breadcrumb `greencurve_crash.txt` in the service data
   folder, as the no-replay stop now does too: `ExitProcess` ends the log
   writer wherever it is, and the field log that prompted this ended just
   before the commit line, so it could not show whether the commit happened.
   It never self-publishes `SERVICE_STOPPED`:
   SCM owns that final transition after the old dispatcher is fully detached.
3. Only that exact exit lets the helper subscribe to SCM status changes. It
   keeps the old process object pinned against PID reuse and waits for SCM's
   authoritative `SERVICE_STOPPED` within the nonce's remaining freshness
   window. The wait is
   alertable synchronization driven by `NotifyServiceStatusChangeW`, with no
   polling or timing sleep. Because `QueryServiceStatusEx` does not guarantee a
   valid process ID in `SERVICE_STOP_PENDING`, that one transitional state is
   waitable after the pinned parent's dedicated exit even with a zero/stale
   reported PID. Since 2026-10-21 an intervening generation with a real PID
   is waited through as well (a running state with pid 0 is still rejected):
   the STOP_PENDING exit counts as a failure for the SCM, whose failure action
   starts an ordinary instance 2 s later, and when that won the race the
   helper used to give up, so the ordinary start handed the GPU back to stock
   and the profile was lost. That failure-action instance now yields before
   the startup gate (`service_yield_to_controlled_recovery_helper_if_pending`,
   policy `service_ordinary_start_yields_to_recovery_helper`, tests 7170-7171,
   654/763 updated): only for start reason RESTART_ON_FAILURE, a fresh
   same-boot helper-validated authorization, the old process gone and the
   helper alive; it touches no hardware, leaves the authorization alone and
   stops with ERROR_RETRY so the next failure action stays the fallback if the
   helper dies. A start that does not yield attempts to clear the authorization;
   it may continue if another handle prevents that deletion. The helper therefore
   proves ownership of each continuation file separately
   (`service_clear_controlled_recovery_files_if_owned`, 2026-10-22): its nonce
   authorizes deleting only its pinned authorization. Snapshot retirement also
   requires the recorded volume/file identity, content fingerprint, length and
   last-write time, all read and deleted through the same snapshot handle
   (`restart_snapshot_file_win32.h`). Delete sharing permits a newer generation
   to replace the pathname while the helper holds the old object. Even identical
   bytes and timestamps do not transfer retirement authority to a replacement.
   Authorization format v4 carries this file identity; older transient
   authorizations are rejected, without changing saved profile formats.
   Native fixtures 7190-7195 cover both publication orders, matching content and
   timestamps, invalid input and deletion failure; SCM orchestration remains
   source-gated. The one-line helper diagnostic includes `snapshotCleanup=` and
   `snapshotError=` alongside the authorization result. Log
   line: `controlled recovery: failure-action start (reason=) pending=
   previousGone= helperAlive= -> ...`. The helper then revalidates the
   protected authorization and makes exactly one `StartServiceW` call with
   `--controlled-recovery <nonce>`. Notification failure, deletion, timeout, or
   an authorization that no longer validates clears the recovery files and
   performs no start or hardware write. Not exercised live.
4. Before reporting `RUNNING`, the new service synchronously validates the
   nonce, snapshot, previous process identity, freshness, and SCM start reason.

Helper launch failure, the wrong exit code, a missing/wrong nonce, stale or
corrupt data, Task Manager termination, a crash, and an ordinary SCM
failure-action restart all fail closed without a hardware write. Obsolete
boot/ticket files and unsafe old snapshots are deleted during migration, while
the existing sticky lockout is preserved. The pre-handshake helper remains
independent of normal `service_main` user-path startup (WTS/profile/Known
Folder/config and global path caches). The parent records the helper process
exit code if it exits before signaling readiness; this preserves actionable
failure-stage diagnostics without expanding the minimal authorization helper's
startup surface.

The sticky automatic-restore lockout is written to both the protected state file
and a protected HKLM fallback. Latching succeeds durably if either store
succeeds; startup treats an unreadable fallback as locked out. An explicit
successful Apply clears both stores and acknowledges recovery history only when
the current protected ledger path and the legacy migration path resolve and are
confirmed absent/deleted. Any required clear/path failure leaves automatic
restoration locked out.

## Scheduled-task compatibility

The canonical task is immediate, least privilege, scoped to the correct user,
uses the current executable/config and `--logon-start`, has no repeat-on-failure,
and has a three-minute execution limit. The task waits for the service to reach
`RUNNING` with SCM status notifications for at most 120 seconds, then sends the
handoff. A failed handoff exits nonzero and logs an actionable reason.

Definitions are classified rather than treated as an exact-text match:

- **Canonical:** current immediate, least-privilege definition.
- **Compatible legacy:** correct user/action/config with a valid delay,
  `HighestAvailable`, the old `PT0S` limit, or an omitted safe schema default;
  it remains functional and is normalized best-effort.
- **Broken:** disabled, wrong user, wrong executable/config/action, additional
  triggers/actions, repetition/restart policy, battery/idle/network gating,
  `PT1S` or another unsupported execution limit, or a multiple-instance policy
  that can suppress/delay the handoff; repair is required.

Failure to normalize a compatible task does not disable it. Failure to repair a
broken task does not roll back the saved logon-profile choice; the GUI warns
that logon-event redundancy is degraded.

## The boot identity (2026-12-24)

Source anchors: `source/service_boot_session_policy.h`,
`source/service_boot_session_win32.h`, `service_query_boot_identity()` in
`source/main_service_recovery_clock.cpp`, tests 14960-14985
(`tests/service_boot_session_tests.cpp`), gate `_check_boot_session_wiring()` in
`tools/crash_artifacts.py`.

Every Windows record that is valid "in this boot only" (proof stamp,
controlled-restart authorization, recovery ledger entries, ownership marker)
stores a 128-bit boot identity. It used to be
`SystemBootEnvironmentInformation`'s BootIdentifier, which the code assumed was
generated per boot. On the field machine it was one value over two weeks of
daily cold boots and in the boot after a bugcheck, and a live query returned it
too: it names the boot-loader entry. Every same-boot check therefore passed
across reboots and fell back on its other checks (awake-time arithmetic, the
authorization's freshness and process identities, the ledger's 5-minute
window). The visible effect was that a marker surviving an unclean end ran a
full handback at the next boot instead of being discarded.

- **Now:** a random token minted once per kernel session: the tag `GCSB` in the
  high 32 bits and 96 random bits, kept as the **class string** of the
  **volatile** key `HKLM\SOFTWARE\GreenCurve\BootSession`. Windows keeps
  volatile keys in memory only, so a restart or crash drops it; a Fast Startup
  shutdown hibernates the session, the service keeps running, and the token
  stays (which matches a service that was never stopped).
- **No lock:** `RegCreateKeyEx` sets the class only when it creates the key, so
  creation and publication are one atomic step; racing processes all read the
  token of whichever created it (native fixture 14981).
- **Parent non-volatile:** `RegCreateKeyEx` makes every key it creates on the
  way volatile; the parent is created non-volatile first so the persisted HKLM
  lockout value is never put under a volatile key (gate).
- **Malformed key:** one that exists but names no token (a registry import
  recreates it without its class, and non-volatile) is skipped, never rewritten;
  every process walks `BootSession`, `BootSession.1` .. `.3` in order and stops at
  the first that holds a token or that it creates, so they converge (14966,
  14983). All four unusable, or a registry failure: the boot is unknown and
  every same-boot check fails closed.
- **Old records:** they carry no tag, never equal a token, and fail closed; a
  marker without the tag proves nothing about its boot and does not pause
  automatic restore (14977, 14979).
- **Cached per process** (`INIT_ONCE`); a failed resolution is retried by the
  next caller and logged on the 1st, 2nd, 4th ... failure.
- Diagnostics: `boot session: created|reused token <8 hex> (key N, M malformed
  key(s) skipped)` once per process; `boot session: unresolved (failure N: ...
  step= status=)`; `ownership handback: ... markerBootToken=`.
- Open: not yet observed on hardware (the service was not started after the
  change). Fast Startup behaviour is inferred from documented volatile-key and
  hybrid-shutdown semantics, not measured.

## A boot that ended with settings applied (2026-12-24)

A graceful stop returns the GPU to stock and retires the ownership marker, and
the SCM sends every Windows shutdown and restart through it (the field log shows
`ownership marker: retired` about a second after every shutdown's `graceful
shutdown reset decision=owned-intent`). A marker found in another boot therefore
means that boot ended while Green Curve's settings were applied: a bugcheck, a
power loss, a forced reset. Before this change the next logon applied the same
settings without asking, and if they had caused it, would have done so at every
boot (an unstable undervolt at idle would loop until Safe Mode).

- The start now discards such a marker as before (the reboot re-initialized the
  driver; nothing to hand back) and latches `AUTOMATIC_APPLY_FAILED` with the
  context "the previous Windows session ended while Green Curve's settings were
  applied", writes an error-log entry, and logs `ownership handback: previous
  boot ended with settings applied; automatic restore paused until an explicit
  Apply`. The GUI shows its neutral notice ("Automatic profile restore is
  paused for safety. Press Apply to re-enable it."); an explicit Apply clears it
  as for every lockout.
- The cause is not known, and it need not be Green Curve's: the 2026-12-24 case
  was a GPU stress load. The pause costs one Apply after any unclean end. The
  Linux per-boot crash-loop guard covers restarts within a boot only; the
  cross-boot case has its own record there (next bullet).
- Pure rule `ownership_handback_other_boot_pauses_auto_restore()`
  (`ownership_handback_policy.h`, tests 14973-14979); wiring gated.
- **Session note** (`service_session_note_policy.h`,
  `main_service_session_note.cpp`): an orderly end can leave the marker too, so
  the service states that end before it can happen, in
  `service_session_note.bin` (32 bytes, bound to the boot token) in its own data
  folder. The pause fires only for a marker whose boot has no such note.
  - `suspended`: written in the SCM control handler on `PBT_APMSUSPEND`, because
    the system may suspend as soon as the handler returns. Fast Startup's "Shut
    down" and hibernation do not stop the service; if that session is never
    resumed, Windows boots cold with a new token. Removed on resume, by the
    lifecycle worker before any automatic write.
  - `shutting-down`: `SERVICE_CONTROL_SHUTDOWN` sets it, and the service thread
    writes it first thing after its wait loop, before anything that can block.
    It covers a marker left for a crashed predecessor's pending handback
    (`ownership_graceful_stop_reset()` keeps it on purpose) and a service that
    Windows ends at its shutdown time limit.
  - A manual stop writes none: Windows keeps running and nothing can record how
    it ends. A note is written only while a marker is outstanding, is removed
    before the next hardware write, and is ignored when unreadable or from any
    other boot.
  - Limits: a crash while suspended, or after the shutdown note, reads as
    orderly. A manual stop with a handback still pending, then a reboot, still
    pauses once.
  - Log: `session note: now <note> (<origin>)`, `session note: found <note>
    (valid=, about the marker's boot: )`, `ownership handback: ... sessionNote=`.
    Tests 14986-14989, gate `_check_session_note()` in
    `tools/crash_artifacts.py`. The power events were not exercised on hardware.
- Linux (2026-12-24): its daemon keeps the clocks across a graceful stop by
  design, so its own stop proves nothing and the record tracks the boot:
  `boot-end.bin` says APPLIED before any write, and SHUTDOWN only when the
  static `greencurve-boot-end.service` stops on the way down (after every
  regular service, with no daemon holding the instance lock). A manual
  `systemctl stop` therefore leaves APPLIED. An APPLIED record from another
  boot latches the same `AUTOMATIC_APPLY_FAILED` lockout before the boot
  replay; an upgrade's first start without a record arms it or pauses on the
  older guard's evidence, and a record an older build ran past counts as
  absent. See [linux-scaffold.md](linux-scaffold.md), "A boot that ended with
  settings applied" (tests 15040-15079, 15084-15097 and 15120-15125, gate
  `check_boot_end_record()`).

## Invariants

1. Service startup never REPLAYS settings unless a new controlled-recovery
   invocation is synchronously validated. Its only other write is the
   once-per-crash ownership handback to stock (see above). A marker from a boot
   that ended with settings applied is discarded without a write and pauses
   automatic restore, unless the service noted that boot's orderly end.
2. A snapshot alone never authorizes a write. This makes Task Manager an
   effective emergency stop, which now ends at stock rather than at a
   half-owned GPU.
3. Sticky lockout dominates every automatic origin until a successful explicit
   Apply.
4. Standby restore is immediate and complete but uses in-memory intent only; an
   ordinary process restart cannot turn a standby snapshot into authorization.
   A successful standby write preserves prior proof age only when that proof was
   already mature and valid in the current boot; otherwise it starts fresh.
5. Driver recovery needs valid current-boot proof and 10 minutes of awake
   stability, unless the driver was verifiably updated since the apply: the
   proof stamp (v4) records the NvAPI image version the apply ran under, and a
   different version on disk at recovery waives the window
   (`service_driver_recovery_proof_accepts()`, tests 7138-7139, log line
   `oc stabilization: proof age ... driver at apply ..., on disk (<image>) ... -> ...`).
   A pre-v4 stamp fails closed; the next successful apply writes v4. Both sides
   name the same image: the stamp reads the mapped module, the disk side takes
   the loader's module walk (`nvapia64.dll` on ARM64, never the x64 copy beside
   it; 2026-10-22, see [gpu-backend](gpu-backend.md)).
6. Prerequisite waiting may repeat; a real hardware write may not.
7. Expected live VF drift never triggers correction or changes profile
   ownership.
8. Reset may supersede pending lifecycle work, but it does not acknowledge or
   clear sticky recovery history; only a successful explicit Apply can re-arm
   automatic restoration.
9. A stale-driver fault during a driver update/restart must end only the
   faulting thread, never the process: a process death is a crash restart,
   which hands back to stock and cannot replay. The VEH therefore ends the
   thread without rewriting its context, which CET refuses (2026-10-21, see
   "VEH thread exit under CET" in [gpu-backend](gpu-backend.md)). The
   service's own main and dispatcher threads are never ended (a fault there
   crashes as before), and a fault while nothing is applied restarts the
   service without latching a lockout. Live-verified 2026-10-22 for a mature
   proof: the standard NVIDIA installer restarted the device once per install
   and never again after the restore, so the replay's preserved stamp was not
   challenged. The immature-proof waiver path (an install within 10 minutes of
   an Apply or logon restore) is still unobserved live.

## Diagnostics and state

Protected service state includes the current-format proof stamp, sticky lockout,
deduplicated recovery ledger, active desired snapshot, and short-lived
nonce-bound controlled-restart material. Exact filenames and formats are
internal and versioned; reject unknown formats fail-closed.

Useful log terms include `logon handoff`, `lifecycle worker`, `authentication
LUID`, `standby generation`, `unbiased proof`, `controlled recovery`, and
`auto-restore lockout`. Never commit these files or customer logs because they
may contain machine, account, GPU, and settings context.

Driver versions in the log (2026-10-22): every NvAPI load prints the mapped
image's version (`nvapi_qi: load ... -> loaded driver=`), the controlled-restart
authorization prints the outgoing process's (`outgoing driver=`), and
`lifecycle driver recovery: full-intent write ... driver=` the one the restore
ran under, so a log shows whether a recovery crossed a driver change even when
the proof was mature. A changed Green Curve build is logged once by the first
service start of that build (`version change:`, see [installer](installer.md)).

## Open questions / stale-risk

Windows power, WTS, and PnP notification ordering varies by driver and Windows
version. Keep the reducer deterministic and notifications coalesced, and verify
the event trace on real Fast Startup, autologon, standby, multi-user, and TDR
systems whenever lifecycle code changes.

Failure to enumerate active WTS sessions is transient and fail-closed; the
service does not substitute the active console session because that could bind
an automatic write to the wrong authenticated login.

Fixed 2026-12-24: the Windows boot identity used to repeat across reboots (see
"The boot identity" above); records written before the fix fail closed.

Test coverage of the driver-update restore (2026-10-22). The regression
harness compiles no service shard, so the fresh process's three driver-recovery
steps -- arming before RUNNING, queueing behind the proof and spam gates, and
the worker's single write -- were moved into `driver_recovery_flow.h`, which
takes an `Ops` object for every side effect. The service binds it in
`main_service_driver_recovery.cpp`; `tests/driver_recovery_sequence_tests.cpp`
(7210-7229) drives the same code with a simulated service and the real
reducer, proof waiver and arrival policy: old-process exit plan -> start gate
-> fan-only handback -> arm -> own arrival is readiness -> attempts wait for
the GPU -> exactly one write -> proof, snapshot and in-progress retired in that
order, plus same-driver, spam, failed-write, stale-target, lost-proof,
unvalidated, update-install and lost-intent variants. Seven deliberate breaks
of the flow each fail a specific code. What stays in shards is pinned by
`_check_driver_recovery_wiring()` in `tools/crash_artifacts.py`, single-file
checks only (each op's runtime binding, the worker's restore call, the
handback/arm order at startup, the arrival's in-progress read, VEH
corroboration, the exit plan's snapshot probe, the snapshot after every
successful Apply, logon and standby write); ten deliberate breaks each fail a
gate. The reducer's unused `DRIVER_PROOF_SIGNAL` event was removed. Remaining
gap: the shards' runtime bindings are text-pinned, not executed, so a binding
that compiles but does the wrong thing is caught only by review or a live run.
# Config-watch readiness invariant

Logon profile materialization watches the parent directory so atomic config
replacement is observable, but directory notifications are only wakeup hints.
When only an ancestor exists, a relevant creation moves the nonrecursive watch
inward toward the target before retrying. A failed rearm closes and immediately
re-establishes the watch instead of leaving readiness unobservable.
The lifecycle worker compares the exact config file's presence, volume/file
identity, size, and last-write time before treating a notification as readiness.
Sibling activity (including Green Curve's own debug log in the same directory)
must only rearm the watch: it cannot retry profile resolution or authorize a
hardware write. This prevents a self-sustaining CPU/I/O loop while retaining
event-driven retries for actual config creation or replacement.
