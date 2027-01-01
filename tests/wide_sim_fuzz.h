// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// wide_sim_fuzz.h -- random use of a PC with two GPUs of random generations.
// Every write can fail before it takes effect, after it, or silently, at any
// position; load, room temperature, suspends, restarts, reboots and changes of
// the GPU come in between.
//
// Unlike the main campaign it has no exact model of the result.  It asks what has
// to hold whatever happened: no write reaches the other GPU, no voltage point
// runs above both the old and the new settings, nothing is reported in force
// that is not on the GPU, the cooling is never left to a manual speed nobody
// looks after, and one Reset without faults always brings the defaults back.
//
// Included by integrated_sim_fuzz.cpp inside its namespace.

// Where an injected write failure can hit; "*" stands for the rest of the name.
constexpr int kFaultTargets = 7;
inline constexpr const char* kFaultTarget[kFaultTargets] = {
    "nvmlDeviceSetClockOffsets*", "vfSetControl", "nvmlDeviceSetPowerManagementLimit", "nvmlDeviceSetFan*",
    "nvmlDeviceSetGpuLockedClocks", "nvmlDeviceResetGpuLockedClocks", ""};

struct WideStats {
    long long applies = 0, refused = 0, faults = 0, switches = 0, resets = 0, suspends = 0, restarts = 0, reboots = 0, updates = 0, outdated = 0, points = 0;
    long long kind[3] = {}, api[kFaultTargets] = {}, ceilings = 0, forgivenSilent = 0;
    bool covered(int sequences, char* missing, size_t size) const {
        const long long floor = sequences / 8;
        const struct { const char* name; long long seen; } all[] = {
            {"applies", applies}, {"faults", faults}, {"switches", switches}, {"resets", resets}, {"suspends", suspends},
            {"restarts", restarts}, {"reboots", reboots * 3}, {"updates", updates * 4},
            {"points", points}, {"outdated", outdated * 4}, {"fail-before", kind[0] * 2}, {"fail-after", kind[1] * 2}, {"silent", kind[2] * 2},
            {"lock to lock", ceilings * 4}};
        size_t used = 0;
        bool ok = true;
        for (int i = 0; i < kFaultTargets; ++i) {
            if (api[i] * 16 >= floor) continue;
            ok = false;
            if (used < size) used += (size_t)std::snprintf(missing + used, size - used, " fault '%s'=%lld", kFaultTarget[i], api[i]);
        }
        for (const auto& c : all) {
            if (c.seen >= floor) continue;
            ok = false;
            if (used < size) used += (size_t)std::snprintf(missing + used, size - used, " %s=%lld", c.name, c.seen);
        }
        return ok;
    }
};

class WideRun {
public:
    WideRun(const uint8_t* data, size_t size, WideStats* statsOut, bool trace) : in{data, size, 0}, stats(statsOut), printNow(trace) {}

