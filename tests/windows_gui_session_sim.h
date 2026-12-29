// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Persistent headless Windows GUI client-to-hardware-to-client session
// simulator (Fifth review Finding 6): carries real client draft, editor base
// (GuiEditorBaseMode), applied baseline (gui_applied_curve_baseline_policy.h),
// queue state (gui_mutation_queue_policy.h), result severity/status
// (gui_mutation_result_policy.h), resync policy (gui_service_resync_policy.h),
// and envelope bindings across consecutive user edits -> real
// service_execute_checked_request() -> VirtualOsWorld -> response feedback.

#ifndef GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SIM_H
#define GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SIM_H

#if defined(_WIN32)

#include "windows_full_sim_scenarios_s2.h"
#include "gui_editor_base_policy.h"
#include "gui_applied_curve_baseline_policy.h"
#include "gui_mutation_queue_policy.h"
#include "gui_mutation_result_policy.h"
#include "gui_service_resync_policy.h"
#include "desired_scalar_editor.h"
#include "desired_active_intent_match.h"
#include "sim_reference_model.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace win_gui_sim {

struct GuiClientSession {
    DesiredSettings editor{};
    DesiredSettings baseRecord{};
    GuiEditorBaseMode baseMode = GUI_EDITOR_BASE_ACTIVE;
    DesiredSettings activeIntent{};
    bool activeIntentValid = false;
    bool typedPoints[VF_NUM_POINTS]{};
    AppliedCurveBaselinePoint appliedBaseline[VF_NUM_POINTS]{};
    ServiceResponse lastResponse{};
    ServiceResponse lastApplyResponse{};
    gc_u64 serviceInstanceId = 0;
    gc_u64 gpuGeneration = 0;
    gc_u64 topologySignature = 0;
    bool modelReady = false;
    bool draftAttached = false;
    bool loadedProfile = false;
    bool mutationActive = false;
    bool pendingQueued = false;
    GuiMutationKind pendingKind = GUI_MUTATION_NONE;
    bool dropNextResponse = false;
    gc_u64 lastUnknownOpId = 0;
    DesiredSettings slots[6]{};
    bool slotSaved[6]{};
    gc_u32 lastSeverity = SERVICE_OUTCOME_SEVERITY_SUCCESS;
    bool lastNeedsPrompt = false;
    char lastStatus[256]{};
    int slotUser = win_sim::SimServiceHost::kSlotAdminA;

    void reset_state() {
        std::memset(this, 0, sizeof(*this));
        baseMode = GUI_EDITOR_BASE_ACTIVE;
        lastSeverity = SERVICE_OUTCOME_SEVERITY_SUCCESS;
        slotUser = win_sim::SimServiceHost::kSlotAdminA;
    }

