// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Hardware-free backend safety regressions (15837): durable fan-count ceiling,
// forbidden inert Auto release while manual fans are owned, persisted P0
// memory-surface enforcement, stable partial VF mask (0x7f) non-editable point
// preservation/rollback, pre-write refusal without unauthorized rollback writes,
// and full-Reset live VF topology refresh before CURVE.
// Included by tests/linux_driver_discovery_cases.h.
#ifndef GREEN_CURVE_LINUX_RESET_SAFETY_CASES_H
#define GREEN_CURVE_LINUX_RESET_SAFETY_CASES_H

struct ResetSafetyMock {
    unsigned int fanCount;
    unsigned int fanPolicy[2];
    unsigned int fanTarget[2];
    int fanAutoCalls;
    int fanSpeedCalls;
    bool p0Supported;
    bool globalSupported;
    nvmlReturn_t p0GetStatus;
    nvmlReturn_t globalGetStatus;
    int globalGetCalls;
    int globalDriftAtCall;
    int globalDriftVal;
    nvmlReturn_t globalDriftStatus;
    bool rejectP0Setter;
    int memP0;
    int memGlobal;
    int gpuP0;
    int memWrites;
    bool memClobbersVf;
    bool memShiftsVoltage;
    bool memRestoreRestoresPt7;
    unsigned char vfMaskByte;
    int vfRaw[VF_NUM_POINTS];
    unsigned int vfVoltageShift;
    int vfInfoCalls;
    int vfStatusCalls;
    int vfSetCalls;
    int vfMutateAtCall;
    bool vfMutateTopo;
    bool vfMutateExpandMask;
    bool failVfStatus;
    bool vfRepairDriftsGlobalMem;
    bool failGlobalNonZeroSet;
};
static ResetSafetyMock g_rsMock = {};

static nvmlReturn_t rs_get_num_fans(nvmlDevice_t, unsigned int* n) { *n = g_rsMock.fanCount; return NVML_SUCCESS; }
static nvmlReturn_t rs_get_fan_policy(nvmlDevice_t, unsigned int f, unsigned int* p) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    *p = g_rsMock.fanPolicy[f]; return NVML_SUCCESS;
}
static nvmlReturn_t rs_get_fan_speed(nvmlDevice_t, unsigned int f, unsigned int* s) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    *s = g_rsMock.fanTarget[f] ? g_rsMock.fanTarget[f] : 65u; return NVML_SUCCESS;
}
static nvmlReturn_t rs_set_default_fan(nvmlDevice_t, unsigned int f) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    ++g_rsMock.fanAutoCalls; g_rsMock.fanPolicy[f] = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW; return NVML_SUCCESS;
}
static nvmlReturn_t rs_set_fan_speed(nvmlDevice_t, unsigned int f, unsigned int pct) {
    if (f >= 2) return NVML_ERROR_INVALID_ARGUMENT;
    ++g_rsMock.fanSpeedCalls; g_rsMock.fanPolicy[f] = NVML_FAN_POLICY_MANUAL; g_rsMock.fanTarget[f] = pct; return NVML_SUCCESS;
}
static nvmlReturn_t rs_get_clock_p0(nvmlDevice_t, nvmlClockOffset_t* info) {
    if (g_rsMock.p0GetStatus != NVML_SUCCESS) return g_rsMock.p0GetStatus;
    if (!g_rsMock.p0Supported || !info) return NVML_ERROR_NOT_SUPPORTED;
    info->clockOffsetMHz = info->type == NVML_CLOCK_MEM ? g_rsMock.memP0 : g_rsMock.gpuP0;
    info->minClockOffsetMHz = -2000; info->maxClockOffsetMHz = 2000;
    return NVML_SUCCESS;
}
static nvmlReturn_t rs_set_clock_p0(nvmlDevice_t, nvmlClockOffset_t* info) {
    if (!g_rsMock.p0Supported || g_rsMock.rejectP0Setter || !info) return NVML_ERROR_NOT_SUPPORTED;
    if (info->type == NVML_CLOCK_MEM) {
        ++g_rsMock.memWrites;
        const bool isReset = info->clockOffsetMHz == 0 && g_rsMock.memP0 != 0;
        const bool isRestore = info->clockOffsetMHz != 0 && g_rsMock.memP0 == 0;
        g_rsMock.memP0 = info->clockOffsetMHz;
        if (isReset && g_rsMock.memClobbersVf) memset(g_rsMock.vfRaw, 0, sizeof(g_rsMock.vfRaw));
        if (isReset && g_rsMock.memShiftsVoltage) g_rsMock.vfVoltageShift = 6250u;
        if (isRestore && g_rsMock.memRestoreRestoresPt7) g_rsMock.vfRaw[7] = 420;
        return NVML_SUCCESS;
    }
    if (info->type == NVML_CLOCK_GRAPHICS) { g_rsMock.gpuP0 = info->clockOffsetMHz; return NVML_SUCCESS; }
    return NVML_ERROR_NOT_SUPPORTED;
}
static nvmlReturn_t rs_get_mem_global(nvmlDevice_t, int* v) {
    ++g_rsMock.globalGetCalls;
    if (g_rsMock.globalDriftAtCall > 0 && g_rsMock.globalGetCalls >= g_rsMock.globalDriftAtCall) {
        if (g_rsMock.globalDriftStatus != NVML_SUCCESS) return g_rsMock.globalDriftStatus;
        g_rsMock.memGlobal = g_rsMock.globalDriftVal;
    }
    if (g_rsMock.globalGetStatus != NVML_SUCCESS) return g_rsMock.globalGetStatus;
    if (!g_rsMock.globalSupported) return NVML_ERROR_NOT_SUPPORTED;
    *v = g_rsMock.memGlobal; return NVML_SUCCESS;
}
static nvmlReturn_t rs_set_mem_global(nvmlDevice_t, int v) {
    if (!g_rsMock.globalSupported || (g_rsMock.failGlobalNonZeroSet && v != 0)) return NVML_ERROR_NOT_SUPPORTED;
    ++g_rsMock.memWrites;
    const bool isReset = v == 0 && g_rsMock.memGlobal != 0;
    g_rsMock.memGlobal = v;
    if (isReset && g_rsMock.memClobbersVf) memset(g_rsMock.vfRaw, 0, sizeof(g_rsMock.vfRaw));
    return NVML_SUCCESS;
}
static int rs_vf_info(void*, void* buf) {
    ++g_rsMock.vfInfoCalls;
    if (g_rsMock.vfMutateAtCall > 0 && g_rsMock.vfInfoCalls == g_rsMock.vfMutateAtCall &&
        g_rsMock.vfMutateExpandMask) g_rsMock.vfMaskByte = 0xff;
    auto* bytes = static_cast<unsigned char*>(buf);
    memset(bytes + g_vfBackendPascal.infoMaskOffset, 0, 32);
    bytes[g_vfBackendPascal.infoMaskOffset] = g_rsMock.vfMaskByte;
    return 0;
}
static int rs_vf_status(void*, void* buf) {
    ++g_rsMock.vfStatusCalls;
    if (g_rsMock.failVfStatus) return -1;
    if (g_rsMock.vfMutateAtCall > 0 && g_rsMock.vfStatusCalls == g_rsMock.vfMutateAtCall &&
        g_rsMock.vfMutateTopo) { g_rsMock.vfVoltageShift = 6250u; g_rsMock.vfRaw[0] += 100; }
    const VfBackendSpec* b = &g_vfBackendPascal;
    auto* bytes = static_cast<unsigned char*>(buf);
    for (unsigned int i = 0; i < 8; ++i) {
        const unsigned int off = b->statusEntriesOffset + i * b->statusEntryStride;
        const unsigned int freq = (unsigned int)(3000000 + g_rsMock.vfRaw[i]);
        const unsigned int volt = 800000u + i * 10000u + g_rsMock.vfVoltageShift;
        memcpy(bytes + off, &freq, sizeof(freq));
        memcpy(bytes + off + 4, &volt, sizeof(volt));
    }
    return 0;
}
static int rs_vf_ctl_get(void*, void* buf) {
    const VfBackendSpec* b = &g_vfBackendPascal;
    auto* bytes = static_cast<unsigned char*>(buf);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        const unsigned int off = b->controlEntryBaseOffset + (unsigned int)i * b->controlEntryStride + b->controlEntryDeltaOffset;
        memcpy(bytes + off, &g_rsMock.vfRaw[i], sizeof(int));
    }
    return 0;
}
static int rs_vf_ctl_set(void*, void* buf) {
    ++g_rsMock.vfSetCalls;
    const VfBackendSpec* b = &g_vfBackendPascal;
    const auto* bytes = static_cast<const unsigned char*>(buf);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        const unsigned int off = b->controlEntryBaseOffset + (unsigned int)i * b->controlEntryStride + b->controlEntryDeltaOffset;
        int v = 0; memcpy(&v, bytes + off, sizeof(v));
        if (bytes[b->controlMaskOffset + i / 8] & (1u << (i % 8))) g_rsMock.vfRaw[i] = v;
    }
    if (g_rsMock.vfRepairDriftsGlobalMem) g_rsMock.memGlobal = 110;
    return 0;
}
static void* rs_vf_qi(unsigned int id) {
    if (id == g_vfBackendPascal.getInfoId) return reinterpret_cast<void*>(rs_vf_info);
    if (id == g_vfBackendPascal.getStatusId) return reinterpret_cast<void*>(rs_vf_status);
    if (id == g_vfBackendPascal.getControlId) return reinterpret_cast<void*>(rs_vf_ctl_get);
    if (id == g_vfBackendPascal.setControlId) return reinterpret_cast<void*>(rs_vf_ctl_set);
    return nullptr;
}

