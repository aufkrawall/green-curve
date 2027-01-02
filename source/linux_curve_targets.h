// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_LINUX_CURVE_TARGETS_H
#define GREEN_CURVE_LINUX_CURVE_TARGETS_H

#include "curve_point_offset_policy.h"
#include "curve_point_verify_policy.h"

#include <limits.h>

struct LinuxCurveTargetBuildResult {
    int pointCount;
    bool composedGpuOffset;
    bool lockTail;
    // Identity of the complete readback and write set, including cleanup
    // points. Frequencies may move while the scalar is cleared; voltages and
    // membership must not silently describe different VF points.
    bool pointMask[VF_NUM_POINTS];
    unsigned int pointVoltageUv[VF_NUM_POINTS];
    // Post-write verification contract, matching Windows
    // gpu_backend_apply_verify.h: true only for a written point whose
    // intent is a frequency -- the flatten/hard-lock tail and an explicit,
    // non-offset-derived typed point -- never for a point the GPU-offset
    // batch or offset provenance filled, which stays verified by
    // apply_curve_offsets_verified's own offset convergence. A hard-lock
    // tail is written here but excluded: the pin is the safety contract for
    // that tail, not a flat raw table, matching Windows' own tail-skip under
    // LOCK_MODE_HARD in gpu_backend_apply_verify.h.
    bool pointAbsoluteIntent[VF_NUM_POINTS];
    unsigned int pointTargetMHz[VF_NUM_POINTS];
    bool pointCapturedIntent[VF_NUM_POINTS];
    gc_i64 pointCapturedOffsetHz[VF_NUM_POINTS];
    bool failed;
    bool deferred;
    bool pointExactOffset[VF_NUM_POINTS];
    gc_i64 pointExactOffsetHz[VF_NUM_POINTS];
    bool pointFrequencyPrecise[VF_NUM_POINTS];
    gc_i64 pointTargetHz[VF_NUM_POINTS];
    // The written offset follows from the point's stock clock: a typed clock or a lock
    // anchor, not an offset the request names itself.
    bool pointBaselineDependent[VF_NUM_POINTS];
};

