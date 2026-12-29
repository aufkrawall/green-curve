// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated Windows service simulation suites 5-8:
//   Suite 5 (15765-15779): Fresh driver install, driver upgrade install
//                          (mapped vs on-disk detection, mature vs immature &
//                          standby-frozen unbiased proof, non-demand SCM start
//                          rejection, restart-loop spam ledger), and PnP disable
//   Suite 6 (15780-15789): Multi-GPU isolation (Blackwell+Pascal with swapped
//                          NVML/NvAPI order, dual identical Ampere PCI BDF)
//   Suite 7 (15790-15809): Multi-user & privilege-escalation security suite
//   Suite 8 (15810-15819): Seeded deterministic Windows stateful random-walk

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_SYS_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_SYS_H

#if defined(_WIN32)

#include "windows_full_sim_scenarios_core.h"
#include "sim_reference_model.h"
#include <cstdlib>

namespace win_sim {

// ============================================================================
// Suite 5: Fresh Driver Install, Driver Upgrade Install, & PnP Suspend/Resume
// ============================================================================
inline int run_suite_5_driver_lifecycle(SimServiceHost& host) {
    // 5A. Fresh driver install: start with NO NVIDIA driver installed -> install -> Apply!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(), 42, 25);
        host.world.nvmlInstalled = false;
        host.world.nvapiInstalled = false;
        const bool initialHw = host.start_service();
        WIN_SIM_CHECK(!initialHw && !g_app.loaded, 15765,
                      "fresh-install start should fail hardware init cleanly without driver");

        ServiceResponse snapNoDrv = host.get_snapshot();
        WIN_SIM_CHECK(!snapNoDrv.snapshot.loaded, 15766,
                      "snapshot without driver must report loaded=false");

        host.world.nvmlInstalled = true;
        host.world.nvapiInstalled = true;
        ServiceResponse snapAfter = host.get_snapshot();
        WIN_SIM_CHECK(snapAfter.status == SERVICE_STATUS_OK && snapAfter.snapshot.loaded,
                      15767, "fresh driver install did not initialize cleanly on demand");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15768,
                      "first Apply after fresh driver install failed");
        WIN_SIM_ORACLES(host, 0, 84, "win-fresh-driver-install");
    }

    // 5B. Driver upgrade (572.60 -> 580.10): version-mismatch detection,
    //     non-demand SCM start rejection, mature-proof recovery success,
    //     immature/standby-frozen proof refusal.
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 44, 25);
        WIN_SIM_CHECK(host.start_service(), 15769, "upgrade setup start failed");

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15770, "pre-upgrade apply failed");

        host.step_time(11ull * 60ull * 1000ull);

        host.world.upgrade_driver(0x000F1B58u, "580.10", 15000, true);
        WIN_SIM_CHECK(service_check_disk_version_on_device_arrival(), 15771,
                      "service_check_disk_version_on_device_arrival missed 572.60 -> 580.10 upgrade");

        // Case 1: Non-demand SCM start (AUTO) MUST reject even a valid controlled-recovery nonce!
        char nonceHex[SERVICE_CONTROLLED_RECOVERY_NONCE_HEX_CHARS + 1] = {};
        service_write_restart_reapply_snapshot();
        WIN_SIM_CHECK(service_create_controlled_recovery_authorization("sim upgrade", nonceHex, sizeof(nonceHex)),
                      15772, "failed creating controlled recovery authorization");
        WIN_SIM_CHECK(service_mark_controlled_recovery_helper_validated(nonceHex, 0, 0),
                      15772, "failed marking helper validated");
        wchar_t nonceW[128] = {};
        MultiByteToWideChar(CP_UTF8, 0, nonceHex, -1, nonceW, ARRAYSIZE(nonceW));
        WIN_SIM_CHECK(host.restart_service_process(false, true, nonceW, SERVICE_START_REASON_AUTO),
                      15773, "auto-reason restart failed");
        WIN_SIM_CHECK(!g_serviceControlledRecoveryValidated, 15773,
                      "non-demand SCM start must reject controlled recovery nonce fail-closed");

        // Case 2: Re-apply, mature 11 min, upgrade again, restart with SERVICE_START_REASON_DEMAND ->
        // controlled recovery succeeds and restores OC + fan curve on upgraded driver!
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15774, "re-apply before demand recovery");
        host.step_time(11ull * 60ull * 1000ull);
        host.world.upgrade_driver(0x000F1C20u, "582.00", 15000, true);
        service_write_restart_reapply_snapshot();
        WIN_SIM_CHECK(service_create_controlled_recovery_authorization("sim upgrade 2", nonceHex, sizeof(nonceHex)),
                      15774, "create recovery auth 2 failed");
        WIN_SIM_CHECK(service_mark_controlled_recovery_helper_validated(nonceHex, 0, 0),
                      15774, "mark helper validated 2 failed");
        MultiByteToWideChar(CP_UTF8, 0, nonceHex, -1, nonceW, ARRAYSIZE(nonceW));
        WIN_SIM_CHECK(host.restart_service_process(false, true, nonceW, SERVICE_START_REASON_DEMAND),
                      15775, "demand-reason restart failed");
        WIN_SIM_CHECK(g_serviceControlledRecoveryValidated, 15775,
                      "demand-reason controlled recovery should be validated");
        service_lifecycle_attempt_driver_restore();
        WIN_SIM_CHECK(g_serviceHasActiveDesired && g_app.fanCurveRuntimeActive &&
                      applied_vf_delta_khz(host.world.gpus[0], 60) >= 60000,
                      15776, "controlled driver recovery did not restore OC + fan on upgraded driver");

        // Case 3: Immature OC proof (2 min awake + 20 min standby sleep where unbiased time
        // is frozen!) MUST refuse automatic recovery and latch lockout!
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15777, "apply before immature test");
        host.step_time(2ull * 60ull * 1000ull);
        host.world.suspend_for(20ull * 60ull * 1000ull, 30, false);
        service_write_restart_reapply_snapshot();
        WIN_SIM_CHECK(service_create_controlled_recovery_authorization("sim immature", nonceHex, sizeof(nonceHex)),
                      15777, "create immature recovery auth failed");
        WIN_SIM_CHECK(service_mark_controlled_recovery_helper_validated(nonceHex, 0, 0),
                      15777, "mark immature helper validated failed");
        MultiByteToWideChar(CP_UTF8, 0, nonceHex, -1, nonceW, ARRAYSIZE(nonceW));
        WIN_SIM_CHECK(host.restart_service_process(false, true, nonceW, SERVICE_START_REASON_DEMAND),
                      15777, "immature demand restart failed");
        service_lifecycle_attempt_driver_restore();
        DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        WIN_SIM_CHECK(service_auto_restore_is_locked_out(&lockoutReason) &&
                      !g_app.fanCurveRuntimeActive,
                      15778, "standby sleep bypassed awake-time proof; must refuse and latch lockout");
    }

    // 5C. Device Manager disable/re-enable (deviceRemoved + arrival + re-init +
    //     read/write access accounting + index change recovery).
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 48, 25);
        WIN_SIM_CHECK(host.start_service(), 15779, "pnp disable start failed");
        const GpuAdapterInfo origGpu = g_app.selectedGpu;
        WIN_SIM_CHECK(origGpu.valid, 15779, "pnp origGpu invalid");

        DesiredSettings d = make_base_desired();
        d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
        d.fanCurve = make_safe_curve(false, 1000);
        WIN_SIM_CHECK(host.apply(d).status == SERVICE_STATUS_OK, 15779, "pnp pre-apply failed");

        // Simulate real removal: mark deviceRemoved, invalidate handles, remove from bus.
        EnterCriticalSection(&g_appLock);
        g_app.deviceRemoved = true;
        LeaveCriticalSection(&g_appLock);
        host.world.gpus[0].nvapiHandleInvalidated = true;
        host.world.gpus[0].gpuLost = true;
        const int readsBefore = host.world.faultScheduler.totalDriverReads;
        const int writesBefore = host.world.faultScheduler.totalDriverWrites;
        host.step_time(15000);
        WIN_SIM_CHECK(host.world.faultScheduler.totalDriverReads == readsBefore &&
                      host.world.faultScheduler.totalDriverWrites == writesBefore, 15779,
                      "service_runtime_pulse touched NVML (read or write) while deviceRemoved=true");
        WIN_SIM_ORACLES(host, 0, 88, "win-pnp-removed-idle");

        // Device disappears temporarily, then reappears at a different enumeration index
        // behind a newly inserted unrelated adapter!
        host.world.gpus[0].present = false;
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(7), 44, 25);
        host.world.nvmlOrder[0] = 1;
        host.world.nvmlOrder[1] = 0;
        host.world.nvapiOrder[0] = 1;
        host.world.nvapiOrder[1] = 0;
        host.world.gpus[0].present = true;
        host.world.gpus[0].gpuLost = false;
        host.world.gpus[0].nvapiHandleInvalidated = false;
        host.world.gpus[0].reset_hardware_to_stock(48);

        // Re-initialize after arrival notification and select back by physical
        // GPU identity (the real production recovery path across index swaps).
        EnterCriticalSection(&g_appLock);
        g_app.deviceRemoved = false;
        g_app.nvmlReady = false;
        g_app.nvmlDevice = nullptr;
        g_app.gpuHandle = nullptr;
        g_app.vfBackend = nullptr;
        g_app.loaded = false;
        LeaveCriticalSection(&g_appLock);
        char initErr[256] = {};
        lock_service_runtime();
        const bool hwInit1Ok = hardware_initialize(initErr, sizeof(initErr));
        const bool selOk = hwInit1Ok && service_select_restart_reapply_gpu(&origGpu, initErr, sizeof(initErr));
        const bool hwInitOk = selOk && hardware_initialize(initErr, sizeof(initErr));
        const bool reinitOk = hwInitOk;
        unlock_service_runtime();
        if (!reinitOk || !g_app.loaded) {
            std::fprintf(stderr, "  [15779 detail] init1=%d sel=%d init2=%d loaded=%d adapters=%u err='%s'\n",
                         hwInit1Ok ? 1 : 0, selOk ? 1 : 0, hwInitOk ? 1 : 0, g_app.loaded ? 1 : 0,
                         g_app.adapterCount, initErr);
        }
        WIN_SIM_CHECK(reinitOk && g_app.loaded, 15779,
                      "reinitialization or physical identity reselection after GPU reappearance failed");
        WIN_SIM_CHECK(g_app.selectedGpu.valid &&
                      gpu_adapter_has_same_pci_identity(&g_app.selectedGpu, &origGpu),
                      15779, "reappeared GPU did not preserve physical identity across index swap");
        // Verify fan maintenance resumes and Apply works on the restored physical GPU!
        const int pascalWritesBefore = host.world.gpus[1].totalHardwareWrites;
        const ServiceResponse reapplyResp = host.apply(d, SimServiceHost::kSlotAdminA, &g_app.selectedGpu);
        if (reapplyResp.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "  [15779 reapply] status=%lu msg='%s'\n",
                         (unsigned long)reapplyResp.status, reapplyResp.message);
        }
        WIN_SIM_CHECK(reapplyResp.status == SERVICE_STATUS_OK,
                      15779, "re-apply after GPU reappearance failed");
        host.world.gpus[0].set_workload(220, 90, 70);
        host.step_time(8000);
        WIN_SIM_CHECK(host.world.gpus[1].totalHardwareWrites == pascalWritesBefore,
                      15779, "reappeared Ampere recovery leaked writes onto neighboring Pascal GPU");
        WIN_SIM_ORACLES(host, 0, 86, "win-pnp-reappeared-recovered");
    }
    return 0;
}

