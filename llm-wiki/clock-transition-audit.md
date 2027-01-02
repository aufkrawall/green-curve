# Clock transition hardening

## A clock limit the driver refuses (2027-01-01)

Windows, `ApplyClockCeilingGuard::undo_refused_arm()` in `source/gpu_backend_apply_ceiling.h`.
A driver can set a limit and still report an error, so a refusal is followed by an undo.

- **A limit already on record stays** (`transitionClockCapActive`), from this Apply or from an
  earlier failed one. It may be all that holds a half-written curve down. It is written again
  and never released here.
- **Otherwise the owned hard lock is written back, or the limit is released.**
- **If that fails too**, `limitMayRemain` is set: the Apply counts as a write, the message asks
  for a Reset instead of saying that nothing changed, and the limit goes on record so that the
  next Apply releases it. A hard lock stays on record as a lock, which no unrelated Apply ends.
  A driver without this control cannot have left anything.
- On Linux (`source/linux_apply_ceiling_transaction.h`, `source/linux_backend_rollback.h`,
  `source/linux_daemon.cpp`), a refused `LINUX_MUTATION_LOCK_CEILING` whose rollback clamp also
  fails without proving clock control absent sets `limitMayRemain`, records
  `retainedTransitionCeilingMHz` when `bound > 0`, and adds `SERVICE_MUTATION_DOMAIN_LOCK` to
  `daemon_enter_uncertain_state()`.
- **PR #25 review hardening (2027-01-02):**
  - Windows `apply_untargeted_points_hold()` skips locked-tail points so verified FLATTEN/HARD
    locks are not rolled back when `curveBatchOk` is false.
  - Windows `apply_clear_positive_vf_before_scalar()` skips global-VF backends (Blackwell/unknown),
    and `nvapi_set_gpu_offset()` receives `heldForCurveBatch` on global-VF backends to prevent
    transient overshoots on own/tail points.
  - `service_release_dropped_points()` filters by `vfMask` and marks `releasedPoints` so
    auto-released legacy/in-doubt points neither force `exactCurveWrite` nor fail exact-Hz
    verification in `apply_verify_curve_targets()` (checked with kHz/placeholder tolerance).
  - Post-scalar `authoringComposed` matches precheck `offsetInVfTable` (when `gpuOffsetValid`).
  - `nvapi_offset_rises_to()` treats unreadable scalar readback as rising, and
    `apply_hold_own_points_before_rise()` uses resolved lock targets, includes captured points,
    and covers topology-bound and named graphics-surface rises when unguarded.
  - Linux `linux_backend_apply()` propagates `vfBaselineResetAttempted` into
    `mutation.attemptedPhases` (`LINUX_MUTATION_CURVE`); `linux_clear_superseded_vf_after_scalar()`
    clears stale VF offsets on `DESIRED_SCOPE_REPLACE_PROFILE` even without a prior offset or
    inside `prevExcl`; rollback lowers VF before restoring the outgoing graphics scalar when
    `MEM_OFFSET` was attempted too.
- Pinned by `tests/clock_transition_tests.cpp` and `17478`, `17479`.

## Order of offset and point writes (2027-01-01)

The driver's own offset control and the offsets in the VF table add up, so the order in
which they change decides whether a point runs above both settings for a moment.

- **Before an offset rises, raised points come down**, all of them for a reset and those the
  curve phase writes or clears again for an Apply. Windows: `nvapi_lower_raised_points()`;
  Linux: `linux_vf_lower_raised_points()`. Lowered points stay, they hold the curve down.
- **If that fails, or the curve cannot be read, the offset stays.** Baseline, Reset, Apply
  and rollback all stop there; the clocks stay low and the result is reported as uncertain.
  An offset control that cannot be read counts as one that would rise.
- **Points the request sets to a clock of their own do not rise with the offset** before
  their own write comes, on cards without an installed clock limit
  (`apply_hold_own_points_before_rise()`, Windows). They go down by what would exceed both
  the old and the new clock, no further: a point pushed below its lower neighbours reads
  back their clock, and the curve write would start from a wrong base.
- **An offset control the request names** follows the same rule. Settings bound to the curve
  are reviewed before the first write instead (`scalar_curve_submission_plan()`): a rise over
  points still to be lowered needs an installed clock limit there, or is refused.
- **Points are computed after the offset changed**, from a fresh reading, whenever the
  request changes the offset at all (`linux_curve_targets_rebuild_after_scalar()`).
- **Whether points and a flat tail fit together is not judged with the outgoing offset.**
  It would refuse what fits without it, or hide what does not. Before the first write only
  the certain refuses: points the request does not name can at best drop by that offset
  (`CurvePlanInput::unownedMayDropHz`, `linux_curve_targets_conflict_whatever_moves()`), and
  a typed clock or a lock anchor is out of range only when it is so by more than the offset
  can move it (`LinuxCurveTargetBuildResult::pointBaselineDependent`). The
  Linux Apply checks the rest on the rebuilt targets. A conflict that could have been known
  must not be found by writing: the rollback leaves settings unconfirmed.
- **No clock limit control is no reason to fail.** "Not supported" from the driver counts as
  "nothing to release" and "no protection possible" on every generation, in Apply, Reset and
  rollback, unless a limit is on record (`apply_clock_control_proven_absent()`).
- **What a request leaves out takes exactly the new offset, or none**
  (`service_scoped_apply_policy.h`): a point of the previous settings is written as an
  absolute offset, not as a difference to a guess of the old one. A new offset of 0 covers
  nothing. Windows requests without a scope release dropped points the same way
  (`service_release_dropped_points()`); the Linux daemon keeps them and reports them.
- **After a failed Apply or Reset nobody knows which points carry its offsets.** The next Apply that
  replaces everything clears every offset found (`g_serviceCurveInDoubt`,
  `LinuxGpuState::curveInDoubt`). On Windows a partial one that names a GPU offset does so,
  too; any other partial one leaves them. The doubt ends only with settings that say
  something about every point (`service_request_names_every_point()`), not with a profile
  for memory or the fan. On Linux it is decided anew for each Apply.
- **The same when the offset only changes its place** (driver control to VF table, or
  rewritten there): points the request sets itself do not rise until the curve write sets
  them (`apply_points_set_after_offset()`,
  `linux_lower_rewritten_points_before_scalar_release()`).
- **An offset in the VF table also sits on the low points nobody can set one by one.**
  Settings without that offset clear them (`apply_release_own_floor_offsets()`), or the next
  offset adds up with it.
- **A lock the request ends takes its flat tail along** (`ownTail` in
  `service_release_dropped_points()`), or the card stays capped with no lock shown.
- **The own selective offset is looked up on the points it alone covers**
  (`service_own_offset_is_on_curve()`) before the curve is searched for one, and before a
  remembered guess: a run of raised points looks like another offset. Offset and left-out
  points come from one lookup (`current_applied_gpu_offset_mhz()`). The reading tolerance of
  12 MHz shrinks to half the offset for small ones (`offset_reading_tolerance_khz()`), or a
  curve at stock passes for one that has 6 MHz and a resume restores nothing.
- **An offset goes into the curve or into the driver's control, never both.** With points in
  exact Hz the Windows Apply asks where the offset lives (`offsetInVfTable`), not whether the
  curve is written because an earlier selective offset leaves it.
- **Left-out points are not written again under exact settings**, so the step that clears the
  outgoing offset must not touch them (`leftOut` in `nvapi_set_gpu_offset()`): it would leave
  them raised by that offset for good, not for a moment.
- **The correction after a curve write leaves settled points alone**
  (`apply_correction_point_settled()`, both systems, exact settings included). A readback is
  rounded to a clock step, so the base behind it is known to one step only; aiming again at
  a point verification accepts moves it by that error, and with many points one was off
  after every pass until the Apply failed.
- **A clock limit that a failed change left behind is named** as an unconfirmed lock for as
  long as it stays on the card (Linux: `lockOpenByLimitOnly`), and no longer once an Apply
  released it. It does not keep a manual fan from starting. Open: after a daemon restart
  nobody knows about it, NVML has no readback for it.
- **Points nobody can move are not missing** from a GPU-wide offset
  (`apply_note_uniform_offset_shortfall()`): not editable, or a placeholder below the
  operating range.
- **A point without a clock of its own is judged by its offset**
  (`apply_untargeted_points_hold()`): matching clocks elsewhere never excuse it. The exact
  write repeats one failed driver call before it gives up.
- **A batch in which nothing moved was dropped, not refused**
  (`vf_zero_readbacks_prove_refusal()`), and is repeated; single failed points once more.

Tests `22120-22145`, `22700-22716`, `8161-8168`, `6547-6548`; mutations `M90-M121`,
`M135-M150`, `M163-M170`. Open: whether real drivers ever drop
or half-apply a VF write as modelled is unverified, and so is whether one rounds offsets. A
driver that does gets flat tails applied, but releasing single points to an offset between
two of its steps is refused.

## Headless multi-generation overdrive verification (2026-12-29)

- The unified virtual GPU world (`tests/sim_virtual_world.h`,
  `VirtualGpuDevice::check_overdrive()`) now enforces an instantaneous
  overdrive watchdog across every VF, scalar-offset, and lock-reset write while
  under simulated 3D load (`oracle_check_no_overdrive()`, `20507`).
- Both integrated OS simulators (`tests/linux_full_sim_fixture.cpp`,
  `tests/windows_full_sim_fixture.cpp`) enable tight transition-appropriate
  ceilings via `ref_transition_ceiling_mhz()` (`tests/sim_reference_model.h`,
  using `stockPeak` for unlocked incoming requests so releasing a pin over a
  raised curve stays caught) and verify functional register outcomes with
  `ref_verify_successful_apply()` / `ref_verify_reset_to_stock()`. On Windows
  failed-Apply recovery, the guard remains armed through the full stock reset
  and releases only once all VF/scalar offsets are zero.
- **Windows unshaped-stock pre-write provenance fix (2026-12-28):**
  `source/gpu_backend_apply_lock_pretail.h` previously hardcoded
  `baseIsPostReset = false` even when `route.evidence ==
  CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE`, causing an infeasible cold-boot logon
  profile to arm a transition clamp, sleep through reset-to-stock, and latch a
  write-failure lockout before refusing at the post-reset backstop. It now
  checks `g_app.readback.gpuOffset && g_app.gpuClockOffsetkHz == 0` and uses
  `LIVE_BASE` on proven unshaped stock (keeping `AGREEMENT` for shaped curves),
  matching `source/linux_graphics_offset_control.h`. Covered by Suite 3B
  (`20747`), mutation `M9_drop_unshaped_stock_live_base`, and
  `tools/apply_ceiling_gates.py`.
- **Windows non-resetting split-backend scalar stacking & masking fixes (2026-12-28):**
  the 160-seed × 120-step extended Windows walk (`GC_SIM_EXTENDED=1`) caught
  two additional real split-backend (`Pascal..Lovelace`) defects:
  1. `seed=27 step=102` (Turing): when switching from a positive selective VF
     curve (`+82 MHz`) to a positive dedicated NVML scalar (`+66 MHz`) with
     `resetOcBeforeApply=false`, `curve_point_plan_gpu_offset_routing()` sets
     both `shouldApplyGpuOffset` and `gpuPolicyViaCurveBatch`, and
     `gpu_backend_apply.cpp` wrote the scalar first — spiking uncapped to
     `2175 MHz` before clearing the old VF delta.
     `apply_clear_positive_vf_before_scalar()`
     (`source/gpu_backend_apply_scalar_shift_runtime.h`) now clears
     positive-only VF offsets and resets retained selective tracking first,
     including on mixed-sign curves and active `LOCK_MODE_FLATTEN` tails, while
     leaving negative protective VF offsets untouched through the scalar write.
     Covered by Suite 9D-2 (`20844-20845`), Suite 10B (`20958-20962`, 9-case
     matrix across Turing/Ampere/Lovelace/Pascal with `onBoundary` check), and
     mutations `M10`/`M13`.
  2. `seed=37 steps 85->87->88` (Ampere): `current_applied_gpu_offset_mhz()`
     and `current_applied_gpu_offset_excludes_low_points()`
     (`source/main_gpu_state.cpp`) allowed stale selective VF state
     (`-7 MHz, excl=10`) to mask a live non-zero NVML scalar (`+89 MHz`),
     causing the next selective Apply (`-8 MHz, excl=10`, unlocked) to skip
     `zeroPriorScalarBeforeCurveBatch`, release the hard pin over live
     `+89 MHz` (`2235 MHz`), and report `"-8 MHz selective offset verified."`.
     A live non-zero NVML scalar on split backends is now authoritative.
     Covered by Suite 9D-3 (`20846-20847`).
