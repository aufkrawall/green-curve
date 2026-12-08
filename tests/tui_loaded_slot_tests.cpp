// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Linux TUI's loaded-slot verdict and unsaved-draft baseline, assertion
// codes 14710-14739 (source/linux_tui_draft_origin.h).
//
// Reported on a Pascal notebook: switching from slot 2 to another slot and
// back said the staged values differ from the GPU and enabled Apply, although
// slot 2 was what the GPU ran; and every quick switch after loading a slot
// asked to discard unsaved edits nobody had made.  The fixture replays the
// real chain with the production policies: the TUI's replacement preparation
// of a loaded slot, the daemon's legacy-scope upgrade, intent merge and scoped
// ownership plan, then the TUI's projection of the accepted intent.

#include "gpu_core.h"
#include "service_protocol.h"
#include "service_scoped_apply_policy.h"
#include "linux_tui_internal.h"
#include "linux_tui_draft_origin.h"
#include "linux_debug_log.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace tui_loaded_slot_fixture {
static void linux_debug_logf(const char*, ...) {}
#include "linux_tui_profile_load.h"

constexpr int kPoints = 30;
constexpr int kKnee = 15;
constexpr unsigned int kKneeMHz = 975;

constexpr gc_u32 kNotebookAvailable =
    SERVICE_MUTATION_DOMAIN_RESET_BASELINE | SERVICE_MUTATION_DOMAIN_GPU_OFFSET |
    SERVICE_MUTATION_DOMAIN_MEM_OFFSET | SERVICE_MUTATION_DOMAIN_VF_CURVE |
    SERVICE_MUTATION_DOMAIN_LOCK;

static gc_u32 capabilities(bool notebook) {
    GpuCapabilityProbe probe = {};
    const gc_u32 always[] = {
        SERVICE_MUTATION_DOMAIN_RESET_BASELINE, SERVICE_MUTATION_DOMAIN_GPU_OFFSET,
        SERVICE_MUTATION_DOMAIN_MEM_OFFSET, SERVICE_MUTATION_DOMAIN_VF_CURVE,
        SERVICE_MUTATION_DOMAIN_LOCK,
    };
    for (gc_u32 mask : always) gpu_capability_set(&probe, mask, GPU_DOMAIN_CAP_AVAILABLE);
    const gc_u32 board[] = {
        SERVICE_MUTATION_DOMAIN_POWER, SERVICE_MUTATION_DOMAIN_FAN,
        SERVICE_MUTATION_DOMAIN_XBAR, SERVICE_MUTATION_DOMAIN_SYS_CLK,
        SERVICE_MUTATION_DOMAIN_VIDEO_CLK,
    };
    for (gc_u32 mask : board)
        gpu_capability_set(&probe, mask, notebook ? GPU_DOMAIN_CAP_REFUSED : GPU_DOMAIN_CAP_AVAILABLE);
    return gpu_capability_pack_domains(&probe);
}

// The notebook's published state: power, fan and advanced clocks refused,
// no fan reported.  `notebook == false` is a desktop board with every domain.
static void build_response(ServiceResponse* r, bool notebook) {
    std::memset(r, 0, sizeof(*r));
    r->magic = SERVICE_PROTOCOL_MAGIC;
    r->version = SERVICE_PROTOCOL_VERSION;
    r->status = SERVICE_STATUS_OK;
    r->state.gpuPhase = SERVICE_GPU_PHASE_READY;
    r->snapshot.initialized = 1;
    r->snapshot.loaded = 1;
    r->snapshot.health.vfSnapshotFresh = 1;
    r->snapshot.health.availableMutationDomains =
        notebook ? kNotebookAvailable : (gc_u32)SERVICE_MUTATION_DOMAIN_ALL;
    r->snapshot.health.capabilityDomainsPacked = capabilities(notebook);
    r->snapshot.fanCount = notebook ? 0 : 2;
    for (int i = 0; i < kPoints; ++i) {
        const unsigned int base = 400u + (unsigned int)i * 40u;
        r->snapshot.curve[i].volt_uV = 450000u + (unsigned int)i * 10000u;
        r->snapshot.curve[i].freq_kHz = base * 1000u;
    }
    r->snapshot.numPopulated = kPoints;
}

// A legacy FLATTEN slot as the TUI loads it: every saved slot carries the
// mandatory power and fan keys, here at board default and Auto.
static void legacy_flatten_slot(DesiredSettings* d, int knee, unsigned int kneeMHz) {
    initialize_desired_settings_defaults(d);
    d->applicationScope = DESIRED_SCOPE_LEGACY;
    d->hasLock = 1;
    d->lockMode = LOCK_MODE_FLATTEN;
    d->lockCi = knee;
    d->lockMHz = kneeMHz;
    d->lockTracksAnchor = 1;
    d->hasMemOffset = 1;
    d->memOffsetMHz = 250;
    d->hasPowerLimit = 1;
    d->powerLimitPct = 100;
    d->hasFan = 1;
    d->fanMode = FAN_MODE_AUTO;
    d->fanAuto = 1;
    normalize_desired_settings_for_ui(d);
}

