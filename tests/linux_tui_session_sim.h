// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Persistent headless Linux TUI client-to-hardware-to-client session simulator
// (Fifth review Finding 6): carries real client draft, accepted intent, slot
// origin record, and LinuxTuiDraftBinding state continuously across user edits
// -> production preparation (linux_tui_prepare_apply_request /
// desired_scalar_editor.h / linux_tui_draft_origin.h / linux_tui_authority.h)
// -> daemon handle_request() -> VirtualOsWorld -> response/snapshot feedback
// -> next user edit, plus a real AF_UNIX SOCK_STREAM round-trip.

#ifndef GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SIM_H
#define GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SIM_H

#if !defined(_WIN32)

#include "linux_full_sim_scenarios_ext.h"
#include "linux_tui_authority.h"
#include "linux_tui_draft_origin.h"
#include "linux_vf_baseline_policy.h"
#include "desired_scalar_editor.h"
#include "sim_reference_model.h"

#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace linux_tui_sim {

#include "linux_tui_desired_runtime.cpp"

struct TuiClientSession {
    DesiredSettings desired{};
    DesiredSettings acceptedDesired{};
    ServiceResponse service{};
    bool serviceOnline = false;
    bool draftAttached = false;
    LinuxTuiDraftBinding draftBinding{};
    bool dirty = false;
    bool loadedProfile = false;
    TuiSlotRecord slotRecord{};
    int currentSlot = 1;
    DesiredSettings slots[6]{};
    bool slotSaved[6]{};
    gc_u64 nextOpId = 50000;
    bool dropNextResponse = false;
    gc_u64 lastUnknownOpId = 0;
    char status[512]{};

    void bind_current_draft() {
        draftAttached = linux_tui_bind_draft(&draftBinding, &service, &desired);
    }

    void recompute_dirty() {
        bool slotRuns = false;
        char why[192] = {};
        dirty = tui_draft_dirty(desired, acceptedDesired, loadedProfile,
                                serviceOnline, service, &slotRuns, why, sizeof(why));
    }

    bool refresh(linux_sim::SimDaemonHost& host, bool replaceDraft = true) {
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = 1234;
        std::snprintf(req.source, sizeof(req.source), "tui-sim-refresh");
        ServiceResponse resp{};
        handle_request(host.ctl, &req, &resp);
        host.sync_worker_after_request();
        if (resp.status != SERVICE_STATUS_OK) {
            serviceOnline = false;
            return false;
        }
        service = resp;
        serviceOnline = true;
        if (replaceDraft) {
            desired_from_live_response(resp, &desired);
            acceptedDesired = desired;
            loadedProfile = false;
            tui_slot_record_detach(&slotRecord);
            bind_current_draft();
            recompute_dirty();
        } else {
            // Preserve dirty draft, check whether it remains attached.
            draftAttached = linux_tui_draft_binding_matches(&draftBinding, &service, &desired);
            recompute_dirty();
        }
        return true;
    }

