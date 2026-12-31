// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included inside tests/linux_tui_gpu_target_tests.cpp (anonymous namespace):
// TUI recovery & limited-capability Reset regressions (15835-15836).
#pragma once

static int tui_reset_recovery_cases() {
    // 15835-15836: TUI reset_gpu() allows narrowly scoped recovery Reset in
    // DEGRADED + SERVICE_GPU_HEALTH_STATE_UNCERTAIN once authoritative identity,
    // topology and controls return, keeps unresolved targets and other degraded
    // reasons blocked, and allows READY limited-capability GPUs or non-uncertain
    // no-VF GPUs to reach the daemon's owned-control release path while keeping
    // uncertain recovery on full Reset domains.
    auto makeUncertainState = [&]() {
        daemon_reset(false);
        g_daemon.resetOk = true;
        g_daemon.resetReply = g_daemon.published;
        g_daemon.resetReply.snapshot.initialized = true;
        g_daemon.resetReply.snapshot.loaded = true;
        g_daemon.resetReply.snapshot.numPopulated = 8;
        g_daemon.resetReply.snapshot.powerLimitDefaultmW = 200000;
        g_daemon.resetReply.state.validSections = SERVICE_STATE_SECTION_READY_REQUIRED;

        TuiState* state = fresh_state(LINUX_CONFIGURED_GPU_RESOLVED, 6);
        state->serviceOnline = true;
        state->service = g_daemon.resetReply;
        state->targetGpu = twin_at(6);
        state->service.state.gpuPhase = SERVICE_GPU_PHASE_DEGRADED;
        state->service.snapshot.health.reason = SERVICE_GPU_HEALTH_STATE_UNCERTAIN;
        return state;
    };

    // 15835a: DEGRADED + STATE_UNCERTAIN with fresh identity, topology and
    // controls recovers via reset_gpu() and reaches linux_daemon_reset_checked().
    TuiState* state = makeUncertainState();
    reset_gpu(state);
    if (g_daemon.resetCalls != 1 ||
        state->service.state.gpuPhase != SERVICE_GPU_PHASE_READY) return 15835;

    // 15835b: unresolved target (ADAPTER_IDENTITY missing even when stale
    // targetGpu remains populated) stays blocked.
    state = makeUncertainState();
    state->service.state.validSections &= ~(gc_u32)SERVICE_STATE_SECTION_ADAPTER_IDENTITY;
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15835;

    // 15835c: shown target mismatch with authoritative GPU stays blocked.
    state = makeUncertainState();
    state->targetGpu = twin_at(7);
    state->configuredGpu.target = twin_at(7);
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15835;

    // 15835d: non-uncertain DEGRADED reason (VF_INFO_FAILED) stays blocked.
    state = makeUncertainState();
    state->service.snapshot.health.reason = SERVICE_GPU_HEALTH_VF_INFO_FAILED;
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15835;

    // 15835e: missing topology / unloaded snapshot under STATE_UNCERTAIN stays blocked.
    state = makeUncertainState();
    state->service.state.topologySignature = 0;
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15835;
    state = makeUncertainState();
    state->service.snapshot.loaded = false;
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15835;

    // 15836a: READY limited-capability GPU (working power only, no memory
    // offset) is allowed to reach the daemon's owned-control Reset path.
    state = makeUncertainState();
    state->service.state.gpuPhase = SERVICE_GPU_PHASE_READY;
    state->service.snapshot.health.reason = SERVICE_GPU_HEALTH_NONE;
    state->service.snapshot.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    reset_gpu(state);
    if (g_daemon.resetCalls != 1) return 15836;

    // 15836b: DEGRADED + STATE_UNCERTAIN with only POWER (missing core Reset
    // domains) stays blocked in TUI.
    state = makeUncertainState();
    state->service.snapshot.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    reset_gpu(state);
    if (g_daemon.resetCalls != 0) return 15836;

    // 15836c: non-uncertain no-VF DEGRADED GPU (NVAPI_LIBRARY_UNAVAILABLE,
    // topologySignature=0, working POWER) can reach daemon owned-control Reset.
    state = makeUncertainState();
    state->service.snapshot.loaded = false;
    state->service.snapshot.numPopulated = 0;
    state->service.state.topologySignature = 0;
    state->service.state.validSections &= ~(gc_u32)SERVICE_STATE_SECTION_CURVE_TOPOLOGY;
    state->service.snapshot.health.reason = SERVICE_GPU_HEALTH_NVAPI_LIBRARY_UNAVAILABLE;
    state->service.snapshot.health.availableMutationDomains = SERVICE_MUTATION_DOMAIN_POWER;
    reset_gpu(state);
    if (g_daemon.resetCalls != 1) return 15836;

    return 0;
}