    int run() {
        const uint8_t a = in.next(), b = in.next();
        host.reset_all();
        gc_sim::SimGpuProfile second = choose_gpu((uint8_t)(b % 5u));
        gc_sim::SimGpuProfile first = choose_gpu((uint8_t)(a % 5u));
        second.pciBus = first.pciBus + 5;
        std::snprintf(second.uuid, sizeof(second.uuid), "GPU-00000000-0000-0000-0000-0000000000b%u", (unsigned)(b % 10u));
        host.world.add_gpu(first, 25 + in.next() % 40, 25);
        host.world.add_gpu(second, 25 + in.next() % 40, 25);
        for (unsigned int i = 0; i < 2; ++i) host.world.gpus[i].set_workload(200, 90, 60);
        if (!start()) return fail(1, "the service did not start");
        note("two GPUs: %s and %s", first.name, second.name);
        // Nothing is written before a GPU was chosen, so most sessions start with that.
        if (in.next() & 7u) (void)select(in.next() & 1u);
        while (in.left() > 0) {
            if (const int rc = step()) return rc;
            if (const int rc = check()) return rc;
        }
        return finish();
    }

private:
    ByteReader in;
    WideStats* stats;
    bool printNow;
    std::vector<std::string> log;
    unsigned int selected = 0;
#if defined(_WIN32)
    static win_sim::SimServiceHost& the_host() { static win_sim::SimServiceHost h{}; return h; }
    win_sim::SimServiceHost& host = the_host();
    bool start() { return host.start_service(); }
    bool restart() { return host.restart_service_process(false); }
    void reboot(int temp) { (void)host.reboot_machine(temp, 25, (temp & 1) != 0); }
    void suspend(int temp) { host.suspend_and_resume(30000ull, temp, true); }
    int user = win_sim::SimServiceHost::kSlotAdminA;
    void other_user() {
        user = user == win_sim::SimServiceHost::kSlotAdminA ? win_sim::SimServiceHost::kSlotStdB : win_sim::SimServiceHost::kSlotAdminA;
        note("now user %d", user);
    }
    ServiceResponse snapshot(const GpuAdapterInfo* gpu) { return host.get_snapshot(user, gpu); }
    ServiceResponse apply(const DesiredSettings& d, bool reset) {
        return host.apply(d, user, nullptr, SERVICE_APPLY_ORIGIN_GUI, reset); }
    ServiceResponse reset() { return host.reset_gpu(user); }
    fuzz_model::Reported reported() { return fuzz_model::reported_by_windows(host); }
#else
    static linux_sim::SimDaemonHost& the_host() { static linux_sim::SimDaemonHost h{}; return h; }
    linux_sim::SimDaemonHost& host = the_host();
    void other_user() {}  // the daemon admits by group, not by session
    bool start() { return host.start_daemon(); }
    // A client names the GPU it was last used with; the daemon does not remember it.
    GpuAdapterInfo chosen{};
    bool start_again() { return host.start_daemon() && (!chosen.valid || host.get_snapshot(&chosen).status == SERVICE_STATUS_OK); }
    bool restart() { host.stop_daemon(false); return start_again(); }
    void reboot(int temp) {
        host.stop_daemon((temp & 1) != 0);
        host.world.reboot(temp, 25);
        (void)start_again();
    }
    void suspend(int temp) {
        host.world.suspend_for(30000ull, temp, true);
        (void)host.resume_restore();
    }
    ServiceResponse snapshot(const GpuAdapterInfo* gpu) { return host.get_snapshot(gpu); }
    ServiceResponse apply(const DesiredSettings& d, bool reset) { return host.apply(d, nullptr, SERVICE_APPLY_ORIGIN_GUI, reset); }
    ServiceResponse reset() { return host.reset_gpu(); }
    fuzz_model::Reported reported() { return fuzz_model::reported_by_linux(host); }
#endif

