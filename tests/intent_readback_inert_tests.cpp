// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Configured-intent versus hardware readback for inert requests, assertion
// codes 14510-14529.
//
// A saved profile always carries the mandatory power_limit_pct and fan_mode
// keys. On a notebook whose driver exposes no power target and no fan, those
// keys at their defaults (board-default power, Auto fan) ask for nothing the
// board could hold differently; Apply and every mutation gate treat them as
// inert (service_inert_request_domains.h). compare_intent_to_readback() did
// not, so after every clean apply of such a profile the Linux TUI header said
// "READBACK PARTIAL". The fixture follows a Pascal notebook self-test:
// available domains 0x37 (reset, GPU offset, memory offset, VF curve, clock
// lock), with power, fan and the advanced clocks refused by the driver.

#include "gpu_core.h"
#include "service_protocol.h"
#include "intent_readback_status.h"
#include "linux_tui_layout.h"

#include <string.h>
#include <string>

namespace {

constexpr int kPoints = 30;
constexpr int kKnee = 15;
constexpr unsigned int kKneeMHz = 975;

constexpr gc_u32 kNotebookAvailable =
    SERVICE_MUTATION_DOMAIN_RESET_BASELINE |
    SERVICE_MUTATION_DOMAIN_GPU_OFFSET |
    SERVICE_MUTATION_DOMAIN_MEM_OFFSET |
    SERVICE_MUTATION_DOMAIN_VF_CURVE |
    SERVICE_MUTATION_DOMAIN_LOCK;
constexpr gc_u32 kVfLock =
    SERVICE_MUTATION_DOMAIN_VF_CURVE | SERVICE_MUTATION_DOMAIN_LOCK;
constexpr gc_u32 kPowerFan =
    SERVICE_MUTATION_DOMAIN_POWER | SERVICE_MUTATION_DOMAIN_FAN;

gc_u32 notebook_capabilities(gc_u32 fanCapability) {
    GpuCapabilityProbe probe = {};
    const gc_u32 available[] = {
        SERVICE_MUTATION_DOMAIN_RESET_BASELINE, SERVICE_MUTATION_DOMAIN_GPU_OFFSET,
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, SERVICE_MUTATION_DOMAIN_VF_CURVE,
        SERVICE_MUTATION_DOMAIN_LOCK,
    };
    for (gc_u32 mask : available)
        gpu_capability_set(&probe, mask, GPU_DOMAIN_CAP_AVAILABLE);
    const gc_u32 refused[] = {
        SERVICE_MUTATION_DOMAIN_POWER, SERVICE_MUTATION_DOMAIN_XBAR,
        SERVICE_MUTATION_DOMAIN_SYS_CLK, SERVICE_MUTATION_DOMAIN_VIDEO_CLK,
    };
    for (gc_u32 mask : refused)
        gpu_capability_set(&probe, mask, GPU_DOMAIN_CAP_REFUSED);
    gpu_capability_set(&probe, SERVICE_MUTATION_DOMAIN_FAN, fanCapability);
    return gpu_capability_pack_domains(&probe);
}

// A flattened saved profile, applied cleanly: every flat-tail point sits at
// the knee frequency and the memory offset reads back as written.
ServiceResponse notebook_profile_response() {
    ServiceResponse r = {};
    r.magic = SERVICE_PROTOCOL_MAGIC;
    r.version = SERVICE_PROTOCOL_VERSION;
    r.status = SERVICE_STATUS_OK;
    r.state.gpuPhase = SERVICE_GPU_PHASE_READY;
    r.state.activeDesiredValid = 1;
    r.snapshot.initialized = 1;
    r.snapshot.loaded = 1;
    r.snapshot.health.vfSnapshotFresh = 1;
    r.snapshot.health.availableMutationDomains = kNotebookAvailable;
    r.snapshot.health.capabilityDomainsPacked =
        notebook_capabilities(GPU_DOMAIN_CAP_REFUSED);
    r.snapshot.gpuTemperatureValid = 1;
    r.snapshot.gpuTemperatureC = 52;
    r.snapshot.fanCount = 0;
    r.snapshot.fanSupported = 0;
    r.snapshot.powerLimitDefaultmW = 0;
    r.snapshot.powerLimitCurrentmW = 0;
    for (int i = 0; i < kPoints; ++i) {
        const unsigned int base = 400u + (unsigned int)i * 40u;
        const unsigned int live = i >= kKnee ? kKneeMHz : base;
        r.snapshot.curve[i].volt_uV = 450000u + (unsigned int)i * 10000u;
        r.snapshot.curve[i].freq_kHz = live * 1000u;
        r.snapshot.freqOffsets[i] = ((int)live - (int)base) * 1000;
    }
    r.snapshot.numPopulated = kPoints;

    r.controlState.valid = 1;
    r.controlState.hasMemOffset = 1;
    r.controlState.memOffsetReadbackValid = 1;
    r.controlState.memOffsetMHz = 0;
    // Mirrors the daemon: the domain is "has" because the intent owns it, but
    // nothing could be read back on this board.
    r.controlState.hasPowerLimit = 1;
    r.controlState.powerLimitReadbackValid = 0;
    r.controlState.powerLimitPct = 100;
    r.controlState.hasFan = 1;
    r.controlState.fanPolicyReadbackValid = 0;

    DesiredSettings& d = r.desired;
    d.hasLock = 1;
    d.lockMode = LOCK_MODE_FLATTEN;
    d.lockCi = kKnee;
    d.lockMHz = kKneeMHz;
    d.lockTracksAnchor = 1;
    d.hasMemOffset = 1;
    d.memOffsetMHz = 0;
    d.hasPowerLimit = 1;
    d.powerLimitPct = 100;
    d.hasFan = 1;
    d.fanMode = FAN_MODE_AUTO;
    d.fanAuto = 1;
    return r;
}

bool row_contains(const TuiLayout& layout, int y, const char* needle) {
    std::string row;
    for (int x = 1; x <= layout.width; ++x)
        row += layout.cells[(size_t)(y - 1) * layout.width + (x - 1)].glyph;
    return row.find(needle) != std::string::npos;
}

}  // namespace

