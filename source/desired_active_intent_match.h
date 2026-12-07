// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// "Is this profile record the intent the service is running?"  One predicate
// for the Windows tray tick, the Windows no-change Apply verdict and the
// Linux TUI's loaded-slot check, so the two platforms cannot disagree about
// when a saved slot is already in force.
//
// It compares intent identity, not struct identity: the application scope
// and the one-shot reset-before-apply flag are how a record is applied, and a
// service legitimately rewrites both (a legacy request is upgraded to an
// explicit scope, a replacement drops reset-before-apply), so a plain field
// compare never matches a record against what applying it left behind.
//
// `relaxedOwnershipRead` is the post-write/indicator question "is this
// profile what is now in force?"; see profile_ownership_policy.h for the
// domain relaxations it permits.  Pre-write profile claims pass false.
//
// Deliberately exact otherwise: no tolerance derived from the live curve,
// which would let the verdict flip with boost.
#ifndef GREEN_CURVE_DESIRED_ACTIVE_INTENT_MATCH_H
#define GREEN_CURVE_DESIRED_ACTIVE_INTENT_MATCH_H

#include <stdarg.h>
#include <stdio.h>

#include "gpu_core.h"
#include "fan_curve_api.h"
#include "fan_request_policy.h"
#include "profile_ownership_policy.h"

[[gnu::format(printf, 3, 4)]]
static inline void desired_active_intent_detail(char* detail, size_t detailSize,
                                                const char* fmt, ...) {
    if (!detail || detailSize == 0) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(detail, detailSize, fmt, args);
    va_end(args);
    detail[detailSize - 1] = '\0';
}

static inline bool desired_active_intent_bool_equal(gc_bool8 lhs, gc_bool8 rhs) {
    return (lhs != 0) == (rhs != 0);
}

static inline int desired_active_intent_percent(int value) {
    return value < 0 ? 0 : (value > 100 ? 100 : value);
}

static inline int desired_active_intent_exclude_low_count(const DesiredSettings* desired) {
    if (!desired || !desired->hasGpuOffset || desired->gpuOffsetMHz == 0) return 0;
    if (desired->gpuOffsetExcludeLowCount < 0) return 0;
    if (desired->gpuOffsetExcludeLowCount > VF_NUM_POINTS) return VF_NUM_POINTS;
    return desired->gpuOffsetExcludeLowCount;
}