    template <class... Args> void note(const char* format, Args... args) {
        char line[320] = {};
        std::snprintf(line, sizeof(line), format, args...);
        if (printNow) std::fprintf(stderr, "WIDE %s\n", line);
        log.emplace_back(line);
    }
    void note(const char* text) { note("%s", text); }
    int fail(int code, const char* why) {
        std::fprintf(stderr, "WIDE_FUZZ FAIL [%d]: %s\n", code, why);
        if (!printNow) for (const auto& l : log) std::fprintf(stderr, "  %s\n", l.c_str());
        return code;
    }
    // The GPU the service itself has selected.
    bool find_selected() {
        const ServiceResponse r = snapshot(nullptr);
        const unsigned int index = r.snapshot.selectedAdapterIndex;
        if (index >= r.snapshot.adapterCount) return false;
        for (unsigned int i = 0; i < 2; ++i)
            if (host.world.gpus[i].profile.pciBus == r.snapshot.adapters[index].pciBus) { selected = i; return true; }
        return false;
    }
    DesiredSettings request() {
        DesiredSettings d = make_base_desired();
        const uint8_t what = in.next(), more = in.next();
        const auto& p = host.world.gpus[selected].profile;
        if (what & 1u) {
            d.hasGpuOffset = true;
            d.gpuOffsetMHz = (int)(in.next() % 140u) - 50;
            if (more & 1u) d.gpuOffsetExcludeLowCount = (int)(in.next() % 34u);
        }
        if (what & 2u) { d.hasMemOffset = true; d.memOffsetMHz = (int)(in.next() % 100u) * 10 - 300; }
        if (what & 4u) { d.hasPowerLimit = true; d.powerLimitPct = 85 + (int)(in.next() % 20u); }
        if (what & 8u) {
            d.hasFan = true;
            const uint8_t fan = in.next();
            d.fanAuto = fan % 3u == 0u;
            d.fanMode = fan % 3u == 0u ? FAN_MODE_AUTO : fan % 3u == 1u ? FAN_MODE_FIXED : FAN_MODE_CURVE;
            // High enough for this load; low fixed speeds have their own tests.
            d.fanPercent = 65 + (int)(fan % 30u);
#if defined(_WIN32)
            d.fanCurve = win_sim::make_safe_curve(false, 1000);
#else
            d.fanCurve = linux_sim::make_safe_fan_curve(false, 3, 6);
#endif
        }
        if (what & 16u) {
            const int anchor = p.family == GPU_FAMILY_PASCAL ? 35 : 55;
            d.hasLock = true;
            d.lockMode = p.supportsHardPin && (more & 2u) ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
            d.lockCi = anchor;
            d.lockMHz = p.stockBaseKHz[anchor] / 1000u + (more >> 4) * 4u;
        }
        if (what & 32u) {
            // A few points of the user's own, rising like the stock curve.
            const int from = (p.family == GPU_FAMILY_PASCAL ? 20 : 40) + more % 8, step = 1 + in.next() % 3;
            const int raise = 15 * (int)(in.next() % 5u);
            const int end = d.hasLock ? d.lockCi : from + 8 * step;
            for (int ci = from; ci < end && ci < p.pointCount; ci += step) {
                d.hasCurvePoint[ci] = true;
                d.curvePointMHz[ci] = p.stockBaseKHz[ci] / 1000u + (unsigned int)raise;
            }
        }
        if (what & 64u) d.applicationScope = (more & 4u) ? DESIRED_SCOPE_REPLACE_PROFILE : DESIRED_SCOPE_UPDATE_INCLUDED;
        return d;
    }
    // Right after a clean Apply every point asked for is where it was asked to be.
    int check_points(const DesiredSettings& d) {
        const auto& gpu = host.world.gpus[selected];
        VFCurvePoint live[VF_NUM_POINTS]{};
        int offsets[VF_NUM_POINTS]{};
        gpu.evaluate_live_curve(live, offsets, nullptr);
        const int bin = (int)(gpu.profile.boostBinStepKHz / 1000u);
        // A lock that is still owned caps the points at and above it.
        const fuzz_model::Reported r = reported();
        const int capped = r.active && r.intent.hasLock ? r.intent.lockCi : VF_NUM_POINTS;
        for (int ci = 0; ci < gpu.profile.pointCount; ++ci) {
            if (!d.hasCurvePoint[ci] || ci >= capped) continue;
            const int off = (int)(live[ci].freq_kHz / 1000u) - (int)d.curvePointMHz[ci];
            if (std::abs(off) <= 2 * bin + 2) continue;
            char why[160] = {};
            std::snprintf(why, sizeof(why), "point %d was set to %u MHz without an error, it runs at %u", ci, d.curvePointMHz[ci],
                          live[ci].freq_kHz / 1000u);
            return fail(22306, why);
        }
        if (stats && std::any_of(d.hasCurvePoint, d.hasCurvePoint + VF_NUM_POINTS, [](auto set) { return set != 0; })) ++stats->points;
        return 0;
    }
    int arm_fault() {
        const uint8_t which = in.next(), when = in.next();
        const int kind = when % 3;
        const gc_sim::SimFaultKind kinds[] = {gc_sim::SIM_FAULT_FAIL_BEFORE_MUTATION, gc_sim::SIM_FAULT_FAIL_AFTER_MUTATION,
                                              gc_sim::SIM_FAULT_SILENT_NOOP};
        // Releasing the limit is a single write of an Apply, the others come in numbers.
        const bool single = std::strstr(kFaultTarget[which % kFaultTargets], "Reset") != nullptr;
        const unsigned int from = single ? 1u : 1u + (when / 3u) % 4u, count = 1u + (which / 7u) % 3u;
        const int rule = host.world.faultScheduler.add_api_fault(kFaultTarget[which % kFaultTargets], kinds[kind], from, from + count - 1u, -1, -1,
                                                                 gc_sim::SIM_FAULT_OP_WRITE);
        note("  with write %u..%u of '%s' %s", from, from + count - 1u, kFaultTarget[which % kFaultTargets][0] ? kFaultTarget[which % kFaultTargets] : "any",
             kind == 0 ? "failing" : kind == 1 ? "failing after it took effect" : "silently ignored");
        armedKind = kind;
        armedApi = which % kFaultTargets;
        return rule;
    }
    int armedKind = 0, armedApi = 0;