int run_intent_readback_inert_tests() {
    // The reported case: board-default power and Auto fan on a board with
    // neither surface are satisfied, so a clean apply reads as a full match.
    {
        ServiceResponse r = notebook_profile_response();
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if ((s.requestedDomains & kPowerFan) != kPowerFan) return 14510;
        if (s.inertDomains != kPowerFan || s.unavailableDomains != 0 ||
            s.divergedDomains != 0) return 14511;
        if (s.checkedDomains !=
                (kVfLock | SERVICE_MUTATION_DOMAIN_MEM_OFFSET) ||
            !intent_readback_matches(&s)) return 14512;
    }

    // Any power target other than the board default is a real request the
    // board cannot hold: still unavailable, never a fabricated match.
    {
        ServiceResponse r = notebook_profile_response();
        r.desired.powerLimitPct = 80;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if (s.inertDomains != SERVICE_MUTATION_DOMAIN_FAN ||
            s.unavailableDomains != SERVICE_MUTATION_DOMAIN_POWER ||
            intent_readback_matches(&s)) return 14513;
    }

    // Fixed fan on a fanless GPU is not inert (Apply refuses it).
    {
        ServiceResponse r = notebook_profile_response();
        r.desired.fanMode = FAN_MODE_FIXED;
        r.desired.fanAuto = 0;
        r.desired.fanPercent = 60;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if (s.inertDomains != SERVICE_MUTATION_DOMAIN_POWER ||
            s.unavailableDomains != SERVICE_MUTATION_DOMAIN_FAN ||
            intent_readback_matches(&s)) return 14514;
    }

    // "No fan" needs positive evidence: an unprobed fan domain keeps the
    // ordinary unavailable result even for Auto.
    {
        ServiceResponse r = notebook_profile_response();
        r.snapshot.health.capabilityDomainsPacked =
            notebook_capabilities(GPU_DOMAIN_CAP_UNPROBED);
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if ((s.inertDomains & SERVICE_MUTATION_DOMAIN_FAN) ||
            (s.unavailableDomains & SERVICE_MUTATION_DOMAIN_FAN) == 0)
            return 14515;
    }

    // On a board WITH a power surface the board-default request is compared
    // as before, so an external power change is never hidden as inert.
    {
        ServiceResponse r = notebook_profile_response();
        r.snapshot.health.availableMutationDomains |=
            SERVICE_MUTATION_DOMAIN_POWER;
        r.snapshot.powerLimitDefaultmW = 80000;
        r.snapshot.powerLimitCurrentmW = 72000;
        r.controlState.powerLimitReadbackValid = 1;
        r.controlState.powerLimitPct = 90;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if ((s.inertDomains & SERVICE_MUTATION_DOMAIN_POWER) ||
            s.divergedDomains != SERVICE_MUTATION_DOMAIN_POWER) return 14516;
    }

    // A genuinely stale VF snapshot is still partial: the inert rule must not
    // hide a real readback gap in another domain.
    {
        ServiceResponse r = notebook_profile_response();
        r.snapshot.health.vfSnapshotFresh = 0;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if (s.unavailableDomains != kVfLock || s.inertDomains != kPowerFan ||
            intent_readback_matches(&s)) return 14517;
    }

    // Domain names follow the self-test's vocabulary and stay terminated.
    {
        char names[64] = {};
        if (intent_readback_domain_list(kPowerFan, names, sizeof(names)) != 2 ||
            strcmp(names, "power-limit,fan") != 0) return 14518;
        if (intent_readback_domain_list(0, names, sizeof(names)) != 0 ||
            names[0] != 0) return 14519;
        char tiny[8];
        memset(tiny, 'x', sizeof(tiny));
        intent_readback_domain_list(kVfLock, tiny, sizeof(tiny));
        if (tiny[sizeof(tiny) - 1] != 0 || strlen(tiny) >= sizeof(tiny))
            return 14520;
    }

    // The header banner names the domains when they fit and falls back to
    // the bare label rather than a cut-off name.
    {
        char banner[160] = {};
        tui_readback_banner(banner, sizeof(banner),
            "● DAEMON READY • READBACK PARTIAL", kVfLock, 80);
        if (strcmp(banner,
                "● DAEMON READY • READBACK PARTIAL: vf-curve,clock-lock ") != 0)
            return 14521;
        tui_readback_banner(banner, sizeof(banner),
            "● DAEMON READY • READBACK PARTIAL", kVfLock, 40);
        if (strcmp(banner, "● DAEMON READY • READBACK PARTIAL ") != 0)
            return 14522;
    }

    // End to end through the layout: the notebook profile shows a plain ready
    // header, while a real gap is named on the header row.
    {
        ServiceResponse r = notebook_profile_response();
        TuiViewModel vm = {};
        vm.desired = &r.desired;
        vm.service = &r;
        vm.currentSlot = 1;
        vm.tab = TUI_TAB_VF;
        vm.selectedPoint = kKnee;
        vm.serviceOnline = true;
        vm.selectedGpu = "0000:01:00.0 NVIDIA GeForce GTX 1060";
        vm.gpuCount = 1;
        vm.status = "test";
        vm.intentReadback = compare_intent_to_readback(&r);
        TuiLayout layout;
        build_tui_layout(vm, 160, 48, &layout);
        if (!row_contains(layout, 1, "DAEMON READY") ||
            row_contains(layout, 1, "PARTIAL") ||
            !row_contains(layout, 3, "INTENT MATCHES HW")) return 14523;
        r.snapshot.health.vfSnapshotFresh = 0;
        vm.intentReadback = compare_intent_to_readback(&r);
        build_tui_layout(vm, 160, 48, &layout);
        if (!row_contains(layout, 1, "READBACK PARTIAL: vf-curve,clock-lock"))
            return 14524;
    }

    // A board that refuses power WRITES can still report its limit.  When the
    // readback is there it is compared first, so another tool lowering the
    // limit shows as overridden instead of being absorbed as inert.
    {
        ServiceResponse r = notebook_profile_response();
        r.snapshot.powerLimitDefaultmW = 80000;
        r.snapshot.powerLimitCurrentmW = 68000;
        r.controlState.powerLimitReadbackValid = 1;
        r.controlState.powerLimitPct = 85;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if ((s.inertDomains & SERVICE_MUTATION_DOMAIN_POWER) ||
            s.divergedDomains != SERVICE_MUTATION_DOMAIN_POWER ||
            (s.checkedDomains & SERVICE_MUTATION_DOMAIN_POWER) == 0 ||
            intent_readback_matches(&s)) return 14525;
        // The same readable board at its default is a checked match.
        r.snapshot.powerLimitCurrentmW = 80000;
        r.controlState.powerLimitPct = 100;
        s = compare_intent_to_readback(&r);
        if ((s.inertDomains & SERVICE_MUTATION_DOMAIN_POWER) ||
            (s.checkedDomains & SERVICE_MUTATION_DOMAIN_POWER) == 0 ||
            s.divergedDomains != 0 || !intent_readback_matches(&s)) return 14526;
    }

    // Fans reported but control refused: Auto is NOT inert (a fan exists), so
    // a manual policy another controller set is still an override.
    {
        ServiceResponse r = notebook_profile_response();
        r.snapshot.fanSupported = 1;
        r.snapshot.fanCount = 1;
        r.snapshot.fanPolicy[0] = NVML_FAN_POLICY_MANUAL;
        r.controlState.fanPolicyReadbackValid = 1;
        IntentReadbackStatus s = compare_intent_to_readback(&r);
        if ((s.inertDomains & SERVICE_MUTATION_DOMAIN_FAN) ||
            (s.divergedDomains & SERVICE_MUTATION_DOMAIN_FAN) == 0) return 14527;
    }
    return 0;
}