- **Linux non-resetting scalar transition & baseline unlock order fixes (2026-12-28):**
  - `linux_clear_positive_vf_before_scalar()`
    (`source/linux_apply_graphics_submission.h`) clears positive live `vfMask`
    points before a positive non-resetting NVML graphics scalar (preserving
    negative points and marking `vfBaselineResetAttempted` for rollback);
    `source/linux_backend_mutation.cpp` refuses before mutation if an outgoing
    selective offset lacks a valid curve snapshot. Covered by Linux Suite 6
    (`20926-20931`) and mutation `M15`.
  - `linux_apply_reset_baseline()` (`source/linux_apply_baseline.h`) now resets
    the VF curve **before** releasing locked clocks (matching
    `source/linux_backend_reset.h`), eliminating the unlocked-over-raised-curve
    spike caught on Ampere `seed=97 step=55` (`20507`). Covered by `20938-20939`
    and mutation `M20`.
- **Third-review and extended-walk clock fixes (2026-12-29):**
  1. **Linux 6-way selective→uniform cleanup (Finding D):**
     `linux_clear_positive_vf_before_scalar()` now clears positive VF offsets
     before **any** incoming scalar sign (`+`, `0`, `-`), and
     `linux_clear_superseded_vf_after_scalar()`
     (`source/linux_apply_graphics_submission.h`) clears superseded outgoing VF
     offsets after the scalar write while preserving lock tails and unrelated
     explicit points on legacy updates (`!replaceProfile && prevExplicit`).
     `source/linux_backend_mutation.cpp` extends pre-write refusal on missing
     curve snapshots to all incoming scalar signs. Covered by Linux Suite 8d
     (`20988-20993`, Turing + Pascal) and `M24`.
  2. **Windows zero-gap & sign-mismatch guard (Finding E):**
     `vf_live_selective_gpu_offset_matches_shape()`
     (`source/vf_live_offset_policy.h`) treats `actualOffsetKHz == 0` as a gap
     whenever `targetOffsetKHz != 0` and clamps tolerance to `absTargetKHz / 2`
     when `absTargetKHz <= toleranceKHz` so stock `0` can never match `-7 MHz`
     or `-10 MHz` after reset/resume; `source/gpu_backend_apply_targets.h`
     additionally clamps opposite-sign remembered `oldComponent` to `0`.
     Covered by `seed=23, 63`, Suite 10F-3 (`20983`), and `M25`.
  3. **Linux post-crash exclusion contract (Finding F):** after crash+restart
     loses `activeDesired` while offsets stay live, non-resetting selective
     Apply preserves unowned points below the outgoing owned `excludeLow`
     cutoff (while `resetOc=true` or active ownership clears them). Covered by
     Linux Suite 8e (`20994-20995`).
  4. **Windows CT-01 pre-write refusal ownership preservation (Seed 1):**
     `source/gpu_backend_apply.cpp` now sets `*hardwareWriteAttemptedOut = true`
     **after** `clockCeiling.must_refuse_transition()` passes at both arm sites
     so an unprotectable transition refusal no longer clears active `FLATTEN`
     ownership or stops fan maintenance. Covered by Suite 10F-5 (`20997`).
  5. **Blackwell `zeroPriorScalarBeforeCurveBatch` exclusion reset (Seed 8):**
     `source/gpu_backend_apply.cpp` now resets
     `currentActiveGpuOffsetExcludeLowCount = 0` alongside
     `currentAppliedGpuOffsetMHz = 0` after zeroing the coupled scalar so
     excluded low points never absorb the shifted delta. Covered by Suite 10F-6
     (`20998`).
  6. **Non-resetting owned `FLATTEN` / `HARD` anchor replacement & verification
     (Seeds 20, 12, 41):** `source/main_service_apply_runtime.cpp` passes
     `outgoingOwnedFlattenCi` for owned `FLATTEN` and `HARD` locks into
     `apply_build_curve_targets()` (`source/gpu_backend_apply_targets.h`),
     which replaces superseded tail/anchor points with the incoming batch
     offset (`0` on split backends, uniform MHz on global-VF backends), and
     `apply_verify_curve_targets()` (`source/gpu_backend_apply_verify.h`)
     verifies `cleanupMask` points return within ±12 MHz of target.
     `apply_clear_positive_vf_before_scalar()`
     (`source/gpu_backend_apply_scalar_shift_runtime.h`) now clears positive
     live VF offsets before **any** uniform scalar sign (`+`, `0`, `-`).
     Covered by Suites 10F-7 (`20999`) and 10F-8 (`21000`).
  7. **Linux retained lock/explicit-point composition & post-crash unowned
     refusals (fourth review, A–D, H, M):**
     - When a non-resetting legacy GPU-offset request arrives while Linux
       `committedIntent` retains a `FLATTEN`/`HARD` lock or explicit curve
       edits (`source/linux_backend_mutation.cpp`, `retainedCurveIntent`),
       retained graphics constraints are composed into `combinedGraphics` and
       written through the VF curve (`scalar=0`, leaving non-graphics domains
       untouched). Feasible `+20`/`0`/`-30` preserve the ceiling/explicit
       edits. Conflicting `+105` over `FLATTEN@55` (Turing/Lovelace/Blackwell)
       and `+180` over explicit `ci=32` are refused before any hardware write
       (`dw=0`, `stateUncertain` unchanged, `activeDesired` and ownership
       markers untouched) by
       `linux_curve_targets_conflict_with_absolute_intent()` in
       `source/linux_curve_targets.h` (wired in
       `source/linux_backend_mutation.cpp` right after
       `linux_backend_curve_plan()`). (Windows legacy GPU-offset Apply replaces
       prior curve points/locks per `main_service_apply_runtime.cpp`, captured
       explicitly in differential scenario `flatten_scalar_uniform` and
       `RefDomainState::legacyGpuOffsetReplacesLockAndPoints`.) Covered by
       Linux Suites `8g` (`21010-21013`) and `8h` (`21014-21016`), `20929`,
       and `M26`/`M37`.
     - **Per-point unowned VF/scalar refusals (fourth review C/D, fifth
       review F4, `s14-st38`):** when
       `applicationScope != DESIRED_SCOPE_REPLACE_PROFILE` and
       `!resetOcBeforeApply`, `linux_find_unowned_vf_scalar_conflict()`
       (`source/linux_curve_targets.h`) refuses before mutation (`dw=0`) any
       non-resetting uniform scalar over live VF offsets that are unowned
       (missing prior intent OR inside a prior selective offset's excluded
       prefix `[0..prevExcl-1]`, `21017`, `21040-21043`, `M27`/`M39`). Likewise,
       a non-resetting selective VF offset refuses before mutation (`dw=0`)
       when a live NVML scalar must be zeroed and prior intent is absent OR
       selective (`gpuOffsetExcludeLowCount > 0`, `21018-21019`, `21044`,
       `M31`). Explicit `resetOcBeforeApply=true` or `REPLACE_PROFILE` clears
       and replaces cleanly.
     - **Windows legacy uniform replacement over negative VF offsets
       (`r5_f5_pascal_sel_uni_sel`):**
       `apply_legacy_scalar_replaces_curve_offsets()`
       (`source/gpu_backend_apply_scalar_shift_runtime.h`, wired into
       `source/gpu_backend_apply.cpp` and `source/gpu_backend_apply_targets.h`)
       ensures non-resetting legacy uniform GPU-offset requests (including
       `0 MHz` leaving selective mode on split backends) zero remaining
       outgoing negative VF offsets after any scalar write completes rather
       than leaving them behind.
     - **Windows fresh power readback before baseline reset & Apply
       (`rand 62`):** `reset_oc_before_gui_apply()`
       (`source/gpu_backend_reset_baseline.cpp`) and `apply_power_settings()`
       (`source/gpu_backend_apply_power.h`) now call `nvml_read_power_limit()`
       before comparing against `g_app.powerLimitPct` so standby/resume
       (which resets hardware power limit to 100%) never trusts a stale cached
       percentage and skips restoring the limit (`21052`, `M43`).
     - **Platform CT-01 difference on Pascal negative VF + MEM Apply (`seq=71`,
       Finding H):** `source/linux_apply_ceiling.h` sets `memoryMayDropFlatten`
       on any live negative VF offset (refusing before mutation with zero
       writes on Pascal), whereas Windows `source/gpu_backend_apply.cpp` only
       flags `outgoingOwnedFlatten` / `LOCK_MODE_FLATTEN`. Modeled explicitly
       per platform in `tests/integrated_sim_fuzz.cpp` (`r4_h_seq71_pascal_neg_mem`).
     - **Physical vs observable post-SIGKILL pin (Finding M):** Linux random
       walks keep `safeTransitionCeilingMHz` at the true physical ceiling while
       recording unpersisted lost-pin events separately via
       `hiddenPostCrashPin` (`21023-21024`).
  8. **Windows `HARD`-lock transition anchor fixes (caught by full-curve
     `160×120` reference model):**
     - `source/gpu_backend_apply.cpp:611`: `curveRequest` previously checked
       `outgoingOwnedFlatten` (`FLATTEN` only) instead of
       `outgoingOwnedFlattenCi >= 0` (`FLATTEN` or `HARD`), so releasing an
       owned `HARD` pin via a non-resetting uniform GPU offset skipped
       `apply_build_curve_targets()` and left the `HARD` anchor point stale or
       shifted (`s122-st3`, `s55-st85`, `s95-st13`, `s12-st84`).
     - `source/gpu_backend_apply_targets.h:234`: transitioning `FLATTEN -> HARD`
       computed `lockMhz - (originalCurveFreqkHz - originalCurveOffsets)` on a
       hardware-clamped `-2500 MHz` plateau point, writing bogus `-2181/-2182 MHz`
       anchor deltas; now resets that point to the incoming batch offset and
       lets the NVML `HARD` pin enforce `lockMhz`.
     - Covered by strengthened `10F-7b` and new `10F-7c` (`20999`) plus all 4
       shards of Windows `160×120`.
- **NVML operational-error non-fallback (2026-12-28):** cross-OS differential
  testing (`tools/sim_differential_compare.py`) surfaced that
  `source/linux_backend_clock_offsets.h` and `source/main_runtime_nvml.cpp`
  fell through from a failing modern `setClockOffsets` call to legacy global
  setters on operational errors (not only `NVML_ERROR_NOT_SUPPORTED` /
  `NVML_ERROR_FUNCTION_NOT_FOUND`), risking a silent write to a different
  P-state surface. Both now restrict legacy fallback strictly to unsupported /
  missing modern APIs; covered by `tests/linux_clock_offset_tests.cpp` (`20944`)
  and `failed_apply_rollback` in `tools/sim_differential_compare.py`.
- Cross-platform differential tests (`tests/sim_differential_tests.cpp`,
  `20850-20882`), automated 9-scenario end-to-end `DIFF_SUMMARY` comparison
  (`tools/sim_differential_compare.py`, 9/9 matched with documented
  `PLATFORM_EXPECTATIONS` incl. Linux `HARD` pin tail offsets vs Windows stock
  tail), the `stateful_sim` libFuzzer target (`tests/stateful_sim_fuzz.h`), and
  the integrated production-path fuzzer (`tests/integrated_sim_fuzz.cpp`) cover
  `F-APPLY-CEILING`, Pascal absent-clamp rules, Ampere `memoryMayDropFlatten`
  guards, and failed-rollback cap retention. Physical under-load hardware replay
  remains tracked separately.

## Linux per-transaction ceiling state (2026-11-25)

- F-APPLY-CEILING state for one Linux apply or Reset is a single explicit
  `LinuxApplyCeilingTransaction` (`source/linux_apply_ceiling_transaction.h`):
  scoped-curve transition, arm result, armed, write attempted, the plan as
  armed, the outgoing HARD pin and the outgoing rollback bound. It replaced
  seven file-scope statics in `source/linux_apply_ceiling.h`.
- Ownership: the caller of `linux_backend_apply()` / `linux_backend_reset()`
  owns the value and passes it by reference. `linux_apply_ceiling_begin()`
  clears it on transaction entry. The daemon (`linux_daemon.cpp`) and the
  unattended writer (`linux_auto_restore_runtime.h`) hand the same value to
  `linux_backend_restore_snapshot()` when a successful write cannot be
  committed, so the post-commit rollback is bounded by that transaction's own
  clamp and outgoing facts, as before.
- The transaction travels through `LinuxApplyTransactionContext::ceiling` and
  `LinuxResetTransactionContext::ceiling`; direct helpers
  (`linux_clock_control_proven_absent()`, `linux_apply_write_final_lock()`,
  `linux_apply_reset_baseline[_locked_clocks]()`, `linux_backend_preflight()`,
  the witness and the arming steps) take it as a parameter. Behaviour, logs
  and file formats are unchanged.
