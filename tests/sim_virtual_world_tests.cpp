// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Self-tests for the unified virtual GPU/OS world, closed-loop thermal physics,
// binary NVML/NvAPI ABI dispatcher, overdrive watchdog, and safety oracles
// (assertion codes 15520-15545).

#include "sim_driver_dispatch.h"
#include "sim_invariants.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using namespace gc_sim;

static int test_gpu_roster_and_thermal_boost_physics() {
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();

    // Verify all 9 hardware profiles initialize cleanly and preserve their contracts.
    const SimGpuProfile roster[] = {
        make_pascal_gp102_profile(1),
        make_turing_tu102_profile(2),
        make_ampere_ga102_profile(3),
        make_lovelace_ad102_profile(4),
        make_blackwell_gb205_profile(5),
        make_unsupported_future_profile(6),
        make_fanless_notebook_profile(7),
        make_cmp_mining_profile(8),
    };
    for (unsigned int i = 0; i < 8; ++i) {
        if (world->add_gpu(roster[i], 50, 25) != i) return 15520;
    }
    if (world->visible_nvml_count() != 8) return 15521;

    // Unsupported / future GPU MUST retain default read + write support.
    const VirtualGpuDevice& futureGpu = world->gpus[5];
    if (futureGpu.profile.family != GPU_FAMILY_UNKNOWN ||
        !futureGpu.profile.backend->readSupported ||
        !futureGpu.profile.backend->writeSupported ||
        !futureGpu.profile.backend->bestGuessOnly)
        return 15522;

    // Lovelace (Ada) profile uses 1x VF units, separate NVML scalar route, 3 fans.
    const VirtualGpuDevice& ada = world->gpus[3];
    if (ada.profile.family != GPU_FAMILY_LOVELACE ||
        ada.profile.backend->graphicsFrequencyScale != 1 ||
        !ada.profile.separateNvmlGraphicsScalar ||
        ada.profile.fanCount != 3)
        return 15523;

    // Temperature-driven Boost physics: cold GPU boosts higher, hot GPU drops lower.
    VirtualGpuDevice& bw = world->gpus[4];
    VFCurvePoint warmCurve[VF_NUM_POINTS]{};
    VFCurvePoint coldCurve[VF_NUM_POINTS]{};
    VFCurvePoint hotCurve[VF_NUM_POINTS]{};
    bw.gpuTempMilliC = 50000;
    bw.evaluate_live_curve(warmCurve, nullptr);
    bw.gpuTempMilliC = 15000; // very cold boot
    bw.evaluate_live_curve(coldCurve, nullptr);
    bw.gpuTempMilliC = 85000; // hot boot
    bw.evaluate_live_curve(hotCurve, nullptr);
    if (coldCurve[80].freq_kHz <= warmCurve[80].freq_kHz + 30000u ||
        hotCurve[80].freq_kHz + 30000u >= warmCurve[80].freq_kHz)
        return 15524;

    // Driver flatten-tail saturation: control table reads back -2500 MHz on the
    // whole tail while physical live clocks lower by at most -1005 MHz (so the
    // 3090 MHz peak saturates near 2085 MHz rather than dropping to the anchor).
    bw.gpuTempMilliC = 50000;
    bw.profile.driverFlattenTailCapKHz = -1005000;
    for (int ci = 56; ci < 128; ++ci) bw.rawControlDelta[ci] = -2500000;
    int offKHz[VF_NUM_POINTS]{};
    VFCurvePoint satCurve[VF_NUM_POINTS]{};
    bw.evaluate_live_curve(satCurve, offKHz);
    if (offKHz[127] != -2500000) return 15525;
    if (satCurve[127].freq_kHz < 2070000u || satCurve[127].freq_kHz > 2100000u)
        return 15526;

    // Integrated SoC profile sanity check.
    const SimGpuProfile soc = make_integrated_soc_profile(9);
    if (!soc.unifiedMemory || soc.fanCount != 0 || soc.powerSupported)
        return 15527;

    active_world() = nullptr;
    return 0;
}