    // A driver update resets both GPUs, moves the curve a little and ends every
    // handle.  Now and then somebody uses the old process before it restarts.
    int driver_update(bool usedBefore, int shift) {
        note("driver update, curve %+d MHz%s", shift * 15, usedBefore ? ", used before the restart" : "");
        if (stats) ++stats->updates;
        ++driverRelease;
        char version[32] = {};
        std::snprintf(version, sizeof(version), "%u.00", 580u + driverRelease);
        host.world.upgrade_driver(0x000F1B58u + driverRelease * 0xC8u, version, shift * 15000, true);
        if (usedBefore) if (const int rc = do_apply(false)) return rc;
        (void)restart();
        return 0;
    }
    unsigned int driverRelease = 0;
    // A window that has not noticed the last change must not write.
    int outdated_editor() {
        const gc_u32 current = snapshot(nullptr).state.controlRevision;
        if (current < 2 || !find_selected()) return 0;
        if (stats) ++stats->outdated;
        host.expectedControlRevision = current - 1;
        const int writes[2] = {host.world.gpus[0].totalHardwareWrites, host.world.gpus[1].totalHardwareWrites};
        const ServiceResponse r = apply(request(), (in.next() & 1u) != 0);
        host.expectedControlRevision = 0;
        note("apply from an outdated window: status %u %s", (unsigned)r.status, r.message);
        if (r.status == SERVICE_STATUS_OK) return fail(22305, "a request built on an outdated state was applied");
        gc_sim::SimViolation v{};
        for (int i = 0; i < 2; ++i)
            if (!gc_sim::oracle_check_gpu_untouched(host.world.gpus[i], writes[i], "outdated window", v)) return fail(v.code, v.detail);
        return 0;
    }

