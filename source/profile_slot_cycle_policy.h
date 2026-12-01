// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Quick profile slot switching, shared by the Linux TUI footer and the
// Windows profile row.  Pure, so the wrap-around and the empty-slot skip are
// covered by the regression harness on every host.
#ifndef GREEN_CURVE_PROFILE_SLOT_CYCLE_POLICY_H
#define GREEN_CURVE_PROFILE_SLOT_CYCLE_POLICY_H

// One step through 1..count, wrapping at both ends.  An out-of-range current
// slot is treated as slot 1, so a stale selection can never step outside the
// bank.  Returns 0 only when count < 1.
static inline int profile_slot_cycle(int current, int delta, int count) {
    if (count < 1) return 0;
    if (current < 1 || current > count) current = 1;
    int zeroBased = (current - 1 + delta) % count;
    if (zeroBased < 0) zeroBased += count;
    return zeroBased + 1;
}

// The next SAVED slot in `direction` (negative: previous, otherwise next),
// wrapping and skipping empty slots.  `saved` is indexed 1..count (index 0 is
// ignored).  The current slot is the last candidate, so with one saved slot a
// quick switch reloads it rather than doing nothing.  Returns 0 when no slot
// holds a profile, which the callers report instead of loading.
static inline int profile_slot_cycle_saved(int current, int direction,
                                           int count, const bool* saved) {
    if (count < 1 || !saved) return 0;
    const int step = direction < 0 ? -1 : 1;
    int candidate = current;
    for (int i = 0; i < count; ++i) {
        candidate = profile_slot_cycle(candidate, step, count);
        if (saved[candidate]) return candidate;
    }
    return 0;
}

#endif  // GREEN_CURVE_PROFILE_SLOT_CYCLE_POLICY_H
