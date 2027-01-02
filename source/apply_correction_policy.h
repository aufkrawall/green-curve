// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_APPLY_CORRECTION_POLICY_H
#define GREEN_CURVE_APPLY_CORRECTION_POLICY_H

// The Windows apply's VF correction loop, as pure decisions over a readback.
//
// The loop runs when the first curve batch did not verify: re-derive every
// point's offset from where the driver says it landed, write, read back,
// classify each point's progress, verify, and stop on success, on a fixed
// point, on the time budget, or when nothing is left to correct.  Each of those
// decisions has already been wrong once on hardware:
//
//   - a non-tail point re-derived against the reset-time base reproduced the
//     same offset every pass and never moved (2026-09-17, profile 1);
//   - a correction triggered by the tail overwrote an already-correct point
//     with an invented offset (same day; see curve_point_offset_policy.h);
//   - a NON-tail point the driver would not move never ended the loop, so it
//     ran all 25 passes holding the hardware gate;
//   - the fixed-point exit ran before verification and rolled back a curve
//     that was within tolerance;
//   - points the selective GPU-offset batch synthesized were still chased to
//     their projected MHz after a cold-boot base shift, so the loop wrote
//     positive offsets onto excluded points and verification -- which judges
//     those points by offset -- failed a logon apply on them (2026-10-17).
//
// All of them used to live inline in gpu_backend_apply.cpp, reading g_app,
// where no test could reach them.  They live here now; the apply supplies the
// readback and the hardware write, and the regression harness supplies a
// recorded or simulated driver instead (tests/apply_correction_tests.cpp).
//
// Nothing in this header touches hardware, globals, clocks or logs.  Anything
// worth logging is returned so the caller logs it with the same wording.

#include <climits>

#include "curve_point_offset_policy.h"
#include "curve_point_verify_policy.h"
#include "vf_offset_range_policy.h"

// Upper bound on correction passes.  The budget and the fixed-point exit
// normally end the loop far earlier; this bounds a driver that keeps
// improving by one bin per pass.
#define APPLY_CORRECTION_MAX_PASSES 25

// What the driver reports for every VF point right now.
struct ApplyCorrectionReadback {
    const unsigned int* freqKHz;      // live frequency; 0 = point not populated
    const int* programmedOffsetKHz;   // offset currently programmed
};

// The request the correction is steering towards.
struct ApplyCorrectionRequest {
    int pointCount;
    bool hasLock;
    unsigned int lockMHz;
    int lockCi;                        // the anchor point of a locked tail
    bool gpuPolicyViaCurveBatch;       // GPU offset expressed through the batch
    // Only controls live-base projection for the flat-tail check. Offset
    // verification and correction remain routing-independent.
    bool offsetInVfTable;
    const bool* lockedTailMask;
    const bool* explicitCurveMask;     // points the user typed
    const bool* originalCurvePopulated;
    const unsigned char* hasCurvePoint;  // the verify request's points (gc_bool8)
    unsigned int* curvePointMHz;       // verify targets; lowered on acceptance
    const unsigned char* fromGpuOffset;  // per-point provenance (gc_bool8)
    // The offset the initial build chose for each point -- the same array
    // verification compares an offset-intent point against.
    const int* targetOffsetKHz;
};

static inline unsigned int apply_correction_display_mhz(unsigned int freqKHz) {
    long long v = (long long)freqKHz;
    if (v > INT_MAX) v = INT_MAX;
    return (unsigned int)((v + 500) / 1000);
}

static inline bool apply_correction_point_is_tail(const ApplyCorrectionRequest& q, int ci) {
    return q.hasLock && q.lockedTailMask[ci] && q.lockMHz > 0;
}

