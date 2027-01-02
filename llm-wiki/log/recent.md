# Recent Log

Newest-first rolling memory. Archive older entries to `archive-YYYY-Www.md` when this file grows too long.

This log is PUBLIC (tracked since 2026-10-22): every entry follows the same
rules as the topic pages (`secret-leak-prevention.md`, "Public wiki safety").

## 2027-01-02: PR #25 follow-up fixes (3 blockers from CI/review on `fcaec7c`)

- **Windows resume under lockout:** `inbox.resumeDiagnosticPending`
  (`source/main_service_logon_coordinator.cpp`) and lockout early exits in
  `service_lifecycle_attempt_standby_restore()` now call
  `service_mark_settings_not_in_force()`, re-read controls, and reconcile a held fan on
  resume even when automatic restore is paused; `tests/integrated_sim_fuzz.cpp` keeps
  `model.lockedOut` latched across explicit non-fan Applies while `heldByFailure` is true.
- **Windows fanless handback & owned-count fallback:** `nvml_emergency_fan_handback()`
  (`source/main_runtime_nvml_fans.cpp`) returns `ABSENT` when `getNumFans` answers
  `NOT_SUPPORTED`/`FUNCTION_NOT_FOUND` with no owned/known fans, and falls back to
  `ownedFloor` when `getNumFans` fails in a freshly restarted process (`12930`, `12931`).
- **Windows released-point verification:** `apply_verify_curve_targets()`
  (`source/gpu_backend_apply_verify.h`) accepts `releasedPoints` and checks them with
  kHz/placeholder tolerance instead of exact-Hz captured equality.
- **Pipe note:** reverted the no-op `service_ipc_outcome_after_response()` call on admitted
  connections (`main_service_pipe.cpp`) to match `22219`; the `g_serviceStopEvent` wake stays.

## 2027-01-02: PR #25 review fixes (code-level, uncompiled in this pass)

- **Scope:** addressed all 16 review blockers plus 6 non-blocking items across Windows and Linux
  in commits on PR #25: fan emergency holds across automatic restores and unrelated explicit
  Applies, Windows last-known/owned fan count (`ServiceOwnershipMarker` v3, decoding v1/v2),
  `coolEveryFan` emergency retries, Windows resume control-read check and bounded watchdog wait,
  Windows FLATTEN/global-VF/released-point/authoring/overdrive fixes, Linux early VF rollback
  propagation, `REPLACE_PROFILE` VF cleanup, `MEM_OFFSET` rollback ordering, refused clock limit
  tracking, TUI draft scope preservation, lost-intent `REPLACE_PROFILE` promotion, and
  identity-checked marker-first fan reconciliation.
- **Non-blocking and docs:** Windows GUI `FIXED 100%` hold confirmation, power-less Linux
  default uncertainty mask, non-fan `REPLACE_PROFILE` hold preservation, fan-only uncertainty
  intent cleanup, pipe response-read charging and stop-event wake, `ci.yml`
  `persist-credentials: false`, `sim_mutation_check.py` `errors="replace"`, and trimmed
  `CHANGELOG.md` `Unreleased` (372 words, max 142 chars).
- **Verification note:** tests, lint, and full build were intentionally deferred to the next
  pass per user request; regression assertions were added (`12927-12929`, `20595`, `17326-17327`,
  `8169-8170`).

## 2027-01-01: Refused clock limits and early reads after a resume (PR #25 review)

- **A refused clock limit never takes another one away (Windows).** Recovery asked for the
  limit again, the driver declined, and the undo released the one that still held a
  half-written curve down. Rules: `clock-transition-audit.md`, "A clock limit the driver refuses".
- **A refused limit that could not be undone is on record** and the message says so.
- **A resume waits for the curve (Windows).** An empty or half-filled table made good settings
  look impossible, or had them written half (`windows-architecture.md`).
- Checked with `tests/clock_transition_tests.cpp` and `17475-17479`; each fails without its
  fix. Whether a real driver returns such a table after a wake is not known. Not run on hardware.

## 2027-01-01: Mutations nobody noticed (PR #25 review)

Six Windows mutations had gone unnoticed after the offset order changed. Closing them, and
running the extended fuzz format with more seeds, found:

- **Linux:** with an offset set, a clock out of reach was found out by writing and rolled back.
  The check before the first write had lost its range test for offsets that move.
- **Windows:** a selective offset of 12 MHz or less was not restored after a suspend; the
  curve at stock was within the tolerance.
- **Windows, cards with an offset control of their own:** a GPU-wide offset together with a
  point in exact Hz counted twice when a selective offset was in force before.
- **Removed:** a second lookup of how many points the outgoing offset leaves out. No sequence
  reached it, not even a curve made of own points only; the first lookup answers.
- **Rejected:** judging written offsets more loosely for drivers that round them. No case was
  found in which the strict check refuses a flat tail whose clocks are right.
- **Test model:** a fan hold after a partial handback covers the held fans only.
- Not run on hardware.

## 2027-01-01: Stricter simulation (PR #25 review)

- **Found by the stricter checks (Windows):** on a card without a clock limit control, own
  curve points ran faster by a new GPU-wide offset until the curve write, and the curve
  correction kept moving points that were close enough. Rules:
  `clock-transition-audit.md`, "Order of offset and point writes".
- **Found by the fuzzer with a stricter reference (Linux):** the clock limit of a failed
  change stayed on the card and nothing said so.
- **The recorded RTX 5070 table** has 127 graphics points; its last entry belongs to another
  clock domain (405 MHz at 540 mV) and the simulation now says so.
- **Not modelled, because nothing was recorded:** what the NVML graphics offset does to the
  VF table of a Blackwell card. The virtual driver keeps it in a register of its own.
- **Rejected:** holding own points down by the whole rise. Under their lower neighbours they
  read back a foreign clock, and an Apply that fits was refused.

## 2027-01-01: Notices, drafts and refused connections (PR #25 review)

- **Heat warning:** derived from the setting instead of the driver's target readback, one
  episode per GPU, and no longer lost while the tray icon is missing.
- **Linux TUI:** settings the GPU does not run are left out and named, like in the Windows
  window. "Nothing was written" is only said for a request refused as outdated.
- **Rejected:** treating everything unconfirmed as missing in the TUI. After a failed Apply
  the previous settings are normally back, so there only what the readback contradicts is
  left out (`tui_domains_not_in_force()`); otherwise the next edit dropped them.
- **Linux record of a returned fan:** see `fan-control.md`, "Emergency hold".
- **Found on the way (Windows):** after a switch of the GPU the curve rows were first drawn
  from the draft of the card shown before.
- **Refused pipe connections:** `ReadFile()` on the unread rest of a request returned at once
  and the answer was thrown away. The rest is now discarded and the wait for the client is
  short; whoever stays connected pays for it.
- Not run on hardware.

## 2027-01-01: Offsets that rise, and conflicts seen too late (PR #25 review)

- Every path that raises the driver's offset lowers raised points first and stops when it
  cannot. A flat tail is judged without the offset the request replaces. Rules and test
  numbers: `clock-transition-audit.md`, "Order of offset and point writes".
- **Found by the new scenarios:** a Windows Apply failed on a card whose driver has no clock
  limit control, and a remembered guess of the selective offset hid the own one.
- **Rejected:** checking the conflict only on the rebuilt targets. It turned a clean refusal
  into a failed Apply with unconfirmed settings; the driver-quirk matrix showed it.
- **Kept:** on Windows an impossible flat tail under an offset that sits in the VF table is
  found after the reset to stock, because a shaped curve is only an estimate there.
- Not run on hardware.

## 2026-12-31: Fans given back, held and reported (PR #25 review)

- A GPU without fan-policy control is returned to Auto after a failed Apply instead of being
  held at 100 %. With a fan out of reach the others cool for it. A held fan is no longer part
  of what an unrelated Apply changes, and clients see the state that runs. Rules and test
  numbers: `fan-control.md`, "What an emergency handback may count as safe".
- **Rejected:** adding the held fan to the request ("carry"). It was written, restarted or
  released depending on the scope of that request.
- The scheduled campaign unpacks and verifies its compiler (`.github/actions/windows-toolchain`
  with `msvc: "false"`); `--fetch-toolchain` alone only downloads archives. A gate checks it.
- The mutation tool refuses unknown options, reports every moved anchor at once and runs the
  Linux daemon suites side by side.

## 2026-12-31: Two-GPU campaign, write order and leftovers (PR #25)

- **New layers:** the `--wide` campaign with shrinking, a driver-quirk matrix, simulated
  service loops, race detection on the Linux daemon, coverage lists and two accounts
  against the packaged daemon. See `testing.md`.
- **Found and fixed:** points of earlier settings that stayed under the new ones, short
  overshoots while offsets and points change places, a hard lock released by unrelated
  changes, curve writes the driver dropped, a clamp that stayed after a refused Apply, the
  editable points of one GPU used for another, Reset without a clock-limit control, and a
  Linux fan curve that stood still after an incomplete resume. Rules:
  `clock-transition-audit.md`, `fan-control.md`.
- **Later seeds, five more:** a lost exact write that passed as success because no clock was
  asked for that point, low points that kept the outgoing offset, an offset set on a curve
  whose recovery had failed, a negative offset that changes its place under raised points
  (both systems), and a hard lock refused after a flat tail (Linux). A shortened sequence can
  fail for another reason than the original: replay both.
- **Harness:** the Windows simulation no longer forces writes to the disk, which took most
  of its run time.
- **Rejected:** keeping settings lost in a suspend apart from uncertain ones after a partial
  Apply. The next resume would then replay values nobody confirmed (`21425`).
- **Scenarios need the original numbers:** offsets of 30 MHz or less are noise to the
  detector, so a scenario with 30 never met the defect a 24 MHz offset showed. Every fix
  here has a mutation that must fail its scenario.
- Not run on hardware: all of it. Open points are in `hardware-checks.md`.

## 2026-12-30: Linux fan polls and saved settings after a restart

- One unreadable GPU UUID no longer ends manual fan control: it is a failed poll
  like lost telemetry, so a driver still waking up recovers, and repeated failures
  use the ordinary handback and standby stash. A different UUID still stops the
  fan worker at once with zero writes (`15833`, `16080-16083`).
- A partial Apply after a reboot under policy `none` no longer takes over the
  settings an earlier boot saved; a daemon restart within the boot still does
  (`16084-16087`). See [multi-gpu.md](../multi-gpu.md).
- Not run on hardware: how NVML answers a UUID query right after a wake.

## 2026-12-29: Seventh-review fixes: recovery answers, drafts, settings not in force (PR #25)

- **Fan recovery is bound to one failure** on both systems, and a hold ends together
  with everything it published once the driver verifiably has the fan. Rules:
  `fan-control.md`, "Emergency hold". Supersedes `ServiceFanHoldCarryScope`.
- **Windows drafts no longer write back foreign changes:** control revision, draft
  rebase; `windows-architecture.md`, "Drafts, control revision".
- **Failed Windows restores stay visible per setting.** The case behind it: a hard lock
  that fits a warm curve lies below neighbouring points of the cold one. Refusing it is
  correct; reporting it as active was not. The initial Apply succeeds because the curve
  is lower when warm.
- **Found by the new tests:** withdrawing an outdated fan setting counted as choosing
  100 % in the window; a refused crash handback was not published on Windows; the
  Windows hold outlived a suspend while automatic restore was paused; marks of a
  dropped intent could return with the next one.
- **Fuzz model:** the general exemption for an uncertain state is gone. Two model rules
  were corrected to the documented behaviour: an offset without a reset does not
  confirm the curve below it, and a whole profile releases owned settings only.

## 2026-12-29: Sixth-review fixes, production clients under simulation (PR #25)

- **Fan hold (`fan_recovery_policy.h`, shared):** a manual fan setting from before a
  failure is dormant. Clients leave it out of unrelated requests; the service and
  the daemon refuse one that is not marked as a deliberate choice
  (`SERVICE_REQUEST_FLAG_FAN_RECOVERY`, protocol v43). An Apply without a fan, in
  any scope, keeps the hold (`ServiceFanHoldCarryScope`, Windows) and the ownership
  marker (`linux_apply_settlement.h`) until the driver confirmed Auto.
- **Linux unconfirmed settings:** kept per domain with their reason (failed write or
  lost in a suspend). Only a write of that domain, a complete restore or Reset ends
  it. `expectedControlRevision` refuses a request built on an outdated state.
  Repeating an operation id answers from the journal.
- **Windows defects found by running the real window or the extended fuzzer:**
  - a scoped Apply compared an offset with a cached reading, so a uniform offset
    lost in a suspend was reported as restored; it is read again now;
  - a lock-only baseline reset dropped an offset that lives in the VF table while
    the service still reported it (`service_legacy_reset_keeps_offset()`). The
    Linux daemon releases it and says so; that difference is intended;
  - recovery to defaults kept the lock marker, and a GPU without clock-pin support
    then refused every memory write;
  - the service dropped the connection before the client had read the answer;
  - profile Save, newer drafts, lock moves and 1-2 % fan steps (see the changelog).
- **Known limit:** Pascal cannot restore a uniform offset together with a FLATTEN
  after a suspend although two separate Applies can create that state; the service
  reports the restore as refused. An impossible lock on top of applied settings is
  decided after the baseline reset and ends at verified defaults.
- Test structure, models and mutations: `testing.md`, "Client session simulations".

## 2026-12-29: Fifth-review fixes, client-session sims, and extended fuzz discoveries (PR #25)

- **Production fixes:**
  - **Linux emergency fan hold & per-domain uncertainty (F1, F3, `rand 282`):**
    separated `ctl.fanRecoveryHold` from `ctl.uncertainDomains` in
    `source/linux_gpu_controller.h`, `source/linux_daemon.cpp` (800 lines),
    `source/linux_daemon_snapshot_runtime.cpp`, `source/linux_fan_runtime.h`,
    `source/linux_fan_ownership.h`, and `source/linux_auto_restore_runtime.h`.
    Unrelated Applies strip dormant fan intent during hold; fan-only Auto
    clears only `FAN` uncertainty; partial manual-fan Applies refuse pre-write
    while other domains stay uncertain; the daemon stores its record as
    `LINUX_DAEMON_RECORD_UNCERTAIN` when uncertainty remains across
    restart.
  - **Linux pre-write conflict & per-point unowned refusals (F2, F4, `s14-st38`):**
    added `linux_curve_targets_conflict_with_absolute_intent()` and
    `linux_find_unowned_vf_scalar_conflict()` in `source/linux_curve_targets.h`
    and widened the unowned-scalar guard in `source/linux_backend_mutation.cpp`
    (789 lines) so conflicting `FLATTEN`/explicit updates and non-resetting
    uniform/selective transitions over unowned offsets refuse with `dw=0`.
  - **Fan handback setter conflict & final emergency retry (F8A/B):** added
    `FanHandbackAutoResult`, `assumedAutoCount`, and
    `fan_emergency_handback_execute_ex2()` in
    `source/fan_emergency_handback_policy.h` (wired on both OSes).
  - **Additional fuzz-discovered production fixes:**
    - `apply_legacy_scalar_replaces_curve_offsets()`
      (`source/gpu_backend_apply_scalar_shift_runtime.h`,
      `source/gpu_backend_apply.cpp` 1476 lines,
      `source/gpu_backend_apply_targets.h`) clears leftover negative VF offsets
      on Windows legacy uniform replacement (`r5_f5_pascal_sel_uni_sel`).
    - `reset_oc_before_gui_apply()` (`source/gpu_backend_reset_baseline.cpp`)
      and `apply_power_settings()` (`source/gpu_backend_apply_power.h`) read
      live NVML power before comparing `g_app.powerLimitPct` so Windows standby
      restore rewrites limits reset to 100% (fuzz `seq=62`, `21052`, `M43`).
    - `SimDaemonHost::start_daemon()` increments `g_daemonServiceInstanceId`
      across simulated restarts so stale clients hit `SERVICE_STATUS_STALE_STATE`.
- **Verification & infrastructure (F5, F6, F7, F9, F10):**
  - Updated `sim_reference_model.h` for `SERVICE_MUTATION_DOMAIN_VF_CURVE`
    replacement (resolving all 4 pinned fifth-review seqs) and hardened
    `VirtualGpuDevice::clear_excursions_if_all_bounded()` (`20592-20594`, `M40`).
  - Added persistent `windows_gui_session_sim_fixture.cpp` (`21200-21234`) and
    `linux_tui_session_sim_fixture.cpp` (`21100-21193`, incl. `AF_UNIX`
    round-trip), wired into `tools/security_gates.py` and `tools/sim_gates.py`.
  - Expanded `integrated_sim_fuzz.cpp` (19 seeds + 4 pinned seqs, per-domain
    `RetiredNonFanGuard`, coverage gates, clean-stock-rollback-unlock check
    for `rand 1570`), added `M36-M43` to `tools/sim_mutation_check.py`, and
    expanded `sim-extended.yml` to 25,000 multi-seed Linux fuzz sequences plus
    Windows `part3` mutations.

## 2026-12-29: Fourth-review production fixes, fuzz/ref-model/diff/CI hardening (PR #25)

- **Fourth-review production fixes (A–F + fuzz discoveries):**
  - **Linux retained lock/explicit-point composition (A & B):** in
    `source/linux_backend_mutation.cpp`, non-resetting legacy GPU-offset
    requests when `committedIntent` retains a `FLATTEN`/`HARD` lock or explicit
    curve edits now compose into the VF curve (`retainedCurveIntent` copies
    retained graphics constraints into `combinedGraphics` while keeping
    non-graphics domains untouched). Feasible `+20`/`0`/`-30` preserve the
    retained ceiling/edits with `scalar=0`; conflicting `+105` over `FLATTEN@55`
    (Turing/Lovelace/Blackwell) and `+180` over explicit `ci=32` fail safely
    with zero ceiling breach (`21010-21016`, `20929`, `M26`).
  - **Linux post-crash unowned VF/scalar refusals (C & D):** refuse non-resetting
    uniform scalar over unowned live VF offsets (`seq=260`, `21017`, `M27`) and
    non-resetting selective VF offset over an unowned live NVML scalar
    (`seq=3810`, `21018-21019`, `M31`) before mutation unless `resetOcBeforeApply`
    or `DESIRED_SCOPE_REPLACE_PROFILE` is requested.
  - **Windows & shared emergency handback retry + dedup (E):**
    `fan_emergency_handback_execute_ex()` performs one bounded emergency duty
    retry when `!autoWriteOk[f]` and attempt 1 leaves neither verified Auto nor
    verified emergency cooling (`recoveryEmergencyAttemptedCount`, `20587`,
    `20980-20981`, `21020`, `M29`). Added
    `AppData::lastRollbackFanHandbackAutoVerified` so verified rollback Auto
    skips a duplicate `nvml_emergency_fan_handback()` pass (`20981`, `M28`),
    keeping `source/main_service_lifecycle_apply.cpp` at 796 lines.
  - **Linux emergency ownership snapshot & stale fault cleanup (F, rand 709,
    Windows rand 251):** `populate_snapshot()` reports `FAN_MODE_FIXED` (with
    emergency duty and dormant worker flags) whenever the ownership marker
    matches the selected GPU and `fanFault` holds non-Auto emergency/unresolved
    ownership (`21021`, `M30`); both `daemon_fan_ownership_release_for_uncertain()`
    (`source/linux_fan_ownership.h`) and `service_fan_fault_clear_stale_handback()`
    (`source/main_service_fan_fault.cpp`) clear stale `REPEATED_FAILURES`
    non-Auto handback faults after verified Auto handback (`21022`, `21025-21026`,
    `M32`, `M35`). Fixed `tests/windows_full_sim_harness.h::reset_in_process_globals()`
    to clear `g_serviceFanFault` and `g_serviceFanFaultSerial`.
- **Verification & infrastructure (G–M):**
  - **Pascal `seq=71` reachability (H):** confirmed Linux CT-01 legitimately
    refuses non-resetting MEM Apply over live negative VF offsets on Pascal
    (`memoryMayDropFlatten` in `linux_apply_ceiling.h`), whereas Windows only
    flags `outgoingOwnedFlatten` (`gpu_backend_apply.cpp`); modeled per-platform
    reachability explicitly in `tests/integrated_sim_fuzz.cpp` and verified
    zero-write refusal on Linux (`r4_h_seq71_pascal_neg_mem`).
  - **Reference model & retired-intent guard (I & J):** upgraded
    `tests/sim_reference_model.h` to check every populated editable VF point,
    retained `FLATTEN` ceilings (with exact zero allowance on graphics writes
    and quantized thermal-boost shift on sparse non-graphics updates), retained
    explicit absolute edits, `HARD` pin (`expectedPinActive`),
    `expectedFlattenActive`, and untouched mem/power; separated Windows vs
    Linux legacy replacement semantics (`legacyGpuOffsetReplacesLockAndPoints`);
    added `M33`/`M34` negative controls (`20588-20589`); added independent
    `RetiredNonFanGuard` across fan-only Auto and resume in
    `tests/integrated_sim_fuzz.cpp`.
  - **Fuzzer & CI (G & L):** added `--count`/`--seed`/`--start`/`--seq`/
    `--continue`/`--max-failures`, decoded trace dumps, C byte dumps, and 14
    named seeds (all Round 3 & Round 4 reviewer byte sequences) to
    `tests/integrated_sim_fuzz.cpp`; added `GC_SIM_SEED_START`/`GC_SIM_SEED_END`/
    `GC_SIM_PROGRESS` sharding; updated `.github/workflows/ci.yml` with
    self-tests, fuzz corpus, fast critical mutations, and split-OS
    `differential-compare` job, plus `.github/workflows/sim-extended.yml` for
    scheduled `160x400` Linux walks, 5,000-sequence fuzzing, ASan+UBSan sim,
    sharded 4x40x120 Windows walks, and full mutation suites.
  - **Differential compare & `hiddenPostCrashPin` (K & M):** fixed stale `r` in
    `tests/linux_full_sim_scenarios_ext.h`, expanded `DIFF_SUMMARY` to 20 fields
    (incl. `vfMin`, `vfMax`, `vfHash`, `lock`, `excl`, `faultKind`) and 10
    scenarios (incl. `flatten_scalar_uniform`), enforced `EXPECTED_COMMON`
    across both OSes (`--self-test` 9/9, live `10/10 matched`), and separated
    physical `safeTransitionCeilingMHz` from observable post-SIGKILL peak in
    `tests/linux_full_sim_scenarios.h` (`21023-21024`).
- **Open note:** `linux_daemon.cpp` clears `ctl.stateUncertain` on a successful
  sparse fan-only Apply even if suspend reset hardware to stock while a retained
  `FLATTEN`/power intent remained in `ctl.activeDesired` (noted for future
  scoping; `linux_daemon_commit_rollback_tests.cpp` was kept unchanged).
- **Additional Windows `HARD`-lock defects caught by the upgraded `160x120`
  full-curve reference model:**
  - `source/gpu_backend_apply.cpp:611` checked `outgoingOwnedFlatten`
    (`FLATTEN` only) instead of `outgoingOwnedFlattenCi >= 0`, so releasing an
    owned `HARD` pin via a non-resetting uniform GPU offset skipped
    `apply_build_curve_targets()` and left the `HARD` anchor stale/shifted
    (reproduced across all 4 shards: `s12-st84`, `s55-st85`, `s95-st13`,
    `s122-st3`).
  - `source/gpu_backend_apply_targets.h:234` computed `FLATTEN -> HARD` anchor
    deltas against hardware-clamped flattened plateau points (`-2181/-2182 MHz`);
    now resets that point to the incoming batch offset and lets the NVML `HARD`
    pin enforce `lockMhz`.
  - Covered by strengthened `10F-7b` and new `10F-7c` (`20999`), verified by
    4-shard Windows `160x120` (`507.0s` wall-clock, 0 failures).
  - Fixed Windows ASan stack overflow in `windows_full_sim_fixture.exe` by
    making `SimServiceHost host{}` `static` and splitting `run_suite_10f_*`
    into `GC_NOINLINE` siblings (was 641 KB in one frame under ASan).
- **Ratchets preserved:** `source/main.cpp` = 796,
  `source/gpu_backend_apply.cpp` = 1476,
  `source/main_service_lifecycle_apply.cpp` = 796.

## 2026-12-29: Third-review production fixes and extended-walk discoveries (PR #25)

- **Third-review production fixes (A–E):**
  - **First-Apply manual fan ownership (A):** tracked `fanMutationAttempted` and
    incomplete rollback handback outcomes on `AppData`; rollback runs
    `nvml_emergency_fan_handback()` on attempted mutations and
    `service_release_owned_fan_on_write_failure()` publishes the fault without
    a duplicate pass (`20980-20981`, `M21`).
  - **Silent ineffective emergency speed write (B):** removed the
    `!emgRes[f].dutyWriteOk` gate in `fan_emergency_handback_execute_ex()` so
    `SILENT_NOOP`, clamping, or contradictory/missing readbacks all trigger one
    bounded Auto recovery attempt (`20982`, `20986`, `M22`).
  - **Linux transient `getNumFans` failure (C):** cached identity-verified
    `lastKnownFanCount` across `linux_backend_nvml_write.cpp` and
    `linux_backend_fan_control.h`; `daemon_release_fan_to_driver()` publishes
    `ctl.fanFault` when shutdown handback is incomplete (`20987`, `M23`).
  - **Linux 6-way selective→uniform cleanup (D):** cleared positive VF offsets
    before any incoming scalar sign and added
    `linux_clear_superseded_vf_after_scalar()` in
    `source/linux_apply_graphics_submission.h` (`20988-20993`, `M24`).
  - **Windows zero-gap & sign-mismatch guard (E):** clamped tolerance and
    counted zero gaps in `vf_live_selective_gpu_offset_matches_shape()` and
    clamped opposite-sign `oldComponent` in `gpu_backend_apply_targets.h`
    (`seed=23, 63`, `20983`, `M25`).
- **Four additional real Windows bugs caught by upgraded `RefDomainState`:**
  - `seed=1 step=32` (Pascal): CT-01 clamp-unavailable refusal set
    `*hardwareWriteAttemptedOut = true`, wiping active `FLATTEN` ownership; moved
    assignment after `clockCeiling.must_refuse_transition()` (`20997`).
  - `seed=8 steps 27/30` (Blackwell): `zeroPriorScalarBeforeCurveBatch` forgot
    `currentActiveGpuOffsetExcludeLowCount = 0`, leaking shifted deltas onto
    excluded low points (`20998`).
  - `seed=20 step=32` (Lovelace) & `seed=12 steps 79->84` (Future Arch):
    non-resetting replacements over owned `FLATTEN` tails left `-2500 MHz`
    crushed tails or broke `uniform_curve_offset_khz()`; wired
    `outgoingOwnedFlattenCi` (for owned `FLATTEN` and `HARD` locks), batch
    offset replacement, and `cleanupMask` verification (`20999`).
  - `seed=41 steps 91->97` (Turing): negative uniform scalar skipped
    `apply_clear_positive_vf_before_scalar()`, leaving `+53 MHz` residual from
    a replaced `HARD` anchor bump (`21000`).
- **Simulation & tooling hardening (F–N):** ownership-aware exclusion checks
  (`seed=8`, `20994-20995`), `RefWalkStats` independent of `ref_model_reset()`,
  `oracle_check_no_orphaned_manual_fan_ex()` across all fans & PCI-matched
  GPUs, live curve-runtime frozen-sensor tests (`20984`, `20996`),
  `g_serviceLifecycleInbox` / `g_serviceLifecycleState` assertions (`20971`),
  hardened `integrated_sim_fuzz.cpp` (10 ops, 7 seeds incl. reviewer bytes,
  `--replay`, `GC_INT_FUZZ_TRACE=1`, wired into CI), strict
  `sim_differential_compare.py` (manifest/schema/`--compare-files`/
  `--self-test` 7/7, live `9/9 matched`), exact `sim_mutation_check.py`
  (`M1`-`M25`, `--self-test` 6/6, Linux `7/7 killed`), and Linux
  `160×120` + `160×400` passing (with `hiddenPostCrashPin` tracking for
  unpersisted SIGKILL-lost clamps lacking an NVML getter).
- **Trims & gates:** deduplicated `service_release_owned_fan_on_write_failure()`
  so `source/main_service_lifecycle_apply.cpp` stays under 800 lines (797);
  kept `source/gpu_backend_apply.cpp` at 1476 and `source/main.cpp` at 796.

## 2026-12-28: Second-review production fixes and simulation hardening (PR #25)

- Fixed CI failures: isolated `linux_backend_emergency_fan_handback` in
  `tests/linux_nvml_lifetime_tests.cpp` and added controllable mock +
  `15085`/`15086` assertions in `tests/linux_daemon_commit_rollback_tests.cpp`
  (resolving `14401`); normalized 8.3 short `GetTempPathA()` paths via
  `GetLongPathNameA()` and checked directory creation in
  `tests/windows_full_sim_win32_shim.h` (resolving `20803` without changing
  production containment).
- Fixed demonstrated production defects:
  - Retired all non-fan tuning domains when retaining emergency fan ownership
    (`service_fan_runtime_handback_publish(..., true)`,
    `service_disable_automatic_restore(..., true)`) so a later fan-only Apply
    and resume cannot resurrect rolled-back OC/power/locks (`20950-20957`).
  - Allowed `apply_clear_positive_vf_before_scalar()` on mixed-sign curves and
    active `LOCK_MODE_FLATTEN` tails while preserving negative points through
    the scalar write (`20958-20962`).
  - Added `linux_clear_positive_vf_before_scalar()` and pre-write refusal when
    curve readback is missing on non-resetting Linux scalar transitions
    (`20926-20931`); re-enabled non-resetting requests in the Linux random walk.
  - Stopped `fan_emergency_handback_execute_ex()` from reusing stale pass-1 Auto
    evidence after intervening pass-2 manual writes when readback returns
    unsupported, adding one bounded Auto recovery attempt and honest status tags
    (`20584-20586`, `20932-20935`, `20963-20967`).
  - Routed Linux graceful shutdown through
    `linux_backend_emergency_fan_handback()` (`20936-20937`) and published
    incomplete uncertainty handback outcomes into `ctl.fanFault`
    (today `daemon_fan_fault_record()`).
  - **Additional defects caught by expanded verification:** Ampere `seed=97
    step=55` exposed `linux_apply_reset_baseline()` unlocking clocks before
    resetting raised VF offsets (fixed in `source/linux_apply_baseline.h`,
    `20938-20939`, `M20`); 9-scenario differential comparison surfaced
    `setClockOffsets` falling through to legacy global setters on operational
    errors (fixed in `source/linux_backend_clock_offsets.h` and
    `source/main_runtime_nvml.cpp`, `20944`).
- Upgraded simulation infrastructure: persistent `RefDomainState` (with
  preserved-`FLATTEN` awareness, split-backend checks, acceptance-rate floor),
  `tests/integrated_sim_fuzz.cpp` (real `SimServiceHost`/`SimDaemonHost`
  orchestration), completed `SimFaultScheduler` (`externalPhasePtr`,
  `onBoundary`, `RESET_HARDWARE`, `NO_PROGRESS`, `STALE`/`CONTRADICTORY`,
  `appliedCount`, `unsupportedFaultCount`), TLS Linux `LockOrderOracle`,
  `windowExcursionUnderCooling` + `requireFaultOnAllDead` + integrated sensor
  plausibility, `tools/sim_differential_compare.py` (9/9 matched), and hardened
  `tools/sim_mutation_check.py` (mandatory baseline, strict pinned toolchain,
  expected assertion scoring, Linux support, `M1`-`M20`).

## 2026-12-28: Simulation review fixes, emergency handback policy, and mutation testing

- Replaced transactional `nvml_set_fan_manual(100)` across emergency handback
  paths on Windows and Linux with shared non-transactional
  `fan_emergency_handback_execute()` (`source/fan_emergency_handback_policy.h`),
  putting compact per-fan summary (`[f3:...]`) first in `ServiceFanFault::detail`
  so per-fan fault tags are not truncated and preserving emergency/unresolved
  ownership until verified Auto or Reset.
- Closed watchdog coverage gaps by wrapping
  `service_release_owned_fan_on_write_failure()`, `service_shutdown_owned_fan()`,
  `escalate_fan_runtime_handback()`, and post-lock `SERVICE_CMD_APPLY` /
  `SERVICE_CMD_RESET` bodies in `ServiceHardwareWorkScope`.
- **Additional production defect caught and fixed:** strengthened cold-boot
  overflow test `20747` exposed that Windows
  `source/gpu_backend_apply_lock_pretail.h` hardcoded `baseIsPostReset = false`
  even on proven unshaped stock curves (`CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE`),
  letting infeasible cold-boot profiles arm a clamp and sleep before refusing.
  Windows now uses `LIVE_BASE` on proven unshaped stock (`AGREEMENT` retained
  for shaped curves), matching Linux; covered by `20747` and mutation `M9`.
- **Two additional real split-backend bugs caught by `GC_SIM_EXTENDED=1`:**
  `seed=27 step=102` (Turing) exposed uncapped positive scalar stacking over
  positive selective VF offsets during non-resetting Apply (fixed via
  `apply_clear_positive_vf_before_scalar()` in
  `source/gpu_backend_apply_scalar_shift_runtime.h`, Suite 9D-2 `20844-20845`);
  `seed=37 steps 85->87->88` (Ampere) exposed stale selective VF state masking
  a live non-zero NVML scalar in `source/main_gpu_state.cpp`, leaving `+89 MHz`
  live after releasing a hard pin on a `-8 MHz` selective Apply (fixed by
  treating live non-zero NVML scalar as authoritative on split backends, Suite
  9D-3 `20846-20847`).
- **Direct-IPC observation (Linux):** raw legacy direct-IPC requests sending
  `hasGpuOffset=1` with `resetOcBeforeApply=false` over an uncleared unlocked
  VF curve bypass `linux_tui_prepare_apply_request()`; documented as a design
  limit in `clock-transition-audit.md`.
- Upgraded QA infrastructure: centralized `tests/test_exit_status.h` (preventing
  POSIX `% 256` silent pass), proper `pl_mutex_destroy(&g_lock)` across Linux
  restarts, wired `LockOrderOracle::check_disk_io()`, window-peak and
  degraded-cooling thermal safety oracles (`20500`, `20512-20515`),
  `tests/sim_fault_scheduler.h` + 192-entry ring trace,
  `tests/sim_reference_model.h` (`20550-20563`) with tight
  `ref_transition_ceiling_mhz()`, extended Windows Suite 9 (`20820-20843`) and
  Linux Suite 6 (`20900-20925`), fixed PnP disable/re-enable (`20779`) and
  Linux true failed rollback (`20914-20918`), upgraded `stateful_sim` with
  production emergency handback + real `VfTailFloor` learning + persistent
  `fanOwned`/`fanFaultPublished` tracking, and added `tools/sim_mutation_check.py`
  (`M1`-`M11`, 11/11 killed, 0 survived).

## 2026-12-28: Comprehensive headless GPU/OS simulation suite and failed-Apply fan handback fix

- Built a unified deterministic virtual hardware/OS simulation world
  (`tests/sim_gpu_profiles.h`, `tests/sim_virtual_world.h`,
  `tests/sim_driver_dispatch.h`, `tests/sim_invariants.h`,
  `tests/sim_virtual_world_tests.cpp`) covering 9 GPU profiles (Pascal, Turing,
  Ampere, Lovelace, Blackwell with optional `-1005 MHz` tail-floor saturation,
  Unsupported/Future with default read+write, Fanless Notebook, CMP mining,
  Integrated SoC), closed-loop integer milli-°C thermal physics, Boost drift,
  instantaneous `F-APPLY-CEILING` overdrive detection, `LockOrderOracle`, and
  8 universal safety oracles.
- Added full integrated headless simulators executing real production code:
  `tests/linux_full_sim_fixture.cpp` (real `linux_backend.cpp` +
  `linux_daemon.cpp` + fan worker/ownership/boot-end/standby-stash across 5
  suites + 40-seed random walk, wired into `LINUX_FIXTURES`) and
  `tests/windows_full_sim_fixture.cpp` (real `GREEN_CURVE_SERVICE_BINARY`
  over virtualized driver DLLs, clocks, HKLM registry, and WTS multi-user
  sessions across 8 suites + 40-seed random walk, wired into
  `run_windows_full_sim_fixture()`).
- **Real bug found and fixed:** Windows random-walk exploration caught an
  orphaned manual GPU fan when a failed Apply with `writeAttempted == true`
  retired active intent via `service_disable_automatic_restore()` without
  returning the hardware fan to driver Auto. Fixed via
  `service_release_owned_fan_on_write_failure()` in
  `source/main_service_lifecycle_apply.cpp` (called before
  `service_disable_automatic_restore()` in both `main_service_pipe_switch.cpp`
  and `main_service_lifecycle_apply.cpp`, falling back to emergency 100% if
  Auto is refused and skipping NVML during `deviceRemoved`/crash recovery),
  covered by Suite 2E, Suite 8, and `tools/sim_gates.py`.
- Added cross-platform differential tests (`tests/sim_differential_tests.cpp`,
  `20850-20899`), the 10th libFuzzer target `stateful_sim`
  (`tests/stateful_sim_fuzz.h` + 6 binary corpus seeds under
  `tests/fuzz-corpus/stateful_sim/`), and `tools/sim_gates.py`.
- Software-simulated verification only; physical GPUs, live SCM/systemd
  transitions, and real standby/driver-upgrade replays remain unverified by
  this suite.

## 2026-12-27: Linux daemon journal kept per GPU

- `daemon_journal_admit()` attributes `active.bin` to a card through the
  existing restore resolver before every hardware write and refuses writes
  while another present card's journal is on disk; an explicit Reset releases
  only a proven-absent card's settled journal (complete discovery, no other
  card of its model or UUID) as a durable step of its own before this card's
  Reset, and never unfinished recovery; unattended writes, the fan marker gate
  and startup handback prove their own card the same way, and the backend
  fast path and rediscovery keep a UUID learned for the same location through
  a failed query, so a known mismatch is refused while a UUID-proven move is
  still followed; an unresolvable release holds every write until its journal
  is stored again (15921-15929, 15940, 15942-15949, 15955-15964, 15967-15972).
  With several GPUs a record naming a UUID (journal, write target, fan marker,
  startup binding) is proven only by reading that UUID in the current NVML
  session, with every reported card listed and read; a single GPU and a record without a UUID keep the location rule,
  and while discovery skipped a device only the exact recorded location.
  See [multi-gpu.md](../multi-gpu.md).
- A failed write whose rollback succeeds restores the journal's exact bytes
  instead of removing it; failed rollbacks settle directly as UNCERTAIN with
  the pinned binding through `settle_failed_operation_record()`.
  A k-record journal from a multi-GPU daemon is kept, reported as several
  records and never replaced or removed.
- An automatic restore's failed-write UNCERTAIN journal names the card the
  backend resolved; a fan lockout's keeps the binding's role and UUID.
- Learned UUIDs carry through Apply/Reset journals; a startup refresh may
  name the card its binding must be (checked, never re-bound).
- Distinct unique UUIDs prove a present twin is not the journal's card; an
  automatic write refuses after the loader removed an unreadable journal.
- Explicit interactive Refresh (`SERVICE_CMD_GET_SNAPSHOT` +
  `SERVICE_REQUEST_FLAG_INTERACTIVE`) retries incomplete adapter inventory
  reads under `g_lock` (`linux_backend_refresh_inventory()`), clears stale
  selected UUIDs on full-rebuild mismatch/ambiguity, and
  `LINUX_JOURNAL_OWNER_UNPROVEN` refusals name the unreadable adapter's PCI
  BDF when UUID reading is supported (`15830`, `15832`).
- Fan worker evaluation (`daemon_fan_worker_evaluate_state()`) and shutdown
  handback (`daemon_release_fan_to_driver()`) confirm the live NVML handle
  UUID (`daemon_fan_confirm_live_identity()`) plus fan-marker authority
  (`daemon_fan_maintenance_authority_ok()`) before any fan write, never
  weaken established PCI metadata on UUID-proven location adoption, and
  explicitly account for any lost authority by retaining the marker, latching
  handback-incomplete lockout, publishing the fan fault, and issuing zero fan
  writes (`15833`).
- TUI `reset_gpu()` (`linux_tui_reset_phase_allows_recovery()`) permits a
  narrowly scoped recovery Reset in `DEGRADED` +
  `SERVICE_GPU_HEALTH_STATE_UNCERTAIN` once authoritative identity, topology,
  and controls return, and permits non-uncertain no-VF limited-capability GPUs
  to send `SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY` without VF topology while
  keeping unresolved targets and other degraded reasons blocked (`15653`, `15835-15836`).
- Limited-capability GPUs holding a settled `ACTIVE` journal (including
  no-VF GPUs, partial Apply after policy-`none` restart, and entirely inert
  records) enforce `LinuxResetOwnershipPlan` across both full and owned-only
  Reset (`daemon_reset_ownership_plan()`, `linux_backend_reset()`), verify
  pre-PREPARED rollback preimages before hardware writes, fail closed on
  missing rollback preimages, preserve unrelated VF curves across memory-only
  owned Reset, and keep `retainedTransitionCeilingMHz` across same-GPU
  rebuilds (`15829`, `15831`, `15834`).
- Tests `15900-15920` (policy, incl. boot recovery for several journals),
  `15930-15939`, `15942-15946`, `15948`, `15950-15954`, `15959`, `15974`,
  `15977-15999`, `15800-15808`, `15817-15820`, `15823-15827`, `15832-15834` (production daemon handler, incl. resume & recovery),
  `15936`/`15951`/`15973`/`15815-15816`/`15822`/`15838` (fan ownership & lockout binding),
  `15810-15814`, `15828-15831`, `15837` (backend UUID/inventory, durable fan/memory-surface & VF-safe owned-control Reset), `15835-15836` (TUI recovery Reset), `15639-15640` (refresh binding),
  state file fixture codes 50-55.

## 2026-12-27: Adapter UUIDs and per-adapter summaries (protocol v42)

- `ServiceSnapshot.adapterSummaries[]` (`service_adapter_summary.h`) carries
  each adapter's NVML UUID (binary, withheld when two adapters share one), the
  card holding Green Curve settings, and the runtime summary (phase, health,
  lockout, uncertainty, fan ownership/fault) of the card the service runs;
  see [multi-gpu.md](../multi-gpu.md). Snapshot 4936 B, response 20064 B.
- Linux publishes every adapter's UUID from discovery; Windows builds an
  identity-bound UUID inventory for every adapter (`nvml_adapter_uuid_policy.h`)
  via an optional `nvmlDeviceGetUUID` after the PCI match; a pending fan
  handback is marked on its card.
- Tests `15700-15729`, `15737-15738` (UUID text including nil-UUID alignment
  across `service_gpu_uuid_parse()`, `linux_gpu_uuid_valid()`, and persisted
  v2 fan marker decoding, builder, NVML matcher, every validator rule), `15730-15733` (the production daemon stamp),
  and `15734-15736` (Windows `nvml_refresh_adapter_uuids()`).

## 2026-12-27: One GPU route for every command (protocol v42)

- `ServiceRequest.targetGpu` now has one meaning on both platforms: the GPU a
  command is about, absent meaning the served GPU. `service_gpu_route.h` holds
  the command table (machine / required / optional / policy) read by the
  shared validator and by both dispatchers; see [multi-gpu.md](../multi-gpu.md).
- Wire: PING, LOGON_HANDOFF and GET_OPERATION_RESULT refuse a target; the
  daemon-wide startup policy keeps its v41 target rules.
- Dispatch: `daemon_route_admits()` (Linux) and `service_route_admits()`
  (Windows) refuse any routed command naming a GPU other than the served one
  with STALE_STATE before its handler, except GET_SNAPSHOT's guarded switch
  and Apply/Reset, whose preconditions already bind the target. A route must
  resolve to exactly one live adapter (`gpu_adapter_route_index()`). Linux
  GET_TELEMETRY no longer switches GPUs.
- Windows re-checks the route for file writes under the runtime lock right
  before writing, and refuses (clearing capture) any other OK answer
  published for another GPU after a retarget.
- Windows restricted shared-slot flow: `SERVICE_CMD_GET_SNAPSHOT` accepts a
  coherent `SERVICE_REQUEST_FLAG_SHARED_SLOT` selector so a non-admin caller
  under the shared-only policy can perform an authorized read-only switch to
  the published slot's GPU (still subject to the active-owner guard) and fetch
  a fresh READY snapshot before Apply; Apply checks the published GPU binding
  before `service_explicit_supersede_automatic_work_locked()` so a refused
  request cannot cancel pending recovery.
- Tests: `15600-15629`, `15637-15638`, `15641-15646`, `15652`, `15656` (route
  table, wire rule including shared-slot snapshot selection, resolver, serving
  decision, published binding, reset owner policy, and published answer),
  `15647-15651`, `15654-15655`, `15657-15658` (Windows production route gate,
  file-write recheck, restricted shared-slot client/service flow, and GUI
  selection sync),
  `15630-15636`, `15639-15640`, `15653` (production daemon handler: refused
  routes never reach the handler or the backend; the state read still switches;
  a boot profile may still bind another card; refresh binding; Linux refuses
  Windows shared-slot selection flags).

## 2026-12-26: Correction pass on the audit fixes after an independent review

All seven review findings were confirmed against the code and fixed at their
cause. The entry below describes the first pass; where the two differ, this one
is current, and so are the topic pages.

- Linux Apply/Reset: the rollback result now picks the durable record before
  anything is written. The first pass wrote UNCERTAIN over an ACTIVE record it
  had just restored, which left a window and ignored a failing write.
- Windows restart: a restart request wakes only the main thread. It used to
  raise the workers' stop event, so a restart taken back by an Apply had already
  ended the lifecycle worker. The stop decision moved under the runtime lock:
  taken before it, a restart withdrawn meanwhile became a full stop.
- Windows helper preparation: one lock and condition variable replace the flag
  plus event. The updater captures its settings under the config lock, and the
  load now uses the same lock order.
- Linux setup: script and binary share one lock file held to the end of the
  script; a refused removal cleans up nothing.
- Linux crash log: the handler's descriptor number stays open for the process.
- TUI: a malformed escape sequence is discarded as a unit. X10 mouse reports and
  console function keys were found to leak their payload the same way.
- Tests: the pipe, uninstall, end-of-input and crash-descriptor cases did not
  run the code they were named for; each was replaced by one that does and that
  fails against the first pass.

## 2026-12-26: Comprehensive codebase audit fixes across Windows and Linux

- Windows service pipe, impersonation, and locking (`4dd35e5`): worker 0 now
  claims `FILE_FLAG_FIRST_PIPE_INSTANCE` exclusively before secondary workers
  start and before readiness is signalled, with watchdog respawn for missing
  workers; `ScopedPipeClientImpersonation` terminates the service process fail-
  closed if `RevertToSelf()` fails; `debug_log`, `record_ui_action`, and
  `debug_log_on_change` now carry compile-time printf format checks (11 format
  mismatches resolved, plus an auth-pointer format bug in runtime identity);
  the debug-log file lock initializes via `INIT_ONCE`; account config locks use
  a per-acquisition atomic suffix on their private namespace alias; and
  `g_app.configPath` reads plus service user-path publication are synchronized
  and staged cleanly.
- Windows service lifecycle, recovery, and state locking (`b42a484`): the
  watchdog re-checks stop/restart flags at loop top and after clearing
  `g_serviceStopEvent` on a superseded wake; poisoned-runtime emergency restart
  coordinates with in-flight or already-prepared helpers via `INIT_ONCE`-backed
  `g_serviceRestartPrepareDoneEvent` and clears terminal SCM checkpoint/wait-
  hint fields; `service_lifecycle_inbox_cancel_automatic_work()` preserves PnP,
  suspend/resume, and logoff events; session-note persistence distinguishes
  `UNKNOWN_OR_FOREIGN` disk state and retries failed syncs on watchdog ticks;
  the recovery ledger fails closed on outer mutex acquisition failure; operation
  record loads reject trailing bytes; and `g_serviceActiveDesired*`, profile
  metadata, `stop_fan_curve_runtime()` resets, fixed-fan apply timestamps, and
  pipe response copies synchronize under `g_appLock`.
- Windows fan hysteresis, NVML/DXGI probes, and SYS/VIDEO sync (`e3ef24b`):
  `fan_curve_windows_tick_target()` holds the applied duty and anchor
  temperature across 15 s re-verify ticks while hysteresis blocks a drop;
  `main_runtime_nvml.cpp` releases its NVML init reference on selection failure;
  DXGI adapter enumeration loops on `SUCCEEDED(...)`; `nvapi_enum_gpu()` rejects
  `count > 64`; and `control_state_merge_policy.h` preserves `hasSysClkOffset` /
  `hasVideoClkOffset` and readback validity into `g_app`.
- Windows config, profiles, updater, installer, and GUI (`0a75d76`):
  `config_sections_merge_text()` inserts `\r\n` when preserved INI text lacks a
  trailing newline and splits parent directories on either `\` or `/`;
  `copy_preserved_ini_section_keys()` grows dynamically up to 256 KB, fails
  closed on overflow, and strips `\r`/`\n`; machine slot copies load source
  slots with `PROFILE_READ_FOR_OWNERSHIP`; updater worker startup captures
  `requestingSessionId` and snapshots `highestSeenVersion` under
  `GcUpdateStateLock`; installer scratch DACLs include `OICI`; post-update GUI
  relaunch drops elevated `TokenElevationTypeFull` tokens to their linked
  token; logon task names and paths are redacted in diagnostics; and GUI/XBAR/
  startup-task edge cases are resolved.
- Linux daemon, crash-log fd safety, fan handback, service removal, and TUI
  (`64e6ec5`, `aaf3b89`): `SERVICE_CMD_RESET` persists
  `LINUX_DAEMON_RECORD_UNCERTAIN` on persistence + rollback failure; crash
  breadcrumbs use process-wide inline slots, `dup3(..., O_CLOEXEC)`, and
  detach-before-close fd synchronization; `EMFILE`/`ENFILE` without a reserve fd
  exits cleanly non-zero; `getrandom()` retries `EINTR`; operation loads require
  exact size; scoped auto-restore retires an unowned fan marker; fan worker
  timed-waits check `waitResult == 0`; fan ownership latches
  `HANDBACK_INCOMPLETE` if the in-flight marker store fails and syncs in-memory
  `handbackAttempts`; VF table bounds overflow fails closed and
  `setGpcClkVfOffset` verifies via global readback; `linux_service_remove()`
  acquires `LinuxServiceInstallLock` and `greencurve-setup.sh` removes all three
  systemd units in its uninstall fallback; `linux_tui_input_policy.h` exits on
  stdin EOF/fatal read errors and bounds escape/Alt-key/SGR decoding; TUI fan-
  curve edits refuse invalid temperature bounds and dropping below 2 enabled
  points; and `export_live()` checks `ferror()` before flushing.
- Test-fixture fix (`1b2a2b5`): RAII-initialized `g_appLock` ahead of
  `run_reset_handoff_cases()` in `tests/fan_handback_runtime_tests.cpp` and
  corrected `SERVICE_OUTCOME_SEVERITY_SUCCESS` in
  `tests/linux_daemon_state_regression.cpp`.
- Verification: `python build.py --test`, `python build.py --test --asan`,
  `python build.py --tidy` (0 new findings), WSL native Linux execution of
  `linux_setup_tests`, all four Linux fixtures, and the `libstdc++` Linux pure
  regression harness, plus full plain `python build.py` deliverable build all
  passed. Hardware GPU, live SCM service, and live installer/updater runs remain
  software-verified only.

## 2026-12-24: Follow-ups to the config lock scopes and the cross-boot pause

- Config lock: the service shares no lock with an account's unelevated GUI, so
  it no longer writes that account's `config.ini`. `[runtime]` and
  `[vf_tail_floor]` moved to `gpu-records.ini` in the service data folder.
  Rejected: taking the account lock around those writes, which would let any
  process of the account delay an Apply or Reset.
- Config lock: a timeout during the logon transaction hands the busy mutex to
  the lifecycle worker, which waits on it and retries. Before, only a change of
  the file woke it.
- Shared bank: an unelevated reader takes one slot between two equal file
  identities instead of relying on a lock it does not hold.
- Windows pause: a marker can outlive an orderly end (pending handback at
  shutdown, a stop cut short, a suspended or Fast Startup session never
  resumed). The service notes that end beforehand, bound to the boot token.
- Linux pause: a build that does not know `boot-end.bin` can run in between. An
  install rollback removes the record; after a downgrade the start recognises it
  by the boot the restore guard names. The record gained that boot (version 2;
  version 1 was never released and reads as unreadable, one pause).
- Release tooling: the lock tool compares binary SIDs and refuses an unbounded
  wait before it looks at the platform, so its self-tests run on Linux too.
- Verified by tests only: no power event, shutdown, install rollback or
  downgrade was run on a real machine.

## 2026-12-24: Linux boot-end record closed against a manual stop and upgrades

- Follow-up to the entry below, which accepted three limits; two are closed
  and one narrowed. The daemon's own orderly stop no longer marks the end:
  a graceful stop keeps the clocks, so after `systemctl stop` a hang later in
  that boot used to read as clean. The clean end is now SHUTDOWN, written only
  when the new static `greencurve-boot-end.service` stops (the daemon unit
  `Requires=`/`After=` it; `DefaultDependencies=no`, early-boot ordering,
  `Conflicts=shutdown.target`, `IgnoreOnIsolate=yes`, no `ExecStart=`). Its
  `ExecStop=greencurve --boot-end-shutdown` takes the daemon's instance lock
  without waiting and records nothing while a daemon still holds it.
- Narrowed, not closed: a panic during shutdown is now missed only after every
  regular service has stopped (the unit runs just before the local filesystems
  unmount); nothing can be recorded later while `/var` is writable.
- Upgrades: the first start of this build finds no record. It arms APPLIED when
  the active-settings record exists (every package upgrade restarts a running
  daemon inside the boot), and pauses when the older build's guard shows a
  start-time replay in another boot whose daemon never stopped in order (that
  count is read before the adopt resets it). A same-boot SHUTDOWN (the unit
  stopped mid-boot) re-arms at the next daemon start.
- Rejected: detecting a system shutdown inside the daemon (via systemd's
  manager state) still leaves "manual stop, then a clean reboot" unrecorded, so
  every such reboot would pause; utmp/wtmp shutdown records are not on every
  distro.
- Tests 15084-15097 added and 15040-15079 reworked, state-fixture codes 32-37
  (the verb over the real lock and store) and an `EWOULDBLOCK` check in code
  25, gate `check_boot_end_record()` rewritten for the unit on every install
  path. Seven policy/runtime mutations each fail a test. `--test` passes; the
  Linux fixtures and the cross-linked harness ran under WSL (exit 0), and
  `systemd-analyze verify` (systemd 262) accepts the three packaged units
  (checked to report an injected bad key). No unit was installed or started,
  and nothing ran on a Linux machine with a GPU.

## 2026-12-24: Linux pause after a boot that ended with settings applied

- Follow-up to the Windows other-boot pause below. The Linux per-boot
  crash-loop guard resets at every new `boot_id`, so a setting that ended a
  boot soon after the start-time replay was applied at every boot. A graceful
  Linux stop keeps the clocks, so there is no marker to leave behind; the
  daemon now keeps `boot-end.bin` (`linux_boot_end_policy.h`,
  `linux_boot_end_runtime.h`): APPLIED before an explicit Apply or automatic
  restore writes, STOPPED first thing on the orderly stop, RELEASED after a
  committed Reset. A start that finds APPLIED from another boot latches the
  sticky `AUTOMATIC_APPLY_FAILED` lockout (persisted before the record is
  consumed), so the boot replay is refused until an explicit Apply or Reset.
- Decision, clean end = SIGTERM/SIGINT reaching the serve loop. The unit keeps
  systemd's default `shutdown.target` dependencies, so every reboot stops it
  that way; the mark is written before the slow teardown so a stop-timeout
  kill does not turn a normal reboot into a pause. Gated.
- Accepted limits: a manual `systemctl stop` (clocks kept) followed by a crash
  in that boot, and a panic during shutdown after the daemon stopped, read as
  clean. The first boot after upgrading has no record and does not pause.
- The Linux name of `AUTOMATIC_APPLY_FAILED` ("an automatic write failed at the
  hardware") was untrue for this arm and for the unreadable-guard and
  uncertain-state arms; it is now "paused for safety until an explicit Apply
  or Reset" (the failed write's cause still prints beside it).
- Tests 15040-15079 (native and Linux harness), request-level 15080-15083
  and state-fixture codes 26-31 (Linux harness), gate
  `check_boot_end_record()`; the pure tests and the gate were mutation-checked
  (testing.md). `--test` and the plain build pass; the cross-linked Linux
  fixtures and harness also ran under WSL (exit 0). Not run on a Linux
  machine with a GPU, and no daemon was started.

## 2026-12-24: Service-owned locks, config lock scopes and the pipe client grant

- The lockout and recovery-ledger locks now follow the rule in windows-architecture.md, "Security" (protected DACL, owner/DACL check before any wait, bounded wait, fail closed); tests 15010-15020, gate `_check_service_private_locks()`.
- The config transaction lock is now per account plus a privileged machine lock (windows-architecture.md, "Logon behavior"); tests 15100-15110. The pipe grants clients read, write-data and write-attributes only; fixture 740-746.

## 2026-12-24: Service behaviour during a driver stall before a bugcheck

- Field log (Windows, RTX 5070, driver 621.47, HAGS on): a GPU stress load
  set off a GPU firmware reset (nvlddmkm event 153 burst), then a 0x119
  bugcheck. Green Curve's fan pulse took the runtime lock at once (heartbeat
  and post-acquire progress stamp in the same millisecond) and then sat in
  nvml.dll; in the kernel it waited (via DxgkEscape) on an NVIDIA driver
  lock held by another process destroying a hardware queue. Nothing in the log ties the stall to the tuning.
- Fixed: a telemetry read that gave up logged "runtime lock busy (recovery
  reapply in progress)" though no recovery had run. The lock now records its
  holder (`service_runtime_lock_holder.h`); the busy line, the wedge watchdog
  lines and the abandoned-mutex line name it. Tests 14940-14952, gate
  `check_runtime_lock_holder()`. Also seen: that read's 250 ms wait returned
  after 1125 ms, i.e. the whole system stalled, not just the lock.
- Checked, no change: the watchdog's controlled recovery touches no hardware
  in the old process (file/process work only). The replacement process can
  only start after the old one has fully exited, which a thread stuck in a
  kernel wait delays; once started it hands the fan back to driver auto and
  replays the profile as soon as NvAPI/NVML initialize and the GPU is selected
  (proof mature, ledger below threshold). There is no separate "driver has
  finished resetting" gate for a reset without device removal. Whether it got
  that far before the bugcheck cannot be told from the user log; the
  bugcheck dump (admin-only) would show the process list.
- Fixed: the commit path of the poisoned-runtime restart exited without
  draining queued log lines, so its "committed" line could be lost (the log
  ended just before it here; on 2026-12-01 it survived by timing). Both exits
  of `service_emergency_restart_from_poisoned_runtime()` now drain to the
  write-through crash breadcrumb first, as the ordinary-restart exit did.
- Checked: the profile re-applied at logon after the reboot by policy (logon
  applies unless the sticky lockout is set; nothing latched it because the
  controlled restart had been prepared). The recovery ledger is committed
  write-through before its log line, but it only counts same-boot entries
  within 5 awake minutes and is never consulted for a logon apply.
- Found: `SystemBootEnvironmentInformation`'s BootIdentifier is the same value
  across reboots on the field machine (all proof records over two weeks of
  daily boots, and the boot after the bugcheck, carry one value; it looks like
  the boot-loader entry's id). Every Windows "same boot" check (ownership
  marker, proof stamp, controlled-recovery authorization, recovery ledger)
  treated a later boot as the same boot; here the marker left by the crash most
  likely ran a full handback at the next boot instead of being discarded
  (unconfirmed: those lines are in the SYSTEM-profile early log).
- Fixed (same day, at the maintainer's request to implement the recommended
  follow-ups): the boot identity is a per-kernel-session token in the class
  string of a volatile HKLM key (`service_boot_session_policy.h`, tests
  14960-14985); a marker from another boot now also pauses automatic restore
  until an explicit Apply, so settings that ended a boot are not applied again
  at the next logon unasked; a rejected acquisition after runtime poison no
  longer zeroes the lock owner's bookkeeping (a wedged holder that came back
  could otherwise fail its own release, latch a lockout and exit with the
  wrong code under a controlled restart). Not run on hardware.
- Not changed, deliberately: the controlled recovery's replay still starts as
  soon as NvAPI/NVML respond. A reset without device removal sends no signal
  that it finished, a timed settle would be a guess, and the 10-minute proof
  plus the 3-in-5-minutes ledger already bound it. Linux has no cross-boot
  equivalent of the pause (its daemon keeps the clocks across a graceful stop
  by design); left as an open question.

## 2026-12-11: Stable 0.34.0 released with signed updater manifests

- Released `0.34.0` from `56b4fb9a1e407de0d85e7761c6885ae248df4069` after CI
  run `48715170131` passed. Release workflow `48718781656` created the signed
  tag, published 30 assets, attested them, and posted a `success`
  `Provenance & Attestation` status.
- `tools/release_post.py` (`--dry-run` then live) verified both installers'
  checksums and exact-commit provenance, signed the floorless v1 and v2
  manifests, uploaded all four updater assets (34 total), and passed anonymous
  delivery, installer hash/redirect and `CHANGELOG.md` body checks.
- The native policy harness against the live manifest returned `AVAILABLE` for
  every public release 0.23..0.33.0 on x64 and arm64, `UP_TO_DATE` for
  0.34/0.34.0 and `REJECTED` for 0.34.1/0.35.
- A production 0.33.0 client updated itself through the Updates dialog to
  0.34.0 and replayed 674/674 exported settings fields (0 diffs). Arch remote
  digests were repinned from the published assets.

## 2026-12-11: Isolated two-hop updater release simulation for 0.34.0

- Ran the prescribed isolated two-hop updater simulation
  (`update-procedure.md` Section 10, `tools/simulate_release.py`) for candidate
  0.34.0 against the throwaway test clone, using the offline simulation key.
- Baseline 0.33.0 was built from git tag `0.33.0`, repointed to the test
  channel, installed silently, and confirmed to find no manifest before Hop 1.
- Hop 1 published candidate 0.34.0 (`HEAD`); the live 0.33.0 Updates dialog
  verified the v2 freshness envelope, staged and installed 0.34.0, relaunched
  the GUI, and replayed the captured settings with 674/674 exported fields
  matching (0 diffs).
- Hop 2 published 0.34.1; the newly upgraded 0.34.0 client detected, verified,
  installed and relaunched 0.34.1 with 674/674 fields matching (0 diffs), so
  the new updater code has not regressed.
- Teardown deleted both test releases, returned the test clone to private, and
  restored `highest_seen_version` to 0.33.0 with the service stopped and the
  applied settings carried across. The production repository's refs and the
  0.33.0 release assets were byte-identical before and after; no production
  asset, tag or manifest was touched. Details: updates.md, "Testing a release
  without publishing one".

## 2026-12-11: Re-selection repeat count survives a cleared GPU binding

- Review of the per-request log summaries: the peer table flushed its counts at
  shutdown, but the same-adapter re-selection tracker lives in `LinuxGpuState`
  and was zeroed with it, so up to one interval of repeats went unreported on
  rebind, re-init and daemon exit.
- `linux_backend_shutdown()` is the one place every binding is cleared, so it
  now reports the pending count (`final`) first; a binding without repeats
  stays silent. Tests `14920-14921`, gate in `check_debug_log()`.
- The user-facing note for these summaries moved to the unreleased changelog
  section, where the change ships. Stale risk: the summary lines are still not
  checked against a live daemon.

## 2026-12-11: Linux TUI selects, loads and applies in separate steps

- A notebook user asked whether stepping the footer's slot arrows also applied
  the profile. The arrows and `[`/`]` now only select; `L` loads and `G`
  applies, both shown as buttons at every size.
- Consequence handled with it: the selected slot and the editor's slot can now
  differ, so the footer names both and Save asks before replacing a saved slot
  the editor did not come from.
- Below 72x24 a mini view (down to 40x8) replaces the resize notice. Under
  40x8 every key but `Esc` and `q` is dropped; `g`, `s` and `l` used to act
  there with nothing on screen.
- Verified with the harness and in a pseudo-terminal without a daemon. Stale
  risk: not yet driven against a live daemon. Details: config-profiles.md
  "Linux TUI slot selection, Load, Save and the editor's slot" and
  linux-scaffold.md "Responsive sizing".

## 2026-12-08: Code-review hardening of tail-floor, service locking, and GUI offers

- Review of the post-0.33.0 changes (2026-12-07..08) and adjacent v40 live
  sensors turned up several concurrency, baseline, modal-loop, and edge-case
  gaps:
  1. **Tail-floor & mismatch hardening:** `apply_tail_floor_after_flatten()`
     and `apply_verify_curve_targets()` now require `!wroteIncomingGpuScalar`
     so a dedicated scalar GPU offset that shifted `originalCurveFreqkHz` never
     poisons persisted tail floors or stock mismatch text;
     `vf_tail_floor_update()` clears a stored floor only when the written
     negative depth actually took effect (never on `effectiveMinKHz >= 0`);
     `vf_tail_floor_policy.h` and `service_vf_tail_floor.h` share the same
     written-depth/sample-count bounds and reject all ASCII whitespace;
     `curve_target_mismatch_format()` avoids double-negative wording when
     `appliedKHz >= 0`; `curve_plan_set_window()` requires `low > 0` for
     `windowLowShown`. Tests `14816-14819`.
  2. **Service locking & zero-alloc sensor readout:** synchronized
     `g_app.vfTailFloor` in `vf_tail_floor_plan_khz()` and
     `vf_tail_floor_record_measurement()` (with a second
     `vf_tail_floor_should_load_from_config()` check under `g_appLock` in
     `vf_tail_floor_load_if_needed()` to prevent stale disk overwrites) and
     `g_app.liveSensors` in `service_refresh_live_sensors()`, keeping all disk
     I/O outside `g_appLock`. Factored `live_sensor_readout_from_fields()` in
     `live_sensor_strip.h` so `live_sensor_readout_from_app()` no longer
     heap-allocates a 4.6 KB `ServiceSnapshot` per telemetry tick and paint.
     Test `14626`.
  3. **GUI offers, tooltips, TUI & changelog:** `gui_curve_window_use_pin()`
     now bounds-checks `g_app.lockedVi`, and every modal offer re-validates
     editor rows (and post-refusal draft matching) after `gc_message_box()`
     returns; `curve_plan_post_refusal_lock_matches()` keeps tracking locks
     matching when a failed Apply drops the GPU from a shaped offset back to
     stock; pre-Apply and post-refusal offers now also run for lockless
     point-only requests (`Adjust Curve`); `CurveAnchorWindow.interpolated`
     distinguishes interpolated/scalar-shifted tooltip bases from aligned stock
     snapshots; `tui_loaded_slot_matches_active()` normalizes `profile`
     symmetrically; trimmed the first `CHANGELOG.md` Unreleased bullet under
     the 240-char limit. Tests `14820-14824`, `14731`; gates in `tools/ui_gates.py`.

## 2026-12-08: Tail-floor startup load, post-refusal offer, and stock-estimate Pin

- Report: an 820 mV / 1725 MHz flat tail (+300 MHz GPU offset, exclude 56) on
  an unshaped curve got no pre-Apply "Adjust Lock" dialog and was refused by
  the service with a plain OK box, even though the `-1005 MHz` tail floor had
  already been measured and stored in `config.ini`.
- Root cause: `service_resolve_active_user_paths_for_startup()` resolved
  `g_app.configPath` at service boot without calling
  `vf_tail_floor_load_if_needed()`. Subsequent GUI pipe requests hit the
  cached session in `resolve_service_user_data_paths()` (`userPathsChanged ==
  false`), so `if (userPathsChanged) vf_tail_floor_load_if_needed();` in
  `main_service_pipe.cpp` never ran. Snapshots published `vfTailFloor valid=0`
  after every service restart until an Apply ran `vf_tail_floor_plan_khz()`.
- Fixes:
  1. Load the stored tail floor in `service_resolve_active_user_paths_for_startup()`
     and unconditionally on pipe requests (guarded by the zero-I/O
     `vf_tail_floor_should_load_from_config()` per-path `strcmp` check,
     synchronized under `g_appLock` while file I/O stays outside the lock).
     Tests `14800-14804`; gates in `tools/ui_gates.py`.
  2. Offer Pin over a `STOCK_ESTIMATE` when no flat-tail clock holds at that
     voltage (and no point fixes exist), with `pinHolds` keeping the full
     45 MHz estimate headroom. Tests `14805-14809`.
  3. On a failed manual Apply, re-plan the rejected request against the newly
     adopted service snapshot (exact unshaped or stock estimate if recovery
     restored a shaped curve) and, when the draft still matches, present
     "Adjust Lock" beside the service's own outcome/recovery text via
     `curve_plan_post_refusal_format_prompt()` instead of an OK box. Tests
     `14810-14815`; gates in `tools/ui_gates.py`.
- GUI modal flows are verified by pure policy tests, source gates, and full
  builds; live click-through on hardware is pending.

## 2026-12-08: Accepted lock offers keep a pending GPU offset

- Report: flatten at 820 mV (stock 1425 MHz), GPU offset +1000 MHz from
  point 56, Apply. The edge offer proposed 2410 MHz (limit 2425) and "Yes"
  said "Lock set to 2410 MHz", but the editor held an absolute 1410 MHz lock.
- Root cause: the offer typed the tracked anchor base moved by offer minus
  request (1425 + 2410 - 2425). The typed edit itself ends tracking, so the
  pending offset no longer applied to the lock. All three offers (window,
  edge, estimate) shared that setter. Found from the debug log
  (`lockTarget=1410 tracks=0` right after the offer).
- Fix: type the offered clock itself, then check the draft's resolved
  target (`curve-window: lock field ... typed= resolved=`, `MISMATCH` and a
  warning when they differ). ui_gates.py pins it; tests 14798-14799 pin the
  pending-target contract it relies on. The Win32 field path itself has no
  unit harness; the gate fails on the old formula.
- No changelog entry: the offers are not released yet.

## 2026-12-08: Lock and point offers over a curve that carries offsets

- Gap: with offsets programmed (an applied profile, a global offset through
  the curve), the GUI's plan proves nothing, so no offer; the service resets,
  refuses after the reset and recovery leaves the GPU at defaults.
- Change (agreed with the maintainer as a guarded form): the GUI re-plans
  over its stock-base estimate (`curve_plan_estimate.h`, evidence
  `stock-estimate`) and offers the same fixes when every graphics base is a
  reading or from the aligned stock snapshot (`VfStockBaseEstimate.guessed`
  new), no separate clock offset is active, and every issue misses by more
  than 30 MHz; offered clocks keep 45 MHz; always Yes / No (apply as asked)
  / Cancel; the hover text says "estimated" and keeps the same 45 MHz.
  Tests 14780-14797.
- Open: the estimate's real error on hardware is unmeasured; 30 MHz is the
  estimate's own cache tolerance (15) plus alignment, not an observation.
  With a uniform global offset applied as the driver's separate offset the
  estimate is not used at all.

## 2026-12-08: Typed points beyond the range in the lock message and offer

- Report: a 2600 MHz flat tail at 820 mV with 2540/2570 MHz typed at
  810/815 mV gave "... 1 further constraint also fails. Nothing was changed."
  with no offer. The log showed the hidden issue: both typed points needed
  more than the +1000 MHz maximum (810 mV stock 1245 MHz).
- Change: the planner keeps every typed point beyond the range (first 8,
  `pointLimits`); the message names each with the clock that holds there
  and describes further proven issues while they fit (128 bytes kept for
  the service's recovery sentence); the "Adjust Lock" offer moves the lock
  and those points together and is re-planned before it is shown, so it
  never trades one refusal for another. Details: gpu-backend.md,
  "Stock-drift headroom"; windows-ui-layout.md, "Point fixes in the same
  offer". Tests 14760-14777.
- Asked: does it work with a global offset and "exclude first N"? The
  limits do not depend on it (typed points and the lock are absolute
  targets against their own stock clock; test 14767-14768). Offers still
  need an unshaped curve: with any offset programmed at Apply time the GUI
  plan is an estimate and only the service's post-reset check reports.
- Not verified on hardware yet.

## 2026-12-08: Stock-drift headroom for the lock window

- Report, on the build with the lock window: "The flat tail point at 825 mV
  verified at 2497 MHz instead of the requested 2507 MHz."
- Log analysis: the user asked for 2600 MHz; the "Adjust Lock" offer set the
  window top, 2507 MHz (post-reset stock 1507 + the +1000 MHz maximum). The
  driver read +1000 MHz back on the anchor, but the point sat at 2497 MHz:
  its stock clock had fallen to 1497 MHz during the Apply, the correction
  wanted +1010 MHz and was clamped, and verification undid the Apply. The
  offer and the hover text had presented a limit as a safe clock.
- Change: shown and offered clocks keep 15 MHz inside every limit (refusal
  sentence, clock and Pin offers, hover text); Apply offers to move a lock
  that sits within that headroom of a limit (Yes moves it, No applies as
  asked); the post-write text names the drift and the clock that holds.
  Details: gpu-backend.md, "Stock-drift headroom". Tests 14740-14759.
- Not verified on hardware yet. The dialog flow is covered by the pure
  offer and text tests only.

## 2026-12-08: Measured flatten-tail depth and lock clock guidance

- Report: a FLATTEN at 800 mV / 1162 MHz (the stock clock there), then at
  1230 MHz, both failed after writing and recovering, with a message in kHz
  ("needs -2538000 kHz, range -2500000..1000000") that named no clock that
  would work.
- Log analysis: the planner had called both requests representable
  (`tailLowerBound` 687/702 MHz from the widened -2500 MHz range). The driver
  read the uniform -2500 MHz back but lowered every tail point by exactly
  1005 MHz (stock from the post-reset baseline and a saved capture), so the
  tail could not drop below ~2182 MHz while 800 mV reaches at most 2162 MHz:
  no flat tail at 800 mV works at any clock. The message's base was live
  minus programmed offset (3700 MHz for a 2205 MHz point).
- Change: the apply measures the depth after a failed flatten, stores it per
  VF topology and driver build, and the planner judges FLATTEN tails with it
  (pre-write precheck, post-reset backstop, GUI draft); protocol v41 carries
  it to the GUI. Plans return the anchor's clock window and pin fit;
  messages state the window and a pin alternative; the GUI offers "set to the
  nearest working clock" or "switch to Pin" on Apply and shows the window in
  the lock tooltip; post-write mismatch text uses the real stock clock in MHz.
  Details: gpu-backend.md, "Measured flatten-tail depth"; windows-ui-layout.md,
  "Lock window offer". Tests 14630-14689.
- Not verified on hardware yet: the learn -> refuse-before-write -> offer
  path. Linux neither measures nor uses the depth (shared wording only).

## 2026-12-07: Linux TUI loaded-slot verdict and unsaved-edit prompt

- Same notebook report, after the quick-switch build: switching back to the
  running slot showed staged differences and enabled Apply, and switching
  after any load asked to discard edits nobody made.
- Root causes: the dirty flag field-compared a loaded slot with the daemon's
  projected, scope-rewritten intent, which never matches; and the Load prompt
  used that same "differs from the GPU" flag as "unsaved".
- Fix: a loaded slot asks the shared intent matcher (moved out of the Windows
  unity build into `desired_active_intent_match.h`; the Windows function
  delegates, gates repointed) after dropping inert unwritable domains on both
  sides; a clean loaded slot stays in the editor; the prompt compares with the
  record last loaded from or saved to a slot; the load status says "not
  applied". Details: config-profiles.md, "Linux TUI loaded-slot verdict and
  unsaved-edit baseline". Tests 14710-14739; 9200/9202 now make a real edit.
- Not verified in a real terminal or against a live daemon; the harness runs
  the production apply-preparation, scope-upgrade, merge and scoped-plan
  policies instead.

## 2026-12-03: Stable 0.33.0 released with signed updater manifests and repinned Arch digests

- Released `0.33.0` from `4fb0e20c593fec8c708be2bcda53759eeb6b1a06` after all
  5 CI jobs passed (`47124558404`); release workflow `47130538479` signed the
  RPMs, attested all artifacts, created the SSH-signed tag (verified `valid`),
  published 30 assets, and posted `Provenance & Attestation` `success`.
- `tools/release_post.py` (`--dry-run` then live) verified both installers'
  checksums and exact-commit `release.yml` provenance, signed floorless v1 and
  v2 manifests (expires `2027-01-02 14:57 UTC`), uploaded all 4 updater assets
  (34 total), and passed anonymous delivery, installer hash/redirect, and
  `CHANGELOG.md` body checks.
- C++ `update_manifest_policy.h` harness against the live manifest confirmed
  `AVAILABLE` (`2`) for every public release `0.23`..`0.32.0` on both `x64`
  and `arm64`, `UP_TO_DATE` (`1`) for `0.33`/`0.33.0`, and `REJECTED` (`0`) for
  `0.33.1`/`0.34`.
- Repinned `packaging/arch/PKGBUILD` and `packaging/arch/PKGBUILD.bin` remote
  SHA-256 digests from the published `0.33.0` release assets.

## 2026-12-03: 0.33.0 release preparation and updater dry run

- Turned the accumulated `## Unreleased` notes into `## 0.33.0` (346 words,
  11 bullets; one bullet shortened to fit the 240-character limit), refreshed
  the download block and the `0.32.0...0.33.0` compare link. `VERSION`, both
  Arch `pkgver`s, the README examples and the index row now say 0.33.0; the
  Arch remote digests still name 0.32.0 until publication.
- New `tests/update_release_033_tests.cpp` (`14290-14295`) plus restore-decide
  `14296-14298`: every public release 0.23 through 0.32.0 is eligible on both
  architectures, `0.33`/`0.33.0` are current, `0.33.1` and `0.34` are refused.
- A full local build produced fresh 0.33.0 Windows x64 and ARM64 setups, `.7z`
  archives, Linux tarballs and eight distribution packages. A 0.33.0 v1
  manifest rendered from those exact setup bytes (both architectures,
  floorless) and the production policy header returned the expected decision
  matrix. A 0.33.1 hop-2 model returned `AVAILABLE` for 0.33.0, `UP_TO_DATE`
  for 0.33.1 and `REJECTED` for 0.34, so the two-hop chain is consistent.
- Full `python build.py --test` reaches the compiled suite but stops at the
  documented restricted-token DACL fixture (6606); the focused policy harness
  passes all cases. Nothing was published: `origin/main`, the 0.32.0 release
  with its 34 assets, the live v1/v2 signatures and the installed seen version
  are unchanged, and no tag or workflow run was created.
- The ECDSA signing steps and the live two-hop GUI checks were blocked in the
  restricted environment at that point; the signing was completed by the
  release above, the GUI hops were not re-run.

## 2026-12-02: clang-tidy ratchet failed on the new live sensor strip header

- Observed: the `windows` job failed in "Static analysis ratchet" on the
  2026-12-01 `main` pushes, with one finding outside the baseline:
  `source/live_sensor_strip.h:117:68` `clang-analyzer-security.ArrayBound`,
  "Out of bound access to memory after the end of the string literal". The
  `linux` job passed; the finding landed with the live strip commit
  (`15d3f5a`), the first change since the last green run.
- Root cause: a false positive, not a defect. `live_sensor_display_columns()`
  walked its `const char*` with
  `for (const unsigned char* p = ...; p && *p; ++p)`, and the formatter calls
  it with the separator literals `""`, `" "` and `"  "`. clang-analyzer's
  string-literal extent stops before the terminator and it does not constrain
  the terminator's load, so the walk reads as one element past the literal.
- Fixed in code, not baselined: the counter is now an indexed loop
  (`for (size_t i = 0; text[i]; ++i)`) with one up-front null guard, which also
  removes the `p &&` that re-tested an invariant on every iteration. Assertion
  14626 pins "", " ", two spaces, ASCII, the 2-byte degree sign, a 4-byte
  sequence and `nullptr`; a mutated counter fails it.
- Gate gap recorded: `--header-filter` does not suppress analyzer path
  diagnostics, so `source/*.h` code an analyzer check can reach is in the
  analyzed surface even though ordinary header warnings stay out. Verified with
  the pinned LLVM 22.1.6 clang-tidy; see testing.md ("Static analysis and CI
  release gates").
- Reproduced and verified locally on the pinned Windows clang-tidy (the local
  run printed the identical five findings and the same one new finding),
  including a differential check of the new counter against the old one over
  228 strings under ASan/UBSan.

## 2026-12-01: Linux daemon logged two lines per client poll

- Observed: with the TUI open, the daemon journal carried one
  `daemon: connection from pid=...` and one
  `linux_backend: restore identity uuid=fallback` line per second (222 of
  each in a few minutes); every Apply in the same session succeeded.
- Cause: one socket connection per request, and the
  `linux_backend_select_target()` fast path logging on every state read. The
  `fallback` verdict only meant the poll carried no stored UUID.
- Fix: per-peer connection table in the accept loop and a per-binding
  steady-state tracker for routine re-selection; stored-UUID restores still
  log every time. See linux-scaffold.md ("Per-request daemon lines
  summarized").
- Also asked: the TUI's `Service ... instance <large number>` is a random
  64-bit per-start nonce (`daemon_service_instance_id()`, `getrandom()`), used
  to reject mutations prepared against an earlier daemon; its size is
  expected.
- Open: the hardware check of the new summary lines needs the rebuilt
  package installed and the daemon restarted.

## 2026-12-01: Power-only Apply lost the slot tick (Windows)

- Observed: after a logon apply of an `absolute_with_origin` slot, a
  power-limit-only Apply ran as a full reapply (`curve change ci=70
  baseline=0`) and sent the live plateau as the lock target (2962 for a
  2957 MHz lock). The service then reported the intent as ad-hoc (`lock
  differs`), and a later Apply after Load reported "No changes to apply"
  because the GUI lock diff allows one grid step.
- Root cause: the applied baseline dropped zero-MHz projection and tail
  points. Fixed in `gui_applied_curve_baseline_policy.h`; details in
  windows-ui-layout.md ("The applied baseline resolves zero-MHz intent
  points").
- Follow-up: a no-change Apply with a loaded slot now applies the slot unless
  the service runs it exactly, and reports a true no-change on the status
  line instead of an error dialog. The service ownership matcher stays exact
  (a live-curve tolerance there would let the tick flip with boost); the GUI
  defers to it instead.
- Review follow-up: the pending (Apply enable) point diff now uses the same
  projection rule as the Apply diff; a forced loaded-slot apply claims the
  loaded slot rather than the combo selection; the verdict needs an
  authoritative service view. A reviewer concern that Apply stays greyed for
  a lock-only difference did not hold: the locked-tail points differ in the
  point diff (the reported log shows `points=51 firstCi=76` after Load).
- Gap closed at the maintainer's request: a legacy-loaded slot now feeds the
  same verdict into the Apply enable (cached ownership read at Load/Save), so
  differences outside the editor fields no longer leave Apply greyed.
- GUI paths compiled and gated only; not verified on screen.

## 2026-12-01: Review fixes for the day's sensor, quick-switch and readback work

- Windows profile-row `<`/`>` quick switch removed at the maintainer's request
  (the combo already reaches any slot); the Linux TUI keeps footer `<`/`>` and
  `[`/`]`, where no dropdown exists. config-profiles.md records the decision.
- Readback: a readable power target is now compared before the inert rule, so
  an externally lowered limit on a write-refused board reads as overridden
  (14525-14527). The fan rule could not shadow a readback; pinned by a test.
- TUI quick switch reads slot flags strictly (`tui_profile_slots_read()`):
  an unreadable bank is reported instead of being treated as all-saved
  (14563-14568). The header sensor toggle is registered only while a daemon is
  connected (14625).
- Windows: the live-sensors preference loads before its checkbox paints;
  Load keeps the combo on the loaded slot when `selected_slot` cannot be
  saved (`refresh_profile_controls_selecting()`). Both gated in ui_gates.py.
- GUI changes compiled and gated only; not verified on screen.
## 2026-12-01: Windows live sensor row in the graph header

- Second graph-header row under the GPU selector: "Live sensors" checkbox
  (`[ui] live_sensors`), the shared readout beside it, and a ring on the
  estimated VF point. `MAIN_LAYOUT_GRAPH_TOP_MARGIN_LOGICAL` now covers both
  child rows so the in-flight banner and plot start below them. Details:
  windows-ui-layout.md, "Live sensor row in the graph header".
- Not verified on screen (no GDI automation); compiled and gated only.

## 2026-12-01: Linux TUI live sensor strip and live exports

- Header row 2 (right of the GPU selector) shows the strip on every tab; `i`
  or a click switches back to the VF-point/phase line, remembered in
  `[ui] live_sensors`. Chosen over a dedicated row because 72x24 has no row to
  spare and row 2 holds no graph. `--dump-live`/`--json-live` print the
  readings and the labelled estimate. Tests 14600-14624 plus the graph-row
  matrix with the strip on. Details: linux-scaffold.md, "Live sensor strip".
- Not verified in a real terminal or on the notebook; the layout matrix and
  the formatter are executed on Windows only.

## 2026-12-01: Live sensor record (protocol v40) and the voltage estimate

- Same notebook report: the user undervolts with FLATTEN and cannot see the
  voltage actually used. NVML has no voltage getter, so the snapshot now
  carries live clocks, power draw, utilization and per-fan measurement masks
  (`ServiceLiveSensors`, protocol v40), and clients estimate the voltage from
  the live VF curve (`vf_voltage_estimate_policy.h`). Producers reuse the
  existing telemetry cadence (Linux state read; Windows telemetry request with
  a 500 ms floor). Tests 14570-14590. Details: gpu-backend.md, "Live sensors
  and the estimated core voltage".
- Not verified on hardware: NVML clock/power/utilization reads on the Pascal
  notebook (no power target there, so draw may still read), and how close the
  estimate is to the real core voltage.

## 2026-12-01: Quick profile slot switching (Windows and Linux)

- Same notebook report asked for faster profile switching while tuning.
  `<`/`>` around the slot on the Windows profile row and in the TUI footer
  (keys `[`/`]`) load the previous/next saved slot through the ordinary Load
  path, unsaved-draft confirmation included. The selected slot moves only when
  the load completes. Pure step policy `profile_slot_cycle_policy.h`; tests
  14550-14562 (`tests/profile_slot_switch_tests.cpp`). Details:
  config-profiles.md, "Quick profile slot switching".
- Not verified on screen: the Windows buttons' rendering/enablement and the
  TUI footer in a real terminal (layout matrix and executed load helpers only).

## 2026-12-01: Wide TUI layout keeps click targets off graph rows

- Same notebook report: with the terminal maximized (wide breakpoint) the VF
  tab's buttons "could not be clicked properly". The user's photo shows every
  row carrying Braille graph cells drawn shifted right by a fraction of a cell
  per glyph (the flat 975 MHz trace row pushed `Power target` about 20 columns
  right), i.e. the terminal draws fallback-font Braille without snapping it to
  the grid while mouse reports stay grid-based. Only the wide layout put the
  VF controls (and the fan settings) to the right of a graph on the same rows.
- Wide VF and fan tabs now draw the controls left and the graph right; a new
  layout-matrix test asserts no action rectangle follows a graph glyph on its
  row (`tests/tui_graph_row_hit_tests.cpp`, 14530-14538; 14531 fails on the
  previous layout at 140x36). The renderer logs breakpoint changes.
- Also fixed: `-Wformat` warnings in the TUI readback-change log line
  (`gc_u32` is `unsigned long` on LLP64 hosts where the harness compiles it).
- Open: the Braille fallback rendering itself is a terminal/font property;
  the graph's own click-to-select may still land slightly off the drawn trace
  in such terminals.

## 2026-12-01: Inert power/fan requests no longer read as partial Linux readback

- A Pascal notebook (GTX 1060 Mobile, self-test available domains `0x37`:
  power, fan and the advanced clocks refused by the driver) applied a saved
  FLATTEN profile cleanly (`4 phase(s), 0 failed`) yet the TUI header showed
  `READBACK PARTIAL`. Root cause: `compare_intent_to_readback()` marked
  board-default power and Auto fan as unavailable, while Apply, the daemon's
  mutation gate and the TUI gates treat exactly those requests as inert
  (`service_inert_request_domains.h`). Every saved profile carries both keys,
  so the header stayed orange after every profile apply or startup restore,
  and only fresh drafts that never owned power/fan were clean.
- The comparator now reports such domains in `inertDomains` (never checked,
  unavailable or diverged). The header banner, the TUI readback-change log
  line and `--dump-live` name the domains; `--json-live` adds
  `inert_domains`.
- Regression: `tests/intent_readback_inert_tests.cpp` (14510-14524); 14511
  fails against the previous comparator (`unavailable=0x48`).
- Open: whether a transient stale VF snapshot also contributed to the
  intermittent "sometimes" in the report is unverified; the named banner and
  log line now show it if it happens.

## 2026-11-28: Hard-pin tail no longer reported as a Linux hardware override

- A Linux hard-pinned profile (pin at 2957 MHz, +475 MHz offset prefix) was
  applied successfully (9 phases, 0 failed) but the TUI later showed
  `HW OVERRIDDEN` and `--dump-live` reported `overridden=0x30` with
  `max_vf_delta=103 MHz`. Root cause: `compare_intent_to_readback()` held
  every point at and above a HARD pin's anchor to the pin MHz, while the
  pin's offset-programmed tail follows the driver's temperature-dependent
  base curve (applied at 69 C, read at 35 C: +35 MHz at the anchor, +103 MHz
  at the top point, programmed offsets unchanged, clock still at the pin).
  The apply-time verifier already skipped that tail.
- `intent_readback_status.h` now leaves a HARD pin's anchor and tail out of
  the VF comparison (`intent_point_is_hard_pin_tail()`), without falling
  through to captured/explicit/offset rules; FLATTEN tails are unchanged.
  `IntentReadbackStatus` gained diverged-point count, first diverged point
  and skipped hard-pin point count; the TUI logs one
  `tui: intent readback diverged=...` line per readback-state change.
- Regression: `tests/intent_readback_hard_pin_tests.cpp` (14500-14509),
  modelled on the observed live table; the same fixture reports `0x30`
  against the previous header.
- Open: NVML has no locked-clock getter, so a hard pin with no other owned
  VF point reads as partial. A FLATTEN tail can also drift past the 30 MHz
  tolerance with temperature; a temperature-immune check would need the
  daemon to publish the offsets it programmed (protocol change).

## 2026-11-28: Stable 0.32.0 released with build attestations, signed updater manifests, and Arch digest repinning

- Released `0.32.0` from `00a2e8683ea2b82550faa2acf5c0aa8bdec73be6` after all
  5 CI jobs passed (`46146378842`). Initial release run `46148598203` failed
  pre-publish at `gpg --import` (`no valid OpenPGP data found`); re-uploading
  raw LF bytes to `RPM_SIGNING_KEY` resolved it and `release.yml` run
  `46148965991` succeeded, signing RPMs, attesting all artifacts, creating
  signed tag `0.32.0`, publishing 30 assets, and posting `Provenance &
  Attestation` `success`.
- `tools/release_post.py` (`--dry-run` then live) verified both installers'
  checksums and exact-commit `release.yml` provenance, signed floorless v1 and
  v2 manifests (expires `2026-12-28 13:27 UTC`), uploaded all 4 updater assets
  (34 total), and passed anonymous delivery and `CHANGELOG.md` body checks.
- C++ `update_manifest_policy.h` harness against the live manifest confirmed
  `AVAILABLE` (`2`) for every public release `0.23`..`0.31.0` on both `x64`
  and `arm64`, `UP_TO_DATE` (`1`) for `0.32`/`0.32.0`, and `REJECTED` (`0`) for
  `0.32.1`.
- Repinned `packaging/arch/PKGBUILD` and `packaging/arch/PKGBUILD.bin` remote
  SHA-256 digests from the published `0.32.0` release assets and updated
  `llm-wiki/updates.md` and `llm-wiki/build.md`.

## 2026-11-28: Isolated two-hop updater release simulation for 0.32.0

- Autonomously executed the prescribed isolated two-hop updater simulation
  (`update-procedure.md` Section 10, `tools/simulate_release.py`) for candidate
  0.32.0 against throwaway test repository `aufkrawall/green-curve-update-test`
  using the offline simulation key.
- Baseline 0.31.0 was built from git tag `0.31.0` repointed to the test repo,
  installed silently, and verified on the active GPU configuration (572 exported
  fields: +475 MHz selective curve offset, 2957 MHz flatten at ci 76, +3000 MHz
  memory, 85% power, XBAR/SYS/VIDEO offsets, and custom fan curve). Pre-Hop 1
  Update dialog check returned `"no published update manifest was found"`.
- Hop 1 published candidate 0.32.0 (`HEAD`) to the test channel; driven through
  the live `0.31.0` GUI Updates dialog (`Check now` -> `Install update` ->
  `Yes`), the client verified the v2 freshness envelope, staged and installed
  `0.32.0`, relaunched the GUI, and replayed `pending-update-restore.ini` with
  all 572 exported settings fields matching pre-simulation `0.32.0` (`0` diffs;
  the expected 102 tail `point76..point126_offset_khz` `-1000000 -> -2500000`
  floor expansion vs `0.31.0` confirmed).
- Hop 2 published follow-up patch `0.32.1` to the test channel; driven through
  the newly upgraded `0.32.0` GUI Updates dialog, the client verified, installed,
  relaunched `0.32.1`, and replayed settings with 572/572 parity (`0` diffs),
  confirming updater non-regression across protocol v29 -> v39.
- Teardown deleted test releases/tags (`0.32.0`, `0.32.1`) from
  `aufkrawall/green-curve-update-test`, reverted repo visibility to `private`,
  and restored `highest_seen_version` back to `0.31.0` with service-stopped
  settings carry-over. Reinstalled production-channel `0.32.0` locally with
  572/572 settings parity and invalidated simulation cache removed. Evidence
  archived under `dist/test-simulation/20261128-bc9c073/`.

## 2026-11-28: Clarify capture summary text for uniform VF offsets and unresolved zero core scalar

- Updated `profile_capture_summary()` (`source/profile_summary.h`) so a uniform offset across all populated VF points reads `+<N> MHz on all <M> points`, and an unresolved `0` NVML scalar (`CAPTURE_COMPOSITION_UNRESOLVED`) reads `No separate offset (included in Curve)` when paired with a uniform nonzero curve offset or `No separate offset (stock)` otherwise.
- Updated regression cases `9716-9717` (`tests/profile_capture_proposals_tests.cpp`) and `llm-wiki/config-profiles.md` / `llm-wiki/testing.md`.

## 2026-11-28: Fix AppData lock-index zero-initialization breaking live GPU offset detection at startup

- Reported after updating on RTX 5070 with an external `+100 MHz` global offset: `Import current GPU settings` now showed `+100 MHz on 127 points`, but the freshly restarted service reported `0 MHz` in the main GUI (`detect_live_selective` logged `tail=ci0(owned,plateau=0)` and `uniform offset=0 kHz`).
- Root cause: `AppData g_app = {}` (`source/app_shared.h`, `source/app_shared.cpp`) zero-initialized `lockedVi`, `lockedCi`, `observedLockCi`, `appliedLockVi`, and `appliedLockCi` to `0` instead of `-1`. Before any Apply or Reset ran, `vf_offset_detection_tail_start(..., g_app.lockedCi)` treated `ci >= 0` as an owned lock tail and skipped every VF point.
- Fix: added `-1` default member initializers (`guiLockTracksAnchor = true`) to `AppData`, cleared lock markers in `reset_gpu_runtime_selection()`, added `vf_live_offset_owned_lock_ci()` in `source/vf_live_offset_policy.h` for `uniform_curve_offset_khz()` (`source/gpu_backend.cpp`) and `detect_live_selective_gpu_offset_state()` (`source/main_gpu_state.cpp`), added tests `12475` (`tests/vf_live_offset_tests.cpp`) and `7107` (`tests/gpu_selection_sync_tests.cpp`), and pinned the invariant in `tools/ui_gates.py`.
- Verified via `python build.py --test` (all unit, cross-link, and wiki/security/UI gates passed).

## 2026-11-28: Exclude stock level tops and uniform offsets from capture flatten recognition

- Reported on RTX 5070 with an external `+100 MHz` global offset: `Import current GPU settings` classified the curve as `Flat at 3292 MHz from 1235 mV (+100 MHz on 125 lower points)` and recommended `Flat curve` while `Core clock` stayed disabled (`No offset (stock)`).
- Root cause: `profile_capture_prepare_proposals()` (`source/profile_capture_proposals.h`) still called `vf_recognize_flat_tail()` (which ignores per-point offsets and matches `exact && tail >= 1`) instead of `vf_recognize_programmed_flat_tail()` (`source/vf_flat_tail_recognition.h`), so the stock top two equal-frequency bins on RTX 5070 (`125` and `126` at `1235`/`1240 mV`) triggered a false-positive flatten over both stock and uniform global offsets. `Core clock` remains disabled because Windows/Linux live capture leaves scalar/VF composition `CAPTURE_COMPOSITION_UNKNOWN` (`CAPTURE_COMPOSITION_UNRESOLVED`), while NVML scalar readback on Blackwell reads `0` when the global offset sits in the VF table.
- Fix: switched `profile_capture_prepare_proposals()` and `detect_locked_tail_from_curve()`'s external diagnostic log (`source/gpu_backend.cpp`) to `vf_recognize_programmed_flat_tail()`, updated test `9712` to populate tail offsets, added regression cases `9716-9719` (`tests/profile_capture_proposals_tests.cpp`), and pinned both call sites in `tools/ui_gates.py`.
- Verified via `python build.py --test` (all unit, cross-link, and wiki/security/UI gates passed); live hardware dialog re-check remains with the user.

## 2026-11-28: Standby fan stash review follow-ups (Windows & Linux)

- Closed the Linux suspend window (`daemon_standby_window_close()`) on explicit
  Apply and Reset alongside `daemon_standby_fan_stash_clear()` so a wake
  without `--resume-restore` (disabled `greencurve-resume.service`, failed
  `nvidia-resume.service`, or explicit Apply before the resume unit) never
  leaves `linux_suspend_since()` open while awake; documented the disabled-unit
  limit in [linux-scaffold](../linux-scaffold.md).
- Restricted standby fan stash capture on both platforms to
  `SERVICE_FAN_FAULT_REPEATED_FAILURES`: confirmed fan stalls
  (`SERVICE_FAN_FAULT_STALL`) never capture a stash and explicitly drop any
  prior stash (including bypassing `keptForEpoch` on Windows).
- Fixed Windows `service_apply_desired_settings()` clearing
  `g_serviceStandbyFanStash` inside `service_fan_fault_clear()` before
  `service_standby_fan_stash_consume()` could log and consume it on replay, and
  gated restored saved-profile attribution in
  `service_lifecycle_attempt_standby_restore()` on
  `service_standby_fan_stash_should_restore_profile()` (`outcomeSeverity !=
  SERVICE_OUTCOME_SEVERITY_ERROR`).
- Fixed Windows `keptForEpoch` in `main_service_fan_fault.cpp` to require
  `service_standby_fan_stash_use(..., standbyEpoch, hadIntent, &previousDesired)
  == SERVICE_STANDBY_FAN_STASH_REPLAY`, preventing an automatic non-fan Apply
  in the same epoch from leaving stale OC/power in the stash.
- Added end-to-end `SERVICE_CMD_RESUME_RESTORE` stash-replay cases
  (`14400-14415`) in `tests/linux_daemon_commit_rollback_tests.cpp` plus
  stall/epoch/attribution tests (`14416-14426`) and tightened
  `tools/fan_gates.py`.

## 2026-11-28: Linux resume restore survives a fan lockout during the wake

- Follow-up to the Windows standby stash below. Linux differs: no suspend edge,
  and the worker's lockout enters the uncertain state, whose gate refused the
  whole resume restore (clocks included) until an explicit Apply/Reset.
- Fix: the window is the kernel's suspended-time offset
  (`CLOCK_BOOTTIME - CLOCK_MONOTONIC`) grown since daemon start or the last
  resume restore; a lockout inside it keeps the replaced intent, and the resume
  restore replays it once with only that lockout's uncertainty waived (tagged
  by a new uncertainty serial, re-checked after preparation). Capture requires
  driver auto handback and a durable UNCERTAIN record. Tests 14370-14399; gate
  `check_linux_standby_fan_stash`. Details in
  [linux-scaffold](../linux-scaffold.md).
- Rejected: exempting every fan-lockout uncertainty from the gate (would let an
  unattended restore re-take a fan that failed while awake).
- Open: a lockout that completes before the freeze is outside the window; not
  verified on a Linux machine or a real wake.

## 2026-11-28: Windows standby restore keeps a fan the runtime handed back during the wake

- Review of standby auto-restore: design sound (one coalesced full-intent
  restore per wake, readiness-driven, fan curve reasserts and drift-checks; the
  stall window restarts across the sleep gap on Windows via `GetTickCount64`,
  whereas on Linux `CLOCK_MONOTONIC` pauses across sleep and confirmed stalls
  are excluded from standby stash on both platforms). Gap: the service fan worker is
  not paused across suspend, so a handback between suspend and the restore's
  write rewrote the owned intent to driver auto and the restore skipped the fan.
- Fix: `source/service_standby_fan_stash_policy.h` (window from the real
  reducer state, capture predicate, replay decision) plus the handback stash in
  `main_service_fan_fault.cpp` and the replay in the standby restore. Tests
  14340-14366; gate `check_standby_fan_stash`. Details in
  [auto-restore-policy](../auto-restore-policy.md).
- Review follow-up: the stash is tagged with a reducer epoch instead of the
  suspend generation (a re-sleep before the restore wrote dropped it; explicit
  actions that left the intent value unchanged did not), and a resume under
  lockout now disarms the suspend (a stale armed suspend kept the window open
  while awake and let a late duplicate resume run an old restore). The restore
  wiring's intent choice and use-up rule are pure helpers with executed tests.
- Not verified on hardware; whether NVML fan calls fail after a real wake is
  open. Linux follow-up: done in the entry above.

## 2026-11-28: Zero steady-state `config.ini` I/O on Windows telemetry

- Audited why both `greencurve.exe` and `greencurve-service.exe` touched
  `config.ini` every 1-3 s on Windows (Linux already had zero telemetry config
  I/O): (1) `service_config_debug_logging_enabled()` read `[debug] enabled`
  uncached under `Global\GreenCurveConfigMutex-v2` on every pipe request while
  only `[debug] verbose` had a file-stamp cache; (2)
  `maintain_configured_gpu_selection_record()` called
  `config_section_has_keys(g_app.configPath, "gpu")` before its `adaptersChanged`
  early exit; (3) `sync_applied_profile_from_service_metadata()` called
  `GetFileAttributesExW` on every telemetry tick; and (4)
  `themed_checkbox_checked_state()` read `is_start_on_logon_enabled()` from disk
  on `WM_DRAWITEM`.
- Added host-neutral `source/config_steady_state_policy.h` and wired all four
  fixes: gated service pipe `[debug]` refreshes to session/path switches and
  non-telemetry commands with one unified stamp-cached `[debug]` reader
  (`debug_log_config_read_cached()`, short-circuiting on env overrides and
  absent files); moved settled-state checks before `config_section_has_keys()`
  in `gpu_selection_config.cpp` (re-checking on full sync only when the file
  stamp changed externally); added `g_app.localConfigWriteGeneration` and
  `AppliedProfileSyncStampScope(fromFullSync)` so telemetry ticks validate
  applied-profile ownership purely in memory while full syncs, profile actions,
  and opening the tray/Profiles menu still check disk for external edits; and
  switched `START_ON_LOGON_CHECK_ID` painting to `start_on_logon_enabled_cached()`.
- Covered by `tests/config_steady_state_tests.cpp` (`14300-14315`) and source
  gates in `tools/log_gates.py`. See `windows-architecture.md` and
  `debug-tools.md`.
- **Review follow-ups (3 commits):** preserved live `[debug]` flags on config
  lock timeout and armed `g_serviceDebugConfigRefreshPending` so telemetry
  retries until a clean read succeeds (`89c0e68`); added tri-state
  `config_section_presence()` and `lockFailedOut` on
  `load_configured_gpu_selection()` so transient lock timeouts never settle GUI
  `[gpu]` maintenance (`e8cc0b7`); reconciled external edits to
  `START_ON_LOGON_CHECK_ID` via `sync_start_on_logon_checkbox_presentation_from_cache()`
  and `gc_start_on_logon_click_target()`, gated menu-open applied-profile sync
  on READY authority (`gc_menu_open_should_sync_applied_profile()`), tightened
  the `localConfigWriteGeneration` comment, expanded native + pure tests
  (including a deterministic peer-thread `Global\GreenCurveConfigMutex-v2`
  lock-timeout fixture) to `14300-14331`, tightened the `log_gates.py` prefix
  check forbidding any config read before the GPU settled gate, and added
  failure-mode/stale-risk notes to `windows-architecture.md`.

## 2026-11-28: CI fixes for Windows MSYS gpg and openSUSE container hermeticity

- **Windows `RpmSigningTests`:** Git's MSYS2 `gpg.exe` / `gpgv.exe` / `gpgconf.exe`
  do not accept native `C:\...` paths in `GNUPGHOME` or path options when
  invoked from native Win32 Python when GnuPG for Windows is absent. Added
  `tool_path()` / `_tool_env()` in `tools/rpm_sign.py` (detecting `msys-2.0.dll`
  next to the executable and converting drive paths to `/x/...`) and applied it
  in `sign_header()`, `verify_header_signature()`, and
  `tools/linux_packages_tests.py` (`RpmSigningTests.setUpClass`), plus unit
  tests in `ContainerCheckTests`. Follow-up: switched `tool_path()` to
  `ntpath.splitdrive()`/`ntpath.normpath()` with an early return on already-
  POSIX `/...` paths so it works identically on Linux hosts (where `os.path` is
  `posixpath`) and stays idempotent when `GNUPGHOME` is already `/c/...` on a
  `D:\` working directory (previously `abspath("/c/...")` became `/d/c/...` and
  failed with `No secret key` on Windows CI); verified all 5 `RpmSigningTests`
  directly against Git's MSYS2 `gpg.exe`/`gpgv.exe`/`gpgconf.exe`.
- **Linux `linux_package_container_check.py` / `opensuse-leap-15.6`:**
  `zypper --non-interactive --no-refresh` still attempted to fetch uncached
  repo metadata in a fresh container (timing out at 900 s in CI), and
  `run_distro()`'s `TimeoutExpired` handler raised `TypeError` concatenating
  `bytes` `exc.stdout` to `str`. Added
  `zypper --non-interactive modifyrepo --disable --all` in
  `tools/linux_package_container_inner.sh` (matching `dnf --disablerepo=*`),
  decoded `exc.stdout` / `exc.stderr` in `run_distro()`, and added a mock
  `TimeoutExpired` regression test in `tools/linux_packages_tests.py`.

## 2026-11-28: Distro-tagged Linux packages; Debian/Ubuntu, Fedora, openSUSE

- Arch packages are now `greencurve-<v>-1-arch-<carch>.pkg.tar.zst`; new
  `.deb` (`-debian-<amd64|arm64>`) and `.rpm` (`-fedora-`/`-suse-<carch>`)
  packages built from one shared payload (`tools/linux_payload.py`) by
  standard-library writers (`deb_package.py`, `rpm_package.py`,
  `rpm_header.py`). CI and the release workflow check/attest all 14 packages
  (29 workflow assets, 33 with the updater assets).
- Validated by read-back parsers, 20 fixtures in
  `tools/linux_packages_tests.py`, libarchive listing and `sh -n`; pacman
  reads the renamed Arch package.
- Real package managers (rpm 6.0.1, dpkg 1.23.11, pacman 7.1 in WSL Arch):
  new `tools/linux_package_install_check.sh` runs install -> upgrade -> remove
  for all four formats in an overlay root; all checks pass. It exposed that
  the shared scriptlet skipped `groupadd` when `systemd-sysusers` exited 0
  without creating the group (dpkg/rpm have no sysusers hook); fixed and pinned
  by `GroupEnrollmentTests`. rpm 6's default policy refuses the unsigned rpms
  for plain `rpm -i`; dnf/zypper local installs work as documented.
- Follow-up the same day: rpms are now OpenPGP-signed in the release
  (`tools/rpm_sign.py`, fail-closed workflow step, key checked against the
  published `packaging/greencurve-packages.asc`), and a native-distro container
  check (`tools/linux_package_container_check.py`) runs in CI (x64 plus native
  arm64) and as a release gate with signature overrides refused. 11/11 distros
  pass locally with podman, signed and unsigned; unsigned rpms fail the signed
  gate on dnf and zypper. Release key provisioned the same day (RSA 4096,
  `3398 3571 B8BE 81C7 8BF3  286A C852 B47E 8D7D D9D7`); a dry run of the release step with it passed 11/11.
- Harness lesson: bind mounts into a test root must be `rslave` before
  teardown; a shared rbind propagated a lazy unmount to the WSL instance's own
  `/dev`/`/sys` submounts until the distro was restarted.

## 2026-11-27: 0.32.0 release preparation (not yet published)

- Pre-release audit of `0.31.0..HEAD` (203 commits; protocol 29 -> 39; Linux
  `active.bin` v7 -> v11, `startup.bin` v6 -> v9, Windows restart snapshot
  v6 -> v9, Windows ownership marker v1 -> v2): CI and update freshness green
  on the audited head, full `python build.py --test` passed, gitleaks clean
  over the range. Every 0.31.0-era record and marker has a frozen decoder; a
  0.31.0 service clears the newer restart snapshot (hence the compatibility
  note: apply the profile once after going back).
- `VERSION`, both Arch `pkgver`s, README examples and the index row now say
  0.32.0. The accumulated `## Unreleased` notes (905 words, 66 bullets) became
  `## 0.32.0` at 462 words; later user-visible changes go into that section
  until it is published. Arch remote digests still name 0.30.0 and must follow
  the published 0.32.0 assets.
- New `validate_release_note_size()` backstop in `tools/release_prep.py`
  (500 words, 240-character bullets, no nesting, no `F-XXX`), with boundary
  self-tests; see changelog-style.md. A first regex draft (`^\s+[-*+] `)
  matched a blank line before an ordinary bullet and refused the shipped
  0.31.0 section; the self-test now pins that case.
- Updater fixtures: `tests/update_release_032_tests.cpp` (`14281-14286`,
  floorless eligibility from every public release including both 0.31
  spellings) and restore-decide `14287-14289`.
- README documents `--convert-domain`, `--restore-captured-tail`,
  `--prepare-curve`, `--observe-pin` and `--confirm-pin-mhz`; overview.md's
  protocol line said 23 (index: 29) and now names 39 and the source authority.
- Release risk, hardware-unverified: in-place Linux NVML session re-init,
  notebook system-managed fans/power, Pascal on physical hardware, multi-GPU,
  native ARM64, fan-stall handback on a real stall, and an updater-driven
  upgrade from installed 0.31.0 on both platforms.

## 2026-11-26: Post-PR #21 hardening (controller, driver context, tests, gates, wiki)

- **Post-review follow-up fixes:** gated repeated live NVML recovery re-init
  and logging to deterministic powers of two up to 64 refreshes and every 64
  refreshes thereafter (`nvmlRecoveryMisses`: 1, 2, 4, ..., 64, 128, ...,
  `14258`, `14272-14275`); added `linux_driver_release_nvml()` so an acquired
  NVML reference is released explicitly if `getCount` still returns
  `NVML_ERROR_UNINITIALIZED` right after re-init (`14259`, `14276-14279`);
  switched `linux_gpu_controller_init()` to placement-new from NSDMI defaults;
  unified UUID-aware `linux_backend_preserve_same_gpu_log_state()` across
  `select_target`, read-retry and auto-restore (`14271`, `14280`); added entry
  null-`ceiling` guards to `linux_apply_transaction_step()` /
  `linux_apply_transaction_rollback()`; made `apply_ceiling_gates.py` and
  `linux_gates.py` comment stripping string-literal-aware across all shards and
  `check_gpu_controller()` ordering accept `= {}` consistently; made
  `14268-14270` self-contained and verified both `closes` and `openedClosed` in
  `linux_clk_domain_dump_tests.cpp`.
- **Driver context & controller hardening:** stripped `g->nvml.{init,shutdown}`
  on `LinuxGpuState` copies so per-GPU states cannot call NVML lifecycle entry
  points even indirectly (`14251`); preserved `clientLocksLog` across same-GPU
  `linux_backend_select_target()` rebinds (`14252`); restored process-wide
  `g_daemonFanFaultSerial` for `GcFanFaultObserver` `(serial, kind)` dedup
  across future multi-GPU controllers (`14250`); added explicit default member
  initializers and in-place boot-only reset on `LinuxGpuController`; added
  fail-closed null `ceiling` guards in `linux_apply_graphics_submission.h`
  (`9152`) and null `arg` guard in `fan_reassert_thread()` (`14250`).
- **Test, gate & wiki hardening:** keyed `tests/linux_nvml_lifetime_tests.cpp`
  fakes on `PlLib` with separate `nvmlCloses`/`nvapiCloses` counts and unique
  assertion codes (`14253-14257`); added `SERVICE_CMD_RESUME_RESTORE`
  failed-commit rollback cases (`14268-14270`) in
  `tests/linux_daemon_commit_rollback_tests.cpp`; removed dead `fixture_symbol`
  and made `fixture_close` count unconditionally in
  `tests/linux_clk_domain_dump_tests.cpp`; moved `STALL_OTHER_GPU_WAKE` (`14234`)
  into `fixture_cond_timedwait()` so a real `waitResult == 0` wakeup is
  delivered; tightened `tools/apply_ceiling_gates.py` (owner-file ambient checks,
  comment-stripped `thread_local`, local-only ceiling declaration) and
  `tools/linux_gates.py` (exact `static LinuxGpuController controller;`
  exemption, comment-stripped `thread_local`); fixed stale wiki lines and
  recorded splitting `tools/linux_gates.py` / `tools/apply_ceiling_gates.py`
  (above `AGENTS.md`'s 600-800 line guideline) as a deferred post-multi-GPU
  follow-up.

## 2026-11-26: In-place Linux live recovery for modeled NVML session loss

- `linux_backend_reenumerate_same_nvml_gpu()` (`source/linux_backend_discovery.cpp`)
  previously cleared `g->driver->nvmlInitialized` on `NVML_ERROR_UNINITIALIZED`
  without re-initializing, leaving a bound ready daemon (`ctl.gpuReady == true`)
  stuck on the dead session until restart because read-retry and resume-reinit
  skip when `gpuReady` is true.
- It now attempts one in-place `linux_driver_open_nvml(g->driver, ...)` and
  retries `getCount` once (and retries again on a later recovery if the first
  re-init failed). `linux_backend_refresh()` re-queries NVML ranges and passes
  `initializeSession = true` to `linux_backend_bind_nvapi()` when NVML had to
  re-initialize, keeping normal recovery rebinds on the existing NvAPI session.
- Covered by modeled fake-driver cases `14242-14246` in
  `tests/linux_nvml_lifetime_tests.cpp` (real Linux NVML returning
  `NVML_ERROR_UNINITIALIZED` to an already-initialized process after a reset is
  hardware-unverified).

## 2026-11-25: Explicit Linux daemon per-GPU controller (multi-GPU step 2, part 3)

- The daemon's 21 per-GPU globals (`g_gpu`, `g_activeDesired`,
  `g_startupPolicy`, the fan ownership/fault statics, ...) are now members of
  one `LinuxGpuController` (`source/linux_gpu_controller.h`) owned by
  `daemon_run_owned()` and passed as `LinuxGpuController& ctl` to the 52
  functions that read or change them, plus the fan worker's thread argument
  and the operation guard's tracker. No `#define`/`thread_local` indirection.
- Process-wide state is unchanged. Single-GPU behavior, logs, files and the
  protocol are unchanged; the single-owner switch guard stays.
- The fan command generation is per controller (review finding: a
  process-wide one let another GPU's wake restart a stall window).
- New gate `check_gpu_controller()` (allowlist of 15 process-wide statics, no
  anonymous namespaces); isolation fixtures `14230-14234`; request-level
  commit/rollback fixture `14260-14267` driving the real `handle_request()`. Source gates that pinned the old names now
  pin the `ctl` forms (1:1).

## 2026-11-25: Explicit Linux apply-ceiling transaction

- Replaced the seven file-scope F-APPLY-CEILING statics in
  `source/linux_apply_ceiling.h` with a caller-owned
  `LinuxApplyCeilingTransaction` passed to apply, Reset and the post-commit
  rollback; no behaviour, log or file-format change (multi-GPU brief step 2).
- New gate rejects file-scope/`thread_local` ceiling state in the Linux
  transaction shards; fixture `tests/linux_ceiling_transaction_cases.h`
  `14220-14227` (fails at `14222` with ambient state). See
  clock-transition-audit.md, "Linux per-transaction ceiling state".

## 2026-11-25: Process-wide Linux driver context (multi-GPU step 2, part 1)

- `LinuxDriverContext` (`source/linux_driver_context.{h,cpp}`) now owns the
  NVML/NvAPI library handles, the one `nvmlInit_v2` reference and the NvAPI
  init. `LinuxGpuState` keeps a non-owning `driver` pointer and copies of the
  resolved entry points; its shutdown releases no library.
- Binding keeps today's sequence: each init discovers NVML and binds in the
  same call, enumerating and matching NvAPI at bind time. After a driver reset
  a cached NVML session is re-initialized in the same init call (cold starts
  keep one attempt), and every binding initializes NvAPI before enumerating,
  as each new GPU state did. NvAPI
  readiness and the passive-capture lock-log gate are per binding.
- 2026-11-26: six review rounds kept finding edge cases in binding several
  GPUs from one shared discovery and proving cached handles; that API and its
  proofs were removed from step 2 and deferred to the multi-GPU step (see
  linux-scaffold.md, "Process-wide driver context").
- Fixture `14200-14249` (with gaps); gate: no load/init/release or NvAPI init
  anywhere in the backend amalgamation outside the context.

## 2026-11-24: Balanced Linux NVML initialization references

- `linux_backend_shutdown()` calls `nvmlShutdown` only when the state's own
  `nvmlInit_v2` succeeded (`LinuxGpuState::nvmlInitialized`), including
  partial enumeration failures. A failed startup or replacement init can no
  longer release the reference held by the live backend, which the daemon's
  read-time retry and auto-restore re-init did after a driver-not-ready start.
- Init refuses a library without `nvmlShutdown` before acquiring a reference;
  `--self-test` releases a failed partial init; the expected skip line is
  logged at powers of two.
- First of the multi-GPU PR series (issue 18 maintainer brief, step 1); useful
  with one GPU. Fixture `tests/linux_nvml_lifetime_tests.cpp` `14200-14211`;
  `14202` fails without the guard. See linux-scaffold.md, "Read-time backend
  discovery and post-prepare authority".

## 2026-11-24: Windows UTF-8 Win32 UI rendering (non-CP1252 `°C` fix), logon status preservation, and live Pascal exact-copy confirmation

- **Windows UTF-8 Win32 text rendering (`platform.h`, `ui_control_projection.h`, `ui_main_controls.cpp`, `entry.cpp`, `config_profiles_gui_state.cpp`, `ui_theme_button.cpp`, `fan_curve_dialog.cpp`, `ui_message_box.cpp`):** unified `GC_DEGREE` to UTF-8 `"\xC2\xB0"` on all platforms (removing raw CP-1252 `"\xB0"` literals that turned `°C` into DBCS mojibake on CJK Windows code pages), added `gui_utf8_to_wide_buf()` and switched `gui_set_window_text_if_changed()`, `draw_themed_button()`, fan-curve dialog controls/graph labels, and `gc_message_box()` (`DrawTextW`, `CF_UNICODETEXT`, `MessageBoxW` fallback) to Unicode Win32 APIs (`tests/regression_main.cpp` `1945-1950`, `tools/ui_gates.py`).
- **Logon launch status text (`profile_startup_policy.h`, `main_startup_profiles.cpp`):** added `startup_logon_skipped_app_launch_slot()` so logon launches with app-start auto-load already disabled preserve the logon service status text instead of overwriting it with `"Ready. Skipped app-start auto-load for the logon launch."` (`tests/regression_main.cpp` `727-730`).
- **Live hardware confirmation:** Windows Pascal GP102 live testing confirmed lossless 80-point round-trip for `"Copy every curve point exactly"` (`Save Current` -> `Reset` -> `Load` -> `Apply`), fixed CJK `°C` rendering, preserved logon status text, and runtime `NVML_ERROR_NOT_SUPPORTED` on `nvmlDeviceSetGpuLockedClocks` with clean fallback into VF flatten.
- **Unattended explicit-scope profile validation (`profile_explicit_state_policy.h`, `main_runtime_nvml.cpp`, `main_service_sessions.cpp`, `config_profiles_ui.cpp`):** live reboot debug logs revealed that `desired_settings_have_explicit_state()` rejected captured/explicit-scope profiles (`DESIRED_SCOPE_REPLACE_PROFILE`) with `Profile is missing gpu_offset_mhz` during Windows logon auto-apply (affecting logon service, app-start auto-load, CLI logon, and upgrade settings transfer whenever a scoped profile intentionally omitted `gpu_offset_mhz`, fan, or curve). Extracted `profile_desired_has_explicit_state()` to keep the legacy 5-field check for `DESIRED_SCOPE_LEGACY` while accepting valid non-release explicit-scope records with at least one owned domain (`tests/gpu_generation_sim_edge_tests.cpp` `13111-13118`, `tools/ui_gates.py`), and added scope/domain presence flags to logon validation failure logs.

## 2026-11-23: Per-point VF negative floor decoupling, Windows `--probe` path resolution, captured-curve preview/summary, and multi-generation GPU simulation suite

- **VF per-point negative offset floor (`vf_offset_range_policy.h`):** decoupled per-point VF curve negative bounds from narrow scalar P0 graphics offset minimums via `vf_offset_range_for_vf_points()` / `vf_offset_range_for_vf_points_hz()` (`VF_OFFSET_RANGE_VF_NEG_FLOOR_KHZ = 2500000`, i.e. `-2500 MHz` when `scalarMinKHz < 0`), while preserving scalar GPU offset bounds (`-200..+1200 MHz` on Pascal GP102), wider driver minimums, reported positive maximums, and positive-only boards (`minKHz >= 0`). Wired across Windows runtime (`vf_offset_range_runtime.h`), passive capture (`hardware_capture_getters.h`, `hardware_capture_runtime.h`), Windows dump labels (`main_secure_write.cpp`), Linux NVML range queries (`linux_backend_nvml_write.cpp`), and Linux VF/planner/memory paths (`linux_backend_vf_write.h`, `linux_graphics_offset_control.h`, `linux_memory_curve_policy.h`). Added per-batch `offsetRange=%d..%dkHz` diagnostics to both Windows and Linux VF writers.
- **Windows `--probe` service path containment (`cli_output_path_policy.h`, `entry.cpp`, `main_service_client_commands.cpp`):** defaulted `--probe` output into `g_userDataDir` (matching `--dump`) and sent client-resolved absolute paths from `service_client_write_file_command()` so the background service no longer resolves bare/relative filenames against System32 and refuses them as outside the caller's profile directory.
- **Captured-curve summary and Windows Load preview (`profile_summary.h`, `gui_draft_desired_policy.h`):** `profile_capture_summary()` now appends preserved lower-voltage point offset details to recognized flatten summaries when non-zero pre-tail points exist, and `gui_draft_desired_point_mhz()` now projects `curvePointCaptured[ci]` over `stockBaseKHz` (matching Linux TUI).
- **Exact-copy captured curve GUI preview & Apply (`gui_editor_base_policy.h`, `gui_editor_base.cpp`, `main_runtime_control.cpp`, `ui_pending_changes.cpp`, `ui_main.cpp`, `gui_profile_commands.cpp`, `ui_main_context_menus.cpp`):** live Windows Pascal GP102 testing confirmed Flatten (`-2500000 kHz` uniform tail floor, `+38000 kHz` lower points) and `--probe`, while revealing that loading an exact-copy captured profile over an active lock reverted captured tail boxes/graph to stock and failed Apply with a hand-typed monotonicity error (`1012 < 1013 MHz`) under Boost rounding. Added `gui_editor_base_owns_captured_point()`, attached the base record before `populate_global_controls()`, treated untouched captured base points as owned in pending diff/graph/field sync, and carried them directly in `capture_gui_desired_settings()` ahead of hand-typed monotonicity validation (`tests/gpu_generation_sim_edge_tests.cpp` `13107-13110`).
- **Multi-generation GPU simulation regression suite (`tests/gpu_generation_sim_harness.h`, `tests/gpu_generation_sim_tests.cpp`, `tests/gpu_generation_sim_edge_tests.cpp`, cases `13000-13110`):** added a hardware-free stateful driver simulator covering Pascal GP102 (2x VF units, Windows + Linux), Turing (idle floor run), Ampere, Blackwell (deep external `-2045 MHz` capture), positive-only boards, cold-GPU mid-Apply Boost-bin drift (`12.5 MHz` / `15 MHz` bins), cold prefix-above-plateau conditional/proven checks, unsafe transition ceiling guards, ultra-deep low-clock undervolts (`600 MHz` Pascal / `750 MHz` Blackwell), stepped S-curves, monotonic single-point dips, Pascal `500 Hz` sub-kHz grid alignment, and mixed typed+selective+flatten cold drift. Verified via full `python build.py --test` and deliverable `python build.py`.

## 2026-11-22: Renew the 0.31.0 update-freshness envelope

- Ran the documented dry run and then the first live
  `release_post.py --renew-freshness`, after independently checking the latest
  release, local/remote tag identity, signing-key/ACL preflight, GitHub clock
  agreement, and a verified rollback copy.
- The tool revalidated the published v1 signature and both installers'
  release-workflow provenance, then replaced only
  `greencurve-update-v2.txt` and `.sig`. The new envelope carries the exact
  475-byte v1 manifest, was issued `2026-11-22T20:41:43Z`, and expires
  `2026-12-22T20:41:43Z`.
- Postflight proved all 21 release assets remained present and every non-v2
  asset kept its identity, size, digest, and release metadata. Anonymous
  delivery verified the new signature and v2-to-v1 binding; manual freshness
  workflow [45067937146](https://github.com/aufkrawall/green-curve/actions/runs/45067937146)
  passed with 30.0 days remaining.
- The renewal itself required no source, installer, tag, release-body, or
  changelog change. The temporary rollback copy was removed after success.
  The remaining risks are the already documented non-atomic two-asset
  replacement and concurrent remote publication.

## 2026-11-21: Review follow-ups across Windows fan handback, clock ceiling, explicit-release profiles, and Linux upgrade rollback

- **Windows fan Auto handback & Reset guard:** cleared `g_app.fanIsAuto` on failed reads and operational policy-read errors (`main_runtime_nvml_fans.cpp`), added per-fan `policyUnsupported` provenance (`control_readback_policy.h`) so older drivers/GPUs lacking `nvmlDeviceGetFanControlPolicy_v2` still confirm Auto from verified per-fan writes + consistent fan count, gated `service_reset_fan_to_driver()` on `app_fan_control_known_absent()`, complete positive policy readback, and `!service_owned_fan_is_non_auto()`, and extended `service_shutdown_owned_fan()` and Reset failure retention to cover emergency-owned manual fan intent (`tests/fan_handback_runtime_tests.cpp` `12903-12910`, `12920-12926`).
- **Post-Apply fan fault retention:** added `fan_fault_should_clear_after_apply()` (`fan_intent_policy.h`) so `service_apply_desired_settings()` never clears an active fan fault when post-Apply fan-intent invariant repair fails (`tests/fan_intent_tests.cpp` `12737`).
- **Clock ceiling `memoryMayDropFlatten` scoping:** scoped `memoryMayDropFlatten` to non-resetting memory writes (`!resetsToStock`) across `apply_clock_ceiling_policy.h`, `gpu_backend_apply.cpp`, and `linux_apply_ceiling.h`, restored `REQUESTED_LOCK`/`REQUESTED_FLATTEN`/`RESET_DROPS_CAP` precedence (preserving Pascal FLATTEN/stock switches and HARD-pin symmetric fallback), and added live negative-offset curve detection on Linux when `committed == nullptr` (`tests/clock_transition_tests.cpp`).
- **Explicit-release legacy documents:** resolved `PROFILE_SCOPE_EXPLICIT_RELEASE` dead-end in `profile_slot_runtime.h` so empty-curve releases always require destination topology while indexed explicit curve/lock releases convert offline (`tests/profile_slot_runtime_tests.cpp` `12710-12712`).
- **Linux upgrade rollback & probes:** added pure `linux_service_rollback_plan()` (`linux_service_install_policy.h`), `systemctl reenable` for previously enabled units after file restore + `daemon-reload`, and `--quiet` on pre-upgrade `is-active`/`is-enabled` probes (`tests/regression_main.cpp` `1276-1279`).

## 2026-11-21: Daemon startup and GPU transition review

- Linux boot classifies incoming records before automatic writes and resolves
  prior ownership before transferring control to a startup profile.
- A lifetime instance lock protects startup and socket ownership. Every
  post-replay exit attempts fan handback before unloading the backend.
- Memory writes that can clear an outgoing flatten require maximum-only clock
  protection. Flatten itself cannot install a fixed-clock fallback.
- Linux Reset keeps the outgoing power limit through curve verification and
  independently verifies both available memory controls.

## 2026-11-21: Review follow-ups for Linux exports and upgrades

- Linux create-only exports use `linkat` when `renameat2(RENAME_NOREPLACE)`
  is unavailable. The operation requires one of these atomic mechanisms.
- The upgrade rollback rewrite had dropped the explicit root owner and group on
  staged files and the post-install ownership checks; both are back
  (verification runs on the live paths before activation).
- `systemctl enable` runs again for an already enabled unit.

## 2026-11-21: Cooling, Reset and Linux upgrade recovery

- Use RPM for stall decisions and keep the live Windows cooling runtime when
  Reset cannot verify driver Auto.
- Capture the Linux Reset rollback limit before changing clocks. Skip the
  fan phase only when the driver confirms there are no controllable fans.
- Stage and back up Linux service files before publishing the upgrade.
  Activation failure rolls back the files and service state.
- Windows regression and source checks passed. The Linux file fixture ran
  under WSL. The full build produced 12 packages with matching payloads and hashes.

## 2026-11-20: Review-range hardening across fan handback, Linux VF masks/modeled review, GPU selection, and Linux INI/CLI loading

- Verified and resolved seven code-review findings across `9f7e493..HEAD`:
  1. **Linux fan lockout parity:** `daemon_fan_runtime_lockout()` now updates `g_activeDesired` / `g_hasActiveDesired` / `g_activeTarget` before writing `LINUX_DAEMON_RECORD_UNCERTAIN`; `populate_snapshot()` gates fan mode and runtime flags on `intentMatchesSelected`, `!g_stateUncertain`, and shared `linux_daemon_fan_runtime_active()` (`fan_intent_policy.h`); non-fan `SERVICE_CMD_APPLY` preserves `g_daemonFanFault` (`tests/fan_runtime_followup_tests.cpp` `12898-12899`).
  2. **Windows fan handback state sync:** `service_fan_runtime_handback_publish()` initializes canonical defaults on `!hadIntent` emergency handback, clears/populates `g_serviceActiveDesiredGpu`, updates profile metadata (`NONE/0` vs `AD_HOC/0`), and clears/re-persists the restart-reapply snapshot outside `g_appLock` (`tests/fan_handback_runtime_tests.cpp` `12857/12859/12860/12869`).
  3. **Linux VF `vfMask` intersection:** baseline reset, full Reset, snapshot capture, and rollback intersect exact masks with `g->vfMask` via `linux_vf_baseline_reset_mask()` and standalone `linux_vf_rollback_mask_policy.h` while preserving sub-450 MHz rollback placeholders (`tests/linux_vf_write_tests.cpp` `12689-12691`).
  4. **Scoped Linux `vfBaselineReset` in modeled review:** `linux_authoring_scalar_transition_precheck()`, `authoring_modeled_transition_preflight()`, and `linux_apply_prepare_scoped_vf_before_scalar()` (`linux_apply_modeled_review.h`) run scoped VF baseline reset + post-reset modeled review before named scalar writes and mark `vfBaselineResetAttempted` for rollback (`tests/linux_clock_offset_tests.cpp` `9006-9008`).
  5. **Windows GPU selection recovery:** `service_prepare_requested_gpu()` restores the previous selection on init failure/identity mismatch (`main_service_path_containment.h` split out to keep `main_service_request_policy.cpp` under 800 lines); `gpu_selector_combo_enabled()` keeps the combo usable in `DEGRADED`/`DEVICE_MISSING`; transient busy/transition refusals (`gpu_selection_refusal_is_transient()`) no longer latch reconciliation; and GPU switches enqueue a single full sync (`tests/gpu_selection_sync_tests.cpp` `7100-7101`).
  6. **Linux CLI lazy GPU target resolution:** `linux_cli_profile_load.h` resolves the configured GPU target only when `needsLive` is true, enforcing `linux_gpu_target_for_write()` for mutating verbs and `linux_gpu_target_for_read()` for read-only verbs.
  7. **Linux INI flat-tail repair parity:** `linux_profile_document_load.h` and `linux_port_profiles.cpp` skip `PROFILE_CURVE_DECODE_BASE_PLUS_GPU_OFFSET` and pass `pointN_offset_khz` into `profile_desired_has_legacy_flat_tail_offset_artifact()`.
- Also fixed two `clang-tidy` findings (`linux_port.cpp` explicit `existingDestination != nullptr`, `main_state_sync.cpp` `(void)fromFullSync;` in service build).
- Verification: `python build.py --gates`, `python build.py --test` (all pure tests, Windows pipe/loader/CLI fixtures, Linux `x86_64` cross-links, `wiki_public_gates`, and source gates), and `python build.py --tidy` (0 new findings, 34 baselined) all passed; Linux native runtime tests were cross-linked on Windows rather than executed on a Linux GPU host.

## 2026-11-20: Fan stall detection and reported fan handbacks

- Follow-up to the profile-switch report: neither platform noticed a fan that
  accepts its manual duty and does not turn. Both runtimes now run the shared
  `fan_stall_policy.h` after each successful tick and hand a confirmed stall
  back to the driver (else 100%) through their existing handback.
- Found on the way: the Windows service's repeated-failure handback kept the
  curve in the owned intent, so the GUI and tray kept showing it and the next
  Apply's fan invariant would have restarted it. Protocol v39 adds the
  `ServiceFanFault` snapshot record and the service now stops claiming a fan the
  driver took back. Linux's two worker lockout copies became one helper.
- Size ratchet: `service_gpu_health_reason_name()` moved to
  `service_gpu_health_names.h`, `nvml_read_fans()` to
  `main_runtime_nvml_fans.cpp`, and the v29 record check into its own header.
- Details and limits: `fan-control.md` (top section). Fixture-verified with
  per-gate mutations; no stalled fan on hardware.

## 2026-11-20: Profile switch released a running fan curve

- Reported: after switching Profile 4 -> Profile 3 (both fan curve, zero-RPM
  off) the fan stood still at idle while the GUI showed Profile 3 and its curve
  as active. The debug log showed the GUI's reset-before-apply request without
  the unchanged fan, `apply-scope: scope=2`, a driver-Auto fan write with the
  curve runtime stopped, and then `service response APPLY: ... fanMode=2`.
- Root causes and fix are in `fan-control.md` (top section): the shared legacy
  scope upgrade read an omitted fan as a release (now keeps omitted fan,
  memory and power for non-replacement reset requests, Windows and Linux); the
  GUI now carries an owned Fixed/Curve fan in full requests; the Windows
  service's fan mode follows its runtime and owned intent instead of a mirror
  re-derived from the outgoing intent; only an Auto profile may match an
  unclaimed fan; and every successful service Apply enforces the fan
  runtime/intent invariant (logged, repaired, reported as warning/error).
- Tests: `tests/fan_intent_tests.cpp` 12720-12769, relaxation cases
  1364-1368 + 12737-12739 (12421 inverted), `tools/fan_gates.py`
  (`check_fan_intent_consistency()`).
- Verification: native Windows regression suite and source gates passed;
  three scratch-copy negative controls failed at the new assertions; plain
  `python build.py` refreshed all twelve 0.31.0 packages. Not replayed on
  hardware.

## 2026-11-20: Curve correction, profile I/O and GPU binding

- Linux VF correction requires a fresh snapshot, a retry-eligible write policy and convergence of projected offsets. Windows retargeting disambiguates identical boards, and Reset preserves fractional memory readback.
- Both editors import the reviewed source. Linux exports require consent before replacement. Complete voltage bindings survive transfer and domain-only releases use the destination's writable points.
- Startup comparison uses topology from the bound GPU. A mapped refresh carries the service instance, GPU generation and topology signature used to resolve the slot.

- Verification: the Windows regression suite and source gates passed. The Linux regression harness and filesystem fixture ran under WSL. Build 405 produced twelve packages whose binary payloads and SHA-256 sidecars matched. GPU failures were exercised with fixtures.

## 2026-11-20: Release-range review fixes verified and packaged

- Completed the seven review corrections: planner-fixture request lifetime;
  scoped Linux VF baseline writes; hard-pin tail isolation during correction;
  explicit replacement scope and named graphics controls across profile
  transfer; untouched advanced-field projection in the Windows editor; and
  exact milliwatt comparison and verification during Windows power Reset.
- Source/test anchors: `tests/curve_plan_tests.cpp`,
  `tests/linux_vf_write_tests.cpp` (12683-12684),
  `tests/profile_slot_runtime_tests.cpp` (12685-12688),
  `tests/gui_editor_base_tests.cpp` (12681-12682),
  `tests/external_oc_change_tests.cpp` (12680). Production invariants and
  diagnostics are in `clock-transition-audit.md`, `profile-document.md`,
  `config-profiles.md` and `gpu-backend.md`.
- Verification: native Windows `python build.py --test` and
  `python build.py --test --asan` passed, including installer and named-pipe
  fixtures, Linux cross-link checks and source/Python checks.
  `python build.py --tidy` passed with no new findings. The profile codec
  completed 5,000 fuzz runs. Six scratch-copy negative controls independently
  restored the faulty behavior and failed at the intended new assertions;
  each fixed fixture passed.
- Plain `python build.py` completed the full Windows/Linux x64/ARM64 matrix.
  All 12 current packages have fresh timestamps and changed content digests;
  checksum files, archive contents, installer payloads and packaged executable
  bytes match the rebuilt outputs. New diagnostics are present in the binaries.
  Hardware Apply/Reset behavior was verified with simulated driver data only;
  this task did not perform a physical GPU replay.
- Reconciled stale captured-replay and advanced-field projection claims in the
  topic pages. Condensed the unreleased notes while retaining all 49 topics.

## 2026-11-20: Linux TUI flatten-tail delta display & Linux -> Windows profile export/capture parity

- Reported / audited:
  1. In the Linux TUI VF table, flatten-tail rows after the knee (`ci=77..126`)
     showed `-5` in `DELTA` (`targetMHz 2957 - clampedBaseMHz 2962`) even though
     the driver was correctly programmed with `-1000 MHz` (verified via live
     `--json-live` readback across all flattened profiles).
  2. Auditing Linux -> Windows export/import uncovered three real gaps:
     - **Unlocked profiles failed export on both Linux and Windows:**
       `linux_port_profiles.cpp`, `config_profiles.cpp`, and
       `main_runtime_capture.cpp` wrote `lock_tracks_anchor=1` alongside
       `lock_ci=-1, lock_mhz=0, lock_mode=0`, which `profile_legacy_ini.h`
       rejected with `legacy lock needs an explicit anchor, frequency and mode`.
     - **Raw Linux `config.ini` import on Windows failed without manual format
       selection:** `profile_editor_transfer_probe()` defaulted every legacy INI
       to `PROFILE_LEGACY_WINDOWS_INI` even when `[meta] linux_mem_migrated=1`
       or bare `pointN=` keys identified Linux.
     - **Rejected approach (verified live on RTX 5070 Linux driver 620.73.04):**
       wiring `hardware_capture_memory_clock` into `linux_backend_capture.h`
       caused Linux capture to report `memory=0Hz(running-clock)` under a
       `+3000 MHz` OC because on Linux `nvmlDeviceGetMaxClockInfo(NVML_CLOCK_MEM)`
       returns the OC-adjusted max (`17001 MHz == Pstates20 17001 MHz`), unlike
       Windows (`14001 MHz` board stock). Reverted and locked behind a
       `forbid_text` gate in `tools/linux_gates.py`.
- Fixes (`2a154e6`, `bc5dfe6`, follow-up revert of Linux `memoryClockReader`):
  1. `linux_tui_layout.{h,cpp}` / `linux_tui_layout_vf.cpp`: compute
     `TUI_POINT_FLATTEN_TAIL` `deltaMHz` from `vf_offset_range_flatten_floor_khz`
     (typically `-1000 MHz`), report live offsets on `TUI_POINT_LIVE` and the
     selected-point header, and keep `TUI_POINT_EXCLUDED` at `0 MHz`.
  2. Gate `lock_tracks_anchor=1` on active lock presence in Linux/Windows INI
     savers and accept the explicit no-lock triple with a leftover
     `lock_tracks_anchor=1` in `profile_legacy_ini.h` (while keeping bare or
     contradictory lock records refused).
  3. Add `profile_editor_detect_legacy_ini_format()` in
     `profile_editor_transfer.h` so legacy Linux `config.ini` files auto-detect
     as `PROFILE_LEGACY_LINUX_INI`.
  4. Keep `linux_backend_capture.h` on the truthful NVML memory offset getter
     with a `forbid_text` gate against wiring `hardware_capture_memory_clock`.
- Verified: regression cases `12652-12656` (`tests/regression_main.cpp`),
  `12660-12663` (`tests/profile_legacy_ini_tests.cpp`), `12664-12667`
  (`tests/profile_tools_tests.cpp`), unlocked save/export in
  `tests/linux_gpu_selection_store_regression.cpp`, `tools/linux_gates.py`,
  `python3 build.py --test`, `python3 build.py --check --target all`, plain
  deliverable `python3 build.py`, and live hardware CLI/TUI/capture verification.

## 2026-11-20: Windows-exported profiles failed on Linux (curve convergence, shaped-baseline transitions, voltage-bound CLI/startup loading)

- Reported: five profiles exported from Windows and imported into Green Curve
  on Linux (same multi-boot RTX 5070 Blackwell GPU, NVIDIA Linux driver
  620.73.04) worked on Windows, but multiple profiles and cross-profile
  transitions failed on Linux.
- Root causes (confirmed live on hardware and from daemon/code inspection):
  1. **Missing post-write curve correction loop on Linux.** Applying a
     selective `+475 MHz` offset together with a `-1000 MHz` flattened tail
     pulled the anchor (`ci=76`) to `2947 MHz` (`10 MHz` below the `2957 MHz`
     target, outside the `8 MHz` verification tolerance). Windows converged in
     pass 1 (`+475 -> +485 MHz`), whereas Linux stopped after one VF write and
     rolled back.
  2. **Shaped-VF baseline pollution and missing replacement preparation.**
     Switching between flattened/captured curves and hard-locked or legacy
     profiles without resetting the active VF baseline caused target building to
     subtract offsets from monotonically clamped tail bases (`-1005 MHz` out of
     range) or cross-talked pre-tail points, and caused legacy slots upgraded by
     `service_upgrade_legacy_scalar_scope()` to inherit prior explicit-scope
     captured points when `desired_prepare_replacement_request()` was omitted.
  3. **Offline-only profile loader rejected voltage-bound slots.** Linux CLI
     (`--dump`, `--json`, `--apply-config`, `--startup-profile`), startup sync,
     and TUI startup bind always called `load_document_section()` with a null
     destination topology, failing voltage-bound profiles and even blocking
     `--tui`/`--probe`/`--reset` when `selected_slot` pointed to one.
- Fixes (three commits: `63a6d04`, `7c22054`, `2bf64e6`):
  1. Added `source/linux_backend_curve_correction.h` and
     `source/linux_backend_curve_correction_runtime.h` implementing the
     budget-bounded post-write correction loop for both legacy (reusing
     `apply_correction_policy.h`) and exact authoring paths, with flat-tail
     monotonicity verification and actual-Hz mismatch diagnostics.
  2. Added `source/linux_vf_baseline_policy.h` to reset shaped VF baselines
     inside `LINUX_MUTATION_CURVE` under an armed `LINUX_MUTATION_LOCK_CEILING`
     with a post-baseline `curve_plan_evaluate()` backstop, and aligned Linux
     CLI and TUI to call `desired_prepare_replacement_request()` on profile
     replacement.
  3. Added destination-aware loaders (`linux_profile_document_load.h`,
     `linux_port_profiles.cpp`), live-daemon topology fallback
     (`linux_cli_profile_load.h`), deferred slot materialization in
     `linux_main.cpp`, lock-mode/captured-point output in
     `linux_profile_output.cpp`, and captured/projected VF point preview in
     `linux_tui_layout.cpp`.
- Verified:
  - Regression tests `12630-12648` (`tests/linux_vf_write_tests.cpp`),
    `12650-12651` (`tests/regression_main.cpp`), native fixture
    `test_voltage_bound_profile_load_and_output()`
    (`tests/linux_gpu_selection_store_regression.cpp`), and
    `tools/linux_gates.py::check_profile_interchange_and_curve_correction()`.
  - `python3 build.py --test`, `python3 build.py --check --target all`,
    `python3 build.py --gates`, and plain deliverable `python3 build.py`.
  - Live hardware on RTX 5070 Linux: all five imported profiles, 13-step
    cross-profile CLI sequence, interactive TUI load/apply cycle, and
    `--startup-profile` bind succeeded with 0 failed phases and pass-1
    correction in 10-22 ms.

## 2026-11-20: Loading an older saved flatten profile failed with "graphics offset (-1927 MHz) is out of range"

- Reported: clicking Load on Profile 1 raised
  `Profile 1: graphics offset (-1927 MHz) is out of range (-1000..1000 MHz)`.
- Root cause (confirmed from stored profile structure and code):
  1. Profile 1 had originally been saved by a pre-`5d80beb` Green Curve build
     while an external tool's flatten at `ci=76` (`2962 MHz`) was active; the
     old selective VF offset detector misread the flattened tail (`ci=77..126`
     at `-1927 MHz`, anchor `ci=76` at `+480 MHz`, `0..75` at `0 MHz`) as
     `gpu_offset_mhz=-1927` with `gpu_offset_exclude_low_count=76` alongside
     `lock_mode=flatten`, `lock_ci=76`, `lock_mhz=2962`, `lock_tracks_anchor=1`,
     absolute tail points `76..126` (`2962 MHz`), and zero projected points.
  2. In ordinary INI form, `validate_desired_settings_for_ipc()` silently
     clamped `-1927` to `-1000` while leaving `exclude_low_count=76` (and with
     `lock_tracks_anchor=1` could corrupt the lock target). Once exported and
     re-imported as a portable indexed document, `profile_desired_from_indexed_document()`
     rejected `-1927 MHz` outright against `-1000..1000 MHz`, making the slot
     impossible to load even in the editor.
- Fix:
  1. Added pure `source/profile_legacy_flat_tail_offset_policy.h` recognizing
     only that provably dead pre-fix flat-tail artifact (`< -1000 MHz`,
     `LOCK_MODE_FLATTEN` with absolute tail points above `lockCi` matching
     `lockMHz`, zero projected/captured points, and either
     `excludeLowCount >= lockCi` corroborated by any recorded tail observed
     offsets or `excludeLowCount == 0` with zero pre-tail points, at least four
     matching observed tail offsets within `30 MHz`, and an observed anchor
     offset differing from the tail delta).
  2. Neutralized the artifact to stock `0 MHz` (`gpuOffsetMHz=0`,
     `gpuOffsetExcludeLowCount=0`, `lockTracksAnchor=0`) identically across
     `profile_desired_from_indexed_document()`, Windows ordinary INI load
     (`config_profile_repair.cpp` / `config_profiles.cpp` before IPC clamping),
     Linux ordinary INI load (`linux_profile_document_load.h` /
     `linux_port_profiles.cpp`), and `profile_document_summary()`, with
     one-line repair logs across all Windows/Linux document and INI loaders.
     All genuinely out-of-range offsets continue to be refused with exact MHz
     and bounds.
- Verified: regression cases `12600-12622` (`tests/profile_slot_runtime_tests.cpp`),
  `tools/ui_gates.py`, `--test`, `--check --target all`, `--tidy`, and full
  deliverable `python build.py`. Live GUI reload of Profile 1 pending user
  install of the freshly built setup.

## 2026-11-20: Upgrade restore of an imported profile lost its tray checkmark (zero-MHz projected points dropped on INI export)

- Reported: installing a new Green Curve version on top restored the running
  settings from Profile 3, but the tray right-click menu still showed no
  checkmark for slot 3.
- Root cause (confirmed from debug log and code):
  1. Profile 3 is stored as a portable indexed document whose 57 curve points
     (`ci=70..126`) are `kind=projection` without `observed_frequency_hz`, so
     `profile_desired_from_indexed_document()` produces valid zero-MHz
     projected points (`hasCurvePoint=1, curvePointFromGpuOffset=1,
     curvePointMHz=0`).
  2. During `--export-active-settings`, `save_profile_to_config()` called
     `profile_curve_point_record_for_save()`, which rejected `record.mhz == 0`
     unconditionally and silently dropped all 57 projected points (same check
     in Linux `linux_profile_write_curve_points()`). The restored apply still
     wrote the exact same selective GPU offset (`+475 MHz`, exclude 70) and
     flatten lock (`ci=76 @ 2957 MHz`) to the GPU, but `g_serviceActiveDesired`
     now held `curvePoints=0` (`ABSENT`) while slot 3 on disk decoded
     `PROJECTED/0`.
  3. Both service claimed-slot confirmation and the GUI `AD_HOC` personal-slot
     scan failed at `ci=70` (`curve intent differs at ci70 (profile=projected/0
     active=absent/0)`), leaving `applied_slot=0`.
- Fix (two commits):
  1. Preserve zero-MHz projected curve points across INI save/load and upgrade
     transfer on Windows, Linux, and `profile_legacy::points()` via shared
     `profile_curve_point_should_emit()` and
     `profile_curve_point_zero_mhz_allowed()` (`source/profile_curve_semantics.h`,
     `source/profile_curve_origin_io.h`, `source/linux_profile_curve_codec.h`),
     skipping zero-MHz projected points in stored-MHz monotonicity checks, and
     reading transfer files with `PROFILE_READ_FOR_OWNERSHIP` with projected
     point count logging.
  2. Add `profile_ownership_projected_point_mismatch_allowed()` in
     `source/profile_ownership_policy.h` (wired into
     `desired_settings_match_active_service_intent()`) so relaxed ownership
     reads (post-write confirmation and the GUI tray indicator) treat
     `PROJECTED` vs `ABSENT` as equivalent when both records agree on
     `hasGpuOffset`, offset/exclusions, authoring, and curve-replacing scope
     (preserving the tray tick even when upgrading directly from an
     already-installed build whose exporter dropped zero-MHz projected points).
     Also record a concise slot mismatch reason in
     `sync_applied_profile_from_service_metadata()` when an `AD_HOC` scan finds
     no matching slot.
- Verified: regression cases `12560-12595`, `tools/ui_gates.py`, `--test`,
  `--tidy`, and full deliverable `python build.py`. Live in-place installer
  replay pending user install of the freshly built setup.

## 2026-11-19: Windows GPU selector snapped back to the service's GPU

- Confirmed from code (deterministic, not timing): Windows state reads
  named no GPU, the service ignored a target on them, and snapshot adoption
  took the service's `selectedAdapterIndex`. A selector choice was saved
  to `[gpu]` and then replaced on screen by the service's GPU.
- Config-driven actions resolve the saved GPU through
  `validate_configured_gpu_selection_for_client()`. Auto-profile and
  app-start Applies were therefore stamped with the shown GPU's
  generation but targeted the saved one, and were refused as stale every
  time. Shared-profile publication bound slots to the saved GPU, although
  their values came from the shown one.
- Fix: Linux's existing rule. A full state read names the GPU the client
  wants, and the service switches under the retarget guard and the
  shared-only policy. A choice is saved only once shown, a refused saved
  GPU is held per attempt key, and client validation refuses an unshown
  saved GPU. The CLI asks once, synchronously, before acting.
- Verified: regression 7090-7099 and source gates. Not run on multi-GPU
  Windows hardware; this is also the per-request GPU routing a future
  per-GPU controller design needs.

## 2026-11-19: Windows service could retarget away from the GPU that owns the active intent

- Found while reviewing two community multi-GPU proposals (both Linux-only).
  Linux already refuses a GPU switch while an intent belongs to another GPU
  (`linux_gpu_switch_preserves_active_intent()`). The Windows service had no
  equivalent check.
- Root cause: `service_prepare_requested_gpu()` (Apply, Reset, reviewed and
  shared-binding Apply) and `service_lifecycle_select_context_gpu()` (logon)
  call `reset_gpu_runtime_selection()` and point `g_app.selectedGpu` at the
  requested GPU whenever it differs. They do this without consulting
  `g_serviceActiveDesiredGpu`. Consequences, from code reading:
  - the owner's clocks and manual fan duty stay in hardware untracked;
  - a non-replacing Apply merges the owner's remaining fields into the new
    GPU's intent, so later restores write them to the wrong card;
  - the fan runtime follows `g_app.nvmlDevice` with the owner's curve;
  - Reset of the other GPU drops the owner's tracking.
- Fix: the pure `gpu_intent_owner_policy.h` (on top of the PCI predicates
  moved from `gpu_backend.cpp` into `gpu_adapter_identity.h`), bound in
  `main_service_intent_owner.cpp` and asked by both sites before they
  retarget. Absent owners can be released only by Reset. Logon refusal is
  terminal (`FAILED`, no write, no retry).
- Verified: regression 7060-7072 and source gates in `gpu_support_gates.py`.
  Not run on multi-GPU Windows hardware.
- Open: the fan runtime has no per-tick owner check (gpu-backend.md, "GPU
  identity and selection"). The suspected selector snap-back was confirmed
  and fixed in the entry above.

## 2026-11-19: Previewing an offset profile over a flatten spiked point 75 to 3047 MHz (driver cross-talk) and zero-MHz projected drafts failed capture

- Reported: after applying Profile 5 (flatten at ci=76 / 925 mV -> 2962 MHz,
  `offset=0` on 45..75, `+480 MHz` at ci=76, `-1000 MHz` on 77..126) and
  loading Profile 3 (`+475 MHz`, exclude first 70, flatten 2957 MHz @ ci=76)
  without clicking Apply, the preview showed `3047 MHz` for point 75 (920 mV)
  instead of `~2932 MHz` (above the 2957 MHz lock at point 76).
- Root cause (two interacting defects confirmed from live capture + debug log):
  1. On Blackwell, raising ci=76 by `+480 MHz` next to untouched ci=75
     (`freqOffsets[75] == 0`) triggers driver VF neighbor cross-talk that pulls
     `curve[75]` up from stock ~2457 MHz to 2572 MHz while `freqOffsets[75]`
     stays `0` (and tail points 77..126 are monotonically clamped at 2962 MHz
     with `-1000 MHz` offsets). Both Windows (`pending_curve_mhz_for_gui_point`
     -> `curve_base_khz_for_point`) and Linux TUI (`tui_point_values`) computed
     stock as raw `live - freqOffsets`, yielding `2572 + 475 = 3047 MHz` at
     ci=75 (and `3962 MHz` on clamped tails when releasing a lock).
  2. Profile 3's portable indexed document stored `kind=projection` points
     without `observed_frequency_hz`, so `profile_desired_from_indexed_document()`
     produced `hasCurvePoint=1, curvePointFromGpuOffset=1, curvePointMHz=0`.
     `gui_draft_capture_desired()` copied `0` / `curveValueValid=false` into
     `g_app.guiDraft`, while `sync_vf_curve_field_values()` hid it in the Win32
     edit boxes -- causing `capture_gui_desired_settings()` (Apply, Save, and
     reload comparison) to fail with `Invalid MHz value for point 70`.
- Fix:
  1. Added pure `source/vf_stock_base_policy.h` combining a topology-bound
     unshaped stock curve cache (`vf_stock_curve_cache_observe()`, thermally
     aligned via median delta over clean zero-offset reference points) with a
     monotonic + concave-down-safe (chord + left-tangent) shaped-curve
     estimator (`vf_estimate_stock_base()`) that interpolates cross-talked
     neighbors by voltage and bounds monotonically clamped tails while leaving
     unshaped curves and clean points untouched. Wired into Windows GUI
     snapshot adoption (`main_state_sync.cpp`, `main_runtime_gpu.cpp` with
     change-gated `gui stock base:` diagnostics, `ui_main_graph.cpp`) and Linux
     TUI (`linux_tui_layout.cpp`).
  2. Extended `gui_draft_desired_point_mhz()` (`source/gui_draft_desired_policy.h`)
     and `resolved_desired_point_mhz_for_gui()` (`main_runtime_gpu.cpp`, wired
     into `gui_draft_capture_desired()` and `populate_desired_into_gui()`) so
     zero-MHz projected pre-tail points resolve from the crosstalk-safe stock
     base + GPU offset component and zero-MHz locked-tail points resolve to
     `lockMHz`; updated `maybe_confirm_profile_load_replace()` to treat matching
     projected points semantically.
- Coverage: `tests/vf_stock_base_tests.cpp` (`12520-12542`, `12544-12550`),
  `tests/regression_main.cpp` (`12543`), and `tools/ui_gates.py`
  (`check_preview_stock_base_crosstalk_protection()`, updated
  `check_loaded_lock_reaches_the_draft()`). Software-verified via `--test`,
  `--check --target all`, `--tidy`, and full deliverable build; live GUI
  re-test pending rebuilt install.

## 2026-11-19: Importing a 5-profile export with slot 5 empty swapped Profile 1 into Slot 5 ("graphics offset is out of range")

- Reported: after exporting all 5 slots to a `.gcprofile` file, clearing slot 5
  (a captured flatten + memory + power profile), and re-importing the file,
  loading Slot 5 failed with `Profile 5: graphics offset is out of range`.
- Root cause (two interacting defects):
  1. Both `gui_transfer_fill_import_rows()` (`source/gui_profile_transfer.cpp`)
     and `tui_transfer_probe()` (`source/linux_tui_transfer.h`) assigned default
     import slots greedily in row order (`empty slots first`). When slots 1..4
     were occupied and only slot 5 was empty, Profile 1 (`i=0`) claimed empty
     Slot 5, and Profile 5 (`i=4`) wrapped around to Slot 1 -- silently swapping
     Profile 1 and Profile 5.
  2. Profile 1 carried a legacy `-1927 MHz` selective graphics offset saved
     before the flat-tail offset-detection fix (`vf_live_offset_policy.h`). The
     ordinary INI loader had silently clamped it via
     `validate_desired_settings_for_ipc()`, whereas portable document loading
     (`profile_desired_from_indexed_document()`) properly refuses offsets
     outside `-1000..1000 MHz`. Because `gui_transfer_import_note()` skipped
     indexed records (`!profile_document_requires_destination(document)`), the
     Import dialog gave no warning before committing, and `profile_slot_runtime.h`
     also lacked a range check on legacy-scope memory offsets and omitted the
     offending MHz value and bounds from the error message.
- Fix: extracted pure `profile_transfer_default_slots()` in
  `source/profile_transfer_slot_policy.h` (shared by Windows GUI and Linux TUI):
  when all records fit in empty slots, no saved slot is overwritten; when saved
  slots must be replaced, records first claim their own empty preferred slots
  (so a 5-profile import always maps `1..5 -> 1..5` across all 32 occupancy
  masks) and remaining empty slots match monotonically to the closest unassigned
  rows. Wired both `gui_transfer_import_note()` (enlarging import note height to
  54 dp) and `tui_transfer_refresh()` to pre-check both indexed and
  voltage-bound checked records via `profile_slot_document_runtime()`, added
  exact MHz/bounds wording plus legacy-scope memory bounds in
  `source/profile_slot_runtime.h`, and logged default/queued `sources` and
  `slots` mappings on both platforms.
- Coverage: `tests/profile_tools_tests.cpp` (`9992-9996`),
  `tests/profile_slot_runtime_tests.cpp` (`12500-12504`),
  `tests/tui_profile_tools_tests.cpp` (`9792-9793`), and
  `check_import_transfer_slots_and_runtime_check()` in `tools/ui_gates.py`.
  Software-verified via fixtures and full Windows deliverable build; live GUI
  re-import check pending rebuilt install.

## 2026-11-19: Near-limit flatten target (2450 MHz @ 820 mV) gave generic range error instead of planner diagnostic

- Reported: with a 1425 MHz stock base at 820 mV and `+1000` MHz offset limit,
  applying a 2600 MHz flatten (+1175 MHz) refused before touching hardware with
  the full planner message (`2600 MHz at 820 mV requires a +1175 MHz point
  adjustment... Nothing was changed.`), whereas 2450 MHz (+1025 MHz) reset to
  stock and reported `"A requested curve target is missing or outside the driver
  range. Recovery verified core defaults"`.
- Root cause: `curve_plan_evaluate()` (`source/curve_feasibility_plan.h`) gated
  hard offset-range bounds (`ANCHOR_ABOVE_RANGE`, `ANCHOR_BELOW_RANGE`,
  `POINT_OUT_OF_RANGE`, `TAIL_ABSOLUTE_TARGET`) behind `beyondBin()` (the local
  neighbouring-point frequency spacing, ~30 MHz at 820 mV). The +25 MHz overrun
  stayed `CURVE_PLAN_NEEDS_FRESH_BASELINE` on both `UNSHAPED_LIVE` and the
  post-reset `TRANSACTION_BASELINE`, so both pre-check and backstop skipped the
  refusal and fell through to `apply_build_curve_targets()`, which strictly
  rejects any offset outside `[min, max]` and returned the generic range error.
- Fix: removed `beyondBin()` from hard offset-range checks so any out-of-range
  offset is proven whenever `baselineProves` is true (`UNSHAPED_LIVE` or
  `TRANSACTION_BASELINE`), while keeping `beyondBin()` for frequency-vs-plateau
  comparisons (`PREFIX_ABOVE_PLATEAU` and uniform-min FLATTEN
  `TAIL_UNREACHABLE`) and keeping `LIVE_SHAPED_ESTIMATE` conditional. Also
  floored `anchorOnlyMaxKHz` display (`curve_plan_floor_mhz()`), appended exact
  Hz on sub-MHz rounded range collisions, added `CurveTargetBuildFailure` +
  `curve_plan_format_target_failure()` / `apply_format_curve_target_build_failure()`
  so post-plan target-builder rejections (e.g. non-reset delta applies or
  post-scalar curve shifts) emit the same physical wording instead of the
  generic range string, and wired planner lead-issue formatting into authoring
  and Linux target-build failure fallbacks.
- Coverage: `tests/curve_plan_tests.cpp` (`12480-12494`),
  `tests/curve_plan_precision_cases.h` (`8765`),
  `tests/clock_transition_tests.cpp` (`CurveTargetBuildFailure`), and
  `tools/apply_ceiling_gates.py`. Hardware GUI re-test pending rebuilt install.

## 2026-11-19: External flatten tail detected as -1927 MHz selective GPU offset (exclude 76)

- Reported: applying a tail flatten at point 76 (925 mV -> 2962 MHz) in another
  curve editor without touching lower VF points or setting a global GPU offset
  displayed `GPU Offset (MHz): -1927` and `Exclude first 76 VF points` in Green
  Curve alongside the projected lock at point 76.
- Root cause: another tool flattens a tail by writing a large constant negative
  delta (e.g. `-1927` MHz) to every tail point (`77..126`) and relying on the
  driver's monotonic clamp. Because the service intentionally leaves
  `g_app.lockedCi == -1` for unowned external flattens
  (`gpu_lock_ownership_policy.h`), `detect_live_selective_gpu_offset_state()`
  (`is_locked_tail_detection_point()`) stopped skipping the flattened tail and
  matched `0..75` (~0) vs `77..126` (`-1927` MHz) as a selective offset;
  `uniform_curve_offset_khz()` also included tail points, so a flatten below the
  midpoint would similarly report `-1927` MHz as a uniform offset.
- Fix: shared `vf_recognize_programmed_flat_tail()` in
  `source/vf_flat_tail_recognition.h` (reused by `gui_observed_lock_policy.h`)
  and extracted pure `source/vf_live_offset_policy.h`
  (`vf_offset_detection_tail_start()`, `vf_uniform_curve_offset_khz()`,
  `vf_detect_live_selective_gpu_offset()`,
  `vf_live_selective_gpu_offset_matches_shape()`), wired into
  `source/main_gpu_state.cpp` and `source/gpu_backend.cpp` (lowering both file
  ratchets below 800 lines) plus actual detected exclude-count logging in
  `source/main_gpu_front.cpp`. Stock level tops remain unexcluded; owned locks
  and genuine uniform/selective offsets (including combined with an external
  flatten) are preserved.
- Coverage: `tests/vf_live_offset_tests.cpp` (`12450-12474`),
  `check_live_offset_excludes_programmed_flat_tail()` in `tools/ui_gates.py`.
  Hardware live-curve verification pending rebuild install.

## 2026-11-19: GUI Load -> Apply of a legacy locked profile lost the tray slot tick

- Reported: loading and applying a saved locked profile slot from the main
  window succeeded, but the tray context menu showed no active-slot checkmark
  and the tooltip reported "Manual settings".
- Root cause: the slot was saved in the legacy `curve_semantics=base_plus_gpu_offset`
  format with an explicit lock target. `restore_curve_points_from_base_plus_gpu_offset()`
  (and Linux's matching loop) reconstructed the locked tail (`ci >= lockCi`)
  back to `lockMHz` but marked every restored point `curvePointFromGpuOffset=1`
  (`DESIRED_CURVE_PROJECTED`), whereas `capture_gui_desired_settings()` emits
  locked-tail points as `DESIRED_CURVE_ABSOLUTE` (`curvePointFromGpuOffset=0`).
  Both pre-write and post-write service identity checks rejected the slot at
  the lock anchor (`curve intent differs at ci76`) and recorded `AD_HOC`.
  Tray/logon applies had stayed unaffected because they sent the loaded record
  verbatim without passing through GUI capture.
- Fix: shared provenance helpers (`desired_base_plus_offset_point_is_projected()`,
  `desired_clear_explicit_lock_tail_projection_flags()` in
  `source/desired_curve_intent.h`) keep explicit locked-tail points matching
  `lockMHz` absolute in Windows/Linux legacy restore and after inferred-lock
  detection, while preserving pre-tail projections and `lockMHz == 0` anchor
  provenance (`gpu_backend_apply_targets.h` also skips explicit lock-tail
  points when counting provenance points). Relaxed ownership reads
  (`profile_ownership_lock_tail_mismatch_allowed()` in
  `source/profile_ownership_policy.h`, `source/desired_settings_helpers.cpp`)
  also accept lock-consistent tail representations (`absent`, `absolute` at
  `lockHz`, or `projected` at `0`/`lockMHz`) once both records agree on the
  explicit lock and authoring, and curve-mismatch diagnostics now report both
  sides' kind and value.
- Coverage: `tests/profile_lock_tail_ownership_tests.cpp` (`12400-12427`,
  `12433-12447`, executing production `desired_settings_match_active_service_intent()`),
  `tests/regression_main.cpp` (`12428-12432`, executing production
  `restore_curve_points_from_base_plus_gpu_offset()`), and gates in
  `tools/ui_gates.py`.
- Follow-up (same day): after upgrading from the pre-fix build, the settings
  transfer re-applied the active intent with the old build's `AD_HOC` identity,
  so the tray still showed no tick even though the active intent matched slot 3.
  Both `service_confirm_profile_metadata_from_active_intent()` and
  `sync_applied_profile_from_service_metadata()` now scan personal slots
  `1..CONFIG_NUM_SLOTS` drift-free (`PROFILE_READ_FOR_OWNERSHIP`) when ownership
  would otherwise stay `AD_HOC` (`service_profile_identity_unique_user_slot_match()`,
  `APPLIED_PROFILE_REASON_MATCHED_AD_HOC_SLOT` / `AMBIGUOUS_AD_HOC_SLOT`),
  resolving any unique personal-slot match (upgrades, Save of active settings,
  CLI applies, combo moved before Apply) while keeping ambiguous duplicates
  unticked and shared/machine banks isolated. Hardware upgrade re-test pending.

## 2026-11-19: Reset after another tool's reset stalled for ~50 s

- Reported: apply a profile in another tool, start the GUI, reset in that
  tool, then Reset in Green Curve: the Reset stalled and the GUI reported
  "outcome is unknown after transport timeout". The debug log showed 51
  single-point VF writes at ~1 s each (52 s total) for points whose
  `batch left readback` was the other tool's old flatten, while the hardware
  was already at stock; the batch pass had written nothing.
- Root cause: `apply_curve_offsets_verified()` compared targets with a fresh
  control table for the batch, but judged leftovers against the service's
  cached snapshot, which the external reset had invalidated. Fix: the writer
  adopts its entry table into the cache before any convergence check
  (`gpu_backend_curve_write.h`, `vf_control_offsets_decode.h`) and logs how
  many cached offsets were stale. Coverage 12350-12366 runs the production
  writer against a fake control table.
- Lesson: a convergence check must read the same moment it compares against;
  a cache that only this process updates is not evidence about hardware other
  tools can also write.
- Same class, second fix: Reset decided memory and power from the snapshot,
  so a memory offset raised elsewhere after it survived Reset. Reset now
  re-reads those controls (and the ClkDomains values) first
  (`reset_live_readback_policy.h`, 12380-12385).
- Requested follow-up: register external changes without pressing Refresh,
  but with no background polling. Chosen: re-read on `WM_ACTIVATEAPP` only,
  gated and throttled (`gui_activation_resync_policy.h`, 12386-12397).
  Changing settings in another tool means leaving this window, so returning
  is when the snapshot may be stale; a timed poll was rejected because a
  full read holds the service's hardware lock for ~90 ms.

## 2026-11-19: Editor Load->Apply/Save keep an imported record's intent

- The editor rebuilt Apply/Save requests from its whole-MHz fields, dropping
  captured offsets, exact Hz, power ratios, topology binding and the explicit
  scope of imported/captured slots; ownership read "Manual settings". With an
  explicit active intent, a later lock edit put retained captured points into
  a legacy request the service refuses.
- Fix: the editor keeps a base record (loaded explicit slot, else an explicit
  active intent) and overlays only edited domains and typed points
  (`gui_editor_base_policy.h`, `gui_editor_base.cpp`); an unedited Load->Apply
  equals the tray request. Coverage 12320-12333 plus a ui gate.
- Lesson: once a record holds intent the fields cannot show, keep the record
  and send the edits as a delta instead of re-deriving it from the fields.

## 2026-11-19: Imported flatten applied the live clock; imported memory read as stock

- Reported: Import recognized another tool's 925 mV / 2962 MHz flatten and
  saved it to a slot (`lock_mhz=2962`, no explicit anchor point), but Load then
  Apply from the editor locked 2482 MHz, the stock clock at that point. Load's
  `set_gui_state_dirty(true)` rebuilds the draft from the applied/live curve
  and `gui_draft_capture_desired()` copied only explicit points, while Apply
  reads the lock target from the draft anchor. The copy now writes the lock
  target at the anchor (`gui_draft_desired_point_mhz()`).
- Reported: the same import showed memory as stock although the other tool had
  set +3000 MHz. The debug log had it: capture read the NVML getter (0 on P0
  and global) while the live state's Pstates20 derivation held 3000000 kHz.
  Capture now uses that derivation (`memory_clock_evidence.h`, schema 5
  `memoryEvidence`); the live state calls the same helper.
- Coverage: 12300-12319 plus `check_loaded_lock_reaches_the_draft()`.
- Follow-up (done the same day, entry above): the editor model could not hold
  captured offsets or explicit scope, so Load->Apply of an imported slot
  dropped captured points and never claimed slot ownership. Hardware check
  with another tool's memory offset still pending.
- Lesson: when two readers of the same control exist (live state and capture),
  give them one helper; the divergence was already visible in the log.

## 2026-11-19: Editor projects another tool's flatten as its lock

- Reversed the 2026-11-15 rule **for the Windows editor only** (`gui_observed_lock_policy.h`,
  `main_observed_lock.cpp`, `main_state_sync.cpp`): when the service reports no
  lock, the editor projects a live external flatten (anchor checkbox, greyed tail,
  plateau target) and mirrors it into `g_app.appliedLock*` so it is not a
  pending change. The service still never adopts external locks.
- Stock level tops and uniform VF-table offsets are excluded by requiring a tail
  point with an offset different from the anchor's. Unsaved drafts are never
  overwritten, and the projection withdraws when the flatten leaves the GPU or
  Green Curve's own lock takes over.
- Save (`profile_save_policy.h`, `ui_profile_save_notice.cpp`,
  `gui_profile_commands.cpp`) labels the slot as an external flatten, reports
  unsaved lower points, and offers `Import current GPU settings`.
- Coverage: `tests/gui_observed_lock_tests.cpp` (`12290-12299`) and a source
  gate in `tools/ui_gates.py`; live GPU/GUI verification pending hardware check.

## 2026-11-19: Import current GPU settings missed another tool's flatten

- Reported: a curve flattened at 925 mV / 2482 MHz by another tool was only
  offered as "copy every point exactly", and lock detection asked the user to
  start a game first. The CLI capture recognized the flatten (anchor, target,
  tail 50, deviation 0); the GUI did not, because its default domains add the
  advanced clocks, whose capture scalars had no setter flag, so the control
  plan of every lock proposal was "unavailable". Representations are now
  judged on the curve, core offset and lock only; advanced scalars carry the
  setter flag.
- The other tool flattens by writing -2045 MHz to every tail point (beyond
  the +/-1000 MHz range Green Curve uses) and relying on the driver's
  monotonic clamp. An exact copy is therefore refused at Apply; it is now
  labeled so, and a selectable flatten is recommended instead.
- Load: read-only probes with the user holding each lock in turn (another
  tool's VF point lock, NVML 1500/1500, NVML 0/1500) showed the NvAPI client
  lock table reports all three idle; NVML range/mode getters reported none.
  A pin or voltage lock also holds the idle clock high, a ceiling does not.
  Capture now reads the table (schema 4); no workload or load generator needed.
- Follow-ups: validate the table on other generations, Linux and memory locks;
  decide whether the per-point VF range should follow what the driver accepts.
  The installed service was not updated in this pass, so the GUI flow is
  verified by fixtures plus a live decoder read, not end to end.

## 2026-11-19: Reset left the old lock in the GUI and tray

- After a successful Reset of a flatten-lock profile the driver was at stock,
  but the RESET envelope still reported the lock, so the GUI re-adopted it
  (lock checkbox, flattened tail, "Lock:" header) and the tray showed OC.
  Cause: the live-lock ownership gate (2026-11-15) made detection return
  early for unowned state without clearing the markers, and Reset relied on
  detection to clear them after dropping the intent; the snapshot then read
  the stale markers. The regression never reached a release.
- Fix: Reset clears the markers itself once the lock domain verified and the
  restriction released (`service_reset_lock_policy.h`), before its post-reset
  refresh; a retained cap keeps them. The snapshot lock projection moved into
  the same header. Coverage: `tests/service_reset_lock_tests.cpp`
  (12240-12252) plus order gates in `tools/apply_ceiling_gates.py`.
- Lesson: when a gate stops a refresh from touching state it does not own,
  audit every caller that relied on that refresh to CLEAR the state.

## 2026-11-19: TUI source-document mode removed

- Nothing set the TUI's source-document state after Load began converting
  imported slots, so Check, mapped draft, conversion, tail restore, curve
  assistance and decimal source-field input were unreachable. Deleted with
  `linux_tui_source_edit.h`, `_source_check.h`, `_mapped_draft.h`,
  `_document_view.h`, `_review_lifetime.h` and the orphaned
  `profile_editor_document.h` / `_source_edit.h` / `_source_rows.h`. The TUI
  pending-load candidate is a plain `DesiredSettings`.
- Coverage was kept, not dropped: tests that exercised shared engines through a
  TUI wrapper now call the engine directly (`profile_editor_check_tests.cpp`,
  `profile_mapped_draft_tests.cpp`, `profile_document_slot_tests.cpp`,
  `tui_capture_context_tests.cpp`); the capture-expiry half of the lifetime cases
  stays. `check_canonical_tui_documents()` now forbids the deleted files and
  tokens instead of pinning them. Details: `config-profiles.md`, "Profile tools".
- Lesson: a removed header can carry an include other code relied on; the Linux
  compile check (`--check --target linux`) caught the missing capture-transport
  include, the Windows suite did not.

## 2026-11-19: Profile capture, import and export rebuilt around ordinary slots

- Imported and captured profiles were stored as portable documents that every
  slot reader refused, so they never worked from the tray, hotkeys, auto-switch,
  app start or logon, and the dialogs exposed engine internals. Slot readers now
  convert documents (`profile_slot_runtime.h`); capture saves an ordinary record;
  import/export dialogs were rebuilt on a probe and explicit record/slot choices,
  for Windows and the TUI. Details: `config-profiles.md`, "Profile tools".
- `DrawText` without `DT_NOPREFIX` rendered "Profiles & tools..." with an
  underline; a ui gate now requires the flag on every call.
- Found by the Linux compile check, not the Windows suite: the Linux document
  loader missed an include. Windows `--test` does not compile Linux-only `.cpp`
  files, so run `--check --target linux` after touching them.
- Export failed for real Windows slots ("legacy points require an explicit
  source curve-semantics choice", and the curve section's exclusion copy was an
  unsupported key), and slots saved by the new capture dialog would not have
  exported either (extension keys). Ordinary INI slots now decode as their runtime
  record (`profile_ini_slot.h`, `config-profiles.md`). Caught only by a desktop
  pass and a CLI export of real slots: fixtures had used minimal INI text, so
  tests now write slots in the writers' real layout.
- The capture dialog's core-clock row said "Not readable" when the offset was read
  but its relation to the curve is unknown; it now shows the value and that it
  cannot be saved separately. The export hint is no longer drawn as a warning.
- Open: the Windows Import dialog still needs a desktop pass. (The unreachable
  TUI source-document editing code was removed the same day; entry above.)

## 2026-11-18: CI Linux jobs pin the runner image

- Every Linux job (`linux`, `release-packaging`, `secrets`) and the release and
  freshness workflows used `ubuntu-latest`. It moved to Ubuntu 26.04, where
  `actions/setup-python` has no 3.12.10, so each job died in "Set up Python"
  and main went red with no repository change involved.
- Fix: `ubuntu-24.04` everywhere, plus a source gate
  (`_workflow_runner_errors()` in `tools/security_gates.py`) that rejects
  floating `ubuntu-*` labels, with a self-test fixture for both forms. Details in
  `build.md`, "CI release gates".
- Not changed: `windows-latest` (still green).
- Follow-up from the first run on the pinned image: the Linux job had not run
  past "Set up Python" since 2026-11-05, and its ASan step then failed to compile
  `tests/tui_capture_proposals_tests.cpp` (`std::strcmp` without `<cstring>`;
  only libc++ supplied it transitively). Fixed with explicit standard includes;
  the full regression suite, fuzzing of the other targets and Linux packaging
  pass in a WSL-native clone. The `profile_codec` fuzz abort seen there came
  from that machine's clang 22; CI's clang 18 passed every Linux step
  (`testing.md`, "Host-clang libstdc++ parity").

## 2026-11-18: GPU support warning tiers judge the service snapshot

- Found while adding the CMP tier: the unrecognized-family and reduced-surface
  predicates began with `g_app.vfBackend`, which the GUI never sets while it
  runs through the service, so neither could fire in the GUI (GUI sessions in
  the local debug log show no backend selection).
- Fixing only that would have warned every board without a pinned ClkDomains
  schema: the CMP 40HX snapshot carries XBAR/SYS/VIDEO refused
  (`missingMask=0x380`). The reduced-surface trigger and its text now consider
  board-level domains only (`gpu_capability_board_domains()`).
- `source/gpu_support_warning_policy.h`; tests 12230-12237; gates in
  `tools/gpu_support_gates.py`.
- Not changed: the self-test's surface class and verdict still count the
  advanced domains, so such boards report `PARTIAL` there.

## 2026-11-18: Skippable startup warning for NVIDIA CMP mining boards

- Requested with the CMP 40HX support (issue 13): guard it behind a warning the
  user can skip once or for good. New third GUI tier between the family and
  reduced-surface tiers, abortable, opt-out `[warnings] hide_cmp_board_warning`.
- Identity: confirmed id `0x1F0B` or the `CMP <n>HX` name
  (`source/gpu_cmp_policy.h`); reads the snapshot's adapter identity, not the
  VF backend. Self-test prints a NOTE. Tests 12220-12227.
- Found while wiring it: the two older tiers keyed on `g_app.vfBackend`, which
  the service-mode GUI does not set; fixed in the entry above.

## 2026-11-18: VF status requests stop at the 128-point table

- Report (issue 13): an NVIDIA CMP 40HX on a modified driver loaded no curve.
  The reporter's prototype source (based on 0.26.0) and debug log show the
  architecture query answering `TU100` (so the backend was already Turing) and
  a 131-point VF-info mask; status refused the request naming points 128..130.
- Fix: `source/vf_point_mask_policy.h`; every VF status request names points
  0..127 only (Windows, Linux reader/probe, capture, self-test). The VF-info
  cache moved to `source/main_vf_info_cache.cpp` (NVML shard ratchet lowered to
  827) and logs the mask extent; the self-test compares bounded and full status
  reads.
- Not adopted from the prototype: the PCI device-id family fallback (not
  needed, unconfirmed ids) and a two-attempt status read.
- Tests 12200-12208; gates `tools/gpu_support_gates.py`. RTX 5070 self-test:
  132 advertised points, bounded and full reads identical. No CMP hardware run.

## 2026-11-18: Linux snapshot gates honour the inert power request

- Follow-up to F-FANLESS: the Linux daemon precondition gate and the TUI gates
  (draft binding, edit staging, Apply, profile-load status) never applied the
  F-POWER-SURFACE inert rule, so on a board without a readable power target a
  saved profile (mandatory `power_limit_pct=100`) stayed a detached TUI draft.
  Found by code reading, not a report.
- Fix: `service_snapshot_missing_mutation_domains()` exempts board-default
  power when POWER is absent from the published domains; the predicate
  `desired_power_request_is_board_default()` is shared with
  `linux_power_request_is_inert()`. The helper header was renamed to
  `source/service_inert_request_domains.h`.
- Tests 12155-12159 (TUI binding on a powerless and fanless snapshot); gates
  in `tools/readback_gates.py`. Not run on hardware.

## 2026-11-18: Apply works on GPUs without a controllable fan (F-FANLESS)

- Report: on an RTX 4080 Laptop GPU the fan controls were disabled at Auto and
  no undervolt could be applied.
- Windows root cause: `fan_setting_matches_current()` returned false whenever no
  fan was reported, so every GUI Apply carried a fan-auto request; the service
  attempted `nvml_set_fan_auto()`, which refuses without a fan, and that core
  failure rolled back the whole Apply. Linux refused any fan-owning request as
  an unavailable domain, so saved profiles (always carrying `fan_mode`) failed.
- Fix: shared pure rule `source/fan_request_policy.h` (Auto inert, Fixed/Curve
  refused before writes, positive evidence required), wired into the new
  Windows shard `source/main_fan_apply.h` (extracted from
  `main_fan_runtime.cpp` / `main_runtime_nvml.cpp`, size ratchets lowered), the
  GUI capture/profile-load paths, Linux preflight, transaction phase and daemon
  gate. Linux now classifies a reported zero-fan board ABSENT like Windows.
- Linux TUI: draft binding, edit staging, Apply and profile-load status now use
  `source/service_inert_request_domains.h`, the same snapshot-based missing-domain
  mask as the daemon gate; Auto stays selectable on a fanless GPU. The Linux fan
  setters moved to `source/linux_backend_fan_control.h` (size limit).
- Tests: `tests/fan_request_apply_tests.cpp` (12100-12136, executes the Windows
  fan step with a scripted driver; mutation-checked: the pre-fix predicate
  fails 12120), `tests/linux_scope_preflight_tests.cpp` (12140-12145),
  `tests/regression_main.cpp` TUI binding (12150-12154), `tools/fan_gates.py`
  `check_fanless_request_rule()`.
- Unverified: no notebook hardware run.

## 2026-11-16: Fix Win32 `WndProc` stack overflow (`0xC00000FD`) under ThinLTO

- Root cause: under release `-Oz -flto`, ThinLTO inlined single-caller UI/review helpers directly into `WndProc` (`ui_main_window.cpp`), where value-reset assignments (`review = {}`, `output = {}`, `g_app.guiSource = {}`) materialized ~180–192 KB stack temporaries for `ProfileDestinationReview`, `ProfileConversionPlan`, and `ProfileEditorDocument` (`WndProc` frame reached `0x31788` = 202,632 bytes per message). Minimizing to tray (`ShowWindow(SW_HIDE)`) triggered synchronous Win32 re-entrancy through `WndProc` (`WM_SYSCOMMAND` -> `WM_SHOWWINDOW` -> `WM_IME_SETCONTEXT` -> `WM_IME_NOTIFY`) and overflowed the 1 MiB UI thread stack.
- Added in-place `profile_*_reset()` helpers (`source/profile_document.h`, `source/profile_control_feasibility.h`, `source/profile_conversion_batch.h`, `source/profile_domain_conversions.h`, `source/profile_destination_review.h`, `source/profile_editor_document.h`) and moved large `ProfileMappingReport`, `ProfileDestinationTopology`, `ProfileDocument`, `CurvePrefixRepair`, `DesiredSettings`, and path buffers onto `std::make_unique` in UI/review/assistance/proposal paths (`source/profile_runtime_resolution.h`, `source/profile_check_commands.h`, `source/profile_curve_assistance.h`, `source/profile_capture_proposals.h`, `source/profile_transfer_window.h`, `source/ui_curve_prepare.cpp`, `source/ui_main_apply_dispatch.h`, `source/gui_profile_commands.cpp`, `source/gui_profile_source.cpp`, `source/gui_profile_source_review.cpp`).
- Added `GC_NOINLINE` in `source/platform.h` and extracted heavy message/command branches out of `WndProc` (`source/ui_main_window.cpp`), `GuiUpdateDialogProc` (`source/gui_update_dialog.cpp`), `AutoProfileDialogProc` (`source/auto_profile_dialog.cpp`), `apply_changes` / `reset_curve` (`source/ui_main_apply_dispatch.h`, `source/ui_main_apply.cpp`), and capture/transfer handlers (`source/gui_profile_capture.cpp`), reducing all `WNDPROC` / `DLGPROC` stack frames below 2 KB.
- Added regression checks in `tools/ui_gates.py` (`check_wndproc_stack_discipline()`), `tests/profile_conversion_tests.cpp` (`8485-8491`), and `tests/profile_source_window_tests.cpp`, plus a concise bullet under `### Fixed` in `CHANGELOG.md`.

## 2026-11-16: Final acceptance fuzzing, wiki audit, and deliverable build (build 373)

- Extended `tests/profile_codec_fuzz.h` with structured `curve_plan_evaluate()`
  and `profile_pin_observation_analyze()` property checks (extreme ranges,
  overflows, invalid masks, non-mutation, and bounded outputs) and added
  sanitized seeds (`mixed-kinds.gcprofile`, `malformed-relations.gcprofile`)
  under `tests/fuzz-corpus/profile_codec/`.
- Ran all 9 libFuzzer targets (`--fuzz --fuzz-runs 5000`) under ASan + UBSan with
  zero findings (`profile_codec` reached cov 2085 / ft 4006).
- Completed semantic audit across `llm-wiki/*.md` (no orphan pages; cleared
  stale `pending`/`gated` notes in top summaries against completed authoring,
  replay, assistance, and Tier 3 pin observation docs) and verified `CHANGELOG.md`
  `## Unreleased` stays under the ~400-word budget.
- Completed plain deliverable `build.py` (build 373) and verified all 12
  expected packages (Windows MSVC-ABI + release x64/arm64 installers/7z and
  Linux x64/arm64 tarballs/Arch packages) and all 20 packaged application/service
  binaries against fresh timestamps, SHA-256 sidecars, and extracted bytes.
- Hardware boundaries remain explicitly unverified on physical hardware
  (RTX 5080 and Pascal live replays, live hardware burst sampling, live
  multi-GPU/driver-error injection, and physical native ARM64 runs).

## 2026-11-16: User-started workload pin observation (Tier 3)

- Added pure analyzer `source/profile_pin_observation.h` and isolated read-only
  NVML burst sampler `source/nvml_pin_observation_sampler.h` (bound by exact
  captured `HardwareCaptureBinding` PCI address, no sleeps/writers, frozen wire
  protocols unchanged), plus Tier 1/2 supremacy and confirmation helpers
  (`profile_capture_pin_has_stronger_tier()`,
  `profile_capture_apply_pin_observation()`,
  `profile_capture_report_observation_result()`) in
  `source/profile_capture_proposals.h`.
- Wired explicit user-triggered observation and MHz confirmation/editing across
  CLI (`--observe-pin`, `--confirm-pin-mhz` in `profile_capture_commands.h`,
  `profile_commands_windows.h`, `profile_commands_linux.h`, `main_cli_help.cpp`,
  `linux_cli_options.cpp`), Windows GUI (`ProfileSourceWindow`,
  `gui_profile_capture.cpp`, `gui_profile_source.cpp`), and Linux TUI
  (`linux_tui_capture_draft.h`, `linux_tui_layout_fan_profiles.cpp`,
  `linux_tui_actions.cpp`, `linux_tui_layout.h`, `linux_tui_internal.h`), keeping
  passive capture idle-safe and preserving `user_confirmed` vs `user`
  provenance.
- Verification: `--gates`, `--test`, `--test --asan`, `--check --target all`
  (all 10 Windows/Linux targets), `--tidy` (0 new findings), and WSL Linux UBSan
  regressions passed, with new regression coverage in
  `tests/profile_pin_observation_tests.cpp` (`9900-9918`),
  `tests/profile_capture_commands_tests.cpp` (`9920-9925`),
  `tests/gui_profile_capture_tests.cpp` (`9930-9935`),
  `tests/profile_source_window_tests.cpp` (`9936-9939`), and
  `tests/tui_capture_proposals_tests.cpp` (`9940-9946`). Live physical-GPU
  burst sampling remains unverified without hardware.

## 2026-11-16: Compatible-curve assistance (prefix repair + closest-target search)

- Extended `curve_prefix_repair_prepare()` (`convertOffsetIntent`) to retain
  exact captured-offset intent under proven baselines, convert `PROJECTED`
  prefix points explicitly to typed values, and refuse shaped live baselines
  with `CURVE_PREFIX_REPAIR_BASELINE_REQUIRED`.
- Created `source/profile_curve_assistance.h` implementing `PROFILE_ASSIST_PREFIX`,
  `PROFILE_ASSIST_CLOSEST_TARGET`, and `PROFILE_ASSIST_COMBINED`: extended-GCD
  CRT grid intersection (`1 MHz` pin grid + anchor `vfGrid`), bounded `<= 65536`
  descending search via the shared complete planner (without binary-search
  monotonicity assumptions), distinct `NO_COMPATIBLE_TARGET` vs `INDETERMINATE` vs
  `ESTIMATE` vs `BASELINE_REQUIRED` statuses, and revision/capture binding.
- Wired `--prepare-curve prefix|closest-target|combined` into
  `profile_check_commands.h` + CLI help/options, confirmation flow into Windows
  `ProfileSourceWindow` (`gui_profile_source_review.cpp`,
  `gui_profile_source.cpp`), and two-step prepare+accept controls into Linux TUI
  (`linux_tui_layout_fan_profiles.cpp`, `linux_tui_mapped_draft.h`,
  `linux_tui_render.cpp`, `linux_tui_actions.cpp`, `linux_tui_source_check.h`).
- Verification: `--gates`, `--test`, `--test --asan`, `--check --target all`,
  `--tidy` (0 new findings), and WSL Linux UBSan regressions passed, with new
  tests in `profile_curve_assistance_tests.cpp` (`9800-9825`),
  `profile_check_commands_cases.h` (`9830-9836`),
  `gui_profile_source_review_tests.cpp` (`9840-9845`),
  `profile_source_window_tests.cpp` (`9850-9853`),
  `tui_profile_check_tests.cpp` (`9860-9861`), and
  `profile_mapped_draft_tests.cpp` (`9870-9874`). Hardware replay remains
  unverified.

## 2026-11-16: Per-domain batch conversions and captured-tail restore

- Added `source/profile_domain_conversions.h` with shared per-domain batch
  conversion planning/acceptance (`profile_conversion_plan_build()`,
  `profile_conversion_accept_item()`, refusing voltage batches, unknown grids
  and constraint-breaking rounding) and no-recapture captured-tail restoration
  (`profile_document_restore_captured_tail()`).
- Wired `PROFILE_COMMAND_CONVERSION_REQUIRED` (`4`), `--convert-domain`,
  `--restore-captured-tail`, and `--output` into `profile_check_commands.h` +
  CLI help text, preserving unmodified source files and leaving editor preview
  decisions intact.
- Exposed conversion review/acceptance and exact captured-tail restore in Windows
  `ProfileSourceWindow` (`gui_profile_source_review.cpp`,
  `gui_profile_source.cpp`) and Linux TUI (`linux_tui_layout_fan_profiles.cpp`,
  `linux_tui_mapped_draft.h`, `linux_tui_render.cpp`, `linux_tui_actions.cpp`),
  fixing a post-reset `ProfileDestinationReview` use-after-free caught by ASan.
- Verification: `--gates`, `--test`, `--test --asan`, `--check --target all`,
  `--tidy` (0 new findings), and WSL Linux UBSan regressions passed, with new
  assertions in `profile_conversion_tests.cpp` (`8475-8484`),
  `profile_check_commands_cases.h` (`9120-9127`),
  `gui_profile_source_review_tests.cpp` (`9394-9397`),
  `profile_source_window_tests.cpp` (`9411-9416`),
  `tui_profile_check_tests.cpp` (`9275-9276`), and
  `profile_mapped_draft_tests.cpp` (`9678-9680`). Hardware replay remains
  unverified.

## 2026-11-16: Activate exact/captured replay, extended INI persistence, and backend fixes

- Activated runtime authoring/captured replay (`desired_authoring_runtime_ready()`,
  `service_protocol_validation.h`, `service_scoped_apply_policy.h`,
  `service_lifecycle_policy.h`, `profile_check_commands.h`) and switched
  replacement callers (`desired_prepare_replacement_request()`) so scoped
  profiles promote cleanly to `DESIRED_SCOPE_REPLACE_PROFILE` without forcing
  `resetOcBeforeApply`, while legacy configs retain reset-before-apply.
- Added shared `source/profile_desired_ini_ext.h` wired across Windows and Linux
  INI persistence (`config_profiles.cpp`, `linux_port_profiles.cpp`,
  `main_shell.cpp`, `main_runtime_capture.cpp`, `config_profiles_ui.cpp`),
  keeping scoped unowned domains omitted, skipping legacy coercions on scoped
  profiles, validating before IPC canonicalization, and resolving
  `PROFILE_SCOPE_EXPLICIT_RELEASE` in `profile_runtime_resolution.h` and
  `profile_control_feasibility.h`.
- Fixed Windows `authoringCurveWrite` pre-write evidence (`apply_authoring_curve_evidence`),
  `apply_authoring_prepare_verify_desired`, `apply_authoring_flatten_tally`
  (`gpu_backend_apply_authoring.h`, `gpu_backend_apply_diagnostics.h`,
  `gpu_backend_apply.cpp`), and Linux daemon rollback preimage capture on
  released/switched named graphics surfaces (`linux_graphics_offset_control.h`,
  `linux_backend_mutation.cpp`, `linux_daemon.cpp`).
- Verification: `--gates`, `--check --target all`, `--tidy`, `--test`,
  `--test --asan`, and WSL Linux UBSan suites passed cleanly, with new cases in
  `captured_intent_runtime_tests.cpp` (`8061-8071`),
  `profile_control_feasibility_tests.cpp` (`9115-9117`),
  `windows_vf_exact_tests.cpp` (`8783-8788`), and
  `linux_clock_offset_tests.cpp` (`9003-9005`). Hardware replay remains
  unverified. See
  [persistence-schema.md](../persistence-schema.md#exact-authoring--captured-replay-activation-and-ini-persistence-2026-11-16).

## 2026-11-15: Exclude unowned external state from Save and live lock detection

- Isolated live lock adoption and Save pre-tail preservation from unowned
  external GPU state (`source/gpu_lock_ownership_policy.h`, `source/gpu_backend.cpp`,
  `source/main_gpu_state.cpp`, `source/main_state_sync.cpp`,
  `source/main_runtime_control.cpp`, `source/main_runtime_capture.cpp`,
  `source/main_shell.cpp`). Unowned live flat tails no longer populate
  `g_app.locked*` / `g_app.appliedLock*` (`ownership=external` logged once),
  removed dormant `captureAllCurvePoints`, and constrained `preTailInferred`
  exclusively to Green Curve's own previously applied/active-service intent
  (including `curvePointCaptured`).
- Updated Windows GUI omission confirmation (`source/ui_profile_save_notice.cpp`,
  `source/gui_profile_commands.cpp`) to offer opening Capture after Save on
  `IDYES`, and updated Linux TUI Save omission status to count
  `curvePointCaptured` and direct the user to Capture (`source/linux_tui_actions.cpp`).
- Regressions (`tests/curve_plan_tests.cpp`, assertions `7894-7899`), source
  gates (`tools/ui_gates.py`), `--gates`, `--test`, `--check --target all`, and
  WSL Linux UBSan regressions pass. Hardware live-curve Save/capture runs remain
  unverified. See [config-profiles.md](../config-profiles.md#save-names-what-it-leaves-out-2026-11-15).

## 2026-11-15: Backend modeled lockless transition integration

- Connected shared modeled lockless transition preflight and post-reset review
  (`source/authoring_modeled_transition_review.h`) to both Windows
  (`gpu_backend_apply_authoring.h`, `gpu_backend_apply.cpp`,
  `ApplyClockCeilingGuard::apply_modeled_plan`) and Linux
  (`linux_graphics_offset_control.h`, `linux_apply_modeled_review.h`,
  `linux_apply_arm_modeled_post_reset`, `linux_backend_mutation.cpp`) apply paths.
- Bound `scalarBeforeCurve` to nonzero incoming named graphics surface across
  preflight and post-reset review; deferred modeled planning across shaped
  `resetOcBeforeApply` transitions until fresh stock readback while preserving
  outgoing ceiling entitlement (`outgoingCeilingMHz`, `g_linuxOutgoingCeilingMHz`)
  and `UPDATE_INCLUDED` pin authority. Updated `tools/apply_ceiling_gates.py`.
- Fake-driver regressions (`8986-8996` Windows, `8997-9002` Linux, plus
  `tests/clock_transition_tests.cpp`), `--gates`, `--test`, `--test --asan`,
  `--check --target all`, `--tidy` (34 baselined, 0 new), and WSL Linux UBSan
  regressions pass. `desired_authoring_runtime_ready()` and live graphics replay
  remain gated; hardware composition/replay remain unverified. See
  [clock-transition-audit.md](../clock-transition-audit.md#modeled-lockless-transition-protection-2026-11-15).

## 2026-11-15: Native capture representation choices

- Windows and the TUI select frozen exact/flatten/pin proposals with separate
  omission and unfinished-draft decisions. Session/ownership/target drift
  expires TUI capture without changing previous source or input; telemetry
  refresh keeps the snapshot. Fresh discard review prevents late dirty input
  from being replaced silently.
- Cases 9720-9763 cover production controller/transport/lifetime helpers,
  unavailable choices, keyboard/DPI behavior and compact layouts. An offscreen
  native render confirms representation/report geometry. See
  [config-profiles.md](../config-profiles.md#capture-lock-proposals-2026-11-15).
- Windows normal/ASan/UBSan, all-target checks, source gates and native Linux
  fixtures pass; static analysis adds no findings. A plain build freshly
  produced all 12 packages, with all 20 packaged application/service images
  independently compared to the outputs. Physical replay remains unverified.

## 2026-11-15: Reviewed CLI capture lock proposals

- The shared capture proposal layer reuses tolerant physical-voltage recognition
  and the complete planner. Explicit CLI representation choices retain original
  tail controls as observations and never imply Apply or ownership.
- Pin sources distinguish validated fixed getters, retained applied intent and
  unknown state. Matching generation/ownership revisions bind retained intent;
  absent passive snapshot capability stays unknown. Cases 9680-9715 cover exact
  preservation, hidden anchors, evidence/constraint failures and bounded topology.
  Native choice controls now consume these proposals; user observation and
  physical replay remain unverified. See [config-profiles.md](../config-profiles.md#capture-lock-proposals-2026-11-15).

## 2026-11-15: Reviewed scalar source submission

- Windows/TUI source checks retain complete control revisions. A separate Use
  mapped draft decision stages exact supported scalar intent; Apply passes the
  frozen value and token through existing transports. Graphics/curve replay
  stays gated until transition integration is complete.
- Windows dispatch rechecks after modal confirmations, preserves manual warning
  gates and submits ad hoc intent without borrowing a previous shared-slot
  reference. Executing fixtures cover stale controls, cancellation, exact
  payloads, independent draft binding and native/compact action reachability.
  See [config-profiles.md](../config-profiles.md#reviewed-source-submission-2026-11-15).

## 2026-11-15: Exact baseline-to-transition factory

- The model factory binds complete physical topology and authoritative point
  intent to fresh zero-control/reset evidence, checking writable membership,
  range and exact grid before calculating prospective offsets. Absolute
  targets account for the future scalar without modifying source intent.
- Cases 9600-9623 execute target rebasing, binding drift, missing evidence,
  authority and exact-grid failures, plus safe-order adoption with real peaks.
  The Windows ASan/UBSan suite passes. Runtime callers remain pending; no
  authoring replay or physical composition claim is activated.

## 2026-11-15: Modeled lockless transition guard foundation

- Shared exact-Hz planning computes monotonic final and intermediate peaks,
  separates baseline/composition/authority requirements and preserves the
  lockless single-batch path. Modeled protection cannot relax an outgoing cap
  or use a symmetric clock-floor fallback.
- Windows/Linux guard consumers accept the typed review descriptor and recheck
  current control availability. Cases 9550-9596 exercise pure planning and both
  production guard helpers with scripted drivers; omitting collapse fails 9550.
  Fresh model factories and replay activation remain pending. See
  [clock-transition-audit.md](../clock-transition-audit.md#modeled-lockless-transition-protection-2026-11-15).
- Windows normal/ASan/UBSan and native Linux UBSan pass; all-target checks and
  static analysis pass with no new findings. Model adoption stays separate from
  the lightweight review types used by isolated helper fixtures.

## 2026-11-15: Windows offline transfer pane

- Profiles & tools provides native file selection, exact preview and confirmed
  atomic import/export without a connected GPU. Existing source input survives
  cancel, errors, exports and import-only confirmation; loading imported intent
  requires a separate discard decision.
- Immutable file jobs use the existing coordinator and a retained completion
  slot; failed wake notifications cannot lose a result. Cases 9510-9541 execute
  the production controller with scripted
  files and native controls, including stale replies, conflicts, DPI and caret
  preservation. See [config-profiles.md](../config-profiles.md#windows-reviewed-profile-transfer-2026-11-15).
- Windows normal/ASan/UBSan, all-target checks and gates pass; static analysis
  adds no findings. Discard/keyboard/focus bypasses fail 9523/9538/9540, and the
  native options/review panes were rendered and inspected offscreen.

## 2026-11-15: Reviewed TUI profile transfer

- Transfer previews frozen file bytes and an atomic bank edit before any
  storage mutation. Import-only confirmation preserves unfinished editor input;
  loading an imported source has a separate discard decision. No GPU writes
  or daemon startup-snapshot changes occur.
- Shared preparation and TUI controller cases 9440-9491 cover exact units,
  one/five-profile transfer, conflicts, Unicode paths, independent decisions
  and minimum-size controls. Full Windows normal/ASan/UBSan, native Linux UBSan
  and all-target checks pass. Discard bypass fails 9465; static analysis adds no
  findings. See [config-profiles.md](../config-profiles.md#tui-reviewed-profile-transfer-2026-11-15).

## 2026-11-14: Windows capture into a source draft

- Profiles & tools exposes a temporary capture pane with independent omission
  and draft-discard decisions. Frozen acceptance installs an unsaved exact
  source; cancel/failure preserve canonical and legacy invalid input.
- The shared passive queue supports matching cancellation; active reads finish
  and stale results are freed. Cases 9394-9433 exercise cancellation, native
  controls/DPI/focus and production controller acceptance with scripted reads.
  See [config-profiles.md](../config-profiles.md#windows-capture-into-an-unsaved-source-draft-2026-11-14).
- Full Windows normal/ASan/UBSan, native Linux UBSan and all-target checks pass.
  Bypassing discard fails 9417; hiding the leading checkbox fails 9433.
  Static analysis adds no findings; the native pane was rendered offscreen.

## 2026-11-14: Explicit Windows preview controls

- Native source checks offer named graphics/memory controls without changing
  saved source meaning. Choice changes expire pending and completed reviews;
  loading another source resets choices to Auto.
- Cases 9387-9393 cover native selection, job binding, absent domains, reload
  defaults, keyboard focus scrolling and measured caption fit at high DPI.
  See [config-profiles.md](../config-profiles.md#windows-read-only-destination-checks-2026-11-14).
- Focused native ASan/UBSan tests and all-target builds pass. Dropping a chosen
  API fails 9389; omitting combo focus scrolling reproduces 9393.

## 2026-11-14: Windows passive destination checks

- The native source editor queues a named passive read through the existing
  coordinator and displays the shared mapping/control report. Source input,
  ownership and session changes expire in-flight or completed reviews.
- Cases 9350-9386 cover request/session policy, native report controls and
  production GUI callbacks with scripted transport. See
  [config-profiles.md](../config-profiles.md#windows-read-only-destination-checks-2026-11-14).
- Full Windows ASan/UBSan regressions, native Linux UBSan fixtures and all-target
  builds pass. Omitting input invalidation fails 9376; omitting ownership
  comparison fails 9356. Static analysis adds no findings. Hardware is unverified.

## 2026-11-14: Windows source profile editing

- Canonical personal slots open a separate source editor with shared precise
  editing and atomic storage; offline legacy loads keep unresolved identities.
  Source drafts remain independent of live selection, reconnect and Reset.
- Cases 9330-9349 execute native hidden-window input, Save, DPI, scrolling,
  read-only fields and discard lifetimes. Source Apply stays gated pending
  destination acceptance. See [config-profiles.md](../config-profiles.md#windows-canonical-source-editor-2026-11-14).
- Full Windows normal/sanitized regressions and all-target builds pass.
  Bypassing unfinished-input validation fails case 9336. Static analysis reports
  no new findings. Physical GPU writes were not performed.

## 2026-11-14: TUI capture-to-draft workflow

- Capture exposes domain selection and a bounded snapshot review through the
  shared CLI engine. Explicit exact/partial/discard choices stage an unsaved
  source without file writes, a second read or applied ownership.
- Cases 9295-9329 cover modal visibility, keyboard/focus, strict omissions,
  preserved precision, owned zero and responsive report layouts. See
  [config-profiles.md](../config-profiles.md#tui-capture-into-an-unsaved-source-draft-2026-11-14).
- Focused ASan/UBSan, full Windows regressions, native Linux UBSan and all-target
  builds passed. Omitting unsaved state fails 9305; allowing an unseen read
  fails 9301. Static analysis added no findings. Physical GPU writes were not
  performed; flatten/pin conversion and mapped replay remain pending.

## 2026-11-14: TUI scalar edits replace precise intent

- Explicit memory/power edits update precise authority as well as display
  values, preserve named memory controls and keep unrelated intent intact.
- Cases 9286-9294 include edits whose displayed integer does not change but
  whose precise meaning does. Accepted edits emit authoritative diagnostics.
  See [config-profiles.md](../config-profiles.md#explicit-scalar-edits-over-precise-intent-2026-11-14).
- Focused ASan/UBSan, full Windows regressions, native Linux UBSan and
  all-target builds passed. Keeping the previous exact memory/power authority
  fails 9287/9288 respectively. Static analysis added no findings.

## 2026-11-14: Destination-check session lifetime

- TUI Check names the shown GPU and rejects changed service/GPU/ownership
  evidence. Cached previews expire on lifetime changes while preserving the
  source; ordinary telemetry keeps the report readable.
- Portable source drafts survive GPU selection. Legacy draft and active-GPU
  ownership guards remain in force. Cases 9275-9285 drive production Check,
  refresh and selector helpers through scripted transport. See
  [config-profiles.md](../config-profiles.md#tui-review-session-lifetime-2026-11-14).
- Focused ASan/UBSan, full Windows regressions, native Linux UBSan and
  all-target builds passed. Omitting the named target fails 9275; omitting
  reconciliation fails 9280. The extracted hash body is unchanged after
  newline normalization. Static analysis added no findings.

## 2026-11-14: Typed destination review results

- CLI/editor checks share staged source, capture, mapping, runtime and planner
  results. The TUI consumes typed fields, binds its local revision and clears
  stale reviews on source/control changes. No Apply authority is granted.
- Memory grid conversion and application-range refusals have distinct reasons;
  exact source values are preserved. Cases 9265-9274 cover the result stages,
  refusals and reset contract. See
  [config-profiles.md](../config-profiles.md#structured-destination-review-2026-11-14).
- Full Windows regressions, focused ASan/UBSan, native Linux UBSan and
  all-target builds passed. Omitting result reset fails 9266; static analysis
  retained 34 baseline findings and added none.

## 2026-11-14: Offline TUI source editing

- Source points and included clock offsets accept exact decimal MHz without a
  daemon. Typing explicitly converts a point to absolute intent; untouched
  source values, rational power and lock targets remain unchanged.
- Cases 9241-9264 cover numeric limits, refusal preservation, hidden/read-only
  source identities, slot round-trip and editable layouts. Apply stays detached.
  See [config-profiles.md](../config-profiles.md#offline-tui-source-edits-2026-11-14).
- Full Windows regressions, focused ASan/UBSan, native Linux UBSan and
  all-target builds passed. Retaining a captured kind after typing fails 9247.
  Static analysis retained 34 baseline findings and added none.

## 2026-11-14: TUI source destination checks

- The TUI uses the shared CLI engine to check its in-memory source through
  passive Capture. Control preview choices preserve source intent; reports
  wrap and scroll without hidden trailing bounds.
- Cases 9230-9240 cover precise API selection, uncertainty/refusal, malformed
  evidence and compact report layouts. No Apply authority is published. See
  [config-profiles.md](../config-profiles.md#read-only-tui-destination-checks-2026-11-14).
- Full Windows regressions, focused ASan/UBSan, native Linux UBSan, all-target
  builds and source gates passed. Omitting report wrapping fails 9240.
  Static analysis retained the baseline and added no findings.

## 2026-11-14: Canonical source profiles in the TUI

- The TUI retains canonical source documents independently of display values;
  Load/Save preserve hidden and precise intent without a GPU. A source viewer
  separates exact stored intent from the live destination graph.
- CLI and TUI share synchronized atomic slot I/O. Source candidates include the
  full document during discard confirmation; dirty state includes persisted
  metadata. Mapped editing and Apply activation remain pending. See
  [config-profiles.md](../config-profiles.md#canonical-source-slots-in-the-tui-2026-11-14).
- Cases 9210-9226 cover offline Save/restart/Load/export and conflict behavior.
- Full Windows ASan, native Linux UBSan, both production CLI fixtures,
  all-target builds and source gates passed; static analysis added no findings.
  Replacing document dirty comparison with control equality fails 9221.

## 2026-11-14: Unsaved profile draft replacement

- Linux Load freezes a candidate, renders explicit Keep/Discard confirmation
  and blocks unrelated input until resolved. Cancellation preserves invalid
  edit text and no confirmation can act before it is visible.
- Windows asks before replacing dirty values when comparison fails rather
  than treating missing comparison as permission to discard them. See
  [config-profiles.md](../config-profiles.md#confirming-draft-replacement-2026-11-14).
- Cases 9190-9205 exercise pending-load and layout behavior without a daemon.
- Full native regressions, focused ASan/UBSan, native Linux UBSan and all-target
  builds passed. Static analysis added no findings; omitting the dirty guard
  fails 9190. Native Windows dialog interaction remains unverified.

## 2026-11-14: Windows named graphics handoff

- Passive preflight and the actual release bind outgoing/incoming APIs, require
  installed protection for nonzero handoff and retain durable coverage until
  successful completion. VF routing does not clear an unrelated preferred API.
- Cases 9160-9183 cover drift, missing protection, preparation failure, coupled
  owned zero, baseline review updates and post-handback curve reads. See
  [clock-transition-audit.md](../clock-transition-audit.md#windows-named-control-handoff-2026-11-14).
- Focused/full Windows ASan regressions, native Linux UBSan and all-target
  builds passed. Omitting the actual preflight's handoff review fails 9178;
  a read-only refusal preserves ownership of zero.
- Incoming scalar composition is measured from the fresh post-handback sample,
  independently of the clock increase caused by releasing an outgoing offset.
- Static analysis retained 34 baseline findings and added none. Keeping the
  old pre-handoff measurement sample fails 9182.

## 2026-11-14: Linux named graphics handoff

- Apply releases the outgoing named API under reviewed protection, retains
  exact preimages for both APIs and verifies their combined final state before
  clock handover. A failed incoming submission preserves earlier attempt
  evidence; owned zero participates in coupled-API recovery.
- Cases 9122-9151 exercise drift refusals, absent protection, exact handback,
  VF routing, baseline review updates and coupled failures. See
  [clock-transition-audit.md](../clock-transition-audit.md#linux-named-control-handoff-2026-11-14).
- Full native Windows tests, focused ASan/UBSan, native Linux UBSan fixtures
  and all-target checks passed; static analysis retained 34 baseline findings
  and added none. Removing the handoff fails 9124.

## 2026-11-14: Both named clock controls in passive review

- Capture schema 3 includes both graphics/memory APIs. Protocol 37 carries
  compiler-checked observation/response sizes of 4960/19568 bytes; requests,
  snapshots and persisted authoring layouts do not change.
- Both values bind consistency and fresh review. Nonzero alternatives remain
  partial observations; exact control previews never borrow another API's
  values. CLI choices affect a derived preview and preserve saved intent.
- Cases 9100-9121 and service-response fuzz seeds cover dual reads, malformed
  metadata, drift, stale review, explicit choices and source preservation. See
  [profile-document.md](../profile-document.md#named-clock-controls-in-passive-review-2026-11-14).
- Full Windows ASan regressions, native Linux UBSan fixtures and both platforms'
  production CLI checks passed, as did all-target checks, 5000 service-response
  fuzz runs and static analysis (34 baseline findings, zero new).

## 2026-11-14: Final combined graphics recovery verification

- Named APIs are verified together after scalar recovery; subsequent VF writes
  must preserve that result before protection or recovery coverage retires.
  A mismatch retains uncertainty even if every individual setter returned a
  matching immediate readback.
- Cases 9089-9097 and the production Linux rollback fixture exercise coupled
  APIs, late curve clobbering, refusal before unlock and successful retry. See
  [clock-transition-audit.md](../clock-transition-audit.md#final-named-control-recovery-verification-2026-11-14).
- Native Windows/Linux regressions, focused ASan/UBSan, all-target compile
  checks and static analysis passed. Removing final readback fails 9089.

## 2026-11-14: Durable Linux named graphics recovery

- Active records freeze the previous authoring layout and add named-control
  coverage. Every named write, including automatic replay, requires a durable
  PREPARED record and a fresh operation permission.
- Exact snapshots and rollback preserve both APIs, owned zero and attempted
  controls. Failed rollback after Reset retains recovery coverage. Pending
  records bind explicit Reset to their stored GPU even with startup replay off.
- Cases 9060-9088 and the transition fixture cover preparation refusal, precise
  recovery, no-write ownership rollback, target mismatch, migration and old
  padding. Cross-surface replay activation remains pending. See
  [persistence-schema.md](../persistence-schema.md#linux-graphics-control-recovery-2026-11-14).
- Native Linux file tests passed with real root ownership and ordinary-user
  identity adaptation. ASan/UBSan, all-target checks and static analysis passed;
  removing preparation fails 9060. Positive UUID matches preserve recovery
  across PCI movement; incompatible replacements refuse before transfer.

## 2026-11-14: Native Linux production profile-transfer verification

- The verified production ELF passed the complete offline transfer fixture in
  native Linux scratch storage under WSL, including Unicode-bank replacement
  and exact restart/export. Each client invocation is bounded; temporary files
  are removed, and no GPU is accessed.
- The fixture now explicitly selects Windows format for foreign INI export
  and separately checks each platform's native legacy layout. The previous
  platform assumption failed on Linux; the corrected workflow passes. See
  [config-profiles.md](../config-profiles.md#portable-documents-and-offline-transfer-2026-11-13).

## 2026-11-13: Durable Windows named graphics-control recovery

- The ownership marker freezes its 216-byte predecessor and adds validated
  control coverage in version 2 (224 bytes). New named control coverage is
  persisted before submission; a failed store refuses without a scalar setter.
- Owned zero retains its control identity. Reset/rollback repair all outstanding
  named controls, and a same-boot handback restores coverage after target/epoch
  checks. Cases 9033-9059 cover migration, padding, failed preparation, zero,
  restarted coverage, target-bound takeover, unrelated refusal and exact repair. See
  [persistence-schema.md](../persistence-schema.md#windows-graphics-control-recovery-marker-2026-11-13).
- Native Windows sanitizers and Linux execution passed; ignoring durable
  preparation failure fails 9043. All-target builds passed and static analysis
  added no findings. Replay activation still requires the remaining transition
  and cross-surface recovery work.

## 2026-11-13: Unicode document-bank preservation

- Document-bank edits and Windows native section inspection share a bounded
  encoding adapter. UTF-16LE stays UTF-16LE, unrelated code units survive, and
  conflict detection compares the original raw generation. Malformed Unicode
  refuses without replacement; existing BOM-less bytes remain opaque.
- Cases 9018-9032 cover exact encoding, surrogate pairs, retained preferences,
  stale edits, malformed data and bounds. The executable transfer fixture and
  codec fuzz boundary also exercise encoding; Windows production section reads
  and wide INI getters consume the resulting file. The pre-fix NUL rejection
  fails 9019. ASan/UBSan, native Linux, all-target builds, executable workflows
  and 5000 codec fuzz runs passed. See
  [config-profiles.md](../config-profiles.md#portable-documents-and-offline-transfer-2026-11-13).

## 2026-11-13: Explicit legacy profile transfer

- Source-format adapters preserve Windows/Linux point semantics, exact memory
  units, explicit locks and fan intent without live repair. Ambiguous units or
  curve meaning require choices; unresolved indices never acquire destination
  voltages. Source records and destination slots have separate selections.
- Native legacy export uses the raw decoder. Cases 8986-9008 and 9010-9017 cover
  strict parsing, output preservation, selection, persistence and exact values;
  executable workflows and the codec fuzz boundary also exercise conversion.
  Native Windows/Linux suites, all-target checks and 5000 codec fuzz runs passed;
  an incorrect memory conversion factor fails 8992. Static analysis added no findings.
  See [config-profiles.md](../config-profiles.md#explicit-legacy-transfer-2026-11-13).

## 2026-11-13: Native Linux regression execution

- The sanitizer-enabled complete C++ harness and all three Linux kernel/store
  fixtures passed under WSL, using the pinned Windows cross-compiler and declared
  link units. Native scratch storage and bounded process-group cleanup were
  verified; no GPU was accessed. Windows source/Python gates remain separate.
- These x86-64 results cover native execution rather than link checks; driver ABI,
  workload behavior and native ARM64 remain unverified. See
  [testing.md](../testing.md#windows-hosted-native-linux-execution-2026-11-13).

## 2026-11-13: Named scalar submission protection

- Bound scalar-to-curve requests classify raising submissions before mutation.
  Risky splits require an actually installed guard; unreadable lockless pin or
  composition evidence cannot become a guessed clamp.
- Both guards preserve strict refusal, and submission rechecks the selected
  scalar. A refusal before any write skips scalar/VF recovery; already
  installed ceilings retain recovery ownership. Cases 8948-8985 and production
  guard fixtures count driver calls, including retained-cap refusals. Removing
  the rollback phase filter fails 8979. Replay remains gated; see
  [profile-document.md](../profile-document.md#named-scalar-submission-protection-2026-11-13).

## 2026-11-13: Passive profile control feasibility

- Profile checking now evaluates exact curve constraints and scalar grids/ranges
  against passive capture, with bounded typed issues and explicit uncertainty.
  Whole-operation review remains conditional; the command still writes nothing.
- Bound projected prefixes use offset authority and baseline evidence rather
  than stored MHz previews. Cases 8915-8947 cover the checker, production CLI
  path and the shared planner; removing the prefix rule fails 8919. See
  [profile-document.md](../profile-document.md#passive-profile-control-feasibility-2026-11-13).

## 2026-11-13: Fresh controls and ownership review

- Protocol 36 binds explicit scoped Apply to a fresh passive all-domain capture
  and outgoing owned intent, including zero. Physical observation fingerprints
  remain separate from the service review revision.
- Refusal precedes refresh and automatic-work supersession. Reviewed paths keep
  the existing GPU session; shared binding resolution uses cached adapters.
  Cases 8884-8914 cover tokens, controls, ownership and actual daemon handling;
  replay and client integration remain gated. See
  [profile-document.md](../profile-document.md#fresh-controls-and-ownership-review-2026-11-13).

## 2026-11-13: Bounded authoring VF submission

- An explicit single-batch policy caps unprotected authoring submissions at one
  setter and prevents per-point fallback or later Windows correction writes.
  Exact Linux membership loss refuses before writing; legacy strategies remain.
- Cases 8870-8883 count actual production writer calls, including partial/ignored
  batches, missing points and the unknown-family backend. Removing the policy
  exit fails 8870. Full transition/recovery review still gates replay; see
  [profile-document.md](../profile-document.md#explicit-vf-submission-limits-2026-11-13).

## 2026-11-13: Windows named graphics routing and repair

- Reviewed graphics routes retain physical units, including sub-MHz VF
  components and zero. Named scalar writes retain the selected control surface,
  record uncertainty before mutation, and repair that surface before VF reset.
- Exact bound curve targets are compiled before the first transition setter;
  only an authorized baseline reset may defer a shaped-estimate range failure.
  Cases 8843-8869 cover production setters, rollback, preflight and routing.
  Runtime authoring remains gated pending transition, durable recovery and
  client integration; see
  [profile-document.md](../profile-document.md#windows-graphics-routing-and-scalar-repair-2026-11-13).

## 2026-11-13: Named Linux graphics replay and rollback

- A shared control plan distinguishes named scalars, VF components and unresolved
  routes. Named scalars validate exact physical units and independent current
  and range evidence without family assumptions.
- Linux Apply binds the selected scalar's preimage and keeps its surface through
  baseline, write, verification and rollback. Cases 8828-8842 plus the production
  transition fixture check refusal and recovery contracts. Replay remains gated;
  see [profile-document.md](../profile-document.md#named-linux-graphics-controls-2026-11-13).

## 2026-11-13: Windows exact authoring targets and correction

- The Windows Apply path consumes the shared compiler's physical-Hz targets.
  Corrections preserve captured values and unowned preimages across memory
  changes, recheck the reviewed write set, and avoid the legacy MHz classifier.
- Cases 8810-8827 execute the production builder, writer and repeated correction
  path with fake driver calls, including exact verification boundaries and
  zero-write refusals. Existing runtime gates remain closed pending route,
  transition and client integration. See
  [profile-document.md](../profile-document.md#windows-authoring-targets-and-corrections-2026-11-13).

## 2026-11-13: Shared exact targets and Linux authoring compilation

- A shared compiler keeps physical offsets and absolute frequency targets in
  separate channels, with full voltage binding, writable membership and raw-grid
  checks. Linux consumes its exact metadata through construction, baseline
  rebuild, driver submission and readback verification.
- Authorized baseline preparation can defer a shaped-estimate range failure;
  unresolved placeholders never reach a writer. Rebuilds recheck feasibility
  and publish matching exact metadata. Cases 8783-8809 include a production
  factory/rebuild fixture; removing the metadata assignment fails at 8800.
- Target factories moved into a focused header to keep the Linux mutation shard
  within its size gate. Runtime replay remains gated pending Windows authoring
  and transition integration. See
  [profile-document.md](../profile-document.md#shared-exact-target-compiler-and-linux-adapter-2026-11-13).

## 2026-11-13: Captured precision in Windows curve corrections

- Windows target construction retains captured physical-Hz authority beside
  legacy projections and checks exact range bounds. Exact-mode correction passes
  use the capture-preserving overlay and exact writer, so correcting another
  absolute point cannot round away a captured remainder.
- Fake-driver cases 8780-8782 check signed half-kHz offsets, owned zero, an
  absolute correction, untouched controls and zero-write refusals. The target
  builder regression fails before the correction. Runtime replay remains gated.
  See [profile-document.md](../profile-document.md#captured-remainders-through-windows-corrections-2026-11-13).

## 2026-11-13: Exact-Hz feasibility planning

- The shared planner uses exact physical baselines and components for precise
  points, locks and curve bounds. It distinguishes missing exact samples from
  representable intent, retains first/worst remainders in diagnostics and checks
  actual VF and named hard-pin grids. Legacy verification/bin rules remain.
- Backend prechecks and the Windows original-state backstop provide matching
  exact arrays. Half-kHz controls cannot be classified as stock through a zero
  kHz projection. Cases 8760-8779 include a before/after grid regression.
  Writer and transition review still gate runtime replay. See
  [profile-document.md](../profile-document.md#exact-hz-feasibility-and-baseline-evidence-2026-11-13).

## 2026-11-13: Exact frequency samples through backend snapshots

- Windows and Linux retain physical-Hz VF frequencies before kHz projection.
  Capture shares the checked conversion, and settled Windows samples keep
  matching exact frequency/offset arrays. Final read failure, service display
  projection and selection/freshness reset invalidate precision evidence.
- Focused fixtures cover half-kHz samples, malformed/empty tables, raw bounds,
  foreign-domain isolation and failed reads. Exact authoring remains gated until
  Apply integration is complete. See
  [profile-document.md](../profile-document.md#exact-frequency-snapshots-2026-11-13).

## 2026-11-13: Stale installer names and shared readers

- Stale transaction leaves are discarded through the existing no-follow
  handle. The single recovery attempt uses a fresh exclusive staging name,
  avoiding names kept pending by shared readers. No stale entry is renamed;
  target replacement and backup metadata preservation are unchanged.
- Native cases 8751-8758 cover shared-reader recovery, staging cleanup,
  strict owned names, non-sharing refusal and mapped-image refusal. Folder
  consent and uninstall cleanup recognize only complete payload staging names.
  No image-deletion bypass or delayed retry is introduced. See
  [installer.md](../installer.md#exclusive-temporary-file-creation-verified-2026-11-13).

## 2026-11-13: Passive constraints and partial-profile authority

- Protocol 35 carries capture schema 2 with explicit VF grid, range provenance
  and backend write-support facts in the normalized control fingerprint. Capture
  summaries distinguish reported graphics bounds from application fallback.
- Read-only point observations cannot grant a curve domain. Point replacement,
  semantic equality and mapping requirements respect omitted VF domains, keeping
  scalar-only captures from clearing retained points. Cases 8720-8737 cover
  wire boundaries, fresh fallback provenance, read-only capture and the actual
  scoped-plan handoff. See [profile-document.md](../profile-document.md#passive-constraint-provenance-and-omitted-curve-authority-2026-11-13).

## 2026-11-13: Exact runtime resolution and mapping preview

- Both CLI clients expose passive `--check-profile` mapping review. Parsing and
  bank selection precede Capture; exact runtime resolution retains point kinds,
  scalar precision, exclusions and destination voltage bindings without editing
  source files or publishing partial results. Missing getters do not prove absent
  write capability.
- Cases 8700-8717 exercise the product command and compiler; executable checks
  cover early invalid-input rejection, with structured runtime-resolution checks
  added to the portable-codec fuzz target. Range/grid/transition planning and
  current-ownership release resolution remain pending before replay is enabled.
  See [profile-document.md](../profile-document.md#exact-runtime-resolution-and-cli-mapping-preview-2026-11-13).

## 2026-11-13: Visible fixed floors remain read-only

- The shared target-status rule now distinguishes listed floor entries from
  writable points at every voltage. Both planners refuse explicit floor targets
  and anchors; passive Capture retains their observations without writable
  authority. Existing listing and supported rising points remain available.
- Cases 8691-8697 cover the planner and real getter boundary. The new Capture
  case failed before the correction; the full native suite passes afterward.
  Installer rollback fixture failures also report numeric operation/result
  fields without paths. See [gpu-backend.md](../gpu-backend.md).

## 2026-11-13: Runtime voltage identity binding

- Both scoped Apply planners remap bound incoming and outgoing authority before
  merge/cleanup, retaining exact values and exclusions. Full-table identity is
  required to disambiguate equal voltages; otherwise matching is unique by exact
  voltage. Refusals publish no partial plan, and summaries count remapped entries.
- Native cases 8680-8690 cover shifted tables, overlapping moves, ambiguity,
  missing/non-writable targets, replacement cleanup and fan-only retention.
  Runtime authoring replay still awaits destination review and exact adapters.
  See [profile-document.md](../profile-document.md#runtime-topology-binding-during-scoped-apply-2026-11-13).

## 2026-11-13: Bound authoring runtime migration

- Schema 5 and protocol 34 retain exact graphics/point/lock values, identity
  exclusions and resolved destination voltages across current durable records.
  Real loaders now widen the frozen exact-scalar predecessors after validating
  their original bytes. Explicit refusal prevents premature rounded replay.
- Native regression cases 8650-8676 cover tags, precision, historical/current
  round trips, checksum failures, projection and fan-only ownership retention.
  Destination review and exact adapter activation remain the next work. See
  [persistence-schema.md](../persistence-schema.md#bound-authoring-runtime-capacity-2026-11-13).

## 2026-11-13: Frozen exact-scalar runtime predecessors

- Froze the current desired payload and enclosing active/startup/restart records
  before the next authoring extension. Fieldwise converters preserve exact scalar
  and captured authority, with fixed offsets and original-byte checksum checks.
- Cases 8640-8644 pass alongside existing historical/current record fixtures.
  Live layouts, disk dispatch and current versions are unchanged. See
  [persistence-schema.md](../persistence-schema.md#frozen-precise-scalar-predecessor-2026-11-13).

## 2026-11-13: Exact Linux curve preservation across memory writes

- The Linux memory phase now holds fresh exact VF controls, verifies its binding
  after the memory setter and restores raw values under the declared write budget.
  No VF surface still permits independent memory tuning.
- Transaction preflight rejects unavailable preservation without setters. Memory
  rollback restores the prior curve even when no curve phase started. Cases
  8610-8623 and the actual rollback fixture cover fractional and partial failures.
- No physical GPU mutation or native Linux execution claimed. See
  [profile-document.md](../profile-document.md#linux-vf-preservation-across-memory-writes-2026-11-13).

## 2026-11-13: Exact Windows curve preservation across memory writes

- Memory preservation now recognizes sub-kHz controls and retains exact outgoing
  values through target construction. Fresh evidence and representability checks
  run before mutation; replay verifies raw controls with the original voltages.
- The bounded exact writer preserves unselected entries and uses the existing
  deadline. Cases 8580-8600 execute production precheck/writer helpers, including
  a memory-clobbered 500 Hz control, with no driver loading or physical writes.
- All declared production targets compile. General precise document compilation
  and Linux memory-triggered preservation remain pending. See
  [profile-document.md](../profile-document.md#windows-vf-preservation-across-memory-writes-2026-11-13).

## 2026-11-13: Reviewed CLI capture to portable intent

- Both clients report domain completeness and pin/composition knowledge before
  an exact portable save. Partial results require an explicit choice; unavailable
  sessions, malformed results and failed writes preserve existing output.
- Cases 8540-8551 execute review, decisions, exact zero/fractional/ratio retention
  and offline local restart decoding. Invalid executable commands refuse before
  service access. All declared production targets compile; native Windows CLI
  fixtures pass. GUI/TUI and flatten/pin proposals remain pending.
- See [config-profiles.md](../config-profiles.md#passive-capture-cli-2026-11-13).

## 2026-11-13: Dedicated passive capture IPC

- Protocol 33 carries a separate bounded observation, preserving the desired
  settings and durable record layouts. Capture rejects settings, file paths,
  mutation flags and restore fields.
- Windows uses its resolved driver interface; Linux skips the normal hardware
  snapshot during response stamping. Existing sessions only: no initialization,
  selection, recovery or deferred fan handback. Wire and actual daemon-handler
  fixtures cover rejection without capture calls and unchanged ownership.
- All declared production Windows/Linux targets compile. Client capture review
  remains pending. See [persistence-schema.md](../persistence-schema.md).

## 2026-11-13: Getter-only consistent capture foundation

- Added a bounded passive collector with exact VF/memory controls, independent
  power observations, explicit omissions/composition and unknown pin knowledge.
- Three immediate read pairs exclude moving frequency samples and publish only
  a coherent result; no initialization, recovery, cache adoption or setter path
  is called. Cases 8480-8501 exercise the production helpers with fake getters.
- Portable graphics observations retain unresolved controls without inventing
  replay intent. Service/client capture integration remains pending. See
  [profile-document.md](../profile-document.md#passive-capture-foundation-2026-11-13).

## 2026-11-13: Exact topology mapping and reviewed grid batches

- Added GPU-free exact-voltage mapping, complete-topology index proof, explicit
  historical binding review and distinct missing/ambiguous/read-only outcomes.
- Added checked lower-clock grids and whole-surface batch previews bound to
  semantic source revision, destination generation/revision, API grid and power
  default. A supplied complete planner can refuse the whole proposal; source
  documents and changed observations remain separate from derived intent.
- Cases 8420-8444 and 8460-8474 cover identity, signed-grid arithmetic, ratios,
  complete-plan refusal and stale acceptance. Product destination collection and
  editor bindings remain pending. See
  [profile-document.md](../profile-document.md#destination-mapping-and-conversion-primitives).

## 2026-11-13: Flat local document storage and offline CLI transfer

- Added flat per-slot document serialization with exact numbers and encoded
  UTF-8 text; offline fixtures retain hidden points, infeasible values, metadata
  and observations through full-bank replacement and subsequent export.
- Both clients prepare/confirm atomic profile import and export before driver
  initialization. Assignments are reported and retained, stale bank revisions
  and failed writes leave prior contents intact, and import never applies tuning.
- Windows historical Save/Clear preserves other document sections raw. Linux
  profile/GPU writers share a stable lock across read-modify-write. Historical
  Apply readers require destination review for new records rather than treating
  them as defaults; GUI/TUI mapping and capture remain pending.
- See [config-profiles.md](../config-profiles.md#portable-documents-and-offline-transfer-2026-11-13).

## 2026-11-13: Shared bounded portable-profile codec

- Implemented the published v1 table with atomic parse/encode results, checked
  exact numbers, strict UTF-8 and field/count/reference validation. Canonical
  output preserves observations and dormant fan data without consulting a GPU.
- Native cases 8340-8356 cover one/five-profile round trips, malformed input,
  section/key ordering, size boundaries and unchanged output on failure. A
  shared fuzz target exercises raw parsing and structured round-trip invariants.
- This is the shared serialization layer; product file/storage commands and
  destination resolution remain pending. See
  [profile-document.md](../profile-document.md#portable-codec).

## 2026-11-13: Transfer document identities and structural contract

- Added point-set policy, topology evidence/unresolved legacy markers, exclusion
  identities, memory-surface intent, complete optional fan configuration and
  source/lock observations. Captured tail controls can become labeled
  observations without retaining point authority after a reviewed conversion.
- Structural validation rejects invalid domains, references, enum values,
  projections, exclusions, fan data and bounded UTF-8 text without imposing
  current hardware limits. Exact ratios and exclusion sets compare by meaning.
- Published the exhaustive v1 field table beside the regression fixtures before
  codec implementation. Cases 8280-8321 cover the model; product producers and
  codec/storage integration remain pending. See
  [profile-document.md](../profile-document.md).

## 2026-11-13: Independent clock-control and range observation

- Windows keeps a valid programmed offset when its range is unavailable,
  with separate range confidence and checked physical-kHz cache scaling.
- Shared observation serves both platforms and retains selected API provenance;
  named exact verification still cannot use an alternate getter. Driver status
  and semantic range validity remain separate, including malformed ranges.
- Production reader cases 8265-8271 cover partial and refused observations.
  See [profile-document.md](../profile-document.md). No hardware write performed.

## 2026-11-13: Precise scalar runtime and frozen-record evolution

- Appended exact memory Hz/surface and reduced power-ratio authority, with
  strict previews and protocol 32. Frozen outgoing daemon/restart records
  retain historical bytes and widen without inventing precise intent.
- Scoped Apply resolves scalars exactly, preserves outgoing memory-surface
  cleanup and retires selected ownership. Legacy profile transitions after
  precise ownership use the scoped compiler; matching compares exact intent.
- Windows preflight and the extracted power phase bind a fresh denominator;
  Linux retains it in the transaction snapshot and verifies it after writes.
  Fixtures 8220-8263 cover the new contracts and historical records.
- Local document slots, capture and portable producers remain pending. See
  [persistence-schema.md](../persistence-schema.md) and
  [profile-document.md](../profile-document.md). No physical replay claimed.

## 2026-11-13: Shared exact memory control verification

- Windows strict memory writes now bind the API surface observed by their
  fresh getter. Invalid modern control metadata cannot become a readback,
  and a failed setter cannot fall through to another control surface.
- The same exact helper serves Linux recovery. Legacy whole-MHz behavior,
  conservative memory-range handling and observation fallback remain intact.
- Production fake-driver cases 8200-8205 cover isolation, failed/missing APIs,
  malformed metadata and conservative ranges. See
  [profile-document.md](../profile-document.md). No GPU write performed.

## 2026-11-13: Exact power planning and backend verification

- Added shared rational-power resolution against fresh destination controls,
  with explicit conversion/range refusals and stable-default verification.
  Linux percentage writes use it and preflight bounds before transaction writes;
  Windows precise writes share existing selected-GPU and uncertainty handling.
- Regression fixtures 8170-8199 cover fractional targets, unavailable controls,
  changing defaults/bounds, failed or rounded writes and actual backend helpers.
  Native regressions and all declared Windows/Linux compiler targets pass.
- Ratio IPC/editor producers remain pending. No hardware write performed.
  See [profile-document.md](../profile-document.md).

## 2026-11-13: Exact memory recovery binds its control surface

- Linux snapshots retain the API surface that supplied memory control.
  Exact restoration requires the same getter/setter and an equal control;
  a grid snap, another getter or missing surface cannot prove recovery.
- A failed precise write does not try a second setter. Legacy tuning retains
  its documented snap tolerance and observation fallback. Offset helpers moved
  to a focused, production-tested header; malformed modern metadata never
  becomes a valid P0 observation.
- Fixtures 8150-8163 and the rollback fixture cover exact/fractional values,
  failed setters that mutated, invalid metadata, unavailable getters and
  per-surface isolation. Full native regressions and the Windows/Linux compiler
  matrix pass. No physical replay claimed. See [profile-document.md](../profile-document.md).

## 2026-11-12: Explicit runtime scopes and ownership compilation

- Added the shared scoped transition compiler and Windows/Linux call sites.
  Partial updates preserve omitted domains and locks; replacement/release
  cleanup is separate from durable ownership, including owned zero and a VF
  point-set replacement policy. Final release retires ownership.
- Per-intent graphics routing preserves omitted independent scalars and keeps
  selective-to-uniform cleanup from changing the new scalar's write route.
- Preserved the transition ceiling when cleanup removes an owned flatten
  without a global reset. Scoped values refuse numeric changes that legacy
  IPC normalization would make. Protocol 31 separates the new semantics.
- Extracted Linux read-only preflight and removed a leftover memory-surface
  requirement for curve-only baseline work. Fixtures execute that production
  preflight and the scoped target/compiler/raw-writer path without hardware.
- See [profile-document.md](../profile-document.md). Document/editor/capture
  integration and native Linux hardware execution remain pending.

## 2026-11-12: Exact VF readback, raw replay and recovery

- Retained physical-Hz control values alongside legacy kHz caches. Linux raw
  targets and rollback snapshots preserve fractional controls; reset and cleanup
  compare exact zero. Windows captured verification rejects fractional drift
  hidden by the kHz projection.
- Added exact surface-grid/range planning and bounded per-pass failure summaries.
  Production fake-driver cases cover half steps of either sign, ignored writes,
  untouched raw entries and refusal before mutation. IPC capture replay remains
  disabled pending document/scope integration. No physical GPU replay claimed.
- See [profile-document.md](../profile-document.md) for current boundaries.

## 2026-11-12: Exact memory recovery and checked ratio arithmetic

- Added physical-Hz/effective-MHz conversion helpers and a strict programmed
  memory-control setter. The legacy setter also preserves half-MHz requests;
  unrepresentable requests or an unavailable exact getter issue no write.
- Linux rollback snapshots keep odd effective-MHz controls instead of rebuilding
  them from truncated display MHz. Added production setter/rollback fixtures.
- Signed minimum, checked scaling and ratio arithmetic are bounded without an
  overflowing intermediate product. Units 8070-8086 pass; 11,210 edge/random
  arithmetic cases also matched an independent arbitrary-precision calculation.
- Full native regressions/source gates and the Windows/Linux check matrix pass.
  No physical GPU replay claimed. See [profile-document.md](../profile-document.md).

## 2026-11-12: Shared captured-point runtime interpretation

- Added a shared point adapter used by Windows/Linux planning, target builds,
  verification, ownership and merge paths. Captured zero is owned independently
  of MHz; raw offsets never inherit graphics projection/scalar compensation.
- Captured readback is checked against the exact programmed offset. The
  correction view preserves offset authority; malformed point/lock combinations
  and sub-grid values refuse explicitly. Restore records validate point tags.
- Added 8040-8060 and production Windows target/verify cases; source gates follow
  the central adapter. See [profile-document.md](../profile-document.md).
- IPC replay stays disabled pending scope/editor/document integration. The
  legacy write interfaces still require exact kHz; no hardware replay claimed.

## 2026-11-12: Linux baseline preparation preserves memory tuning

- Removed the transient memory reset and its baseline-only rollback write;
  retained memory ownership during baseline intent merging. Baseline capability
  no longer depends on memory controls. Explicit memory Apply/Reset stays in
  its own phase. See [linux-scaffold.md](../linux-scaffold.md).
- A failed baseline can already have zeroed VF offsets before the curve phase
  begins; rollback now restores that captured curve as well.
- Production-helper fixtures pass with counted driver functions. Restoring each
  old baseline-memory, rollback-memory or skipped-curve-restore behavior makes
  the fixture fail. Full native Windows regressions, source/security gates and
  Linux cross-links pass; physical Linux execution remains unverified.

## 2026-11-12: Captured-offset schema capacity and historical record migration

- Appended independent signed-Hz VF offset presence/payload arrays without
  reinterpreting old absolute/projected settings. Froze outgoing desired,
  restart and UUID-bearing daemon records; widened old bytes with their
  original checksums and identity intact. See
  [persistence-schema.md](../persistence-schema.md).
- Protocol 30 rejects old/new peers and explicitly refuses captured replay
  until its runtime consumers are connected. No capture UI or producer yet.
- Added historical-layout, precision, owned-zero and strict-wire fixtures
  (8010-8030). Full native Windows regression tests and the Windows/Linux check
  matrix pass. Linux loaders are cross-linked; native Linux execution and GPU
  replay remain unverified.

## 2026-11-12: New authoring document (ProfileDocument), point intent and unit types

- Added `source/profile_document.h`, `source/profile_point_intent.h` and
  `source/tuning_units.h`: a from-scratch, platform-neutral, GPU-free
  document type (`ProfileDocument`) with four mutually exclusive per-point
  kinds (absent, absolute frequency, projection, captured offset), explicit
  application scope and domain presence, and an exact reduced power ratio
  of board default instead of raw mW. See
  [profile-document.md](../profile-document.md) for the full summary.
- This is scaffolding only: nothing in the live runtime, IPC or disk layer
  builds, persists or transmits a `ProfileDocument` yet. No user-visible
  behavior changed; no CHANGELOG entry was added for this reason.
- Verified: `python build.py --test` (new 7960-8000 in
  `tests/profile_document_tests.cpp`; mutation check disabling the
  captured-offset comparison fails 7988), `--gates`, `--check`, `--tidy` (no
  new findings).

## 2026-11-12: Linux VF baseline reset and post-write curve/plateau verification parity

- `LINUX_MUTATION_RESET_BASELINE` cleared the NVML graphics/memory scalars on
  every profile switch but never the per-point VF curve offsets, so a point
  the new profile does not re-boost kept the previous profile's raw offset
  (Windows has reset this unconditionally since `reset_oc_before_gui_apply()`
  was written). `linux_apply_reset_baseline_vf_curve()`
  (`linux_backend_apply_context.h`) now zeroes every populated point whenever
  `resetOcBeforeApply` is requested and re-reads the settled curve before the
  next build; `rebuildCurveTargets` is forced regardless of the NVML scalar's
  prior value.
- `apply_curve_offsets_verified()` (`linux_backend_vf_write.h`) silently
  clamped an out-of-range write target into the surface's own range instead
  of refusing; removed. The shared planner already proves representability
  before any setter runs, so a write-time mismatch now surfaces instead of
  landing on a value nothing validated.
- Offset convergence alone never proved a curve landed on its requested
  frequency: the driver can move a point's stock base between the write and
  the check (one VF bin under load on Blackwell). `linux_build_curve_targets()`
  now tags each written point absolute- or offset-intent (hard-lock tails stay
  untagged: the pin is the contract, not a flat raw table), and
  `linux_apply_verify_curve_write()` re-reads the curve and checks every
  absolute-intent point's frequency with the same quantization-aware
  tolerance Windows uses. Extracted the tolerance formula itself to a new
  shared, platform-neutral header (`curve_point_verify_policy.h`) that both
  Windows (`main_runtime_gpu.cpp`, pure refactor, no behavior change) and
  Linux call, so the two platforms cannot drift onto different answers.
  `LINUX_MUTATION_LOCK` (which releases the F-APPLY-CEILING transition
  ceiling) only runs if the curve phase's stronger check passes.
- Verified: `python build.py --test` (new 7940-7948 in
  `tests/linux_vf_write_tests.cpp`), `--gates`, `--check`, `--tidy` (no new
  findings), `--test --asan`, `--fuzz --fuzz-runs 5000`, plain `python
  build.py` (fresh dist, strings for the new log lines confirmed present in
  the Linux binary). Not covered: no fake-driver harness exercises the
  complete `linux_backend_apply()` transaction end to end; no Linux hardware
  run under load.

## 2026-11-12: Prepare compatible curve (operation A) on the GUI Apply path

- A manual Apply whose lock sits below earlier points (the plan proves a
  prefix refusal) now offers to lower those points in the editor draft
  (`ui_curve_prepare.cpp`, `curve_prefix_repair.h`). The repair reuses the
  planner's per-point values and the service's pre-write input builder, so
  it cannot disagree with Apply; accepted values are typed through the
  normal edit path and nothing is written until the next Apply. Projected
  points, shaped baselines, floor and range limits and independent tail
  failures are reported instead of repaired.
- Verified: `python build.py --test` (7900-7939; dropping the floor test from
  the repair fails 7914), `python build.py --check`. Not covered: the dialog
  on a real window; HELP-03..08.

## 2026-11-12: Shared curve planner, listed sub-700 mV points, flatten anchor fix

- Issue 17 (Pascal): an externally flattened 1000 MHz curve, saved and
  reloaded after a reset, was refused at hidden point 22 (662 mV, stock
  1050 MHz). Two causes addressed here: the live detector's exact-first pass
  anchored the flatten at point 67 (1125 mV) because the plateau carried
  sub-MHz bin jitter and only the top run was exact; and the editor could not
  list or save points below 700 mV. The detector now walks ascending
  candidates over listed non-floor points (`vf_flat_tail_recognition.h`), and
  the editor lists every writable graphics point (`vf_writable_point_policy.h`,
  floor frozen per topology binding). The implicit adoption of external
  pre-anchor offsets is unchanged and waits for a reviewed Capture.
- One pure planner (`curve_feasibility_plan.h`) now judges every curve request
  before any write on Windows and Linux, with evidence classes, a one-bin
  quantization gate and bounded structured issues. Behaviour change: unowned
  prefix points over a shaped outgoing curve are conditional instead of
  refused; the post-reset backstop decides.
- Save names an omitted external curve (GUI warning, TUI status line).
- An evidence request for the Pascal reporter (`--json` and `--probe`,
  applied and after Reset) was drafted for the maintainer and not posted.
  Pascal behaviour remains unverified on hardware; fixtures are synthetic.
- Verified: `python build.py --test` (new suite 7800-7899; mutation check
  fails 7821 as expected), `python build.py --check` (Windows MSVC and clang,
  Linux x64/arm64). Not covered: a fake-driver apply harness, a real window
  at 80 listed points, Blackwell writes between the floor and 700 mV.

## 2026-11-05: Themed message box clipboard copy and VF flatten field edit fix

- Themed message boxes (`ui_message_box.cpp`, `message_box_policy.h`) now support
  Ctrl+C, Ctrl+Insert, and `WM_COPY` to copy the complete dialog text to the
  clipboard in standard user32 format (27-hyphen dividers, normalized CRLF endings,
  and 3-space-separated button labels). Cases 1472-1475 verify exact layout and
  sizing across single- and multi-button dialogs.
- Fixed a caret reset regression in the VF curve editor: editing an active flatten
  anchor's MHz field triggered draft re-evaluation and programmatic text updates
  before anchor tracking was decoupled, which reset the caret to index 0 on each
  character. `sync_vf_curve_field_values()` now preserves focused controls,
  `set_edit_value()` elides identical writes, and `WndProc` clears
  `guiLockTracksAnchor` immediately upon user input.

## 2026-10-29: Decode GP102 legacy domain relationships and limits

- The complete format-2 Linux report accepts all four advanced INFO requests.
  Independent decoding agrees on nine domains, legacy clock model 3.0 and
  the GPC master with XBAR/SYS children; both children advertise zero delta
  bounds. Entry 4 is HUB rather than the modern VIDEO mapping; ID 31 reports
  PCIe generation rather than a frequency. Fixed records need separate typing.
- Successful metadata or target readback does not demonstrate independent
  physical adjustment. The existing strict write validation stays unchanged;
  another unchanged passive capture is not needed. Scope is this GP102/driver
  sample, with other Pascal configurations and Windows hardware unverified.
- Cross-version decoding and consistency checks passed, as did source,
  security and public-wiki gates. Documentation only; the application and
  capture protocol are unchanged. [Backend findings](../gpu-backend.md#gp102-capture-findings-2026-10-29)
  record the field geometry, evidence and remaining verification limits.

## 2026-10-29: Separate advanced-domain INFO from client tuning ranges

- Validation: native regressions, source/public-wiki gates and clang-tidy
  (no new findings) passed. Plain build 367 refreshed all 12 packages; hashes,
  sidecars and 20 embedded application/service images were verified. Both
  native Windows x64 variants accepted all four added INFO reads and wrote
  complete 602911-byte reports. Every test process exited. GP102/Linux format 2
  remains hardware-unverified pending the reporter's next capture.
- Parsed the complete stock GP102 capture: the normal CONTROL read succeeds
  with the known version and entry geometry but different wire types; IDs
  15–18 provide measurements while modern IDs 0–2 are refused. Stock zeros do
  not establish writable fields or independent controls.
- Read-only NvAPI implementation inspection identified a separate advanced
  INFO interface. The initial capture's client INFO only describes tuning
  ranges. Format 2 captures both families explicitly, with four pinned inline
  advanced INFO versions and a 1 MiB report cap, retaining every read status.
- Regression fixtures cover the reported wire-type vector, distinct INFO
  routing, zeroed retries, raw tails and untrusted returned version words.
  Tuning validation and write behavior are unchanged. The next hardware request
  is one format-2 report; [backend details](../gpu-backend.md#gp102-capture-findings-2026-10-29).

## 2026-10-29: Preserve unknown clock-domain responses for diagnosis

- Validation: native regressions and source/public-wiki gates passed;
  clang-tidy had no new findings. Plain build 366 produced all 12 packages;
  fresh timestamps, changed hashes, SHA-256 sidecars and 20 packaged
  application/service images matched the build outputs. Both native Windows
  x64 variants produced complete read-only reports; all test processes exited.
- The live Blackwell run accepted the normal mask and refused the broad mask
  with -1; the capture retained both and exited 0. A mixed diagnostic command
  exited 1 without rewriting the report. Pascal/Linux hardware capture is the
  next verification step, using one complete text file from the reporter.
- Added the regular Linux `--clk-domain-dump` command using the shared
  collector, scoped GPU selection and unconditional backend release. A single
  redirected stdout report also carries NVML driver metadata.
- Both parsers reject mixing the capture with another operational command;
  narrow/wide argument fixtures cover the read-only command contract. User
  instructions are in README and the GPU backend topic.
- Captures try normal and all-domain read masks separately, so modern mask
  assumptions cannot hide Pascal domain bits. A refused broad read preserves
  the accepted normal response. Production Linux wrapper fixtures verify
  initialization, unresolved selection, driver metadata and teardown on errors.
- Added the shared bounded raw collector and wired the existing Windows
  `--clk-domain-dump` through it, retaining successful layout mismatches and
  failed reads with their exact statuses. Normal tuning validation is unchanged.
- Fake-driver fixtures cover unknown and known responses, zero/tail retention,
  request isolation, missing interfaces, bounded output and read-only resolution.
- Updated [GPU backend guidance](../gpu-backend.md#raw-clock-domain-capture-2026-10-29):
  Pascal may reuse the modern version word with different entry geometry;
  advanced domain identities and units need raw evidence before any writes.

## 2026-10-29: Route restricted Windows deliverable builds explicitly

- Extended [build guidance](../build.md#windows-agent-build-execution-verified-2026-10-29)
  to reuse the approved native-test execution route for the complete plain
  build and packaging matrix. Both Zig caches were already workspace-local.
- A single-source ARM64 Zig compile failed with `error: Unexpected` under a
  restricted token even with fresh local caches and temporary files, then
  passed unchanged through the approved route. The exact refused OS operation
  is unverified. No compiler flags, cache-repair rules or validation changed.
- Plain build 365 passed through that route and refreshed all 12 packages;
  packaging showed no separate fault. Static analysis passed in the sandbox.
- The full `--gates` run also needs that route: the Bash-backed Linux setup
  escaping fixture's child failed to initialize under the restricted token.
  The approved rerun passed all source/Python gates.

## 2026-10-29: Explain service diagnostic dumps after recovery

- The service captures a driver-fault dump before requesting recovery, so a
  dump can remain after a successful driver restart or installation. The
  notice now explains this before listing every dump kind. Filenames alone
  do not establish recovery outcome and no dumps are filtered out.
- Case 7150 covers the explanation for service-only, WER-only and mixed
  inventories. Existing bounded-formatting, literal-command and native
  scan/write tests remain relevant. Existing count/write/failure diagnostics
  are sufficient because only presentation changed; no runtime logging added.
- README corrects the dump location and recommends keeping the WER service
  available and LocalDumps registration intact, while distinguishing local
  capture from reporting to Microsoft. Disabling the WER service itself is
  untested. Sources: [Windows architecture](../windows-architecture.md),
  [tests](../testing.md).
- Full native regressions, Linux cross-links and source/Python gates pass;
  static analysis reports no new findings. Mutating the recovery explanation
  fails case 7150. Plain build 365 refreshed all 12 current packages; timestamps,
  changed content and SHA-256 sidecars were checked, and the four Windows
  service variants carry the new wording in both archives and installers.

## 2026-10-29: Log a repeated ClkDomains refusal once

- The Pascal hardware report's journal repeated the ClkDomains layout-mismatch
  line on every daemon state read. The shared reader now records the refusal
  without logging; one-shot callers keep logging every refusal, while the Linux
  per-refresh read uses a per-GPU steady-state tracker. The read cadence,
  capability classification and the unknown-version latch are unchanged.
- Cases 7730-7739 drive the production reader and logger with a fake driver
  that answers like the reported Pascal card. Source anchors:
  [debug tools](../debug-tools.md#steady-state-summaries-and-verbose-mode-added-2026-10-17),
  [GPU backend](../gpu-backend.md), [Linux scaffold](../linux-scaffold.md),
  [tests](../testing.md).
- Open question: whether Pascal exposes an XBAR domain under another layout is
  unverified; the domain stays refused there.

## 2026-10-29: Physical VF graphics units on Pascal

- A hardware report confirms successful Pascal VF reads after the point-mask
  correction and shows double-rate graphics values. The shared backend now
  records Pascal's scale 2; readers normalize only the leading graphics domain,
  writers apply the inverse conversion, and partial batches preserve raw
  control blocks. Other families and NVML scalar offsets keep their units.
- Probe, self-test and binding/curve diagnostics identify the scale. Cases
  7717-7728 execute raw reads, signed writes, partial passes, Reset and target
  planning with fake driver dependencies. Corrected values and physical
  per-point writes still require Pascal hardware confirmation. Source anchors:
  [GPU backend](../gpu-backend.md), [tests](../testing.md).
- Full regressions, Linux cross-links, source/Python gates and tidy pass.
  Plain build 363 refreshed all 12 current packages; checksums and all 20
  packaged application/service images match the fresh outputs. The Windows
  read-only self-test on an RTX 5070 reports FULL with 127 graphics points.
  Previous reader/writer fixtures fail at 7682/7718; corrected fixtures pass.

## 2026-10-29: Accept explicit backend-retry state reads

- Snapshot/telemetry reads now admit the interactive retry flag that their
  client and handler already use. Other read verbs remain flag-free; mutation
  fields and shared-slot bits still refuse. Malformed daemon requests report
  the validator's fixed reason in the reply and debug log.
- Cases 7710-7716 execute the flag builder and validator together. The
  standalone fixture fails at 7710 with the previous protocol headers and
  passes after correction. Source anchors: [Linux](../linux-scaffold.md),
  [tests](../testing.md).

## 2026-10-28: VF layout in Linux probe and self-test

- Review of the Pascal VF-info fix: it removes the cause of the reported
  refusal, but status/control on Pascal, the graphics-run split and Pascal
  writes remain unverified on hardware. A refused snapshot published only
  `0 points` and one reason, too little to diagnose a new family's table.
- Each Linux VF read now records a layout summary, kept when validation
  refuses; the probe report, `--self-test` and the health-transition debug log
  print it as one line. The console probe names the graphics-run peak instead
  of the last point in the read window. `linux_vf_validation.h` now includes
  `platform.h` itself instead of relying on include order.
- Cases 7698-7709; mutation checks fail 7708 and 7698. Full regressions pass.
  Plain build 362 refreshed all 12 current packages with matching SHA-256
  sidecars; both Linux binaries contain the new layout output and the x64
  archive binary matches the build output. No GPU was read or written; the
  layout line on real Pascal hardware awaits a user report.

## 2026-10-28: Valid probe telemetry queries

- The probe uses supported `nvidia-smi` display categories for power and
  clocks, and a separate fan-speed property query. The old `FAN` display
  category reproduces exit 2; both corrected commands return exit 0 with the
  installed CLI. The diagnostic captures retain their existing size bounds.
- Full regressions, source gates and static analysis pass. Plain build 361
  refreshed all 12 current packages; checksums and 20 embedded application or
  service images were independently compared with the fresh outputs. The
  Windows x64 read-only self-test on an RTX 5070 reports FULL with 128 VF
  points and a readable control table. Pascal hardware verification remains
  pending; these checks perform no GPU writes.

## 2026-10-28: VF point-mask validation on Pascal

- VF-info `0x14` is part of the point mask, not a clock count. Valid Pascal
  responses can have zero there. Removed the count assumption from shared
  tables, Windows/Linux readers and probe diagnostics; status reserved words
  remain zero. Existing snapshot structure checks still apply.
- The production atomic read helpers now have an executing fake-driver
  fixture, cases 7680-7697. The Pascal case fails with the previous reader and
  passes after correction. Diagnostics distinguish skipped reads from missing
  functions and report mask acceptance on transitions. Hardware confirmation
  on Pascal remains pending.

## 2026-10-28: Isolated two-hop updater release simulation for 0.31.0

- Autonomously executed the prescribed isolated two-hop updater simulation
  (`update-procedure.md` Section 10, `tools/simulate_release.py`) for candidate
  0.31.0 against throwaway test repository `aufkrawall/green-curve-update-test`
  using an offline simulation key.
- Baseline 0.30.0 was built from git tag `0.30.0` repointed to the test repo,
  installed silently, and seeded with the client's active settings.
- Hop 1 published candidate 0.31.0 to the test channel; baseline 0.30.0
  discovered, verified, staged, and installed 0.31.0, preserving all 334
  settings fields through `pending-update-restore.ini` handoff replay.
- Hop 2 published follow-up patch 0.31.1 to the test channel; the newly
  installed 0.31.0 client verified and applied the update cleanly, confirming
  updater non-regression.
- Reinstalled production 0.31.0 client with active profile 1 restored.
  Teardown deleted test releases and tags from the clone repository, reverted
  repo visibility to private, and restored the machine's `highest_seen_version`
  watermark back to 0.30.0. The production repository remains untouched at 0.30.0.
- Machine-readable evidence and report recorded in
  `dist/test-simulation/20261028-b65935e/`.

## 2026-10-28: Review follow-up: memory plan evidence and recipe digest drift

- An external review of `f9c23ba..6f2bd10` found that the selection reset
  left the memory Apply planner comparing against the previous GPU's cached
  offset: with failed memory reads on the new GPU, an equal target skipped the
  setter and reported success. The planner now requires fresh readback
  (`mem_offset_write_required()`), cases 7676-7678; the earlier setter-level
  test could not see the planner.
- The same review noted that both Arch recipes name 0.31.0 with 0.30.0 remote
  digests. That is inherent until publication; recipes now name the release
  their remote digests belong to, and every build prints a NOTICE while it
  differs from `pkgver`.

## 2026-10-28: Prepare the 0.31.0 release

- `VERSION`, README install examples, both Arch recipes and the wiki index
  name 0.31.0. The recipes keep the 0.30.0 archive digests until the release
  publishes its inputs; pin them from the published bytes afterwards, as for
  0.30.0.
- The changelog section became `## 0.31.0` (387 words, related bullets
  merged) and `tools/release_prep.py` accepts it against `VERSION`.
- Cases 5944-5946 cover exact-version restore handoff for 0.31.0; cases
  7670-7675 (`tests/update_release_031_tests.cpp`) cover manifest
  eligibility from every public release, including both 0.30 spellings.
- The maintainer reported normal behaviour in hardware smoke tests on Windows
  and Linux before the bump. The two-hop updater simulation was subsequently
  performed and verified before publication (see entry above).

## 2026-10-28: Review follow-up: per-GPU write evidence and memory gating

- A review of the 2026-10-27 commits found that a GPU selection change cleared
  power write evidence but kept the memory uncertainty flag and the fresh
  scalar readbacks. `reset_selected_gpu_write_evidence()` now clears all of
  them in one place and logs what it discarded.
- An unverified memory write now refuses an Apply that does not set memory,
  like power already did; one precheck names every unverified domain.
- The Linux output-directory error names the requested path again.
- Linux read-time backend discovery logs its duration and warns when it
  exceeds the state refresh budget; the in-request design is recorded as a
  limit (it matches targeted GPU switching).
- Cases 7660-7669. Sources: [clock recovery](../clock-transition-audit.md),
  [Linux](../linux-scaffold.md), [tests](../testing.md).

## 2026-10-27: Power uncertainty follows actual write attempts

- Missing power writers, unresolved fallback targets and failed process
  creation preserve prior readback. An invoked NVML setter or started fallback
  retains uncertainty until its target verifies; failed launch restores the
  prior state without clearing uncertainty from an earlier write.
- Cases 7650-7657 execute those boundaries and the unrelated-Apply precheck.
  Case 7650 fails under the previous assignment; the standalone fixture passes.
  Process creation is fake and no physical GPU writes are performed.
- Full native regressions, Linux cross-links, source gates and static analysis
  pass. Plain build 358 refreshed six archives, four installers and two Linux
  packages; timestamps, changed content, checksum sidecars and all 20 packaged
  application/service binary payloads were independently verified.
- Sources: [clock recovery](../clock-transition-audit.md),
  [tests](../testing.md).

## 2026-10-27: Memory recovery requires memory-domain evidence

- The Windows memory setter accepts the P-state fallback only when that
  response supplies a usable memory clock and the stock maximum is readable.
  Graphics-only responses retain uncertainty; diagnostics show both inputs.
- Cases 7640-7645 execute missing, matching and contradictory evidence,
  repeated stock recovery and a missing denominator. Case 7640 fails with
  the previous predicate. The standalone fixture passes without GPU writes.
- Sources: [clock recovery](../clock-transition-audit.md),
  [tests](../testing.md).

## 2026-10-27: Failed writes and late Linux recovery keep clear ownership

- Windows core recovery now accounts for a first fan-setting attempt even when
  no success counter moved. Power writes stay recoverable until their exact
  target verifies; rollback, Reset and a power-owning Apply can force a repair
  from the last proven surface, while an unrelated sparse Apply refuses.
- Linux state reads may rediscover a backend without performing fan hardware
  or ownership-record work. Deferred handback runs in the worker, and automatic
  restore rechecks its guard, uncertainty, pending ownership and selected fan
  target after backend preparation. Startup no longer adds a second
  uncertainty transition.
- Cases 5446-5448, 7607, 7621-7626 and 7630-7633 cover the new boundaries.
  Full native Windows regressions, Linux cross-links, source gates and tidy
  passed. Build 357 produced six fresh archives, four installers and two Linux
  packages; every packaged application and Windows service payload matched the
  built binary. No physical GPU writes were performed.
- Sources: [clock recovery](../clock-transition-audit.md),
  [fan control](../fan-control.md), [GPU backend](../gpu-backend.md),
  [Linux](../linux-scaffold.md), [tests](../testing.md).

## 2026-10-27: Review follow-up for recovery and portability

- Portable advanced profile fields, deferred Linux backend bring-up, bounded
  trusted output-directory links, fan ownership and durable uncertain intent
  now have focused coverage and diagnostics. Physical GPU replay is unverified.
- The native and Linux cross-link harnesses share their test-source list.
- Sources: [Linux](../linux-scaffold.md), [fan control](../fan-control.md),
  [GPU backend](../gpu-backend.md), [tests](../testing.md).

## 2026-10-27: Windows ClkDomains readers use the response schema

- Windows SYS/VIDEO readback after apply, reset-before-apply, Reset and the
  capability probe now uses `xbar_read_entry_freq()` like Linux and telemetry.
  The clock probe and dump take their geometry from the response schema; the
  probe aborts on a schema change. No behaviour change with today's single
  schema row; a second row would have mis-read and mis-written fields.
- Gated in `tools/xbar_gates.py`; built and tested once with the batch.
- Sources: [GPU backend](../gpu-backend.md).

## 2026-10-27: Windows NVML binding compares device IDs

- Windows matched NVML devices to the selected NvAPI GPU with a clause that
  compared the low words of packed IDs, which is the NVIDIA vendor ID on every
  board; identity then rested on subsystem ID and location alone.
- Both platforms now share one extractor (`gpu_selection_policy.h`); each
  rejected NVML candidate is logged with its device and bus ID.
- Cases 7610-7613. Not run on multi-GPU hardware.
- Sources: [GPU backend](../gpu-backend.md#gpu-identity-and-selection),
  [tests](../testing.md).

## 2026-10-27: Windows power writes target and verify one GPU

- The `nvidia-smi` power fallback passes `-i` with the selected GPU's PCI bus
  ID and refuses without one; without `-i` it changed every GPU, including in
  rollback. The ID is validated before reaching the command line.
- Both write routes now require the reported limit to be within 1 W of the
  target instead of accepting any readback.
- Cases 7600-7606 and readback gates. Not run on multi-GPU hardware.
- Sources: [GPU backend](../gpu-backend.md), [tests](../testing.md).

## 2026-10-27: Deferred Linux fan handback runs when the GPU comes up

- A start that found inherited fan ownership but no usable GPU backend now
  runs the counted handback once a later request or automatic-restore
  re-initialization brings the backend up, before that path selects its GPU.
- Cases 7595-7599; case 7596 fails without the deferral. No GPU writes.
- Sources: [fan control](../fan-control.md), [tests](../testing.md).

## 2026-10-27: Failed Linux operations keep existing uncertainty

- A failed explicit Apply/Reset that started uncertain stays uncertain after
  a clean rollback, and its record restore writes UNCERTAIN instead of the last
  ACTIVE intent, so no later start replays unproven settings.
- The mutation deadline now counts the fan ownership marker writes.
- Cases 7590-7594; case 7592 fails under the previous rule. No GPU writes.
- Sources: [Linux](../linux-scaffold.md#durable-state-is-part-of-automatic-success),
  [tests](../testing.md).

## 2026-10-27: Linux uncertain state returns the owned fan

- Failures that make the daemon state uncertain after a hardware write now
  return an owned manual fan to the driver before the worker idles, with
  emergency duty if the driver refuses. Windows rollback already did this.
- Ownership binding is respected; refusals are logged and change nothing.
- Cases 7580-7589 execute the helper; case 7581 fails without the release.
  Fan gates pin every post-write call site. No physical GPU writes.
- Sources: [fan control](../fan-control.md), [tests](../testing.md).

## 2026-10-27: Linux TUI selection advances across refused adapters

- Explicit selector choices advance before daemon adoption, so forward cycling
  reaches a held GPU even through refused intermediate adapters. Writes still
  require that the chosen GPU is shown.
- Explicit and automatic switches share refusal tracking. A busy response or
  disconnect retains the choice for adoption; answered refusals wait for a
  changed daemon state, another choice or explicit Refresh.
- Cases 7571-7574 execute three-adapter recovery, refusal suppression, busy and
  reconnect paths. The held-state case fails without the selector change.
- Sources: [Linux TUI](../linux-scaffold.md), [tests](../testing.md).

## 2026-10-27: Loaded Linux fan ownership remains target-bound

- Retained startup ownership keeps its full adapter, role and UUID binding in
  memory. Apply and Reset validate it before mutation; only matching verified
  recovery retires it. A matching manual-fan Apply durably assumes ownership.
- Pending inherited recovery survives shutdown and exhausted automatic attempts.
  Sparse writes without fan recovery retain the restore lockout. Legacy explicit
  Reset selection and optional-identity compatibility remain supported.
- Executing cases 7560-7570 cover retained ownership across later operations;
  the first case rejects the prior behavior. Integration gates cover mutation
  ordering, shutdown routing and lockout preservation. Full native Windows
  regressions pass. No physical GPU writes.
- Sources: [fan control](../fan-control.md), [tests](../testing.md).

## 2026-10-27: Fan runtime and recovery evidence

- Linux worker state and wake generations are captured coherently, and a
  completed Apply invalidates an already-due poll's old hysteresis state.
- Fan verification treats a known driver target as authoritative. Windows
  carries target validity independently of zero or stale numeric values.
- Linux fan ownership v2 retains adapter, location role and optional UUID.
  Startup resolves that evidence before handback; ambiguous legacy records
  retain ownership and publish the recovery action without writing.
- Memory setters retain uncertainty until fresh evidence verifies the target.
  Rollback and explicit Reset force writes past cached equality; memory
  recovery is reported separately from graphics-core clamp release.
- Executing fixtures cover these boundaries and fail under negative controls.
  Full native Windows regressions pass, the new fixtures execute under Linux,
  and native Linux marker storage preserves identity and legacy compatibility
  while rejecting invalid permissions and truncation. No real GPU writes.
- Static analysis reports no new findings. The plain build passes; all six
  release archives, four installers and two Linux packages are fresh, with
  payload binaries matched against their build outputs. Staged and committed
  changes pass redacted secret scanning.
- Sources: [fan control](../fan-control.md),
  [clock recovery](../clock-transition-audit.md), [tests](../testing.md).

## 2026-10-27: Agent workflow baseline alignment

- Synchronized `AGENTS.md` with upstream template updates:
  - Added universal harness sandboxing and auto-approval denial guidance: agents
    must adapt execution within sandbox, environment, or auto-approval constraints
    (using project-local paths, workspace temporary directories, or approved
    non-interactive flags) and must never skip or weaken validation checks.
  - Added explicit pre-commit workflow rule requiring task-owned changelog-worthy
    changes to be recorded in the `## Unreleased` section of `CHANGELOG.md`.
- Sources: `AGENTS.md`, `llm-wiki/changelog-style.md`.

## 2026-10-27: Apply recovery and output identity invariants

- Advanced controls share the apply commit boundary. Requested surfaces are
  checked before mutation; failed writes reset requested advanced fields and
  enter core recovery. Cleanup ownership covers partial setter effects and is
  released only after verified zero. SYS editing follows its own probe.
- Pascal FLATTEN plus a nonzero uniform scalar write is refused before reset.
  Existing selective VF and ordinary unsupported-family operations remain
  available. This is a transition restriction, not hardware validation of a
  replacement scalar route.
- Privileged atomic text output walks/creates every directory by descriptor
  without following links; ordinary users retain redirected configuration
  directories. Client-identity restoration has a fatal, non-returning outcome.
- Focused tests execute the advanced boundary and real ClkDomains helper,
  partial setter effects and cleanup, scalar-refusal policy, directory walking
  and the fatal identity scope in a child. Full apply orchestration and live
  Pascal/advanced hardware remain unverified.
- Validation: complete native Windows regressions pass, including filesystem
  security and pipe fixtures; static analysis reports no new findings. The
  plain deliverable build passes for both Windows toolchains and both Windows
  and Linux architectures. All six release archives match fresh built binaries;
  all four installers and both current Linux packages have fresh timestamps.
  Native Linux output tests pass under ordinary and root identities. Negative
  controls reject omitted advanced recovery, scalar refusal, identity termination
  and directory no-follow enforcement. No real GPU writes were performed.
- Sources: [clock transitions](../clock-transition-audit.md),
  [Linux output](../linux-scaffold.md#clitui-atomic-text-writer-verified-2026-10-27),
  [service identity](../windows-architecture.md), [testing](../testing.md).

## 2026-10-24: Optional physical GPU identity for Linux restore

- State v7/startup v6 store an optional physical UUID. Frozen schema-3 loaders
  preserve every preceding role migration, including the first-generation
  compatibility re-read; old records need no manual rebind on upgrade.
- UUID evidence follows the same card across bus moves and distinguishes an
  identical replacement. Missing API support or failed optional reads retain
  the old resolver and do not disable unsupported GPU support. An unavailable
  query preserves the backend fast path and any stored UUID.
- Apply, startup bind, automatic restore, resume and startup content refresh
  carry the binding. A legacy boot profile captures it after success even
  without a bus move. Diagnostics expose verdicts/presence only.
- Fixtures 7460-7481 cover policy, query failures and record binding; 7450-7459
  use the actual frozen predecessor sizes and checksums. First-restore legacy
  ambiguity remains an explicit compatibility limit.

## 2026-10-24: The Linux regression suite runs in an agent sandbox

- Inside the sandbox the suite failed at 6731 (a hard-coded `/tmp` path on a
  read-only `/tmp`), then at the transport fixture (`socket(AF_UNIX)` refused
  by seccomp). Fixture scratch paths now follow `$TMPDIR`
  (`tests/posix_test_environment.h`); the transport fixture's daemon socket
  path moved under it too, so parallel runs no longer share a fixed path.
- The transport fixture reports a refused AF_UNIX socket as blocked (exit
  120) after its socketpair cases; build.py keeps going and finishes with
  `Regression tests INCOMPLETE`, non-zero. The named-socket cases still need
  an unsandboxed run (testing.md, "Linux agent sandbox execution").
- Every Linux test run raised a KDE crash notification: the crash-report
  fixture's deliberate SIGSEGV reached systemd-coredump despite
  `RLIMIT_CORE=0`. The child is now non-dumpable; no coredump entry since.

## 2026-10-24: Legacy Linux restore records widen as `unrecorded`, not `required`

- Reported on Linux: the boot profile stopped applying after updating past
  "Linux automatic restore retains GPU location authority". The daemon
  journal showed the cause: the v3 startup record migrated as
  `role=required` at bus 07, the only GPU now sat at bus 06, and the boot
  apply refused before any write ("the stored GPU is not present"). The
  previous build had applied the same record on the same boot.
- `required` was stricter than any build had read these records; Windows
  reads a role-less `[gpu]` record as `unrecorded`, and so did every earlier
  Linux restore. All five widening paths (schema-1 state v2/v3, schema-1
  state v1, schema-1 startup, schema-2 state and startup) now use
  `LINUX_DAEMON_LEGACY_LOCATION_ROLE` (`unrecorded`). The two schema-1 state
  paths and the schema-1 startup path had reached `required` silently through
  the initializers' default argument.
- Follow-up the same day: records those unreleased builds had already
  rewritten as state v5 / startup v4 `required` kept failing after the
  update (journal: same refusal on the fixed build). State v6 / startup v5
  now re-read that generation's `required` as `unrecorded` on load, so no
  user has to re-bind anything. Fixtures 7450-7459; keeping the stored role
  fails 7451. This supersedes the "Considered and kept" note below.
- Open gap: the TUI showed `PROFILE 1` while the boot apply had been refused.
  A pre-write failure sets no lockout (by design) and reaches no client.
- New diagnostic: an aborted automatic restore logs
  `[stored=<bdf> role=<role> remedy=<...>]`; migration lines log the real
  role. Fixtures 7423/7424/7426 changed, 7440-7447 added; the pre-fix
  widening fails 7423.

## 2026-10-24: Restore-role review follow-ups

- A committed Reset now clears `g_activeTargetRole` together with the active
  target (back to the fail-closed REQUIRED default); every reader already
  checked `g_hasActiveDesired` first, so this is state hygiene, source-gated.
- The restore-role suite's failure now prints the harness's
  `regression assertion failed: code` line like every other suite, and its
  7420-7429 range is listed in `tests/regression_main.cpp`.
- Considered and kept: a migrated record stays REQUIRED across automatic
  restores. Promoting it after an exact-location restore would need a marker
  for "migrated, ambiguity unknown" versus "a twin existed at selection";
  one explicit Apply or startup bind records the real role.

## 2026-10-24: Saving the Linux GPU selection never rewrites an unreadable config.ini

- Review follow-up. `save_linux_gpu_selection()` started from an empty
  document when config.ini could not be read, so the rewrite kept only
  `[gpu]` and replaced every profile. Since the same day an unreadable
  config.ini loads as a MALFORMED selection whose remedy is `--gpu`, i.e.
  exactly that save. It now fails with "it was not overwritten".
- The record I/O moved to `linux_gpu_target_config.cpp` first (separate
  commit), which brought `linux_port_profiles.cpp` under 800 lines.
- New native fixture `linux_gpu_selection_store_regression` (Linux hosts run
  it, others cross-link it); run under WSL here, it passes, and the pre-fix
  save fails its five unreadable-file assertions. Log line: `gpu selection:
  not saved; config.ini cannot be read`.

## 2026-10-24: The Linux TUI hold is recoverable, and refusals are not retried per tick

- Review follow-up to "The Linux TUI writes only to the selected GPU". A hold
  (the daemon keeps GPU A for its active settings while B is selected) was a
  dead end inside the TUI: Reset to A was blocked (A not selected), and the
  selector stepped from the daemon's selection, so it could only offer B,
  which the daemon refuses. The selector now steps from the selection; one
  step selects A, Reset is allowed, the next step selects B.
- A switch the daemon ANSWERED with a refusal for another reason was asked
  again every second and reported as "Daemon is busy". The transport now
  reports `answered`; refusals say so, and a refused switch waits for a
  change in the daemon's instance, generation, topology, adapter count or
  active settings, a new selection, or a user Refresh.
- New adoption steps DEFERRED (a staged draft: the selector's own rule) and
  BLOCKED (unresolved, including malformed: now announced after an offline
  start and after every reconnect, replacing the start-only special case).
- Fixtures 7409, 7430-7436; negative controls fail at 7431 (selector from the
  daemon's selection) and 7432 (refusals not recorded). Log lines: `tui: GPU
  selector step=`, `tui: switch to the selected GPU refused:`.
- Checked and left as is: the review's "edits to sub-500 MHz points are
  silently accepted". The batch writer accepts a pinned-zero readback there,
  but the final apply verification judges an explicit (absolute) point by its
  MHz and fails the apply; only offset-intent points accept a lower offset,
  which is the global-offset contract.

## 2026-10-24: Profile editor projection shares the VF grid visibility rule

- The profile loader filters saved points through the shared population and
  voltage predicate. Zero-frequency live entries are removed even above the
  voltage threshold; visible floor points and ownership-read intent remain.
- Fixtures 7390-7392 cover mask/MHz/provenance clearing and retained points;
  a source guard keeps the loader on that helper behind its editor gate.
  Diagnostics report a bounded dropped-point count. The lock-tail comment
  now describes current visibility instead of the former frequency rule.

## 2026-10-24: Linux automatic restore retains GPU location authority

- State v5 and startup v4 carry the selected location role under their
  checksum. Restore-last, profile boot apply, resume, backend replacement
  and startup content refresh retain it; a required selection stays exact
  when only the other identical card remains.
- Freeze state v4/startup v3 and DesiredSettings schema 2. Older records
  widen as required without changing settings or operation identity. They
  still restore at the exact location; moving needs explicit selection.
- Fixtures 7420-7429 and runtime forwarding guards; dropping the backend
  role is detected by 7421. Migration and restore logs include the role.
  See persistence-schema.md and linux-scaffold.md for upgrade behavior.

## 2026-10-24: A malformed Linux config.ini GPU record stops client writes

- Closes the 2026-10-23 "left as is": an unparsable BDF or role spelling in
  `[gpu]` loaded as no record, so CLI and TUI writes went untargeted and
  reached a lone remaining twin. Now MALFORMED (also a config.ini that exists
  but cannot be read): writes stop, reads go untargeted with a warning,
  `--gpu` replaces it; the TUI says so at start. Same as Windows.
- Checked first: every writer since v0.19 stores a live adapter's non-zero
  BDF, so no legitimate record is location-less.
- Fixtures 7410-7414; `gpu selection: loaded record=` and malformed-record
  log lines (key lengths only).

## 2026-10-24: The Linux TUI writes only to the selected GPU once it is shown

- Review follow-up. `--gpu B --tui` showed and wrote the daemon's current GPU
  A (an EXPLICIT selection was never switched to), and a config.ini record
  marked RESOLVED stayed so when its switch was refused for A's active
  settings or failed as busy, so Apply/Reset/bind reached A.
- The TUI now switches to the selected GPU after every answered untargeted
  refresh until it is shown, and writes need the selection to BE the shown
  GPU (`linux_tui_shown_gpu_write()`). See linux-scaffold.md, "GPU selection
  across PCI bus renumbering".
- Fixtures 7400-7409 (testing.md, "Linux TUI write target"); 7403 fails on
  the previous code. `tui: selected GPU adoption` log line per transition;
  blocked writes log the verdict with both locations.
- Kept: the daemon's exact mutation-identity check. A review suggested
  normalizing a stale request target there, but the daemon checks mutation
  preconditions before selecting the request GPU, and the CLI and TUI attach
  the live identity from their state read, so no client path sends a stale
  target to a mutation.

## 2026-10-24: Native Windows agent tests use approved execution

- Added an always-on agent instruction pointing to testing.md's Windows
  sandbox launch procedure. The full suite starts through the execution
  tool's approval route, with process-local temporary files in the workspace,
  so filesystem-security fixtures can exercise normal Windows permissions.
- Verified the unchanged full suite passes through that route; the restricted
  run failed at protected-directory assertion 6606. Assertions, fixture
  coverage and global sandbox settings are unchanged.

## 2026-10-24: The VF grid no longer shifts between a cold and a warm read

- Report: after opening the window from the tray, the lock checkbox and the
  points around it sat one column too far left until Refresh. The log showed
  76 visible points from the logon reads (GPU at 22 C) and 78 after Refresh
  (30 C); a CLI `--dump` confirmed a flat 180 MHz floor and a steep low ramp
  whose position moves with temperature, so the `>= 500 MHz` visibility term
  cut through the drifting ramp.
- Visibility is now voltage only (`vf_point_visibility_policy.h`), shared by
  the grid map and `is_curve_point_visible_in_gui()`. Visible change: the
  floor points at or above 700 mV (ci 40-48 on an RTX 5070) are in the grid
  and the graph, whose frequency axis may now start at 0. The tray-reopened
  window still shows the snapshot from its last full read until Refresh; only
  the layout no longer depends on that read's temperature.
- Fixtures 7380-7389 (testing.md); `check_vf_point_visibility_is_drift_free()`
  in `tools/ui_gates.py`; `vf visibility:` change log line.

## 2026-10-23: An unresolved Linux config.ini GPU stops client writes

- Review of the post-0.30.0 commits found that a config.ini selection that
  failed to resolve was still sent stale (CLI) or adopted as the TUI target.
  The daemon resolves requests without the role, so a `required` twin record
  whose card was removed could reach the remaining identical card; dropping
  the target instead would hit the untargeted lone-adapter rule.
- Client writes (CLI Apply/Reset/startup bind, TUI Apply/Reset/bind) now stop
  unless the selection resolved or was chosen explicitly; reads go
  untargeted. See linux-scaffold.md, "GPU selection across PCI bus
  renumbering".
- Fixtures 7371-7379 (testing.md); `check_gpu_location()` guards extended.
  Left as is: a malformed `[gpu]` record (bad BDF or role spelling) is still
  ignored, so it writes untargeted like no record; Windows blocks it instead.

## 2026-10-22: Linux follows a renumbered GPU too

- Windows fix verified on the reporting system after updating: the service
  followed the model from bus 07 to 06 and the GUI rewrote `[gpu]` with bus 6
  and `role=advisory`.
- Linux stored targets (config.ini, ACTIVE and startup records, requests) now
  resolve through `linux_resolve_stored_gpu_target()`. The daemon no longer
  refuses a stale request for the active GPU, a one-GPU init no longer
  resolves writes for a different model, the startup record re-binds after
  booting on a moved GPU, and the client resolves and refreshes config.ini
  with its recorded role before naming it. See linux-scaffold.md, "GPU
  selection across PCI bus renumbering".
- Fixtures 7340-7370 (testing.md); `check_gpu_location()` source guards.

## 2026-10-22: A PCI bus renumbering no longer orphans the selected GPU

- Disabling an on-board NIC in the firmware setup moved a single RTX 5070 from
  bus 07 to bus 06. The `[gpu]` record required an exact bus match, so logon
  apply stayed pending ("configured GPU identity is not present") and the GUI
  refused Apply/Save with "missing or ambiguous" on a one-GPU system.
- The location is now a tiebreaker between identical adapters; a new
  `selected_pci_location_role` records whether it was one at selection time.
  Role-less records move only with exactly one adapter present. The GUI
  refreshes a moved or role-less record after the service snapshot. See
  config-profiles.md, "The PCI location is a tiebreaker, not the identity".
- Fixtures 7300-7329 (testing.md); 7300 fails on the previous resolver.
  Resolution diagnostics now name stored and live locations in one line.
- Linux had a related but different limitation (stale BDF target, no heal
  path); fixed in the entry above.

## 2026-10-22: Stable 0.30.0 publication verified

- Published `bba83d97bb4e11da517855f1d9076088cd7a7a35` through CI `39830049166` and release workflow `39832643745`.
  The signed tag, all 21 assets, program/toolchain provenance, package digests
  and release notes were verified; see build.md, "Last Verified".
- Both updater metadata formats verify through anonymous client URLs. The
  floorless manifest passes the oldest public client's policy and the actual
  0.29.0-to-0.30.0 Windows x64 update preserved all 334 captured settings and
  profile-identity fields; see updates.md, "Last verified", for coverage limits
  and signed freshness expiry.
- Repinned both Arch recipes to the delivered release bytes after comparing
  the published source archive against the reviewed Git tree.

## 2026-10-22: Stable 0.30.0 preparation and two-hop update verification

- Versioned notes and installation examples use the exact 0.30.0 asset spelling.
  The release remains floorless and retains existing GPU support and profiles.
- Fixtures 7290-7295 cover all public updater-bearing installed versions, both
  Windows architectures, current/newer version decisions and exact asset names;
  see testing.md, "Stable 0.30.0 update eligibility".
- An isolated stable 0.29.0 baseline completed two signed update hops. CLI and
  service-protocol commands exercised download, verification, installation and
  production settings replay; all 334 captured fields matched after both hops
  and normal-client restoration. Successful teardown restored the seen version
  and applied settings, and removed the test publications. Update-dialog button
  capture was not automated; see updates.md, "Testing a release without publishing one".

## 2026-10-22: GPU-family wire validation is defined for every input

- Linux CI's response fuzzer stopped in the envelope validator while reading an
  out-of-range `GpuFamily`. The range check could not safely reject it because
  the enum lacked a fixed underlying type.
- `GpuFamily : int` follows the existing `LockMode` rule, preserving its
  four-byte wire layout and the validators' semantic rejection rules.
- New raw-byte fixtures 7280-7284 cover snapshot and adapter fields, refusal
  payload checks, invalid integer extremes and all accepted families. They run
  in both native and Linux cross-linked regression harnesses. The standalone
  Linux sanitizer fixture failed before the fix and passed afterward; see
  testing.md, "GPU-family wire representation".

## 2026-10-22: The MinGW CFG shim and its linker warning are gone

- Every llvm-mingw x64 link (GUI, service, setup, uninstaller) warned
  `duplicate symbol: __guard_check_icall_fptr`, documented as cosmetic. It was
  not: x64 clang uses CFG *dispatch* (374 call sites, 0 references to the
  check pointer), so the `cfg_glue.cpp` override was never called, and the
  load config's check slot pointed at it in `.text`; a running GUI showed the
  loader's validator address written over the function's first 8 bytes.
- Removed the shim, `--allow-multiple-definition` and the audit exemption;
  any duplicate symbol now fails the link. New `pe_verify.verify_cfg_pointer_slots()`
  refuses a CFG slot in code (failed on the pre-fix binaries, passes on the
  MSVC-ABI ones); self-tests in `pe_verify_tests.py`.
- Corrected build.md ("CFG on llvm-mingw x64"), windows-architecture.md and
  testing.md, which described the shim as the CFG mechanism.

## 2026-10-22: Applied-profile tick flickered at every client start

- Symptom: the tray read "Manual settings" for about a second after the GUI
  started, and the log showed `applied_slot 3 -> 0 reason=service published
  no active intent` then `0 -> 3` at nearly every GUI/CLI start that day.
  Reproduced on demand with `--export-active-settings`.
- Cause: `apply_service_snapshot_to_app()` syncs the indicator as its last
  step, but three callers stored the envelope's active intent only after it
  returned, so the new identity was judged against the previous intent.
- Fix (config-profiles.md, "Identity and intent come from one envelope"):
  the projection takes the intent and stores it with the identity before the
  sync. Source gate `check_applied_profile_projection_order`, verified failing
  with one post-hoc assignment restored. `main_state_sync.cpp` ratchet 915 ->
  919.

## 2026-10-22: Simulation teardown restores the seen version for real

- Symptom: after the 2-hop release simulation, the real build warned on every
  check that the update channel offers an older release. The machine config
  still held the hop-2 version (`0.29.1`) while the public channel advertised
  `0.29.0`; the pre-simulation record from the simulation was never consumed.
- Causes: an unelevated teardown only printed an elevated command (exit 2,
  easy to miss, and the runbook's teardown step did not mention it), and an
  elevated one edited the file under a running service, which writes its
  in-memory value back on every settings save.
- Fix (updates.md, "Testing a release without publishing one"): teardown
  stops `GreenCurveService`, writes and reads back, and starts it again; from
  a normal prompt it asks for elevation once and runs that as a child. New
  `tools/windows_service_control.py` ports the product's SCM wait protocol.
  Runbook step 5 rewritten (gitignored local file).
- Live check: one `teardown --restore-seen-only` from a normal prompt took
  one UAC prompt, stopped and restarted the running service, restored the
  recorded value and removed the record (exit 0). A full teardown including
  the GitHub steps has not run since the change.
- Follow-up the same day: that restart returned the GPU to stock (a clean
  service stop resets the intent it owns) and the new instance applied
  nothing, so the next install found no active settings to carry over and
  restored none. Teardown now carries the applied settings across its own
  restart exactly as setup does (`tools/windows_settings_transfer.py`:
  export before the stop, re-apply after the start; an export that fails
  leaves the service running). Fakes only; the carry-over has not run live.

## 2026-10-22: Stall rationing counts successful exchanges and both phases

- Review follow-up to F-LNX-STALL (linux-scaffold.md). The hold was decided
  only on a failed phase, from that phase's time: a request that completed
  just inside its read deadline earned one token and no hold (the loop was
  busy 100% of the time), and a write timeout after a slow read was held for
  the write alone (~49%).
- Fix: `gc_daemon_exchange_account()` (`linux_daemon_stall_policy.h`) settles
  every admitted exchange once; the outcome prices the tokens, read + write
  transport time decides the hold. Handler time is still excluded.
- Tests 7258-7270 (`tests/peer_stall_tests.cpp`), with the simulated peers now
  settled through the daemon's own function. Mutation check: with the old rule
  restored the suite fails at 7259 and the simulated shares are 1000 and
  494 per mille; with the fix all three shapes are 333.
- Not verified against a live daemon.

## 2026-10-22: `llm-wiki/private/` retired

- Reviewed in full before removal. The uncurated log copy is superseded by
  the public log: every dated entry is there, and only masked detail differs.
  The older write-ups of already fixed issues and the dated antivirus work
  log are superseded by the current topic pages. Machine and key-custody notes stay out of the repository, and
  operator steps moved into the gitignored runbook. Nothing that the tracked
  tree needs was lost.
- Fixed rather than recorded: Linux serve-loop stall rationing (F-LNX-STALL,
  linux-scaffold.md, 7240-7257), and a daily freshness-expiry reminder
  workflow (`tools/freshness_watch.py`, updates.md / build.md).
- Recorded as design limits on the topic pages: another account's redirected
  known folder (installer.md, service-install.md), per-account pipe leases
  (windows-architecture.md), unrationed Linux handler time
  (linux-scaffold.md), and no high-water mark of the envelope's issue time
  (updates.md). The elevated CLI log location was reviewed: logs go to the
  running account's own LocalAppData (debug-tools.md).
- Policy: there is no private wiki any more. Unfixed security findings go to
  a draft GitHub security advisory until fixed (`secret-leak-prevention.md`,
  `AGENTS.md`). The path stays gitignored, and `wiki_public_gates.py`
  unchanged, as a guard.
- Not verified: the reminder workflow has not run on GitHub (nothing pushed;
  the same check was run locally against the published release), and stall
  rationing was not exercised against a live daemon (simulated peer and
  mutation checks only).

## 2026-10-22: Driver-recovery flow under test

- Follow-up to the coverage review below. The fresh process's arming,
  queueing and single restore write moved from three shards into
  `driver_recovery_flow.h` (an `Ops` object per side effect), bound by
  `main_service_driver_recovery.cpp`. Behaviour is unchanged except the
  outcome log now says `proof=commit-failed-lockout` when the proof commit
  fails after a successful write (it latched before too, but the outcome line
  still claimed `preserved-mature`/`restarted`).
- `tests/driver_recovery_sequence_tests.cpp` (7210-7229) scripts the whole
  recovery against a simulated service with the real reducer and policies.
  A failed-write expectation first assumed result FAILED; the latch reduces
  LOCKOUT before the finish, so the service records LOCKED_OUT (unchanged).
  Seven deliberate flow breaks each fail a named code.
- `_check_driver_recovery_wiring()` pins the shard side file by file; ten
  deliberate breaks each fail a gate. Two existing gates moved with the code
  (`log_gates.py`). The unused reducer event `DRIVER_PROOF_SIGNAL` is gone;
  tests 429/594 now assert what the worker's re-attempt does.
- Not covered: the runtime bindings are text-pinned, not executed.

## 2026-10-22: Live driver-update restore; driver and build versions in the log

- Live test on x64 with a 0.30 dev build: the standard NVIDIA installer run
  twice (older over newer, then back), each about 16 minutes after the last
  Apply or restore. Both times a service thread faulted in `nvml.dll`, the VEH
  ended it, the controlled restart replayed the full intent after a real DXGI
  readiness signal (`proof=preserved-mature`), and the device restarted once
  per install, never again after the restore. That answers the OPEN item
  below for this installer: the replay's stamp was not challenged by a second
  restart, so no waiver change is made. The immature-proof waiver path stays
  unobserved live.
- The log could not say which driver a recovery crossed: versions were only
  printed by the immature-proof branch. The NvAPI loader now prints the mapped
  image's version and release (7189), the controlled-restart authorization the
  outgoing process's driver, and the recovery outcome the driver it restored
  under. Source gates in `tools/crash_artifacts.py`.
- Setup logs nothing on success, so an install was visible only as a changed
  session header. The service's first start of a new build now logs
  `version change: ... changed from <old> build <n> to <new> build <m>`
  against a one-line record in its admin-only data folder (7200-7206, after
  RUNNING; gate fails if the call is dropped, checked by removing it).
- Coverage review of the restore chain (see "Open questions" in
  [auto-restore-policy](../auto-restore-policy.md)): per-step policy tests
  exist, but the service wiring is held by source-text gates only, some of
  which cannot see a dropped call, and there is no sequence test. Follow-up.

## 2026-10-22: Prepare version 0.30

- VERSION is exactly `0.30`, without a trailing newline. Installation examples,
  Arch recipe versions, release notes and exact-version updater-restore fixtures
  agree. Compatibility and downloads sections follow the release-note format.
- Remote Arch recipe verification is pending published 0.30 inputs; locally
  generated Arch packages do not consume those remote inputs.
- Final normal and ASan/UBSan regressions, source gates, static-analysis ratchet
  (no new findings), release-note validation and 5000 runs per fuzz target pass.
  Plain `python build.py` produces the full matrix. Independent checks establish
  12 fresh installers/archives/packages, matching checksum sidecars, installer
  footer/entry CRCs and runtime bytes, archive content/modes and Arch metadata.
  Live driver-update, SCM and native ARM64 acceptance remain unverified.

## 2026-10-22: Path redaction retains command context explicitly

- Unix root entries, including first components containing spaces and names
  resembling switches, are redacted. Recognized unquoted command fragments
  preserve their switches and diagnostic fields; prose, arguments, quotes and
  separators end that context. Tests 7040/7049/7050 cover both contracts.
- Diagnostics are assessed at the formatter boundary: preserve existing exit
  and error fields, and avoid recursive logging from the redactor itself.
- Full UBSan regression and source gates pass. The focused production-header
  fixture fails against the previous header and passes with the current rules.

## 2026-10-22: Snapshot retirement binds to the authorized file object

- Recovery cleanup proves the snapshot's volume/file identity, content, length
  and timestamp independently of its nonce-bound authorization. Verification and
  deletion share one handle; delete sharing permits replacement by a newer
  service generation. Transient authorization format v4 carries file identity;
  saved profile and snapshot payload formats are unchanged.
- Native production-helper fixtures 7190-7195 cover replacement before and after
  snapshot open, including identical bytes and timestamps, input bounds and
  observable deletion failure. Helper diagnostics report snapshot retirement
  separately from authorization retirement. The full UBSan regression run passes;
  omitting file identity fails fixture 7191. Live SCM orchestration is unverified.

## 2026-10-22 (later): CI 7087 fix and review follow-ups for 0ac74a7..31b78d4

- CI run 39685286761 (Windows, UBSan step) stopped at 7087: the shell-link
  fixture compared the link target with an 8.3-spelled `%TEMP%` path by text
  (runners use `RUNNER~1`; the shell returns the long form). Now compared by
  file identity. Reproduced locally by pointing `TEMP`/`TMP` at an 8.3
  spelling; every later CI step had never run on Windows for these commits,
  so `--test`, `--test --asan`, `--tidy`, `--check --target all` and `--fuzz`
  were all rerun that way.
- Crash-dump notice: the elevated copy command now takes every path as a
  PowerShell single-quoted literal and is all or nothing (7148-7149; verified
  end to end in pwsh with `$()`, backtick, quote and bracket folder names).
  The same class existed in setup's icacls remedy (double-quoted install
  folder, `D:\Apps$Old` -> `D:\Apps`); both use `powershell_literal.h` now
  (5688-5689, AST-checked in pwsh).
- Driver-update waiver: the disk side compared the native ARM64 image's
  recorded version with `System32\nvapi64.dll` (x64 emulation copy). Loader
  and proof now share `nvapi_module_first()` (2189). The "in-process" version
  was a path read, so after an in-place replace both sides read the new file;
  it is read from the mapped image's resource directory now (7180-7188, hand
  walk, no new resource-API imports in the service). Helpers moved to the
  new shard `main_service_driver_version.cpp` (identity shard was at 800).
- From a second review pass: a fault/wedge inside a FIRST apply restarted
  plainly (no intent, no snapshot yet) and re-applied every logon; the plan
  now weighs the ownership marker (7163). The recovery helper's failure
  cleanup could delete a newer generation's snapshot; it is nonce-bound now
  (source gate only). Log redaction: `/delete`-style switches no longer
  swallow the rest of the line (7049); wide and narrow tokens agree (7048).
- OPEN (maintainer decision): an exempted driver-update replay records a
  fresh stamp with the NEW driver version, so a second device restart from
  the same install within 10 minutes latches UNSTABLE_APPLY. Whether driver
  installs restart the device twice is unconfirmed; a time-bounded waiver
  would need a stamp format change.
- None of the runtime paths is live-verified (no ARM64 hardware, no real
  driver update, no SCM race reproduced).

## 2026-10-22: The engineering log became public; private/ frozen

Policy decided by the maintainer: `llm-wiki/log/` (this file and its archives) is
tracked and published; `llm-wiki/private/` stays gitignored as a frozen
historic archive that nothing reads, writes or depends on.

- The whole log (four files, about 16.8k lines) was curated against the
  public-wiki rules: third-party tool names and analysis of other products,
  personal paths and the account name, key-custody and release-operator
  detail, incident narration, open security items, and pointers to untracked
  files were removed or replaced with "(details omitted)". All dated entry
  headings were kept. The uncurated original is not part of the repository.
- Residual product fingerprints were generalized too: a distinctive tail
  offset value (also in `gpu-backend.md`), a quoted button label and a
  daemon description.
- `tools/wiki_public_gates.py`: `private/` must stay ignored and untracked;
  `llm-wiki/log/recent.md` must be tracked and the log must never be
  ignored; log pages get the public-text checks (email, host, IPv4, tokens,
  account name) and every tracked file keeps the third-party denylist.
  Self-tests updated. `AGENTS.md`, `secret-leak-prevention.md`, `index.md`
  and six topic pages that pointed to "the local-only log" updated.
- Open: the release-operator runbook is still a gitignored file that
  releases depend on.

## 2026-10-21 (late): Remaining persistence items implemented; main at b6f1b1b

- 15c4919: UNSTABLE_APPLY / TDR_SPAM lockouts announced (GUI, TUI, Linux CLI); refused validated recovery drops its
  provisional intent (no stuck "GPU reconnecting"). Tests 7160-7162 (old 6752 TDR_SPAM-silent leg removed).
- ca21dc2: exact-device STARTED without REMOVED + applied intent -> driver recovery, except while a validated recovery
  write is pending. Tests 7135-7137.
- e89204f: proof stamp v4 records the NvAPI (System32) image version at apply; immature proof accepted when the on-disk
  version differs. v3 stamps fail closed until the next apply. Tests 7138-7139. README/policy table updated.
- b6f1b1b: SCM failure-action start (RESTART_ON_FAILURE) yields to a live, validated helper (STOPPED + ERROR_RETRY, no
  hardware, authorization kept); helper waits through an intermediate generation with a real PID. Tests 7170-7171;
  654/763 updated, 766 kept (pid 0 running state rejected).
- Item 6 (10-17 point-45 cold-logon failure): already fixed 10-17 (correction loop offset intent, tests 6532-6542); no
  recurrence in the log through 10-21. Left alone per maintainer caution about cold-boot behaviour.
- None of the new paths is live-verified (needs a real driver update / controlled restart). main fast-forwarded; 44 dist
  files copied to the main checkout (cmp + 12 sha256 OK).

## 2026-10-21 (later): Audit of the persistence promise, two follow-up fixes, dump notice; merged to main

- Field dump pid164: faulting thread = fan runtime (`service_fan_runtime_thread_proc` -> `apply_fan_curve_tick` ->
  `nvmlDeviceGetTemperature`); 10 VEH dumps since 09-11 at the same nvml.dll offset (driver installs 09-11/09-23/10-06/10-21).
  WER LocalDumps wrote `WerDumps\greencurve-service.exe.164.dmp` even with WER Disabled=1 (user re-enabled WER).
- 9fdb69c: VEH never ends ServiceMain/dispatcher threads (else START/STOP_PENDING hang); poisoned runtime with no snapshot and
  no live intent restarts plainly instead of latching AUTOMATIC_APPLY_FAILED. Tests 7107/7108, 7130-7134.
- de2af9a: `greencurve_service_crash_dumps.txt` notice in the user's folder (scan as SYSTEM, write under user token). Tests 7140-7147.
- main fast-forwarded to de2af9a; 44 fresh dist files copied to the main checkout's dist (cmp + sha256 verified).
- OPEN (need maintainer decision, verified in code):
  3. UNSTABLE_APPLY latched by ONE driver event within 10 min of any successful apply (incl. fan-only/app-profile applies);
     GUI announces only HANDBACK_INCOMPLETE/AUTOMATIC_APPLY_FAILED, so UNSTABLE_APPLY/TDR_SPAM are silent. Proposal: exempt a
     verified driver-version change, announce both reasons.
  5. Driver restart without REMOVED (driver update = STARTED only) is "diagnostic/readiness only"
     (main_service_logon_coordinator.cpp ~221); recovery depends on an NVML AV. No fan curve + GUI closed -> OC stays wiped until
     next logon. Proposal: STARTED + changed driver identity with intent -> request_service_restart.
  6. 10-17 10:48 cold logon: VF point 45 (excluded low region, requested 0) read +22 MHz -> verification failure -> rollback +
     AUTOMATIC_APPLY_FAILED; GPU at stock 41 min. Needs a tolerance rule for non-owned points.
  b. Controlled exit leaves STOP_PENDING; SCM failure action (2 s) races the helper's StartServiceW; helper normally wins (timing).
  4. Arm failure branch leaves REAPPLYING only if the reducer declines without a lockout (narrow).

## 2026-10-21: Driver update left profile 3 at stock -- VEH fast-fail under CET

- User report: NVIDIA driver update at 21:59:17, profile 3 applied 21:47:39 (proof mature, 11.6 min), not re-applied.
- Evidence: Application log 1000 at 21:59:19, greencurve-service.exe 0.29.0.329, 0xC0000409 in ntdll+0x124446; SCM 7031 restart;
  next instance `ownership handback: previous instance left GPU state it owned; verdict=run scope=full` -> reset to stock, no replay.
  Another process's monitoring code AV'd in nvmlDeviceGetPowerUsage in the same second. No service log line between 21:59:18.4 and the restart.
- Root cause (verified by disassembly of ntdll 10.0.26100.9711 via cdb -z on the image): +0x124446 is `int 29h` with ecx=0x30
  (FAST_FAIL_SET_CONTEXT_DENIED) in RtlRestoreContext right after NtContinue returned 0xC000060A; KiUserExceptionDispatcher continues a
  handled exception through RtlGuardRestoreContext. Our VEH rewrote Rip to kernel32!ExitThread -> refused under the /cetcompat strict
  shadow stacks (in place since 0.25.0, 34bd64b). Explains the open 10-06 0.28 fast-fail during a driver reinstall too.
- Fix: direct ExitThread from inside the handler (RtlpCallVectoredHandlers releases its SRW lock before the call; verified by disassembly).
  veh_driver_fault_win32.h + tests 7100-7129 incl. CET-forced child and legacy negative control; mutation (old rewrite) fails 7120.
- Not verified: live driver update with the fix; which thread faulted (WER dump in the admin-only WerDumps folder not read).

## 2026-10-21: Compatible diagnostics, loader and desktop hardening

- Five implementation commits through 7bebd89 plus a documentation-only clarification at bede194; no push. Preserve chosen installation locations, GPU support, service protocol and update settings.
- Identity-bound service log routes retain shared user logs; native mutation, link, route-reuse and rotation tests pass. Static import restrictions validated by a harmless sibling-DLL baseline and applied/gated on all Windows images. Persisted path redaction retains console/export contracts. Desktop writes bind to pinned directories; Linux deletion uses account privileges.
- Final plain build, regression/ASan/gates/tidy passed. Independent artifact verification confirms 12 fresh outputs, 16 Windows images, installer CRC/runtime bytes, archive/package bytes and Linux modes. Both x64 GUI variants pass startup/help. Native ARM and real endpoint upgrades were not run.
- Full-range secret scan passed; tracked tree clean; no fixture processes remain.

## 2026-10-19: Official 0.29.0 release published and verified

- CI run `39247438156` passed on commit `0ac74a70293d36f44bf46dc154bf2fb4c3167437` across all matrix jobs (`secrets`, `release-packaging`, `linux`, `windows`), validating the elevated directory claim test owner fix, the 16 MB ASan stack reserve, and shallow clone handling in release simulation tests.
- Release workflow `release.yml` dispatched on `main` (run ID `39249109401`); built all Windows + Linux (x64 and arm64) targets, verified clean tree, attested artifacts to exact commit `0ac74a70293d36f44bf46dc154bf2fb4c3167437`, created signed tag and release `0.29.0` with 17 initial assets, and posted `success` under commit status `Provenance & Attestation`.
- Updater assets published (floorless v1 + v2 freshness manifests, 4 assets, 21 release assets total) and verified anonymously via `releases/latest/download` (operator steps omitted).
- Anonymous verification confirmed valid P-256 signatures over network bytes against `GC_UPDATE_PUBLIC_KEY_ACTIVE`, matching installer payload sizes and hashes, allowlisted redirect hosts, and release notes matching `CHANGELOG.md`.

## 2026-10-19: Bump version to 0.29.0 for QA and 2-hop release simulation

- Bumped `VERSION` to `0.29.0` (maintaining no-trailing-newline invariant).
- Synchronized `README.md` Windows and Arch package installation examples to `0.29.0`.
- Updated `packaging/arch/PKGBUILD` and `packaging/arch/PKGBUILD.bin` `pkgver` to `0.29.0`.
- Converted `CHANGELOG.md` `## Unreleased` section into `## 0.29.0` with full `Compatibility notes`, `Downloads and verification`, and compare link `[0.28...0.29.0]`.
- Added update restore decision regression coverage for `0.29.0` (assertions 5941-5943).
- Updated `llm-wiki/index.md` version mapping table.

## 2026-10-19: Fix CI test failures (elevated claim owner, ASan stack size, shallow clone tag handling)

- Elevated directory claim owner test: in an elevated process (e.g. CI Windows runner), creating an object with `requireAdminOwner=false` assigns `BUILTIN\Administrators` by default. When the second pass checked `requireAdminOwner=true`, the directory was already owned by `Administrators`, causing adoption instead of replacement (assertion 6617). Added `claim_test_set_user_owner()` to explicitly assign `TokenUser` before the required-admin claim so replacement semantics are tested regardless of harness elevation.
- Windows AddressSanitizer stack size: ASan instrumentation and stack redzones across the pure regression suite exceeded the default 1 MB PE stack size, causing an ASan stack overflow (`STATUS_STACK_OVERFLOW`). Linked the Windows test binary with `-Wl,--stack,16777216` (16 MB reserve).
- Release simulation tag discovery: `simulate_release_tests.py` now uses an isolated temporary git repository fixture to test tag filtering and numerical sorting, eliminating dependency on clone depth, and handles shallow repository checkouts gracefully.
- CI configuration: added `fetch-depth: 0` to Windows and Linux checkout steps in `.github/workflows/ci.yml`.

## 2026-10-17: Implemented both commit-review fixes

- 540e2d4: Linux curve rebuilds retain the exact write mask (including cleanup) and populated voltage topology. Equal-count replacement regression failed at 6892 before the fix; frequency-only drift remains allowed.
- 9a0662b: retain per-point NVML-shift evidence for the current GPU session, exact scalar and voltage topology. Fresh scalar/VF preflight refuses unproven no-reset composition before writes; post-write evidence failure recovers. GPU selection/teardown/enumeration and real scalar writes invalidate the cache. Production-header tests 6900-6923; disabling retained shift reuse fails at 6903.
- 40865bf: clear the two unbaselined clang-tidy warnings from the earlier changes (pointer-sized launch-name indexing and explicit bank in/out-handle validation); native null-argument tests 6925-6926.
- Final python build.py --test and --tidy passed; plain python build.py produced all six targets. Independently verified fresh timestamps, all four installer payload CRCs and runtime bytes, archive contents/modes, and both Arch packages.
- Gitleaks 8.30.1 staged and exact-created-commit checks passed for all three commits. No push. No GPU writes or live installation; Pascal..Ada hardware replay remains outstanding.

## 2026-10-17: Review of the day's commits; profile-switch pre-tail regression fixed

- User report: on the RTX 5070, switching from profile 1 (typed points 74/75,
  flatten lock 2962) to profiles 3/4 (+475 exclude 70, lock 2957) was always
  refused: `apply lock precheck: REFUSED ... preTailCi=73 target=2987
  stockBase=2512000 ... requested=1 fromOffset=1`. Profile 3 saved point 73
  over a 2397 MHz base; the reset at 16:09:53 read stock point 75 at 2460 MHz.
  Introduced by 1f60e00 (provenance pre-tail points judged over the live base),
  kept for Blackwell by 0dd7787. Fixed: AGREEMENT mode for pre-reset bases.
  Mechanism of the inflated live readback is inferred, not verified. Needs a
  hardware re-run of the 1 -> 3 switch.
- Same session: failure-record clear order, Linux rebuild shape check, shared
  lockout observer (TUI reconnect), fan-log race, verbose config cache,
  required batch-offset parameter, lossless seen-version decode, `--dump`
  (always failed with error 5: target was the open CLI log), NVML/VF
  composition evidence log.
- Pre-Blackwell provenance points: Option 1 (VF carries the whole offset) was
  rejected after reading the detection/display/persistence paths (new carrier
  state, sparse/CLI no-reset stacking risk). Implemented 1b instead: component
  minus the per-point shift measured across the apply's own NVML write, bounded
  to [0, written]; full component when not measurable. Needs a Pascal..Ada log
  (`nvml shift:` line) to confirm on hardware.

## 2026-10-17: Pre-Blackwell selective offset state retention, NVML readback preservation, and uniform/selective routing

- Gated selective GPU offset detection/retention (`main_gpu_state.cpp`) on VF read/write capability (`vf_curve_selective_gpu_offset_supported()` / `vf_backend_supports_selective_gpu_offset()`) instead of `vf_curve_global_gpu_offset_supported()`, preventing Pascal..Ada GPUs from wiping `appliedGpuOffsetMHz` and `appliedGpuOffsetExcludeLowCount` on refresh after applying an exclude-low offset.
- Updated `detect_clock_offsets()` (`gpu_backend.cpp`) via `resolve_detected_scalar_gpu_offset_khz()` and `gpu_offset_readback_after_detection(..., nvmlRead)` (`control_readback_policy.h`) so a fresh non-Blackwell NVML graphics-offset reading is preserved when `nvapi_read_pstates()` reports `0` or is unavailable.
- Added `curve_point_request_uses_vf_table_offset()` and `curve_point_plan_gpu_offset_routing()` (`curve_point_offset_policy.h`) and wired them into `gpu_backend_apply.cpp`, `gpu_backend_apply_lock_pretail.h`, and `gpu_backend_apply_targets.h`:
  - Pre-Blackwell selective (`excludeLowCount > 0`) and zero-offset requests use VF-table live-base projection in pre-tail, flat-tail, and stored-lock anchor checks; only the non-Blackwell uniform NVML route retains stored-MHz checks.
  - Pre-Blackwell uniform->selective transitions without `resetOcBeforeApply` clear the prior scalar NVML offset (`nvapi_set_gpu_offset(0)`) before the VF curve batch; selective->uniform transitions write the NVML scalar offset and strip the prior selective VF curve offsets (`curveBatchGpuOffsetMHz = 0`).
  - `lastApplyUsedGpuOffset` remains `true` whenever a request owns or preserves a non-zero uniform or selective GPU offset across curve/lock applies.
- Added unit tests 1752-1760 (`tests/regression_main.cpp`) and 6852-6857 (`tests/offset_intent_tests.cpp`) plus source gates in `tools/readback_gates.py` and `tools/apply_ceiling_gates.py`.

## 2026-10-17: Defer unmeasured Windows NVML/VF compensation

- No Pascal..Ada hardware is available to confirm independent additivity or
  readback composition. Restore full component targets and remove scalar
  subtraction from pre-tail/anchor bases. Keep requested-point lock projection
  on the VF-table route; the separate NVML route keeps stored MHz.
- Retain the cold-GPU correction predicate, strict verifier, transition guards
  and recovery. Replace the additive fake driver with software-contract tests.
- Remove the definitive doubled-offset release claim; scope the two lock
  projection release notes to RTX 50. Hardware validation remains unavailable.

## 2026-10-17: Merged the three release-readiness branches into main

- 7dad7ad security hardening (claim-or-create machine dirs, private setup launch dir, simulate_release key/guards),
  2fd25b6 diagnostics volume + failed-auto-apply notice (protocol v29), 79993d2 offset-intent follow-ups
  (pre-Blackwell scalar, pre-tail provenance, boost tally, anchor, Linux stale scalar).
- Offset branch codes renumbered 6570-6604 -> 6800-6834 (collided with WER 6570-6582 and hardening 6600+);
  apply_correction_tests' internal runner renamed run_correction_offset_intent_tests.
- Final tree: python build.py, --test, --gates green; offset suite proven to run (forced 6800 failure).
- Still unverified on hardware/elevated: all three branches. Not pushed.

## 2026-10-17: Release-readiness review for the version after 0.28

- All build modes green: --test, --test --asan, --tidy (no new; 31 stale baseline lines), --fuzz, --check-cet,
  --target linux --check, --verify-toolchain, --gates. CI green on origin/main (36608a3).
- Fixed+committed: correction-loop offset intent (9ec84b5, c3069c6), diagnostics/SHORTFALL predicate + test 6520
  (73c43cf), Arch source PKGBUILD cd into green-curve-$pkgver (98aa9fc; verified against the published archive).
- Open (apply): non-Blackwell flagged (fromGpuOffset) points get component per point ON TOP of the NVML global
  offset (targets.h writes component unconditionally; nvapi_set_gpu_offset uses NVML global off Blackwell) ->
  double offset, verification blind. Pre-tail policy (apply_lock_pretail_policy.h) and monotonic check judge
  flagged points by stored projected MHz. Boost counters computed before correction. Interactive stored-lock
  anchor from projected point. Unverified on hardware (maintainer has Blackwell only).
- Open (diagnostics): ~97% of log bytes are 8 per-tick lines (telemetry read, service envelope + GUI state with
  revision in the on_change key, xbar refresh, fan worker pulse lines) -> 32 MiB cap holds ~2 days; a 10-06
  service 0xc0000409 fast-fail during an NVIDIA driver reinstall (no dump, log rotated out) is unexplained.
  Logon handoff/parse-error paths overwrite greencurve_cli_log.txt (write_text_file_atomic) instead of appending.
  A failed automatic logon apply is silent in the GUI (only HANDBACK_INCOMPLETE is announced).
- Open (tooling/docs): edbdcc0 carried functional PE-gate/shim/pe_layout changes under a docs title (verified safe
  for release assets); xbar comment now claims driver behaviour that was not measured; public-wiki gate and
  documentation follow-ups (details omitted);
  .gitignore no longer ignores CLAUDE.md. Stale local test tag 0.29 -> release_post commit mismatch.

## 2026-10-17: Cold-boot logon apply failed; correction loop vs verification provenance

- Boot 10:48: logon handoff accepted, service applied slot 3 (+475/excl70, FLATTEN 2957), correction loop ran 6
  passes, failed `VF point 45 offset verified at 22000 kHz above requested 0 kHz`, rolled back to stock, latched
  auto-restore lockout (durable). Same profile succeeded 10-15 and 10-16. GPU at 25 C.
- Root cause: correction plan used `desired->curvePointFromGpuOffset` (0 for selective-synthesized points 0..69) so it
  chased absolute previews after the low base shifted one VF bin; verification judges those points by offset.
- Fix: shared `curve_point_offset_is_intent()`; correction carries `targetOffsetKHz = targetCurveOffsets`; classify
  judges offset-intent points by programmed offset. Tests 6532-6542, mutation-checked (6532). Gates updated.
- Not hardware-reproduced. User must press Apply once to clear the lockout latched by this boot.
- See clock-transition-audit.md "2026-10-17 correction loop chased synthesized selective points".

## 2026-10-08: Added Support and Other projects sections to README.md

- Added Support section with GitHub Sponsors and Buy Me a Coffee badges.
- Added Other projects section listing capture-engine, testsmem4u, Shader-Stress, and obs-indicator, mirroring capture-engine's README style.

## 2026-10-08: Removed CLAUDE.md and adopted upstream AGENTS.md baseline updates

- Removed redundant `CLAUDE.md` symlink; `AGENTS.md` suffices as the single public instruction file.
- Updated `tools/wiki_public_gates.py`, `tools/security_gates.py`, `.gitignore`, `llm-wiki/index.md`, `llm-wiki/secret-leak-prevention.md`, `llm-wiki/changelog-style.md`, and `llm-wiki/testing.md` to remove `CLAUDE.md` requirements and checks, while keeping the regular-file tracking requirement on `AGENTS.md`.
- Backported latest improvements from upstream `https://github.com/aufkrawall/llm-prompt-templates`:
  - Always-on rule placement principle atop `AGENTS.md`.
  - Toolchain/environment discipline (prohibits silent tool substitution, mandates stop-and-report).
  - Concrete verification hierarchy ladder beyond exit codes.
  - Reviewable commit granularity (concise title, bulleted body, small self-contained commits).
  - Economical diagnostics/logging guidelines (token-efficient formatting, rate-limited repeats, capped collections).
  - Test apps and computer use lifecycle (bounded runs, full process tree shutdown/verification, dependency readiness signals).
- Verified with `python build.py --test` (all test gates and self-tests pass).

## 2026-10-06: AGENTS.md, CLAUDE.md and the wiki topic pages became tracked (public)

Policy decided by the maintainer: `AGENTS.md`, `CLAUDE.md` (a symlink to AGENTS.md, tracked as mode 120000) and
`llm-wiki/*.md` are tracked and published; `llm-wiki/log/` (this file) and the new `llm-wiki/private/` stay local.

- Every topic page was read in full. Incident/remediation narration, open security items, key-custody and
  release-operator detail, machine-specific notes and tone issues were removed from the public pages
  (details omitted).
- New gate module `tools/wiki_public_gates.py` (wired through `security_gates.check_public_wiki`, one shared
  tracked-file listing in `build.py`): fails if anything under `llm-wiki/log/` or `llm-wiki/private/` is tracked,
  if `.gitignore` loses those two rules or re-ignores a public page, if `CLAUDE.md` diverges from `AGENTS.md`,
  or if a public page contains an email, `DESKTOP-`/`LAPTOP-` host, non-documentation IPv4, secret-shaped token
  or the developer's own OS account name (derived at run time, skipped on CI). Self-tested in `--test`
  (`wiki_public_gates self-tests passed`); `--gates` runs the real-tree check.
- `check_no_developer_profile_paths` already scanned every tracked text file, so it now covers the wiki; the old
  `secret-leak-prevention.md` manual-fallback regex (a drive-letter users-folder pattern) would have tripped it
  and was reworded.
- Note: plain `python build.py` does NOT run the source gates; `--test` and `--gates` do (CI runs `--test`, the
  release job runs `--gates`).
- `git log --all -- llm-wiki AGENTS.md CLAUDE.md` is empty: these files were never tracked before this change.

## 2026-10-05: Released 0.28 and verified updater delivery to 0.27 and older

Published stable `0.28` end to end, with the
integrated-updater delivery guarantee verified against the live artifacts.

- Release-prep commits (all pushed to `main`, no tags pushed): `6a43892`
  (`Add 0.28 release notes`), `3ac4bf1` (`Prepare 0.28 version`: VERSION
  without trailing newline, README install examples, both Arch `pkgver`
  values -- `tools/linux_gates.py` pins those to `APP_VERSION`), `358793a`
  (0.28 release-manifest and update-restore regression fixtures; this is the
  release commit). Post-release follow-up `baad3e1` repinned the Arch recipe
  digests from the published0.28 bytes (the prep commit flagged them as
  pending; the tag-archive digest cannot exist before the tag does).
- The release version is spelled `0.28` (short form, per the maintainer's
  request). New fixtures pin `0.28` == `0.28.0` ordering equality both for the
  offer decision and the settings-handoff restore decision, AVAILABLE for
  every public installed version incl. the `0.27` no-patch spelling on both
  architectures with no floor, REJECTED above the release, and the literal
  asset-name spelling `release.yml` produces. Codes 5923-5938 in
  `tests/regression_main.cpp`.
- Gates: local `python build.py --test` green; `python tools/release_prep.py`
  and `--preflight` green (notes structure; key preflight details omitted); CI `37356433779` green
  at `358793a`; secret-leak checks around every commit (local gitleaks 8.30.1
  `protect --staged` + `detect --log-opts` over the outgoing range, no leaks;
  note `tools/secret_scan.py` downloads a Linux gitleaks binary and cannot run
  on Windows -- use local gitleaks per `secret-leak-prevention.md`).
- Release run `37358341063` green: tag `0.28` (SSH-signed, `Verified` badge)
  and non-draft/non-prerelease release at `358793a`, 17 program assets,
  `Provenance & Attestation` commit status `success`.
- Updater publication (first live use of `tools/release_post.py`): both
  installers' checksums and release-workflow provenance verified at
  `358793a`, all FOUR updater assets published (21 assets total) and
  anonymous delivery verified (operator steps omitted). Manifest:
  `format=1`, `version=0.28`, floorless. v2 freshness envelope issued
  `2026-10-05T18:53:55Z`, expires `2026-11-04T18:53:55Z`. Policy harness
  against the actual fetched
  manifest: AVAILABLE for 0.23..0.27.0 + `0.26`/`0.27` spellings on both
  arches, UP_TO_DATE for 0.28/0.28.0, REJECTED for 0.29. Updater policy
  headers re-verified byte-identical 0.23..HEAD, so the harness answer is the
  installed client's. `gh attestation verify` passed for the published x64
  setup.
- Stale-tag hazard realized: the local test-cycle tag `0.28` (-> `3225bad`)
  shadows the new release tag, so tag-resolution-based tool runs for this
  release fail closed on commit mismatch. Used `--source-commit <full SHA>`
  (the tool verifies GitHub's tag resolves to it). Stale-tag clean-up: operator steps omitted.
- Not rerun for this release (checklist items recorded as risk): the
  disposable-elevated upgrade/move/uninstall pass (the earlier 2-hop simulation
  live-verified upgrade + settings handoff + service lifecycle against the
  test clone), live post-stop rollback fault injection, and GPU-hardware
  power-only Apply / crash handback (no GPU-clock changes since 0.27.0).

## 2026-10-05: Implement 2-hop release simulation on clone repository

Formalized and automated the end-to-end in-app updater release simulation procedure on a throwaway clone repository (`aufkrawall/green-curve-update-test`):

- Added `tools/simulate_release.py`:
  - `init`: validates gh auth and signing preconditions (details omitted), and ensures test repository visibility is public for anonymous WinHTTP fetches.
  - `build-baseline`: builds setup from released stable tag (e.g. `0.27.0`) in an isolated detached git worktree with repointed repo constants, for manual installation by the operator.
  - `publish-hop1` / `publish-hop2`: build the candidate setup from HEAD and a version-bumped follow-up setup in isolated worktrees and publish them to the test repo, so the *new* updater implementation is also proven not to have regressed (operator steps omitted).
  - `teardown`: removes simulation releases and tags from test repo, and reverts visibility to private.
- Safety invariants:
  - Repointed repository constants are modified strictly inside detached git worktrees (`git worktree add --detach`) with NTFS junctions for compilers (`llvm-mingw`, `seven-zip`), keeping the main working tree pristine.
- Testing and runbook documentation:
  - Added unit test suite `tools/simulate_release_tests.py` covering repo parsing, header patching, SHA-256 generation, and CLI subcommands; wired into `release_post.run_self_tests()` and verified via `python build.py --gates`.
  - Updated `llm-wiki/updates.md` under "Testing a release without publishing one".
- Live verification run completed:
  - Executed full 2-hop simulation cycle against `aufkrawall/green-curve-update-test` (baseline `0.27.0` -> candidate `0.28.0` -> follow-up `0.28.1`).
  - Confirmed signature and freshness envelope verification, binary installation, service lifecycle, settings handoff, and hardware state preservation across both hops.
  - Teardown completed: purged test releases/tags and reverted test repository visibility back to private.

## 2026-10-02: Fix Windows tidy ratchet and Linux test compilation CI job failures

Resolved the 2 CI job failures reported in GitHub Actions run 36899383344:

- Windows static analysis ratchet (`python build.py --tidy`): failed on two
  unbaselined findings in `source/linux_daemon_state.cpp` (lines 153 and 165)
  for `bugprone-assignment-in-if-condition`. Root cause was the inline
  `if ((count = gc_read_record(...)) == ...)` introduced in commit `96cbca6`.
  Separated `count = gc_read_record(...)` before the conditional evaluation,
  preserving identical error propagation and semantics without assignment inside
  the branch condition.
- Linux CI test job (`python build.py --test`): compilation of
  `tests/regression_main.cpp` failed with 8 undeclared identifier errors for
  `StringCchCopyA`. Root cause was `StringCchCopyA` used in IPC log-safety tests
  (5958-5965) without a Linux definition in `source/win32_compat.h`.
  Provided complete `HRESULT`, `S_OK`, `S_FALSE`, `SUCCEEDED`, `FAILED`,
  `STRSAFE_E_INSUFFICIENT_BUFFER`, `STRSAFE_E_INVALID_PARAMETER`, and an
  in-line conforming `StringCchCopyA` implementation in `source/win32_compat.h`.
- Hardened cross-platform regression test coverage:
  - Added unit test suite `string_copy_shim_tests` (6270-6277) in
    `tests/review_followup_tests.cpp` to verify `StringCchCopyA` across success,
    truncation, exact fit, zero capacity, and SUCCEEDED/FAILED evaluation.
  - Added regression test harness cross-linking for `x86_64-linux-gnu` via Zig
    in `tools/security_gates.py` (`run_linux_fixtures`) when running on non-Linux
    hosts. Any future Linux build regression in `regression_main.cpp` or shared
    headers is caught on the Windows host during `--test` before commit/push.

## 2026-10-01: Review the nine commits after the 0.27.0 release

Reviewed `0.27.0..5f6a3da`, including the previous review's fixes. Baseline
regressions passed; five remaining release/packaging issues were established:

- Both Arch recipes retained the old resume-unit checksum after sandboxing,
  so source verification failed. Pins now match the actual unit; portable gates
  hash every local recipe asset and reject missing/unpinned remote checksums.
- Source PKGBUILD's new guard refused its own SKIP placeholder. Replaced it
  with the published 0.27.0 archive digest after comparing its 505 regular files
  with the reviewed tag's `git archive` (`2acdcad`). No remote code was executed.
- Binary PKGBUILD pins disagreed with BOTH published Linux archives. Fetched
  bytes match their release sidecars and release-workflow provenance for the
  reviewed commit; recipe pins are corrected. Native WSL Arch makepkg source
  verification now passes for source and both binary architectures. No install
  ran. Remote digests use this reproducible check rather than a networked unit.
- Initial updater publication targeted old stable releases, signed and uploaded
  before latest-delivery checks failed (dry-run missed this). Latest-release
  guards now run before download and directly before signing/upload, including
  renewal. Concurrent remote publication is still not atomically excluded.
- Signer version input accepted leading zeros/oversized components that native
  clients reject; renewal validated only marker text. Shared Python version and
  manifest validation mirrors native bounds/keys/asset binding, rejects malformed
  input before key reads, and preserves exact signed bytes. Generic raw sign and
  verify helpers retain their contracts.

Regression evidence: new signing-input units failed against old code (8 failures,
1 error); new publication checks failed three cases; both original recipes failed
the new input gate. Focused suites pass after fixes. Tests use only mocked keys,
network, provenance and publication. The documentation review corrected stale
installer-mitigation and Arch filename claims. No native GPU contract, unsupported
GPU defaults, global setting, real private key, running service or release changed.
Validation completed: `python build.py --test` (UBSan), `--test --asan`,
`--gates`, and final full `python build.py` Windows MSVC/release x64/ARM64 plus
Linux x64/ARM64 build/package matrix. Actual resume-unit bytes/mode and native
makepkg verification passed. Wiki quality checked 21 existing unique routes,
changed-page links and current source anchors, plus semantic stale-claim review.
Diagnostics are tool refusal reasons and gate summaries; no native runtime
logging change was needed for these tooling/input corrections.

Local commit: `29ba3d9fba6d4c5839e2a751c4c64d3108309a11` (policy-only message:
"Validate release inputs and pin verified Arch sources"). Complete staged
inventory/patch and planned message were reviewed; gitleaks 8.30.1 staged scan
passed. Exact created patch byte-matched the reviewed staged patch; public
author/committer metadata and full commit were inspected. Latest-commit and
full-history (307 commits) gitleaks scans passed. Working tree is clean; nothing
was pushed, signed with a real key, or published.

> Historical note: this first implementation was corrected by the follow-up above. Refusals no longer read a frame or cost tokens; admission now refills; identity is UID only and unknown credentials fail closed.

## 2026-10-01: Code review of the post-0.27.0 commits (e57b098..96cbca6)

Local commit `5f6a3da` (staged + post-commit gitleaks clean; not pushed).
Reviewed all eight commits since the 0.27.0 tag. Most changes held up; these
did not, and were fixed (details on the topic pages):

| Finding | Fix |
|---|---|
| Installer refused any existing `.gcnew`/`.gcrestore`, so a setup interrupted between create and rename wedged every later upgrade AND rollback | Discard the stale name once through a no-follow DELETE handle, retry the exclusive create once (installer.md) |
| Shared-bank startup proof gated `resolve_machine_config_path()` itself and latched for the service lifetime: one failed proof also disabled the updater cache/staging dir and ignored a later admin rewrite until restart | Gate content readers only, re-prove on the next content read under the config lock; admin writers hold that lock across write+harden (config-profiles.md) |
| Linux `write_text_file_atomic` rejected bare file names, refused symlinked config dirs for ordinary users, and retried I/O errors 16 times | Pure path policy + root-only dir `O_NOFOLLOW` + collision-only retries + dir fsync (linux-scaffold.md) |
| Linux client reported a daemon busy refusal as a transport fault when the daemon's close beat the request write | Read the queued refusal after EPIPE/ECONNRESET/EIO (linux-scaffold.md) |
| 30-day v2 freshness had no renewal tooling (manual ritual, `gh release upload` without `--clobber` fails) and every refusal told users to check their clock | `release_post.py --renew-freshness` + `update_signing.py renew-freshness`; `GcUpdateFreshStatus` separates expired vs clock (updates.md) |
| Staging dir verified its DACL but not its owner | Prove Administrators owner via a no-follow handle |
| Stale ACCESS_DENIED pipe text ("another user is the active controller") contradicted the AU pipe ACL | Reworded |

Reviewed and left as is: the per-account two-lease pipe cap (a single GUI
uses at most coordinator + update worker concurrently; a third same-account
connection -- e.g. a polling CLI script during an Apply -- is disconnected
before the header and may surface as "outcome unknown". Recorded as an open
question rather than changed without evidence). Verified: `--gates`, `--test`,
full `build.py`; Linux transport fixture and an atomic-writer probe executed
under WSL Arch (user + root). No live elevated install, service, or release run.

## 2026-10-01: Verify follow-up audit and close trust-boundary gaps

Local commit: `96cbca674dba31be6788b4ef88c45bec88607ae2`. The exact created
patch (including binary fixtures) matched the reviewed staged patch; metadata
was inspected, staged/history/latest-commit gitleaks scans passed, and the tracked
worktree is clean. Nothing was pushed or published.

Verified the supplied audit against the original code and targeted native/pure
fixtures; the recommendations below were implemented rather than accepting the
report's severity labels or its blanket shipping verdict. No release was published.

| Finding | Verified disposition |
|---|---|
| F11-001 | Silent peers could occupy all six Windows workers. Account-bound pre-read leases now allow two per account; actual six-silent-pipe regression plus independent-account policy fixture. Process SID is availability only; captured impersonation token still authorizes. Global anonymous throttling at accept was rejected because it would deny honest accounts too. |
| F07-001 | Genuine old signatures had no freshness boundary. Separate signed v2 envelope expires after at most 30 days; no v1 fallback for new clients. Release tooling emits both formats and maintainers must renew v2 metadata. Replay within its lifetime and compromised clocks remain possible. |
| F02-001 | ACL reclamation could preserve planted shared-bank content. Startup pins parent and a singly linked file, proves prior exact config DACL/admin owner or truncates and flushes before reclaim. Failure disables service machine-bank resolution. |
| F04-001 | Archive fuzzer consumed its steering/footer bytes and could read beyond short zero-count data. Independent regions and bounds now exercised through the real harness under ASAN. |
| F03-001 | Reissued minimum-version policy did not stop staged installation. AVAILABLE and freshness now gate recovery, UI, install and final launch without changing the frozen wire refusal enum. |
| F08-001 | Existing staged filenames could be followed/replaced. Exclusive no-reparse creation, pinned source, bounded copy, flush and owned-file-only cleanup; native collision regression. |
| F08-002 | Interrupted/short Linux reads could delete valid state. Shared read helper retries EINTR/assembles fragments; real I/O errors preserve protected records. |
| F12-001 | Resume unit lacked daemon sandbox. Generated and packaged units share tested restrictions; resume intentionally owns no runtime directory. |
| F11-002 | Refused Linux peers could stall the single-threaded daemon. Refusal sends once nonblocking before any request read, with zero token charge. Missing credentials fail closed; quota keyed by UID. |
| F10-001 | History secret CI and release test gates were missing. Pinned checksum-verified read-only scanner covers full history; release separately runs regression and fuzz before build. |
| F07-002 | Rare ECDSA zero-r/s retry restarted RFC6979. Nonce generator advances its HMAC state; forced-retry fixture verifies different next candidate and signature. |
| F12-002 | x64 release CET metadata, fortify level and stack-clash protection improved and artifact-checked. Pinned Zig ARM64 CFG passes indirect target in x15, incompatible with existing x0 shim: deferred pending ABI-compatible runtime. ELF property notes likewise remain toolchain-limited. Existing MSVC ARM64 CFG retained. |
| F02-002 | ACL diagnostics missed named principals/delete-child/null DACL. Conservative all-non-admin evaluation and native fixtures added. |
| F03-002 | Group membership persists GPU-admin boot trust. Intended functionality retained and explicitly documented, including revocation not clearing saved boot policy. |

Additional recommendations implemented: reserved console/superscript device names,
locked updater decision capture, strict signed installer basename, broader private
path gates, narrow corpus scanner scope, release credential EXIT cleanup, persisted
message termination, crash breadcrumb O_NOFOLLOW, desktop Exec metacharacter escaping,
and corrected stale comments. Primary-spec verification additionally corrected
the native AND Bash desktop Exec second escaping layer; C++ regressions and an
executing Bash assignment fixture cover this (the report missed the native gap).
Review also found collision-chain idle eviction could
reset a later live identity's quota: acquire now searches for the resident first and
has a deterministic regression. Refills occur at admission; insufficient outcome
charges drain tokens rather than leaving a residual budget.

Retained limitations: unsigned setup executable is protected by the authenticated
updater's digest/signature but lacks publisher Authenticode; power-loss atomicity
and first-install/bootstrap trust need broader product/tooling contracts (details
omitted). Unsupported GPU read/write defaults
remain unchanged. No new sleeps, timing workarounds, or protocol-version change.

Validation: full Windows (MSVC/release x64/ARM64) and Linux x64/ARM64 build/package
matrix; ASAN regression; eight fuzz targets with 5,000 runs each; all-target syntax
checks; x64 CET audit; Bash syntax; staged/commit secret gates. Linux runtime fixtures
are cross-built here and execute in Linux CI; no systemd, elevated SYSTEM, ARM64 or
GPU hardware replay on this host. See current topic pages for source anchors.

## 2026-10-01: Meter the Linux daemon's peers with the shared admission policy

Closes the last named abuse-control gap from the security audit. The Linux
serve loop had no rate limit or connection cap: one connection is
accepted, read, handled to completion and answered before the next `accept()`,
with a backlog of 8, so one busy peer could starve every other client.

- `source/linux_daemon_serve.h` now runs the SAME pure policy the Windows pipe
  transport already ships: `service_ipc_throttle_policy.h`, which is
  host-neutral by construction (a monotonic millisecond clock in, a decision
  out, no OS types, no allocation). This is a **port of an existing tested
  control, not a second design** — the same reason `linux_daemon.cpp` now
  includes that header.
- Metered **before** the request is read, so a flood spends its own budget
  rather than the shared backlog. Charged **after** the outcome is known, with
  the same weighting the Windows transport uses: success costs 1, a
  rate-refusal costs 5, and a peer that connected without delivering a frame
  costs 10. A stall-and-abandon flood is therefore more expensive than real
  work, and a refused peer is charged 5 — which is also what lets its bucket
  climb back (see below).
- A refused peer is **answered** with a `busy` status rather than dropped. A
  dropped connection looks like a transport fault and is retried immediately,
  which is precisely the behaviour being bounded; an answer lets a client back
  off.
- Identity is the peer **uid and primary group** from the `ucred`
  `log_peer()` already reads, deliberately NOT a bare pid — a client that forks
  would otherwise get a fresh, unmetered bucket on every request. An
  unidentifiable peer is admitted unmetered, the same trade the Windows
  transport makes; the request is still clamped and still serialized.

**A subtle property of the shared policy, recorded because the regression
test had to discover it.** The token refill is materialised by
`service_ipc_charge()`, not by `service_ipc_decide_admission()`: decide reads
`tokensMilli` without refilling, and a zero-cost refusal charge returns early.
So a fully drained peer is NOT served again by the passage of time alone — it
is served again because the serve loop charges it for the refusal, and that
non-zero charge is what runs `refill()`. The new test drives that exact
sequence rather than asserting a mechanism the code does not have. Two earlier
versions of the assertion failed for exactly this reason before being corrected.

Regression coverage (codes 5980-5987) asserts the whole property, not just
"it throttles": a flood is bounded at roughly the documented burst, a **different
peer is still served while the flooder is being refused** (without this it would
be a global rate limit and a self-inflicted DoS for every other user on the
machine), a refused peer is not charged for its own refusal, and the refusal is
temporary rather than a ban. `tools/linux_gates.py` gained six wiring
assertions so the port cannot be silently removed.

Verified: `--test` (UBSan), `--test --asan`, `--gates`, and a full `build.py`
across all four targets.

> Historical note: installer steering/footer reachability and zero-count bounds were corrected and exercised by the follow-up above.

## 2026-10-01: Fuzz the two uncovered trust boundaries (response validator, installer container)

Follow-up to the remediation pass below. The security audit's most useful
finding about the fuzz suite was not a bug in the code but the two untrusted
boundaries that had **no fuzz target at all**, despite both being large,
security-relevant and already carrying deterministic unit tests.

- `service_response` (target 7) drives `validate_service_response_for_ipc()`,
  the mirror of the already-covered request validator. This is the biggest
  function in the protocol validator and the one the GUI projects and trusts to
  decide a mutation was applied. Post-conditions: the exact magic/version pair,
  in-range status/operationState, `outcomeSeverityReserved == 0`, the
  status/severity agreement rule, both wire strings terminated, and idempotence
  (a second pass must neither reject nor mutate). A steer bit drives the
  payload-free-refusal arm directly, because that shape is what every refused
  request actually produces.
- `installer_archive` (target 8) drives `gc_archive_validate()` and
  `gc_payload_validate_footer()`. This parser runs in the ADMINISTRATOR setup
  program, and its most interesting field is the caller-derived `dataOffset`.
  Post-conditions on the accepted shape: every name NUL-terminated within its
  own field AND `gc_archive_name_is_safe()` (the `..`/separator/ADS/wildcard/
  DOS-device rules), every range inside the container in the overflow-safe form,
  and a real `gc_crc32` read of each range so ASan would catch a miss.
  Store-only, so there is no decompression-bomb surface to fuzz.
- Both build on Linux hosts for the same reason `update_manifest` does: header-
  only pure policy with no Win32 dependency, so they are in
  `FUZZ_LINUX_TARGETS` and get cross-linked everywhere.
- Seed corpora committed under `tests/fuzz-corpus/{service_response,
  installer_archive}/`, including deliberately bad-CRC and bad-magic variants
  so the refusal arms are seeded too, not only the accepted one.

**The new target found a real bug on its first run — in the harness.** A fuzzed
`fileCount` puts `dataStart` past the end of the buffer, `capacity - dataStart`
underflows in `gc_u64`, and `gc_crc32` is handed an enormous length over a wild
pointer. That is the harness's own arithmetic, not a defect in
`gc_archive_validate()` (it never sees those values), but an unguarded
subtraction in a fuzzer is still a fuzzer bug. Fixed with two explicit guards
and a comment naming why they are there.

**A second, subtler harness defect the numbers exposed.** The first revision
demanded the full header + 16-entry directory + 256 data bytes before doing
anything, so short inputs returned immediately. The measured `lim: 1721` was
below the 1723 bytes the footer path needed — half the target was unreachable,
and the low coverage (57 cov) was the symptom. Sizing the container FROM THE
INPUT instead makes short inputs useful (the validator simply reports a range
error, which is worth covering too), lifted feature coverage to 113, and made
the footer reachable.

Verified: `build.py --fuzz --fuzz-runs 5000` runs all EIGHT targets clean.

## 2026-10-01: Security-audit remediation pass (privileged boundary, supply chain, Linux abuse controls)

An end-to-end security audit of the whole repository produced findings across
six subsystems. This entry records what was CHANGED; the audit report itself was
delivered in chat and deliberately not written to the tree.

**Windows privileged boundary and diagnostics**

- `source/installer_main.cpp`: `initialize_process_mitigations()` is now the
  FIRST statement in `WinMain`. The setup program and the uninstaller were the
  only two shipped binaries that never called it, and they are the two that run
  with `requireAdministrator`. Static imports are bound by the loader before any
  of our code runs; `SetDefaultDllDirectories` covers every `LoadLibrary`
  afterwards and drops the CWD. The in-app update path was already safe: it stages into the hardened
  machine-config directory.
- The process-lifetime critical sections are no longer deleted. Detached
  workers (the Updates command worker, the logon-sync thread, the service update
  worker) can still call `debug_log()` and take `g_configLock`/`g_appLock`/
  `g_debugLogLock` after shutdown begins, so deleting them was a heap
  use-after-free in the exiting process. Touched
  `gui_process_cleanup.cpp`, `main_service_host.cpp`, `entry.cpp`, `main.cpp`.
  This matches what the debug-log writer's own event already did.
- `source/main_diagnostics.cpp`: `debug_log()` gained
  `__attribute__((format(printf, 1, 2)))`. It is the most-called logger in the
  product and had no attribute, so `-Wformat=2` was inert at every call site.
  Adding it immediately exposed four REAL latent bugs — `%u` against a `gc_u32`
  in `gui_mutation_worker.cpp`, `main_service_state_envelope.cpp`,
  `entry.cpp` and `gui_service_state.cpp`. `gc_u32` is `unsigned long`, which
  is 64-bit under MinGW/LP64 and 32-bit under clang-cl/LLP64, so those were
  genuine LP64 format bugs. Fixed with explicit `(unsigned int)` casts.
- Two real data races closed: `service_capture_owner_identity()` and the
  `g_app.configPath` mutations now run under `g_appLock`. The owner-identity
  writer is on the LIFECYCLE worker and the reader is on any of the six pipe
  workers inside `populate_service_snapshot()` — genuinely concurrent. The
  configPath publisher resolves into a LOCAL buffer and copies under the lock
  rather than holding `g_appLock` across `resolve_data_paths()` and a legacy
  `CopyFile`, so no disk I/O happens under the app lock.

**Log injection at the wire boundary**

- `source/service_protocol_wire_validation.h` gained
  `service_wire_string_is_log_safe()`, and
  `service_request_reject_reason()` applies it to `source`, `path` and
  `targetGpu.name`. The pipe ACL admits every authenticated local user, and
  `request->source` reaches the service log AND, via
  `set_pending_operation_source()`, the crash breadcrumb — the primary artifact
  for telling "the driver died under us" from "we handed the driver an
  invalidated handle". A CR/LF in it forged whole lines. TAB and bytes >= 0x80
  stay allowed so a non-ASCII profile path is not refused; DEL is refused.
  Empty strings are safe — a zero-initialised request carries them and the
  dispatch site already reads `x[0] ? x : "<default>"`.

**Authorization**

- `service_update_staging_dir()` now HARDENS and VERIFIES the staging
  directory's DACL instead of only checking attributes and reparse points.
  The parent's protected DACL only reaches a child the service itself creates,
  so a directory that already existed could keep a weaker DACL.
  `service_update_clear_staging()` also removes planted
  directory entries now — it used to `continue` past them, which is exactly the
  shape that makes `CREATE_NEW` fail forever.
  `tools/update_gates.py:189` asserted "update staging inherits the hardened
  machine-config DACL"; that is now true rather than aspirational.
- `service_command_requires_medium_integrity()` returns true for EVERY tier,
  READ included. The pipe ACL is `GRGW` for Authenticated Users — a strictly
  wider set than medium integrity — and READ is the command that delivers the
  authoritative state envelope, so a low-integrity process in the active
  session used to be handed GPU model, PCI IDs, fan RPM, applied OC state and
  the update posture. `main_service_pipe.cpp:291-299` already claimed
  low-integrity callers lose it; the tier table did not implement that.
- The updater now pins the staging DIRECTORY (no `FILE_SHARE_DELETE`,
  `FILE_FLAG_OPEN_REPARSE_POINT`) across `CreateProcessW`, copying the pattern
  `main_secure_write.cpp` already used for its own parent. The pinned file
  handle proves the BYTES; the directory handle keeps the NAME un-swappable.

**Supply chain**

- `ZIG_EXE` used to bypass ALL Zig verification while `--verify-toolchain`
  still reported green, because that check reads `ZIG_DIR`. An override is now
  verified against the pinned digest via the new
  `toolchain.verify_pinned_executable()` and refused on mismatch.
- Toolchain digests fail CLOSED: `resolve_archive()` and `archive_record()`
  refuse a missing pin instead of skipping verification, and `verify_tree()`
  refuses a manifest containing any unpinned entry.
- `packaging/arch/PKGBUILD.bin` pins the payload tarball (was
  `sha256sums_x86_64/aarch64=('SKIP')` for a binary that becomes
  `/usr/bin/greencurve` and runs as root). `PKGBUILD`'s source tarball is a
  GitHub-generated MUTABLE-tag archive whose digest cannot be derived offline,
  so the `SKIP` is now FATAL with instructions rather than a silent skip.
- The release workflow now runs `python build.py --gates` before building, and
  its checkout uses `persist-credentials: false` with the write token
  configured only inside the two publishing steps.

**Linux**

- `write_text_file_atomic()` (the CLIENT helper) now uses a CSPRNG temp name
  with `O_CREAT|O_EXCL|O_NOFOLLOW` and `renameat()` on a dirfd, matching
  `linux_daemon_state.cpp`. It used a fixed `<path>.tmp` with
  `fopen("wb")`, which follows a symlink and truncates its target.
- `LINUX_AUTO_RESTORE_TRIGGER_RESUME` is still exempt from the PER-BOOT
  counter (a laptop must not stop restoring after the third lid open) but now
  spends a separate short-window budget: 8 per 60 s, counted before the
  decision. The exemption was written assuming the trigger is a machine event;
  it is a repeatable socket command, so it needs its own budget.

**Build decomposition (forced by the size ratchet)**

- `--gates` was added as a cheap, no-compile run of the ~3000-line source gate
  suite, which previously ran only under `--test` and never in the release job.
  It lives in `security_gates.py` (`add_gates_argument`, `run_source_gates`) so
  build.py barely grows.
- The ratchet (5330, shrink-only) forced real decomposition:
  `get_windows_gui_compile_command`/`get_windows_service_compile_command`
  merged into one `get_windows_compile_command(service=...)`, and
  `linux_flags_for_arch` moved to `tools/build_variants.py`. build.py went
  5339 -> 5328.
- Moving `linux_flags_for_arch` broke a `require_text` gate that asserted the
  literal `flags.remove("-fcf-protection=full")` appears in build.py. Repointed
  at the file that now holds it; the behavioural check on the returned flag list
  was already present and is the one that matters.

**Verification.** `python build.py --test` (UBSan) passes, `python build.py
--gates` passes, and full `python build.py` builds Windows x64/ARM64 (both
toolchain variants) and Linux x64/ARM64 with every artifact gate. New regression
coverage: resume budget (5950-5957), wire log-safety (5958-5969), READ-tier
integrity (5262 inverted + 5970-5976). Two of the new assertions failed first
and were real: the log-safe predicate rejected empty strings, and the resume
budget's `>=` made it mean "seven allowed". Both fixed. `build.py --gates` also
gained `check_audit_finding_gates()` so none of the above can silently regress.

## 2026-09-30: Enforce release provenance before signing and publication

- Addressed the three review findings below in `tools/release_post.py`:
  both architectures require exact source-commit and release-workflow provenance
  before `prepare` or upload. Completeness/checksum checks precede provenance;
  dry runs use the same prerequisites. Per-installer diagnostics identify the
  expected source/workflow and verified result.
- The reviewed commit defaults to the local release tag, with full-SHA
  `--source-commit` for operators without that local tag. GitHub's actual tag
  must peel to the same commit; a moving release `targetCommitish` is not used.
  The release workflow now enforces source/workflow constraints for its own
  artifacts, and `release_manifest.py` guards those arguments.
- Added 22 deterministic orchestration tests in `tools/release_post_tests.py`,
  integrated into the existing self-test/build gates. Initial 17 tests failed
  against the original implementation (11 failures, 4 errors). Completed suite,
  `python build.py --test`, and full `python build.py` pass. Full build verified
  the Windows variant/architecture outputs and Linux packages. No extra C++
  diagnostics or runtime tests needed: only release tooling/workflow changed.
- Live read-only validation: local and published 0.27.0 tags match; both public
  installers pass the real installed CLI with exact source/workflow constraints.
  Incorrect source and workflow inputs are rejected. CLI TUF cache writes were
  denied in the sandbox's ordinary cache location; a child-process-only
  `LOCALAPPDATA` override kept the public trust cache in an ignored folder.
  No real signing key, remote write, or installer execution.
- Updated release procedure, source anchors, coverage, diagnostics, and stale-risk
  routing. Full corrected
  signing/publication remains a future authorized-release acceptance check.
- Commit: `04314df`. Staged `gitleaks protect` and a second scan of the exact
  28,097-byte staged patch passed. Exact-commit history scanning passed (one
  commit), and its file inventory/blob IDs matched the fully reviewed staged
  content; metadata uses the established public noreply identity. Wiki quality
  checks passed. No push; tracked worktree clean. Sources: [updates](../updates.md#release-automation-provenance-gates-2026-09-30),
  [testing](../testing.md), [build](../build.md).

## 2026-09-30: Focused updater and release code reviews

Historical review; its three provenance findings are addressed by the follow-up
above.

- Reviewed current clean HEAD (`de3cd54`), recent updater handoff changes,
  settings-transfer compatibility/replay boundaries, the release workflow,
  and post-release tooling. No additional confirmed bug in the reviewed
  service-parent handoff decision; live SCM/elevated integration remains open.
- Three unresolved provenance findings in `tools/release_post.py`: publication
  precedes provenance rejection, repository-only verification accepts a source
  commit other than the intended release, and ARM64 provenance is never checked.
  Missing ARM64 also publishes before failing; release-note mismatch is only a
  warning. See [updates](../updates.md#release-automation-provenance-gates-2026-09-30).
- Reproduction: a probe (details omitted) uses production
  manifest construction with mocked commands/network/signatures. Five probes
  passed by reproducing the current failures; no real key or remote mutation.
- `python build.py --test`, `python tools/release_post.py --self-test`,
  `python tools/release_prep.py`, and `python tools/update_signing.py self-test`
  passed. Optional cryptography cross-check unavailable. No crash dumps found
  in the workspace.
- Production source and tracked files unchanged; no commit or push. Updated
  release-tooling memory, corrected the obsolete claim that uploads have no
  automation, and checked source anchors, relevant wiki links, and index routing.

## 2026-09-27 (review follow-up): Establish legacy updater origin before skipping capture

- Corrected the two overbroad skips below: `--launch-session` can also be a manual silent command, and Session 0 does not prove the absence of active settings or a GUI handoff.
- `installer_main.cpp` now verifies a Session 0 parent against the live SCM service, pins the parent handle, and rejects creation times at/after setup to exclude PID reuse. Both legacy relaunch modes remain supported; explicit handoff still avoids the compatibility probe. Query failures retain ordinary capture ownership.
- Unhandled Session 0 capture retains FAILED and a failure log explaining that settings were not reapplied. Diagnostics distinguish explicit, legacy-service, and unconfirmed ownership.
- Regression evidence: standalone manual-command probe failed against the reviewed implementation, then passed after the fix; compiled cases 6680-6686 and source gates added. `python build.py --test`, full `python build.py`, and `python build.py --tidy` passed (no new tidy findings). Both Session 0 diagnostic gates reject the reviewed source and accept the fix. All four Windows setup artifacts contain the new diagnostics. No live elevated installer/update was run.
- Commit: `de3cd54`; staged and exact-commit gitleaks scans passed with no findings, and patch/metadata were reviewed. Wiki links, index routing, source anchors, and relevant claims were checked; corrected the stale payload-only export description. No push.
- Sources: [installer](../installer.md#settings-transfer), [updates](../updates.md#upgrade-settings-capture-backward-compatibility), [testing](../testing.md).

## 2026-09-27 (update): Updater settings handoff backward compatibility & Session 0 guard

Historical implementation, superseded by the review follow-up above.

- **Root-cause analysis:** When upgrading from 0.26.0 to 0.27.0 via the integrated updater, the 0.26.0 background service launched setup with `/S --launch --launch-session 1 --dir "..."` without the newer `--settings-captured-by-gui` switch (introduced in commit `b3231f7`). 0.27.0 setup attempted fallback settings export from Session 0, which the service correctly refused under `service_captured_identity_passes_session_rule` (`callerSessionId == 0 != activeSessionId`). Setup emitted `FAILED: capture: could not confirm or save the previous active settings`, which caused setup to rename its log to `greencurve-setup-error.log` despite the GUI handoff (`pending-update-restore.ini`) having already saved and successfully restored all 8 GPU settings upon relaunch.
- **Backward-compatible handoff inference:** Added `gc_installer_settings_capture_handled_by_gui()` in `source/installer_plan_policy.h` and hooked it into `source/installer_main.cpp`. Setup now automatically infers that settings capture was handled by the GUI whenever `--launch-session` is present, eliminating false-alarm capture attempts for updates initiated by older services.
- **Session 0 capture guard:** In `source/installer_apply.cpp`, `gc_capture_active_settings()` now checks `ProcessIdToSessionId()` and explicitly logs that settings export is skipped in non-interactive Session 0, preventing futile IPC attempts, error status, and false `greencurve-setup-error.log` generation.
- **Regression test units:** Added assertions 6474..6479 in `tests/regression_main.cpp` verifying `gc_installer_settings_capture_handled_by_gui()` with explicit handoff, legacy 0.26.0 updater arguments, default options, and null inputs.

## 2026-09-27: Stable 0.27.0 release published, attested, and updater assets verified

- **Release workflow execution:** Manual workflow `release.yml` dispatched on `main` (run `36274844164`). Successfully built the complete Windows + Linux matrix (x64 and arm64), generated GitHub build provenance attestations for all 8 packages and `greencurve-0.27.0-toolchain.json`, extracted release notes from `CHANGELOG.md`, created stable tag `0.27.0` and GitHub Release `0.27.0` targeting commit `2acdcad`, verified attestations, and published commit status `Provenance & Attestation` (`state: success`).
- **Updater assets signed & uploaded:** The manifest covers the published setup executables (`greencurve-0.27.0-windows-x64-setup.exe` [1953615 bytes, SHA-256 `bcf93c4251a7937b88e461dc51a8b7b41f60bdad9134970edcbaca283072d0d9`] and `greencurve-0.27.0-windows-arm64-setup.exe` [2933583 bytes, SHA-256 `534196bff535fd81bd52a73ad0f621664ce959f9fd725581b9032eb50c39b624`]); `greencurve-update-manifest.txt` and `greencurve-update-manifest.sig` published, bringing the release to 19 assets (operator steps omitted).
- **Anonymous post-publication verification:**
  - Fetched manifest and signature from anonymous `releases/latest/download/` URLs; verified signature against `GC_UPDATE_PUBLIC_KEY_ACTIVE` in `source/update_verify_keys.h`.
  - Downloaded installers via signed manifest URLs; confirmed exact byte lengths and SHA-256 hashes match. Confirmed redirect host lands on allowlisted `release-assets.githubusercontent.com`.
  - `gh attestation verify` confirmed artifact provenance. Release body verified identical to `CHANGELOG.md` extraction.
- **Tag signing:** tag `0.27.0` is SSH-signed and shows GitHub's `Verified` badge (operator steps omitted).
- **Future release automation:** Added `tools/release_post.py` to automate post-workflow publication and verification. Enhanced `tools/release_prep.py` with a `--preflight` signing-readiness check and hardened `release.yml` with a non-interactive signing-key check (details omitted). Corrected attestation badge link in `CHANGELOG.md` to `https://github.com/aufkrawall/green-curve/attestations` (was 404 `/actions/attestations`).

## 2026-09-26 (update 4): GitHub release attestation visual indicators & tag signing support

- **Release attestation commit status check:** Updated `.github/workflows/release.yml` with `statuses: write` permissions and added a post-verification step publishing a commit status under context `Provenance & Attestation` via GitHub Statuses API. Upon release artifact attestation verification (`gh attestation verify`), GitHub renders the green checkmark circle (`✔`) on the release commit and tag ref, linking directly to the attestation workflow run.
- **SSH tag signing integration:** Added support in `release.yml` for optional maintainer SSH signing key (`TAG_SIGNING_KEY` secret). When configured, the release step creates an annotated, SSH-signed tag (`git tag -s`) and pushes to `refs/tags/${TAG}`, displaying GitHub's native green `Verified` badge next to the release tag. If absent, lightweight tag creation continues gracefully.
- **Visual attestation badge in release notes:** Added the GitHub Attestation Verified badge (`[![Attestation](...)]`) and `gh attestation verify` command to `CHANGELOG.md` under `### Downloads and verification` for `## 0.27.0`. Validated with `tools/release_prep.py` and `security_gates.py`.

## 2026-09-26 (update 3): Changelog topic-lead bolding overhaul & legacy uninstaller cleanup clarification

- **Changelog scannability overhaul:** Adopted topic-lead bolding (`- **Topic:** description`) across `CHANGELOG.md` (`## 0.27.0`) for `### New`, `### Improved`, and `### Fixed`. Resolved uniform "wall of bold" readability defect where 18 out of 19 bug fix entries were 100% bolded single-line sentences, eliminating contrast between bold anchors and regular text.
- **Legacy uninstaller upgrade copy clarified:** Rephrased the misleading entry "Upgrading now removes the old uninstall.exe when it is left behind" to "**In-place upgrades:** now remove the legacy `uninstall.exe` left behind by older versions." Clarified that the uninstaller rename to `greencurve-uninstall.exe` left behind orphaned pre-rename `uninstall.exe` binaries when upgrading over pre-0.27.0 installations, which `gc_remove_stale_payload_leaves()` reconciles post-commit.
- **Rule harmonization:** Updated `CHANGELOG.md` header instructions, `AGENTS.md`, and `llm-wiki/changelog-style.md` to reflect the topic-lead bolding standard. Verified `tools/release_prep.py` passes cleanly.

## 2026-09-26 (update 2): GitHub release rollout dry-run & 0.27.0 auto-update transition simulation

Comprehensive dry-run and simulation of the GitHub release rollout procedure (`.github/workflows/release.yml`, `tools/update_signing.py`):

- **Release notes & metadata validation:** Verified `VERSION` (0.27.0), `CHANGELOG.md` (`## 0.27.0`), `README.md` references, `tools/release_prep.py`, and the exact `awk` extraction used by `release.yml`. Confirmed remote tag pre-conditions via `git ls-remote --tags origin refs/tags/0.27.0` (tag absent on remote).
- **Packaging pipeline verification:** Built and verified all 16 Windows variant artifacts (MSVC and release toolchains, x64 and arm64) in `dist/windows-<arch>/<variant>/` and all 8 Linux packages and checksums in `dist/linux-<arch>/`. Confirmed `release.yml` artifact paths, provenance attestation patterns, and release upload globs.
- **Signing setup & manifest dry-run:** Signing-key readiness verified; the derived public key matches `GC_UPDATE_PUBLIC_KEY_ACTIVE` in `source/update_verify_keys.h`, and a manifest signing dry-run on the 0.27.0 setup binaries produced a detached signature that verified (operator steps omitted).
- **Auto-update policy & URL verification:** Tested compiled C++ policy harness with `update_manifest_policy.h` and `update_url_policy.h`. Confirmed public installed versions 0.23, 0.23.1, 0.24.0, 0.25.0, 0.25.1, 0.25.2, and 0.26.0 all receive `GC_UPDATE_DECISION_AVAILABLE` on both architectures; 0.27.0 receives `GC_UPDATE_DECISION_UP_TO_DATE`; 0.28.0 receives `GC_UPDATE_DECISION_REJECTED`. Confirmed URL builders and installer CLI argument parsing (`/S`, `--launch`, `--launch-session`, `--settings-captured-by-gui`, `--dir`).
- **Regression test units added:** In `tests/regression_main.cpp`, added 0.27.0 update restore decision assertions (5907..5910, 5922) and 0.27.0 release candidate manifest parsing and transition verification (5911..5921).

## 2026-09-26 (update): Installer move copy correction & SAST leak-tooling readiness

- **Installer move accuracy:** In `source/installer_ui_pages.cpp`, corrected the folder page note to "Green Curve %s is already installed in %s. Keep that folder to upgrade in place, or choose a different folder to move the installation." The prior parenthetical "(existing files will not be deleted)" was factually inaccurate: under `gc_retire_previous_directory()` (`source/installer_move_cleanup.cpp`), moving a setup-managed installation explicitly deletes setup-owned leaves (`greencurve.exe`, `greencurve-service.exe`, etc.) from the previous directory and removes the folder when empty.
- **Security audit / leak tools configuration:**
  - Resolved local executables into `<tool-dir>` (`gitleaks.exe` 8.30.1, `osv-scanner.exe` 2.4.0), making `gitleaks`, `trufflehog`, and `osv-scanner` directly accessible on `PATH` without mutating system environment variables.
  - Verified `semgrep` 1.168.0 and `flawfinder` 2.0.20 are available on `PATH`.
  - Added repository `.gitleaks.toml` with `[extend] useDefault = true` and `[allowlist]` for known public fixtures: RFC 6979 deterministic ECDSA P-256 test vector (`tools/update_signing.py`), `source/update_verify_keys.h`, `tests/fuzz-corpus/`, and `libnvidia-api.so.1`. Full 293-commit history scans and staged commits now run cleanly with 0 false positives.

## 2026-09-26: User-facing copy and language modernization across installer, GUI, uninstaller, and CLI

Comprehensive review and cleanup of user-facing language applying principles similar to `changelog-style.md` (user-first, scannable, free of internal code jargon, professional, and consistent with Windows desktop conventions):

- **Path consistency:** Fixed `%ProgramFiles%\greencurve` -> `%ProgramFiles%\Green Curve` in `service_status_notice_policy.h`. Added regression assertion 5906 in `tests/regression_main.cpp`.
- **Colloquialism & tone cleanup:**
  - `installer_ui_pages.cpp`: "Read it, then continue." -> "Please review the terms before continuing."
  - `installer_ui_pages.cpp`: "...leave the old files for you to delete." -> "...(existing files will not be deleted)."
  - `installer_ui_pages.cpp`: "...left alone." -> "...preserved."
  - `installer_ui.cpp`: "...says why." -> "For details, see greencurve_cli_log.txt in %LOCALAPPDATA%\Green Curve." and "could NOT be applied again" -> "could not be reapplied." Pinned requirement `is deleted at the next restart` preserved.
  - `gui_update_first_run.cpp`: "reveals your IP address..." -> "checks GitHub once a day using your current version and architecture. Nothing is downloaded or installed without your confirmation."
- **Internal jargon removed from UI dialogs:**
  - `ui_main_apply.cpp`: "VF topology" -> "configuration".
  - `main_gpu_state.cpp`: "fallback VF backend layout" -> "fallback clock and voltage controls".
  - `ui_main_context_menus.cpp` & `main_cli_help.cpp`: "machine-wide bank" -> "for all users" / "shared profile".
  - `xbar_dialog.cpp`: "Requires driver support (validated schema)." -> "Requires driver support. Background service required."
- **Ambiguous modal semantics resolved:**
  - `main_capability_warning.cpp`: Added clear question before Yes/No buttons ("Show this warning again on next launch? (Select No to disable this warning)").
  - `main_gpu_state.cpp`: Clear bulleted action descriptions for fallback Yes/No/Cancel dialog.
- **Terminology harmonization:** Standardized on "Click Apply Changes" and "at Windows logon" across `entry.cpp`, `installer_ui.cpp`, `xbar_dialog.cpp`, and menus.

Older entries: [September 13 through September 25 archive](archive-2026-09-13-to-2026-09-25.md).
