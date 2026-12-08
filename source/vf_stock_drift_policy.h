// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_VF_STOCK_DRIFT_POLICY_H
#define GREEN_CURVE_VF_STOCK_DRIFT_POLICY_H

// How far a VF point's stock clock may move between the read a plan is made
// from and the moment the driver applies the write.  Pure.
//
// Every limit of a lock window is a stock clock plus an offset limit: the top
// is the anchor's stock + the range maximum, the bottom the anchor's stock +
// the range minimum or the highest tail point's stock + the measured tail
// depth (vf_tail_floor_policy.h).  The stock clock is not fixed.  RTX 5070,
// 2026-12-08: 825 mV read 1509.666 and 1507 MHz on two idle reads, and
// 1497 MHz within the very Apply that wrote +1000 MHz on it (the GPU had
// dropped to its idle memory clock), so the 2507 MHz flat tail the window
// offered verified at 2497 MHz and the Apply was undone.  925 mV flat tails
// alternate between 2947 and 2962 MHz.  A clock planned exactly at a limit
// therefore misses by that drift as often as not.
//
// The windows the user is shown and offered keep this headroom inside each
// limit (curve_plan_hold_window(), curve_anchor_window_describe()), and a
// request closer than this to a limit is flagged before Apply instead of
// refused: it may still hold, and the hard limit stays the planner's.
//
// Over a curve that carries offsets, the stock clocks are only estimated
// (vf_stock_base_policy.h: a stock snapshot of this GPU aligned to the live
// temperature, or a clean point's live - offset).  That estimate keeps up to
// ~2 bins of error (its own cache tolerance is 15 MHz, plus the alignment),
// so an estimate-based offer is made only for a request that misses an
// estimated limit by more than VF_STOCK_ESTIMATE_MARGIN_KHZ, and the clocks it
// offers keep that much more headroom (curve_plan_hold_margin_mhz()).

enum {
    // One observed temperature bin between reads on the same GPU.
    VF_STOCK_DRIFT_MARGIN_KHZ = 15000,
    // Error allowed for an estimated stock clock (about two bins).
    VF_STOCK_ESTIMATE_MARGIN_KHZ = 30000,
};

#endif  // GREEN_CURVE_VF_STOCK_DRIFT_POLICY_H
