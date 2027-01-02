// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// unverified_domains_policy.h -- which settings of the retained intent nobody
// confirmed on the GPU, and what a successful Apply confirms of them.
//
// A failed write, or a suspend whose restore did not run, leaves settings that
// are wanted but not in force. They stay marked per domain until a write of
// that domain succeeds: a fan change says nothing about the power limit.
// Pure; shared by the Windows service, the Linux daemon and the tests.

#ifndef GREEN_CURVE_UNVERIFIED_DOMAINS_POLICY_H
#define GREEN_CURVE_UNVERIFIED_DOMAINS_POLICY_H

#include "service_protocol.h"

static const gc_u32 UNVERIFIED_GRAPHICS_DOMAINS = SERVICE_MUTATION_DOMAIN_GPU_OFFSET |
    SERVICE_MUTATION_DOMAIN_VF_CURVE | SERVICE_MUTATION_DOMAIN_LOCK;

// Every domain a request writes: with a GPU offset that rides on the curve, and
// the graphics settings a baseline reset clears (never memory).
static inline gc_u32 unverified_request_domains(const DesiredSettings& d) {
    gc_u32 domains = service_desired_mutation_domains(&d) &
        ~(gc_u32)SERVICE_MUTATION_DOMAIN_RESET_BASELINE;
    if (d.hasGpuOffset) domains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
    if (d.resetOcBeforeApply) domains |= UNVERIFIED_GRAPHICS_DOMAINS;
    return domains;
}

// What stays unverified once `d`, the request as written to the hardware, has
// succeeded.  A sparse point update rewrites the points it owns, which settles a curve a
// suspend cleared but not one a failed write may have left at any value.
static inline gc_u32 unverified_after_apply(gc_u32 unverified, gc_u32 failedWrites,
                                            const DesiredSettings& d) {
    gc_u32 written = unverified_request_domains(d);
    if (!d.resetOcBeforeApply && (failedWrites & SERVICE_MUTATION_DOMAIN_VF_CURVE) != 0 &&
        d.applicationScope == DESIRED_SCOPE_UPDATE_INCLUDED)
        written &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_VF_CURVE;
    return unverified & ~written;
}

// The part of the retained intent that is in force. What is not must not look
// applied, and an editor must not carry it along unseen.
static inline DesiredSettings intent_in_force(const DesiredSettings& retained, gc_u32 unverified) {
    DesiredSettings d = retained;
    if (unverified & UNVERIFIED_GRAPHICS_DOMAINS) {
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            d.hasCurvePoint[ci] = 0;
            d.curvePointMHz[ci] = 0;
            d.curvePointFromGpuOffset[ci] = 0;
            d.curvePointCaptured[ci] = 0;
            d.curvePointCapturedOffsetHz[ci] = 0;
        }
        d.hasLock = 0;
        d.lockCi = -1;
        d.lockMHz = 0;
        d.lockMode = LOCK_MODE_NONE;
        d.lockTracksAnchor = 1;
        d.hasGpuOffset = 0;
        d.gpuOffsetMHz = 0;
        d.gpuOffsetExcludeLowCount = 0;
        d.authoring = {};
    }
    if (unverified & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) {
        d.hasMemOffset = 0;
        d.memOffsetMHz = 0;
        d.memOffsetPrecise = 0;
        d.memOffsetSurface = 0;
        d.memOffsetHz = 0;
    }
    if (unverified & SERVICE_MUTATION_DOMAIN_POWER) {
        d.hasPowerLimit = 0;
        d.powerLimitPct = 100;
        d.powerLimitRatio = 0;
        d.powerRatioNumerator = 0;
        d.powerRatioDenominator = 0;
    }
    if (unverified & SERVICE_MUTATION_DOMAIN_XBAR) d.hasXbarOffsetKhz = d.hasXbarMsvddOffsetUv = 0;
    if (unverified & SERVICE_MUTATION_DOMAIN_SYS_CLK) d.hasSysClkOffsetKhz = 0;
    if (unverified & SERVICE_MUTATION_DOMAIN_VIDEO_CLK) d.hasVideoClkOffsetKhz = 0;
    return d;
}

#endif  // GREEN_CURVE_UNVERIFIED_DOMAINS_POLICY_H