// A non-tail point whose intent is its OFFSET, asked exactly the way
// apply_verify_curve_targets() asks it.  Its MHz in `curvePointMHz` is only a
// projection over the base sampled after reset; when the driver re-reports that
// base (a cold GPU's curve moves by a whole VF bin between passes), chasing the
// projection writes an offset verification must then refuse.
static inline bool apply_correction_point_offset_is_intent(const ApplyCorrectionRequest& q, int ci) {
    return !apply_correction_point_is_tail(q, ci) && q.originalCurvePopulated[ci] &&
        curve_point_offset_is_intent(q.explicitCurveMask[ci], q.fromGpuOffset[ci] != 0,
                                     q.gpuPolicyViaCurveBatch);
}

// The stock base the driver implies for a point: live minus programmed.
static inline long long apply_correction_live_base_khz(const ApplyCorrectionReadback& rb, int ci) {
    return curve_point_stock_base_khz((long long)rb.freqKHz[ci],
                                      (long long)rb.programmedOffsetKHz[ci]);
}

// Offset that moves a point to `targetMHz` from its current base, unclamped.
static inline int apply_correction_required_delta_khz(const ApplyCorrectionReadback& rb,
                                                      int ci, unsigned int targetMHz) {
    long long delta = (long long)targetMHz * 1000LL - apply_correction_live_base_khz(rb, ci);
    if (delta > INT_MAX) delta = INT_MAX;
    if (delta < INT_MIN) delta = INT_MIN;
    return (int)delta;
}

// Whether verification accepts the point as it is.
static inline bool apply_correction_point_settled(const ApplyCorrectionRequest& q,
        const ApplyCorrectionReadback& rb, int ci, unsigned int targetMHz) {
    return curve_point_absolute_target_verified_over(
        [&](int i) { return rb.freqKHz[i]; }, ci, q.pointCount, targetMHz);
}

struct ApplyCorrectionPlan {
    bool haveCorrections;
    int tailFloorCount;
    int clampedCount;          // offsets the range clamp altered
    int firstClampedCi;        // -1 when none
    int firstClampedRequestKHz;
    int firstClampedResultKHz;
    int offsetIntentCount;     // non-tail points held at their requested offset
    int absoluteCount;         // non-tail points steered to a typed MHz
    int settledCount;          // of those, points that are where they belong already
};

// Offsets for one correction pass.  Every offset is recomputed ABSOLUTELY from
// the current readback (live - programmed recovers the stock base), never
// accumulated, and every non-tail point that has an original base goes through
// the one shared offset rule.  Locked-tail points beyond the anchor get the
// uniform FLATTEN floor: the driver ignores graduated tail deltas.
static inline ApplyCorrectionPlan apply_correction_plan_pass(
        const ApplyCorrectionRequest& q, const ApplyCorrectionReadback& rb,
        const VfOffsetRange& range, int* offsetsOut, bool* maskOut) {
    ApplyCorrectionPlan plan = {};
    plan.firstClampedCi = -1;
    auto clamp = [&](int ci, int requested) {
        bool altered = false;
        int v = vf_offset_range_clamp_khz(range, requested, &altered);
        if (altered) {
            if (plan.clampedCount == 0) {
                plan.firstClampedCi = ci;
                plan.firstClampedRequestKHz = requested;
                plan.firstClampedResultKHz = v;
            }
            plan.clampedCount++;
        }
        return v;
    };
    const int floorKHz = vf_offset_range_flatten_floor_khz(range);
    for (int ci = 0; ci < q.pointCount; ci++) {
        offsetsOut[ci] = 0;
        maskOut[ci] = false;
    }
    for (int ci = 0; ci < q.pointCount; ci++) {
        if (rb.freqKHz[ci] == 0) continue;
        const bool isTail = apply_correction_point_is_tail(q, ci);
        unsigned int targetMHz = 0;
        if (isTail) targetMHz = q.lockMHz;
        else if (q.hasCurvePoint[ci]) targetMHz = q.curvePointMHz[ci];
        else continue;
        if (!isTail && q.originalCurvePopulated[ci]) {
            CurvePointOffsetRequest want = {};
            want.fromGpuOffset = apply_correction_point_offset_is_intent(q, ci);
            want.gpuOffsetComponentKHz = q.targetOffsetKHz[ci];
            if (want.fromGpuOffset) plan.offsetIntentCount++;
            else plan.absoluteCount++;
            want.absoluteMHz = targetMHz;
            want.liveBaseKHz = apply_correction_live_base_khz(rb, ci);
            long long diff = curve_point_target_offset_khz(&want);
            if (diff > INT_MAX) diff = INT_MAX;
            if (diff < INT_MIN) diff = INT_MIN;
            offsetsOut[ci] = clamp(ci, (int)diff);
            // The readback is rounded to a clock step, so the base behind it is known
            // to one step only.  Aiming again at a point verification accepts moves it
            // by that error, and with many points one of them is off after every pass.
            if (!want.fromGpuOffset && apply_correction_point_settled(q, rb, ci, targetMHz)) {
                offsetsOut[ci] = rb.programmedOffsetKHz[ci];
                plan.settledCount++;
            }
        } else if (isTail && ci != q.lockCi) {
            offsetsOut[ci] = floorKHz;
            plan.tailFloorCount++;
        } else {
            offsetsOut[ci] = clamp(ci, apply_correction_required_delta_khz(rb, ci, targetMHz));
        }
        maskOut[ci] = true;
        plan.haveCorrections = true;
    }
    return plan;
}