- Invariant: no file-scope, function-local or `thread_local` ceiling state
  (and none of the seven retired names) in the Linux transaction shards,
  including `linux_backend_mutation.cpp`, nor a namespace-scope transaction
  (static or not) or any namespace; `tools/apply_ceiling_gates.py`
  (`_forbid_linux_ceiling_ambient_state`) rejects one. Separately for the
  daemon's Apply case, its Reset case and the unattended writer,
  `_require_transaction_spans_rollback()` requires exactly one transaction,
  declared before the operation and passed to that path's post-commit
  rollback, with no reset or reassignment in between (a fresh or reset
  transaction for the rollback fails). The request-level fixture
  `tests/linux_daemon_commit_rollback_tests.cpp` (`14260-14267`) executes the
  daemon's failed-commit path and requires the rollback to receive the same
  transaction and bound; `14220-14227` cover the backend side. Two transactions, on
  one GPU or two, cannot observe each other's clamp
  (`tests/linux_ceiling_transaction_cases.h`, `14220-14227`).
- Step 2 of the multi-GPU series (issue 18 brief). Open question: once several
  GPUs share a daemon, the process-wide hardware lock still serializes
  transactions; this value only removes the shared state.

## Startup, memory and Reset transition ordering (2026-11-21)

- Linux startup profile selection passes the incoming journal's committed
  intent as the outgoing profile after resolving it to the selected GPU.
  The standard ownership planner computes omitted-control cleanup. A prior
  hard pin bounds a warm switch until the new curve verifies.
- `source/apply_clock_ceiling_policy.h` requires maximum-only protection for
  non-resetting memory writes (`!resetsToStock`) that could clear an outgoing
  flattened curve (`APPLY_CEILING_REASON_MEMORY_DROPS_FLATTEN`). Both backends
  (`source/gpu_backend_apply.cpp`, `source/linux_apply_ceiling.h`) apply the
  guard before writes even for memory-only scopes, and Linux detects live
  flattened/negative VF curves via `linux_outgoing_curve_has_negative_offsets()`
  even when `committed == nullptr`. A missing guard refuses that transition.
  Incoming lock and reset-to-stock reasons (`REQUESTED_LOCK`,
  `REQUESTED_FLATTEN`, `RESET_DROPS_CAP`) take precedence over
  `memoryMayDropFlatten` so Pascal FLATTEN/stock switches carrying memory
  offsets keep their `APPLY_CEILING_ARM_UNSUPPORTED` exemption, and only an
  explicit HARD request authorizes symmetric `(ceiling, ceiling)` fallback
  (`incomingLock && lockMode == LOCK_MODE_HARD`), including on FLATTEN -> HARD
  switches with memory writes.
- `source/linux_backend_reset.h` resets verified stock clocks before raising
  power to the board default. It captures and restores independently readable
  P0 and global memory-offset controls. Both captures are verified after the
  writes, including after VF rollback.
- Scripted transition and NVML cases live in
  `tests/clock_transition_tests.cpp` and `tests/linux_clock_offset_tests.cpp`.
  Physical under-load transitions and driver-specific clock behavior remain
  unverified for this change.

## Linux Reset rollback bound (2026-11-21)

`source/linux_backend_reset.h` captures the outgoing bound before the first
Reset write. `source/linux_apply_ceiling.h` prefers a retained protection
ceiling, then the selected GPU's recorded hard pin, then the live VF peak.
The daemon keeps that `LinuxApplyCeilingTransaction` through its state-file
commit, so the same bound protects restoration if that commit fails. A
restored curve whose original restriction cannot be proved still keeps
protection and reports uncertainty. The fake driver exercises restoring
offsets after the original ceiling is released. Physical failure injection is
unverified.

## Scoped Linux VF preparation and correction (2026-11-20)

`linux_backend_mutation.cpp` passes the compiled VF write set to the
baseline reset in `linux_backend_apply_context.h`. It includes outgoing
cleanup points and intersects every baseline reset, full Reset, snapshot
capture, and rollback `exactMask` with `g->vfMask` via
`linux_vf_baseline_reset_mask()` (`linux_vf_baseline_policy.h`) and
`linux_vf_rollback_masks()` (`linux_vf_rollback_mask_policy.h`) so uneditable
populated VF entries never fail closed, while rollback preserves sub-450 MHz
placeholder tolerance (`tests/linux_vf_write_tests.cpp` `12689-12691`).
Unrelated offsets retain their raw values, and a fresh sample with surviving
offsets carries shaped-baseline evidence. Legacy full baseline reset still
includes every editable populated point. The correction planner in
`linux_backend_curve_correction.h` uses the uniform minimum only for a
flatten within that write set. A correction before a hard pin leaves the
pin's existing tail offsets intact. `tests/linux_vf_write_tests.cpp` covers
the partial reset mask, editable-mask intersection, and a pre-tail correction
on a simulated hard lock.

Scoped `vfBaselineReset` also participates in modeled transition review:
`linux_authoring_scalar_transition_precheck()` (`linux_graphics_offset_control.h`)
treats `allowDeferredVfBaseline && incomingScalarZero` as `resetsToStock`,
`authoring_modeled_transition_preflight()` defers locked curves over shaped
baselines when `resetsToStock` is true, and
`linux_apply_prepare_scoped_vf_before_scalar()` (`linux_apply_modeled_review.h`,
invoked in `LINUX_MUTATION_GPU_OFFSET` before named scalar writes) runs the
scoped VF reset + `linux_apply_post_reset_modeled_review()` once, tracking
`vfBaselineResetAttempted` / `vfBaselineResetDone` so rollback restores the
curve if a subsequent step fails (`tests/linux_clock_offset_tests.cpp`
`9006-9008`).

Linux correction requires a coherent post-write VF snapshot and a policy that permits another batch. Both correction paths require the offset writer to converge. Legacy projected offsets must also survive the full snapshot, subject to the existing idle-placeholder rule. The runtime fixture in `tests/linux_curve_correction_runtime_tests.cpp` covers these boundaries.

## Modeled lockless transition protection (2026-11-15)

Source anchors: `source/modeled_curve_transition.h`,
`source/modeled_curve_transition_factory.h`, `tests/modeled_curve_factory_tests.cpp`,
`source/scalar_curve_submission_policy.h`, `source/scalar_curve_modeled_review.h`,
`source/authoring_modeled_transition_review.h`,
`source/apply_clock_ceiling_policy.h`,
`source/gpu_backend_apply_ceiling.h`, `source/gpu_backend_apply_authoring.h`,
`source/gpu_backend_apply.cpp`, `source/linux_apply_ceiling.h`,
`source/linux_graphics_offset_control.h`, `source/linux_backend_apply_context.h`,
`source/linux_apply_modeled_review.h`, `source/linux_backend_mutation.cpp`,
`tools/apply_ceiling_gates.py`,
`tests/modeled_curve_transition_tests.cpp`,
`tests/modeled_transition_backend_cases.h`, `tests/clock_transition_tests.cpp`,
`tests/windows_vf_exact_tests.cpp` (8986-8996),
`tests/linux_clock_offset_tests.cpp` (8997-9002).

`source/modeled_curve_transition_factory.h` binds compiled targets to an exact,
complete zero-control/reset baseline. It checks every physical voltage,
point-kind payload, writable floor, count, range and driver grid before
producing prospective offsets. Absolute points rebase against the future
scalar; captured offsets retain their authoritative values. Neither source
intent nor the input target array changes. A safe-order result carries actual
peaks when used for review adoption, so an empty no-op result cannot stand in
for a proven transition. Cases 9600-9623 cover these contracts, including exact
sub-kHz rejection and unchanged output on refusal. Scalar composition is needed
only when a nonzero separate scalar participates.

The shared model distinguishes scalar-before-VF and multi-step VF writes from
an atomic VF-only replay. The latter acquires no additional lockless clamp.
Only a raising submission combined with a VF reduction needs a modeled check.
Complete graphics topology, proven zero-control/reset baseline evidence and
independent scalar/VF composition are separate prerequisites. A shaped capture
or sampled MHz cannot supply stock values. Every populated physical-voltage
point participates, including hidden and floor rows.

Checked exact-Hz arithmetic computes the prefix-maximum monotonic final curve
and the worst intermediate peak across old/new VF values. If that intermediate
peak exceeds the final one, protection uses the lower of the modeled final
peak and known outgoing entitlement, rounded down only for the temporary
whole-MHz ceiling. Source and final target precision remain unchanged.
Omitted/unknown pins require explicit mutation authority; this model cannot
invent a missing pin preimage or permission to release one.

`source/authoring_modeled_transition_review.h` connects both apply backends to
the shared model at preflight and after baseline reset.
`authoring_modeled_transition_preflight()` and
`authoring_modeled_transition_post_reset()` bind
`controls.scalarBeforeCurve` to whether the incoming named graphics surface is
nonzero so zero/negative named scalars paired with multi-step curves do not raise
false binding-mismatch refusals. Shaped transitions that reset OC before Apply
defer modeled peak planning (`scalarReview.deferredModeledCheck`) across the
reset phase instead of refusing from stale pre-reset readings, then rebuild and
enforce the post-reset modeled review before mutating the VF curve
(`gpu_backend_apply_authoring.h`, `linux_apply_modeled_review.h`,
`linux_backend_mutation.cpp`). Incoming `Replace` scope vs partial update scope
and known outgoing clock caps (`outgoingCeilingMHz` / `LinuxApplyCeilingTransaction::outgoingCeilingMHz`)
govern whether omitted/unknown caps may release or tighten across reset.

The modeled reason is strict when a clamp is unavailable or rejected and never
permits the symmetric fallback's clock floor. Merging a model cannot raise an
existing cap or erase a required but unresolved bound. Windows and Linux guard
consumers (`ApplyClockCeilingGuard::apply_modeled_plan`,
`linux_apply_arm_modeled_post_reset`) use the review's modeled descriptor and
recheck current setter/reset availability before any clamp call.
`linux_apply_arm_modeled_post_reset` verifies lockless VF-only transitions,
re-evaluates dropped or tightened outgoing caps after baseline reset and retains
fail-safe protection when tightening fails. Typed adoption rejects malformed
results; ordinary legacy and single-batch behavior remains unchanged by an empty
model.

Cases 9550-9596, 8986-8996 (Windows fake driver), 8997-9002 (Linux fake
driver) and the executing transition guard cases in
`tests/clock_transition_tests.cpp` exercise exact peaks, monotonic collapse,
overflow, missing/unknown composition, `UPDATE_INCLUDED` pin authority,
unsupported controls, shaped reset deferral, post-reset baseline/topology/clamp
refusals and lockless ceiling transitions. Removing monotonic collapse fails
9550. `tools/apply_ceiling_gates.py` pins the post-reset modeled review and
final protection verification in the Linux mutation flow. Diagnostics retain
bounded peaks, indices, collapse count, typed reasons and the existing ceiling
outcome logs, without complete control dumps.

The lightweight submission review carries only the guard descriptor; model
adoption has its own header so isolated production-helper fixtures do not import
standard-library definitions into their fake namespaces (`modeled_curve_transition.h`
and `modeled_curve_transition_factory.h` avoid `<algorithm>` / `<limits>`
accordingly). Windows normal and ASan/UBSan suites, source gates, native Linux
UBSan fixtures and all-target checks pass (2026-11-15); static analysis retains
34 baseline findings and adds none. Missing backend/request inputs issue no
setter.

The authoring runtime gate (`desired_authoring_runtime_ready()`) was activated on
2026-11-16 (`persistence-schema.md`); physical composition/calibration and live
driver replay remain unverified.

## Windows authoring evidence/tallies and Linux rollback preimage (2026-11-16)

Source anchors: `source/gpu_backend_apply_authoring.h`,
`source/gpu_backend_apply_diagnostics.h`, `source/gpu_backend_apply.cpp`,
`source/linux_graphics_offset_control.h`, `source/linux_backend.h`,
`source/linux_backend_mutation.cpp`, `source/linux_daemon.cpp`,
`tests/windows_vf_exact_tests.cpp` (8783-8788),
`tests/linux_clock_offset_tests.cpp` (9003-9005).

- **Windows pre-write evidence & post-apply diagnostics:**
  `apply_authoring_curve_evidence()` preserves
  `CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE` when `!resetBaseline` and pre-write
  independent scalars are proven zero with no intervening scalar write
  (`!gpuApplied`), while falling back to `LIVE_SHAPED_ESTIMATE` when reset is
  followed by a scalar write (`wroteIncomingGpuScalar`).
  `apply_authoring_prepare_verify_desired()` and
  `apply_authoring_flatten_tally()` populate `verifyDesired` / `diagExplicitMask`
  from exact `CurveAuthoringTargets`, and `apply_log_post_apply_curve_diagnostics()`
  preserves exact flatten counts (`preserveFlattenTally = authoringCurveWrite`)
  instead of overwriting them with rounded-MHz comparisons.
