// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Unified hardware profile catalog for headless Windows & Linux GPU simulation.
// Covers Pascal, Turing, Ampere, Lovelace (Ada), Blackwell, Unsupported/Future
// (best-guess read+write), Fanless Notebook, CMP mining board, and Integrated
// SoC topologies so both OS simulators test the exact same virtual silicon.

#ifndef GREEN_CURVE_TESTS_SIM_GPU_PROFILES_H
#define GREEN_CURVE_TESTS_SIM_GPU_PROFILES_H

#include "gpu_core.h"
#include "vf_backends.h"

#include <cstdio>
#include <cstring>

namespace gc_sim {

struct SimGpuProfile {
    const VfBackendSpec* backend = &g_vfBackendBlackwell;
    GpuFamily family = GPU_FAMILY_BLACKWELL;
    unsigned int nvmlArch = NVML_DEVICE_ARCH_BLACKWELL;
    unsigned int nvapiArch = NV_GPU_ARCHITECTURE_GB200;
    char name[96] = {};
    unsigned int deviceId = 0x2F0410DEu;
    unsigned int subSystemId = 0x89E71043u;
    unsigned int pciRevisionId = 0xA1u;
    unsigned int pciDomain = 0;
    unsigned int pciBus = 1;
    unsigned int pciDevice = 0;
    unsigned int pciFunction = 0;
    char uuid[64] = {};

    int pointCount = 128;
    unsigned int baseVoltUv[VF_NUM_POINTS] = {};
    unsigned int stockBaseKHz[VF_NUM_POINTS] = {};
    unsigned int boostBinStepKHz = 15000;
    unsigned int boostShiftMinVoltUv = 0;
    // Reference temperature where stockBaseKHz applies verbatim (milli-C).
    int referenceTempMilliC = 50000;
    // Boost shift sensitivity in kHz per degree C below reference (positive
    // means colder GPU boosts higher, hotter GPU clocks lower).
    int boostKHzPerDegC = 1500;
    int maxColdBoostKHz = 75000;
    int maxHotDropKHz = -90000;

    // Scalar P0 / Global offset bounds reported by NVML (effective MHz for mem).
    int scalarGpuMinMHz = -1000;
    int scalarGpuMaxMHz = 3000;
    int scalarMemMinEffectiveMHz = -4000;
    int scalarMemMaxEffectiveMHz = 6000;
    bool modernClockOffsetsApi = true;
    // Table entries that form the graphics curve; 0: all pointCount of them.
    int graphicsPoints = 0;
    // Where the services put a GPU-wide offset: the NVML control (Pascal..Ada) or
    // every point of the VF table (Blackwell and unknown cards).  Not a property of
    // the virtual driver: its NVML offset is a register of its own on every card,
    // because no recording shows what that control does to the table on Blackwell.
    bool separateNvmlGraphicsScalar = false;
    // Optional physical flatten-tail lowering ceiling (e.g. -1005000 kHz on
    // RTX 5070): control table accepts deeper negative offsets, live clocks
    // saturate at this effective negative floor. 0 = uncapped.
    int driverFlattenTailCapKHz = 0;

    // Power limits (mW).
    unsigned int powerDefaultMw = 250000;
    unsigned int powerMinMw = 125000;
    unsigned int powerMaxMw = 300000;
    bool powerSupported = true;

    // Lock / client-lock / advanced ClkDomains surfaces.
    bool supportsHardPin = true;
    bool supportsClientLockTable = true;
    bool supportsXbarV2 = false;
    bool supportsSysClk = false;
    bool supportsVideoClk = false;
    bool supportsVoltRails = false;
    bool unifiedMemory = false;