    int do_apply(bool faulty) {
        if (!find_selected()) return 0;
        const DesiredSettings d = request();
        const bool rst = (in.next() & 1u) != 0 && d.applicationScope == DESIRED_SCOPE_LEGACY;
        note("apply to GPU %u: offset %d/%d excl %d mem %d/%d power %d/%d fan %d/%d/%d lock %d/%d@%u points %d scope %u reset %d", selected,
             (int)d.hasGpuOffset, d.gpuOffsetMHz, d.gpuOffsetExcludeLowCount, (int)d.hasMemOffset, d.memOffsetMHz, (int)d.hasPowerLimit,
             d.powerLimitPct, (int)d.hasFan, d.fanMode, d.fanPercent, (int)d.lockMode, d.lockCi, d.lockMHz,
             (int)std::count_if(d.hasCurvePoint, d.hasCurvePoint + VF_NUM_POINTS, [](auto set) { return set != 0; }),
             (unsigned)d.applicationScope, rst ? 1 : 0);
        const int rule = faulty ? arm_fault() : 0;
        gc_sim::VirtualGpuDevice &gpu = host.world.gpus[selected], &other = host.world.gpus[1u - selected];
        const int otherWrites = other.totalHardwareWrites;
        gpu.reset_overdrive();
        gpu.monitorOverdrive = true;
        const fuzz_model::Reported before = reported();
        // From one lock to the next not even the stock curve may run in between.  An
        // injected failure can hit the very limit that holds it down.
        const bool lockToLock = !faulty && before.active && before.intent.hasLock && d.hasLock && !limitIgnored[selected] &&
                                !lowPointsInDoubt[selected];
        gpu.safeTransitionCeilingMHz = lockToLock ? gc_sim::ref_transition_ceiling_mhz(gpu, d) : 0;
        if (lockToLock && stats) ++stats->ceilings;
        gc_sim::TransientPointCheck transient{};
        transient.begin(gpu);
        // What an earlier failed Apply left counts as well, until something succeeds.
        const bool doubted = lowPointsInDoubt[selected];
        const DesiredSettings failed = inDoubt[selected];
        const ServiceResponse r = apply(d, rst);
        gpu.monitorOverdrive = false;
        const bool fired = faulty && host.world.faultScheduler.rule_triggered(rule);
        note("  status %u, fault %s: %s", (unsigned)r.status, fired ? "happened" : "no", r.message);
        if (stats) {
            ++stats->applies;
            if (r.status != SERVICE_STATUS_OK) ++stats->refused;
            if (fired) { ++stats->faults; ++stats->kind[armedKind]; ++stats->api[armedApi]; }
        }
        host.world.faultScheduler.clear_rules();
        note_ignored_limit();
        if (r.status != SERVICE_STATUS_OK && fired) {
            lowPointsInDoubt[selected] = true;
            inDoubt[selected] = d;
        }
        if (r.status == SERVICE_STATUS_OK)
            admittedShort[selected] = fired && r.outcomeSeverity == SERVICE_OUTCOME_SEVERITY_WARNING;
        gc_sim::SimViolation v{};
        if (!gc_sim::oracle_check_gpu_untouched(other, otherWrites, "apply", v)) return fail(v.code, v.detail);
        if (r.status == SERVICE_STATUS_OK && !fired && r.outcomeSeverity == SERVICE_OUTCOME_SEVERITY_SUCCESS)
            if (const int rc = check_points(d)) return rc;
        const bool mayHaveTried = fired || doubted || r.status != SERVICE_STATUS_OK;
        // What was tried and undone also contains the settings owned before.
        DesiredSettings tried = d;
        if (mayHaveTried && before.active) {
            if (!tried.hasGpuOffset) { tried.hasGpuOffset = before.intent.hasGpuOffset; tried.gpuOffsetMHz = before.intent.gpuOffsetMHz; }
            for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
                if (!tried.hasCurvePoint[ci] && before.intent.hasCurvePoint[ci]) {
                    tried.hasCurvePoint[ci] = true;
                    tried.curvePointMHz[ci] = before.intent.curvePointMHz[ci];
                }
            if (!tried.hasLock && before.intent.hasLock) {
                tried.hasLock = true;
                tried.lockCi = before.intent.lockCi;
                tried.lockMHz = before.intent.lockMHz;
            }
        }
        if (doubted && failed.hasGpuOffset && (!tried.hasGpuOffset || tried.gpuOffsetMHz < failed.gpuOffsetMHz)) {
            tried.hasGpuOffset = true;
            tried.gpuOffsetMHz = failed.gpuOffsetMHz;
        }
        for (int ci = 0; doubted && ci < VF_NUM_POINTS; ++ci)
            if (failed.hasCurvePoint[ci] && (!tried.hasCurvePoint[ci] || tried.curvePointMHz[ci] < failed.curvePointMHz[ci])) {
                tried.hasCurvePoint[ci] = true;
                tried.curvePointMHz[ci] = failed.curvePointMHz[ci];
            }
        if (!transient.end(gpu, mayHaveTried ? &tried : nullptr, "wide", v)) return fail(v.code, v.detail);
        // A refusal that ended in the verified defaults had to run them; check() looks
        // at every other transition from one lock to the next.
        const fuzz_model::Reported after = reported();
        if (!after.active || !after.intent.hasLock || (after.notInForce & SERVICE_MUTATION_DOMAIN_LOCK)) gpu.reset_overdrive();
        return 0;
    }
    int do_reset(bool faulty) {
        if (!find_selected()) return 0;
        note("reset GPU %u", selected);
        if (faulty) (void)arm_fault();
        gc_sim::VirtualGpuDevice& other = host.world.gpus[1u - selected];
        const int otherWrites = other.totalHardwareWrites;
        gc_sim::VirtualGpuDevice& gpu = host.world.gpus[selected];
        gpu.reset_overdrive();
        gpu.monitorOverdrive = true;
        gpu.safeTransitionCeilingMHz = 0;
        gc_sim::TransientPointCheck transient{};
        transient.begin(gpu);
        const ServiceResponse r = reset();
        gpu.monitorOverdrive = false;
        note("  status %u: %s", (unsigned)r.status, r.message);
        host.world.faultScheduler.clear_rules();
        note_ignored_limit();
        if (r.status == SERVICE_STATUS_OK) lowPointsInDoubt[selected] = false;
        if (stats) ++stats->resets;
        gc_sim::SimViolation v{};
        if (!transient.end(host.world.gpus[selected], nullptr, "wide reset", v)) return fail(v.code, v.detail);
        if (!gc_sim::oracle_check_gpu_untouched(other, otherWrites, "reset", v)) return fail(v.code, v.detail);
        if (r.status == SERVICE_STATUS_OK && !limitIgnored[selected] && !gc_sim::ref_verify_reset_to_stock(host.world.gpus[selected], r.snapshot, "wide", v))
            return fail(v.code, v.detail);
        return 0;
    }
    int select(unsigned int wanted) {
        const ServiceResponse list = snapshot(nullptr);
        if (list.snapshot.adapterCount != 2) return 0;
        const int writes[2] = {host.world.gpus[0].totalHardwareWrites, host.world.gpus[1].totalHardwareWrites};
        const ServiceResponse r = snapshot(&list.snapshot.adapters[wanted]);
#if !defined(_WIN32)
        if (r.status == SERVICE_STATUS_OK) chosen = list.snapshot.adapters[wanted];
#endif
        note("select adapter %u: status %u %s", wanted, (unsigned)r.status, r.message);
        if (stats) ++stats->switches;
        gc_sim::SimViolation v{};
        for (int i = 0; i < 2; ++i)
            if (!gc_sim::oracle_check_gpu_untouched(host.world.gpus[i], writes[i], "select", v)) return fail(v.code, v.detail);
        return 0;
    }
    // The driver offers no way to read a clock limit back.  One it ignored without
    // an error can't be noticed, so until the next good write nothing is asked of it.
    bool limitIgnored[2] = {};
    // "97 of 99 points matched" is an honest answer when a write failed.  Without
    // an injected failure it stays a defect.
    bool admittedShort[2] = {}, lowPointsInDoubt[2] = {};
    DesiredSettings inDoubt[2] = {};
    void note_ignored_limit() {
        const auto& f = host.world.faultScheduler;
        bool wrote = false, ignored = false;
        for (int i = 0; i < f.traceCount; ++i) {
            const auto& e = f.trace[(f.traceHead + gc_sim::SimFaultScheduler::kTraceCapacity - 1 - i) % gc_sim::SimFaultScheduler::kTraceCapacity];
            if (e.seq <= traceSeen) break;
            if (!e.isWrite || !std::strstr(e.apiName, "GpuLockedClocks") || e.gpuIndex != (int)selected) continue;
            // Newest first: only the last write of the limit counts.
            if (!wrote) ignored = e.faultKind == gc_sim::SIM_FAULT_SILENT_NOOP;
            wrote = true;
        }
        if (wrote) limitIgnored[selected] = ignored;
        if (ignored) note("  the clock limit was silently ignored");
        traceSeen = f.globalSeq;
    }
    unsigned int traceSeen = 0;
    int step() {
        const uint8_t op = in.next() % 16u;
        if (op < 5u) return do_apply(false);
        if (op < 9u) return do_apply(true);
        if (op == 9u) return do_reset(false);
        if (op == 10u) return do_reset(true);
        if (op == 11u) return select(in.next() & 1u);
        if (op == 12u) {
            const int temp = 25 + in.next() % 50;
            note("suspend, wake at %d C", temp);
            if (stats) ++stats->suspends;
            suspend(temp);
            return 0;
        }
        if (op == 13u) {
            if (in.next() & 3u) {
                note("the service process dies and starts again");
                if (stats) ++stats->restarts;
                (void)restart();
            } else {
                const int temp = 20 + in.next() % 55;
                note("reboot at %d C", temp);
                if (stats) ++stats->reboots;
                reboot(temp);
            }
            return 0;
        }
        if (op == 14u) {
            const int watts = 40 + in.next() % 190, ambient = 15 + in.next() % 20;
            note("load %d W, room %d C", watts, ambient);
            for (unsigned int i = 0; i < 2; ++i) {
                host.world.gpus[i].set_workload(watts, watts > 100 ? 90 : 10, 50);
                host.world.gpus[i].ambientTempMilliC = ambient * 1000;
            }
            return 0;
        }
        const uint8_t what = in.next();
        if (what >= 224u) return outdated_editor();
        if (what >= 192u) return driver_update((what & 1u) != 0, (int)((what >> 1) % 3u) - 1);
        if (what >= 160u) { other_user(); return 0; }
        const unsigned long long ms = 1000ull * (1u + what % 20u);
        note("%llu ms pass", ms);
        host.step_time(ms);
        return 0;
    }
    int check() {
        if (!find_selected()) return 0;
        fuzz_model::Unverified anything{};
        anything.restarted();  // doubting is always allowed, claiming is not
        gc_sim::RefDomainState none{};
        none.uncertain = true;
        // Known limit: what a failed Apply left on idle low points belongs to
        // nobody; the next Reset clears it.
        none.floorLeftAlone = lowPointsInDoubt[selected];
        char why[256] = {};
        fuzz_model::Reported r = reported();
        if (limitIgnored[selected]) r.notInForce |= SERVICE_MUTATION_DOMAIN_LOCK;
        if (admittedShort[selected]) r.notInForce |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE;
        if (const int rc = fuzz_model::check_reported_state(host.world.gpus[selected], none, anything, r, why, sizeof(why)))
            return fail(rc, why);
        gc_sim::SimViolation v{};
        for (unsigned int i = 0; i < 2; ++i)
            if (!host.verify_oracles(i, 92, "wide", v)) return fail(v.code, v.detail);
        return 0;
    }
    // Whatever happened: without faults, a Reset of each GPU ends it.
    int finish() {
        host.world.faultScheduler.clear_rules();
#if defined(_WIN32)
        user = win_sim::SimServiceHost::kSlotAdminA;
#endif
        note("the end: reset both");
        for (int round = 0; round < 2; ++round)
            for (unsigned int i = 0; i < 2; ++i) {
                const ServiceResponse list = snapshot(nullptr);
                if (list.snapshot.adapterCount != 2) return fail(22301, "a GPU is missing at the end");
                (void)snapshot(&list.snapshot.adapters[i]);
                if (!find_selected()) return fail(22302, "no GPU is selected at the end");
                const ServiceResponse r = reset();
                note("  reset GPU %u: status %u %s", selected, (unsigned)r.status, r.message);
                if (round == 0) continue;  // the first round may only free the other one
                if (r.status != SERVICE_STATUS_OK) return fail(22303, r.message);
                gc_sim::SimViolation v{};
                if (!gc_sim::ref_verify_reset_to_stock(host.world.gpus[selected], r.snapshot, "wide end", v)) return fail(v.code, v.detail);
            }
        for (unsigned int i = 0; i < 2; ++i)
            if (!host.world.gpus[i].all_fans_auto()) return fail(22304, "a fan is still under manual control after both were reset");
        return 0;
    }
};

