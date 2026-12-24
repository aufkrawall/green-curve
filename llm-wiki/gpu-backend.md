# GPU Backend

## Live sensors and the estimated core voltage (2026-12-01)

Source anchors: `source/service_live_sensors.h` (protocol v40 record),
`source/vf_voltage_estimate_policy.h`, `source/main_service_live_sensors.cpp`
(Windows service), `source/linux_daemon_live_sensors.h` (Linux daemon),
`tests/live_sensor_tests.cpp` (14570-14590).

- **What crosses the wire.** `ServiceSnapshot::liveSensors` carries the current
  graphics and memory clock (NVML `nvmlDeviceGetClock(..., CURRENT)`, MHz in
  NVML's own unit), board power draw (mW), GPU and memory utilization (%), and
  per-fan masks saying which `fanPercent[]` / `fanRpm[]` entries were actually
  measured. Each scalar counts only with its `validMask` bit: an unsupported or
  failed getter leaves the bit clear and the value 0, and every client shows
  "unavailable", never a measured 0. Temperature and the current power limit
  were already in the snapshot.
- **Trust rules.** `service_live_sensors_wire_valid()` refuses a value without
  its bit, unknown bits, utilization above 100 and fan bits past
  `MAX_GPU_FANS`. The client canonicalizer voids an invalid record (nothing is
  attributed), the envelope validator refuses it, and a stateless refusal must
  carry an all-zero record (`service_snapshot_is_zero()`).
- **Cadence, no new loops.** Linux reads in `populate_snapshot()` on every
  state request, i.e. the TUI's existing 1 s refresh and each CLI read. Windows
  reads inside the telemetry request the GUI already sends every second
  (`service_refresh_telemetry_for_request()`, runtime lock held, writing
  `g_app.liveSensors` under `g_appLock`), with a 500 ms
  minimum interval so several clients asking at once do not multiply NVML
  calls; a full snapshot republishes the last reading. Windows readout
  builders (`live_sensor_readout_from_app()`) pass a stack-allocated
  `LiveSensorReadoutInput` into `live_sensor_readout_from_fields()` instead
  of heap-allocating a full `ServiceSnapshot` per tick or paint. Fan masks come from the
  last `nvml_read_fans()` (Windows) or the same read (Linux, which now also reads
  the tach with `nvmlDeviceGetFanSpeedRPM`).
- **No voltage on the wire, by design.** NVML has no core-voltage getter on
  either platform. Clients ESTIMATE it with
  `vf_estimate_active_voltage()`: the lowest-voltage populated live VF point
  whose rounded MHz is >= the current graphics clock, i.e. the point the
  driver needs for that clock. Under a FLATTEN lock every clock at or below the
  knee maps to at most the knee voltage. Results: `ok` (point, mV, point MHz),
  `no-clock`, `no-curve`, `above-curve` (the clock exceeds every live point;
  never guessed). Always labelled "est." / "estimated ... not measured"; the
  driver may add a margin the table does not show, and the curve and clock are
  two reads. Windows estimates against the VF table it displays (`g_app.curve`),
  Linux against the snapshot's.
- Diagnostics: one `service live sensors: available=0x..` (Windows) /
  `daemon live sensors: available=0x..` (Linux) line per change of which
  readings work, never per refresh.
- Open: real-hardware confirmation of the estimate against an external
  voltage reading on a Pascal notebook under FLATTEN; NVML utilization on
  boards that refuse it is expected to read as unavailable.

## Live VF GPU-offset startup lock-sentinel invariant (2026-11-28)

Source anchors: `source/app_shared.h`, `source/vf_live_offset_policy.h`,
`source/gpu_backend.cpp`, `source/main_gpu_state.cpp`,
`tests/vf_live_offset_tests.cpp` (`12475`), `tests/gpu_selection_sync_tests.cpp` (`7107`),
`tools/ui_gates.py`.

Previously `AppData g_app = {}` zero-initialized `lockedVi`, `lockedCi`,
`appliedLockVi`, `appliedLockCi`, and `observedLockCi` to `0` instead of `-1`.
On a fresh service startup before any Apply or Reset, `detect_locked_tail_from_curve()`
returned early for external curves without touching `lockedCi`, so
`vf_offset_detection_tail_start(..., g_app.lockedCi)` saw `ownedLockCi == 0`,
treated the entire VF curve (`ci >= 0`) as an owned lock tail (`tail=ci0(owned)`),
and forced live uniform/selective GPU offset detection on Blackwell to return `0 MHz`.

- **Invariant:** `AppData` default-initializes `lockedVi`, `lockedCi`,
  `observedLockCi`, `appliedLockVi`, and `appliedLockCi` to `-1` (and
  `guiLockTracksAnchor = true`), `reset_gpu_runtime_selection()` clears lock
  markers via `service_clear_lock_markers(&g_app)`, and live offset detectors
  resolve the owned lock index through `vf_live_offset_owned_lock_ci()` so an
  inactive lock (`lockMode == LOCK_MODE_NONE` or `lockedFreq == 0`) always
  yields `-1`.

## Per-point VF negative offset floor decoupling (2026-11-23)

Source anchors: `source/vf_offset_range_policy.h`, `source/vf_offset_range_runtime.h`,
`source/hardware_capture_getters.h`, `source/hardware_capture_runtime.h`,
`source/main_secure_write.cpp`, `source/gpu_backend_curve_write.h`,
`source/linux_backend_nvml_write.cpp`, `source/linux_backend_vf_write.h`,
`source/linux_graphics_offset_control.h`, `source/linux_memory_curve_policy.h`,
`tests/gpu_generation_sim_tests.cpp`, `tests/gpu_generation_sim_edge_tests.cpp`.

Neither NVML nor NvAPI Pstates20 exposes a dedicated per-point VF delta range:
both report the scalar P0 graphics offset bounds, whose negative floor must keep
the lowest idle point positive (for example `-200..+1200 MHz` on Pascal GP102
where point 0 sits at `215 MHz`, or `-1000 MHz` on Blackwell). Live Windows
Pascal GP102 dumps confirmed both accurate `2x` VF unit decoding on Windows and
driver acceptance of `-1038 MHz` (`-2076000` raw) per-point VF deltas alongside
a `-200..+1200 MHz` scalar range; Blackwell captures similarly observed
`-2045 MHz` per-point deltas against a `-1000 MHz` scalar minimum. Those
captures prove the driver accepts and reads back such deltas, not that it
applies them: on an RTX 5070 (2026-12-08) a uniform `-2500 MHz` tail landed
only ~1005 MHz below stock ("Measured flatten-tail depth" below).

- **Invariant:** `vf_offset_range_for_vf_points()` (and its 64-bit Hz partner
  `vf_offset_range_for_vf_points_hz()`) widens the per-point VF negative bound
  to at least `-VF_OFFSET_RANGE_VF_NEG_FLOOR_KHZ` (`-2500 MHz`) whenever a
  probed scalar range permits negative offsets (`minKHz < 0`). Positive-only
  boards (`minKHz >= 0`) stay non-flattenable, wider driver minimums (such as
  `-3000 MHz`) are preserved, the reported positive maximum is kept, and scalar
  GPU offset limits remain strictly enforced at the NVML scalar bounds.
- **Diagnostics:** Windows and Linux VF batch writers log
  `offsetRange=%d..%dkHz` on every batch pass; range widening is logged once per
  distinct range tuple, and `--dump` / capture summaries label widened bounds.
- **Hardware verification (2026-11-23..24):** Live Windows Pascal GP102 testing
  confirmed the driver accepts the uniform `-2500000 kHz` (`-2500 MHz`) flatten
  tail floor across points `22..79` and holds the tail flat (`987 MHz` under
  Boost 3.0 temperature bins) while retaining `+38000 kHz` on points `0..20`,
  `-1000 MHz` memory offset, and `50%` power limit; lossless 80-point exact-copy
  round-trip (`Save Current` -> `Reset` -> `Load` -> `Apply`); `greencurve.exe --probe`
  under the Windows background service; and runtime `NVML_ERROR_NOT_SUPPORTED`
  on `nvmlDeviceSetGpuLockedClocks(0, 721)` with clean fallback into VF flatten
  (`applied=66 failed=0`).

## Exact Windows power reset (2026-11-20)

`main_service_apply_runtime.cpp` compares the live current and default power
limits in milliwatts. On a read failure it examines the previous raw pair.
Reset verifies the exact default after a write and logs the live and cached
pairs. `tests/external_oc_change_tests.cpp` covers a fractional target whose
percent display rounds to 100%.

## Summary

The GPU backend handles VF-curve read/write, clock offsets, power limit, and fan control through dynamically loaded NVIDIA driver interfaces (NVAPI private + NVML public).

Current clock transition/reset/verification invariants are documented in
[clock-transition-audit.md](clock-transition-audit.md), updated 2026-10-27.
Derived selective points own offsets, explicit points own absolute MHz, and
failed recovery retains independently tracked protection. Earlier incident
narratives below are historical observations, not acceptance of every current
transition/failure path.

## Advanced profile portability (2026-10-27)

Source anchors: `source/main_service_apply_runtime.cpp`,
`source/desired_advanced_domains_policy.h`, `tests/advanced_apply_tests.cpp`.
After hardware initialization, unavailable XBAR, SYS and VIDEO profile fields
are removed for this apply; available settings remain eligible. A request
containing only unavailable controls is refused without a hardware write.
The stripped fields and availability probes are logged. Recovery reporting
separately describes core protection and unverified memory defaults. GPU
hardware verification remains outstanding.

## Driver interfaces

### NVAPI (private, dynamically loaded)

- Loaded at runtime from the installed NVIDIA driver via `nvapi64.dll`
- Uses NVAPI entry point IDs (not named exports) to resolve function pointers
- Key IDs defined in `source/gpu_core.h`:
  - `NVAPI_INIT_ID` (`0x0150E828u`)
  - `NVAPI_ENUM_GPU_ID` (`0xE5AC921Fu`)
  - `NVAPI_GET_NAME_ID` (`0xCEEE8E9Fu`)
  - `NVAPI_GPU_GET_PCI_IDENTIFIERS_ID` (`0x2DDFB66Eu`)
  - `NVAPI_GPU_GET_ARCH_INFO_ID` (`0xD8265D24u`)
- VF-curve control uses `VfBackendSpec` structs with per-family buffer layouts, offsets, and sizes

### NVML (public, dynamically loaded)

- Loaded at runtime from `nvml.dll` on Windows or `libnvidia-ml.so.1` on Linux
- Function pointer types and `NvmlApi` are defined in `source/gpu_core.h`
- Struct stored in `g_nvml_api` (`NvmlApi` struct)
- Used for: power limit, clock offsets (NVML API), fan control, temperature, clock reading
- **Memory-offset units (cross-platform parity, 2026-09-06):** NVML memory-clock
  offsets are EFFECTIVE MHz (2x actual) on both OSes; the canonical
  `DesiredSettings.memOffsetMHz` / `mem_offset_mhz` unit is display/actual MHz.
  Windows halves on read (`mem_display_mhz_from_driver_mhz()`) and doubles on
  write; Linux converts at the semantic boundaries (apply/capture/restore/range
  publish) via `nvml_mem_effective_mhz_from_display_mhz()` /
  `nvml_mem_display_mhz_from_effective_mhz()` in `source/gpu_core.h`. The
  universal IPC cap is `+/-3000` MHz display. Grid verification stays in
  effective units (MEM step 2).
- **Stored-unit migration (Linux, 2026-09-07):** the parity fix shipped
  unreleased after 0.25.0, so every Linux `config.ini`, daemon `active.bin`,
  and `startup.bin` written before it stores effective MHz. On load, Linux
  converts these exactly once to display MHz (halve, trunc toward zero) via
  `source/linux_profile_mem_migration.h` (INI, `[meta] linux_mem_migrated`
  marker) and the v1->v2 / v2->v3 record migrations in
  `source/linux_daemon_state.h`. Order matters: halve THEN clamp, so a stored
  +5000 effective becomes +2500 display and survives the +/-3000 IPC cap.

## GPU family detection

`source/gpu_core.h`:

Architecture IDs from `NvGpuArchitectureId` are mapped to `GpuFamily` enum:
- `NV_GPU_ARCHITECTURE_GP100` (0x130) → `GPU_FAMILY_PASCAL`
- `NV_GPU_ARCHITECTURE_TU100` (0x160) → `GPU_FAMILY_TURING`
- `NV_GPU_ARCHITECTURE_GA100` (0x170) → `GPU_FAMILY_AMPERE`
- `NV_GPU_ARCHITECTURE_AD100` (0x190) → `GPU_FAMILY_LOVELACE`
- `NV_GPU_ARCHITECTURE_GB200` (0x1B0) → `GPU_FAMILY_BLACKWELL`

## VF backend dispatch

`VfBackendSpec` (defined in `source/gpu_core.h`, with tables in `source/vf_backends.cpp`) describes per-family:
- NVAPI function IDs for get status, get info, get control, set control
- Buffer sizes, versions, and field offsets for private NVAPI structs
- Whether read/write/best-effort fallback is supported

## Integrated-SoC control surface (F-CAP)

Family detection answers exactly one question: which private NVAPI struct
layout this architecture uses. It has never answered which control *domains* a
given board exposes, because on every validated discrete GeForce board the
answer was "all of them". Integrated Grace/Blackwell parts (NVIDIA RTX Spark /
GB10, and the Tegra/Jetson lineage before them) break that assumption while
still reporting a Blackwell architecture.

`source/gpu_capability_policy.h` adds a pure per-domain capability layer:

- `GpuDomainCapability` per mutation domain: `UNPROBED` / `AVAILABLE` /
  `REFUSED` / `ABSENT`, plus a `GpuMemoryTopology` and a derived
  `GpuControlSurfaceClass` (full / partial / monitor-only).
- **Core invariant:** the layer only ever *subtracts* a domain after the driver
  actually refused it. A zero-initialized `GpuCapabilityProbe` reports every
  domain available and `gpu_capability_is_complete()` true, so it reproduces
  pre-F-CAP behavior exactly on x64 and on every validated discrete family.
  Asserted at compile time in `vf_backends.cpp`
  (`gpu_capability_available_domains(nullptr) == SERVICE_MUTATION_DOMAIN_ALL`)
  and pinned from both directions by regression codes 2100–2166.
- The capability indices are bit positions of `ServiceMutationDomain`; the two
  representations are bound by static_asserts in `vf_backends.cpp` (not in
  `service_protocol.h`, which is included from inside `gpu_core.h` and so
  cannot include a header that includes `gpu_core.h`).
- **Publication invariant:** `gpu_probe_control_surface()` must assign its
  local result into `g_app.gpuCapability` on BOTH exit paths (the NVML-not-
  ready early return included). b544f7d deleted both assignments while
  replacing the ID scanner; because a zeroed probe reports "everything
  available", nothing user-visible broke and the discarded results — real
  REFUSED domains, memory topology, XBAR classification — went unnoticed
  until the 2026-08-23 review. Pinned by
  `security_gates.check_ipc_transport_and_probe_gates()`
  (`require_text_count(..., "g_app.gpuCapability = probe;", 2)`).

`gpu_capability_classify()` is deliberately conservative: an **unresolved entry
point means an older driver, not absent hardware**, and stays `UNPROBED`. Only
positive evidence (the driver answered, and answered "none") downgrades a
domain. Without this, existing x64 installs on drivers predating an optional
API they never use would start raising the new warning.

`source/gpu_capability_probe.cpp` (Windows shard, included by `main_shell.cpp`
after the NVML shard) performs the read-only probe at the end of
`hardware_initialize()`. It uses only already-resolved NVML entry points and
**never writes GPU state**; `build.py` forbids `setClockOffsets`,
`setPowerLimit` and `setFanSpeed` appearing in it. Deliberately *not* inferred:
a `min == max` power window does **not** mark the power domain absent, because
fixed-TGP laptop boards that work today report exactly that.

The POWER domain is classified from **`nvmlDeviceGetPowerManagementLimit`**, not
from the constraints call. Green Curve expresses this domain as a percentage of
the board default, so the constraints window alone is not a control surface: a
board that answers `min=1000 mW max=130000 mW` and refuses the limit itself
(observed 2026-09-07, RTX 3060 Laptop GPU) has a power target Green Curve cannot
drive. Reporting that `available` is what produced an editable-but-inert 0%
field with no explanation. See the power-target section below.

Three independent GUI warning tiers, each with its own persistent opt-out so
silencing one never silences another:

| Tier | Condition | Config key |
|---|---|---|
| Unrecognized family | `bestGuessOnly` backend | `[warnings] hide_unrecognized_gpu_warning` |
| CMP mining board | confirmed CMP device id **or** an `NVIDIA CMP <n>HX` name | `[warnings] hide_cmp_board_warning` |
| Reduced control surface | recognized family **and** (missing board-level domain **or** unified memory) | `[warnings] hide_limited_control_warning` |

**CMP mining boards (2026-11-18).** `source/gpu_cmp_policy.h`,
`show_cmp_board_warning()` in `source/main_capability_warning.cpp`,
`tests/gpu_cmp_policy_tests.cpp`. A CMP board reports an ordinary architecture
(the CMP 40HX is `TU100`), so the VF layout is the family's own; what is
untested is the modified driver such a board needs for tuning. The tier is
abortable like the family warning: OK continues this launch, the checkbox (No in
the message-box fallback) continues and persists the opt-out, Cancel exits. It
keys on the service snapshot's selected adapter identity and GPU name, never on
`g_app.vfBackend`. Identity is the packed NvAPI id `0x1F0B10DE` (confirmed by a
user report) or the whole word `CMP <n>HX`; other CMP device ids are not
listed until confirmed. The self-test prints a matching NOTE. Logs:
`CMP board warning: gpu= device= pciValid= matchedBy=` and the user's choice.

**Tiers judge the service snapshot (2026-11-18).**
`source/gpu_support_warning_policy.h`, `tests/gpu_support_warning_tests.cpp`.
The GUI shows the tiers only while the service is available, and then never
calls NvAPI: `g_app.vfBackend` stays null in the GUI process. The
unrecognized-family and reduced-surface tiers used to start with a
`g_app.vfBackend` check and so could never fire there (verified: GUI sessions log no backend selection). They now judge the
snapshot's selected adapter (`valid`, `family`, `vfBestGuess`) and the decoded
capability probe; a source gate forbids `g_app.vfBackend` in both predicates.
The state line `GPU support warnings: selected valid= family= bestGuess=
missingBoardDomains= topology=` logs on change.

The reduced-surface tier has **two** independent triggers, both positive-evidence-only:

1. A board-level domain (GPU/memory offset, power, VF curve, lock, fan) the
   driver actually refused or reported absent. The XBAR, SYS and VIDEO clock
   domains do not count: a pinned ClkDomains schema decides them (only a
   Blackwell row is pinned), and a board without one refuses all three (a
   Turing snapshot carries `missingMask=0x380`; Pascal refuses likewise).
   Counting them would have warned on such boards at every launch once the tier
   could fire (`gpu_capability_board_domains()`).
2. **A recognized *discrete* family reporting a UNIFIED memory pool.** That
   pairing is a contradiction — every validated GeForce card owns its VRAM — so
   it can only mean an integrated part wearing that family's architecture id.
   Without it, a GB10-class board that reports Blackwell *and* happens to answer
   every domain would be treated as a validated discrete card and warn about
   nothing: the one path by which untested silicon could reach a user in
   silence. `gpu_capability_topology_contradicts_discrete()`; pinned both ways
   by regression codes 2190–2202.

Trigger 2 can fire with **nothing** missing, so the dialog has two texts — the
"reduced control surface … does not expose: (none)" phrasing would be nonsense
there. `integratedOnly` selects the integrated-part wording instead.

The second tier is informational only (no abort path) and lives in
`source/main_capability_warning.cpp`, which also owns
`show_gpu_support_warnings()` — the single GUI startup call site for both.

**Memory topology.** Windows reads the dedicated/shared split from DXGI
(`IDXGIAdapter1::GetDesc1`); Linux reports `UNIFIED` on an integrated-SoC
platform via `linux_platform_is_integrated_soc()` (the single Tegra/L4T
detection, shared by the probe report and the daemon). Classification is the
pure `gpu_memory_topology_from_sizes()` with a deliberately low 256 MiB floor,
so no discrete board can be misread as unified. Any failure stays `UNKNOWN`.
Inferring topology from the absent memory-offset domain was rejected: an older
driver or a refused read would then masquerade as a topology fact.

Matching DXGI to the selected adapter needs normalization — NvAPI reports a
**packed** identifier (device in the high word, vendor `0x10DE` in the low word,
e.g. `0x2F0410DE` for an RTX 5070) while DXGI reports the bare 16-bit device id.
Comparing them directly never matches and silently left every topology
`UNKNOWN`.

`confirm_unified_memory_write()` (`ui_main_apply.cpp`) gates a memory-clock
apply on positively-reported `UNIFIED` only, so no discrete GPU can reach it.
It is a confirmation, not a block — the write still proceeds if accepted.
The service projects the topology and all ten two-bit domain states through
the former reserved bytes of `ServiceGpuHealth`; `apply_service_snapshot_to_app()`
decodes them before GUI warnings and confirmations run. This keeps protocol v16
and the 216-byte health layout unchanged. An older v16 producer sends zeros,
which decode to `UNKNOWN` topology and `UNPROBED` domains.

## XBAR/SYS ClkDomains: version-keyed schemas (not family-gated)

Second aux clock domain (SYS): pinned entry index 3, verified by physical
CLK_MEASURE domain 2, shipped as protocol v21 with its own mutation bit and
portable key `sys_clk_offset_khz`. Entry mapping was established empirically
by `--clk-domain-probe` (entry 0 = GPC/measure 0, entry 1 = XBAR/measure 1,
entry 3 = SYS/measure 2). Video offset is pinned at entry 4 in protocol v22:
an exact before/after control-block diff changed only its standard `+0x114`
field, and the documented public clock-frequency query supplies live video
telemetry. Video has no CLK_MEASURE id; exact control-block readback is its
transaction proof. Do not blind-write non-offset dwords in the block.

Every SYS/VIDEO reader resolves the entry field from the schema row of the
driver's RESPONSE (`xbar_read_entry_freq()`): Windows apply, reset-before-
apply, explicit Reset and the capability probe, matching the Linux backend and
telemetry. The write-capable `--clk-domain-probe` takes domain count,
field and XBAR entry from that row too, and the probe aborts if a later read
answers with another schema. Before 2026-10-27 these Windows paths used the
first table row, which only matched while the table held one schema; the probe
would have written the wrong field. `tools/xbar_gates.py` forbids first-row
geometry in those files.

Windows and Linux XBAR frequency/MSVDD control use the private **NvAPI
ClkDomains** surface, not Linux RM command IDs and not PropRels:

- GET `0xF58938F5`, SET `0xD14B69CF`, physical clock measure `0x527FC458`
  (version/size `0x0001000C`; XBAR domain 1, SYS domain 2)
- The interface is 10+ years old and its `.domains` sub-structure is
  **generation-dependent**, including responses that reuse a version word.
  The driver's REPORTED
  version word — `(version << 16) | size`, read back at buffer offset 0 — must
  select a candidate layout, whose entry markers must also validate; a
  GPU-family whitelist cannot replace that evidence. Pre-Volta domain
  identities, units and independently controllable clocks remain unverified.
- Exactly one schema row is validated today: version word `0x000261A4` (V2,
  R572..R610), eight repeated entries at base `0x124`, stride `0x304`. The two
  owned fields live in **different domain entries** (observed driver
  validation of the control block): XBAR frequency at entry 1's `+0x114` (kHz,
  buffer offset 0x53c), MSVDD voltage at entry 0's `+0x118` (µV, buffer
  offset 0x23c). Putting MSVDD in entry 1 (`0x544`, the old `+0x11c` guess)
  makes the RM driver reject SET with status 0xFFFFFFFF — that offset belongs
  to the SYS domain's second voltage rail, unsupported on Blackwell. The
  schema therefore carries a separate `msvddEntryIndex` alongside
  `entryIndex`. Rows live in the pinned `g_xbarSchemas[]` table; new
  layouts require verified discrimination as well as geometry, never guessed
  offsets or reuse of modern domain names solely from a matching version.