    // Real user edit helpers driving the same fields and production policies as
    // linux_tui_actions.cpp (never calling reset_gpu behind the user's back!).
    void edit_gpu_offset(int mhz) {
        desired.hasGpuOffset = 1;
        desired.gpuOffsetMHz = mhz;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_exclude_low(int excl) {
        desired.hasGpuOffset = 1;
        desired.gpuOffsetExcludeLowCount = excl;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_memory_mhz(int displayMhz) {
        (void)desired_memory_edit_physical_mhz(&desired, displayMhz);
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_power_pct(int pct) {
        (void)desired_power_edit_percent(&desired, pct);
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_lock(LockMode mode, int ci, unsigned int mhz) {
        desired.hasLock = (mode != LOCK_MODE_NONE);
        desired.lockMode = mode;
        desired.lockCi = desired.hasLock ? ci : -1;
        desired.lockMHz = desired.hasLock ? mhz : 0u;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_curve_point(int ci, unsigned int mhz) {
        desired.hasCurvePoint[ci] = 1;
        desired.curvePointMHz[ci] = mhz;
        desired.curvePointFromGpuOffset[ci] = 0;
        desired.curvePointCaptured[ci] = 0;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_fan_fixed(int pct) {
        desired.hasFan = 1;
        desired.fanAuto = 0;
        desired.fanMode = FAN_MODE_FIXED;
        desired.fanPercent = pct;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_fan_curve(const FanCurveConfig& fc) {
        desired.hasFan = 1;
        desired.fanAuto = 0;
        desired.fanMode = FAN_MODE_CURVE;
        desired.fanCurve = fc;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void edit_fan_auto() {
        desired.hasFan = 1;
        desired.fanAuto = 1;
        desired.fanMode = FAN_MODE_AUTO;
        desired.fanPercent = 0;
        tui_slot_record_forget(&slotRecord);
        recompute_dirty();
        bind_current_draft();
    }
    void save_slot(int slot) {
        if (slot < 1 || slot > 5) return;
        slots[slot] = desired;
        slotSaved[slot] = true;
        currentSlot = slot;
        tui_slot_record_note(&slotRecord, slot, desired);
        recompute_dirty();
    }
    bool load_slot(int slot) {
        if (slot < 1 || slot > 5 || !slotSaved[slot]) return false;
        desired = slots[slot];
        currentSlot = slot;
        loadedProfile = true;
        tui_slot_record_note(&slotRecord, slot, desired);
        bind_current_draft();
        recompute_dirty();
        return true;
    }

    // Mirrors linux_tui_mutation_actions.cpp::apply_to_gpu() end-to-end.
    ServiceResponse apply(linux_sim::SimDaemonHost& host, bool* sentOut = nullptr) {
        if (sentOut) *sentOut = false;
        ServiceResponse resp{};
        if (!serviceOnline) {
            resp.status = SERVICE_STATUS_ERROR;
            std::snprintf(resp.message, sizeof(resp.message), "Apply blocked: daemon offline");
            return resp;
        }
        if (!draftAttached || !linux_tui_draft_binding_matches(&draftBinding, &service, &desired)) {
            draftAttached = false;
            resp.status = SERVICE_STATUS_STALE_STATE;
            std::snprintf(resp.message, sizeof(resp.message), "Apply blocked: draft detached");
            return resp;
        }
        DesiredSettings normalized = desired;
        if (normalized.hasFan && normalized.fanMode == FAN_MODE_CURVE)
            fan_curve_normalize(&normalized.fanCurve);
        (void)linux_tui_prepare_apply_request(loadedProfile, &acceptedDesired, &normalized);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_APPLY;
        req.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        req.callerPid = 1234;
        req.applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
        req.operationId = ++nextOpId;
        req.resetOcBeforeApply = normalized.resetOcBeforeApply;
        req.targetGpu = host.ctl.gpu.selectedGpu;
        req.expectedServiceInstanceId = service.state.serviceInstanceId;
        req.expectedGpuGeneration = service.state.gpuGeneration;
        req.expectedTopologySignature = service.state.topologySignature;
        req.desired = normalized;
        std::snprintf(req.source, sizeof(req.source), "tui-sim-apply");
        if (sentOut) *sentOut = true;
        handle_request(host.ctl, &req, &resp);
        host.sync_worker_after_request();
        if (dropNextResponse) {
            dropNextResponse = false;
            lastUnknownOpId = req.operationId;
            resp = ServiceResponse{};
            resp.operationId = lastUnknownOpId;
            resp.operationState = SERVICE_OPERATION_OUTCOME_UNKNOWN;
            resp.status = SERVICE_STATUS_ERROR;
            std::snprintf(resp.message, sizeof(resp.message),
                          "Apply outcome unknown (simulated transport drop)");
            // Match TUI contract: refresh without re-issuing a duplicate write!
            (void)refresh(host, false);
            return resp;
        }
        if (resp.status == SERVICE_STATUS_OK) {
            service = resp;
            serviceOnline = true;
            desired_from_live_response(resp, &desired);
            acceptedDesired = desired;
            bind_current_draft();
            loadedProfile = false;
            tui_slot_record_forget(&slotRecord);
            recompute_dirty();
        } else if (resp.status == SERVICE_STATUS_STALE_STATE) {
            (void)refresh(host, false);
        }
        return resp;
    }

    ServiceResponse reset(linux_sim::SimDaemonHost& host) {
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_RESET;
        req.flags = service_request_flags_for_command(SERVICE_CMD_RESET, true);
        req.callerPid = 1234;
        req.targetGpu = host.ctl.gpu.selectedGpu;
        req.operationId = ++nextOpId;
        req.expectedServiceInstanceId = service.state.serviceInstanceId;
        req.expectedGpuGeneration = service.state.gpuGeneration;
        req.expectedTopologySignature = service.state.topologySignature;
        std::snprintf(req.source, sizeof(req.source), "tui-sim-reset");
        ServiceResponse resp{};
        handle_request(host.ctl, &req, &resp);
        host.sync_worker_after_request();
        if (resp.status == SERVICE_STATUS_OK) {
            service = resp;
            serviceOnline = true;
            desired_from_live_response(resp, &desired);
            acceptedDesired = desired;
            bind_current_draft();
            loadedProfile = false;
            tui_slot_record_detach(&slotRecord);
            recompute_dirty();
        }
        return resp;
    }
};

static inline bool same_effective_gpu_state(const gc_sim::VirtualGpuDevice& a,
                                            const gc_sim::VirtualGpuDevice& b,
                                            int tolMHz, char* err, size_t errSize) {
    if (a.profile.pointCount != b.profile.pointCount) {
        std::snprintf(err, errSize, "pointCount %d vs %d", a.profile.pointCount, b.profile.pointCount);
        return false;
    }
    for (int ci = 0; ci < a.profile.pointCount; ++ci) {
        if (a.profile.stockBaseKHz[ci] == 0) continue;
        const int ea = gc_sim::ref_effective_gpu_offset_mhz_at(a, ci);
        const int eb = gc_sim::ref_effective_gpu_offset_mhz_at(b, ci);
        if (ea < eb - tolMHz || ea > eb + tolMHz) {
            std::snprintf(err, errSize, "ci=%d eff %d vs %d MHz", ci, ea, eb);
            return false;
        }
    }
    if (a.scalarMemOffsetP0EffMHz != b.scalarMemOffsetP0EffMHz ||
        a.powerLimitMw != b.powerLimitMw ||
        a.pinActive != b.pinActive || a.pinMaxMHz != b.pinMaxMHz) {
        std::snprintf(err, errSize, "aux mem=%d/%d pwr=%u/%u pin=%d:%u/%d:%u",
                      a.scalarMemOffsetP0EffMHz, b.scalarMemOffsetP0EffMHz,
                      a.powerLimitMw, b.powerLimitMw,
                      a.pinActive ? 1 : 0, a.pinMaxMHz,
                      b.pinActive ? 1 : 0, b.pinMaxMHz);
        return false;
    }
    for (unsigned int f = 0; f < a.profile.fanCount; ++f) {
        if (a.fans[f].policy != b.fans[f].policy ||
            (a.fans[f].policy == NVML_FAN_POLICY_MANUAL &&
             a.fans[f].targetDutyPct != b.fans[f].targetDutyPct)) {
            std::snprintf(err, errSize, "fan%u pol=%u/%u duty=%u/%u",
                          f, a.fans[f].policy, b.fans[f].policy,
                          a.fans[f].targetDutyPct, b.fans[f].targetDutyPct);
            return false;
        }
    }
    return true;
}

static inline bool send_all_fd(int fd, const void* buf, size_t len) {
    const unsigned char* p = static_cast<const unsigned char*>(buf);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::write(fd, p + off, len - off);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static inline bool recv_all_fd(int fd, void* buf, size_t len) {
    unsigned char* p = static_cast<unsigned char*>(buf);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::read(fd, p + off, len - off);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

// Genuine AF_UNIX SOCK_STREAM client->daemon->hardware->client round-trip test.
static inline int run_unix_socket_round_trip(linux_sim::SimDaemonHost& host) {
    char dirTmpl[] = "/tmp/gc-tui-sock-XXXXXX";
    char* dir = ::mkdtemp(dirTmpl);
    if (!dir) return 16190;
    char sockPath[108] = {};
    std::snprintf(sockPath, sizeof(sockPath), "%s/d.sock", dir);

    host.reset_all();
    host.world.add_gpu(gc_sim::make_turing_tu102_profile(1), 48, 25);
    if (!host.start_daemon()) { ::rmdir(dir); return 16190; }

    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listenFd < 0) { host.stop_daemon(true); ::rmdir(dir); return 16191; }
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sockPath);
    if (::bind(listenFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listenFd, 2) != 0) {
        ::close(listenFd); ::unlink(sockPath); ::rmdir(dir);
        host.stop_daemon(true);
        return 16191;
    }

    int serverRc = 0;
    std::thread server([&]() {
        for (int i = 0; i < 2; ++i) {
            const int conn = ::accept(listenFd, nullptr, nullptr);
            if (conn < 0) { serverRc = 16192; break; }
            ServiceRequest req{};
            ServiceResponse resp{};
            if (!recv_all_fd(conn, &req, sizeof(req))) {
                serverRc = 16192; ::close(conn); break;
            }
            handle_request(host.ctl, &req, &resp);
            if (!send_all_fd(conn, &resp, sizeof(resp))) {
                serverRc = 16192; ::close(conn); break;
            }
            ::close(conn);
        }
    });

    auto rpc = [&](const ServiceRequest& req, ServiceResponse& resp) -> bool {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(fd); return false;
        }
        const bool ok = send_all_fd(fd, &req, sizeof(req)) &&
                        recv_all_fd(fd, &resp, sizeof(resp));
        ::close(fd);
        return ok;
    };

    ServiceRequest getReq{};
    getReq.magic = SERVICE_PROTOCOL_MAGIC;
    getReq.version = SERVICE_PROTOCOL_VERSION;
    getReq.command = SERVICE_CMD_GET_SNAPSHOT;
    getReq.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
    getReq.callerPid = 1234;
    ServiceResponse snap{};
    bool ok = rpc(getReq, snap) && snap.status == SERVICE_STATUS_OK;
    if (ok) {
        ServiceRequest appReq{};
        appReq.magic = SERVICE_PROTOCOL_MAGIC;
        appReq.version = SERVICE_PROTOCOL_VERSION;
        appReq.command = SERVICE_CMD_APPLY;
        appReq.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true);
        appReq.callerPid = 1234;
        appReq.targetGpu = host.ctl.gpu.selectedGpu;
        appReq.applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
        appReq.operationId = 90001;
        appReq.resetOcBeforeApply = 1;
        appReq.expectedServiceInstanceId = snap.state.serviceInstanceId;
        appReq.expectedGpuGeneration = snap.state.gpuGeneration;
        appReq.expectedTopologySignature = snap.state.topologySignature;
        appReq.desired = linux_sim::make_base_desired();
        appReq.desired.hasGpuOffset = 1;
        appReq.desired.gpuOffsetMHz = 50;
        appReq.desired.hasMemOffset = 1;
        appReq.desired.memOffsetMHz = 250;
        appReq.desired.resetOcBeforeApply = 1;
        ServiceResponse appResp{};
        ok = rpc(appReq, appResp) && appResp.status == SERVICE_STATUS_OK &&
             host.world.gpus[0].active_scalar_gpu_offset_mhz() == 50 &&
             host.world.gpus[0].scalarMemOffsetP0EffMHz == 500;
    }

    server.join();
    ::close(listenFd);
    ::unlink(sockPath);
    ::rmdir(dir);
    host.stop_daemon(true);
    return (ok && serverRc == 0) ? 0 : 16193;
}

static inline int run_all_linux_tui_session_tests() {
    static linux_sim::SimDaemonHost host{};
    TuiClientSession tui{};

    auto start_gpu = [&](const gc_sim::SimGpuProfile& p, int tempC) -> bool {
        host.reset_all();
        host.world.add_gpu(p, tempC, 25);
        if (!host.start_daemon()) return false;
        tui = TuiClientSession{};
        return tui.refresh(host, true);
    };
    auto check_eff = [&](int ci, int wantMHz, int code) -> int {
        const int got = gc_sim::ref_effective_gpu_offset_mhz_at(host.world.gpus[0], ci);
        const int tol = (int)(host.world.gpus[0].profile.boostBinStepKHz / 1000u) + 5;
        if (got < wantMHz - tol || got > wantMHz + tol) {
            std::fprintf(stderr, "TUI_SIM FAIL [%d]: ci=%d got=%d want=%d (scalar=%d)\n",
                         code, ci, got, wantMHz, host.world.gpus[0].active_scalar_gpu_offset_mhz());
            return code;
        }
        return 0;
    };

    // §6.2 sequences 1-4 across Turing (split), Blackwell (global-VF), Pascal.
    for (int gen = 0; gen < 3; ++gen) {
        const gc_sim::SimGpuProfile prof = gen == 0 ? gc_sim::make_turing_tu102_profile(1)
            : (gen == 1 ? gc_sim::make_blackwell_gb205_profile(1) : gc_sim::make_pascal_gp102_profile(1));
        if (!start_gpu(prof, gen == 1 ? 22 : 52)) return 16100;

        // 1. GPU +100 -> +150 -> +50 (never stacks to 250/300!).
        tui.edit_gpu_offset(100);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16101;
        tui.edit_gpu_offset(150);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16101;
        tui.edit_gpu_offset(50);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16101;
        if (int rc = check_eff(45, 50, 16102)) return rc;
        if (int rc = check_eff(0, 50, 16102)) return rc;

        // 2. GPU +100 -> -50 -> 0 (no residuals anywhere!).
        tui.edit_gpu_offset(100);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16103;
        tui.edit_gpu_offset(-50);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16103;
        tui.edit_gpu_offset(0);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16103;
        if (int rc = check_eff(45, 0, 16104)) return rc;
        if (int rc = check_eff(5, 0, 16104)) return rc;

        // 3. Memory +500 -> +750 -> +250 (display->effective 2x exact).
        tui.edit_memory_mhz(500);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 1000) return 16105;
        tui.edit_memory_mhz(750);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 1500) return 16105;
        tui.edit_memory_mhz(250);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 500) return 16105;

        // 4. Repeated identical Apply produces zero drift.
        tui.edit_gpu_offset(60);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16106;
        for (int r = 0; r < 3; ++r) {
            if (tui.apply(host).status != SERVICE_STATUS_OK) return 16106;
            if (int rc = check_eff(45, 60, 16106)) return rc;
        }
        host.stop_daemon(true);
    }

    // §6.2 sequences 5-9 on Turing (selective, FLATTEN, HARD pin, explicit VF).
    if (!start_gpu(gc_sim::make_turing_tu102_profile(1), 50)) {
        std::fprintf(stderr, "TUI_SIM 16107 start_gpu failed\n"); return 16107;
    }
    {
        // 5. Selective +90 excl 10 -> excl 20 -> excl 5.
        tui.edit_gpu_offset(90); tui.edit_exclude_low(10);
        const ServiceResponse r5 = tui.apply(host);
        if (r5.status != SERVICE_STATUS_OK) {
            std::fprintf(stderr, "TUI_SIM 16107 apply failed st=%u attached=%d msg=%s\n",
                         (unsigned)r5.status, tui.draftAttached ? 1 : 0, r5.message);
            return 16107;
        }
        if (int rc = check_eff(5, 0, 16107)) return rc;
        if (int rc = check_eff(15, 90, 16107)) return rc;
        tui.edit_exclude_low(20);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16108;
        if (int rc = check_eff(15, 0, 16108)) return rc;
        if (int rc = check_eff(25, 90, 16108)) return rc;
        tui.edit_exclude_low(5);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16109;
        if (int rc = check_eff(2, 0, 16109)) return rc;
        if (int rc = check_eff(10, 90, 16109)) return rc;

        // 6. Global offset -> FLATTEN -> change global offset (anchor ceiling holds!).
        const unsigned int base55 = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u;
        const unsigned int flMHz = base55 + 45u;
        tui.edit_exclude_low(0); tui.edit_gpu_offset(30);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16110;
        tui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16110;
        tui.edit_gpu_offset(10);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16111;
        VFCurvePoint live[VF_NUM_POINTS]{};
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[host.world.gpus[0].profile.pointCount - 1].freq_kHz > (flMHz + 25u) * 1000u)
            return 16111;

        // 7. FLATTEN -> move anchor -> move anchor again.
        const unsigned int fl65 = host.world.gpus[0].profile.stockBaseKHz[65] / 1000u + 40u;
        const unsigned int fl48 = host.world.gpus[0].profile.stockBaseKHz[48] / 1000u + 40u;
        tui.edit_lock(LOCK_MODE_FLATTEN, 65, fl65);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16112;
        tui.edit_lock(LOCK_MODE_FLATTEN, 48, fl48);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16112;
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[host.world.gpus[0].profile.pointCount - 1].freq_kHz > (fl48 + 25u) * 1000u)
            return 16112;

        // 8. FLATTEN -> HARD pin -> FLATTEN -> unlock.
        tui.edit_lock(LOCK_MODE_HARD, 55, flMHz);
        if (tui.apply(host).status != SERVICE_STATUS_OK || !host.world.gpus[0].pinActive)
            return 16113;
        tui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (tui.apply(host).status != SERVICE_STATUS_OK || host.world.gpus[0].pinActive)
            return 16113;
        tui.edit_lock(LOCK_MODE_NONE, -1, 0);
        if (tui.apply(host).status != SERVICE_STATUS_OK || host.world.gpus[0].pinActive)
            return 16114;
        if (int rc = check_eff(70, 10, 16114)) return rc;

        // 9. Explicit VF point -> global offset -> edit another point.
        tui.reset(host);
        const unsigned int pt30 = host.world.gpus[0].profile.stockBaseKHz[30] / 1000u + 30u;
        tui.edit_curve_point(30, pt30);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16115;
        tui.edit_gpu_offset(25);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16115;
        const unsigned int pt40 = host.world.gpus[0].profile.stockBaseKHz[40] / 1000u + 45u;
        tui.edit_curve_point(40, pt40);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16115;
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[40].freq_kHz + 25000u < pt40 * 1000u ||
            live[40].freq_kHz > pt40 * 1000u + 25000u)
            return 16116;
    }
    host.stop_daemon(true);