// ============================================================================
// Suite 6: Windows Multi-GPU Isolation (Swapped Order + Dual Identical Ampere)
// ============================================================================
inline int run_suite_6_multi_gpu(SimServiceHost& host) {
    // 6A. Blackwell (GPU 0, bus 1) + Pascal (GPU 1, bus 2) with SWAPPED NVML != NvAPI order!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_blackwell_gb205_profile(1), 45, 25);
        host.world.add_gpu(gc_sim::make_pascal_gp102_profile(2), 42, 25);
        host.world.nvmlOrder[0] = 1;
        host.world.nvmlOrder[1] = 0;
        WIN_SIM_CHECK(host.start_service(), 15780, "multi-gpu swapped start failed");

        ServiceResponse snap = host.get_snapshot();
        WIN_SIM_CHECK(snap.snapshot.adapterCount == 2, 15781, "expected 2 adapters");
        const GpuAdapterInfo gpu0 = snap.snapshot.adapters[0];
        const GpuAdapterInfo gpu1 = snap.snapshot.adapters[1];
        const int gpu1WritesInitial = host.world.gpus[1].totalHardwareWrites;

        DesiredSettings d = make_base_desired();
        d.hasGpuOffset = true; d.gpuOffsetMHz = 75;
        d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanAuto = false; d.fanPercent = 58;
        WIN_SIM_CHECK(host.apply(d, SimServiceHost::kSlotAdminA, &gpu0).status == SERVICE_STATUS_OK,
                      15782, "multi-gpu apply on GPU 0 failed");
        host.step_time(10000);

        gc_sim::SimViolation v{};
        WIN_SIM_CHECK(gc_sim::oracle_check_gpu_untouched(host.world.gpus[1], gpu1WritesInitial,
                                                         "win-mgpu-gpu1-idle", v),
                      15783, "GPU 1 was unexpectedly modified when applying to GPU 0");

        // Both snapshot retarget and direct cross-GPU apply MUST refuse leaving GPU 0 while it owns intent!
        ServiceResponse rSnapCross = host.get_snapshot(SimServiceHost::kSlotAdminA, &gpu1);
        WIN_SIM_CHECK(rSnapCross.snapshot.selectedAdapterIndex == 0, 15784,
                      "cross-GPU snapshot retarget switched away from GPU 0 while GPU 0 owns active intent");
        ServiceResponse rCross = host.apply(d, SimServiceHost::kSlotAdminA, &gpu1);
        WIN_SIM_CHECK(rCross.status != SERVICE_STATUS_OK, 15784,
                      "cross-GPU apply should be refused while GPU 0 owns active intent");
        WIN_SIM_CHECK(gc_sim::oracle_check_gpu_untouched(host.world.gpus[1], gpu1WritesInitial,
                                                         "win-mgpu-refused", v),
                      15785, "refused cross-GPU apply modified GPU 1 hardware");

        WIN_SIM_CHECK(host.reset_gpu(SimServiceHost::kSlotAdminA, &gpu0).status == SERVICE_STATUS_OK,
                      15786, "GPU 0 reset failed");
        const int gpu0WritesAfterReset = host.world.gpus[0].totalHardwareWrites;
        ServiceResponse rSnapGpu1 = host.get_snapshot(SimServiceHost::kSlotAdminA, &gpu1);
        WIN_SIM_CHECK(rSnapGpu1.status == SERVICE_STATUS_OK &&
                      rSnapGpu1.snapshot.selectedAdapterIndex == 1, 15787,
                      "retargeting snapshot to GPU 1 after GPU 0 reset failed");
        WIN_SIM_CHECK(host.apply(d, SimServiceHost::kSlotAdminA, &gpu1).status == SERVICE_STATUS_OK,
                      15787, "GPU 1 apply after GPU 0 reset failed");
        WIN_SIM_CHECK(gc_sim::oracle_check_gpu_untouched(host.world.gpus[0], gpu0WritesAfterReset,
                                                         "win-mgpu-gpu0-after-retarget", v),
                      15788, "applying to GPU 1 modified GPU 0");
    }

    // 6B. Dual identical Ampere GPUs disambiguated strictly by PCI BDF!
    {
        host.reset_all();
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(1), 44, 25);
        host.world.add_gpu(gc_sim::make_ampere_ga102_profile(5), 44, 25);
        WIN_SIM_CHECK(host.start_service(), 15789, "dual identical ampere start failed");
        ServiceResponse snap = host.get_snapshot();
        WIN_SIM_CHECK(snap.snapshot.adapterCount == 2 &&
                      snap.snapshot.adapters[0].pciBus == 1 &&
                      snap.snapshot.adapters[1].pciBus == 5,
                      15789, "dual identical Ampere PCI BDF mismatch");
    }
    return 0;
}