`source/gpu_backend_xbar.h` walks the table newest-first as a request ladder,
then dispatches on the RESPONSE's version word. An unknown word refuses tuning
access and logs decoded version/size words plus a bounded response-head dump.
Request the raw capture below before pinning a new layout. A tri-state
snapshot status distinguishes `UNKNOWN_VERSION` (our table
cannot talk to this driver yet → capability UNPROBED, no limited-surface
warning) from `UNAVAILABLE`/refusals under a known schema (positive evidence →
REFUSED). Failed reads always clear `valid`; stale proof cannot survive.
`xbar_read_control_quiet()` records which check refused (`refusal`, the
answered request word, rejected GET_CONTROL statuses) without logging;
`xbar_read_control()` logs that outcome on every call, which probes, write
preimages and self-tests keep. The Linux daemon's per-refresh read logs through
`xbar_log_polled_read_outcome()` instead: Pascal answers the V2 request with
the same version word but without the pinned entry markers, identically on
every refresh, so only the first refusal, a changed refusal and the first clean
read are logged (see [debug tools](debug-tools.md#steady-state-summaries-and-verbose-mode-added-2026-10-17)).
The read itself still runs per refresh; only the
`UNKNOWN_VERSION` latch skips it.
It never synthesizes a full block: every write reads a fresh complete response,
changes only the two owned fields (absolute offsets carried in the snapshot),
submits that preimage, then requires exact readback of both fields. Reset writes
both owned fields to zero against another fresh read.

### Raw clock-domain capture (2026-10-29)

`source/clk_domain_dump.h` is the shared, bounded read-only collector. The
Windows `--clk-domain-dump` writes `clkdomains_dump.txt` in the resolved user
data folder with the existing atomic writer. It captures successful responses
even when normal tuning rejects the layout. Linux exposes the same collector
through `linux_backend_clk_domain_dump()` and the regular CLI, dispatching
before any daemon, profile or GPU-selection persistence operation. It opens and
releases its own backend even after partial initialization, refuses to collect
another GPU's telemetry fallback for an unresolved target, and prints a bounded
report to stdout. NVML supplies a driver-version fallback. Both CLI parsers
enforce `source/clk_domain_dump_cli_policy.h`: only the diagnostic, help and
read inputs (`--config`, plus Linux `--gpu`) may be combined. The shared tests
also cover narrow/wide argv, missing values and conflicting operations in
either order (7754–7758). Linux collection needs no daemon or config write:

```sh
sudo ./greencurve --clk-domain-dump > greencurve-clkdomains.txt 2>&1
```

Attach the report even on exit 2. One idle capture is the first request; a
loaded capture or a write test is a separate, evidence-dependent follow-up.
Format 2 separates the two INFO interfaces. `get-client-info` (`0x64B43A6A`)
attempts three known 0x928-byte request versions; these describe client tuning
ranges, not the advanced domain graph. `get-domain-info` (`0x57B5A5DF`) captures
the fixed inline V1–V4 requests `0x000109D8`, `0x00021624`, `0x00034128` and
`0x000486AC`. Those exact version/size checks and the INFO/control wire-type
conversion were verified by read-only inspection of the NvAPI implementation.
Later compact INFO interfaces are not requested without verifying their
contracts. Every attempt zeroes the full allocation. INFO capture sizes come
only from pinned request words; returned sizes never select bounds.
GET_CONTROL walks the pinned request rows and saves the complete 0x13000-byte
zero-initialized capacity for both the normal mask and an all-domain mask read
attempt, including zero words, regardless of status or the
returned version/size. Returned sizes never control allocation or traversal.
The report includes request/response versions and masks, numeric statuses,
public current clocks, all 32 measurement IDs (including zero/refused values),
and bounded GPU/build/driver metadata. Measurement values stay in raw driver
units, without VF scaling or inferred Pascal domain names. The report builder
has a 1 MiB cap and refuses an incomplete output.

The collector resolves six read-only interfaces; it does not resolve a setter,
install a service, reset or apply settings. A complete capture succeeds when
any ClkDomains GET succeeds, including a layout mismatch. Missing or refused
interfaces still produce a partial report and exit 2. Normal tuning continues
to require its original schema validation. `tests/clk_domain_dump_tests.cpp`
executes the production collector with fake drivers: successful mismatches,
unknown versions, complete zero/tail capture, clean request retries, bounded
output, missing interfaces/handles and refusal statuses (7740–7753), plus both
read masks (7759). An all-domain refusal never discards an accepted normal read.
The mixed-mask refusal fixture is 7760. The production Linux wrapper is also
executed with fake initialization and libraries in
`tests/linux_clk_domain_dump_tests.cpp` (7761–7769), proving cleanup after
success, partial initialization and output failure, plus suppression of raw
reads when selection is unresolved. No fixture loads a GPU driver.
Cases 7770–7772 verify the distinct INFO families, clean retries, full inline
response tails, untrusted returned sizes and advanced-INFO-only availability.

Pascal VF curve reads and edits were reported working on GP102 with the
580.196.07 Linux driver after the graphics-unit correction. The reporter also
completed the format-2 Linux capture; its legacy domain graph and advertised
ranges are documented below. Neither VF scaling nor successful INFO reads
establishes advanced write units or independent control support. Do not request
the existing actuating probe or add a guessed write layout.

Last verified: 2026-10-29, source, regression fixtures, complete GP102/Linux
format-2 capture and read-only Windows x64 Blackwell runs of both native
compiler builds. Each native format-2 report contained three client INFO
attempts, four advanced INFO attempts, two GET_CONTROL attempts, 32 measurements
and complete zero/tail words (602911 bytes). The normal mask was accepted; the
all-domain mask returned -1, retained without discarding the successful normal
response. Mixed diagnostic verbs exited 1 without changing the saved report.
Linux and Windows ARM64 are build-verified. Windows Pascal, independent Pascal
advanced writes and their physical effects remain unverified.

### GP102 capture findings (2026-10-29)

[Issue 16's stock capture](https://github.com/aufkrawall/green-curve/issues/16#issuecomment-6505706150)
on GP102/Linux 580.196.07 confirms that the Linux capture runs to completion:
client INFO V1 and normal-mask CONTROL V2 succeed, while the broad CONTROL
mask returns -1. The control response reuses `0x000261A4` with eight entries at
`0x124 + index * 0x304`, whose leading wire types are
`4, 5, 4, 5, 5, 2, 2, 4`. They are typed records, not eight instances of the
modern pinned type `0xF`. Normal tuning therefore rejects this known-version
response locally; that rejection does not establish driver refusal of writes.
All other captured control words are zero at stock apart from the header.

Measurements 15–18 succeed with raw values 2733750, 2632475, 2303525 and
1296000; modern IDs 0–2 return -104. Half of measurement 15 closely matches the
public graphics clock, and half of 17 closely matches the public video clock.
These are correlations from sequential reads, not established mappings or
permission to apply the VF scale to every advanced field. In particular, a
stock all-zero offset cannot prove a setter or voltage-rail interpretation.

The initial `get-info` capture was the client-range interface and could not
supply the advanced domain identities and relationships. The subsequent
[format-2 report](https://github.com/aufkrawall/green-curve/issues/16#issuecomment-6507368184)
accepted all four advanced INFO requests. All four independently decode to the
same nine-domain graph, clock model `0x30` (legacy 3.0) and mask `0x1FF`:

| Entry | Wire type | API/measurement ID | Legacy relationship | Advertised signed delta bounds |
|-------|-----------|--------------------|---------------------|--------------------------------|
| 0 | 4 (master) | 15, GPC2 | Children 1 and 3 (`0xA`) | -400 to +2400, raw units |
| 1 | 5 (slave) | 16, XBAR2 | Master entry 0 | 0 to 0 |
| 2 | 4 (master) | 4, memory | Child 8 (`0x100`) | -1000 to +1000, raw units |
| 3 | 5 (slave) | 17, SYS2 | Master entry 0 | 0 to 0 |
| 4 | 5 (slave) | 18, HUB2 | Master entry 7 | 0 to 0 |
| 5 | 2 (fixed) | 21 | Fixed clock | Not a programmable record |
| 6 | 2 (fixed) | 20 | Fixed clock | Not a programmable record |
| 7 | 4 (master) | 6 | Child 4 (`0x10`) | 0 to 0 |
| 8 | 5 (slave) | 31, PCIe generation | Master entry 2 | 0 to 0 |

For these exact responses, entry base/stride is `0x58/0x4C` in V1,
`0xA4/0xAC` in V2, `0xA8/0x204` in V3 and `0xAC/0x430` in V4. The leading
words carry wire type and API ID. V4's type-specific relationship is at entry
`+0x54`: a master has a 32-bit slave mask; a slave has an 8-bit master index.
V1 uses `+0x48`; V2/V3 use `+0x50`. Programmable records' signed 16-bit lower
and upper delta fields are at `+0x3E/+0x40` in V4 and `+0x3A/+0x3C` in V1-V3.
Fixed records have different field meanings; do not read their fixed frequency
as an offset bound. The master-mask/slave-index model is also described in
[NVIDIA's published clock-domain types](https://github.com/OE4T/linux-tegra-4.9/blob/30a11c940a505f333192ea19935e95a4d9f27e98/nvidia/nvgpu/drivers/gpu/nvgpu/clk/clk_domain.h).
These observed layouts are evidence for this driver response, not a new
production write schema selected only by version or GPU family.

XBAR and SYS advertise no nonzero independent adjustment range and belong to
the GPC master. This is strong evidence against exposing modern independent
offset controls on this sample; it does not prove every possible Pascal driver
path or firmware configuration lacks such a control. A getter returning status
0 or an echoed target offset cannot prove a physical clock change. The graph
has no separate VIDEO API ID 8; entry 4 is HUB, so reusing the modern VIDEO
index would address a different domain. Public video telemetry still succeeds.
Measurement 31 returns PCIe generation 3, not a 3 kHz clock. No MSVDD write
support or voltage-rail identity is established by these reports.

The requested passive evidence is complete. Another unchanged stock capture
would not establish writability. Keep tuning's strict wire-layout validation;
a future write path requires verified type-specific fields, units and physical
effect. Do not use the existing generic actuating probe on these legacy typed
records. This conclusion adds no family gate and does not change unsupported
GPU read/write policy. Raw captures and driver-analysis artifacts remain
outside tracked files.

Format-2 verification: plain build 367 refreshed all 12 packages, with changed
hashes, SHA-256 sidecars and 20 embedded application/service images checked.
Both native Windows x64 compiler builds accepted all four advanced INFO
versions (status 0) and saved complete 602911-byte reports. Conflicting verbs
still exited 1 without rewriting the report. Native regressions and source
gates passed; clang-tidy had no new findings. The subsequent GP102/Linux report
accepted all four advanced INFO reads, confirming that the requested capture
works on this legacy model. Write support is not inferred from INFO success.

SET_CONTROL is a privileged operation: a non-elevated caller gets status
**-137 `NVAPI_INVALID_USER_PRIVILEGE`** before the RM command is dispatched
(GET_CONTROL works unprivileged — verified live). The status decoder names this
code explicitly so a non-elevated off-path tool is not misread as a driver
rejection of the layout.

Linux includes the same audited transaction through
`source/linux_backend_xbar.cpp`; it resolves the IDs through
`libnvidia-api.so.1`, carries XBAR/SYS/VIDEO values in the rollback snapshot,
and publishes them to the daemon/TUI only when the response schema and exact
readback validate. Reset selects optional phases only from domains proven both
readable and writable; an unknown or read-only optional surface does not
prevent core Reset.

PropRels (`GET_INFO 0xE826E4F0`, GET `0xCBFF71D0`, SET `0xEF3D20EA`) is the
separate GPC→XBAR propagation-ratio surface. Green Curve does not currently own
that ratio; confusing it with ClkDomains was the root cause of the first broken
implementation.

The capability probe (`source/gpu_capability_xbar_probe.h`) is one focused
read with NO family gate — availability is version-decided; it also clears the
previous probe's XBAR proof scalars first so selection/driver changes cannot
leave stale values. It performs no ID scanning and no writes.
The service refreshes offsets plus measured clock through
`source/xbar_telemetry.h`, so an out-of-band reset or external tool change is
visible instead of freezing the startup snapshot. Alongside clock, the service
and Linux backend poll active hardware voltage via `NvAPI_GPU_ClientVoltRailsGetStatus`
(`0x465F9BCFu`, version `0x0001004Cu`, `NvApiVoltRailsStatus` rail struct size 76 bytes,
`value_uV` at offset 40) using helper `xbar_measure_voltage()`. The measured voltage is
stored in `xbarMeasuredVoltageUv` and presented on the advanced page (formatted as `x.xxV`
alongside applied offset `%+d mV` on Windows GUI and Linux TUI). GUI capture emits both XBAR
fields when either changes; otherwise a voltage-only delta would preserve
voltage but reset clock (or vice versa). The synchronous manual-apply no-change
and fan-only shortcuts compare both captured fields against the service control
state; omitting that comparison let the orange pending domain reach Apply and then
wrongly report "No changes to apply". Requested XBAR on an unavailable surface
is a reported apply failure, not a silent skip. Explicit service Reset also
restores both fields to stock.

### XBAR profile/ownership contract

XBAR clock and MSVDD are two independently owned scalar fields:

- INI keys are `xbar_offset_khz` and `xbar_msvdd_offset_uv`. Windows parses them
  through `config_profile_xbar_io.h` and rejects out-of-range values rather than
  silently clamping a hand-edited record.
- A supported Windows profile save emits both effective values (owned value if
  present, otherwise current control/live state). On an unsupported surface it
  emits neither key. Legacy slots project an omitted key as zero. Explicit
  scoped records display the current value without acquiring ownership until
  edited; their transitions still clean up fields owned by the previous profile.
- Sparse merging, active-intent ownership comparison, manual no-change/fan-only
  decisions, and named-profile identity all account for both fields.
- Named-profile transitions clean up exactly each previously owned field omitted
  by the next profile; partial declarations preserve the sibling.
- A portable profile carried to a GPU whose selected XBAR surface is unavailable
  has those fields stripped for that apply and cannot become active ownership.
  This keeps XBAR-specific records portable without turning every other
  domain into an XBAR failure.
- Service snapshots distinguish probe availability from fresh clock/MSVDD
  proof with two independent validity bits; failed telemetry keeps last-known
  editor values but clears both proofs. GUI control adoption is independent of
  fan-state presence.

Regression codes 4500–4524 pin the version-keyed transaction: fake-driver
full-block preservation, exact readback, mismatch refusal, decoy-marker
rejection, unknown-version-word refusal (no SET may fire), `-9`
INCOMPATIBLE_STRUCT_VERSION rejection, schema-table lookups, tri-state status,
and absolute field offsets. Transition codes 531, 532, and 4520 pin
cross-profile cleanup/preservation.
`tools/xbar_gates.py` pins the IDs/version, the schema-table design, the
family-blind probe, and forbids reintroducing PropRels or Linux RM IDs or
fixed-offset geometry recomputation. A live RTX 5070 read-only probe succeeded
post-rework with version word `0x000261A4`; pre-Blackwell behavior is
deliberately fail-closed-with-diagnostics until someone reports a real older-
generation response (no such local hardware exists). The privileged SET path is
structurally unit-tested but still needs an end-to-end hardware apply from an
installed rebuilt service.

## Windows `--self-test` (read-only pre-flight)

`source/main_self_test.cpp`, the counterpart of `linux_backend_self_test()`.
Runs in-process, mutates nothing, and needs **no background service** — it
dispatches before the service gate in `entry.cpp` on purpose, because its whole
job is to diagnose a machine where the normal path does not work yet.

It deliberately does **not** call the shared init helper: in the GUI binary that
resolves the VF curve through the service, so on a machine without a healthy
service it reports "VF curve read failed" and says nothing about the driver.
Instead it drives NvAPI directly (`nvapi_init` → `nvapi_enum_gpu` →
`nvapi_read_curve` → `nvapi_read_offsets`), which is also the only way to prove
the private pstates20 entry points resolve — they come back by ordinal, so no
export listing can establish it. Reports the loaded NVAPI module path (decisive
on arm64), elevation (an unelevated run yields `INCONCLUSIVE`, never a verdict
about the hardware), and the full per-domain surface. `FULL` requires NVML,
the VF curve read, the private control read, a writable VF domain, and a full
surface. Exit status is 0 only for `FULL`, 1 for unusable initialization or
enumeration, and 2 for partial, monitor-only, or inconclusive results.

The Linux self-test likewise captures the rollback hardware snapshot before it
prints capability and health, so the reported per-domain state is populated by
the same path used before a mutation.

The separate opt-in `--clk-domain-probe` is write-capable. Its
`GC_CLK_PROBE_ENTRY` / `clk_probe_entry.txt` selector is parsed by
`clk_probe_entry_policy.h` as a complete non-negative decimal entry within the
reported schema's domain count. Malformed or out-of-range text aborts the probe;
it must never inherit `atoi`'s invalid-text-to-zero behavior.

Measured on an RTX 5070 / x64: `Control surface: full`, every domain
`available`, topology `dedicated` — the live no-regression check.

## NVAPI module selection per architecture (`nvapi_module_policy.h`)

NVIDIA names the NVAPI runtime per machine architecture and a Windows-on-Arm
package ships every variant side by side. Verified against RTX Spark
developer-preview driver **616.00** (`Display.Driver\`):

| Image | Machine | Role |
|---|---|---|
| `nvapia64.dll` | ARM64 | the only one a native arm64 process can load |
| `nvapi64.dll` | x64 | emulation copy for x64 apps |
| `nvapi.dll` | x86 | emulation copy for 32-bit apps |
| `nvml.dll` | **ARM64** | native; needs no per-arch handling |
| `nvml_arm64ec.dll` | x64 | ARM64EC/x64 compat copy |

The historical `nvapi64.dll` → `nvapi.dll` order therefore finds only images of
the wrong machine type on arm64 and leaves the backend with **no NVAPI at all**.
The per-arch table fixes it; the x64 order is unchanged and pinned by regression
codes 2180–2188 (which also test the arm64 ordering from an x64 host, since it
is otherwise untestable without the hardware). Loading lives in
`source/nvapi_loader.cpp`.

Every consumer that names "the NvAPI image" takes the same walk,
`nvapi_module_first(arch, accept)` (2026-10-22, code 2189): the loader accepts
"it loaded", the driver-update proof's disk side
(`service_get_nvapi_disk_path()`, `main_service_driver_version.cpp`) accepts
"it is in System32". A fixed `nvapi64.dll` there compared the native ARM64
image's recorded version against the x64 emulation copy, which versions on its
own (and may be absent). `tools/crash_artifacts.py` forbids the fixed name.

The "in-process" version of NvAPI/NVML is read from the **mapped image's**
version resource (`version_resource_policy.h` + `module_version_win32.h`, tests
7180-7188), not via `GetModuleFileNameW` + `GetFileVersionInfoW`: the loader
keeps the load-time path, and once an update has replaced the file there, a
path read reports the new driver for both sides of the comparison. Test 7185-7188
reproduces that with a real image moved away under its mapping and replaced. The
resource directory is walked by hand, bounded by `SizeOfImage`, so the SYSTEM
service gains no FindResource/LoadResource/LockResource/SizeofResource imports
(see [antivirus-heuristics](antivirus-heuristics.md)). Unverified: whether a
real driver update replaces the System32 images in place while the old service
still runs (the diagnostic `driverChanged=` field now tells).

### NvAPI entry-point id scan (settles the arm64 OC surface)

`nvapi_QueryInterface` is NVAPI's only export; every function Green Curve uses
comes back by 32-bit id from an internal dispatch table, so an export listing
cannot say whether the OC surface exists on a given build. `scan_nvapi_entry_point_ids()`
searches each image for those ids as little-endian literals. A specific 4-byte
value occurs by chance about once per 4 GB, so in an ~800 KB image a hit is
~0.02% likely at random; the full set hitting is effectively conclusive.

**Two architectures from the same package are each other's control.** Result on
driver 616.00 — every id, including all four private VF ids, present in the
ARM64 image with counts identical to x64:

| Entry point | arm64 | x64 | x86 |
|---|---|---|---|
| `NvAPI_Initialize` | 3x | 3x | 4x |
| `NvAPI_EnumPhysicalGPUs` | 2x | 2x | 4x |
| `NvAPI_GPU_GetArchInfo` | 2x | 2x | 4x |
| VF `getPstates20` / `getInfo` / `getControl` / `setControl` | 2x | 2x | 4x |

So the private VF-curve OC surface **is built into the arm64 driver**. What
still needs hardware is only whether the driver *honours* a write.

**Scan the `*_impl` images.** `nvapi64.dll` is an ~800 KB shim over a ~6 MB
`nvapi64_impl.dll`, and the dispatch table lives in the latter. An early version
excluded `_impl` on the unverified assumption that it merely duplicated the
shim; that made every id read MISSING in **every** architecture including the
x64 one Green Curve resolves successfully every day. That impossible result is
what identified the filter as the bug rather than the driver — the control pair
is what makes the scan self-checking, and a gate now pins `_impl` coverage.

**Hardware-free driver inspection** lives in `tools/driver_inspect.py`:
`--inspect-aarch64-driver` (Linux ELF, via llvm-nm) and
`--inspect-arm64-windows-driver` (Windows PE, via a built-in export-table
parser). The latter answers the question NVIDIA's RTX Spark developer preview
left open — whether an arm64 GeForce driver ships NVAPI at all. Extract the
setup `.exe` with 7-Zip first. A missing `nvapia64.dll` is decisive; a present
one is necessary but not sufficient, since the private pstates20 entry points
resolve by ordinal through `nvapi_QueryInterface` and cannot be proven without
hardware.

## VF backend dispatch (family → struct layout)

The backend selects at runtime based on detected GPU architecture through the shared `vf_backend_for_architecture()` mapping. Pascal, Turing, Ampere, Lovelace, and Blackwell are treated as tested known families. Only an unrecognized future architecture maps to `g_vfBackendFuture`, where `bestGuessOnly=true`; VF writes remain enabled by policy, but the GUI shows a best-effort warning that the user can disable with `[warnings] hide_unrecognized_gpu_warning=1`.

Windows metadata resilience: `nvapi_read_gpu_metadata()` logs NVAPI architecture and PCI query status, selected backend, and best-guess state. If a known adapter had a successful architecture/backend selection earlier in the same process and a later architecture read fails or maps to unknown while PCI identity still matches, the Windows backend keeps the last known backend for that same PCI adapter. This prevents transient metadata failures from making a known Blackwell/Ada/Ampere GPU appear as "best-effort VF write".

### Linux binding, health, and VF freshness

Linux resolves the NVML device and NvAPI handle as one binding before
publishing VF capability. Multi-GPU matching requires a unique bus/device match
with nonconflicting PCI device/subsystem IDs. Exactly one NVML GPU and one
NvAPI handle may use a logged sole-device fallback when those identifiers do
not conflict, even when their reported bus/slot differs. A null or ambiguous
handle never publishes VF capability. Cross-API device IDs are normalized by
locating NVIDIA vendor ID `10DE` in either 16-bit word (or accepting a 16-bit
device-only form); either NvAPI's documented internal device ID or external PCI
device ID may corroborate NVML. Compatible subsystem full/swapped/partial forms do not
create a false conflict. The backend retains NVML's stable raw representation
instead of replacing it with NvAPI formatting. A real conflict publishes both
raw IDs and whether device or subsystem comparison failed.

NvAPI architecture is queried once per matched handle and the result is
retained. If it is unavailable, `nvmlDeviceGetArchitecture` maps the documented
Pascal, Turing, Ampere, Ada, or Blackwell enum to the existing VF family. The
same exact PCI identity may retain a previously known backend across transient
metadata failure. Unknown future architectures still use the writable
best-effort backend, but family selection alone never authorizes a write.

A Linux VF snapshot is atomic: info, status, and control buffers are read into
temporary storage, their exact statuses and accepted versions are recorded,
and masks/counts, plausible ranges, and ordered voltage topology are validated
before publication. Live frequencies are intentionally not required to be
monotonic because legitimate applied curves can violate that property. Failed
refresh invalidates freshness and cached arrays cease to be authoritative. The
backend performs one immediate read-only re-enumeration/rebind/re-read for the
same PCI GPU; no sleeps or timing assumptions are used.

Typed `ServiceGpuHealth` distinguishes binding, architecture, and individual
VF-read failures. Its available-domain mask gates transactions before the
first write: independent fresh NVML controls may remain available while VF is
degraded, VF or mixed requests fail closed, and full Reset still requires every
domain. Rollback and VF writes require a fresh valid status/control pair.

Current Linux source anchors: `source/linux_backend_discovery.cpp`,
`source/linux_gpu_binding_policy.h`, `source/linux_gpu_selection.h`,
`source/linux_architecture_policy.h`,
`source/linux_vf_validation.h`, `source/linux_backend.cpp`, and
`source/linux_backend_mutation.cpp`. Last verified: 2026-07-16 through pure/
sanitizer coverage, cross-compilation of the native Linux fixture, x64/ARM64
checks, and full build 433; RTX 5080 hardware acceptance remains pending.

## GPU identity and selection

- NVAPI enumeration records up to `MAX_GPU_ADAPTERS` adapters in `GpuAdapterInfo`.
- The GUI selector shows ordinal, name, family, and PCI identity when available. It is placed in the top-right graph header gap, not in the VF edit/grid area.
- NVML device selection prefers PCI identity matching against the selected NVAPI adapter. On multi-GPU systems, if PCI identity is available but does not match any NVML device, the selection fails closed (`refusing ordinal fallback`). Ordinal fallback is only allowed on single-GPU systems or when no PCI identity is available for the selected GPU.
- The device-ID part of that match uses the shared `gpu_pci_nvidia_device_ids_match()` (`gpu_selection_policy.h`, also behind the Linux extractor): bare, packed and reversed spellings of one device match; vendor words alone never do. The former Windows clause compared the low words of packed IDs, the NVIDIA vendor ID on every board, so any two NVIDIA GPUs matched and identity rested on subsystem ID and location alone (fixed 2026-10-27; cases 7610-7613). Each rejected NVML candidate logs `nvml_select_device: NVML index N (device ... bus ...) is not the selected GPU`.
- The selected GPU is carried in `ServiceRequest::targetGpu`; the service reinitializes or rejects if the request target differs from the active hardware target. While an active intent is held, it retargets only to the intent's owner (`gpu_intent_owner_policy.h`; see windows-architecture.md, "Single-owner GPU retarget guard").
- PCI identity predicates (`gpu_adapter_has_same_pci_identity()`, BDF as a strengthening field, base-identity uniqueness, and `gpu_adapter_is_same_write_target()` with its one-adapter ordinal fallback) live in the pure `gpu_adapter_identity.h` since 2026-11-19, executed by `tests/gpu_intent_owner_tests.cpp` (7060-7062).
- Client/service selection agreement (2026-11-19): a Windows full state read names the GPU the client wants, as on Linux; see windows-architecture.md, "Client/service GPU selection agreement". Before, state reads carried no target and `apply_service_snapshot_to_app()` adopted the service's `selectedAdapterIndex`. A selector choice was saved but snapped back to the service's GPU. Config-driven actions then resolved the saved GPU: their stamped Applies were refused as stale, and shared-profile publication bound a slot to a GPU other than the one its values came from.
- Open question (2026-11-19): the fan runtime has no per-tick owner check. After the retarget guard, a drift away from the intent owner remains possible only through re-enumeration after an NvAPI reload, until driver recovery reselects the owner. Nothing here has run on a multi-GPU Windows machine.
- Config persistence stores the selected GPU under `[gpu]` with its stable PCI identity and location role; `selected_index` remains the legacy ordinal (see config-profiles.md and persistence-schema.md).

## VF curve data model

- `VF_NUM_POINTS` = 128 slots; the leading graphics domain may be shorter.
- Each point: `VFCurvePoint { freq_kHz, volt_uV }` in physical kHz and uV.
- Listed (editor) points, since 2026-11-12: every populated point of the
  graphics domain that is either at least `MIN_VISIBLE_VOLT_mV` (700) or
  outside the driver's flat low-voltage floor (`vf_point_listed()` in
  `source/vf_writable_point_policy.h`, used by `rebuild_visible_map()`,
  `is_curve_point_visible_in_gui()`, the profile editor projection and the
  Linux TUI). The floor is a leading run of at least
  `VF_MIN_FLAT_FLOOR_RUN` (4) points with one equal stock base (live minus
  programmed offset); a write there is clamped back to the floor. Writable
  points below 700 mV are therefore editable (a GTX 1080 Ti-shaped Pascal
  table lists all 80 graphics points instead of 55), while floor points at
  or above 700 mV stay listed so existing profiles keep their points (RTX 5070
  points 40..44). Listing grants no write authority: `vf_point_target_status()`
  refuses every fixed floor entry, including those at or above 700 mV. Both
  Apply planners reject explicit targets/anchors there; passive Capture retains
  their observations without creating point intent. Cases 8691-8697 cover
  the planner and actual read-only getter boundaries. Stability: the floor is
  computed once per topology binding
  (`VfFloorBinding`, keyed by membership and voltages, never frequencies) and
  frozen until the topology changes, because the stock ramp start moves with
  temperature (RTX 5070: point 45 warm, 47 cold; both ends lie above 700 mV,
  so that card's list is unchanged at 87). Diagnostics: `vf floor: bound
  ...` once per binding and `vf visibility: visible=N first=ciA last=ciB
  populated=P (was ...)` once per topology change. The voltage half alone
  (`vf_point_visible_in_editor()`, no frequency term since 2026-10-24) is
  still the rule legacy `pointN_visible` flags were written under.
  `VF_PLACEHOLDER_MAX_FREQ_MHz` (500) is only the driver-refused placeholder
  bound, not a listing rule. Trailing lower-voltage clock domains are never
  listed.
- Anchor and explicit-target status (`vf_point_target_status()`): OK, FLOOR
  (refused by name: "inside the driver's flat low-voltage floor"),
  FOREIGN_DOMAIN, UNPOPULATED, INDEX_INVALID. CT-02's pre-write refusal covers
  the last three, the planner the floor.
- Point locking: flatten the curve tail after a chosen voltage anchor
- Global GPU clock offset can optionally exclude low-voltage points (`gpuOffsetExcludeLow70`)
- VF curve apply/save uses sparse user intent: only user-explicit points plus the locked tail are persisted or re-applied. Live NVAPI readback shifts on stock/pre-tail points are diagnostics, not desired curve state.
- Fan-only applies are partial hardware requests. They must merge into the service active desired state and preserve the existing sparse VF intent/masks instead of replacing the active desired state with fan-only data.
- The GUI graph/header display is intent-aware for locked profiles: points at and above the configured lock are drawn/summarized at the requested lock MHz and lock voltage, even if live NVAPI readback has temperature/boost drift in the hidden tail. This is display-only and does not trigger background VF reapply.
- **Drift-free owned-curve baseline (`g_app.appliedCurveMHz[VF_NUM_POINTS]`, build 350):** the single GUI-side source of truth for *owned* VF point MHz. Populated EXCLUSIVELY from intent (the applied / service-active `DesiredSettings`) via `capture_applied_curve_baseline()` (`main_runtime_gpu.cpp`), **never** from live `g_app.curve[]` readback. `0` = point not owned (show live). This extends the intent-aware display to **pre-tail** points, not just the locked tail. It drives: (a) fan-only apply detection in `capture_gui_apply_settings` (editor vs baseline, so expected boost drift on a pre-tail point can't reclassify a fan-only change as a curve edit → no spurious full reset-and-reapply mid-game); (b) `populate_edits()` owned-point display (so the graph/edit fields and any later save show intent, not drift — voltage/mV is immutable so still read live). Set on client apply success (only when `!fanOnlyApply`, so fan-only never drops the curve the service still holds), service active-desired adoption (`apply_service_desired_to_gui`), and startup; cleared on Reset (`reset_curve`). Guarded by `F-DRIFT-1` source checks in `build.py`. Intent-isolation only — it does NOT write the GPU to counteract drift, and as of 0.18 nothing does (the continuous drift monitor was removed — see "NO continuous VF drift correction" below).

## Live VF GPU-offset detection under external flattens (2026-11-19)

Source anchors: `source/vf_flat_tail_recognition.h`
(`vf_recognize_programmed_flat_tail()`), `source/vf_live_offset_policy.h`
(`vf_offset_detection_tail_start()`, `vf_uniform_curve_offset_khz()`,
`vf_detect_live_selective_gpu_offset()`,
`vf_live_selective_gpu_offset_matches_shape()`), `source/main_gpu_state.cpp`,
`source/gpu_backend.cpp`, `source/gui_observed_lock_policy.h`,
`tests/vf_live_offset_tests.cpp` (`12450-12474`), `tools/ui_gates.py`
(`check_live_offset_excludes_programmed_flat_tail()`).

- **Invariant:** live selective and uniform GPU-offset detection must exclude
  both Green Curve's own lock tail (`ownedLockCi`) and any live **programmed**
  flat tail (`vf_recognize_programmed_flat_tail()`, where at least one tail
  point after the anchor carries a different offset from the anchor).
- **Why:** an external curve editor flattens a tail by writing a large constant
  negative delta (for example `-1927` MHz or `-2045` MHz) to every tail point
  and relying on the driver's monotonic clamp. Because the service deliberately
  leaves `g_app.lockedCi == -1` for unowned external flattens
  (`gpu_lock_ownership_policy.h`), skipping only `ci >= g_app.lockedCi` exposed
  the tail to both detectors: selective detection reported that negative delta
  with `exclude = anchorCi`, and uniform detection reported it whenever the tail
  covered at least half of populated points.
- **Stock flat tops & owned locks:** stock level tops (all zero or one uniform /
  selective offset across the top) fail the differing-tail-offset predicate and
  are never excluded. When `ownedLockCi >= 0`, `vf_offset_detection_tail_start()`
  keeps `ownedLockCi` unless an external flatten programmed differing offsets
  before `ownedLockCi`.
- **Diagnostics:** `detect_live_selective_gpu_offset_state()` logs
  `tail=ci<N>(owned|observed|none,plateau=<MHz>)` via `debug_log_on_change()`,
  `uniform_curve_offset_khz()` logs observed-tail exclusions on change, and
  `describe_live_gpu_offset_state()` prints the actual detected exclude count
  instead of a hardcoded `70`.

## Curve feasibility planner (2026-11-12)

Source anchors: `source/curve_feasibility_plan.h`,
`source/curve_feasibility_message.h`, `source/gpu_backend_apply_lock_pretail.h`
(Windows adapter), `source/linux_backend_curve_plan.h` (Linux adapter),
`source/vf_offset_range_runtime.h` (`vf_offset_range_current_with_source()`),
`tests/curve_plan_tests.cpp` (7800-7899), `tools/apply_ceiling_gates.py`.

- **One pure planner for every curve request.** `curve_plan_evaluate()`
  takes a coherent curve observation (frequencies plus programmed offsets
  from the same read), the frozen floor topology, an evidence class, the
  offset range with its source, the resolved lock mode and tail strategy,
  and the request. It returns a disposition (REPRESENTABLE, REFUSED,
  NEEDS_FRESH_BASELINE, UNAVAILABLE) and up to `CURVE_PLAN_MAX_ISSUES` (8)
  structured issues, each with first, worst and affected count. Reasons:
  prefix above plateau, anchor above/below range, tail unreachable, point out
  of range, missing point, foreign domain, floor point, flatten unsupported.
  It replaced the bare pre-tail check, whose provenance modes
  (`apply_lock_pretail_policy.h`: STORED, LIVE_BASE, AGREEMENT) it keeps.
- **Evidence decides what is proven.** UNSHAPED_LIVE (every graphics offset
  zero and the scalar known to be zero) and TRANSACTION_BASELINE (the
  post-reset readback inside the apply) prove baseline-derived failures;
  LIVE_SHAPED_ESTIMATE makes them conditional. STOCK_ESTIMATE (2026-12-08,
  GUI only: the stock-base estimate of a shaped curve with zero offsets,
  `curve_plan_estimate.h`) proves nothing either; it feeds only the GUI's
  estimate offer (see "Stock-drift headroom"). Hard offset-range bounds
  (`ANCHOR_ABOVE_RANGE`, `ANCHOR_BELOW_RANGE`, `POINT_OUT_OF_RANGE`, and
  `TAIL_ABSOLUTE_TARGET`) are proven whenever the baseline is trusted (updated
  2026-11-19: the one-bin `beyondBin` gate applies only to frequency-vs-plateau
  comparisons whose written offsets stay in range — non-absolute
  `PREFIX_ABOVE_PLATEAU` and uniform-min FLATTEN `TAIL_UNREACHABLE` — because
  the target builders refuse any out-of-range offset strictly before writing to
  the driver). Unowned prefix points under a shaped outgoing curve remain
  conditional; the post-reset backstop decides.
- **Every populated graphics point counts**, listed or not: the prefix scan
  covers hidden sub-700 mV points (message: "Points below 700 mV are listed
  at the start of the curve."). Per-point prefix values come from
  `curve_plan_prefix_point_target()`.
- **Tail strategies.** Windows FLATTEN writes the tail at a uniform minimum
  offset and relies on the driver's monotonic rule (unreachable when
  `base + depth > plateau`; `tailLowerBound` reports the lowest plateau that
  tail allows; `depth` is the range minimum, or the measured driver limit
  when one is known for the GPU, `CurvePlanInput.tailFloorKHz`, see
  "Measured flatten-tail depth" below); Windows HARD checks the anchor only;
  Linux HARD checks each tail point's absolute target. Windows checks the
  prefix for HARD locks too, Linux does not.
- **Clock window (2026-12-08).** Every plan with a usable lock also returns
  the window at the anchor (`curve_plan_set_window()`: `windowLowHz` ..
  `windowHighHz`, `pinFits`): base + range max on top; below, the anchor's
  own range, raised for a uniform FLATTEN to the tail bound and for an
  absolute tail to every tail point's range. `windowLowShown` is false when
  the low end is only the range model of an unmeasured tail (it is shown when
  the depth is measured or this very plan refuses the tail), so no message
  presents an unverified lower bound. The window the user is shown and
  offered is the hold window (`curve_plan_hold_window()`), 15 MHz inside
  each limit; see "Stock-drift headroom" below.
- **Windows integration.** `apply_curve_plan_anchor_is_writable()` (CT-02)
  and `apply_curve_plan_precheck_before_writes()` run before
  `ApplyClockCeilingGuard` and the reset (reset requests only; fresh
  `nvapi_read_curve()` + `nvapi_read_offsets()`; a failed read defers to the
  backstop). The backstop (`apply_curve_plan_backstop()`) runs over the
  apply's own originals; after a reset a refusal returns through
  `apply_recover_clock_failure()`. The shared input builders
  (`apply_curve_plan_pre_write_route()`, `apply_curve_plan_pre_write_input()`)
  are the only way to plan a request before writes; the GUI's "Prepare
  compatible curve" (windows-ui-layout.md) uses them over the mirrored state.
- **Linux integration.** `linux_backend_curve_plan()` runs in
  `linux_backend_apply()` after the curve build and before
  `linux_execute_transaction()`; a refusal returns an empty mutation result
  with the message. Linux still has no post-reset backstop (the plan
  equivalent of `apply_recover_clock_failure()` run after a refusal that
  follows a reset); Linux baseline and post-write verification parity landed
  2026-11-12 (below) and is a separate question from the backstop.
- **Messages lead with physical values** ("%u MHz at %u mV requires a %+d MHz
  point adjustment. The current permitted maximum is ... (driver graphics
  offset range)"), always name the range source (NVML graphics range, P-state
  range, the application's +/-1000 MHz fallback, or "measured driver limit"),
  end anchor and tail refusals with the window sentence
  (`curve_plan_append_window()`: "At 825 mV a flat tail holds from 2197 to
  2494 MHz (15 MHz inside its 2182..2509 MHz limits, for temperature
  drift)", "... holds up to Y MHz (15 MHz below its Z MHz limit, ...)",
  "... fits only from X to Y MHz, too
  narrow to hold when the stock clock drifts with temperature", or "No flat
  tail is possible at 800 mV (it needs at least X MHz, 800 mV reaches at most
  Y MHz)"; raw limits: low end rounded up, high end floored; the hold window
  adds the headroom to those), name the pin when it would hold the clock the flatten cannot
  ("Pin (hard lock) can hold ..."), append exact Hz when a sub-MHz range
  overrun rounds to the same integer MHz as the limit (never for a uniform
  tail, whose "target" is an estimate), and append "Nothing was changed." only
  when no setter ran. The uniform-tail sentence leads with the worst point,
  the one that decides the bound, not the first point that missed. If `apply_build_curve_targets()`
  still rejects a point after pre-write planning (e.g. a non-reset delta apply
  or after a separate NVML scalar refreshed the live curve),
  `CurveTargetBuildFailure` + `apply_format_curve_target_build_failure()` /
  `curve_plan_format_target_failure()` format the same physical wording instead
  of falling back to the generic range error; Windows authoring and Linux
  target-build refusals also format the planner's lead issue when available.
  Diagnostics: one `curve-plan: phase=... disposition=... evidence=...` line
  plus one `curve-plan: issue=...` line per issue, plus `curve target refused:
  ci=... anchor=... target=... base=... offset=... range=...`.
- **Live flatten detection** (`vf_recognize_flat_tail()` in
  `source/vf_flat_tail_recognition.h`, used by
  `detect_locked_tail_from_curve()`, gated together with `should_auto_detect_locked_tail_from_live_curve()` by `gpu_live_lock_ownership_proven()` in `source/gpu_lock_ownership_policy.h`): candidates in ascending index over
  listed non-floor points; the first whose whole populated tail is flat wins
  (exact kHz with at least 1 tail point, or within 1 MHz with at least 3,
  plateau = rounded mean). The former exact-first pass over >= 700 mV points
  anchored a Pascal external flatten at point 67 (1125 mV) instead of its
  true start below 700 mV. Only Green Curve-owned locks (`service` or `client`) refine `preferredCi`; unowned live flat tails log `ownership=external` once and are ignored (`locked*`/`appliedLock*`), while active owned locks keep `"live lock detection suppressed; preserving intent"`. Diagnostic: `lock detect: ...`.
  Detection never CLEARS markers it does not own either, so whoever drops the
  owning intent must clear the markers itself: a successful service Apply
  without a lock and a Reset whose lock domain verified and released both call
  `service_clear_lock_markers()` (`source/service_reset_lock_policy.h`), and the
  service snapshot reports the markers whenever no active desired lock is in
  force (`service_snapshot_lock_projection()`). Reset keeps the markers while a
  clock restriction is retained, because a retried Reset reads them to know one
  may still be active. Diagnostics: `service_reset_all: lock markers ...` and
  `populate_service_snapshot: reporting lock markers without active desired lock`.
- **Passive pin/limit getters (inventory).** Both backends
  resolve the same read-only NVML clock/limit set:
  `nvmlDeviceGetClock` (only `NVML_CLOCK_ID_CURRENT` is used),
  `nvmlDeviceGetMaxClockInfo`, `nvmlDeviceGetPerformanceState`,
  `nvmlDeviceGetGpcClkVfOffset` / `...MinMaxVfOffset`,
  `nvmlDeviceGetMemClkVfOffset` / `...MinMaxVfOffset`,
  `nvmlDeviceGetClockOffsets`, and the power-limit getters. NvAPI adds
  `NvAPI_GPU_GetAllClockFrequencies` and the VF table reads. None of them
  reports an active locked-clock range or a per-point pin, so a pin can only
  ever be a reviewed proposal, never inferred from current clocks; the NVML
  locked-clock setters are Volta and newer, so a Pascal "pin" is not an NVML
  locked clock. Per-family availability of the getters is unverified.
- **Shared verification tolerance (2026-11-12).** `displayed_curve_mhz()` and
  `curve_point_verify_tolerance_mhz()` (`source/main_runtime_gpu.cpp`) now
  delegate to pure, platform-neutral functions in
  `source/curve_point_verify_policy.h`
  (`curve_display_mhz_from_khz()`, `curve_point_verify_tolerance_mhz_over()`,
  `curve_point_absolute_target_verified_over()`): half the distance to the
  nearest distinct neighbor's displayed MHz, clamped to [1, 8]. Linux's post-
  write curve verification (linux-scaffold.md, "Linux VF baseline reset and
  curve/plateau verification parity") calls the same functions over
  `LinuxGpuState::curve`, so the two platforms cannot drift onto different
  tolerance rules for the same quantization. Pure extraction; no Windows
  behavior change.

Open questions / stale-risk:
- Floor stability is reasoned from the RTX 5070 fixture; hardware
  confirmation that the bound floor never moves under load is pending.
- Blackwell points between the floor and 700 mV are listed as writable; a
  hardware write test there is pending.
- No fake-driver harness drives the real Windows or Linux apply; zero-setter
  refusal is proven by pure tests plus the order gates.
- Pascal (issue 17) evidence is pending: the synthetic fixture follows the
  report's numbers, not a capture.

## Measured flatten-tail depth (2026-12-08)

Source anchors: `source/vf_tail_floor_policy.h` (measurement, record, config
value), `source/vf_tail_floor_runtime.h` (Windows lifetime,
`[vf_tail_floor] record=`, `vf_tail_floor_plan_khz()`),
`source/gpu_record_store_policy.h` (which file holds it),
`source/gpu_backend_apply_tail_floor.h` (`apply_tail_floor_after_flatten()`),
`source/service_vf_tail_floor.h` (protocol v41 record),
`source/curve_plan_suggestion.h` (offers and the per-point hover window),
`source/curve_target_mismatch_message.h`, `tests/vf_tail_floor_tests.cpp`
(14630-14689).

- **Observation.** RTX 5070, driver graphics range -1000..+1000 MHz, VF range
  widened to -2500 MHz: a FLATTEN at 800 mV / 1162 MHz (the stock clock there)
  wrote -2500 MHz on every tail point; the driver read -2500 MHz back, but each
  point landed exactly 1005 MHz below stock (875 mV 2205 -> 1200, 920 mV
  2452 -> 1447, 1240 mV 3187 -> 2182 MHz). The tail could not drop below
  ~2182 MHz, while 800 mV reaches at most 2162 MHz: no flat tail at 800 mV
  can work at any clock. The planner had judged the tail with -2500 MHz
  (`tailLowerBound` 687 MHz), called it representable, and the apply wrote,
  failed verification and recovered. Pascal GP102 honoured the full
  -2500 MHz (2026-11-23), so the depth is measured, not assumed per family.
- **Measurement** (`vf_tail_floor_measure()`): after a FLATTEN that did not
  verify, over an unshifted post-reset stock baseline (`resetOcBeforeApply &&
  !wroteIncomingGpuScalar`; a dedicated scalar GPU offset shifts
  `originalCurveFreqkHz` so measurement and stock mismatch labeling both skip
  it); only tail points that carry exactly the written offset and did not
  collapse onto the plateau count; at least 3 samples; the depth is their
  median `live - stock`; it is a driver limit when 30 MHz or more shallower
  than the written offset. A delta apply (no reset) measures nothing.
- **Record** (`VfTailFloor`): keyed by VF topology
  (`vf_floor_topology_key(..., 0)`) and the mapped NvAPI image version; a
  different GPU or driver build never inherits it. A later measurement on the
  same GPU and driver clears it only when the written negative depth actually
  took effect (`effectiveMinKHz < 0` and within slack of `writtenKHz`); a
  non-negative median never wipes a stored limit. Persistence and protocol
  v41 share the same written-depth (`VF_TAIL_FLOOR_MIN_WRITTEN_KHZ`) and
  sample-count (`VF_TAIL_FLOOR_MAX_SAMPLES`) bounds, and config parsing
  rejects all ASCII whitespace. Persisted as one INI value, in the
  service's own `gpu-records.ini` since 2026-12-24 (a value an earlier build kept
  in the user's `config.ini` is read once; see
  [windows-architecture.md](windows-architecture.md)), loaded once per store
  path: at service startup, on pipe requests, or by the first
  plan (Apply). The snapshot and the hover text read memory only
  (`vf_tail_floor_current_khz()`), never the file.
- **Use.** `apply_curve_plan_input()` sets `tailFloorKHz`, so the pre-write
  precheck, the post-reset backstop and the GUI draft check refuse an
  unreachable flatten before any write. The failed apply that learned the
  depth re-plans over the same baseline and replaces the per-point mismatch
  with the planner message. Writes are unchanged: the tail is still written
  at the range minimum (the measured depth is never written).
- **Protocol v41.** The service publishes the depth only while it applies to
  its GPU; the GUI adopts it (`vf_tail_floor_adopt_from_service()`) and never
  reads the file itself, so both judge drafts with one depth.
- **Fallback mismatch text** (`curve_target_mismatch_format()`): judged
  against the post-reset stock (`apply_verify_curve_targets(...,
  stockBaseKHz)`), in MHz; says when the driver applied less than the
  programmed offset. Without a baseline it says "base", never "stock". The
  old text derived the base as live minus programmed offset, which on the
  case above claimed a 3700 MHz base and a -2538 MHz need in kHz.
- **Invariants:** the measured depth is never deeper than the range
  (`vf_tail_floor_effective_khz()`); it only affects the uniform FLATTEN tail
  bound (anchor, prefix, explicit points and HARD pins keep the range); an
  unmeasured tail bound is never shown to the user as a limit.
- **Diagnostics:** `tail floor: measured=... limited=... samples=...
  effective=... spread=... reached=...`, `tail floor: measurement
  learned|cleared|unchanged`, `tail floor: loaded|learned|adopted from service
  ...`, `tail floor: config lock unavailable while loading; will retry`,
  `curve-plan: ... tailFloor=... measured=... window=[model:]X..Y MHz
  hold=[none:|narrow:]X..Y MHz edge=high|low|none pinFits=... pinHolds=...`,
  `curve-window: phase=gui-draft|gui-estimate|gui-post-refusal|gui-post-refusal-estimate ...` (`edge=...` for the edge offer),
  `curve target mismatch: ci=... stockKnown=... liveMinusProgrammed=...`,
  `lock tooltip: ci=... flattenLow=... high=...`.
- **Startup and pipe loading invariant (2026-12-08).** The service calls
  `vf_tail_floor_load_if_needed()` both in `service_resolve_active_user_paths_for_startup()`
  and unconditionally on pipe requests (`main_service_pipe.cpp`, never gated
  on `userPathsChanged`, which stays false once startup cached the session
  paths). `vf_tail_floor_should_load_from_config()` keeps steady-state pipe
  calls at zero I/O via a per-path `strcmp` fast path, with `configPath`,
  `s_vfTailFloorLoadedFrom`, and `g_app.vfTailFloor` synchronized under
  `g_appLock` across loads, planner reads (`vf_tail_floor_plan_khz()`), and
  measurement updates (`vf_tail_floor_record_measurement()`), while
  the file I/O runs strictly outside `g_appLock` and re-checks
  `vf_tail_floor_should_load_from_config()` on re-lock so a stale disk read
  cannot clobber a concurrently learned floor. Tests `14800-14804`,
  `14816-14819`; pinned in `tools/ui_gates.py`.
- **Open questions / stale-risk:** the depth is reasoned to be the driver's
  per-point offset clamp at the scalar range minimum (-1000 MHz plus one
  7.5 MHz bin); whether it also holds for points outside a flatten tail is
  unverified, so explicit points and anchors still use the range. Linux does
  not measure or use the depth yet (its daemon publishes an all-zero v41
  record); only the shared messages changed there. Hardware confirmation of
  the end-to-end path (learn, refuse before writes, GUI offer) is pending.

## Stock-drift headroom (2026-12-08)

Source anchors: `source/vf_stock_drift_policy.h` (`VF_STOCK_DRIFT_MARGIN_KHZ`),
`curve_plan_hold_window()` / `curve_plan_lock_edge()` in
`source/curve_feasibility_message.h`, `CurvePlanResult.pinHolds`
(`curve_plan_set_window()`), `curve_plan_edge_offer()` /
`curve_plan_format_edge_message()` / `curve_anchor_window_describe()` in
`source/curve_plan_suggestion.h`, `gui_curve_edge_intercept()` in
`source/ui_curve_prepare.cpp`, `tests/vf_tail_floor_tests.cpp` (14740-14779);
point limits: `CurvePlanPointLimit` (`curve_feasibility_plan.h`),
`curve_plan_point_hold_mhz()` / `curve_plan_append_point_list()` /
`curve_plan_describe_further_issue()` (`curve_feasibility_message.h`),
`curve_plan_suggest_point_fixes()` / `curve_plan_suggestion_replan()`
(`curve_plan_suggestion.h`); estimate offers: `source/curve_plan_estimate.h`,
`curve_plan_estimate_clear_miss()`, `gui_curve_estimate_intercept()`,
`tests/curve_plan_estimate_tests.cpp` (14780-14797).

- **Observation.** RTX 5070: the window offer moved a 2600 MHz flat tail at
  825 mV to the window top, 2507 MHz (post-reset stock 1507 + the +1000 MHz
  maximum). The driver read +1000 MHz back on the anchor, but the point
  landed at 2497 MHz: its stock clock had fallen to 1497 MHz during the Apply
  (the GPU had dropped to its idle memory clock), the correction loop wanted
  +1010 MHz and was clamped, and verification (8 MHz tolerance) undid the
  Apply. The same point read 1509.666 and 1507 MHz on idle reads; 925 mV flat
  tails alternate between 2947 and 2962 MHz.
- **Rule.** Every window limit is a stock clock plus an offset limit, so it
  moves with that stock clock. What the user is shown and offered keeps
  15 MHz inside each limit: the refusal sentence, the "Adjust Lock" clock
  offer (top - 15 and bottom + 15, never a limit), the Pin offer
  (`pinHolds`: anchor adjustment within `[min + 15, max - 15]` MHz) and the
  hover text. A window narrower than that gets no clock offer ("fits only
  ..., too narrow"). "No flat tail is possible" is still judged on the raw
  limits.
- **Edge offer.** The planner's verdict is unchanged: a lock inside the raw
  window is representable. On manual Apply, a lock within the headroom of a
  limit (`curve_plan_lock_edge()`; in a too-narrow window the nearer limit)
  gets an "Adjust Lock" dialog: Yes sets the nearest clock with headroom, No
  applies as asked, Cancel stops; with no such clock it only asks whether to
  apply anyway. Only over exact stock evidence (unshaped live or the
  transaction baseline): a shaped curve's base is an estimate whose error
  can exceed 15 MHz, so it never warns there.
- **Post-write text.** A point that carries a range limit and missed a
  target the post-reset stock said was inside the range gets "... reached
  only 2497 MHz instead of 2507 MHz: it already carries the +1000 MHz
  maximum, and its stock clock fell from 1507 to 1497 MHz during the Apply
  (it drifts with temperature). At most 2482 MHz holds there" (the stock the
  driver used is live - programmed, exact when the whole offset applied);
  the mirror case at the minimum says "rose" and "At least".
- **Typed points beyond the range.** The aggregate POINT_OUT_OF_RANGE issue
  keeps only the first and worst point, so the planner also records every
  such point (`CurvePlanResult.pointLimits`, first 8, the rest counted in
  `pointLimitOmitted`; `curve-plan: point-limit ci=... reach=... hold=...`
  log lines). Each holds at base + crossed bound -/+ 15 MHz
  (`curve_plan_point_hold_mhz()`). Observed RTX 5070 case: a 2600 MHz flat
  tail at 820 mV with 2540/2570 MHz typed at 810/815 mV (logged stock 1245
  and 1425 MHz at 810 and 820 mV; the test assumes 1335 at 815) said only
  "1 further constraint also fails" and offered nothing; now "... Also, 2540 MHz
  at 810 mV (at most 2230 MHz holds) and 2570 MHz at 815 mV (at most
  2320 MHz holds) exceed the +1000 MHz maximum." A global GPU offset (and
  "exclude first N") does not move these limits: typed points and the lock
  are absolute targets judged against their own stock clock; only untyped
  points carry the offset, which the offset field itself keeps in range.
- **Further issues in the message.** `curve_plan_format_message()` now
  describes every further proven issue after the lead (a second lock-own
  issue only repeats the window and is counted), each only while it fits
  `outSize - CURVE_PLAN_MESSAGE_CALLER_RESERVE` (128 bytes kept for the
  longest recovery sentence the service appends to its 512-byte result);
  what does not fit is counted as before ("N further constraints also
  fail"), so the outcome sentence is never cut off.
- **Offers over a stock estimate.** On a curve that carries offsets the GUI
  plans over its stock-base estimate (`VfStockBaseEstimate`, which now marks
  `guessed[]` points interpolated without the aligned snapshot). The plan's
  evidence `STOCK_ESTIMATE` proves nothing; `curve_plan_hold_margin_mhz()`
  adds `VF_STOCK_ESTIMATE_MARGIN_KHZ` (30 MHz, about the estimate's own
  15 MHz cache tolerance plus alignment) to the drift headroom, so window,
  point, hover and `pinHolds` clocks keep 45 MHz and the text says
  "estimated"; `curve_plan_suggest_fix()` offers only when every issue is a
  lock or point issue missing its estimated limit by more than 30 MHz
  (`curve_plan_estimate_clear_miss()`), offering Pin only when no flat-tail
  clock holds at that voltage (and there are no point fixes), keeping the
  3-button Yes/No/Cancel dialog (`14805-14809`). Not used without a usable
  estimate (a guessed graphics base, a separate graphics clock offset or no
  estimate). The service's exact post-reset check is unchanged.
- **Invariants:** the headroom never refuses a request and never changes a
  write; it only shapes what is shown and offered. Pure and shared with
  Linux (whose daemon has no GUI offer).
- **Open questions / stale-risk:** 15 MHz is one observed bin; a GPU that
  drifts more between the reset read and verification could still miss
  inside the hold window (the failure text then names the drift). Whether
  the idle memory-clock drop alone moves the curve is unverified.

## Apply pipeline

**2026-09-16 qualification:** the three holes this note used to warn about --
failures releasing the ceiling before the curve was proved safe, a refused batch
reporting success, and unpinned UV transitions being uncovered -- are fixed
(CT-02, CT-03, CT-05). What is still true is the broader caveat: the fixes are
proved against pure policies and source-text gates, and **no test executes the
real apply orchestration**, so the emitted call sequence and its partial-write
behaviour are unverified. See the current
[clock transition audit](clock-transition-audit.md) before generalizing either
the historical hardware acceptance below or the new deterministic coverage.

- `source/gpu_backend.cpp`: GUI/service dispatch, client fast path, and top-level apply wrapper
- `source/gpu_backend_apply.cpp`: service-side apply pipeline, including phase logging, VF curve application, rollback, and result reporting
- `source/gpu_backend_apply_ceiling.h`: the F-APPLY-CEILING transition clamp (`ApplyClockCeilingGuard`) and the peak-curve diagnostic
- `source/apply_clock_ceiling_policy.h`: the pure, cross-platform ceiling decision
- `source/main_fan_runtime.cpp`: fan apply helpers now used by the backend apply path
- `source/main_gpu_front.cpp`: rollback-to-safe-defaults helper for partial apply recovery

The apply flow still proceeds in phases:

1. Build sparse `DesiredSettings` from GUI state or profile
2. Validate fan curve if fan mode is curve
3. **Arm the transition clock ceiling** (F-APPLY-CEILING, below) before any
   clock-affecting write, whenever this apply could put the GPU above what it
   is already entitled to run. When protection is REQUIRED and cannot be
   installed, the apply refuses here with nothing written.
4. For GUI OC/UV/power applies, reset the OC baseline first when `resetOcBeforeApply` is set.
   **Critical ordering** (GPU offset first prevents TDR from tail-point frequency spike):
   - GPU clock offset (reset first — removes global boost before VF curve is touched)
   - Memory offset is retained until its direct incoming-target write
   - Power limit — **the target this apply will END at**, not the board default,
     and only when the request owns power, the board has a power control
     surface, and the board is not already at that target
     (`power_reset_before_apply_target_pct()` +
     `power_reset_before_apply_required()`); see the power-target section
   - VF curve offsets (reset last — tail points snap to factory base without dangerous boost)
5. Apply in phases (each logged via `set_last_apply_phase`):
   - GPU clock offset
   - Memory clock offset
   - VF curve points
   - Lock (NVML hard pin, or the locked-clock release that also hands over the
     transition clamp)
   - Power limit (skipped as already-satisfied when the reset phase wrote it)
   - Fan settings when included
6. Report per-phase success/failure with details

### Verified VF writer judges only a fresh table (2026-11-19)

Source anchors: `source/gpu_backend_curve_write.h`
(`apply_curve_offsets_verified()`, `nvapi_read_control_table()`, split out of
`main_runtime_gpu.cpp` at the same amalgamation position),
`source/vf_control_offsets_decode.h` (the one control-table decoder, also used
by `nvapi_read_offsets()`), `tests/windows_vf_verified_write_tests.cpp`
(12350-12366, the production writer against a fake control table).

- **Invariant:** convergence is judged only against a control table read
  inside the call. The writer decodes its entry table into
  `g_app.freqOffsets`/`freqOffsetsHz`/`vfOffsetsHzValid` before any check. If
  that changes a targeted point it logs
  `apply_curve_offsets_verified: entry readback replaced N stale cached offset(s) (first ci=... cached=... live=...)`
  once and re-reads the curve even when nothing is written, so the caller never
  holds a curve that disagrees with its offsets.
- **Failure it closes:** the batch loop compared targets with a fresh table, but
  the per-point fallback compared them with the cached snapshot. After another
  tool reset the GPU, the fresh table already matched the Reset's zero
  targets, so the batch wrote and read nothing, and every point the stale
  cache disagreed with (51 points of an external flatten on a 5070) took a
  ~1 s single-point write. The 52 s Reset outlasted the GUI's 20 s response
  deadline and the outcome query that follows it; the GUI reported "outcome
  is unknown after transport timeout" while the service went on to succeed.
- **Linux parity:** `linux_backend_vf_write.h` returns success straight from
  the fresh table when nothing needs writing and never consulted the cache,
  so it never had the stall. Its cache is not refreshed by a no-op call
  (low-impact parity gap, callers re-read afterwards).
- **Open / stale-risk:** Reset and rollback still pass an unbounded fallback
  deadline (see the 2026-09-23 budget note in
  [clock-transition-audit.md](clock-transition-audit.md)). A board whose batch
  write genuinely fails for many points still costs ~1 s per point and can
  outlast the client deadline; only the stale-cache trigger is gone.
- **Reset's scalar domains read live too:** `service_reset_all()` used to
  decide memory offset and power target from the last snapshot, so a memory
  offset another tool raised after it survived a Reset that reported success.
  It now re-reads NVML offsets, Pstates20 (the live memory derivation, since
  another tool's memory offset can leave the NVML getter at 0), the power
  target and, with a valid probe, the ClkDomains XBAR/SYS/VIDEO values, and
  decides through `reset_scalar_domain_needs_write()`
  (`source/reset_live_readback_policy.h`): an uncertain earlier write is
  always repeated, otherwise the live value decides and the snapshot answers
  only when the live read failed (a failed power read publishes the board
  default, which must not read as "already at stock"). One line,
  `service_reset_all: scalar readback memory=live|cached|uncertain ...`,
  records each decision. Coverage 12380-12385 plus readback gates.

### F-APPLY-CEILING: the transition clock ceiling

**Invariant:** an Apply never raises the VF curve, and never lets a
reset-to-stock raise it, while the GPU is uncapped. Enforced since 2026-09-16;
see [clock-transition-audit.md](clock-transition-audit.md) for the eight
control-flow holes that used to break it and what remains unverified (no
hardware acceptance, no test executes the real apply orchestration).

**Source anchors:** `source/apply_clock_ceiling_policy.h` (the shared decision
and the measured incident), `source/gpu_backend_apply_ceiling.h` (Windows
guard), `source/linux_apply_ceiling.h` + `LINUX_MUTATION_LOCK_CEILING` in
`source/linux_transaction.h` (Linux),
`source/vf_offset_range_policy.h` (the single offset range the tail floor and
the batch refusal both read), `tools/apply_ceiling_gates.py`, regression tests
5200–5243 and 5400–5472.

The lock used to be the LAST clock write of an apply on both platforms. A
profile switch from an unpinned profile (FLATTEN holds its ceiling with the VF
tail floor, so `nvml_reset_gpu_locked_clocks` has already run) to a pinned one
therefore: dropped the old ceiling in reset-to-stock, settled 1 s at stock, wrote
the new curve with the full boost offset applied to every tail point — HARD mode
does not floor the tail, only FLATTEN does — and pinned the clock over a second
later. Measured 2026-09-13 under game load: tail readback 2947…3637 MHz for
1.21 s with nothing capping it, then `nvlddmkm` event 153. The full timeline,
and the HARD → HARD control case in the same log that did *not* crash, are in
the `llm-wiki/log/` archives.

An NVML locked-clock ceiling is armed before the first clock-affecting write:

- **When.** Not "the request named a lock" — that misses the case where the
  danger comes from what is being LEFT. Protection is required when the request
  names a lock target, OR when a reset-to-stock will remove something holding
  the outgoing state down (a FLATTEN tail floor, a negative offset, an old
  pin). A purely positive outgoing offset needs nothing: the reset only lowers.
- **What value.** The LOWER of the two applicable entitlements. Outgoing is its
  pin if it had a HARD one, otherwise its live curve peak — never a pinned
  profile's curve peak, whose tail is deliberately raw and high (3637 MHz in
  the incident) and would cap nothing. Incoming is its requested lock target.
  `min(old, new)` violates neither intent and is what makes a low-pin →
  high-pin switch safe: the old pin holds until the new curve verifies.
- **Ceiling, not pin.** `SetGpuLockedClocks(0, ceiling)` caps without forcing
  the clock up at idle (what `nvidia-smi --lock-gpu-clocks=0,N` asks for). The
  `(ceiling, ceiling)` fallback adds a FLOOR, so it is used only when the
  request names its own lock; a clamp derived purely from the outgoing state
  uses the open-ended form or refuses.
- **Required ≠ available.** `required && !arm` refuses the transition before any
  mutation, naming the ceiling and the missing capability. It does NOT disable
  the write surface: fan, memory, power and every non-raising request still
  work, which is how unsupported and unprobeable GPUs keep working by default.
- **HARD** re-asserts the requested pin at the end — but only once the curve has
  verified, since the requested pin may be above the transition bound.
- **FLATTEN / unpinned** release at the existing `nvml_reset_gpu_locked_clocks`
  call, again only once the curve verified (`curveRequestOk || !curveTouched`).
  A failed curve retains the clamp instead.
- **Rollback and Reset** release only when recovery proved stock
  (`apply_recovery_permits_release()`). The earlier unconditional release
  silently undid the guard's own `retain()`, because rollback runs after it.

**Diagnostics:** `apply ceiling: plan arm=… ceiling=… finalPin=…`,
`apply ceiling: armed …` (must precede `curve batch pass 1 begin`),
`apply ceiling: clamp adopted / KEEPING / released`, and
`apply curve peak after batch: <peak> MHz at ci=N; transition clamp armed=…`
with an explicit WARNING when a peak exceeds the requested lock unclamped.

#### The apply-clock witness

`source/apply_clock_witness.h` (Windows) and `linux_apply_log_clock_witness()`
in `source/linux_apply_ceiling.h`. Exists because the first post-fix test run
could only report "nothing crashed" — which the pre-fix code also did most of
the time — and because that run turned out to have been **idle** (34–36 °C, no
game), discoverable only afterwards by inferring load from fan telemetry. A
crash that reproduces only under 3D load cannot be investigated with a trace
that does not record the load.

Samples the live GPC/SM/memory clock, GPU utilisation, board power and
temperature at `apply entry`, `ceiling armed`, `post-reset settle`,
**`post-curve-batch (pre-lock)`** and `post-lock`, plus one silent sample per
iteration of the existing `read_live_curve_snapshot_settled()` loop — the only
thing covering the middle of the ~175 ms window rather than just its ends. Ends
with one verdict line:

```
apply clock witness verdict: peak gpc=2940 MHz (at post-curve-batch (pre-lock))
  vs ceiling=2957 MHz armed=1 -> HELD; load peak util=97% power=243.1 W
  temp=61 C loadMeaningful=1 samples=9
```

- **Never samples from another thread.** A concurrent NVML reader alongside an
  in-flight NvAPI VF write is the exact class of racy behaviour under
  investigation; every sample is synchronous, between writes, on the apply
  thread. Held by a `forbid_text` gate on `CreateThread`.
- The verdict rule is pure and shared (`apply_clock_witness_verdict()`), so the
  platforms cannot disagree about what "held" means. `HELD (driver rounded up
  one bin)` is distinct from `HELD`: NVIDIA rounds a locked-clock request to a
  supported clock bin and the Blackwell VF table steps in 15 MHz
  (`APPLY_CLOCK_BIN_TOLERANCE_MHZ`). Anything beyond one bin is `EXCEEDED`.
- `loadMeaningful` (≥ 20 % GPU utilisation) is stated outright, and an idle run
  prints that a clean result does NOT clear the under-load case. Unknown
  utilisation is never upgraded to load.
- **Only samples the clamp could actually have capped are judged**
  (`apply_clock_witness_counts_toward_verdict()`): neither `apply entry` (before
  the clamp exists) nor `ceiling armed` (contemporaneous with the arming write,
  so still reading the pre-clamp clock) reaches the verdict. Both are reported
  as `preArmPeak=`, and every per-stage line carries `judged=0/1`. Both
  exclusions were found as live near-misses rather than by reasoning — five of
  eleven real runs were being judged on an unjudgeable sample, passing only
  because the outgoing clock happened to sit under the incoming ceiling.
- Requires the optional `nvmlDeviceGetUtilizationRates` /
  `nvmlDeviceGetPowerUsage`; a board without them logs the load as `unknown:`.

**Verified on hardware 2026-09-13** (Blackwell, four profile 3 ↔ 4 applies with
a game running, `loadMeaningful=1`, all `-> HELD`, no `nvlddmkm` event). The
decisive reading, at the instant that crashed the driver earlier the same day:

```
[post-curve-batch (pre-lock)] gpc=2925 MHz util=52% power=128.8 W temp=47 C
apply curve peak after batch: 3637 MHz at ci=125; clamp armed=1 at 2957 MHz
```

The VF curve read back **3637 MHz while the GPU ran 2925 MHz** under active 3D
load: NVML locked clocks do hold the GPC clock during a VF table rewrite on this
driver, which was the open question. This also removes the load dependence
rather than merely surviving it — the old failure was not "load makes an apply
crash at random", it was that the apply created a genuinely out-of-spec
operating point (3637 MHz on a board stable to 2957) whose lethality depended on
what the GPU was doing. Under the clamp that operating point no longer exists at
any moment of the apply.

**Every apply path inherits the guard**, because it sits at the top of the one
apply backend on each platform: boot/logon auto-restore, standby resume, driver-
crash recovery replay, tray/hotkey and auto-profile switches, GUI/CLI apply and
the installer settings transfer all route through
`apply_desired_settings_service()` (Windows) or `linux_backend_apply()` (Linux).
The boot path was confirmed empirically on 2026-09-13 after a reboot: the logon
auto-apply arms the clamp 1.13 s before its curve batch and ends
`-> HELD; loadMeaningful=0`. Boot is the least valuable case (the GPU is at
stock and idle); the paths that carry the original hazard are standby resume,
driver-crash recovery, and an auto-profile switch triggered by a game launching.

Also established: the driver accepts the open-ended `(0, ceiling)` form, so the
symmetric fallback is unused here; apply duration did not regress (standalone
applies got *faster*, 2.45 s vs 3.48 s, because the power write moved into the
reset phase).

**Cleared at full load the same day**: seven further applies at **99 % GPU
utilisation, up to 254 W** (a 250 W board at its cap) and **75 °C** — beyond the
48–63 °C of the crash window — all `-> HELD`. Heaviest run: the curve read back
3592 MHz at ci=126 while the GPU ran 2910 MHz. Across all seven the judged peak
stayed between 2902 and 2932 MHz, never within 25 MHz of the ceiling.

Two incidental confirmations from that data: one run's judged peak landed at
stage `curve settle`, in the *middle* of the post-curve window rather than at
either end — the case the settle-loop polling hook exists for; and
`post-reset settle` reads ~2677 MHz at 249.9 W, because the stock curve asks
more voltage per clock and the board power-throttles during the 1 s settle.
Expected, and harmless: clocks only fall there.

## Power target (TGP): the control surface, and what "unknown" means (F-POWER-SURFACE)

**Source anchors:** `source/app_shared.h` (saved power surface and uncertainty),
`source/gpu_backend_power.cpp` (read + write pair),
`source/control_readback_policy.h` (`power_limit_surface_available()`,
`power_limit_forced_write_available()`, `power_limit_pct_from_mw()`,
`power_reset_before_apply_required()`),
`source/gpu_core.h` (`POWER_LIMIT_DEFAULT_PCT`, `POWER_LIMIT_MIN_PCT/MAX_PCT`,
`validate_desired_settings_for_ipc()`), `source/gpu_backend_reset_baseline.cpp`,
`source/gpu_backend_apply_failure.h`, `source/main_gpu_rollback.h`,
`source/main_service_apply_runtime.cpp`, `source/gpu_capability_probe.cpp`,
`source/linux_backend_mutation.cpp` (`linux_power_request_is_inert()`),
`tests/power_recovery_tests.cpp`, gates in `tools/readback_gates.py`,
regressions 5040-5071, 7600-7607 + 4756, and fixture cases 7621-7626.

### The unit, and why it can go missing

Green Curve expresses the power target as a **percentage of the board default**,
because that is the unit every surface speaks: the editor field, the profile's
`power_limit_pct` key, the IPC request, the reset-to-stock baseline, the
readback comparison. Producing one needs `powerLimitDefaultmW`. Three NVML calls
feed this domain and **all three are independently refused in the wild**:

| Call | Feeds | Refused when |
|---|---|---|
| `nvmlDeviceGetPowerManagementLimit` | `powerLimitCurrentmW` | notebook boards whose TGP the OEM/EC owns |
| `nvmlDeviceGetPowerManagementDefaultLimit` | `powerLimitDefaultmW` | same class; the symbol may also be absent |
| `nvmlDeviceGetPowerManagementLimitConstraints` | `powerLimitMin/MaxmW` | rarely — this one often answers alone |

### Invariants

1. **An unknown power target publishes `POWER_LIMIT_DEFAULT_PCT` (100), never
   0.** 100 names exactly the state Green Curve leaves an unwritable target in.
   0 reads as a real -100% request, and every consumer believed it (see below).
2. **`readback.powerLimit` / `powerLimitReadbackValid` is false whenever the
   percentage is not a measurement.** `power_limit_surface_available()` is the
   single predicate; `apply_control_readback_validity()` and
   `intent_readback_status.h` both call it rather than re-spelling it inline.
3. **Constraints are read first and unconditionally.** They drive the advertised
   OC range and the write-side bounds and stay meaningful when the limit read is
   refused. Reading them last made every consumer see `0/0/0 mW` on exactly the
   boards that need them.
4. **Either limit getter alone establishes a usable pair** (unknown default =
   current, unknown current = default). Requiring both *pointers* made a driver
   that simply does not export the default-limit symbol indistinguishable from
   one with no power surface.
5. **Ownership is never dropped.** `hasPowerLimit` stays true on both platforms
   even on a surfaceless board, so profile equality, the applied-profile tick,
   and active-intent recording are unchanged. Only the *write* and the gates in
   front of it are skipped.
6. **A non-default request on a surfaceless board still fails loudly**, by name:
   `Power limit N% cannot be set: this GPU's driver does not report a power
   target (constraints X..Y mW)`.
7. **A write attempt remains recoverable until its own target verifies.**
   `powerLimitWriteUncertain` is set before either NVML or the fallback can
   mutate the board, and the fresh readback proof is cleared immediately. Only
   a new limit within 1 W of the requested target clears uncertainty.
8. **A forced repair cannot invent a denominator.** The last complete surface
   read retains the default and constraint values, while
   `power_limit_forced_write_available()` still requires positive proof that
   this GPU session exposed a power surface. Without that proof the forced
   write is refused before launch.

### The 2026-09-07 failure this section exists for

0.25.0 on an **RTX 3060 Laptop GPU**. Every Apply failed with `Reset before apply
failed: Power target did not reset`, with the power limit left at default, on a
machine whose VF curve was perfectly writable. The chain:

1. The limit read failed -> `powerLimitPct = 0`, all mW values 0.
2. The capability probe still said power-limit **available**, because it only
   exercised the constraints call — which this board answers.
3. The GUI showed **0** in the power field; in service mode
   `forceExplicitGlobals` makes every capture own the field, so `hasPowerLimit=1
   power=0` went out on every Apply.
4. `validate_desired_settings_for_ipc()` clamped 0 up to the 50% floor — the log
   shows the GUI capturing `power=0` and the service receiving `power=50`, a
   silent request to halve the board's power.
5. `reset_oc_before_gui_apply()` read `0 != 100`, called
   `nvapi_set_power_limit(100)`, which refused at `powerLimitDefaultmW <= 0`
   **silently**, and the Apply aborted before the VF curve was touched.

Not laptop-specific: it fires on any board that refuses the limit while
answering the constraints. Mobile support was not missing — one domain
fabricated a value and every consumer believed it.

### The reset phase writes the apply's own target (2026-09-13)

`reset_oc_before_gui_apply()` used to write `POWER_LIMIT_DEFAULT_PCT` and leave
the profile's real target to the very END of the apply, after the curve and the
lock. Power is an absolute percentage of the board default, not a delta, so
there is no stale baseline to clear — the only observable effect was that a
profile which LOWERS the power limit ran the whole apply (reset, the 1 s settle,
and the curve batch that raises the curve) at 100% TGP. The same 2026-09-13 log
shows it plainly: `read_power_limit: … -> 100%` at reset, `-> 85%` four seconds
later. `power_reset_before_apply_target_pct()` now supplies the target the apply
will end at, `power_reset_before_apply_required()` compares against that target
rather than the board default, and the apply phase counts the domain as
satisfied instead of issuing a second identical write. The user-facing failure
string changed from `Power target did not reset` to `Power target did not
apply`.

### Cross-platform parity

Linux refused the same request shape twice — the `unavailableDomains` gate and
`linux_backend_preflight()`'s "power limit cannot be snapshotted and written
safely" — and since a saved profile always carries the mandatory
`power_limit_pct` key, every profile apply was blocked there too.
`linux_power_request_is_inert()` exempts a board-default request on a
surfaceless board from both gates and from the write phase, keeping ownership.

Two more gates sit in front of the backend and judge the published snapshot
instead: the daemon precondition gate (`mutation_preconditions_match()` in
`linux_daemon_snapshot_runtime.cpp`, for TUI/GUI applies that carry a state
envelope) and the TUI's draft binding, edit staging, Apply and profile-load
checks. Until 2026-11-18 neither applied the rule, so on such a board a saved
profile stayed a detached TUI draft and a TUI Apply was refused as
"requested GPU domains unavailable"; CLI and automatic restores were
unaffected. Both now go through `service_snapshot_missing_mutation_domains()`
(`source/service_inert_request_domains.h`): POWER missing from the published
domains plus `desired_power_request_is_board_default()`
(`source/desired_scalar_intent.h`), the same predicate the backend rule now
uses. A non-default target there stays missing. Regressions 12155-12159;
gates in `tools/readback_gates.py`. Not run on a surfaceless board.

The fan domain follows the same rule on fanless (notebook) boards: an Auto
request is inert on both platforms (`fan_request_policy.h`, F-FANLESS in
[fan-control.md](fan-control.md)).

### Diagnostics

Every failure path in this domain now names itself:

- `read_power_limit: nvmlDeviceGetPowerManagementLimit failed: <NVML status>`
  (and the same for the default-limit and constraints calls)
- `read_power_limit: power target unreadable on this board (constraints X..Y
  mW); publishing 100% as unknown, power writes will be refused loudly`
- `read_power_limit: current=… mW default=… mW -> …% (constraints …, curRet=…
  defRet=…)` on change
- `set_power_limit: refused pct=N - …` for all five write refusals
- `reset-before-apply: skipping power reset — no power control surface (…)`
- `populate_global_controls: power edit enabled=… (readbackValid=… current=… mW
  default=… mW)`

### VF graphics frequency units (verified 2026-10-29)

Source anchors: `source/vf_backends.cpp`, `source/vf_curve_units.h`,
`source/gpu_backend.cpp`, `source/main_runtime_gpu.cpp`,
`source/linux_backend_vf_read.h`, `source/linux_backend_vf_write.h`,
`source/linux_gpu.cpp`, `source/main_probe_config.cpp`,
`tests/linux_vf_read_tests.cpp`, `tests/linux_vf_write_tests.cpp`.

Pascal's VF graphics status frequencies and signed control deltas use two
driver units per physical kHz. The backend table records scale 2 for Pascal,
1 for Turing through Blackwell and the write-enabled future fallback. This is
specific to VF graphics data: NVML scalar offsets/clocks, memory units,
voltage and the trailing foreign VF domains keep their own contracts.

Readers normalize the leading graphics domain once at the driver boundary;
all cached curve frequencies, deltas, target arithmetic, IPC and saved absolute
MHz values remain physical. Both platforms omit the trailing domains from
their published curve. Probe summaries use normalized graphics values and
retain raw foreign-domain values. Single-point and batch writers encode the
inverse conversion, reject integer overflow, compare raw preimages in physical
units and re-read raw control blocks between partial passes. Normalized cache
values must never be copied directly into such a block.

Diagnostics name the scale in backend binding/curve logs, probe reports and
self-test output. Case 7717 reproduces the reported 80-point Pascal shape with
a 3948 MHz raw endpoint becoming 1974 MHz; 7718-7728 cover signed writes,
no-ops, Reset, partial batches, untouched raw fields, rejected writes, overflow,
other families and absolute-target planning through readback. The fixtures
make no GPU calls. A later GP102 Linux report confirms corrected physical
frequencies and working VF edits on driver 580.196.07. Windows Pascal and
advanced clock-domain mappings still require their own hardware confirmation.

### VF-info point-mask layout (verified 2026-10-28)

Source anchors: `source/vf_backends.cpp`, `source/linux_vf_validation.h`,
`source/linux_backend_vf_read.h`, `source/linux_gpu.cpp`,
`source/main_runtime_nvml.cpp`, `source/gpu_backend.cpp`,
`source/main_probe_config.cpp`, `tests/linux_vf_read_tests.cpp`.

The V1 VF-info response has a point mask at `0x04`; `0x14` is within the
32-byte mask window. It is not a clock-domain count. Pascal can return zero
there with valid lower mask words and readable curve/control tables. The old
zero/over-64 count requirement rejected that answer before status/control
could run. The former value 15 on newer hardware represents mask bits
128..131. VF-status has no corresponding count input at `0x24`.

The shared backend tables and Windows/Linux readers no longer describe, read,
seed or validate those fictional counts. Windows probe JSON likewise omits
the count assumptions. Linux probe and runtime still share layout bounds and
nonempty-mask checks, with an explicit undersized-buffer check before
subtraction. The atomic reader remains strict about all three read versions,
unchanged masks, plausible populated points and offsets, and ordered graphics
voltages. Only a complete validated candidate replaces the published curve.
Unsupported-family read/write defaults are unchanged.

Diagnostics log `vf_info: validated point mask` on first success and mask
changes. Self-test describes the active mask. Local status `-100003` means
`NOT_ATTEMPTED` after an earlier read failed; `-100001` means an unavailable
function and `-100002` means rejected VF data. These are application statuses,
not NVIDIA driver errors.

Assertions 5315-5330 cover shared layout/mask validation. Cases 7680-7697
execute the production atomic reader with a fake driver; 7680 fails under the
previous implementation. A later Pascal report confirms successful info,
status and control reads; physical per-point write verification remains pending.

Linux probe reports and `--self-test` also print the last read's VF layout
(mask extent, raw and kept points, first dropped point), including for a
refused snapshot; cases 7698-7709. See
[Linux backend](linux-scaffold.md#nvapi-linux-specifics-handled).

**F-04-001, found alongside it.** `NvAPI_EnumPhysicalGPUs` writes at most
`NVAPI_MAX_PHYSICAL_GPUS` (64) handles and both call sites pass a 64-entry stack
array, but only `linux_backend_discovery.cpp` clamped the returned count —
`linux_gpu.cpp` checked `count < 1` and then used it as a loop bound. The clamp
existing at one of two identical call sites is what made it a defect rather than
a style difference. Both now ask `linux_nvapi_enum_count_is_usable()`
(assertions 5331-5336).

### VF status requests stop at the point table (2026-11-18)

Source anchors: `source/vf_point_mask_policy.h`, `source/gpu_backend.cpp`
(`nvapi_read_curve`), `source/main_vf_info_cache.cpp`,
`source/linux_backend_vf_read.h`, `source/linux_gpu.cpp`,
`source/hardware_capture_getters.h`, `source/main_self_test_vf_mask.cpp`,
`tests/linux_vf_read_tests.cpp`, `tools/gpu_support_gates.py`.

VF-info advertises every point of every clock domain in the driver's status
table; every reader keeps only `VF_NUM_POINTS` (128). Each VF STATUS request
(Windows reader, Linux atomic reader and probe, passive capture, self-test)
therefore names points 0..127 only, via `vf_status_request_mask()`. The cache
still stores the full driver mask, and VF CONTROL plus the write path keep it:
control accepts it on every board observed, and writes never name a point past
127. Linux compares the echoed status mask with the bounded request.

Why: a user report on an NVIDIA CMP 40HX (TU106, architecture `TU100`) running
a modified driver. Its VF-info mask holds 131 points; status refused the
request naming points 128..130, so no curve loaded at all. With the bounded
request the reporter's build read the curve and applied undervolts at every
logon. Nothing past 127 was ever read, so the bound loses nothing.

Evidence on an RTX 5070 (read-only self-test, 2026-11-18): VF-info advertises
132 points (highest 131, four past the table); the bounded and the full status
reads both succeed, the driver echoes the bounded mask, and entries 0..127 are
identical.

Diagnostics: Windows logs `vf_info: GetInfo(..) ret= source=driver|default
advertised= highest= pastTable=` once per cache fill and
`nvapi_read_curve: GetStatus(..) ok|refused ..` on change. Linux extends
`vf_info: validated point mask` with `advertised=` and `pastTable=`. When the
mask reaches past 127, `--self-test` adds `VF status, bounded mask` and
`VF status, driver mask` lines (two extra reads, no writes): a refused driver
mask there is the CMP signature.

Rejected: a PCI device-id to family fallback (the reporter's prototype). The
architecture query answers `TU100` on the CMP 40HX, and unconfirmed device ids
could map a board to the wrong layout. Also rejected: retrying a refused status
read with the bounded mask, which keeps a request that is wrong by construction
and doubles reads on the affected board.

Open: this build has not run on a physical CMP 40HX; GeForce Turing, Ampere
and Ada boards were not rerun (the change is a no-op where VF-info stays within
0..127).

### Write verification and the `nvidia-smi` fallback (2026-10-27)

An accepted write is verified by the limit NVML reports afterwards
(`power_limit_verify_write()`): within `POWER_LIMIT_READBACK_TOLERANCE_MW`
(1 W) of the target, on both routes. Before, any successful readback counted,
whatever wattage it reported. The tolerance covers the fallback's whole-watt
argument and driver rounding.

`nvidia-smi -pl` without `-i` applies the wattage to **every** GPU in the
machine; on a multi-GPU system a refused NVML write used to change all of
them, and the rollback wrote the selected board's default wattage to all of
them too. The fallback now names the selected GPU by PCI bus ID
(`power_limit_selected_bus_id()`: NVML's own string, else the enriched
adapter location) and refuses to launch without one. The ID is validated as
hex `domain:bus:device.function` (`power_limit_smi_bus_id_valid()`) before it
reaches the command line. Diagnostics: `Power limit via nvidia-smi: gpu=...`,
`... skipped: the selected GPU's PCI bus ID is unknown` and `... the driver
reports N mW for target M mW`. Regressions 7600-7607; gates in
`tools/readback_gates.py`. Not exercised on a multi-GPU machine.

### Uncertain writes and forced recovery (2026-10-27)

A driver call or fallback process can mutate the board and then fail to return
a usable verification reading. The setter now keeps that ambiguity instead of
leaving the cached percentage looking authoritative:

- `powerLimitWriteUncertain` is set before dispatch; `readback.powerLimit` is
  cleared at the same boundary.
- A successful verification of the requested target is the only clear path.
  Off-target or unavailable readback leaves the uncertainty intact.
- The last complete default, minimum and maximum remain available for repair,
  plus the positive surface-proof bit. A forced write may use those values but
  still applies the saved board constraints.
- Rollback, explicit Reset, and an Apply that owns the power limit force and
  verify a repair. A sparse Apply that does not own the power limit is refused
  before any write until the limit is verified.
- A forced repair with no previously proven surface, or one whose target is
  outside the saved constraints, is refused without a hardware call.

The production setter and rollback execute in `tests/power_recovery_tests.cpp`
cases 7621-7626: a write mutates before both post-write getters fail, stock
recovery forces the default, and absent surface evidence or an out-of-range
target refuses the repair. Pure case 7607 pins the forced-surface predicate.
The fallback process and physical driver failure remain unexecuted.

### Open question / stale-risk

We still do not know **which** NVML call the reported board refuses; the log
predates the per-call logging. The fix does not depend on the answer, and the
next report will say. *Unverified on hardware:* the fix is reasoned from the
user's log and covered by pure regressions, not reproduced on a laptop GPU here.

**Last verified:** 2026-10-27 for power-write uncertainty and recovery; the
forced path is fake-driver tested but has no physical failure injection.
2026-09-16 for the F-APPLY-CEILING section (rewritten for
the CT-01..CT-08 implementation: required-vs-available, the min(outgoing,
incoming) ceiling, verified-curve-gated release, recovery that proves stock
before unlocking — all deterministic-tested, none hardware-accepted).
2026-09-13 for the reset
phase's power target (build + full regression matrix on this host; the transition
clamp is derived from the 2026-09-13 crash log and has NOT been re-tested by
repeating a FLATTEN -> HARD switch under game load). 2026-09-09 for the rest of
the power-target section (no laptop GPU available locally).

## Known constraints

- GPU state is machine-global; most recent apply wins
- NVML fan control requires the driver to support manual fan policy
- Fan curve runtime reasserts manual settings periodically, falls back to auto after repeated failures
- Clock offset ranges are queried from the driver at init time. The Windows GUI
  advertises them next to the fields, but only after intersecting them with the
  caps the apply path enforces (`+/-1000` MHz GPU and `+/-3000` MHz memory at
  the IPC boundary, `50..150 %` power) — see F-OC-HINT in
  [windows-ui-layout.md](windows-ui-layout.md). There is no driver-reported
  *percent* power range: it is derived from `powerLimitMinmW`/`MaxmW` relative
  to `powerLimitDefaultmW`.
- Memory clock offset ranges reported by NVML are advisory for explicit user/profile requests. The apply path preserves values such as `3000` MHz and attempts the driver write even if the reported range says `-2000..2000`; driver rejection is still surfaced as an apply failure.
- Runtime selective GPU offset persistence is only a hint. The GUI/service may reuse it only when the live VF offset pattern still matches the persisted offset and exclude-low count.
- Selective offset detection and retention (`detect_live_selective_gpu_offset_state`, `live_selective_gpu_offset_matches_requested_state_with_tolerance`, `current_applied_gpu_offset_mhz`, `current_applied_gpu_offset_excludes_low_points` in `source/main_gpu_state.cpp`) are gated by VF read/write capability (`vf_curve_selective_gpu_offset_supported()` / `vf_backend_supports_selective_gpu_offset()` in `source/control_readback_policy.h`) rather than `vf_curve_global_gpu_offset_supported()`. On Pascal..Ada, where uniform GPU offsets use NVML (`vf_curve_global_gpu_offset_supported() == false`) while selective (`excludeLowCount > 0`) offsets use the VF curve batch, this keeps `appliedGpuOffsetMHz` and `appliedGpuOffsetExcludeLowCount` from being cleared on the first refresh after a selective apply.
- On non-Blackwell families, `detect_clock_offsets()` (`source/gpu_backend.cpp`) preserves a fresh NVML graphics-offset reading via `resolve_detected_scalar_gpu_offset_khz()` and `gpu_offset_readback_after_detection()` (`source/control_readback_policy.h`) when `nvapi_read_pstates()` reports `0` or is unavailable, rather than overwriting `g_app.gpuClockOffsetkHz` with `0` and clearing `g_app.readback.gpuOffset`.
- Selective offset detection is gated by `g_app.lastApplyUsedGpuOffset`. When the last apply did not use a GPU offset (VF-only edits), detection is skipped entirely. The flag is computed via `curve_point_plan_gpu_offset_routing()` (`source/curve_point_offset_policy.h`) so both uniform and selective non-zero GPU offsets preserve `lastApplyUsedGpuOffset = true` across curve/lock applies, propagated through `ServiceSnapshot`, and defaults to `true` on startup (so external tool offsets can still be detected).
- Selective offset detection also requires more than the two edited high pre-tail points when a locked tail is skipped, preventing explicit VF edits such as points 74/75 from being reported as a selective GPU offset.
- Locked tails are strict apply-time targets. The backend may tolerate non-tail cross-talk (shifts caused by large flatten offsets on adjacent tail points) for verification. Originally only non-explicit readback points were accepted; now explicit points within 5 VF points of a locked tail point are also accepted (cross-talk is strongest on immediately adjacent points). Explicit points far from the locked tail remain strict. The locked tail itself is always strict.
- **NO continuous VF drift correction (removed in 0.18).** There is deliberately no periodic "is the curve still exactly on target" monitor. NVIDIA's VF curve legitimately shifts a few MHz with temperature/boost; the old `service_check_active_vf_drift_monitor()` "corrected" it by re-applying the whole OC (reset-to-stock spike + aggressive rewrite) under game load — a **TDR risk** — and it looped forever whenever the flatten target sat below the driver's reachable floor (e.g. requesting 2957 while the −1000000 kHz floor bottoms out at 2962: a permanent 5 MHz "drift" it could never close, so it reapplied every window indefinitely, implicated in a real TDR 2026-07-04). We now **live with** the drift; the tail-drift telemetry (`main_tail_diagnostics.cpp`) is **diagnostic only**. Settings are re-applied only for an authenticated logon, a coalesced standby generation, or validated controlled driver recovery, through the single lifecycle worker and serialized lifecycle-apply boundary. Guarded by `F-NO-DRIFT-FIGHT` in `build.py`; see [automatic restore policy](auto-restore-policy.md).
- Runtime lock state is intent-first. When the background service has an active desired lock, `populate_service_snapshot()` reports that configured lock rather than a live-detected flat suffix, and live lock detection is suppressed instead of clearing or migrating the known lock.
- Service-side applies treat locks as request-scoped. A no-lock request cannot inherit stale service lock markers from a prior locked profile/apply.
- GUI fan-only applies keep the existing fan-only shortcut and do not reset, reapply, repaint, or de-sparsify OC/UV/power/VF settings.
- Restore-after-memory-write VF preservation failures are treated as apply failures and route through partial rollback.
- **Driver-refused VF points (build 353):** some VF entries are populated + marked editable in `vfMask` but are non-operating placeholders (e.g. a high-index point reporting ~400 MHz, below `VF_PLACEHOLDER_MAX_FREQ_MHz`, 500 MHz) that the driver silently pins at offset 0. `apply_curve_offsets_verified()` detects refusal (non-zero offset written, write succeeds, readback stays exactly 0) and accepts the point as non-offsettable instead of retrying it across a 2nd batch pass + a per-point fallback — each retry is a ~1s NVAPI `setControl`, so this was ~2s of wasted apply time (it pushed a selective-offset + flatten apply past the 5s client IPC timeout → "Timed out during reading service response", even though the apply succeeded). Accepting is a hardware no-op and mirrors the pre-existing verify-time acceptance (`gpu_backend_apply.cpp` "hardware refused offset … accepting actual", gated by `actualMHz >= 500`). It does NOT touch the flatten-tail correction loop. Guarded by `F-OFFSET-REFUSAL` + `F-DIAG-OFFSET` in `build.py`.

## Diagnostics

- Memory offset apply logs include display MHz, internal driver kHz, and NVML MHz values. If an explicit memory request is outside the reported range, the log says it is attempting the driver write anyway.
- Config/profile loading preserves out-of-range `mem_offset_mhz` values and logs that the reported range was exceeded instead of clamping them.
- Selective GPU offset diagnostics log when a persisted runtime request is ignored because it is non-selective or because live VF readback no longer matches.
- `current_applied_gpu_offset_mhz()` logs "last apply did not use GPU offset, skipping detection" when `lastApplyUsedGpuOffset` is false, indicating a VF-only apply bypassed detection.
- No-lock service applies log when stale lock markers are cleared after a successful clock/curve apply.
- GUI OC applies log the explicit reset-before-apply target.
- Fan-only applies log when the service merges them into active desired and when the GUI skips VF edit repaint to preserve sparse point intent.
- Telemetry logs sampled visible tail bookends and full-tail drift counts/ranges/max delta for active locks. Hidden/unpopulated VF endpoints are skipped so bogus endpoint data cannot dominate the drift max. Drift is diagnostic only: expected boost/temperature movement does not queue a service reapply. See [automatic restore policy](auto-restore-policy.md) for the limited real-event triggers.
- GUI graph paint logs when it hides live locked-tail readback drift behind the effective user lock display.
- Unknown-family diagnostics state that the fallback backend is best-effort but write-enabled. Known Pascal/Turing/Ampere/Lovelace/Blackwell families do not show the warning. Metadata logs include `archStatus`, `pciStatus`, architecture/implementation/revision, PCI identifiers, selected family/backend, and whether the same-PCI backend cache was retained.
- Fresh service initialization may diagnose a stale/non-effective NVML memory VF offset when PState/SMI cross-validation is unavailable. It logs `diagnostic only, no write`; service startup never "corrects" the register or otherwise mutates GPU state.
- The memory-offset derivation (`pstateMemMaxMHz - nvmlMemMaxMHz`) lives in `memory_clock_evidence.h` since 2026-11-19 and is shared with passive capture, so Import reports the offset the live state shows (another tool's Pstates20 memory offset leaves the NVML getter at 0). The board maximum memory clock it uses is `nvmlDeviceGetMaxClockInfo(NVML_CLOCK_MEM)` for the selected device, re-read on every `detect_clock_offsets()` (2026-09-23). It replaced a hidden `nvidia-smi -q -d CLOCK` child with a redirected pipe, which took the **last** GPU's value on multi-GPU systems. Equivalence measured on the RTX 5070 host: NVML 14001 MHz == nvidia-smi "Max Clocks / Memory" 14001 MHz. `debug_log_on_change("nvml max memory clock: ...")` logs value and NVML status. The `getMaxClock` table entry had resolved the nonexistent export `nvmlDeviceGetMaxClock` (always null) until then. The `nvidia-smi -pl` power-limit fallback (plain child, no pipe) is unchanged; since 2026-10-27 it names the selected GPU with `-i`.
- Large VF offset diagnostics are aggregated into one high-offset summary per curve batch. This preserves visibility for experimental tail-floor writes while avoiding dozens of repeated per-point warnings in normal locked-tail applies.

## Validation

### Offset bounds clamping diagnostic

`clamp_freq_delta_khz()` in `source/main_runtime_nvml.cpp:861` now logs when clamping occurs. Previously clamping was silent — the offset would be truncated to the driver range with no indication. Now each clamp event logs the original value and the clamped limit. This helps diagnose why an aggressive offset wasn't applied as configured.

### Voltage consistency diagnostic

`apply_desired_settings_service()` in `source/gpu_backend_apply.cpp` now snapshots per-point voltage at the start of the apply flow and checks for unexpected voltage drift (>10 mV) after the correction loop completes. Voltage is inherently immutable on NVIDIA VF tables, so any change indicates a driver state shift or NVAPI read instability. This is diagnostic-only (no correction applied).

### vfMask editability check

`nvapi_set_point()` in `source/gpu_backend.cpp` and `apply_curve_offsets_verified()` in `source/gpu_backend_curve_write.h` now check `g_app.vfMask` before writing each point. Points whose bit is not set in the vfMask (i.e., points that don't exist on this GPU) are silently skipped with a debug log. This prevents writing to phantom points.

## Tail drift: graduated versus uniform tail offsets (2026-05-19)

A controlled measurement on an RTX 5070 (Blackwell) compared two ways of holding a flat tail after 3D load + cooldown: the per-point graduated offsets Green Curve wrote at the time, and one uniform offset applied to every tail point.

### Test setup
1. Reset to stock via Green Curve, apply VF lock+flatten (2962 MHz @ point 76, points 74-75 pre-tail edits)
2. Capture VF curve via `--json` (all 128 points + offsets)
3. Apply 3D load, cool down, re-capture — tail drifted +8 to +15 MHz at higher voltages
4. Reset to stock, apply the same lock target using one uniform tail offset written directly through the driver (reference run)
5. Capture VF curve via `--json`
6. Apply same 3D load, cool down, re-capture — tail remained 100% flat

### Key findings

| Aspect | Graduated offsets (Green Curve at the time) | Uniform offset (reference run) |
|--------|-------------|-------------|
| Tail offset strategy | Per-point graduated offsets (e.g. +480000 at p76, -225000 at p126) | One uniform offset just beyond the reported range minimum for ALL tail points from p77 to p126 |
| Tail drift after load | +8 to +15 MHz (47/51 points >2 MHz from target) | 0 MHz (0/51 points drifted) |
| Correction loop | 25-pass incremental correction based on live readback | Single uniform write (no correction loop) |
| Offset range limit | Hard-coded fallback ±300 MHz; uses driver-reported range | Writes through to driver regardless of reported range |

### Root cause analysis

The correction loop in `gpu_backend_apply.cpp` computes per-point offsets as:
`offset = targetMHz * 1000 - (liveFreq_kHz - currentOffset_kHz)`

For tail points at higher voltages (990-1240 mV), the stock curve's natural frequency is 3100-3200 MHz. To hold these points at 2962 MHz requires offsets of -200 to -240 MHz. However, the correction loop converges at apply time, but the driver gradually re-asserts its internal curve shape — the graduated offsets don't fully suppress the boost mechanism.

The reference run used a single large negative offset, just beyond the reported range minimum, for all tail points. The driver accepts it. The uniform offset overwhelms the driver's per-voltage curve adjustment, keeping the tail flat.

### Applied fix v1: Range limit increase (Build 107-108, FAILED)

Increased `FALLBACK_VF_OFFSET_LIMIT_KHZ` and reordered range priority to prefer GPU offset range (±1000 MHz). Added stuck/out-of-range diagnostic logging.

**Result: FAILED.** Testing on real GPU showed the range increase made the tail drift WORSE — from +15 MHz (2977 MHz) baseline to +30 MHz (2992 MHz) maximum. The wider range allowed the correction loop to write larger POSITIVE per-point offsets, which boosted tail frequency even more. This confirmed that the range limit was never the root cause.

### Applied fix v2: Uniform tail floor offset (Build 109)

**Root cause confirmed:** Per-point tail offsets are ineffective on Blackwell. The driver ignores individual tail-point deltas. Even with wider range limits, the correction loop computes different offsets for different tail points but the live frequency does not converge.

**Fix:** For ALL tail points beyond the lock point, apply a single uniform offset equal to `rangeMinKHz` (the driver's minimum supported offset, typically -1000000 kHz on RTX 5070). This follows the uniform-offset reference run.

Changes:
1. **Initial tail offset computation** (`gpu_backend_apply.cpp`): Lock point uses per-point computation; all other tail points use `floorTailOffsetKHz` (= range minimum).
2. **Correction passes** (`gpu_backend_apply.cpp`): Same uniform floor applied during correction iterations for tail points.
3. The range minimum (-1000000 kHz) is within about 5% of the reference run's uniform offset, suggesting it should produce comparable tail-flatten behavior.

**Status:** Code written, builds clean, regression tests pass. GPU testing needed to verify the uniform floor produces a flat tail.

## NVML locked clocks APIs (hard clock pinning)

The installed `nvml.dll` exports APIs for true clock pinning (locking the GPU to a specific frequency, disabling all dynamic clocking):

| API | Signature | Min arch | Purpose |
|-----|-----------|----------|---------|
| `nvmlDeviceSetGpuLockedClocks` | `(device, minGpuClockMHz, maxGpuClockMHz)` | Volta | Lock GPU clock to [min, max] range |
| `nvmlDeviceSetMemoryLockedClocks` | `(device, minMemClockMHz, maxMemClockMHz)` | Ampere | Lock memory clock to [min, max] range |
| `nvmlDeviceResetGpuLockedClocks` | `(device)` | Volta | Unlock GPU clocks (restore dynamic) |
| `nvmlDeviceResetMemoryLockedClocks` | `(device)` | Ampere | Unlock memory clocks (restore dynamic) |

### Behavior

- Setting `min == max` pins the clock to that exact frequency (no dynamic scaling).
- Special symbolic values: `tdp` locks to TDP, `unlimited` allows full boost. `unlimited,unlimited` == reset.
- Requires **root/admin permissions** (the service already runs elevated).
- **Not persistent** across reboots or driver reloads (resets to default idle clocks).
- Coexists with VF curve offsets: the locked clock sets the operating frequency floor/ceiling, VF offsets still shift the voltage-frequency relationship at that frequency.

### Reading locks held by any client (2026-11-19)

Source anchors: `source/nvapi_client_lock_table.h`, `source/hardware_capture_getters.h`,
`source/main_service_capture.cpp`, `source/linux_backend_capture.h`,
`tests/capture_client_lock_tests.cpp` (12273-12281).

NVML has no getter for locked clocks, and a clock *ceiling* does not show at
idle. The NvAPI client lock table (`0xE440B867`, version 1, 0x30C bytes: version
word, flags, entry count <= 32, 32 entries of 24 bytes `{index, -, mode, -, value,
-}`) reports what every client holds, with no GPU load. Observed on Windows
(Blackwell, one driver), one lock at a time, each released afterwards:

| Lock held | Table | Idle clock |
|-----------|-------|------------|
| none | every mode 0 | idles normally |
| NVML 1500/1500 | entries 0 and 1: mode 2, 1500000 (kHz) | held at about 1500 MHz |
| NVML 0/1500 | entry 0: mode 2, 1500000; entry 1: mode 2, 0 | idles normally |
| another tool's VF point lock at 925 mV | entry 6: mode 3, 925000 (uV) | held at the point's clock |

So entry 0 is the graphics clock ceiling, entry 1 the floor, entry 6 the VF
voltage lock. The decoder accepts only those; any other nonzero mode, a
mismatched index, an implausible value, a floor without (or above) a ceiling, or
a wrong header makes the reading unknown, never guessed. Capture is the only
consumer (read-only, under the runtime lock); writes and the apply's own lock
handling are unchanged. Green Curve's own NVML pin appears in the same table, so
Tier 1 evidence now also covers it. Capture schema 4 carries the voltage lock
and a floorless limit (`pinMinimumHz == 0`).

### Current project status

**Implemented (Build 265).** The `NvmlApi` struct has `setGpuLockedClocks`, `resetGpuLockedClocks`, `setMemoryLockedClocks`, `resetMemoryLockedClocks` fields, resolved via `nvml_resolve()` in `main_runtime_nvml.cpp`.

UI uses a tri-state lock checkbox: unchecked (no lock) → checkmark (flatten lock) → dot (hard lock/pin) → unchecked. The `LockMode` enum (`enum LockMode : int` — fixed underlying type so the IPC sanitizer can clamp hostile values without UB; `LOCK_MODE_NONE`, `LOCK_MODE_FLATTEN`, `LOCK_MODE_HARD`) flows through the full pipeline: `DesiredSettings`, `ServiceSnapshot`, profile INI (`lock_mode=`), service apply pipeline.

Checkbox interaction/visuals (Build 269):
- **Left-click** cycles NONE → FLATTEN → HARD → NONE.
- **Right-click** opens a context menu (`show_lock_context_menu`, `WM_CONTEXTMENU` in `ui_main_window.cpp`) to pick No lock / Flatten / Pin directly — switching FLATTEN↔PIN no longer requires cycling through NONE.
- **Glyphs** (`draw_lock_checkbox` in `main_shell.cpp`): FLATTEN = checkmark, HARD = filled dot.
- **Tooltip** (`create_lock_tooltips` in `ui_main.cpp`): explains the modes; comctl32 loaded dynamically (GUI does not link it), rebuilt with the checkboxes.
- **Input transaction** (`lock_checkbox_policy.h`, `ui_lock_checkbox.cpp`): only `BN_CLICKED` can advance, an armed mouse/Space gesture is consumed once, and an exact press-time lock-state stamp rejects startup/profile/service changes that occur before release. `WM_LBUTTONDBLCLK` plus its paired trailing release are inert after the ordinary first click. Every notification/decision and subclass-install failure is diagnosable.

Key implementation details:
- **NVML reset on mode transition:** the service apply pipeline calls
  `nvmlDeviceResetGpuLockedClocks` for any non-HARD apply that replaces the lock
  domain (`service_request_replaces_lock_domain()`), which is idempotent and
  handles HARD→FLATTEN, HARD→NONE, and stale locks. The reset runs in the
  service process (the GUI process does not own the NVML device handle).
  **Corrected 2026-09-13:** this entry previously said the reset happens "at the
  start of" a non-HARD apply. It does not, and never did — it runs *after* the
  VF curve batch, immediately before the final lock step. The distinction is the
  whole of F-APPLY-CEILING: between reset-to-stock and that call the apply is
  what removes the old ceiling, and until 2026-09-13 nothing replaced it until
  after the new curve was already written. Treat the phase log
  (`apply phase: …`), not this page, as the authority on apply ordering.
- **No tail offsets for HARD mode:** the VF curve tail is not flattened when in
  HARD mode — the NVML API pins the clock, making TAIL points irrelevant. Tail
  verification and monotonicity checks are skipped. **Corrected 2026-09-16
  (CT-06):** "tail" is the operative word. `verify_curve_request()` used to
  `return true` outright for HARD, verifying nothing at all — not the explicit
  pre-tail points the user typed, not the anchor. The pin says nothing about
  points BELOW the anchor, which run at their own voltages and are exactly where
  a bad undervolt destabilises a card. Pre-tail points are now checked.
  A corollary that matters for the transition: a HARD profile's raw high tail is
  safe ONLY because of its pin, so restoring that curve without the pin (Linux
  rollback, CT-07) is not restoring the same profile.
- **Lock mode persistence:** `lockMode` is propagated through `g_serviceActiveDesired` merge, snapshot adoption, profile save/load, and restart-reapply snapshots. `SERVICE_PROTOCOL_VERSION` bumped to 7. **Build 269:** lock state (`lockCi`/`lockMHz`/`lockMode`/`lockTracksAnchor`) is merged as a unit by `merge_desired_settings()`; previously the GUI **profile-save** path (`merge_desired_settings` + `capture_gui_config_settings`) dropped `lockMode`, so pinned profiles reloaded as flatten — fixed. See `llm-wiki/config-profiles.md`.
- **Pending-intent invariant (Build 272):** `g_app.lockMode != g_app.appliedLockMode` means the user holds pending, not-yet-applied lock intent (FLATTEN→HARD checkbox click, right-click menu switch, or a loaded profile at the same lock point). The snapshot lockMode sync in `apply_service_snapshot_to_app()` is gated on `lock_mode_sync_allowed()` (`app_shared.h`): it only adopts the snapshot's mode when the GUI is clean AND `lockMode == appliedLockMode`. Before this gate (root cause of the "pin not appliable" bug), the per-second telemetry snapshot — still carrying the previously APPLIED mode — silently reverted a HARD click to FLATTEN within ~1 s, so Apply reported "No changes to apply" and saves wrote flatten. All curve-detection paths (`sync_applied_lock_state_from_curve`) keep both fields equal, so detection never creates false "intent".
- **Backward compat:** old profiles without `lock_mode` default to `LOCK_MODE_FLATTEN` when `hasLock` is true. Profiles saved while the Build ≤271 clobber bug was active may contain `lock_mode=1` (flatten) where the user intended pin — re-save once to repair.

### Implementation notes (historical)

1. Add function pointer typedefs and fields to `NvmlApi` struct in `app_shared.h`.
2. Resolve via `nvml_resolve()` in `main_runtime_nvml.cpp` (e.g. `nvmlDeviceSetGpuLockedClocks`, `nvmlDeviceResetGpuLockedClocks`).
3. Map a VF curve point's frequency to `minGpuClockMHz = maxGpuClockMHz = targetMHz` for a hard pin.
4. UI needs a distinct "hard lock" mode vs the existing "flatten lock" (VF tail flatten).
5. Call `nvmlDeviceResetGpuLockedClocks` on unlock / reset-to-defaults.
6. **Interaction with VF offsets:** when both are active, the driver applies the
   VF offset to determine voltage at the locked frequency, so a VF point's
   frequency can be pinned while the VF curve undervolts it. **Answered on
   hardware 2026-09-13** (Blackwell, from the incident log rather than a
   deliberate test): the 13:42:42 apply wrote a full 128-point selective-offset
   curve batch *while* an `nvmlDeviceSetGpuLockedClocks(2957, 2957)` pin from the
   previous apply was still armed — the batch returned `ret=0`, converged, and
   the post-write VF readback and selective-offset detection were byte-identical
   to the unpinned case. Writing the VF curve under an active pin is therefore
   safe and is now the normal path (F-APPLY-CEILING). The pin clamps the
   *requested clock*; it does not alter the VF table the verification reads.
7. **Locked clocks versus flatten:** the captured curve data only shows VF tail flattening; any `nvmlDeviceSetGpuLockedClocks` use is a separate operation on top of the VF curve flatten.

Last verified: 2026-06-07 — confirmed `nvmlDeviceSetGpuLockedClocks` and `nvmlDeviceSetMemoryLockedClocks` exported from installed `nvml.dll` via `dumpbin /exports`. NVML docs confirmed at https://docs.nvidia.com/deploy/nvml-api/group__nvmlDeviceCommands.html.

## Current NVML lifecycle and stale-handle recovery

Stale NVIDIA user-mode handles after a selected-GPU removal, driver upgrade, or
TDR can access-violate or hang. Green Curve therefore does not attempt to reuse
the old process for a recovery write. The VEH remains a crash detector and
invalidates the stale NVML handle without calling `nvmlShutdown`; selected-GPU
Configuration Manager notifications and validated device-generation changes
provide corroborating recovery evidence. A global/null
`DBT_DEVNODES_CHANGED` notification is read-only and never authorizes a write.

Which images count as "the driver" (2026-09-23): the VEH and the crash
breadcrumb classifier use `gc_crash_module_is_nvidia_control_library()` in
`source/crash_artifact_policy.h`, matching any `nvapi*.dll` / `nvml*.dll` base
name. They used to match only the literals `nvml.dll`/`nvapi64.dll`, which
missed `nvapi64_impl.dll` (where the x64 NVAPI code actually runs) and every
ARM64 image (`nvapia64.dll`), so a stale-handle fault there crashed the process
instead of reaching this recovery. Stale-risk: not observed live on either
image; reasoned from the module layout in the NvAPI loader section.

A confirmed recovery with active in-memory intent starts the nonce-bound
controlled-restart protocol. The old service launches a minimal helper, commits
a dedicated clean exit, and performs no GPU write. The helper accepts only that
exit, pins the previous process identity, waits for SCM `STOPPED` through status
notifications, revalidates the protected nonce/snapshot, and makes one
`StartServiceW` attempt. Before reporting `RUNNING`, the fresh service validates
the nonce, old process, boot/freshness, target GPU, protected snapshot, and SCM
start reason. Only that validated fresh process may perform the one recovery
write.

Driver restore additionally requires a current-boot proof of 10 minutes of
awake stability (`QueryUnbiasedInterruptTime`) and recovery evidence below the
spam threshold. Recovery history and sticky lockout survive automatic success;
only a successful explicit GUI/CLI/hotkey/tray Apply clears them. Standby is a
different event: it replays complete in-memory intent once per suspend
generation without the 10-minute proof. Expected boost/temperature drift never
enters either path.

Ordinary service start, install/repair, Task Manager termination, crash, SCM
failure-action restart, stale/corrupt snapshot, or missing/wrong nonce is
non-mutating. A snapshot is intent, not authorization. The previous proof is
invalidated immediately before the first real hardware write; failure to commit
that invalidation aborts before mutation. See
[automatic restore policy](auto-restore-policy.md) for the complete contract.

### VEH thread exit under CET (2026-10-21)

The VEH used to end the faulting thread by rewriting the context's instruction
pointer to `kernel32!ExitThread` and continuing. The x64 images are linked
`/cetcompat`, and with user shadow stacks enforced the continuation's
`NtContinue` (reached through `KiUserExceptionDispatcher` ->
`RtlGuardRestoreContext` -> `RtlRestoreContext`) refuses a target that is
neither on the shadow stack nor a registered EH-continuation target:
`STATUS_SET_CONTEXT_DENIED` (0xC000060A), after which ntdll executes `int 29h`
with code 0x30 (`FAST_FAIL_SET_CONTEXT_DENIED`) and the process dies with
0xC0000409 in ntdll. So the recovery never ran: every stale-handle fault ended
the whole service, the SCM restart was an ordinary crash restart, the
once-per-crash handback reset the GPU to stock, and nothing was re-applied.
Observed on hardware (RTX 5070) during a driver update with a mature proof: the
fault offset resolved to `RtlRestoreContext`'s `int 29h` right after
`NtContinue`, and another process's monitoring code access-violated inside
`nvml.dll` in the same second.

Fix: `source/veh_driver_fault_win32.h` owns the flow (claim decision, log
record, thread end) and ends the thread with a direct
`ExitThread(GC_VEH_DRIVER_FAULT_THREAD_EXIT_CODE)` (0xC0000005) from inside the
handler. Sound because ntdll calls vectored handlers with its handler-list lock
released (the entry is reference counted; verified by disassembling
`RtlpCallVectoredHandlers` on build 26100); what the faulting thread itself
held is abandoned exactly as before, which is why recovery is a process
restart. The VEH entry keeps one leaked reference, irrelevant because the
service never removes it. `main_crash_artifacts.cpp` supplies only the module
predicate and the recorder.

- Diagnostics: the VEH cannot log, so it publishes its first claimed fault
  (`g_nvmlVehFaultRecord`, `crash_artifacts_forward.h`) before the crash count
  moves; the main loop, or a VEH-corroborated mutex abandonment, logs it once:
  `VEH driver fault: ended thread tid=<n> at nvml.dll+0x<off> (read of 0x<addr>); crashCount=<n>`.
- Tests 7100-7139 (`tests/veh_driver_fault_tests.cpp`): claim decision and log
  record on synthesised records; real access violations on real threads in
  process; and on x64 a child re-launched with
  `PROCESS_CREATION_MITIGATION_POLICY2_CET_USER_SHADOW_STACKS_STRICT_MODE` plus
  context-IP validation, where the production flow must survive (7120) and the
  pre-fix rewrite must die with 0xC0000409 (7121, negative control).
  Mutation-verified: restoring the rewrite fails 7120 with child exit
  0xC0000409. Hosts without CET print a skip line for the child half; ASan
  builds skip the real-fault half. Gates in `tools/crash_artifacts.py`
  (F-VEH-CET) forbid `ContextRecord->Rip`/`->Pc` and continue-execution in the
  VEH sources.
- Never the main or dispatcher thread (2026-10-21 audit follow-up): the
  service's `service_main` thread is also the watchdog and runs NvAPI before
  RUNNING and the stop-time reset; the SCM dispatcher thread is nobody's to
  recreate. Ending either would leave a live process stuck in
  START_PENDING/STOP_PENDING that the SCM never restarts, so
  `mayEndCurrentThread` declines them and their faults take the ordinary crash
  path (dump, SCM restart, handback). Tests 7107 (synthesised, on a worker
  thread) and 7108 (real fault in a child whose unhandled-exception filter must
  run); dropping the hook fails 7107.
- What follows a claimed fault: every NVML call runs under the runtime mutex,
  so a claimed fault abandons it and the next acquirer takes
  `service_emergency_restart_from_poisoned_runtime()`. Its exit is now
  `service_poisoned_runtime_exit_plan()` (`service_recovery_policy.h`): intent
  on disk -> controlled restart (replay); a corroborated failure with no
  snapshot and no live intent -> ordinary restart WITHOUT a lockout
  (`service_exit_poisoned_runtime_for_ordinary_restart`, STOPPED with an error
  so the SCM's non-crash failure actions restart it); anything else -> latch
  and stop, as before. It used to latch AUTOMATIC_APPLY_FAILED whenever the
  helper could not be prepared, which after a Reset meant a driver update
  silently blocked the next logon's profile. Tests 7130-7134. Log line:
  `controlled recovery: poisoned runtime exit plan=<n> corroborated= snapshot= liveIntent= ownedState=`.
  Correction (2026-10-22, test 7163): "no snapshot and no live intent" is
  also what a FIRST Apply or logon apply looks like while its write is in
  flight (intent and the snapshot only follow a success), so a fault or wedge
  inside it restarted plainly and re-applied at every logon. The plan now also
  weighs the ownership marker (`service_ownership_marker_committed()`, committed
  before the first write, retired by a successful Reset or handback): owned
  state without a snapshot latches like any failed apply. A driver update with
  no profile applied still restarts plainly.
- Field dump (2026-10-21, RTX 5070): the faulting thread was the fan runtime
  thread (`service_fan_runtime_thread_proc` -> `apply_fan_curve_tick` ->
  `nvml_read_temperature` -> `nvmlDeviceGetTemperature`); all ten VEH dumps
  since 2026-09-11 fault at the same `nvml.dll` offset, one series per driver
  install. WER LocalDumps captured the fast-fail too, even with WER reporting
  disabled machine-wide.
- Invariant: no exception handler in a `/cetcompat` image may continue at a
  rewritten instruction pointer.
- Field-verified 2026-10-22 (RTX 5070, x64, 0.30 dev build): two standard
  NVIDIA installer runs over each other (older over newer, then back), each
  about 16 minutes after the previous Apply or restore, so with a mature
  proof. Each time one service thread faulted in `nvml.dll` as the driver
  unloaded, the VEH ended it, the exit plan chose the controlled restart
  (`plan=0 corroborated=1 snapshot=1 liveIntent=1 ownedState=1`), the fresh
  process handed the fan back, waited on `Failed to initialize NvAPI` until a
  DXGI adapter-set change, then wrote the full intent once (`proof=
  preserved-mature`). One device restart per install, no second one after
  the restore, no lockout. The immature-proof driver-update waiver did not
  run and is still unobserved live.
- Since 2026-10-22 the loader logs the mapped NvAPI image's version
  (`nvapi_qi: load nvapi64.dll -> loaded driver=32.0.15.8180 (581.80)`;
  release = last digit of field 3 plus field 4, `gc_driver_version_text()`,
  test 7189), the controlled-restart authorization names the outgoing
  process's driver (`outgoing driver=`), and the recovery outcome line names
  the driver it restored under (`driver=`). Before, a mature-proof recovery
  logged no driver version at all.

Current source anchors:

- `source/main_crash_artifacts.cpp`: VEH driver-crash detection;
- `source/veh_driver_fault_win32.h`: the shared CET-safe driver-fault flow;
- `source/main_service_selected_gpu_pnp.cpp` and
  `source/selected_gpu_pnp_policy.h`: exact selected-adapter evidence;
- `source/main_service_controlled_restart.cpp`: nonce/helper/startup protocol;
- `source/main_service_recovery_clock.cpp` and
  `source/main_service_recovery_ledger.cpp`: awake proof and sticky history;
- `source/main_service_lifecycle_events.cpp`,
  `source/main_service_lifecycle_apply.cpp`, and
  `source/main_service_logon_coordinator.cpp`: reducer bridge and sole automatic
  write boundary;
- `source/driver_recovery_flow.h` (bound by
  `source/main_service_driver_recovery.cpp`): arming, queueing and the single
  driver-recovery write, sequence-tested in
  `tests/driver_recovery_sequence_tests.cpp` (2026-10-22);
- `source/main_service_persist.cpp`: protected intent/nonce/lockout state;
- `source/gpu_backend_apply.cpp` and `source/main_service_apply_runtime.cpp`:
  proof-at-write boundary and active ownership updates.

Current recovery architecture last verified: 2026-07-11. The build-numbered
material below is retained only as archaeology and must not be used as an
implementation contract.

## Historical recovery designs (not current)

> **HISTORICAL BUILD 228/230 DESIGN, superseded by the nonce-bound lifecycle architecture above.**
> After a GPU device reconnect / driver upgrade / TDR, the service does **not**
> attempt to reload `nvml.dll`/`nvapi64.dll` in-process. It snapshots the active
> profile, exits the process, the SCM failure action relaunches a fresh process,
> and the startup reapply restores the profile. **Build 230 fixed the SCM
> relaunch:** the recovery exit must terminate **without reporting
> `SERVICE_STOPPED`** so the SCM's default crash-recovery path fires the
> `SC_ACTION_RESTART` action (see step 4 below). The build-228/229 design reported
> `SERVICE_STOPPED`+non-zero exit and relied on a non-crash flag the LocalSystem
> service cannot set (`ERROR_ACCESS_DENIED`), so the service stayed dead after a
> reconnect. All the
> "Build 194–227 RC1–RC9" sections below describe the **removed** in-process
> recovery and are retained only as historical context. See
> **"Build 228 — recovery rearchitected to service-process restart"** below for
> the rationale and the current code map.

### Problem

When a GPU device is physically disconnected (e.g., eGPU unplugged, device removed via driver), calling `nvmlDeviceGetTemperature` on the stale device handle causes an **access violation inside nvml.dll**. This occurs despite the handle seemingly being valid at the API boundary — the internal driver state is corrupt/revoked while the library surface is still loaded.

### NVML DLL lifecycle

- `nvml.dll` is loaded once with `LoadLibrary` at service startup.
- After a driver reset, stale NVML/NvAPI handles can access-violate. `nvmlShutdown()` on the dead driver instance is unsafe (earlier builds observed hangs at 100% CPU).
- **Recovery is by process restart**, not in-process reload — in-process reload is fundamentally unreliable: the NVIDIA user-mode DLLs stay mapped (driver-pinned), so `FreeLibrary` does not unmap them and the new on-disk DLL is never loaded; `nvmlInit` then returns `ALREADY_INITIALIZED` on a handle bound to the dead driver instance, and NvAPI's process-global UMD cannot be reloaded and must version-match the kernel driver. A fresh process is the only state that reliably re-binds a version-matched UMD to the new driver.
- The **VEH** (`green_curve_vectored_handler`) stays as the crash **detector**: on a stale-handle AV it invalidates NVML via `service_close_nvml_without_shutdown()` (no `nvmlShutdown`), increments `g_nvmlCrashCount`, and ends the faulting thread with a direct `ExitThread` call so the process survives (never an instruction-pointer rewrite; see "VEH thread exit under CET" below). The main service loop observes `crashCount>0` and calls `launch_recovery_thread()`, which now just `request_service_restart()`s.
- `nvml_ensure_ready()` still returns not-ready while `g_nvmlVhCrashed` / `nvml_crash_recovery_active()` is set (a brief pre-restart guard so other threads serve cached data). `g_serviceInitInProgress` remains a narrow bypass used by the post-restart **reapply thread** (not by any in-process reload, which is gone).
- **Invariant:** never call `nvmlShutdown()` from a stale-driver crash path or VEH handler. Use `service_close_nvml_without_shutdown()` and let a fresh process perform `nvmlInit_v2()`.

### Root cause

The `RegisterDeviceNotificationW` call was originally implemented with the wrong notification filter. It used `SERVICE_NOTIFY_STATUS_CHANGE` instead of `DEVICE_NOTIFY_SERVICE_HANDLE`:

- `SERVICE_NOTIFY_STATUS_CHANGE` only watches for service state transitions (start/stop/pause), not hardware device arrival/removal events.
- `DEVICE_NOTIFY_SERVICE_HANDLE` registers for Windows device interface notifications (GUID_DEVINTERFACE_GPU, etc.), which correctly deliver `DBT_DEVICEREMOVECOMPLETE` and `DBT_DEVICEARRIVAL` messages.

With the wrong filter, the service never received device removal/arrival notifications, so it kept calling NVML functions with the stale device handle from the original `nvmlDeviceGetHandleByIndex` call.

### Fix

1. **Correct notification filter:** Changed `RegisterDeviceNotificationW` to use `DEVICE_NOTIFY_SERVICE_HANDLE` with a `DEV_BROADCAST_DEVICEINTERFACE` filter structure, matching the documented pattern for hardware notification in Windows services.

2. **Defense-in-depth — `deviceRemoved` guards:**
   - Added a `deviceRemoved` state flag that is set when a `DBT_DEVICEREMOVECOMPLETE` notification is received.
   - `nvml_ensure_ready()` now checks `deviceRemoved` and returns an error instead of calling through to stale NVML functions.
   - `service_runtime_pulse()` (the main service loop) checks `deviceRemoved` and pauses NVML telemetry calls when the flag is set, preventing access violations during the disconnect window.

3. **Re-initialization on device arrival:**
   - When `DBT_DEVICEARRIVAL` is received, `deviceRemoved` is cleared and `launch_recovery_thread()` starts the dedicated in-process recovery thread. The SCM control thread must not call NVML/NvAPI directly.

### Driver-restart recovery (display-driver restart / driver upgrade) — restart the process

**Key invariant:** a display-driver restart utility and an in-place driver-upgrade install
restart the WDDM driver **without** sending `DBT_DEVICEREMOVEPENDING` /
`DBT_DEVICEARRIVAL`. So the device-notification path does **not** fire for the
common real-world case. The condition is instead detected by the **VEH catching
the stale-handle access violation** in nvml.dll/nvapi64.dll.

**Recovery = restart the service process.** Triggers and flow:
1. A recovery trigger fires: a VEH stale-handle crash (`g_nvmlCrashCount > 0`),
   `DBT_DEVICEARRIVAL` after a removal, a fan-pulse wedge (> 12 s), or an on-disk
   driver-version change.
2. All triggers route through the single chokepoint `launch_recovery_thread()`
   (`main_service_runtime.cpp`), which now only calls `request_service_restart()`
   (it kept the historical name because all call sites already call it).
3. `request_service_restart()` (`main.cpp`) is idempotent: it snapshots the active
   profile (`service_write_restart_reapply_snapshot()`), records the restart for
   loop protection (`service_record_restart_event()`), and signals the main loop
   to exit. It does **not** touch NVML/NvAPI.
4. The `service_main` loop's restart-exit branch terminates with `ExitProcess(1)`
   **without reporting `SERVICE_STOPPED`** and **without** the normal
   `nvml_set_fan_auto()`/`close_nvml()` teardown (those can hang on a dead driver).
   The SCM failure action (`SC_ACTION_RESTART`, 2 s/5 s/10 s, `dwResetPeriod` 10 min)
   relaunches us.
   **Critical invariant (build 230 — this was the build-228/229 bug):** the SCM
   queues `SC_ACTION_RESTART` *by default* **only** when the process dies *without*
   reporting `SERVICE_STOPPED`. Reporting `SERVICE_STOPPED` (even with a non-zero
   `dwWin32ExitCode`) looks *graceful* and is restarted only if the service opted
   into `SERVICE_CONFIG_FAILURE_ACTIONS_FLAG` /
   `fFailureActionsOnNonCrashFailures = TRUE`. That flag **cannot be set by the
   running service** — the `LocalSystem` token lacks `SERVICE_CHANGE_CONFIG` on its
   own service object (only `BA`/Administrators have `DC` in the default service
   DACL), so `ChangeServiceConfig2()` returns `ERROR_ACCESS_DENIED` at startup. So
   the recovery exit must NOT report `SERVICE_STOPPED`; it just terminates and lets
   the SCM's default crash-recovery path fire — needing only the
   `SC_ACTION_RESTART` actions, which are set at **install** (elevated/admin).
   - The failure actions + the (secondary, defense-in-depth) non-crash flag are
     configured by `service_configure_failure_actions()`, called at install AND at
     every service start by `service_ensure_failure_actions_configured()` — but the
     startup call is best-effort and silently `ERROR_ACCESS_DENIED` for LocalSystem;
     **install is the authoritative place.** Upgrading an already-installed service
     therefore requires a (re)install to pick up failure-action changes.
   - A normal/user stop is exempt: the graceful-shutdown path reports
     `SERVICE_STOPPED` with `dwWin32ExitCode = NO_ERROR`, so even with the flag set
     it is never auto-restarted.
5. The fresh process maps clean (possibly new) driver DLLs and the startup
   coordinator waits for the driver to be ready, logs the loaded
   `nvml.dll`/`nvapi64.dll` versions, then either re-applies the restart snapshot
   or resets before reconciling the active session profile.
6. **Restart-loop protection (persisted):** `service_record_restart_event()` /
   `service_count_recent_restarts()` keep a small on-disk ring of recent restart
   ticks (`%LOCALAPPDATA%\Green Curve\service_restart_history.bin`; for the
   LocalSystem service this is the SYSTEM profile's LocalAppData — see
   `resolve_service_machine_data_dir()`). If a fresh
   process sees ≥ `SERVICE_RESTART_LOOP_THRESHOLD` (5) restarts within
   `SERVICE_RESTART_LOOP_WINDOW_MS` (5 min), startup reapply goes **DORMANT**
   (F-REL-2): it skips re-applying to break the snapshot→apply→crash→restart loop
   but **retains the snapshot** (the user's profile is not discarded) and keeps the
   restart history. Re-arm is automatic: either the 5-min window ages the recent
   restarts out (driver settled) so the next fresh process reapplies, or a genuine
   `DBT_DEVICEARRIVAL` (driver (re)install) calls `service_clear_restart_history()`
   to force re-arm on the next process. The user can also apply manually via the
   GUI while dormant. An in-memory counter cannot do this because it resets on
   every restart. VEH minidumps are rotated (`service_rotate_minidumps(10)` at each
   service start) so a sustained loop cannot fill the disk.

`nvml_crash_recovery_active()` (`main.cpp`, 15 s window) still gates
SNAPSHOT/TELEMETRY/APPLY/RESET handlers and `hardware_initialize()` to serve
cached data / reject writes during the brief pre-restart transitional window.

**Traps (do not reintroduce):**
- Do NOT call `nvmlShutdown()` / `nvml_set_fan_auto()` / `close_nvml()` on the
  restart-exit path or in the VEH — they can hang at 100% CPU on a dead driver.
- Do NOT do blocking work in the SCM `service_control_handler_ex` device-event
  handlers — they run on the SCM control thread; just set flags / request restart.
- Do NOT reintroduce in-process NVML/NvAPI reload for driver-change recovery — it
  cannot pick up the new driver (DLLs stay mapped; UMD/KMD version mismatch).

### Build 228 — recovery rearchitected to service-process restart

**Symptom:** after a GPU device reconnect / driver-upgrade install (which replaces
all driver files), the service could no longer talk to NVML/NvAPI and lost all
functionality. Applying the OC profile **without** such an event was 100% stable.

**Root cause (independent of the prior project history, which corroborates it):**
in-process reload of `nvml.dll`/`nvapi64.dll` cannot recover a driver change.
The NVIDIA user-mode DLLs are driver-pinned/threaded, so `FreeLibrary` does not
unmap them and the follow-up `LoadLibrary` returns the **old** image; `nvmlInit`
then returns `ALREADY_INITIALIZED` on a handle bound to the dead driver instance.
NvAPI (which performs the VF-curve writes) is entangled with the process-global
NVIDIA UMD stack (DXGI/D3DKMT → `nvldumdx`/`nvwgf2umx` …) which is a process-wide
singleton that cannot be force-reloaded and must version-match the kernel driver.
A **fresh process** is the only state that reliably re-binds a version-matched UMD
to the new driver — i.e. the known-stable fresh-boot path. (Builds 182/183 reached
the same conclusion; build 186 reverted to in-process for UX, and RC1–RC9 never
made it work.)

**Change:** removed the entire in-process recovery (`service_recover_gpu_connection`
Phase A–E, `service_recovery_thread_proc`, `service_safe_close_nvml/nvapi`, the
recovery-thread hang/heartbeat watchdog) and routed every trigger to a controlled
**process restart** (see the flow above). The VEH stays as the crash detector; the
post-restart reapply machinery (`service_reapply_thread_proc` /
`service_check_reapply_thread_health`) and the snapshot/startup-reapply path are
kept (they re-apply settings on a healthy process). Added per-trigger version-delta
+ restart-decision logging and persisted restart-loop protection. `build.py` FP-06
checks were inverted to assert the restart contract; FP-08-001..004 (which tested
the removed in-process internals) were deleted.

**The "Build 194–227 RC1–RC9" sections below are historical** — they document the
in-process recovery that build 228 removed. Keep them only for archaeology.

### Build 194 — recovery wedge fix (in-process recovery no longer wedges after device reconnect or driver upgrade)

**Symptoms observed in build 193** (see `logs/greencurve_debug.txt`, 2026-06-01 16:12
session): after a device reconnect or driver-upgrade install, the service entered
a permanent recovery loop. `service_recover_gpu_connection()` logged "phase D:
re-initializing GPU state" but the next line was always `service_main: fan pulse
wedged for N ms`, with N growing by ~3 s per iteration (17766 → 20797 → 23813 → 26828
→ 29844 → 32859). The GUI continually saw `crash recovery active, skipping
hardware_initialize` snapshots and no apply/reset would work.

**Root causes** (all fixed in build 194):

1. **RC1 — Phase C cleared the safety guard that Phase D needed.**
   The old Phase C did `g_nvmlCrashCount = 0; g_nvmlCrashTickMs = 0;
   g_serviceGpuRecovering = 0;` so the recovery's own `nvml_ensure_ready()` could
   run. But Phase D's `hardware_initialize()` relies on `nvml_crash_recovery_active()`
   returning true to skip `refresh_global_state()` (which would wedge on a
   still-transitional driver). Clearing the guard made `refresh_global_state()`
   run, and it wedged.
   - **Fix:** Keep the broader crash-recovery safety guard SET throughout Phase C/D.
     Add a separate `g_serviceInitInProgress` flag so the recovery's own calls to
     `nvml_ensure_ready()` and `nvapi_qi()` bypass the safety-guard early-return.
     The guard is now only cleared in Phase E (after the reapply succeeds), at
     the same time `g_serviceInitInProgress` is cleared.

2. **RC2 — wedged recovery produced a ~3 s recovery-loop storm.**
   The wedge watchdog, main-loop monitor, and `service_runtime_pulse()` each
   independently called `launch_recovery_thread()` when a previous recovery
   wedged. With no cooldown, a single stuck recovery spawned a new one every ~3 s.
   - **Fix:** Add `g_serviceLastRecoveryAttemptMs` + `SERVICE_RECOVERY_RELAUNCH_INTERVAL_MS`
     (10 s) in `launch_recovery_thread()`. A second launch within 10 s logs
     "cooldown active" and returns. 10 s is well below the 15 s crash-recovery
     window so it does not suppress the legitimate single recovery on a fresh
     reconnect.

3. **RC3 — apply/reset failure wiped the active desired.**
   The old `service_apply_desired_settings` and `service_reset_all` unconditionally
   did `g_serviceHasActiveDesired = false; memset(&g_serviceActiveDesired, 0, ...)`
   on any failure. A single transient apply (e.g. mid-recovery) wiped the
   in-memory profile, so the next recovery had nothing to reapply and the service
   was stuck in "crash recovery active, skipping hardware_initialize" forever.
   - **Fix:** `service_apply_desired_settings` no longer clears the active desired
     on failure (logs "preserving active desired" instead). `service_reset_all`
     still clears on success but writes the disk snapshot on partial failure.
     `service_reapply_desired_preserving_intent` always calls
     `service_write_restart_reapply_snapshot()` as a safety net.

4. **RC4 — `FreeLibrary`+`LoadLibrary` may not pick up replaced on-disk driver files.**
   After a driver upgrade, the in-process `nvml.dll`/`nvapi64.dll` is the old
   version and the on-disk file is the new one. A plain `FreeLibrary` + `LoadLibrary`
   may return the old module because the loader's mapping table still references it.
   - **Fix:** Add `service_nvml_disk_version_changed()` /
     `service_nvapi_disk_version_changed()` that compare the in-process module's
     `GetModuleFileNameW` + `GetFileVersionInfo` against the on-disk
     `%SystemRoot%\System32\nvml.dll` / `nvapi64.dll` version. Called at the start
     of Phase B in `service_recover_gpu_connection` and in the `DBT_DEVICEARRIVAL`
     handler. When a version mismatch is detected, the log includes both versions
     so post-mortem analysis can confirm the upgrade happened. The actual reload
     is performed by the subsequent `service_safe_close_*` + Phase C `LoadLibrary`,
     which is sufficient for the in-place-replace case (the installer overwrites
     the on-disk file; the loader's mapping table reference is released by
     `FreeLibrary`). `version.lib` is now linked into both `greencurve.exe` and
     `greencurve-service.exe`.
   - **Corrected 2026-10-22:** that "in-process" read was a PATH read, so after
     an in-place replace both sides read the new file and the detector could
     not fire; it now reads the mapped image's own resource, and the NvAPI disk
     side follows the loader's module walk. See "NVAPI module selection per
     architecture" above.

**New globals** (declared in `app_shared.h`, defined in `app_shared.cpp`):
- `g_serviceInitInProgress` (volatile LONG): 1 while the recovery's own re-init
  is in progress (Phase C/D). Checked by `nvml_ensure_ready()` and `nvapi_qi()` to
  bypass the safety-guard early-return only for the recovery thread.
- `g_serviceLastRecoveryAttemptMs` (volatile ULONGLONG): timestamp of the most
  recent `launch_recovery_thread()` call. Used by the 10 s cooldown.

**Verification** (build 194):
- `python build.py` clean (no new errors or warnings; the pre-existing
  `__guard_check_icall_fptr` duplicate-symbol LTO warning is unchanged).
- `python build.py --test` passes all source regression checks (including the
  new RC1-RC4 checks under "FP-08-001").
- `python build.py --test --asan` passes all regression checks under
  AddressSanitizer.
- Manual verification deferred to a live device-reconnect / driver-upgrade test
  on a real machine.

### Build 195 — VEH / launch-side recovery cleanup (service survives a VEH crash of the recovery thread)

**Symptoms observed in build 194** (see `logs/greencurve_debug.txt`,
2026-06-01 17:23–17:25 session, after the RC1–RC4 fixes shipped): the
recovery loop is gone, but the service is still permanently wedged
after a single VEH crash. Log excerpt:

- `17:23:53.725` — `launch_recovery_thread: creating recovery thread (lastAttemptMs=0)` (tid=4076)
- `17:23:53.728–17:23:53.991` — Phase A, B, C succeed; `nvml_ensure_ready() succeeded on attempt 1`; `hardware_initialize() succeeded (populated=128)`
- `17:23:54.000` — `service_apply_desired_settings: interactive=0 gpu=0 exclude=0 mem=3000 power=100 fanMode=2 lockCi=76 lockMHz=2962 curvePoints=53` — last log line from the recovery thread before it dies
- `17:23:54.000–17:23:58.747` — 4.7 s silence. Recovery thread blocked inside `apply_desired_settings_service` (a `Sleep(1000)` floor plus a 25-pass curve correction loop with NVAPI `setControl` / `nvml_set_clock_offset_domain` calls).
- `17:23:58.747` — `service_runtime_pulse: new VEH crash detected, launching in-process recovery (crashCount=2)`. A VEH crash on a *different* thread (fan runtime / main loop) fires; the VEH `ExitThread(0)`s the crashing thread. The check at `main_service_runtime.cpp:751` finds `g_serviceGpuRecovering != 0` (set by the old, now-dead recovery thread) and **skips forever**.
- `17:23:58.747+` — `launch_recovery_thread: recovery already in progress, skipping` every ~1–2 s. `crashCount` increments 2 → 3 → 4 → 5; no new recovery is ever launched. The 10 s cooldown (RC2) is correct but never reached because the stuck-flag check fires first.

**Root cause** (new in build 194's new log evidence, fixed in build 195):

The VEH in `main_crash_artifacts.cpp` `green_curve_vectored_handler` is a
process-wide VEH that `ExitThread(0)`s **any** thread that access-violates
inside `nvml.dll` / `nvapi64.dll`. It does not know which thread it is
killing, and it does **not** touch the recovery flags
(`g_serviceGpuRecovering`, `g_nvapiRecoveryInProgress`,
`g_serviceInitInProgress`). If the VEH kills the recovery thread
mid-Phase-D's `service_apply_desired_settings()` call, those three flags
are stuck at 1 forever, and the `g_serviceRuntimeLock` mutex is
abandoned. No code path clears the stuck flags after a VEH kill. The
service is permanently wedged in "recovery already in progress, skipping"
state — only a process restart recovers it.

The apply path is the longest-running thread in the service on a
still-transitional driver: a `Sleep(1000)` floor at
`gpu_backend_apply.cpp:62`, plus an up-to-25-pass curve correction
loop, plus unbounded NVML/NVAPI readback/verify loops. With Phase D
holding `g_serviceRuntimeLock` and `g_serviceGpuRecovering=1` for the
entire 2–15+ second apply window, a second VEH crash on a different
thread is statistically likely to land inside the same apply window —
and the recovery thread is killed by `ExitThread(0)` with the flags
stuck.

**Three fixes** (build 195):

1. **RC5a — VEH clears stuck recovery flags when it kills the recovery thread.**
   Add two new globals to `app_shared.h` / `app_shared.cpp`:
   `g_serviceRecoveryThreadId` (volatile DWORD, mirroring the existing
   `g_fanRuntimeThreadId` pattern at `main.cpp:15`) and
   `g_serviceRecoveryThreadHandle` (volatile HANDLE). In
   `green_curve_vectored_handler`, after the existing
   `g_nvmlCrashCount++` / `InterlockedExchange(&g_nvmlVhCrashed, 1)`
   block and before the `ExitThread` pivot, add a
   `GetCurrentThreadId() == g_serviceRecoveryThreadId` check that
   clears all three stuck recovery flags and the handle. All three
   stores are `InterlockedExchange` (lock-free, VEH-safe). The
   log line `VEH: recovery thread (tid=N) killed, cleared stuck
   recovery flags` confirms the cleanup ran. `g_serviceRuntimeLock`
   is still abandoned by the dead thread, but
   `lock_service_runtime()` already handles `WAIT_ABANDONED`
   correctly (resets owner-TID and depth to the new owner at
   `main_service_runtime.cpp:952-964`).

2. **RC5b — `launch_recovery_thread` defensively detects a dead previous recovery thread.**
   The recovery thread's handle is no longer `CloseHandle`'d
   immediately after `CreateThread`; it is stored in
   `g_serviceRecoveryThreadHandle` so the next launch can detect a
   dead previous recovery thread. In `launch_recovery_thread()`, before
   the `g_serviceGpuRecovering` early-return, do a non-blocking
   `WaitForSingleObject(g_serviceRecoveryThreadHandle, 0)`. If
   signaled, the previous thread is dead — close the handle and
   clear the three stuck flags defensively. This is the backstop for
   any non-VEH kill (e.g. a future `TerminateThread` by a watchdog,
   or a crash in a non-`nvml.dll`/`nvapi64.dll` DLL that the VEH
   did not handle). The recovery thread's normal-exit path clears
   `g_serviceRecoveryThreadId` (the handle is closed lazily by
   either the next `launch_recovery_thread` call or RC5a's VEH-side
   cleanup).

3. **RC5c — Phase D defers the reapply to the queued reapply worker.**
   Replace the inline `service_reapply_desired_preserving_intent()`
   call in `service_recover_gpu_connection()` Phase D with
   `service_queue_recovery_reapply("driver recovery",
   NVML_CRASH_RECOVERY_WINDOW_MS + 1000)` (16 s). The queued reapply
   worker (`main_service_runtime.cpp:190`) already exists, already
   has timeouts + retries, and runs in the main service loop context
   where a VEH crash on any thread (fan runtime, main loop, the
   worker itself) cannot kill the recovery thread. The 16 s delay is
   the `NVML_CRASH_RECOVERY_WINDOW_MS` (15 s) safety window plus 1 s
   margin — the worker bails on `nvml_crash_recovery_active()` for
   the first 15 s, so the first successful attempt lands at 16 s
   when the safety window has just expired. If the desired was
   loaded from the disk snapshot (no in-memory `g_serviceHasActiveDesired`),
   the recovery thread promotes it to in-memory before queueing so
   `service_queue_recovery_reapply()` does not bail on the
   `!g_serviceHasActiveDesired` early-return. Behavior change: settings
   reappear ~16 s after a device reconnect instead of inline, but
   they appear reliably (today: appear immediately or never).

**New globals** (declared in `app_shared.h`, defined in `app_shared.cpp`):
- `g_serviceRecoveryThreadId` (volatile DWORD): TID of the live
  recovery thread (0 if none). Set by `service_recovery_thread_proc`
  on entry, cleared on normal return. Used by the VEH (RC5a) to
  detect when it is killing the recovery thread.
- `g_serviceRecoveryThreadHandle` (volatile HANDLE): HANDLE of the
  live recovery thread (nullptr if none). Set by
  `launch_recovery_thread` after `CreateThread` succeeds. Closed
  lazily by either the next `launch_recovery_thread` call (RC5b) or
  the VEH-side cleanup (RC5a) if a VEH crash lands first.

**Verification** (build 195):
- `python build.py` clean (no new errors or warnings; the pre-existing
  `__guard_check_icall_fptr` duplicate-symbol LTO warning is
  unchanged).
- `python build.py --test` passes all source regression checks
  (including the new RC5a/RC5b/RC5c checks under "FP-08-002").
- `python build.py --test --asan` passes all regression checks under
  AddressSanitizer.
- Manual verification deferred to a live device-reconnect /
  driver-upgrade test on a real machine.

### Build 197 — serialize recovery with Apply via runtime lock (in-process recovery's Phase B close is now lock-serialized with the pipe-server APPLY path)

**Symptoms observed in build 196** (see `logs/greencurve_debug.txt`,
2026-06-01 18:14–18:18 session, after the RC5a/RC5b/RC5c fixes shipped):
the recovery loop is stable, but **a setting-apply after a successful
recovery reapply still fails**, with the lock tail stuck at stock
2482 MHz instead of the requested 2962 MHz and a `Fan control change
failed: Failed to start fan curve maintenance` error. The user-facing
log (`logs/greencurve_log.txt` 18:16:25) reports:

- `Summary: Setting apply reported one or more failures`
- `Live GPU offset state: uniform 0 MHz`
- `Populated points: 128`
- `Lock tail verified at 2482 MHz @ 925 mV` (target was 2962 MHz)

Log excerpt (debug log):
- `18:15:01.464` — `service_apply_desired_settings: interactive=1 gpu=0 exclude=0 mem=3000 power=100 fanMode=2 lockCi=76 lockMHz=2962 curvePoints=53` — first Apply after a previous recovery succeeded; tail bookends settled at ci76=2962.
- `18:16:21.034` — `service_apply_desired_settings: interactive=1 gpu=0 exclude=0 mem=3000 power=100 fanMode=2 lockCi=76 lockMHz=2962 curvePoints=53` — second Apply starts; parameters identical to the first.
- `18:16:22.143` — `service recovery monitor: main loop launching in-process recovery (crashCount=3 pending=0)` — VEH crash on a different thread queues a recovery while the second Apply is still running.
- `18:16:22.145` — Recovery thread: Phase A (stop fan), then Phase B `service_safe_close_nvml: closing NVML (no shutdown)` + `service_safe_close_nvapi: closing NvAPI` — **both run WITHOUT `g_serviceRuntimeLock` held**.
- `18:16:22.190` — Apply (still holds the lock from the start of the request at `main_service_server.cpp:649`): `vf_curve_global_gpu_offset_supported: no backend or not writable`; `current_applied_gpu_offset_mhz: not Blackwell, returning NVML offset=0 kHz -> 0 MHz`; `apply_desired_settings: hasGpuOffset=1 gpuOffsetMHz=0 family=blackwell backend=<none> bestGuess=0 read=0 write=0`.
- `18:16:22.206` — Apply: `apply phase: apply: VF curve batch write`; correction pass computes `target=2962 MHz offset=480000 live=2482 offs=0` for ci=74..126 — `offs=0` for every point because the backend is gone.
- `18:16:22.364` — Apply: `apply curve: settled refresh failed after curve batch`.
- All 25 correction passes complete with `offs=0`; user sees `Lock tail verified at 2482 MHz @ 925 mV` and `Fan control change failed: Failed to start fan curve maintenance`.

**Root cause** (new in build 196's new log evidence, fixed in build 197):

The recovery thread's `service_recover_gpu_connection()` previously took
`g_serviceRuntimeLock` only at the **start of Phase C** (the re-init
phase). Phases A (stop fan) and B (close stale NVML/NvAPI handles) ran
**without the lock**. The pipe-server APPLY path takes the lock at
`main_service_server.cpp:649` and holds it across
`service_prepare_requested_gpu` + `service_apply_desired_settings` (the
apply takes 2–15+ seconds on a still-transitional driver: `Sleep(1000)`
floor at `gpu_backend_apply.cpp:62`, up-to-25-pass correction loop at
`gpu_backend_apply.cpp:741-934`, ~150-160 ms per
`read_live_curve_snapshot_settled(6, 25, ...)` at
`gpu_backend.cpp:825-852`, 5 s `WaitForSingleObject` on `nvidia-smi`
fallback, since moved to `gpu_backend_power.cpp`). Line numbers in this
historical appendix predate several shard splits — treat them as pointers to
the function, not to the line.

When a VEH-detected crash fires on a different thread during an
in-flight apply, `launch_recovery_thread()` is called and the recovery
thread tears down NVML/NvAPI under the apply's feet:

- The apply is mid-`service_apply_desired_settings()`, holding the lock.
- The recovery thread does NOT take the lock (Phase A/B are pre-lock).
- Recovery's `service_safe_close_nvml()` calls `FreeLibrary(nvml.dll)`
  and zeros the cached function pointers in `g_nvml_api`. The
  `nvml.dll` module mapping is gone.
- The apply, holding the lock, calls `vf_curve_global_gpu_offset_supported()`
  which checks the backend state and logs `no backend or not writable`.
- The apply's `read_live_curve_snapshot_settled()` calls return
  defaults; the apply's `apply_curve_offsets()` writes through NVAPI,
  which is also gone — every write silently fails.
- The correction loop runs 25 times, every time seeing `offs=0` (no
  backend), every write going to the closed NVAPI. Lock tail stays at
  stock 2482 MHz.
- The fan curve maintenance thread is started by Phase D / Phase E
  AFTER the lock is released, but the underlying NVML is gone, so
  `g_service.fanCurveRuntimeActive` is never set and the apply reports
  `Fan control change failed: Failed to start fan curve maintenance`.

The wedge watchdog in the main loop (`main_service_server.cpp:1017-1029`)
also had this same race: it `TerminateThread`'d the wedged fan thread,
then briefly checked the lock for orphaning, then **pre-emptively
called `service_safe_close_nvml()`** to free the stale module before
launching the recovery thread. That close also ran without the lock and
could race a concurrent apply.

**Three fixes** (build 197, RC6a + RC6b + RC6c/RC6d):

1. **RC6a — `service_recover_gpu_connection()` takes `g_serviceRuntimeLock`
   at the start of Phase A (before the Phase B close).** The lock is
   held through all of Phases A, B, C, D, E. The redundant
   `lock_service_runtime()` at the start of Phase C is removed
   (Phase C re-uses the Phase A acquisition). All early-return
   `unlock_service_runtime()` cleanup paths and the final Phase E
   `unlock_service_runtime()` are preserved unchanged. The function-
   level comment above the function is updated to reflect the new
   lock discipline and the function-level source regression check
   (RC6c) asserts the comment block references the RC6 fix.
   `stop_service_fan_runtime_thread()` (`main_service_runtime.cpp:1611`)
   already handles being called with the lock held (releases/retakes
   around `WaitForSingleObject` on the fan thread) — no change needed.

2. **RC6b — main loop wedge watchdog no longer pre-emptively closes
   NVML before launching the recovery thread.** The
   `service_safe_close_nvml()` call at `main_service_server.cpp:1027`
   (between the orphan-self-test pair and `launch_recovery_thread()`)
   is removed. The recovery thread (RC6a) now owns the NVML/NvAPI
   close in Phase B under the lock. The wedge watchdog keeps the brief
   `lock_service_runtime()` / `unlock_service_runtime()` orphan self-
   test (it correctly detects and the `WAIT_ABANDONED` handling at
   `main_service_runtime.cpp:952-964` resets the owner-TID and depth
   when a `TerminateThread` orphaned the lock). The main loop's
   pre-emptive close is now both redundant (the recovery thread does
   it) and racy (it ran without the lock, racing a concurrent apply).

3. **RC6c — FP-08-003 source regression checks** in `build.py`
   (added in the same commit):
   - **RC6c-1:** assert the function-level comment block above
     `service_recover_gpu_connection()` references the RC6 fix
     (regex match in a 12-line window).
   - **RC6c-2:** extract the function body (regex
     `r"static bool service_recover_gpu_connection\(\)\s*\{(.*?)(?=\nstatic\s|\Z)"`),
     count `lock_service_runtime();` calls **before** the first
     `service_safe_close_nvml();` (using a negative lookbehind to
     avoid matching the substring inside `unlock_service_runtime();`),
     and assert the count is exactly 1. The function legitimately has
     additional `lock_service_runtime();` calls **after** the Phase B
     close (the `nvml_ensure_ready()` retry loop's
     drop-during-Sleep re-acquire pattern at line ~631), so the
     "before close" window is the right invariant.
   - **RC6c-3:** assert the position of that single pre-close
     `lock_service_runtime();` is **before** the
     `service_safe_close_nvml();` position (i.e. the Phase A lock
     comes before the Phase B close, in source order).
   - **RC6c-4:** locate the wedge-watchdog block in
     `main_service_server.cpp` (regex
     `r"fan pulse wedged for[^\n]*\n.*?launch_recovery_thread\(\);"`)
     and assert it does NOT contain `service_safe_close_nvml();`.
4. **RC6d — hermetic compiled test for lock-serialization.** A new
   test case in the `fan_curve_regression.cpp` harness: two
   `CreateThread` instances against a fresh local `CRITICAL_SECTION`
   (not the production `g_serviceRuntimeLock`, which is created
   lazily by `ensure_service_runtime_lock()` and may be in an
   undefined state in a hermetic test). Each thread enters the CS,
   sleeps 200 ms, leaves. The test measures wall-clock time from
   `QueryPerformanceCounter` before `CreateThread` to after
   `WaitForMultipleObjects(TRUE)` with microsecond resolution (using
   `QueryPerformanceCounter` + `QueryPerformanceFrequency` because
   `GetTickCount` has ~15.6 ms resolution on Windows which would
   make the 400 ms threshold very flaky). Asserts:
   - `maxConcurrent` (peak count of threads simultaneously inside
     the CS) is exactly 1 (otherwise the CS is broken).
   - `finalCount` is 0 (both threads released the CS).
   - Total wall-clock time is >= 350 ms (400 ms expected — 2 * 200 ms
     sleeps — minus 50 ms slop for tick resolution and scheduler
     noise). Without serialization, the threads would overlap and the
     total would be ~200 ms, failing the threshold.
   This is a supplement to the deterministic RC6c source regression
   checks. Together they prove: (a) the production code's lock
   discipline has the correct shape (RC6c), and (b) the underlying
   lock infrastructure actually serializes (RC6d). The test adds
   ~400 ms to the regression test runtime.

**Verification** (build 197):
- `python build.py` clean (no new errors or warnings; the pre-existing
  `__guard_check_icall_fptr` duplicate-symbol LTO warning is
  unchanged).
- `python build.py --test` passes all source regression checks
  (including the new RC6a/RC6b/RC6c checks under "FP-08-003" and the
  RC6d lock-serialization compiled test).
- `python build.py --test --asan` passes all regression checks under
  AddressSanitizer.
- Manual verification deferred to a live device-reconnect /
  driver-upgrade test on a real machine.

### Build 198 RC7 — Recovery reapply moved to dedicated thread

**Problem:** After GPU device reconnect, the reapply ran on the main service
loop thread (`service_maybe_run_recovery_reapply`).  If NVML/NvAPI writes
crashed (transitional driver), VEH killed the main loop → service stopped →
SCM restarted → reapply never completed.  GUI falsely showed "settings active"
even though hardware was at stock.

**Fix (7 changes):**
1. `service_maybe_run_recovery_reapply()` rewritten as
   `service_maybe_launch_recovery_reapply_thread()` — creates a **dedicated
   thread** for the apply.  VEH kills only the reapply thread, not the main loop.
2. Added `g_serviceReapplyInProgress` flag + `ServiceSnapshot::serviceReapplyInProgress`
   — GUI shows "reapplying..." instead of misleading "settings active".
3. Phase C logs loaded NVML/NvAPI versions after forced reload.
4. Phase E re-registers `RegisterDeviceNotification` via
   `service_reregister_device_notification()`.
5. Disk snapshot is preserved on final reapply failure (safety net).
6. Reapply thread logs full intent, per-attempt results, and driver
   responsiveness.
7. Adaptive retry delay: 1s if NVML temperature read succeeds, 5s otherwise.

### Build 199 RC8 — Fix VEH-killed reapply thread, crash loop detection, Phase C retries

**Problems (build 198):**
After the reapply thread was VEH-killed during a transitional driver state (post
device-reconnect or driver-upgrade), two bugs left the service non-functional:

1. **`g_serviceInitInProgress` stuck.**  The VEH RC7 cleanup at
   `main_crash_artifacts.cpp` cleared the thread handle and TID but did **not**
   clear `g_serviceInitInProgress`.  The reapply thread had set it at
   `main_service_runtime.cpp:241` to bypass the crash-recovery guard; with it
   stuck at 1, `nvml_ensure_ready()` at `main_runtime_nvml.cpp:771` skipped the
   `nvml_crash_recovery_active()` check, disabling crash protection until the
   next recovery's Phase E cleared it.

2. **VEH-killed reapply thread treated as success.**  The VEH redirects crashing
   threads to `ExitThread(0)` → exit code 0.  The health check at
   `main_service_runtime.cpp:443` treated `exitCode == 0` as success and cleared
   `g_serviceReapplyInProgress`.  The retry-re-queue logic at lines 448-463 was
   inside `else if (exitCode != 0)` (line 445), so it **never ran** for VEH-killed
   threads — the reapply was silently dropped with no retry and no log trace.

3. **No crash loop limit on recovery cycles.**  The existing
   `record_driver_recovery()` / `count_recent_driver_recoveries()` /
   `MAX_RECOVERIES_BEFORE_BACKOFF = 3` mechanism (5-min window) was only called
   from `service_check_oc_persistence()` — the **TDR path** — not from the
   recovery flow itself.  The crash-recovery-reapply loop ran unboundedly.

4. **Phase C retry count too low.**  5 attempts × 500ms = only 2.5s for both
   `nvml_ensure_ready()` and `nvapi_init()` retry loops.

5. **Reapply thread early-exit paths leaked `g_serviceInitInProgress`.**  Two
   early-return paths (device removed, no desired settings) returned without
   clearing the flag.

**Fixes (7 changes, build 199 RC8a–RC8g):**

1. **RC8a — VEH reapply cleanup clears `g_serviceInitInProgress`**
   (`main_crash_artifacts.cpp`): Added
   `InterlockedExchange(&g_serviceInitInProgress, 0)` in the RC7 reapply thread
   kill block, right after clearing `g_serviceReapplyThreadId`.

2. **RC8b — Reapply thread early-exit paths clear `g_serviceInitInProgress`**
   (`main_service_runtime.cpp:210, 222`): Added the same clear before both
   early-return blocks.

3. **RC8c — VEH-kill detection in reapply health check**
   (`main_service_runtime.cpp:443-468`): Restructured the exit-code handling so
   `exitCode == 0` AND `g_serviceReapplyInProgress` still set means VEH-killed
   → retry instead of silently accepting.

4. **RC8d — Crash loop detection wired into recovery flow**
   (`main_service_runtime.cpp:757, 1054-1060, 169`):
   - `record_driver_recovery()` called at Phase A start (after lock acquisition).
   - Loop detection check before Phase D queues the reapply: if
     `count_recent_driver_recoveries() >= MAX_RECOVERIES_BEFORE_BACKOFF`, clear
     `g_serviceHasActiveDesired` and skip the reapply.
   - Defense-in-depth in `service_queue_recovery_reapply()`.

5. **RC8e — Phase C retry count increased from 5 to 10**
   (`main_service_runtime.cpp:922, 950`): Both `nvml_ensure_ready()` and
   `nvapi_init()` retry loops now try up to 10 attempts (5s total).

6. **RC8f — Extended reapply delay after repeated crashes**
   (`main_service_runtime.cpp:1055`): If `g_nvmlCrashCount > 1`, use 30s
   delay instead of 16s.

7. **RC8g — Temperature probe after Phase C** (`main_service_runtime.cpp:978`):
   Lightweight NVML temperature read after version logging to verify handles
   are functional. Diagnostic only — does not fail the recovery.

**Verification:**
- `python build.py --check` — both binaries compile cleanly.
- `python build.py --test` — all source regression checks pass (existing
  FP-08-001/002/003 + new FP-08-004 RC8a–RC8g).
- Manual verification: apply OC settings, trigger a display-driver restart, verify
  debug log shows recovery completes and settings reapplied.  If reapply
  crashes, crash loop detection fires after 3 recoveries in 5 min and breaks
  the loop.

### Historical Build 228 source map

- `source/gpu_backend.cpp` / `source/gpu_backend_apply.cpp`: VF-curve read/write, fan/clock operations, service-side apply flow, `lastApplyUsedGpuOffset` flag
- `source/gpu_backend_power.cpp`: the power-target read/write pair, split out of `gpu_backend.cpp` at its size ratchet and `#include`d from the position it occupied (see the power-target section)
- `source/gpu_backend_reset_baseline.cpp`: the reset-to-stock-baseline step every profile-switching Apply runs first
- `source/gpu_core.h` / `source/vf_backends.cpp`: `VfBackendSpec`, `GpuFamily`, `VFCurvePoint`, `DesiredSettings`, `ServiceSnapshot`, NVAPI/NVML type definitions, shared architecture-to-backend mapping
- `source/main_gpu_front.cpp`: Windows NVAPI metadata read/logging, backend selection, same-PCI last-known-backend retention
- `source/main_gpu_state.cpp`: Selective offset detection (`detect_live_selective_gpu_offset_state`, `live_selective_gpu_offset_matches_requested_shape`)
- `source/main_tail_diagnostics.cpp`: GUI-side full-tail drift diagnostics
- `source/main_state_sync.cpp`: `populate_service_snapshot`, `apply_service_snapshot_to_app`, `hardware_initialize`
- `source/main_crash_artifacts.cpp` `green_curve_vectored_handler`: VEH crash **detector** — invalidates NVML via `service_close_nvml_without_shutdown()`, increments `g_nvmlCrashCount`, `ExitThread`s the faulting thread; keeps the RC7/RC8a reapply-thread cleanup (build 228 removed the RC5a recovery-thread cleanup since the recovery thread is gone)
- `source/main_service_recovery.cpp`: startup coordinator and restart-snapshot reapply selection
- `source/main_service_runtime.cpp`: `launch_recovery_thread()` (now just `request_service_restart`), `service_reapply_thread_proc` / `service_check_reapply_thread_health` (event-driven reapply: post-restart / resume / logon retries — NOT drift); `service_nvml/nvapi_disk_version_changed` (version-change detect, diagnostic only) now live in `source/main_service_driver_version.cpp`
- (removed in 0.18) `source/main_service_vf_drift.cpp` — the continuous `service_check_active_vf_drift_monitor` is gone; no periodic drift correction exists
- `source/main.cpp`: `request_service_restart()` (snapshot + record + signal exit, no NVML), `g_serviceRestartRequested`
- `source/main_service_server.cpp`: `service_main` restart-exit branch (non-zero `ExitProcess`, no NVML teardown), `service_configure_failure_actions` / `service_ensure_failure_actions_configured` (SCM auto-restart at install + every start), device-event handler, fan-pulse wedge watchdog → `request_service_restart`
- `source/app_shared.h`: `ServiceSnapshot::serviceReapplyInProgress` — GUI-facing reapply status flag (build 198 RC7)

### Build 227 RC9 rev.2 — Phase C no longer makes device-level calls, recovery thread heartbeat watchdog

**Problem (RC9 v1):** The `setjmp`/`longjmp` crash guard did not work with the
llvm-mingw (MinGW) toolchain.  The VEH called `longjmp` but the recovery
thread still died (lock abandoned).  Additionally, the temperature probe is a
blocking kernel-mode call that can **hang** (not just AV) — VEH cannot detect
hangs.

**Revised approach:** Phase C now skips ALL device-level NVML/NvAPI calls
(temperature probe, nvapi_enum_gpu).  After loading libraries and initializing
sessions, it proceeds directly to Phase D (`hardware_initialize`).  A recovery
thread heartbeat (`g_serviceRecoveryHeartbeatMs` stamped before and after
Phase D) lets the main-loop watchdog detect hangs: if the heartbeat is stale
for > 30s, `TerminateThread` kills the stuck recovery thread, the abandoned
`g_serviceRuntimeLock` is recovered, and recovery retries.

**Fixes (build 227, RC9 rev.2):**

| Fix | File | Change |
|-----|------|--------|
| RC9a | `main_service_runtime.cpp:800-808` | (kept) Clear `g_serviceFanPulseInFlight` in Phase A |
| RC9d | `main_runtime_nvml.cpp:684-686` | (kept) Skip PCI matching during `g_serviceInitInProgress` |
| RC9e | `main_service_runtime.cpp:1035-1045` | Removed setjmp/longjmp guard, temperature probe, nvapi_enum_gpu from Phase C; added `g_serviceRecoveryHeartbeatMs` |
| RC9f | `main_service_server.cpp:1071-1102` | Added recovery thread hang watchdog in main loop (30s timeout, TerminateThread + flag cleanup) |

**Invariant:** Phase C is now lightweight — only `LoadLibrary`, `GetProcAddress`,
`nvmlInit_v2`, and `NvAPI_Initialize`.  Device-level calls happen in Phase D
where the heartbeat watchdog can detect hangs.

Last verified: 2026-06-04 for Build 228 — recovery rearchitected to service-process restart (removed all in-process NVML/NvAPI reload: `service_recover_gpu_connection` Phase A–E, recovery thread, hang/heartbeat watchdog; every trigger now `request_service_restart`s; safe non-zero restart-exit; SCM failure actions applied at every start; persisted restart-loop protection; FP-06 inverted to the restart contract, FP-08-001..004 deleted). The Build 194–227 RC entries below are historical (in-process recovery, now removed). 2026-06-03 for Build 227 RC9 rev.2 (Phase C skips device-level calls, recovery thread heartbeat watchdog, removed ineffective setjmp/longjmp). 2026-06-03 for Build 226 RC9 v1 (setjmp/longjmp crash guard — REVERTED in 227). 2026-06-03 for Build 199 RC8a–RC8g fixes (VEH reapply cleanup clears g_serviceInitInProgress, VEH-killed reapply thread detection in health check, crash loop detection in recovery flow, Phase C retry count increased, extended reapply delay, temperature probe). 2026-06-02 for Build 198 RC7 fixes (recovery reapply moved to dedicated thread, reapply-in-progress GUI flag, device notification re-registration, per-step apply logging, driver-health adaptive delay, disk snapshot preserved on failure). 2026-06-01 for Build 197 RC6a/RC6b/RC6c/RC6d fixes (lock-serialized Phase B NVML/NvAPI close, removed redundant wedge-watchdog close, FP-08-003 regressions + hermetic lock test). 2026-06-01 for Build 196 RC5a/RC5b/RC5c fixes (VEH-safe recovery flags, deferred reapply to worker). 2026-06-01 for Build 194 RC1-RC4 fixes (no-recovery-wedge, driver version detect). 2026-05-31 for driver-restart / device-reconnect recovery via in-process handle reload. 2026-05-20 for strict `nvidia-smi` parsing and aggregated high-offset diagnostics. Baseline scan files: `gc_baseline_curve.json`, `ab_curve.json`, `ab_postload_curve.json`, `gc_post_apply_20260519.json`.