    // §6.2 sequences 10-17 + §6.3 fresh-vs-chained equivalence on Lovelace.
    if (!start_gpu(gc_sim::make_lovelace_ad102_profile(1), 48)) return 16120;
    {
        // 10. Fixed fan 40% -> 60% -> 35%.
        for (int pct : {40, 60, 35}) {
            tui.edit_fan_fixed(pct);
            if (tui.apply(host).status != SERVICE_STATUS_OK ||
                host.world.gpus[0].fans[0].policy != NVML_FAN_POLICY_MANUAL ||
                (int)host.world.gpus[0].fans[0].targetDutyPct != pct)
                return 16120;
        }
        // 11. Fixed -> curve -> edit curve -> Auto.
        FanCurveConfig fc = linux_sim::make_safe_fan_curve(false, 3, 6);
        tui.edit_fan_curve(fc);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16121;
        fc.hysteresisC = 4;
        tui.edit_fan_curve(fc);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16121;
        tui.edit_fan_auto();
        if (tui.apply(host).status != SERVICE_STATUS_OK || !host.world.gpus[0].all_fans_auto())
            return 16121;

        // 12 & 13. Fan-only after undervolt + memory-only after FLATTEN.
        const unsigned int flMHz = host.world.gpus[0].profile.stockBaseKHz[55] / 1000u + 45u;
        tui.edit_lock(LOCK_MODE_FLATTEN, 55, flMHz);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16122;
        tui.edit_fan_fixed(55);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16122;
        tui.edit_memory_mhz(300);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 600)
            return 16123;
        VFCurvePoint live[VF_NUM_POINTS]{};
        host.world.gpus[0].evaluate_live_curve(live, nullptr, nullptr);
        if (live[host.world.gpus[0].profile.pointCount - 1].freq_kHz > (flMHz + 25u) * 1000u)
            return 16123;