    // Fan and thermal hardware parameters.
    unsigned int fanCount = 2;
    bool fanCountRefused = false;
    unsigned int fanMinPct = 30;
    unsigned int fanMaxPct = 100;
    bool supportsZeroRpm = true;
    int vbiosZeroRpmStopC = 42;
    int vbiosZeroRpmStartC = 52;
    bool supportsFanPolicyApi = true;
    bool supportsFanTargetApi = true;
    bool supportsFanRpmApi = true;
    // Thermal model: heat capacity in J/C * 1000 (mJ/C) and max cooling W.
    int thermalMassMjPerC = 120000;   // ~120 J/C -> realistic ~1.5-2.5 C/s ramp
    int passiveCoolingMwPerC = 1400;  // natural heatsink dissipation per C above ambient
    int maxActiveCoolingMwPerC = 6500; // active fan cooling at 100% duty per C above ambient
};

inline void fill_identity(SimGpuProfile& p, const char* name, unsigned int devId,
                          unsigned int subId, unsigned int bus, const char* uuid) {
    std::snprintf(p.name, sizeof(p.name), "%s", name ? name : "Sim GPU");
    p.deviceId = devId;
    p.subSystemId = subId;
    p.pciBus = bus;
    std::snprintf(p.uuid, sizeof(p.uuid), "%s", uuid ? uuid : "GPU-00000000-0000-0000-0000-000000000001");
}

inline SimGpuProfile make_pascal_gp102_profile(unsigned int bus = 1) {
    static const unsigned int kStockMHz[80] = {
        215, 291, 367, 443, 481, 481, 481, 481, 481, 481,
        481, 481, 532, 582, 633, 683, 734, 785, 835, 886,
        937, 987, 1038, 1088, 1139, 1190, 1240, 1291, 1342, 1367,
        1392, 1418, 1430, 1455, 1481, 1506, 1531, 1544, 1569, 1595,
        1607, 1633, 1645, 1671, 1683, 1709, 1721, 1734, 1759, 1772,
        1785, 1797, 1810, 1835, 1848, 1860, 1873, 1886, 1886, 1898,
        1911, 1924, 1936, 1936, 1949, 1962, 1962, 1974, 1974, 1974,
        1974, 1974, 1974, 1974, 1974, 1974, 1974, 1974, 1974, 1974,
    };
    SimGpuProfile p{};
    p.backend = &g_vfBackendPascal;
    p.family = GPU_FAMILY_PASCAL;
    p.nvmlArch = NVML_DEVICE_ARCH_PASCAL;
    p.nvapiArch = NV_GPU_ARCHITECTURE_GP100;
    fill_identity(p, "NVIDIA GeForce GTX 1080 Ti (Sim)", 0x1B0610DEu, 0x120F10DEu, bus,
                  "GPU-10801080-1111-2222-3333-000000000001");
    p.pointCount = 80;
    p.boostBinStepKHz = 12500;
    p.boostShiftMinVoltUv = 740000u;
    p.scalarGpuMinMHz = -200;
    p.scalarGpuMaxMHz = 1200;
    p.scalarMemMinEffectiveMHz = -2000;
    p.scalarMemMaxEffectiveMHz = 2000;
    p.separateNvmlGraphicsScalar = true;
    p.powerDefaultMw = 250000;
    p.powerMinMw = 125000;
    p.powerMaxMw = 300000;
    p.supportsHardPin = false;
    p.supportsClientLockTable = false;
    p.fanCount = 2;
    p.fanMinPct = 20;
    p.fanMaxPct = 100;
    for (int i = 0; i < 80; ++i) {
        p.baseVoltUv[i] = 450000u + (unsigned int)i * 10000u;
        p.stockBaseKHz[i] = kStockMHz[i] * 1000u;
    }
    p.baseVoltUv[20] = 650000u;
    p.baseVoltUv[21] = 662500u;
    p.baseVoltUv[22] = 675000u;
    for (int i = 23; i < 80; ++i) p.baseVoltUv[i] = 675000u + (unsigned int)(i - 22) * 10000u;
    p.baseVoltUv[79] = 1243750u;
    return p;
}

inline SimGpuProfile make_turing_tu102_profile(unsigned int bus = 1) {
    SimGpuProfile p{};
    p.backend = &g_vfBackendTuring;
    p.family = GPU_FAMILY_TURING;
    p.nvmlArch = NVML_DEVICE_ARCH_TURING;
    p.nvapiArch = NV_GPU_ARCHITECTURE_TU100;
    fill_identity(p, "NVIDIA GeForce RTX 2080 Ti (Sim)", 0x1E0410DEu, 0x12FA10DEu, bus,
                  "GPU-20802080-1111-2222-3333-000000000002");
    p.pointCount = 100;
    p.scalarGpuMinMHz = -500;
    p.scalarGpuMaxMHz = 1000;
    p.scalarMemMinEffectiveMHz = -2000;
    p.scalarMemMaxEffectiveMHz = 2000;
    p.separateNvmlGraphicsScalar = true;
    p.powerDefaultMw = 260000;
    p.powerMinMw = 130000;
    p.powerMaxMw = 312000;
    p.supportsHardPin = true;
    p.supportsClientLockTable = false;
    p.fanCount = 2;
    p.fanMinPct = 30;
    for (int i = 0; i < 100; ++i) {
        p.baseVoltUv[i] = 700000u + (unsigned int)i * 4000u;
        const unsigned int mhz = i <= 4 ? 300u : (unsigned int)(420 + (i - 5) * 18);
        p.stockBaseKHz[i] = (mhz > 2040u ? 2040u : mhz) * 1000u;
    }
    return p;
}

inline SimGpuProfile make_ampere_ga102_profile(unsigned int bus = 1) {
    SimGpuProfile p{};
    p.backend = &g_vfBackendAmpere;
    p.family = GPU_FAMILY_AMPERE;
    p.nvmlArch = NVML_DEVICE_ARCH_AMPERE;
    p.nvapiArch = NV_GPU_ARCHITECTURE_GA100;
    fill_identity(p, "NVIDIA GeForce RTX 3080 (Sim)", 0x220610DEu, 0x146710DEu, bus,
                  "GPU-30803080-1111-2222-3333-000000000003");
    p.pointCount = 128;
    p.scalarGpuMinMHz = -500;
    p.scalarGpuMaxMHz = 1000;
    p.scalarMemMinEffectiveMHz = -2000;
    p.scalarMemMaxEffectiveMHz = 3000;
    p.separateNvmlGraphicsScalar = true;
    p.powerDefaultMw = 320000;
    p.powerMinMw = 160000;
    p.powerMaxMw = 370000;
    p.supportsHardPin = true;
    p.supportsClientLockTable = true;
    p.fanCount = 3;
    p.fanMinPct = 30;
    for (int i = 0; i < 128; ++i) {
        p.baseVoltUv[i] = 700000u + (unsigned int)i * 3125u;
        const unsigned int mhz = i < 8 ? 210u : (unsigned int)(450 + (i - 8) * 15);
        p.stockBaseKHz[i] = (mhz > 2150u ? 2150u : mhz) * 1000u;
    }
    return p;
}

inline SimGpuProfile make_lovelace_ad102_profile(unsigned int bus = 1) {
    SimGpuProfile p{};
    p.backend = &g_vfBackendLovelace;
    p.family = GPU_FAMILY_LOVELACE;
    p.nvmlArch = NVML_DEVICE_ARCH_ADA;
    p.nvapiArch = NV_GPU_ARCHITECTURE_AD100;
    fill_identity(p, "NVIDIA GeForce RTX 4080 (Sim)", 0x270410DEu, 0x16B110DEu, bus,
                  "GPU-40804080-1111-2222-3333-000000000004");
    p.pointCount = 128;
    p.scalarGpuMinMHz = -1000;
    p.scalarGpuMaxMHz = 1000;
    p.scalarMemMinEffectiveMHz = -4000;
    p.scalarMemMaxEffectiveMHz = 6000;
    // Lovelace is the last generation using the separate NVML graphics offset
    // route alongside a 1x VF table + modern NVML fan & hard-pin surfaces.
    p.separateNvmlGraphicsScalar = true;
    p.powerDefaultMw = 320000;
    p.powerMinMw = 160000;
    p.powerMaxMw = 368000;
    p.supportsHardPin = true;
    p.supportsClientLockTable = true;
    p.fanCount = 3;
    p.fanMinPct = 30;
    p.supportsZeroRpm = true;
    for (int i = 0; i < 128; ++i) {
        p.baseVoltUv[i] = 700000u + (unsigned int)i * 3125u;
        const unsigned int mhz = i < 8 ? 210u : (unsigned int)(660 + (i - 8) * 18);
        p.stockBaseKHz[i] = (mhz > 2820u ? 2820u : mhz) * 1000u;
    }
    return p;
}

inline SimGpuProfile make_blackwell_gb205_profile(unsigned int bus = 1) {
    SimGpuProfile p{};
    p.backend = &g_vfBackendBlackwell;
    p.family = GPU_FAMILY_BLACKWELL;
    p.nvmlArch = NVML_DEVICE_ARCH_BLACKWELL;
    p.nvapiArch = NV_GPU_ARCHITECTURE_GB200;
    fill_identity(p, "NVIDIA GeForce RTX 5070 (Sim)", 0x2F0410DEu, 0x89E71043u, bus,
                  "GPU-50705070-1111-2222-3333-000000000005");
    p.pointCount = 128;
    p.scalarGpuMinMHz = -1000;
    p.scalarGpuMaxMHz = 3000;
    p.scalarMemMinEffectiveMHz = -4000;
    p.scalarMemMaxEffectiveMHz = 6000;
    p.separateNvmlGraphicsScalar = false;
    p.powerDefaultMw = 250000;
    p.powerMinMw = 125000;
    p.powerMaxMw = 300000;
    p.supportsHardPin = true;
    p.supportsClientLockTable = true;
    p.supportsXbarV2 = true;
    p.supportsSysClk = true;
    p.supportsVideoClk = true;
    p.supportsVoltRails = true;
    p.fanCount = 2;
    p.fanMinPct = 30;
    p.supportsZeroRpm = true;
    for (int i = 0; i < 128; ++i) {
        p.baseVoltUv[i] = 750000u + (unsigned int)i * 3125u;
        const unsigned int mhz = i < 10 ? 300u : (unsigned int)(750 + (i - 10) * 24);
        p.stockBaseKHz[i] = (mhz > 3090u ? 3090u : mhz) * 1000u;
    }
    return p;
}

// The table a real RTX 5070 reported at stock (2026-12-08), reduced to the points
// the maintainer recorded and straight lines between them; the same numbers are
// in curve_plan_fixtures.h.  What the even table above cannot show: 45 points on
// one floor frequency, steps of up to 87 MHz, a last entry that belongs to another
// clock domain (405 MHz at 540 mV) and a tail the driver lowers by no more than
// 1005 MHz.  Fan, power and heat values stay synthetic.
inline SimGpuProfile make_blackwell_recorded_profile(unsigned int bus = 1) {
    SimGpuProfile p = make_blackwell_gb205_profile(bus);
    fill_identity(p, "NVIDIA GeForce RTX 5070 (Sim, recorded curve)", 0x2F0410DEu, 0x89E71043u, bus,
                  "GPU-50705070-1111-2222-3333-000000000015");
    p.driverFlattenTailCapKHz = -1005000;
    struct Anchor { int ci; unsigned int khz; };
    static const Anchor anchors[] = {{45, 202000u}, {56, 1162000u}, {68, 2205000u}, {75, 2452000u}, {126, 3187000u}};
    unsigned int millivolt = 450;
    for (int i = 0; i < 127; ++i) {
        if (i) millivolt += (i % 4 == 1) ? 10u : 5u;
        p.baseVoltUv[i] = millivolt * 1000u;
        p.stockBaseKHz[i] = 180000u;
        for (int a = 0; a + 1 < 5; ++a)
            if (i >= anchors[a].ci && i <= anchors[a + 1].ci)
                p.stockBaseKHz[i] = anchors[a].khz + (unsigned int)((long long)(anchors[a + 1].khz - anchors[a].khz) *
                    (i - anchors[a].ci) / (anchors[a + 1].ci - anchors[a].ci));
    }
    p.baseVoltUv[127] = 540000u;
    p.stockBaseKHz[127] = 405000u;
    p.graphicsPoints = 127;
    return p;
}

// Unsupported / future architecture: MUST retain read + write support by default!
inline SimGpuProfile make_unsupported_future_profile(unsigned int bus = 1) {
    SimGpuProfile p = make_blackwell_gb205_profile(bus);
    p.backend = &g_vfBackendFuture;
    p.family = GPU_FAMILY_UNKNOWN;
    p.nvmlArch = NVML_DEVICE_ARCH_RUBIN;
    p.nvapiArch = 0x000001D0u; // non-zero future architecture ID -> GPU_FAMILY_UNKNOWN / future-guess
    fill_identity(p, "NVIDIA Future Arch GPU (Sim)", 0x3F0010DEu, 0x990010DEu, bus,
                  "GPU-99999999-1111-2222-3333-000000000006");
    p.scalarGpuMinMHz = -1000;
    p.scalarGpuMaxMHz = 2000;
    p.supportsXbarV2 = false;
    p.supportsSysClk = false;
    p.supportsVideoClk = false;
    return p;
}

inline SimGpuProfile make_fanless_notebook_profile(unsigned int bus = 1) {
    SimGpuProfile p = make_lovelace_ad102_profile(bus);
    fill_identity(p, "NVIDIA GeForce RTX 4080 Laptop GPU (Sim)", 0x27A010DEu, 0x17321043u, bus,
                  "GPU-40800000-1111-2222-3333-000000000007");
    p.pointCount = 100;
    p.fanCount = 0;
    p.fanCountRefused = false;
    p.supportsZeroRpm = false;
    p.powerDefaultMw = 150000;
    p.powerMinMw = 80000;
    p.powerMaxMw = 175000;
    p.thermalMassMjPerC = 70000;
    p.passiveCoolingMwPerC = 2800; // Embedded controller cools the laptop chassis.
    p.maxActiveCoolingMwPerC = 0;
    return p;
}

inline SimGpuProfile make_cmp_mining_profile(unsigned int bus = 1) {
    SimGpuProfile p = make_turing_tu102_profile(bus);
    fill_identity(p, "NVIDIA CMP 40HX (Sim)", 0x218910DEu, 0x151210DEu, bus,
                  "GPU-00400040-1111-2222-3333-000000000008");
    p.pointCount = 80;
    p.fanCount = 1;
    p.supportsHardPin = false;
    p.powerDefaultMw = 185000;
    p.powerMinMw = 125000;
    p.powerMaxMw = 200000;
    return p;
}

inline SimGpuProfile make_integrated_soc_profile(unsigned int bus = 1) {
    SimGpuProfile p = make_blackwell_gb205_profile(bus);
    fill_identity(p, "NVIDIA GB10 Integrated (Sim)", 0x2E0010DEu, 0x000110DEu, bus,
                  "GPU-00100010-1111-2222-3333-000000000009");
    p.unifiedMemory = true;
    p.fanCount = 0;
    p.powerSupported = false;
    p.supportsXbarV2 = false;
    p.supportsSysClk = false;
    p.supportsVideoClk = false;
    return p;
}

}  // namespace gc_sim

#endif  // GREEN_CURVE_TESTS_SIM_GPU_PROFILES_H