// Compose the complete Linux VF target in one pass.  Absolute explicit points
// win over GPU offset; selective/global GPU offset fills the remaining eligible
// pre-lock points; flatten/hard-lock owns the tail.  Offsets are always relative
// to the stock/base curve (live frequency minus the currently applied offset).
static inline LinuxCurveTargetBuildResult linux_build_curve_targets(
    const VFCurvePoint* curve, const int* currentOffsets,
    const DesiredSettings* desired, int minimumOffsetKHz,
    int* targetOffsets, bool* pointMask, int graphicsRouteOverride = 0) {
    LinuxCurveTargetBuildResult result = {};
    if (!curve || !currentOffsets || !desired || !targetOffsets || !pointMask)
        return result;
    if (!desired_curve_intent_valid(desired)) return result;
    bool hardLock = desired->hasLock &&
        desired->lockMode == LOCK_MODE_HARD && desired->lockMHz > 0 &&
        desired->lockCi >= 0 && desired->lockCi < VF_NUM_POINTS;
    bool flatten = desired->hasLock &&
        desired->lockMode == LOCK_MODE_FLATTEN && desired->lockMHz > 0 &&
        desired->lockCi >= 0 && desired->lockCi < VF_NUM_POINTS;
    bool hasExplicit = false;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (desired_curve_point_has_target(desired, i)) {
            hasExplicit = true;
            break;
        }
    }
    result.composedGpuOffset = desired->hasGpuOffset &&
        (graphicsRouteOverride == 2 || (graphicsRouteOverride == 0 &&
         (desired->gpuOffsetExcludeLowCount > 0 || hasExplicit || hardLock || flatten)));
    result.lockTail = hardLock || flatten;
    int exclude = desired->gpuOffsetExcludeLowCount;
    if (exclude < 0) exclude = 0;
    if (exclude > VF_NUM_POINTS) exclude = VF_NUM_POINTS;

    int populatedOrdinal = 0;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        targetOffsets[i] = 0;
        pointMask[i] = false;
        if (curve[i].freq_kHz == 0) continue;
        result.pointVoltageUv[i] = curve[i].volt_uV;
        int ordinal = populatedOrdinal++;
        long long baseKHz = (long long)curve[i].freq_kHz -
            (long long)currentOffsets[i];
        long long targetKHz = 0;
        bool write = false;
        bool absoluteIntent = false;
        bool skipVerify = false;

        if ((hardLock || flatten) && i >= desired->lockCi) {
            if (i == desired->lockCi || hardLock) {
                targetKHz = (long long)desired->lockMHz * 1000LL;
                absoluteIntent = true;
                result.pointBaselineDependent[i] = true;
                skipVerify = hardLock;
            } else {
                // Uniform-minimum-offset tail strategy (§6.4): still a
                // frequency intent (the plateau), verified like any other
                // flatten-tail point even though the write itself is a
                // fixed offset rather than a solved target.
                targetOffsets[i] = minimumOffsetKHz;
                pointMask[i] = true;
                result.pointMask[i] = true;
                result.pointAbsoluteIntent[i] = true;
                result.pointTargetMHz[i] = desired->lockMHz;
                result.pointCount++;
                continue;
            }
            write = true;
        } else if (desired_curve_point_has_target(desired, i)) {
            // Same shared answer Windows uses; see curve_point_offset_policy.h.
            long long offsetHz = 0;
            if (!desired_curve_point_offset_hz(desired, i, baseKHz,
                    ordinal >= exclude ? desired->gpuOffsetMHz * 1000 : 0, &offsetHz)) continue;
            long long offsetKHz = offsetHz / 1000;
            if (offsetKHz < INT_MIN) offsetKHz = INT_MIN;
            if (offsetKHz > INT_MAX) offsetKHz = INT_MAX;
            targetOffsets[i] = (int)offsetKHz;
            pointMask[i] = true;
            result.pointMask[i] = true;
            // Same predicate Windows verification uses
            // (curve_point_offset_is_intent): a point the request marks
            // offset-derived stays verified by offset, never by a projected
            // MHz sampled over an earlier base.
            result.pointAbsoluteIntent[i] = desired_curve_point_kind(desired, i) == DESIRED_CURVE_ABSOLUTE;
            result.pointBaselineDependent[i] = result.pointAbsoluteIntent[i];
            result.pointTargetMHz[i] = desired->curvePointMHz[i];
            result.pointCapturedIntent[i] = desired->curvePointCaptured[i] != 0;
            result.pointCapturedOffsetHz[i] = offsetHz;
            result.pointCount++;
            continue;
        } else if (result.composedGpuOffset && ordinal >= exclude) {
            targetKHz = baseKHz +
                (long long)desired->gpuOffsetMHz * 1000LL;
            write = true;
        }

        if (!write) continue;
        long long offset = targetKHz - baseKHz;
        // The pin limits the tail of a hard lock.  A tail point an earlier flat tail
        // left at the lowest offset cannot go lower, which is no reason to refuse.
        if (hardLock && i > desired->lockCi && offset < minimumOffsetKHz) offset = minimumOffsetKHz;
        if (offset < INT_MIN) offset = INT_MIN;
        if (offset > INT_MAX) offset = INT_MAX;
        targetOffsets[i] = (int)offset;
        pointMask[i] = true;
        result.pointMask[i] = true;
        result.pointAbsoluteIntent[i] = absoluteIntent && !skipVerify;
        if (absoluteIntent) result.pointTargetMHz[i] = desired->lockMHz;
        result.pointCount++;
    }
    return result;
}

// Post-write check that a written absolute-intent point's resulting
// frequency actually landed on its target, not just that its offset
// converged, matching Windows gpu_backend_apply_verify.h: the
// driver can move a point's stock base between the write and the readback
// (one VF bin under load on Blackwell), so offset convergence alone cannot
// tell a successful flatten/hard-pin/explicit target from one whose base
// moved out from under it. `curve` must be a FRESH post-write readback, not
// the pre-write sample the targets were built from.
// Whether one written point that is meant as a clock runs at it.
static inline bool linux_curve_absolute_point_verified(const VFCurvePoint* curve,
    const LinuxCurveTargetBuildResult& build, int ci, const gc_i64* frequencyHz, bool frequencyExact) {
    if (!build.pointMask[ci] || !build.pointAbsoluteIntent[ci] || curve[ci].freq_kHz == 0) return false;
    auto freqAt = [&](int i) { return curve[i].freq_kHz; };
    if (!build.pointFrequencyPrecise[ci])
        return curve_point_absolute_target_verified_over(freqAt, ci, VF_NUM_POINTS, build.pointTargetMHz[ci]);
    return frequencyExact && frequencyHz && curve_point_absolute_target_verified_hz_over(freqAt,
        [&](int i) { return frequencyHz[i]; }, ci, VF_NUM_POINTS, build.pointTargetHz[ci]);
}