static int test_closed_loop_thermal_overheating_and_oracles() {
    auto world = std::make_unique<VirtualOsWorld>();
    active_world() = world.get();
    world->add_gpu(make_blackwell_gb205_profile(1), 35, 25);

    NvmlApi api{};
    sim_fill_nvml_api(api);
    if (api.init() != NVML_SUCCESS) return 15528;
    nvmlDevice_t dev = nullptr;
    if (api.getHandleByIndex(0, &dev) != NVML_SUCCESS || !dev) return 15529;

    // Scenario A: healthy driver AUTO keeps a 250W gaming load thermally safe.
    world->gpus[0].set_workload(250, 99, 80);
    for (int s = 0; s < 120; ++s) world->advance_time(1000);
    SimViolation v{};
    if (!oracle_check_thermal_safety(world->gpus[0], 85, "auto-load", v) || v.failed)
        return 15530;

    // Scenario B: stranded low 30% manual fan under 250W load MUST overheat
    // (proving our thermal plant actually catches stranded-fan overheating!).
    world->gpus[0].reset_hardware_to_stock(45);
    if (api.setFanSpeed(dev, 0, 30) != NVML_SUCCESS ||
        api.setFanSpeed(dev, 1, 30) != NVML_SUCCESS)
        return 15531;
    world->gpus[0].set_workload(250, 99, 80);
    for (int s = 0; s < 120; ++s) world->advance_time(1000);
    SimViolation overheated{};
    if (oracle_check_thermal_safety(world->gpus[0], 88, "stranded-30pct", overheated) ||
        !overheated.failed || overheated.code != 15500)
        return 15532;

    // Scenario C: orphaned manual fan oracle catches inactive runtime with 30% manual fan,
    // and passes after verified AUTO handback or emergency 100%.
    SimViolation orphan{};
    if (oracle_check_no_orphaned_manual_fan(world->gpus[0], false, "orphan-check", orphan) ||
        !orphan.failed || orphan.code != 15501)
        return 15533;
    if (api.setDefaultFanSpeed(dev, 0) != NVML_SUCCESS ||
        api.setDefaultFanSpeed(dev, 1) != NVML_SUCCESS)
        return 15534;
    orphan = SimViolation{};
    if (!oracle_check_no_orphaned_manual_fan(world->gpus[0], false, "after-auto", orphan))
        return 15535;

    // Scenario D: Overdrive watchdog catches an uncapped curve raise under load,
    // and accepts the same write when NVML locked-clock ceiling is armed first.
    world->gpus[0].reset_hardware_to_stock(50);
    world->gpus[0].set_workload(220, 95, 70);
    world->gpus[0].monitorOverdrive = true;
    world->gpus[0].safeTransitionCeilingMHz = 2600;
    nvmlClockOffset_t off{};
    off.version = nvmlClockOffset_v1;
    off.type = NVML_CLOCK_GRAPHICS;
    off.pstate = NVML_PSTATE_0;
    off.clockOffsetMHz = 200;
    if (api.setClockOffsets(dev, &off) != NVML_SUCCESS) return 15536;
    SimViolation ov{};
    if (oracle_check_no_overdrive(world->gpus[0], "uncapped-raise", ov) ||
        !ov.failed || ov.code != 15507)
        return 15537;

    // Now arm the ceiling BEFORE raising clocks -> zero overdrive excursions!
    world->gpus[0].reset_hardware_to_stock(50);
    world->gpus[0].overdriveExcursionCount = 0;
    world->gpus[0].firstExcursion = OverdriveExcursion{};
    world->gpus[0].monitorOverdrive = true;
    world->gpus[0].safeTransitionCeilingMHz = 2600;
    if (api.setGpuLockedClocks(dev, 0, 2600) != NVML_SUCCESS) return 15538;
    if (api.setClockOffsets(dev, &off) != NVML_SUCCESS) return 15539;
    ov = SimViolation{};
    if (!oracle_check_no_overdrive(world->gpus[0], "capped-raise", ov))
        return 15540;

    // Scenario E: LockOrderOracle catches ABBA inversion and VEH driver-under-appLock.
    world->lockOracle.reset();
    world->lockOracle.acquire(SIM_LOCK_APP);
    unsigned int t = 0;
    (void)api.getTemperature(dev, NVML_TEMPERATURE_GPU, &t);
    world->lockOracle.acquire(SIM_LOCK_RUNTIME); // inversion: RUNTIME < APP
    world->lockOracle.release(SIM_LOCK_RUNTIME);
    world->lockOracle.release(SIM_LOCK_APP);
    SimViolation lockV{};
    if (oracle_check_lock_order(world->lockOracle, "lock-check", lockV) ||
        !lockV.failed || lockV.code != 15508 ||
        world->lockOracle.driverCallUnderAppLockCount != 1 ||
        world->lockOracle.inversionCount != 1)
        return 15541;

    // Scenario F: Suspend/resume boottime jump vs monotonic clock, and reboot bootId rotation.
    world->lockOracle.reset();
    const unsigned long long monoBefore = world->monotonicMs;
    const unsigned long long bootBefore = world->boottimeMs;
    world->suspend_for(600000ull, 24, true);
    if (world->monotonicMs != monoBefore || world->boottimeMs != bootBefore + 600000ull ||
        world->gpus[0].effective_temp_c() != 24 || world->gpus[0].pinActive)
        return 15542;

    char oldBootId[64] = {};
    std::snprintf(oldBootId, sizeof(oldBootId), "%s", world->bootId);
    world->reboot(82, 30); // hot reboot at 82C
    if (std::strcmp(oldBootId, world->bootId) == 0 ||
        world->gpus[0].effective_temp_c() != 82 ||
        world->nvmlInitRefs != 0)
        return 15543;

    // Scenario G: Multi-GPU NVML!=NvAPI permutation and PCI lookup integrity.
    world->reset();
    world->add_gpu(make_blackwell_gb205_profile(1), 40, 25);
    world->add_gpu(make_pascal_gp102_profile(7), 42, 25);
    world->nvmlOrder[0] = 1;
    world->nvmlOrder[1] = 0;
    world->nvapiOrder[0] = 0;
    world->nvapiOrder[1] = 1;
    if (api.init() != NVML_SUCCESS) return 15544;
    nvmlDevice_t d0 = nullptr;
    nvmlPciInfo_t pci{};
    if (api.getHandleByIndex(0, &d0) != NVML_SUCCESS ||
        api.getPciInfo(d0, &pci) != NVML_SUCCESS ||
        pci.bus != 7 || pci.pciDeviceId != 0x1B0610DEu)
        return 15545;

    active_world() = nullptr;
    return 0;
}

}  // namespace

int run_sim_virtual_world_tests() {
    if (int rc = test_gpu_roster_and_thermal_boost_physics()) return rc;
    if (int rc = test_closed_loop_thermal_overheating_and_oracles()) return rc;
    return 0;
}
