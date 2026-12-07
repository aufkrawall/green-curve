// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#include "fan_request_policy.h"
#include "profile_ownership_policy.h"
#include "desired_advanced_domains_policy.h"
#include "desired_active_intent_match.h"

static int desired_curve_point_count(const DesiredSettings* desired) {
    if (!desired) return 0;
    int count = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (desired_curve_point_present(desired, ci)) count++;
    }
    return count;
}

static bool desired_updates_curve_or_gpu_offset_state(const DesiredSettings* desired) {
    if (!desired) return false;
    return desired->resetOcBeforeApply
        || desired->hasGpuOffset
        || desired->hasLock
        || desired_curve_point_count(desired) > 0;
}

static bool desired_has_nonfan_apply_fields(const DesiredSettings* desired) {
    if (!desired) return false;
    return desired_updates_curve_or_gpu_offset_state(desired)
        || desired->hasMemOffset
        || desired->hasPowerLimit
        || desired_claims_advanced_clock_domain(desired);
}

static bool desired_is_fan_only_apply_request(const DesiredSettings* desired) {
    return desired
        && desired->hasFan
        && !desired_has_nonfan_apply_fields(desired);
}

// The predicate itself is shared with the Linux TUI's loaded-slot check
// (desired_active_intent_match.h), so both platforms agree on when a saved
// slot is the intent in force.
static bool desired_settings_match_active_service_intent(const DesiredSettings* profile, const DesiredSettings* active, char* detail, size_t detailSize, bool relaxedOwnershipRead) {
    return desired_active_intent_matches(profile, active, detail, detailSize, relaxedOwnershipRead);
}