static inline bool linux_verify_curve_absolute_targets(
    const VFCurvePoint* curve, const LinuxCurveTargetBuildResult& build,
    char* detail, size_t detailSize, const gc_i64* frequencyHz = nullptr, bool frequencyExact = false) {
    if (!curve || build.failed || build.deferred) return false;
    for (int ci = 0; ci < VF_NUM_POINTS; ci++) {
        if (!build.pointMask[ci] || !build.pointAbsoluteIntent[ci]) continue;
        if (curve[ci].freq_kHz == 0) {
            if (detail) gc_snprintf(detail, detailSize,
                "VF point %d has no fresh readback", ci);
            return false;
        }
        if (linux_curve_absolute_point_verified(curve, build, ci, frequencyHz, frequencyExact)) continue;
        if (detail && build.pointFrequencyPrecise[ci])
            gc_snprintf(detail, detailSize,
                "VF point %d exact frequency %lld Hz did not verify against %lld Hz",
                ci, frequencyHz ? frequencyHz[ci] : 0LL, build.pointTargetHz[ci]);
        else if (detail)
            gc_snprintf(detail, detailSize, "VF point %d verified at %u MHz, requested %u MHz", ci,
                curve_display_mhz_from_khz(curve[ci].freq_kHz), build.pointTargetMHz[ci]);
        return false;
    }
    return true;
}

static inline bool linux_verify_curve_captured_targets(const gc_i64* offsetsHz,
    const LinuxCurveTargetBuildResult& build, char* detail, size_t detailSize,
    bool exactReadbackValid = true) {
    if (!offsetsHz || build.failed || build.deferred) return false;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!build.pointCapturedIntent[ci] && !build.pointExactOffset[ci]) continue;
        if (!exactReadbackValid) {
            if (detail) gc_snprintf(detail, detailSize, "Exact VF offset readback is unavailable");
            return false;
        }
        const gc_i64 expected = build.pointExactOffset[ci] ? build.pointExactOffsetHz[ci] : build.pointCapturedOffsetHz[ci];
        if (offsetsHz[ci] != expected) {
            if (detail) gc_snprintf(detail, detailSize,
                "VF point %d offset is %lld Hz, requested %lld Hz",
                ci, offsetsHz[ci], expected);
            return false;
        }
    }
    return true;
}

// A composed GPU offset lives entirely in the VF deltas, so the NVML graphics
// offset must be zero while it is in effect: one left by an earlier
// uniform-only apply adds to every point on top of the composed delta (stock
// + twice the offset when the two match).  The reset phase already zeroes it;
// without a reset the transaction has to.  `scalarKnown` is false when NVML
// cannot report it (no offset API: nothing this program could have set).
static inline bool linux_composed_offset_must_clear_scalar(
    bool composedGpuOffset, bool scalarKnown, int scalarMHz, bool resetBaseline) {
    return composedGpuOffset && scalarKnown && scalarMHz != 0 && !resetBaseline;
}

// Curve targets are built from the pre-transaction readback.  When the
// transaction changes the NVML graphics offset before the curve write (a reset
// or the clear above zeroes it, a uniform offset sets it), rebuild them from a
// fresh readback, so no typed point or lock anchor depends on whether the
// driver's VF readback included that offset.
static inline bool linux_curve_targets_rebuild_after_scalar(
    bool scalarKnown, int scalarMHz, bool resetBaseline, int scalarAfterMHz) {
    return scalarKnown && scalarMHz != (resetBaseline ? 0 : scalarAfterMHz);
}

