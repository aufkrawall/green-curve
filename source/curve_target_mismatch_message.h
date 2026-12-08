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

#include "vf_stock_drift_policy.h"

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
        if (appliedKHz < 0) {
            snprintf(out, outSize,
                "%s stays at %u MHz instead of %u MHz: the driver lowers it only %d MHz below"
                " its stock %u MHz, although %+d MHz is programmed",
                label, m.actualMHz, m.targetMHz, -curve_target_mismatch_mhz(appliedKHz),
                (unsigned int)curve_target_mismatch_mhz(baseKHz),
                curve_target_mismatch_mhz(m.programmedKHz));
        } else {
            snprintf(out, outSize,
                "%s stays at %u MHz instead of %u MHz: the driver did not lower it below"
                " its stock %u MHz, although %+d MHz is programmed",
                label, m.actualMHz, m.targetMHz,
                (unsigned int)curve_target_mismatch_mhz(baseKHz),
                curve_target_mismatch_mhz(m.programmedKHz));
        }
        return;
    }
    // The point already carries a range limit and the target was inside the
    // range over the stock clock read before the write: the stock clock moved
    // by the time the driver applied it (vf_stock_drift_policy.h).  The driver
    // applied the whole offset here, so live - programmed is the stock clock
    // it used.  Name the clock that keeps the headroom from the new limit.
    const long long margin = VF_STOCK_DRIFT_MARGIN_KHZ;
    const long long movedKHz = m.liveKHz - m.programmedKHz;
    const bool atMax = m.rangeKnown && m.programmedKHz >= m.rangeMaxKHz &&
        m.actualMHz < m.targetMHz && requiredKHz <= m.rangeMaxKHz;
    const bool atMin = m.rangeKnown && m.programmedKHz <= m.rangeMinKHz &&
        m.actualMHz > m.targetMHz && requiredKHz >= m.rangeMinKHz;
    if (atMax || atMin) {
        const char* reached = atMax ? "reached only" : "stays at";
        const long long holdKHz = atMax ? movedKHz + m.rangeMaxKHz - margin
                                        : movedKHz + m.rangeMinKHz + margin;
        char stockText[96] = {};
        if (m.stockKnown && curve_target_mismatch_mhz(movedKHz) != curve_target_mismatch_mhz(baseKHz))
            snprintf(stockText, sizeof(stockText), "its stock clock %s from %u to %u MHz",
                movedKHz < baseKHz ? "fell" : "rose",
                (unsigned int)curve_target_mismatch_mhz(baseKHz),
                (unsigned int)curve_target_mismatch_mhz(movedKHz));
        else
            snprintf(stockText, sizeof(stockText), "its stock clock was %u MHz",
                (unsigned int)curve_target_mismatch_mhz(movedKHz));
        snprintf(out, outSize,
            "%s %s %u MHz instead of %u MHz: it already carries the %+d MHz %s, and %s during"
            " the Apply (it drifts with temperature). %s %u MHz holds there",
            label, reached, m.actualMHz, m.targetMHz,
            curve_target_mismatch_mhz(atMax ? m.rangeMaxKHz : m.rangeMinKHz),
            atMax ? "maximum" : "minimum", stockText, atMax ? "At most" : "At least",
            holdKHz > 0 ? (unsigned int)curve_target_mismatch_mhz(holdKHz) : 0u);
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