// Apply of a loaded slot, TUI side then daemon side, as production runs it
// (linux_tui_prepare_apply_request(), daemon_prepare_apply_ownership()).
// The hardware write itself does not touch the committed intent.
static bool apply_loaded_slot(const DesiredSettings& slot, const DesiredSettings* previous,
                              ServiceResponse* r, char* why, size_t whySize) {
    DesiredSettings request = slot;
    desired_prepare_replacement_request(&request);
    (void)service_upgrade_legacy_scalar_scope(previous, &request);
    DesiredSettings owned = service_merge_desired_after_mutation(previous, &request);
    if (request.applicationScope != DESIRED_SCOPE_LEGACY) {
        const VfFloorTopology floor =
            vf_floor_topology_compute(r->snapshot.curve, r->snapshot.freqOffsets, VF_NUM_POINTS);
        ServiceScopedApplyPlan plan{};
        if (!service_build_scoped_apply_plan(previous, request, r->snapshot.curve, floor,
                false, &plan, why, whySize, true)) return false;
        owned = plan.owned;
    }
    r->desired = owned;
    r->state.activeDesiredValid = service_scoped_has_owned_intent(owned) ? 1 : 0;
    return true;
}

// What the TUI holds as accepted intent (desired_from_live_response()).
static DesiredSettings accepted_from(const ServiceResponse& r) {
    DesiredSettings accepted = r.desired;
    normalize_desired_settings_for_ui(&accepted);
    service_project_desired_to_available_domains(&accepted,
        r.snapshot.health.availableMutationDomains);
    return accepted;
}