- **Linux daemon rollback preimage on surface release/handoff:**
  `linux_backend_capture_apply_snapshot()` runs
  `linux_bind_previous_graphics_snapshot()` before binding incoming `d` whenever
  `linux_graphics_previous_touched()` detects a release, surface switch, or
  baseline reset over an active named graphics control (`P0`/`GLOBAL`), leaving
  unrelated independent updates (such as fan-only edits) untouched.

## Windows named-control handoff (2026-11-14)

Source anchors: `source/windows_graphics_handoff_review.h`,
`source/gpu_backend_graphics_handoff.h`, `source/gpu_backend_apply_authoring.h`,
`source/gpu_backend_apply.cpp`, `tests/windows_graphics_handoff_cases.h`,
`tests/windows_vf_exact_tests.cpp`.

The Windows preflight reviews an outgoing named graphics API even when no
exact VF point edits exist. A nonzero handoff requires the declared clock
target and installed protection; owned zero needs no guessed clamp. Passive
review reads both exact named APIs without setters. The actual release checks
both values again, prepares conservative durable coverage for both, then
zeros the outgoing API. Incoming drift or API coupling cannot silently rebase
the review. A failed second submission preserves the first write's evidence.

The curve is reread after handback. Incoming scalar measurement starts at this
fresh boundary, so releasing the outgoing offset is not counted as the new
scalar's contribution. VF routing does not perform an additional
legacy clear through another preferred API. Baseline reset uses the prepared
outgoing API when no incoming scalar exists, and updates the incoming review
binding only after proving its authorized zero. Combined control readback
precedes final lock handover. Outgoing coverage retires only on complete
success; failures use protected core recovery. Outcome reporting resides in
`source/gpu_backend_apply_outcome.h` to keep submission code from growing.

Cases 9160-9183 execute passive review, durable preparation, drift and absent
protection refusals, failed second submission, owned-zero coupling, baseline
review updates, named-to-VF handback and final readback. Hardware coupling
and modeled lockless protection remain unverified; authoring activation stays
gated pending the remaining document/editor and transition contracts.

Verified 2026-11-14: focused and full Windows ASan/UBSan regressions, native
Linux UBSan fixtures and all-target builds. Removing the real preflight's
handoff review fails 9178. A read-only incoming refusal preserves owned zero.
The scalar-shift fixture verifies the post-handoff measurement boundary.
Static analysis retained 34 baseline findings and added none. Retaining the
old pre-handoff sample fails 9182.

## Linux named-control handoff (2026-11-14)

Source anchors: `source/linux_graphics_offset_control.h`,
`source/linux_apply_graphics_submission.h`, `source/linux_backend_mutation.cpp`,
`source/scalar_curve_submission_policy.h`, `tests/linux_graphics_handoff_cases.h`.

Switching a named graphics API releases the outgoing owned API through that
same API, including ownership of zero. Its exact preimage and the incoming
preimage remain covered by the durable preparation. Another preferred API is
not a substitute for either one. A nonzero handoff without proven composition
requires an explicit clock target and an actually installed ceiling, even for
a request with no separate VF point edits. Missing protection or changed
incoming/outgoing controls refuses before release.

Coverage remains until combined readback after the curve phase and before
final clock handover. API coupling or a later VF write cannot silently revive
the released control. An incoming write conservatively covers side effects on
the other owned API, including zero. A failed second submission cannot erase
the first write's rollback evidence. Failed combined restoration retains
uncertainty and clock protection. A zero-only handoff's final verification does
not reset an unrelated pin. Baseline preparation uses an already prepared API
and updates a review binding only after proving its authorized zero.

Cases 9122-9151 exercise these helpers and the real exact NVML adapters with
scripted driver calls (runtime authoring replay was later activated in `ac1a118`);
modeled lockless guards and hardware API relationships remain unverified.

Verified 2026-11-14: focused Windows ASan/UBSan, full native regressions,
native Linux UBSan and all-target compile checks. Static analysis retained
34 baseline findings and added none. Omitting the handoff fails case 9124.

## Final named-control recovery verification (2026-11-14)

Source anchors: `source/clock_reset_policy.h`, `source/graphics_scalar_recovery.h`,
`source/gpu_backend_graphics_offset.h`, `source/linux_graphics_offset_control.h`,
`source/linux_backend_rollback.h`, `tests/memory_recovery_tests.cpp`,
`tests/linux_clock_offset_tests.cpp`, `tests/clock_transition_tests.cpp`.

An individual setter's readback precedes later writes and cannot prove the final
combined state. Both platforms reread every covered named API before retiring
recovery coverage. Windows repeats scalar verification after the VF reset;
Linux verifies named zero controls before its unlock callback and verifies
snapshot preimages again after restoring the VF table. Mismatch or missing
readback retains coverage and uncertainty, including a control whose earlier
read succeeded. Unrelated power-only rollback does not require these getters.

Cases 9089-9097 model a later named API changing an earlier one, and VF reset
changing a previously verified scalar. The Linux transition fixture executes
the production rollback with a late curve-side effect. Retry succeeds only
after all final controls match. These are software fixtures; driver coupling
and physical failure recovery remain hardware-unverified.

Verified 2026-11-14: native Windows regressions, focused ASan/UBSan fixtures,
the native Linux UBSan suite and both-platform/architecture compile checks.
Static analysis added no findings. Omitting final zero readback fails 9089.

## Power write evidence and core attempt accounting (2026-10-27)

Source anchors: `source/service_apply_severity_policy.h`,
`source/gpu_backend_apply.cpp`, `source/gpu_backend_apply_failure.h`,
`source/gpu_backend_power.cpp`, `source/gpu_backend_reset_baseline.cpp`,
`source/main_gpu_rollback.h`, `source/main_service_apply_runtime.cpp`,
`tests/power_recovery_tests.cpp`, `tools/readback_gates.py`.

A core setter can change hardware and then report or verify failure. Success
counters alone are therefore not evidence that no recovery is needed.
`service_apply_core_was_attempted()` explicitly includes every core domain,
including a first `fanChanged` attempt that contributes no success. A failed
first fan write now enters the same mixed-result rollback as a failed clock,
memory or power write. Cases 5446-5448 pin the attempt predicate.

Power has its own attempted/verified recovery result. The setter marks
`powerLimitWriteUncertain` and clears the fresh readback proof at each actual
NVML or selected-GPU fallback write boundary. Missing writers and unresolved
fallback targets leave prior evidence intact. A failed process creation
restores the state from before that launch attempt, including any uncertainty
already inherited from an NVML attempt or earlier operation. Only a fresh
reading within the one-watt target tolerance clears uncertainty after a write.
A forced repair is permitted only while
the last complete surface proof still supplies the board default; rollback,
explicit Reset and an Apply that owns the power target use that repair. A
sparse Apply that would leave the uncertain power write untouched is refused.

The recovery domain is separate from the transition clamp. A verified graphics
scalar and VF curve may release the clock restriction even when power recovery
could not be verified. The unresolved power domain is still reported and
blocks later settings that do not repair it. The executing fixture covers a
write that mutates before readback failure, forced stock recovery, missing
surface evidence and constraint refusal. Cases 7650-7657 cover absent writers,
unresolved fallback targets, failed launches, preserved earlier uncertainty and
the unrelated-Apply precheck. A fake launch function never starts a child;
live driver failure injection remains unverified.

Last verified: 2026-10-27.

## Memory write evidence and recovery (2026-10-27)

Source anchors: `source/gpu_backend_memory_offset.h`,
`source/main_gpu_rollback.h`, `source/gpu_backend_apply_failure.h`,
`source/main_service_apply_runtime.cpp`, `tests/memory_recovery_tests.cpp`.

A memory setter invalidates cached provenance before writing and retains an
uncertain-write flag until fresh NVML or P-state evidence verifies the target.
The P-state fallback requires a usable memory-clock entry from that response
and a readable stock memory maximum. A graphics-only response cannot verify
cached equality or clear uncertainty. Diagnostics include both memory-clock
inputs alongside the overall P-state read result.
Rollback and explicit Reset force a zero write when that flag is set, even
when the cached pre-write value was zero. A later explicit memory Apply also
cannot skip a write on cached equality while the flag remains set.

Memory recovery has its own attempted/verified outcome. An uncertain memory
reset is reported explicitly and cannot claim verified defaults. Core clamp
release still depends only on graphics scalar and VF verification: a core
cap does not repair memory uncertainty. The diagnostic includes forced-write,
readback-evidence and recovery flags without dumping state collections.

The executing fixture includes the production setter, rollback and failure
formatter. It covers successful writes with missing readback, partial failed
setters, forced reset, failed verification, cached equality and reporting.
Cases 7640-7645 additionally execute graphics-only P-state responses, repeated
unverified stock recovery, matching and contradictory fresh memory clocks,
and a missing stock denominator. Case 7640 rejects the prior predicate.
Live driver-failure recovery remains hardware-unverified.

Since 2026-10-28 an unverified memory write gates Apply the same way power
does: `apply_write_uncertainty_precheck()` refuses, before any write, a
request that does not own every unverified domain (memory offset, power
limit), naming the domains it found. Recovery messages already tell the user
to Reset first; the precheck enforces it. Changing the selected GPU discards
write evidence through `reset_selected_gpu_write_evidence()`
(`source/gpu_selection_write_evidence.h`): both uncertainty flags, the power
surface proof and the fresh scalar readbacks belong to the previous GPU, and
a stale valid memory readback would otherwise let the setter skip a write on
the new one. The reset logs the discarded flags. Cases 7660-7663 cover the
selection reset, 7664-7669 the combined precheck.

The Apply planner decides before the setter runs, so it applies the same rule:
`mem_offset_write_required()` (`source/control_readback_policy.h`) skips an
owned memory target only when a fresh reading of this GPU produced the equal
cached value. The reset deliberately keeps `memClockOffsetkHz` for display;
without the readback term a switch whose memory reads failed skipped a target
equal to the previous GPU's offset and reported success. The plan is logged
with target, cache, readback and uncertainty by `apply_plan_mem_offset_write()`
(`source/gpu_backend_apply_failure.h`). Cases 7676-7678.

Last verified: 2026-10-27.

## Summary

Last verified: 2026-10-27 (transaction boundaries and scalar preflight). Targeted follow-up to
`b695583e278a758b0f1fd2ec35215de84c1d33a1`. The September 16 review found nine
remaining defects. The follow-up fixes those software paths and a verification
regression reported during user testing. It does not complete the original
42-scenario hardware acceptance plan.

## Apply transaction boundary and scalar preflight (2026-10-27)

Source anchors: `source/gpu_backend_apply_advanced.h`,
`source/gpu_backend_apply.cpp`, `source/gpu_backend_apply_ceiling.h`,
`source/apply_clock_ceiling_policy.h`, `tests/advanced_apply_tests.cpp`,
`tests/clock_transition_tests.cpp`, `tools/apply_ceiling_gates.py`.

Requested advanced surfaces are validated before reset or other hardware writes.
The apply stops new advanced writes at the first failure, resets all requested
advanced fields through fresh masked transactions, and invokes protected core
recovery before returning failure. Cleanup attempts every requested field even
if an earlier cleanup fails. Each attempted advanced setter claims cleanup
ownership before its call; only verified zero readback releases that ownership.
Unrequested advanced fields remain untouched. Failed cleanup is reported, and
the existing durable crash-handback marker remains available after restore
lockout. No failure publishes the requested intent as successfully applied.
The SYS editor follows its own probe bit, independently of XBAR availability.

Pascal's separate uniform scalar write cannot be protected by NVML locked clocks.
A FLATTEN request that would execute a nonzero uniform scalar write is refused
before reset or any write. The same check covers a locally inherited FLATTEN.
A no-reset request whose scalar already matches does not execute that write and
remains usable. Zero offsets, selective VF offsets, flatten-only requests,
ordinary unlocked offsets, other families and unknown-family support retain
normal routing. The source gates pin this refusal ahead of baseline reset.
This deliberately restricts that transition until a route preserving uniform
ownership and readback has been validated on Pascal hardware; it does not claim
that the driver atomically applies VF batches or eliminate the general
unsupported-clamp reset-to-stock limitation.

The fake ClkDomains driver executes real read/modify/write and the production
advanced transaction boundary for each failing setter, partial driver effects,
failed cleanup, sparse preservation and successful commits. Its core-recovery
collaborator is fake; the separate clock-transition fixture executes the real
core-recovery helper. A complete fake execution of the full apply orchestrator
and live Pascal/advanced-domain hardware acceptance remain unverified.