static inline bool desired_active_intent_matches(const DesiredSettings* profile,
    const DesiredSettings* active, char* detail, size_t detailSize,
    bool relaxedOwnershipRead) {
    if (!profile || !active) {
        desired_active_intent_detail(detail, detailSize, "missing desired settings");
        return false;
    }

    if (!desired_authoring_equal(profile->authoring, active->authoring)) {
        desired_active_intent_detail(detail, detailSize,
            "exact graphics, lock or topology binding differs");
        return false;
    }

    if (!desired_active_intent_bool_equal(profile->hasGpuOffset, active->hasGpuOffset)) {
        desired_active_intent_detail(detail, detailSize,
            "gpu offset ownership differs profile=%d active=%d",
            profile->hasGpuOffset ? 1 : 0, active->hasGpuOffset ? 1 : 0);
        return false;
    }
    if (profile->hasGpuOffset) {
        const int profileExclude = desired_active_intent_exclude_low_count(profile);
        const int activeExclude = desired_active_intent_exclude_low_count(active);
        if (profile->gpuOffsetMHz != active->gpuOffsetMHz || profileExclude != activeExclude) {
            desired_active_intent_detail(detail, detailSize,
                "gpu offset differs profile=%d/%d active=%d/%d",
                profile->gpuOffsetMHz, profileExclude, active->gpuOffsetMHz, activeExclude);
            return false;
        }
    }

    if (!desired_active_intent_bool_equal(profile->hasMemOffset, active->hasMemOffset)) {
        desired_active_intent_detail(detail, detailSize,
            "memory offset ownership differs profile=%d active=%d",
            profile->hasMemOffset ? 1 : 0, active->hasMemOffset ? 1 : 0);
        return false;
    }
    if (!desired_memory_intent_matches(*profile, *active)) {
        desired_active_intent_detail(detail, detailSize,
            "memory control differs profile=%lld Hz/surface%u active=%lld Hz/surface%u",
            desired_memory_hz(*profile),
            (unsigned)(profile->memOffsetPrecise ? profile->memOffsetSurface : 0),
            desired_memory_hz(*active),
            (unsigned)(active->memOffsetPrecise ? active->memOffsetSurface : 0));
        return false;
    }

    if (!desired_active_intent_bool_equal(profile->hasPowerLimit, active->hasPowerLimit)) {
        desired_active_intent_detail(detail, detailSize,
            "power ownership differs profile=%d active=%d",
            profile->hasPowerLimit ? 1 : 0, active->hasPowerLimit ? 1 : 0);
        return false;
    }
    if (!desired_power_intent_matches(*profile, *active)) {
        const TuningPowerRatio p = desired_power_ratio(*profile), a = desired_power_ratio(*active);
        desired_active_intent_detail(detail, detailSize,
            "power ratio differs profile=%lld/%lld active=%lld/%lld",
            p.numerator, p.denominator, a.numerator, a.denominator);
        return false;
    }

    if (!desired_active_intent_bool_equal(profile->hasXbarOffsetKhz, active->hasXbarOffsetKhz) &&
        !profile_ownership_advanced_mismatch_allowed(relaxedOwnershipRead,
            profile->hasXbarOffsetKhz, active->hasXbarOffsetKhz, active->xbarOffsetKhz)) {
        desired_active_intent_detail(detail, detailSize,
            "xbar clock ownership differs profile=%d active=%d",
            profile->hasXbarOffsetKhz ? 1 : 0, active->hasXbarOffsetKhz ? 1 : 0);
        return false;
    }
    if (profile->hasXbarOffsetKhz && profile->xbarOffsetKhz != active->xbarOffsetKhz) {
        desired_active_intent_detail(detail, detailSize,
            "xbar clock differs profile=%d active=%d", profile->xbarOffsetKhz, active->xbarOffsetKhz);
        return false;
    }
    if (!desired_active_intent_bool_equal(profile->hasXbarMsvddOffsetUv, active->hasXbarMsvddOffsetUv) &&
        !profile_ownership_advanced_mismatch_allowed(relaxedOwnershipRead,
            profile->hasXbarMsvddOffsetUv, active->hasXbarMsvddOffsetUv, active->xbarMsvddOffsetUv)) {
        desired_active_intent_detail(detail, detailSize,
            "xbar MSVDD ownership differs profile=%d active=%d",
            profile->hasXbarMsvddOffsetUv ? 1 : 0, active->hasXbarMsvddOffsetUv ? 1 : 0);
        return false;
    }
    if (profile->hasXbarMsvddOffsetUv && profile->xbarMsvddOffsetUv != active->xbarMsvddOffsetUv) {
        desired_active_intent_detail(detail, detailSize,
            "xbar MSVDD differs profile=%d active=%d", profile->xbarMsvddOffsetUv, active->xbarMsvddOffsetUv);
        return false;
    }
    if (!desired_active_intent_bool_equal(profile->hasSysClkOffsetKhz, active->hasSysClkOffsetKhz) &&
        !profile_ownership_advanced_mismatch_allowed(relaxedOwnershipRead,
            profile->hasSysClkOffsetKhz, active->hasSysClkOffsetKhz, active->sysClkOffsetKhz)) {
        desired_active_intent_detail(detail, detailSize,
            "sys clock ownership differs profile=%d active=%d",
            profile->hasSysClkOffsetKhz ? 1 : 0, active->hasSysClkOffsetKhz ? 1 : 0);
        return false;
    }
    if (profile->hasSysClkOffsetKhz && profile->sysClkOffsetKhz != active->sysClkOffsetKhz) {
        desired_active_intent_detail(detail, detailSize,
            "sys clock differs profile=%d active=%d", profile->sysClkOffsetKhz, active->sysClkOffsetKhz);
        return false;
    }
    if (!desired_active_intent_bool_equal(profile->hasVideoClkOffsetKhz, active->hasVideoClkOffsetKhz) &&
        !profile_ownership_advanced_mismatch_allowed(relaxedOwnershipRead,
            profile->hasVideoClkOffsetKhz, active->hasVideoClkOffsetKhz, active->videoClkOffsetKhz)) {
        desired_active_intent_detail(detail, detailSize,
            "video clock ownership differs profile=%d active=%d",
            profile->hasVideoClkOffsetKhz ? 1 : 0, active->hasVideoClkOffsetKhz ? 1 : 0);
        return false;
    }
    if (profile->hasVideoClkOffsetKhz && profile->videoClkOffsetKhz != active->videoClkOffsetKhz) {
        desired_active_intent_detail(detail, detailSize,
            "video clock differs profile=%d active=%d", profile->videoClkOffsetKhz, active->videoClkOffsetKhz);
        return false;
    }

    if (!desired_active_intent_bool_equal(profile->hasFan, active->hasFan) &&
        !profile_ownership_fan_mismatch_allowed(relaxedOwnershipRead,
            profile->hasFan,
            fan_request_effective_mode(profile->fanMode, profile->fanAuto != 0),
            active->hasFan)) {
        desired_active_intent_detail(detail, detailSize,
            "fan ownership differs profile=%d (mode %d) active=%d",
            profile->hasFan ? 1 : 0,
            profile->hasFan ? fan_request_effective_mode(profile->fanMode, profile->fanAuto != 0) : -1,
            active->hasFan ? 1 : 0);
        return false;
    }
    if (profile->hasFan && active->hasFan) {
        if (profile->fanMode != active->fanMode) {
            desired_active_intent_detail(detail, detailSize,
                "fan intent differs profile=%d active=%d", profile->fanMode, active->fanMode);
            return false;
        }
        if (profile->fanMode == FAN_MODE_FIXED &&
            desired_active_intent_percent(profile->fanPercent) !=
                desired_active_intent_percent(active->fanPercent)) {
            desired_active_intent_detail(detail, detailSize,
                "fixed fan differs profile=%d active=%d",
                desired_active_intent_percent(profile->fanPercent),
                desired_active_intent_percent(active->fanPercent));
            return false;
        }
        if (profile->fanMode == FAN_MODE_CURVE &&
            !fan_curve_equals(&profile->fanCurve, &active->fanCurve)) {
            desired_active_intent_detail(detail, detailSize, "fan curve differs");
            return false;
        }
    }

    if (!desired_active_intent_bool_equal(profile->hasLock, active->hasLock)) {
        desired_active_intent_detail(detail, detailSize,
            "lock ownership differs profile=%d active=%d",
            profile->hasLock ? 1 : 0, active->hasLock ? 1 : 0);
        return false;
    }
    if (profile->hasLock) {
        if (profile->lockCi != active->lockCi || profile->lockMHz != active->lockMHz ||
            profile->lockMode != active->lockMode ||
            !desired_active_intent_bool_equal(profile->lockTracksAnchor, active->lockTracksAnchor)) {
            desired_active_intent_detail(detail, detailSize,
                "lock differs profile=ci%d/%u/mode%d active=ci%d/%u/mode%d",
                profile->lockCi, profile->lockMHz, profile->lockMode,
                active->lockCi, active->lockMHz, active->lockMode);
            return false;
        }
    }

    const bool lockMatchesExplicit = profile->hasLock && active->hasLock &&
        profile->lockCi >= 0 && profile->lockCi < VF_NUM_POINTS &&
        profile->lockMHz > 0;
    const long long lockHz = lockMatchesExplicit
        ? (profile->authoring.lockPrecise ? profile->authoring.lockFrequencyHz
                                          : (long long)profile->lockMHz * 1000000LL)
        : 0;
    const bool bothHaveGpuOffset = profile->hasGpuOffset && active->hasGpuOffset;
    const bool replacesCurvePoints =
        profile_ownership_scope_replaces_curve_points(profile->applicationScope) &&
        profile_ownership_scope_replaces_curve_points(active->applicationScope);
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (desired_curve_point_semantically_equal(profile, active, ci)) continue;
        const DesiredCurvePointKind profileKind = desired_curve_point_kind(profile, ci);
        const DesiredCurvePointKind activeKind = desired_curve_point_kind(active, ci);
        const long long profileHz = profile->authoring.pointFrequencyPrecise[ci]
            ? profile->authoring.pointFrequencyHz[ci]
            : (long long)profile->curvePointMHz[ci] * 1000000LL;
        const long long activeHz = active->authoring.pointFrequencyPrecise[ci]
            ? active->authoring.pointFrequencyHz[ci]
            : (long long)active->curvePointMHz[ci] * 1000000LL;
        if (profile_ownership_lock_tail_mismatch_allowed(
                relaxedOwnershipRead, lockMatchesExplicit,
                lockMatchesExplicit ? profile->lockCi : -1,
                lockHz, lockMatchesExplicit ? profile->lockMHz : 0u, ci,
                profileKind, profileHz, profile->curvePointMHz[ci],
                activeKind, activeHz, active->curvePointMHz[ci])) {
            continue;
        }
        if (profile_ownership_projected_point_mismatch_allowed(
                relaxedOwnershipRead, bothHaveGpuOffset, replacesCurvePoints,
                profileKind, activeKind)) {
            continue;
        }
        if (profileKind == DESIRED_CURVE_CAPTURED || activeKind == DESIRED_CURVE_CAPTURED) {
            desired_active_intent_detail(detail, detailSize,
                "curve intent differs at ci%d (profile=%s/%lld active=%s/%lld)",
                ci,
                desired_curve_point_kind_name(profileKind),
                profileKind == DESIRED_CURVE_CAPTURED
                    ? profile->curvePointCapturedOffsetHz[ci]
                    : (long long)profile->curvePointMHz[ci],
                desired_curve_point_kind_name(activeKind),
                activeKind == DESIRED_CURVE_CAPTURED
                    ? active->curvePointCapturedOffsetHz[ci]
                    : (long long)active->curvePointMHz[ci]);
        } else {
            desired_active_intent_detail(detail, detailSize,
                "curve intent differs at ci%d (profile=%s/%u active=%s/%u)",
                ci,
                desired_curve_point_kind_name(profileKind),
                profile->curvePointMHz[ci],
                desired_curve_point_kind_name(activeKind),
                active->curvePointMHz[ci]);
        }
        return false;
    }

    desired_active_intent_detail(detail, detailSize, "active service intent matches profile");
    return true;
}

#endif  // GREEN_CURVE_DESIRED_ACTIVE_INTENT_MATCH_H