static int rs_check(bool ok, int code, int line, const char* label) {
    if (ok) return 0;
    std::fprintf(stderr, "linux_reset_safety_cases failure (%d) at line %d: %s\n", code, line, label);
    return code;
}
#define RS_ASSERT(cond, code, label) do { if (int rsRc_ = rs_check((cond), (code), __LINE__, (label))) return rsRc_; } while (0)

static int run_linux_reset_safety_cases(LinuxGpuState& lim) {
    LinuxApplyCeilingTransaction ceiling = {};
    char rErr[256] = {};
    // B1b/1c: manual fan write > persistedOwnedFanCount refuses with ZERO fan
    // writes, emergency 100% still succeeds, and inert Auto Apply on 0 fans
    // refuses while manual fan ownership is active.
    g_rsMock = {};
    g_rsMock.fanCount = 2u;
    g_rsMock.fanPolicy[0] = NVML_FAN_POLICY_MANUAL;
    g_rsMock.fanPolicy[1] = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    lim.nvml.getNumFans = rs_get_num_fans;
    lim.nvml.getFanControlPolicy = rs_get_fan_policy;
    lim.nvml.getFanSpeed = rs_get_fan_speed;
    lim.nvml.getTargetFanSpeed = rs_get_fan_speed;
    lim.nvml.setDefaultFanSpeed = rs_set_default_fan;
    lim.nvml.setFanSpeed = rs_set_fan_speed;
    lim.persistedOwnedFanCount = 1u; lim.ownedFanCount = 1u; lim.fanOwnershipMarkerActive = true;
    DesiredSettings fanFixed = {};
    fanFixed.hasFan = 1; fanFixed.fanMode = FAN_MODE_FIXED; fanFixed.fanPercent = 65;
    LinuxMutationResult overCap = lifetime_backend_apply(&lim, ceiling, &fanFixed, nullptr, &fanFixed, rErr, sizeof(rErr));
    RS_ASSERT(!overCap.success && g_rsMock.fanSpeedCalls == 0, 15837, "manual fan write > persistedOwnedFanCount refused");
    // The driver refuses Auto: every listed fan cools, whatever the marker covers.
    g_rsMock.fanPolicy[1] = NVML_FAN_POLICY_MANUAL;
    lim.nvml.setDefaultFanSpeed = nullptr;
    FanEmergencyHandbackReport cooled = {};
    RS_ASSERT(!lifetime_backend_emergency_fan_handback(&lim, &cooled) && g_rsMock.fanSpeedCalls == 2 &&
        cooled.outcome == FAN_HANDBACK_OUTCOME_EMERGENCY_COOLING, 15878, "emergency 100% fan write succeeds");
    lim.nvml.setDefaultFanSpeed = rs_set_default_fan;
    g_rsMock.fanCount = 0u; g_rsMock.fanAutoCalls = 0;
    DesiredSettings fanAuto = {};
    fanAuto.hasFan = 1; fanAuto.fanMode = FAN_MODE_AUTO; fanAuto.fanAuto = 1;
    LinuxMutationResult inertAuto = lifetime_backend_apply(&lim, ceiling, &fanAuto, &fanFixed, &fanAuto, rErr, sizeof(rErr));
    RS_ASSERT(!inertAuto.success && g_rsMock.fanAutoCalls == 0, 15879, "inert Auto Apply on 0 fans refused while manual owned");
    lim.persistedOwnedFanCount = lim.ownedFanCount = 0u; lim.fanOwnershipMarkerActive = false;

    // B2: legacy P0 memory Apply records GRAPHICS_SCALAR_RECOVERY_P0; Reset
    // with sustained P0 unavailability (while Global stays readable) refuses.
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.vfMaskByte = 0xff;
    lim.family = GPU_FAMILY_PASCAL;
    lim.gpuHandle = reinterpret_cast<GPU_HANDLE>(0x5678);
    lim.nvapiReady = true; lim.backend = &g_vfBackendPascal; lim.nvapiQi = rs_vf_qi;
    lim.nvml.getClockOffsets = rs_get_clock_p0; lim.nvml.setClockOffsets = rs_set_clock_p0;
    lim.nvml.getMemClkVfOffset = rs_get_mem_global; lim.nvml.setMemClkVfOffset = rs_set_mem_global;
    lim.memoryControlSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    DesiredSettings memLegacy = {}; memLegacy.hasMemOffset = 1; memLegacy.memOffsetMHz = 100;
    LinuxMutationResult memApply = lifetime_backend_apply(&lim, ceiling, &memLegacy, nullptr, &memLegacy, rErr, sizeof(rErr));
    RS_ASSERT(memApply.success && g_rsMock.memP0 == 200 && lim.memoryControlSurfaces == GRAPHICS_SCALAR_RECOVERY_P0, 15880, "legacy P0 Apply records P0 surface");
    g_rsMock.p0Supported = false; g_rsMock.memWrites = 0;
    const LinuxResetOwnershipPlan p0ReqPlan = {
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, false,
        linux_backend_topology_signature(&lim), GRAPHICS_SCALAR_RECOVERY_P0};
    LinuxHardwareSnapshot p0Snap = {};
    RS_ASSERT(!lifetime_backend_capture_reset_snapshot(&lim, &memLegacy, &p0Snap, rErr, sizeof(rErr), p0ReqPlan), 15881, "Reset capture fails when persisted P0 unavailable");
    LinuxMutationResult p0Miss = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), p0ReqPlan);
    RS_ASSERT(!p0Miss.success && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 200, 15882, "Reset refuses when persisted P0 unavailable");
    g_rsMock.p0Supported = true;
    LinuxMutationResult p0Ok = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), p0ReqPlan);
    RS_ASSERT(p0Ok.success && g_rsMock.memP0 == 0, 15883, "Reset succeeds once persisted P0 returns");

    // B3: stable partial VF mask (0x7f) with populated point 7 (210000 Hz)
    // clobbered by memory Reset fails forward AND rollback when point 7 stays 0.
    g_rsMock.vfMaskByte = 0x7f; g_rsMock.vfRaw[7] = 420; g_rsMock.memP0 = 200;
    g_rsMock.memClobbersVf = true;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b3Before = {};
    RS_ASSERT(lifetime_backend_capture_reset_snapshot(&lim, &memLegacy, &b3Before, rErr, sizeof(rErr), p0ReqPlan), 15884, "partial VF mask 0x7f reset capture");
    LinuxMutationResult b3Res = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), p0ReqPlan, &b3Before);
    RS_ASSERT(!b3Res.success && !b3Res.rollbackSucceeded, 15885, "unrestored non-editable point 7 fails Reset + rollback");
    g_rsMock.memClobbersVf = false; g_rsMock.memP0 = 0; g_rsMock.vfRaw[7] = 0;
    RS_ASSERT(!lifetime_backend_restore_snapshot(&lim, ceiling, &b3Before, LINUX_MUTATION_MEM_OFFSET, rErr, sizeof(rErr)), 15886, "restore fails when point 7 stays 0");
    g_rsMock.memRestoreRestoresPt7 = true; g_rsMock.memP0 = 0; g_rsMock.vfRaw[7] = 0;
    RS_ASSERT(lifetime_backend_restore_snapshot(&lim, ceiling, &b3Before, LINUX_MUTATION_MEM_OFFSET, rErr, sizeof(rErr)) && g_rsMock.vfRaw[7] == 420, 15887, "restore succeeds when point 7 restored");

    // B4a/4b: final-read topology shift or mask expansion refuses BEFORE write
    // with ZERO memory/VF writes and anyWrite==false.
    g_rsMock.memRestoreRestoresPt7 = false; g_rsMock.vfMaskByte = 0x7f; g_rsMock.vfRaw[7] = 0;
    g_rsMock.vfVoltageShift = 0; g_rsMock.memP0 = 200;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b4Before = {};
    const LinuxResetOwnershipPlan b4Plan = {
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, true,
        linux_backend_topology_signature(&lim), GRAPHICS_SCALAR_RECOVERY_P0};
    RS_ASSERT(lifetime_backend_capture_reset_snapshot(&lim, &memLegacy, &b4Before, rErr, sizeof(rErr), b4Plan), 15888, "B4 reset capture");
    g_rsMock.vfStatusCalls = g_rsMock.vfSetCalls = g_rsMock.memWrites = 0;
    g_rsMock.vfMutateAtCall = 2; g_rsMock.vfMutateTopo = true;
    LinuxMutationResult b4a = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), b4Plan, &b4Before);
    RS_ASSERT(!b4a.success && !b4a.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.vfSetCalls == 0, 15889, "final-read VF topology shift refuses Reset pre-write");
    g_rsMock.vfMutateTopo = false; g_rsMock.vfVoltageShift = 0; g_rsMock.vfRaw[0] = 0;
    lifetime_backend_refresh(&lim);
    g_rsMock.vfInfoCalls = g_rsMock.vfSetCalls = g_rsMock.memWrites = 0;
    g_rsMock.vfMutateAtCall = 2; g_rsMock.vfMutateExpandMask = true;
    LinuxMutationResult b4b = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), b4Plan, &b4Before);
    RS_ASSERT(!b4b.success && !b4b.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.vfSetCalls == 0, 15890, "final-read VF mask expansion refuses Reset pre-write");

    // B4c: full Reset refreshes VF topology before CURVE and refuses with ZERO
    // VF writes when preceding MEM_OFFSET shifts the voltage grid.
    g_rsMock.vfMutateExpandMask = false; g_rsMock.vfMutateAtCall = 0;
    g_rsMock.vfMaskByte = 0xff; g_rsMock.vfVoltageShift = 0; g_rsMock.memP0 = 200;
    g_rsMock.memShiftsVoltage = true; g_rsMock.vfSetCalls = 0;
    auto noopResetLock = [](nvmlDevice_t) -> nvmlReturn_t { return NVML_SUCCESS; };
    auto noopSetLock = [](nvmlDevice_t, unsigned int, unsigned int) -> nvmlReturn_t { return NVML_SUCCESS; };
    lim.nvml.resetGpuLockedClocks = noopResetLock; lim.nvml.setGpuLockedClocks = noopSetLock;
    lifetime_backend_refresh(&lim);
    const LinuxResetOwnershipPlan fullTopoPlan = {
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, false, false, false,
        linux_backend_topology_signature(&lim), GRAPHICS_SCALAR_RECOVERY_P0};
    LinuxMutationResult b4c = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), fullTopoPlan);
    RS_ASSERT(!b4c.success && g_rsMock.vfSetCalls == 0, 15891, "full Reset refreshes VF before CURVE and refuses shifted grid");

    // R6 regressions (Neon Blocking #1 + Astra R6 B1/B2/B3):
    g_rsMock = {};
    g_rsMock.fanCount = 1u;
    g_rsMock.fanPolicy[0] = g_rsMock.fanPolicy[1] = NVML_FAN_POLICY_MANUAL;
    g_rsMock.fanTarget[0] = g_rsMock.fanTarget[1] = 30u;
    lim.ownedFanCount = lim.persistedOwnedFanCount = 2u; lim.fanOwnershipMarkerActive = true;
    RS_ASSERT(!lifetime_backend_set_curve_fan_percent(&lim, 80u) && g_rsMock.fanSpeedCalls == 0, 15892, "curve worker refuses manual undercount 1<2");
    LinuxMutationResult underManual = lifetime_backend_apply(&lim, ceiling, &fanFixed, &fanFixed, &fanFixed, rErr, sizeof(rErr));
    RS_ASSERT(!underManual.success && g_rsMock.fanSpeedCalls == 0, 15893, "manual Apply refuses undercount 1<2");
    cooled = {};
    RS_ASSERT(!lifetime_backend_emergency_fan_handback(&lim, &cooled) && g_rsMock.fanSpeedCalls == 1 &&
        g_rsMock.fanAutoCalls == 0 && cooled.outcome == FAN_HANDBACK_OUTCOME_PARTIAL,
        15894, "an undercounted handback cools the visible fan and does not call the other one safe");
    lim.ownedFanCount = lim.persistedOwnedFanCount = 0u; lim.fanOwnershipMarkerActive = false;

    // Astra R6 B1: read-only zero-valued P0 (no setClockOffsets) must NOT block Reset of writable GLOBAL.
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 0; g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.getClockOffsets = rs_get_clock_p0; lim.nvml.setClockOffsets = nullptr;
    lim.nvml.getMemClkVfOffset = rs_get_mem_global; lim.nvml.setMemClkVfOffset = rs_set_mem_global;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    lifetime_backend_refresh(&lim);
    const LinuxResetOwnershipPlan globalOnlyPlan = {
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, true, false, false,
        linux_backend_topology_signature(&lim), GRAPHICS_SCALAR_RECOVERY_GLOBAL};
    LinuxMutationResult roP0Reset = lifetime_backend_reset(&lim, ceiling, &memLegacy, rErr, sizeof(rErr), globalOnlyPlan);
    RS_ASSERT(roP0Reset.success && g_rsMock.memGlobal == 0 && g_rsMock.memP0 == 0, 15895, "read-only zero P0 does not block GLOBAL Reset");

    // Astra R6 B2: legacy memory fallback (P0=10 rejected, GLOBAL=30->200) & inverse unwritable-getter P0.
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.rejectP0Setter = true; g_rsMock.memP0 = 10; g_rsMock.memGlobal = 30; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.setClockOffsets = rs_set_clock_p0; lim.memoryControlSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b2Before = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &memLegacy, &b2Before, rErr, sizeof(rErr)) &&
        (b2Before.resetMemory.validMask & ((1u << CLOCK_OFFSET_SURFACE_P0) | (1u << CLOCK_OFFSET_SURFACE_GLOBAL))) ==
            ((1u << CLOCK_OFFSET_SURFACE_P0) | (1u << CLOCK_OFFSET_SURFACE_GLOBAL)),
        15896, "legacy memory Apply captures both P0 and GLOBAL preimages");
    LinuxMutationResult b2Apply = lifetime_backend_apply(&lim, ceiling, &memLegacy, nullptr, &memLegacy, rErr, sizeof(rErr));
    RS_ASSERT(b2Apply.success && g_rsMock.memGlobal == 200 && g_rsMock.memP0 == 10, 15897, "legacy fallback writes GLOBAL leaving P0=10");
    RS_ASSERT(lifetime_backend_restore_snapshot(&lim, ceiling, &b2Before, LINUX_MUTATION_MEM_OFFSET, rErr, sizeof(rErr)) &&
        g_rsMock.memGlobal == 30 && g_rsMock.memP0 == 10, 15898, "rollback restores GLOBAL 200->30");
    g_rsMock.p0Supported = false; g_rsMock.rejectP0Setter = false; g_rsMock.memP0 = 10; g_rsMock.memGlobal = 30;
    lifetime_backend_refresh(&lim);
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &memLegacy, &b2Before, rErr, sizeof(rErr)), 15899, "inverse B2 capture");
    LinuxMutationResult b2Inv = lifetime_backend_apply(&lim, ceiling, &memLegacy, nullptr, &memLegacy, rErr, sizeof(rErr));
    RS_ASSERT(b2Inv.success && g_rsMock.memGlobal == 200 && g_rsMock.memP0 == 10, 16001, "inverse B2 leaves unwritable-getter P0 untouched");

    // Astra R6 B3: DESIRED_SCOPE_EXPLICIT_RELEASE clears BOTH surfaces when
    // memoryControlSurfaces == 3 (P0 | GLOBAL), and refuses if P0 is missing!
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 200; g_rsMock.memGlobal = 150; g_rsMock.vfMaskByte = 0xff;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_ALL;
    lifetime_backend_refresh(&lim);
    DesiredSettings scopedRelease = {};
    scopedRelease.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    scopedRelease.hasMemOffset = 1;
    DesiredSettings emptyOwned = {};
    g_rsMock.p0Supported = false;
    LinuxMutationResult b3Miss = lifetime_backend_apply(&lim, ceiling, &scopedRelease, &memLegacy, &emptyOwned, rErr, sizeof(rErr));
    RS_ASSERT(!b3Miss.success && g_rsMock.memP0 == 200 && g_rsMock.memGlobal == 150, 16002, "EXPLICIT_RELEASE refuses when persisted P0 missing");
    g_rsMock.p0Supported = true;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult b3Both = lifetime_backend_apply(&lim, ceiling, &scopedRelease, &memLegacy, &emptyOwned, rErr, sizeof(rErr));
    RS_ASSERT(b3Both.success && b3Both.memoryReleased && g_rsMock.memP0 == 0 && g_rsMock.memGlobal == 0, 16003, "EXPLICIT_RELEASE zeroes both P0 and GLOBAL");

    // R7 regressions (Neon Blocking #1 + Should-fix #1):
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 0; g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.getClockOffsets = rs_get_clock_p0; lim.nvml.setClockOffsets = nullptr;
    lim.nvml.getMemClkVfOffset = rs_get_mem_global; lim.nvml.setMemClkVfOffset = rs_set_mem_global;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    lifetime_backend_refresh(&lim);
    DesiredSettings prevGlobal = {};
    prevGlobal.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    prevGlobal.hasMemOffset = 1; prevGlobal.memOffsetMHz = 100;
    desired_memory_set_precise(&prevGlobal, 100000000LL, CLOCK_OFFSET_SURFACE_GLOBAL);
    DesiredSettings updGlobal = {};
    updGlobal.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    updGlobal.hasMemOffset = 1; updGlobal.memOffsetMHz = 150;
    desired_memory_set_precise(&updGlobal, 150000000LL, CLOCK_OFFSET_SURFACE_GLOBAL);
    LinuxMutationResult r7UpdRo = lifetime_backend_apply(&lim, ceiling, &updGlobal, &prevGlobal, &updGlobal, rErr, sizeof(rErr));
    RS_ASSERT(r7UpdRo.success && g_rsMock.memGlobal == 300 && g_rsMock.memP0 == 0, 16004, "GLOBAL UPDATE_INCLUDED with read-only P0");
    DesiredSettings relGlobal = {};
    relGlobal.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    relGlobal.hasMemOffset = 1;
    LinuxMutationResult r7RelRo = lifetime_backend_apply(&lim, ceiling, &relGlobal, &updGlobal, &emptyOwned, rErr, sizeof(rErr));
    RS_ASSERT(r7RelRo.success && r7RelRo.memoryReleased && g_rsMock.memGlobal == 0 && g_rsMock.memP0 == 0, 16005, "GLOBAL EXPLICIT_RELEASE with read-only P0");
    lim.nvml.setClockOffsets = rs_set_clock_p0;
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult r7UpdRw = lifetime_backend_apply(&lim, ceiling, &updGlobal, &prevGlobal, &updGlobal, rErr, sizeof(rErr));
    RS_ASSERT(r7UpdRw.success && g_rsMock.memGlobal == 300 && g_rsMock.memP0 == 10, 16006, "GLOBAL UPDATE_INCLUDED leaves writable P0 untouched");
    lim.permittedApplyMemMask = (1u << CLOCK_OFFSET_SURFACE_GLOBAL);
    RS_ASSERT(!nvml_set_clock_offset(&lim, NVML_CLOCK_MEM, 50, CLOCK_OFFSET_SURFACE_P0) && g_rsMock.memP0 == 10, 16007, "exact-surface permittedApplyMemMask blocks P0");
    lim.permittedApplyMemMask = 0u;
    g_rsMock.vfStatusCalls = g_rsMock.memWrites = 0;
    g_rsMock.vfMutateAtCall = 2; g_rsMock.vfMutateTopo = true;
    g_rsMock.memGlobal = 300;
    LinuxMutationResult r7Sf1 = lifetime_backend_apply(&lim, ceiling, &relGlobal, &updGlobal, &emptyOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r7Sf1.success && !r7Sf1.anyWrite && !r7Sf1.rollbackAttempted && g_rsMock.memWrites == 0, 15846, "pre-write VF shift in release sets memRefusedBeforeWrite");

    // Astra R8 B1..B4 + R9 B2/B4/Should-fix:
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.setClockOffsets = rs_set_clock_p0;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_ALL;
    lifetime_backend_refresh(&lim);
    DesiredSettings fanSparse = {};
    fanSparse.applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    fanSparse.hasFan = 1; fanSparse.fanMode = FAN_MODE_FIXED; fanSparse.fanPercent = 65;
    LinuxHardwareSnapshot b1Snap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &fanSparse, &b1Snap, rErr, sizeof(rErr), nullptr, &fanSparse) && b1Snap.resetMemory.validMask == 0u, 15847, "fan-only UPDATE_INCLUDED captures 0 memory preimages");
    LinuxMutationResult b1Res = lifetime_backend_apply(&lim, ceiling, &fanSparse, nullptr, &fanSparse, rErr, sizeof(rErr), &b1Snap);
    RS_ASSERT(b1Res.success && !b1Res.memoryReleased && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 10 && g_rsMock.memGlobal == 200 && lim.memoryControlSurfaces == GRAPHICS_SCALAR_RECOVERY_ALL, 15848, "fan-only UPDATE_INCLUDED leaves memory untouched");

    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = false; g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 30; g_rsMock.vfMaskByte = 0xff;
    lim.memoryControlSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b2aSnap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &memLegacy, &b2aSnap, rErr, sizeof(rErr)) && b2aSnap.resetMemory.validMask == (1u << CLOCK_OFFSET_SURFACE_GLOBAL), 15849, "B2a capture covers GLOBAL only");
    g_rsMock.p0Supported = true;
    LinuxMutationResult b2aRes = lifetime_backend_apply(&lim, ceiling, &memLegacy, nullptr, &memLegacy, rErr, sizeof(rErr), &b2aSnap);
    RS_ASSERT(b2aRes.success && g_rsMock.memP0 == 10 && g_rsMock.memGlobal == 200, 15850, "B2a pinned to GLOBAL even after P0 appears");
    RS_ASSERT(lifetime_backend_restore_snapshot(&lim, ceiling, &b2aSnap, LINUX_MUTATION_MEM_OFFSET, rErr, sizeof(rErr)) && g_rsMock.memGlobal == 30 && g_rsMock.memP0 == 10, 15851, "B2a rollback restores GLOBAL");

    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 0; g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.setClockOffsets = nullptr; lim.memoryControlSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    DesiredSettings repNoMem = {};
    repNoMem.applicationScope = DESIRED_SCOPE_REPLACE_PROFILE;
    repNoMem.hasFan = 1; repNoMem.fanMode = FAN_MODE_FIXED; repNoMem.fanPercent = 65;
    LinuxHardwareSnapshot b2bSnap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &repNoMem, &b2bSnap, rErr, sizeof(rErr), &memLegacy, &repNoMem) && b2bSnap.resetMemory.validMask == (1u << CLOCK_OFFSET_SURFACE_GLOBAL), 15852, "B2b REPLACE_PROFILE captures GLOBAL preimage");
    LinuxMutationResult b2bRes = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr), &b2bSnap);
    RS_ASSERT(b2bRes.success && b2bRes.memoryReleased && g_rsMock.memGlobal == 0, 15853, "B2b REPLACE_PROFILE zeroes GLOBAL");
    RS_ASSERT(lifetime_backend_restore_snapshot(&lim, ceiling, &b2bSnap, LINUX_MUTATION_MEM_OFFSET, rErr, sizeof(rErr)) && g_rsMock.memGlobal == 200, 15854, "B2b rollback restores GLOBAL");

    g_rsMock.memGlobal = 200; g_rsMock.vfRaw[0] = 200; g_rsMock.memClobbersVf = true;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b3Snap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &repNoMem, &b3Snap, rErr, sizeof(rErr), &memLegacy, &repNoMem) && b3Snap.curveValid, 15855, "B3 capture sees valid curve");
    g_rsMock.failVfStatus = true; g_rsMock.memWrites = 0;
    LinuxMutationResult r8B3 = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr), &b3Snap);
    RS_ASSERT(!r8B3.success && !r8B3.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memGlobal == 200 && g_rsMock.vfRaw[0] == 200, 15856, "B3 VF loss during refresh refuses pre-write");
    // Astra R9 B4a: VF lost BEFORE capture_apply_snapshot on VF-capable GPU (vfEverObserved==true) refuses pre-write!
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b4aOuter = {};
    RS_ASSERT(!lifetime_backend_capture_apply_snapshot(&lim, &repNoMem, &b4aOuter, rErr, sizeof(rErr), &memLegacy, &repNoMem), 16008, "R9-B4a earlier VF loss refused by vfEverObserved");
    // Astra R9 B4b: inverse — outer rollbackSnapshot lacks curveValid, then VF becomes available -> refuses pre-write!
    g_rsMock.failVfStatus = false;
    b4aOuter = b3Snap; b4aOuter.curveValid = false;
    LinuxMutationResult r9B4Inv = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr), &b4aOuter);
    RS_ASSERT(!r9B4Inv.success && !r9B4Inv.anyWrite && g_rsMock.memWrites == 0, 16009, "R9-B4b VF appearing after outer snapshot refuses pre-write");

    g_rsMock.failVfStatus = false; g_rsMock.vfRepairDriftsGlobalMem = true;
    g_rsMock.memGlobal = 200; g_rsMock.vfRaw[0] = 200; g_rsMock.memClobbersVf = true;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot b4Snap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &repNoMem, &b4Snap, rErr, sizeof(rErr), &memLegacy, &repNoMem), 15857, "B4 capture");
    LinuxMutationResult r8B4 = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr), &b4Snap);
    RS_ASSERT(!r8B4.success && r8B4.rollbackSucceeded && g_rsMock.memGlobal == 200, 15858, "B4 VF repair mem drift fails and rolls back GLOBAL");
    g_rsMock.failGlobalNonZeroSet = true;
    LinuxMutationResult r8B4Fail = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr), &b4Snap);
    RS_ASSERT(!r8B4Fail.success && !r8B4Fail.rollbackSucceeded &&
        (lim.memoryControlSurfaces & GRAPHICS_SCALAR_RECOVERY_GLOBAL) != 0,
        16010, "B4 failed rollback retains GLOBAL memoryControlSurfaces");
    g_rsMock.failGlobalNonZeroSet = false;

    // Astra R9 B2: legacy boot-profile cleanup omitting memory routes through owned GLOBAL surface, leaving P0=10 untouched!
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0xff;
    lim.nvml.setClockOffsets = rs_set_clock_p0;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    lifetime_backend_refresh(&lim);
    DesiredSettings legCleanReq = {}; legCleanReq.hasMemOffset = 1; legCleanReq.memOffsetMHz = 0;
    legCleanReq.hasFan = 1; legCleanReq.fanMode = FAN_MODE_FIXED; legCleanReq.fanPercent = 65;
    DesiredSettings legCleanOwned = {}; legCleanOwned.hasFan = 1; legCleanOwned.fanMode = FAN_MODE_FIXED; legCleanOwned.fanPercent = 65;
    LinuxHardwareSnapshot legSnap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &legCleanReq, &legSnap, rErr, sizeof(rErr), &memLegacy, &legCleanOwned) &&
        legSnap.resetMemory.validMask == (1u << CLOCK_OFFSET_SURFACE_GLOBAL), 16011, "R9-B2 legacy cleanup captures GLOBAL only");
    LinuxMutationResult r9B2 = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr), &legSnap);
    RS_ASSERT(r9B2.success && r9B2.memoryReleased && g_rsMock.memGlobal == 0 && g_rsMock.memP0 == 10, 16012, "R9-B2 legacy cleanup zeroes GLOBAL leaving P0=10");

    // Astra R10 SF2: migrated legacy record without surface evidence refuses ambiguous P0=10/GLOBAL=200 cleanup!
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.memWrites = 0;
    lim.memoryControlSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    RS_ASSERT(!lifetime_backend_capture_apply_snapshot(&lim, &legCleanReq, &legSnap, rErr, sizeof(rErr), &memLegacy, &legCleanOwned),
        16015, "R10-SF2 migrated legacy capture refuses ambiguous P0+GLOBAL");
    LinuxMutationResult r10AmbLeg = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r10AmbLeg.success && !r10AmbLeg.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 10 && g_rsMock.memGlobal == 200,
        16016, "R10-SF2 migrated legacy cleanup refuses ambiguous P0+GLOBAL with zero writes");
    LinuxMutationResult r10AmbScp = lifetime_backend_apply(&lim, ceiling, &repNoMem, &memLegacy, &repNoMem, rErr, sizeof(rErr));
    RS_ASSERT(!r10AmbScp.success && !r10AmbScp.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 10 && g_rsMock.memGlobal == 200,
        16017, "R10-SF2 migrated scoped REPLACE_PROFILE refuses ambiguous P0+GLOBAL with zero writes");
    // Unambiguous single-surface migrated legacy cleanup (read-only P0=0, writable GLOBAL=200) still zeroes GLOBAL.
    g_rsMock.memP0 = 0; lim.nvml.setClockOffsets = nullptr;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult r10Unamb = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(r10Unamb.success && r10Unamb.memoryReleased && g_rsMock.memGlobal == 0,
        16018, "R10-SF2 unambiguous single-surface migrated legacy cleanup succeeds");
    // Astra R11 B3: failed memory getters (NVML_ERROR_UNKNOWN / NVML_ERROR_NO_PERMISSION) must NOT be mistaken for absent!
    lim.nvml.setClockOffsets = rs_set_clock_p0;
    lim.memoryControlSurfaces = 0u;
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.memWrites = 0;
    g_rsMock.globalGetStatus = NVML_ERROR_UNKNOWN;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult r11GlErr = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r11GlErr.success && !r11GlErr.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 10,
        16019, "R11-B3 GLOBAL NVML_ERROR_UNKNOWN refuses unrecorded cleanup with zero writes");
    g_rsMock.globalGetStatus = NVML_SUCCESS;
    g_rsMock.p0GetStatus = NVML_ERROR_NO_PERMISSION;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult r11P0Err = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r11P0Err.success && !r11P0Err.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memGlobal == 200,
        16020, "R11-B3 P0 NVML_ERROR_NO_PERMISSION refuses unrecorded cleanup with zero writes");
    g_rsMock.p0GetStatus = NVML_SUCCESS;
    // Astra R12 B2 + R13 B1/B2/SF2: unrecorded dual-zero cleanup is verify-only:
    // outer capture leaves resetMemory.validMask==0 (PREPARED never marks unowned
    // surfaces owned), pins verifyOnlyMemoryMask, refuses promotion to write, and
    // reports anyWrite==false on verified zero-setter success.
    g_rsMock.memP0 = 0; g_rsMock.memGlobal = 0; g_rsMock.memWrites = 0;
    lim.memoryControlSurfaces = 0u; lim.observedWritableMemSurfaces = 0u;
    lifetime_backend_refresh(&lim);
    LinuxHardwareSnapshot vZeroSnap = {};
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &legCleanReq, &vZeroSnap, rErr, sizeof(rErr), &memLegacy, &legCleanOwned) &&
        vZeroSnap.resetMemory.validMask == 0u &&
        vZeroSnap.verifyOnlyMemoryMask == ((1u << CLOCK_OFFSET_SURFACE_P0) | (1u << CLOCK_OFFSET_SURFACE_GLOBAL)),
        16025, "R13-B2 dual-zero capture leaves resetMemory.validMask==0 and sets verifyOnlyMemoryMask");
    // Promotion refusal (R13-B1): P0 transiently NOT_SUPPORTED + GLOBAL=200 must NOT promote verify-only to write!
    g_rsMock.p0Supported = false; g_rsMock.memGlobal = 200; g_rsMock.memWrites = 0;
    lim.observedWritableMemSurfaces = 0u; // prove verifyOnlyMemoryMask alone blocks promotion too!
    LinuxMutationResult r13Prom = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr), &vZeroSnap);
    RS_ASSERT(!r13Prom.success && !r13Prom.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memGlobal == 200,
        16026, "R13-B1 verify-only release refuses promotion to writable GLOBAL cleanup");
    g_rsMock.p0Supported = true; g_rsMock.memGlobal = 0; g_rsMock.memWrites = 0;
    lim.memoryControlSurfaces = 0u; lim.observedWritableMemSurfaces = 0u;
    DesiredSettings emptyOwnedClean = {};
    DesiredSettings relOnlyReq = {}; relOnlyReq.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE; relOnlyReq.hasMemOffset = 1;
    LinuxHardwareSnapshot relZeroSnap = {};
    lifetime_backend_refresh(&lim);
    RS_ASSERT(lifetime_backend_capture_apply_snapshot(&lim, &relOnlyReq, &relZeroSnap, rErr, sizeof(rErr), &memLegacy, &emptyOwnedClean) &&
        relZeroSnap.resetMemory.validMask == 0u && relZeroSnap.verifyOnlyMemoryMask != 0u,
        16021, "R12-B2 clean unrecorded dual-zero capture");
    LinuxMutationResult r12ZeroOk = lifetime_backend_apply(&lim, ceiling, &relOnlyReq, &memLegacy, &emptyOwnedClean, rErr, sizeof(rErr), &relZeroSnap);
    RS_ASSERT(r12ZeroOk.success && r12ZeroOk.memoryReleased && !r12ZeroOk.anyWrite &&
        r12ZeroOk.attemptedPhases == 0u && g_rsMock.memWrites == 0,
        16027, "R13-SF2 verify-only dual-zero success sets anyWrite=false and attemptedPhases=0");
    lim.memoryControlSurfaces = 0u;
    g_rsMock.memP0 = 0; g_rsMock.memGlobal = 0; g_rsMock.memWrites = 0;
    g_rsMock.globalGetCalls = 0; g_rsMock.globalDriftAtCall = 2;
    g_rsMock.globalDriftVal = 200; g_rsMock.globalDriftStatus = NVML_SUCCESS;
    LinuxMutationResult r12Drift = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r12Drift.success && g_rsMock.globalGetCalls >= 2 && g_rsMock.memWrites == 0 && g_rsMock.memGlobal == 200,
        16022, "R12-B2 unrecorded dual-zero refuses late GLOBAL=200 with zero setters");
    g_rsMock.memGlobal = 0; g_rsMock.memWrites = 0;
    g_rsMock.globalGetCalls = 0; g_rsMock.globalDriftAtCall = 2;
    g_rsMock.globalDriftStatus = NVML_ERROR_UNKNOWN;
    LinuxMutationResult r12Err = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r12Err.success && g_rsMock.globalGetCalls >= 2 && g_rsMock.memWrites == 0,
        16023, "R12-B2 unrecorded dual-zero refuses late NVML_ERROR_UNKNOWN with zero setters");
    g_rsMock.globalDriftAtCall = 0; g_rsMock.globalDriftStatus = NVML_SUCCESS;
    // Astra R12 SF1: precise-but-unbound previous intent refuses explicit P0 release when P0=10/GLOBAL=200!
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.memWrites = 0;
    lim.memoryControlSurfaces = 0u;
    DesiredSettings precUnbound = memLegacy;
    precUnbound.memOffsetPrecise = 1; precUnbound.memOffsetHz = 100000000LL;
    precUnbound.memOffsetSurface = CLOCK_OFFSET_SURFACE_UNSPECIFIED;
    DesiredSettings expP0Rel = {}; expP0Rel.applicationScope = DESIRED_SCOPE_EXPLICIT_RELEASE;
    expP0Rel.hasMemOffset = 1; expP0Rel.memOffsetPrecise = 1; expP0Rel.memOffsetSurface = CLOCK_OFFSET_SURFACE_P0;
    lifetime_backend_refresh(&lim);
    LinuxMutationResult r12Sf1 = lifetime_backend_apply(&lim, ceiling, &expP0Rel, &precUnbound, &emptyOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r12Sf1.success && !r12Sf1.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memP0 == 10 && g_rsMock.memGlobal == 200,
        16024, "R12-SF1 precise-but-unbound migrated intent refuses named P0 release as ambiguous");
    // Astra R14 B2: ordinary snapshot acquisition records writable P0 in observedWritableMemSurfaces,
    // so transient P0 NOT_SUPPORTED during subsequent migrated legacy cleanup still refuses GLOBAL=200!
    g_rsMock.memP0 = 10; g_rsMock.memGlobal = 200; g_rsMock.memWrites = 0;
    g_rsMock.p0Supported = true; g_rsMock.globalSupported = true;
    lim.memoryControlSurfaces = 0u; lim.observedWritableMemSurfaces = 0u;
    LinuxHardwareSnapshot obsSnap = {};
    RS_ASSERT(lifetime_backend_capture_snapshot(&lim, &obsSnap, rErr, sizeof(rErr)) &&
        (lim.observedWritableMemSurfaces & GRAPHICS_SCALAR_RECOVERY_P0) != 0u,
        16028, "R14-B2 ordinary capture_snapshot records writable P0 observation");
    g_rsMock.p0Supported = false;
    LinuxMutationResult r14B2 = lifetime_backend_apply(&lim, ceiling, &legCleanReq, &memLegacy, &legCleanOwned, rErr, sizeof(rErr));
    RS_ASSERT(!r14B2.success && !r14B2.anyWrite && g_rsMock.memWrites == 0 && g_rsMock.memGlobal == 200,
        16029, "R14-B2 transient P0 NOT_SUPPORTED after snapshot observation refuses migrated GLOBAL cleanup");
    g_rsMock.p0Supported = true;
    // Astra R15 B1 + Neon SF1: fan rollback snapshot must be valid and match live fan count on actual fan writes!
    g_rsMock.fanCount = 1u; g_rsMock.fanAutoCalls = 0;
    LinuxHardwareSnapshot outerOneFan = {};
    RS_ASSERT(lifetime_backend_capture_snapshot(&lim, &outerOneFan, rErr, sizeof(rErr)) &&
        outerOneFan.fanValid && outerOneFan.fanCount == 1u,
        16030, "R15-B1 capture outer 1-fan rollback snapshot");
    g_rsMock.fanCount = 2u; g_rsMock.fanAutoCalls = 0;
    DesiredSettings autoFanReq = {}; autoFanReq.hasFan = 1; autoFanReq.fanMode = FAN_MODE_AUTO; autoFanReq.fanAuto = 1;
    LinuxMutationResult r15Expand = lifetime_backend_apply(&lim, ceiling, &autoFanReq, nullptr, &autoFanReq, rErr, sizeof(rErr), &outerOneFan);
    RS_ASSERT(!r15Expand.success && !r15Expand.anyWrite && g_rsMock.fanAutoCalls == 0,
        16031, "R15-B1 fan count expansion 1->2 outside rollback snapshot refuses pre-write");
    LinuxHardwareSnapshot invalidOuterFan = outerOneFan;
    invalidOuterFan.fanValid = false;
    g_rsMock.fanAutoCalls = 0;
    LinuxMutationResult r15Invalid = lifetime_backend_apply(&lim, ceiling, &autoFanReq, nullptr, &autoFanReq, rErr, sizeof(rErr), &invalidOuterFan);
    RS_ASSERT(!r15Invalid.success && !r15Invalid.anyWrite && g_rsMock.fanAutoCalls == 0,
        16032, "R15-B1 invalid outer fan preimage refuses live fan write pre-write");

    // Astra R9 Should-fix: final pre-write VF topology/mask shift in ordinary Apply refuses pre-write!
    g_rsMock = {};
    g_rsMock.fanCount = 2u; g_rsMock.p0Supported = g_rsMock.globalSupported = true;
    g_rsMock.memGlobal = 200; g_rsMock.vfMaskByte = 0x7f;
    lim.memoryControlSurfaces = GRAPHICS_SCALAR_RECOVERY_GLOBAL;
    lifetime_backend_refresh(&lim);
    g_rsMock.vfStatusCalls = g_rsMock.memWrites = 0;
    g_rsMock.vfMutateAtCall = 2; g_rsMock.vfMutateTopo = true;
    LinuxMutationResult r9SfTopo = lifetime_backend_apply(&lim, ceiling, &updGlobal, &prevGlobal, &updGlobal, rErr, sizeof(rErr));
    RS_ASSERT(!r9SfTopo.success && !r9SfTopo.anyWrite && g_rsMock.memWrites == 0, 16013, "R9-SF ordinary Apply refuses final-read VF topology shift pre-write");
    g_rsMock.vfMutateTopo = false; g_rsMock.vfVoltageShift = 0; g_rsMock.vfRaw[0] = 0;
    g_rsMock.vfMaskByte = 0x7f;
    lifetime_backend_refresh(&lim);
    g_rsMock.vfInfoCalls = g_rsMock.memWrites = 0;
    g_rsMock.vfMutateAtCall = 2; g_rsMock.vfMutateExpandMask = true;
    LinuxMutationResult r9SfMask = lifetime_backend_apply(&lim, ceiling, &updGlobal, &prevGlobal, &updGlobal, rErr, sizeof(rErr));
    RS_ASSERT(!r9SfMask.success && !r9SfMask.anyWrite && g_rsMock.memWrites == 0, 16014, "R9-SF ordinary Apply refuses final-read VF mask expansion pre-write");
    #undef RS_ASSERT
    return 0;
}

#endif