static int loaded_slot_verdict() {
    auto r = std::make_unique<ServiceResponse>();
    auto slot2 = std::make_unique<DesiredSettings>();
    auto slot3 = std::make_unique<DesiredSettings>();
    legacy_flatten_slot(slot2.get(), kKnee, kKneeMHz);
    legacy_flatten_slot(slot3.get(), kKnee - 1, kKneeMHz - 40);
    char why[256] = {}, detail[256] = {};

    build_response(r.get(), true);
    if (!apply_loaded_slot(*slot2, nullptr, r.get(), why, sizeof(why))) {
        std::fprintf(stderr, "14710 apply: %s\n", why);
        return 14710;
    }
    const DesiredSettings accepted = accepted_from(*r);
    // The reported symptom: the field compare can never say "running".
    if (desired_settings_equal(slot2.get(), &accepted)) return 14711;
    if (!tui_loaded_slot_matches_active(*slot2, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14712 slot 2 should run: %s\n", detail);
        return 14712;
    }
    bool runs = false;
    if (tui_draft_dirty(*slot2, accepted, true, true, *r, &runs, detail, sizeof(detail)) || !runs)
        return 14713;
    // Another slot is a real difference, named in the detail.
    if (tui_loaded_slot_matches_active(*slot3, *r, detail, sizeof(detail)) ||
        !std::strstr(detail, "lock differs")) {
        std::fprintf(stderr, "14714 detail: %s\n", detail);
        return 14714;
    }
    if (!tui_draft_dirty(*slot3, accepted, true, true, *r, &runs, detail, sizeof(detail)) || runs)
        return 14715;
    // Only a loaded slot asks the matcher; a hand-made draft, or an offline
    // daemon, keeps the exact field compare.
    if (!tui_draft_dirty(*slot2, accepted, false, true, *r, &runs, detail, sizeof(detail)) ||
        !tui_draft_dirty(*slot2, accepted, true, false, *r, &runs, detail, sizeof(detail)))
        return 14716;
    // Reapplying over the slot's own intent (the daemon now has a previous
    // record) still leaves a match.
    const DesiredSettings previous = r->desired;
    if (!apply_loaded_slot(*slot2, &previous, r.get(), why, sizeof(why)) ||
        !tui_loaded_slot_matches_active(*slot2, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14717 reapply: %s / %s\n", why, detail);
        return 14717;
    }
    // A power limit this board cannot set is a real request, not an inert one:
    // the slot does not read as running.
    auto capped = std::make_unique<DesiredSettings>(*slot2);
    capped->powerLimitPct = 80;
    if (tui_loaded_slot_matches_active(*capped, *r, detail, sizeof(detail)) ||
        !std::strstr(detail, "power")) {
        std::fprintf(stderr, "14718 detail: %s\n", detail);
        return 14718;
    }
    // No intent reported: never "running".
    r->state.activeDesiredValid = 0;
    if (tui_loaded_slot_matches_active(*slot2, *r, detail, sizeof(detail))) return 14719;
    return 0;
}

static int desktop_verdict() {
    auto r = std::make_unique<ServiceResponse>();
    auto slot = std::make_unique<DesiredSettings>();
    legacy_flatten_slot(slot.get(), kKnee, kKneeMHz);
    char why[256] = {}, detail[256] = {};
    build_response(r.get(), false);
    if (!apply_loaded_slot(*slot, nullptr, r.get(), why, sizeof(why)) ||
        !tui_loaded_slot_matches_active(*slot, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14720 desktop: %s / %s\n", why, detail);
        return 14720;
    }
    // On a board with a fan, a Fixed fan in the slot is a difference.
    auto fixed = std::make_unique<DesiredSettings>(*slot);
    fixed->fanMode = FAN_MODE_FIXED;
    fixed->fanAuto = 0;
    fixed->fanPercent = 60;
    if (tui_loaded_slot_matches_active(*fixed, *r, detail, sizeof(detail)) ||
        !std::strstr(detail, "fan")) {
        std::fprintf(stderr, "14721 detail: %s\n", detail);
        return 14721;
    }
    return 0;
}

// The two rewrites a field compare cannot see through.
static int scope_and_inert_cases() {
    auto r = std::make_unique<ServiceResponse>();
    auto slot = std::make_unique<DesiredSettings>();
    legacy_flatten_slot(slot.get(), kKnee, kKneeMHz);
    char why[256] = {}, detail[256] = {};
    // An earlier exact-memory intent makes the daemon upgrade the legacy
    // request to an explicit replacement scope.
    auto previous = std::make_unique<DesiredSettings>();
    previous->applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    if (!desired_memory_set_precise(previous.get(), 100000000LL, CLOCK_OFFSET_SURFACE_GLOBAL))
        return 14722;
    build_response(r.get(), true);
    if (!apply_loaded_slot(*slot, previous.get(), r.get(), why, sizeof(why)) ||
        r->desired.applicationScope == DESIRED_SCOPE_LEGACY) {
        std::fprintf(stderr, "14722 upgrade: %s scope=%u\n", why, (unsigned)r->desired.applicationScope);
        return 14722;
    }
    // Even with both sides projected alike the fields differ (the scope), so
    // only the intent matcher can say the slot runs.
    auto profileSide = std::make_unique<DesiredSettings>(*slot);
    auto activeSide = std::make_unique<DesiredSettings>(r->desired);
    normalize_desired_settings_for_ui(activeSide.get());
    tui_project_inert_domains(profileSide.get(), r->snapshot);
    tui_project_inert_domains(activeSide.get(), r->snapshot);
    if (desired_settings_equal(profileSide.get(), activeSide.get())) return 14732;
    const DesiredSettings accepted = accepted_from(*r);
    if (desired_settings_equal(slot.get(), &accepted) ||
        !tui_loaded_slot_matches_active(*slot, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14723 upgraded scope: %s\n", detail);
        return 14723;
    }
    // A scoped slot that omits power and fan, against an intent holding the
    // board-default power and Auto fan this notebook cannot change: both ask
    // for nothing here, so the slot runs.  On a desktop they are real claims.
    build_response(r.get(), true);
    if (!apply_loaded_slot(*slot, nullptr, r.get(), why, sizeof(why))) return 14724;
    auto scoped = std::make_unique<DesiredSettings>(*slot);
    scoped->applicationScope = DESIRED_SCOPE_UPDATE_INCLUDED;
    scoped->hasPowerLimit = 0;
    scoped->hasFan = 0;
    if (!r->desired.hasPowerLimit || !r->desired.hasFan ||
        !tui_loaded_slot_matches_active(*scoped, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14724 inert notebook: %s\n", detail);
        return 14724;
    }
    build_response(r.get(), false);
    if (!apply_loaded_slot(*slot, nullptr, r.get(), why, sizeof(why)) ||
        tui_loaded_slot_matches_active(*scoped, *r, detail, sizeof(detail))) {
        std::fprintf(stderr, "14731 desktop claims: %s\n", detail);
        return 14731;
    }
    return 0;
}

static int unsaved_baseline() {
    auto desired = std::make_unique<DesiredSettings>();
    legacy_flatten_slot(desired.get(), kKnee, kKneeMHz);
    auto origin = std::make_unique<TuiSlotRecord>();
    // No slot record: the old rule (differs from the accepted intent).
    if (tui_draft_has_unsaved_edits(*desired, *origin, false, false) ||
        !tui_draft_has_unsaved_edits(*desired, *origin, true, false)) return 14725;
    // A loaded slot that is not running is still saved.
    tui_slot_record_note(origin.get(), 3, *desired);
    if (tui_draft_has_unsaved_edits(*desired, *origin, true, false)) return 14726;
    // An edit, or an open field, is unsaved.
    desired->memOffsetMHz += 50;
    if (!tui_draft_has_unsaved_edits(*desired, *origin, false, false)) return 14727;
    desired->memOffsetMHz -= 50;
    if (!tui_draft_has_unsaved_edits(*desired, *origin, false, true)) return 14728;
    // Another slot rewritten: the record stands.  Its own slot rewritten or
    // cleared: the editor's copy may be the only one, back to the old rule.
    if (tui_slot_record_slot_rewritten(origin.get(), 4) || !origin->valid) return 14729;
    if (!tui_slot_record_slot_rewritten(origin.get(), 3) || origin->valid ||
        !tui_draft_has_unsaved_edits(*desired, *origin, true, false)) return 14730;
    // 14731: unsorted fan curve points in a loaded slot draft still match the
    // daemon's normalized active intent (symmetric UI normalization).
    {
        auto resp = std::make_unique<ServiceResponse>();
        build_response(resp.get(), false);
        auto curveSlot = std::make_unique<DesiredSettings>();
        legacy_flatten_slot(curveSlot.get(), kKnee, kKneeMHz);
        curveSlot->fanMode = FAN_MODE_CURVE;
        curveSlot->fanAuto = 0;
        curveSlot->fanCurve.points[0] = {1, 40, 35};
        curveSlot->fanCurve.points[1] = {1, 70, 80};
        for (int i = 2; i < FAN_CURVE_MAX_POINTS; ++i) curveSlot->fanCurve.points[i].enabled = 0;
        fan_curve_normalize(&curveSlot->fanCurve);
        char why[192] = {};
        if (!apply_loaded_slot(*curveSlot, nullptr, resp.get(), why, sizeof(why))) return 14731;
        auto unsortedDraft = std::make_unique<DesiredSettings>(*curveSlot);
        unsortedDraft->fanCurve.points[0] = {1, 70, 80};
        unsortedDraft->fanCurve.points[1] = {1, 40, 35};
        char detail[192] = {};
        if (!tui_loaded_slot_matches_active(*unsortedDraft, *resp, detail, sizeof(detail)))
            return 14731;
    }
    return 0;
}

// The quick-switch flow through the real load helpers: load a slot the GPU
// does not run (dirty), switch on without editing (no question), edit, and
// switch again (the question).
static int quick_switch_flow() {
    auto state = std::make_unique<TuiState>(); auto& s = *state;
    auto slot = std::make_unique<DesiredSettings>();
    legacy_flatten_slot(slot.get(), kKnee, kKneeMHz);
    s.currentSlot = 2;
    int reads = 0, binds = 0;
    const auto read = [&](int target, DesiredSettings& out, char*, size_t) {
        ++reads;
        out = *slot;
        out.memOffsetMHz = 100 * target;  // every slot differs from the GPU
        return true;
    };
    // The production bind: dirty against an accepted intent nothing matches.
    const auto bind = [&](TuiState& draft) { ++binds; draft.dirty = true; };
    tui_request_profile_load_slot(s, 3, read, bind);
    if (s.profileLoadPending || s.currentSlot != 3 || binds != 1 || !s.dirty ||
        !s.slotRecord.valid || s.slotRecord.slot != 3) return 14735;
    tui_request_profile_load_slot(s, 4, read, bind);
    if (s.profileLoadPending || s.currentSlot != 4 || binds != 2) return 14736;
    s.desired.memOffsetMHz += 10;
    tui_request_profile_load_slot(s, 5, read, bind);
    if (!s.profileLoadPending || s.currentSlot != 4 || binds != 2) return 14737;
    s.profileLoadPresented = true;
    tui_finish_profile_load(s, true, bind);
    if (s.currentSlot != 5 || s.slotRecord.slot != 5 || s.desired.memOffsetMHz != 500 ||
        binds != 3) return 14738;
    // The status line says the load did not touch the GPU.
    if (!std::strstr(s.status, "not applied")) {
        std::fprintf(stderr, "14739 status: %s\n", s.status);
        return 14739;
    }
    return 0;
}
}  // namespace tui_loaded_slot_fixture

int run_tui_loaded_slot_tests() {
    using namespace tui_loaded_slot_fixture;
    if (int failure = loaded_slot_verdict()) return failure;
    if (int failure = desktop_verdict()) return failure;
    if (int failure = scope_and_inert_cases()) return failure;
    if (int failure = unsaved_baseline()) return failure;
    return quick_switch_flow();
}