// The rebuild after the NVML offset is zeroed may change each point's offset
// (that is its purpose), but not the transaction's shape: the same points,
// the same lock tail, and the same composition decision the GPU_OFFSET phase
// already acted on.  A different shape means the fresh readback is not the
// curve the plan was made for (points that vanished or appeared), and writing
// it would commit a target nothing validated.
static inline int linux_curve_rebuild_first_changed_point(
    const LinuxCurveTargetBuildResult& planned, const LinuxCurveTargetBuildResult& rebuilt) {
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (planned.pointMask[ci] != rebuilt.pointMask[ci] ||
            planned.pointVoltageUv[ci] != rebuilt.pointVoltageUv[ci]) return ci;
    }
    return -1;
}

static inline bool linux_curve_rebuild_keeps_shape(const LinuxCurveTargetBuildResult& planned,
                                                   const LinuxCurveTargetBuildResult& rebuilt) {
    return !planned.failed && !rebuilt.failed && rebuilt.pointCount > 0 && rebuilt.pointCount == planned.pointCount &&
        rebuilt.composedGpuOffset == planned.composedGpuOffset &&
        rebuilt.lockTail == planned.lockTail &&
        linux_curve_rebuild_first_changed_point(planned, rebuilt) < 0;
}

// Pre-write feasibility check on composed VF targets: refuses before any
// hardware write when a proposed point offset falls outside the reported range
// or pushes a lower populated point above an absolute-intent ceiling (e.g. a
// retained FLATTEN anchor or explicit absolute curve point).
static inline bool linux_curve_targets_conflict_with_absolute_intent(
    const VFCurvePoint* curve, const int* currentOffsets,
    const int* targetOffsets, const bool* mask,
    const LinuxCurveTargetBuildResult& build,
    int rangeMinKHz, int rangeMaxKHz, bool rangeKnown,
    char* errOut, size_t errSize) {
    if (!curve || !currentOffsets || !targetOffsets || !mask) return false;
    auto targetFreqKHzAt = [&](int idx) -> unsigned int {
        if (curve[idx].freq_kHz == 0) return 0u;
        const long long base = (long long)curve[idx].freq_kHz - (long long)currentOffsets[idx];
        const long long off = mask[idx] ? (long long)targetOffsets[idx] : (long long)currentOffsets[idx];
        const long long f = base + off;
        return f > 0 ? (unsigned int)(f > (long long)UINT_MAX ? UINT_MAX : f) : 0u;
    };
    long long runningMaxKHz = 0;
    int runningMaxCi = -1;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (curve[ci].freq_kHz == 0) continue;
        if (mask[ci] && rangeKnown && rangeMinKHz <= rangeMaxKHz &&
            (targetOffsets[ci] < rangeMinKHz || targetOffsets[ci] > rangeMaxKHz)) {
            if (errOut && errSize)
                gc_snprintf(errOut, errSize,
                    "VF point %d target offset %+d kHz is outside reported range %d..%d kHz. Nothing was changed.",
                    ci, targetOffsets[ci], rangeMinKHz, rangeMaxKHz);
            return true;
        }
        const long long baseKHz = (long long)curve[ci].freq_kHz - (long long)currentOffsets[ci];
        const long long curTargetKHz = baseKHz +
            (mask[ci] ? (long long)targetOffsets[ci] : (long long)currentOffsets[ci]);
        if (build.pointMask[ci] && build.pointAbsoluteIntent[ci] && build.pointTargetMHz[ci] > 0) {
            const long long targetKHz = (long long)build.pointTargetMHz[ci] * 1000LL;
            const long long tolKHz = (long long)curve_point_verify_tolerance_mhz_over(
                targetFreqKHzAt, ci, VF_NUM_POINTS) * 1000LL;
            if (runningMaxCi >= 0 && runningMaxKHz > targetKHz + tolKHz) {
                if (errOut && errSize)
                    gc_snprintf(errOut, errSize,
                        "Cannot satisfy point %d target %u MHz: lower point %d would reach %lld MHz. Nothing was changed.",
                        ci, build.pointTargetMHz[ci], runningMaxCi, runningMaxKHz / 1000LL);
                return true;
            }
            if (mask[ci] && !build.pointExactOffset[ci] && targetOffsets[ci] != rangeMinKHz &&
                curTargetKHz > targetKHz + tolKHz) {
                if (errOut && errSize)
                    gc_snprintf(errOut, errSize,
                        "Point %d target %lld MHz exceeds retained limit %u MHz. Nothing was changed.",
                        ci, curTargetKHz / 1000LL, build.pointTargetMHz[ci]);
                return true;
            }
        }
        // A point that carries its own absolute target and is within its own
        // tolerance counts at that target.  Its excess is the driver's clock
        // step, not a lower point pushing up the ones above: a flattened tail
        // that sits half a step high would otherwise refuse every later Apply.
        long long reachKHz = curTargetKHz;
        if (build.pointMask[ci] && build.pointAbsoluteIntent[ci] && build.pointTargetMHz[ci] > 0) {
            const long long ownKHz = (long long)build.pointTargetMHz[ci] * 1000LL;
            const long long ownTolKHz = 8000;  // the verify policy's upper bound
            if (reachKHz > ownKHz && reachKHz <= ownKHz + ownTolKHz) reachKHz = ownKHz;
        }
        if (reachKHz > runningMaxKHz) {
            runningMaxKHz = reachKHz;
            runningMaxCi = ci;
        }
    }
    return false;
}

