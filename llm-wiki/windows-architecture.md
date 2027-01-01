# Windows Architecture

## Drafts, control revision and settings not in force (2026-12-29)

- **`controlRevision`** (`source/service_control_state.h`) is a fingerprint of the
  active intent, of what is not in force and of the current fan failure. Telemetry,
  time and temperature do not move it. A window Apply sends the revision it is based
  on; a mismatch is refused before any write with `SERVICE_STATUS_STALE_STATE` and the
  current state. Tray, rule and CLI Applies are not based on an editor and send none.
  A request queued behind an Apply of the same window on the same state is re-based on
  that Apply's result; behind a Reset, a rule or the start profile it is not, because the
  draft does not know their change (`gui_mutation_queued_knows_result()`, `22216-22218`).
- **Draft rebase** (`source/gui_draft_rebase.h`): when the settings moved under a draft,
  the window adopts the new state and puts only the edited settings back on top. GPU
  offset, excluded points, curve and lock are one setting. A conflict is named and
  needs another click. A loaded profile is a complete replacement: it is not merged,
  but it is refused once when the settings changed. The fan fields are enabled by the mode
  the merged draft has (`M161`).
- **A draft of another GPU** stays detached: its global values remain visible, Apply is
  blocked, and the curve rows show the GPU that is on screen. A clean projection is taken
  before the rows are drawn, since they are drawn from the draft (`M162`).
- **Settings not in force** (`source/unverified_domains_policy.h`, shared with Linux):
  marked per domain when a resume starts, cleared by the restore, by an Apply that
  writes that domain, or with the intent. They are published, named in the Apply
  result, left out of what the window shows as active, and a lost lock is not reported
  as a lock.
- **A resume restores nothing before the curve is there.** The first read can return an empty or
  half-filled table. `vf_curve_has_intent_points()` (`source/vf_writable_point_policy.h`) then keeps
  the restore pending for the next readiness signal; nothing is judged or written (`17475-17477`).
- **`SERVICE_LIFECYCLE_RESULT_NOT_POSSIBLE`:** the settings do not fit the GPU as it is
  now, for example a lock below a point of the colder curve. Nothing was written; the
  intent is kept for the next standby. This is not a readiness failure, so later
  readiness signals of the same resume do not repeat it.

## Service pipe startup, lifecycle coordination, and state-locking invariants (2026-12-26)

Source anchors: `source/main_service_pipe_listener.cpp`,
`source/main_service_runtime_identity.cpp`, `source/main_debug_log_writer.cpp`,
`source/config_utils.cpp`, `source/main_data_paths.cpp`,
`source/main_diagnostics.cpp`, `source/main_service_host.cpp`,
`source/main_service_controlled_restart.cpp`,
`source/main_service_recovery.cpp`, `source/service_stop_coordination.h`,
`source/service_restart_preparation.h`, `source/service_lifecycle_policy.h`,
`source/main_service_lifecycle_events.cpp`,
`source/service_session_note_policy.h`, `source/main_service_session_note.cpp`,
`source/main_service_recovery_ledger.cpp`,
`source/main_service_operation_persist.cpp`,
`source/main_service_apply_runtime.cpp`,
`source/main_service_driver_recovery.cpp`,
`source/main_service_fan_fault.cpp`, `source/main_service_reset_fan.h`,
`source/main_service_state_envelope.cpp`,
`source/main_service_pipe_switch.cpp`, `source/control_state_merge_policy.h`,
`source/main_state_sync.cpp`, `source/config_sections_merge.h`,
`source/main_secure_write.cpp`, `source/config_profiles.cpp`,
`source/config_profiles_machine.cpp`,
`source/main_service_update_worker_thread.cpp`,
`source/main_service_update_commands.cpp`,
`source/main_service_update_state.cpp`, `source/installer_util.cpp`,
`source/installer_launch.cpp`, `source/xbar_dialog.cpp`.

- **Exclusive first-instance pipe claim:** worker 0 creates the initial pipe
  instance with `FILE_FLAG_FIRST_PIPE_INSTANCE` before workers 1..5 are spawned
  and before readiness is signalled, rejecting pre-existing squatted pipe names
  deterministically. The host watchdog respawns any deferred or exited secondary
  workers.
- **Fail-closed impersonation revert:** `ScopedPipeClientImpersonation` checks
  `RevertToSelf()` and terminates the service process (`ERROR_CANNOT_IMPERSONATE`)
  if reverting fails, rather than continuing to execute under a client token.
- **Initialization and lock discipline:** the debug-log file `CRITICAL_SECTION`
  initializes once through `INIT_ONCE` (`InitOnceExecuteOnce`) with an atomic
  readiness flag; account config locks assign a monotonic atomic sequence suffix
  to each private namespace alias so a same-thread `ConfigLockWaiter` and a
  second acquisition cannot collide; `g_app.configPath` reads go through
  `copy_current_config_path_locked()` under `g_appLock`; service user-path
  switches stage into locals and publish globals only after log-directory
  redirection succeeds; and `g_serviceActiveDesired*`, profile metadata,
  `stop_fan_curve_runtime()` resets, fixed-fan timestamps, and pipe response
  copies synchronize under `g_appLock`.
- **A restart request is not a shutdown (`service_stop_coordination.h`):**
  `g_serviceStopEvent` is irreversible. The lifecycle worker and the pipe workers
  exit on it, so only an SCM stop, a dead lifecycle worker or `service_main`'s own
  teardown may set it, and nothing resets it (gated). A controlled-restart request
  and a poisoned-lock acquisition raise the auto-reset `g_serviceMainWakeEvent`,
  which only makes `service_main` read its flags. `service_decide_stop_locked()`
  then decides once, with the runtime lock held, because an explicit Apply/Reset
  withdraws a restart under that lock: resume (every worker is still alive),
  restart, or shutdown. An SCM stop and a dead lifecycle worker outrank a restart.
  Until a restart is committed, clients are still served. Log line:
  `service_main: woken to stop -> <decision>`.
- **One helper preparation (`service_restart_preparation.h`):** claiming the
  preparation and waiting for its end go through one SRW lock and condition
  variable; `g_serviceRestartPreparing` is only the published hint. Emergency
  recovery passes a wait bound to `service_prepare_controlled_restart()` and
  reuses the helper the previous owner left. Only the owner ends a claim;
  `service_abort_controlled_restart()` withdraws the request and the helper.
  Rejected: a flag plus a manual-reset event, which has a moment in which the
  preparation is visible and the event still says idle.
- **Session-note, ledger, and inbox coordination:** terminal `SERVICE_STOPPED`
  transitions clear `dwCheckPoint`/`dwWaitHint`;
  `service_lifecycle_inbox_cancel_automatic_work()` cancels only automatic
  applies while preserving PnP, suspend/resume, and logoff events;
  `ServiceSessionNoteDiskState` distinguishes `UNKNOWN_OR_FOREIGN` files from
  verified absent/present state and retries failed syncs on watchdog ticks;
  recovery-ledger persistence fails closed (`SERVICE_AUTO_RESTORE_LOCKOUT_TDR_SPAM`)
  if its outer mutex cannot be acquired; and persisted operation loads reject
  trailing bytes.