    void rebuild_applied_baseline(const DesiredSettings& intent, const ServiceSnapshot& snap) {
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            const long long baseKHz = snap.curve[ci].freq_kHz > 0
                ? (long long)snap.curve[ci].freq_kHz - (long long)snap.freqOffsets[ci] : 0LL;
            const int comp = intent.hasGpuOffset
                ? gpu_offset_component_mhz_for_point(ci, intent.gpuOffsetMHz, intent.gpuOffsetExcludeLowCount)
                : 0;
            appliedBaseline[ci] = applied_curve_baseline_point(intent, ci, baseKHz, comp);
        }
    }

    void adopt_response_state(const ServiceResponse& resp, bool replaceDraft) {
        lastResponse = resp;
        serviceInstanceId = resp.state.serviceInstanceId;
        gpuGeneration = resp.state.gpuGeneration;
        topologySignature = resp.state.topologySignature;
        modelReady = (resp.status == SERVICE_STATUS_OK &&
                      resp.state.gpuPhase == SERVICE_GPU_PHASE_READY &&
                      serviceInstanceId != 0 && gpuGeneration != 0);
        activeIntentValid = (resp.state.activeDesiredValid != 0);
        if (activeIntentValid) {
            activeIntent = resp.desired;
            rebuild_applied_baseline(activeIntent, resp.snapshot);
        } else {
            activeIntent = win_sim::make_base_desired();
            std::memset(appliedBaseline, 0, sizeof(appliedBaseline));
        }
        if (replaceDraft) {
            editor = activeIntentValid ? activeIntent : win_sim::make_base_desired();
            if (!activeIntentValid) {
                editor.hasGpuOffset = 1; editor.gpuOffsetMHz = 0; editor.gpuOffsetExcludeLowCount = 0;
                editor.hasMemOffset = 1; editor.memOffsetMHz = 0;
                editor.hasPowerLimit = 1; editor.powerLimitPct = POWER_LIMIT_DEFAULT_PCT;
                editor.hasFan = 1; editor.fanAuto = 1; editor.fanMode = FAN_MODE_AUTO;
            }
            baseRecord = editor;
            baseMode = activeIntentValid
                ? gui_editor_base_mode_for_record(activeIntent)
                : GUI_EDITOR_BASE_LOADED_LEGACY;
            std::memset(typedPoints, 0, sizeof(typedPoints));
            loadedProfile = false;
            draftAttached = modelReady;
        }
    }

    GC_NOINLINE bool refresh(win_sim::SimServiceHost& host, bool replaceDraft = true,
                             bool identityMayChange = false) {
        const GuiServiceResyncMode mode = gui_service_resync_decide(
            modelReady, draftAttached, identityMayChange);
        if (mode == GUI_SERVICE_RESYNC_TRANSITION) modelReady = false;
        std::unique_ptr<ServiceResponse> r(new ServiceResponse(host.get_snapshot(slotUser)));
        if (r->status != SERVICE_STATUS_OK) {
            modelReady = false;
            return false;
        }
        const bool sameGen = (r->state.serviceInstanceId == serviceInstanceId &&
                              r->state.gpuGeneration == gpuGeneration);
        adopt_response_state(*r, replaceDraft);
        if (!replaceDraft) draftAttached = sameGen && modelReady;
        return true;
    }

    void edit_gpu_offset(int mhz) { editor.hasGpuOffset = 1; editor.gpuOffsetMHz = mhz; }
    void edit_exclude_low(int excl) { editor.hasGpuOffset = 1; editor.gpuOffsetExcludeLowCount = excl; }
    void edit_memory_mhz(int displayMhz) { (void)desired_memory_edit_physical_mhz(&editor, displayMhz); }
    void edit_power_pct(int pct) { (void)desired_power_edit_percent(&editor, pct); }
    void edit_lock(LockMode mode, int ci, unsigned int mhz) {
        editor.hasLock = (mode != LOCK_MODE_NONE);
        editor.lockMode = mode;
        editor.lockCi = editor.hasLock ? ci : -1;
        editor.lockMHz = editor.hasLock ? mhz : 0u;
    }
    void edit_curve_point(int ci, unsigned int mhz) {
        editor.hasCurvePoint[ci] = 1;
        editor.curvePointMHz[ci] = mhz;
        editor.curvePointFromGpuOffset[ci] = 0;
        editor.curvePointCaptured[ci] = 0;
        typedPoints[ci] = true;
    }
    void edit_fan_fixed(int pct) {
        editor.hasFan = 1; editor.fanAuto = 0; editor.fanMode = FAN_MODE_FIXED; editor.fanPercent = pct;
    }
    void edit_fan_curve(const FanCurveConfig& fc) {
        editor.hasFan = 1; editor.fanAuto = 0; editor.fanMode = FAN_MODE_CURVE; editor.fanCurve = fc;
    }
    void edit_fan_auto() {
        editor.hasFan = 1; editor.fanAuto = 1; editor.fanMode = FAN_MODE_AUTO; editor.fanPercent = 0;
    }

    void save_slot(int slot) {
        if (slot < 1 || slot > 5) return;
        slots[slot] = editor;
        slotSaved[slot] = true;
    }
    bool load_slot(int slot) {
        if (slot < 1 || slot > 5 || !slotSaved[slot]) return false;
        editor = slots[slot];
        baseRecord = editor;
        baseMode = gui_editor_base_mode_for_record(editor);
        std::memset(typedPoints, 0, sizeof(typedPoints));
        loadedProfile = true;
        return true;
    }

    GC_NOINLINE bool matches_active_intent() const {
        if (!activeIntentValid) return false;
        char why[192] = {};
        std::unique_ptr<DesiredSettings> p(new DesiredSettings(editor));
        std::unique_ptr<DesiredSettings> a(new DesiredSettings(activeIntent));
        return desired_active_intent_matches(p.get(), a.get(), why, sizeof(why), true);
    }

    GC_NOINLINE void prepare_request_for_apply(DesiredSettings& req, bool* resetOut) const {
        req = editor;
        const DesiredSettings* selectedBase = gui_editor_base_select(
            baseMode, &baseRecord, activeIntentValid ? &activeIntent : nullptr);
        if (selectedBase && !loadedProfile) {
            GuiEditorCurrentScalars cur{};
            cur.gpuOffsetMHz = activeIntent.hasGpuOffset ? activeIntent.gpuOffsetMHz : 0;
            cur.gpuOffsetExcludeLowCount = activeIntent.hasGpuOffset ? activeIntent.gpuOffsetExcludeLowCount : 0;
            cur.memOffsetMHz = activeIntent.hasMemOffset ? activeIntent.memOffsetMHz : 0;
            cur.powerLimitPct = activeIntent.hasPowerLimit ? activeIntent.powerLimitPct : POWER_LIMIT_DEFAULT_PCT;
            const GuiEditorEdits edits = gui_editor_edits(*selectedBase, editor, cur, typedPoints);
            char why[128] = {};
            std::unique_ptr<DesiredSettings> overlaid(new DesiredSettings{});
            if (gui_editor_overlay(*selectedBase, editor, edits, overlaid.get(), why, sizeof(why))) {
                req = *overlaid;
            }
        }
        bool needsReset = false;
        if (loadedProfile) {
            desired_prepare_replacement_request(&req);
            needsReset = (req.resetOcBeforeApply != 0);
        } else if (req.applicationScope == DESIRED_SCOPE_LEGACY) {
            // Mirror GUI baseline diff: reset OC baseline when GPU offset,
            // exclude count, lock, or any typed point changed against active intent.
            if (req.hasGpuOffset != activeIntent.hasGpuOffset ||
                (req.hasGpuOffset && (req.gpuOffsetMHz != activeIntent.gpuOffsetMHz ||
                                      req.gpuOffsetExcludeLowCount != activeIntent.gpuOffsetExcludeLowCount)) ||
                req.hasLock != activeIntent.hasLock ||
                (req.hasLock && (req.lockMode != activeIntent.lockMode ||
                                 req.lockCi != activeIntent.lockCi ||
                                 req.lockMHz != activeIntent.lockMHz))) {
                needsReset = true;
            } else {
                for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
                    if (!typedPoints[ci]) continue;
                    if (gui_apply_curve_point_changed(req.curvePointMHz[ci], false,
                            appliedBaseline[ci].mhz, appliedBaseline[ci].fromGpuOffset)) {
                        needsReset = true;
                        break;
                    }
                }
            }
        }
        if (resetOut) *resetOut = needsReset;
        req.resetOcBeforeApply = needsReset ? 1 : 0;
    }

    GC_NOINLINE const ServiceResponse& apply(win_sim::SimServiceHost& host, bool* sentOut = nullptr) {
        if (sentOut) *sentOut = false;
        lastApplyResponse = ServiceResponse{};
        if (!modelReady || !draftAttached || serviceInstanceId == 0 || gpuGeneration == 0) {
            lastApplyResponse.status = SERVICE_STATUS_STALE_STATE;
            lastSeverity = gui_mutation_result_severity(false, SERVICE_OUTCOME_SEVERITY_ERROR);
            lastNeedsPrompt = gui_mutation_result_needs_prompt(lastSeverity);
            std::snprintf(lastApplyResponse.message, sizeof(lastApplyResponse.message),
                          "GPU state is reconnecting or draft detached; refresh before applying");
            return lastApplyResponse;
        }
        bool resetOc = false;
        std::unique_ptr<DesiredSettings> d(new DesiredSettings{});
        prepare_request_for_apply(*d, &resetOc);
        if (sentOut) *sentOut = true;
        // Build ServiceRequest stamped with this GUI session's bound envelope.
        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, slotUser, 4002);
        std::unique_ptr<ServiceRequest> req(new ServiceRequest{});
        req->magic = SERVICE_PROTOCOL_MAGIC;
        req->version = SERVICE_PROTOCOL_VERSION;
        req->command = SERVICE_CMD_APPLY;
        req->flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        req->callerPid = caller.pid;
        req->applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
        req->operationId = ++host.nextOpId;
        req->resetOcBeforeApply = resetOc ? 1 : 0;
        req->targetGpu = g_app.selectedGpu;
        req->expectedServiceInstanceId = serviceInstanceId;
        req->expectedGpuGeneration = gpuGeneration;
        req->expectedTopologySignature = topologySignature;
        req->desired = *d;
        req->desired.resetOcBeforeApply = resetOc ? 1 : 0;
        std::snprintf(req->source, sizeof(req->source), "gui-sim-apply");
        lastApplyResponse = host.exec_request(*req, caller);
        if (dropNextResponse) {
            dropNextResponse = false;
            lastUnknownOpId = req->operationId;
            lastApplyResponse = ServiceResponse{};
            lastApplyResponse.operationId = lastUnknownOpId;
            lastApplyResponse.operationState = SERVICE_OPERATION_OUTCOME_UNKNOWN;
            lastApplyResponse.status = SERVICE_STATUS_ERROR;
            lastSeverity = gui_mutation_result_severity(false, SERVICE_OUTCOME_SEVERITY_ERROR);
            lastNeedsPrompt = gui_mutation_result_needs_prompt(lastSeverity);
            (void)refresh(host, false);
            return lastApplyResponse;
        }
        const bool okUi = (lastApplyResponse.status == SERVICE_STATUS_OK &&
                           lastApplyResponse.state.serviceInstanceId == serviceInstanceId);
        lastSeverity = gui_mutation_result_severity(okUi, lastApplyResponse.outcomeSeverity);
        lastNeedsPrompt = gui_mutation_result_needs_prompt(lastSeverity);
        gui_mutation_result_status_text(lastStatus, sizeof(lastStatus), GUI_MUTATION_APPLY,
                                        lastSeverity, "Settings", lastApplyResponse.message);
        if (lastApplyResponse.status == SERVICE_STATUS_OK) {
            adopt_response_state(lastApplyResponse, true);
        } else if (lastApplyResponse.status == SERVICE_STATUS_STALE_STATE) {
            (void)refresh(host, false);
        }
        return lastApplyResponse;
    }

    GC_NOINLINE const ServiceResponse& reset(win_sim::SimServiceHost& host) {
        ServiceClientIdentity caller{};
        host.fill_caller_from_slot(caller, slotUser, 4003);
        std::unique_ptr<ServiceRequest> req(new ServiceRequest{});
        req->magic = SERVICE_PROTOCOL_MAGIC;
        req->version = SERVICE_PROTOCOL_VERSION;
        req->command = SERVICE_CMD_RESET;
        req->flags = service_request_flags_for_command(SERVICE_CMD_RESET, true);
        req->callerPid = caller.pid;
        req->operationId = ++host.nextOpId;
        req->targetGpu = g_app.selectedGpu;
        req->expectedServiceInstanceId = serviceInstanceId;
        req->expectedGpuGeneration = gpuGeneration;
        req->expectedTopologySignature = topologySignature;
        std::snprintf(req->source, sizeof(req->source), "gui-sim-reset");
        lastApplyResponse = host.exec_request(*req, caller);
        if (lastApplyResponse.status == SERVICE_STATUS_OK) adopt_response_state(lastApplyResponse, true);
        return lastApplyResponse;
    }
};

