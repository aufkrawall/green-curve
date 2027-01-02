"""Source gates for the protocol-v14 hardware-readback provenance contract.

Split out of build.py so the build script stays under its size ratchet; build.py
owns the CLI and passes its paths and check helpers in through `ctx`. Nothing
here imports build.py, so the dependency runs one way only.

Every rule in here guards a NEGATIVE: a published value that silently stops
carrying its provenance produces no build error, no crash and no log line -- it
produces a client that reports a confident match against a number the driver
never gave it. The power-domain rules are the sharpest case: a fabricated 0%
power target reads as a real -100% request, and cost an RTX 3060 Laptop GPU
owner every Apply until it was found (reported 2026-09-07 against 0.25.0).

`ctx` is any object exposing SOURCE_DIR.
"""
import os


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


def check_all(ctx, require_text, forbid_text):
    # The executing getter and daemon-handler fixtures cannot see the complete
    # production include graph. Pin the dedicated passive dispatch boundaries.
    for name in ("main_service_capture.cpp", "linux_backend_capture.h", "linux_daemon_capture.h"):
        for forbidden in ("hardware_initialize(", "linux_backend_init(", "linux_backend_refresh(",
                          "select_request_gpu(", "service_prepare_requested_gpu(", "populate_snapshot("):
            forbid_text(_p(ctx, name), forbidden, "passive capture cannot initialize, refresh or switch the bound GPU")
    require_text(_p(ctx, "main_service_capture.cpp"), "c.query = nvapi_qi_passive;",
                 "Windows capture uses an already-resolved query interface")
    require_text(_p(ctx, "nvapi_loader.cpp"), "return g_app.hNvApi && g_nvapiQi ? g_nvapiQi(id) : nullptr;",
                 "passive query cannot load or initialize a driver")
    require_text(_p(ctx, "linux_daemon_identity.cpp"),
                 "if (!passive) populate_snapshot(ctl, &response->snapshot, &response->controlState);",
                 "passive capture envelope stamping performs no additional hardware reads")
    require_text(_p(ctx, "linux_daemon.cpp"),
                 "daemon_stamp_state_envelope(ctl, resp, req->command == SERVICE_CMD_CAPTURE_CURRENT);",
                 "capture selects the passive envelope path")
    ctx.require_order(_p(ctx, "main_service_pipe_switch.cpp"),
                      "service_control_preconditions_match_locked(request,",
                      "service_explicit_supersede_automatic_work_locked(",
                      "stale reviewed Apply cannot cancel automatic work before refusal")
    ctx.require_order(_p(ctx, "linux_daemon.cpp"),
                      "!daemon_control_preconditions_match(ctl, req, resp)",
                      "!mutation_preconditions_match(ctl, req, resp)",
                      "stale reviewed Apply is refused before mutation refresh")
    require_text(_p(ctx, "main_service_request_policy.cpp"),
                 "!existingSessionOnly && !hardware_initialize(",
                 "reviewed shared binding resolves against the existing session")
    require_text(_p(ctx, "linux_daemon_snapshot_runtime.cpp"),
                 "ctl.gpuReady && !req->expectedControlFingerprint",
                 "reviewed preconditions cannot refresh recovery after the passive comparison")
    # The executing Linux VF fixture covers the raw driver boundary. Pin its
    # Windows/probe counterparts so a normalized cache cannot be copied back
    # into a driver block without the inverse conversion.
    for name in ("gpu_backend.cpp", "linux_backend_vf_read.h", "linux_gpu.cpp",
                 "main_probe_config.cpp"):
        require_text(_p(ctx, name), "vf_normalize_graphics_status(",
                     "every VF status reader normalizes the graphics domain")
    for name in ("gpu_backend.cpp", "gpu_backend_curve_write.h", "linux_backend_vf_write.h"):
        require_text(_p(ctx, name), "vf_graphics_offset_driver_units(",
                     "single and batch VF writes encode physical offsets")
    for name in ("vf_control_offsets_decode.h", "linux_backend_vf_read.h"):
        require_text(_p(ctx, name), "vf_graphics_offset_khz(",
                     "VF control readbacks normalize driver deltas")
    # The Windows reader and the verified writer share one control-table
    # decoder, and the writer adopts its entry table before any convergence
    # check: a cached snapshot another tool has invalidated since (an external
    # reset) must never send converged points through ~1 s per-point writes.
    require_text(_p(ctx, "gpu_backend.cpp"),
                 "g_app.vfOffsetsHzValid = vf_control_offsets_decode(backend, buf,",
                 "the VF offset reader decodes through the shared control-table decoder")
    require_text(_p(ctx, "gpu_backend_curve_write.h"),
                 "g_app.vfOffsetsHzValid = vf_control_offsets_decode(backend, baseControl,",
                 "the verified VF writer adopts its entry control table before judging convergence")
    # Reset decides memory and power from a readback it takes itself, falling
    # back to the snapshot only when that read fails, and refreshes the
    # ClkDomains values the XBAR/SYS/VIDEO resets act on.
    reset_cpp = _p(ctx, "main_service_apply_runtime.cpp")
    for needle in ("const bool resetMemory = reset_scalar_domain_needs_write(",
                   "const bool resetPower = reset_scalar_domain_needs_write(",
                   "if (g_app.xbarProbeValid) xbar_refresh_live_state();",
                   "    if (resetMemory) {",
                   "    if (resetPower) {"):
        require_text(reset_cpp, needle,
                     "Reset decides scalar domains from its own live readback")
    for stale in ("if (g_app.memClockOffsetkHz != 0 || g_app.memOffsetWriteUncertain) {",
                  "if (g_app.powerLimitPct != 100 || g_app.powerLimitWriteUncertain) {"):
        forbid_text(reset_cpp, stale,
                    "Reset never decides memory or power from the cached snapshot alone")
    for name, old_copy in (
            ("gpu_backend_curve_write.h", "memcpy(&baseControl[deltaOffset], &g_app.freqOffsets[i]"),
            ("linux_backend_vf_write.h", "memcpy(baseControl + off, &g->freqOffsets[i]")):
        forbid_text(_p(ctx, name), old_copy,
                    "a raw control preimage never receives a normalized cache")
    # The v14 readback-validity contract has a producer on BOTH platforms. The
    # Windows service publishing all-zero bits would silently report every
    # domain as unavailable while still substituting intent for failed reads.
    state_sync_cpp = _p(ctx, "main_state_sync.cpp")
    gpu_state_cpp = _p(ctx, "main_gpu_state.cpp")
    gpu_backend_cpp_path = _p(ctx, "gpu_backend.cpp")
    readback_policy_h = _p(ctx, "control_readback_policy.h")
    require_text(readback_policy_h,
                 "return writeUncertain || !readbackValid || cachedkHz != targetkHz;",
                 "an uncertain memory write or stale cache cannot be skipped by cached equality")
    for needle in ("g_app.memOffsetWriteUncertain, memLiveOk,",
                   "g_app.powerLimitWriteUncertain, powerLiveOk,"):
        require_text(_p(ctx, "main_service_apply_runtime.cpp"), needle,
                     "explicit Reset accounts for uncertain memory and power writes")
    require_text(_p(ctx, "main_service_apply_runtime.cpp"),
                 "nvapi_set_mem_offset(0, true)",
                 "explicit Reset forces the memory setter past cached equality")
    require_text(state_sync_cpp, "apply_control_readback_validity(state, &facts);",
                 "the Windows service publishes per-domain readback validity")
    require_text(state_sync_cpp, "facts.gpuOffsetFromHardware = gpuOffsetFromHardware;",
                 "the Windows service publishes GPU offset readback provenance")
    require_text(state_sync_cpp, "facts.fanPolicyKnown = g_app.readback.fan.policy;",
                 "the Windows service publishes per-fan readback provenance")
    require_text(state_sync_cpp,
                 "control_state_merge_update(g_app.serviceControlStateValid,",
                 "the Windows GUI merge uses the shared control-state merge policy")
    merge_policy_h = _p(ctx, "control_state_merge_policy.h")
    require_text(merge_policy_h,
                 "merged.gpuOffsetReadbackValid = state->gpuOffsetReadbackValid;",
                 "the Windows GUI merge carries readback validity with its value")
    require_text(merge_policy_h,
                 "merged.sysClkOffsetReadbackValid = state->sysClkOffsetReadbackValid;",
                 "the Windows GUI merge carries SYS clock readback validity")
    require_text(merge_policy_h,
                 "merged.videoClkOffsetReadbackValid = state->videoClkOffsetReadbackValid;",
                 "the Windows GUI merge carries VIDEO clock readback validity")
    require_text(gpu_state_cpp,
                 "static int current_applied_gpu_offset_mhz(bool* fromHardware)",
                 "the Windows applied GPU offset reports whether it is a reading")
    require_text(gpu_state_cpp,
                 "static bool vf_curve_selective_gpu_offset_supported()",
                 "selective GPU offset state uses VF read/write capability, not the Blackwell global-offset gate")
    require_text(gpu_state_cpp, "*fromHardware = false;  // remembered request",
                 "the persisted selective request is never reported as readback")
    require_text(gpu_state_cpp, "*fromHardware = false;  // active desired intent",
                 "the active-desired fallback is never reported as readback")
    require_text(gpu_backend_cpp_path,
                 "int gpuOffsetkHz = resolve_detected_scalar_gpu_offset_khz(",
                 "clock-offset detection preserves fresh non-Blackwell NVML readings when Pstates20 reports 0")
    require_text(gpu_backend_cpp_path,
                 "g_app.readback.gpuOffset = gpu_offset_readback_after_detection(",
                 "clock-offset detection owns the GPU scalar it overwrites")

    # The power read/write pair lives in its own shard; see gpu_backend_power.cpp.
    gpu_backend_power_cpp = _p(ctx, "gpu_backend_power.cpp")
    require_text(gpu_backend_power_cpp, "g_app.readback.powerLimit = true;",
                 "a Windows power reading records its own provenance")
    # A board whose driver refuses the power target must publish the neutral
    # board-default percentage, never 0: a fabricated 0% reads as a real -100%
    # request and made reset-before-apply issue a write the driver could only
    # refuse, failing the whole Apply.
    require_text(gpu_backend_power_cpp,
                 "g_app.powerLimitPct = POWER_LIMIT_DEFAULT_PCT;",
                 "an unreadable power target publishes the board default, not 0%")
    # The percentage surface is a pair: current/default. Neither value may be
    # synthesized from the other. Otherwise a default-only read can masquerade
    # as current==default and a current-only read can invent the denominator.
    require_text(gpu_backend_power_cpp,
                 "if (!g_nvml_api.getPowerLimit || !g_nvml_api.getPowerDefaultLimit)",
                 "Windows requires both power-limit getters for a percentage readback")
    forbid_text(gpu_backend_power_cpp, "if (def == 0) def = cur;",
                "Windows never fabricates the power default from the current limit")
    forbid_text(gpu_backend_power_cpp, "if (cur == 0) cur = def;",
                "Windows never fabricates the current power limit from the default")
    require_text(gpu_backend_power_cpp,
                 "const bool freshSurface = power_limit_surface_available(",
                 "the Windows power writer starts from a complete readback")
    require_text(gpu_backend_power_cpp,
                 "const bool forcedSurface = forceWrite &&\n"
                 "        power_limit_forced_write_available(",
                 "only a proven surface permits a forced repair")
    require_text(gpu_backend_power_cpp,
                 "g_app.powerLimitWriteUncertain = true;",
                 "a power write attempt remains recoverable until verified")
    ctx.require_order_in_operation(
        gpu_backend_power_cpp, "static bool power_limit_verify_write(",
        "power_limit_readback_matches_target(g_app.powerLimitCurrentmW, targetmW)",
        "g_app.powerLimitWriteUncertain = false;",
        "only the requested target clears power write uncertainty")
    require_text(gpu_backend_power_cpp,
                 "post-write readback is unavailable",
                 "a successful power write is not reported as verified if readback disappears")
    ctx.require_text_in_operation(
        gpu_backend_power_cpp, "static bool power_limit_verify_write(",
        "power_limit_readback_matches_target(g_app.powerLimitCurrentmW, targetmW)",
        "an accepted power write is verified against the reported limit")
    for route in ('"NVML"', '"nvidia-smi"'):
        ctx.require_text_in_operation(
            gpu_backend_power_cpp, "static bool power_limit_write_target_mw(",
            f"power_limit_verify_write({route}, targetmW)",
            f"the {route} power route verifies the reported limit")
    ctx.require_text_in_operation(
        gpu_backend_power_cpp, "static bool nvapi_set_power_limit(",
        "power_limit_write_target_mw(targetmW, true)",
        "legacy power requests use the checked selected-GPU writer")
    ctx.require_text_in_operation(
        gpu_backend_power_cpp, "static bool nvapi_set_power_limit_ratio(",
        "power_limit_write_target_mw(target, false, &attempted)",
        "precise power requests use the same writer without CLI rounding")
    # Without -i, nvidia-smi applies the limit to every GPU in the machine.
    require_text(gpu_backend_power_cpp, '-i %hs -pl %d',
                 "the nvidia-smi power fallback names the selected GPU")
    forbid_text(gpu_backend_power_cpp, '\\"%ls\\" -pl %d',
                "the nvidia-smi power fallback never runs without a GPU selector")
    ctx.require_order_in_operation(
        gpu_backend_power_cpp, "static bool power_limit_write_target_mw(",
        "if (!power_limit_selected_bus_id(busId, sizeof(busId)))", "CreateProcessW(",
        "the nvidia-smi fallback refuses before launch without the selected bus ID")

    # Capability classification must use the same complete current/default pair
    # as the runtime producer. A current-only probe marked AVAILABLE while the
    # runtime marked readback invalid would reintroduce an editable/inert domain.
    gpu_capability_probe_cpp = _p(ctx, "gpu_capability_probe.cpp")
    require_text(gpu_capability_probe_cpp,
                 "obs.readSucceeded = currentRead && defaultRead;",
                 "the Windows power capability probe requires current and default reads")
    require_text(gpu_capability_probe_cpp,
                 "g_nvml_api.getPowerDefaultLimit != nullptr;",
                 "the Windows power probe includes the default-limit entry point")

    require_text(_p(ctx, "gpu_backend_reset_baseline.cpp"),
                 "power_reset_before_apply_required(",
                 "reset-before-apply never writes power on a board with no power "
                 "control surface")
    require_text(_p(ctx, "gpu_backend_apply_failure.h"),
                 "invalidate_scalar_readbacks(&g_app.readback);",
                 "a rollback drops readback validity with the scalars it zeroes")
    require_text(_p(ctx, "main_gpu_rollback.h"),
                 "g_app.powerLimitPct != 100 || g_app.powerLimitWriteUncertain",
                 "rollback forces an uncertain power write even when cached percent is unknown")
    require_text(_p(ctx, "main_gpu_rollback.h"),
                 "nvapi_set_power_limit(100, true)",
                 "power rollback uses the forced verified route")
    require_text(_p(ctx, "gpu_backend_apply_power.h"),
                 "const bool forcePowerWrite = g_app.powerLimitWriteUncertain;",
                 "Apply carries uncertain power intent into the forced write")
    require_text(_p(ctx, "gpu_backend_apply_power.h"),
                 "!forcePowerWrite && !power_limit_surface_available(",
                 "an uncertain power repair is not blocked by missing fresh readback")
    require_text(_p(ctx, "gpu_backend_apply_failure.h"),
                 "g_app.powerLimitWriteUncertain && !desired->hasPowerLimit",
                 "a sparse Apply cannot ignore an unverified power write")
    require_text(_p(ctx, "gpu_backend_apply_failure.h"),
                 "g_app.memOffsetWriteUncertain && !desired->hasMemOffset",
                 "a sparse Apply cannot ignore an unverified memory write")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "if (!apply_write_uncertainty_precheck(desired, result, resultSize)) return false;",
                 "the service Apply runs the unverified-write precheck before writes")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "shouldApplyMemOffset = apply_plan_mem_offset_write(g_app, targetMemkHz);",
                 "the memory Apply plan goes through the evidence-aware helper")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "nvapi_set_mem_offset_precise(targetMemkHz, false, preciseMemSurface)",
                 "precise memory intent uses its preflighted control surface")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "apply_power_settings(desired, powerTargetWrittenByReset, precisePowerDefaultMw,",
                 "the actual Apply runs the shared exact-or-legacy power phase")
    require_text(_p(ctx, "gpu_backend_apply_failure.h"),
                 "mem_offset_write_required(app.memOffsetWriteUncertain,\n"
                 "        app.readback.memOffset, app.memClockOffsetkHz, targetMemkHz)",
                 "the memory Apply plan skips only on fresh readback of this GPU")
    require_text(_p(ctx, "gpu_backend.cpp"),
                 "reset_selected_gpu_write_evidence(&g_app);",
                 "a GPU selection change discards the previous GPU's write evidence")
    # Explicit Reset's uncertain-power repair is pinned with its live readback
    # decision above ("g_app.powerLimitWriteUncertain, powerLiveOk,").
    power_fixture = os.path.join(
        ctx.SOURCE_DIR, "..", "tests", "power_recovery_tests.cpp")
    require_text(power_fixture, "nvapi_set_power_limit(80, false)",
                 "the power fixture exercises a write that mutates before verification fails")
    require_text(power_fixture, "rollback_to_safe_defaults()",
                 "the power fixture executes stock recovery")
    require_text(readback_policy_h, "all_fans_known",
                 "a partially answering fan set is not a readback")

    # Cross-platform parity for the power control surface. Linux refused the
    # whole apply -- VF curve included -- when an owned power request met a
    # board that exposes no power target, and a saved profile always carries
    # the mandatory power_limit_pct key, so every profile apply was blocked by
    # a domain the user never touched. All three gates in front of the write
    # must consult the same inertness rule.
    linux_mutation_cpp = _p(ctx, "linux_backend_mutation.cpp")
    require_text(linux_mutation_cpp, "static bool linux_read_power_limit_pair(",
                 "Linux names the complete current/default power read once")
    require_text(linux_mutation_cpp, "bool currentRead = g->nvml.getPowerLimit &&",
                 "Linux requires a positive current power-limit read")
    require_text(linux_mutation_cpp, "bool defaultRead = g->nvml.getPowerDefaultLimit &&",
                 "Linux requires a positive default power-limit read")
    require_text(linux_mutation_cpp,
                 "return power_limit_surface_available(currentRead && defaultRead,",
                 "Linux uses the shared complete-pair power surface predicate")
    require_text(_p(ctx, "linux_backend_snapshot_capture.h"),
                 "snapshot->powerValid = linux_read_power_limit_pair(",
                 "Linux snapshot power validity requires the complete pair")
    for capture in (linux_mutation_cpp, _p(ctx, "linux_backend_snapshot_capture.h")):
        forbid_text(capture, "snapshot->powerValid = true;",
                    "Linux never promotes a current-only power read to a valid percentage surface")
    require_text(linux_mutation_cpp, "static bool linux_power_request_is_inert(",
                 "Linux names the inert-power-request rule once")
    require_text(linux_mutation_cpp,
                 "surfaceAvailable = power_limit_surface_available(",
                 "Linux inertness uses the shared complete power-surface rule")
    require_text(_p(ctx, "linux_backend_preflight.h"),
                 "unavailableDomains &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_POWER;",
                 "an inert power request is not an unavailable Linux domain")
    require_text(_p(ctx, "linux_backend_preflight.h"),
                 "if (d->hasPowerLimit && !powerInert &&",
                 "the Linux power preflight exempts an inert power request")
    require_text(linux_mutation_cpp,
                 "if (d->hasPowerLimit && !linux_power_request_is_inert(d, &snapshot, g))",
                 "an inert power request schedules no Linux power write")
    # The daemon precondition gate and the TUI gates judge the published
    # snapshot; they must apply the same board-default rule as the backend or a
    # saved profile stays detached on a board without a power surface.
    require_text(linux_mutation_cpp,
                 "return !surfaceAvailable && desired_power_request_is_board_default(*d);",
                 "the backend inert-power rule uses the shared board-default predicate")
    inert_domains_h = _p(ctx, "service_inert_request_domains.h")
    require_text(inert_domains_h, "desired_power_request_is_board_default(*desired);",
                 "the snapshot gates use the shared board-default predicate")
    require_text(inert_domains_h,
                 "service_snapshot_power_request_is_inert(desired, snapshot))\n"
                 "        missing &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_POWER;",
                 "an inert power request is not a missing domain at the snapshot gates")
    # linux_backend_restore_snapshot() moved into its own shard under the
    # source-size ratchet; the guarantee follows the code.
    linux_rollback_h = _p(ctx, "linux_backend_rollback.h")
    require_text(linux_rollback_h,
                 "powerOk = linux_read_power_limit_pair(g, &currentmW, &defaultmW) &&",
                 "Linux rollback is verified only while complete power readback remains")
    require_text(linux_mutation_cpp,
                 "bool pairValid = linux_read_power_limit_pair(g, &currentmW, &defaultmW);",
                 "Linux forward power writes require complete post-write readback")
    require_text(_p(ctx, "linux_backend_reset.h"),
                 "bool pairValid = ok &&\n                linux_read_power_limit_pair(g, &currentmW, &defaultmW);",
                 "Linux reset-to-default requires complete post-write readback")


    # NVML readback and writes reach the selected GPU only through this
    # match. Packed IDs share the NVIDIA vendor word, so it must compare device
    # IDs through the shared extractor, never the low words.
    nvml_selection_h = _p(ctx, "main_runtime_nvml_selection.h")
    ctx.require_text_in_operation(
        nvml_selection_h, "static bool nvml_select_device_for_selected_gpu(",
        "gpu_pci_nvidia_device_ids_match(selected.deviceId, pci.pciDeviceId)",
        "Windows NVML device matching compares device IDs, not vendor words")
    forbid_text(nvml_selection_h, "(nvmlDeviceId & 0xFFFFu) == (nvapiDeviceId & 0xFFFFu)",
                "Windows NVML device matching never accepts a shared vendor word")
    require_text(_p(ctx, "linux_gpu_selection.h"),
                 "return gpu_pci_extract_nvidia_device_id(encoded, deviceId);",
                 "Linux and Windows share one NVIDIA device-ID extractor")
    require_text(_p(ctx, "gpu_selection_policy.h"),
                 "if (low == nvidiaVendorId && high && high != nvidiaVendorId)",
                 "shared PCI matching recognizes NVIDIA vendor/device low-word encoding")