enum ApplyCorrectionPointEvent {
    APPLY_CORRECTION_EVENT_NONE = 0,
    APPLY_CORRECTION_EVENT_TAIL_STUCK = 1 << 0,
    APPLY_CORRECTION_EVENT_TAIL_OUT_OF_RANGE = 1 << 1,
    APPLY_CORRECTION_EVENT_ACCEPTED_READBACK = 1 << 2,
    APPLY_CORRECTION_EVENT_STRICT_DIVERGED = 1 << 3,
};

// Per-point detail for the caller's log lines.  `events` is 0 for a point
// that converged exactly or was not examined.
struct ApplyCorrectionPointReport {
    int events;
    unsigned int actualMHz;
    unsigned int targetMHz;
    int errorKHz;
    int prevErrorKHz;          // INT_MAX before the first measurement
    int requiredDeltaKHz;
};

struct ApplyCorrectionPassStats {
    int converging, worsening, stuck, outOfRange;
    int acceptedNonTail, strictDiverged;
    int unconverged, improved;
    // Offset-intent points whose programmed offset is not the requested one
    // (typically a driver limit); the first is kept for the log line.
    int offsetIntentOff;
    int firstOffsetIntentOffCi;   // -1 when none
    int firstOffsetIntentProgrammedKHz;
    int firstOffsetIntentTargetKHz;
    bool fixedPoint;
};

// Start every point's error history as "never measured".
static inline void apply_correction_reset_history(int pointCount, int* prevErrorKHz) {
    for (int ci = 0; ci < pointCount; ci++) prevErrorKHz[ci] = INT_MAX;
}