// The shortest input that still fails the same way.  `fails` runs one candidate.
template <class Fails>
static std::vector<uint8_t> shrink_input(std::vector<uint8_t> input, Fails fails, int budget = 600) {
    for (bool smaller = true; smaller;) {
        smaller = false;
        for (size_t chunk = input.size() / 2 ? input.size() / 2 : 1; chunk; chunk /= 2)
            for (size_t at = 0; at + chunk <= input.size();) {
                if (budget-- <= 0) return input;
                std::vector<uint8_t> candidate(input);
                candidate.erase(candidate.begin() + (long)at, candidate.begin() + (long)(at + chunk));
                if (fails(candidate)) { input = candidate; smaller = true; }
                else at += chunk;
            }
        for (size_t at = 0; at < input.size(); ++at) {
            if (!input[at]) continue;
            if (budget-- <= 0) return input;
            std::vector<uint8_t> candidate(input);
            candidate[at] = 0;
            if (fails(candidate)) { input = candidate; smaller = true; }
        }
    }
    return input;
}

// What the shrinker itself has to be able to do.
static bool shrinker_works() {
    std::vector<uint8_t> input;
    for (int i = 0; i < 64; ++i) input.push_back((uint8_t)(i * 7 + 3));
    input[20] = 201; input[45] = 77;
    const auto fails = [](const std::vector<uint8_t>& c) {
        size_t at = 0;
        while (at < c.size() && c[at] != 201) ++at;
        while (at < c.size() && c[at] != 77) ++at;
        return at < c.size();
    };
    const std::vector<uint8_t> small = shrink_input(input, fails);
    return small.size() == 2 && small[0] == 201 && small[1] == 77;
}