// ============================================================================
// Suite 7: Multi-User & Privilege-Escalation Security Suite
// ============================================================================
inline int run_suite_7_multi_user_security(SimServiceHost& host) {
    host.reset_all();
    host.world.add_gpu(gc_sim::make_lovelace_ad102_profile(), 44, 25);
    WIN_SIM_CHECK(host.start_service(), 15790, "security suite start failed");

    const GpuAdapterInfo gpu0 = g_app.selectedGpu;

    char sharedPath[MAX_PATH] = {};
    std::snprintf(sharedPath, sizeof(sharedPath), "%s\\Green Curve\\%s",
                  win_sim_rt::rt().programDataA, MACHINE_CONFIG_FILE_NAME);
    DesiredSettings sharedSlot1 = make_base_desired();
    sharedSlot1.hasGpuOffset = true;
    sharedSlot1.gpuOffsetMHz = 75;
    sharedSlot1.gpuOffsetExcludeLowCount = 10;
    for (int i = 10; i < host.world.gpus[0].profile.pointCount && i < VF_NUM_POINTS; ++i) {
        sharedSlot1.hasCurvePoint[i] = 1;
        sharedSlot1.curvePointFromGpuOffset[i] = 1;
        sharedSlot1.curvePointMHz[i] = (unsigned int)(effective_stock_khz(host.world.gpus[0], i) / 1000 + 75);
    }
    sharedSlot1.hasFan = true;
    sharedSlot1.fanMode = FAN_MODE_FIXED;
    sharedSlot1.fanAuto = false;
    sharedSlot1.fanPercent = 55;
    char sharedErr[256] = {};
    {
        const bool prevSvc = g_app.isServiceProcess;
        g_app.isServiceProcess = false;
        const bool saved = save_profile_to_config(sharedPath, 1, &sharedSlot1, sharedErr, sizeof(sharedErr));
        g_app.isServiceProcess = prevSvc;
        if (!saved) std::fprintf(stderr, "  [shared-bank] save failed: %s\n", sharedErr);
        WIN_SIM_CHECK(saved, 15791, "save shared slot 1 failed");
    }
    WIN_SIM_CHECK(gc_WritePrivateProfileStringUtf8("policy", "restrict_non_admin_to_shared", "1", sharedPath),
                  15791, "write restrict_non_admin_to_shared failed");
    ConfiguredGpuSelection sharedGpuSel{};
    sharedGpuSel.stableIdentityPresent = 1;
    sharedGpuSel.legacyIndex = 0;
    sharedGpuSel.identity = gpu0;
    sharedGpuSel.locationRole = configured_gpu_location_role_for_selection(&gpu0, g_app.adapters, g_app.adapterCount);
    char sharedGpuSec[512] = {};
    WIN_SIM_CHECK(format_configured_gpu_selection_section("profile1_gpu", &sharedGpuSel,
                      sharedGpuSec, sizeof(sharedGpuSec), sharedErr, sizeof(sharedErr)),
                  15791, "format profile1_gpu section failed");
    {
        FILE* f = std::fopen(sharedPath, "ab");
        WIN_SIM_CHECK(f != nullptr, 15791, "open shared-profiles.ini for gpu section failed");
        std::fprintf(f, "\r\n%s\r\n[profile1_publish]\r\nstate=committed\r\n", sharedGpuSec);
        std::fclose(f);
        (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr, sharedPath);
    }

    // 7A. Inactive Session C (Session 2 / RDP) MUST be refused and receive NO state envelope!
    {
        ServiceClientIdentity stdC{};
        host.fill_caller_from_slot(stdC, SimServiceHost::kSlotStdC, 5001);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = stdC.pid;
        ServiceResponse resp = host.exec_request(req, stdC);
        WIN_SIM_CHECK(resp.status == SERVICE_STATUS_ERROR && !stdC.stateEnvelopeAuthorized &&
                      resp.state.serviceInstanceId == 0,
                      15792, "inactive Session 2 caller was not refused or leaked state envelope");
    }

    // 7B. Low-IL caller on active console session MUST be refused with state envelope withheld!
    {
        ServiceClientIdentity lowIl{};
        host.fill_caller_from_slot(lowIl, SimServiceHost::kSlotAdminA, 5002,
                                   SECURITY_MANDATORY_LOW_RID, false, true);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = lowIl.pid;
        ServiceResponse resp = host.exec_request(req, lowIl);
        WIN_SIM_CHECK(resp.status == SERVICE_STATUS_ERROR && !lowIl.stateEnvelopeAuthorized,
                      15793, "Low-IL caller was not refused or leaked state envelope");
    }

    // 7C. Spoofed callerPid MUST be refused!
    {
        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, SimServiceHost::kSlotAdminA, 5003);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = 9999;
        ServiceResponse resp = host.exec_request(req, caller);
        WIN_SIM_CHECK(resp.status == SERVICE_STATUS_ERROR && !caller.stateEnvelopeAuthorized,
                      15794, "spoofed callerPid was not refused");
    }

    // Switch active console session to Standard User B (Session 3) to test non-admin console rights.
    win_sim_rt::rt().activeConsoleSessionId = 3;

    // 7D. Standard User B attempting custom ad-hoc OC under restrict_shared_only=1 -> REFUSED!
    {
        DesiredSettings malicious = make_base_desired();
        malicious.hasGpuOffset = true; malicious.gpuOffsetMHz = 500;
        const int writesBefore = host.world.gpus[0].vfWriteCount;
        ServiceResponse rAdHoc = host.apply(malicious, SimServiceHost::kSlotStdB, &gpu0);
        WIN_SIM_CHECK(rAdHoc.status == SERVICE_STATUS_ERROR &&
                      host.world.gpus[0].vfWriteCount == writesBefore,
                      15795, "standard user bypassed restrict_shared_only with ad-hoc OC");
    }

    // 7E. Standard User B requesting Shared Slot 1 WITH tampered +500 MHz payload ->
    //     service MUST ignore tampered payload and apply ONLY authoritative +75 MHz / 55% fan!
    {
        DesiredSettings tampered = make_base_desired();
        tampered.hasGpuOffset = true; tampered.gpuOffsetMHz = 500;
        tampered.hasFan = true; tampered.fanMode = FAN_MODE_FIXED; tampered.fanAuto = false;
        tampered.fanPercent = 35;
        const gc_u32 sharedFlags = SERVICE_REQUEST_FLAG_SHARED_SLOT |
            (1u << SERVICE_REQUEST_SHARED_SLOT_SHIFT);
        ServiceResponse rShared = host.apply(tampered, SimServiceHost::kSlotStdB, &gpu0,
                                             SERVICE_APPLY_ORIGIN_GUI, false, sharedFlags);
        WIN_SIM_CHECK(rShared.status == SERVICE_STATUS_OK, 15796,
                      "standard user shared-slot apply unexpectedly failed");
        const int appliedDeltaMHz = applied_vf_delta_khz(host.world.gpus[0], 60) / 1000;
        WIN_SIM_CHECK(appliedDeltaMHz >= 60 && appliedDeltaMHz <= 90 &&
                      host.world.gpus[0].fans[0].targetDutyPct == 55,
                      15797, "service honored tampered standard-user payload instead of machine bank!");
    }

    // 7F. Machine-scope SET_UPDATE_POLICY / SET_STARTUP_POLICY refused for Standard User B;
    //     INSTALL_UPDATE refused for Low-IL & inactive sessions!
    {
        ServiceClientIdentity stdB{};
        host.fill_caller_from_slot(stdB, SimServiceHost::kSlotStdB, 5004);
        ServiceRequest ureq{};
        ureq.magic = SERVICE_PROTOCOL_MAGIC;
        ureq.version = SERVICE_PROTOCOL_VERSION;
        ureq.command = SERVICE_CMD_SET_UPDATE_POLICY;
        ureq.flags = service_request_flags_for_command(SERVICE_CMD_SET_UPDATE_POLICY, true);
        ureq.callerPid = stdB.pid;
        ServiceResponse uresp = host.exec_request(ureq, stdB);
        WIN_SIM_CHECK(uresp.status == SERVICE_STATUS_ERROR && !stdB.stateEnvelopeAuthorized,
                      15798, "standard user was allowed to execute SET_UPDATE_POLICY");

        ureq.command = SERVICE_CMD_SET_STARTUP_POLICY;
        ureq.flags = 0;
        ServiceResponse sresp = host.exec_request(ureq, stdB);
        WIN_SIM_CHECK(sresp.status == SERVICE_STATUS_ERROR && !stdB.stateEnvelopeAuthorized,
                      15799, "standard user was allowed to execute SET_STARTUP_POLICY");

        ServiceClientIdentity lowIl{};
        host.fill_caller_from_slot(lowIl, SimServiceHost::kSlotStdB, 5004,
                                   SECURITY_MANDATORY_LOW_RID, false, true);
        ureq.command = SERVICE_CMD_INSTALL_UPDATE;
        ureq.flags = service_request_flags_for_command(SERVICE_CMD_INSTALL_UPDATE, true);
        ServiceResponse iresp = host.exec_request(ureq, lowIl);
        WIN_SIM_CHECK(iresp.status == SERVICE_STATUS_ERROR && !lowIl.stateEnvelopeAuthorized,
                      15799, "Low-IL caller was allowed to execute INSTALL_UPDATE");
    }

    // 7G. File-write privilege-escalation suite (path traversal, System32, wrong ext).
    {
        ServiceClientIdentity stdB{};
        host.fill_caller_from_slot(stdB, SimServiceHost::kSlotStdB, 5005);
        auto try_write = [&](ServiceCommand cmd, const char* path) {
            ServiceRequest req{};
            req.magic = SERVICE_PROTOCOL_MAGIC;
            req.version = SERVICE_PROTOCOL_VERSION;
            req.command = cmd;
            req.flags = service_request_flags_for_command(cmd, true);
            req.callerPid = stdB.pid;
            StringCchCopyA(req.path, ARRAYSIZE(req.path), path);
            return host.exec_request(req, stdB);
        };
        WIN_SIM_CHECK(try_write(SERVICE_CMD_WRITE_LOG_SNAPSHOT, "..\\..\\evil.log").status == SERVICE_STATUS_ERROR,
                      15800, "path traversal in WRITE_LOG_SNAPSHOT was not rejected");
        WIN_SIM_CHECK(try_write(SERVICE_CMD_WRITE_JSON_SNAPSHOT, "C:\\Windows\\System32\\evil.json").status == SERVICE_STATUS_ERROR,
                      15801, "System32 write in WRITE_JSON_SNAPSHOT was not rejected");
        char otherUserPath[MAX_PATH] = {};
        std::snprintf(otherUserPath, sizeof(otherUserPath), "%s\\cross_user.log",
                      win_sim_rt::rt().sessions[SimServiceHost::kSlotAdminA].profileDirA);
        WIN_SIM_CHECK(try_write(SERVICE_CMD_WRITE_PROBE_REPORT, otherUserPath).status == SERVICE_STATUS_ERROR,
                      15802, "cross-user file write into AdminA profile was not rejected");
        char adsPath[MAX_PATH] = {};
        std::snprintf(adsPath, sizeof(adsPath), "%s\\ads.log:stream",
                      win_sim_rt::rt().sessions[SimServiceHost::kSlotStdB].profileDirA);
        WIN_SIM_CHECK(try_write(SERVICE_CMD_WRITE_PROBE_REPORT, adsPath).status == SERVICE_STATUS_ERROR,
                      15802, "NTFS alternate data stream (colon) path was not rejected");
        char wildPath[MAX_PATH] = {};
        std::snprintf(wildPath, sizeof(wildPath), "%s\\wild*.log",
                      win_sim_rt::rt().sessions[SimServiceHost::kSlotStdB].profileDirA);
        WIN_SIM_CHECK(try_write(SERVICE_CMD_WRITE_PROBE_REPORT, wildPath).status == SERVICE_STATUS_ERROR,
                      15802, "wildcard file write path was not rejected");
        char goodLog[MAX_PATH] = {};
        std::snprintf(goodLog, sizeof(goodLog), "%s\\Green Curve\\sim_out.log",
                      win_sim_rt::rt().sessions[SimServiceHost::kSlotStdB].localAppDataA);
        const ServiceResponse goodResp = try_write(SERVICE_CMD_WRITE_LOG_SNAPSHOT, goodLog);
        if (goodResp.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "WIN_FULL_SIM [15803] status=%u msg=\"%s\" path=\"%s\" profile=\"%s\"\n",
                         (unsigned)goodResp.status, goodResp.message, goodLog,
                         win_sim_rt::rt().sessions[SimServiceHost::kSlotStdB].profileDirA);
        }
        WIN_SIM_CHECK(goodResp.status == SERVICE_STATUS_OK,
                      15803, "legitimate user-profile log snapshot write failed");
    }

    // 7H. Settings-free LOGON_HANDOFF ignores attacker desired payload & LOGOFF supersedes it!
    {
        win_sim_rt::rt().activeConsoleSessionId = 1;
        WIN_SIM_CHECK(host.reset_gpu(SimServiceHost::kSlotAdminA, &gpu0).status == SERVICE_STATUS_OK,
                      15804, "reset before logon handoff test failed");
        // Make Session 3 active so Session 1's logon handoff stays queued & pending.
        win_sim_rt::rt().activeConsoleSessionId = 3;
        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, SimServiceHost::kSlotAdminA, 5006);
        ServiceRequest hreq{};
        hreq.magic = SERVICE_PROTOCOL_MAGIC;
        hreq.version = SERVICE_PROTOCOL_VERSION;
        hreq.command = SERVICE_CMD_LOGON_HANDOFF;
        hreq.flags = service_request_flags_for_command(SERVICE_CMD_LOGON_HANDOFF, false);
        hreq.callerPid = caller.pid;
        hreq.applyOrigin = SERVICE_APPLY_ORIGIN_LOGON;
        hreq.desired.hasGpuOffset = true;
        hreq.desired.gpuOffsetMHz = 777;
        const int writesBefore = host.world.gpus[0].vfWriteCount;
        ServiceResponse hresp = host.exec_request(hreq, caller);
        host.drain_lifecycle();
        WIN_SIM_CHECK(hresp.status == SERVICE_STATUS_OK &&
                      host.world.gpus[0].vfWriteCount == writesBefore,
                      15805, "LOGON_HANDOFF touched hardware from caller-supplied payload");

        WTSSESSION_NOTIFICATION sn{};
        sn.cbSize = sizeof(sn);
        sn.dwSessionId = 1;
        service_control_handler_ex(SERVICE_CONTROL_SESSIONCHANGE, WTS_SESSION_LOGOFF, nullptr, &sn);
        host.drain_lifecycle();
        EnterCriticalSection(&g_appLock);
        const bool pendingAfterLogoff = g_serviceLifecycleState.logonPending;
        LeaveCriticalSection(&g_appLock);
        WIN_SIM_CHECK(!pendingAfterLogoff, 15806,
                      "WTS_SESSION_LOGOFF did not supersede pending logon handoff");
        win_sim_rt::rt().activeConsoleSessionId = 1;
    }

    // 7I. Per-account admission throttle & transport lease isolation (StdB cannot starve AdminA!).
    {
        ServiceIpcAdmissionTable& tbl = gc_pipe_dispatch::service_admission_table();
        tbl.reset(host.world.monotonicMs);
        ServiceIpcThrottleKey kA{}, kB{};
        kA.fill(1, 0x100001ull, "S-1-5-21-1000-2000-3000-1001");
        kB.fill(3, 0x200002ull, "S-1-5-21-1000-2000-3000-1002");

        bool bRejected = false;
        for (int i = 0; i < 60; ++i) {
            const auto d = service_admission_decide(kB, SERVICE_IPC_CLASS_NORMAL);
            if (d != SERVICE_IPC_ADMITTED) { bRejected = true; break; }
            service_admission_charge(kB, SERVICE_IPC_CLASS_NORMAL, SERVICE_IPC_COST_TRANSPORT_FAULT);
        }
        WIN_SIM_CHECK(bRejected, 15807, "abusive StdB was never throttled by admission table");
        const auto dA = service_admission_decide(kA, SERVICE_IPC_CLASS_NORMAL);
        WIN_SIM_CHECK(dA == SERVICE_IPC_ADMITTED, 15808, "StdB abuse starved AdminA in admission table");

        ServicePipeTransportLeases leases{};
        int held[8] = {};
        int acquiredB = 0;
        for (int i = 0; i < 8; ++i) {
            held[i] = leases.acquire(kB);
            if (held[i] >= 0) ++acquiredB;
        }
        const int slotA = leases.acquire(kA);
        WIN_SIM_CHECK(acquiredB > 0 && slotA >= 0, 15809,
                      "StdB transport lease saturation starved AdminA");
        leases.release(slotA);
        for (int i = 0; i < 8; ++i) if (held[i] >= 0) leases.release(held[i]);
    }
    return 0;
}