## 2026-09-23 compatibility correction: unsupported locked clocks

The release-review exception in `source/apply_clock_ceiling_policy.h` was
incomplete. NVIDIA's NVML command reference says both
`nvmlDeviceSetGpuLockedClocks` and `nvmlDeviceResetGpuLockedClocks` are for
Volta-or-newer devices and return `NVML_ERROR_NOT_SUPPORTED` when unavailable.
The earlier policy let an unsupported transition through only for
`APPLY_CEILING_REASON_RESET_DROPS_CAP`; it classified VF-curve `LOCK_MODE_FLATTEN`
as an NVML HARD pin and refused it before writing. A lock-free transition that
did pass could still fail on final reset after curve writes, on both platforms.

The policy now distinguishes VF FLATTEN from HARD. `UNSUPPORTED` permits only
FLATTEN or no-lock end states; a transient refusal still vetoes. A shared pure
predicate accepts an absent NVML reset only for a known Pascal GPU with no
installed/retained clamp or outgoing HARD pin. Windows apply, stock recovery,
and explicit Reset use it. Linux baseline, final lock, explicit Reset, and
snapshot rollback use it; the rollback restores and verifies prior settings
without inventing a cap that the GPU cannot install. Real or uncertain pins
retain the prior fail-closed behavior. Logs identify each skipped reset and
unprotected restoration.

`tests/clock_transition_tests.cpp` now makes both set and reset return
`NOT_SUPPORTED`. It checks no-lock and FLATTEN applies, HARD refusal, capable
hardware refusal, retained-cap refusal, and Linux snapshot restoration. Source
gates pin the Windows and Linux call sites. This is software and API-contract
verification, not a measured Pascal run. The full apply orchestrators and a
live Pascal apply/Reset/recovery sequence remain unverified.

## 2026-09-23 apply time budget and Reset NVML gap

- **Correction budget.** `SERVICE_APPLY_HANDLER_BUDGET_MS` (20 s) was a promise
  nothing inside the apply enforced. [apply_correction_budget_policy.h](../source/apply_correction_budget_policy.h)
  now stops starting correction passes at `budget - APPLY_POST_CORRECTION_RESERVE_MS`
  (14 s after apply entry), estimating the next pass from the previous one;
  pass 1 always runs. `apply_curve_offsets_verified()` takes an optional
  fallback deadline that skips further ~1 s per-point writes; Reset and
  rollback pass 0 (unbounded). A stopped correction reuses the ordinary failed
  verification path (clamp retained, rollback), with the detail suffixed
  "correction stopped after N pass(es) to stay within the apply time budget".
  Diagnostics: `curve correction pass N wrote in X ms`, `NOT starting pass`,
  `skipped N per-point fallback write(s)`, and `elapsedMs=... OVER-BUDGET` on
  `apply outcome:`. Invariant: the budget is a bound on WORK STARTED, never a
  sleep; it does not change what is written, only when the loop gives up.
- **Reset with NVML not ready.** `service_reset_all()` skipped the locked-clock
  release silently when `nvml_ensure_ready()` failed and still said
  "Reset applied.". It is now a failure whenever `lockMode`, `appliedLockFreq`
  or a retained transition cap says a restriction may exist.
- Linux got the Windows placeholder rule (`vf_offset_zero_readback_is_benign`)
  in its VF writer; it previously had no correction loop to hide the difference.

## 2026-11-12 the shared curve planner replaces the bare pre-tail check

- The pre-write refusal and its post-reset backstop now run the shared
  planner (`curve_feasibility_plan.h`; gpu-backend.md, "Curve feasibility
  planner"). Same positions in the apply (before `ApplyClockCeilingGuard` and
  `reset_oc_before_gui_apply()`; the backstop after the reset, refusing
  through `apply_recover_clock_failure()`), so the 2026-09-24 ordering below
  still holds and is still gated. The planner also refuses an anchor beyond
  the offset range, an unreachable flatten tail and a floor anchor before any
  write, where those used to surface as a generic target error after the
  reset had run.
- Linux gained the same pre-transaction refusal
  (`linux_backend_curve_plan()` before `linux_execute_transaction()`). On
  2026-11-20 Linux also gained:
  - the post-baseline `curve_plan_evaluate()` backstop in
    `linux_backend_apply_context.h` after a shaped-VF baseline reset
    (`linux_vf_baseline_policy.h`, `resetVfBaselineBeforeCurve`), with
    `LINUX_MUTATION_LOCK_CEILING` armed beforehand whenever a shaped baseline
    is zeroed inside `LINUX_MUTATION_CURVE`;
  - the post-write VF curve correction loop on both the legacy path (sharing
    `apply_correction_policy.h`) and the exact authoring path
    (`linux_backend_curve_correction.h`,
    `linux_backend_curve_correction_runtime.h`), bounded by
    `GC_DAEMON_HARDWARE_WRITE_BUDGET_MS` minus a `2000 ms` reserve.
- Gates: `tools/apply_ceiling_gates.py` names the planner adapter
  (`apply_curve_plan_precheck_before_writes`, the shared pre-write input
  builder, the Linux order); `tools/linux_gates.py`
  (`check_profile_interchange_and_curve_correction()`) pins the Linux
  correction loop, shaped-baseline reset, and replacement preparation wiring.

## 2026-09-24 lock pre-tail refusal moved ahead of reset-to-stock

- **Defect.** The "Curve lock X MHz at point N is below pre-tail point M" check
  ran after `reset_oc_before_gui_apply()` and returned a bare `false`. Its log
  line even said "failed before writes". On a reset-before-apply request (every
  GUI FULL apply, profile switch, and lifecycle restore) that left the GPU on the
  stock curve with the transition clamp retained at the lock frequency (guard
  destructor), the previous profile gone, and a message that only asked the user
  to lower a point. Reachable because the load-time profile check covers only
  typed points, while the service also checks offset-derived and untouched
  points against the live stock base, which moves a bin with temperature.
- **Fix.** [apply_lock_pretail_policy.h](../source/apply_lock_pretail_policy.h)
  is the one rule; [gpu_backend_apply_lock_pretail.h](../source/gpu_backend_apply_lock_pretail.h)
  runs it before the clamp is armed, on a fresh curve read, using each point's
  stock base (live minus programmed offset), which is what the post-reset
  readback reports. (Superseded for provenance points on 2026-10-17: that
  equality does not hold next to a large offset step, so the pre-reset check
  uses the AGREEMENT rule -- see "offset-intent follow-ups" below.) The post-reset copy stays as a backstop for a base that
  moved between the two reads and now returns through
  `apply_recover_clock_failure()` when a reset ran. A failed pre-check read
  defers to that backstop.
