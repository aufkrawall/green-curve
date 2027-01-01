# Testing

## Comprehensive headless GPU/OS simulation suite (2027-01-01)

Source anchors: `tests/sim_gpu_profiles.h`, `tests/sim_virtual_gpu.h`,
`tests/sim_lock_oracle.h`, `tests/sim_virtual_world.h`, `tests/sim_driver_dispatch.h`
(with `sim_driver_nvapi.h`, `sim_driver_nvml.h`, `sim_driver_nvml_fans.h`),
`tests/sim_fault_scheduler.h`, `tests/sim_reference_model.h` (with
`sim_reference_verify.h`), `tests/sim_invariants.h`,
`tests/test_exit_status.h`, `tests/sim_virtual_world_tests.cpp` (`20520-20545`,
`20564-20589`),
`tests/linux_full_sim_fixture.cpp` + `tests/linux_full_sim_harness.h` +
`tests/linux_full_sim_scenarios.h` + `tests/linux_full_sim_scenarios_ext.h` (`20900-20943`, `20986-20996`, `21010-21024`),
`tests/windows_full_sim_fixture.cpp` + `tests/windows_full_sim_win32_shim.h` (with
`windows_win32_shim_{state,driver_registry,sessions,threads}.h`) +
`tests/windows_full_sim_harness.h` + `tests/windows_full_sim_scenarios_core.h` +
`tests/windows_full_sim_scenarios_sys.h` + `tests/windows_full_sim_scenarios_ext.h` (`20820-20847`) +
`tests/windows_full_sim_scenarios_s2.h` (Suite 10A-10F, `20950-20984`, `20997-21000`, `21025-21026`),
`tests/sim_differential_tests.cpp` (`20850-20899`),
`tests/stateful_sim_fuzz.h` + `tests/fuzz-corpus/stateful_sim/`,
`tests/integrated_sim_fuzz.cpp`,
`.github/workflows/ci.yml`, `.github/workflows/sim-extended.yml`,
`tools/sim_gates.py`, `tools/sim_differential_compare.py`,
`tools/sim_mutation_check.py`, `tools/security_gates.py`.

- **Unified virtual GPU/OS world (`20520-20545`, `20564-20586`):** deterministic
  integer milli-°C closed-loop thermal plant with configurable
  `excursionTempThresholdC` / `excursionSafeDutyPct` (capped by `fanMaxPct`),
  observation-window peak, excursion-time fan health snapshots, and sustained
  `>= 85 °C` / `>= 92 °C` accumulators; fan ramp inertia, sensor lag and
  quantization, frozen-sensor fault injection, TjMax thermal throttling,
  temperature-driven Boost drift (15 °C cold boot through 82 °C hot boot);
  binary-ABI NVML and NvAPI dispatch (`sim_driver_dispatch.h`, including fault
  scheduling on `nvmlDeviceGetNumFans`); deterministic fault scheduler with
  `externalPhasePtr` (wired to `g_lastApplyPhase`), `onBoundary`
  mid-transaction hook, operational `SIM_FAULT_RESET_HARDWARE` /
  `NO_PROGRESS` / `STALE` / `CONTRADICTORY` / `SILENT_NOOP`, `appliedCount` vs
  `triggeredCount`, `unsupportedFaultCount`, 192-entry ring-buffer trace, and
  watchdog depth tracking; `LockOrderOracle` with thread-local stack wired into
  Windows shims and the Linux mutex hooks plus `check_disk_io()` (self-test `20947`); and
  10 GPU profiles (unsupported/future GPUs keep default read+write). The recorded RTX 5070
  profile has 127 graphics points (`graphicsPoints`); its last table entry belongs to another
  clock domain. Use `top_point()` and `on_curve(ci)`, never `pointCount - 1`.
- **Oracles and persistent independent reference model (`20500-20516`, `20550-20563`, `22810-22814`):**
  `oracle_check_no_orphaned_manual_fan_ex()` checks every fan `0..fanCount-1`
  across all GPUs (matched by physical PCI identity) and requires truthful
  emergency/unresolved ownership, non-AUTO fault, and `activeFanMode != AUTO`
  even at 100% emergency duty. `oracle_check_thermal_safety_ex` distinguishes
  `seized` from `writeRefused`, catches historical excursions after cooldown,
  and enforces `requireFaultOnAllDead`; `oracle_check_sensor_plausibility`
  (`20512`) runs inside both harnesses. `RefDomainState` tracks persistent
  intent, retired domains, `expectedPinActive` / `expectedFlattenActive`, and
  ownership-aware excluded-prefix points (`ci >= priorState->gpuOffsetExcludeLow`),
  while `RefWalkStats` keeps acceptance statistics independent of
  `ref_model_reset()`. Verifies every populated editable VF point (not a
  3-point sample; negative control `20588`), retained `FLATTEN` ceilings even
  when a later sparse request omits `hasLock` (with quantized thermal-boost
  allowance strictly on sparse non-graphics updates; negative control `20589`),
  retained explicit absolute edits, `HARD` pin and `FLATTEN` state, untouched
  memory/power preservation gated on trusted prior hardware, full
  split-backend residual VF deltas (all signs), and full Reset-to-stock VF
  tables. `legacyGpuOffsetReplacesLockAndPoints` separates Windows legacy
  replacement from Linux legacy composition semantics. Programmed offsets are compared to
  1 MHz, only clocks to one clock step; no clock limit may stay without a hard lock
  (`20552`; Linux may keep one it names as unconfirmed); settings that name no clock leave
  every offset alone; a flat tail has to reach its clock.
- **Centralized POSIX exit normalization (`tests/test_exit_status.h`):**
  `gc_test_exit_code()` preserves `0` and `GC_TEST_EXIT_ENVIRONMENT_BLOCKED`
  (`120`) while mapping codes divisible by 256 (e.g., `20480`, `20736`) to
  nonzero `[1..119]`, wired into `regression_main.cpp`,
  `linux_full_sim_fixture.cpp`, and `windows_full_sim_fixture.cpp`.
- **Integrated Linux daemon simulator (`tests/linux_full_sim_fixture.cpp`, 10 suites):**
  proper `pl_mutex_init`/`pl_mutex_destroy` lifetime across 8x start/stop/crash/
  restart cycles (`20900-20904`), exact 3-fan emergency-handback permutations
  (`20905-20909`), distinct successful vs true failed rollback (`20910-20918`),
  3-adapter fidelity/metamorphic checks (`20919-20923`), non-resetting
  selective→uniform (`20926-20931`, random walk includes non-resetting ops),
  stale-Auto handback (`20932-20935`), post-`stop_daemon(true)` 2-fan shutdown
  (`20936-20937`), baseline unlock-after-VF (`20938-20939`),
  fault/interleaving/thermal checks (`20940-20943`), third-review Suites 8b–8f
  (`20986-20996`: shutdown `SILENT_NOOP`, cached `getNumFans`, 6-way sign
  matrix on Turing+Pascal, minimized `seed=8` post-crash exclusion, live curve
  runtime under frozen 40 °C), fourth-review Suites 8g–8k (`21010-21024`,
  plus updated `20929`: Turing/Lovelace/Blackwell `FLATTEN` + uniform scalar
  and resume, Turing pos/neg explicit `ci=32` + `0`/`+180`, post-crash unowned
  VF scalar refusal `seq=260`, post-crash unowned scalar exclusion refusal
  `seq=3810` + reset control, shutdown 1-shot `SILENT_NOOP` duty retry,
  `seq=459` emergency snapshot `FAN_MODE_FIXED` and stale `REPEATED_FAILURES`
  fault cleanup, and lost unpersisted SIGKILL pin separation), 10-scenario
  `GC_SIM_DUMP_DIFF=1` corpus, and sharded `GC_SIM_SEED_START` /
  `GC_SIM_SEED_END` / `GC_SIM_PROGRESS` `160×120` + `160×400` campaigns
  (tracking physical `safeTransitionCeilingMHz` separately from observable
  post-SIGKILL peak via `hiddenPostCrashPin` / `lostRetainedPinEvents` /
  `hiddenPinObsBoundedEvents`).
- **Integrated Windows service simulator (`tests/windows_full_sim_fixture.cpp`, 18 suites):**
  8.3 short-path normalization via `GetLongPathNameA()` and checked directory
  creation (`20803`), cold-boot overflow refusal (`20747`), PnP
  disable/re-enable/swap recovery (`20779`), Suite 9A-9F (`20820-20847`), and
  Suite 10A-10F (`tests/windows_full_sim_scenarios_s2.h`, `20950-20984`,
  `20997-21000`, `21025-21026`): emergency ownership intent retirement
  (`20950-20957`), 9-case mixed-sign VF/scalar matrix (`20958-20962`),
  stale-Auto handback (`20963-20967`), real `g_serviceLifecycleInbox` /
  `g_serviceLifecycleState` mid-transaction interleaving (`20971`),
  third- and fourth-review 10F-1..10F-4 (`20980-20984`, `21025-21026`:
  first-Apply manual fan ownership across fail-after-mutation, 1-shot
  `SILENT_NOOP` emergency duty recovery to 100%, and persistent `SILENT_NOOP`
  at 35% with retained ownership and fault; 10F-1b verified-rollback Auto
  dedup `defaultFanCalls == 3`; 10F-1c stale `REPEATED_FAILURES` fault clear;
  Pascal `-10→+66` stale selective cache; live curve runtime under frozen
  40 °C), and extended-walk regressions 10F-5..10F-8 (`20997-21000`, including
  strengthened `10F-7b` and `10F-7c` for Windows `HARD`-lock anchor release
  and `FLATTEN -> HARD` clamped-tail anchor skip, split into `GC_NOINLINE`
  sibling functions with `static SimServiceHost` in
  `windows_full_sim_fixture.cpp` so ASan stays under the 1 MB Windows stack).
  Windows random walks support `GC_SIM_SEED_START` / `GC_SIM_SEED_END` /
  `GC_SIM_PROGRESS` sharding; 4-shard `160×120` passed (`507.0s` wall-clock).
  `reset_in_process_globals()` clears
  `g_serviceFanFault` and `g_serviceFanFaultSerial` to prevent cross-seed
  bleed.
- **Cross-OS differential comparison (`tools/sim_differential_compare.py`):**
  enforces 10 `REQUIRED_SCENARIOS` (including `flatten_scalar_uniform`), 20
  `REQUIRED_FIELDS` (including `vfMin`, `vfMax`, `vfHash`, `lock`, `excl`,
  `faultKind`), strict `os=` / duplicate / malformed rejection, semantic
  `EXPECTED_COMMON` enforced on both platforms (catching shared-wrong bugs),
  exact per-platform `PLATFORM_EXPECTATIONS` for documented intentional OS
  differences, `--compare-files` for split-OS CI, and `--self-test` (9/9
  passed including 3 shared-wrong negative controls); live comparison reports
  `10/10 matched, 0 diverged`.
- **Fuzzing (`tests/stateful_sim_fuzz.h` + `tests/integrated_sim_fuzz.cpp`):**
  lightweight `stateful_sim` libFuzzer exercises `fan_emergency_handback_execute()`
  and `VfTailFloor` learning + persistence round-trip. A driver update or reboot makes the old
  handle fail, every release is watched, and temperature counts only while all fans work and
  the user did not fix them low;
  `integrated_sim_fuzz.cpp` drives real `SimServiceHost` / `SimDaemonHost`
  with 13 ops, full `RefDomainState` / reset / resume checks, independent
  `RetiredNonFanGuard` across fan-only Auto and resume, per-platform CT-01
  `memReachable` modeling (matching `gpu_backend_apply.cpp` vs
  `linux_apply_ceiling.h`), configurable `--count`/`--seed`/`--start`/`--seq`/
  `--continue`/`--max-failures`, `--replay <file>`, decoded traces + C byte
  dumps on failure, and 22 named byte-exact seeds plus 18 pinned sequences (among them: `r4_a_{turing,lovelace,blackwell}`, `r4_c_seq260`,
  `r4_d_seq3810`, `r4_f_seq459`, `r4_h_seq71`).
  Counts per campaign are in the workflows; wired into `security_gates.py`.
- **Hardened isolated mutation testing (`tools/sim_mutation_check.py`):**
  uses exact structured `extract_diag_codes()` / `classify_run()` (rejecting
  env-blocked `exit=120` and substring false kills, classifying ASan/UBSan as
  `CRASH`), abbreviated `--only=M12` resolution with unknown-ID errors,
  mandatory unmodified baselines, strict pinned `llvm-mingw` selection on
  Windows, `--self-test` (10/10, one check requires every mutation anchor to exist exactly
  once), and 168 mutations up to `M170`: `tools/sim_core_mutations.py` (`M1`-`M43`, with the
  reference-model negative controls `M33`/`M34`) and the three files named below.
- **CI workflows & source gates (`.github/workflows/ci.yml`,
  `.github/workflows/sim-extended.yml`, `tools/sim_gates.py`):**
  PR CI runs self-tests, Windows + Linux `integrated_sim_fuzz --count 64`,
  fast critical mutation subsets, and a split-OS `differential-compare` job
  consuming `DIFF_SUMMARY` artifacts. Scheduled/manual `sim-extended.yml` runs
  Linux `160×400`, 5,000-sequence fuzzing, ASan+UBSan sim, sharded 4×40×120
  Windows walks, and full mutation suites. `tools/sim_gates.py` is wired into
  `build.py --gates` and `--test`.
- **Round 5 additions (PR #25, 2026-12-29):**
  - **Targeted Round 5 regressions:** `tests/sim_virtual_world_tests.cpp`
    (`20590-20594`, Finding 8 Cases A/B + Finding 7 multi-excursion / >8
    overflow negative controls); `tests/linux_full_sim_scenarios_ext.h`
    (`21011`/`21016` zero-write assertions, `21030-21034` emergency hold,
    `21035-21039` per-domain uncertainty across resume & crash/restart,
    `21040-21044` per-point unowned excluded-prefix and selective-over-scalar
    refusals, `21045-21047` Linux handback Cases A/B and fan runtime faults);
    `tests/windows_full_sim_scenarios_s2.h` (`21050-21052`, Windows handback
    Cases A/B and fuzz `seq=62` standby power-limit restore).
  - **Integrated fuzzing & mutation expansion:** `tests/integrated_sim_fuzz.cpp`
    now carries 19 named seeds + 4 pinned fifth-review RNG sequences
    (`0xC0FFEE42` #6349/#9364, `0x5EEDCAFE` #4571/#8384), per-domain
    `RetiredNonFanGuard`, independent Windows resume expectations, Linux
    emergency-hold and uncertainty checks, `FuzzCampaignStats` coverage gates
    (`count >= 64`), and strict clean-stock-rollback-unlock handling (`rand
    1570`). Confirmed all 4 pinned fifth-review seqs were `VF_CURVE` domain
    replacement in `sim_reference_model.h`. Verified 15,000 (`0xC0FFEE42`) +
    10,000 (`0x5EEDCAFE`) Linux sequences and 2,000+ Windows sequences. Added
    `M36`-`M43` and
    multi-seed 25,000-sequence campaigns + `part3` Windows mutations to
    `.github/workflows/sim-extended.yml`.
- **Client session simulations (sixth review, PR #25, 2026-12-29):** the
  production clients themselves run, not a copy of their rules.
  - *Windows:* `tests/windows_gui_client_process.cpp` compiles `source/main.cpp`
    as the ordinary GUI and runs its `WinMain` in a second process (real window
    on a private desktop, controls, drafts, `config.ini`, mutation queue, worker,
    pipe client). `tests/windows_gui_session_sim_fixture.cpp` is the service side
    with the production pipe listener on a private name and a virtual GPU. They
    talk through `tests/windows_gui_link.h` (shared memory; the driver is
    `windows_gui_client_driver.h`). `tools/windows_gui_sim.py` builds both with
    separate objects, because the service sources depend on
    `GREEN_CURVE_SERVICE_BINARY`, and runs the 26 parts two at a time. A part number that does not exist fails.
    A part also fails when the window used a closed handle or called something outside the
    simulation (a program, the real registry or service manager).
  - *Linux:* `tests/linux_tui_session_sim_fixture.cpp` links the production TUI
    units and talks to the production daemon accept loop over a real `AF_UNIX`
    socket (`linux_sim_transport.h`, `linux_tui_client_driver.h`). The driver only
    uses controls the renderer drew: it scrolls, clicks, checks that the right field
    opened and that the field shows what was typed, and fails otherwise. What an
    action does without a screen is checked apart (`controls_on_screen()`).
  - *After a failure (seventh review), both editors:*
    `tests/client_recovery_scenarios.h` keeps a failed draft in the same editor
    (refused write, refused rollback, foreign change, no connection; then retry,
    correct, edit something else, discard) and runs generated sequences of two
    editors with failures, fan choices, suspends, lock and temperature changes. The
    expected GPU state is what the screen showed before the click. Own cases:
    `windows_gui_recovery_scenarios.h` (two windows, one change each, every setting
    compared; fan choice for an earlier failure; failed restore) and
    `linux_tui_recovery_scenarios.h` (settings lost in a resume are named, not shown as
    active and not written back by another edit; driver takes the fan back; the wording
    after a half-written Apply; a GPU without a baseline reset).
  - *Shared:* `tests/client_session_scenarios.h` asserts, after EVERY edit and
    Apply, the staged value, the request on the wire, the accepted intent and the
    GPU against `tests/client_settings_model.h`; then compares chained with fresh
    sessions. `GC_SIM_TRACE=1` prints the steps, and both fixtures take
    `[part]` (the Windows one also `[seed]`).
  - *Windows only:* request shapes, edits while a write is running, half requests,
    lost, cut and silent answers, users and sessions, suspend and
    service restart, fanless and unknown GPUs, two cards (nothing is written before one
    is chosen, and never to the neighbour), and a driver that goes away under an open
    draft and returns with another card in front.
  - `tests/profile_format_scenarios.h` sends every kind of slot value through the
    production writer and reader four times on both systems. The first read has to
    equal what was asked for; later rounds must not change the file.
- **What each check executes.** *Production code:* clients, transport, service or
  daemon, backends, profile files. *Production policies on their own:*
  `tests/client_contract_tests.cpp` (`17300-17360`) and the other pure tests.
  *Test-only models:* `sim_reference_model.h`, `integrated_fuzz_model.h`,
  `client_settings_model.h`, `stateful_sim_fuzz.h`. *Virtual:* GPU, driver, clocks,
  temperature, power states, registry, service manager, session list. Physical
  cards, real suspend and driver updates are not covered by any of them.
- **Recovery matrices:** `tests/linux_recovery_scenarios.h` (`21300-21499`) and
  `tests/windows_recovery_scenarios.h` (suite 11, `17400-17493`) send every scope
  with and without a fan during an emergency hold and restart the service with a
  driver that still refuses Auto, then accepts it. Suite 11 also pins that an
  owned GPU offset survives a suspend, an outside reset and a lock-only baseline
  reset, for all five generations and all scopes; that a fan choice answers one
  failure only (`17440-17443`, Linux `21450-21453`); that a request built on
  changed settings writes nothing (`17450-17454`); offset, curve and lock in every
  order with a warmer or colder wake and what may follow a refused restore
  (`17460-17472`); a driver that takes a held fan back (`17480-17485`, Linux
  `21440-21449`); and two overlapping requests with different hold decisions
  (`17490-17493`).
- **Fuzz model (`tests/integrated_fuzz_model.h`):** what may be unconfirmed is
  derived from what the fuzzer did (a fault that fired, a crash, a suspend), never
  from the service's own opinion. After every operation `check_reported_state()`
  requires, setting by setting, that a value the service does not call missing is
  on the GPU, clock pin included, and that it calls nothing missing that was not
  disturbed (`22800-22808`). There is no blanket exemption for an uncertain state. A
  baseline-reset control runs before every campaign, with a deliberately wrong
  model and a deliberately stale GPU. `--extended` adds scoped, whole-profile,
  impossible and (Windows) crash operations; the default byte format is unchanged
  so recorded sequences replay. A campaign fails when a GPU generation, operation,
  offset sign or shape, lock kind, fan mode, scope, fault, hold or partial repair
  was not reached often enough. Pinned: nine exact sequences of `0xC0FFEE42`,
  `0x5EEDCAFE` and `0x0D15EA5E`, plus the minimized `r6_turing_lock_keeps_offset`, `r7_ampere_cold_hard_lock` and
  `r7_ampere_cold_selective`.
- **Client mutations (`tools/sim_client_mutations.py`, `M44`-`M78`, `M153`-`M162`):** small errors
  in the production clients (one offset value, a moved lock, one hysteresis value,
  a dormant fan in the request, a lost newer draft, an answer to an older failure,
  an ignored revision, a control that is not drawn) must fail the named session
  part; service and daemon defects must fail their recovery codes. Suites
  `win_gui` and `linux_tui` build the whole client. `sim-extended.yml` runs them in
  shards, together with eight bounded Windows fuzz shards.
- **Two-GPU campaign (`tests/wide_sim_fuzz.h`, `integrated_sim_fuzz --wide`, 2026-12-31):**
  generated sequences over two cards: offsets, own curve points, locks, memory, power,
  fan, every scope, a fault at any write (fails before, fails after it took effect, or
  vanishes), suspend, service death, reboot, driver update used before the restart, an
  outdated editor and (Windows) another user. It judges every step: the other card is
  untouched, what is reported is on the GPU, no single voltage point runs above both
  settings (`TransientPointCheck`, `20516`), own points hold (`22306`), and Reset ends at
  stock (`22301-22304`). Coverage floors fail a campaign that did not reach an operation
  or fault often enough. A failing input is shrunk and printed as bytes; `--seq N`
  repeats one, `--wide --replay <file>` the shortened bytes. Known limit: offsets a failed Apply left on idle low points are owned by
  nobody until the next Reset or full profile.
- **Recorded inputs (`tests/wide_sim_corpus.h`):** shortened campaign inputs that once failed;
  every campaign and the default fuzz run replay them first. Add new ones there.
- **Fixed sequences from the campaign**, for both services: `tests/sim_failed_write_scenarios.h`
  (`22120-22125`), `tests/sim_left_out_scenarios.h` (`22130-22145`: points a new setting
  leaves out, the way between two settings, a change that fails half way, a lost write, a
  driver that rounds offsets) and
  `tests/sim_quirk_matrix.h` (`22100-22106`: driver peculiarities times operations, judged right
  at the answer and 1.5 s later; a slow offset excuses offsets, nothing else).
  Linux only: `21427-21429` and `21480-21490` in `linux_recovery_scenarios.h` (fan curve
  after an incomplete resume; double, early and interrupted wake-ups).
- **Service loops (`tests/windows_service_loop_scenarios.h`):** the production main, fan and
  lifecycle passes run on virtual time (`main_service_host_passes.h`).
- **Data races:** `python tools/sim_build.py --sanitize=thread linux_race_fixture` runs the
  daemon's real threads (`FreeRunning` in `linux_full_sim_harness.h`). Linux only. Only one CPU count
  shows some races: repeat it pinned to two or three cores (`taskset`).
- **Coverage:** `python tools/sim_build.py --coverage` lists line coverage per write-path file
  and the functions no simulation runs. A list to read, not a gate.
- **Fans given back and held:** `tests/linux_fan_handback_scenarios.h` (suite 9, `22500-22519`)
  and `tests/windows_fan_hold_scenarios.h` (suite 17, `22600-22622`).
- **Offset rises (`tests/sim_offset_rise_scenarios.h`, `22700-22716`):** raised points under a
  negative offset leave in every way there is, also with an unreadable curve, in a rollback, for
  a named control and without a clock limit control; own points wait for their write, and a
  clock limit that a failed change leaves is named; a clock out of reach is refused without a
  write, one within reach is not. VF reads can be failed like writes.
- **What another program changes after the last reading:** `SimServiceHost::beforeRequest` runs
  between the reading a client bases an Apply on and that Apply. Anything earlier is hidden,
  because every snapshot reads the card again.
- **The extended fuzz format has its own operations** (`--extended`: scopes, impossible
  requests, restarts). A change to an Apply needs it on both systems with several seeds; the
  default format does not reach them.
- **Mutations `M79`-`M121` (`tools/sim_extended_mutations.py`):** one per defect found this way;
  from `M122` on in `tools/sim_safety_mutations.py`. A new Windows id has to be named in a
  shard of `sim-extended.yml`.
- **Both service simulations take `--suites=a-b`**; `tools/sim_build.py` lists the parts, and the
  mutation tool runs them side by side.
- **Two accounts against the installed daemon:** `tools/linux_package_container_inner.sh`
  starts the packaged daemon and asserts socket mode, a served group member, a refused
  outsider and private state files on every packaged distribution.
- **What only hardware can show:** [hardware-checks.md](hardware-checks.md).
- **Verification limits:** all hardware, driver, thermal, power-state, WTS,
  and registry interactions remain software simulations; physical GPUs, live
  SCM/systemd lifecycle transitions, and real driver upgrades remain separately
  verified.

## Comprehensive audit regression coverage (2026-12-26)

- **Windows pipe listener startup and end (`tests/windows_pipe_listener_cases.h`, Case 8 of `tests/windows_pipe_regression.cpp`, `740-752`):** runs the production listener. On a name another server holds, startup fails with `ERROR_ACCESS_DENIED`, no second worker was started, and the foreign pipe still has one instance; on a free name every worker is up before readiness. A main-thread wake for a superseded restart leaves the same threads serving; the stop event ends them.
- **Windows restart request, supersession and helper preparation (`tests/service_restart_coordination_tests.cpp`, `15170-15184`, Windows only):** real events and threads. A withdrawn restart never ends a worker, a wake is never lost or repeated, an SCM stop or dead worker outranks a restart, and a waiter that meets a preparation in flight continues only once its helper exists. `tools/service_restart_gates.py` pins which event the service raises where.
- **Updater settings under two writers (`tests/update_settings_order_tests.cpp`, `15190-15195`, Windows only):** drives the production save and load with a competing save at the point where the first is about to enter the config lock; the raised version mark survives, and no file read happens under the state lock.
- **Config account-lock alias sequencing (`tests/config_lock_scope_tests.cpp`, `15120`, Windows only):** verifies a same-thread `ConfigLockWaiter` and a second account-lock acquisition do not collide on private namespace aliases.
- **Service session-note disk state and lifecycle inbox cancellation (`tests/service_boot_session_tests.cpp`, `14990-14992`, both harnesses):** pins `UNKNOWN_OR_FOREIGN` disk state for corrupt/unreadable/other-boot session notes, `service_session_note_action_for_disk()` overwrite/retry semantics, and `service_lifecycle_inbox_cancel_automatic_work()` preserving PnP, suspend/resume, and logoff events.
- **Windows fan hysteresis across 15 s re-verify (`tests/fan_intent_tests.cpp`, `12770-12772`, both harnesses):** pins `fan_curve_windows_tick_target()` holding duty and anchor temperature across timed re-verify ticks while hysteresis blocks a drop and allowing movement once temperature falls past hysteresis or rises. Source gate in `build.py` pins `fan_curve_windows_tick_target(` and `g_app.fanCurveLastAppliedTempC = nextAppliedTempC;`.
- **SYS/VIDEO control-state merge (`tests/xbar_read_log_tests.cpp`, `7740-7742`, both harnesses):** pins `control_state_has_any_domain()` and `control_state_merge_update()` preserving `hasSysClkOffset`, `hasVideoClkOffset`, and independent readback validity. Source gate in `tools/readback_gates.py` pins delegation into `control_state_merge_policy.h`.
- **INI section merge trailing-newline preservation (`tests/review_followup_tests.cpp`, `6287-6289`, both harnesses):** pins `config_sections_merge_text()` inserting `\r\n` when preserved INI content lacks a trailing newline, replacing existing sections cleanly, and handling empty inputs. Source gate in `build.py` pins `config_sections_merge_text(` in `main_secure_write.cpp` and `config_section_header_matches_ascii` in `config_sections_merge.h`.
- **Linux record after a failed rollback (`tests/linux_daemon_commit_rollback_tests.cpp`, `15084`, `15140-15153`; `tests/linux_restore_role_tests.cpp`, `15139`; Linux harness):** the fixture keeps the state file as the next start would find it. For Apply and Reset, with and without a failing UNCERTAIN store, no ACTIVE record is published after the rollback failed and `linux_daemon_boot_action()` does not replay; a rollback that succeeded still restores the committed record. The last record written alone does not show this.
- **Linux fan-ownership in-flight store lockout and attempt reset (`tests/linux_fan_ownership_tests.cpp`, `14234-14235`, both harnesses):** proves failure to store the in-flight handback marker latches `HANDBACK_INCOMPLETE` and successful return syncs `ctl.fanOwnershipRecord.handbackAttempts = 0`.
- **Linux global clock-offset readback verification (`tests/linux_clock_offset_tests.cpp`, `9209`, both harnesses):** pins `setGpcClkVfOffset` verification against `CLOCK_OFFSET_SURFACE_GLOBAL`.
- **Linux operation-record exact-size load (`tests/linux_daemon_state_regression.cpp`, `39`, Linux fixture):** verifies `linux_daemon_operation_load()` accepts exact-size records and rejects files with trailing bytes.
- **Linux crash descriptor lifetime (`tests/linux_crash_report_regression.cpp`, Linux fixture, with the production `linux_debug_log.cpp`):** a descriptor number read before the log closed, as a concurrent handler holds it, reaches no unrelated file afterwards, the reopened log and the fresh file after a rotation; a second thread writes through it across 200 close/reopen cycles.
- **Linux TUI input (`tests/tui_mini_view_tests.cpp`, `14883-14888`, `15160-15163` both harnesses, `15164-15166` Linux):** every malformed, truncated or oversized sequence is run to exhaustion in several read sizes and yields no key press; the end of input and a dead descriptor stop the loop through the production read; fan-curve temperature bounds and the 2-point minimum.
- **Linux setup transaction (`tools/linux_setup_tests.py`; state fixture `12`, `40-46`):** on Linux the shipped script runs in a sandbox (only its path constants are redirected). A busy lock refuses install and uninstall with nothing started, the lock is held through the last cleanup command, exit 75 from the binary cleans up nothing, and any other failure still removes all three units. Needs `bash` and `flock`.
- **Fixture hygiene (`tests/fan_handback_runtime_tests.cpp`):** RAII-initializes `g_appLock` before `run_reset_handoff_cases()` so `service_reset_retain_owned_fan()` locks a valid `CRITICAL_SECTION`.
- **Rule for these areas:** a new case must fail against the code it corrects. A test that calls the Win32 or POSIX primitive itself, or that looks for a command in a source file, passes with the fault still in place.
- **Execution (2026-12-26):** `python build.py --test`, `python build.py --test --asan`, `python build.py --tidy` (0 new findings), and under WSL the setup-script sandbox, all four Linux fixtures and the Linux harness all exited `0`. Hardware GPU, live SCM service, and live installer/systemd runs remain software-verified only.

## Linux cross-boot pause (2026-12-24)

- **A record an older build ran past (`tests/linux_boot_end_tests.cpp`, `15120-15125`, both harnesses):** the record keeps the boot the guard named and refuses an unterminated one (`15120`); only a guard naming a third boot supersedes an APPLIED record, never the recorded boot, the guard the recording daemon found, an empty or null id, an unidentified or RELEASED record (`15121`); the start over such a record arms, releases or pauses like an absent one, while a real crash, no guard and an unknown own boot still pause (`15122`), and the same boot stays the same boot (`15123`); the production hook leaves a record of its own boot either way (`15124`) and still pauses without the evidence (`15125`). The rollback half: the plan retires the unit and record only after a restart and only when the previous build had no boot-end unit (`tests/regression_main.cpp` `1276-1279`), `had_previous()` (fixture `14`), and the record's removal, also when already gone or not removable (fixture `38`). Mutation-checked: never superseding or ignoring the recorder's guard fails `15121`, ignoring an unknown own boot `15122`, not releasing or not keeping the guard's boot in the start hook `15124`.
- **`tests/linux_boot_end_tests.cpp` (`15040-15079`, `15084-15097`, both harnesses):** the boot-end record (`linux_boot_end_policy.h`): validity, checksum, every refused state/version/magic and an unterminated id, truncation (`15040-15045`); the start decision: absent (nothing, armed with active settings, paused on an older guard's unclean-boot evidence, which wins), history ignored when a record exists, unreadable or damaged (pauses), same boot (adopts; a same-boot SHUTDOWN re-arms), another boot APPLIED (pauses) or SHUTDOWN/RELEASED (never), unknown boot ids and prefixes (`15046-15051`); the older guard's evidence before and after the adopt (`15085`); the planners: APPLIED once per process, the shutdown plan's every outcome (only this boot's APPLIED becomes SHUTDOWN; another boot's or an unidentified one is kept), RELEASED, the arm once and never over APPLIED (`15052-15057`, `15084`); whole boots over a pure disk with the shutdown unit as its own process: normal reboots and in-boot restarts never pause, the unclean end pauses once, Reset before the end, a restart after the unit recorded SHUTDOWN that writes (`15058-15061`), a manual daemon stop keeps APPLIED and a reboot after it with no daemon still records the end (`15086`), the unit stopped mid-boot is re-armed (`15087`), an upgrade's first start inside the old boot and after an unclean one, a first install (`15088-15090`); the lockout reason, the refused boot replay, the TUI's neutral notice and the `--status` name (`15062-15064`). `15065-15079` and `15091-15097` run the production hooks (`linux_boot_end_runtime.h`) over fixture I/O: the daemon has no stop hook and the unit records the end, the lockout is stored before the record is consumed, a failed guard store keeps the evidence and the shutdown keeps it too, the first lockout cause wins, a failed pre-write store refuses the write, Reset release, same-boot crash restart, unreadable record and unknown boot ids (the shutdown cannot claim an unidentified record, so it pauses again), the arm at an upgrade's first start, a failed arm, the same-boot SHUTDOWN arm, the guard-evidence pause and its record, the presence query only for an absent record, a manual stop then a hang. Mutation-checked (2026-12-24, second pass): no same-boot re-arm fails `15048`, always arming fails `15046`, ignoring the guard evidence fails `15046`, the shutdown claiming another boot's record fails `15055`, guard evidence without attempts fails `15085`, asking presence for an existing record fails `15096`, the start not storing its arm fails `15091`.
- **`tests/linux_daemon_commit_rollback_tests.cpp` (`15080-15083`, Linux harness):** the request handler over fixture I/O: an explicit Apply stores APPLIED before its hardware write, the resume restore after it does not rewrite the record, a committed Reset stores RELEASED, a record that cannot be stored refuses the Apply with nothing written. Stubs the presence check (no active record) and the shutdown verb, which never runs in the daemon.
- **`tests/linux_daemon_state_regression.cpp` (`25-38`, Linux fixture):** the instance lock reports `EWOULDBLOCK` in `errno` when refused (`25`); the record through the real private store: absent, round trip at 0600, refusal to store an invalid record, rejection of a group-readable and of a damaged file (`26-31`); the shutdown verb over the real lock and store: no record (`32`), nothing recorded while a daemon holds the lock (`33`), this boot's APPLIED recorded as SHUTDOWN at 0600 and the lock released (`34`), nothing applied and another boot's record kept byte for byte (`35`), an unreadable record kept (`36`), the presence helper for present, absent and undecidable paths (`37`). Cross-linked on Windows, executed only on Linux/WSL.
- **Source gate (`check_boot_end_record()` in `tools/linux_gates.py`):** fail-closed decision, the shutdown plan's scope, the arm and guard-evidence arms in the policy; the guard evidence is read before the adopt; the store shard is included, never compiled alone, and reads only root's private single-link file of the exact size; the start check runs after the guard load and before the boot policy, arms before it can pause, and persists the lockout before consuming the record; every daemon `linux_backend_apply()` has a boot-end pre-write hook (counted), Apply's precedes PREPARED; only a committed Reset releases; nothing in the daemon's sources marks the end except the one verb call in `linux_boot_end_shutdown_main()` (counted); the verb judges the record only under the instance lock and tells a busy lock from a failed one; the generated and packaged boot-end units carry every ordering directive and no `ExecStart=`/`[Install]`/`WantedBy=`/`Restart=`; both daemon units `Requires=`/`After=` it; install verifies, remove and the package scriptlet stop it after the daemon; both PKGBUILDs, the deb/rpm payload and both package checks ship it.

## Windows service locks and pipe ACL (2026-12-24)

- **Config transaction lock (`tests/config_lock_scope_tests.cpp`, `15100-15113` Windows only, `15114-15118` both harnesses):** an ordinary transaction and a peer handle reach the account lock (`15100`); its DACL is protected and names only the account and LocalSystem, with a medium label (`15101`); a held account lock makes a transaction fail at its bound and leaves `g_configLock` free (`15102`); the service's account path waits before `g_configLock`, so a thread inside an ordinary transaction does not block it (`15103`), its cancel event ends the wait (`15104`), it is refused inside a transaction (`15105`), and a token whose user SID is deny-only gets nothing (`15106`); take/nest/release twice (`15107`); an unelevated account cannot create the machine lock's namespace (`15108`, skipped elevated); null arguments (`15109`); the machine lock's descriptor grants exactly Administrators and LocalSystem (named itself, not only through Administrators) behind a protected DACL with a high label, and a LocalSystem-owned object with it passes the trust check (`15110`); a timed-out account wait hands out a waiter on the busy lock, which is signalled only once the lock is free and can be released and closed (`15111-15113`); a multi-read record is one version of its file, read again when it was replaced, given up when it keeps changing, and a refused read stays refused (`15114-15116`); where each process keeps its GPU records and when the service reads the one in the user's file (`15117-15118`). Accepting a mixed read fails `15114`, a service that keeps its record in the user's file `15117`. Mutation-checked: waiting under `g_configLock` fails `15103`, ignoring the cancel event `15104`, dropping the in-transaction refusal `15105`, dropping the explicit LocalSystem grant `15110`. Gates: `build.py` (no shared config lock name, both boundaries, medium label, refusal-before-wait, no `INFINITE` in `config_utils.cpp`) and `_check_service_private_locks()` (logon transaction order, stop-interruptible wait, startup preparation).

- **End of a refused connection (`tests/windows_pipe_refusal_cases.h`, Case 9 of
  `tests/windows_pipe_regression.cpp`, `760-766`; cost `22219`):** the client whose request was
  never read still receives the refusal, and a peer that does not close gives the worker
  free after the short refusal budget.
- **Pipe ACL (`tests/windows_pipe_regression.cpp`, exit codes `740-746`):** a pipe made with the production `SERVICE_PIPE_SDDL` carries exactly the client grant for Authenticated Users and no instance right outside SYSTEM/Administrators (`741`); an ordinary account can neither add a server instance (`742`) nor open with `GENERIC_WRITE` (`743`), both skipped when the run is elevated or SYSTEM; `SERVICE_PIPE_CLIENT_ACCESS` connects, sets message mode and round-trips a message (`744-746`). With the previous `GRGW` ACL the case fails `741`, and the account could add an instance.

- **`tests/service_private_lock_tests.cpp` (`15010-15020`, Windows only):** a namespace bound to LocalSystem is refused to the test account (`15010`, the premise of the design); the trust policy over synthesized descriptors: owner and every allow ACE must be the boundary SID, LocalSystem or Administrators, a deny ACE is accepted, a null DACL, Users, Everyone or Authenticated Users is not (`15011`). Against a namespace bound to the test account's own SID: the first acquisition creates namespace and lock with a protected single-ACE DACL (`15012`); a second view of the same boundary opens the namespace and names the same lock (`15013`); same-thread re-entry (`15014`); an abandoned lock is held and reported (`15015`); an object naming another trustee is refused before any wait (`15016`); a same-named `Global\` object, held, does not block it (`15017`); `INFINITE`, path-shaped or empty names and a null out-handle are refused (`15018`); status names (`15019`); a set cancel event ends a wait on a held lock and `INFINITE` is refused by the wait (`15020`). Waits meant to fail use a zero bound; holder threads report through events. Mutation-checked: skipping the trust check fails `15016`, accepting `INFINITE` fails `15018`.
- **Source gate (`_check_service_private_locks()` in `tools/crash_artifacts.py`):** the LocalSystem boundary, the protected DACL, the `INFINITE` refusal and trust-before-wait order in the header; both service lock helpers go through `service_acquire_private_lock()` and never open or wait directly; no other `Global\`/`Local\` object literal in `source/` beyond the config lock and the GUI's per-session single-instance objects.

## Windows boot identity and the other-boot pause (2026-12-24)

- **Session note (`tests/service_boot_session_tests.cpp`, `14986-14989`):** the 32-byte record round-trips and refuses other sizes, magics, versions, notes and untagged boots; it speaks only about its own boot; a shutdown outranks a suspend; a note is stored only while a marker is outstanding and removed otherwise. `14976-14979` take the note as a third input: it withholds the pause, nothing else. Mutation-checked: ignoring the note or its boot fails `14986`, noting without a marker `14987`. Gate `_check_session_note()` (`tools/crash_artifacts.py`): the suspend note is written in the control handler, only `SERVICE_CONTROL_SHUTDOWN` sets the shutdown note, the service thread stores it before anything that can wait, and a hardware write removes it.
- **`tests/service_boot_session_tests.cpp` (`14960-14985`):** the token (tag + 96 random bits; zero bits or an untagged BootIdentifier-shaped value is no token, `14960-14961`), its class string in both widths and case (`14962`) and every refused form (`14963`); the create-or-reuse protocol over a fake shared store: fresh session creates key 0 (`14964`), later processes reuse the first token (`14965`), class-less or garbage keys are skipped, left alone and converged on (`14966-14967`), all keys unusable (`14968`), a registry failure stops at once (`14969`), a store claiming "created" for a foreign token (`14970`), an invalid candidate never reaches the store (`14971`), names (`14972`); the handback plan over tokens (`14973`) and the pause rule (`14976-14979`, including the legacy marker the first start after upgrading may find). Windows-only native cases against real volatile keys under a throwaway HKCU key, removed at the end: create with class (`14980`), the class is ignored for an existing key (`14981`), the key is volatile (`ERROR_CHILD_MUST_BE_VOLATILE`, `14982`), an imported class-less key is skipped and converged past (`14983`), a registry refusal names its step (`14984`), key names (`14985`). Mutation-checked: returning on a malformed key fails `14966`, ignoring the token flag fails `14977`, accepting untagged identities fails `14960`.
- **Source gate (`_check_boot_session_wiring()` in `tools/crash_artifacts.py`):** no BootIdentifier query left; the resolution goes through the tested protocol under HKLM and hands out only tagged tokens; the parent is created non-volatile before the volatile key; the startup handback decision pauses before it discards. `_check_runtime_lock_bookkeeping()` (same file): rejected acquisitions after poison never touch the lock owner's bookkeeping, and the abandoned path clears it before `ReleaseMutex`.

## Windows service runtime lock holder (2026-12-24)

- **`tests/service_runtime_lock_holder_tests.cpp` (`14940-14952`):** the holder record behind the service's busy-lock and watchdog lines (`service_runtime_lock_holder.h`). Empty record reads `none` (`14940`); a published holder reads back whole as `fan pulse tid=5232 for 1950 ms` (`14941`); a read during a write is `changing hands` and is trusted again after it (`14942`); release clears, a new owner replaces every field (`14943-14944`); a stamp newer than the reader's clock or zero is `0 ms` (`14945`); an unnamed thread keeps its id (`14946`); the 2026-12-24 telemetry miss formats exactly, with no recovery/reapply wording (`14947`); a holder released after the timeout and a read meeting a write (`14948-14949`); defaults, truncation and short buffers (`14950`, `14952`); every pipe command's holder name (`14951`). Mutation-checked: dropping the odd-sequence test fails `14942`, restoring the old busy wording fails `14947`.
- **Source gate (`check_runtime_lock_holder()` in `tools/log_gates.py`):** no "recovery reapply in progress" in the state-read shard and one shared busy formatter (snapshot, telemetry and capture reads all go through `service_state_read_lock_runtime()`); the outermost acquisition publishes and the final release clears before `ReleaseMutex`; all three acquisition paths (blocking, timed, the fan worker's cancellable one) record through `service_runtime_lock_note_acquired()`; the fan, lifecycle, pipe, update and main threads name themselves; pipe requests name their command; the three watchdog lines print the holder.

## Linux TUI slot selection, Save question and mini view (2026-12-11)

- **`tests/profile_slot_switch_tests.cpp` (`14550-14569`, `14830-14839`, `14854-14855`):** stepping a slot changes neither the draft nor the slot it came from and asks nothing (`14830-14833`), the editor's slot survives Apply and ends with a rewrite or Reset (`14834-14838`), `L LOAD` and `G APPLY` are on the footer at every size and tab (`14839`), and the key hint neither overlaps the status nor is cut (`14854-14855`).
- **`tests/tui_profile_save_tests.cpp` (`14840-14853`):** when a Save asks, that it writes the frozen slot and record, and that only a decline counts before the dialog is visible.
- **`tests/tui_mini_view_tests.cpp` (`14860-14882`):** the mini view's exact control set from 40x8 to just below 72x24, state labels, status wrapping (words, unbroken text, multi-byte glyphs), its dialogs, and the input filter below 40x8.

## Measured flatten-tail depth and lock clock window (2026-12-08)

- **`tests/vf_tail_floor_tests.cpp` (`14630-14689`):** an RTX 5070 fixture with the 2026-12-08 readback (stock 1162 MHz at 800 mV ci 56, 2205 at 875 mV ci 68, 2452 at 920 mV ci 75, 3187 at 1240 mV ci 126; tail landed 1005 MHz below stock). `14630-14636` measurement (median depth, plateau-collapsed and not-written points excluded, full depth not a limit, < 3 samples and non-negative writes measure nothing); `14640-14649` record update/identity/clear, `vf_tail_floor_effective_khz()` never deeper than the range, exact config round trip and twelve rejected config values; `14650-14656` the v41 record (size/offset, publish/withhold/adopt, tampered records void, protocol 41); `14660-14675` planner: `14660` the old verdict (representable, 687 MHz bound) without the depth, `14661-14667` with it (proven tail refusal, empty window 2182 > 2162 MHz, exact user text with no kHz, fits the 512-byte response with the recovery sentence, Pin offer, 1230 MHz refused the same way), `14668-14671` 825 mV window 2182..2509 MHz, offer 2197 MHz or a pin, 2197 MHz representable, `14672-14675` unmeasured "up to" text, HARD anchor-only window, no offer beside another proven constraint; `14680-14685` the hover window equals the planner's and its exact texts; `14686-14689` the post-write mismatch text (driver-limited tail point, no-baseline "base" wording, plain miss, above maximum). `14740-14756` stock-drift headroom (the 2026-12-08 log: 825 mV at stock 1507 MHz; refusal offers 2492, not the 2507 MHz top; 2507 MHz is representable but flagged as the top edge with exact dialog text, 2492/2493 boundary; low edge 8 MHz above the measured 2182 MHz tail bound; no low edge from an unmeasured bound; no edge offer over a shaped estimate; HARD pin at 2500 MHz fits but does not hold, 2400 MHz holds; a 2182..2190 MHz window too narrow for any offer, the nearer limit counts, hover text agrees; the refusal still fits the 512-byte response); `14757-14759` the post-write text when a limit-carrying point's stock moved (fell 1507 -> 1497 at the maximum, no-baseline fallback, mirror at the minimum). `14760-14777` typed points beyond the range (the 2026-12-08 820 mV case: 2600 MHz flat tail with 2540/2570 MHz typed at 810/815 mV; every point recorded with reach and hold, exact message naming both instead of "1 further constraint", 128-byte caller reserve kept, one offer moving the lock to 2410 and the points to 2230/2320 MHz that re-plans representable, the same under a +150 MHz global offset excluding the first 50 points, a single point leading with its own limit, several points listed, a re-plan that withdraws a lock move under a typed in-range point, no offer for a captured point or more than 8 points, none over a shaped estimate, a short buffer counting the further issue, and the target builder's own point refusal naming the clock that holds). `14780-14797` offers over a curve that carries offsets (`tests/curve_plan_estimate_tests.cpp`: the 820 mV fixture after an earlier 2410 MHz flat tail; the aligned stock snapshot restores every base, the shaped plan offers nothing, the stock-estimate plan names the same failures as estimated with 45 MHz headroom and offers 2380 MHz plus 2200/2290 MHz that re-plan clean; only clear misses (2440 MHz is not, 2460 MHz is; a borderline point blocks the offer), a clock the estimate accepts and a typed point above the lock get none; no snapshot (guessed tail at ci 60), a separate clock offset and an unshaped curve give no estimate; the hover text names the estimate and fits its buffer; a 512-byte buffer counts the further issue and keeps the estimate sentence whole). `14800-14804` (`tests/vf_tail_floor_tests.cpp`) pin `vf_tail_floor_should_load_from_config()` across unloaded, cached, switched, adopted, and empty config paths; `14805-14809` (`tests/curve_plan_estimate_tests.cpp`) pin Pin offers over `STOCK_ESTIMATE` when no flat-tail clock holds and the 45 MHz `pinHolds` margin; `14810-14815` (`tests/curve_plan_estimate_tests.cpp`) pin `curve_plan_post_refusal_format_prompt()` button layouts, verbatim service outcome preservation, and estimate notes; `14816-14819` (`tests/vf_tail_floor_tests.cpp`) pin non-negative tail-floor preservation, wire-aligned disk parsing, non-negative mismatch wording, and zero `tailLowerBoundHz` window display; `14820-14824` (`tests/curve_plan_estimate_tests.cpp`) pin `curve_plan_post_refusal_lock_matches()`, interpolated tooltip wording, and lockless point-only offers; `14626` (`tests/tui_sensor_strip_tests.cpp`) pins `live_sensor_readout_from_fields()` parity; `14731` (`tests/tui_loaded_slot_tests.cpp`) pins symmetric profile normalization in `tui_loaded_slot_matches_active()`. Source gates in `tools/ui_gates.py` pin startup + unconditional pipe tail-floor loading, `g_appLock` synchronization for tail-floor and live-sensor updates, scalar-baseline measurement skipping, zero-alloc live-sensor readout, modal re-validation/bounds checks, and post-refusal draft matching/prompt wiring.
- Updated expectations: `tests/curve_plan_tests.cpp` `7849`, `12482`, `12491`, `12494` and `tests/curve_prefix_repair_tests.cpp` `7930` follow the new window and tail wording; protocol/size pins moved to v41 (`6770`, `81`, `4521`, `tools/linux_gates.py`, `tools/persistence_gates.py`, `build.py`).

## Linux daemon per-request log summaries (2026-12-01)

- **`tests/linux_repeat_log_tests.cpp` (`14900-14921`):** the peer-connection table (`linux_daemon_peer_log.h`): first connection logs in full (`14900`), a 1 Hz poll is silent and closes with one `steady n=600 windowS=600 gapMs=1000..1000` summary (`14901-14902`), interleaved peers keep separate windows (`14903`), idle retirement reports the final count and re-logs the next connection (`14904-14906`), a full table evicts the least recently seen peer with its count (`14907`), uid/gid are part of the key (`14908`), shutdown flushes everything (`14909`), a backwards clock neither retires nor summarizes (`14910`), and no table keeps the per-connection line (`14911`). The re-selection tracker (`linux_backend_reselect_log.h`): routine re-selection logs once and summarizes repeats (`14912-14914`), a live-UUID readability change flushes and logs (`14915`), stored-UUID restores log every time without touching the routine window (`14916-14917`), a fresh binding re-logs and an invalidated tracker flushes its count first (`14918`), no sink is inert (`14919`), and clearing a binding reports its pending count once (`14920`) and stays silent when none is pending (`14921`).
- **Source gate (`tools/linux_gates.py`, `check_debug_log()`):** requires the trackers in `log_peer()`, the accept loop (observe, watchdog sweep, shutdown flush) and the `linux_backend_select_target()` fast path plus the flush in `linux_backend_shutdown()`, and forbids the old unthrottled `dlog`/`lb_log` lines.

## Capture flatten recognition over stock level tops and uniform offsets (2026-11-28)

- **`tests/profile_capture_proposals_tests.cpp` (`9716-9719`):** covers a 127-point Blackwell-shaped curve whose top two voltage points share the same stock frequency: stock (`0` offset) reports `"Stock curve (no changes)"` and `"No separate offset (stock)"` with no flatten proposal (`9716`), `+100 MHz` uniform VF offset reports `"+100 MHz on all 127 points"` with `Core clock` reporting `"No separate offset (included in Curve)"` (disabled) and `PROFILE_CAPTURE_EXACT` saving all writable points at `+100 MHz` (`9717`), selective `+100 MHz` reports `"+100 MHz on 82 points"` (`9718`), and a real programmed flatten at `ci=124` with differing tail offsets remains recognized (`9719`). `9712` was updated to carry negative tail offsets so its 128-point flatten models an actual programmed tail.
- **`tests/vf_live_offset_tests.cpp` (`12475`) & `tests/gpu_selection_sync_tests.cpp` (`7107`):** pin `vf_live_offset_owned_lock_ci(0, 0, 0) == -1` over a `+100 MHz` uniform offset and verify fresh `AppData{}` initializes `lockedVi`/`lockedCi`/`appliedLockVi`/`appliedLockCi`/`observedLockCi` to `-1` (`guiLockTracksAnchor == true`).
- **Source gate (`tools/ui_gates.py`):** `check_observed_editor_lock()` requires `vf_recognize_programmed_flat_tail(` and forbids `vf_recognize_flat_tail(` in `source/profile_capture_proposals.h` and `source/gpu_backend.cpp`; `check_live_offset_excludes_programmed_flat_tail()` requires `int lockedCi = -1;` in `source/app_shared.h` and `vf_live_offset_owned_lock_ci(` in `source/vf_live_offset_policy.h`, `source/gpu_backend.cpp`, and `source/main_gpu_state.cpp`.

## Linux distro package install check (2026-11-28)

`tools/linux_packages_tests.py` (run by `python build.py --test`) builds and
reads back all four distro packages and pins the scriptlet's group-creation
fallback. For a real package-manager run, build an old and a newer package
set (e.g. `release_manifest.build_linux_distro_packages(".", "<v>", "x64",
"dist/linux-x64/greencurve/greencurve", "<dir>")` for two versions) and run
`tools/linux_package_install_check.sh <old-dir> <new-dir>` as root in a Linux or
WSL distro that has rpm, dpkg and pacman. It works inside an overlay root and
leaves the host unchanged; see linux-scaffold.md, "Distribution packages".

`tools/linux_package_container_check.py --engine docker|podman --packages
dist/linux-x64 --binary dist/linux-x64/greencurve/greencurve [--signed]
[--new-packages DIR]` is the native-distro version (CI and the release run it
with docker). `--new-packages` supplies a pre-built, already-signed upgrade set,
so a signed check can run on a host that does not hold the private key. Under podman in a
WSL distro without systemd as PID 1, point `CONTAINERS_CONF` at a file setting
`cgroup_manager = "cgroupfs"` and `events_logger = "file"`; the default systemd
cgroup manager fails with "cannot open sd-bus".

## Linux daemon per-GPU controller (2026-11-26)

- **`tests/linux_daemon_commit_rollback_tests.cpp` (`14260-14270`, `14400-14415`):** request-level fixture. Compiles the production `linux_daemon.cpp` (two symbols renamed to coexist with `linux_tui_gpu_target_tests.cpp`, plus simulated monotonic/boottime clocks) over fake backend, persistence and debug-log functions, reads state like a client to obtain the freshness envelope, then drives `handle_request()`. When the active record cannot be stored after a successful Apply (`14260-14263`), the state file cannot be removed after a successful Reset (`14264-14266`), or the active record cannot be stored during `SERVICE_CMD_RESUME_RESTORE` (`daemon_automatic_restore_write()`, `14268-14270`), the daemon rolls back exactly once with the same `LinuxApplyCeilingTransaction` object, and every field the rollback reads (`armed`, `armResult`, `plan.ceilingMHz`, `outgoingCeilingMHz`, `outgoingHadHardPin`) arrives as the mutation recorded it; a successful commit never rolls back (`14267`). Clearing either bound (including Reset's `outgoingCeilingMHz` alone) or the HARD-pin fact (Reset leaves a HARD pin), skipping the rollback or passing a fresh transaction fails `14261`, `14262`, `14265` or `14269`. Cases `14400-14415` drive `SERVICE_CMD_RESUME_RESTORE` end-to-end with standby fan stash replay: replay succeeds and clears `stateUncertain`/`fanFault`/`standbyFanStash` (`14400-14402`), pre-write prepare failure preserves stash until ready (`14403-14404`), bumped `uncertainSerial` drops stash and refuses (`14405-14406`), explicit Apply/Reset drops stash and closes `resumeRestoreSuspendMark` (`14407-14412`), and confirmed fan stalls (`SERVICE_FAN_FAULT_STALL`) inside the suspend window capture no stash (`14413-14415`).
- **`tests/linux_fan_ownership_tests.cpp` (`14230-14233`):** two `LinuxGpuController` values over one fake driver, selecting different adapters (0 and 1) so a fan write reaching the wrong card is visible. Uncertainty entered on one sets only its own flag, hands back only the fan it owns on its own adapter (`14231`, `14233`), and leaves the other controller untouched (`14232`).
- **`tests/fan_runtime_followup_tests.cpp` (`14234`, `14250`):** `14234` injects a real shared-condvar wakeup (`fixture_cond_timedwait` returns `0` once) from another GPU mid-stall and proves the worker re-waits on the same deadline without restarting this fan's stall window (handback at 30 s; a shared command generation delays it to 40 s). `14250` proves process-wide `g_daemonFanFaultSerial` produces distinct serials across two controllers and `fan_reassert_thread(nullptr)` exits cleanly. The fan-runtime, fan-ownership and capture-service fixtures pass a fixture controller (`fan_runtime_followup_tests.cpp` mirrors the members `linux_fan_runtime.h` reads over its reduced `LinuxGpuState`).
- **Source gates (`check_gpu_controller()` in `tools/linux_gates.py`, `_forbid_linux_ceiling_ambient_state()` / `_require_transaction_spans_rollback()` in `tools/apply_ceiling_gates.py`):** across the daemon amalgamation (over comment-stripped code), file-scope variables (static or not) only from the 16-entry `_DAEMON_PROCESS_STATICS` allowlist, no global or function-local static of a per-GPU type (value or pointer) other than the exact `static LinuxGpuController controller;` (or `= {}`) instance in `linux_daemon.cpp`, no retired daemon global name, no `thread_local`, exactly one `static LinuxGpuController` (in `daemon_run_owned()`), and the fan worker starts with `&ctl`. `apply_ceiling_gates.py` also forbids static/file-scope/`thread_local` `LinuxApplyCeilingTransaction` in `linux_daemon.cpp` and `linux_auto_restore_runtime.h`, and requires an automatic local `LinuxApplyCeilingTransaction ceiling = {};` declaration in every rollback-spanned path.

## Linux apply-ceiling transaction isolation (2026-11-26)

- **`tests/linux_ceiling_transaction_cases.h` (`14220-14227`, run by `tests/clock_transition_tests.cpp`):** two GPUs with two independent `LinuxApplyCeilingTransaction` values on one fake driver. `14220-14221` arm A and start B clean; `14222` B's reset baseline releases its own locked clocks instead of keeping A's clamp; `14223` A keeps its own; `14224` B's rollback refuses rather than arming A's bound; `14225` A's rollback re-arms its own bound; `14226-14227` a reused value starts clean on `linux_apply_ceiling_begin()`. With the armed flag mirrored into a file-scope static (the pre-refactor shape) the cases fail at `14222`. `tests/linux_graphics_handoff_cases.h` (`9152`) also verifies the null-`ceiling` fail-closed guards in `linux_apply_graphics_submission.h`.

## Linux process-wide driver context (2026-11-26)

- **`tests/linux_nvml_lifetime_tests.cpp` (`14200-14215`, `14217-14219`, `14235-14249`, `14251-14259`, `14271-14280`; `14247-14249`, `14251-14252`, `14255-14257`, `14271`, `14280` in `tests/linux_driver_discovery_cases.h`):** compiles the production `linux_backend.cpp` (including `linux_driver_context.cpp`) with every external `linux_backend_*` / `linux_driver_*` symbol renamed and replaces `pl_open_driver_library` / `pl_lib_sym` / `pl_lib_close` with a handle-keyed reference-counted fake NVML + one-handle fake NvAPI that separates NVML and NvAPI symbol resolution and close counts (`nvmlCloses` / `nvapiCloses`). `14200-14203` replay the driver-not-ready retry; `14204-14205` require one load and one init for several states (fails at `14205` if a binding re-initializes NVML); `14206-14213` cover enumeration failure, idempotent close, missing `nvmlShutdown`, a missing context and an unopened close; `14214-14215` assert today's per-init sequence exactly (one NVML discovery, one NvAPI initialization and one enumeration per init, both libraries loaded and NVML initialized once; an extra enumeration or a reused NvAPI session fails them); `14217-14219` recover within the same init after NVML reports itself uninitialized and assert NVML + NvAPI each close once; `14235-14236` per-binding NvAPI readiness and per-GPU lock-log gate; `14237-14239`, `14253-14254` one NvAPI initialization per binding including after a failed enumeration, and both libraries a context opened closed once each; `14240-14241` a refused NvAPI init keeps the query pointer; `14242-14246` modeled live same-GPU recovery re-initializes NVML in place via `linux_driver_open_nvml()`, renews NvAPI in the same `linux_backend_refresh()` call when NVML re-initialized, and keeps the current NvAPI session on a normal recovery (hardware-unverified); `14258`, `14272-14275` verify deterministic power-of-two retry backoff capped at 64 refreshes (1, 2, 4, ..., 64, then every 64) when NVML stays uninitialized; `14259`, `14276-14279` verify `linux_driver_release_nvml()` releases a newly acquired reference (no leak) if `getCount` still returns `NVML_ERROR_UNINITIALIZED` after re-init; `14247`, `14255` a lost NvAPI session is renewed by the next binding; `14248` a cold start keeps one NVML init attempt; `14249`, `14256-14257` real `linux_backend_capture_current()` refuses a failed binding although the shared session is initialized and updates only the captured GPU's lock-log gate; `14251` per-GPU `LinuxGpuState` never carries `nvml.init` or `nvml.shutdown` pointers; `14252`, `14271`, `14280` `linux_backend_preserve_same_gpu_log_state()` preserves `clientLocksLog` for the same physical GPU and resets it when a different UUID occupies the same PCI slot.
- **Source gate (`tools/linux_gates.py`):** no file of the backend amalgamation except `linux_driver_context.cpp` calls `pl_open_driver_library(`, `nvml.init()`, `nvml.shutdown()`, `pl_lib_close(`, `"nvapi_QueryInterface"` or `NVAPI_INIT_ID` (token patterns over comment-stripped code); the daemon closes `g_driver` after `linux_backend_shutdown(&ctl.gpu)`.

## Multi-generation GPU simulation suite and Pascal/probe/capture fixes (2026-11-23)

- **Multi-generation hardware-free simulation (`tests/gpu_generation_sim_harness.h`, `tests/gpu_generation_sim_tests.cpp` `13000-13083`, `tests/gpu_generation_sim_edge_tests.cpp` `13085-13106`):**
  - `13000-13012`: pure `vf_offset_range_for_vf_points()` / `vf_offset_range_for_vf_points_hz()` truth table (Pascal `-200..+1200 MHz` -> `-2500..+1200 MHz`, Blackwell `-1000..+3000 MHz` -> `-2500..+3000 MHz`, wider `-3000 MHz` preserved, positive-only `0..+300 MHz` stays non-flattenable, unprobed fallback stays `+/-1000 MHz`) plus `cli_select_probe_output_path()` / `cli_format_default_probe_path()` inside `userDataDir`.
  - `13015-13038` (Windows) & `13060-13083` (Linux): stateful Pascal GP102 80-point 2x-unit simulation with realistic upper-curve Boost 3.0 shift (`>= 740 mV`), `-1038 MHz` (`-2076000` raw) tail capture, exact + flatten proposal feasibility, Save Current pre-tail summary (`+38 MHz on 21 lower points` + non-uniform variant), Windows GUI `gui_draft_desired_point_mhz()` and Linux TUI `tui_point_values()` captured-point projection, shared planner representability, Linux target build + 2x raw wire round-trip, Windows correction pass, strict scalar `-200..+1200 MHz` enforcement, and Pascal `APPLY_CEILING_ARM_UNSUPPORTED` transition allowance.
  - `13045-13054`: Ampere narrow scalar (`-500..+1000 MHz`) deep flatten + selective offset + hard pin capture; Blackwell deep external `-2045 MHz` capture; positive-only board flatten refusal (`CURVE_PLAN_REASON_FLATTEN_UNSUPPORTED`).
  - `13085-13110`: dynamic cold-GPU mid-Apply Boost-bin drift (`+50 MHz` on `12.5 MHz` Pascal bins), cold prefix-above-plateau within-bin conditional vs beyond-bin proven refusal, cold high-boost Blackwell transition ceiling guard and verify-before-fixed-point exit, ultra-deep low-clock undervolts (`600 MHz` Pascal / `750 MHz` Blackwell), stepped S-curves without flatten lock, single-point monotonic dip fixed-point termination, Pascal `500 Hz` sub-kHz grid alignment/rejection, mixed typed-absolute + selective-offset + flatten cold drift, Turing idle floor-run anchor refusal (`CURVE_PLAN_REASON_FLOOR_POINT`), and Windows exact-copy captured curve ownership/preview/monotonicity bypass (`gui_editor_base_owns_captured_point()`).
- **Source gates (`tools/apply_ceiling_gates.py`, `tools/ui_gates.py`):** pin `vf_offset_range_for_vf_points()` / `vf_offset_range_for_vf_points_hz()` wiring across Windows runtime, passive capture, and Linux backend/planner/memory paths, plus `cli_select_probe_output_path()`, client-resolved `request.path`, `curvePointCaptured` draft projection, `preTailChanged` summary output, `gui_editor_base_owns_captured_point()` ordering ahead of the monotonicity refusal, `gui_editor_base_attach()` ordering ahead of `populate_global_controls()`, and `gui_editor_point_is_owned(ci)` in pending/field sync.
- **Hardware verification (2026-11-23):** Live Windows Pascal GP102 testing confirmed Save Current (Flatten) -> Reset -> Load -> Apply with uniform `-2500000 kHz` tail floor, preserved `+38000 kHz` lower points, and `greencurve.exe --probe` under the Windows background service; Windows exact-copy Apply replay awaits live confirmation after the `main_runtime_control.cpp` fix.

## Review follow-up fixes (2026-11-21)

- **Windows fan Auto handback, Reset guard & unsupported policy readback (`tests/fan_handback_runtime_tests.cpp` `12903-12910`, `12920-12926`, `tools/fan_gates.py`):** verifies failed fan reads and operational policy readback errors clear `g_app.fanIsAuto`; partial `NVML_ERROR_NOT_SUPPORTED` still fails; drivers/GPUs without `nvmlDeviceGetFanControlPolicy_v2` (null pointer or all-fan `NOT_SUPPORTED`) confirm Auto from per-fan `NVML_SUCCESS` writes plus consistent fan count even when `getTargetFanSpeed` echoes a non-zero target; Reset skips fanless GPUs explicitly via `app_fan_control_known_absent()`, refuses to short-circuit on incomplete policy readback or owned emergency Fixed 100% intent, retains emergency manual ownership on failed Reset (`service_reset_retain_owned_fan()`), and attempts handback during graceful shutdown (`service_shutdown_owned_fan()`).
- **Post-Apply fan fault preservation (`tests/fan_intent_tests.cpp` `12737`, `tools/fan_gates.py`):** pins `fan_fault_should_clear_after_apply()` so a failed post-Apply fan-intent invariant repair keeps an active `ServiceFanFault` record.
- **Clock transition `memoryMayDropFlatten` scoping (`tests/clock_transition_tests.cpp`, `tools/apply_ceiling_gates.py`):** covers Pascal `NOT_SUPPORTED` FLATTEN -> FLATTEN and FLATTEN -> stock switches carrying `hasMemOffset=true`, fixed-only driver FLATTEN -> HARD symmetric `(ceiling, ceiling)` fallback, Linux sparse memory-only Apply detecting live negative/flattened VF curves with `committed == nullptr`, and Windows `ApplyClockCeilingGuard` parity.
- **Legacy explicit-release curve/lock documents (`tests/profile_slot_runtime_tests.cpp` `12710-12712`, `tools/ui_gates.py`):** covers `PROFILE_SCOPE_EXPLICIT_RELEASE` with `legacyIndicesUnresolved=true` and `topologyCount > 0` for empty-curve destination resolution, unbound indexed captured-zero + lock release round-trip, and offline lock-only release.
- **Linux service upgrade rollback plan (`tests/regression_main.cpp` `1276-1279`, `tools/linux_gates.py`):** pins `linux_service_rollback_plan()` across upgrade, fresh install, early `daemon-reload`, and mid-enable failures, plus `systemctl reenable` and `--quiet` pre-upgrade probes in `linux_service_install.cpp`.

## Post-review follow-up hardening (2026-11-20)

- **Linux fan lockout & Windows fan handback (`tests/fan_runtime_followup_tests.cpp` `12898-12899`, `tests/fan_handback_runtime_tests.cpp` `12857/12859/12860/12869`, `tools/fan_gates.py`):** pins Linux lockout dropping/updating `ctl.activeDesired`, `populate_snapshot()` gating on `intentMatchesSelected` + `!ctl.stateUncertain` + `linux_daemon_fan_runtime_active()`, non-fan Apply preserving `ctl.fanFault`, and Windows `service_fan_runtime_handback_publish()` syncing `g_serviceActiveDesiredGpu`, profile metadata (`NONE/0` vs `AD_HOC/0`), canonical emergency defaults, and restart-reapply snapshot persistence.
- **Linux VF `vfMask` intersection & scoped `vfBaselineReset` modeled review (`tests/linux_vf_write_tests.cpp` `12689-12691`, `tests/linux_clock_offset_tests.cpp` `9006-9008`, `tools/linux_gates.py`):** covers uneditable populated VF entries skipped on baseline reset/full Reset/rollback via `linux_vf_rollback_mask_policy.h` while preserving sub-450 MHz rollback placeholders, and pre-scalar scoped VF reset + deferred modeled review (`linux_apply_prepare_scoped_vf_before_scalar()`, `vfBaselineResetAttempted` rollback coverage).
- **Windows GPU selection degraded recovery, transient deferral & single-sync switch (`tests/gpu_selection_sync_tests.cpp` `7100-7101`, `tools/gpu_support_gates.py`):** covers `gpu_selector_combo_enabled()` in `DEGRADED`/`DEVICE_MISSING`, `gpu_selection_refusal_is_transient()`, `service_prepare_requested_gpu()` rollback on init failure, and single full-sync advancement.
- **Linux lazy CLI GPU target & INI flat-tail repair parity (`tests/linux_gpu_selection_store_regression.cpp`, `tools/linux_gates.py`, `tools/ui_gates.py`):** covers offline ordinary profile loading without GPU target resolution, malformed write-target refusal when `needsLive`, uniform `pointN_offset_khz` flat-tail repair, and `base_plus_gpu_offset` skip guard. Cross-linked for `x86_64-linux-gnu` on Windows (`python build.py --test`).

## Linux create-only export fallback and installer ownership (2026-11-21)

Source anchors: `source/linux_atomic_write_policy.h`, `source/linux_port.cpp`
(`write_text_file_atomic`), `source/linux_service_install_files.h`,
`source/linux_service_install.cpp`.

- `tests/review_followup_tests.cpp` `6280-6286`, `6269`: injected-operation chain
  for `linux_atomic_write_publish_new()`. It covers atomic publication,
  EEXIST, real I/O errors, EINVAL/ENOSYS to `linkat`, and refusal when neither
  atomic primitive is available.
- `tests/linux_gpu_selection_store_regression.cpp`: real-filesystem create-only
  export also asserts no hidden temporary survives any publish.
- `tests/linux_daemon_state_regression.cpp`: staged installer files carry the
  explicit owner, group and mode; an unprivileged stage to root is refused.
- `tools/linux_gates.py` pins the fallback chain, the explicit `fchown`, the
  post-publish verification order and the unconditional `enable`.
- Not covered: a real NFS/FAT mount (the chain is exercised by injection) and a
  live systemd activation.

## Curve planner fixture lifetime (2026-11-20)

`tests/curve_plan_tests.cpp` keeps the hard-lock request alive until the
near-range plan is evaluated. `plan_input_windows()` in
`tests/curve_plan_fixtures.h` borrows the request. The sanitizer suite covers
this fixture as well as the production planner.

## Linux startup picker (2026-11-20)

- `tests/tui_profile_tools_tests.cpp` (12670–12673) checks the startup control
  at 72×24, 100×32, and 160×48, its stale label, and the hitboxes for only
  saved slots, Last applied, Nothing, and Cancel in the picker.
- `tests/linux_gpu_selection_store_regression.cpp` opens the real picker over
  a mixed profile bank and binds a voltage-bound Windows profile while the
  editor is on an empty slot. A scripted daemon verifies the mapped lock,
  selected GPU, policy writes, and direct choices of the two non-profile modes.

## Linux cross-platform profile interchange, curve correction and shaped-baseline reset (2026-11-20)

- `tests/linux_vf_write_tests.cpp` (`12630-12648`):
  - `12630-12639`: pure curve-correction budget derivation (`GC_DAEMON_HARDWARE_WRITE_BUDGET_MS` minus `2000 ms` reserve), authoring correction shape matching, flat-tail monotonicity verification (`linux_verify_authoring_flatten_monotonicity()`), and legacy correction loop convergence/budget/failure handling via `linux_run_legacy_curve_correction()`.
  - `12640-12648`: shaped-VF baseline reset predicate (`linux_apply_needs_vf_baseline_reset()`), TUI curve/lock change detection (`linux_tui_curve_or_lock_changed()`), and TUI replacement-scope request preparation (`linux_tui_prepare_apply_request()`).
- `tests/regression_main.cpp` (`12650-12656`): TUI VF point preview for captured zero/non-zero points, projected points over `base + gpuOffsetMHz`, flatten-tail floor delta (`-1000 MHz` fallback and probed minimum), live clamped-tail delta, excluded `0 MHz` delta, and selected-point live offset header (`linux_tui_layout.cpp`, `linux_tui_layout_vf.cpp`).
- `tests/profile_legacy_ini_tests.cpp` (`12660-12663`) and `tests/profile_tools_tests.cpp` (`12664-12667`): explicit no-lock triple with leftover `lock_tracks_anchor=1` accepted on Linux/Windows INI while bare/contradictory lock keys stay refused; `profile_editor_transfer_probe()` auto-detecting migrated and pre-migration Linux `config.ini` as `PROFILE_LEGACY_LINUX_INI`; Linux-exported indexed and voltage-bound (`os=linux`) `.gcprofile` documents decoding through `profile_slot_document_runtime()`.
- `tests/linux_gpu_selection_store_regression.cpp`: native Linux fixture `test_voltage_bound_profile_load_and_output()` covering `load_selected_profile_slot()`, offline `needsLive=true` reporting, live-daemon voltage-bound resolution shifted from `sourceIndex` (`linux_load_profile_with_daemon_fallback()`, `linux_load_default_or_selected_profile_with_daemon_fallback()`), CLI text/JSON output of lock mode and `captured_offset_hz`, and unlocked `save_profile_to_config_path()` emitting `lock_tracks_anchor=0` for clean Linux -> Windows export.
- `tools/linux_gates.py` (`check_profile_interchange_and_curve_correction()`): pins the correction loop, shaped-baseline reset under armed transition ceiling, CLI/TUI replacement preparation, and live-daemon voltage-bound fallback across CLI, startup sync, and TUI startup bind.
- Hardware verification (2026-11-20, Linux x86_64, RTX 5070 Blackwell, driver 620.73.04): live CLI, interactive TUI (`pty`), and `--startup-profile` runs across five Windows-exported profiles (legacy flatten, selective offset + flatten, hard lock, and voltage-bound captured curve + flatten) plus repeated cross-profile transitions and `--reset --apply-config` all succeeded with zero failed phases and pass-1 correction converging in 10-22 ms.

## Legacy flat-tail graphics offset artifact repair (2026-11-20)

- `tests/profile_slot_runtime_tests.cpp` (`12600-12622`) executes
  `source/profile_legacy_flat_tail_offset_policy.h`, `source/profile_slot_runtime.h`,
  and `source/profile_summary.h`:
  - `12600-12606`: exact pre-fix selective flat-tail artifact (`-1927 MHz`,
    `exclude_low_count=76`, `FLATTEN` lock `ci=76 @ 2962 MHz`, `track_anchor=1`,
    absolute tail `76..126`, anchor observed offset `+480 MHz`, tail observed
    offsets `-1927 MHz`) loads cleanly as `DESIRED_SCOPE_LEGACY` with
    `gpuOffsetMHz=0`, `gpuOffsetExcludeLowCount=0`, `lockTracksAnchor=0`,
    survives portable bank encode/decode, summarizes as `core 0 MHz`, and also
    repairs `excludeLowCount=lockCi+1`, selective without observed offsets, and
    uniform `exclude=0` with observed tail-only proof.
  - `12607-12616`: strict negative cases that must stay refused (`excludeLowCount
    < lockCi`, projected point present, `LOCK_MODE_HARD`, anchor-only curve with
    no tail points, contradictory tail observed offsets, positive `+1927 MHz`,
    uniform without observed offsets, uniform with pre-tail point, uniform where
    anchor also carries `-1927 MHz`, and overflow-safe `LLONG_MIN`/`LLONG_MAX`).
  - `12617-12622`: `DesiredSettings` ordinary-INI helper positive/negative cases
    and `profile_desired_repair_legacy_flat_tail_offset()`.
- `tools/ui_gates.py` (`check_import_transfer_slots_and_runtime_check()`) pins
  wiring across `profile_slot_runtime.h`, `profile_summary.h`,
  `config_profiles.cpp`, `config_profile_repair.cpp`,
  `config_profile_document_load.h`, `linux_port_profiles.cpp`,
  `linux_profile_document_load.h`, and `linux_tui_actions.cpp`.

## Zero-MHz projected INI round-trip and projected-vs-absent ownership matching (2026-11-20)

- `tests/regression_main.cpp` (`12560-12575`) executes
  `source/profile_curve_semantics.h` and `source/profile_curve_origin_io.h`:
  `profile_curve_point_should_emit()` and `profile_curve_point_zero_mhz_allowed()`
  truth tables, plus real INI section round-trips verifying that `pointN_mhz=0`
  with `pointN_from_gpu_offset=1` under `curve_semantics=absolute_with_origin`
  is accepted and retains its origin flag while zero-MHz absolute points and
  legacy sections are refused.
- `tests/profile_legacy_ini_tests.cpp` (`12576-12579`) verifies Windows and
  Linux INI decoding of zero-MHz projected points under `absolute_with_origin`
  into observation-free `PROFILE_POINT_PROJECTION` points and refusal of
  zero-MHz absolute/legacy points.
- `tests/fan_stall_tests.cpp` (`12800-12855`) is the stall policy table and the
  v39 fan fault record/notice table; `tests/fan_handback_runtime_tests.cpp`
  (Windows only, `12856-12879`, `12887-12888`) executes the handback, the
  service record/intent update and the stall check on a scripted driver and
  clock; `tests/fan_runtime_followup_tests.cpp` adds Linux record and stall
  schedules on a simulated monotonic clock (`12890-12897`);
  `tests/gui_auto_restore_notice_tests.cpp` executes the GUI fan fault notice
  (`12880-12884`).
- `tests/fan_intent_tests.cpp` (`12720-12769`) pins the profile-switch fan
  release fix: the pure `fan_intent_policy.h` table, the legacy scope upgrade
  keeping an omitted fan/memory/power (the exact Profile 4 -> Profile 3
  transition, Linux merge, explicit Auto, named replacement, sparse and
  non-upgraded requests), `gui_full_apply_carries_fan()`, and -- Windows only --
  executes `main_service_fan_intent.cpp` over the production `main_fan_apply.h`
  step (missing, unowned and stale runtimes repaired; consistent and fanless
  states untouched; a failed repair reported).
  `tests/profile_lock_tail_ownership_tests.cpp` 12421 now requires the relaxed
  read to REFUSE a fan-curve profile against an unclaimed fan (it used to assert
  the match), and 12739 keeps the Auto-profile match.
- `tests/profile_lock_tail_ownership_tests.cpp` (`12580-12595`) executes
  `source/profile_ownership_policy.h` and the matcher in
  `source/desired_active_intent_match.h` (via `desired_settings_helpers.cpp`):
  the pure `profile_ownership_projected_point_mismatch_allowed()` and
  `profile_ownership_scope_replaces_curve_points()` tables plus the end-to-end
  imported-slot upgrade-transfer scenario (57 zero-MHz projected points vs 0
  curve points on a pre-fix export), verifying strict pre-write refusal,
  relaxed ownership match in both directions, refusal on non-replacing
  `DESIRED_SCOPE_UPDATE_INCLUDED`, refusal on differing GPU offset, and refusal
  on `ABSOLUTE` / `CAPTURED` points.
- `tools/ui_gates.py` pins the Windows/Linux INI writer and reader helpers,
  `PROFILE_READ_FOR_OWNERSHIP` in `main_settings_transfer.cpp`, and
  `profile_ownership_projected_point_mismatch_allowed()` in
  `desired_active_intent_match.h`. Live installer upgrade replay across an
  in-place install remains manual/hardware-verified.

## Client/service GPU selection agreement (2026-11-19)

`tests/gpu_selection_sync_tests.cpp` (7090-7099) executes
`source/gpu_selection_sync_policy.h`:
- 7090: a targeted read counts as honoured only when the service shows the
  exact requested adapter, by index and identity.
- 7091-7094: the selector verdict. The shown, saved GPU is a no-op; the
  shown GPU with a differing or unresolved saved GPU is requested, so the
  choice gets saved. Another GPU is requested, or refused up front while
  the shown GPU holds the intent; an index outside the list is invalid.
- 7095-7097: saved-selection reconciliation. Nothing happens on one
  adapter, without a stable saved GPU, or when saved and shown agree. An
  unshown saved GPU is requested once and held after a refusal of the same
  attempt key; a changed instance, generation, intent or target retries.
- 7098-7099: config-driven actions refuse an unshown saved GPU on
  multi-adapter systems with authoritative state; single-GPU systems and
  non-authoritative state keep the old rule.
`tools/gpu_support_gates.py` pins the wiring: the snapshot handler selects
before its refresh, restricted callers are refused before the owner guard
runs, the GUI full read carries the target, the selector handler never
saves, a choice is saved only after acceptance, the client validation
compares before it mutates, and the CLI uses its selection step. The GUI
and service flows themselves have no executing fixture, and nothing has
run on a multi-GPU Windows machine.

## Single-owner GPU retarget guard (2026-11-19)

`tests/gpu_intent_owner_tests.cpp` (7060-7072) executes
`source/gpu_adapter_identity.h` and `source/gpu_intent_owner_policy.h`:
- 7060-7062: BDF strengthens PCI identity only when both sides carry it;
  base-identity uniqueness with a twin; a weak ordinal write target only on
  one adapter.
- 7063-7066: no intent allows any target; Apply and Reset aimed at another
  present GPU (different model, or an identical card at another location)
  are refused; a retarget back to the owner is allowed.
- 7067-7068: an owner that left the adapter list is released only by Reset;
  an adapter without PCI identity on a multi-adapter list keeps the owner
  present (fail closed), as does a missing adapter list.
- 7069-7071: an intent with no recorded owner refuses every retarget while a
  Reset of the current target still releases it; requests that keep the
  current target are never refused; single-GPU systems are unaffected.
- 7072: every verdict is named, and exactly the ALLOW_* verdicts allow.
`tools/gpu_support_gates.py` pins the service integration: both retarget
sites ask `service_intent_owner_permits_target()` before
`reset_gpu_runtime_selection()`, only the Reset call site passes
`releasesIntent=true`, a logon refusal finishes instead of retrying, and PCI
identity has one definition. The guard's service wiring has no executing
fixture (the orchestrators are not linked into the harness), and nothing has
run on a multi-GPU Windows machine.

## Stock-base VF preview under cross-talk and projected profile drafts (2026-11-19)

`tests/vf_stock_base_tests.cpp` (`12520-12542`, `12544-12550`) and
`tests/regression_main.cpp` (`12543`) pin `source/vf_stock_base_policy.h`,
`source/gui_draft_desired_policy.h`, and `source/linux_tui_layout.cpp`:
- `12520-12524`: reported Profile 5 -> Profile 3 scenario without a stock cache
  (ci=75 pulled up to 2572 MHz at offset=0 before ci=76 +480 MHz / 2962 MHz
  flatten, ci=77..126 at -1000 MHz): ci=75 interpolates to 2456 MHz (+475 ->
  2931 MHz, not 3047 MHz), clean points stay exact, and clamped tail points
  never fabricate 3962 MHz.
- `12525-12528`: same scenario with a cached unshaped stock snapshot plus
  -15 MHz thermal boost drift recovers exact thermally aligned stock for both
  ci=75 (2442 MHz) and tail points 77..126 (2492..3157 MHz).
- `12529-12534`: multi-point cross-talk (ci=74 and ci=75), sub-monotonic upward
  cross-talk above both chord and left tangent, and small (+18 MHz) cross-talk
  resolved via the aligned stock cache.
- `12535-12542`: unshaped curves (including stock level tops), uniform offsets,
  and clean concave-down selective curves remain untouched; shaped, hard-pinned,
  or nonzero-scalar snapshots never enter the cache, and a topology change
  clears the prior GPU's cache.
- `12543`: Linux TUI `tui_point_values()` interpolates ci=75 to 2456 MHz
  (target 2931 MHz) under the same Profile 5 cross-talk fixture.
- `12544-12550`: `gui_draft_desired_point_mhz()` resolves zero-MHz projected
  pre-tail points through the crosstalk-safe stock base + offset component and
  zero-MHz locked-tail points to `lockMHz`, preserves explicit non-zero MHz,
  and returns 0 cleanly when offline or non-projected.
- `tools/ui_gates.py` (`check_preview_stock_base_crosstalk_protection()` and
  updated `check_loaded_lock_reaches_the_draft()`) pins both platforms to the
  shared stock-base estimator and projected-point draft resolution.

## Profile import default slot assignment and indexed pre-check (2026-11-19)

`tests/profile_tools_tests.cpp` (`9992-9996`), `tests/profile_slot_runtime_tests.cpp`
(`12500-12504`), and `tests/tui_profile_tools_tests.cpp` (`9792-9793`) pin
`source/profile_transfer_slot_policy.h`, `source/profile_slot_runtime.h`,
`source/gui_profile_transfer.cpp`, and `source/linux_tui_transfer.h`:
- `9992-9993`: 5-profile import with only slot 5 empty and exhaustively across
  all 32 slot-occupancy masks always assigns `{1, 2, 3, 4, 5}` (never swaps
  Profile 1 into empty slot 5 and Profile 5 into slot 1).
- `9994`: partial imports keep zero overwrites when empty slots suffice, retain
  distinct empty preferred slots, stay monotonic, and handle duplicate/invalid
  preferred hints.
- `9995-9996`: end-to-end 5-slot export -> delete slot 5 -> probe -> default
  slot assignment -> import restores a voltage-bound captured flatten into
  slot 5 cleanly while slot 1's legacy out-of-range `-1927 MHz` record stays in
  slot 1 and reports `-1927 MHz` / `-1000..1000 MHz`.
- `12500-12504`: out-of-range graphics (`-1927 MHz`, `+1000.5 MHz`) and
  legacy-scope memory (`+3500 MHz`, `-3250 MHz`) offsets report exact MHz and
  bounds; captured voltage-bound flatten (`driver_offset=0` pre-tail, flatten
  lock, precise P0 memory, `17/20` power) round-trips through portable file
  encoding and `profile_slot_document_runtime()`.
- `9792-9793`: TUI 5-profile import with only slot 5 empty assigns `{1..5}` and
  surfaces the `-1927 MHz` indexed-record warning in the import note before
  commit.
- `tools/ui_gates.py` (`check_import_transfer_slots_and_runtime_check()`) pins
  both Windows GUI and Linux TUI to `profile_transfer_default_slots()` and
  indexed pre-checking via `profile_slot_document_runtime()`.

## Curve offset-range diagnostics within one VF bin (2026-11-19)

`tests/curve_plan_tests.cpp` (`12480-12494`), `tests/curve_plan_precision_cases.h`
(`8765`), and `tests/clock_transition_tests.cpp` (`CurveTargetBuildFailure`)
pin the hard offset-range proof rule in `source/curve_feasibility_plan.h`,
`source/curve_feasibility_message.h`, and `source/gpu_backend_apply_targets.h`:
- `12480-12484`: reported 820 mV / 1425 MHz base with 30 MHz neighbour step,
  flatten at 2450 MHz (+1025 MHz, excess +25 MHz <= 30 MHz) refuses with the
  full anchor-range message on `UNSHAPED_LIVE` and `TRANSACTION_BASELINE` and
  stays `CURVE_PLAN_NEEDS_FRESH_BASELINE` on `LIVE_SHAPED_ESTIMATE`.
- `12485-12487`: anchor below range, explicit non-tail point above range, and
  Linux `CURVE_PLAN_TAIL_ABSOLUTE_TARGET` tail point out of range by less than
  one bin step are all proven on trusted baselines.
- `12488-12489`: non-absolute `PREFIX_ABOVE_PLATEAU` and uniform-min FLATTEN
  `TAIL_UNREACHABLE` retain the one-bin gate.
- `12490-12494`: `curve_plan_floor_mhz()` floors fractional anchor-only
  ceilings, sub-MHz rounded collisions append exact Hz, and
  `curve_plan_format_target_failure()` formats target-builder failures using
  the planner's physical wording.
- `tools/apply_ceiling_gates.py` pins the un-binned range proof in
  `curve_feasibility_plan.h` and `apply_format_curve_target_build_failure()` in
  `gpu_backend_apply.cpp`. Software-verified via fixtures and builds; live GPU
  GUI check pending rebuilt installer.

## Live VF GPU-offset detection under external flattens (2026-11-19)

`tests/vf_live_offset_tests.cpp` (`12450-12474`, run from
`tests/regression_main.cpp`) executes `source/vf_live_offset_policy.h` directly
across: the reported 925 mV / 2962 MHz external flatten with `-1927` MHz tail
deltas (`12450-12453`, including null-floor fallback), untouched-anchor
`-2045` MHz flatten (`12454-12455`), in-range `-500` MHz tail flatten
(`12456-12457`), below-midpoint flatten with zero or `+200` MHz uniform offset
(`12458-12461`), external flatten combined with a genuine `+200` MHz exclude-30
selective offset and shape matching (`12462-12464`), Pascal sub-700 mV jittered
flatten (`12465-12466`), legitimate negative/positive selective and uniform
offsets over rising and stock-level-top curves (`12467-12470`), owned locks
with stock-flat prefixes, earlier external override, and HARD locks
(`12471-12473`), and residual-noise / two-point-edit rejections (`12474`).
`tools/ui_gates.py` (`check_live_offset_excludes_programmed_flat_tail()`) ties
`main_gpu_state.cpp` and `gpu_backend.cpp` to the shared policy. Software-verified
via fixtures and full builds; live GPU/GUI re-test pending hardware check.

## Legacy locked-profile tail provenance and ownership matching (2026-11-19)

`tests/profile_lock_tail_ownership_tests.cpp` (`12400-12427`, `12433-12447`) pins
`desired_base_plus_offset_point_is_projected()`,
`desired_clear_explicit_lock_tail_projection_flags()`,
`profile_ownership_lock_tail_mismatch_allowed()`,
`applied_profile_indicator_slot()` `AD_HOC` unique/ambiguous/isolated-bank
matching, `service_profile_identity_unique_user_slot_match()`, and executes
production `desired_settings_match_active_service_intent()` directly on a
locked legacy slot (pre-write strict match, delta post-write match, lock-only
profile without tail points, pre-fix active snapshot with projected tail flags,
and pre-tail edits reporting both sides' kind/value). `tests/regression_main.cpp`
(`12428-12432`) executes production `restore_curve_points_from_base_plus_gpu_offset()`
on a locked `base_plus_gpu_offset` curve and on a `lockMHz == 0` interactive
anchor. `tools/ui_gates.py` pins both Windows/Linux loaders, inferred-lock
cleanup, the relaxed ownership helper, and both `AD_HOC` unique-slot scans.
Software-verified via fixtures and full builds; live GUI/upgrade check with the
rebuilt installer remains pending.

## Editor base record overlay (2026-11-19)

`tests/gui_editor_base_tests.cpp` (12320-12333) pins
`source/gui_editor_base_policy.h` on an imported flatten (explicit scope, exact
lock, captured offsets, exact memory, power ratio, topology binding): base
selection (12321), an unedited Load->Apply equal to the record and, prepared,
to the tray request (12322-12323), power and typed-point edits (12324-12325), a
moved or removed lock (12326-12327), omitted fan/GPU offset judged against the
running values (12328-12329), a typed but unchanged explicit point (12330), a
refused result outside the binding (12331), tail/projection immunity (12332)
and the log line (12333). `check_editor_builds_on_its_base_record()` in
`tools/ui_gates.py` ties Apply, Save, Load, draft clean, the pending bit and the
typed flag to it.

## Capture memory clock and loaded editor lock (2026-11-19)

`tests/capture_memory_clock_tests.cpp` (12306-12319) pins
`source/memory_clock_evidence.h` and the capture decision: Pstates20 memory
maximum (single/range, clamped counts, graphics ignored; 12306), offset
arithmetic (12307), the getter-only reader with VER3->VER2 fallback and missing
getters (12308), the reported getter-0 / running +3000 MHz capture through the
production collector, its summary row and log text (12309-12310), no reader
(Linux) (12311), agreement keeping the finer getter value (12312), a stale
getter (12313), no running reading (12314), a failed getter staying unread
(12315), wire validation of `memoryEvidence` and schema 5 (12316-12318), and the
saved document (12319). `tests/gui_draft_desired_tests.cpp` (12300-12305) pins
`gui_draft_desired_point_mhz()`: a lock-only record puts the lock target at the
anchor of a live-rebuilt draft (12300-12301), the lock wins over an explicit
anchor (12302), ordinary records pass through (12303), no usable lock (12304),
range guards (12305). `check_loaded_lock_reaches_the_draft()` in
`tools/ui_gates.py` ties the draft copy to Apply's anchor read.

## Editor projection of external flatten (2026-11-19)

`tests/gui_observed_lock_tests.cpp` (`12290-12299`, run from
`tests/regression_main.cpp`) pins `source/gui_observed_lock_policy.h` and the
observed-flatten path of `source/profile_save_policy.h`: stock level top (12290)
and uniform VF-table offset (12291) are not locks; the reported 925 mV /
2962 MHz external flatten is recognized at its anchor (12292); unlisted-tail and
null-input guards hold (12293); sub-700 mV jittered Pascal tails recognize at
the true start (12294); adopt/keep/replace/clear/dirty/user-lock/service-lock
decisions hold (12295-12297); and `PROFILE_SAVE_NOTICE_OBSERVED_FLATTEN` /
`profile_save_count_unsaved_pre_anchor_points()` count lower programmed points
(12298-12299). `tools/ui_gates.py` enforces the source gate. Software-verified
via fixtures; live GPU/GUI verification pending hardware check.

## Capture curve choices and driver locks (2026-11-19)

`tests/capture_curve_choice_tests.cpp` (12260-12264, 12268-12272) runs
`profile_capture_prepare_proposals()` on observations shaped like the reported
case: advanced clocks read without a setter flag and a refused memory offset no
longer make the flatten unselectable (12261 fails on the previous judging), the
saved flatten keeps those domains, and a pushed-tail flatten (tail offsets
-2045 MHz against a +/-1000 MHz range) is recommended over an exact copy that is
labeled not applicable; an agreeing Green Curve pin is recommended, conflicting
targets and workload observations are not. `tests/capture_aux_writable_tests.cpp`
(12265-12267) drives `hardware_capture_aux()` through a fake ClkDomains driver:
writable follows the setter entry point, which capture never calls.
`tests/capture_client_lock_tests.cpp` (12273-12289) decodes the four lock tables
read on hardware (none, NVML pin, NVML ceiling, a 925 mV VF point lock), refuses
every unobserved shape, checks the getter-only reader, schema-4 wire validation,
the voltage-lock pin (rounded down, exact point voltage only), ceiling and
conflict handling, rows and labels. Live checks in this pass: a read-only probe
read the table with each lock held, and the production decoder read the live
unlocked table as known; the installed service was not updated, so the GUI flow
itself was not re-run on hardware.

## GPU support warning tiers from the snapshot (2026-11-18)

`tests/gpu_support_warning_tests.cpp` (12230-12237) decodes packed capability
words taken from real service snapshots (a Turing CMP 40HX: `0xA9554`, XBAR/SYS/
VIDEO refused; an RTX 5070: `0x55554`) and runs `gpu_support_warning_policy.h`
on snapshot-shaped adapters: refusing only the advanced clock domains is not a
reduced surface (12231 fails against the previous trigger), a refused power or
absent fan still warns, unified memory warns with nothing missing, the
unrecognized tier follows the snapshot best-guess flag, and nothing fires
without an adopted identity. Source gates in `tools/gpu_support_gates.py`
forbid `g_app.vfBackend` in both GUI predicates (they fail on the previous
code). The dialogs were not shown on hardware: no unrecognized or
reduced-surface board is available.

## Reset lock markers (2026-11-19)

`tests/service_reset_lock_tests.cpp` (12240-12252, run from
`tests/regression_main.cpp`) pins `service_reset_lock_policy.h`: before Reset
the snapshot reports the active desired lock; markers left behind after the
intent is dropped still report the lock (the reported defect, 12241); a
verified, released Reset clears every marker and the snapshot then reports
none; any unverified curve or scalar, or a retained restriction, keeps them.
The policy cases cannot fail on the old service code, which never called the
helper; the order gates in `tools/apply_ceiling_gates.py` do (clear after the
intent drop and before the post-reset refresh). Not reproduced on hardware
after the fix in this pass; the reproducer is: apply a flatten-lock profile,
press Reset, and check the RESET envelope log line
`apply_service_snapshot_to_app` no longer says `adopted service lock`.

## CMP mining-board warning (2026-11-18)

`tests/gpu_cmp_policy_tests.cpp` (12220-12227, run from
`run_diagnostics_followup_tests()`) pins `gpu_cmp_policy.h`: the reported CMP
40HX matches by packed id or name alone; other CMP names match without device
ids; the id needs valid PCI data and the NVIDIA vendor word; a GeForce on the
same TU106 die and an RTX 5070 never match; only the whole `CMP <n>HX` word
matches. Gates in `tools/gpu_support_gates.py` pin the startup call site, the
OK/Cancel buttons, the verification checkbox and the opt-out key. The dialog
itself was not shown on hardware (no CMP board available).

## VF status point mask (2026-11-18)

`tests/linux_vf_read_tests.cpp` pins `vf_point_mask_policy.h` (12200-12205)
and runs the production Linux atomic reader against a fake driver that refuses
any status request naming a point past its table, with the reported CMP 40HX
mask of points 0..130 (12206-12207). Compiled standalone against the previous
reader, the fixture fails at 12206; it passes against the bounded reader. A
driver that accepts the full mask yields the identical curve and offsets
(12208). The fake driver now asserts that status receives the bounded mask and
control the full one, and echoes the request like the real driver. Source
gates: `tools/gpu_support_gates.py`. Hardware: the rebuilt Windows x64 binary's
read-only self-test on an RTX 5070 reports 132 advertised points and identical
bounded/full status entries. See
[gpu-backend.md](gpu-backend.md#vf-status-requests-stop-at-the-point-table-2026-11-18).

## Fan requests on fanless GPUs (2026-11-18)

`tests/fan_request_apply_tests.cpp` pins `fan_request_policy.h` (12100-12114)
and, on Windows, executes the production `main_fan_apply.h` step with a
scripted driver (12120-12136): fanless Auto is inert with no fan-auto write and
no failure (12123 fails on the pre-fix predicate), Fixed/Curve are refused by
name before any write, an unprobed domain is refused after one read-only
refresh, and a GPU with fans keeps the hardware path.
`tests/linux_scope_preflight_tests.cpp` 12140-12145 run the Linux preflight on
a zero-fan snapshot; `tests/regression_main.cpp` 12150-12154 bind TUI drafts
against a zero-fan snapshot (inert Auto attaches, Fixed/unprobed/reported-fan
cases do not); 12155-12159 add a board without a power surface, where the
saved profile's board-default power is inert and any other target stays
missing. Source gates: `tools/fan_gates.py`
(`check_fanless_request_rule()`). See [fan-control.md](fan-control.md).

## WndProc stack discipline & in-place resets (2026-11-16)

`tests/profile_conversion_tests.cpp` (`8485-8489`) verifies that in-place reset helpers (`profile_document_reset()`, `profile_control_plan_reset()`, `profile_conversion_batch_reset()`, `profile_conversion_plan_reset()`, `profile_destination_review_reset()`) clear `0xA5`-poisoned structs to exact clean defaults without materializing large stack temporaries. `tests/profile_source_window_tests.cpp` exercises nested synchronous `ShowWindow` + `WM_SHOWWINDOW` + `WM_IME_SETCONTEXT` (`0x0281`) + `WM_IME_NOTIFY` (`0x0282`) + `WM_COMMAND` dispatch cycles on Windows, while `check_wndproc_stack_discipline()` in `tools/ui_gates.py` enforces `GC_NOINLINE` handler separation and in-place resets across Win32 message loops.

## Capture lock proposals (2026-11-15)

`tests/profile_capture_proposals_tests.cpp` (9680-9715) executes hidden/physical
anchor selection, immutable exact replay, observed-tail preservation through
portable serialization, pin evidence precedence, missing/absent control and
grid/range failures, shaped-baseline uncertainty, the 128-point bound and
unknown-family fallback. CLI tests require explicit representation and omission
decisions and preserve the previous output when a proposal is unavailable.
Service intent context tests reject generation/ownership drift and retain the
passive Linux envelope's distinction between unknown capability and known intent.
A negative fixture that substitutes a pin for missing evidence fails 9680.

Cases 9720-9763 in `profile_source_window_tests.cpp`,
`gui_profile_capture_tests.cpp`, `tui_capture_proposals_tests.cpp`,
`tui_review_lifetime_cases.h` and `tui_capture_context_tests.cpp` exercise native
representation choices, immutable accepted values, independent omission/discard
gates and actual TUI refresh expiration. They cover target/session/ownership
drift, passive Linux capability fallback, unavailable choices, invalid enums,
DPI/input preservation, default Cancel, 72x24 layouts and newly dirty drafts.
An offscreen native render verifies the selected representation and report
geometry; its helper exits after rendering. No GPU setter is involved.
Removing the native command's representation guard fails case 9721 even though
the unavailable button remains disabled.

## Reviewed scalar source submission (2026-11-15)

Cases 9630-9677 in `tests/profile_mapped_draft_tests.cpp`,
`tests/gui_profile_source_review_tests.cpp` and
`tests/profile_source_window_tests.cpp` execute exact source acceptance,
complete control-token checks, source/session/ownership drift, native action
guards and compact TUI reachability. The Windows fixture includes production
Apply dispatch and mutation binding; it checks both confirmation cancellations
and modal reentrancy before enqueue, without a real service or GPU setter.
The fixtures preserve precise memory units and ad hoc submission despite an
older loaded shared slot. A private pre-fix keyboard fixture fails at 9673;
focused native buttons explicitly route Enter after the fix. (Exact graphics replay was later activated alongside extended INI persistence in `ac1a118`.)

## Modeled transition factory (2026-11-15)

`tests/modeled_curve_factory_tests.cpp` (9600-9623) runs in the full native and
cross-linked regression matrix. It binds exact zero-control baseline evidence
to all physical voltage identities, source point kinds and prospective target
grids. Cases cover future-scalar absolute rebasing, retained captured offsets,
floor refusal, missing composition/authority and safe-order peak adoption.
The full native Windows ASan/UBSan suite passes. This is software evidence;
backend caller lifetime and physical composition remain unverified.

Validation of the 2026-10-29 Pascal VF units and explicit Refresh corrections:
full native Windows regressions, Linux cross-links, source/Python gates and
`--tidy` pass (no new findings). The focused request fixture fails at 7710
with the previous protocol headers; the VF fixtures fail at 7682 with the
previous reader and 7718 with the previous writer, then pass after correction.

Plain `python build.py` completed as build 363. All six archives, four
installers and two Linux packages have fresh timestamps, changed contents and
matching SHA-256 sidecars. Independent extraction compared all 20 packaged
application and Windows service images with the fresh outputs. The Windows
x64 release binary's read-only self-test on an RTX 5070 reports FULL, scale 1,
127 graphics points and a readable control table. No physical GPU write was
performed. Corrected Pascal values and per-point writes await hardware
confirmation; Linux daemon orchestration remains cross-linked and source-gated
on this Windows host.

## Polled ClkDomains refusal logging (2026-10-29)

Source anchors: `tests/xbar_read_log_tests.cpp`, `source/gpu_backend_xbar.h`,
`source/linux_backend_xbar.cpp`.

A fake ClkDomains driver answers like the reported Pascal card: the V2 request
is accepted and echoed without the pinned entry markers. Case 7730 keeps the
one-shot contract (every refusal logged, refusal recorded in the snapshot);
7731-7733 log the first polled refusal once, suppress identical repeats and
close the interval with a single summary; 7734 flushes the previous count when
the refusal changes; 7735-7736 report suppressed repeats once on recovery and
stay silent afterwards; 7737 relogs after invalidation (rebind); 7738 keeps
every line without a tracker; 7739 pins the comparison key. Log capture counts
lines, and time is passed in, so no case sleeps. Forcing the polled logger back
to log-every-refusal fails the suite at 7732.

## VF graphics frequency units (2026-10-29)

Source anchors: `tests/linux_vf_read_tests.cpp`, `tests/linux_vf_write_tests.cpp`,
`source/vf_curve_units.h`, `source/linux_backend_vf_write.h`,
`tools/readback_gates.py`.

The fake Pascal driver returns double-rate raw graphics status/control data.
Case 7717 captures the reported table's scale and foreign-domain boundary;
7718-7728 execute the production writer, offset readback and atomic reader:
positive/negative offsets, no-op comparisons, Reset, partial batches, untouched
fractional raw deltas, an ignored write, every other backend, integer overflow
and an absolute target planned from normalized data. The existing malformed
and stale-snapshot cases still run. Source gates require normalization in
Windows/Linux and probes, inverse conversion in both Windows write routes and
the Linux writer, and forbid copying normalized caches into raw preimages.
No physical GPU write or Pascal hardware replay is performed by these tests.
The standalone VF fixtures compile with warnings treated as errors and fail
under the previous reader/writer as described above.

## Explicit state-read requests (2026-10-29)

Source anchors: `tests/linux_read_request_tests.cpp`, `source/service_protocol.h`,
`source/service_protocol_validation.h`, `source/linux_daemon.cpp`.

Cases 7710-7716 exercise the flag builder against the real request validator:
explicit snapshot/telemetry reads accept only the interactive retry bit, ordinary
reads remain flag-free, and mutation fields, shared-slot bits, unknown flags and
that bit on other read verbs still refuse. The standalone fixture links the
production fan normalizer and text helpers. It fails at 7710 with the previous
protocol headers and passes with the correction. The existing TUI fixture 7630
covers explicit versus automatic backend discovery; neither test writes a GPU.
The daemon now includes the validator's fixed reason in its reply and debug log.

## Linux VF layout diagnostics (2026-10-28)

Source anchors: `tests/linux_vf_read_tests.cpp` (`run_vf_layout_cases()`),
`source/linux_vf_layout_summary.h`, `source/linux_backend_vf_read.h`.

Cases 7698-7709 run the same fake-driver reader and assert the exact layout
line: a clean 80-point table; a lower-voltage foreign domain dropped and
reported; a zero-voltage foreign point that is refused while its layout
survives; a populated point outside the mask; refusals at info, at status and
on a changed status mask (`status=not-read`); a reset on every read; and the
fixed line bound for extreme values. Mutation checks: skipping the per-read
reset fails 7708 and skipping the status capture fails 7698. The standalone
fixture compiles with `-Wall -Wextra -Werror`. `python build.py --test` passes;
plain build 362 refreshed all 12 current packages. No GPU was accessed.

## Linux VF point-mask layout (2026-10-28)

Source anchors: `tests/linux_vf_read_tests.cpp`,
`source/linux_backend_vf_read.h`, `source/linux_vf_validation.h`,
`tools/regression_sources.py`.

Cases 7680-7697 execute the production atomic VF reader with a fake driver.
A Pascal-style 80-point mask with zero at info `0x14` succeeds; a higher
mask word above 64 also succeeds. Requests preserve the mask and leave reserved
status words zero. Empty masks, refused reads, mismatched versions or masks,
implausible points/offsets and short curves still fail. A failed refresh keeps
previous values explicitly stale. Case 7680 was executed against the prior
reader and failed, then passed after correction. The standalone fixture
compiles with warnings treated as errors. Physical Pascal execution remains
unverified.

Verification: the full native Windows regression suite, Linux cross-links and
source gates pass (`python build.py --test`); `--tidy` reports no new findings.
Plain `python build.py` produced build 361: six archives, four installers and
two Arch packages have fresh timestamps, changed content and matching SHA-256
sidecars. All 20 packaged application/service images match the rebuilt outputs.
The rebuilt Windows x64 release binary's read-only self-test on an RTX 5070
reads 128 curve points and the control table, with verdict FULL. Both Linux
executables contain the corrected probe telemetry commands. The previous
report command fails the installed CLI parser with exit 2; all three current
report commands return exit 0. These checks make no GPU writes.

## Linux uncertain-state fan return (2026-10-27)

Source anchors: `tests/linux_fan_ownership_tests.cpp`,
`source/linux_fan_ownership.h`, `tools/fan_gates.py`.

Cases 7580-7589 execute `daemon_enter_uncertain_state()` with the fake
driver: an owned manual fan returns to driver automatic control and retires its
marker; a refused handback writes the emergency duty and keeps the marker;
no recorded ownership, another selected adapter or an unavailable backend
write nothing; inherited startup ownership on its own adapter is returned.
Case 7581 fails when the release call is removed. `check_runtime_failsafe`
gates the Apply/Reset/automatic-restore/startup call sites. Full daemon
orchestration remains outside the fixture.

## Linux failed-operation uncertainty (2026-10-27)

Source anchors: `tests/linux_restore_role_tests.cpp`,
`source/linux_daemon_state.h`, `source/linux_daemon.cpp`, `tools/fan_gates.py`.

Cases 7590-7594 pin the failed Apply/Reset rule: a state that started
uncertain keeps an UNCERTAIN record and stays uncertain after a clean
rollback; otherwise ACTIVE intent is restored or the record removed, and only
a failed rollback or record restore makes the state uncertain. Case 7592 fails
under the previous clearing rule. Fan gates require both operations and the
record restore to use the helpers. Daemon orchestration remains outside the
harness.

## Linux deferred fan handback (2026-10-27)

Source anchors: `tests/linux_fan_ownership_tests.cpp`,
`source/linux_fan_ownership.h`, `source/linux_daemon_snapshot_runtime.cpp`,
`source/linux_fan_runtime.h`, `source/linux_auto_restore_policy.h`,
`source/linux_auto_restore_runtime.h`, `tests/fan_runtime_followup_tests.cpp`,
`tests/linux_tui_gpu_target_tests.cpp`, `tools/fan_gates.py`,
`tools/apply_ceiling_gates.py`, `tools/linux_gates.py`.

Cases 7595-7599 defer the startup handback for an unusable backend, then run
it once the backend becomes ready: the owned adapter receives the counted
driver-auto write and the marker retires; a second resume and ownership
already assumed by a manual Apply write nothing. Case 7596 fails without the
deferral flag. Gates pin both readiness transitions ahead of their target
selection and keep the in-flight count before the write.

The 2026-10-27 follow-up moves request-driven recovery out of state reads.
Case 7630 covers one-shot untargeted backend discovery and a retry only from
an explicit Refresh. Case 7631 executes the worker performing deferred
handback before its normal poll. Cases 7632-7633 execute the post-preparation
authority predicate for reset guard, daemon uncertainty, pending ownership and
the selected target. The power/readback gates also require the first fan
attempt to participate in core recovery (5446-5448). Full daemon orchestration
remains outside the host-neutral fixture.

## Windows power write verification (2026-10-27)

Source anchors: `tests/regression_main.cpp`, `source/control_readback_policy.h`,
`source/gpu_backend_power.cpp`, `tools/readback_gates.py`.

Cases 7600-7602 pin the one-watt readback tolerance, including a rejected
off-target limit and unusable readings. Cases 7603-7606 accept NVML bus-ID
shapes and reject truncated, malformed, oversized and argument-injecting IDs.
Case 7607 pins the predicate that requires prior surface evidence before a
forced repair.
Gates require both write routes to verify the reported limit and the
`nvidia-smi` fallback to name the selected GPU and refuse before launch
without one. The fallback itself is not executed by the harness.

## Windows power write uncertainty and recovery (2026-10-27)

Source anchors: `tests/power_recovery_tests.cpp`,
`source/gpu_backend_power.cpp`, `source/main_gpu_rollback.h`,
`source/gpu_backend_apply_failure.h`, `source/gpu_backend_apply.cpp`,
`source/gpu_backend_reset_baseline.cpp`,
`source/main_service_apply_runtime.cpp`, `tools/readback_gates.py`.

Fixture cases 7621-7626 execute the production power setter and stock rollback
with a scripted driver. A write reaches the board before both post-write
getters fail; the attempt remains uncertain, rollback supplies the saved
default and verifies 100%, and no write reaches a driver without previous
surface proof. The final case proves saved constraints still refuse an
out-of-range repair.

Source gates require the write boundary to precede both NVML and fallback,
rollback and Reset to force an unverified repair, a sparse Apply without the
power domain to refuse, and a forced power-owning Apply not to be blocked by
the missing fresh readback. The fallback process and physical failure
injection are not executed.

Cases 7650-7657 execute absent NVML/fallback writers, an unresolved fallback
GPU and failed process creation. Those no-write outcomes preserve the previous
readback and leave unrelated Apply requests eligible; inherited uncertainty
or a preceding NVML write attempt remains uncertain. The fixture calls the
production unrelated-Apply precheck and replaces process creation with a
counted failure, so no external process starts. Case 7650 fails under the
prior unconditional uncertainty assignment.

## NVML device-ID matching (2026-10-27)

Source anchors: `tests/regression_main.cpp`, `source/gpu_selection_policy.h`,
`source/main_runtime_nvml.cpp`, `tools/readback_gates.py`.

Cases 7610-7613 pin the shared device-ID rule Windows now uses to bind NVML
to the selected NvAPI GPU: two different packed NVIDIA devices never match
(the former low-word clause matched any pair), bare, packed and reversed
spellings of one device do, and unknown or vendor-only IDs never match.
Gates require the Windows matcher to delegate to the shared helper and the
Linux extractor to reuse it.

## Windows memory recovery (2026-10-27)

Source anchors: `tests/memory_recovery_tests.cpp`,
`source/gpu_backend_memory_offset.h`, `source/main_gpu_rollback.h`,
`source/gpu_backend_apply_failure.h`, `tools/readback_gates.py`.

Cases 7550-7558 execute the production setter, stock recovery and failure
reporting with a scripted driver. Missing readback after an accepted write,
partial setter effects, repeated reset-verification failure, forced writes
and valid cached no-ops are covered. Memory uncertainty remains separate
from core-cap release and suppresses the verified-defaults notice. Apply and
explicit-Reset integration are source-gated; full service orchestration and
physical driver failures are not executed. Standalone entry point:
`GC_MEMORY_RECOVERY_FIXTURE_MAIN`.

Cases 7640-7645 execute the memory setter with graphics-only P-state data,
matching and contradictory memory clocks, and a missing stock denominator.
A graphics-only response leaves the write and repeated stock recovery
unverified even when cached zero matches the requested reset. Case 7640 fails
under the prior predicate. The fake driver's P-state projection follows the
production memory-clock calculation; no physical GPU writes are performed.

Cases 7660-7663 execute `reset_selected_gpu_write_evidence()`: memory and power
uncertainty, surface proof and scalar readbacks are cleared, rollback no longer
attempts the previous GPU's memory reset, and a target the previous GPU had
verified is written instead of skipped. Cases 7676-7678 execute the Apply
planner (`apply_plan_mem_offset_write()`) after that reset, with and without
inherited uncertainty, plus the fresh-evidence skip. Cases 7664-7669 execute the combined
unverified-write precheck for memory-only, power-only, both, and owning
requests, including the domain named in each refusal.

## Linux fan ownership target (2026-10-27)

Source anchors: `tests/linux_fan_ownership_tests.cpp`,
`source/linux_fan_ownership.h`, `source/ownership_handback_policy.h`.

Cases 7530-7545 execute production handback, pre-write ownership and record
decoding. They cover a non-default adapter, absent and ambiguous targets,
UUID replacement/movement, failed persistence, emergency fan duty, legacy
single/multi-GPU decisions, outstanding ownership and malformed records.
Cases 7560-7570 extend those executions across startup and later operations:
retained ownership refuses another adapter's Apply and Reset, matching recovery
retires it, matching manual-fan Apply durably assumes it, pending shutdown keeps
it, unavailable backends/targets and exhausted attempts preserve it, physical
identity mismatches refuse recovery, moved UUID matches remain usable, and an
explicit legacy Reset can name its adapter. Case 7560 fails without loaded
ownership retention. Source gates cover Apply/Reset preflight, shutdown routing
and pending lockout preservation; complete daemon orchestration remains outside
the fake-driver fixture.
`GC_FAN_OWNERSHIP_FIXTURE_MAIN` is the standalone entry point. Fake storage
and driver dependencies do not exercise physical GPU writes.

A bounded native Linux probe also exercises `source/linux_daemon_state.cpp`:
root-owned current-marker round-trip, v1 widening, overly broad permissions
and truncated records. No GPU APIs are loaded by that probe.

## Fan runtime scheduling and target authority (2026-10-27)

Source anchors: `tests/fan_runtime_followup_tests.cpp`,
`source/linux_fan_runtime.h`, `source/fan_runtime_policy.h`, `build.py`.

Cases 7520-7529 execute the production worker with explicit scheduling
boundaries: inactive-to-active Apply before wait, curve replacement before
an already-due poll, idle and ordinary polling, lock order, authoritative
target mismatches, known zero and stale-cache fallback. Windows call sites
carry per-fan validity independently of value and are source-gated. The fixture
runs on either host and has no timing assumptions or GPU writes. Its standalone entry point
is `GC_FAN_RUNTIME_FIXTURE_MAIN`. Live hardware scheduling is not exercised.

## Apply, directory and identity boundaries (2026-10-27)

Source anchors: `tests/advanced_apply_tests.cpp`,
`tests/clock_transition_tests.cpp`, `tests/debug_log_identity_tests.cpp`,
`tests/linux_gpu_selection_store_regression.cpp`, `tools/apply_ceiling_gates.py`.

Advanced cases 7500-7512 execute production ClkDomains writes and the production
transaction boundary with a scripted driver. They cover partial effects at each
setter, all requested cleanup, core-recovery invocation, failed cleanup ownership,
unrequested field preservation, preflight refusals and success. Core recovery
itself has a separate executing fixture; the complete apply orchestrator remains
outside the fake-driver fixture. Pascal scalar checks cover uniform/selective,
zero/negative/positive offsets, no-reset idempotence and other GPU families.
The runtime source gate pins both preflights before reset.

Identity cases 7490-7499 exercise the real scope with injected Win32 responses.
The fatal case runs in a child, must exit with `ERROR_CANNOT_IMPERSONATE`, and
is terminated and joined if it misses its bounded deadline. No actual service
identity failure or GPU mutation is induced. The native Linux store fixture
also exercises the component-by-component output-directory walk, including
privileged refusal and ordinary-user redirect compatibility.

Validation: full native Windows regressions and the plain deliverable build pass;
static analysis reports no new findings. Linux output fixtures execute under
ordinary and root identities. Negative controls reject each removed safeguard.
The six release archives match the freshly built binaries; current installers
and Linux packages are freshly produced. These checks perform no real GPU writes.

## Optional Linux GPU UUID selection

Source anchors: `source/linux_gpu_uuid.h`, `tests/linux_gpu_uuid_tests.cpp`.
Fixtures 7460-7481 cover normalized physical GPU UUIDs, same-card bus moves,
identical-card replacement and location reuse, duplicate identities, optional
query failures, retained identity, and the unchanged fallback without usable
UUID evidence. The policy is host-neutral; the restore-role suite runs it.
The backend forwards the optional binding on boot and resume; source gates pin
that forwarding, the query fallback and content-refresh preservation. Record
checks cover UUID checksum protection, disabled policies and absent bindings.
The 7450-7459 cases now build byte-exact frozen schema-3 predecessors, retaining
the first-generation compatibility re-read and the next generation's trusted
required role. Live physical GPU replacement remains hardware-unverified.

Actual legacy loaders and atomic UUID record round-trips also pass in a bounded
native Linux probe, including both outgoing role generations. Startup binding
captures the requested adapter even when telemetry shows a different adapter.
A negative control that discards UUID selection fails assertion 7462; the real
policy passes. Full regression tests, static analysis with no new findings,
and the plain deliverable build pass. No live GPU mutation is used by these checks.

Last verified: 2026-10-24.

## Windows-hosted native Linux execution (2026-11-13)

Source anchors: `tools/security_gates.py` (`run_linux_fixtures`, `LINUX_FIXTURES`),
`build.py` (`_gate_ctx`, `_run_zig_link`, `SANITIZER_FLAGS`),
`tests/regression_main.cpp`, `tests/posix_test_environment.h`.

The complete C++ harness and the Linux socket, crash-report and GPU-selection
store fixtures executed successfully under an existing WSL environment. The
ELF binaries used the pinned Windows Zig toolchain and the repository's declared
fixture translation units, with its undefined-behavior sanitizer flags appended
to each audited link command. A bounded, non-dumpable overflow probe confirmed
trapping instrumentation, while its explicitly unsanitized negative control
exited normally; runtime handler symbols are not required in this configuration.
Every native regression process exited zero. This supplements the ordinary Windows suite,
which still cross-links Linux fixtures without executing them automatically.

For repeat verification, retain `run_linux_fixtures` outputs in an ignored
workspace directory, using its declared link commands and the same
`SANITIZER_FLAGS`. Execute the resulting three fixtures and
`fan_curve_regression_linux_check` in WSL; the latter takes an absolute scratch
configuration path. Use native Linux temporary storage rather than a Windows
mount for permission and socket fixtures. Give each process an explicit timeout,
own its process group, verify no children remain, and remove the owned scratch
directory. A fixture's blocked exit remains a failure, never a successful run.

No GPU backend was initialized and no GPU write was requested. WSL execution
does not establish the private NVIDIA driver ABI or workload stability. Native
ARM64 execution remains separate from these x86-64 results.

## Host-clang libstdc++ parity for the Linux ASan and fuzz steps (2026-11-18)

Source anchors: `tools/security_gates.py` (`posix_test_compiler`,
`host_fuzz_compiler`, `run_fuzz_targets`), `tools/regression_sources.py`,
`.github/workflows/ci.yml` (`linux` job).

Windows `--test` and the Zig-built Linux `--test` use libc++; the Linux
`--test --asan` and `--fuzz` steps compile with the host `clang++` against
libstdc++. A test that names `std::strcmp`, `std::snprintf` or
`std::make_unique` without including `<cstring>`, `<cstdio>` or `<memory>` still
compiles under libc++ and fails only in the Linux ASan step, which a Windows-only
run never shows. Rule: every test translation unit includes the standard header
for each `std::` facility it uses.

Cheap parity check from a Windows host with a WSL distro that has `clang++`:
compile each entry of `REGRESSION_SOURCES` plus `tests/regression_main.cpp` with
`-fsyntax-only -std=c++17 -fno-exceptions -fno-rtti -Isource -include
source/win32_compat.h`. A WSL-native clone with the pinned toolchain fetched can
run `build.py --test --asan`, `--fuzz` and `--target linux` as CI does. Read the
build script's own exit status, not a pipeline's: a `tee` in the pipe hides it.

The `linux` and `release-packaging` jobs did not get past "Set up Python" from
2026-11-05 until the runner image was pinned (see `build.md`, "CI release
gates"), so Linux ASan, fuzz, tidy and packaging results for that window were
never produced by CI.

Toolchain caveat: a rolling host clang 22 (WSL) with `-fsanitize=address,fuzzer`
reports `alloc-dealloc-mismatch (operator new vs free)` for any
`new (std::nothrow) T` released with `delete`. A ten-line program with no
repository code reproduces it (throwing `new` is fine), and it aborts the
`profile_codec` fuzz target on its first input there. CI's Ubuntu 24.04 clang
18.1.3 does not show it: the first full Linux run on that image passed every
step, including that fuzz target. Treat the WSL abort as a runtime defect of that
local clang, not a repository bug, and do not replace the nothrow allocation in
`profile_bank_decode` (plain throwing `new` would terminate under
`-fno-exceptions` instead of failing cleanly on out-of-memory). Re-check if CI's
clang major version changes.

## Linux agent sandbox execution

Source anchors: `tests/posix_test_environment.h`,
`tests/linux_transport_regression.cpp`, `tools/security_gates.py`
(`FIXTURE_EXIT_ENVIRONMENT_BLOCKED`, `finish_environment_blocked()`),
`tools/linux_gates.py` (`check_crash_report`).

A restricted Linux runner (an agent's bubblewrap/seccomp sandbox) typically
mounts `/tmp` read-only, sets `$TMPDIR` to its writable temp area, blocks
the network, and refuses `socket(AF_UNIX)` with EPERM while still allowing
`socketpair()`. The suite handles each one:

- Scratch files: the POSIX fixtures and the pure harness's CLI-log test create
  them under `gc_test_temp_base()` (`$TMPDIR` when absolute, else `/tmp`);
  socket directories fall back to `/tmp` if `$TMPDIR` would overflow
  `sun_path`. A gate forbids `"/tmp/` literals in those test files.
- Network: only needed the first time, to fetch the pinned toolchains; later
  runs use the cached `llvm-mingw-linux/`, `zig/` and `seven-zip/` trees.
- Unix sockets: the transport fixture runs its socketpair cases, skips only
  the listener/accept/socket-permission cases, prints why, and exits 120.
  The runner reports it `BLOCKED by the environment`, runs every other stage,
  and ends with `Regression tests INCOMPLETE ...` and exit 120. That is never
  a pass.

So `python build.py --test` inside the sandbox proves everything except the
named-socket cases. A commit gate still needs the full verdict: rerun the
same command outside the sandbox (in Claude Code, the Bash tool's sandbox
bypass, which goes through the permission prompt) and confirm `Regression
tests passed`. Do not weaken the probe or treat exit 120 as success.

Deliberate crashes: the crash-report fixture's child calls
`prctl(PR_SET_DUMPABLE, 0)` before its real SIGSEGV. `RLIMIT_CORE=0` alone
does not stop a piped `core_pattern`, so every run used to land in
systemd-coredump and raise a desktop crash notification (gated).

Last verified: 2026-10-24 (Arch, Claude Code sandbox: exit 120 with only the
transport fixture blocked; unsandboxed: passed; no new coredump entries).

## Windows agent sandbox execution

Source anchors: `build.py` (`run_regression_tests()`),
`tests/security_audit_tests.cpp` (`claim_protected_directory_tests()` and the
shared-bank hardlink fixtures), `AGENTS.md` ("Build, diagnostics, and tests").

The full native Windows suite needs a process token that can exercise the
real filesystem-security contract. An agent sandbox can deny a rename or a
protected-directory operation even inside a writable workspace. Redirecting
temporary files alone does not remove those token restrictions. A failure
such as 6221 or 6606 in that environment does not establish a product defect;
inspect the fixture's diagnostic and rerun through the approved route.

When running from Codex's restricted Windows sandbox, **start the full suite
with `exec_command` using `sandbox_permissions="require_escalated"`**, with a
justification that the native DACL/hardlink fixtures need normal Windows
filesystem permissions. Keep the configured approval or Auto-review policy
in charge of that request. The tool option requests execution outside the
agent sandbox; it does not require changing global settings or starting an
administrator shell. See the [official Windows sandbox documentation](https://learn.chatgpt.com/docs/windows/windows-sandbox).

Use a workspace-local scratch directory for this one process and its children:

```powershell
$regressionTemp = Join-Path (Get-Location) 'build-tmp\agent-test-temp'
New-Item -ItemType Directory -Force -Path $regressionTemp | Out-Null
$env:TEMP = $regressionTemp
$env:TMP = $regressionTemp
python build.py --test
```

The shell invocation containing this snippet must use the approved route;
running it in an ordinary sandboxed shell is insufficient. Keep large output
in an ignored build log and inspect its final verdict. Confirm exit 0 and
`Regression tests passed`, including the native Windows named-pipe fixture,
Linux cross-link checks, and source/Python checks. If approval is denied or
unavailable, report that the full run is blocked and retain the diagnostic.
Do not skip fixtures, weaken assertions or permissions, substitute a Linux
run for native coverage, or launch a nested shell to evade the sandbox.

Last verified: 2026-10-24. The unchanged suite failed at protected-directory
assertion 6606 under the restricted token and passed in full through approved
execution with workspace-local temporary files. This is a launch prerequisite,
not a promise that future test failures are environment failures.

## Linux durable restore target role (2026-10-24)

Source anchors: `tests/linux_restore_role_tests.cpp`,
`source/linux_daemon_location_schema.h`, `source/linux_gpu_selection.h`,
`tools/persistence_gates.py`, `tools/linux_gates.py`.
7440-7447 (added when the legacy role became `unrecorded`): a legacy boot
profile on a single GPU moved from bus 7 to bus 6 resolves for writes and
re-binds as advisory, all three schema-1 widening paths keep `unrecorded`, and
the aborted-restore remedy text per trigger. 7450-7459: the first role
generation's `required` is re-read as `unrecorded` and boots on the moved GPU,
advisory survives, a current-version `required` and tampered bytes are not
re-read, and a disabled policy of that generation still loads. 7424 now also checks that a legacy
target among two same-model adapters off its bus stays unresolved and that the
exact location still picks among twins.
7420-7422 cover current state/startup role persistence, the backend init
write decision after a twin disappears, role checksum protection and invalid
role rejection. 7423-7425 migrate the frozen 1176-byte state record without
changing its settings or operation identity, apply the role-less location
rule and reject a checksum mismatch. 7426-7429 migrate the 1236-byte startup record, preserve
its settings/name/slot, reject a future version or incoherent disabled record,
and clear payload for a valid disabled policy. Existing schema-1 fixtures
continue to cover older memory-unit conversions. A focused negative control
that replaces the backend role with UNRECORDED fails at 7421. Source gates
cover runtime forwarding and content refresh. The full Linux daemon and a
hardware upgrade/resume are not executed by these host-neutral units.

## Linux TUI write target (2026-10-24)

Source anchors: `tests/linux_tui_gpu_target_tests.cpp`,
`source/linux_tui_authority.h` (`linux_tui_shown_gpu_write()`,
`linux_tui_gpu_adoption()`), `source/linux_tui_refresh.cpp`,
`tools/linux_gates.py` (`check_gpu_location`).

Cases 7571-7574 execute selector steps and refreshes through the same production
code with a scripted daemon: three-adapter held-state recovery, cycling past
multiple refused adapters without per-tick retries, busy-switch retry,
disconnect/reconnect adoption and reverse cycling. The chosen adapter advances
before switch success, while Apply/Reset remain gated on the adapter shown.
Case 7571 fails before the selector change. No physical GPU writes or timing
assumptions are involved.

7400-7402 drive the pure policy: a selection that names a GPU writes only
while exactly that GPU is shown, otherwise the TUI switches or holds for
active settings (7400); no selection defers to the daemon (7401); an
unresolved one never switches and stops writes (7402). 7403-7408 run the real
`tui_refresh_service()` and `tui_configured_gpu_allows_write()` (the TU
`#include`s `linux_tui_refresh.cpp`, with its client collaborators mocked)
against a scripted daemon that refuses to select another GPU while it holds
active settings: `--gpu B` switches before the first frame (7403, failed
before the fix: the TUI showed and wrote A); a record whose switch is held by
A's active settings blocks Apply/Reset/bind and switches once they are gone
(7404); a busy switch blocks writes and is retried (7405); a hold announces
itself once (7406); the selector's targeted refresh is not undone (7407); an
unresolved record never switches, and no record writes the daemon's GPU
(7408). 7409 pins the order of what keeps a shown-elsewhere selection from
switching (active settings, staged draft, unchanged refusal) and every daemon
fact a recorded refusal depends on; 7430 the selector origin. 7431-7436 run
the real refresh and `tui_select_gpu_step()`: a hold is left by selecting the
held GPU, resetting it and selecting the wanted one (7431, fails when the
selector steps from the daemon's selection); an answered refusal is not asked
again until the daemon's state changes or the user refreshes (7432, fails when
refusals are not recorded); a refusal is never reported as "busy" (7433); a
staged draft defers the switch (7434); a malformed record says why after an
offline start and after every reconnect (7435); a changed resolution problem
is announced again (7436). Not covered: a real daemon, and the click-to-action
mapping in `linux_tui_actions.cpp` (source-gated).

## VF point visibility independent of temperature (2026-10-24)

Source anchors: `tests/vf_point_visibility_tests.cpp`,
`source/vf_point_visibility_policy.h`, `tests/regression_main.cpp`,
`tools/ui_gates.py` (`check_vf_point_visibility_is_drift_free`).
Fixtures 7380-7389 model an RTX 5070 table (fixed voltages, 180 MHz floor,
ramp starting at ci 45 warm and ci 47 cold). 7380 proves the fixture
reproduces the report under the former rule (two points fewer cold); 7381-7382
require the same visible set cold and warm (the former rule fails 7381,
checked by compiling the file against it); 7383-7384 every point from 700 mV
up is visible, floor included; 7385 the 540 mV table-end placeholder stays
hidden; 7386 unpopulated entries never show; 7387-7388 the inclusive 700 mV
edge; 7389 frequency never changes the answer. Not covered automatically: the
GUI rebuild itself (the grid layout on a real window). 7390-7392 exercise
profile editor projection under the listed-point rule (2026-11-12): unlisted
and unpopulated points lose mask, MHz and provenance together, writable
points just below 700 mV are kept, and a flat floor below 700 mV is dropped.
The source gate requires the real loader to use
`vf_filter_unlisted_editor_curve_points()` behind the existing
editor-only/live-curve guard; ownership reads keep their saved intent.

## Curve planner, writable points, detection, Save and round trips (2026-11-12)

Source anchors: `tests/curve_plan_tests.cpp`, `tests/curve_plan_fixtures.h`,
`source/curve_feasibility_plan.h`, `source/vf_writable_point_policy.h`,
`source/vf_flat_tail_recognition.h`, `source/profile_save_policy.h`,
`tools/apply_ceiling_gates.py`, `tools/ui_gates.py`.
Synthetic fixtures keep only the numeric relationships of the reported cases:
an 80-point Pascal table (point 22 at 662.5 mV with a 1050 MHz stock base,
point 67 at 1125 mV) and its external 1000 MHz flatten from point 21 with
sub-MHz jitter and an exact-kHz run over 67..79; Blackwell-shaped linear
tables for the 2400 MHz anchor and 1425 MHz tail cases; the RTX 5070 floor.

- 7800-7816 writable points: floor binding frozen per topology (cold/warm),
  listed counts (RTX 87, Pascal 80), target status for floor, foreign,
  unpopulated and invalid indices, the profile projection, topology keys.
- 7820-7827 DETECT-01: the old exact-first detector anchors the Pascal
  flatten at 67, the new one at 21 (tolerant, plateau 1000, 58 tail points);
  Green Curve's own flatten is still found at its own anchor; floor points are
  never candidates. Mutation check: restricting candidates to >= 700 mV fails
  7821.
- 7840-7872 PLAN-01..08: anchor above range with the anchor-only estimate;
  tail unreachable with first, worst, count and lower bound; prefix refusal at
  hidden point 22 with the below-700 sentence; a typed prefix point proven
  over a shaped curve; a shaped outgoing curve conditional, accepted after the
  reset; range source in the message; asymmetric, zero-width and inverted
  ranges; sub-700 mV anchors accepted where writable and floor, foreign and
  missing points refused; evidence classes; issue capacity (8 plus omitted
  count).
- 7880-7884 SAVE-01: unsaved programmed points counted (58, first 22), the
  notice choice, the inferred pre-anchor count; 7894-7899 isolate unowned
  external flat tails and external `freqOffsets` from `locked*` / `preTailInferred`
  while preserving Green Curve's own applied/captured pre-tail intent.
- 7885-7889 ROUND-01: detected anchor -> slot -> stock -> plan is
  representable before and after the reset; the old anchor is refused at
  point 22.
- 7890-7893 UI-01: the layout plan at 55, 80 and 128 points for every DPI at
  the minimum viewport, the graph axis floor, legacy flags read by the 700 mV
  rule.

Not covered: no fake-driver harness drives the real Windows or Linux apply,
so zero-setter refusal rests on these pure tests plus the order gates
(planner before `ApplyClockCeilingGuard`, before reset-to-stock, and before
`linux_execute_transaction()`); no Pascal hardware capture yet.

## Prepare compatible curve, operation A (2026-11-12)

Source anchors: `tests/curve_prefix_repair_tests.cpp`,
`tests/curve_plan_fixtures.h`, `source/curve_prefix_repair.h`,
`source/curve_prefix_repair_message.h`, `tools/apply_ceiling_gates.py`.

- 7900-7909 HELP-01: Pascal at stock, an old slot's 1000 MHz flatten at
  point 67 plus typed points (950 MHz at 40, 1400 at 30, 700 at 10): 46
  points lowered (41..66 to the plateau, 20..39 to the typed 950 above them,
  hidden points 20..24 included), none raised, anchor and plateau kept, the
  repaired draft typed-only and non-decreasing, re-planned representable
  before and after the reset; preview text (count, span, lowest voltage
  first, "... and 38 more") and the bounded `curve-prepare:` log.
- 7910-7915 HELP-02: a -500 MHz minimum stops point 66 (needs -955 MHz); an
  RTX 5070 floor point (725 mV, 180 MHz) cannot come down to 150 MHz; a
  projected point nearer the anchor does not hide the floor. The draft stays
  byte-identical in every refusal.
- 7920-7922 projected and GPU-offset-covered points report conversion
  required; 7925-7926 a shaped estimate reports baseline required; 7928-7930
  a repair that cannot fix an independent tail is UNRESOLVED; 7932-7933
  not needed at the true anchor, no lock, floor anchor.
- Mutation check: dropping the floor test from the repair fails 7914.

Not covered: the GUI dialog and the `EN_CHANGE` typing path on a real
window (source-gated: intercept before queueing, no writer names). HELP-03
to HELP-08 (conversion preview, closest-target search, stale revisions,
restore of an accepted repair) are not implemented yet.

## Linux VF baseline reset and curve/plateau verification parity (2026-11-12)

Source anchors: `tests/linux_vf_write_tests.cpp`, `source/linux_backend_vf_write.h`,
`source/linux_curve_targets.h`, `source/linux_backend_apply_context.h`,
`source/linux_backend_mutation.cpp`, `source/curve_point_verify_policy.h`.

- 7940 an out-of-range write target is refused outright (no setter call);
  the write-time silent clamp is gone, so a target the shared planner
  already proved representable cannot be silently altered at the surface.
- 7941-7944 `linux_build_curve_targets()`'s absolute/offset-intent tagging:
  an explicit typed point is absolute-intent at its own MHz; the same point
  marked `curvePointFromGpuOffset` is offset-intent; a flatten anchor and its
  uniform-minimum-offset tail points are both absolute-intent at the lock
  MHz; a hard lock's tail (anchor included) is written but never
  absolute-intent, matching Windows' APPLY-04 pin-is-the-contract rule.
- 7945-7948 `linux_verify_curve_absolute_targets()`: within tolerance passes,
  a far-off readback fails with a detail message, a masked absolute point
  with no fresh readback fails, and an offset-intent point is never checked.

Not covered: no fake-driver harness drives the complete `linux_backend_apply()`
transaction, so the reset-then-rebuild-then-verify sequence and the gating of
`LINUX_MUTATION_LOCK`'s ceiling release on a verified curve are proven by
reading the phase order (§ the comments in `linux_backend_mutation.cpp`) and
by the pure functions above, not by an end-to-end fixture; no Linux hardware
run under load yet.

## Authoring document, point intent and unit conversions (2026-11-12)

Source anchors: `tests/profile_document_tests.cpp`, `source/profile_document.h`,
`source/profile_point_intent.h`, `source/tuning_units.h`. See
[profile-document.md](profile-document.md) for the type summary and open
questions (no runtime/IPC/disk consumer exists yet; these are the only
exercising code).

- 7960-7977 power ratio and Hz/kHz conversions: a captured 249000/250000 mW
  pair reduces to 249/250 and resolves back to 249000 mW on the same
  default; resolving against a different default that does not divide
  evenly reports conversion-required, not a silent round; a user percentage;
  invalid (zero/negative numerator or denominator) construction never
  invents a ratio; a checked multiply overflow and an invalid destination
  default both refuse rather than wrap; the scale-2 Pascal half-kHz
  remainder (15000500 Hz) is reported, not silently narrowed to a clean kHz
  value.
- 7980-7989 point intent: each kind's own structural-validity rule (an
  absolute point needs a nonzero target; a captured zero is valid and
  distinct from absent); canonicalization clears every payload field a kind
  does not own; semantic equality ignores the observed-frequency preview but
  still catches a real payload difference; typing an absolute MHz value
  converts the point and drops captured authority.
- 7990-8000 document: an empty document and a mixed absolute/projected/
  captured-zero document with hidden sub-700 mV topology are structurally
  valid; an absurd absolute target is still structurally valid (only
  planning judges feasibility); duplicate topology identity and a lock
  anchor that does not reference a topology point in the document both
  refuse; a power intent present without a valid ratio refuses; a moving
  point preview, and a fan-only edit holding the rest of the document
  constant, never break semantic equality; a retyped point does.
- Mutation check: disabling the captured-offset comparison in
  `profile_point_intent_semantically_equal()` fails 7988.

Not covered: everything downstream of this document (schema migration,
capture, the portable codec, destination mapping, bank import/export) --
none of it exists yet.

## Linux GPU selection across PCI bus renumbering (2026-10-22)

Source anchors: `tests/linux_gpu_location_tests.cpp`,
`source/linux_gpu_selection.h`, `tests/regression_main.cpp` (614-618),
`tools/linux_gates.py` (`check_gpu_location`).
Fixtures 7340-7355 drive `linux_resolve_stored_gpu_target()`: the single-GPU
bus move with a role-less record (7340; the removed exact resolver returned
-1), a different model or board never resolving under any role, distinct
models moving only with a recorded advisory role, identical twins failing
closed, bare locations and location-less models, duplicate live locations,
NvAPI word order, and an unreadable live model. 7356-7360 cover the backend
init write decision (7357: a different model on a one-GPU system no longer
receives the stored intent, which the old `adapterCount == 1` shortcut
allowed). 7361-7362 model the daemon's resolve-then-compare request check.
7363-7367 cover role selection and the shared role parser; 7368-7370 bound the
diagnostic line. 7371-7379 (2026-10-23) drive the client's `LinuxConfiguredGpu`
gate: a `required` twin record whose card was removed is NOT_PRESENT (7371),
the daemon's role-less resolver and the untargeted lone-adapter init would
both reach the remaining card (7372, the reason for the gate), and every
unresolved status stops a write while a read goes untargeted (7373); resolved
and explicit selections send the live adapter (7374-7375), an unvalidated
record resolves once adapters arrive (7376), not present is final (7377),
twins without the stored location are ambiguous (7378), and every status has
a log name and reason (7379). 7410-7414 (2026-10-24) classify config.ini's
`[gpu]` record: no keys is no record (7410), a complete record parses (7411),
a truncated or zero location, a misspelled role or a role without a location
is MALFORMED and leaves the outputs alone (7412; each loaded as no record
before), MALFORMED stops writes, is final and `--gpu` replaces it (7413), and
the shared BDF parser keeps the `--gpu` bounds (7414). The old 614-618
assertions now run against the new resolver with the `required` role. Not covered automatically: config.ini
persistence of the role in the pure harness (`load_linux_gpu_selection()` /
`save_linux_gpu_selection()` moved from `linux_port_profiles.cpp` to
`linux_gpu_target_config.cpp` on 2026-10-24; the native fixture
`tests/linux_gpu_selection_store_regression.cpp` now saves and loads the
record on a real Linux filesystem: created when missing, other sections kept,
and an over-limit or mode-0200 config.ini left byte for byte with "not
overwritten" -- the pre-fix save fails five of its assertions; it runs on
Linux hosts and is cross-linked elsewhere), the snapshot-fetching client
wrapper (same file; source-guarded, checked once with a mocked daemon on
2026-10-23), and any run on real renumbered hardware. The TUI
adoption is executed since 2026-10-24 (7400-7409, "Linux TUI write target").

## GPU selection across PCI bus renumbering (2026-10-22)

Source anchors: `tests/gpu_location_role_tests.cpp`,
`source/gpu_selection_policy.h`, `source/configured_gpu_selection.h`,
`source/config_utils.cpp`, `tests/regression_main.cpp`, `build.py`,
`tools/security_gates.py`.
Fixtures 7300-7316 drive the pure resolver: the reported single-GPU bus move
with a role-less record (7300; NOT_FOUND on the previous resolver, checked by
compiling the scenario against the previous headers), a unique model followed
among different models, identical twins failing closed, an added identical
card, model/subsystem mismatches, an unreadable live location, duplicate live
locations, role selection, the move table and role-aware equality. 7317-7319
bound the diagnostic line. 7320-7329 (native Windows only: Win32 INI storage)
round-trip the `[gpu]` record: a role-less record resolves after the move, both
roles parse case-insensitively, an unknown role is malformed, and the
serializer writes the role only beside a valid location. The native and Linux
cross-linked harnesses compile the file; the persistence half is `_WIN32` only.
Not covered automatically: the GUI-side record refresh
(`maintain_configured_gpu_selection_record()`) and the logon path against a
real renumbered bus.

## Stable 0.30.0 update eligibility (2026-10-22)

Source anchors: `tests/update_release_030_tests.cpp`,
`source/update_manifest_policy.h`, `tests/diagnostics_followup_tests.cpp`,
`build.py`, `tools/security_gates.py`.
Fixtures 7290-7295 execute the production parser, decision and filename policy
for the floorless 0.30.0 release shape. Both Windows architectures offer it to
every public updater-bearing release, treat 0.30 and 0.30.0 as current, reject
newer installed versions and preserve the exact three-component asset names.
The native and Linux cross-linked regression harnesses include the fixture.
This adds release coverage without changing runtime behavior or diagnostics.

## GPU-family wire representation (2026-10-22)

Source anchors: `source/gpu_core.h` (`GpuFamily`),
`source/service_protocol_validation.h`, `tests/gpu_family_wire_tests.cpp`,
`tests/diagnostics_followup_tests.cpp`, `build.py`, `tools/security_gates.py`.
Like `LockMode`, `GpuFamily` has a fixed `int` underlying type: every 32-bit
wire pattern is safe to load before semantic range checks reject it. Its
four-byte representation and the protocol layouts stay unchanged. An enum
without a fixed type can trigger undefined behavior in the range check itself.

Fixtures 7280-7284 inject raw bytes into snapshot and adapter families, covering
negative values, range boundaries, the sanitizer-reported value and integer
extremes. They reject malformed full responses and payload-free refusal shapes,
and accept every valid family twice. Both native and cross-linked regression
harnesses include them. A standalone `GC_GPU_FAMILY_WIRE_FIXTURE_MAIN` build
links `fan_curve.cpp` and `config_text_utils.cpp`; the pre-fix Linux UBSan run
failed in the production envelope validator and the fixed ASan/UBSan run passed.
The pure validator adds no runtime logging: existing invalid-envelope diagnostics
and sanitizer field locations remain the useful failure evidence.

## Path redaction and command fragments (2026-10-22)

Source anchors: `source/log_path_redaction.h`,
`tests/diagnostics_followup_tests.cpp` (7040, 7049-7050).
The production-header cases cover Unix root files, root entries named like
switches, first components containing spaces, quoted paths and the existing
Windows/Unix forms. Exact-output controls retain recognized command switches
and their exit fields. Command context stops at prose, arguments, quotes,
semicolons and line boundaries, so a later path is independently redacted.
The formatter adds no runtime logging because its own diagnostics would recurse
through the logging boundary; existing diagnostic fields remain the useful
observation. These cases run in the regular and sanitizer regression harnesses.

## Restart snapshot retirement (2026-10-22)

Source anchors: `tests/restart_snapshot_cleanup_tests.cpp`,
`source/restart_snapshot_file_win32.h`, `source/main_service_recovery.cpp`,
`source/main_service_persist.cpp`, `tools/crash_artifacts.py`.
Native Windows fixtures 7190-7195 execute the production handle fingerprint and
cleanup helpers. They cover a matching snapshot, each changed identity field,
an authorization pinned while ordinary startup's read/delete fails, replacement
before snapshot open with identical bytes and timestamp, replacement while the
old snapshot remains open, invalid/empty/oversized input, and deletion failure.
All interleavings use explicit file operations without sleeps. A standalone
`GC_RESTART_SNAPSHOT_FIXTURE_MAIN` build runs the same fixture. The regular and
ASan harnesses include it; non-Windows hosts compile a no-op native entry point.
These tests establish file ownership and retirement, not live SCM recovery.

## Scalar measurement retention and curve rebuild identity (2026-10-17)

Source anchors: `tests/scalar_shift_retention_tests.cpp`,
`source/gpu_backend_apply_scalar_shift.h`, `tests/regression_main.cpp`
(6890-6894), `source/linux_curve_targets.h`, `tools/apply_ceiling_gates.py`.
The scalar fixture executes production measurement, retained-evidence
preflight/resolution and target building across successive applies. It covers
full, partial, zero and negative shifts; typed neighbours; absent or stale
evidence; changed scalar values and voltage topology; newly populated points;
and sparse requests retaining the uniform scalar. Both native and cross-linked
regression harnesses include it. Source gates bind preflight to the pre-write
boundary and require invalidation at GPU-session and scalar-write boundaries.
Linux rebuild tests reject equal-count point replacements and changed cleanup
masks or voltage topology while allowing temperature-dependent frequencies.
The equal-count assertion failed before the implementation fix. These are
hardware-free software-contract tests, not GPU stability acceptance.

## Release and packaging input review (2026-10-01)

Source anchors: `tools/update_manifest_tools_tests.py`,
`tools/release_post_tests.py`, `tools/release_renew_tests.py`,
`tools/arch_recipe_checks_tests.py`.
Signing-input regressions execute through the signer's self-tests (`--test`),
and publication/renewal fixtures execute through release-manifest gates.
Non-latest publication fails before download/sign/upload, including dry-run;
channel changes during signing prevent upload for both publisher paths.
Canonical native version rules and manifest duplicate/unknown-key/asset bounds
are covered. Malformed renewal rejects before reading a private key. All keys,
network calls and release publication in orchestration fixtures are mocked.

The simulation seen-version editor has byte-exact fixtures for ANSI/UTF-8
text, CRLF/LF/CR and mixed line endings, and an unterminated final line. It
also records the pre-simulation file/section layout and proves that restoring
an absent key removes only scaffolding the editor created, including a
simulation-created file, while an unrelated `[updates]` setting added during
the simulation survives. A deterministic lock
fixture completes another edit before acquisition and asserts that the
subsequent read/write stays inside the shared mutex. Native Windows tests prove
exclusion and release (including exception unwinding) on a scratch mutex; a
contract check ties its name and descriptor to `source/config_utils.cpp`.
The restore runs with the owning service stopped: a fake service records
the seen value at each stop/start (stopped before the write, started after
it), and the suite covers no write under a service that did not stop, a
restart after a failed write, a stopping service waited for but not
restarted, the elevated-child report round trip, and the SCM wait verdicts of
`tools/windows_service_control.py` (constants asserted equal to
`service_scm_wait_policy.h`). Mutation-checked: with the old file-only write
three of these fail. The restart carries the applied settings across it like
setup does: `ServiceRestartTests` asserts the capture -> stop -> start ->
re-apply -> discard order and every failure path (export failed: nothing
stopped or written; nothing applied; failed re-apply; failed write; start
failure), and `SettingsTransferTests` the exit-code taxonomy, verbs,
timeouts and snapshot cleanup, with constants asserted equal to
`settings_transfer_exit_policy.h`, `installer_apply.cpp` and
`installer_util.cpp`. Mutation-checked: without the carry-over six of the
seven fail. Each test class patches the service controller and the transfer
in `setUp`, so no test reaches the real SCM or CLI; the native tests only
query (SCM state/config, the Program Files known folder). Source:
`tools/simulate_release_tests.py`, `tools/simulate_release_restore_tests.py`,
`tools/windows_service_tools_tests.py`, `tools/windows_config_lock.py`,
`tools/windows_service_control.py`, `tools/windows_settings_transfer.py`;
verified 2026-10-22. Linux CI injects a lock only for the byte-editor
fixtures; the native fixtures are Windows-only.

Arch recipe checks run through Linux packaging source gates on every host.
They verify actual local source bytes and real remote checksum pins, with
fixtures for changed resume-service bytes and missing/unpinned source digests.
Both checksum drift and the source recipe's SKIP failed before their fixes.
Native WSL Arch `makepkg --verifysource --nodeps` additionally established
incorrect published binary pins. Both published tarballs were provenance-
verified against the reviewed release/workflow before correcting the pins;
source plus both binary architecture verification now passes. This does not
install a package or replay GPU operations. Final produced Arch packages were
inspected for the exact resume-unit bytes and mode 0644.

## GUI automatic-apply notice delivery (2026-10-17)

`tests/gui_auto_restore_notice_tests.cpp` (6840-6851) includes the production
`source/gui_auto_restore_notice.h` with status/tray sinks. It covers a failure
already adopted before window creation, repeated snapshots, delayed and
refused shell delivery, cancellation after Apply, Reset's silent downgrade,
the neutral no-record text used for explicit and non-apply safety lockouts, and
the once-per-process causeless balloon. It runs in the regular regression
harness through `tests/diagnostics_followup_tests.cpp`, is cross-linked on
Windows for Linux, and can run alone with `GC_GUI_NOTICE_FIXTURE_MAIN`.
The first startup-failure assertion failed against the original header.
`tools/log_gates.py` pins notice delivery after READY projection and both
startup status handlers. The fixture executes notice behavior; full window
adoption and a real logon failure remain live acceptance cases.

## Post-0.27.0 review follow-ups (2026-10-01)

Source anchors: `tests/review_followup_tests.cpp` (6250-6277, linked into the
regression harness from `build.py`'s harness list), `tests/service_install_tests.cpp`
(6222-6241), `tests/linux_transport_regression.cpp` (67-75),
`tools/release_renew_tests.py` (run by `release_post.run_self_tests()`, hence
by `--gates`/`--test`). They cover the freshness refusal classification, the
Linux atomic writer's path/temp-name rules, recovery from leftover installer
temporaries (and that a non-empty directory obstruction is still refused), the
client reading a busy refusal in both close/write orders, and the renewal
command's refusal arms (non-latest release, unverified v1, installer mismatch,
provenance, altered v1, envelope over other bytes, bad new signature, dry run,
anonymous corruption). The Linux fixture and an ad-hoc writer probe were also
EXECUTED under WSL Arch on the Windows dev host (user and root); CI remains the
standing Linux runner. The shared-bank re-proof state machine is covered by
source gates only (`check_audit_finding_gates`), not an executing test.
The StringCchCopyA/HRESULT compatibility shim suite (6270-6277) exercises
safe copy, empty string, exact-fit buffer, truncation to NUL, zero capacity,
and SUCCEEDED/FAILED evaluation under both platforms. In addition,
`tools/security_gates.py` cross-links the full regression test harness
(`regression_main.cpp` and test units) for `x86_64-linux-gnu` via Zig on
non-Linux hosts during `--test`, preventing Linux build regressions from
reaching CI unnoticed.

## Audit regressions (2026-10-01)

Source anchors: `tests/security_audit_tests.cpp`,
`tests/installer_fuzz_harness_tests.cpp`, `tests/service_install_tests.cpp`,
`tests/linux_transport_regression.cpp`, `tools/update_freshness.py`.
The archive harness regression executes the ACTUAL fuzzer entry point with
parser-observation wrappers. It requires both archive/footer accepted paths,
footer execution on short inputs, and the formerly masked zero-file-count
heap overflow case under ASan. This specifically detects dead harness coverage,
which ordinary parser tests cannot detect. Independent tail steering and footer
bytes are seeded; the update-manifest target also fuzzes the freshness parser.

Other focused regressions exercise strict expiry and skew, mandatory-envelope
refusal, account leases before any pipe read, named-principal/null DACLs,
unproven bank content removal, hard-link refusal, exclusive temporary collisions
(refusal since replaced by discard-once recovery, see the section above), EINTR/partial
record reads, saturating quota charges and refill on admission. Signer self-tests
force an r=0 retry with a distinct second RFC 6979 nonce. Release publication
fixtures cover all four assets and dry-run prerequisites. Linux refusal uses
the production nonblocking busy helper in a native socket-pair fixture.
Desktop escaping tests assert both required decoding layers; Linux source gates
execute the actual Bash substitutions with controlled quotes/backticks/dollars/
backslashes/percent and spaces, without running installation.
Platform limits remain explicit: Linux fixtures cross-link only on Windows;
SYSTEM/elevated updater/installer and real GPU behavior were not exercised.

## Test approach

The 2026-09-23 Pascal locked-clock fixture in
`tests/clock_transition_tests.cpp` makes both set and reset return
`NVML_ERROR_NOT_SUPPORTED`. It covers VF FLATTEN and no-lock completion, HARD
and transient-refusal vetoes, retained-cap refusal, and verified Linux snapshot
rollback without an impossible clamp. `tools/apply_ceiling_gates.py` pins the
Windows and Linux integration sites. The full orchestrators and live Pascal
hardware remain untested.

The 2026-09-23 settings-transfer result suite (5790-5795) covers the pure
three-way setup decision: captured snapshot, service-confirmed no active intent,
or failed/ambiguous capture. `tools/installer_build.py` gates the CLI exit-code
handoff, setup completion warning, updater warning, and confirmed-handoff capture skip.
Cases 5796-5801 verify the updater handoff marker in both relaunch forms and
the installer parser's silent-only acceptance.
The 2026-09-27 follow-up adds 6680-6686: manual `--launch-session` keeps capture,
verified legacy service launches transfer ownership in both relaunch modes,
and null/non-silent inputs cannot infer legacy ownership. The focused manual
probe was observed failing before the change and passing after. Native service
parent identity/lifetime checks and Session 0 failure-log retention are source
gated in `tools/installer_build.py`; no live SCM/update launch was performed.
It does not execute the Windows setup or updater GUI; an interactive failed
capture and an elevated setup click-through remain live acceptance cases.

The [clock transition hardening](clock-transition-audit.md) includes a separate
`tests/clock_transition_tests.cpp` translation unit linked into the regular
harness. It executes production transition/rollback/verification helper headers
with fake driver dependencies, including the point-69 derived-target regression.
This improves on pure decision tests but does not execute complete apply
orchestrators. Their wiring remains covered by source gates; the complete
per-driver-call fault/lifecycle matrix and hardware acceptance remain open.
Do not equate passing policy/helper tests with proof of driver atomicity.

No external test framework. Tests are built and run via `python build.py --test`.

The 2026-09-30 release-tooling fixes add 22 deterministic tests in
`tools/release_post_tests.py`, called by `release_post.run_self_tests()` through
the normal build gates. They execute production manifest construction with
mocked commands/network/signatures and enforce both installers' exact source
and workflow verification before signing/publication, tag identity and peeling,
complete assets/checksums, equivalent dry-run prerequisites, and delivery
corruption refusal. The initial 17-test suite failed against the original code;
the completed suite passes. Both real published installers also passed the
installed CLI's source/workflow constraints; incorrect constraints were
rejected. The ignored review probe is historical evidence, not an acceptance
test. See [updates.md](updates.md#release-automation-provenance-gates-2026-09-30)
for diagnostics and the remaining future-release integration limit.

Two layers:
1. **Compiled regression tests** — a test harness compiled on the fly with the
   bundled LLVM-MinGW on Windows or Zig elsewhere
2. **Source regression checks** — text-based assertions on source file content

## Running on a Linux host

`--test` runs natively on Linux as of 2026-07-27. It previously could not run
there at all: the harness was fed Win32-only translation units
(`config_utils.cpp`, `service_acl.cpp`, `platform_win32.cpp`) and failed at
`windows.h`. No extra toolchain is needed — the Zig that `build.py` already
downloads is a complete native compiler.

What made it portable:

- Suites that exercise **Win32 implementations** are `#if defined(_WIN32)` in
  `tests/regression_main.cpp`: config-INI storage and its named mutex, the
  F-SEC/F-15 DACL round-trips, Task Scheduler XML, and the WCHAR CLI parse.
  Everything platform-neutral — fan-curve math, all layout/lock/lifecycle/
  auto-profile policies, and the whole `linux_*` **policy-header** family —
  runs on both hosts.

  Read that last clause precisely (corrected 2026-09-15 by the code audit): it
  is the pure `linux_*.h` headers that the harness compiles and asserts. The
  `linux_*.cpp` IMPLEMENTATION files are not linked into it — see
  "What the compiled harness actually links" below.
- `win32_compat.h` is force-included on Linux (never `#include`d by the
  harness, so Windows never sees it) and supplies the `BN_*`/`VK_*` wire
  constants the pure policies name.
- Portable helpers were moved out of Win32 files: `trim_ascii`,
  `streqi_ascii`, `parse_int_strict` and `set_message` to
  `config_text_utils.cpp`; `gpu_family_uses_best_guess_backend` to
  `vf_backends.cpp`. `fan_curve.cpp` uses `gc_snprintf`, not `StringCchPrintfA`.
- The harness reports its assertion code on stderr and maps failures to a
  single non-aliasing exit status, because a POSIX exit status is only the low
  8 bits — assertion 1670 would otherwise surface as 134, itself a real
  assertion number.

**Known gap: CLOSED 2026-07-28.** `linux_port.cpp` used to duplicate both the
text helpers and the fan-curve math, so the harness validated `fan_curve.cpp`
while the Linux daemon ran a different copy. Both are now deduplicated;
`config_text_utils.cpp` and `fan_curve.cpp` are in `LINUX_SOURCE_FILES`.

The fan-curve half was **not** benign. The two copies had diverged in the
degenerate branch: the Linux one wrote past the end of the 8-point array and
produced a 2-point curve capped at 35% where the tested one produces the 5-point
default reaching 90%. Full analysis in [fan-control.md](fan-control.md);
assertions 1930-1946 cover it and fail against the old implementation.

The text-helper half was benign. `linux_port.cpp` used to duplicate
`trim_ascii`, `streqi_ascii`, `parse_int_strict`, `set_message` **and**
`parse_fan_value` verbatim; `config_text_utils.cpp` is now in
`LINUX_SOURCE_FILES` and those five duplicates are gone, so both platforms link
one definition. The five implementations were byte-equivalent in behaviour
before the merge (`gc_vsnprintf` is a thin `vsnprintf` wrapper on Linux, and
`StringCchCopyA` and `gc_snprintf("%s")` truncate at the same boundary), so this
changed no behaviour — it changed *what is tested*. A source guard in
`check_fuzz_harness_in_sync()` fails the build if `linux_port.cpp` defines any
of the five again; negative control performed.

## What the compiled harness actually links

Recorded 2026-09-15 by the code audit, because the sentence above was being
read more broadly than it is true.

`run_regression_tests()` in `build.py` links `tests/regression_main.cpp` and
the test units listed in `tools/regression_sources.py`, shared with the Linux
cross-link, plus
exactly these production translation units:

- `fan_curve.cpp`, `config_text_utils.cpp`, `app_shared.cpp`, `vf_backends.cpp`
- Windows host only: `config_utils.cpp`, `service_acl.cpp`, `service_path_chain.cpp`,
  `service_acl_handle.cpp`, `service_install_location.cpp`, `service_acl_claim.cpp`,
  `platform_win32.cpp`
- POSIX host only: `platform_posix.cpp`

(`tests/security_audit_tests.cpp` owns 6600-6632 for `service_acl_claim.cpp`:
claim/adopt/fresh-only, squatted folder, junction and file squatters, the
user-owned exact-DACL folder, the private ACL kinds and the pinned-folder
content proof; the private-folder claim asserts fail-closed when the harness
is unelevated and created/replaced when it is elevated.)

That is 11 of ~340 files in `source/` (plus the extra test translation units
`tests/clock_transition_tests.cpp`, `tests/service_install_tests.cpp`,
`tests/apply_profile_followup_tests.cpp`, `tests/apply_correction_tests.cpp`
(6500-6531: the apply's VF correction loop against a simulated driver, see
[clock-transition-audit](clock-transition-audit.md)),
`tests/offset_intent_tests.cpp` (6800-6829, 6852-6861: offset intent vs absolute MHz --
the full-component contract without an assumed NVML/VF driver model,
route-specific pre-tail/flat-tail and stored-anchor projection, the
post-correction boost tally, pre-Blackwell uniform/selective GPU offset
routing, retained scalar routing for sparse requests, and the range preflight) and
`tests/fan_worker_lock_tests.cpp` (6550-6569: native Windows threads/events/
mutex fixture for the fan worker's cancellable lock wait, see
[fan-control](fan-control.md)), `tests/veh_driver_fault_tests.cpp` (7100-7139:
the service VEH's driver-fault flow against real access violations, on x64 also
in a child the harness re-launches with CET shadow stacks forced on, via the
`--veh-driver-fault-child` argument `main()` dispatches first, plus the
declined-thread child and the portable poisoned-runtime exit plan; see
[gpu-backend](gpu-backend.md)), `tests/crash_dump_notice_tests.cpp` (7140-7159:
the service crash-dump notice text incl. recovery context for service-only,
WER-only and mixed inventories (7150, verified 2026-10-29), PowerShell-literal
escaping and the all-or-nothing command, plus the real scan and atomic write in a
`%TEMP%` scratch folder; see [windows-architecture](windows-architecture.md)),
`tests/module_version_tests.cpp` (7180-7189: the mapped-image version reader
against synthesised PE32/PE32+ images and their malformed mutations, and on
Windows a real image moved away under its mapping and replaced by another
version; 7189 the log spelling `32.0.15.8180 (581.80)`; see
[gpu-backend](gpu-backend.md)), `tests/diagnostics_followup_tests.cpp` also
holds 7200-7206 (the service's last-started-build record: strict parse,
all-or-nothing format, first start / unchanged / changed / unreadable; see
[installer](installer.md)), `tests/driver_recovery_sequence_tests.cpp`
(7210-7229: a driver update scripted through `driver_recovery_flow.h` with a
simulated service and the real reducer and recovery policies -- one write,
ordering, every refusal with zero writes; mutation-checked; see
[auto-restore-policy](auto-restore-policy.md)), `tests/peer_stall_tests.cpp`
(7240-7270, range reserved to 7279: Linux serve-loop stall rationing -- hold
arithmetic, `service_ipc_hold()` table rules, the exchange settlement, and
simulated peers settled through `gc_daemon_exchange_account()`: a read
timeout, a request completing just inside its deadline, and that request
followed by a write timeout, each ~100% (or ~49%) of the loop without the
both-phase hold versus at most a third with it, and a prompt client with a
long handler never refused; mutation-checked; see
[linux-scaffold](linux-scaffold.md)), `tests/linux_tui_gpu_target_tests.cpp`
(7400-7409: `#include`s `linux_tui_refresh.cpp` with its client collaborators
mocked, so the TUI's refresh and write gate execute against a scripted
daemon);
`service_install_tests.cpp` owns
assertions 5720-5786: SCM checkpoint-wait policy, the location content rule,
the exact-DACL predicate, handle-bound hardening with propagation to existing
files, the release-to-inherited contract, and the native location verdicts;
`apply_profile_followup_tests.cpp` owns 6430-6499: the lock/pre-tail refusal
policy and Linux fixed-fan maintenance). The 2026-09-24 audit follow-ups also
added 6400-6424 and 6470-6473 inside `regression_main.cpp` (INI encoding round
trip, auto-profile failure backoff, legacy repair gating). Everything else the harness "covers" it
covers through **header-only policy code** it `#include`s — which is a lot,
and is why there are ~2,500 assertions — but no `.cpp` implementation outside
that list is executed by a test. In particular **`gpu_backend_apply.cpp`
(~1,380 lines, the hardware write sequence; since 2026-09-24 its correction
loop's decisions are executed through `apply_correction_policy.h`, the rest is
not), `main_service_pipe.cpp` (the
privileged trust boundary), `main_state_sync.cpp`, the whole GUI, the whole
installer and the entire Linux daemon have no executable coverage.** They are
guarded by `require_text`/`forbid_text` source assertions, which verify that a
line of code is PRESENT, not that it BEHAVES.

This is a deliberate architecture (the pure/impure split is what makes the
policy layer testable at all), not an oversight — but it bounds what a green
`--test` run means, and two 2026-09-15 findings (a duplicated NvAPI VF read
that had diverged, and a missing enumeration clamp) were in exactly that
uncovered surface. The audit's recommendation, not yet done: extract the apply
ORDERING decision from `gpu_backend_apply.cpp` and the command→authorization
tier mapping from `main_service_pipe.cpp` behind pure seams, the way
`service_lifecycle_policy.h` already does for the lifecycle state machine. The
tier mapping half of that WAS done — see `service_command_authority_policy.h`.

## Compiled regression tests

The harness lives in **`tests/regression_main.cpp`** as a real translation unit
and is compiled/run by `run_regression_tests()` in `build.py`.

The updater policy block carries an exact next-stable-release case in addition
to its generic parser/order coverage. For 0.25.0 it parses the floorless,
two-architecture manifest shape and proves that an installed 0.24.0 client
selects `AVAILABLE` plus the exact version-bound x64/ARM64 setup names. The
0.24.0 tag's version, manifest, and embedded-key headers are byte-identical to
the current copies, so this case exercises the policy shipped to 0.24 users;
the Windows half of the harness also compiles the real CNG verifier.

It used to be a ~4000-line raw string literal inside `build.py`, which meant it
had no LSP, no clang-format, no clang-tidy and no syntax highlighting, and
adding a test meant editing a Python string. It was moved out verbatim, so
every exit code is unchanged; `compile_commands.json` now includes it, so it
gets the same tooling as production code. A `forbid_text` guard stops it
migrating back into a string literal.

`build.py` went from 8994 to ~5600 lines as a result and is now itself covered
by `BUILD_SCRIPT_SIZE_RATCHET`, having previously been exempt from the size
rule it enforces on `source/`. After the parallel-build split (build 533) it is
5223 lines; the ratchet still lives in `tools/build_state.py`, so the check
that would catch a future regrowth is itself outside `build.py`.

The parallel-build scheduler (`tools/build_scheduler.py`) has its own
deterministic self-tests, called from
`security_gates.run_build_script_regression_tests()` so `--test` runs them on
every host with no toolchain: `compile_only_flags()` keeps `-flto` only when
asked and strips every linker-only argument (including `-target`'s value),
`run_parallel()` preserves task order and propagates failures,
`compile_objects()` runs every compile and fails on the first non-zero
returncode, `auto_job_count()` never returns zero, and `serialized_output()`
restores the original `print` after the parallel section. The same self-tests
pin the build.py wiring: `--jobs` must exist, `run_parallel` must be used, and
the object-first Windows x64 mode string must remain.

The MSVC-ABI toolchain module (`tools/msvc_toolchain.py`, used by the native
Windows `msvc` variant) has the same kind of self-tests in

`run_self_tests()`: the hardened flag sets must carry `-c`,
`-D_CRT_SECURE_NO_WARNINGS`, `/GS`-equivalent `-GS`, `-guard:cf`, `-sdl`,
`-EHs-c-`, `-GR-`, and `-ftrivial-auto-var-init=pattern`; service/arm64
variations must add exactly their own flags; no GNU-style linker flag may leak
into a cl-style compile; x64 links must carry `-cetcompat` while arm64 links
must not; `-l` library lists must map to `.lib` and refuse anything else.
Discovery itself is fail-closed: a candidate toolchain is only accepted after a
compile+link probe for every requested architecture with the real flag set
(`resolve_requested()`), so a half-installed MSVC stack cannot poison a build.
The PE artifact gates are toolchain-aware in `tools/pe_verify.py` (x64+clang-cl
requires the CET_COMPAT debug entry; arm64+clang-cl requires nonempty GFIDS),
and `verify_windows_private_symbols` dispatches on the PDB file magic so the
same check covers clang-cl PDBs and the Zig arm64 DWARF image.

`tools/build_variants.py` self-tests the native-Windows `auto` plan (MSVC plus
release), explicit single-toolchain plans, Linux-host release selection, and
unique payload/package/symbol paths. Native x64 and ARM64 builds verify both
variants; native x64 packaging additionally verified both archives and setup
executables under their variant directories.

The Zig cache module (`tools/zig_cache.py`, added 2026-08-28 after a poisoned
shared global cache failed all four Zig-driven links on native Windows) has
the same kind of deterministic self-tests in the same runner: real-error-line
parser fixtures (quoted/unquoted lld diagnostics, forward/backslash roots,
dir-only forms, non-cache paths ignored), lock exclusivity proven with
non-blocking acquires (no timing), wipe/refusal rules, and retry-once repair
with an injected fake runner — including the negative paths (a non-cache
failure and a stale diagnostic whose artifact still exists must never wipe a
cache root). Source guards require the lock/repair wrapper at every Zig link
call site (build.py's link functions, the `--jobs 1` fallback, the Linux
fixture link, the arm64 installer link, the fuzz fixture link).

### Native Windows named-pipe fixture (added 2026-08-23)

`tests/windows_pipe_regression.cpp` is compiled AND executed by `--test` on
win32 hosts only (owned by `security_gates.run_windows_pipe_fixture`,
mirroring the Linux-only fixtures that cross-compile elsewhere). It drives
real message-mode pipes in-process to cover what pure tests cannot see:

- the 12-byte `ERROR_MORE_DATA` prefix probe is a valid first read;
- `ImpersonateNamedPipeClient()` succeeds AFTER that probe (the 2026-08-22
  error-1368 incident regression -- fails on any pre-read design);
- the remainder reads exactly into `ServiceRequest`, hostile tail bytes drain
  without delaying the response (the request and tail are one message-mode
  `WriteFile`, never several scheduling-dependent messages);
- a stalled client's header probe times out cleanly while a second client
  completes a full round trip in parallel;
- bounded `WaitNamedPipeW` retry covers transient `ERROR_PIPE_BUSY`;
- (added 2026-08-29) the server disconnects only after the client consumed
  the response — `DisconnectNamedPipe` DISCARDS unread buffered pipe data, so
  an unsequenced disconnect handed a descheduled client a spurious
  `ERROR_BROKEN_PIPE` (CI: client exit 907, server exit 0). The server waits
  bounded on a response-consumed event before disconnecting; the client
  signals it on BOTH terminal paths. The client also verifies the read itself
  (a completed-but-FAILED overlapped read signals the event too, so
  `GetOverlappedResult` must be checked — new exit 909) and the pong content
  (magic/version/status — new exit 910); the stalled case deliberately
  accepts any clean END of its pending read instead. Failure paths print the
  concrete `GetLastError` code.

Sequencing is event-driven (server signals instance-ready and
client-connected; main starts clients off those events, no `Sleep`s), and
the "healthy beats the stall" property is asserted by ORDERING — the healthy
exchange completes before the stalled connection's own probe deadline
(`kFixtureProbeTimeoutMs`) can fire — instead of a wall-clock bound. Joins
are bounded and treat timeout as failure. Failed joins print both client and
server wait/exit codes instead of collapsing all detail into main's exit code.

The write-capable `--clk-domain-probe` selector is separately covered by pure
regression codes 4800-4808 through `clk_probe_entry_policy.h`: exact endpoints
and surrounding ASCII whitespace pass; empty, signed, junk-suffixed,
out-of-range, and zero-domain inputs fail. This prevents malformed environment
or marker-file text from degrading to entry zero through `atoi`.

The same fixture session exposed a real production defect: the first drain
helper blocked for its whole deadline on clients that sent exactly one
message; it now Peek-gates and returns instantly on an empty queue.

The pure suite gained tests 4600+ for `service_ipc_throttle_policy.h`
(classification of every command, wrap-safe time, burst/refill/cost
boundaries, handoff reserve independence, fresh-LUID freshness, idle expiry,
full-table eviction without lockout, unknown-command and anonymous-budget
behavior, plus the `service_ipc_connection_cost_tokens()` outcome table with
its zero-cost-refusal-is-a-no-op property) and tests 4700+ for
`debug_log_rotation_policy.h` (cap boundaries, non-positive-cap guard,
marker-line contract).

`security_gates.check_ipc_transport_and_probe_gates()` (2026-08-23 review)
pins four silent-failure shapes no test could see: the single shared
admission-table accessor (two function-local tables once made rate limiting
inert), the exactly-once charge sites, the `~ServiceClientIdentity()` token
destructor (a per-connection SYSTEM token-handle leak), and both
`g_app.gpuCapability = probe;` publication exits. Since 2026-08-29 it also
pins the fixture's response-consumed ordering (server pre-disconnect wait,
both client notification paths, read/result and pong-content verification),
so the disconnect race cannot quietly return.

### What is tested

- **Fan curve math:**
  - Default curve has 5 active points
  - Interpolation produces expected values (e.g., 30C → 20%)
  - Mid-range interpolation stays within bounds
  - Invalid curves (non-monotonic fan%) are rejected
  - Normalization clamps poll interval to 250ms minimum
  - Degenerate configs with fewer than two enabled points normalize to the safe default curve without writing past the 8-point array

- **CLI point parsing (21-25):**
  - `--point0` → index 0
  - `--point127` → index 127
  - `--point128` → rejected (out of range)
  - `--pointabc` → rejected (not a number)
  - `--point-1` → rejected (negative)
  - Ran only on Windows until 2026-07-28 — `parse_cli_point_arg_w` lived in the
    Win32-only shard, so the block was `#if defined(_WIN32)` and could not link
    on Linux. Now platform-neutral.

- **Shared text parsers (F-LNX-DEDUP, 523-527 and 1900-1920):** all three moved
  out of `config_utils.cpp` into `config_text_utils.cpp`, so these now run on
  both hosts and cover what the Linux daemon executes.
  - Section headers: `[profiles]`/`[Profiles]`/`[PROFILES]` all match
    case-insensitively; `[profiles_old]` and `[profile]` do not (523-527, moved
    here out of a Win32-only block).
  - `_strnicmp` was replaced by an explicit ASCII fold, so the separating case
    is pinned: a line **shorter** than the section name (`"[prof"`, `"["`,
    `"[]"`) must stop at the NUL rather than read past the buffer — ASan/UBSan
    turn a regression into a hard failure. Empty section name, a non-header
    line, and both null arguments are covered too.
  - `parse_fan_value` had **no** regression coverage at all before this change,
    on either platform, despite the Linux daemon running its own copy: `auto`
    case-insensitively, empty and null input, surrounding whitespace, the
    `0`/`100` bounds, `101` and `-1` rejected, non-numeric text rejected, and
    both null out-parameters rejected rather than dereferenced.
  - `StringCchCopyA` became `gc_snprintf("%s")`; an 79-character `9` run must
    still be rejected rather than parsing whatever fitted in the 64-byte buffer.

- **Automatic restore policy:**
  - A configured logon profile is permitted only when the persistent safety
    lockout is clear.
  - Typed-origin classification identifies GUI Apply, explicit CLI, hotkey, and
    tray selection as explicit; app-launch, foreground, logon, standby, and
    driver recovery are automatic. Source guards pin the server-side rule that
    only explicit successful Apply may clear lockout/history.
  - Standby restoration allows complete active intended settings immediately
    and once per suspend generation unless locked out.
  - Driver recovery is rejected without current-boot proof, at 9:59 awake
    time, and after lockout; it is allowed exactly at 10:00. Sleep does not
    advance the fake unbiased clock.
  - Standby preserves proof age only at or beyond the exact 10:00 boundary.
    A 9:59, invalid, missing, or cross-boot proof restarts after successful
    restore; source-order guards require capture before write invalidation and
    republication only after successful hardware apply.
  - Current-boot proof compares both 64-bit halves of the Windows
    `BootIdentifier`; zero, high-half mismatch, low-half mismatch, and legacy
    proof formats fail closed. Source guards forbid the former adjustable
    `SystemTimeOfDayInformation.BootTime` authority.
  - Invalid lifecycle/profile/lockout IPC metadata is canonicalized safely;
    invalid lockout data remains locked out.
  - Full-restore construction retains combined, curve-only, lock-only, and
    fan-only intent without resetting unrelated domains. Named-profile
    transitions reset only previously Green Curve-owned omitted controls while
    publishing the exact new profile; ad-hoc sparse ownership remains mergeable.
  - Exact selected-GPU PnP policy accepts complete matching NVIDIA PCI identity
    and rejects partial, ambiguous, wrong-device, or wrong-BDF identities.

- **GPU family best-guess dispatch:**
  - Pascal, Turing, Ampere, Lovelace, Blackwell → tested known backend
  - Unknown/future family → best-effort fallback
  - Shared `vf_backend_for_architecture()` maps Blackwell/Ada/Ampere to non-best-effort backends and unknown architectures to the best-effort future backend

- **F-CAP service carriage and self-test verdicts (2178-2205):**
  - All seven two-bit domain states round-trip exactly through the compact
    `ServiceGpuHealth` representation, alongside unified-memory topology.
  - Protocol validation rejects out-of-range topology and unused packed bits.
    A legacy v16 producer's five zero reserve bytes decode to conservative
    `UNKNOWN`/`UNPROBED`, preserving the never-subtract-unprobed invariant.
  - The Windows driver pre-flight reaches `FULL` only when NVML, the curve read,
    the private CONTROL read, VF writability, and a full surface all agree.
    CONTROL/NVML failures, monitor-only hardware, unelevated private-read
    failures, and unusable initialization have distinct verdicts and nonzero
    process exit status.

- **Config I/O roundtrip:**
  - `get_config_int` / `set_config_int` roundtrip
  - `config_section_has_keys` detection
  - Another process of the account reaches the same config lock (`522`, via
    `config_storage_lock_open_account_peer_for_test()`); its scopes, DACL and
    label are covered by `tests/config_lock_scope_tests.cpp` (`15100-15109`).
  - `parse_int_strict` accepts exact 32-bit bounds and rejects overflow/underflow values instead of accepting C library saturation
  - The logon selection transaction updates `logon_slot` and
    `logon_shared_slot` together, preserves unrelated `[profiles]` keys, rejects
    two simultaneous choices, flushes the Win32 INI cache before locked
    readback, and leaves both old values intact under an injected commit
    failure.
  - Mixed-case `[Profiles]`/`[PROFILES]` headers match the production atomic
    section replacement helper; source guards require whole-file profile
    save/clear to retain the cross-session storage guard through the final write
    and forbid profile-clear buffer truncation from reaching the atomic replace.
  - Tagged combo item data round-trips personal and shared choices independently
    of list index; applied-slot mapping accepts only a service-owned personal
    slot, never shared/machine/ad-hoc ownership or live VF equality.
  - The shared GPU serializer/parser round-trips a `[profile2_gpu]` stable PCI
    identity including BDF, proving machine slots use the same schema as the
    per-user `[gpu]` selection.

- **Profile startup editor source (pure decisions, returns 722–726):**
  - Disabled, negative, and out-of-range app-start assignments select the live
    service snapshot for the editor.
  - A valid enabled app-start slot selects explicit saved profile intent.
  - Logon launches remain service-owned observers and suppress independent
    app-start profile handling.
  - Source/order guards forbid the former selected-slot restore and require the
    snapshot to be received before the complete GUI repaint.

- **Scheduled-task XML fixtures:**
  - Canonical XML with omitted or empty Task Scheduler defaults is accepted.
  - SID principals and quoted executable/config paths are parsed by the
    production classifier.
  - Valid delay, `HighestAvailable`, old `PT0S`, and omitted safe defaults are
    compatible legacy.
  - Explicit disablement, wrong user, stale executable/config, extra triggers
    or actions, `PT1S`, battery/idle gating, restart/repetition, and unsafe
    multiple-instance policies are broken.
  - Source guards pin the separate `--tray-start` HKCU Run entry and generation-
    checked UI readback so a bounded handoff cannot own the resident tray and a
    stale repair cannot overwrite a newer combo/task choice.

- **IPC sanitization:**
  - Power, GPU, memory, fan, and VF curve values clamp to protocol-safe bounds
  - Protocol bool flags use `gc_bool8` and are canonicalized to `0/1` for
    `DesiredSettings`, `ServiceSnapshot`, nested GPU adapter info, fan curves,
    and service responses
  - Memory offset currently clamps to `-3000..3000` MHz
  - Extreme edge cases: zero, negative, overflow values all clamp correctly
  - `lockMode` clamps to the tri-state range (999 → HARD, -5 → NONE) — relies on `enum LockMode : int`
  - ServiceRequest/ServiceResponse size invariants
  - SERVICE_PROTOCOL_MAGIC and VF_NUM_POINTS constants verified
  - Protocol v13 rejects zero service instance/revision/generation, invalid GPU
    phases, health reasons/sources/domain masks or validity-mask bits,
    noncanonical booleans, unterminated wire strings, nonzero reserved fields,
    partial mutation preconditions, malformed topology/identity, and a `READY`
    envelope missing required sections or fresh VF health
  - Valid numeric defaults (including zero) remain authoritative when their
    section bit is present and overwrite prior custom model values

- **Protocol-v24 wire compatibility (returns 81, 1243, 4521):**
  - Exact sizes for `ServiceRequest`, `ControlState`, `DesiredSettings`,
    `ServiceSnapshot`, and `ServiceResponse` are both static-asserted and
    regression-pinned at 1552/188/964/4248/7368 bytes (protocol 27; 1424/836/7112
    before `DesiredSettings.curvePointFromGpuOffset`), so a field addition
    cannot silently reuse the current version. v24 assigns one former reserved
    byte in every embedded `FanCurveConfig` to the independent zero-RPM fan-off
    gap; the fixed sizes therefore remain unchanged while the version bump
    prevents v23 peers from interpreting the byte with old semantics.
  - The immediately previous wire version is explicitly rejected at the fixed
    eight-byte prefix before either transport attempts a mismatched body read.

- **Diagnostics privacy (returns 4522–4532):**
  - Path/account/SID/LUID tokens are stable fingerprints, do not contain raw
    input, distinguish empty from populated values, and distinguish distinct
    inputs.

- **Updater worker recovery (returns 4527–4530):**
  - A failed check preserves READY only when staging, available decision,
    valid manifest, and fresh package match are all true.
  - A successful check keeps staged bytes only when the manifest is valid and a
    fresh hash matches; otherwise it discards them.

- **Client mutation preconditions (F-SYNC-STAMP, returns 2006–2020):** the
  producer-side half of the wire contract, which 1801-1805 does not reach.
  - `service_client_identity_adopt()` accepts only a coherent READY envelope
    (a recovering phase, a missing required section, a zero instance/generation/
    topology are all refused) and **clears** a previously adopted identity when
    it refuses, so a client that watched the service go away cannot keep
    stamping a dead generation.
  - Envelope → identity → stamped request → validator, end to end: the exact
    unstamped APPLY the synchronous path used to build is refused and
    `service_request_reject_reason()` names the missing preconditions; the same
    request validates after stamping. The RESET built by `--service-remove`
    travels the same two steps.
  - A refused stamp leaves the request unsendable rather than partly filled, so
    `service_client_mutation_is_stamped()` is a single sufficient transport gate.
  - `validate_service_response_for_ipc()` accepts an error response whose whole
    payload is absent — the answer a service gives a caller it refused before
    authorization — while a stateless `SERVICE_STATUS_OK`, a stray envelope
    field, a stray snapshot/desired/control field, a wrong version, and an
    unterminated message are all still refused.

- **Intended-vs-actual GPU readback (F-INTENT-READBACK, returns 1710–1718):**
  - The configured NVML offset slot is always P0.
  - Matching GPU/memory offsets, power, and fixed-fan policy/target produce a
    complete match; replacing only memory with zero reports only the memory
    domain as overridden and leaves configured intent unchanged.
  - A missing hardware read marks the domain unavailable/partial, never
    matching.
  - Selective GPU offset compares owned populated points only: excluded points
    are ignored, an applied 225 MHz point matches, and a reset point reports a
    225 MHz VF divergence.
  - Absolute VF targets tolerate up to 30 MHz of ordinary boost/temperature
    movement but disclose reset-sized departures.
  - No active intent yields no comparison rather than inventing ownership.
  - Source guards pin modern P0 reads/writes on both platforms, Linux modern
    snapshot capture with legacy fallback, visible TUI/export override status,
    copied `strerror()` diagnostics, and transition-only VF boundary logging.

- **Fan policy takeover (F-INTENT-READBACK-FAN, returns 1730–1734):**
  - An external controller putting the fans back on the automatic curve is an
    override, not an unknown. Windows only reads the target duty while a fan is
    manual, so requiring a target readback before reporting a policy takeover
    would have hidden exactly the case the feature exists to disclose; the
    comparator therefore checks policy first and only then demands a duty.
  - A matching policy with an unreadable duty is unavailable, never a match.
  - An unreadable policy leaves the whole domain unavailable.
  - An AUTO intent needs no target readback at all.

- **Windows readback provenance (F-WIN-READBACK, returns 1740–1751):**
  - Covers the Windows `ControlState` producer through the pure
    `source/control_readback_policy.h`. This is the producer side of the same
    contract the Linux daemon implements; before it existed the Windows service
    shipped all-zero validity while still substituting intent for failed reads.
  - One silent fan makes the whole fan domain unknown rather than selectively
    matching; no fans present is never a fan readback.
  - A power percentage derived from a missing default is arithmetic, not a
    reading.
  - Intent-derived GPU offsets are never published as readback.
  - `invalidate_scalar_readbacks()` clears the four scalar flags and leaves the
    per-fan block alone, because the fan read refreshes that wholesale.
  - `gpu_offset_readback_after_detection()` requires a populated curve on a
    global-offset backend or a successful Pstates20 read; neither means the
    published 0 is bookkeeping, not a reading.

- **Protocol-v14 reconnect and mutation state machines:**
  - Envelope layout and topology hashing cover nonzero per-process instance,
    monotonic revision/generation, explicit active-intent presence, telemetry-
    independent READY validity, every visible-map entry, stable GPU identity,
    adapter reorder, same-count/different-map topology, and valid `0 -> N`
    topology recovery.
  - Pure GUI reducer cases cover READY → removal → recovering/reapplying → READY,
    service restart plus late retired-instance responses, lower/equal revisions,
    generation changes, partial validity, local PnP generation fences, and tray/
    status/action decisions for every phase. The observed restart ordering is
    explicit: a fresh instance may be accepted in RECOVERING at generation 1
    before the GUI receives `DEVICEINSTANCESTARTED`; that late cue must not arm
    a generation-2 fence, and the same instance's later READY generation 1 must
    be accepted.
  - Draft reconciliation covers dirty preservation on exact GPU/topology,
    detachment on either mismatch, clean automatic rebase, and first coherent
    binding of an unkeyed startup/reconnect draft. Source/order guards also pin
    the pre-`READY` sparse-desired overlay rebase so omitted fields come from
    the accepted live baseline rather than startup defaults.
  - Bounded tracker cases cover first execution, duplicate in-progress and
    completed IDs, restart conversion to `OUTCOME_UNKNOWN`, and 16-entry
    eviction without a second backend write for a retained ID.
  - Pure coordinator queue cases cover Apply→Apply latest-wins, pending
    Apply→Reset, Reset precedence over later Apply, one active/one pending,
    mutation invalidation across GPU epochs, full-sync coalescing, and telemetry
    dropping behind writes/full sync.
  - Pure presentation cases cover mutually exclusive version-4 versus legacy
    tray activation callbacks, the tray menu's foreground-owner neutrality
    (1155-1158: the main window fails however it is styled, so does a visible,
    taskbar-listed or Alt-Tab-visible owner, and so does a `WS_EX_NOACTIVATE`
    one that could never hold the foreground the popup needs), durable
    hidden-intent suppression of unsolicited
    top-level show requests, postcondition correction when `WS_VISIBLE` changes
    without `SWP_SHOWWINDOW`, recursion suppression during corrective hiding,
    stable-telemetry data-only adoption, and the disconnected-failure render
    gate. An identical background failure must be
    inert; phase, live-authority, visible service-state, or displayed-error
    changes must render. Authority, active-intent, topology, forced-refresh, or
    missing-control changes promote an envelope to a full redraw-suppressed
    transaction. Source/order guards pin the whole READY projection inside one
    programmatic-edit transaction and require exact selected-GPU recovery to
    reassert tray residency. The native hidden-HWND fixture sends a real
    `ShowWindow(SW_SHOW)` and separately force-adds `WS_VISIBLE` without
    `SWP_SHOWWINDOW`; both paths must end hidden while intent is set, and the
    window becomes visible only after explicit activation clears it. The same
    fixture proves a raw hidden-owner `WM_SETREDRAW(FALSE/TRUE)` pair adds
    `WS_VISIBLE`, while the replacement transaction sends neither half, updates
    child state, defers painting, and remains hidden. A second native fixture
    (`run_native_visible_projection_taskbar_presence_test`) covers the other
    direction on a real off-screen *visible* top-level window: the pair clears
    `WS_VISIBLE` — the bit the shell tracks windows by, which is why the taskbar
    button vanished for the length of a Refresh — while the replacement
    projection leaves it set from beginning to end and still lands its control
    updates. Pure cases pin `gui_redraw_toggle_is_visibility_safe()` (only a
    child may be toggled), `gui_top_level_redraw_may_paint_synchronously()`, and
    `gui_window_invalidation_must_defer()`, plus
    `gui_service_resync_decide()`: a READY model with live authority re-read
    against the same GPU/service preserves its presentation, and anything else
    (identity change, non-READY, no live authority) transitions.
  - Source guards isolate tray/hotkey/automatic mutation completion in a
    presentation-silent handler. The background apply/completion operations may
    not call dialog/window creation or showing, activation/focus/flash, console,
    or child-process APIs, and hidden main-window invalidation may not request
    synchronous paint.
  - Source/order guards pin secure 64-bit ID generation, timeout-then-query of
    the original ID, Windows/Linux operation persistence, GUI-thread-only state
    adoption, immutable publication, precondition checks before and after the
    service runtime lock, response-time authority loss, pending session/GPU-
    epoch revalidation, coordinator shutdown cancellation, and diagnostics.
  - Hidden Win32 fixtures project fake envelopes through the GUI-state policy
    without hardware or sleeps, covering overlays, control/tray capability,
    same-count topology replacement, draft preservation/detachment, and one
    coherent redraw transaction. A separate top-down memory-DIB fixture proves
    select/blit behavior and source guards forbid `CreateCompatibleBitmap` for
    the retained backbuffer, physical-window clears before the completed blit,
    erase/frame invalidation during coherent state adoption, presentation-
    changing reconnect timer probes, unconditional service-control setters,
    and forced child `UpdateWindow` calls.

- **Unicode-safe Windows paths:**
  - A compiled fixture creates an INI path containing Chinese, Cyrillic, and an
    emoji outside the active ANSI code page; profile write/read,
    canonicalization, open, and delete must round-trip through strict UTF-16
    wrappers.
  - Malformed UTF-8 is rejected. Source guards forbid path-taking ANSI Win32
    calls in production source and require ordinal UTF-16 containment checks.

- **Lock mode persistence:**
  - `lock_mode` round-trips through the profile INI (HARD/FLATTEN write → read)
  - Linux also round-trips `lock_tracks_anchor`, merges `lockMode`, migrates
    legacy/missing or contradictory enabled-`NONE` lock modes to `FLATTEN`, and
    preserves explicit `HARD`. Source checks pin both keys at save/load.
  - Source checks assert `merge_desired_settings`/`capture_gui_config_settings`
    carry `lockMode` and `lockTracksAnchor`, the right-click lock menu, and the
    lock tooltip.

- **VF lock checkbox input policy (compiled, returns 624–635):**
  - Pure transition tests prove new point → FLATTEN, FLATTEN → HARD, and HARD → NONE.
  - Notification tests prove `BN_SETFOCUS` and owner-draw `BN_DBLCLK` are inert; unarmed `BN_CLICKED` remains available to accessibility/`BM_CLICK`.
  - Armed gestures accept exactly once, reject a duplicate, reject a command for another control, and reject an exact lock-model stamp change between press and release.
  - A real hidden Win32 `BS_OWNERDRAW | WS_TABSTOP` button fixture observes exactly one `BN_CLICKED` from `BM_CLICK` and the distinct `BN_DBLCLK` notification from `WM_LBUTTONDBLCLK`; it does not touch GPU hardware. Since 2026-08-01 it also drives the full DOWN/UP/DBLCLK/UP sequence and pins that a fast double-click is `BN_CLICKED` + `BN_DBLCLK` with no second `BN_CLICKED` — the fact that made the installer's click-only filter swallow fast double-clicks.

- **Overclock range hints and the high-overclock confirmation (pure, F-OC-HINT /
  F-OC-WARN, returns 1400–1435):**
  - Driver windows wider than the IPC caps are clipped to `+/-1000` MHz (GPU) and
    `+/-3000` MHz (memory); a narrower window is reported verbatim.
  - An unreported or inverted driver window reports *unknown* rather than a
    fabricated interval, so the caption never invents a limit.
  - Power percent rounds the minimum up and the maximum down, clips to the
    enforced `50..150` gate, and falls back to that gate when the driver reports
    no constraints or a zero default (no divide-by-zero).
  - The caption stays ASCII (the GDI window writes through the ANSI entry
    points), fits its buffer, keeps the memory *advisory* marker, and every
    field tooltip stays NUL-terminated when given a deliberately tiny buffer.
  - Warn cases pin the threshold boundary in both directions (199/200,
    1999/2000), that lowering an already-running high clock is silent while
    raising past the applied value warns, the per-field profile-load exemption,
    a request that carries no offset at all, per-domain threshold disabling via
    `0`, the single message naming both domains, and that a non-warning decision
    produces an empty message so no caller can show a blank dialog.

- **Outcome severity, wire side (pure, protocol v18, returns 2290-2304 and
  2330-2333):**
  - `validate_service_response_for_ipc()` accepts `OK` + `SUCCESS` and
    `OK` + `WARNING`, and rejects `OK` + `ERROR`, an out-of-range severity, and
    a nonzero `outcomeSeverityReserved`. The check runs *before* the
    payload-free refusal shortcut, so a stateless refusal claiming a clean
    outcome is rejected too (assertion inside the 2017 refusal suite).
  - `service_response_resolve_outcome_severity()` is exhaustive over every
    status × recorded-severity pair: non-OK always resolves to `ERROR`, OK
    resolves to `SUCCESS` or `WARNING` and never to `ERROR`. The suite also
    asserts it is **idempotent** and that its output always satisfies
    `service_outcome_severity_matches_status()` — the mutation guard resolves
    before persisting and the write-out stamp resolves again over the same
    response, so a non-idempotent rule would corrupt one of the two.
  - `service_apply_outcome_severity()`: a failed step outranks everything, and
    a committed-but-unmatched boost/flatten point is a `WARNING` rather than a
    silent success.
  - `service_apply_outcome_severity_for_lock_mode()` (2330-2333): a hard NVML
    pin ignores VF tail readback (NVML itself verifies min=max), so tail
    mismatches stay `SUCCESS`; boost-region partials still warn and failed
    steps still error. Without the hard-pin flag the same tail count warns.
  - The operation tracker (1010-1012, 1034-1035) records and replays severity:
    a completed warning stays a warning for a deduplicated retry, and a caller
    handing in a severity the status cannot carry gets the resolved one.
- **Manual Apply/Reset result presentation (pure, F-RESULT, returns
  2305-2326):**
  - `gui_mutation_result_severity()`: a result the window could not fully adopt
    is an `ERROR` whatever the envelope claims, **including** the zeroed
    response a transport failure leaves behind — that response carries the
    `SUCCESS` value by default, so this rule, not the field, is what stops a
    lost transport from reading as a silent success.
  - `gui_mutation_result_needs_prompt()`: `SUCCESS` alone raises nothing.
  - The profile label reuses the tray vocabulary (`Profile 3`,
    `Shared profile 2`, `Machine profile 1`, `Manual settings`), and a personal
    slot outside the configured range degrades to `Manual settings` rather than
    announcing a slot that does not exist.
  - Status wording per kind × severity, including that a reset names no profile
    and that an empty label still yields a sentence rather than a leading
    space; plus the queued line, bounded truncation, and null-safety.

- **Themed message box (pure, F-THEMED-DIALOG, returns 1440-1471):**
  - Every stock button set is reproduced with the right ids and order, and an
    unknown type degrades to a plain OK box rather than to zero buttons.
  - Escape/close resolves to the safest available answer: `Cancel` where one
    exists, `No` for Yes/No. Dismissing a confirmation can never mean yes.
  - `MB_DEFBUTTON2` / `MB_DEFBUTTON3` select the right button, and a default
    index past the end of the set falls back to the first rather than indexing
    off the array. Icon flags never change which buttons appear.
  - Geometry: the icon gutter appears only with an icon, the button group is
    right-aligned inside the margin, a wide button row widens the dialog rather
    than pushing buttons off the left edge, margins scale with DPI while the
    caller-supplied icon size is used verbatim, and a null input yields an
    empty plan instead of a crash.

- **Unapplied-change presentation (pure, F-PENDING, returns 1480-1549 and
  4000-4004):**
  - Scalars: equal is unchanged, different is changed, and re-typing the applied
    value is *not* a change (this is what replaces the old "No changes to apply"
    error box). Negative offsets and a zero baseline are ordinary values.
  - **The anti-lockout rule, pinned twice.** Unparseable draft text always counts
    as a pending change, both as a single case and as a Cartesian sweep over
    `{-5000,-1,0,1,100,5000}²`: `gui_pending_scalar_changed` never returns false
    for invalid input, so a half-typed value can never grey out Apply and strand
    the user before the real validation error.
  - Curve points: changed when the editor owns the point, the driver reported
    it, and the value differs from the drift-free applied baseline. Not visible
    / not owned by either side / no live readback all report unchanged. An
    owned point with **no** applied baseline is changed (a freshly typed or
    freshly loaded point). New ownership-release cases (4024-4026) pin the
    inverse direction too: a point the APPLIED state owns but the editor does
    not is a pending change, because reset-before-apply releases it back to
    stock -- even when the stale draft still holds the old applied value. The
    ownership gate still wins over invalid text when neither side owns the
    point, so stale draft contents cannot manufacture a change.
  - Lock: added, removed, moved to another point, retargeted to another MHz, and
    FLATTEN↔HARD all register; an identical lock does not; two inactive locks
    are equal no matter what their stale ci/MHz/mode fields hold.
  - Summary: an empty summary (and a null one) disables Apply; each of the nine
    domain bits independently enables it; `mutationReady == false` disables it
    regardless of the mask, so pending changes only ever *remove* the button.
    The nine bits are asserted pairwise distinct so one domain cannot mask
    another. `gui_pending_summary_equal` distinguishes both a changed mask and a
    changed point count, which is what keeps the refresh from repainting on a
    stable telemetry tick.
  - Lock frequency tolerance (1580-1589): a requested 2957 against a settled 2962
    is not a change at a tolerance of 8, symmetrically in both directions;
    exactly at the tolerance is on target and one beyond is a change; a zero
    tolerance keeps exact behaviour (what an unpopulated point reports); the
    tolerance covers the frequency ONLY, so a moved anchor, a changed mode, and
    adding or removing a lock all still register.
  - Lock-target resolution (1552-1557): the draft value at the anchor wins over
    `g_app.lockedFreq` whenever a draft is attached and the anchor is valid, and
    only then; it wins even when it is the *smaller* value (a preference for the
    fresher source, not the higher clock); a valid zero anchor still wins, so
    callers keep their own "is there a lock at all" gate.
  - Graph run splitting (1520-1537): no changed points yields no run at all; an
    interior run expands by one neighbour on each side; runs at the array edges
    do not expand past the ends; two separate stretches are reported separately
    and a contiguous stretch as one run; an all-changed array yields exactly one
    spanning run (the case the original full-length draw was accidentally right
    about); and null / zero-count / negative / past-the-end inputs terminate
    instead of walking off the array or looping.
  - Global GPU-offset shift (1540-1549): a point whose offset component moves is
    pending in both directions; equal components (excluded on both sides, or an
    exclude-count change past this point) are not; under a **uniform** offset an
    editor-owned point is exempt because Apply writes it as an absolute target,
    while under a **selective** offset (`selectiveOffsetActive`, either side
    excludes low points) the curve batch re-places owned points too and they
    stay pending (new cases 4000-4004); the locked tail is exempt because the
    lock pins it, and the tail rule wins even for a point that is also owned;
    negative offsets are ordinary values. New pure cases 4010-4016 pin the
    selective-mode mirror itself: `gui_pending_offset_mode_selective()` treats
    the applied exclude count as already effective (matching the backend's
    resolver read, including the remembered-request edge) and normalizes the
    pending side like the backend's desired settings.
  - Graph preview record (3195-3207, 4006-4009, 4027-4030):
    `gui_graph_preview_point()` resolves the editor half of a plotted point in
    the apply path's order -- locked tail, then a moved global-offset
    component on an unowned point (or on an owned point when
    `offsetMovesOwnedPoints` is set for a selective offset, case 4005), then
    release-to-stock, then the draft value -- with an unresolved lock target
    of 0 falling through rather than plotting 0 MHz, an owned point exempt
    from a *uniform* offset (it is written absolute), the tail outranking the
    offset, and an unmoved component claiming nothing so live readback stands.
    New hard-pin cases (4006-4009) pin that `hardPinned` outranks draft and
    offset and answers the lock target for a pre-anchor point too. The
    ownership-release cases (4027-4030) pin that an applied-owned point the
    editor releases projects from the stock base even when the stale draft
    still holds the old applied value, carries the pending offset component
    when an offset projection is valid, is not used for an owned point, and
    yields to a pending hard pin.
    **The regression the repaint gate missed** is pinned three ways, all cases
    where the changed-point *set* is identical but the plotted *value* moved:
    the global offset retyped +100 -> +150, an already-pending point retyped
    2900 -> 2950, and a lock retargeted over the tail. Each must compare
    unequal. Equality is also asserted to ignore the struct padding, so the
    gate cannot fire at random.
  - Graph axis suite (3215-3227, 4020-4023): `gui_graph_frequency_axis()` /
    `gui_graph_voltage_axis()` fallback bands, high/low data sizing, minimum
    spans, floor clamps, single-point sizing, cap behaviour, and the true
    floor/ceil grid rounding helpers (`gui_grid_floor()` / `gui_grid_ceil()`)
    including negative pre-clamp values.

- **Control actionability (pure, F-ACTIONABLE, returns 1600-1632):** a table over
  eight service/draft states × every capability.
  - The escape-hatch invariant: `RECOVERY` is true in *every* state, including
    not-installed. Refresh and the service checkbox are the only ways out.
  - The clearable-when-set rule:
    `gui_service_config_control_actionable(state, false)` tracks reachability
    exactly, while `(state, true)` is true in every state. That second half is
    what keeps a logon assignment removable — it holds a Task Scheduler entry
    open, and `clear_profile_from_config()` preserves `logon_shared_slot`, so
    deleting the profile is not an escape.
  - `PROFILE_EDIT` / `AUTOMATION` exactly `installed && available &&
    !toggleInFlight`; `EDITOR` exactly `ready && attached && !detached`;
    `HARDWARE_MUTATION` = `EDITOR && loaded`, and it implies `EDITOR` in every
    state. The two helpers the imperative code calls directly are checked against
    the same table.
  - The reported bug: not-installed denies the whole profile row (Load, Save,
    Clear, slot combo, shared picker, Auto-Profiles) while recovery stays live and
    an already-set assignment stays clearable. The deliberate asymmetry:
    available-but-SYNCING **keeps** profile editing (the pre-READY overlay is
    rebased later) while `EDITOR` is false. An in-flight uninstall denies profile
    editing even though both service flags still read true.
  - Null input denies rather than crashing a projection pass. There is
    deliberately no out-of-range-capability case: loading a value outside the enum
    is itself UB and the sanitizer build rejects it.
  - 1620-1622 pin the property the re-gate coverage silently rests on —
    `gui_service_model_disconnect()` zeroes `topologySignature`, so the first
    envelope after any disconnect always forces a full render and can never be
    mistaken for stable telemetry.

- **Tray active-profile label (pure, returns 1560-1570):** `applied_slot` wins
  outright; shared and machine banks are named explicitly and never folded into
  the same-numbered personal slot; a hand-typed Apply and a user slot whose
  saved intent no longer matches both read "Manual settings"; nothing active
  reads "No profile"; out-of-range personal and source slots never fabricate a
  name; a tiny buffer truncates but stays NUL-terminated and a null one is
  ignored rather than crashing the tray update.

- **Logon auto-apply policy (pure decisions):**
  - `resolve_logon_profile_source()` — shared-bank / per-user / machine-default /
    none resolution incl. the restricted-user shared-only rule
  - A task-only lifecycle event authorizes one fake write after prerequisites;
    WTS plus task handoff coalesces to one write for
    `{session,SID,authentication LUID}`. Profile-source resolution is tested
    separately; the harness is not a full WTS/token/config/pipe integration test.
  - Logoff cancels pending intent; the same session/SID with a new
    authentication LUID is a new login.
  - A zero-initialized ordinary-start reducer state and driver recovery without
    validated controlled-recovery capability authorize zero fake writes.
    Stale/corrupt snapshots, wrong nonce, helper failure, SCM start-reason
    validation, and Task Manager behavior are pinned by source/order guards;
    they are not executable SCM/helper integration fixtures.
  - Controlled-restart SCM transition policy has executable pure coverage:
    `STOPPED` proceeds; `STOP_PENDING` accepts the API-documented zero/stale PID;
    another non-stopped generation or a missing expected parent identity is
    rejected. Actual SCM notification/start calls remain source/order guarded.
  - Null/global devnode events are readiness cues only and cannot authorize a
    write.
  - Operation-scoped source guards require shared/machine-default sources to
    bind the published slot GPU and require per-user GPU config only after the
    resolver actually chooses a personal profile. Restricted manual applies
    must replace both client settings and target with the authoritative bank
    copy.

- **Auto-profiles (pure, F-AUTO-PROFILE, returns 220–272):**
  - `resolve_auto_profile_slot()` — exe/title/class/fullscreen matching,
    ordered first-match-wins, `require_focus` honored (running-but-not-foreground
    exe does not match a focus-required rule; focus-optional matches on presence),
    default-slot fallback, `auto_profile_text_contains_ci`, match-type name
    round-trip
  - Controller state machine — coalescing (A→B→A within debounce = no B apply;
    sustained B = one apply after debounce), cooldown defers until
    `minSwitchIntervalMs`, suppression, manual-pin (hotkey N → pin+apply, same N
    again → resume auto, different slot → repin), enable/disable revert-to-default
  - **Enable is a transition, not a value (253–255, 268–272).** A pick while auto
    is disabled applies without recording a pin; enabling afterwards through
    `ap_apply_config_change()` (the configuration dialog's path) returns
    `RESUME_AUTO` and the controller drives again; a pin taken while enabled does
    not survive a dialog disable→enable; an unchanged enable adopts edited values
    (default slot/debounce/cooldown) while preserving a deliberate pin. Both
    assertions were verified to fail (253 and 254) against a pre-fix controller
    compiled in a scratch include path.
  - `auto_profile_config_load/save` round-trip through the INI helpers
  - `hotkey_parse`/`hotkey_format` — `ctrl+alt+f2` round-trip, case-insensitive,
    reject no-key / unknown token, bare key parses (dialog rejects modifier-less)
  - Harness `#include`s `auto_profile_rules.cpp`, `auto_profile_controller.cpp`,
    `hotkeys.cpp`
  - Source guards: `F-NO-INJECT` (no `WriteProcessMemory`/`CreateRemoteThread`/
    `VirtualAllocEx` **and no `OpenProcess`** in the detect/driver — the foreground
    exe name comes from `CreateToolhelp32Snapshot`; hook is `WINEVENT_OUTOFCONTEXT`)
    and `F-AUTO-PROFILE` wiring (init/shutdown/WM_HOTKEY/unity include)

- **Security regressions:**
  - Profile repair handles a saved `-2147483648` offset under UBSan (guards the
    former `abs(INT_MIN)` overflow)
  - Elevated-helper argument quoting round-trips through `CommandLineToArgvW`
  - Bounded formatted appends preserve earlier fields and saturate at the final
    writable byte; source guards forbid treating `StringCchPrintf*` HRESULTs as
    character counts in crash breadcrumbs and GPU apply summaries
  - The subprocess fixture emits more data than its capture buffer and must be
    drained to a clean zero exit; a second child exits 7 and must be reported as
    failure on both the Windows and POSIX implementations
  - Controlled-restart process/handle arguments are source-guarded as nonzero,
    digits-only decimal values with C-library overflow rejection
  - Service binary, service install directory, and machine shared-bank DACL
    helpers produce protected DACLs in temp-path tests
  - Build-script cache verification rejects a modified binary even when its
    adjacent `.sha256` marker was changed to match the modified bytes

- **Linux TUI layout (F-LNX-TUI):**
  - All layout shards are built headlessly into the exact terminal cell grid.
    A matrix of 72x24, compact, medium, wide, tall, and ultrawide dimensions is
    exercised across VF, Fan, and Profiles tabs.
  - Every layout has exactly `width * height` cells; every action is in bounds,
    pairwise non-overlapping, and present on the expected tab. Apply, Reset GPU,
    Quit, and all tab selectors remain reachable. 71x23 fails closed with no
    actions.
  - Pure VF composition checks excluded low points, global GPU offset, flatten
    knee/tail, absolute target, and hard-pin rules from base/live/desired state.
    Graph selection resolves the nearest populated voltage point.
  - `°` counts as one display column (`tui_display_columns` /
    `tui_column_to_byte_offset`) and the same cell grid drives mouse hit testing.
  - **VF graph axes (2069-2081).** Asserted against the rendered *cells*, not
    the drawing code, so a layout change that pushes a label out of the panel
    fails here rather than on someone's terminal: the row under the plot starts
    at the lowest voltage and carries `<max> mV`, the left margin holds a
    descending MHz scale, the units are present at every size that draws a
    graph, and a tick names the same point a click on that column selects.
    Negative controls run: removing the X axis exits 2071, the Y axis 2073.
  - **Numeric-field editing (2082-2099, 2206-2209).** The pure rule in
    `linux_tui_edit_policy.h`: first keystroke replaces a pre-selected value,
    the selection is consumed by that one character, a second click into the
    open field makes typing append, a rejected keystroke changes nothing, a
    sign is accepted only in the first position, backspace over a selection
    clears the whole value, and a full buffer refuses input. Negative controls
    run: reverting to unconditional append exits 2083, and clearing the
    selection on a *rejected* keystroke exits 2094.
    A truncated three-byte UTF-8 lead is rendered as one byte without consuming
    bytes beyond the NUL terminator.
  - Source guards pin separate wheel handling, left-button-only activation,
    spatial keyboard navigation, changed-row rendering, and generation/topology-
    checked Apply/Reset.

- **Linux terminal selection (F-LNX-TERM, returns 1810–1822):**
  - `linux_terminal_select()` against a fake PATH probe: KDE picks konsole, a
    colon-separated `ubuntu:GNOME` still matches its real token, an absent
    desktop-preferred terminal falls through to the generic list, an unknown
    desktop uses the generic list, and an empty system fails closed with no
    command rather than one `execvp()` would reject.
  - `linux_terminal_style_prefix()` returns the exact fixed argv words per style
    (0 for bare, `-x`, `start --`), because the launcher passes a vector and
    never a shell string.
  - `linux_terminal_should_relaunch()`: a real terminal, a headless session and
    an already-relaunched process all decline; **one** redirected stream is
    still a terminal launch, so `greencurve --tui > log` is not hijacked.

- **Linux debug log (F-LNX-DEBUGLOG, returns 1830–1837):**
  - Path resolution: client logs land beside `config.ini`, the daemon lands in
    its state directory, and the daemon role without a state directory fails
    rather than silently writing to the working directory.
  - `linux_debug_log_enabled_for()` mirrors Windows: on by default, `[debug]
    enabled=0` disables, `GREEN_CURVE_DEBUG=0` beats the config, any other env
    value forces it on.

- **Linux startup-apply policy (F-LNX-STARTUP, returns 1840–1859):**
  - Record round trip; a `none` record provably carries no slot, GPU, name or
    settings; a `profile` record without an exact GPU is rejected; out-of-range
    slot, unknown mode, wrong size and a single tampered byte are all rejected
    by the bounds/checksum pair.
  - Wire request: `profile` requires a slot and an exact GPU, and the other
    modes must carry neither, so a stale target cannot ride along on a request
    that ignores it. `startupMode` must be zero on every other command.
  - Envelope coherence: a published slot is valid **only** with the `profile`
    mode, in both directions. The block first asserts a minimally valid envelope
    so the negative cases cannot pass for the wrong reason.

- **Boot-apply snapshot stays equal to its profile (F-LNX-STARTUP-SYNC, returns
  1970–2005):** the reported failure was a 4 °C hysteresis and a 2000 ms poll
  interval that reverted to the 2 °C/1000 ms defaults after every reboot,
  because `profile 1` boot-apply replayed the snapshot captured when the policy
  was bound. The fixture is exactly that pair, and every assertion fails on the
  pre-fix code.
  - `startup_snapshot_sync_after_profile_write()`: writing the bound slot owes a
    refresh; another slot and the non-`profile` modes owe nothing; clearing the
    bound slot unbinds instead of leaving a deleted profile booting; an offline
    daemon yields `UNREACHABLE` rather than a silent success; out-of-range slots
    are never a binding.
  - `startup_snapshot_state_for()`: the reported pair reads as `DIVERGED`, equal
    settings as `IN_SYNC`, a snapshot that was never read back as `UNKNOWN` (it
    must not claim agreement it did not check), an unloadable slot as
    `PROFILE_MISSING`, and a non-`profile` policy as `NOT_APPLICABLE`.
  - `startup_snapshot_refresh_allowed()`: only a stored `profile` policy naming
    the same slot may be refreshed, so the command cannot create a boot-apply or
    move one to another slot.
  - Record identity across a refresh: mode, slot, name and the exact GPU binding
    are unchanged while only the settings advance, and the refreshed record then
    compares `IN_SYNC` with the profile.
  - `validate_desired_settings_for_ipc()` leaves a normalized curve untouched —
    if it did not, a refreshed snapshot could never compare equal to the profile
    the client just saved.
  - Wire contract for `SERVICE_CMD_REFRESH_STARTUP_PROFILE`: a slot is required
    and bounded; a `targetGpu`, a `startupMode`, an operation id or live-state
    preconditions are all rejected; and the command range still ends at this
    command.
  - **2026-2035 — how the snapshot reaches the client.** Everything above
    asserts the *decisions* with hand-supplied snapshots, and all of it passed
    while the product was broken: v15 returned the snapshot in `desired`, the
    member the daemon rewrites with the active intent on every response, so the
    detector compared the applied settings against the profile. This is the
    carriage half the suite was missing, and it is the same lesson as
    1801-1805 — *a decision suite with no counterpart for how the inputs
    arrive proves nothing.*
    - The bug's exact shape: one response holding a different active intent and
      boot snapshot, where reading `startupProfile` says `IN_SYNC` and reading
      `desired` says `DIVERGED`. The two members must stay independent storage.
    - Coherence at the trust boundary: a published snapshot is rejected unless
      the envelope's policy really is `profile N` with a nonzero slot; an unset
      flag must mean byte-zero settings; the flag is a boolean and the reserved
      bytes must be zero.
    - A response carrying no snapshot stays valid, and a stateless refusal is
      still recognized as payload-free now that the member exists.
    - Source-gated in `tools/linux_gates.py`: `startupProfile` exists,
      `daemon_publish_startup_snapshot()` is called, and neither
      `resp->desired = ctl.startupPolicy.desired` nor
      `report.snapshot = policy.desired` may come back.

- **Linux mem stored-unit migration (F-MEM-MIGRATION, returns 5000–5017):**
  INI bank conversion over all five slots + legacy `[controls]` mirror
  (+2500→+1250, -2501→-1250 trunc-toward-zero, +5000→+2500, +1→0, 0→0
  no-rewrite count, unrelated sections preserved), idempotence on the marked
  bank, a pre-marked display bank keeping large values, hand-edited garbage
  left for the strict parse, empty docs untouched, and halve-THEN-clamp
  ordering (+5000 effective → +2500 display survives the IPC clamp).
  Source-gated in `tools/linux_gates.py::check_mem_offset_migration`; the
  Windows surfaces are forbidden from learning the `linux_mem_migrated` marker.

- **On-disk DesiredSettings layouts (F-PERSIST-SCHEMA, returns 5018–5057),
  in `run_persistence_schema_tests()`:** byte-exact fixtures of what 0.25.2
  really wrote, built through `desired_settings_narrow_to_schema1()` — the
  frozen sizes themselves (836 / 1048 / 1036 / 1108 / 1032) are assertions,
  because the suite this replaced constructed the CURRENT structs and merely
  relabelled their version numbers, which is how a layout change reached a
  release candidate unnoticed. Covers: schema-1 startup v1 (halve once) and v2
  (do NOT halve again), curve points and target GPU surviving the widening,
  provenance widening to zero, mode=NONE staying a write-nothing record, tamper
  refusal, a version the layout never carried being refused, the same for the
  state record at v2/v3, the narrower v1 state record (no operation identity,
  halved once), and the schema-1 round trip losing provenance but keeping every
  number. **Verified failing (5030) when the widening forges provenance.** The
  block is its own function because these records overflow `main()`'s frame
  under ASan. Source-gated in `tools/persistence_gates.py::check_all`.

- **Saved-curve provenance (F-CURVE-PROVENANCE, returns 5060–5067 and
  5070–5089):** the platform-neutral half asserts
  `profile_curve_decode_from_marker()` over every marker including the
  downgrade-safety rule (an unknown marker reads as ABSOLUTE, never as
  base+offset — reading it as base+offset would write the curve high by the
  whole GPU offset on a machine that just rolled back). The Windows half writes
  a real INI and reads it back through
  `restore_curve_point_origins_from_section()`: a MIXED section (points 70 and
  72 projected, 71 hand-typed) must come back with exactly those three answers,
  every flag pre-set to 1 first so a reader that never writes the array cannot
  pass by accident, a point with no value never picking up provenance from a
  stale key, and the legacy/unknown/absent markers each routing elsewhere.
  **Verified failing (5077) with the per-point read disabled.** Source-gated in
  `tools/persistence_gates.py::check_profile_curve_format`.

- **Curve-provenance wire validation (returns 2016–2018):** the strict
  pre-canonicalization pass must refuse `curvePointFromGpuOffset[i] > 1` with
  "non-boolean desired settings flags", and the test also pins WHY the omission
  was invisible: canonicalization folds the value to 1 and the same request then
  validates. **Verified failing (2016) with the check removed.**

- **Linux VF/fan scroll clamp (F-LNX-VFSCROLL, returns 1860–1894):**
  - `tui_vf_max_first_visible()` over a 40-point table: 10 rows stop at 30, one
    row stops at 39, a list that fits gives 0, and a degenerate zero-row layout
    gives 0 rather than a negative offset.
  - Holes in the table are skipped when drawing, so they must not count toward a
    page either — punching five out moves the last page five entries back.
  - No populated points (daemon offline) pins scrolling to 0.
  - `tui_selection_needs_reveal()`: the first frame reveals (`revealedPoint`
    starts at -1), a scroll that moved the view away from an already-revealed
    selection does **not** re-reveal, a genuine selection change does, and an
    absent selection never reveals. This is the rule that stopped the wheel from
    snapping back — clamping alone was not enough, because two other paths
    (the per-frame reveal and the 1 Hz refresh clamp) were also dragging the
    offset back to the selected point.
  - `tui_vf_reveal_first_visible()`: the selection lands `visibleRows / 4`
    populated points from the top (48 rows/point 76 -> 64; 16 rows -> 72), is
    clamped to 0 near the start of the list and to the last page near its end
    (point 126, 16 rows -> 111), and degenerate inputs (no selection, zero
    rows, a one-row table) never produce an out-of-range offset. Bottom-
    aligning it was what filled a tall terminal with the 45 identical 180 MHz
    points of the driver's low-voltage floor.
  - `tui_vf_first_listed_point()` / `tui_vf_hidden_low_point_count()`: a 45-point
    180 MHz floor followed by a rising curve yields bound 45 and hidden 45, and
    neither scroll helper can walk back below it. A selection inside the floor
    lowers the bound to the selection. An ordinary rising curve (leading run of
    one) and a run shorter than `TUI_VF_MIN_FLAT_FLOOR_RUN` are left untouched,
    a wholly flat curve does not produce an empty table, and an offline view
    model yields no bound and no hidden count.

- **Fan failure escalation and daemon lifecycle (returns 1300–1339):**
  - `fan_runtime_observe_result()`: success resets the counter; failures 1 and 2
    continue; failure 3 requests auto restore. A failed **temperature read**
    walks the identical ladder as a failed write, and the two share one counter.
    A zero limit falls back to `FAN_RUNTIME_DEFAULT_FAILURE_LIMIT` instead of
    escalating on the first failure, and the counter saturates at `UINT_MAX`
    rather than wrapping back into an apparently healthy state.
  - `fan_runtime_escalation_after_auto_restore()`: a successful handback ends
    escalation; a refused handback demands `EMERGENCY_MAX` (100%).
  - `daemon_accept_disposition()` / `daemon_accept_error_is_fatal()`:
    `EINTR`/`ECONNABORTED`/`EAGAIN`/`EPROTO`/`ENOBUFS`/`ENOMEM`/`EPERM` retry,
    `EMFILE`/`ENFILE` reclaim a reserved descriptor, and
    `EBADF`/`EINVAL`/`ENOTSOCK`/`EOPNOTSUPP` are fatal.
  - `hotkey_parse()`: `f24` accepts and `f25`/`f0` reject; a 21-digit function
    key and `ctrl+f2147483648` reject *without* the former signed-overflow UB
    (the old accumulator tripped `-fno-sanitize-recover`); a 200-character
    input is rejected rather than silently truncated into a different valid
    binding; ordinary `ctrl+alt+f2` and `f1` still parse.
  - Source guards forbid the realtime-clock token in `linux_fan_runtime.h`,
    require `pthread_condattr_setclock`/`CLOCK_MONOTONIC` in
    `linux_daemon_lifecycle.h`, require `sigaction(SIGTERM`/`sigaction(SIGINT`,
    require the fan worker to be joined *before* `daemon_release_fan_to_driver()`,
    forbid the old `if (errno == EINTR) continue; break;` accept form, and
    require a non-zero fatal exit so `Restart=on-failure` applies.
  - The native fixture adds a real listener with one silent peer and one active
    peer: `poll()` must report the second connection immediately while the
    first is still unread, the second must complete a full response exchange,
    and a drained listener's `EAGAIN` must classify as non-fatal. No sleeps.
  - On non-Linux hosts the fixture is **cross-LINKED** to a real
    `x86_64-linux-gnu` ELF with warnings-as-errors (it cannot run without Linux
    filesystem sockets), so a break in it can no longer stay invisible until
    someone tests on Linux. It was only cross-*compiled* (`-c`, object only)
    until 2026-09-15; a compile cannot see an undefined symbol, which is exactly
    how a header-inline call into an unlinked shard passed a Windows host and
    failed only the Linux CI job. See "Linux fixture link lines" below.

- **Linux daemon access onboarding:** source guards require the successful
  installer output and Unix-socket `EACCES`/`EPERM` diagnostic to instruct the
  user to join `greencurve`; the TUI may not replace that detail with a false
  "daemon not running" message.

- **Linux mutation/fan/boundary policies:**
  - Pure curve-target matrices cover truly global offset, selective offset,
    populated-point low exclusion (including sparse input), explicit-point
    precedence, flatten tail, and hard-lock tail.
  - VF replacement matrices cover previous-versus-committed ownership: an
    omitted previously owned point receives a zero-offset cleanup write, while
    a point still owned by a composed policy receives that policy's final
    target rather than being cleared (2051-2053).
  - Transaction fixtures retain ordered phase verification and rollback;
    source guards keep unsupported-family writes enabled by default.
  - Pure fan reducer cases cover initial interpolation, configured interval,
    immediate rising demand, held/accepted falling hysteresis boundaries, and
    forced refresh. Source guards require condition-variable wakeup on desired
    state/reset/shutdown and repeated-failure return to automatic control.
  - Native zero-RPM cases (4720-4755) pin strict reserved-byte/flag validation,
    wire canonicalization, first-enabled-point threshold discovery, the
    independent 2-30C anti-cycle fan-off gap, automatic below 18C, manual start
    at 30C, history-preserving behavior inside that band, forced reassert,
    disabled-feature compatibility, summaries/equality, v23 profile migration,
    and temperature-aware readback. The same fixture proves that a 12C
    zero-RPM gap does not delay an ordinary curve downshift configured for 1C.
    Outside the zero-RPM band the wrong policy is override, and missing
    temperature is unavailable. A wide fan-tab layout must expose distinct
    `Curve downshift` and `Off gap` controls plus the computed thresholds. The
    Linux CLI cases also pin field-masked gap-only overrides, partial-override
    preservation, and transactional rejection of a duplicate-temperature edit;
    the Windows geometry test pins themed controls and explicit, unclipped
    `Fan ON`/`Fan OFF` lines. The curve-summary regression requires
    `zero-RPM enabled` plus `fan stop` wording and rejects the ambiguous
    `zero-RPM off` phrase used by the main-window button previously.
  - `tools/fan_gates.py` additionally pins both platform automatic-policy
    handoffs, the Linux initial Apply path, GUI/TUI/CLI/profile carriage, and
    forbids manual 0% as a zero-RPM implementation.
  - Socket guards require restrictive umask plus descriptor owner/group/type/
    mode verification and root-only fallback. TUI guards require the parent
    `waitpid` supervisor and forbid stdio/terminal work in fatal handlers.
  - Exact GPU identity tests require an active intent to retain its owning
    adapter, and source guards pin the daemon switch rejection plus the fan
    worker's independent owner check. Telemetry fallback is not published as a
    selected identity. Pure first-selection cases cover forward/backward
    endpoints, wraparound, and an empty adapter list.
  - Linux profile clearing tests/policy checks clear selected, applied, app-
    launch, and logon references to the removed slot.

- **Linux daemon upgrade, health, and recovery:**
  - Injected install-runner cases pin `daemon-reload -> enable -> restart ->
    is-active -> filesystem socket authorization -> protocol/build verify`,
    reject every command failure, forbid `enable --now`, and validate the
    bounded dependency-free `READY=1` payload.
  - Header-first transport policy classifies old short requests/responses,
    same-version truncation, timeout, and EOF with byte counts. Permission
    formatting covers socket owner/group/mode plus primary and supplementary
    group membership, and TUI diagnostics retain the first actionable error.
  - Native Linux builds additionally run `tests/linux_transport_regression.cpp`
    against `socketpair()` for real old-version, truncation, timeout, EOF, and
    response-write behavior without sleeps. The fixture also proves the Linux
    root cause where `fchmod(socketFd)` changes only the sockfs descriptor inode
    while the bound pathname remains `0700`, then verifies relative pathname
    configuration/inspection produces the required mode.
  - Native Linux builds also run `tests/linux_crash_report_regression.cpp`,
    which asserts the crash artifact's create-on-crash invariant from both
    sides: arming, re-arming and closing leave the directory empty and an empty
    emit creates nothing, while a fatal write creates exactly one `0600`
    non-empty report whose descriptor later fragments reuse. It also covers the
    sticky failed-open state and its clearing on re-arm, rotation trimming to
    `GC_CRASH_ARTIFACT_MAX_KEEP` by embedded stamp without touching a foreign
    file, and — end to end — a forked child that `raise(SIGSEGV)`s leaving one
    report containing the breadcrumb, phase and maps block, against children
    that `execve()` or take `SIGKILL` leaving nothing. All ordering comes from
    fork/raise/waitpid, so there are no sleeps or timing assumptions.
  - **The published automatic-restore lockout** (`3180`–`3194`, added 0.22.1)
    pins the field the snapshot exports. The regression it locks down: the
    daemon derived `autoRestoreLockoutReason` from `ctl.stateUncertain`, which the
    crash-loop arm never sets, so a permanently locked-out daemon published
    `LOCKOUT_NONE`. Cases cover a clean guard, an uncertain state with a clean
    guard still reporting a lockout, attempts-exhausted reporting
    `UNSTABLE_APPLY` versus a failed write reporting `AUTOMATIC_APPLY_FAILED`,
    first-cause-wins on a second latch, an incoherent (locked-out, reasonless
    or out-of-range) guard still refusing to publish `NONE`, an unexplained
    latch being recorded as the generic reason, and both null arms. The
    persistence cases additionally prove the reason survives a restart, that a
    record is coherent or rejected in both directions, that an out-of-range
    reason is refused, and that a guard latched by assigning the flag alone
  still serializes into a record the validator accepts. Source guards require
  the pure decision, the record field and `LINUX_DAEMON_GUARD_VERSION = 2`,
  and forbid the direct `s->autoRestoreLockoutReason = ctl.stateUncertain`
  assignment in the snapshot.
  **3228-3235 (added 2026-08-01)** pin the uncertain flag as a real gate:
  `linux_auto_restore_decide()` now takes `ctl.stateUncertain` and refuses every
  automatic trigger — including the unrationed resume — with the new
  `LINUX_AUTO_RESTORE_DENY_STATE_UNCERTAIN` verdict, a latched guard outranks
  it, and an exhausted boot is reported only after it. Source guards require
  the flag to reach the decide call and mark the pre-write GPU-not-available
  arm that must NOT set it (`F-PREP-NO-UNCERTAIN`).
  Source gates added in the final pre-ship pass also require the ACTIVE record
  store to precede `outcome.success`, require rollback plus an UNCERTAIN record
  on that store's failure, and require explicit Apply/Reset to check the
  transactional guard re-arm result. These are runtime/storage sequences with
  no hardware-free pure equivalent; the pure guard transition remains covered
  by 3140-3164.
  - Binding policy covers exact, ambiguous, and mismatched multi-GPU sets;
    compatible/conflicting sole-GPU fallback; both NVIDIA vendor/device word
    orders, internal/external/device-only and compatible subsystem forms; precise device versus
    subsystem conflicts; deterministic same-PCI rebind; transient optional
    metadata; one-time architecture retention; NVML Blackwell fallback; cached
    known backends; and future best-guess dispatch.
  - Atomic VF validation covers valid non-monotonic live frequencies, malformed
    voltage topology, implausible values, missing control reads, mask/count and
    returned-version mismatches, fresh-to-stale transitions, and stale rollback
    rejection.
  - Server-derived domains cover degraded NVML-only success; VF, mixed, and
    full-Reset preflight failure; requested-domain replacement plus unrelated-
    domain active-intent preservation; and exact
    instance/generation/GPU/topology authority by domain. TUI cases cover
    offline, degraded, recovering, ready, and draft detachment behavior.

- **Version source:** `require_app_version_fallback_in_sync()` asserts that
  `VERSION` is injected through `COMMON_FLAGS` and every source fallback is the
  neutral `dev` string. The pure-test command receives the same define.
- **Audit hardening (2026-08-22):** build-script self-tests validate both
  workflow structures and CI's read-only token permission. Source gates pin
  Linux INI bounds, owner-only Linux logs, and fingerprinted auto-profile
  diagnostics. An earlier active-session pipe SDDL suite was removed with its
  unsafe implementation; the live failure is recorded in
  [windows-architecture](windows-architecture.md).
- **Security-audit remediation gates (2026-10-01):**
  `security_gates.check_audit_finding_gates()` keeps the properties whose loss is
  invisible on the happy path. It asserts, among others, that the elevated
  installer's **first statement** in `WinMain` is
  `initialize_process_mitigations()` (checked structurally, by walking the body
  and taking the first non-comment line — not by a substring window, so the
  comment above it may be any length); that no translation unit deletes
  `g_debugLogLock`/`g_appLock`/`g_configLock`, since detached workers can still
  take them during shutdown; that `source`, `path` and `targetGpu.name` are each
  passed to `service_wire_string_is_log_safe()` (proximity-checked, so the call
  may be wrapped either way); that the update staging directory is hardened AND
  verified rather than assumed to inherit; and that
  `service_command_requires_medium_integrity()` returns unconditionally true.
  The behavioural half lives in the regression harness.

### Fuzz targets (eight as of 2026-10-01)

`tests/fuzz_main.cpp` builds once per `GC_FUZZ_TARGET`, and
`check_fuzz_harness_in_sync()` fails the build if the `#define` table and
`FUZZ_TARGETS` disagree, if a target has no `#if` body, or if it has no seed
corpus. The two newest close boundaries that previously had **no** target
despite carrying unit tests:

- **`service_response` (7)** — `validate_service_response_for_ipc()`, the
  mirror of the request validator and the function the GUI trusts to decide a
  mutation was applied. Asserts the magic/version pair, in-range
  status/operationState, `outcomeSeverityReserved == 0`, the status/severity
  agreement rule, both wire strings terminated, and idempotence. A steer bit
  drives the payload-free-refusal arm directly.
- **`installer_archive` (8)** — `gc_archive_validate()` and
  `gc_payload_validate_footer()`, the container the **administrator** setup
  program unpacks. Asserts that every accepted name is NUL-terminated in its own
  field and `gc_archive_name_is_safe()`, that every range is inside the
  container in the overflow-safe form, and reads each range with a real
  `gc_crc32` so ASan catches a miss. Store-only, so no decompression-bomb
  surface exists to fuzz.

Both are header-only pure policy with no Win32 dependency, so they are in
`FUZZ_LINUX_TARGETS` and cross-link on every host like `update_manifest`.

**Two harness lessons worth keeping.** The archive target found a real bug on
its first run: a fuzzed `fileCount` puts `dataStart` past the buffer,
`capacity - dataStart` underflows in `gc_u64`, and `gc_crc32` gets an enormous
length over a wild pointer. That was the harness's own arithmetic, not a
validator defect — but an unguarded subtraction in a fuzzer is a fuzzer bug.
And the first revision demanded the full header + 16-entry directory + 256 data
bytes before doing anything, so short inputs returned at once; the measured
`lim: 1721` was below the 1723 bytes the footer path needed, and low coverage
was the symptom. **Size the buffer from the input, not the other way round** —
a small container is a valid input that produces a range error, which is itself
worth covering.

### Linux fixture link lines (added 2026-09-15)

`tools/security_gates.py` owns both native-Linux fixtures:

- `LINUX_FIXTURES` — the `(stem, label)` table build.py loops over.
- `LINUX_FIXTURE_EXTRA_SOURCES` — the extra translation units each fixture must
  **link** beyond its own `.cpp`. An empty tuple means "link nothing extra"; a
  fixture with no entry at all is a hard error, so a link line is always
  declared rather than implied. Same contract as `FUZZ_LINUX_EXTRA_SOURCES`.
- `run_linux_fixtures()` — builds both on every host (native compile+run on
  Linux, `-target x86_64-linux-gnu` cross-link elsewhere) through
  `build.py::_run_zig_link`, so the shared Zig cache lock, poisoned-cache
  repair, and the duplicate-symbol audit apply to fixtures too.

**Why the link matters.** The fixtures `#include` real product shards
(`linux_daemon_transport.cpp`, `linux_crash_report.cpp`) and reach `gpu_core.h`,
whose *static-inline* `validate_desired_settings_for_ipc()` calls the
*out-of-line* `fan_curve_normalize_for_ipc()` in `source/fan_curve.cpp`, which
calls `set_message()` in `source/config_text_utils.cpp`. `gpu_core.h` states
that every consumer of that boundary links `fan_curve.cpp`; the fixture list was
the consumer nobody had enumerated. Because non-Linux hosts then only compiled
the fixtures to an object, the missing TU was invisible locally and surfaced as
`ld.lld: error: undefined symbol: fan_curve_normalize_for_ipc` in the Linux CI
job alone (run 34984381401). Cross-linking moves that failure onto the machine
that introduced it.

**Gates** (`tools/linux_gates.py::check_crash_report`): the table exists, the
transport fixture's entry names `fan_curve.cpp` + `config_text_utils.cpp`, the
cross path prints `Cross-linking (…)`, and `"-c", fixture_source` is forbidden
so nobody restores compile-only cross coverage.

**Verified failing:** emptying the transport fixture's entry reproduces the
exact CI `undefined symbol` on a Windows host, with a message naming the table
key to fix.

### Linux fuzz link lines (added 2026-09-15, same incident)

The identical asymmetry existed one level up and cost a second red CI run:
`--fuzz` builds the Linux targets **only on a Linux host** (libFuzzer and the
ASan runtime come from a host clang; the bundled Zig ships neither), so
`FUZZ_LINUX_EXTRA_SOURCES` -- a hand-maintained per-target link line -- was
verified nowhere but the Linux CI job. `tests/fuzz_main.cpp` `#include`s
`gpu_core.h` unconditionally for every target, so `service_request` reaches
`validate_service_request_for_ipc()` and needed `fan_curve.cpp` +
`config_text_utils.cpp`. The Win32 side never noticed because it links one
shared `FUZZ_WIN32_SOURCES` list that already contains both.

`security_gates.check_fuzz_linux_link_lines()` now cross-links every
`FUZZ_LINUX_TARGETS` entry for `x86_64-linux-gnu` during `--test` on non-Linux
hosts (skipped on Linux, where the real `--fuzz` links the same lines with real
instrumentation). It drops the sanitizer/coverage flags on purpose: it is a
**link-line check, not a substitute for `--fuzz`**, and proves only that the
declared translation units resolve every symbol the target emits.

`tests/fuzz_link_check_main.cpp` supplies the `main()` libFuzzer would
otherwise provide. It must genuinely **call** `LLVMFuzzerTestOneInput` -- the
link runs with section garbage collection, so a merely-declared entry point is
collected away together with the undefined references the check exists to find.
That was observed during development: the first version only took the
function's address and every target linked clean, hiding the real defect. A
gate in `check_fuzz_harness_in_sync()` pins the call.

Measured link lines (2026-09-15): `service_request` needs `fan_curve.cpp`,
`config_text_utils.cpp`; `config_strings` needs `config_text_utils.cpp`,
`app_shared.cpp`, `fan_curve.cpp`, `platform_posix.cpp`; `vf_snapshot`,
`wire_prefix` and `update_manifest` link bare. Keeping the lists minimal is
deliberate -- it is what makes an accidental Win32 dependency fail loudly.

**Verified failing:** deleting the `service_request` entry reproduces the exact
CI `undefined symbol: fan_curve_normalize_for_ipc` on the Windows host.

### How to run

```bash
python build.py --test
```

This:
1. Creates a temporary build directory
2. Uses the tracked `tests/regression_main.cpp` harness
3. Compiles it with LLVM-MinGW on Windows or Zig elsewhere (always with UBSan
   by default since build 79)
4. Runs the compiled test binary
5. Runs source regression checks
6. Cleans up

On native Linux the command also compiles and runs the socket-pair/pathname
fixture. Windows-hosted Linux check builds compile the production transport;
the fixture is Zig cross-LINKED for an additional ABI/link check but is
executed only where Linux filesystem sockets are available. WSL2 can cover the
native fixture but cannot reproduce the on-metal NVIDIA private VF ABI; that
requires GPU passthrough or bare-metal hardware.

Compiled tests and UBSan tests are always run together. The `--sanitizer` flag is accepted for backward compatibility but is no longer required.

The build-script self-tests also execute the update signer's owner-only key
round trip on Windows. Its current-user SID query must allocate the complete
variable-sized `TOKEN_USER` byte count returned by `GetTokenInformation`; a
fixed ctypes `TokenUser` object is too small for the trailing SID and caused a
native buffer overflow on Actions Python 3.12. A source guard requires
`ctypes.create_string_buffer(needed.value)` and forbids the unsafe fixed-buffer
spelling, while the live Windows round trip exercises the actual API and ACL.
CI keeps Python output unbuffered and runs tests in their own workflow step so
a native crash is both visible and cannot be masked by a later successful
command.

To also run with AddressSanitizer:
```bash
python build.py --test --asan
```

On Windows, the ASan test runner prepends `llvm-mingw/bin` to the test process `PATH` so `libclang_rt.asan_dynamic-x86_64.dll` is found from the bundled toolchain.
Since 2026-09-22 the harness sequences its suites through three stack frames;
the former single `-O0` ASan frame exceeded the Windows stack reserve and
crashed before any assertion. Normal and ASan runs use the same order and
failure codes. The debug-tool discovery self-test also uses one GUID-named
temp directory per invocation and verifies that exact directory before its
recursive cleanup; fixed names under the shared temp root had put unrelated
pre-existing data at risk.

**On Linux this needs a host clang.** The bundled Zig is a complete native
compiler but ships **no ASan runtime** (only `tsan`), so a Zig-linked ASan build
dies at link on undefined `__asan_register_elf_globals`. `--test --asan`
therefore never actually ran on Linux until 2026-07-28 — the plain suite passed
and the ASan variant failed to build, so the Linux daemon, transport and TUI had
never seen ASan. `security_gates.posix_test_compiler()` now resolves
`clang++` from `PATH` for ASan builds only (plain `--test` still uses the pinned
Zig, so the default path stays hermetic), and a missing clang is a hard error
rather than a skip. Both the pure harness and the socket-pair fixture pass under
ASan+UBSan on Arch with clang 22.1.8.

## Source regression checks

Defined in `build.py` as `run_source_regression_checks()`.

These include required/forbidden text, ordering, count, and aggregator-wiring
assertions. `build.py` constructs logical combined surfaces for split service
areas.

`require_text_in_surface()` / `forbid_text_in_surface()` assert against a
*surface* — an aggregator plus the shards it `#include`s — rather than one
physical path. Splitting an oversized module used to break every guard naming
the original file, which quietly discouraged the very splits the size ratchet
asks for. The Linux daemon surface (`linux_daemon.cpp` +
`linux_daemon_lifecycle.h` + `linux_daemon_serve.h` + `linux_fan_runtime.h`) is
the first user. Guards that pin a rule to one specific shard still name that
shard directly.

The table below names the physical source shard that owns each rule:

| File | Required text | Purpose |
|------|--------------|---------|
| `app_shared.h` | `APP_DEBUG_DEFAULT_ENABLED 1` | Debug logging remains default-on |
| `service_protocol.h` | `SERVICE_PROTOCOL_VERSION = 39` | The v39 fan fault record (`service_fan_fault.h`), atomic generation-stamped health/state envelopes, explicit scalar/advanced-clock/fan readback validity, updater state, native zero-RPM fan intent with an independent fan-off gap, active XBAR voltage measurement, compact capability/topology carriage, domain-scoped mutation preconditions/result query, typed apply-origin, startup policy plus its content-only refresh and its own `startupProfile` response member, profile identity, lifecycle-state IPC ABI, and exact wire-size gates |
| `app_shared.h` | `APP_BUILD_NUMBER` | Build number define exists |
| `service_protocol.h` | `serviceBuildNumber` | Service response carries build number |
| `service_protocol.h` | `serviceVersion[32]` | Service response carries app version |
| `main_diagnostics.cpp` | `protocol=%lu` | Session markers include IPC protocol |
| `main_diagnostics.cpp` | `build=%lu` | Session markers include build number |
| `main_diagnostics.cpp` | `close_debug_log_file` | Debug log cleanup exists |
| `main_diagnostics.cpp` | `open_debug_log_file_locked` | Debug log open helper exists |
| `main_crash_artifacts.cpp` | `green_curve_unhandled_exception_filter` | Crash filter exists |
| `main_diagnostics.cpp` / `gpu_backend_apply.cpp` | absence of `+= StringCchPrintf` | Bounded multi-field diagnostics never interpret HRESULT success as a zero-length append |
| `platform_win32.cpp` / `platform_posix.cpp` | `GetExitCodeProcess` / `WIFEXITED` + `WEXITSTATUS` | Captured subprocesses are drained and succeed only after a clean zero exit |
| `main_service_controlled_restart.cpp` | `wcsspn(..., L"0123456789")` / `errno == ERANGE` | Internal PID and inherited-handle arguments reject signs, whitespace, and saturation |
| `main.cpp` | `SERVICE_PIPE_SERVER_IO_TIMEOUT_MS` | Pipe timeout constant exists |
| `main_service_pipe.cpp` | `CancelIoEx(pipe, &ov)` | Stalled server pipe operations are cancellable |
| `main_service_pipe.cpp` | `response.serviceBuildNumber` | Service responses include build number |
| `main_service_client_commands.cpp` | `service_client_ping: identity mismatch` | GUI rejects mismatched service identity |
| `main_service_admin_client.cpp` | `ensure_secure_service_binary_path` | Hardened adjacent service install path check |
| `main_service_admin_client.cpp` | `CopyFileW(sourcePath, tempPath` | Service binary staging |
| `main_service_connection.cpp` / `main_service_admin_client.cpp` | `get_current_executable_directory_w` | Service install resolves the current GUI/service directory |
| `main_service_connection.cpp` | `get_service_binary_path_from_scm(expectedPath` | Pipe identity compares against the SCM-registered service binary |
| `main_service_admin_client.cpp` | `apply_protected_service_dir_dacl` | Service install directory DACL is hardened before SCM registration |
| `main_service_admin_client.cpp` | `restore_inherited_dacl(installDir` | Service uninstall restores the adjacent directory DACL |
| `main_service_admin_client.cpp` | `directory_path_is_root_or_share_root_w` | Service uninstall will not restore DACLs on a drive root or UNC share root |
| `main_service_request_policy.cpp` | `Requested GPU identity no longer matches` | Requested GPU target is validated before mutating service-global selection |
| `service_lifecycle_policy.h` | `authenticationId` / `service_lifecycle_identity_equal` | Logon coalescing identity uses session ID + SID + authentication LUID |
| `main_service_persist.cpp` | `ServiceRestartReapplySnapshot` | Restart snapshots carry target GPU identity |
| `main_crash_artifacts.cpp` | `resolve_service_machine_data_dir` | Service crash artifacts use the machine service data directory |
| `main_crash_artifacts.cpp` | `gc_crash_dir_source(` | The crash artifact directory comes from the shared fail-closed policy |
| `main_crash_artifacts.cpp` | absence of `StringCchCopyA(out, outSize, ".")` | Crash artifacts never fall back to the current working directory |
| `main_crash_artifacts.cpp` | `MiniDumpWriteDump(` x1 | Every crash path shares one minidump writer |
| `ssp_glue.cpp` | `gc_invoke_fatal_dump_hook(GC_FATAL_STACK_SMASH` before `__debugbreak();` | A smashed stack is reported without depending on breakpoint dispatch |
| `linux_crash_breadcrumb.h` | `gc_crash_report_fd_slot()`, `gc_crash_report_path_slot()`, absence of `setrlimit(` | One program-wide report descriptor and path; the user's `ulimit -c` is never overridden |
| `linux_crash_breadcrumb.h` / `linux_crash_report.cpp` | `gc_crash_report_open_on_demand`, `if (!data \|\| length == 0) return;`, `gc_crash_report_reserve_slot`, absence of `O_CREAT` in the .cpp | F-LNX-CRASH-LAZY: the report file is created by the handler, never at arm time, so a report exists ⇔ a crash wrote to it |
| `build.py` / `crash_artifacts.py` | `-Wl,--build-id=sha1`, build-id equality | Linux symbols exist and match the shipped binary |
| `main_service_client_commands.cpp` | `(DWORD)service_operation_recovery_response_timeout_ms(),` (matched as the CALL, because the rationale comment beside it names the helper too) | The Windows operation-result query outlasts the mutation it recovers instead of carrying a 5000 ms literal |
| `linux_daemon_transport.cpp` | header-first read helpers, `linux_daemon_deadline_policy.h`, `linux_daemon_command_response_timeout_ms`, `exchangeDeadline`/`frameDeadline`, `SOCK_NONBLOCK` before `connect(fd,`, `note_exchange_duration(`; absence of `GC_DAEMON_IO_TIMEOUT_MS`, `daemon_read_exact(`, `daemon_write_exact(` | F-DAEMON-DEADLINE: deadlines are derived per role, one deadline spans a whole exchange, the connect cannot hang on a full backlog, and slow turnarounds are measured |
| `linux_daemon_client.h` / `linux_daemon_deadline_policy.h` | `linux_daemon_recovery_remaining_ms`, `linux_daemon_recovery_may_retry`, `SERVICE_OPERATION_OUTCOME_UNKNOWN`, `linux_daemon_connect_reachability` | The outcome recovery outlasts the mutation it recovers, cannot spin on a prompt failure, and an unrecovered write is reported as unknown rather than failed |
| `linux_tui_refresh.cpp` / `linux_tui_mutation_actions.cpp` | `linux_daemon_failure_means_offline`, `Apply outcome unknown`, `Reset outcome unknown` | A busy daemon does not tear down live authority, and an unrecovered mutation is never presented as a failed one |
| `linux_service_install.cpp` / `linux_systemd_notify.cpp` | `GC_INSTALL_BIN`, deterministic activation, `READY=1` | Protected staged binary, unconditional restart/version verification, and readiness only after replay/listen |
| `build.py` | `_verify_cached_tool_binary` | Cached toolchains are verified against pinned executable digests. The self-test in `run_build_script_regression_tests()` drives the tamper path deliberately and passes `mismatch_expected=True`, so a green run never prints an `ERROR:` digest-mismatch line — that line must stay rare enough to mean something |
| `main_service_admin_client.cpp` | `wait_for_helper_process_bounded` | Elevated helper waits are bounded |
| `profile_startup_policy.h` / `main_startup_profiles.cpp` | `STARTUP_EDITOR_SOURCE_LIVE_SNAPSHOT` / `show_live_gpu_state_for_disabled_app_launch` | Disabled app-start shows the current service snapshot; selected saved intent requires explicit Load |
| `desired_settings_helpers.cpp` | `desired_settings_match_active_service_intent` | App-start profile can be compared to service active desired intent (wraps `desired_active_intent_matches()` in `desired_active_intent_match.h`, which the Linux TUI's loaded-slot verdict also uses) |
| `main_startup_profiles.cpp` | `already active in background service; skipping reset-before-apply` | App-start auto-load skips disruptive reset/apply when the service already owns the same intent |
| `main_startup_profiles.cpp` | order: `desired_settings_match_active_service_intent(&desired` before `desired.resetOcBeforeApply = true;` | App-start active-service match is checked before reset-before-apply |
| `gpu_backend_apply.cpp` | `attempting driver write anyway` | Explicit memory offsets outside reported range are attempted |
| `main_gpu_state.cpp` | `live_selective_gpu_offset_matches_requested_shape` | Persisted selective GPU offset must match live VF shape |
| `main_gpu_state.cpp` | `runtime selective: ignoring persisted request` | Stale persisted selective GPU offsets are ignored |
| `main_gpu_state.cpp` | `non-selective request clears runtime state` | Uniform GPU offsets clear runtime selective state |
| `main_gpu_state.cpp` | `debug_log_on_change("current_applied_gpu_offset_mhz: not Blackwell` | Stable GPU-offset display diagnostics are change-gated |
| `main_runtime_gpu.cpp` | `debug_log_on_change("populate_global_controls: dirty=` | Global control refresh diagnostics are change-gated |
| `gpu_backend_apply.cpp` | `interactive && !app_is_service_process()` | Service applies do not inherit stale GUI lock state |
| `gpu_backend_apply.cpp` | `post-apply lock clear: no lock requested` | No-lock service applies clear stale lock markers |
| `gpu_backend_apply.cpp` | `non-tail %s point %d actual %u MHz != target` | Non-tail readback/explicit artifacts are verification-only |
| `gpu_backend_apply.cpp` | `keeping strict lock target` | Tail mismatches do not mutate requested lock intent |
| `gpu_backend_apply.cpp` | `not rewriting tail above lock` | Monotonicity handling cannot raise a locked tail above the user's lock |
| `main_runtime_gpu.cpp` | `capture_gui_desired_settings(&resetFull, true, true, false` | GUI apply captures sparse VF intent |
| `main_runtime_gpu.cpp` | `capture_gui_desired_settings(&guiDesired, true, true, false` | Profile save captures sparse VF intent |
| `main_gpu_state.cpp` | `skippedLockedTail ? 4 : 3` | Selective GPU offset detection rejects two-point high-edit false positives |
| `config_profile_repair.cpp` | `profile repair: removed non-tail readback artifact` | Legacy locked-curve profile repair is logged |
| `main_tail_diagnostics.cpp` | `diagnostic only, NO reapply` | Runtime tail drift is diagnostic-only and cannot queue a reapply |
| `main_tail_diagnostics.cpp` | `s_tailDriftLastLoggedValid` | Tail drift diagnostics log first/change/reappeared drift instead of every telemetry poll |
| `main_tail_diagnostics.cpp` | `is_curve_point_visible_in_gui(ci)` | Runtime tail drift diagnostics skip hidden/unpopulated VF endpoints |
| `service_lifecycle_policy.h` / `main_service_logon_coordinator.cpp` | `service_lifecycle_reduce` / `service_lifecycle_thread_proc` | One pure reducer and long-lived worker coalesce logon, suspend, recovery, logoff, supersession, lockout, and stop |
| `main_service_dxgi_readiness.cpp` / `main_service_logon_coordinator.cpp` | `RegisterAdaptersChangedEvent` / `WaitForMultipleObjects(..., INFINITE)` | A user-mode adapter-set change wakes still-pending recovery without a deadline, polling, sleeps, timers, hardware probes, or a per-event thread |
| `service_lifecycle_policy.h` | `service_build_profile_transition_request` / `service_build_full_restore_request` | Named profiles replace ownership safely while sparse restores touch only owned domains |
| `selected_gpu_pnp_policy.h` / `main_service_selected_gpu_pnp.cpp` | exact PCI identity parser/matcher / selected-adapter CM registration | Global devnode cues cannot impersonate selected-GPU recovery evidence |
| `entry.cpp` / `main_service_client_commands.cpp` / `main_service_pipe.cpp` | `SERVICE_CMD_LOGON_HANDOFF` | Every task invocation makes a settings-free authenticated handoff; service derives the profile |
| `main_service_controlled_restart.cpp` / `main_service_host.cpp` | `ordinary non-mutating startup` / controlled validation before `SERVICE_RUNNING` | Install, repair, ordinary SCM start/restart, and snapshot-only startup cannot replay settings |
| `main_service_persist.cpp` | `service_controlled_recovery_authorization.bin` | Controlled recovery is nonce/process/boot/snapshot-bound; stale, wrong, missing, and corrupt authorization fails closed |
| `main_service_recovery_clock.cpp` / `service_recovery_policy.h` | `QueryUnbiasedInterruptTime` / `service_compute_proof_age_ms` | Driver proof counts awake time only and rejects old/cross-boot stamp formats |
| `main_service_recovery_ledger.cpp` / `service_recovery_policy.h` | `service_record_recovery_evidence` / `service_recovery_evidence_already_recorded` | Corroborating recovery observations are deduplicated and spam history persists across automatic success |
| `service_recovery_policy.h` / `main_service_controlled_restart.cpp` | `service_classify_controlled_recovery_scm_stop_state` / `NotifyServiceStatusChangeW` / single `StartServiceW` | Old process publishes `STOP_PENDING`; helper accepts its PID-ambiguous form after the pinned dedicated parent exit, waits for SCM-owned `STOPPED` without polling/sleeps, revalidates authorization, and has one start attempt |
| `main_service_recovery_ledger.cpp` | `ledgerPathReady` / `legacyPathReady` | Explicit history acknowledgement fails closed if either protected path cannot be resolved or deleted |
| `main_service_persist.cpp` | `service_auto_restore_lockout.bin` | Sticky lockout survives restarts and automatic origins cannot clear it |
| `main_service_host.cpp` / `main_service_lifecycle_events.cpp` | `PBT_APMSUSPEND` / `PBT_APMRESUMECRITICAL` / `DBT_DEVNODES_CHANGED` | Suspend generations restore once, exact power events are diagnosed, and null/global devnode notifications are read-only cues |
| `config_utils.cpp` | `update_logon_profile_selection_transaction` | Both logon-profile keys commit/read back under one lock; failure cannot leave a half-selection |
| `main_startup_task_definition.cpp` | `startup_task_definition_classify_xml` | Executable fixtures classify canonical, compatible legacy, and broken task XML |
| `config_profiles_ui.cpp` | `sync_applied_profile_from_service_metadata` | Applied indicator follows service ownership metadata, never live VF drift |
| `main_service_request_policy.cpp` | `PROFILE_READ_FOR_OWNERSHIP` inside `service_profile_record_describes_intent` / `g_serviceActiveDesired` inside `service_confirm_profile_metadata_from_active_intent` | The service proves a claimed slot drift-free, and re-checks a delta Apply against the intent actually in force |
| `main_service_pipe.cpp` | `service_record_apply_profile_identity(&request,` / absence of `g_serviceActiveProfileSource = profileSource;` | A successful APPLY publishes its identity through the two-stage recorder, not the pre-write verdict |
| `main_fan_runtime.cpp` / `tray_presentation.cpp` / `config_profiles_gui_state.cpp` / `gui_mutation_worker.cpp` | `gui_apply_in_flight_*` | Tray theme, tray tooltip, and main-window status all report an in-flight write, driven from the mutation queue |
| `ui_main.cpp` / `gui_apply_in_flight.cpp` / `ui_main_window.cpp` | `gui_draw_apply_in_flight_banner(` in `draw_gui_scene`, the `g_app.applyInFlight` paint guard, `APPLY_IN_FLIGHT_TIMER_ID`, absence of `Sleep(` | The banner is painted only while a write runs, animates from a timer rather than by blocking the pump, and a timer outliving its state stops itself |
| `service_protocol.h` / `service_apply_severity_policy.h` / `service_protocol_validation.h` / `main_service_pipe.cpp` / `linux_daemon.cpp` / `gpu_backend_apply.cpp` | `service_response_resolve_outcome_severity(` ordered before the response write on both producers, `service_outcome_severity_matches_status(` in the validator, `service_apply_outcome_severity_for_lock_mode(` in the backend | Severity is derived once per producer at its single write-out point, validated against `status`, and a partial verify is reported as a warning instead of a silent success; hard NVML pins ignore VF tail readback |
| `ui_mutation_completion.cpp` / `gui_mutation_result_policy.h` / `gui_mutation_worker.cpp` | `completion->response.outcomeSeverity` + `set_profile_status_text(` in `set_mutation_result_status_line`, the `needs_prompt` early return in `present_manual_mutation_result`, `gui_mutation_queued_status_text(`, absence of the old background-operation wording | A clean manual result reports on the status line and raises no dialog; the window reads the published severity rather than reconstructing it from `message` |
| `auto_profile_win32.cpp` / `ui_mutation_completion.cpp` | `service_apply_origin_is_explicit(` guarding the queued line, the already-applied line, and the completion line | An explicit tray/hotkey pick reports its outcome in the window; a rule-driven foreground switch stays silent |
| `gui_tray_menu.cpp` / `main_fan_runtime.cpp` / `ui_main_window.cpp` | `SetForegroundWindow(owner)` and `TPM_RETURNCMD` inside `show_tray_menu`, absence of `SetForegroundWindow(hwnd)` there, the single `WS_EX_TOOLWINDOW, TRAY_MENU_OWNER_CLASS_NAME` creation, absence of `ShowWindow`, absence of `TRAY_MENU_EXIT_ID` in the fan runtime, `destroy_tray_menu_owner_window();` | Opening the tray menu takes the foreground through a never-shown owner instead of raising the main window, forwards the pick by hand, and releases the owner with the tray icon |
| `config_profiles_gui_state.cpp` | `g_app.guiGpuOffsetFromProfileLoad = true;` | Profile population marks the editor value as profile-sourced (exempt from the high-overclock confirm) |
| `ui_main_apply.cpp` | `oc_high_warn_decide(` | Manual Apply consults the high-overclock policy |
| `auto_profile_win32.cpp` / `main_startup_profiles.cpp` | absence of `oc_high_warn_decide` | Automation can never raise the high-overclock dialog |
| `ui_oc_hints.cpp` | absence of `EM_SETCUEBANNER` | Cue banners never paint on these always-populated edits |
| `ui_oc_hints.cpp` | `TTM_SETTIPBKCOLOR` / `TTM_SETTIPTEXTCOLOR` | Tooltips use the application palette, not the system info-tip yellow |
| `message_box_policy.h` | `set.escapeId = GC_ID_NO;` | Dismissing a Yes/No prompt answers No, never Yes |
| `ui_message_box.cpp` | `is_system_dark_theme_active()` | The prompt palette follows the OS theme |
| every prompting GUI shard | absence of `MessageBoxA(` | Prompts go through the themed box (entry.cpp excluded: window-creation failure) |
| `main_gpu_state.cpp` | `current_green_curve_fan_intent_mode` | Fan state uses a Green Curve-owned intent helper |
| `main_state_sync.cpp` | `external live fan policy observed fanIsAuto=0 gcIntent=Auto` | Service snapshots preserve Auto intent when an external fan controller is manual |
| `ui_main_window.cpp` | `preserved visible GUI fan intent` | Profile Save preserves visible fan mode over live external fan policy |
| `main_gpu_front.cpp` | `retaining last known backend for same PCI adapter` | Transient NVAPI metadata failures keep the last known backend for the same GPU |
| `main_gpu_front.cpp` | `nvapi_read_gpu_metadata: archStatus=` | GPU metadata logs architecture query status for Blackwell/best-effort diagnosis |
| `main_state_sync.cpp` | `reporting active desired lock` | Service snapshots prefer active lock intent over live tail detection |
| `ui_lock_checkbox.cpp` | `WM_LBUTTONDBLCLK` / `paired double-click release suppressed` | Lock checkbox double-click and orphan trailing release cannot advance tri-state twice |
| `gpu_backend.cpp` | `live lock detection suppressed; preserving intent` | Live lock auto-detection cannot clear configured lock intent |
| `gpu_backend.cpp` | `requestedMHz=` | GUI-side service apply sync preserves requested lock MHz |
| `ui_main_graph.cpp` | `displayed_curve_mhz_for_gui_point` | GUI graph still has a live-readback path for points the editor does not determine (the editor half is the resolved `GuiGraphPreviewPoint`) |
| `ui_main_graph.cpp` | `gui_pending_graph_preview(ci)` | The graph plots the resolved preview instead of re-deriving it behind the repaint gate's back |
| `ui_main_graph.cpp` | *(forbidden)* `g_app.guiCurvePointExplicit` | Point ownership is resolved once into the preview; a second copy in the renderer is what the repaint gate misses |
| `ui_pending_changes.cpp` | `if (curveOrLockFlipped \|\| previewMoved > 0)` | The graph repaints when the pending VALUES move, not only when the pending presentation flips |
| `ui_pending_changes.cpp` | `gui_pending_resolve_graph_preview(out);` | The preview is resolved on every evaluation path, including the clean-editor early returns |
| `gui_pending_changes_policy.h` | `gui_graph_preview_point_equal` | What the graph draws for a point is one comparable record, so the repaint gate cannot drift from the renderer |
| `ui_lock_checkbox.cpp` | `gui_pending_changes_refresh();` | The lock checkbox re-evaluates the pending state after its dirty transition re-snapshots `GuiDraft` |
| `ui_main_graph.cpp` | `gui locked tail live readback drift:` | GUI logs live locked-tail readback drift instead of hiding it (the gate's actual string; the wiki previously named a `live readback drift hidden in graph` message that no longer exists anywhere) |
| `desired_settings_helpers.cpp` | `desired_is_fan_only_apply_request` | Fan-only apply requests are detected without curve/OC fields |
| `desired_settings_helpers.cpp` | `desired_updates_curve_or_gpu_offset_state` | Memory/power-only partial applies do not replace sparse curve intent |
| `main_service_apply_runtime.cpp` | `merged fan-only request into active desired` | Service fan-only applies preserve active curve intent |
| `gpu_backend.cpp` | `skipped VF edit repaint for fan-only apply` | GUI client fan-only applies do not clear sparse curve masks |
| `ui_main_window.cpp` | `preserving VF editor intent after fan-only apply` | Main apply handler preserves VF editor state after fan-only apply |
| `main_runtime_control.cpp` | `curvePoints=%d (%s)` | GUI capture logs sparse curve point lists |
| `config_profiles.cpp` | `point74=%d/%u point75=%d/%u point76=%d/%u` | Profile save logs edited pre-tail VF points |
| `main_shell.cpp` | `preserving requested value` | Config memory offsets are not clamped to reported range |
| `main_runtime_nvml.cpp` | `parse_cli_point_arg_w(arg, &idx)` | CLI point parsing |
| `build.py` | `--check` | Check build flag |
| `build.py` | `--test` | Test flag |
| `build.py` | `compile_commands.json` | LSP support |
| `.gitignore` | `*.7z` | Windows release archives ignored |
| `.gitignore` | `*.tar.xz` | Linux release archives ignored |
| `.gitattributes` | `*.sh text eol=lf` | Shell scripts are LF regardless of host autocrlf |
| `build.py` | `normalize=(os_name == "linux")` | Linux release text is rewritten to LF at packaging time |
| `build.py` | *(forbidden)* `os.chmod(staged, 0o755)` | The executable bit comes from the archive header, not a Windows no-op chmod |
| `release_manifest.py` | `def write_linux_tarball` | The Linux archive records Unix modes |
| `release_manifest.py` | `Linux cannot run a CRLF shell script` | The finished tarball is rejected if shipped text carries CRLF |
| `security_gates.py` | `def check_linux_release_packaging` | A real packaging round-trip covers the Linux archive |
| `build.py` | `-fstack-protector-strong` | Stack protector flag retained |
| `build.py` | `llvm_bin = os.path.dirname(LLVM_MINGW_CLANG)` | ASan tests can find bundled sanitizer runtime |
| `config_utils.cpp` | `errno == ERANGE` | Windows integer parser rejects overflow/underflow |
| `linux_port.cpp` | `errno == ERANGE` | Linux integer parser rejects overflow/underflow |
| `fan_curve.cpp` | `fan_curve_set_default(config)` | Degenerate fan curve normalization falls back safely |
| `app_shared.h` | `len > bufSize - offset` | HeapBuffer bounds checks avoid size_t addition overflow |
| `main_service_connection.cpp` | `Service response protocol mismatch` | Service responses are validated before use |
| `main_diagnostics.cpp` | `write_all_to_handle` | File writes use size_t-safe chunked helper |
| `build.py` | `generate_lsp=not args.sanitizer` | Sanitizer check does not dirty `compile_commands.json` |
| `main_service_connection.cpp` | `GetNamedPipeServerProcessId` | GUI validates pipe server PID against SCM service process |
| `main_service_client_commands.cpp` | `compatible build mismatch accepted` | GUI accepts same-version/protocol service build-number drift |
| `main_diagnostics.cpp` | `write_text_file_atomic_service` | Service writes use hardened temp/final path policy |
| `gpu_core.h` / `service_protocol.h` | `GpuAdapterInfo` / `targetGpu` | Protocol carries GPU identity |
| `gpu_backend_apply.cpp` | `reset_oc_before_gui_apply` | GUI OC applies reset prior OC baseline before applying |
| `ui_main_window.cpp` / `profile_save_policy.h` | `profile_save_uses_gui_capture` | Profile Save uses live hardware defaults only when neither the editor nor the applied state owns curve/lock intent; an applied pin/curve uses the GUI capture so the saved slot keeps matching the active profile and the tray tick survives |
| `desired_active_intent_match.h` / `profile_ownership_policy.h` | `profile_ownership_fan_mismatch_allowed` | The post-apply/ownership checks ignore an unclaimed fan domain only when the profile's fan is Auto (12737-12738: a Fixed/Curve profile never matches); the strict pre-write profile claim check still requires full fan equality |
| `app_shared.h` | `guiHasUserModifiedValues` | Flag reset in populate_desired_into_gui, set in EN_CHANGE handlers; prevents stale loaded-profile values from being saved |
| `main_runtime_gpu.cpp` | `resetOcBeforeApply = true` | GUI OC capture sends explicit reset-before-apply target |
| `main_runtime_nvml.cpp` | `nvml_select_device_for_selected_gpu` | NVML/NVAPI matching prefers selected GPU PCI identity |
| `ui_main_controls.cpp` | `gpuSelectY = dp(10)` | GPU selector stays in the graph header gap |
| `main_layout_policy.h` | `main_layout_build_plan` | Pure responsive layout chooses graph height, VF columns/rows, section boundaries, and overflow |
| `ui_main_layout.cpp` / `ui_main_window.cpp` | stable scrollbar convergence / `WM_DPICHANGED` | Full content remains reachable across custom DPI, small work areas, and monitor changes |
| `main_service_connection.cpp` | `does not match expected` | Pipe server executable path verified against expected service binary |
| `main_service_connection.cpp` | `get_process_image_path` | Pipe server process image path queried for verification |
| `main_diagnostics.cpp` | `parent dir verified` | Service file-write verifies parent directory before temp creation |
| `main_diagnostics.cpp` | `FILE_FLAG_OPEN_REPARSE_POINT` | Service file-write opens parent without following reparse points |
| `gpu_backend_apply.cpp` | `fan failure triggered rollback` | Fan apply failure triggers rollback of earlier hardware writes |
| `main_runtime_nvml.cpp` | `refusing ordinal fallback` | Multi-GPU ordinal fallback blocked when PCI identity is available |
| `main_fan_runtime.cpp` | `fan auto write` | Fan auto mode applied before stopping runtime |
| `main_fan_runtime.cpp` | `restored driver auto, runtime stopped` | Fan auto apply logs successful restore before stopping runtime |
| `main_runtime_nvml.cpp` | `rollbackFailures` | Multi-fan rollback tracks individual rollback failures |
| `main_gpu_state.cpp` | `rejecting out-of-range gpuOffsetMHz` | Persisted selective GPU offset range-checked before use |
| `main_service_fan_worker.cpp` | `thread handle preserved` | Fan thread handle preserved on timeout to prevent replacement |
| `main_shell.cpp` | `draw_checkbox_tick_smooth(hdc, &box, RGB(0xE8, 0xF2, 0xFF))` | Lock "Lk" FLATTEN tick uses the shared anti-aliased checkmark renderer (not a jagged raw-GDI Polyline) |
| `main_shell.cpp` | *(forbid)* `Polyline(hdc, pts, 3)` | Lock checkbox no longer hand-rolls the aliased GDI checkmark |
| `ui_main_window.cpp` | `decide_lock_activation(` | Every lock notification routes through compiled activation policy |
| `ui_main_window.cpp` | `lock checkbox command: vi=%d notify=%u decision=` | Notification, gesture, press-state, current-state, and decision are logged |
| `ui_lock_checkbox.cpp` | `activate_lock_checkbox_once` | The tri-state mutation has one centralized entry point |
| `ui_main.cpp` | `lock checkbox subclass install FAILED` | Failure to install gesture-level hardening is diagnosed |

## Conventions

- Tests do **not** touch GPU hardware
- **Fixtures must be re-runnable.** The DACL fixtures used to name their scratch
  directory by PID alone and remove it with a bare `RemoveDirectoryW`. Because
  the fixture had just applied a *protected* DACL, that removal silently failed
  and leaked the directory; when Windows later reused the PID the next run
  failed at return 167 with no real defect. They now create a
  performance-counter-unique directory via `gc_make_unique_temp_dir()` and tear
  it down with `gc_remove_protected_temp_dir()`, which restores inheritance
  using the same `restore_inherited_dacl()` production uninstall uses, and the
  teardown result is asserted (returns 171/139) so a future leak fails loudly
  instead of accumulating.
- Main-window layout coverage includes the reported 3440x1440/custom-140% case,
  the captured zero-to-78-point 4K/150%-DPI content-growth regression,
  work-area clamping/no-shrink behavior, impossible high-DPI overflow, and 800
  DPI/viewport combinations. It asserts
  exact overflow, all 87 populated point-cell bounds, and monotonic
  non-overlapping section boundaries without creating a visible window.
  It also pins first-launch work-area centering, oversized clamping,
  center-preserving late growth, and identical labeled/unlabeled checkbox box
  metrics at 150% DPI. Source guards cover placement persistence and dark
  auto-profile dropdown/checkbox rendering.
- Auto-profile owner-draw checkbox state has pure set/get/toggle cases (returns
  735–737). Source guards require explicit dialog-model state and synchronous
  repaint, and forbid the `BM_GETCHECK,`/`BM_SETCHECK,` call form because
  `BS_OWNERDRAW` does not provide native checkbox-state storage.
- **Owner-draw checkbox repaint gate (pure, F-CHECKBOX-PAINT, returns
  1650-1655):** the first projection against an unpainted mirror repaints, a
  steady state is inert so background probes cannot flicker, **a checked ->
  unchecked transition repaints (1652)**, and an unknown mirror always repaints.
  1652 is the reported bug reproduced: with the old `BM_GETCHECK` gate emulated
  (always "unchecked"), the harness exits 1652 exactly. The old gate could not be
  unit-tested at all — it needed an `HWND` — so extracting the predicate is what
  made the regression reachable. The guards in `tools/ui_gates.py` forbid the
  call form across every shard that paints or projects one of these controls,
  matching `BM_GETCHECK,` with the trailing comma so the comments explaining
  *why* the rule exists can stay next to the code.
- **Labeled-checkbox hit area (pure, F-CHECKBOX-HIT, returns 1640-1646):** across
  96/120/144/192 DPI, the caption starts exactly at the offset the renderer draws
  it (`inset + box + gap`), the control covers every caption pixel, only the
  balancing inset follows the caption, the box-to-caption gap is inside the
  control so there is no dead stripe mid-control, a caption 40px wider widens the
  control by exactly 40, and the fit stays strictly below the fixed widths it
  replaced — that last one is the point: the old widths handed out empty
  background as a silent toggle. A captionless control still reserves the box,
  and a negative measurement cannot yield a sub-1-pixel width. Source guards
  (`tools/ui_gates.py`) forbid `SS_NOTIFY` in `entry.cpp` and `STN_CLICKED` in
  `ui_main_window.cpp` — a caption in a separate `STATIC` is what left the gap
  dead and forced the untheme-able system grey-text on the disabled label —
  require both runtime re-fit calls, and require the renderer and the fit to read
  the same inset/gap metrics.
- **Never compare a `%TEMP%`-derived path by text.** GitHub's Windows runners
  spell `%TEMP%` with an 8.3 component (`RUNNER~1`), while the shell, the
  loader and most resolvers hand back the long form. Compare file identity
  (volume serial + file index; see `same_file_object()` in
  `service_install_tests.cpp`) instead. 7087 failed on CI only for this
  reason (2026-10-22). To reproduce locally, point `TEMP`/`TMP` at the 8.3
  spelling of a long-named scratch folder before `python build.py --test`.
- New tests must be deterministic and avoid sleeps, polling, or wall-clock
  thresholds. The obsolete RC6d wall-clock serialization test was removed;
  runtime-lock behavior is now pinned by policy tests and operation-scoped
  source/order guards.
- Exit code 0 = pass, non-zero = fail with specific code indicating which check
- The harness links `fan_curve.cpp`, `config_utils.cpp`, `app_shared.cpp`,
  `service_acl.cpp`, `service_path_chain.cpp`, `vf_backends.cpp`, and
  `platform_win32.cpp` on Windows. It
  directly includes selected pure implementation/policy files such as task XML,
  lifecycle, recovery, PnP identity, auto-profile, and layout helpers.

## Static analysis and CI release gates

`python build.py --tidy` is a hard ratchet implemented by
`tools/static_analysis.py`. Windows uses bundled llvm-mingw clang-tidy; Linux
uses a host-native analyzer and a filtered host compile database. Findings
already in `tidy-baseline.txt` are reported, while any new diagnostic,
`clang-diagnostic-error`, missing analyzer, or non-zero tool exit fails.
The current baseline has 39 entries. The 2026-07-29 split-file drift was fixed
in code (explicit CLI argv ownership/advancement, complete switches, and the
profile comparison), then `--tidy-baseline` removed exactly three obsolete
entries; no new finding was accepted into the baseline. That pruning predates
the 2026-07-30 add-only rule: `--tidy-baseline` no longer removes anything
except entries whose source file is gone, so an equivalent cleanup today is a
hand deletion of the lines the run lists.

The ratchet's own matching rules are covered by `static_analysis.run_self_tests()`,
called from `run_build_script_regression_tests()` so `--test` exercises them on
every host with no toolchain required. They assert what the 2026-07-30 CI
failure violated: an LLVM 18 diagnostic and an LLVM 20+ diagnostic for the same
check cover each other (alias-set intersection both ways), an unrelated check or
the same check in another file is still a new finding, line numbers stay out of
the key, `SHARD_HEADER_FILTER` keeps the amalgamated `.cpp` shards in scope and
`.h`/toolchain headers out, and `_merge_baseline()` keeps an entry this host did
not report while dropping one whose source file is gone. `check_ratchet_wiring()`
holds the matching source guards, in `tools/static_analysis.py` because build.py
stays under its size ratchet. End-to-end verification is in
[build.md](build.md#cross-version-portability-2026-07-30).

**`--header-filter` does not cover analyzer diagnostics (2026-12-02).** "`.h`
headers stay out" holds for ordinary checks only. Against the pinned LLVM
22.1.6 `llvm-mingw/bin/clang-tidy.exe`, one header carrying both a
`bugprone-branch-clone` and a `clang-analyzer-security.ArrayBound` reports only
the analyzer finding; the branch clone is suppressed as the filter promises.
That is what broke the `windows` job on the 2026-12-01 `main` pushes:
`live_sensor_display_columns()` in `live_sensor_strip.h` walked a `const char*`
with `for (const unsigned char* p = ...; p && *p; ++p)`, and the formatter hands
it the separator literals `""` / `" "` / `"  "`. clang-analyzer's string-literal
extent stops before the terminator and it does not constrain the load of the
terminator, so it reads the walk as one element past the end of the literal --
a false positive, answered in code (indexed `for (size_t i = 0; text[i]; ++i)`
loop plus one up-front null guard, which also drops the `p &&` that tested an
invariant every iteration) rather than with a baseline entry. Treat
`source/*.h` code that a `clang-analyzer-*` check can reach as in scope: write a
byte walk as an index loop, do not expect the baseline and the filter to absorb
it, and expect only the local `--tidy` run to say so before CI does. Assertion
14626 pins what the counter returns for `""`, `" "`, two spaces, ASCII, the
2-byte degree sign, a 4-byte sequence and `nullptr`; a reverted pointer walk
keeps that test green and re-arms the analyzer finding, because the test
translation unit calls the counter with the same literals.

For `main` pushes and pull requests, CI runs the ratchet and bounded fuzzing on
both native hosts. It also runs the actual full packaging commands (`--target windows` and
`--target linux`), so archive/setup assembly and exact manifest verification
are merge gates rather than a manual-only path. The Linux job deliberately
does **not** install p7zip: the Linux `.tar.xz` is written by the standard
library, and leaving 7-Zip off that runner turns a reintroduced dependency
into a failing packaging step instead of a silent one. (The separate manual
release workflow is the exception: it installs `p7zip-full` because it must
produce the Windows `.7z` archives and setup executables too.)
The CI workflow requests only `contents: read`, and `check_workflow_structure()`
rejects tab-indented or file-scope workflow steps so a malformed YAML edit
cannot turn every merge gate into a silent no-op.

### Linux release packaging round-trip (`check_linux_release_packaging`)

`tools/security_gates.py` runs the real packaging helpers over a fixture that
reproduces exactly what a Windows working tree hands the packager: CRLF text and
no filesystem executable bit. It stages through `stage_release_file()`, writes a
`.tar.xz` with `write_linux_tarball()`, then re-opens the finished archive and
asserts LF-only text, a `#!` shebang, `0755` on `greencurve` and
`greencurve-setup.sh`, `0644` on `README.md`/`LICENSE`, and `uid/gid 0` — plus
that the ELF fixture's own CR bytes survived untouched, since normalization is
for text only. Three hand-built broken archives (CRLF script, `0644` script, no
shebang) must each be rejected by `verify_linux_tarball()`; verification reads
the archive rather than the staging tree, so a writer bug cannot pass by
agreeing with the code that fed it. `check_packaging_skip_warning()` additionally
asserts that `report_packaging_skipped()` *raises* on a Linux entry.

This suite fails against the pre-2026-07-29 behaviour on both counts.
`tools/linux_gates.py: check_setup_script_line_endings()` is the source-side
half: it reads `tools/greencurve-setup.sh` as bytes and rejects a CRLF working
copy, which `.gitattributes` alone cannot fix in a clone made before it existed.

### Full Windows cross-builds from a Linux host

`python build.py` now preserves the full Windows + Linux default matrix on a
Linux host. It downloads the SHA-256-pinned upstream Ubuntu llvm-mingw 20260519
bundle into the host-separated `llvm-mingw-linux/` cache and invokes its
target-prefixed `x86_64-w64-mingw32-clang++`; using the bundle's generic
`clang++` would silently select `x86_64-unknown-linux-gnu` and reject `-mguard=cf`.
Its native `llvm-rc`, `llvm-objcopy`, `llvm-strip`, `llvm-readobj`,
`llvm-pdbutil`, and `llvm-nm` replace the former hard-coded `.exe`
tool paths. Verified archive symlinks are recreated only when their resolved
target stays inside the toolchain root.

The Linux host now exercises the real Windows release paths, not just syntax:

- x64 GUI/service compile as parallel LTO bitcode objects, link with CFG/ICF,
  and pass PE hardening plus PDB verification;
- ARM64 GUI/service retain the Zig object-first no-LTO path and pass PE
  hardening, BTI/PAC/AUT, and private-debug verification;
- `llvm-rc` builds the application and installer resources;
- 7-Zip produces and reads back both Windows archives; and
- both setup executables are built and verified. Without `cabinet.dll`, their
  payload uses the installer's existing checked `METHOD_STORE` fallback.

The build-script regression suite pins `resolve_targets("all") ==
["windows", "linux"]`, rejects any `.exe` tool selected on Linux, and requires
the native tar asset. The release gates remain the end-to-end proof.

Linux x64 gained full LTO in the same work. Both its object compilation and
link flags must contain `-flto`; the completed check retained split symbols,
ELF hardening, and 559 `endbr64` instructions. ARM64 was tested rather than
assumed: Linux full LTO, Linux ThinLTO, and Windows full LTO all linked but
emitted zero BTI/PAC/AUT instructions, so every artifact was rejected and both
ARM64 paths remain `-O2 -fno-lto`.

## Fuzzing (`python build.py --fuzz`)

Coverage-guided fuzzing over the untrusted-input boundaries. Harnesses live in
**`tests/fuzz_main.cpp`**; the driver is `run_fuzz_targets()` in
**`tools/security_gates.py`**.

### libFuzzer works on the pinned toolchain — no MSYS2 needed

llvm-mingw's clang driver **rejects `-fsanitize=fuzzer`** for
`x86_64-w64-windows-gnu`, which long looked like "no fuzzing on this project".
The gate is only on that *convenience flag*. Both halves it normally implies
ship and work on this target:

- `-fsanitize-coverage=inline-8bit-counters,trace-cmp,trace-div,trace-gep,pc-table`
- `llvm-mingw/lib/clang/22/lib/windows/libclang_rt.fuzzer-x86_64.a`

Passing them directly produces a working libFuzzer binary, including combined
with ASan and UBSan. Verified against a planted crash: libFuzzer drove coverage
2→6 and hit it.

The same clang binary accepts `-fsanitize=fuzzer` for `x86_64-pc-windows-msvc`
and `x86_64-linux-gnu`, so **the gate is per-target, not per-distribution**.
MSYS2's clang64 targets the identical `x86_64-w64-windows-gnu` triple and hits
the identical gate — switching to it would change nothing. Rejected approach;
do not revisit.

### Linux host (added 2026-07-28)

Fuzzing had **never run on Linux**: `run_fuzz_targets()` began with an
unconditional `return 0` on non-Windows, so `--fuzz` printed a note and reported
success without building anything. Every result recorded below came from
Windows-compiled builds.

That is not a redundant re-run, because the host is a real variable here.
Windows is LLP64 and Linux LP64, the libc and allocator differ (so ASan sees
different things), and two of the five targets are Linux daemon code —
`vf_snapshot` is `linux_vf_snapshot_structurally_valid()`, `wire_prefix` is
`daemon_accept_disposition()` / `linux_daemon_format_permission_facts()`.
`service_request` validates what the Linux daemon accepts over its Unix socket
from any member of the `greencurve` group.

A Linux host uses a `clang++` from `PATH` with the plain `-fsanitize=fuzzer`
convenience flag (accepted for `x86_64-linux-gnu`), and a missing clang is a
hard error. `FUZZ_LINUX_TARGETS` in `tools/security_gates.py` is the table, and
`fuzz_targets_for_host()` is the pure selector the build-script regressions
exercise. Asking for a Windows-only target on Linux is refused by name rather
than silently running nothing.

**Four of the five targets run on Linux.** `service_request`, `vf_snapshot` and
`wire_prefix` need no extra translation unit at all. `config_strings` joined
them on 2026-07-28 once `parse_fan_value`, `parse_cli_point_arg_w` and
`config_section_header_matches_ascii` moved out of the Win32-only
`config_utils.cpp` into `config_text_utils.cpp`; it links the extra sources
listed in `FUZZ_LINUX_EXTRA_SOURCES` and gets `win32_compat.h` force-included
the same way `tests/regression_main.cpp` does, because the harness names `WCHAR`
and must stay unmodified for the Windows build. Since that same move deleted
`linux_port.cpp`'s private `parse_fan_value`, this target now fuzzes the code
the Linux daemon actually runs.

The one remaining omission is structural, not an oversight: `task_xml`
`#include`s `main_startup_task_definition.cpp`, a Win32 shard.

### Targets

One binary per target (`-DGC_FUZZ_TARGET=N`), so each keeps a focused coverage
signal and its own corpus. Seeds are committed under `tests/fuzz-corpus/<target>/`
and are read-only: libFuzzer writes new inputs to a scratch corpus in
`build-tmp/`, so a run never mutates the repository.

| Target | Function under test | Why it matters |
|---|---|---|
| `service_request` | `validate_service_request_for_ipc()` | The single gate between an unprivileged caller and the privileged service |
| `vf_snapshot` | `linux_vf_snapshot_structurally_valid()` | Driver-ioctl data that is indexed downstream |
| `task_xml` | `startup_task_definition_classify_xml()` | Hand-rolled UTF-16 tag scanner over user/Task-Scheduler-controlled text |
| `config_strings` | `trim_ascii`, `parse_int_strict`, `parse_fan_value`, `config_section_header_matches_ascii`, `parse_cli_point_arg_w` | INI text and CLI arguments |
| `wire_prefix` | `service_wire_prefix_disposition`, `daemon_accept_disposition`, `linux_daemon_format_permission_facts` | Daemon transport classification and a bounded diagnostic formatter |
| `update_manifest` | `gc_update_manifest_parse()`, the URL/redirect allowlist, the backoff schedule | The signed release manifest and where the updater may connect. In production this parser only ever sees signature-verified bytes, so it is not nominally untrusted — it is fuzzed anyway, because "the verifier ran first" is exactly the assumption that must not be load-bearing twice, and the result of a bad manifest should be a refusal rather than memory corruption in a LocalSystem process about to launch an installer |
| `service_response` | `service_response_wire_valid()` | Service response boundary |
| `installer_archive` | Installer container payload header & entry bounds | Elevated setup payload verification |
| `profile_codec` | Portable bank/legacy INI/local slot codecs, `profile_map_topology()`, `profile_resolve_runtime()`, `profile_grid_lower()`, `curve_plan_evaluate()`, `profile_pin_observation_analyze()` | Document parsing/encoding, extreme-range/mask curve planning without driver calls, and Tier 3 sample analysis non-mutation/bounds (mixed-kind and malformed-relation seeds added 2026-11-16) |

### Assertions, not just "did it crash"

Every target asserts the post-conditions its function advertises, via
`GC_FUZZ_CHECK` (`abort()`, because `NDEBUG` compiles `assert` out). A validator
that returns *accepted* while leaving a field out of range is a finding even
with no memory error. Examples pinned today:

- Accepted IPC requests satisfy every documented clamp (`curvePointMHz<=5000`,
  `lockCi` in `[-1, VF_NUM_POINTS)`, `fanPercent` in `[0,100]`, canonical
  `gc_bool8`, NUL-terminated wire strings), and validation is **idempotent** —
  re-validating an accepted request must not change a byte.
- Reason/diagnostic buffers come back NUL-terminated *within* the size passed
  and are never written past it (canary tails catch the overrun).
- The XML classifier returns an in-enum value and is deterministic.

Steering bytes let the fuzzer reach deep validity (e.g. a leading control byte
sets the correct protocol magic/version) instead of burning its budget failing
the first word, while leaving the fully-random shape reachable.

### Running it

```bash
python build.py --fuzz
```

Default is a bounded **20000 runs per target**, measured in iterations rather
than seconds so the gate is deterministic and carries no timing assumption
(`-seed=1` fixes entropy so a CI failure reproduces locally). For a real
session:

```bash
python build.py --fuzz --fuzz-target task_xml --fuzz-runs 1500000
```

`check_fuzz_harness_in_sync()` pins the target table in
`tools/security_gates.py` against the `#define`s in `tests/fuzz_main.cpp` and
requires a non-empty seed corpus plus post-condition assertions for every
target, so a rename cannot quietly disable coverage.

**Negative control performed** (2026-07-25): tightening one post-condition to
something the validator does not guarantee (`lockCi >= 0` instead of `>= -1`)
made `service_request` fail with exit 77 and write a reproducer. The harness
demonstrably detects violations rather than passing vacuously.

**Results so far: no defects found.** Deep sessions on 2026-07-25, all clean:

| Target | Runs | exec/s | Final cov / ft |
|---|---|---|---|
| `task_xml` | 1,500,000 | 22,058 | 242 / 548 |
| `service_request` | 1,000,000 | 55,555 | 150 / 273 |
| `vf_snapshot` | 1,000,000 | 47,619 | 67 / 183 |
| `config_strings` | 1,000,000 | 166,666 | 83 / 196 |
| `wire_prefix` | 1,000,000 | 250,000 | 95 / 214 |

Note the depth gap: `service_request` reaches cov 82 at the bounded 20000-run
gate but cov 150 at 1M runs. The bounded gate is a regression tripwire, not a
substitute for occasional long sessions.

**First Linux-host run (2026-07-28), clean at the bounded gate.** All three
Linux-capable targets passed 20000 runs under ASan+UBSan with clang 22.1.8,
adding 280 / 182 / 272 new corpus units respectively — coverage is genuinely
growing on this host, so these are not re-treading the Windows corpus. No deep
(1M+) Linux session has been run yet; that is the obvious next step and the
place a host-specific defect would most likely surface.

## CET instrumentation gate (`python build.py --check-cet`)

Verifies that `-fcf-protection=full` is actually *effective*, not merely
present on the command line — the "silently ineffective hardening flag" failure
class. Implemented in `check_cet_instrumentation()` in
`tools/security_gates.py`; see [build.md](build.md) for the measured baseline
and the forward-edge/backward-edge distinction.

It walks the PE load-config Guard CF function table and checks each target's
first four bytes for `f3 0f 1e fa`, attributing every target to our source or
to the prebuilt vendor runtime (libc++/libc++abi, libunwind, MinGW CRT — all
shipped without `-fcf-protection`, so they are reported separately rather than
counted as our regressions).

Release binaries are linked with `-s` and carry no symbol table, so attribution
is impossible on them. With no argument the gate therefore **compiles its own
unstripped probe** using the real shipped flag set (minus `-s`), which also
makes it independent of whatever happens to sit in `dist/`. Current result:

```
Guard CF targets           : 312
our targets with endbr64   : 18
our targets WITHOUT endbr64: 0
vendor runtime without endbr64 (expected, prebuilt): 294
```

**Negative control performed** (2026-07-25): removing `-fcf-protection=full`
from `WINDOWS_FLAGS` made the gate exit 1 and name the 18 functions that lost
instrumentation (`WndProc`, the dialog/subclass procs, the thread procs, the
PnP/service callbacks, `__stack_chk_fail`, `__guard_check_icall_fptr`).

## Check builds

`python build.py --check --target <...> --arch <x64|arm64|all>` compiles every
requested OS/architecture combination in isolated temp directories without
replacing release outputs. Artifact gates verify architecture, version,
PE/ELF hardening, private paths, and final ARM64 BTI plus PAC/AUT instructions.

## VF curve comparison tool

`tools/compare_vf_curves.py` compares two `--json` output files and reports:
- Global settings diff (GPU/mem offset, power limit, fan)
- Per-point VF curve diff (freq, volt, offset)
- Tail drift analysis (points 76-126), lock target, spread, drifted count
- Monotonicity violations
- Summary statistics

Usage:
```bash
py -3 tools/compare_vf_curves.py <baseline.json> <comparison.json>
```

See the tail-drift measurement in `llm-wiki/gpu-backend.md` for a real-world usage example.

## Source of truth

- `tests/regression_main.cpp`: the compiled pure harness
- `tests/linux_transport_regression.cpp`: native Linux socket fixture
- `tests/linux_crash_report_regression.cpp`: native Linux crash-artifact fixture
  (fork + real fatal signal). `security_gates.run_linux_fixtures()` loops over
  both native fixtures (`LINUX_FIXTURES`), running them on a Linux host and
  cross-linking them everywhere else.
- `tests/fuzz_main.cpp`: libFuzzer harnesses (one binary per `GC_FUZZ_TARGET`)
- `tests/fuzz_link_check_main.cpp`: `main()` for the non-Linux fuzz
  link-line cross-link; never executed, and not a fuzzing entry point
- `tests/fuzz-corpus/<target>/`: committed read-only seed inputs
- `tools/security_gates.py`: fuzz driver, fuzz/corpus sync check, the CET
  instrumentation gate, and `check_no_developer_profile_paths()` (privacy gate
  over tracked text files); imported by `build.py`, never the reverse
- `tools/wiki_public_gates.py`: the public/private wiki split. The real-tree
  check (`check_all()`, reached through `security_gates.check_public_wiki()`
  from `run_source_regression_checks()`, i.e. `--test` and `--gates`) fails if
  anything under `llm-wiki/private/` is tracked, if `.gitignore` loses that
  rule or ignores a public page or the log (public and tracked since
  2026-10-21; `llm-wiki/log/recent.md` must be tracked), if `AGENTS.md`
  is missing or not a regular file, or if a tracked agent/wiki/log page contains an email,
  a Windows auto host name, a non-documentation IPv4 address, a secret-shaped
  token, or the developer's own OS account name; separately, ANY tracked path or
  text file naming a third-party GPU tool (denylist, word-bounded, fragment-built). `run_self_tests()` (called
  from `security_gates.run_self_tests()`) feeds every rule bad input and good
  look-alikes, so each gate is proven to fail. Note that plain `python build.py`
  does not run the source gates; `--test` and `--gates` do.
- `tools/release_manifest.py`: `check_all()` (packaging/archive guards) and
  `check_packaging_skip_warning()` — a behavioural test that captures the
  no-archiver warning and asserts it names every built binary, rather than a
  text match on the code that prints it
- `tools/ui_gates.py`: Windows GDI overclock-row source gates
- `tools/fan_gates.py`: fan manual-write verification, fan runtime failsafe /
  daemon lifecycle, native zero-RPM, and the power-limit range gates. Takes build.py's
  pre-built Linux backend surface so a guard survives a backend split
- `tools/readback_gates.py`: the protocol-v14 readback-provenance producers on
  both platforms, plus the power-target control-surface rules (an unreadable
  power target publishes the board default rather than 0; reset-before-apply
  never writes power on a surfaceless board; Linux's three inert-power-request
  gates). Split out of `build.py` when it hit its size ratchet. Every rule here
  guards a negative that regresses silently
- `build.py`: `run_regression_tests()` (compiles/runs the harness) and
  `run_source_regression_checks()` (text/order guards)

## Power-target control-surface suites (added 2026-09-09)

`tests/regression_main.cpp`, exit codes **5040-5071** plus **4756**. Every
assertion fails against the pre-fix behaviour, so this is a genuine regression
suite rather than a description of what the code now does.

- **5040-5044 — F-POWER-SURFACE, the predicate.** `power_limit_surface_available()`
  refuses a readback flag without a usable mW pair, and stays true for a fully
  answered board so the rule cannot subtract a domain from working discrete
  hardware. 5040 is the exact reported state: constraints known, limit unknown.
- **5045-5051 — the unknown value.** `power_limit_pct_from_mw()` publishes
  `POWER_LIMIT_DEFAULT_PCT` (100) for every unusable mW pair, keeps half-up
  rounding identical to the pre-split arithmetic, and preserves above-100%
  percentages.
- **5052-5057 — the reported bug, pinned.** `power_reset_before_apply_required()`
  schedules no reset write on a surfaceless board (5052/5053), still writes a
  real off-target value (5054/5055), skips a board already at the target (5056),
  and never writes power for a request that does not own it (5057). Since
  2026-09-13 the predicate takes the target as a fourth argument instead of
  comparing against `POWER_LIMIT_DEFAULT_PCT` — see the F-APPLY-CEILING suite.
- **5058-5059 — the publisher agrees.** `apply_control_readback_validity()`
  cannot turn a refused power read into a published readback.
- **5060-5065 + 4756 — F-POWER-SENTINEL.** `validate_desired_settings_for_ipc()`
  normalizes the unknown `0` sentinel to the board default *before* clamping.
  Assertion **72** was updated at the same time: it previously pinned the old
  `0 -> 50` behaviour, which is how a board that never reported its power target
  had every Apply silently ask to halve it. 4756 keeps the genuinely-too-low
  clamp covered.
- **5066-5071 — F-CAP-POWER.** The capability probe classifies a refused limit
  read as REFUSED and an absent entry point as UNPROBED (so older drivers on
  working GPUs are untouched), and a refused power domain must classify the
  board as PARTIAL — VF curve, offsets and fan still available — never
  monitor-only. That last one is the invariant the reported bug violated.

The Linux half is not pure (it reads a `LinuxGpuState`), so it is covered by
source gates in `tools/readback_gates.py` rather than by the harness.

## Apply transition-ceiling suite (F-APPLY-CEILING, added 2026-09-13;
## extended 2026-09-16 for CT-01..CT-08)

`tests/regression_main.cpp`, exit codes **5200-5243** and **5400-5472**. Covers the ordering
defect that let a profile switch crash the display driver: the lock was the last
clock write of an apply, so a switch from an unpinned profile to a pinned one
raised the whole VF curve and only capped it 1.21 s later. See
`llm-wiki/gpu-backend.md` (F-APPLY-CEILING) for the measured timeline.

- **5200-5204 — the power sibling.** `power_reset_before_apply_target_pct()`
  returns the apply's own target for an owning request and the board default
  otherwise, and `power_reset_before_apply_required()` schedules exactly one
  write to that target — never a bounce up to 100% and back down, which is what
  made a power-lowering profile run the entire apply at full TGP.
- **5205-5215 — the ceiling plan table.** A clamp is armed for HARD (with the
  final pin re-asserting it) and for FLATTEN (with the final locked-clock
  release handing it over), and refused when no lock is declared, when the lock
  MHz is zero, when the request does not own the clock domain, and when either
  NVML entry point is missing — arming a clamp that cannot be released would
  strand the cap. Plus the abandon rule
  (`apply_clock_ceiling_release_on_abandon()`).

  Note these all call the 5-argument form, which defaults the outgoing-state
  arguments to "nothing known" and therefore still expresses the ORIGINAL
  lock-only rule. That is deliberate: they remain valid, and 5400+ below covers
  what the rule became.
- **5216-5225 — the Linux phase order.** `LINUX_MUTATION_LOCK_CEILING` executes
  first and strictly before `RESET_BASELINE`, `GPU_OFFSET` and `CURVE`, while
  `LOCK` stays after `CURVE`; a request with no ceiling omits the phase without
  disturbing the rest of the order; and a failure in the ceiling phase rolls
  back nothing because nothing else has run.

- **5226-5239 — the witness verdict.** `apply_clock_witness_verdict()` reports
  HELD at or below the ceiling, `HELD (driver rounded up one bin)` for the
  15 MHz clock bin NVIDIA may round a locked-clock request up to, and EXCEEDED
  one MHz past that (5228/5229 pin the boundary; 5230 is the 2957-vs-3652
  pre-fix reading). A refused clamp (5231) and a missing clock reading (5232)
  can never read as HELD. `apply_clock_witness_load_is_meaningful()` gates on
  20 % utilisation and never upgrades an *unknown* reading to load (5239) —
  which is precisely how the 2026-09-13 post-fix run looked clean while being
  idle.
- **5240-5241 — pre-arm samples are not judged.**
  `apply_clock_witness_counts_toward_verdict()`. The witness samples once before
  the clamp is armed, to record the outgoing profile's clock; folding that into
  the judged peak would report EXCEEDED for a clock the clamp was never in a
  position to cap. Found as a live near-miss: two of four under-load runs peaked
  at `apply entry` (2932 MHz against a 2957 MHz ceiling), so a slightly higher
  outgoing profile would have cried wolf in the one line meant to be
  authoritative. **5242-5243** extend the same exclusion to the sample taken in
  the instant the arming call returns, which is still the pre-clamp clock: three
  of seven full-load runs were judged on it, each reading exactly its pre-arm
  value. Five of eleven real runs were being judged on an unjudgeable sample and
  passed only because the outgoing clock happened to sit under the incoming
  ceiling.

- **5400-5421 — when protection is REQUIRED (CT-01/CT-05).** The predicate is
  no longer "the request named a lock": an unpinned undervolt switching to
  another unpinned undervolt arms at the outgoing curve peak (5400-5404,
  open-ended form only, since a floor would raise an unpinned profile's idle
  clock), while a purely positive outgoing offset arms nothing because the reset
  only lowers (5405). The ceiling is `min(outgoing, incoming)`: a low-pin →
  high-pin switch clamps at the OLD pin until the new curve verifies (5407-5409).
  `required` and `arm` are separate, so a missing NVML entry point produces a
  transition that must be REFUSED rather than one that proceeds unprotected
  (5412-5416) — and protection that was never required refuses nothing, which is
  what keeps unsupported GPUs writable (5417-5418).
- **5430-5438 — releasing a restriction needs proof (CT-04/CT-07).**
  `apply_recovery_permits_release()`: an attempted-and-unverified curve or GPU
  offset reset blocks the release, an un-attempted domain does not (nothing was
  raised there), and a cap that survives recovery must be reported rather than
  left silent.
- **5440-5445 — recovery keys off the ATTEMPT (CT-04).**
  `service_apply_core_requires_recovery()` fires at (attempted, 1 failure),
  where the old `service_apply_core_requires_mixed_failure_rollback(0, 1)`
  returned false — the first core write that mutated and then failed used to
  leave the hardware partial with nothing running to undo it. 5441 asserts the
  two rules genuinely disagree there.
- **5450-5472 — ONE VF offset range (CT-03).** `vf_offset_range_policy.h`. The
  invariant is structural: `permits(flatten_floor(r))` holds for every range the
  header can produce, so the pre-fix state — a planner generating a -1,000,000
  kHz floor that its own 500,000 kHz pre-check then refused, with the refusal
  reported to the user as a successful apply — is unrepresentable rather than
  merely fixed. Plus asymmetric ranges, inverted/unprobed fallback, positive-only
  ranges, and the clamp's alteration reporting.

**Verified empirically in the failing direction.** Moving
`LINUX_MUTATION_LOCK_CEILING` to the end of `linux_execute_transaction()`'s
order array fails the suite with code 5218. For the 2026-09-16 work, three
pre-fix rules were re-simulated in place and each produced the expected failure
before being restored: the lock-only predicate → **5400**, the unconditional
post-recovery release → **5431**, the 500,000-vs-1,000,000 kHz range
contradiction → **5451**. No simulation code remains in the tree.

**What these tests do NOT cover.** They exercise the pure decisions the apply
consumes, not the call sequence it emits. Nothing here executes the real Windows
or Linux apply orchestration against a fake backend, so partial-write failure,
per-write failure injection and intermediate-state assertions remain open — see
the SH-01..SH-42 matrix in `temp/stability-harden.md` (local, untracked) and the open questions in
`llm-wiki/clock-transition-audit.md`. The Windows half is not pure (it
drives NVML through `g_nvml_api`), so its ordering is held by source gates in
`tools/apply_ceiling_gates.py` instead — including a `forbid_text` on the old
`rollback_to_safe_defaults()` gate that released locked clocks only for
`LOCK_MODE_HARD`.

## Path-protection suites (F-SEC-1, added 2026-09-22)

`tests/regression_main.cpp`, exit codes **5500-5558** (Windows walker fixtures,
`#ifdef _WIN32`) and **5560-5623** (host-neutral policy matrix). They were
first written at 5400-5467, which the apply-ceiling suite above already
occupied, so a failure code named two assertions; renumbered 2026-09-22.

- **5500-5540 — the walker against real DACLs.** A temp tree with DACLs the
  test synthesizes: a non-inheritable Users DELETE grant must surface as
  `non_admin_danger`, an inherit-only one must surface only as
  `non_admin_inherit_danger`, an add-file/add-subdirectory grant must surface
  as `non_admin_create_danger` and NOT as substitution danger, a junction must
  read as reparse (including as an ancestor), a file where a directory belongs
  must read as `is_directory = false`, and a UNC path must classify remote
  with zero components probed. Also asserts one component per path level
  (the drive-root walk) and that the WHOLE missing tail is enumerated, not
  just its first component. Verdicts on the temp tree are deliberately not
  asserted: their owner trust depends on the elevation of whoever runs it.
  Every failure path cleans up — a leaked junction keeps resolving to its
  target and a protected temp dir may be undeletable by hand.
- **5541-5558 — read-only probes of the real machine.** `%ProgramFiles%` must
  classify green, or the scheme would warn on the default install path. And
  against the real `%SystemDrive%` root, which on stock Windows hands
  Authenticated Users inheritable Modify: a one-level missing tail must be
  GREEN in preflight (setup creates AND hardens that folder), unproven outside
  preflight, and a two-level tail must warn — the deeper one's intermediate
  keeps what it inherited. The two-level negative is guarded on the root
  actually handing something down, since an administrator may have hardened it.
- **5560-5623 — the policy matrix.** Fail-safe direction first (no facts,
  zeroed facts, unreadable volume, incomplete chain), then each disproof in
  turn, then the preflight leaf exemption in both directions, then the
  remediation string: balanced quotes, every path occurrence quote-wrapped,
  `/setowner` in its own `icacls` invocation with no `/grant` after it, and
  quoted `SID:permission` arguments. That last group exists because all three
  were wrong on first ship and none of them fails visibly — the pasted command
  simply does nothing.

Verified fail-before-fix by reverting each change in turn: the one-level-tail
rule fires **5551**, the remedy spelling fires **5611**. The drive-root
derivation has no behavioural test (creating a directory mount point needs
elevation) and is held by a source gate in `tools/security_gates.py` instead.

The install-location gate has additional read-only Windows tests **5671-5673**
for known folders reached by long and 8.3 names, plus **5680-5683** for an
ancestor junction pointing to the same Program Files directory. Host-neutral
tests **5674-5679, 5684-5687** cover another account's profile root,
conventional/OneDrive shell folders, and allowed dedicated children.
`tools/security_gates.py` also pins
the file-identity and cross-profile checks, because 8.3 names may be disabled
on a CI volume. No test rewrites a real known folder's DACL.

## Read-miss and log-queue suites (F-READ-MISS, F-LOG-ASYNC, added 2026-09-12)

`tests/regression_main.cpp`, exit codes **5154-5166** and **5170-5192**. Both
cover the same incident from opposite ends: a C: volume stall (Windows Volsnap
event 25) blocked a durable debug-log flush the service was making from inside
its serialized dispatch lock for 19.078 s, and the GUI reported a healthy
service as a lost connection. Verified empirically in both directions --
dropping `ERROR_PIPE_BUSY` from the reachability switch fires 5154; making
`fits()` forget the framing bytes fires 5181.

- **5154-5158 — connect errors classify into reachability.** `ERROR_PIPE_BUSY`
  and `ERROR_SEM_TIMEOUT` mean the pipe object EXISTS and every instance is in
  use, so they are positive evidence of a running service (the Windows analogue
  of Linux's `EAGAIN` on a saturated backlog). Only `ERROR_FILE_NOT_FOUND`,
  `ERROR_PATH_NOT_FOUND` and `ERROR_ACCESS_DENIED` mean offline.
- **5159-5161 — only UNREACHABLE means offline.** UNKNOWN (nothing attempted)
  must not, or a queue/allocation failure would look like a stopped service.
- **5162-5164 — the incident shape itself.** Request submitted, service
  connected, response deadline expired: the presentation is KEPT. An
  unreachable pipe is the only case that tears it down, and the decision must
  not depend on how long the read took — a saturated pipe fails immediately and
  is still a present service.
- **5165-5166 — the initial outcome asserts nothing.** A send that never ran
  reports UNKNOWN and an unsubmitted request.
- **5170-5174 — ring occupancy is exact.** Monotonic byte counters, so "full"
  is never confused with "empty", and framing is charged to the producer (a ring
  that ignored `kHeaderBytes` would overrun by exactly that much).
- **5175-5181 — the admission rule.** A ring too small for one maximum line
  refuses everything; zero-length and over-length payloads are refused rather
  than truncated (a clipped line reads as complete and lies); and the overflow
  boundary is exact, because a full ring must DROP rather than make the producer
  wait for the writer — waiting is the coupling the whole change removes.
- **5182-5187 — wrap arithmetic.** Records may straddle the seam, so the second
  half continues at offset 0 instead of the record being refused or padded.
- **5188-5192 — what the lock-free crash drain depends on.** A length it cannot
  trust must stop the walk instead of letting it read past the committed region,
  and the shutdown join bound is non-zero so a stalled volume cannot hold the
  process open.

Source gates rather than tests, because they guard negatives that leave the
build and the log working when they regress: `tools/log_gates.py` (the producer
may not call `WriteFile`, `FlushFileBuffers`, `OutputDebugStringA` or
`GetFileSizeEx`, nor take the log FILE lock) and
`check_read_miss_is_not_a_disconnect()` in `tools/ui_gates.py` (the read
completion must delegate to `gui_service_handle_read_miss()`, and a stale read
must not reach `gui_mutation_advance_gpu_epoch`,
`gui_invalidate_live_authority` or `gui_service_model_disconnect`).

**Not covered by a test:** the ring's runtime concurrency (producer/writer
interleaving, the crash drain against a live producer). The pure suite asserts
the arithmetic those depend on; the threading itself is argued from the
one-way lock order, not measured.

## Pipe deadline-contract suite (F-PIPE-DEADLINE, added 2026-09-11)

`tests/regression_main.cpp`, exit codes **5072-5096**. Every assertion fails
against the pre-fix behaviour; verified empirically by reverting each half of
the fix in turn (5072 fires for the deadline derivation, 5082 for the
identity-evidence rule).

- **5072-5073 — the literals cannot come back.** The derived telemetry and
  snapshot deadlines must exceed the 500 ms / 2000 ms constants they replaced.
  These are the exact numbers that made a healthy service present as a lost
  connection 29 times in ~36.7k telemetry reads.
- **5074-5075 — a deadline must exceed the server's own budget.** Otherwise an
  expiry says nothing about service health and only proves the client was
  impatient.
- **5076-5077 — the handler budget contains the runtime-lock wait**, not just
  the refresh after it, and a full snapshot is budgeted above a telemetry read.
- **5078-5079 — serialization is accounted for.** Telemetry shares one dispatch
  lock with GET_SNAPSHOT, so its deadline must survive being queued behind one.
- **5080-5081 — availability and turnaround are separate budgets.** The connect
  timeout is non-zero and strictly below the response deadline; conflating them
  is why the response deadline could not previously be raised.
- **5082-5087 — connection identity is evidence-driven.** A failed request
  leaves the tracked service instance untouched (5082/5083, including a
  response struct that happens to carry a stale id); a successful envelope
  adopts what it names, restart included (5084-5086); a failure before first
  contact manufactures nothing (5087).
- **5088-5096 — phase arithmetic.** `service_phase_remaining_ms()` with
  `totalTimeoutMs == 0` never charges connect time against the response phase
  (the async lane), and with a non-zero total always returns the tighter of the
  two — which is what keeps the split from doubling any synchronous caller's
  worst-case stall.

The transport itself (`service_send_request_deadlines()`) is a Win32 shard and
is not directly asserted; it delegates its arithmetic to the pure helper above
precisely so the decision is covered.

## Audit follow-up suite (added 2026-09-23)

`run_audit_followup_tests()` in `tests/regression_main.cpp`, called from
`main()` right after the clock-transition fixture (its own frame, per the ASan
stack note). Exit codes **5810-5857**:

- **5810-5821** `gc_crash_module_is_nvidia_control_library()`: x64 shim,
  `_impl`, ARM64, NVML variants, case, both separators; not our binaries,
  `nvcuda.dll`, a directory named `nvapi`, a `.bak` suffix, empty/null.
- **5825-5834** correction budget: derived from the handler budget, pass 1
  never refused, the boundary is inclusive, fallback deadline exclusive and 0
  unbounded.
- **5836-5841** `gui_apply_shape()`: only power (+fan) may go sparse; every
  clock domain, including memory, forces FULL.
- **5845-5850** advanced-domain ownership relaxation: stock only, relaxed read
  only, one direction only.
- **5852-5857** `desired_claims_advanced_clock_domain()` covers all four fields.

Source gates for the call sites (budget wiring, Linux placeholder rule, Reset
NVML failure, VEH predicate, GUI shape) are at the end of
`tools/apply_ceiling_gates.py`; the XBAR shortcut gate in `tools/xbar_gates.py`
and the F-DRIFT-1 baseline gate in `build.py` were re-pointed at the new forms.
The apply orchestrator itself still has no executing test.

`run_ownership_handback_tests()` (own frame, called from `main()`), exit codes
**5860-5899 and 5990-5994**: the startup plan matrix (no marker, corrupt,
unknown boot, other boot, same boot, one retry after a died attempt, give-up at
the attempt budget, NONE scope), the v28 lockout reason's range, the wedge
watchdog decision and progress-age arithmetic, the Windows scope choice, the
marker-retirement rule, and both on-disk marker records (field validation,
Linux boot-id termination/printability, size). Mutation-verified: disabling the
in-flight give-up fails 5867. Ordering gates for the runtime halves (in-flight
before the first write, fan before reset, handback before any other startup or
lifecycle write, ownership recorded at every pre-write boundary) are at the end
of `tools/apply_ceiling_gates.py`. The Windows/Linux handback runtimes
themselves have no executing test.

`run_fan_worker_lifecycle_tests()` (own frame, called from `main()`), exit
codes **6300-6332**: `fan_worker_stop_plan` (a self-requested stop is
signal-only, every other stop joins without releasing the runtime mutex),
`fan_worker_ensure_plan` (reap an exited worker, join a retiring one, never let
the worker replace itself), `fan_worker_lock_wait_outcome` (stop wins over the
mutex; abandoned mutex surfaced; event-abandoned/timeout/failure all fail), and
`update_install_fan_policy.h` (capture only a manual runtime, clamp the fixed
duty, restore only after release and never twice). Mutation-verified: making
the self-stop a join fails 6300. Call-site gates are
`fan_gates.check_service_fan_worker_serialization()` and the install-fan
additions in `tools/update_gates.py`. The threaded runtime itself (worker,
lifecycle worker, updater contending for the mutex) has no executing test.

## Installer policy suites

- **6100-6111 -- install transaction order.** Failure injected at each
  replacement position, record and registration -> exactly one rollback with
  the right record scope; a failed service STOP (6109) runs only the separate
  stop-failure recovery (no rollback, no replacement), and 6110-6111 pin its
  decision table (restart a previously running service that went down, leave
  an active one, never stop it again). See [installer](installer.md#upgrade-rollback).

`tests/regression_main.cpp` covers the setup program's pure policy on both
hosts (the headers are Windows-free):

- **1750-1775 — payload container.** CRC-32 check value, payload-name safety
  (separators, drive letters, wildcards, `.`/`..`, trailing dot or space),
  container validation against flipped payload bytes, entries overlapping the
  directory or running past the end, duplicate names, truncation, bad counts,
  bad magic, and every `GcPayloadFooter` rejection including the
  allocation-ceiling check that runs *before* the size is used.
- **1776-1784 — command line.** `/S`, `--silent`, `/D=`, `--dir`, a dangling
  `--dir`, an unknown switch (must be rejected, not ignored — a typo in an
  unattended update has to fail loudly), the shortcut toggles, `--uninstall /S`,
  the `--uninstall --dir` contradiction, and `/?`.
- **1785-1800 — install plan.** Path equality across case and trailing
  separators, the default-directory join, directory acceptance (drive roots,
  relative paths, `..`, wildcards, UNC, a leading-dot component), fresh-install
  defaults, silent flipping the launch default, in-place upgrade, remembered
  shortcut choices and command-line overrides, a move re-pointing the service, a
  hand-registered portable copy, and a rejected directory producing an invalid
  plan with a reason instead of a silent fallback. The move-cleanup flag is
  set only for a changed path recorded by setup, not an SCM-only portable copy.
- **5690-5707 — moved-folder cleanup on Windows.** Resolved and original access
  path ancestry is checked in both equal/parent and sibling directions, including real volume
  GUID paths from directory handles. A unique temp fixture
  proves the cleanup deletes a setup-owned filename, preserves an extra file
  and its directory, then removes the directory once only setup-owned files
  remain. A directory occupying an owned filename is retained. The full retire
  sequence is source-order gated and has not been
  exercised by a live installation move.
- **1801-1805 — upgrade apply preconditions.** The wire contract a restore must
  satisfy. **These passed for weeks while the restore was broken**: they build
  requests by hand and assert the *validator*, so they said nothing about the
  client that actually builds the request. 2006-2016 below close that gap; treat
  a "contract" suite without a producer-side counterpart as untested.
- **2021-2025 — which binary is asked for the live settings.**
  `gc_version_at_least()` on `0.20`/`0.21`/`0.21.4`/`1.0` and on unreadable
  input (`""`, `nullptr`, `dev`, `0`, `0.` — all "too old", never probed by
  running them), and `captureFromInstalledBinary` for an in-place 0.21 upgrade,
  a hand-registered portable copy with no recorded version, an ARP version
  describing a different directory than the SCM service directory, and a 0.20
  install.
- **2036-2040 — the recorded capability outranks the version.** A version
  answers "does this build know `--export-active-settings`?" only at release
  granularity, and it was already wrong inside 0.21: the verb arrived with the
  installer, twelve commits after `VERSION` moved to 0.21, so builds exist that
  satisfy `≥ 0.21` and open their window when handed the argument. The suite
  pins both directions of the marker — `GC_TOGGLE_ON` promotes a build the
  version would have rejected, `GC_TOGGLE_OFF` refuses one the version would
  have accepted (the case that was broken) — plus the `UNSET` fallback for
  installs predating the marker, and that the marker never overrides the
  same-directory or service-registered rules.

- **2041-2050 — what an uninstall is allowed to remove.** Removal is the one
  operation where matching too widely cannot be undone, so each predicate in
  `installer_uninstall_policy.h` is pinned in both directions. The logon task
  name: an anchored case-insensitive prefix with a non-empty user part, and
  never a substring (`Backup before Green Curve Startup - nightly`), never the
  bare prefix, never an unrelated task. The `HKCU\...\Run` value: the value name
  alone is a plain product string in a shared key, so the command's first
  executable token must have the exact `greencurve.exe` leaf. Valid quoted and
  unquoted paths match case-insensitively; `notgreencurve.exe`,
  `greencurve.exe.backup`, malformed quoting, and argument-only mentions
  survive. Self-deletion: the installed copy
  matches across case, forward slashes, and one trailing separator, while a
  setup stub in a downloads folder, a copy in a subdirectory, and a sibling
  `Green Curve 2` do not — the unconditional version used to schedule the user's
  own setup file for deletion.
- **3236-3239 — the wizard's click filter (added 2026-08-01).** A fast
  double-click on a `BS_OWNERDRAW` action button arrives as `BN_CLICKED` then
  `BN_DBLCLK` (native fixture above), so the old `BN_CLICKED`-only filter
  dropped the second click. `installer_ui_click_policy.h` accepts `BN_DBLCLK`
  on action buttons and keeps checkboxes one-toggle-per-gesture; the cases pin
  both directions plus inert foreign notification codes, and
  `installer_ui.cpp` static-asserts the host-neutral codes against winuser.h.
  The stop-step fail-closed arms have no pure counterpart (they are Win32
  handle sequences), so they are pinned by the F-STOP-GUI-OPENFAIL /
  F-STOP-SVC-OPENFAIL / F-STOP-GUI-ENUMFAIL / F-STOP-GUI-WAITFAIL /
  F-STOP-GUI-PROBEFAIL / F-STOP-TERM-WAIT source gates in
  `tools/installer_build.py` on the new `installer_stop.cpp` shard.

Source gates live in `tools/installer_build.py:check_all()` and cover what has
no unit test: the shared palette, the setup program's independence from
`app_shared.h`, the Compression-API choice, secure-root validation before any
live-install disruption and in the folder UI, the remaining upgrade step
ordering (anchored to `gc_install_execute`), the service-registration read-back, unelevated GUI
launch, the settings transfer using an explicit CLI origin, and the uninstall
ordering (anchored to `gc_uninstall_execute`): autostart removal and the
service-process wait before the file deletions, restart scheduling of the
running uninstaller before `RemoveDirectoryW`. Two of those gates exist because a
plausible-looking edit would silently restore the old behavior — no source file
may use the running-image unlink APIs (`FileRenameInfo`,
`FILE_DISPOSITION_FLAG_POSIX_SEMANTICS`, `FileDispositionInfoEx`; an antivirus
behavior-rule trigger, see [antivirus-heuristics.md](antivirus-heuristics.md)),
and `-ltaskschd` must stay out of `INSTALLER_LINK_LIBS` (Zig's arm64 link step
cannot resolve it).

## Updater policy suites

`tests/regression_main.cpp` assertions **4100-4366**, plus source gates in
`tools/update_gates.py`. Split by what they defend
([updates.md](updates.md) has the reasoning):

| Range | Covers |
|---|---|
| 4100-4119 | Version grammar and ordering, including the **downgrade refusal**. Neither the signature, the GitHub attestation nor the digest rejects a replayed older release — it is genuinely signed, attested and correctly hashed — so this comparison is the only control that does. Also: an unparseable version can never look newer than a real one, in either position. |
| 4120-4149 | The manifest grammar. Unknown and duplicate keys refused rather than ignored; partial per-arch triples refused; and the **mix-and-match** cases — a correctly-formed arm64 name in the x64 slot, and an older asset renamed into a newer release — which only the name binding catches. |
| 4150-4174 | The URL allowlist and redirect budget. Includes `https://github.com@evil.example/a`, the authority that defeats a naive "starts with https://github.com" check. |
| 4175-4199 | The schedule (backoff monotonic and capped at the steady-state rate, clock-moved-backwards is due) and every arm of the install gate. |
| 4200-4229 | The v19 wire rules, enumerating each refused field **one at a time** so a field that stops being checked names itself. |
| 4230-4249 | **The signer and the verifier agree.** A known-answer test across the boundary: `tools/update_signing.py` signs in pure Python, the service verifies with CNG, and the two must agree on curve, hash, signature encoding and byte order. A disagreement is invisible until it is total — every published update refused in the field, with nothing failing locally. The key is the published RFC 6979 A.2.5 vector, so no secret is involved. Confirmed live on 2026-08-14 by corrupting the fixture signature and observing 4233 fail. |
| 4250-4259 | Strict base64. A permissive decoder accepts several spellings of one signature, and "which bytes were signed" must have exactly one answer. |
| 4260-4269 | The installer command line, built and then split with the **real** `CommandLineToArgvW` and fed to the **real** `gc_installer_parse_options()`. Reintroducing `/D=` fails it. |
| 4270-4289 | The version/freshness-bound settings restore and the `--launch-session` grammar. |
| 4290-4299 | `ServiceUpdateState` as a wire block: enum ranges, interval bounds, reserved bytes, terminated strings. |
| 4320-4359 | **Whether the user is told at all.** Which decisions raise an alert (`MANUAL_REQUIRED` does, `NO_ASSET` deliberately does not), both tray captions, the tooltip suffix and its suffix-wins truncation, and every gate on the once-per-machine auto-check question. |
| 4360-4366 | The persisted last-check timestamp's two-halves round trip, including 2038, where the low half no longer fits a signed int. |
| 4370-4394 | **The response read loops**, driven by a fake transport. Chunked delivery, the caller-buffer ceiling (refused, never truncated), empty and stalled bodies, short files, and the mid-transfer size abort. 4384 measures **what the sink received**, not the return value: a loop that writes first and checks after still returns `TOO_LARGE`, so only the measurement catches it. |

The source gates carry the properties a test cannot see, because they all leave
the happy path working: the signature is verified **before** the manifest is
parsed (for a cached manifest as well as a fetched one), the staged installer is
re-verified **before** `CreateProcessW` through a handle that denies writes, and
no client-supplied target can enter an update request. Also enforced there: no
TLS-bypass flag, no temp-folder staging, no plaintext URL literal, no persisted
*conclusion* in the manifest cache, and — since 2026-08-15 —
`check_update_is_actually_surfaced()`, which pins each of the three passive
alert surfaces, and — since 2026-08-29 — `check_update_envelope_is_authorized_only()`,
which pins the update-state stamp inside the pipe dispatch's
`stateEnvelopeAuthorized` gate, so a caller that fails the session/PID/integrity
gates never receives the machine's update posture.

### What is NOT covered, which is most of the runtime

The **pure policy layer is thoroughly covered**: unit tests on both hosts, a
dedicated fuzz target, and three cross-boundary tests that run the real other
side (the real installer parser, the real Python signer, the real CNG verifier).
Every `gc_update_*` policy function is exercised directly or through a caller.

The **orchestration layer has no automated tests at all**. These shards are
covered only by structural source gates, which prove text order, not behaviour:

| Shard | What is unasserted |
|---|---|
| `main_service_update_fetch.cpp` | The WinHTTP session and the hand-rolled redirect loop. The two **read** loops moved behind a transport seam on 2026-08-15 and are now asserted (4370-4394); the connection half is deliberately still untested — see [updates.md](updates.md) for why that trade was taken. |
| `main_service_update_worker.cpp` | check → download → verify → stage → install, and every failure arm. |
| `main_service_update_worker_thread.cpp` | Worker start gating, failure counting, the staged-package revalidation branch. |
| `main_service_update_gui_stop.cpp` | Cross-session process enumeration and its fail-closed arms. |
| `main_service_update_cache.cpp` | The restart round trip, including re-adoption of a staged package. |
| `main_service_update_state.cpp` | Settings round trip (except the timestamp split), staging-directory creation and its DACL. |
| `gui_update_client.cpp` / `_dialog.cpp` | The SRWLOCK response cache, the one-shot shutdown post, control projection. |

This is the same gap [updates.md](updates.md) records as "the install path has
never run on a real machine", stated from the testing side. Closing it needs
either a fake transport seam in the fetch layer or an end-to-end harness against
a local release fixture; neither exists, and the structural gates were chosen
deliberately as the cheaper control for the properties that matter most.

## Open questions / stale-risk

- `run_source_regression_checks()` is still ~2700 lines of ~1000 text
  assertions inside `build.py`. Moving it into an importable `build_checks/`
  package is the remaining half of the extraction; `BUILD_SCRIPT_SIZE_RATCHET`
  should drop again when that lands.
- The harness was moved out **verbatim** as one file. Splitting it into
  per-area shards (`regression_fan_config.cpp`, `regression_protocol_ipc.cpp`,
  …) each exposing `run_<area>_tests()` is now a safe follow-up, because it is
  ordinary C++ refactoring with compiler help rather than editing a Python
  string. The acceptance criterion stays the same: identical exit codes.
- Text-based source guards remain inherently brittle. `require_text_in_surface`
  softens the worst case (module splits), but a guard still breaks when a
  string is legitimately reworded. Prefer compiled/pure coverage where the
  behaviour can be expressed as a testable function.
- `task_xml` remains Windows-only (see "Linux host" above); unlocking it means
  making `main_startup_task_definition.cpp` build without `windows.h`, which is
  a much larger job than the parser hoist was and has no second payoff.
- **The fuzz harnesses stop at the IPC validator.** The fan-curve overflow
  (fan-control.md) sat *downstream* of `validate_service_request_for_ipc()`,
  which accepts a curve with fewer than two enabled points, so no amount of
  `service_request` fuzzing could have reached it. A target that drives the
  daemon's post-validation request handling — normalize, curve target
  construction, the mutation path — would cover a class the current five cannot.
  This is the most valuable remaining fuzz work.
- No duplicate-symbol audit exists. Both duplications were found by reading, not
  by tooling. A check comparing definitions across the Windows and Linux source
  lists would catch the next one mechanically.
- The Linux fuzz/ASan path depends on a host `clang++` rather than a pinned,
  digest-verified toolchain, so it is deliberately not part of the hermetic
  release build — only of the gates. Plain `--test` still uses the pinned Zig.
- The bounded 20000-run gate is not folded into local `--test`; it remains a
  separate `--fuzz` invocation because adding it would lengthen every quick
  test. CI now invokes fuzz explicitly on both native hosts, so the separation
  no longer leaves the merge/release workflow ungated.
- No corpus minimisation step exists. Seeds are hand-written; libFuzzer's
  coverage-increasing finds are discarded with the scratch directory rather
  than being merged back. If a target's coverage plateaus low, merging a
  reduced corpus back into `tests/fuzz-corpus/` is the next lever.

## Last Verified

- 2026-10-22: CI run 39685286761 failed at 7087 (shell-link target compared to
  an 8.3-spelled `%TEMP%` path by text); fixed by file-identity comparison and
  reproduced/verified locally with an 8.3 `TEMP`. Added 2189 (shared NvAPI
  module walk), 7148-7149 (PowerShell-literal notice command, all or nothing)
  and 7180-7188 (`tests/module_version_tests.cpp`), plus from a follow-up
  review 7163 (a fault inside a first apply latches), 7048-7049 (wide/narrow
  log tokens agree; command switches are not paths) and 5688-5689 (the
  installer's icacls remedy quotes paths as PowerShell literals, all or
  nothing). The full suite, `--test --asan`, `--tidy`, `--check --target all`
  and `--fuzz --fuzz-runs 5000` were run under the 8.3 `TEMP` as well, since a
  CI stop at 7087 leaves every later step unexecuted there. Not executable:
  the recovery helper's nonce-bound cleanup (source gate only).
- 2026-09-15 (second pass, CI run 34997735796): the same root cause one level
  up. `--fuzz` builds the Linux targets only on a Linux host, so
  `FUZZ_LINUX_EXTRA_SOURCES` was unproven off CI and `service_request` was
  missing `fan_curve.cpp` + `config_text_utils.cpp`. Added the entry plus
  `check_fuzz_linux_link_lines()`, which cross-links every Linux fuzz target
  during `--test` on non-Linux hosts. Verified failing by deleting the entry.
  Green locally: `--test`, `--test --asan`, `--tidy` (no new findings, 34
  baselined), `--fuzz --fuzz-runs 5000`, `--check --target all`, full build.
- 2026-09-15: the Linux fixtures are now cross-LINKED on non-Linux hosts, not
  compiled to an object, and their extra link units are declared in
  `security_gates.LINUX_FIXTURE_EXTRA_SOURCES` (transport: `fan_curve.cpp`,
  `config_text_utils.cpp`). Fixes CI run 34984381401
  (`undefined symbol: fan_curve_normalize_for_ipc`), whose real root cause was
  the compile-only cross path hiding the whole undefined-symbol class from the
  development host. `python build.py --test` green, full `python build.py`
  green (6 targets). Verified failing by emptying the transport fixture's table
  entry: the exact CI diagnostic reproduces on the Windows host.
- 2026-09-12: added the F-READ-MISS reachability suite (5154-5166) and the
  F-LOG-ASYNC log-queue suite (5170-5192), plus `tools/log_gates.py` and
  `check_read_miss_is_not_a_disconnect()`. `python build.py` green on all four
  targets, `python build.py --test` green, `python build.py --tidy` no new
  findings (38 baselined). Verified both directions by reverting each half
  (5154, 5181). **Two pre-existing breakages fixed on the way:** `--test` did
  not build on `main` -- regression 5116 still called the pre-split
  `linux_daemon_serialization_budget_ms()` with no argument -- and the Linux
  recovery-deadline gate matched a comment phrase that line-wrapped, so it could
  never pass; it now matches the `static_assert`'s own failure message. Not
  re-observed on live hardware: the trigger is an external volume stall, so
  absence over a session proves nothing.
- 2026-09-11: added the F-PIPE-DEADLINE suite (5072-5096) for the client/server
  deadline contract, the split connect/response/total budgets, and the
  identity-evidence rule. `python build.py`, `python build.py --test`, and
  `python build.py --tidy` (no new findings, 38 baselined) passed. Verified by
  reverting each half of the fix and confirming 5072 and 5082 fire. Not
  re-observed on live hardware yet: the incident is intermittent (29 in ~36.7k
  polls), so absence over a short session proves nothing.
- 2026-09-09: added the power-target control-surface suites (5040-5071,
  4756) and `tools/readback_gates.py`; updated assertion 72, which pinned
  the old unknown-power `0 -> 50` clamp. `python build.py --test` and the
  full `python build.py` matrix passed. No laptop GPU available locally, so
  the fix is covered by pure regressions and source gates only.
- 2026-08-22 correction: removed pipe SDDL cases together with the failed
  pre-read identity design; retained malformed GitHub-workflow structure, Linux
  INI limits, owner-only logs, and auto-profile redaction coverage.
  `python build.py --test` and Windows x64 check passed after the correction.
- 2026-08-22: added audit-hardening coverage for malformed GitHub workflow
  structure, Linux INI limits, owner-only logs, and auto-profile log redaction.
  `python build.py --test`, `--test --asan`, `--tidy`, bounded fuzzing, CET
  instrumentation, toolchain verification, and Windows/Linux x64 checks passed;
  live multi-user pipe switching and NVIDIA hardware journeys remain runtime
  validation.
- 2026-08-23: reworked XBAR ClkDomains coverage for version-keyed schemas:
  unknown-version-word refusal (no SET may fire), `-9` struct-version
  rejection with stale-proof invalidation, schema-table lookups, tri-state
  snapshot status, absolute field offsets, plus the prior pinned-schema/
  decoy-layout cases (4500–4524). `python build.py --test`, `--test --asan`,
  and a live RTX 5070 read-only `--self-test` pass; pre-Blackwell generations
  remain fail-closed pending a real older-generation response report.
- 2026-08-22: added protocol-v20 exact-size/previous-prefix cases, diagnostics
  privacy policy tests, updater worker recovery policy tests, and XBAR pinned
  schema/decoy-layout coverage. `python build.py --test`, `--tidy` (no new),
  ASan+UBSan, bounded fuzzing, and the six-target check matrix pass; live GPU,
  install, uninstall, and updater journeys remain not rerun.
- 2026-08-02 (tray OC/fan class, build 549): added pure cases 4031-4036 for
  `gui_tray_live_state_has_custom_oc()`, which now includes an active applied
  lock/pin in the OC domain. The live-state helpers moved from
  `main_fan_runtime.cpp` to `tray_presentation.cpp`, and
  `check_apply_in_flight_presentation` gained source gates for the pure
  classification and the lock-aware check. `python build.py --test`, `--tidy`
  (38 baselined, no new), and a full six-target `python build.py`
  release/package matrix pass at build 549.
- 2026-08-02 (lock-anchor field re-state, build 548): added the
  `check_pending_changes` order gate that requires
  `populate_desired_into_gui()` to re-state the profile's lock anchor MHz in
  the field and GuiDraft after `apply_lock()`'s refresh, so the stale
  previous-profile draft cannot stay in the VF MHz box. `python build.py
  --test`, `--tidy` (38 baselined, no new), and a full six-target
  `python build.py` release/package matrix pass at build 548.
- 2026-08-02 (ownership-release preview, build 547): added F-PENDING curve
  release cases 4024-4026 and graph-preview release cases 4027-4030, plus the
  `check_pending_changes` source gates for applied HARD-pin ownership folding
  and `releasedToStock` outranking the stale draft. `python build.py --test`,
  `--tidy` (38 baselined, no new), and a full six-target `python build.py`
  release/package matrix pass at build 547.
- 2026-08-01 (pre-ship targeted fixes): added auto-restore gate cases
  3228-3235, installer click-policy cases 3236-3239, the full-sequence native
  owner-draw double-click fixture, and the installer stop-shard gates.
  `python build.py --test`, `--check --target all --arch x64`, `--tidy` (no new
  findings, 38 baselined) and a full `python build.py` at build 535 pass.
- 2026-07-31 (newest): Added the protocol-v18 outcome-severity suite
  (2290-2304) and the manual-result presentation suite (2305-2326), plus
  `ui_gates.check_manual_mutation_result_presentation`. The severity suite is
  worth copying the shape of: it asserts the resolver over **every** status ×
  recorded-severity pair rather than the interesting ones, because the value is
  resolved twice on a mutation path (once by the operation guard before
  persisting, once by the write-out stamp) and a non-idempotent rule would
  corrupt exactly one of them.

  The coherence check in `validate_service_response_for_ipc()` also broke
  several existing fixtures that built non-OK responses without stamping the
  new field. That was the check working: those fixtures were producing bytes no
  real producer can emit. Prefer that over a range-only check.

  Also moved `reset_oc_before_gui_apply()` and the three client file-write
  commands into their own shards to make room under the size ratchet. **The
  second one needed build.py's `_service_server_surface` list updated too** —
  the gate helpers read a concatenated surface, so code moved out of a listed
  file silently stops being guarded. Check that list whenever a service shard
  is split.

  `--test`, `--tidy` (38 baselined, no new) and a full four-target build pass at
  build 526.
- 2026-07-31: Added the crash-artifact policy suite (1900-1963,
  `crash_artifact_policy.h`) plus two new source-gate groups —
  `crash_artifacts.check_windows_crash_artifacts` / `check_linux_symbols`
  (`tools/crash_artifacts.py`) and `linux_gates.check_crash_report`.

  The suite is pure and runs on either host, which is the point: both rules it
  covers are security-relevant and neither is observable after the fact. The two
  assertions that would have failed before the fix are **1904** (a machine-scope
  process that cannot resolve its machine directory must lose the dump rather
  than fall back to the user's, which would put a LocalSystem dump somewhere
  user-readable) and **1942** (rotation must order by the embedded timestamp,
  because `greencurve_crash_` sorts before `greencurve_veh_` for every possible
  date — a whole-name sweep deleted the newest *terminal* crash dump and kept
  stale recovered ones forever; 1941 pins that the trap is real before 1942 pins
  that it is avoided).

  Also asserted: the forbidden `"."`/CWD destinations (1906-1913), the Linux
  directory rule including the refusal of a directory-less config path
  (1914-1926), attribution so rotation never deletes a foreign file (1927-1940,
  1959-1963), and the per-kind budgets (1951-1958). The truncated names in
  1959-1963 are copied into exactly-sized heap buffers rather than used as
  string literals — literals sit adjacent in `.rodata`, so a scan running past
  the terminator would read a neighbour and the assertion would pass either way,
  proving nothing. A sized allocation also matches what the real callers pass
  (`WIN32_FIND_DATAA::cFileName`, `dirent::d_name`).

  The tidy baseline dropped 39 → 38: the `clang-analyzer-deadcode.DeadStores`
  entry for `main_diagnostics.cpp` was *fixed* rather than moved when the crash
  code split out (the terminal `gc_appendf` cursor is now explicitly discarded),
  so the stale baseline line was deleted by hand as the runner instructs.
  `--test`, `--tidy` (38 baselined, no new), and a **full `python build.py`** —
  all six targets plus packaging — pass at build 516.

- 2026-07-31: Added the visibility-neutral projection suite
  (2276-2287), the manual-resync suite (2288-2292), and a second native Win32
  fixture (2275) after Refresh was reported to drop the window out of the
  taskbar list and the tray icon out of its OC/fan theme.

  The native fixture drives a real, off-screen, genuinely *visible* top-level
  window and asserts the mechanism directly: `WM_SETREDRAW(FALSE)` clears
  `WS_VISIBLE` — the bit the shell tracks windows by — while the replacement
  projection leaves it set from beginning to end and still lands its control
  updates. A headless test cannot query the taskbar, so asserting the shell's
  documented *input* is the honest substitute; the mechanism was additionally
  confirmed out-of-tree with a throwaway probe before any code changed.

  The "would have failed before the fix" property is carried by the source
  gates rather than by the pure cases (the transaction itself is amalgamated
  GUI code the fixture cannot instantiate): `tools/ui_gates.py` now forbids
  `WM_SETREDRAW` anywhere in `gui_window_redraw.cpp` and forbids
  `gui_service_begin_full_sync("manual refresh")`. That guard tripped on the
  explanatory comment before it was reworded — the same negative control the
  cue-banner gate got.
- 2026-07-30: Added the auto-profile enable-transition cases (253-255,
  268-272) after auto-switching never fired for a user who enabled it from the
  configuration dialog. **Both new assertions were proven to fail against the
  pre-fix controller** — compiled by shadowing `auto_profile_controller.cpp`
  from a scratch `-I` directory, so the real harness ran unmodified against the
  old logic (253 for the pin taken while disabled, 254 for the missing
  transition). Worth reusing: it verifies "this test would have caught it"
  without touching the working tree. `--test`, `--tidy` (39 baselined, no new),
  and a full four-target build/package pass.
- 2026-07-30 (last): Added the banner-band suite (2259-2274). It asserts the
  invariant that actually broke — the banner never reaches above the header
  strip the GPU selector row owns — across every graph height the layout can
  produce, plus the degenerate cases. Source gates pin the shared top-margin
  constant and the scrolled-content transform.

  **A geometry test would not have caught the original defect on its own**: the
  banner was in the right place *for a window with no children up there*. What
  it missed is that controls are child windows that paint over the parent. So
  the probe was extended to mock the GPU selector row at its real coordinates,
  which is what makes the render meaningful. Reach for that whenever a surface
  overlaps the control tree rather than sitting inside it.

  Also confirmed on real hardware: the settings-transfer identity carry works,
  first reinstall without it and second with, exactly as the asymmetry predicts.
  `--test`, `--tidy` (39 baselined, no new), and a full four-target build pass.
- 2026-07-30 (latest): Added the sweep-geometry suite (2245-2258) covering
  monotonic travel, wrap-around, a frame counter that has run for days, and
  degenerate track widths that must yield nothing to draw rather than an
  inverted rectangle. `--test`, `--tidy` (still 39 baselined, no new), and a
  full `python build.py` across all four targets pass.

  **The banner's appearance was verified, not assumed.** The previous entry's
  in-flight presentation was pinned by tests and gates and was still reported as
  invisible, because "the text is set" and "the user sees it" are different
  claims. So the real `gui_draw_apply_in_flight_banner()` was compiled against
  stubs in a scratchpad probe — the same technique the uninstall self-delete
  used — and rendered to a bitmap. That is repeatable for any GDI surface here
  and costs a few minutes; prefer it over shipping a UI nobody has looked at.

  Still not executable: the service-side identity path (needs a real service and
  GPU) and the settings-transfer round trip (needs an actual upgrade install).
  The first is now confirmed from the installed build's log; the second is
  reasoned plus source-gated.
- 2026-07-30 (later): Added the service profile-identity suite (2210-2227) and
  the in-flight presentation suite (2228-2243), each with a matching source gate
  (`ui_gates.check_service_profile_identity_survives_a_delta_apply`,
  `ui_gates.check_apply_in_flight_presentation`). `--test`, `--tidy` (still no
  new findings over the 39 baselined), and a **full `python build.py`** — all
  four targets plus packaging — pass at build 507, which also clears the "a
  Windows build has not been run" caveat on the entry below.

  **The harness itself was red on master and nobody knew.** `--test` failed to
  *compile*: `repair_profile_locked_curve_readback_artifacts()` had gained a
  `ProfileReadMode` parameter without its harness call being updated, and
  `config_profile_repair.cpp` had started calling
  `gpu_offset_component_mhz_for_point()`, which the pure fixture never provided.
  Both are fixed here (a documented no-exclusions stand-in for the helper, and
  the repair is now called in both read modes, assertion 2244). Treat any suite
  added in that window as never having been executed.

  Coverage honesty: the service-side fix is pinned by a pure decision table plus
  source gates, not by an executable end-to-end APPLY. The two comparisons it
  drives (`load_profile_from_config` + `desired_settings_match_active_service_intent`)
  need a real service process and a real GPU, which the pure harness has
  neither of. What *was* executed against reality is the diagnosis: the root
  cause was read out of a live `greencurve_debug.txt`, not inferred.
- 2026-07-30: Added the applied-profile indicator suite (2054-2068), the VF
  graph axis suite (2069-2081) and the TUI field-selection suite (2082-2099,
  2206-2209), each with a matching source gate. Negative controls were run for
  all three groups (see the F-LNX-TUI entries above; the indicator's drift-free
  read is pinned by
  `ui_gates.check_applied_profile_indicator_is_drift_free` rather than by a
  mutation, because the projection it forbids only misbehaves against live
  hardware). `--test`, `--test --asan`, `--tidy` (no new findings over the 39
  baselined), and `--target linux --check` for x64 and arm64 pass; the
  Linux-host mingw syntax gate is clean over `main.cpp` in both modes,
  `app_shared.cpp`, `service_acl.cpp`, `platform_win32.cpp` and all nine
  installer shards. **A Windows build has not been run**: the installer icon
  fix and the applied-profile fix are both syntax-gated only.
- 2026-07-29: Added Linux VF transition assertions 2051-2053, strengthened the
  uninstall Run-command cases under 2045-2046, and added installer source-order
  gates proving secure-root validation precedes capture/process/service
  disruption and folder acceptance. Fixed all 37 unbaselined tidy findings and
  removed exactly 3 stale entries, leaving 39 unchanged known findings.
  `--test`, both sanitizer spellings, `--tidy`, all-target checks, five fuzz
  targets × 5,000 runs, and full release packaging pass at build 480.
- 2026-07-29: Added the uninstall-removal suite (2041-2050) and its source
  gates. **A unit test could not have caught the actual defect here**: the
  running-image self-delete is a Win32 sequence with no pure counterpart, and
  the published form of it (rename + `FileDispositionInfo`) is silently refused
  on Windows 11 26200. It was settled by building three standalone probe
  binaries, one per combination, and running them — the negative controls
  (`ERROR_ACCESS_DENIED` for POSIX-alone and for the classic disposition) are
  what make the positive result mean anything. The suite covers the pure
  predicates; a source gate pins the API choice the probe established.
  (Superseded 2026-09-23: the in-place self-delete was removed for antivirus
  reasons and the gate now forbids those APIs.)
- 2026-07-29: **`--fuzz` was failing to link on Windows** and had been since the
  `config_text_utils.cpp` split: the Win32 fuzz link is a third source list
  beside `LINUX_SOURCE_FILES` and `WINDOWS_SOURCE_FILES`, and only the first two
  were updated. It stayed hidden because every `--fuzz` run afterwards was on a
  Linux host, which takes `FUZZ_LINUX_EXTRA_SOURCES` instead. The list is now
  `FUZZ_WIN32_SOURCES` and `check_fuzz_target_wiring()` asserts the shared TUs
  are in it. **Run `--fuzz` on the host you are shipping from**; a green run on
  the other host says nothing about this link.
- 2026-07-29: Added the boot-apply carriage suite (2026-2035) and the installer
  capability-marker suite (2036-2040), with matching source gates in
  `tools/linux_gates.py` and `tools/installer_build.py`. Negative controls
  performed on both: disabling
  `service_response_startup_profile_is_coherent()` fails 2030, ignoring the
  recorded marker fails 2036, and re-adding either forbidden line fails its
  gate. `python build.py --test`, `--check` (all four targets) and full
  `python build.py` pass.
- 2026-07-29: Added F-SYNC-STAMP (2006-2020) and the capture-binary suite
  (2021-2025), plus source gates in `build.py` and
  `tools/installer_build.py`. The lesson is recorded above: 1801-1805 asserted
  a wire contract with no producer-side counterpart and passed through three
  broken upgrades. `python build.py --test` and full `python build.py` pass.
- 2026-07-28 (build 25): Moved `parse_fan_value`, `parse_cli_point_arg_w` and
  `config_section_header_matches_ascii` into `config_text_utils.cpp` and put
  that TU in `LINUX_SOURCE_FILES`, which forced out all five of
  `linux_port.cpp`'s duplicate text helpers (they collide at link once the
  shared TU is present — deleting only `parse_fan_value` was not possible).
  Behaviour unchanged; coverage is what moved. Added F-LNX-DEDUP assertions
  1900-1920, un-guarded 21-25 and 523-527 from `#if defined(_WIN32)`, and added
  a source guard against reintroducing any of the five (negative control
  performed). `config_strings` now fuzzes on Linux, so four of five targets do.
  Verified `--test`, `--test --asan`, `--fuzz`, and
  `--check --target linux --arch all`; both touched files also cross-compiled
  clean for `x86_64-windows-gnu`, since the Windows toolchain cannot run here.
- 2026-07-27 (build 11, Linux versioning): Added pure coverage for the shared
  manual-fan write verifier and the power-limit range (returns 1313-1319 and
  1340-1359). The fan cases pin the exact hardware situation that broke Linux
  fan control: a 35% write the driver accepted, echoing intent 35 while the
  measured duty still reads 0 under a zero-RPM fan stop. The power cases pin
  `clamp_power_limit_pct`, `validate_desired_settings_for_ipc`, and
  `normalize_desired_settings_for_ui` — the last of which only became testable
  by moving it out of `linux_port.cpp` (not part of this harness) into the pure
  `source/desired_settings_ui_policy.h`, which is exactly why its 0..100 clamp
  survived unnoticed. New guards live in `tools/fan_gates.py`, moved there
  along with the pre-existing fan failsafe/lifecycle guards to stay under
  `BUILD_SCRIPT_SIZE_RATCHET` (`build.py` was one line over it at HEAD, from
  2884c78). `linux_backend.cpp` was split by extracting
  `linux_backend_nvml_write.cpp` to stay under the source-size ratchet; it is
  registered on the logical backend surface so existing guards still resolve.
  Verified `python build.py --test` and Linux x64 + arm64 builds; the Windows
  target cannot link on a Linux host, so every Windows TU was cross-compiled to
  objects with `zig c++ -c -target x86_64-windows-gnu` instead.
- 2026-07-26 (build 442): Added pure coverage for the themed message box (returns
  1440-1471) and reworked the range-hint cases onto the tooltips after the
  always-visible caption was removed. `gc_message_box` was added to the
  F-PRESENTATION-SILENT token list so renaming the call could not quietly open
  a hole in that gate.
- 2026-07-25 (build 441): Added pure coverage for the advertised overclock
  ranges and the high-overclock confirmation (returns 1400-1435) and moved the
  new source gates into `tools/ui_gates.py`, again to stay under
  `BUILD_SCRIPT_SIZE_RATCHET` rather than raising it. The
  forbid-cue-banner gate was validated by negative control: it tripped on the
  explanatory comment before that comment was reworded.
- 2026-07-25 (build 439): Added coverage-guided fuzzing (`--fuzz`, five targets
  in `tests/fuzz_main.cpp` with committed seed corpora) and the CET
  instrumentation gate (`--check-cet`), both extracted into
  `tools/security_gates.py` to stay under `BUILD_SCRIPT_SIZE_RATCHET` rather
  than raising it. Both gates were validated by negative control (planted
  post-condition violation → exit 77; removed `-fcf-protection=full` → exit 1),
  so neither passes vacuously. Corrected the false CET claim in
  [build.md](build.md): `-fcf-protection=full` *is* effective on our code
  (18/18 address-taken functions instrumented); only the shadow-stack
  CET_COMPAT opt-in is missing, and the earlier "LTO strips it" suspicion was
  disproved. Verified `python build.py --test`, `--test --asan`, `--fuzz`,
  `--check-cet`, and 5.5M total fuzz iterations with no defects found.
- 2026-07-16: Added the Unix-socket sockfs-vs-path regression, exact installer
  pathname-verification stage, NVIDIA vendor/device word-order and NvAPI
  internal/external-ID cases, compatible subsystem forms, and precise conflict
  classification. Normal and ASan/UBSan suites, cross-compiled native fixture,
  Linux x64/ARM64 checks, and full release build 433 passed; on-metal RTX 5080
  validation remains required.
- 2026-07-16: Added protocol-v12 health/domain, deterministic Linux service
  activation/readiness, header-first socket transport, PCI binding/recovery,
  architecture fallback/retention, atomic VF validation/freshness, degraded
  mutation authority, and TUI draft-state regressions. Normal and ASan+UBSan
  suites plus Linux x64/ARM64 warning-as-error checks passed. Full release build
  432 verified every Windows/Linux target and exact-manifest archive. Native
  RTX 5080 acceptance is still required.
- 2026-07-15 (superseded 2026-07-31): Added pure/native coverage for
  presentation-silent hidden redraw transactions. The native HWND fixture
  reproduces the exact top-level
  `WM_SETREDRAW(TRUE)` ghost-window mechanism and verifies hidden projection
  updates without visibility or synchronous paint. Source guards forbid raw
  top-level redraw toggles in accepted service projection and VF-control
  rebuild paths and presentation/focus/process-launch APIs in background
  profile apply/completion. Focused tests, ASan+UBSan, and Windows x64/ARM64
  checks pass; full release build 430 verified every Windows/Linux target and
  archive.
- 2026-07-15: Extended tray-hidden coverage from the `SWP_SHOWWINDOW`
  precondition to the visible-state postcondition. Pure cases cover correction
  and recursion suppression; the native HWND fixture force-adds `WS_VISIBLE`
  without the show flag and proves the next message restores hidden state.
  Source guards pin the WndProc invariant hook, dedicated visibility shard,
  and reentrancy guard. Normal and ASan+UBSan tests, Windows x64/ARM64 checks,
  and the full build/package matrix passed at build 429.
- 2026-07-15: Added pure hidden-intent tray policy coverage and source/order
  guards for pre-display `WM_WINDOWPOSCHANGING` suppression, display/PnP hidden
  reassertion, programmatic authoritative projection, and explicit no-active-
  intent rebasing. `python build.py --test` and the Windows x64 check build
  passed. The full Windows/Linux x64/ARM64 build/package matrix passed afterward
  at build 424.
- 2026-07-15: Release 0.20 added the three-tab responsive Linux cell-grid
  matrix and VF rule/graph checks, plus the exact Windows service-restart then
  late-PnP-start reducer case and change-gated fan/tray-reopen source guards.
  `python build.py --test` and Linux x64/ARM64 check builds passed.
  The full build 422 four-target release/package matrix passed afterward.
- 2026-07-15: Added protocol-v11 envelope/layout/validation/topology cases;
  deterministic service/GUI generation, reducer, draft, coordinator queue, and
  stale-result cases; hidden Win32 state/redraw projection; system-memory DIB
  select/blit coverage; and guards for immutable publication, GUI-thread-only
  adoption, async runtime paths, disposable GDI, and shutdown cancellation.
- 2026-07-13: Added compiled operation tracker/GUI queue, Unicode-path,
  Linux curve-composition, fan-reducer, and state-schema cases. Expanded source
  and order guards cover exact pipe-token identity, PID/integrity rejection,
  impersonation reversal, caller-context output writes, operation query/
  persistence, socket proof, and supervised TUI restoration. Runtime Windows
  token/junction and Linux pseudo-terminal/GPU behavior still require native
  integration environments; the deterministic boundaries are compiled/source
  guarded here.
- 2026-07-13: Added the service-health deferral policy after user logs proved a
  fan-timer/tray ping could mark the serialized pipe unavailable during a
  successful Apply. Sanitizer regressions and all six check targets pass at
  build 414; the complete four-archive release rebuild passes at build 415.
- 2026-07-12: Added explicit owner-draw checkbox model tests and source guards
  after live clicks failed to produce dependable visual/saved state. Normal
  and ASan tests, Windows x64/ARM64 warnings-as-errors checks, and the full
  build-398 release rebuild pass.
- 2026-07-12: Added compiled center/resize/checkbox metrics and shared-GPU INI
  round-trip cases (returns 727–734), plus source guards for placement commits,
  auto-profile theme parity, fail-closed slot/GPU publication, fresh-account
  machine-default resolution, and authoritative restricted-user targets.
  Normal/ASan tests, Windows x64/ARM64 warnings-as-errors checks, and the full
  six-binary/four-archive release rebuild pass at build 397.
- 2026-07-12: Added compiled startup-editor source decisions for disabled,
  invalid, enabled, and logon cases. Source/order guards forbid automatic
  selected-slot restore and require live snapshot receipt before repaint.
  Normal/ASan tests and the full build passed at build 395.
- 2026-07-12: Added compiled VF lock activation/transition/state-stamp tests,
  including a real hidden Win32 owner-draw button notification fixture. Replaced
  the old source-only `HIWORD == BN_CLICKED` assertion with policy-routing,
  one-shot gesture, double-click-pair, centralized-transition, and diagnostic
  guards. Corrected the prior `BN_SETFOCUS` explanation (`BS_NOTIFY` is absent).
- 2026-07-11: Added executable Linux state-record checksum/schema corruption
  cases; exact PCI identity cases for reordered, missing, duplicate, and
  cross-API-mismatched adapters; build-script cases proving `--arch all`
  expands to x64+ARM64 and unexpected `main.lib` payloads are rejected. Source
  guards pin prepared/active/uncertain journaling and atomic rename/fsync. The
  release verifier now checks architecture, PE/ELF hardening, version, private
  build paths, and final ARM64 BTI/PAC/AUT instructions.

- 2026-07-11: Added executable cases for stable GPU selection across adapter
  reordering/missing/ambiguous identities, explicit unavailable logon choices,
  explicit-format unlocked VF curves, atomic auto-rule/hotkey replacement, and
  stable GPU config parsing. Added source guards for coherent profile reads,
  versioned atomic GPU persistence and final-boundary validation, legacy
  multi-GPU fail-closed behavior, redundant lockout persistence, ancestor watch
  recovery, WTS enumeration failure, and checked atomic settings writes.
  Verified with `python build.py --test`, `python build.py --check --target
  windows`, and full `python build.py` (build 384; all four release targets).
- 2026-07-11: Added executable mixed-case INI-section and global-mutex access
  fixtures plus source guards for the least-privilege cross-session lock,
  fail-closed acquisition, locked INI-cache readback, and full-RMW profile
  save/clear locking. Added pure full-restore/named-profile transition and exact
  selected-GPU PnP identity cases. Updated the source-check map for the focused
  service/server/runtime/IPC shards.
- 2026-07-10: Added deterministic lifecycle reducer tests with a fake hardware-
  write counter for task-handoff authorization, WTS/task coalescing, authentication-LUID
  reuse, logoff cancellation, prerequisite failpoints, one-shot standby,
  driver dominance/proof gating, and read-only devnodes. Added a fake unbiased
  clock for 9:59/10:00, sleep exclusion, cross-boot/legacy rejection, fresh
  proof, and recovery-history counting/deduplication policy; executable task-XML
  classification fixtures; failing/successful atomic logon-config transactions;
  shared combo item-data and drift-safe applied-profile metadata cases. SCM,
  helper-process, token/WTS, and persisted-snapshot behavior remains covered by
  source/order guards rather than an executable Windows integration harness.
- 2026-07-04 (build 357+): Added the auto-profile test suite — `F-AUTO-PROFILE`
  compiled tests (returns 220–267: resolver matching/order/require_focus/default,
  controller coalescing/cooldown/manual-pin, config round-trip, hotkey
  parse/format) and the `F-NO-INJECT` + `F-AUTO-PROFILE` source guards. Harness
  now `#include`s `auto_profile_rules.cpp`, `auto_profile_controller.cpp`,
  `hotkeys.cpp`. Verified `python build.py --test` and full `python build.py`
  (all 4 targets). See [auto-profiles](auto-profiles.md).
- 2026-07-03 (build 349): Added the F-LNX-TUI compiled layout test (hitbox lands
  on the drawn bracket + UTF-8 display-column X, return codes 200–214), the
  `require_app_version_fallback_in_sync()` source check (VERSION vs header
  `APP_VERSION` fallbacks), and F-LNX source guards for the TUI (`build_tui_layout`
  usage, `button & 64` / `(button & 3) != 0` mouse filter, `focus_step_vertical`,
  `linux_daemon_apply`, `forbid_text "int y = 1;"`). The harness now
  `#include`s `linux_tui_layout.cpp`. Verified `python build.py --test`,
  `python build.py --target linux --check`, and full `python build.py` (6 targets).
- 2026-07-03 (build 348, superseded 2026-07-10): Added the former
  boot-reconcile tests/guards. They were removed when service-start inference
  was replaced by the real authenticated task handoff; startup is now always
  non-mutating outside validated controlled recovery.
- 2026-06-29: Replaced the no-snapshot startup reset/reconcile source guards with non-mutating startup guards: `main_service_recovery.cpp` must log `no restart snapshot; leaving hardware unchanged`, must not contain the old reset/reconcile hooks, and `main_service_sessions.cpp` must not contain `service start reconcile`. Added the first `WM_LBUTTONDBLCLK` guard for the reported lock-checkbox double-advance symptom, plus ARM64 GUI section-filter source guards. The checkbox input coverage was superseded by compiled policy/native-button tests on 2026-07-12. Verified with `python build.py --test`; full `python build.py` passed build 330. *(Superseded 2026-07-03: the `service start reconcile` / `service_reconcile_active_session_apply` forbids were removed when the gated boot reconcile landed.)*
- 2026-06-29: Added source guards for the app-start active-service skip, change-gated high-frequency GUI diagnostics, tail-drift first/change logging, and the Windows ARM64 service O1/fno-lto workaround. Verified with `python build.py --test`; full `python build.py` passed build 323.
- 2026-06-28: Added regression/source guards for serialized startup reset-before-reconcile, restart snapshot priority, Green Curve-owned fan intent, gated service VF drift reapply, shared architecture-to-backend mapping, same-PCI known-backend retention, and the Windows arm64 GUI O1/fno-lto linker workaround. Verified with `python build.py --test` and full `python build.py` (build 321).
- 2026-06-28: Added GUI lock-checkbox source guards (build 318): anti-aliased FLATTEN tick plus a `BN_CLICKED` gate and cycle diagnostic. The contemporaneous focus-notification explanation was corrected on 2026-07-12 (`BS_NOTIFY` is absent), when the source-only input guards were superseded by compiled policy/native-button coverage. Verified with `python build.py --test` and full `python build.py`.
- 2026-06-01: Added FP-08-003 (build 197 RC6a/RC6b/RC6c) source regression checks: assert the function-level comment block above `service_recover_gpu_connection()` references the RC6 fix, assert exactly one `lock_service_runtime();` before the Phase B `service_safe_close_nvml();` (using a negative lookbehind to avoid matching the substring inside `unlock_service_runtime();`), assert that pre-close `lock_service_runtime();` is positioned before the close in source order, and assert the main loop wedge watchdog in `main_service_server.cpp` no longer contains `service_safe_close_nvml()` between the lock self-test and `launch_recovery_thread()`. Also added the RC6d hermetic compiled lock-serialization test (two `CreateThread` instances against a fresh local `CRITICAL_SECTION`, 200 ms sleeps each, asserts `maxConcurrent == 1` and total wall-clock time >= 350 ms via `QueryPerformanceCounter`/`QueryPerformanceFrequency`). The test adds ~400 ms to the regression test runtime. Verified with `python build.py --test`, `python build.py --test --asan`, and `python build.py --check`.
- 2026-05-20: Added regression coverage for degenerate fan-curve normalization, integer parser overflow/underflow rejection, ASan runtime PATH setup, IPC response validation, size_t-safe file writes, and HeapBuffer overflow-safe bounds checks. Verified with `python build.py --test`, `python build.py --test --asan`, `python build.py --check`, and `python build.py --target linux --check`.