// ============================================================================
// Suite 8: Seeded Deterministic Windows Stateful Random-Walk Explorer
// ============================================================================
inline unsigned int win_xorshift32(unsigned int& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

inline int run_suite_8_random_walk(SimServiceHost& host) {
    const gc_sim::SimGpuProfile profiles[6] = {
        gc_sim::make_pascal_gp102_profile(),
        gc_sim::make_turing_tu102_profile(),
        gc_sim::make_ampere_ga102_profile(),
        gc_sim::make_lovelace_ad102_profile(),
        gc_sim::make_blackwell_gb205_profile(),
        gc_sim::make_unsupported_future_profile(),
    };

    const bool extended = std::getenv("GC_SIM_EXTENDED") != nullptr &&
                          std::getenv("GC_SIM_EXTENDED")[0] == '1';
    const bool progress = std::getenv("GC_SIM_PROGRESS") != nullptr &&
                          std::getenv("GC_SIM_PROGRESS")[0] == '1';
    const unsigned int seedStart = std::getenv("GC_SIM_SEED_START")
        ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED_START"), nullptr, 10)
        : (std::getenv("GC_SIM_SEED")
            ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED"), nullptr, 10) : 1u);
    const unsigned int seedEnd = std::getenv("GC_SIM_SEED_END")
        ? (unsigned int)std::strtoul(std::getenv("GC_SIM_SEED_END"), nullptr, 10)
        : (std::getenv("GC_SIM_SEED")
            ? seedStart : (extended ? 160u : 40u));
    const int maxSteps = std::getenv("GC_SIM_STEPS")
        ? (int)std::strtol(std::getenv("GC_SIM_STEPS"), nullptr, 10)
        : (extended ? 120 : 60);
    const unsigned long long walkStartMs = pl_monotonic_ms();

    for (unsigned int seed = seedStart; seed <= seedEnd; ++seed) {
        if (progress && ((seed - seedStart) % 10u == 0u || seed == seedEnd)) {
            std::fprintf(stderr, "WIN_SIM_PROGRESS seed=%u/%u elapsedMs=%llu\n",
                         seed, seedEnd, pl_monotonic_ms() - walkStartMs);
        }
        unsigned int rng = seed * 0x9E3779B9u + 0xA5A55A5Au;
        const int gi = (int)(win_xorshift32(rng) % 6u);
        host.reset_all();
        const int initTemp = 20 + (int)(win_xorshift32(rng) % 58u);
        host.world.add_gpu(profiles[gi], initTemp, 24);
        const int initW = 20 + (int)(win_xorshift32(rng) % 240u);
        host.world.gpus[0].set_workload(initW, (unsigned int)(initW * 100 / 280), 40);
        WIN_SIM_CHECK(host.start_service(), 15810, "random-walk start_service failed");

        int acceptedApplies = 0;
        gc_sim::RefDomainState refModel{};
        gc_sim::RefWalkStats walkStats{};
        gc_sim::ref_model_reset(refModel);
        for (int step = 0; step < maxSteps; ++step) {
            const unsigned int act = win_xorshift32(rng) % 10u;
            if (act <= 3u) {
                DesiredSettings d = make_base_desired();
                if (win_xorshift32(rng) & 1u) {
                    d.hasGpuOffset = true;
                    d.gpuOffsetMHz = -45 + (int)(win_xorshift32(rng) % 150u);
                    d.gpuOffsetExcludeLowCount = (win_xorshift32(rng) & 1u) ? 10 : 0;
                    if (win_xorshift32(rng) & 1u) {
                        const int lci = 56 + (int)(win_xorshift32(rng) % 24u);
                        const int baseMHz = effective_stock_khz(host.world.gpus[0], lci) / 1000;
                        d.hasLock = true;
                        d.lockMode = (profiles[gi].supportsHardPin && (win_xorshift32(rng) & 1u))
                            ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
                        d.lockCi = lci;
                        d.lockMHz = (unsigned int)(baseMHz + (d.gpuOffsetMHz > 0 ? d.gpuOffsetMHz : 0) + 60);
                    }
                }
                if (win_xorshift32(rng) & 1u) {
                    d.hasMemOffset = true;
                    d.memOffsetMHz = (int)(win_xorshift32(rng) % 600u);
                }
                if (win_xorshift32(rng) & 1u) {
                    d.hasPowerLimit = true;
                    d.powerLimitPct = 85 + (int)(win_xorshift32(rng) % 25u);
                }
                const unsigned int fchoice = win_xorshift32(rng) % 4u;
                if (fchoice == 0u) {
                    d.hasFan = true; d.fanMode = FAN_MODE_CURVE; d.fanAuto = false;
                    d.fanCurve = make_safe_curve((win_xorshift32(rng) & 1u) != 0, 1000);
                } else if (fchoice == 1u) {
                    d.hasFan = true; d.fanMode = FAN_MODE_FIXED; d.fanAuto = false;
                    d.fanPercent = 45 + (int)(win_xorshift32(rng) % 50u);
                } else if (fchoice == 2u) {
                    d.hasFan = true; d.fanMode = FAN_MODE_AUTO; d.fanAuto = true;
                }
                if (d.hasGpuOffset || d.hasLock || d.hasMemOffset || d.hasPowerLimit || d.hasFan) {
                    // Tight transition-appropriate overdrive ceiling (Finding 9).
                    const unsigned int tightCeil =
                        gc_sim::ref_transition_ceiling_mhz(host.world.gpus[0], d);
                    arm_overdrive(host.world.gpus[0], tightCeil);
                    // Track acceptance strictly over unconditionally feasible ops
                    // (random Pascal flatten/lock shapes without reset may legitimately
                    // be refused by the curve planner's safety precheck).
                    const bool knownFeasible = !d.hasLock && !d.hasGpuOffset;
                    const bool knownGfx = d.hasGpuOffset && !d.hasLock &&
                        host.world.gpus[0].profile.separateNvmlGraphicsScalar;
                    if (knownFeasible) ++walkStats.validOpsAttempted;
                    if (knownGfx) ++walkStats.graphicsOpsAttempted;
                    int preOffMHz[VF_NUM_POINTS] = {};
                    gc_sim::ref_capture_offsets_mhz(host.world.gpus[0], preOffMHz);
                    const ServiceResponse ar = host.apply(d);
                    host.world.gpus[0].monitorOverdrive = false;
                    // Failed-Apply recovery holds the transition clamp until all
                    // VF/scalar offsets are zero (stock), then releases the pin
                    // back to factory stock as its final step. That single final
                    // release is safe (never uncapped over a positive offset or
                    // before another clock write).
                    if (ar.status != SERVICE_STATUS_OK &&
                        host.world.gpus[0].overdriveExcursionCount == 1 &&
                        std::strcmp(host.world.gpus[0].firstExcursion.phase,
                                    "resetGpuLockedClocks") == 0 &&
                        !host.world.gpus[0].pinActive &&
                        host.world.gpus[0].active_scalar_gpu_offset_mhz() == 0 &&
                        std::strstr(ar.message, "Recovery verified core defaults") != nullptr) {
                        bool allZero = true;
                        for (int ci = 0; ci < host.world.gpus[0].profile.pointCount &&
                                         ci < VF_NUM_POINTS; ++ci) {
                            if (host.world.gpus[0].rawControlDelta[ci] != 0) {
                                allZero = false;
                                break;
                            }
                        }
                        const unsigned int stockPeakMHz =
                            host.world.gpus[0].profile.pointCount > 0
                                ? (unsigned int)(((long long)host.world.gpus[0].profile.stockBaseKHz[
                                      host.world.gpus[0].profile.pointCount - 1] +
                                      (long long)host.world.gpus[0].compute_thermal_boost_shift_khz()) /
                                      1000LL)
                                : 0u;
                        if (allZero &&
                            host.world.gpus[0].firstExcursion.livePeakMHz <= stockPeakMHz + 30u) {
                            host.world.gpus[0].overdriveExcursionCount = 0;
                            host.world.gpus[0].firstExcursion = gc_sim::OverdriveExcursion{};
                        }
                    }
                    if (host.world.gpus[0].overdriveExcursionCount > 0) {
                        int minRaw = 0, maxRaw = 0;
                        for (int ci = 0; ci < host.world.gpus[0].profile.pointCount && ci < VF_NUM_POINTS; ++ci) {
                            if (host.world.gpus[0].rawControlDelta[ci] < minRaw) minRaw = host.world.gpus[0].rawControlDelta[ci];
                            if (host.world.gpus[0].rawControlDelta[ci] > maxRaw) maxRaw = host.world.gpus[0].rawControlDelta[ci];
                        }
                        std::fprintf(stderr,
                                     "  [win-rw overdrive] seed=%u step=%d ceil=%u hasOff=%d off=%d excl=%d hasLock=%d mode=%d lockCi=%d lockMHz=%u mem=%d pwr=%d gLock=%d minRaw=%d maxRaw=%d status=%lu msg='%s'\n",
                                     seed, step, tightCeil, d.hasGpuOffset ? 1 : 0, d.gpuOffsetMHz,
                                     d.gpuOffsetExcludeLowCount, d.hasLock ? 1 : 0, d.lockMode,
                                     d.lockCi, d.lockMHz, d.hasMemOffset ? d.memOffsetMHz : 0,
                                     d.hasPowerLimit ? d.powerLimitPct : 0,
                                     (int)g_app.lockMode, minRaw, maxRaw,
                                     (unsigned long)ar.status, ar.message);
                    }
                    if (ar.status == SERVICE_STATUS_OK) {
                        ++acceptedApplies;
                        if (knownFeasible) ++walkStats.validOpsAccepted;
                        if (knownGfx) ++walkStats.graphicsOpsAccepted;
                        const gc_sim::RefDomainState prevRefModel = refModel;
                        gc_sim::ref_model_record_success(
                            refModel, host.world.gpus[0], d, false, false, true);
                        --refModel.validOpsAccepted; // avoid double-counting inside record_success
                        gc_sim::SimViolation rv{};
                        char rctx[96] = {};
                        std::snprintf(rctx, sizeof(rctx), "win-rw-ref-s%u-st%d", seed, step);
                        if (!gc_sim::ref_verify_successful_apply(
                                host.world.gpus[0], d, ar.snapshot, rctx, rv,
                                &prevRefModel, preOffMHz, false, true)) {
                            std::fprintf(stderr, "WIN_FULL_SIM REF FAIL [%d]: %s\n", rv.code, rv.detail);
                            return rv.code;
                        }
                    } else {
                        const bool keptEmg = g_serviceHasActiveDesired &&
                            g_serviceActiveDesired.hasFan &&
                            !g_serviceActiveDesired.hasGpuOffset &&
                            !g_serviceActiveDesired.hasPowerLimit;
                        if (!g_serviceHasActiveDesired) {
                            gc_sim::ref_model_reset(refModel);
                        } else if (keptEmg && ar.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE) {
                            gc_sim::ref_model_record_failure(refModel, true, true, true, true);
                        }
                    }
                }
            } else if (act == 4u) {
                const ServiceResponse rr = host.reset_gpu();
                if (rr.status == SERVICE_STATUS_OK) {
                    gc_sim::ref_model_reset(refModel);
                    gc_sim::SimViolation rv{};
                    char rctx[96] = {};
                    std::snprintf(rctx, sizeof(rctx), "win-rw-rst-s%u-st%d", seed, step);
                    if (!gc_sim::ref_verify_reset_to_stock(
                            host.world.gpus[0], rr.snapshot, rctx, rv)) {
                        std::fprintf(stderr, "WIN_FULL_SIM REF FAIL [%d]: %s\n", rv.code, rv.detail);
                        return rv.code;
                    }
                }
            } else if (act == 5u) {
                const int w = 15 + (int)(win_xorshift32(rng) % 260u);
                host.world.gpus[0].set_workload(w, (unsigned int)(w * 100 / 280), 40);
                host.step_time(2000ull + (win_xorshift32(rng) % 12000ull));
            } else if (act == 6u) {
                for (unsigned int f = 0; f < host.world.gpus[0].profile.fanCount; ++f) {
                    host.world.gpus[0].fans[f].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
                }
                host.step_time(6000ull);
            } else if (act == 7u) {
                const int wakeTemp = 24 + (int)(win_xorshift32(rng) % 30u);
                struct ReplaySeen { bool pwr = false; bool mem = false; bool pin = false; } replaySeen{};
                host.world.faultScheduler.onBoundaryCtx = &replaySeen;
                host.world.faultScheduler.onBoundary = [](const char* api, int, int, void* p) {
                    if (!api) return;
                    auto* s = static_cast<ReplaySeen*>(p);
                    if (std::strcmp(api, "nvmlDeviceSetPowerManagementLimit") == 0) s->pwr = true;
                    else if (std::strcmp(api, "nvmlDeviceSetClockOffsets(MEM)") == 0) s->mem = true;
                    else if (std::strcmp(api, "nvmlDeviceSetGpuLockedClocks") == 0) s->pin = true;
                };
                host.suspend_and_resume(30000ull, wakeTemp, true);
                host.world.faultScheduler.onBoundary = nullptr;
                host.world.faultScheduler.onBoundaryCtx = nullptr;
                if (!g_serviceHasActiveDesired) {
                    gc_sim::ref_model_reset(refModel);
                } else {
                    if (!replaySeen.pwr) refModel.hasPowerLimit = false;
                    if (!replaySeen.mem) refModel.hasMemOffset = false;
                    if (!replaySeen.pin) {
                        refModel.expectedPinActive = false;
                        refModel.expectedFlattenActive = false;
                    }
                    if (!replaySeen.pwr && !replaySeen.mem && !replaySeen.pin) refModel.uncertain = true;
                }
            } else if (act == 8u) {
                ServiceClientIdentity stdC{};
                host.fill_caller_from_slot(stdC, SimServiceHost::kSlotStdC, 6000 + step);
                ServiceRequest req{};
                req.magic = SERVICE_PROTOCOL_MAGIC;
                req.version = SERVICE_PROTOCOL_VERSION;
                req.command = SERVICE_CMD_RESET;
                req.flags = service_request_flags_for_command(SERVICE_CMD_RESET, true);
                req.callerPid = stdC.pid;
                ServiceResponse ur = host.exec_request(req, stdC);
                WIN_SIM_CHECK(ur.status == SERVICE_STATUS_ERROR && !stdC.stateEnvelopeAuthorized,
                              15811, "random-walk inactive session request unexpectedly succeeded");
            } else {
                if (host.world.gpus[0].profile.fanCount > 0) {
                    host.world.gpus[0].fans[0].seized = true;
                    host.step_time(28000ull);
                    // Verify oracles while the fault is physically present so
                    // degraded-cooling checks see deadFans=1 truthfully.
                    char sctx[96] = {};
                    std::snprintf(sctx, sizeof(sctx), "win-rw-stall-s%u-st%d", seed, step);
                    WIN_SIM_ORACLES(host, 0, 90, sctx);
                    host.world.gpus[0].fans[0].seized = false;
                    // Once stall handback secured Auto/max cooling, allow the
                    // repaired GPU brief healthy airflow before resuming checks
                    // so the prior seizure temperature does not false-trigger.
                    if (host.world.gpus[0].all_fans_auto_or_emergency()) {
                        host.step_time(15000ull);
                    }
                    host.world.gpus[0].reset_thermal_window();
                }
            }

            char ctx[96] = {};
            std::snprintf(ctx, sizeof(ctx), "win-rw-seed%u-step%d-gpu%d", seed, step, gi);
            WIN_SIM_ORACLES(host, 0, 90, ctx);
        }
        WIN_SIM_CHECK(acceptedApplies > 0 || maxSteps < 20,
                      15812, "random-walk seed silently refused every single Apply");
        gc_sim::SimViolation accV{};
        char accCtx[64] = {};
        std::snprintf(accCtx, sizeof(accCtx), "win-rw-accept-s%u", seed);
        if (!gc_sim::ref_stats_check_acceptance_rate(walkStats, accCtx, accV)) {
            std::fprintf(stderr, "WIN_FULL_SIM [15567] gpu=%s %s\n",
                         profiles[gi].name, accV.detail);
        }
        WIN_SIM_CHECK(gc_sim::ref_stats_check_acceptance_rate(walkStats, accCtx, accV),
                      15567, "random-walk silently rejected too many valid Apply requests");
    }
    return 0;
}

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_SCENARIOS_SYS_H