// Classify one pass's readback.  Convergence here is EXACT equality, stricter
// than verification's tolerance on purpose: it drives the fixed-point exit,
// which the caller must test only AFTER verification (a fixed point can be the
// requested result within tolerance).  Updates `prevErrorKHz`, and lowers a
// derived non-tail target to its readback where acceptance applies.
static inline ApplyCorrectionPassStats apply_correction_classify_pass(
        const ApplyCorrectionRequest& q, const ApplyCorrectionReadback& rb,
        const VfOffsetRange& range, int correctionPass, int* prevErrorKHz,
        ApplyCorrectionPointReport* reports) {
    ApplyCorrectionPassStats s = {};
    s.firstOffsetIntentOffCi = -1;
    for (int ci = 0; ci < q.pointCount; ci++) {
        ApplyCorrectionPointReport* r = reports ? &reports[ci] : nullptr;
        if (r) *r = ApplyCorrectionPointReport{};
        if (!q.hasCurvePoint[ci]) continue;
        if (rb.freqKHz[ci] == 0) continue;
        if (apply_correction_point_offset_is_intent(q, ci)) {
            // Converged means "holds the requested offset"; its live MHz is
            // whatever the driver's base makes of that, and is never chased
            // nor accepted as a lowered target.
            const int programmed = rb.programmedOffsetKHz[ci];
            const int wanted = q.targetOffsetKHz[ci];
            if (programmed == wanted) continue;
            s.unconverged++;
            long long diff = (long long)programmed - (long long)wanted;
            if (diff < 0) diff = -diff;
            const int errorKHz = diff > INT_MAX ? INT_MAX : (int)diff;
            const int prev = prevErrorKHz[ci];
            if (prev != INT_MAX && errorKHz < prev) s.improved++;
            prevErrorKHz[ci] = errorKHz;
            if (s.offsetIntentOff++ == 0) {
                s.firstOffsetIntentOffCi = ci;
                s.firstOffsetIntentProgrammedKHz = programmed;
                s.firstOffsetIntentTargetKHz = wanted;
            }
            if (r) {
                r->actualMHz = apply_correction_display_mhz(rb.freqKHz[ci]);
                r->targetMHz = q.curvePointMHz[ci];
                r->errorKHz = errorKHz;
                r->prevErrorKHz = prev;
            }
            continue;
        }
        const bool tail = q.lockedTailMask[ci];
        const unsigned int actualMHz = apply_correction_display_mhz(rb.freqKHz[ci]);
        const unsigned int targetMHz = apply_correction_point_is_tail(q, ci)
            ? q.lockMHz : q.curvePointMHz[ci];
        if (actualMHz == targetMHz) continue;
        s.unconverged++;
        long long actualKHz = (long long)rb.freqKHz[ci];
        long long targetKHz = (long long)targetMHz * 1000LL;
        long long err = actualKHz > targetKHz ? actualKHz - targetKHz : targetKHz - actualKHz;
        const int errorKHz = err > INT_MAX ? INT_MAX : (int)err;
        const int prev = prevErrorKHz[ci];
        const int requiredDeltaKHz = apply_correction_required_delta_khz(rb, ci, targetMHz);
        const bool measured = prev != INT_MAX;
        if (measured && errorKHz < prev) s.improved++;
        int events = 0;
        bool diverged = range.known &&
            (requiredDeltaKHz < range.minKHz || requiredDeltaKHz > range.maxKHz);
        if (q.gpuPolicyViaCurveBatch && apply_correction_point_is_tail(q, ci)) {
            if (!diverged && measured && errorKHz < prev) {
                s.converging++;
            } else if (!diverged && measured && errorKHz == prev) {
                s.stuck++;
                diverged = true;
                events |= APPLY_CORRECTION_EVENT_TAIL_STUCK;
            } else if (!diverged && measured && errorKHz > prev) {
                s.worsening++;
                diverged = true;
            } else if (diverged) {
                s.outOfRange++;
                events |= APPLY_CORRECTION_EVENT_TAIL_OUT_OF_RANGE;
            } else {
                s.converging++;
            }
        } else if (diverged) {
            s.outOfRange++;
        }
        const bool userExplicitPoint = q.explicitCurveMask[ci] && !tail;
        // Only derived, lower readbacks may be accepted.  Since offset-intent
        // points are classified above, the apply produces no request shape that
        // reaches this (a non-typed point is always offset intent); it stays as
        // the conservative answer for a derived absolute, tested by 6516.
        const bool acceptNonTailReadback = !q.gpuPolicyViaCurveBatch
            && q.hasLock
            && !tail
            && q.lockMHz > 0
            && !userExplicitPoint
            && actualMHz <= targetMHz;
        if (acceptNonTailReadback) {
            s.acceptedNonTail++;
            events |= APPLY_CORRECTION_EVENT_ACCEPTED_READBACK;
            q.curvePointMHz[ci] = actualMHz;
        } else if (diverged) {
            s.strictDiverged++;
            events |= APPLY_CORRECTION_EVENT_STRICT_DIVERGED;
            prevErrorKHz[ci] = errorKHz;
        } else {
            prevErrorKHz[ci] = errorKHz;
        }
        if (r) {
            r->events = events;
            r->actualMHz = actualMHz;
            r->targetMHz = targetMHz;
            r->errorKHz = errorKHz;
            r->prevErrorKHz = prev;
            r->requiredDeltaKHz = requiredDeltaKHz;
        }
    }
    // Once no point improves, a pass with unchanged inputs writes the same
    // offsets and reads back the same frequencies: no later pass can help.
    s.fixedPoint = correctionPass > 0 && s.unconverged > 0 && s.improved == 0;
    return s;
}