// The same question while an earlier phase still has to move the curve: a changed
// driver offset (`dropMHz` lower than now) or a baseline that clears offsets.  Only
// what is certain by then refuses; the rest is judged on the curve that phase
// leaves (linux_apply_rebuild_curve_targets()).  Certain is the lowest a point can
// come out at: the reading may or may not contain the driver's offset, and a point
// that reads like the one below it may only be lifted by it.  For the same reason an
// offset that leads to a typed clock counts as out of range only when it is so by more
// than the driver's offset can move it.
static inline bool linux_curve_targets_conflict_whatever_moves(
    const VFCurvePoint* curve, const int* currentOffsets, const int* targetOffsets, const bool* mask,
    const LinuxCurveTargetBuildResult& build, int dropMHz, bool clearsOffsets,
    int rangeMinKHz, int rangeMaxKHz, bool rangeKnown, char* errOut, size_t errSize) {
    if (!curve || !currentOffsets || !targetOffsets || !mask) return false;
    const bool checkRange = rangeKnown && rangeMinKHz <= rangeMaxKHz;
    // Clock steps do not change with the offset, so the later check's tolerance holds here.
    auto targetFreqKHzAt = [&](int idx) -> unsigned int {
        if (!curve[idx].freq_kHz) return 0u;
        const long long f = (long long)curve[idx].freq_kHz - currentOffsets[idx] +
            (mask[idx] ? targetOffsets[idx] : currentOffsets[idx]);
        return f > 0 ? (unsigned int)(f > (long long)UINT_MAX ? UINT_MAX : f) : 0u;
    };
    const long long dropKHz = dropMHz > 0 ? dropMHz * 1000LL : 0;
    const long long riseKHz = dropMHz < 0 ? dropMHz * -1000LL : 0;
    long long lowestKHz = 0;
    int lowestCi = -1;
    unsigned int below = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!curve[ci].freq_kHz) continue;
        const bool ownReading = curve[ci].freq_kHz > below;
        below = curve[ci].freq_kHz;
        if (checkRange && mask[ci]) {
            const bool follows = build.pointBaselineDependent[ci];
            const long long lowest = (long long)targetOffsets[ci] - (follows ? riseKHz : 0);
            const long long highest = (long long)targetOffsets[ci] + (follows ? dropKHz : 0);
            if (lowest > rangeMaxKHz || (highest < rangeMinKHz && (ownReading || !follows))) {
                if (errOut && errSize)
                    gc_snprintf(errOut, errSize,
                        "VF point %d target offset %+d kHz is outside reported range %d..%d kHz. Nothing was changed.",
                        ci, targetOffsets[ci], rangeMinKHz, rangeMaxKHz);
                return true;
            }
        }
        if (build.pointMask[ci] && build.pointAbsoluteIntent[ci] && build.pointTargetMHz[ci] > 0) {
            const long long toleranceKHz =
                (long long)curve_point_verify_tolerance_mhz_over(targetFreqKHzAt, ci, VF_NUM_POINTS) * 1000LL;
            if (lowestCi >= 0 && lowestKHz > build.pointTargetMHz[ci] * 1000LL + toleranceKHz) {
                if (errOut && errSize)
                    gc_snprintf(errOut, errSize,
                        "Cannot satisfy point %d target %u MHz: lower point %d would reach %lld MHz. Nothing was changed.",
                        ci, build.pointTargetMHz[ci], lowestCi, lowestKHz / 1000LL);
                return true;
            }
            continue;
        }
        if (!ownReading) continue;
        const long long offsetKHz = currentOffsets[ci];
        const long long keptKHz = mask[ci] ? targetOffsets[ci] : clearsOffsets && offsetKHz > 0 ? 0 : offsetKHz;
        const long long reachKHz = (long long)curve[ci].freq_kHz - offsetKHz + keptKHz - dropKHz;
        if (reachKHz > lowestKHz) { lowestKHz = reachKHz; lowestCi = ci; }
    }
    return false;
}

