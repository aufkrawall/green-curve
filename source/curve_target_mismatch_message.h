// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_CURVE_TARGET_MISMATCH_MESSAGE_H
#define GREEN_CURVE_CURVE_TARGET_MISMATCH_MESSAGE_H

// The user text for a VF point that did not verify after a write.  Pure.
//
// It used to derive the point's base as "live minus programmed offset".  That
// is the stock clock only when the driver applied the whole programmed offset.
// On a flatten tail it does not (vf_tail_floor_policy.h): a point programmed
// -2500 MHz that the driver held at stock - 1005 MHz yielded a "base" of
// 3700 MHz for a 2205 MHz point and the claim that it needed -2538 MHz, in
// kHz, against a range the user cannot act on.  With the apply's post-reset
// stock baseline the message now says what actually happened, in MHz.

#include <stdio.h>

struct CurveTargetMismatch {
    int ci;
    bool lockTail;
    unsigned int voltMV;
    unsigned int actualMHz;
    unsigned int targetMHz;
    bool stockKnown;          // stockKHz is the apply's post-reset stock baseline
    long long stockKHz;
    long long liveKHz;        // the readback that missed
    long long programmedKHz;  // the offset the driver reports as programmed
    bool rangeKnown;
    int rangeMinKHz;
    int rangeMaxKHz;
};

enum { CURVE_TARGET_MISMATCH_DRIVER_SLACK_KHZ = 30000 };

static inline int curve_target_mismatch_mhz(long long kHz) {
    const long long r = kHz >= 0 ? (kHz + 500) / 1000 : -((-kHz + 500) / 1000);
    if (r > 2000000000LL) return 2000000000;
    if (r < -2000000000LL) return -2000000000;
    return (int)r;
}

static inline void curve_target_mismatch_format(const CurveTargetMismatch& m,
                                                char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    char label[64] = {};
    if (m.lockTail) snprintf(label, sizeof(label), "The flat tail point at %u mV", m.voltMV);
    else snprintf(label, sizeof(label), "VF point %d at %u mV", m.ci, m.voltMV);
    const char* baseWord = m.stockKnown ? "stock" : "base";
    const long long baseKHz = m.stockKnown ? m.stockKHz : m.liveKHz - m.programmedKHz;
    const long long requiredKHz = (long long)m.targetMHz * 1000 - baseKHz;
    const long long appliedKHz = m.liveKHz - baseKHz;
    // The driver kept the point well above stock + programmed offset: say so
    // instead of inventing a range violation.
    if (m.stockKnown && m.programmedKHz < 0 && m.actualMHz > m.targetMHz &&
        appliedKHz > m.programmedKHz + CURVE_TARGET_MISMATCH_DRIVER_SLACK_KHZ) {
        snprintf(out, outSize,
            "%s stays at %u MHz instead of %u MHz: the driver lowers it only %d MHz below"
            " its stock %u MHz, although %+d MHz is programmed",
            label, m.actualMHz, m.targetMHz, -curve_target_mismatch_mhz(appliedKHz),
            (unsigned int)curve_target_mismatch_mhz(baseKHz),
            curve_target_mismatch_mhz(m.programmedKHz));
        return;
    }
    if (m.rangeKnown && requiredKHz < m.rangeMinKHz) {
        snprintf(out, outSize,
            "%s cannot reach %u MHz: that is %d MHz below its %s %u MHz, beyond the %+d MHz"
            " minimum (it is at %u MHz)",
            label, m.targetMHz, -curve_target_mismatch_mhz(requiredKHz), baseWord,
            (unsigned int)curve_target_mismatch_mhz(baseKHz),
            curve_target_mismatch_mhz(m.rangeMinKHz), m.actualMHz);
        return;
    }
    if (m.rangeKnown && requiredKHz > m.rangeMaxKHz) {
        snprintf(out, outSize,
            "%s cannot reach %u MHz: that is %d MHz above its %s %u MHz, beyond the %+d MHz"
            " maximum (it is at %u MHz)",
            label, m.targetMHz, curve_target_mismatch_mhz(requiredKHz), baseWord,
            (unsigned int)curve_target_mismatch_mhz(baseKHz),
            curve_target_mismatch_mhz(m.rangeMaxKHz), m.actualMHz);
        return;
    }
    snprintf(out, outSize, "%s verified at %u MHz instead of the requested %u MHz",
        label, m.actualMHz, m.targetMHz);
}

#endif  // GREEN_CURVE_CURVE_TARGET_MISMATCH_MESSAGE_H