struct ApplyCorrectionLoopOutcome {
    bool verified;
    bool budgetExhausted;
    bool fixedPoint;        // stopped because the last pass was a fixed point
    bool nothingToCorrect;  // a pass found no point to write
    int passesRun;          // passes that started (planned and, if any, wrote)
};

// The loop's control flow.  Callbacks, all taking the 0-based pass index:
//   mayStart(pass)   -> bool  time budget: may this pass start at all?
//   planWrite(pass)  -> bool  plan and write; false = nothing to correct
//   classify(pass)   -> bool  classify the new readback; true = fixed point
//   verify(pass)     -> bool  does the readback satisfy the request?
// Verification runs BEFORE the fixed-point exit; see the header comment.
template <typename MayStart, typename PlanWrite, typename Classify, typename Verify>
static ApplyCorrectionLoopOutcome apply_run_correction_loop(int maxPasses,
        MayStart mayStart, PlanWrite planWrite, Classify classify, Verify verify) {
    ApplyCorrectionLoopOutcome out = {};
    for (int pass = 0; pass < maxPasses; pass++) {
        if (!mayStart(pass)) {
            out.budgetExhausted = true;
            break;
        }
        out.passesRun = pass + 1;
        if (!planWrite(pass)) {
            out.nothingToCorrect = true;
            break;
        }
        const bool fixedPoint = classify(pass);
        if (verify(pass)) {
            out.verified = true;
            out.fixedPoint = fixedPoint;
            break;
        }
        if (fixedPoint) {
            out.fixedPoint = true;
            break;
        }
    }
    return out;
}

// The boost tally behind the outcome severity and the "N of M boost points
// matched" summary, measured on the FINAL readback (after any correction) with
// verification's choice of quantity: an offset-intent point by its programmed
// offset, a typed point by its MHz.  It used to be taken right after the first
// batch, before correction, and judged typed points by an offset computed over
// the reset-time base -- so a correction that fixed a point still reported it
// unmatched, and a typed point that verified by MHz could count as failed.
// A point counts matched only when it holds its target (offset within 12 MHz,
// or MHz within `toleranceMHz(ci)`); a driver-limited offset that verification
// accepts as safe still counts unmatched here, because "committed something
// close to the request" is exactly what this tally reports.  Locked-tail points
// are the flatten tally's business and are skipped.  "User" counts exclude
// points that are not boosted (offset-intent target 0) or sit below 500 MHz.
struct ApplyBoostTally {
    int applied, failed;
    int userApplied, userFailed;
    int firstFailedCi;                 // -1 when none
    unsigned int firstFailedActualMHz;
    int firstFailedProgrammedKHz;
    int firstFailedTargetOffsetKHz;
    unsigned int firstFailedTargetMHz;
    bool firstFailedOffsetIntent;
};