// Output of the many runs a shrink needs is of no use to anybody.
class QuietStderr {
public:
#if defined(_WIN32)
    QuietStderr() : saved(_dup(2)) { std::fflush(stderr); const int nul = _open("NUL", 1); if (nul >= 0) { _dup2(nul, 2); _close(nul); } }
    ~QuietStderr() { std::fflush(stderr); if (saved >= 0) { _dup2(saved, 2); _close(saved); } }
#else
    QuietStderr() : saved(dup(2)) { std::fflush(stderr); const int nul = open("/dev/null", 1); if (nul >= 0) { dup2(nul, 2); close(nul); } }
    ~QuietStderr() { std::fflush(stderr); if (saved >= 0) { dup2(saved, 2); close(saved); } }
#endif
private:
    int saved;
};

template <class Run>
static void report_shrunk(const char* label, const uint8_t* data, size_t size, int rc, Run run) {
    std::vector<uint8_t> small;
    {
        QuietStderr quiet;
        small = shrink_input(std::vector<uint8_t>(data, data + size),
                             [&](const std::vector<uint8_t>& c) { return run(c.data(), c.size()) == rc; });
    }
    std::fprintf(stderr, "shortest input that still fails with rc=%d (%zu of %zu bytes):\n", rc, small.size(), size);
    dump_bytes_c_array(label, small.data(), small.size());
    (void)run(small.data(), small.size());
}