GC_NOINLINE static inline int run_all_windows_gui_session_tests() {
    static win_sim::SimServiceHost host{};
    std::unique_ptr<GuiClientSession> guiPtr(new GuiClientSession{});
    GuiClientSession& gui = *guiPtr;

    auto start_gpu = [&](const gc_sim::SimGpuProfile& p, int tempC) -> bool {
        host.reset_all();
        host.world.add_gpu(p, tempC, 25);
        if (!host.start_service()) return false;
        gui.reset_state();
        return gui.refresh(host, true, true);
    };
    auto check_eff = [&](int ci, int wantMHz, int code) -> int {
        const int got = gc_sim::ref_effective_gpu_offset_mhz_at(host.world.gpus[0], ci);
        const int tol = (int)(host.world.gpus[0].profile.boostBinStepKHz / 1000u) + 5;
        if (got < wantMHz - tol || got > wantMHz + tol) {
            std::fprintf(stderr, "GUI_SIM FAIL [%d]: ci=%d got=%d want=%d (scalar=%d)\n",
                         code, ci, got, wantMHz, host.world.gpus[0].active_scalar_gpu_offset_mhz());
            return code;
        }
        return 0;
    };

    // §6.2 sequences 1-4 across Turing, Blackwell, Pascal.
    for (int gen = 0; gen < 3; ++gen) {
        const gc_sim::SimGpuProfile prof = gen == 0 ? gc_sim::make_turing_tu102_profile(1)
            : (gen == 1 ? gc_sim::make_blackwell_gb205_profile(1) : gc_sim::make_pascal_gp102_profile(1));
        if (!start_gpu(prof, gen == 1 ? 22 : 52)) return 16200;

        // 1. GPU +100 -> +150 -> +50.
        gui.edit_gpu_offset(100);
        if (gui.apply(host).status != SERVICE_STATUS_OK || gui.lastNeedsPrompt) return 16201;
        gui.edit_gpu_offset(150);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16201;
        gui.edit_gpu_offset(50);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16201;
        if (int rc = check_eff(45, 50, 16202)) return rc;

        // 2. GPU +100 -> -50 -> 0.
        gui.edit_gpu_offset(100);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16203;
        gui.edit_gpu_offset(-50);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16203;
        gui.edit_gpu_offset(0);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16203;
        if (int rc = check_eff(45, 0, 16204)) return rc;

        // 3. Memory +500 -> +750 -> +250.
        gui.edit_memory_mhz(500);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 1000) return 16205;
        gui.edit_memory_mhz(750);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 1500) return 16205;
        gui.edit_memory_mhz(250);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 500) return 16205;

        // 4. Repeated Apply -> no cumulative drift.
        gui.edit_gpu_offset(60);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16206;
        for (int r = 0; r < 3; ++r) {
            if (gui.apply(host).status != SERVICE_STATUS_OK) return 16206;
            if (int rc = check_eff(45, 60, 16206)) return rc;
        }
    }

    // §6.2 sequences 5-9 on Turing.
    if (!start_gpu(gc_sim::make_turing_tu102_profile(1), 50)) return 16207;
    {
        gui.edit_gpu_offset(90); gui.edit_exclude_low(10);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16207;
        if (int rc = check_eff(5, 0, 16207)) return rc;
        if (int rc = check_eff(15, 90, 16207)) return rc;
        gui.edit_exclude_low(20);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16208;
        if (int rc = check_eff(15, 0, 16208)) return rc;
        gui.edit_exclude_low(5);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16209;
        if (int rc = check_eff(10, 90, 16209)) return rc;

        const unsigned int base55 = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u;
        const unsigned int flMHz = base55 + 45u;
        gui.edit_exclude_low(0); gui.edit_gpu_offset(30);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16210;
        gui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16210;
        gui.edit_gpu_offset(10);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16211;
        VFCurvePoint live[VF_NUM_POINTS]{};
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[host.world.gpus[0].profile.pointCount - 1].freq_kHz > (flMHz + 25u) * 1000u)
            return 16211;

        const unsigned int fl48 = host.world.gpus[0].profile.stockBaseKHz[48] / 1000u + 40u;
        gui.edit_lock(LOCK_MODE_FLATTEN, 48, fl48);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16212;
        gui.edit_lock(LOCK_MODE_HARD, 55, flMHz);
        if (gui.apply(host).status != SERVICE_STATUS_OK || !host.world.gpus[0].pinActive)
            return 16213;
        gui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (gui.apply(host).status != SERVICE_STATUS_OK || host.world.gpus[0].pinActive)
            return 16213;
        gui.edit_lock(LOCK_MODE_NONE, -1, 0);
        if (gui.apply(host).status != SERVICE_STATUS_OK || host.world.gpus[0].pinActive)
            return 16214;

        gui.reset(host);
        const unsigned int pt30 = host.world.gpus[0].profile.stockBaseKHz[30] / 1000u + 30u;
        gui.edit_curve_point(30, pt30);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16215;
        gui.edit_gpu_offset(25);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16215;
        const unsigned int pt40 = host.world.gpus[0].profile.stockBaseKHz[40] / 1000u + 45u;
        gui.edit_curve_point(40, pt40);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16216;
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[40].freq_kHz + 25000u < pt40 * 1000u ||
            live[40].freq_kHz > pt40 * 1000u + 25000u)
            return 16216;
    }

    // §6.2 sequences 10-17 + §6.3 fresh-vs-chained + §6.4 async/queue/stale on Lovelace.
    if (!start_gpu(gc_sim::make_lovelace_ad102_profile(1), 48)) return 16220;
    {
        for (int pct : {40, 60, 35}) {
            gui.edit_fan_fixed(pct);
            if (gui.apply(host).status != SERVICE_STATUS_OK ||
                (int)host.world.gpus[0].fans[0].targetDutyPct != pct)
                return 16220;
        }
        FanCurveConfig fc = win_sim::make_safe_curve(false, 1000);
        gui.edit_fan_curve(fc);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16221;
        fc.hysteresisC = 4;
        gui.edit_fan_curve(fc);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16221;
        gui.edit_fan_auto();
        if (gui.apply(host).status != SERVICE_STATUS_OK || !host.world.gpus[0].all_fans_auto())
            return 16221;

        const unsigned int flMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
        gui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16222;
        gui.edit_fan_fixed(55);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16222;
        gui.edit_memory_mhz(300);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 600)
            return 16223;

        // Failed Apply followed by power-only edit -> no resurrection.
        gui.reset(host);
        gui.edit_gpu_offset(80); gui.edit_power_pct(90);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16224;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        gui.edit_memory_mhz(450);
        if (gui.apply(host).status == SERVICE_STATUS_OK) return 16224;
        host.world.faultScheduler.clear_rules();
        gui.refresh(host, true);
        gui.edit_power_pct(95);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0)
            return 16224;

        // Load A -> Load B -> edit -> Apply (no leak from A!).
        gui.reset(host);
        gui.edit_gpu_offset(90); gui.edit_memory_mhz(400); gui.edit_power_pct(88);
        gui.save_slot(1);
        gui.reset(host);
        gui.edit_gpu_offset(35); gui.edit_power_pct(96);
        gui.save_slot(2);
        if (!gui.load_slot(1) || !gui.load_slot(2)) return 16225;
        gui.edit_gpu_offset(45);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 45 ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 0)
            return 16225;

        // Save -> reload -> matches active intent -> Reset -> Apply.
        gui.save_slot(3);
        if (!gui.load_slot(3) || !gui.matches_active_intent()) return 16226;
        if (gui.reset(host).status != SERVICE_STATUS_OK) return 16227;
        gui.edit_gpu_offset(50); gui.edit_power_pct(94); gui.edit_fan_fixed(50);
        if (gui.apply(host).status != SERVICE_STATUS_OK) return 16227;

        // §6.3 Fresh-vs-chained equivalence.
        const int chainGpu = host.world.gpus[0].active_scalar_gpu_offset_mhz();
        const unsigned int chainPwr = host.world.gpus[0].powerLimitMw;
        const unsigned int chainFan = host.world.gpus[0].fans[0].targetDutyPct;
        if (!start_gpu(gc_sim::make_lovelace_ad102_profile(1), 48)) return 16228;
        gui.edit_gpu_offset(50); gui.edit_power_pct(94); gui.edit_fan_fixed(50);
        if (gui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != chainGpu ||
            host.world.gpus[0].powerLimitMw != chainPwr ||
            host.world.gpus[0].fans[0].targetDutyPct != chainFan)
            return 16228;

        // §6.4 Queue safety: Reset queued behind active mutation cannot be overtaken by Apply.
        if (gui_mutation_queue_decide(true, true, GUI_MUTATION_RESET, GUI_MUTATION_APPLY) !=
            GUI_MUTATION_QUEUE_KEEP_PENDING_RESET)
            return 16230;
        // Out-of-order/stale completion always elevates severity to ERROR.
        if (gui_mutation_result_severity(false, SERVICE_OUTCOME_SEVERITY_SUCCESS) !=
            SERVICE_OUTCOME_SEVERITY_ERROR)
            return 16231;
        // Service restart detaches draft and blocks blind write.
        gui.edit_gpu_offset(20);
        const int wBefore = host.world.gpus[0].totalHardwareWrites;
        gui.serviceInstanceId = gui.serviceInstanceId + 99ull;
        gui.draftAttached = false;
        bool sent = false;
        if (gui.apply(host, &sent).status != SERVICE_STATUS_STALE_STATE || sent ||
            host.world.gpus[0].totalHardwareWrites != wBefore)
            return 16232;
        // Refresh re-binds, lost response -> UNKNOWN without duplicate write.
        if (!gui.refresh(host, true)) return 16233;
        gui.edit_gpu_offset(30);
        gui.dropNextResponse = true;
        const ServiceResponse& dropR = gui.apply(host);
        if (dropR.operationState != SERVICE_OPERATION_OUTCOME_UNKNOWN ||
            gui.lastUnknownOpId == 0 || !gui.lastNeedsPrompt ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 30)
            return 16233;
        // Standard non-admin session must be refused write!
        gui.slotUser = win_sim::SimServiceHost::kSlotStdB;
        gui.edit_gpu_offset(40);
        if (gui.apply(host).status == SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 30)
            return 16234;
    }
    return 0;
}

}  // namespace win_gui_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_GUI_SESSION_SIM_H