template <typename ToleranceMHz>
static inline ApplyBoostTally apply_correction_boost_tally(const ApplyCorrectionRequest& q,
        const ApplyCorrectionReadback& rb, ToleranceMHz toleranceMHz) {
    ApplyBoostTally t = {};
    t.firstFailedCi = -1;
    for (int ci = 0; ci < q.pointCount; ci++) {
        if (!q.hasCurvePoint[ci] || rb.freqKHz[ci] == 0) continue;
        if (q.hasLock && q.lockedTailMask[ci]) continue;
        const unsigned int actualMHz = apply_correction_display_mhz(rb.freqKHz[ci]);
        const bool offsetIntent = apply_correction_point_offset_is_intent(q, ci);
        bool matched = false;
        bool userRelevant = actualMHz >= 500;
        if (offsetIntent) {
            long long diff = (long long)rb.programmedOffsetKHz[ci] - (long long)q.targetOffsetKHz[ci];
            if (diff < 0) diff = -diff;
            matched = diff <= 12000;
            userRelevant = userRelevant && q.targetOffsetKHz[ci] != 0;
        } else {
            const unsigned int target = q.curvePointMHz[ci];
            const unsigned int delta = actualMHz > target ? actualMHz - target : target - actualMHz;
            matched = delta <= (unsigned int)toleranceMHz(ci);
        }
        if (matched) {
            t.applied++;
            if (userRelevant) t.userApplied++;
            continue;
        }
        t.failed++;
        if (userRelevant) t.userFailed++;
        if (t.firstFailedCi < 0) {
            t.firstFailedCi = ci;
            t.firstFailedActualMHz = actualMHz;
            t.firstFailedProgrammedKHz = rb.programmedOffsetKHz[ci];
            t.firstFailedTargetOffsetKHz = q.targetOffsetKHz[ci];
            t.firstFailedTargetMHz = q.curvePointMHz[ci];
            t.firstFailedOffsetIntent = offsetIntent;
        }
    }
    return t;
}

// Where a point is meant to sit for the flat-tail check.  A tail point: the
// lock.  A typed point: its MHz.  An offset-intent point: its requested offset
// over the stock base the driver reports NOW (live minus programmed) -- its
// stored MHz is a projection over an earlier base, and on a cold board that
// base sits a VF bin or more away, which would fail (or pass) the check on a
// number the apply never asked the driver for.
static inline unsigned int apply_correction_monotonic_target_mhz(
        const ApplyCorrectionRequest& q, const ApplyCorrectionReadback& rb, int ci) {
    if (q.lockedTailMask[ci]) return q.lockMHz;
    if (q.offsetInVfTable && apply_correction_point_offset_is_intent(q, ci)) {
        long long kHz = apply_correction_live_base_khz(rb, ci) + (long long)q.targetOffsetKHz[ci];
        if (kHz < 0) kHz = 0;
        if (kHz > UINT_MAX) kHz = UINT_MAX;
        return apply_correction_display_mhz((unsigned int)kHz);
    }
    return q.curvePointMHz[ci];
}

// A FLATTEN/NONE lock must keep a flat tail: a tail point whose predecessor's
// target is above the lock would force the driver to raise the plateau.
// Returns the first violating point index, or -1; `previousTargetOut` gets the
// predecessor target that caused it.
static inline int apply_correction_tail_monotonic_violation(
        const ApplyCorrectionRequest& q, const ApplyCorrectionReadback& rb,
        unsigned int* previousTargetOut) {
    unsigned int lastTargetMHz = 0;
    if (previousTargetOut) *previousTargetOut = 0;
    for (int ci = 0; ci < q.pointCount; ci++) {
        if (!rb.freqKHz[ci] || !q.hasCurvePoint[ci]) continue;
        const unsigned int currentTarget = apply_correction_monotonic_target_mhz(q, rb, ci);
        if (q.lockedTailMask[ci] && ci > 0 && lastTargetMHz > currentTarget) {
            if (previousTargetOut) *previousTargetOut = lastTargetMHz;
            return ci;
        }
        lastTargetMHz = currentTarget;
    }
    return -1;
}

#endif  // GREEN_CURVE_APPLY_CORRECTION_POLICY_H