        // 14. Power-only edit after failed Apply (no resurrection!).
        tui.reset(host);
        tui.edit_gpu_offset(80);
        tui.edit_power_pct(90);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16124;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(MEM)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        tui.edit_memory_mhz(450);
        if (tui.apply(host).status == SERVICE_STATUS_OK) return 16124;
        host.world.faultScheduler.clear_rules();
        tui.refresh(host, true);
        tui.edit_power_pct(95);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].powerLimitMw != (unsigned int)((unsigned long long)host.world.gpus[0].profile.powerDefaultMw * 95ull / 100ull))
            return 16124;

        // 15. Load profile A -> load profile B -> edit -> Apply (no leak from A!).
        tui.reset(host);
        tui.edit_gpu_offset(90); tui.edit_memory_mhz(400); tui.edit_power_pct(88);
        tui.save_slot(1);
        tui.reset(host);
        tui.edit_gpu_offset(35); tui.edit_power_pct(96);
        tui.save_slot(2);
        if (!tui.load_slot(1) || !tui.load_slot(2)) return 16125;
        tui.edit_gpu_offset(45);
        if (tui.apply(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 45 ||
            host.world.gpus[0].scalarMemOffsetP0EffMHz != 0)
            return 16125;

        // 16. Apply -> save -> reload -> matches active intent (dirty == false)!
        tui.save_slot(3);
        if (!tui.load_slot(3) || tui.dirty) return 16126;
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16126;

        // 17. Apply -> Reset -> Apply.
        if (tui.reset(host).status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 0)
            return 16127;
        tui.edit_gpu_offset(50); tui.edit_power_pct(94); tui.edit_fan_fixed(50);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16127;

        // §6.3 Fresh-vs-chained equivalence!
        gc_sim::VirtualGpuDevice chainedSnapshot = host.world.gpus[0];
        if (!start_gpu(gc_sim::make_lovelace_ad102_profile(1), 48)) return 16128;
        tui.edit_gpu_offset(50); tui.edit_power_pct(94); tui.edit_fan_fixed(50);
        if (tui.apply(host).status != SERVICE_STATUS_OK) return 16128;
        char eqErr[192] = {};
        if (!same_effective_gpu_state(chainedSnapshot, host.world.gpus[0], 5, eqErr, sizeof(eqErr))) {
            std::fprintf(stderr, "TUI_SIM EQ FAIL [16128]: %s\n", eqErr);
            return 16128;
        }
    }

    // §6.4 Stale-client & async failure scenarios.
    {
        // Foreign concurrent change -> STALE_STATE refusal -> refresh.
        tui.edit_gpu_offset(20);
        DesiredSettings foreign = linux_sim::make_base_desired();
        foreign.hasPowerLimit = 1; foreign.powerLimitPct = 92;
        if (host.apply(foreign).status != SERVICE_STATUS_OK) return 16130;
        // Daemon restart bumps serviceInstanceId -> daemon refuses STALE_STATE with 0 writes!
        const gc_u64 oldInst = tui.service.state.serviceInstanceId;
        host.stop_daemon(true);
        if (!host.start_daemon()) return 16131;
        const int wBeforeStale = host.world.gpus[0].totalHardwareWrites;
        bool sent = false;
        const ServiceResponse staleR = tui.apply(host, &sent);
        if (!sent || staleR.status != SERVICE_STATUS_STALE_STATE ||
            host.world.gpus[0].totalHardwareWrites != wBeforeStale) {
            std::fprintf(stderr, "TUI_SIM 16131 sent=%d st=%u dw=%d oldInst=%llu newInst=%llu msg=%s\n",
                         sent ? 1 : 0, (unsigned)staleR.status,
                         host.world.gpus[0].totalHardwareWrites - wBeforeStale,
                         (unsigned long long)oldInst,
                         (unsigned long long)staleR.state.serviceInstanceId, staleR.message);
            return 16131;
        }
        // Refresh re-binds, lost response marks UNKNOWN without duplicate write.
        if (!tui.refresh(host, true)) return 16132;
        tui.edit_gpu_offset(30);
        const int wBeforeDrop = host.world.gpus[0].totalHardwareWrites;
        tui.dropNextResponse = true;
        const ServiceResponse dropR = tui.apply(host);
        if (dropR.operationState != SERVICE_OPERATION_OUTCOME_UNKNOWN ||
            tui.lastUnknownOpId == 0 ||
            host.world.gpus[0].totalHardwareWrites <= wBeforeDrop ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 30)
            return 16133;
        // Rejected Apply (backend refusal) -> corrected retry succeeds cleanly.
        if (!tui.refresh(host, true)) return 16134;
        host.world.faultScheduler.clear_rules();
        host.world.faultScheduler.add_api_fault(
            "nvmlDeviceSetClockOffsets(GRAPHICS)", gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, 1, 1, 0);
        tui.edit_gpu_offset(120);
        const ServiceResponse rBad = tui.apply(host);
        host.world.faultScheduler.clear_rules();
        if (rBad.status == SERVICE_STATUS_OK) {
            std::fprintf(stderr, "TUI_SIM 16134a unexpected OK msg=%s scalar=%d\n",
                         rBad.message, host.world.gpus[0].active_scalar_gpu_offset_mhz());
            return 16134;
        }
        tui.edit_gpu_offset(40);
        const ServiceResponse rFix = tui.apply(host);
        if (rFix.status != SERVICE_STATUS_OK ||
            host.world.gpus[0].active_scalar_gpu_offset_mhz() != 40) {
            std::fprintf(stderr, "TUI_SIM 16134b st=%u scalar=%d msg=%s\n",
                         (unsigned)rFix.status, host.world.gpus[0].active_scalar_gpu_offset_mhz(),
                         rFix.message);
            return 16134;
        }
        host.stop_daemon(true);
    }

    // Real AF_UNIX SOCK_STREAM round-trip test.
    if (int rc = run_unix_socket_round_trip(host)) return rc;
    return 0;
}

}  // namespace linux_tui_sim

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_TUI_SESSION_SIM_H