static inline int linux_find_unowned_vf_scalar_conflict(
    const VFCurvePoint* curve, const int* currentOffsets,
    const unsigned char* vfMask, const DesiredSettings* d,
    const DesiredSettings* prev, int activeLockCi, int* offKHzOut) {
    if (!curve || !currentOffsets || !vfMask || !d) return -1;
    const bool prevHasGpu = prev && prev->hasGpuOffset;
    const int prevExcl = (prevHasGpu && prev->gpuOffsetExcludeLowCount > 0)
        ? prev->gpuOffsetExcludeLowCount : 0;
    int ord = 0;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        if (!curve[ci].freq_kHz) continue;
        const int curOrd = ord++;
        if (currentOffsets[ci] == 0) continue;
        if ((vfMask[ci / 8] & (1u << (ci % 8))) == 0) continue;
        if (activeLockCi >= 0 && ci >= activeLockCi) continue;
        if (desired_curve_point_has_target(d, ci)) continue;
        if (prev && desired_curve_point_has_target(prev, ci)) continue;
        const bool unowned = !prevHasGpu || (prevExcl > 0 && curOrd < prevExcl);
        if (unowned) {
            if (offKHzOut) *offKHzOut = currentOffsets[ci];
            return ci;
        }
    }
    return -1;
}

// A successful VF-domain Apply replaces that domain's durable intent.  Build
// the complete committed target, then explicitly release points that the
// previous curve intent owned but the replacement no longer owns.  Without
// those zero-offset writes, a sparse replacement could leave an old point
// active in hardware after it disappeared from durable intent.
static inline LinuxCurveTargetBuildResult
linux_build_curve_transition_targets(
    const VFCurvePoint* curve, const int* currentOffsets,
    const DesiredSettings* previousIntent,
    const DesiredSettings* committedIntent, int minimumOffsetKHz,
    int* targetOffsets, bool* pointMask, int* cleanupPointCountOut) {
    if (cleanupPointCountOut) *cleanupPointCountOut = 0;
    LinuxCurveTargetBuildResult result = linux_build_curve_targets(
        curve, currentOffsets, committedIntent, minimumOffsetKHz,
        targetOffsets, pointMask);
    if (!curve || !currentOffsets || !previousIntent || !committedIntent ||
        !targetOffsets || !pointMask) {
        return result;
    }

    int previousTargets[VF_NUM_POINTS] = {};
    bool previousMask[VF_NUM_POINTS] = {};
    linux_build_curve_targets(curve, currentOffsets, previousIntent,
        minimumOffsetKHz, previousTargets, previousMask);
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        if (!previousMask[i] || pointMask[i]) continue;
        targetOffsets[i] = 0;
        pointMask[i] = true;
        result.pointCapturedIntent[i] = true; // cleanup must clear fractional raw values too
        result.pointCapturedOffsetHz[i] = 0;
        result.pointMask[i] = true;
        ++result.pointCount;
        if (cleanupPointCountOut) ++*cleanupPointCountOut;
    }
    return result;
}

#endif // GREEN_CURVE_LINUX_CURVE_TARGETS_H