- **Config, profiles, updater, installer, and UI invariants:**
  `config_sections_merge_text()` inserts `\r\n` when preserved INI text lacks a
  trailing newline and splits parent paths on the rightmost `\` or `/`;
  `copy_preserved_ini_section_keys()` grows dynamically up to 256 KB (failing
  closed on overflow) and strips `\r`/`\n`; machine slot copies load with
  `PROFILE_READ_FOR_OWNERSHIP`; `control_state_merge_policy.h` preserves
  `hasSysClkOffset` / `hasVideoClkOffset` and readback validity into `g_app` and
  `xbar_dialog.cpp` enables XBAR/SYS/VIDEO independently; updater worker startup
  captures `requestingSessionId`; updater settings are captured under the config
  lock they are written under, so a save that had to wait never stores values
  older than the file's (lock order: config lock, then `GcUpdateStateLock`, also
  in the load); installer scratch DACLs carry `OICI`; and post-update
  GUI relaunch drops `TokenElevationTypeFull` tokens to `TokenLinkedToken`.
- **Diagnostics / verification:** compile-time printf format checks guard
  `debug_log`, `record_ui_action`, and `debug_log_on_change`; logon task names
  and transfer/capture paths redact through `gc_log_identifier()` /
  `gc_log_path()`. Verified by pure/native regressions (`15120`,
  `15170-15195`, pipe Case 8 `740-752`, `14990-14992`, `7740-7742`, `6287-6289`),
  source gates in `tools/service_restart_gates.py`, ASan/UBSan, `clang-tidy`,
  and full deliverable builds; live SCM service and elevated installer runs
  remain software-verified only.

## Steady-state config.ini telemetry isolation (2026-11-28)

Source anchors: `source/config_steady_state_policy.h`,
`source/main_service_pipe.cpp`, `source/main_data_paths.cpp`,
`source/config_utils.cpp`, `source/gpu_selection_config.cpp`,
`source/config_profile_sync_cache.cpp`, `source/config_profiles_ui.cpp`,
`source/config_profiles_gui_state.cpp`, `source/main_state_sync.cpp`,
`source/main_fan_runtime.cpp`, `source/ui_main_window.cpp`,
`source/ui_theme_button.cpp`, `tools/log_gates.py`,
`tests/config_steady_state_tests.cpp` (`14300-14331`).

Routine 1-3 s GPU telemetry (`SERVICE_CMD_GET_TELEMETRY` and its GUI snapshot
adoption) must perform zero `config.ini` reads, zero `GetFileAttributesExW`
metadata queries, and zero acquisitions of the config transaction lock:

- **Service pipe `[debug]` refresh:** `main_service_pipe.cpp` gates
  `refresh_service_debug_logging_from_config()` on
  `gc_service_pipe_should_refresh_debug_config(command, userPathsChanged, refreshPending)`,
  skipping steady-state `SERVICE_CMD_GET_TELEMETRY` when user paths did not
  change and no lock-timeout retry is pending, while still refreshing on
  startup, session/user switches, and every non-telemetry command
  (`GET_SNAPSHOT` on window activation / Refresh / CLI, `APPLY`, `RESET`, etc.).
  Both `[debug] enabled` and `[debug] verbose` share one `SRWLOCK`-protected
  `GcDebugConfigCache` (`debug_log_config_read_cached()`), short-circuiting
  when environment overrides already settle both flags and caching absent files
  without touching the cross-session mutex.
- **GUI `[gpu]` maintenance:** `maintain_configured_gpu_selection_record(fromFullSync)`
  evaluates `gc_gui_gpu_selection_maintenance_should_check()` BEFORE probing
  disk with tri-state `config_section_presence(g_app.configPath, "gpu")` and
  `gc_gui_gpu_selection_section_action()`. Once settled for the current
  `(configPath, adapter list)`, telemetry ticks return immediately; full syncs
  re-check only if `config.ini`'s stamp moved externally; transient config-lock
  timeouts (`CONFIG_SECTION_PRESENCE_LOCK_FAILED` or `loadLockFailed`) and
  failed auto-save/location-refresh writes leave the adapter set unsettled so
  the next snapshot retries.
- **GUI applied-profile ownership sync:** `invalidate_tray_profile_cache()`
  increments `g_app.localConfigWriteGeneration`, and `apply_service_snapshot_to_app()`
  wraps `sync_applied_profile_from_service_metadata()` in
  `AppliedProfileSyncStampScope(fromFullSync)`. On telemetry ticks
  (`fromFullSync == false`), `gc_applied_profile_sync_should_probe_disk()`
  short-circuits in memory whenever service metadata, active intent, VF
  topology, config path, and `localConfigWriteGeneration` are unchanged. Full
  syncs (`WM_ACTIVATEAPP`, manual Refresh, reconnect), profile actions, and
  opening the tray/Profiles menu once READY authority exists
  (`gc_menu_open_should_sync_applied_profile()`) still verify the on-disk stamp
  so external edits stay visible without clobbering `applied_slot=0` pre-READY.
- **Owner-draw checkbox paint and click reconciliation:** `START_ON_LOGON_CHECK_ID`
  paints from `start_on_logon_enabled_cached()` (`g_app.startOnLogonPresentCache`),
  external config stamp changes trigger `sync_start_on_logon_checkbox_presentation_from_cache()`
  to repaint the box, and clicks compute their target via
  `gc_start_on_logon_click_target()` against the painted state (preserving disk
  truth for rollback) so an external edit cannot invert user intent.

**Diagnostics / failure modes:**
- Config lock timeout on service `[debug]` refresh: `debug_log_config_read_cached()`
  returns `false`, `gc_debug_config_resolve_after_read()` preserves current live
  `g_debug_logging` / `g_debug_log_verbose` (never overriding a user's
  `enabled=0` opt-out or `verbose=1` with defaults), sets
  `g_serviceDebugConfigRefreshPending` so subsequent telemetry retries until a
  clean read succeeds, and logs `debug log: config lock unavailable ...` once on
  change; successful stamp reloads log `debug log: config stamp changed; loaded [debug] ...`.
- Config lock timeout on GUI `[gpu]` maintenance: logs
  `gpu selection: config lock unavailable while checking/loading [gpu]; retried on the next snapshot`
  and leaves `settledValid` unset for automatic retry.
- Stale painted `START_ON_LOGON_CHECK_ID` click: logs
  `start-on-logon: click reconciled stale painted state (painted=%d disk=%d target=%d)`.

**Open questions / stale-risk:**
- Verified via unit/native temp-INI and real config-lock (account lock since
  2026-12-24) lock-timeout tests (`14300-14331`), source gates, `clang-tidy`, and full
  deliverable builds; live Process Monitor tracing on an installed Windows
  service + GUI session has not yet been re-run after these commits. An
  external edit to `[debug]` in `config.ini` while the GUI remains hidden in
  the tray without any focus/menu/CLI activity takes effect on the next
  non-telemetry command or window activation (matching the GUI/Linux model).

## NVML binding identity (2026-11-21)

`source/main_runtime_nvml_selection.h` compares candidate PCI identity to an
unchanged NvAPI selection. An exact PCI location identifies an adapter.
Without location, a model match must be unique across both inventories before
NVML can enrich the selection. A positive PCI mismatch also rules out ordinal
fallback when NVML exposes just one adapter. Systems with one adapter and
unavailable PCI evidence retain the compatibility fallback. The scripted
driver in `tests/gpu_selection_sync_tests.cpp` exercises both refusal cases,
location-based matching and the single-adapter fallback.

## Transport and shared-bank follow-up (verified 2026-10-01)

Source anchors: `source/service_pipe_transport_lease.h`,
`source/main_service_pipe.cpp`, `source/main_service_machine_config.cpp`,
`source/service_acl_handle.cpp`, `source/service_ipc_throttle_policy.h`.
The six pipe workers take a nonblocking account transport lease BEFORE their
first read. At most two connections from one primary-process SID may occupy
workers, independent of PID, session, or logon LUID. A query failure refuses
immediately; a scope-owned lease releases on every exit. Primary-process SID
lookup is only an availability hint and NEVER authorizes a command. The
connection impersonation token captured after the mandatory first read still
owns all session/PID/integrity/admin authorization. Header failures now charge
the anonymous bucket; admission-refused connections do not drain a body.

A global anonymous accept gate was rejected: one attacker draining it would
also deny honest accounts. Account leases bound silent-header and body/write
stalls without cooldowns, sleeps, or timing assumptions. Same-account traffic
shares its two slots. Native silent-pipe fixtures exercise pre-read SID
capture and six hostile lease attempts; pure fixtures prove another account
still acquires capacity. This is not a claim of absolute fairness. Design
limits: leases are per account, so several local accounts acting together can
occupy all six workers, and an admitted request whose serialized handler is
expensive delays every other request while it runs. Both need accounts the
service already authenticates, and neither crosses an authorization check.

Open question (2026-10-01 review): a lease refusal disconnects before the
header, so the client cannot be told "busy". If the client's write lands first
it records `requestSubmitted` and a mutation reports "outcome unknown" until
operation recovery resolves it. One GUI holds at most two concurrent
connections (coordinator + Updates worker; the logon-sync thread only at
startup), so this needs a third same-account client, e.g. a polling
`greencurve --json` script during an Apply. Not changed without evidence.

Shared-bank startup pins the directory and singly linked regular non-reparse file and
checks the PREVIOUS exact config DACL plus Administrators ownership BEFORE
retaining content. Unproven bytes are truncated/flushed through that handle
before reclaiming ownership/DACL. A failed proof makes CONTENT reads fail
closed until the next content read re-proves it (2026-10-01 review; it used to
disable path resolution, including the updater's own folder, for the whole
service lifetime) -- see config-profiles.md. Merely applying an ACL is
not content authentication. The config ACL differs from the binary ACL by
Users read-only vs read/execute; both are explicitly represented.
Diagnostic DACL detectors now flag named principals, delete-child, null DACLs,
and unsupported grants; authorization still uses exact handle-bound proofs.
Windows temp-bank and DACL regression fixtures execute this behavior. No
live installed SYSTEM service was modified for this verification.

## Two-process model

Green Curve on Windows uses a split architecture:

1. **`greencurve.exe`** (GUI process) — runs unelevated, owns the Win32 GDI UI, tray icon, and config editing
2. **`greencurve-service.exe`** (service process) — runs elevated as `LocalSystem`, owns all live GPU control via NVAPI and NVML

Both are unity-built from the **same source tree**. The service binary is
compiled with `-DGREEN_CURVE_SERVICE_BINARY=1`, which activates service paths in
the amalgamated build instead of GUI paths. The former service monoliths are now
thin aggregators: `main_service_server.cpp`, `main_service_runtime.cpp`, and
`main_service_ipc.cpp` include focused host/pipe/policy, identity/fan/apply, and
connection/client/admin/machine-config shards. Lifecycle event capture,
serialized application, and the long-lived worker are separate shards included
from `main_shell.cpp`.

## IPC: Named pipe

Communication uses a local named pipe with a binary struct protocol.

### Runtime reads and state publication

The visible GUI enqueues temperature/fan telemetry at its existing cadence, but
the window thread never opens a pipe or waits for SCM. The sole GUI service-I/O
coordinator owns runtime reads, mutations, service verification, and admin
operations. It also serializes immutable offline profile-transfer file jobs;
their independent ownership and cancellation rules are documented in
[config-profiles.md](config-profiles.md#windows-reviewed-profile-transfer-2026-11-15).
Telemetry is a cached service read rather than an adapter-readiness
probe; the service fan worker owns hardware polling. A full sync performs the
serialized authoritative refresh needed to enter `READY`.

The listener intentionally keeps the proven broad local ACL: SYSTEM and
Administrators have full access, while Authenticated Users may connect. The
transport is a fixed pool of six worker threads (one pipe instance each;
`main_service_pipe_listener.cpp`) with a two-per-account pre-read lease so one account cannot monopolize all
workers. Each connection is served end to end as: account lease -> 12-byte header probe
(`magic+version+command`, pinned offsets; completes with `ERROR_MORE_DATA`,
which IS the mandatory first read) -> brief impersonation -> stable throttle
key (SID string + authentication LUID + session) -> pure admission decision ->
exact body read into the wire struct -> SERIALIZED dispatch
under `g_serviceDispatchLock` (the one-hardware-mutation-at-a-time invariant)
-> response write OUTSIDE the lock, so a non-reading client cannot stall the
next hardware command.

Admission accounting (`service_ipc_throttle_policy.h`) carries two invariants
that once silently broke and that `check_ipc_transport_and_probe_gates()`
now pins:

- **ONE shared table.** Decisions and charges go through the single
  `gc_pipe_dispatch::service_admission_table()` accessor. The first
  transition-safe build declared two function-local statics — decide read a
  table no charge ever touched — so rate limiting never refused anything,
  invisibly: the pure tests shared one table, and live traffic never got
  fast enough to hit a limit.
- **Exactly one charge per connection, by outcome.** The pure
  `service_ipc_connection_cost_tokens()` maps how an exchange ended to its
  cost (exchanged=1; mismatch/unknown=5; identity-unknown=10 into the
  metering-only anonymous bucket; admission-refused=0, because refusing must
  not refund tokens to a flooder, or 10 when the refused peer does not close after
  its answer; any transport fault=10). A failed response
  write supersedes the branch outcome. Pure tests cover the mapping and the
  zero-cost-refusal-is-a-no-op property.

The duplicated client impersonation token captured after the probe is owned
by `ServiceClientIdentity`'s destructor. The worker-pool refactor lost the
historical post-dispatch close and leaked one SYSTEM-held token handle per
served connection — including refused/mismatched ones, since capture runs
before every magic/admission check.

Bucket shape: per-identity token buckets, an independent small logon-handoff
reserve, bounded identity table with idle eviction, no permanent bans.
Wrong magic/version and refused connections drain the
inbound message via a PeekNamedPipe-gated bounded drainer and still receive
their payload-free refusal (old-version clients no longer hit a silent 2s
timeout). Attempting identity capture before the header probe fails with
`ERROR_CANNOT_IMPERSONATE` (1368) on every request and must not be
reintroduced; the prefix-read source gate pins the ordering. Watchdog/reaper
semantics generalize the old single-handle CAS slot to per-worker slots.
Retired entirely: the wake/recycle listener events and any per-session SDDL
rebuilding.
Every new request is authenticated. After the first connection verifies the
server against SCM and its registered executable, later connections may reuse
that result only for the same PID *and process creation time*. A service restart
therefore forces full verification. Coordinator results are immutable and are
posted to the main window; only the window thread may reduce them into GUI
state, configuration/profile presentation, tray state, or HWND rendering.

Every fully authorized read or mutation response carries the same complete
state payload. Protocol/malformed/startup-gate and active-session/PID/integrity
failures remain metadata-only, so another local authenticated session cannot
read the active user's GPU identity, intent, profile, or telemetry. Accepting
an authorized envelope also synchronizes the persisted `applied_slot` indicator
against authoritative profile source/slot and active intent. That comparison is
cached against the exact config file size/last-write stamp, so unchanged
telemetry performs no INI reads while a real save/external edit forces a fresh
comparison.

### Protocol constants

- Magic: `0x47535643u` (`"GSVC"`)
- Protocol version `41` (2026-12-08) appends `ServiceVfTailFloor` (16 bytes:
  the measured flatten-tail depth the service applies, all zero when nothing is
  measured) to `ServiceSnapshot` (4616 bytes); see gpu-backend.md, "Measured
  flatten-tail depth". v40 appended `ServiceLiveSensors` (32 bytes: current
  graphics/memory clock, power draw, utilization, per-fan duty/tach validity;
  gpu-backend.md, "Live sensors and the estimated core voltage"), v39
  `ServiceFanFault`, v38 used a reserved response byte for the startup GPU
  topology binding.
  The request is 5096 bytes and the response is 19744 bytes. Both peers must use the same version.
- Earlier changes (v20 added Blackwell XBAR clock/MSVDD, v21 SYS clock,
  v22 VIDEO clock, v23 native zero-RPM curve intent, v24 assigned a reserved
  fan-curve byte to its independent fan-off gap, and v25 carries real active
  measured XBAR voltage `xbarMeasuredVoltageUv` in `ServiceSnapshot`. Wire
  sizes did not move because the 4-byte scalar occupied existing alignment tail
  padding before `health`, but protocol version was bumped to reject mixed peers.
  v18 had added `outcomeSeverity`, so a client can tell a clean success
  from one completed with reservations without parsing `message`;
  `ServiceResponse` changed size, hence the bump. v14's explicit validity for
  scalar GPU/memory/power/fan readback, the complete atomic
  `ServiceStateEnvelope`, nonzero service instance/revision/GPU-generation
  identity, phase/topology/active-intent validity, mutation preconditions,
  operation deduplication/result query, and fixed-width `gc_bool8` validation
  all remain. At protocol 29 the sizes were `ServiceRequest=1552`,
  `ControlState=188`, `DesiredSettings=964`, `ServiceSnapshot=4440`, and
  `ServiceResponse=7560`; v29 appended the 192-byte `ServiceAutoApplyFailure`
  record to the snapshot (see auto-restore-policy.md); v26/v27 added `DesiredSettings.curvePointFromGpuOffset`,
  the PER-POINT provenance the apply needs to tell a typed absolute MHz from one
  projected over a stock base (see clock-transition-audit.md).
  v15-v17 are Linux-side additions; see
  linux-scaffold.md)
- Pipe name: `\\.\pipe\GreenCurveService` (fixed, no session ID suffix — the session ID was removed because the service starts at boot before user login, creating a stale session-0 pipe that didn't match the post-login GUI's session-ID pipe)

### Request struct (`ServiceRequest`)

Defined in `source/service_protocol.h`:

| Field | Type | Purpose |
|-------|------|---------|
| `magic` | DWORD | Protocol magic |
| `version` | DWORD | Protocol version |
| `command` | DWORD | `ServiceCommand` enum |
| `flags` | DWORD | Reserved |
| `callerPid` | DWORD | Calling process PID |
| `callerSessionId` | DWORD | Calling session ID |
| `operationId` | uint64_t | Nonzero client-generated correlation and deduplication key for APPLY/RESET; reused when querying an uncertain result |
| `applyOrigin` | DWORD | Validated `ServiceApplyOrigin`; only approved explicit origins may clear lockout after success |
| `profileSource`, `profileSlot` | DWORD | Optional validated ownership metadata; never logon authorization |
| `expectedServiceInstanceId` | uint64_t | Interactive mutation precondition copied from the accepted `READY` envelope |
| `expectedGpuGeneration` | uint64_t | Rejects a queued mutation that crosses selected-device authority loss/reconnect |
| `expectedTopologySignature` | uint64_t | Rejects a mutation after a curve/topology identity change |
| `desired` | `DesiredSettings` | Settings to apply (for APPLY command) |
| `resetOcBeforeApply` | DWORD | Apply flag requesting an OC/VF/power baseline reset before applying a new target. **IMPORTANT**: `reset_oc_before_gui_apply()` in `gpu_backend_reset_baseline.cpp` resets in this order: GPU offset → power limit → VF curve offsets. GPU offset FIRST prevents a dangerous transient where VF tail points snap to high factory frequencies while the old GPU offset is still active. The **memory** offset is deliberately NOT reset here: dropping VRAM from a large offset to 0 under load causes TDRs, so the new profile's memory offset is written directly in the apply phase instead. Power is reset only when the incoming request itself owns power. |
| `targetGpu` | `GpuAdapterInfo` | Selected GPU identity for apply/reset target validation |
| `source` | char[64] | Origin label for logging |
| `path` | char[MAX_PATH] | File path for write commands |

### Response struct (`ServiceResponse`)

Defined in `source/service_protocol.h`:

| Field | Type | Purpose |
|-------|------|---------|
| `magic` | DWORD | Protocol magic echo |
| `version` | DWORD | Protocol version echo |
| `status` | DWORD | `ServiceResponseStatus` enum |
| `serviceBuildNumber` | DWORD | Service build number for GUI/service identity check |
| `serviceVersion` | char[32] | Service app version for GUI/service identity check |
| `state` | `ServiceStateEnvelope` | Nonzero instance/revision/generation, full topology signature, explicit GPU phase, authoritative validity mask, and active-desired presence |
| `snapshot` | `ServiceSnapshot` | Full GPU state snapshot |
| `desired` | `DesiredSettings` | Active desired settings, authoritative only when the envelope says they are present/valid |
| `controlState` | `ControlState` | Current control state plus explicit per-domain readback-valid bits; configured intent never substitutes for a failed hardware read |
| `operationId` | uint64_t | Operation whose result is reported |
| `operationState` | DWORD | `IN_PROGRESS`, `SUCCEEDED`, `FAILED`, or `OUTCOME_UNKNOWN` |
| `outcomeSeverity` | DWORD | v18 `ServiceOutcomeSeverity`: `SUCCESS`, `WARNING`, or `ERROR`. Derived from `status` at the single write-out point; see below |
| `message` | char[512] | Human-readable status/error message |

The snapshot also exposes authoritative active profile source/slot, last
lifecycle trigger/result, automatic-restore lockout reason, and the service's
compact per-domain GPU capability plus memory topology. The latter reuses five
formerly reserved `ServiceGpuHealth` bytes without changing protocol v16's wire
layout; the GUI decodes it in `apply_service_snapshot_to_app()` before warning
or unified-memory confirmation policy runs. These are service intent/capability
metadata; live temperature-sensitive VF MHz is not ownership. Numeric defaults
never imply validity.

### Synchronous clients stamp the state they name

Those three `expected*` fields are **mandatory** on APPLY and RESET
(`service_request_reject_reason()`); a request that carries none is refused as
malformed before authorization. Two client paths build such requests and each
needs its own source for them:

| Path | Identity source | Stamped by |
|------|-----------------|------------|
| Window/GUI | `g_app.guiServiceModel` (reconnect-safe, epoch-guarded) | `gui_mutation_stamp_request()` |
| Synchronous (every CLI verb, the installer's settings restore, `--service-remove`'s reset) | `g_syncClientStateIdentity`, adopted in `apply_ready_service_envelope_to_app()` | `service_client_apply_desired()` / `service_client_reset()` |

The synchronous path had no source at all until 2026-07-29 and sent three zeros,
so **every** CLI mutation was refused (`rejected v15 request command=4 …: apply
without service instance / GPU generation preconditions`) — two upgrades
restored nothing and an uninstall left the GPU overclocked. The rule is now pure
and shared in `source/service_client_precondition_policy.h`:

- only a coherent READY envelope may be adopted, and an unusable envelope
  **clears** the identity rather than leaving a stale one to be stamped;
- `service_client_execute_mutation_request()` refuses an unstamped mutation
  *before the send*, so the outcome stays knowable — nothing was attempted —
  instead of arriving as an unreadable protocol refusal;
- a Reset may fetch the identity on demand (it derives nothing from published
  state); an Apply may not, because it names the state its settings were
  computed against.

### A refusal reaches the client that caused it

With ordinary local users narrowed at connect time, `populate_service_state_response()`
runs only after the session/PID/integrity gates pass. A request refused before
that answers with a message and an all-zero payload. That is a complete answer,
and `validate_service_response_for_ipc()` accepts it when the payload is
byte-exactly absent across all four members; a half-populated envelope is still
damaged, and a `SERVICE_STATUS_OK` response must always carry one. Rejecting it
(the behavior until 2026-07-29) discarded the service's reason, surfaced as
"Service response contains an invalid state envelope", and made the mutation
path report "operation … pending or unknown" for what was a definitive refusal.

`service_request_reject_reason()` is the request rule set and
`validate_service_request_for_ipc()` is exactly "no rule is broken", so the
service log names the rule that was broken and cannot drift from the decision.

### Readback validity producer (v14)

Windows Reset keeps a fresh memory getter within one MHz of the running-clock estimate. This preserves half-MHz offsets on the path that decides whether to reset memory. The service logs physical kHz and its write decision.

`populate_control_state_locked()` in `main_state_sync.cpp` publishes the bits;
the derivation is the pure `source/control_readback_policy.h` so it is
unit-tested on either host rather than only on Windows hardware. The reason the
bits are needed at all is that the published scalars deliberately keep a
last-known or configured-intent fallback so a degraded read still leaves the
editor populated — and 0 MHz / 0% are legal values, so the number alone cannot
distinguish "the driver answered" from "nothing could be read".

Provenance per domain:

- **GPU offset** — `current_applied_gpu_offset_mhz()` now reports it through a
  `fromHardware` out-parameter. Two of its branches (a persisted selective
  request, and the active-desired fallback) deliberately answer with remembered
  intent; those report `false`. `detect_clock_offsets()` replaces that scalar
  unconditionally, so it owns the final answer: a populated VF control table or
  a successful Pstates20 read.
- **Memory offset** — the NVML read, upgraded when the Pstates20 max minus
  the NVML max memory clock (`nvmlDeviceGetMaxClockInfo`) produces a value.
- **Power** — the NVML read, and additionally requires a nonzero default and
  current, because a percentage computed from a missing default is arithmetic
  rather than a reading.
- **Fan policy / target** — per-fan flags recorded in `nvml_read_fans()`. Every
  fan present must have answered; a partial answer is unknown, not a selective
  match. Windows only reads the target duty while a fan is manual, which is why
  the shared comparator reports a policy takeover as an override rather than
  demanding a duty readback that the takeover itself suppressed.

A rollback zeroes the cached scalars before re-reading them; those zeros are
bookkeeping, so `invalidate_scalar_readbacks()` drops the validity with them and
a refresh that then fails leaves the domains unavailable instead of publishing
an invented "reset to stock" match. `apply_control_state_to_gui()` carries each
bit with the value it describes, so a stale `true` cannot survive into a domain
the update did not refresh.

The service owns one immutable published state protected by an SRW lock.
Hardware/recovery paths prepare updates locally and publish phase, payload,
validity, generation, and revision together. `stateRevision` increases for
every publication. `gpuGeneration` increases whenever selected-GPU authority is
lost or identity changes: exact removal, an arrival when the removal was
missed, failure of a formerly `READY` full refresh, or response-time discovery
that adapter identity is gone. `READY` requires identity, complete topology,
applied controls, and active intent after reacquisition/reapply/full refresh;
telemetry may be independently invalid without making those numeric slots
authoritative.

### Outcome severity producer (v18)

`status` is binary; a hardware write is not. An apply can verify every value it
was asked for, or it can commit while the driver quietly declined some of it —
a VF point that refuses its selective offset, a flatten target the tail will
not hold. The backend deliberately **accepts the live value** for such points
rather than failing the whole profile over one stubborn point, so both cases
answer `SERVICE_STATUS_OK` and differ only inside `message`
(`"3 of 8 boost points matched"`). That is prose, and no client may depend on
it, which is why the distinction is now a wire field.

- **Producer.** `apply_desired_settings_service()` computes it with the pure
  `service_apply_outcome_severity_for_lock_mode(hardPin, failCount,
  boostUnmatched, flattenUnmatched)` (`service_apply_severity_policy.h`),
  which delegates to `service_apply_outcome_severity()` and zeroes the tail
  count for hard pins: NVML min=max locked clocks are their own verification,
  so VF tail readback differences stay diagnostics instead of downgrading a
  successful pin to `WARNING`. The severity returns through an out-parameter;
  `service_apply_desired_settings()` passes it to the APPLY handler. Every
  early return in either function starts at `ERROR`, so a caller cannot read a
  refusal as a clean apply. RESET has no warning class — `service_reset_all()`
  either restores stock or fails.
- **One stamp, not per-handler assignment.** The value is resolved by
  `service_response_resolve_outcome_severity()` immediately before
  `service_pipe_write_exact()` — the single point this process writes a
  response out. Every branch that only sets `status` and breaks is therefore
  covered, and a handler that recorded a warning cannot have it survive a
  status that says the operation failed. The rule is total: non-OK ⇒ `ERROR`;
  OK ⇒ `SUCCESS` or `WARNING`. It is also idempotent, which is what lets
  `ServiceOperationRequestGuard` resolve it earlier without conflict.
- **Validated as a pair.** `validate_service_response_for_ipc()` rejects a
  response whose severity disagrees with its status, *before* the payload-free
  refusal shortcut, so the rule covers stateless refusals too. A disagreement is
  not a lesser answer to trust selectively — it means the two fields describe
  different operations.
- **Retries replay it.** `ServiceOperationRecord` and the persisted
  `service_operation.bin` (record **v2**) carry the severity, because a
  deduplicated retry after a lost response is answered from that record.
  Without it, the one client that already lost the original answer would be the
  one told the apply was clean. A v1 file fails its version check and is
  discarded — the already-handled "no valid persisted result" path.
- **Consumer.** Only the GUI's manual Apply/Reset presentation reads it, to
  decide between a status line and a modal box; see windows-ui-layout.md
  (F-RESULT).

### Commands

| Command | ID | Purpose |
|---------|-----|---------|
| `SERVICE_CMD_PING` | 1 | Health check |
| `SERVICE_CMD_GET_SNAPSHOT` | 2 | Get full GPU state |
| `SERVICE_CMD_GET_TELEMETRY` | 3 | Get telemetry (temps, fans, clocks) |
| `SERVICE_CMD_APPLY` | 4 | Apply desired settings to GPU |
| `SERVICE_CMD_RESET` | 5 | Reset GPU to defaults |
| `SERVICE_CMD_GET_ACTIVE_DESIRED` | 6 | Compatibility read; its response is still a complete state envelope (the GUI no longer chains it after a snapshot) |
| `SERVICE_CMD_WRITE_LOG_SNAPSHOT` | 7 | Write log snapshot to file |
| `SERVICE_CMD_WRITE_JSON_SNAPSHOT` | 8 | Write JSON snapshot to file |
| `SERVICE_CMD_WRITE_PROBE_REPORT` | 9 | Write probe report to file |
| `SERVICE_CMD_LOGON_HANDOFF` | 10 | Settings-free authenticated scheduled-task notification; service derives caller session/config/profile |
| `SERVICE_CMD_GET_OPERATION_RESULT` | 11 | Read-only lookup for a mutation result after timeout/disconnect |

The service retains the latest 16 mutation outcomes. Duplicate APPLY/RESET
requests with the same operation ID return the retained state and never execute
the backend write again. The latest correlation is also persisted in a
protected sidecar; an operation that was in progress at service termination is
restored as `OUTCOME_UNKNOWN`. Active desired state schema v5 remains backward
compatible with v4 records.

## Service lifecycle

- Installed service binaries are registered adjacent to the running GUI/service directory. `ensure_secure_service_binary_path()` resolves the current executable directory, stages/copies `greencurve-service.exe` there when needed, hardens and verifies the containing directory and service binary DACLs, then registers the SCM absolute path to that adjacent binary.
- **Recommended deployment:** an all-users admin-controlled directory such as `%ProgramFiles%\greencurve`. This keeps the GUI and service side by side while letting any user launch the GUI and preventing non-admins from replacing the SYSTEM service binary after install hardening.
- **User-profile launch warning:** if the GUI is launched from inside a user profile directory (e.g. `C:\Users\<admin>\...`), the GUI status label warns that other users, including restricted/standard accounts, may be unable to read/execute that GUI binary. Service installation is not blocked (portable mode is preserved), but the adjacent service directory/binary are still hardened; copying the pair into a user-private location remains the user's deployment responsibility.
- Registered with Windows SCM as a machine-wide service
- Service binary is staged via temp file + rename and both the containing directory and binary DACLs are hardened and verified before SCM registration.
- When service is not installed/stopped/unresponsive, live controls are disabled in the GUI
- GUI checks service status on startup and periodically
- Protocol version changes intentionally mark older running services as unavailable. This prevents a stale installed service binary from silently accepting newer GUI requests with older apply behavior.
- GUI ping verifies the service-reported app version and IPC protocol match the GUI binary. Build-number drift with the same version/protocol is accepted and logged as compatible, so replacing binaries and restarting the already-installed service does not force a reinstall checkbox roundtrip.
- The pipe server thread is created with **1 MB reserved stack** (`CreateThread(..., 1024 * 1024, ..., STACK_SIZE_PARAM_IS_A_RESERVATION, ...)`) — 128 KB was insufficient and caused a stack overflow inside `nvmlInit_v2()` when initializing NVML during SNAPSHOT processing.
- Transport I/O runs on a bounded worker pool, but **command execution is strictly serialized** under `g_serviceDispatchLock` (`main_service_pipe.cpp`), so every request's turnaround includes whatever command was already dispatching. Read handlers additionally take `g_serviceRuntimeLock` via `try_lock_service_runtime(SERVICE_STATE_READ_RUNTIME_LOCK_WAIT_MS)` and serve cached `g_serviceControlState` when that wait expires, so a serialized lifecycle write cannot starve them into "service needs repair". The lock helpers live in `main_service_runtime_identity.cpp`. Since 2026-12-24 the lock records its holder (`service_runtime_lock_holder.h`: name, thread id, acquisition tick, published by the outermost acquisition and cleared by the final release while the mutex is still owned; read lock-free under a sequence counter), so an expired read and the wedge watchdog log who held it instead of assuming a recovery reapply. Thread entry points name themselves; `lock_service_runtime_as()` names one acquisition; pipe requests hold it under their command's name. See debug-tools.md, "Runtime lock holder". Only the owner touches the owner/depth/holder bookkeeping: a rejected acquisition after poison no longer zeroes it (that let a wedged holder that came back fail its own release as unbalanced, latch a lockout and exit with the wrong code under a controlled restart), and the abandoned-mutex path clears it before releasing (gate `_check_runtime_lock_bookkeeping()` in `tools/crash_artifacts.py`).
- **F-PIPE-DEADLINE — the client deadline is derived from the service's own bound, never picked.** `source/service_request_deadline_policy.h` is the single place both halves read: the runtime-lock wait (250 ms), the telemetry refresh budget (750 ms), the snapshot refresh budget (2500 ms), the dispatch-serialization budget (the slowest read handler, 2750 ms), and the response framing budget (250 ms). Derived: telemetry response deadline 4000 ms, snapshot 5750 ms; `static_assert`s keep each deadline strictly above the corresponding server budget and above the 500/2000 ms literals it replaced. A deadline expiry therefore means the service really did miss its own contract.
- **The mutation lane joined the contract on 2026-09-12** (found while auditing the Linux transport). `SERVICE_APPLY_HANDLER_BUDGET_MS` (20000 ms) moved into the same header from `main.cpp`, because a second deadline depends on it: `service_operation_recovery_response_timeout_ms()`. `SERVICE_CMD_GET_OPERATION_RESULT` — the query that recovers a mutation whose response was lost — carried a hard-coded 5000 ms while the apply it recovers is allowed 20000. It is trivial to answer but shares the serialized dispatch lock with the mutation it asks about, so a still-running apply made it expire and the client reported "Operation … outcome is unknown … Do not retry it with a new operation ID" for a write that had **succeeded** — an answer that is both wrong and un-actionable. It is now derived as mutation budget + dispatch serialization + framing, under `static_assert`. `service_phase_remaining_ms()` is `constexpr` and shared with `linux_daemon_deadline_policy.h`.
- **Availability and turnaround are separate budgets.** `service_send_request_deadlines()` takes `{connectMs, responseMs, totalMs}`. The asynchronous coordinator uses `service_send_state_read_request()` (connect 2000 ms, response per the policy, no total cap), so time spent finding the service is not charged against the service's answer. Synchronous callers keep `service_send_request(..., timeoutMs, ...)`, which sets all three to one number — a total stall cap for a thread the user is waiting on. The pure rule is `service_phase_remaining_ms()`, asserted in the regression suite.
- **F-READ-MISS — a deadline expiry is not evidence the service is gone (2026-09-12).** `ServiceClientReachability` in the same header, recorded by `service_send_request_deadlines()` into a `ServiceClientSendOutcome` and consumed by `source/gui_service_stale_read.cpp`. An opened pipe instance means a service exists and accepted the connection; so does `ERROR_PIPE_BUSY` / `ERROR_SEM_TIMEOUT`, which mean the pipe object exists and every instance is in use — the exact Windows analogue of Linux's `EAGAIN` on a saturated backlog. Only `ERROR_FILE_NOT_FOUND` / `ERROR_PATH_NOT_FOUND` / `ERROR_ACCESS_DENIED` are definite answers meaning offline. `service_client_read_miss_preserves_presentation()` is the one rule; `gui_service_handle_read_miss()` is the one entry point the read completion may call. A stale read advances neither epoch, invalidates no live authority, does not disconnect the model, keeps the applied-profile identity, rebuilds nothing, and shows "Background service is busy; showing the last live GPU state." on the status line; `gui_service_note_read_answered()` clears it where the fresh values land. Only an unreachable pipe reaches `gui_service_handle_transport_failure()`. The Win32 error numbers are spelled as values in the policy header (so the contract compiles and is unit-tested on the Linux host) and pinned to `<winerror.h>` by a `static_assert` in `main_service_connection.cpp`. This exists because on 2026-09-12 a **19.078 second** telemetry handler (a C: volume stall, Windows Volsnap event 25) made a healthy service present as a lost connection — and because no deadline can be sized against an arbitrary OS stall, so the reaction has to be right independently of the budgets.
- **F-LOG-ASYNC — producing a diagnostic line must never touch the disk.** `debug_log()` used to perform the whole file write inline, on the caller's thread, and in the service that write is durable by construction (`FILE_FLAG_WRITE_THROUGH` plus `FlushFileBuffers()` after every single line). It is called from inside `service_handle_telemetry_request()`, which holds both the runtime lock and the serialized dispatch lock, so a stalled volume could stop the service answering anything at all — which is what the 19 s incident above actually was (`lockWaitMs=0` proves the runtime lock was uncontended; log lines from two different service threads, one of them the GPU-free main loop, were appended ~19 s after their timestamps). `source/debug_log_queue_policy.h` (pure) and `source/main_debug_log_writer.cpp` (the ring plus one writer thread) make producing a line a bounded memcpy into a 512 KiB byte ring and a `SetEvent`. Two locks, one-way order: the ring lock is held for a memcpy and never across I/O; the file lock is held across I/O and a producer never takes it. Overflow **drops** and counts (a waiting producer would reintroduce the coupling), and the writer emits a marker naming the count. `head` is published with an interlocked store only after the payload lands, which is what lets `debug_log_drain_pending_for_crash()` walk the ring with no lock from the VEH/unhandled/fast-fail paths, so queued lines still reach the crash breadcrumb. The flush is now per drain batch, not per line.
- **A failed request is not identity evidence.** `service_client_tracked_instance_after_request()` leaves the tracked service instance untouched when a request goes unanswered; only a successful envelope changes it. A genuine service restart is still caught by the next successful envelope naming a different instance.
- Service uninstall (`cleanup_secure_service_binary_after_remove()`) does **not** delete the protected service binary from disk. It unregisters SCM (`DeleteService`) and reverts the protected binary and adjacent directory DACLs to inheritance so the payload can be managed manually afterward.
- **Uninstall GPU cleanup:** Before stopping the service during uninstall (`service_install_or_remove(false, ...)`, `source/main_service_install.cpp`), the GUI sends `SERVICE_CMD_RESET` via IPC to revert GPU offsets, power limit, fan, and locked clocks to driver defaults. This prevents an overclock from persisting after the service is removed. The reset is best-effort — skipped if the service is not running/responsive.
- After reboot, the service auto-starts from the SCM binary path before the user logs in. The pipe keeps the transition-safe SYSTEM/Administrators/Authenticated-Users ACL; active-session authorization happens at dispatch using the captured connection token.
- **Startup is not an apply event:** installing, repairing, starting, or ordinarily restarting the service is strictly non-mutating. A snapshot is intent, not authorization; an unexpected termination, Task Manager kill, power loss, stale snapshot, or SCM failure-action restart cannot replay it. Fast Startup and autologon use the authenticated scheduled-task handoff, not a boot/start inference. The obsolete boot-reconcile markers are removed.
- **Controlled driver-recovery restart:** only the nonce-bound `--recovery-restart-helper` protocol may carry recovery intent across a service-process boundary. The old process publishes `SERVICE_STOP_PENDING`, exits with the dedicated code, and leaves final `SERVICE_STOPPED` publication to SCM after dispatcher teardown. The helper then starts the service with `--controlled-recovery <nonce>`. Its SCM stop wait accepts `SERVICE_STOP_PENDING` without trusting that state's API-documented unreliable process ID, while all other non-stopped states must still identify the pinned old generation. Before `RUNNING`, the new process validates nonce, protected snapshot, previous process identity, freshness, and SCM start reason. Missing, stale, corrupt, or mismatched state fails closed.
- **Readiness ordering:** the service registers a DXGI adapter-set event before its long-lived lifecycle worker reports ready, and reports `RUNNING` only after that worker, selected-adapter PnP registration attempt, and pipe listener are ready. Configuration Manager `STARTED` can precede NVAPI availability; the same worker therefore waits indefinitely for a later DXGI user-mode adapter change and retries still-pending intent without polling, sleeps, timers, or a per-event thread. Failure to create the worker or required listener/notification infrastructure fails startup closed; unavailable DXGI registration is logged while PnP/client readiness remains active. Control handlers coalesce state and signal the worker. Unexpected later worker death latches automatic restore off and stops the process; an SCM availability restart has no nonce and remains non-mutating.

## Logon behavior

- Per-user handoff tasks registered with `Green Curve Startup - ` prefix.
  Every `--logon-start` process sends the settings-free authenticated handoff
  and exits. The service resolves the authenticated caller session and is the
  sole automatic writer; see [automatic restore policy](auto-restore-policy.md).
- **Tray residency is independent:** `[startup] start_program_on_logon` controls
  a per-user `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` value whose
  action is `--tray-start --config ...`. The scheduled handoff process never
  enters GUI/single-instance handling, so Task Scheduler's `PT3M` limit cannot
  kill the resident tray process. A stale Run value also checks the config and
  exits when the preference has been disabled.
- Configs remain per-user even though GPU state is machine-global
- GUI/service INI access is serialized by the config transaction lock
  (`source/config_storage_lock_win32.h`, 2026-12-24), built on the private
  namespaces of `service_private_lock_win32.h`. The **account lock** is one per
  account, bound to the account's SID: only that account's processes, or the
  service impersonating it (the boundary is checked against the impersonation
  token), can create it, and only the account and LocalSystem may open it
  (medium label). The **machine lock** is bound to Administrators and grants
  Administrators and LocalSystem (LocalSystem named itself in the DACL and the
  owner check; creating the namespace relies on the LocalSystem token's enabled
  Administrators group, and a token without it is logged once): LocalSystem
  and elevated administrators take it, so their writes to the machine-wide bank
  serialize; unelevated processes only read the bank. Every non-LocalSystem
  process takes its account lock (and, if elevated, the machine lock) after
  `g_configLock`; the service takes `g_configLock` and the machine lock. The
  logon transaction takes the signed-in account's lock first, through
  `enter_config_storage_lock_for_account()` (impersonating the session token,
  refused inside a transaction or on an impersonating thread), then the
  ordinary lock. Every wait is bounded (5 s), the service's account wait is
  also ended by service stop. A timeout keeps the logon intent pending and
  hands the busy lock to the lifecycle worker (`ConfigLockWaiter`,
  `g_serviceBusyConfigLock`), whose wait set then includes that mutex: when it
  is free the worker releases it at once and retries. No timer, no poll, and no
  dependence on a later file change. The service opens its own lock handles at startup
  (`config_storage_lock_prepare()`), before any thread impersonates a client.
  The service's other reads of the signed-in account's file (debug settings,
  profile-source labels) take only the machine lock and
  `g_configLock`. **The service never writes an account's `config.ini`**: it
  shares no lock with that account's unelevated GUI, which rewrites the whole
  file. Its two records about the GPU, `[runtime]` (last applied selective
  offset) and `[vf_tail_floor]`, live in `gpu-records.ini` in the service data
  folder (`gpu_record_store_policy.h`, `gpu_record_store.h`); a flatten depth an
  earlier build kept in `config.ini` is read once and left there. A GUI served by the
  service keeps none; a process that applies without the service uses its own
  `config.ini`. Setup/wait failure is fail-closed. Whole-file profile rewrites
  retain the lock through atomic rename and profile-API cache flush, so they
  cannot write back a stale logon selection. An unelevated process holds no
  lock against the shared bank's writers, so `load_profile_from_config()` reads
  a bank slot between two equal file identities and only once its publication
  is complete (`config_stable_read_policy.h`, `config_profile_shared_read.h`);
  a bank that keeps changing for 16 passes is reported, never half-read. Tests
  `15100-15118`.
- **Shared "all users" default**: an admin shares a profile (settings, stable
  GPU binding, and default) via the **"Share with all users"** checkbox; it is
  stored in the `%ProgramData%\Green Curve\shared-profiles.ini` bank. If a
  logged-on user has no per-user `logon_slot`, the service applies the shared
  default for that session even when the account has no config file yet. See
  [config-profiles](config-profiles.md) "Sharing profiles with all users".
- **Per-user shared-logon choice (`[profiles] logon_shared_slot`)**: any user (incl. restricted) can pick *which* admin-published shared profile auto-applies at their own logon via the unified **"Apply profile after user log in"** combo. Shared entries are tagged with `LOGON_COMBO_SHARED_FLAG`; choosing one sets `logon_shared_slot` and clears `logon_slot`. It records a *bank* slot, so every logon path resolves it to the admin's authoritative copy - the only logon apply that passes the shared-only policy for a restricted user.
- **Policy-aware logon resolution**: `service_resolve_session_config_context()`
  captures immutable identity/config paths and
  `service_load_logon_profile_from_context()` feeds the pure
  `resolve_logon_profile_source()` decision the session user's admin status and
  machine restriction policy. A restricted (policy && !admin) user gets only
  their published `logon_shared_slot` or the machine-wide shared default—never
  their per-user custom OC. GPU config is resolved after this choice: personal
  content uses the account's `[gpu]`, while bank content uses `[profileN_gpu]`.
  `service_lifecycle_revalidate_logon_context()` then
  checks the identity, selection, and target GPU again immediately before the
  sole write.
- **Active-user session router** (`main_service_sessions.cpp`): only the currently active interactive session drives the GPU. Login identity is `{WTS session id, user SID, TokenStatistics.AuthenticationId}`. WTS logon and task handoff for that tuple coalesce to one pending apply; logoff cancels it and clears debounce state, so a reused session number and the same SID with a new authentication LUID still count as a new login. A service start while a user is already logged in is not a synthetic logon. Each session change also signals pipe/lifecycle readiness; authorization remains server-side.
- **Long-lived lifecycle worker:** control handlers only coalesce generations and signal an event. Prerequisite intent remains pending until success, logoff/identity supersession, explicit Apply/Reset, lockout, or service stop, even when GPU re-enable is delayed by minutes or hours. It retries identity/config/PnP/DXGI readiness, never a hardware write. Runtime probes and final applies serialize under `g_serviceRuntimeLock`, with identity and selected GPU revalidated immediately before mutation.
- **Per-user logon task scoped to the requesting user:** `--for-user` / `set_forced_startup_user_sam()` stamp the requesting user into task name/UserId/Principal rather than the approving admin. The canonical task is immediate, `LeastPrivilege`, has a three-minute execution limit, and no scheduler repeat-on-failure. It waits for service `RUNNING` with SCM status notifications (at most 120 seconds), sends the handoff, and exits. A valid delay, `HighestAvailable`, old `PT0S`, or omitted safe schema default is compatible legacy state and remains functional while normalization is best-effort. Disabled/wrong-user/stale-action, extra-trigger/action, battery/idle/network-gated, repetition/restart, too-short/unknown execution-limit, and unsafe multiple-instance definitions are broken and require repair. Saving a logon-profile choice is independent of task synchronization, so repair failure warns about degraded redundancy without rolling back the choice.

## Security

- Service pipe SDDL is `SERVICE_PIPE_SDDL` in `source/service_pipe_access.h`, `D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0012018b;;;AU)`: SYSTEM + Administrators full; Authenticated Users `FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES` (connect, exchange messages, set message read mode) but not `FILE_CREATE_PIPE_INSTANCE`, which `GENERIC_WRITE` maps to on a pipe, so only privileged processes can add a server instance. Clients open with `SERVICE_PIPE_CLIENT_ACCESS` (a `GENERIC_WRITE` request is refused by this ACL; an update closes and relaunches the GUI, so old and new halves do not meet). Plus `PIPE_REJECT_REMOTE_CLIENTS` (no network). Native fixture case 740-746 in `tests/windows_pipe_regression.cpp` (2026-12-24).
- **F-SEC-3 ("only the active interactive session may drive GPU OC/RESET") is enforced SERVER-SIDE**, not by the pipe ACL: `get_pipe_client_identity()` impersonates the exact connected client, opens and duplicates its thread token, immediately reverts, and derives SID, session, authentication LUID, groups/admin membership, and integrity level from that stable token. `GetNamedPipeClientProcessId` provides the pre-read availability hint and diagnostic correlation, never command authorization; a payload PID mismatch is rejected. Control and file-output requests require medium-or-higher integrity in addition to the active-session/admin policy. Impersonation is RAII-guarded and every path reverts.
- `source/service_client_impersonation.h` owns file-command impersonation.
  Failed identity restoration terminates the process with
  `ERROR_CANNOT_IMPERSONATE`, followed by a non-returning fallback if process
  termination itself returns. The diagnostic records only the numeric error.
  `tests/debug_log_identity_tests.cpp` executes successful, refused and inactive
  scopes and checks the fatal path in a bounded child process (2026-10-27).
- **Authorization tier follows a command's SCOPE (F-03-002).** APPLY and RESET are per-SESSION hardware intent owned by the person at the console, so they require medium integrity plus the active session. `SERVICE_CMD_SET_UPDATE_POLICY` is not session-scoped: it persists a MACHINE-WIDE setting (whether the LocalSystem service checks for updates, and how often), so it requires local Administrators membership on top of that.
  The mapping lives in `source/service_command_authority_policy.h` as a pure, exhaustive table with three tiers — `READ` (answers from published state), `CONTROL` (medium integrity + active session), `MACHINE_ADMIN` (`CONTROL` + local Administrators membership) — consulted by `service_command_authority_reject_reason()`. A table rather than an inline condition because the tier is a property of the command's scope: an inline `if` has nowhere to record which scope a command belongs to. An unknown command number returns `MACHINE_ADMIN`, so a protocol addition that forgets the table fails closed. Every command's tier is asserted on both hosts (assertions 5259-5269); the wiring is pinned by `security_gates.check_service_command_authority_gates()`.
  `MACHINE_ADMIN` is **group membership, not elevation** (`token_is_local_admin()`, the same predicate `service_apply_shared_only_policy()` already trusts): the update-policy checkbox lives in the ordinary non-elevated GUI, so requiring elevation would break a working feature for the administrators who should own the setting, while requiring membership still excludes standard users. `CHECK_FOR_UPDATE` and `INSTALL_UPDATE` deliberately stay at `CONTROL` — neither persists a setting, and `INSTALL_UPDATE`'s `userConsented` property depends on it being reachable from a client request.
  Rejected callers receive status/message metadata only; `populate_service_state_response()` is gated on completion of those checks — and since 2026-08-29 the update-state envelope is stamped inside the same gate (`check_update_envelope_is_authorized_only()` in `tools/update_gates.py`), so an unauthorized caller cannot read the machine's update posture either.
  - **Rejected active-session ACL design (2026-08-22):** deriving/recycling an exact user SID still creates transition races for scheduled logon handoffs, and moving identity resolution before the first pipe read causes `ERROR_CANNOT_IMPERSONATE`. Keep authorization after the complete read; if pre-read availability hardening returns, it must use a mechanism that does not depend on resolving the caller before reading.
- **Shared-only policy (F-15-014):** an admin can restrict non-admin users to admin-published shared profiles only. Enforced **server-side** in both the interactive APPLY policy (`main_service_request_policy.cpp`) and service-side logon resolution (`service_load_logon_profile_from_context()` via `resolve_logon_profile_source()`). File permissions on the GUI binary are not a boundary—any active-session client can reach the service—so the service loads its own protected shared-bank settings **and GPU target** and rejects arbitrary non-admin settings/targets. Legacy bank slots without a GPU section are safe only on a proven single-adapter system. See [config-profiles](config-profiles.md) "Shared-only policy".
- GUI clients validate the connected named-pipe server PID against the SCM `GreenCurveService` process before trusting responses. The client opens the server process and verifies its executable path matches the SCM-registered service binary path (`get_process_image_path()` + `_wcsicmp()` against `get_service_binary_path_from_scm()`). When the unelevated GUI cannot query the service PID's image path (access denied), it falls back to the SCM binary path via `QueryServiceConfigW` with `SERVICE_QUERY_CONFIG` access.
- The service creates its pipe with first-instance and local-client protection where supported.
- The service now fails closed if the restricted pipe ACL cannot be built or returns no descriptor. It logs the failure and defers pipe creation instead of creating a default-DACL service pipe.
- The service also fails closed during startup if the pipe server thread cannot be created; it stops any fan runtime, releases service events, marks the service stopped, and returns.
- `CancelIoEx` used for stalled pipe operations; all cancelled overlapped operations are joined via `GetOverlappedResult(pipe, &ov, &cancelled, TRUE)` before stack-allocated `OVERLAPPED` and event storage leave scope to prevent kernel use-after-free stack corruption.
- Client IPC checks `SetNamedPipeHandleState`, validates response magic/version before using response payloads, NUL-terminates response text fields defensively, and summarizes connect retries to avoid log floods while the service pipe is not yet available.
- Elevated helper process waits are bounded (not infinite)
- Snapshot/probe capture happens as LocalSystem, but destination validation and every filesystem mutation run while impersonating the authenticated caller. The safe writer opens the parent with `FILE_FLAG_OPEN_REPARSE_POINT` and `FILE_SHARE_READ | FILE_SHARE_WRITE` (omitting `FILE_SHARE_DELETE` to pin the directory against rename/delete TOCTOU races during the transaction), compares canonical UTF-16 final paths with ordinal case-insensitive semantics, creates a BCrypt-CSPRNG same-directory `CREATE_NEW` temp file without delete sharing, validates the handle/final path, atomically renames, and verifies the result. A junction swap therefore cannot turn the operation into a SYSTEM write outside the caller-authorized tree.
- **Unicode filesystem boundary:** internal paths remain UTF-8. `win32_utf8_paths.h` performs strict `MB_ERR_INVALID_CHARS` UTF-8→UTF-16 conversion and wraps filesystem, directory, canonicalization/final-path, module/system path, INI/profile, enumeration, and file-open APIs. Conversion failures log the operation and Win32 error without logging the sensitive path. Existing path-size limits remain intentional; this does not claim partial long-path support.
- **Service-binary EoP hardening (F-SEC-1):** the SCM registers the service by absolute path. On install, `ensure_secure_service_binary_path()` uses the current executable directory as the adjacent service directory, applies and verifies protected DACLs on the directory and binary (SYSTEM + Administrators Full, BUILTIN\Users Read+Execute, inheritance disabled), and **fails closed** if hardening or verification fails. This preserves side-by-side GUI/service layout without registering an unprotected user-writable SYSTEM service binary. On uninstall, `cleanup_secure_service_binary_after_remove()` uses the SCM-registered path captured before `DeleteService` and reverts the protected binary and directory DACLs to inherited ACLs so the unregistered payload can be managed normally. Helpers live in `source/service_acl.cpp` (unit-tested). **Location policy (2026-09-22):** "under Program Files" is no longer a gate — `service_path_chain_policy.h` / `service_path_chain.cpp` prove the actual property per path component (admin-owned, non-reparse, no non-admin substitution rights anywhere in the parent chain), and the administrator acknowledges anything weaker; see `installer.md` "Where may it be installed?". A filesystem without persistent ACLs (FAT/exFAT) skips hardening as a loud, acknowledged capability gap instead of failing mysteriously.
- **Shared-bank config DACL (F-SEC-6):** the shared bank (`%ProgramData%\Green Curve\shared-profiles.ini`) and its directory get a protected DACL (`SYSTEM` + `Administrators`: Full, `BUILTIN\Users`: Read / Read+Execute) so unelevated GUIs can read and display/load the shared profiles but cannot modify them, and a non-admin cannot plant/delete files in the bank directory (`apply_protected_machine_config_dacl` / `apply_protected_machine_config_dir_dacl`). Admin-only writes are also enforced by explicit `is_elevated()` checks in every writer. Publish, clear, default-slot, policy, and migration writes now fail closed if the DACL cannot be applied and verified.
- **Service-owned cross-process locks (2026-12-24):** the automatic-restore lockout lock and the recovery-ledger lock, shared by the service and its controlled-restart helper, live in a private object namespace whose boundary descriptor holds the LocalSystem SID (`source/service_private_lock_win32.h`, service wrapper `main_service_private_lock.cpp`). Windows creates such a namespace only for a token that holds every boundary SID, so its names exist only as LocalSystem made them; each process keeps its namespace handle for its lifetime. Lock objects get `D:P(A;;GA;;;SY)`. Before the first wait the owner and every allow ACE must be LocalSystem or Administrators, otherwise the object is closed and refused. Waits are bounded (30 s). A refusal, setup failure or expired bound fails closed: the lockout read reports a lockout, the ledger reports the spam threshold. Diagnostics (rate-limited): `service private lock: namespace created|opened ...`, `service private lock: <lock> <status> (step=... error=...); failing closed`. Tests `15010-15020`; gate `_check_service_private_locks()` in `tools/crash_artifacts.py`, which also refuses any new `Global\`/`Local\` object name in `source/`.
- **DLL-search hardening (F-SEC-2):** `initialize_process_mitigations()` (`process_hardening.cpp`) calls `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS)` + `SetDllDirectoryW(L"")` before any runtime `LoadLibrary`, blocking DLL planting of non-KnownDLLs (e.g. `dbghelp.dll`, `version.dll`).
- **IPC trust boundary (F-SEC-4):** `validate_desired_settings_for_ipc()` clamps every numeric field reachable from an Authenticated-User request — including `lockCi`, `gpuOffsetExcludeLowCount`, `fanMode`, and the embedded fan curve — before the service applies it. Wire booleans are fixed-width `gc_bool8`; request/response validators canonicalize them to `0/1` before privileged logic or GUI adoption.
- **GPU target/recovery identity:** APPLY/RESET requests validate the requested GPU index and PCI identity against the live adapter list before mutating service-global selection. Controlled-recovery snapshots persist both desired settings and target `GpuAdapterInfo`; old snapshots without identity are cleared, and a validated controlled restore skips rather than targeting a different adapter. Ordinary startup never consumes the snapshot.
- **Single-owner GPU retarget guard (2026-11-19):** the service holds one active intent bound to `g_serviceActiveDesiredGpu` and one runtime target (`g_app.selectedGpu`, its NVML device, the fan runtime). Before `service_prepare_requested_gpu()` (Apply, Reset, reviewed Apply, shared-binding Apply) or `service_lifecycle_select_context_gpu()` (logon) moves that runtime, `service_intent_owner_permits_target()` (`main_service_intent_owner.cpp`) applies `gpu_intent_owner_policy.h`: while an intent is held, a retarget may go only to its owner. If either PCI location is missing on a multi-GPU system, the base identity must be unique in a fully identified live inventory. A Reset may release an owner that provably left the adapter list; an Apply may not, because the non-replacing merge would inherit the owner's fields. Requests that keep the current target are never refused; one whose current target is not the owner logs `service gpu owner: ... keeps current target ... which is not the intent owner` once per picture. A refused logon finishes as `SERVICE_LIFECYCLE_RESULT_FAILED` without a write, and the worker does not retry it. Before the fix, a retarget left the owner's clocks and manual fan duty untracked. Its remaining fields were merged into the new GPU's intent, and the fan curve followed the new NVML device. Diagnostics: `service gpu owner: <origin> refused verdict=...`, `... releases the intent of absent owner ...`, `lifecycle logon: configured GPU refused without hardware mutation ...`. Linux's equivalent is `linux_gpu_switch_preserves_active_intent()`.
- **Client/service GPU selection agreement (2026-11-19, updated 2026-11-20, `gpu_selection_sync_policy.h`):** a GUI full state read carries `targetGpu` (`g_guiFullSyncTarget` in `gui_mutation_worker.cpp`, owned by `gui_gpu_selection_sync.cpp`). The CLI sends one synchronous targeted snapshot (`validate_configured_gpu_selection_for_cli()`).
  - `service_snapshot_select_requested_gpu()` switches under the runtime lock through `service_prepare_requested_gpu(request, false, ...)`, so the retarget guard applies. A request for the shown GPU is a no-op. If `hardware_initialize()` fails or identity mismatches during a switch, `service_prepare_requested_gpu()` restores and re-initializes the previous GPU selection instead of leaving the service stuck on the failed adapter. (`main_service_path_containment.h` holds the canonical write-path containment helpers split out of `main_service_request_policy.cpp`.)
  - The switch is refused for a non-admin caller under the shared-only policy (or while that policy is unreadable), and during an update install, NVML crash recovery or controlled restart (using shared `GPU_SELECTION_BUSY_MESSAGE` / `GPU_SELECTION_TRANSITION_MESSAGE`). A refusal keeps the current GPU, and the snapshot message carries the reason.
  - A selector choice is saved to `[gpu]` only once a READY snapshot shows that GPU. A refused choice puts the selector back and says why, and while the shown GPU holds the active intent the GUI refuses the choice up front. `gpu_selector_combo_enabled()` keeps the selector usable in `DEGRADED`/`DEVICE_MISSING` states so a failed card cannot trap the user, and non-READY terminal completions clear pending choice/reconciliation state.
  - After a READY full sync, a saved GPU that is not shown is requested once per `GpuSelectionAttemptKey` (service instance, GPU generation, intent present, target), so a refusal cannot loop full syncs. Transient busy/transition deferrals (`gpu_selection_refusal_is_transient()`) do not latch `g_guiSelectionLastRefused`, allowing reconciliation to retry once the busy state clears. `gui_mutation_advance_gpu_epoch(..., queueFullSync)` and `apply_service_snapshot_to_app(..., fromFullSync)` avoid queuing duplicate full syncs during selector/saved-GPU switches (`tests/gpu_selection_sync_tests.cpp` `7100-7101`).
  - `validate_configured_gpu_selection_for_client()` refuses when the saved GPU is not the shown one on a multi-adapter system. That blocks Save, publication, auto-profile, app-start, settings transfer and capture until the two agree. The app-start profile defers instead while `gui_gpu_selection_switch_expected()` (a choice or saved-selection request is pending or about to be sent), because app-start is evaluated in the same completion just before the reconcile hook runs.
  - Diagnostics: `service snapshot: requested GPU ... not selected/selected/deferred`, `service gpu target: reverted to previous nvapi=...`, `gpu selection: selector chose ... verdict=`, `... chosen nvapi=... refused`, `... saved nvapi=... differs/refused/stays unshown`, `... transient deferral`, `... client validation refused`, `... CLI could not show saved nvapi=`.

## GUI repaint robustness

- `GuiServiceModel` is the only live presentation authority. Its pure reducer
  exposes `DISCONNECTED`, `SYNCING`, `DEVICE_MISSING`, `RECOVERING`, `DEGRADED`,
  and `READY`; status text, tray claims, action enablement, and paint behavior
  derive from that one state. Results are accepted only for the current
  connection epoch and monotonically valid instance/generation/revision. A
  service-instance or GPU-generation transition discards live authority before
  any new payload is rendered; retired and out-of-order completions are logged.
- The background coordinator owns all runtime pipe/SCM access. It coalesces
  full syncs, drops telemetry behind a full sync or write, preserves one active
  write, gives Reset precedence, and keeps only the latest pending Apply within
  one GPU epoch. Interactive Apply/Reset is stamped with service instance, GPU
  generation, topology, and exact GPU identity, then the service checks those
  preconditions both before and after acquiring the runtime lock. All transport
  functions return typed immutable data and never mutate `g_app` or HWNDs.
  Stable telemetry adoption is data-only: it updates live fan/tray state but
  does not suspend redraw, rewrite edit HWNDs, or repaint the parent/control
  tree. Authority, active-intent, topology, or forced-refresh changes promote
  the response to one redraw-suppressed full render transaction. Fan combo,
  edit/button text, and enablement setters are individually change-gated.
- Periodic reconnect/backstop probes enqueue a full state request without
  entering `SYNCING`. Repeated identical disconnected results are presentation-
  inert; the GUI renders a failure only when phase, discarded live authority,
  visible service state, or displayed error changes. Manual Refresh queues a
  presentation-preserving full sync from a READY model
  (`gui_service_resync_policy.h`) and enters `SYNCING` only when it cannot;
  tray reopen retains a coherent cached frame while an asynchronous telemetry
  response checks for service/GPU/topology drift.
- **Activation re-read (2026-11-19).** Clock settings another tool changes are
  invisible to the service until something reads them: its fan worker polls
  only fans and temperature, and a full VF/offset read costs it tens of ms
  (93 ms measured on a 5070) under the serialized hardware lock. On
  `WM_ACTIVATEAPP` (the window becoming the foreground application) the GUI
  queues the same presentation-preserving full sync Refresh uses, without its
  status line (`gui_activation_resync.cpp`, decision in
  `gui_activation_resync_policy.h`). It skips when not a service client,
  hidden to the tray or minimized, a modal dialog is up, not READY with live
  authority, the worker already holds a write/sync/capture/service
  change/transfer (`gui_service_io_work_outstanding()`), a detached draft is
  preserved, or the previous activation read is under 2 s old. Invariant:
  event-driven only, no timer; a game in the foreground never triggers it.
  Diagnostics: `GUI activation resync: window activated; ...` per read and
  change-gated `GUI activation resync: skip-...` lines. Coverage 12386-12397
  plus `check_manual_refresh_preserves_presentation()`.
- Selected-device PnP notifications in the GUI are presentation invalidation
  cues only. Exact removal/arrival immediately enters a neutral state, retires
  pending mutations and GDI surfaces, and enqueues one full sync; the service
  remains the only hardware owner. A newer same-instance GPU generation is
  required only when the cue actually retires an accepted READY authority. A
  late `DEVICEINSTANCESTARTED` cue received after a fresh service instance was
  already accepted in RECOVERING cannot demand generation 2 from that new
  instance's valid generation 1. Shell callback handling follows the
  successfully negotiated notification version, and repeated open
  notifications are idempotent, so one click cannot restart the reconnect/GDI
  transaction multiple times. Duplicate tray-autostart processes leave an
  already-resident hidden window hidden. The resident window also stores an
  explicit tray-hidden intent: display-driver reconstruction cannot satisfy an
  unsolicited top-level show request while it is set. The GUI rejects
  `SWP_SHOWWINDOW` before visibility changes, checks the visible-state
  postcondition on every main-window message for reconstruction paths without
  that flag, and uses a reentrancy-guarded `SW_HIDE` correction. Display/device/
  PnP events also reassert hidden state. An explicit tray click/menu command or
  foreground duplicate launch clears the intent before showing the window.
- `GuiDraft` owns editor text/curve values independently of live state and is
  keyed by stable GPU identity plus the complete topology signature. Dirty
  drafts survive hide/show, transport failure, service restart, and same-GPU
  recovery. They reattach only on an exact identity/topology match; otherwise
  they remain visibly detached and Apply is blocked until the original GPU is
  selected or the draft is discarded. Clean drafts rebase from the next
  accepted `READY` state. A sparse desired/profile overlay loaded before the
  first `READY` state is retained separately, rebased onto that coherent live
  baseline, and only then attached to the accepted GPU/topology; omitted fields
  therefore cannot turn into empty/default editor values. Graph paint consumes
  the model/draft snapshot and never scrapes HWND text. Accepted READY state is
  projected under one programmatic-edit guard, so nested native-control
  notifications cannot convert a clean authoritative projection into a false
  dirty draft. A changed authority with no active desired intent clears the
  clean active projection, rebases from live controls, and reports the no-intent
  state explicitly.
- Reconnect phases render a neutral overlay and tray presentation, disable live
  actions, and label a retained dirty editor as an unsaved preserved draft.
  One accepted state is applied as one render transaction. Full topology
  comparison includes every `visibleMap` entry; a valid `READY` change rebuilds
  dynamic controls under a visibility-neutral transaction. That transaction
  never redraw-toggles the top-level window: `WM_SETREDRAW` is implemented by
  clearing/setting `WS_VISIBLE`, which the shell reads as hide/show, so the old
  pair both resurrected a tray-hidden owner and removed an open window from the
  taskbar list for the length of the projection. Painting is suppressed
  internally (`g_guiTopLevelRedrawDepth`, honoured by `WM_PAINT`,
  `WM_ERASEBKGND`, and `invalidate_main_window()`) and one settled redraw is
  issued while initially visible; a tray-hidden owner receives deferred
  parent/child invalidation for its next explicit show.
- A manual Refresh is a re-read, not a reconnect: `gui_service_request_resync()`
  keeps the whole presentation when the model is READY with live authority and
  the read names the same GPU/service, and lets the completion paths transition
  if the answer really is "no longer READY".
- GDI resources are treated as disposable across display/device composition
  changes. The retained full-client surface is a top-down 32-bit
  `CreateDIBSection(nullptr, ...)` backed by process-owned system memory, never
  `CreateCompatibleBitmap`. Selected-GPU PnP, tray reopen, `WM_DISPLAYCHANGE`,
  `WM_DWMCOMPOSITIONCHANGED`, and `DBT_DEVNODES_CHANGED` advance a GUI GDI
  generation and destroy the old surface. `SelectObject` and final `BitBlt` are
  checked; creation/selection failure draws directly to the paint DC, and a
  failed blit retires the surface without posting a repaint loop. Normal paint
  never clears the physical window before the completed DIB is blitted, and
  coherent redraws invalidate without `RDW_ERASE`/`RDW_FRAME` exposure.
- Service/share control projections compare text, check state, enablement, and
  visibility before invoking Win32 setters. They never force `UpdateWindow`,
  and service-state refresh does not refresh unrelated sharing controls. Fan
  telemetry uses the same idempotent projection rule for combo selection,
  fixed-percent text, curve-button text, and enablement.

## Owner-drawn checkboxes (lock "Lk" column + themed checkboxes)

All checkboxes are `"BUTTON"` controls with `BS_OWNERDRAW` and are painted from `WM_DRAWITEM`. Lock-input policy is split between the pure `lock_checkbox_policy.h`, the gesture/transition shard `ui_lock_checkbox.cpp`, and command routing in `ui_main_window.cpp`. Invariants:

- **Windows stores no check state for them.** `BM_GETCHECK` always answers `BST_UNCHECKED` and `BM_SETCHECK` is a no-op, so every tick is derived on each paint and a repaint gate may only compare against the value last *painted* — see F-CHECKBOX-PAINT in `windows-ui-layout.md`. `tools/ui_gates.py` forbids the call form (`BM_GETCHECK,` / `BM_SETCHECK,`) across every shard that touches these controls.
- **Shared anti-aliased checkmark.** Draw every tick through `draw_checkbox_tick_smooth()` (`ui_theme_button.cpp`), which uses GDI+ `GDP_SMOOTH_AA` with color `RGB(0xE8,0xF2,0xFF)` and a size-scaled pen. The per-row lock "Lk" checkboxes (`draw_lock_checkbox()` in `main_shell.cpp`) share this renderer for their FLATTEN tick — do **not** hand-roll a raw GDI `Polyline`/`LineTo` checkmark, which renders jagged and a different color than the themed checkboxes. (The tri-state lock checkbox also has a HARD `●` dot drawn with GDI `Ellipse`, which has no themed-checkbox counterpart.)
- **Only `BN_CLICKED` advances.** `BS_OWNERDRAW` buttons automatically emit `BN_DBLCLK`; `BN_SETFOCUS`/`BN_KILLFOCUS` require `BS_NOTIFY`, which these controls do not use. The old ID-only branch nevertheless accepted every notification code. `decide_lock_activation()` now rejects every non-`BN_CLICKED` notification, and the handler logs every code and decision before filtering.
- **One transition per armed gesture.** The checkbox subclass records mouse/Space press time, control index, and the complete lock-model stamp. The synchronous release-time `BN_CLICKED` can consume that gesture once. A duplicate command, wrong control, or model change between press and release is rejected and logged. This closes the startup/profile/service-sync case where a newly arrived FLATTEN state could otherwise make the user's apparent first click select HARD.
- **Double-click pair is inert after its first click.** `WM_LBUTTONDBLCLK` and its paired trailing `WM_LBUTTONUP` are suppressed. The ordinary first DOWN/UP remains one click; the OS-classified double-click half cannot become an unarmed click. Subclass installation failure is logged, while command-level notification filtering remains active.
- **No timing workaround.** Input correctness uses message identity, one-shot consumption, and exact state stamps—never sleeps, debounce windows, or polling delays. `BM_CLICK`/accessibility/dialog activation without a raw gesture remains supported as one unarmed `BN_CLICKED`.

## Diagnostics

- Session markers log app version, auto-incremented build number, and IPC protocol version for both GUI and service processes.
- Service ping logs exact identity matches, version mismatches, and compatible build-number drift separately.
- Service-state refresh stores the last ping failure reason so the GUI can show version/protocol mismatch details instead of a generic not-responding message.
- The GUI main window uses the ANSI Win32 path consistently for class registration, creation, single-instance lookup, and caption text. Keep this path consistent unless the whole top-level window procedure is migrated to Unicode.
- **GUI label/button literals must be ASCII-only.** Because window text goes through `CreateWindowExA`/`SetWindowTextA`/`DrawTextA`, a non-ASCII char in a displayed string renders as mojibake (e.g. `…` U+2026 → `â€¦`). Use `...`. A source check forbids the `…` char in `entry.cpp`/`config_profiles_ui.cpp` (F-15-013). `debug_log` strings may keep Unicode — they go to a UTF-8 log file, not a window.
- GPU selector changes, target mismatches, ordinal fallback, and unknown-family best-effort VF write status are logged for later diagnosis.
- Startup logs whether a controlled-recovery invocation was synchronously
  authorized. A no-snapshot, missing/wrong nonce, ordinary SCM, or unexpected-
  termination start is explicitly non-mutating. If GPU state changes near
  startup, look for validated controlled recovery, a later authenticated task/
  WTS lifecycle event, or an explicit client Apply/Reset; startup itself is not
  an explanation.
- The controlled restart helper initializes serialized diagnostics and installs
  the unhandled crash filter before internal dispatch. It deliberately avoids
  normal per-user service path initialization before its authorization
  handshake. A helper crash writes the same protected service breadcrumb and
  actionable minidump as a normal service crash.
- **Logon decisions are logged to the user's log.** After resolving an immutable
  session config context, the service honors that account's `[debug] enabled`
  setting and logs task/WTS coalescing, authentication LUID, prerequisite
  transitions, final identity/GPU validation, and terminal result to the user's
  `%LocalAppData%\Green Curve` log. Pre-login startup logging still belongs to
  the SYSTEM profile and must never synthesize a logon apply.
- Service/helper crash breadcrumbs and bounded actionable minidumps route through the SYSTEM-owned machine service data directory; GUI crash artifacts use the user's data directory, which is the directory holding that user's `config.ini`. Matching x64 PDBs and ARM64 DWARF debug images remain private under `dist/symbols` and are not packaged.

### Crash artifacts (F-CRASH, 2026-07-31)

`source/main_crash_artifacts.cpp` (split out of `main_diagnostics.cpp`, which
kept the debug log) owns every Windows crash path. Location and rotation are
decided by the pure, platform-neutral `source/crash_artifact_policy.h`, which
the regression harness asserts on either host.

- **Fail closed on location.** `crash_artifact_data_dir()` resolves the machine
  directory for the service/helper and the user's `config.ini` directory for the
  GUI, using environment variables only — no `SHGetKnownFolderPath`, which is COM
  and not callable from an exception filter. When the cached user directory was
  never resolved it re-derives it from `%LOCALAPPDATA%`. When nothing resolves it
  writes **nothing**. The old `"."` fallback is forbidden by a source gate: the
  working directory is `%SystemRoot%\System32` for a service and an arbitrary
  folder for a shell-launched GUI, so it scattered dumps where nobody looks and
  put SYSTEM dumps outside the admin-only directory. A machine-scope process that
  cannot resolve its machine directory loses the dump rather than borrowing the
  user's — that asymmetry is deliberate.
- **One minidump writer** (`write_crash_minidump`) for all four paths (unhandled
  exception, GPU-driver-DLL crash, VEH-recovered, fast-fail). There were three
  near-identical copies, which is how the VEH copy ended up on a different
  directory rule; a source gate pins the `MiniDumpWriteDump(` count at 1.
- **Fast-fail and stack-smash crashes now produce dumps.** `__fastfail`
  bypasses the vectored handler *and*
  `SetUnhandledExceptionFilter` by design, so those crashes used to leave
  nothing on disk at all.
  `source/fatal_dump_hook.h` is the seam: a null-by-default function pointer
  owned by `process_hardening.cpp` (also linked into the setup program, where a
  null hook keeps the old behaviour), invoked by `ssp_glue.cpp` *before* the
  uncatchable instruction. A CFG violation is a fast-fail raised by the OS
  validator in ntdll (the MinGW `cfg_glue.cpp` hook was never reached and was
  removed 2026-10-22; build.md "CFG on llvm-mingw x64"), so it is recorded by
  the WER LocalDumps backstop. `green_curve_report_fatal_dump()` synthesises an
  `EXCEPTION_RECORD` from a live `RtlCaptureContext`, so the dump opens in
  cdb/WinDbg normally and `.ecxr` lands on the detecting frame.
  `gc_invoke_fatal_dump_hook()` is **one-shot**, so a failure detected inside
  the reporter cannot recurse until the stack runs out.
  `__stack_chk_fail` reports through the same hook instead of relying on its
  `__debugbreak()` being caught, which stops working with a debugger attached.
- **Bounded on disk.** `rotate_crash_artifacts_for_process()` runs once per fresh
  process in the GUI *and* the service, keeping `GC_CRASH_ARTIFACT_MAX_KEEP` (10)
  of **each** prefix plus a 1 MiB cap on `greencurve_crash.txt`. Ordering uses
  the embedded `YYYYMMDD_HHMMSS_mmm` stamp, never the whole filename:
  `greencurve_crash_` sorts before `greencurve_veh_` for every possible date, so
  a whole-name sweep would delete the newest terminal crash dump and keep stale
  recovered ones forever. Only names this project formats are ever deleted.
- **Service dumps are announced, not moved (2026-10-21).** Service dumps stay
  in the admin-only machine directory (a SYSTEM dump can hold another
  account's data), which made them hard to find. Whenever the service
  resolves a user's paths (every service start for a session), it scans
  `greencurve_*.dmp` there and `WerDumps\*.dmp` with its own rights, then,
  under that user's token, writes `greencurve_service_crash_dumps.txt` in the
  user's Green Curve folder (newest five of each kind, totals, and the
  elevated PowerShell copy command), or removes it when no dumps are left. A
  failed scan leaves an existing notice alone. The opening describes diagnostic
  dumps and explains that a driver restart or installation can leave a dump
  even after successful recovery; existence alone does not prove a malfunction.
  All dump kinds remain listed: the scan has no evidence of recovery outcome
  and must not classify a dump as harmless from its name (2026-10-29).
  Sources:
  `crash_dump_notice_policy.h` (selection/text), `crash_dump_notice_win32.h`
  (scan, atomic write), `main_service_crash_notice.cpp` (identity glue,
  called from `resolve_service_user_data_paths()`). Log line:
  `crash dump notice: written|none (notice removed) serviceDumps= werDumps= ok= error=`.
  Tests 7140-7150 (`tests/crash_dump_notice_tests.cpp`, real scan/write in a
  `%TEMP%` scratch folder); gates in `tools/crash_artifacts.py` pin the
  scan-before-impersonation order and forbid copying dumps. The copy command
  goes to an ADMINISTRATOR but embeds folder names the user controls (profile,
  redirected known folder), so every path is a PowerShell single-quoted
  literal (nothing expands; `'` and U+2018..U+201B doubled) used only as a
  literal path (`Get-ChildItem -LiteralPath ... -Filter *.dmp`, never a
  wildcard source), and the command is all or nothing: if it does not fit the
  notice buffer it is replaced by a plain instruction, never cut off
  (2026-10-22, tests 7148-7149; verified end to end in pwsh with `$()`,
  backtick, quote and bracket folder names). Field note: WER
  LocalDumps wrote a service dump even with WER reporting disabled
  machine-wide (`...\Windows Error Reporting\Disabled=1`). The README advises
  keeping the WER service available at Manual startup and retaining the
  per-image LocalDumps registration; enabling reporting to Microsoft is not
  required. [Microsoft's LocalDumps documentation](https://learn.microsoft.com/en-us/windows/win32/wer/collecting-user-mode-dumps)
  confirms local collection is independent of reporting. Disabling the WER
  service itself has not been tested here. Not yet observed live: the notice
  after a real service crash. Notice wording last verified 2026-10-29.
- **The GUI no longer suppresses driver-DLL dumps.** It used to write only a
  breadcrumb for a crash inside `nvml`/`nvapi64`/`nvcuda`/`nvwgf2umx` to avoid
  filling the disk on every driver update. Rotation now bounds that
  structurally, and the suppressed dump was exactly the evidence needed to tell
  "the driver died under us" from "we passed the driver a handle we had already
  invalidated". The breadcrumb still records `gpuDriverDll=1`.
- **WER LocalDumps backstop (2026-10-17).** The hook above only covers fast-fails
  raised by OUR code. A `0xC0000409` raised elsewhere (ntdll's CFG dispatch, a
  CET shadow-stack mismatch, heap-corruption detection, `/GS` inside a GPU
  driver DLL) reaches no in-process handler; only WER sees it, and WER keeps
  nothing unless a `...\Windows Error Reporting\LocalDumps\<image>` key exists
  under HKLM. Observed once on 0.28: the service died with `0xC0000409` in
  ntdll during an NVIDIA driver reinstall and left no dump. Root cause found
  2026-10-21: the driver-fault VEH's instruction-pointer rewrite, refused under
  CET (`FAST_FAIL_SET_CONTEXT_DENIED`); see "VEH thread exit under CET" in
  [gpu-backend](gpu-backend.md).
  `service_install()` now registers keys for `greencurve-service.exe`
  (DumpFolder `...\systemprofile\AppData\Local\Green Curve\WerDumps`, inside
  the service's admin-only profile directory, created at install) and
  `greencurve.exe` (WER's per-user default folder): DumpCount 5, custom type
  with the same `CustomDumpFlags` as our own writer (a `static_assert` in
  `wer_local_dumps_win.h` pins that). Each key we write carries a
  `GreenCurveManaged` marker; an administrator's own key is never overwritten
  or deleted. Both `service_remove()` exits and setup's rollback of a first
  install remove ours. Ordinary crashes are not dumped twice: our filter
  returns `EXCEPTION_EXECUTE_HANDLER`, so WER is not engaged for them. Log
  lines: `service install|remove: WER LocalDumps <image> key=<state> action=
  status=`. Tests 6570-6582 (`tests/wer_local_dumps_tests.cpp`; registry half
  against scratch HKCU); gates in `tools/crash_artifacts.py`. Open: not yet
  observed catching a real fast-fail; WER's own folder and expansion behaviour
  is unverified here beyond the install log line.
- `install_crash_handlers(bool installVectoredNvmlRecovery)` is the single entry
  point used by all three process modes (GUI, service, restart helper) — they had
  drifted on which handlers they installed.

## Source of truth

- `source/service_protocol.h` and `source/service_operation_tracker.h`: protocol
  v16 atomic health/state envelope, compact capability/topology carriage, explicit scalar readback validity, mutation preconditions, commands/origins/profile/
  operation metadata, bounded deduplication, and request/response wire structs;
  `source/gpu_core.h` owns the shared
  GPU/settings data model and fixed-width aliases used by that protocol
- `source/main_service_state_envelope.cpp` and
  `source/main_service_snapshot_request.cpp`: immutable published service state,
  service/revision/GPU-generation identity, phase transitions, topology, and
  authoritative refresh
- `source/control_readback_policy.h`: pure protocol-v14 readback provenance —
  the `HardwareReadbackValidity` block carried in `AppData`, rollback
  invalidation, post-detection GPU offset provenance, and the all-fans-answered
  rule. Deliberately outside the ratcheted Windows shards so it is testable on
  either host; the shards only record facts and call in here.
- `source/gui_mutation_worker.cpp`, `source/gui_service_state.cpp`,
  `source/gui_service_model.h`, `source/gui_draft_policy.h`, and
  `source/gui_service_io_queue_policy.h`: sole runtime I/O coordinator, epoch
  reducer, independent draft, read/write queue policy, and main-thread adoption
- `source/gui_tray_visibility.cpp`, `source/gui_selected_gpu_pnp.cpp`,
  `source/gui_window_redraw.cpp`, `source/gui_window_redraw_policy.h`,
  `source/gui_process_cleanup.cpp`, `source/ui_main.cpp`, and
  `source/ui_main_window.cpp`: durable/reentrancy-safe tray residency,
  visibility-preserving coherent redraw transactions, presentation-only PnP,
  teardown safety, system-memory backbuffer generation, and reconnect rendering
- `source/service_health_probe_policy.h` and `source/main_fan_telemetry.cpp`:
  expected-busy health classification and mutation-aware telemetry polling
- `source/win32_utf8_paths.h`: strict UTF-8 path/profile Win32 boundary
- `source/service_lifecycle_policy.h`: pure intent-transition helpers, lifecycle
  reducer, and `{session,SID,authentication LUID}` identity
- `source/service_recovery_policy.h`: pure awake-proof and recovery-evidence decisions
- `source/startup_task_definition_policy.h`: testable task-definition classification contract
- `source/main_service_request_policy.cpp`, `source/main_service_pipe.cpp`, and
  `source/main_service_host.cpp`: request authorization, pipe command handling,
  SCM control/startup/shutdown, readiness ordering, and worker health monitoring
- `source/main_service_runtime_identity.cpp`,
  `source/main_service_fan_worker.cpp`, and
  `source/main_service_apply_runtime.cpp`: runtime lock/authentication, fan
  worker, and serialized apply/reset ownership updates
- `source/main_service_sessions.cpp`: immutable session config/profile context
- `source/main_service_lifecycle_events.cpp`,
  `source/main_service_dxgi_readiness.cpp`,
  `source/main_service_lifecycle_apply.cpp`, and
  `source/main_service_logon_coordinator.cpp`: event coalescing, sole lifecycle
  write boundary, and long-lived prerequisite worker
- `source/main_service_persist.cpp`,
  `source/main_service_operation_persist.cpp`,
  `source/main_service_controlled_restart.cpp`,
  `source/main_service_recovery_clock.cpp`, and
  `source/main_service_recovery_ledger.cpp`: protected intent/nonce state,
  controlled restart, awake-time proof, and sticky recovery history
- `source/main_service_selected_gpu_pnp.cpp` and
  `source/selected_gpu_pnp_policy.h`: selected-adapter notifications and exact
  PCI identity policy
- `source/main_service_connection.cpp`,
  `source/main_service_client_commands.cpp`,
  `source/main_service_admin_client.cpp`, and
  `source/main_service_machine_config.cpp`: GUI/client IPC, SCM readiness,
  helper/install operations, and protected shared-bank configuration
- `source/entry.cpp`: CLI mode, service install/remove, logon handoff, and
  share/unshare commands
- `source/cli_console.cpp`: the CLI's console sink (F-01-001)

### CLI output has two sinks (F-01-001, 2026-09-15)

`greencurve.exe` is linked `-subsystem:windows`, so Windows attaches no console
to it. Until 2026-09-15 that meant **every CLI verb printed nothing at all**:
`greencurve.exe --help` wrote zero bytes to stdout and stderr and returned exit
code 0, and the output existed only in
`%LOCALAPPDATA%\Green Curve\greencurve_cli_log.txt` — a path neither `README.md`
nor the help text mentioned. `README.md` documents
`greencurve.exe --service-install` as the archive-install path, so the failure
mode was an administrator unable to tell an install failure from a success.

`source/cli_console.cpp` resolves one console sink per process, in this order,
because each answers a different question:

1. `AttachConsole(ATTACH_PARENT_PROCESS)` — borrow the parent's console.
2. `STD_OUTPUT_HANDLE` when `GetFileType()` reports `FILE_TYPE_DISK` or
   `FILE_TYPE_PIPE` — the caller redirected us (`> out.txt`, `| more`, or a test
   harness capturing us). Inherited and valid whether or not step 1 worked.
3. `CONOUT$` opened by name when step 1 succeeded — the interactive case.
   Opened by name rather than taken from `STD_OUTPUT_HANDLE` because a
   GUI-subsystem process's inherited std handle is not guaranteed to address
   the console just attached.

The file sink stays authoritative and is never replaced: Task Scheduler, the
logon task and setup have no console at all. `gc_cli_emit()` writes the
timestamped line to the file and the bare line to the console — the timestamp is
what makes the file useful across sessions and what makes console output
unreadable.

**Known limitation, not a bug and not fixable from inside the process:** neither
cmd.exe nor PowerShell WAITS for a GUI-subsystem child, so the prompt returns
before the output lands and the text appears after it. `start /wait
greencurve.exe --help` orders it. The complete fix is a second,
console-subsystem launcher stub, which is a packaging change and was
deliberately not taken; printing out of order beats printing nothing.

The CLI log is now opened `"a"`, not `"w"` (F-01-003) — truncating meant a later
`--help` erased the preceding `--service-install` record — and is bounded by
`gc_debug_log_rotation::kCliRotateBytes` (2 MiB).

`security_gates.run_cli_console_fixture()` runs the BUILT binary with a captured
stdout and fails if `--help` produces nothing. It is the one check here that
could not be a source guard or a pure assertion. The interactive `CONOUT$` path
cannot be driven from a test and is verified by hand.
- `source/config_profiles_machine.cpp` and `source/service_acl.cpp`: coupled
  profile/GPU bank transactions and protected file/directory DACLs

## Last Verified

- 2026-08-23: transition-safe transport shipped -- six-worker listener,
  12-byte probe-first identity capture, pure admission policy, serialized
  dispatch behind a critical section, out-of-lock response writes, Peek-gated
  drain, wake/recycle events removed. Gates rewritten for the new shape; full
  build/test/tidy/fuzz/CET pass; installed live on the reporting machine with
  clean GUI telemetry and a verified CLI APPLY. Service-side log reviewed
  2026-08-23 elevated: zero real failure-pattern hits since install (only
  false-positive \b1368\b substring matches inside runtimeLastApply values).
  Fast-user-switching and scheduled-handoff live tests still pending.
- 2026-08-22 correction: an attempted active-session pipe ACL/pre-auth check was
  reverted after live use showed `ERROR_CANNOT_IMPERSONATE` because identity was
  resolved before the required first pipe read. Restore the broad local ACL and
  post-read authorization. Process startup dynamic-code/extension-point
  mitigations remain. Windows x64 regression/check passed; live GUI/service IPC
  should be retested after installing this correction.
- 2026-08-22: Protocol **v20** adds XBAR clock/MSVDD fields to the request,
  snapshot, control state, and response while pinning every changed wire size.
  The fixed prefix rejects a previous-version peer before either side reads a
  different body length. XBAR frequency and MSVDD now carry independent
  readback-valid bits sourced from actual reads, and GUI adoption is independent
  of fan-state presence. Regression, ASan/UBSan, six-target check, fuzzing, and
  tidy gates pass. Mixed-v19/v20 processes are deliberately refused; live
  hardware was not exercised in this pass.
- 2026-07-31: Protocol **v18** adds `outcomeSeverity`, derived by
  `service_response_resolve_outcome_severity()` at each producer's single
  write-out point, validated against `status`, and carried by both persisted
  operation records (v2) so a deduplicated retry replays the same answer. The
  Windows apply backend is the only producer of `WARNING`; Linux is
  transactional and has no partial-verify class. Assertions 2290-2304 plus the
  tracker cases; `python build.py --test`, `--tidy` (38 baselined, no new) and a
  full four-target build pass at build 526. **Not exercised against a live
  service**: the bump means an installed v17 service answers `VERSION_MISMATCH`
  until it is reinstalled or restarted. Two stale claims on this page were also
  corrected: the version line still said 14, and `resetOcBeforeApply` claimed a
  memory-offset reset that the code deliberately does not perform.
- 2026-07-29: Synchronous clients now stamp the READY identity their mutation
  names (`source/service_client_precondition_policy.h`, adopted in
  `apply_ready_service_envelope_to_app()`), the transport refuses an unstamped
  APPLY/RESET before sending, and a payload-free refusal is accepted and
  surfaced instead of being read as a damaged response. Diagnosed from
  `greencurve_debug.txt` on a live machine (the same rejection appears for an
  upgrade restore on 2026-07-27 and 2026-07-29 and for an uninstall's reset).
  Assertions 2006-2020; `python build.py --test` and full `python build.py`
  pass. The end-to-end upgrade restore is not yet confirmed on hardware.
- 2026-07-15: Protocol v11 complete atomic envelopes, immutable service
  publication, instance/revision/GPU-generation fences, mutation preconditions,
  main-thread GUI reducer/draft/render transactions, sole runtime I/O
  coordinator, selected-device invalidation, and reconnect-safe disposable GDI
  surfaces were cross-checked against source and deterministic regressions.
- 2026-07-13: Protocol v10 mutation IDs/result query, bounded deduplication and
  persisted unknown outcomes; nonblocking serialized GUI applies; exact
  pipe-client token authentication; caller-impersonated output writes; and
  strict UTF-16 Win32 path boundaries were cross-checked against source and the
  expanded compiled/source regression gates.
- 2026-07-13: Runtime logs confirmed that telemetry and tray pings could
  misclassify the intentionally occupied pipe during Apply. Known-owned
  mutations now defer health probes and a validated completion re-proves
  availability; deterministic regression and all-target checks pass.
- 2026-07-12: Shared slots now carry stable GPU bindings. Machine defaults work
  for fresh accounts without per-user config, and restricted manual/logon paths
  both resolve authoritative bank settings and targets. Missing legacy bindings
  are single-GPU-only; malformed/ambiguous bindings fail closed.
- 2026-07-12: VF lock input now has an executable pure policy, press/release
  state-stamp guard, one-shot gesture consumption, complete notification
  diagnostics, subclass-install diagnostics, and explicit double-click trailing-
  release suppression. A native hidden `BS_OWNERDRAW` fixture proves the Win32
  `BN_CLICKED`/`BN_DBLCLK` contract. The earlier focus-notification explanation
  was corrected: these controls do not set `BS_NOTIFY`.
- 2026-07-11: Config serialization now spans interactive and service sessions
  with a least-privilege global mutex; full profile rewrites hold it for their
  complete RMW transaction and case-insensitive INI section replacement. The
  service/server/runtime/IPC implementation is split into focused shards; the
  source map above names physical implementation files rather than aggregators.
- 2026-07-10: Replaced boot inference with settings-free authenticated task
  handoff plus WTS coalescing; added typed apply origins/profile ownership,
  authentication-LUID session identity, complete one-shot standby restore,
  awake-time driver proof, sticky recovery ledger/lockout, compatible legacy
  task classification, and fail-closed controlled recovery. Ordinary startup
  and Task Manager termination remain non-restoring.
- 2026-07-03 (0.17.1, build 348, superseded 2026-07-10): Added the
  former boot-reconcile fallback. It was removed because service-start inference
  could not distinguish logon from an intentional emergency restart; Fast
  Startup/autologon now use the authenticated task event.
- 2026-06-29: Updated startup invariant after fresh 0.17 logs: no-snapshot service starts are non-mutating and do not synthesize active-session logon applies. Service install now uses the adjacent GUI/service directory with protected DACL verification and SCM-path pipe identity. Verified `python build.py --test` and full `python build.py` (build 330). *(Superseded 2026-07-03: no-snapshot **boot** starts now reconcile an already-active session; **manual** starts remain non-mutating.)*
- 2026-06-28: Startup coordinator race fix documented. Superseded on 2026-06-29 for no-snapshot behavior: the coordinator still serializes recovery snapshots, but no-snapshot service starts now stay idle instead of reset/reconcile. Verified `python build.py --test` and full `python build.py` (build 321).
- 2026-06-28: Owner-drawn checkbox section added — lock "Lk" tick now shares `draw_checkbox_tick_smooth()` (AA, `RGB(0xE8,0xF2,0xFF)`) instead of a raw GDI `Polyline`; the ID-only lock command branch was restricted to `BN_CLICKED`. Build 318. The contemporaneous focus-notification root-cause claim was corrected on 2026-07-12 because focus notifications require `BS_NOTIFY`; the filtering fix itself remained valid for owner-draw `BN_DBLCLK` and other non-click codes. Verified `python build.py --test` and full `python build.py`.
- 2026-06-28: Security hardening pass: protected `%ProgramFiles%\Green Curve` service staging, fail-closed shared-bank DACL writes, protocol 8 `gc_bool8` canonicalization, GPU target validation/restart snapshot identity, SID-based session debounce, service crash artifacts in machine data dir, INT_MIN profile repair, elevated argv quoting. Verified `python build.py --test`, `python build.py --test --asan`, `python build.py --target windows --check`, `python build.py --target linux --check`, and full `python build.py`.
- 2026-06-19: Active-user session router, coherent "Share with all users" (publish + default), `%ProgramData%` shared bank + dir/file DACL + legacy migration, requesting-user logon-task scoping, read-only on-demand shared load (Build 286). Verified `python build.py --test`/`--asan`/`--target linux --check`.
- 2026-06-14: Documented machine-wide default logon profile, machine-wide profile bank, and user-profile install warning (Build 284). Verified `python build.py --test`/`--asan`/`--target linux --check`.
- 2026-06-07: Added GUI repaint-robustness section (message-pumping service/helper waits via `wait_object_pumping_ui`/`UiInputGuard`, redraw-suppressed `rebuild_edit_controls`). Verified against source and `python build.py --test`/`--asan`/`--target linux --check` (Build 271).
- 2026-05-20: Cross-checked pipe ACL fail-closed behavior, pipe-thread startup failure handling, response protocol validation, message-mode checks, and connect-retry summary logging against source and `python build.py --check`.