- **Also.** `reset_oc_before_gui_apply()` discarded its post-reset curve
  readback result and wrote `refresh_global_state()` detail into the caller's
  result buffer; a failed readback now fails the reset (same criterion as the
  apply's own reads), so no target is computed from a pre-reset sample.
- Tests 6430-6443 (`tests/apply_profile_followup_tests.cpp`); gates at the end
  of `tools/apply_ceiling_gates.py` (verified failing with the pre-check
  removed). Software only; not reproduced on hardware.

## Reset and failure sequencing

- [clock_reset_policy.h](../source/clock_reset_policy.h) distinguishes VF-global
  backends from a separate scalar offset. Reset VF-global backends through the
  VF table directly: inferred-global scalar reset can mistake a majority flatten
  floor for a global offset and raise the prefix by subtracting it. With a
  separate scalar, force and freshly verify zero before resetting the curve.
  Explicit Reset and recovery share this rule; baseline reset follows it too.
- [gpu_backend_apply_failure.h](../source/gpu_backend_apply_failure.h) handles
  prerequisite failures immediately. It re-establishes required protection
  before recovery, including after a final setter that might have changed the
  restriction before reporting failure. GPU/memory/baseline/snapshot/target
  failures cannot fall through to normal finalization.
- [main_gpu_rollback.h](../source/main_gpu_rollback.h) releases only after both
  scalar and curve stock controls verify. Unattempted work alone is not proof.
  The Windows guard destructor never unlocks abandoned state.
- [gpu_backend_apply_ceiling.h](../source/gpu_backend_apply_ceiling.h) records
  retained protection separately from desired/applied lock markers. A subsequent
  apply must not infer a higher bound from a raw curve after failed recovery.
  Verified finalization/recovery and GPU selection reset clear this ownership.

## Target authority and the point-69 regression

[gpu_backend_apply_targets.h](../source/gpu_backend_apply_targets.h) constructs
immutable per-point control targets. An explicit non-tail MHz target overrides
selective offset policy. Missing requested points and out-of-range targets fail
rather than being silently discarded or clamped.

[gpu_backend_apply_verify.h](../source/gpu_backend_apply_verify.h) distinguishes:

1. Explicit non-tail points: fresh absolute MHz must match the requested value
   within the existing point/bin tolerance, including selective/HARD mode.
2. FLATTEN tail: fresh MHz must match the requested lock target.
3. HARD tail: raw VF MHz is diagnostic; the final NVML pin owns its frequency.
   Missing requested readback still fails.
4. Offset-derived non-tail points: verify the immutable control offset, not a
   MHz projection from an earlier curve sample. Higher offsets beyond the
   existing 12,000 kHz control tolerance fail; lower driver-limited offsets are
   logged. A matching derived offset never excuses an explicit MHz violation.
   Corrections preserve the original derived control target.

The user reported `VF point 69 verified at 2407 MHz instead of requested 2295
MHz`. Local logs show `explicit=0`, exclusion count 70, GPU +475 MHz, and point
69 offset 0. The driver changed the readback shape after the batch; 2295 was a
pre-write preview, not an absolute user target. The first follow-up verifier
incorrectly treated that preview as a ceiling. Checking the requested zero offset
fixes the semantic error without adding a 112 MHz exception or loosening explicit
and tail checks. Diagnostics now distinguish previews from absolute targets.
The user must retest the rebuilt binary; the log establishes the original
regression, not hardware acceptance of its fix.

[gpu_backend_snapshot.h](../source/gpu_backend_snapshot.h) keeps the newest
coherent curve/offset sample, even at equal population. A final read failure
cannot reuse earlier success as current proof. Verification reevaluates current
readback on each correction. The low-level zero-offset placeholder exception
requires a positive request, zero readback and a fresh populated frequency below
the operating minimum; it cannot hide a refused negative offset or missing point.

## Linux and auxiliary controls

- [linux_backend_mutation.cpp](../source/linux_backend_mutation.cpp) passes the
  actual previous intent to planning/arming, separately from the merged
  destination intent. Arming preserves recorded outgoing HARD ownership.
- [linux_backend_rollback.h](../source/linux_backend_rollback.h) protects before
  restoring potentially modified core state, including failures before CURVE
  and after a higher final pin. Refused protection cannot unlock the old pin.
  Uncertain core rollback retains protection and reports uncertainty.
- `LinuxGpuState.retainedTransitionCeilingMHz` survives transaction cleanup and
  is scoped to the selected GPU. No-lock requests that armed protection schedule
  final disposition too. Successful finalization or explicit Reset clears it.
- [gpu_backend_reset_baseline.cpp](../source/gpu_backend_reset_baseline.cpp) and
  [gpu_backend_apply_advanced.h](../source/gpu_backend_apply_advanced.h) preserve
  XBAR frequency and MSVDD independently through fresh masked read-modify-write.
  Sparse requests do not inherit unrelated advanced fields. Full replacement
  already materializes dropped fields as zero in
  [service_lifecycle_policy.h](../source/service_lifecycle_policy.h).
- [vf_offset_range_policy.h](../source/vf_offset_range_policy.h) uses signed
  endpoints, overflow-safe magnitude arithmetic and one flatten floor. Known
  nonnegative ranges cannot flatten and are refused before mutation. Unknown
  GPU family read/write support remains enabled by default.

## Diagnostics and validation

Windows witness evidence freezes at successful handoff, so a higher final pin
cannot be judged against the old lower transition cap. Recovery rearming resumes
the window. Linux post-finalization diagnostics use the final state while keeping
the saved transition plan intact for rollback.

[tests/clock_transition_tests.cpp](../tests/clock_transition_tests.cpp), linked
by [build.py](../build.py), includes actual production helper headers with fake
driver dependencies. It covers repeated mode pairs, rejected arm/rollback,
late/partial final writes, reset composition/failure combinations, retained-cap
reuse, explicit target authority, the point-69 regression, negative-offset
refusal, missing/final-failed snapshots and range boundaries. It does not execute
the entire Windows or Linux apply orchestrator. Source gates guard that wiring;
neither layer proves driver atomicity.

Commands: `python build.py --test`, `python build.py --test --asan`,
`python build.py --tidy`, `python build.py`. See the newest recent-log entry for
final results. Windows-host Linux checks cross-link the Linux fixtures; they do
not constitute native Linux runtime or hardware testing.

## 2026-09-17 under-load failure (profile 3 -> 4 at 99% util)

First genuine under-load test of the hardening. **The ceiling itself passed**:
plan `outgoingHoldsDown=1 outgoingCeiling=2962 outgoingMode=flatten` -> min ->
2957, armed before the first clock write, and every witness sample stayed under
it (entry 2880, post-reset settle 2760 at 250 W/64 C, post-curve-batch 2910)
while the raw curve tail sat at 3622 MHz. The apply underneath it failed, in
three compounding ways, all fixed here.

**1. Projected curve points were held to a stale absolute MHz.**
`[profile4_curve]` uses `curve_semantics=base_plus_gpu_offset`:
`point70_mhz=2322` is the STOCK base and
`restore_curve_points_from_base_plus_gpu_offset()`
([config_profile_repair.cpp](../source/config_profile_repair.cpp)) rebuilds
2322+475 = 2797 at load time. Under load the driver reports point 70's stock
base one whole VF bin higher (2352), so the correct +475000 kHz offset read back
as 2827 MHz: `curve verification failed: ci=70 actual=2827 target=2797
explicit=1 tail=0`. Indistinguishable from a typed absolute because
`explicitCurveMask[ci] = true` for every `hasCurvePoint`.

**The file format moved after this incident (2026-09-17, second review).**
`base_plus_gpu_offset` is read-only now; every save writes
`curve_semantics=absolute_with_origin` — absolute MHz plus a per-point
`pointN_from_gpu_offset` — because the whole-section marker could not describe a
profile that MIXES a typed point with projected neighbours, and saving one
flattened it back to all-projected. The incident above is unchanged as history;
see [config-profiles](config-profiles.md) "Curve semantics" for what a profile
written today looks like.

**Propagation rule (review 2026-09-17):** the flag describes the value it
travels with, so every path that copies, merges, clears or synthesizes a curve
point must carry it. `merge_desired_settings()` (both platforms),
`service_merge_desired_after_mutation()` (durable intent, including the
reset-baseline clear), `service_project_desired_to_available_domains()`, profile
load/repair clear paths, the Windows verify snapshot, the CLI live/`--pointN`
fallbacks, Linux TUI hand edits and the Windows lock-anchor edit all do now;
`desired_settings_equal()` treats a different origin for identical digits as a
different request (the profile-vs-active match deliberately stays numeric: the
locked tail's flag legitimately differs between a loaded profile and the
request that applied it). Source gates in `tools/apply_ceiling_gates.py` pin
the merge/equality/TUI sites.

`DesiredSettings.curvePointFromGpuOffset[VF_NUM_POINTS]` now travels on the wire
(protocol 27). The apply keeps flagged points OUT of `explicitCurveMask`;
[gpu_backend_apply_verify.h](../source/gpu_backend_apply_verify.h) verifies their
offset in either routing, [gpu_backend_apply_targets.h](../source/gpu_backend_apply_targets.h)
stops re-deriving them as `absolute - live base` (`offsetOwnsThisPoint`), and
[linux_curve_targets.h](../source/linux_curve_targets.h) carries the same rule.
Linux verification was already offset-based and needed no change. Typed points
keep absolute authority and still fail on their own readback.

**Two corrections to the first attempt (4cb08a0), both found by the 14:01 retest:**

- *It was a single per-request flag.* Wrong granularity: load a base+offset
  profile and hand-edit one field, and that point is a real absolute while its
  neighbours are projections. Now per point. (Protocol 26 -> 27 rather than
  reusing 26, because build 192 shipped v26 to the user's machine and a silent
  layout change under the same version is exactly what the version prevents.)
- *It only covered the profile-LOAD path.* The retest's failing apply came from
  `ui action: Apply clicked` -> `capture_gui_desired_settings`, which rebuilds
  the request from the editor and never touched the flag: `reconstructed=0` in
  the log while the profile-load applies at 14:00:50 showed `reconstructed=1`.
  The editor's VF fields show the same projection for any point it did not get
  from the user, and `preTailInferred` points exist in the request *only*
  because the GPU offset put them there. `g_app.guiCurvePointFromGpuOffset[]`
  and `g_app.appliedCurveFromGpuOffset[]` now shadow `guiCurvePointExplicit` /
  `appliedCurveMHz`, written through `gui_set_curve_point_origin()` /
  `applied_set_curve_point_origin()` in [app_shared.h](../source/app_shared.h) so
  a new call site cannot record ownership without provenance; a hand edit in
  [ui_main_window.cpp](../source/ui_main_window.cpp) clears it. A `forbid_text`
  gate on the raw `guiCurvePointExplicit[ci] = true` keeps that true.

**1b. Profile 1 (WITHDRAWN rule -- read this before touching the loader again).**
Slot 1 failed with `curve verification failed: ci=74 actual=2932 target=2902
explicit=1 tail=0 reconstructed=0 selective=0` -- 30 MHz, one VF bin, with
`gpu_offset_mhz=0` and `point74_offset_khz=0`. The fix attempted in `2423f05`
read that zero as "this point is a stock recording, it wants nothing" and
flagged such points offset-authoritative.

**That was wrong, and it produced a silent wrong result**: slot 1 then applied
cleanly with points 74/75 left at stock, `actual=2430 target=2902` and
`actual=2572 target=2932` -- 465 and 360 MHz below the profile -- reported as
`severity=success`. The disproof is in the same file: `[profile1_curve]` stores
`offset_khz=0` for EVERY point including the flatten tail at 2962, which
unambiguously requires a large negative offset. So `pointN_offset_khz` is
hardware state sampled at save time, carrying no intent at all for this
profile; **`pointN_mhz` is the intent.** The rule was reverted.

The original 30 MHz miss is base movement between the target computation and
the readback, and the correction loop is the mechanism for exactly that -- it
recomputes against a fresh base and rewrites. It could not do its job while it
was also corrupting other points (1c below).

**1c. The correction loop kept its own copy of the rule, and undid the fix.**
Slot 1 still failed on build 194, and the log shows the whole mechanism:

```
apply curve peak after batch: 2992 MHz at ci=76 ...
curve verification failed: ci=76 actual=2992 target=2962 explicit=1 tail=1
curve correction pass 1: target point 75 live=2602 MHz offset=0 desiredOffset=502000
curve offset verification failed: ci=74 actual=495000 target=0 kHz reconstructed=1
post-apply tail bookends: first=ci76 actual=2962 ... last=ci126 actual=2962
post-apply curve summary: tail=51OK+0OFF boost=0OK+2OFF
apply failure: VF point 74 offset verified at 495000 kHz above requested 0 kHz
```

Points 74/75 were written correctly at offset 0. The TAIL then missed by one VF
bin because the base moved, which sent the apply into the correction loop --
and the correction loop still derived `absolute - live base` in its own private
branch, overwriting those correct points with +495000 and +502000 kHz. The
apply then failed on a value the corrector had just invented. Note the tail
itself converged (`tail=51OK+0OFF` at exactly 2962): the only surviving failure
was self-inflicted.

Four sites answered "what offset does this point want?" independently: the
initial target build, the correction loop, the Linux target build and
verification. Fixing them one at a time is why each earlier attempt covered
only part of the system. They now share
[curve_point_offset_policy.h](../source/curve_point_offset_policy.h):
`fromGpuOffset` returns the request's own offset component and never looks at a
base; only a genuinely typed absolute consults the live base. Gates require all
three write sites to call it and forbid the old private derivations.

**The governing rule, which every one of these failures is an instance of: the
absolute MHz of a VF point is not a controllable quantity.** Green Curve writes
offsets; the driver owns the stock base and moves it with load and temperature.
Any stored or projected absolute is a sample of one moment. Only the tail lock
keeps absolute authority, because it is what bounds peak clocks and is written
as its own target.

**1d. The correction loop recomputed against a base sampled at reset time.**
The last one, and the reason slot 1 still failed after 1b was withdrawn:

```
curve verification failed: ci=74 actual=2932 target=2902 ... delta=30
curve correction pass 1: target point 75 live=2962 MHz offset=502000 desiredOffset=502000
correction pass 2: no point improved and 2 remain unconverged
post-apply curve: ci=74 actual=2932 target=2902 delta=30 freqOffs=495000 BOOST
post-apply tail bookends: first=ci76 actual=2962 target=2962 last=ci126 actual=2962 target=2962
```

`desiredOffset` equals what is already programmed, so the corrector writes
nothing and the point cannot move. It derived the base from
`originalCurveFreqkHz`/`originalCurveOffsets` -- the snapshot taken right after
the reset. Under load the driver had since moved the base 30 MHz, so
`2902000 - 2407000 = 495000` reproduced the same wrong offset every pass. The
fresh base is `2932 - 495 = 2437`, which asks for 465000, and that is the
offset that lands the point.

The asymmetry in the log is the proof: the locked TAIL converged on pass 1
every single time, because it already went through
`curve_delta_khz_for_target_display_mhz()` -> `curve_base_khz_for_point()`,
which reads `g_app.curve[ci].freq_kHz - g_app.freqOffsets[ci]` -- the live
base. Only the non-tail branch used the stale snapshot.

Subtracting the CURRENTLY PROGRAMMED offset from the CURRENT frequency is what
keeps this absolute rather than cumulative, which is the property
`BUILD` gates as the "cumulative offset bug": it recovers the stock base, so
each pass recomputes the whole offset instead of accumulating a delta. Feeding
a landed result back in is a fixed point.

**2. The correction loop could not detect its own fixed point.** The per-point
`stuck` bookkeeping in [gpu_backend_apply.cpp](../source/gpu_backend_apply.cpp)
is reachable only under `gpuPolicyViaCurveBatch && hasLock && lockedTailMask[ci]`
— tail points only. A non-tail point the driver would not move was reclassified
every pass, `prevErrorKHz` refreshed, and nothing broke the loop: all 25 passes
at ~1.03 s, identical offsets written and identical frequencies read
(`ci=70 actual=2827 target=2797` twelve times in the log). Now a pass in which
no unconverged point improves sets `correctionReachedFixedPoint` and leaves the
loop. The loop bound stays 25; the exit is on evidence, not on a timer.

**3. The wedge watchdog read waiter age instead of progress.**
`service_fan_runtime_thread` stamps `g_serviceFanPulseHeartbeatMs` BEFORE
`lock_service_runtime()`, so time spent queued behind a legitimately slow apply
was counted as "wedged inside nvml.dll". `SERVICE_FAN_PULSE_WEDGE_TIMEOUT_MS`
is 12000 while the correction loop's worst case is ~26 s, so the watchdog always
won: `fan pulse wedged for 14656 ms`, controlled recovery, client transport dead
(`error 109, bytes 0/7112`), restarted service with no GPU backend
(`control state readback validity: gpu=0 mem=0 power=0` — a controlled-recovery
start skips the driver probe), and `auto-restore lockout`. New
`g_serviceHardwareProgressMs` ([service_gate_progress.h](../source/service_gate_progress.h))
is stamped by `set_last_apply_phase()`, `unlock_service_runtime()` and the fan
pulse once it owns the gate; the wedge verdict now requires BOTH the pulse and
the gate to have stopped. A real wedge stops every stamp; a slow apply does not.
The deferral is logged rather than silent.

Wire cost: `SERVICE_PROTOCOL_VERSION` 25 -> 27, `DesiredSettings` 836 -> 964,
`ServiceRequest` 1424 -> 1552, `ServiceResponse` 7112 -> 7368. Provenance cannot
be recomputed service-side — both a typed 2797 and a projected 2322+475 arrive
as `curvePointMHz[70] = 2797` — so it had to travel.

Splits forced by the size ratchets, which were LOWERED, not raised:
`validate_desired_settings_for_ipc` -> [desired_settings_ipc.h](../source/desired_settings_ipc.h)
(gpu_core.h 910 -> 829), wedge-watchdog heartbeats ->
[service_gate_progress.h](../source/service_gate_progress.h) (main.cpp 801 -> 796).
New gates live in [apply_ceiling_gates.py](../tools/apply_ceiling_gates.py), not
build.py, which is also on its ratchet.

Verified on hardware for defects 2 and 3: the 14:01 retest (`loadMeaningful=1`,
100% util, 253 W, 59 C) stopped at `correction pass 2: no point improved and 59
remain unconverged`, with no wedge, no controlled recovery and no service
restart — a clean fast failure where the first run had torn the driver down.
Defect 1 was still `reconstructed=0` there and is fixed only in the second pass.

Coverage limits: the fixtures in
[clock_transition_tests.cpp](../tests/clock_transition_tests.cpp) prove the
verify and target-build rules per point, including a mixed request where a typed
neighbour keeps absolute authority, with the pre-fix absolute-minus-live-base
rule re-simulated as a negative control. The `explicitCurveMask` construction,
the GUI capture and the correction loop live in the apply orchestrator and the
GUI, which no test executes; they are held by source gates only. **The GUI-path
provenance fix has no hardware retest.**

## 2026-09-17 release review (0.26.0)

A read of the last two weeks of commits before the 0.26.0 release found two
defects in the clock-transition work itself. Both are software-only fixes with
gates and tests; neither has had a hardware replay.

### The transition-clamp veto refused every Pascal profile switch

`apply_clock_ceiling_transition_must_refuse()` refused on every non-INSTALLED
arm result. `nvmlDeviceSetGpuLockedClocks` is a **Volta-and-newer** control;
Pascal (a family `vf_backends.cpp` fully supports, with its own VF spec) answers
`NVML_ERROR_NOT_SUPPORTED` to every form. Because
`APPLY_CEILING_REASON_RESET_DROPS_CAP` fires for any apply that resets to stock
while the outgoing state holds the clocks down -- which is the definition of an
undervolt -- the veto turned *every profile switch away from an undervolt* into
a refusal on those cards, for a cap that hardware has never had. This collides
directly with the project's "keep read and write support for unsupported GPUs"
constraint; nothing about the transition changed in 0.26.0, only the veto.

The rule now separates "declined this time" from "absent on this GPU":

- New `APPLY_CEILING_ARM_UNSUPPORTED`, set only when every *permitted* clamp
  form answers `NOT_SUPPORTED`, or when the entry point is missing
  (`ApplyClockCeilingPlan::clampControlAbsent`). NVML merely failing to come up
  is deliberately NOT unsupported -- that is an environment failure a later
  attempt can fix.
- `APPLY_CEILING_ARM_REFUSED` (permission, reservation, transient driver state)
  still refuses, so capable hardware keeps CT-01 protection in full.
- UNSUPPORTED still refuses when the request needs an NVML HARD pin: that apply
  would fail on the same call at its final lock step, so refusing first reports
  the real reason and writes nothing. The 2026-09-23 correction permits VF
  FLATTEN because that end state does not need an NVML pin.
- A compatible lock-free or VF FLATTEN request may proceed without a clamp.
  Required modeled, scalar and memory transitions still refuse. The shared
  verdict drives a diagnostic on both platforms.

**What UNSUPPORTED does and does not establish** (wording corrected
2026-09-17, after the first pass overstated it). It means *no clamp form this
request is permitted to use was accepted*, which is not the same claim as "this
GPU has no locked-clock control". A request without explicit HARD authority
can use only the open-ended `(0, ceiling)` form. Refusal diagnostics report
the required protection and the supported forms for that request.

Sources: [apply_clock_ceiling_policy.h](../source/apply_clock_ceiling_policy.h),
[gpu_backend_apply_ceiling.h](../source/gpu_backend_apply_ceiling.h),
[linux_apply_ceiling.h](../source/linux_apply_ceiling.h),
`nvml_set_gpu_locked_clocks(..., bool* notSupportedOut)` in
[main_runtime_nvml.cpp](../source/main_runtime_nvml.cpp). Executing coverage in
[clock_transition_tests.cpp](../tests/clock_transition_tests.cpp) (the fake
driver now returns a selectable refusal code); gates in
[apply_ceiling_gates.py](../tools/apply_ceiling_gates.py).

### The correction loop's fixed-point exit skipped verification

The fixed-point exit added on 2026-09-17 ran **before** the pass was verified.
The two use different yardsticks: the convergence bookkeeping counts a point
unconverged on exact equality (`actualMHz == targetMHz`), while the apply is
verified by `apply_verify_curve_targets()` against
`curve_point_verify_tolerance_mhz(ci)`. A pass that brought the whole curve
inside tolerance without landing any point exactly therefore reported
`unconverged>0 improved=0`, broke out with `curveRequestOk` still false, and
failed + rolled back a curve that had in fact landed. `prevErrorKHz[ci]` starts
at `INT_MAX` and is not updated for a point that converged exactly, so a point
drifting off an exact match is never counted as "improved", which makes the
shape reachable rather than theoretical.

`verify_curve_request()` takes a `const DesiredSettings*` and writes no
hardware, so running it first is free; the order is pinned by a
`require_order_in_operation` gate.

**Executed since 2026-09-24.** The correction loop's decisions moved out of
`apply_desired_settings_service()` into the pure
[apply_correction_policy.h](../source/apply_correction_policy.h):
`apply_correction_plan_pass()` (absolute offsets from live - programmed, the
shared `curve_point_target_offset_khz()` rule, uniform tail floor beyond the
anchor, range clamp reported), `apply_correction_classify_pass()` (converging /
stuck / worsening / out-of-range / accepted-readback / strict-diverged, the
fixed-point verdict, per-point reports for the log lines), the loop driver
`apply_run_correction_loop()` (budget -> plan+write -> classify -> VERIFY ->
fixed-point exit) and `apply_correction_tail_monotonic_violation()`. The apply
supplies a per-pass readback snapshot, the write and the log text (same
wording; clamping is now one summary line per pass instead of one line per
clamped point, and a final `curve correction: passes=N verified=..
fixedPoint=.. budgetExhausted=.. nothingToCorrect=..` line was added).
`tests/apply_correction_tests.cpp` (6500-6531) drives it against a simulated
driver (exact, drifting base, ignored point, creeping point, VF-bin
quantisation, monotonic tail collapse). Mutation-checked: fixed-point exit
before verify -> 6527; cumulative base -> 6501; fixed point disabled -> 6503;
provenance ignored -> 6506. Still untested: the surrounding orchestrator
(reset, batch, lock, power, fan, rollback) and real driver readbacks.
Observed while writing the fixture, not changed: a requested point whose
readback is 0 never counts as unconverged, so it cannot trigger the fixed-point
exit; the loop then rewrites unchanged offsets until the time budget. Only
reachable for a requested but unpopulated VF point.

## 2026-10-17 correction loop chased synthesized selective points

A cold-boot (25 C) logon apply of a FLATTEN profile with `+475 MHz,
exclude_low=70` failed with `VF point 45 offset verified at 22000 kHz above
requested 0 kHz`, rolled back and latched the automatic-restore lockout. The
same profile had applied cleanly on the two previous boots.

Points the request does not contain (here 0..69; the profile stores 70..126)
are synthesized by the selective GPU-offset batch: target OFFSET from the build
(`targetCurveOffsets`, 0 on excluded points), MHz only a preview over the base
sampled after reset. Verification already judged them by offset
(`!explicit && (selective || fromOffset)`), but the correction loop took
provenance from `desired->curvePointFromGpuOffset`, which is 0 for points the
request never had, so it chased the preview with `absolute - live base`. After
the first correction write the driver re-reported the low base one VF bin
lower (the derived bases of points 46..49 equalled the post-reset frequencies
of 45..48), the loop wrote +22..+279 MHz onto excluded points, and
verification refused exactly what it had written. Same class as 1d/2026-09-17:
two sites answering "offset or absolute?" differently.

Fix: one predicate, `curve_point_offset_is_intent(explicit, fromGpuOffset,
selectiveBatch)` in [curve_point_offset_policy.h](../source/curve_point_offset_policy.h),
used by `apply_verify_curve_targets()` and (via
`apply_correction_point_offset_is_intent()`) by the correction plan and
classification. The correction request now carries the build's own
`targetOffsetKHz` instead of a recomputed GPU component, so an offset-intent
point is rewritten to the offset verification compares against. Classification
counts such a point converged when its programmed offset equals the target
(never against the MHz preview, never "accepted" by lowering the preview).
Only typed points and the lock anchor remain absolute.

Diagnostics: per pass `correction pass N plan: offsetIntent= absolute=
tailFloor= clamped=` and, when a driver limit holds an offset-intent point off
its target, one summary line `N offset-intent point(s) off their requested
offset (first ci= programmed= target= kHz)`.

Tests 6532-6542 in `tests/apply_correction_tests.cpp` (the harness's
`sim_verify` now mirrors the real verifier's offset branch). Mutation-checked:
reverting the plan to the old provenance fails 6532. Gates in
`tools/apply_ceiling_gates.py` pin the shared predicate at both sites and the
`targetOffsetKHz` wiring.

Review follow-up (same day): the correction request now reads
`verifyDesired.curvePointFromGpuOffset` (the array verification reads) rather
than `desired`'s, and the post-apply diagnostics use the same predicate. Their
`post-apply SHORTFALL` check judged offset-intent points by MHz against the
stale preview and fired on successful cold-boot applies (point 70 holding
+475000 kHz exactly, 225 MHz below a warmer-base preview);
`curve_point_shortfall_mhz()` now measures such a point by its missing offset
only (tests 6543-6546, mutation-checked). 6520 was made meaningful again: under
the batch a non-typed point must take the offset branch (mutation of the
classify branch fails 6520). The readback-acceptance branch in classification
is now unreachable for any request shape the apply builds (every non-typed
point is offset intent); it is kept as the conservative answer and covered by
6516-6519 only. Not reproduced on hardware: needs a cold boot whose
low base shifts during correction; the anchor/tail convergence after the fix is
inferred from the 2026-10-15/16 traces of the same profile.

## 2026-10-17 offset-intent follow-ups and hardware evidence boundary

Source anchors: `source/curve_point_offset_policy.h`,
`source/gpu_backend_apply_targets.h`, `source/gpu_backend_apply_lock_pretail.h`,
`source/apply_lock_pretail_policy.h`, `source/apply_correction_policy.h`,
`source/gpu_backend_apply.cpp`, `tests/offset_intent_tests.cpp`,
`tests/clock_transition_tests.cpp`, `tools/apply_ceiling_gates.py`.
Last verified: 2026-10-17, software policy tests and production-header fixtures;
no Pascal..Ada hardware replay of the proposed scalar composition model.

The cold-boot correction fix above keeps its shared offset-intent predicate:
non-tail projected/selective points keep their requested offsets; typed points
and the lock anchor/tail keep their absolute authority. Verification limits,
transition clamps and failure recovery are unchanged by the deferral below.

1. **Separate NVML-offset compensation is deferred.** On the Windows
   Pascal..Ada route, uniform GPU offsets use NVML rather than the VF table.
   That routing does not prove that the two controls add independently or
   whether VF frequency/offset readbacks include the NVML offset. The proposed
   `component - scalar` compensation and the related scalar subtraction from
   live-base calculations have been removed. A non-tail provenance point keeps
   the established full requested component, including zero/negative values.
   No hardware reproduction establishes that saved points received a doubled
   offset, so the release notes make no such claim. An additive fake driver
   demonstrated only its own assumption; it is not evidence of driver behavior.
   **Superseded the same day by a measured compensation** (no assumed driver
   model): on the separate NVML route, right after a reset that owned the
   GPU-offset domain (NVML forced to 0, curve re-read settled), the apply keeps
   that NVML-free sample, writes the NVML offset, re-reads, and takes each
   point's base shift (post minus pre, live minus programmed VF delta) as what
   the NVML write did to it. A provenance point then gets `component - shift`
   (`apply_measure_provenance_scalar_shift()` in
   `gpu_backend_apply_targets.h`, `curve_point_bounded_scalar_shift_khz()` /
   `curve_point_scalar_shift_measurable()` in `curve_point_offset_policy.h`).
   It lands at stock + component in the same readback domain typed points, the
   lock anchor and verification already use; a readback that does not move
   leaves today's full component. The shift is bounded to
   `[min(0, written), max(0, written)]`, so a positive offset can never be
   raised by the compensation and drift/clamps stay within one written offset.
   Without a fresh pair, a nonzero separate scalar requires retained evidence
   for the same GPU session, exact scalar value and complete populated voltage
   topology (`gpu_backend_apply_scalar_shift.h`). Every requested non-tail
   provenance point must have participated in the measurement; a newly
   populated point is not assigned an implicit zero shift. GPU enumeration,
   selection teardown and real scalar writes clear the in-memory evidence.
   A no-reset request first reads the scalar and a fresh VF snapshot, then
   either proves retained evidence or refuses before hardware writes with a
   normal-Apply instruction. A different scalar is never inferred by scaling
   an earlier measurement. The target build rechecks evidence after writes;
   a changed topology then takes the existing recovery path. VF-table routes,
   absent scalars, typed points and lock tails need no retained compensation.
   Logs:
   `nvml shift: written= points= full= none= partial= raw=..` (the per-apply
   field answer to the composition question) and
   `curve targets: offsetContract=component-minus-measured-nvml-shift|full-component`,
   `nvml shift: retained same-session measurement`, and a bounded refusal with
   scalar/readback/evidence state and the first unproven curve index.
   Residual assumption, shared with typed points and locks: the VF readback
   reflects effective clocks. Residual error: thermal drift between the two
   samples, at most about one VF bin. Tests in `tests/clock_transition_tests.cpp`
   (production header; mutation-checked: removing the subtraction fails).
   Tests 6900-6923 (`tests/scalar_shift_retention_tests.cpp`) execute production
   measurement, preflight, evidence resolution and target building: repeats
   preserve zero/full/partial/negative-shift targets, typed neighbours remain
   absolute, unknown or changed scalars and topology are refused, and sparse
   requests can retain the scalar while cancelling its contribution at a
   requested stock point. Both harness build paths include this test unit.
   Log (deferral era): `curve targets: offsetContract=full-component`, with VF-table capability,
   requested/current offset, exclusion count and routing. To let a field log
   answer the open question, an apply on the separate NVML route with a live
   NVML scalar also logs `nvml composition evidence:` after the final readback:
   the first requested provenance point (VF delta + scalar) and the nearest
   untouched point below it (scalar only), each with live frequency and
   programmed VF offset (`curve_point_nvml_composition_probe()`,
   `apply_log_nvml_composition_evidence()`; tests 6880-6883). It changes no
   decision.
2. **Pre-tail and flat-tail checks.** `curve_point_apply_uses_vf_table_offset()`
   (`source/curve_point_offset_policy.h`) is true on Blackwell (and the existing
   best-guess backend). On Pascal..Ada it is false for a uniform NVML scalar,
   including one retained by a sparse curve/lock request that does not own the
   GPU-offset domain, and true for a selective (`excludeLowCount > 0`) or absent
   VF-table offset. A reset-before-apply does not clear the uniform NVML scalar
   unless the request itself owns that domain, so the route decision carries the
   current offset and exclusion state rather than treating an omitted request
   field as proof that no scalar exists. On those VF-table routes, a requested
   provenance point is judged at live frequency minus programmed VF offset plus
   its requested component, using `apply_lock_pretail_first_violation()` before
   writes and `apply_correction_monotonic_target_mhz()` after correction. Only
   on the separate non-Blackwell uniform NVML route do both checks retain the
   stored-MHz behavior for requested points, avoiding an unmeasured NVML/VF base
   derivation.
   **Pre-reset estimate (same day, follow-up).** The pre-tail check takes an
   `ApplyLockPretailProvenance` mode (`apply_lock_pretail_provenance_mode()`):
   STORED on the NVML route, LIVE_BASE for a base read after reset-to-stock,
   and AGREEMENT for a base derived from a curve that still carries another
   profile's offsets (the pre-reset precheck, and the backstop when no reset
   ran). AGREEMENT refuses a provenance point only when both its stored MHz
   and base + component exceed the lock, and reports the lower. Field case
   (Blackwell): switching from a profile with typed points 74/75 (+~475 MHz
   over stock) and a flatten lock to one with +475 MHz on points 70+ and a
   2957 MHz lock was refused every time, `preTailCi=73 target=2987
   stockBase=2512000`, while point 73 was saved over a 2397 MHz base and the
   reset two minutes earlier read stock point 75 at 2460 MHz -- so 2512 was not
   a stock base. Inferred, unverified mechanism: the driver reports an
   untouched point next to a large offset step above its own base + offset.
   "Live minus programmed" is therefore a stock base only after a reset. The
   precheck now also reads frequencies and offsets from the same moment
   (`nvapi_read_curve()` + `nvapi_read_offsets()`; it used to pair a fresh
   frequency read with the cached offset table) and logs live, programmed,
   stored and the mode on a refusal. Tests 6870-6876. `ApplyCorrectionRequest::offsetInVfTable` controls only flat-tail
   projection; offset verification and correction remain routing-independent.
3. **Boost tallies.** `apply_correction_boost_tally()` runs on the final
   readback: offset-intent points by programmed offset (within 12 MHz), typed
   points by MHz within the verify tolerance. A driver-limited offset can verify
   safely while counting unmatched: the tally reports closeness to the request.
   Logs: `selective offset: final boost` / `first unmatched`.
4. **Interactive stored-lock anchor.** With no lock MHz in the request, the
   effective VF-table route (`curve_point_apply_uses_vf_table_offset()`) resolves a
   provenance anchor from its offset over the current base
   (`curve_point_stored_lock_anchor_khz()`). The separate uniform NVML route
   keeps the requested point's stored MHz. A typed anchor keeps its stored MHz
   on both routes; an absent requested point keeps the live value. The anchor
   diagnostic logs both provenance and VF-table routing.
5. **GPU-offset range preflight.** `curve_point_gpu_offset_request_in_range()`
   is evaluated before reset-before-apply or any other hardware write. A known
   range is inclusive; an unknown range is permissive because it carries no
   evidence that the request is invalid. An out-of-range request is refused with
   no mutation, so an invalid selective request can no longer clear a live
   uniform scalar while failing later. The post-reset routing branch keeps the
   same check as defense and makes its `CurveOffsetRoutingPlan` a no-op if live
   range state changed after preflight.
6. **Pre-Blackwell uniform/selective transitions (`curve_point_plan_gpu_offset_routing()`).**
   Transitioning from a uniform NVML offset (`exclude == 0`) to a selective VF
   offset (`exclude > 0`) without `resetOcBeforeApply` sets
   `zeroPriorScalarBeforeCurveBatch = true` so `nvapi_set_gpu_offset(0)` clears
   the live NVML scalar offset before the VF curve batch runs. Transitioning from
   a selective VF offset back to a uniform NVML offset sets both
   `shouldApplyGpuOffset = true` (writes the NVML scalar offset) and
   `gpuPolicyViaCurveBatch = true` with `curveBatchGpuOffsetMHz = 0` (strips the
   prior selective VF offsets back to `0` instead of re-writing the offset into
   the VF table). `lastApplyUsedGpuOffset` stays `true` whenever the request owns
   or preserves a non-zero uniform or selective GPU offset.

Tests 6800-6829 and 6852-6861 (`tests/offset_intent_tests.cpp`) exercise the
component contract, route-specific lock projection, pre-tail/flat-tail checks,
final boost tally, pre-Blackwell uniform/selective offset routing, retained
scalar routing for sparse requests, and the hardware-free GPU-offset range
preflight. They do not simulate NVML/VF composition. Target-build and
stored-anchor cases also execute production headers in
`tests/clock_transition_tests.cpp`. The full-component assertion was observed
failing before compensation was removed; source gates require the contract,
prohibit the removed scalar helper/field, require capability wiring for all
three lock projection sites, and require the range refusal to precede reset.
Removing each route guard in an isolated header copy was rejected at 6808
(anchor), 6810 (pre-tail), and 6812 (flat-tail).

**Open hardware question.** The measured compensation above removes the need
to know the composition for provenance points, but it is not hardware-verified:
a Pascal..Ada log with `nvml shift:` and `nvml composition evidence:` lines
confirms whether the readback moves by the written offset (expected) and that
the compensated points then sit at stock + component. Passing these tests proves software decisions, not the
stability of a particular OC or undocumented driver composition.

Linux (fixed the same day): `linux_build_curve_targets()` composes the whole
offset into the curve whenever any curve point, lock or exclusion exists and
then skips the NVML write. The reset phase zeroes the NVML graphics offset, but
a no-reset partial apply could retain an earlier uniform-only offset alongside
the composed curve. To keep one offset authority,
`linux_composed_offset_must_clear_scalar()` schedules the GPU_OFFSET phase to
write 0 in that case (the apply refuses when the offset is set but no NVML
setter exists), and whenever a transaction zeroes a non-zero NVML offset
before the curve write (reset or that clear),
`linux_curve_targets_rebuild_after_scalar()` makes the CURVE phase re-read the
VF table and rebuild the targets, so typed points and the lock anchor no longer
depend on whether the readback included the old offset. Rollback is unchanged
(the snapshot restores the NVML offset and the full curve). Log:
`apply: gpu offset routing composed= nvmlOffset= ... clearStale= rebuildCurve=`
and `apply: curve targets rebuilt after NVML offset clear`. Source:
`linux_backend_apply_context.h` (split from `linux_backend_mutation.cpp`).
Tests 6830-6834 (`tests/regression_main.cpp`, mutation-checked); gates in
`tools/apply_ceiling_gates.py`. No Linux hardware run. The rebuild keeps the
transaction's shape (`linux_curve_rebuild_keeps_shape()`): the same point
count, exact write mask (including replacement cleanup), populated-point voltage
topology, composition decision and lock tail as the build the phase plan came
from (`LinuxApplyTransactionContext::plannedBuild`); a different shape is
refused and logged (`curve rebuild after NVML offset clear changed shape`)
instead of being written. The refusal names the first changed curve index and
its old/new write membership and voltage; frequency changes remain allowed.
Tests 6835-6837 and 6890-6894: equal-count point replacement, a missing requested
point, voltage changes, and changed cleanup membership are refused. The
equal-count regression failed at 6892 before the mask/topology check was added.
Last verified: 2026-10-17, hardware-free regression harness; no Linux GPU run.

## Open questions / release acceptance

- 0.26.0 release review (2026-09-17): build 202 ran clean on hardware -- 11
  applies 15:49:45..15:52:37, all `severity=success failCount=0`, 11 witness
  verdicts all HELD (7 with `loadMeaningful=1`, 100% util, 220-255 W, 55-70 C),
  7 corrections all converging on pass 1, zero fixed-point exits, zero
  SHORTFALL, zero rollbacks/wedges/dropped lines, and no `nvlddmkm` events at
  all that day. The HARD-pin applies are the direct control for the 2026-09-13
  TDR: clamp armed 15:50:08.582 -> reset-to-stock 15:50:09.624 -> curve batch
  peaking at **ci126 = 3667 MHz with `armed=1`** -> `min=2957 max=2957 ok` ->
  `clamp adopted by the final lock step`. `tail=0OK+51OFF` with
  `flattenUnmatched=51` on those applies is the deliberate raw HARD tail, not a
  failure.
- **But neither 0.26.0 fix is actually exercised by that run.** All 11 applies
  logged `reason=requested lock target` and installed the clamp, so
  `APPLY_CEILING_REASON_RESET_DROPS_CAP` never fired and no
  `PROCEEDING UNPROTECTED` line exists -- correct on Blackwell, and zero
  coverage for the UNSUPPORTED path. The Pascal claim still rests on NVML's
  documented Volta-and-newer support, not a measurement. A live GTX 10-series
  run remains useful if hardware becomes available.
- The verify-before-fixed-point reorder has its precondition on record but was
  not decisive: six applies logged `correction pass 1 convergence: ...
  unconverged=55 improved=0` while the tail sat at 2962 against a 2957 target
  (5 MHz, inside `tol=8`) and verification passed on the same pass. That is
  exactly the within-tolerance-but-not-exact shape the old ordering would have
  failed -- but it landed on pass 1, where the guard is inactive by
  construction (`correctionPass > 0`), so the old build would have passed these
  too. Needs a run that reaches pass 2.
- Not exercised on 202: an explicit Reset, a NONE (unpinned -> unpinned)
  transition, and rapid back-to-back switching under load.

- DONE 2026-09-17 on build 197: 12 applies across slots 1/2/3/4, idle and under
  a real workload (100% util, 220-255 W, 60-72 C), all `severity=success`,
  every correction converging on pass 1, ceiling HELD on every sample, no
  driver events. The 1a-1d defects above are all confirmed fixed on hardware.
  Still not exercised: a NONE (unpinned -> unpinned) transition and an explicit
  Reset under load, and rapid back-to-back switching.
- The broad executor seam, all SH-01..SH-42 lifecycle/fault scenarios and complete
  voltage/memory/power acceptance remain deferred to keep this patch targeted.
  Existing settle/retry delays were not added as fixes and do not prove safety.
- Pascal FLATTEN requests that would write a nonzero uniform scalar now stop
  before mutation; see the scalar preflight contract above. Selective VF offsets
  remain available. The absent-clamp compatibility exception is still required
  for ordinary Pascal VF operations and reset-to-stock transitions.
- Hot-applied FLATTEN/explicit points keep their offset when the GPU cools and
  can run thermal bins above the typed MHz; project rule is not to fight this.
- Opaque driver atomicity, voltage/frequency behavior, other clock-writing tools,
  device loss and inherently unstable OC remain limits. Software checks cannot
  guarantee every transient or make arbitrary user clocks stable.
