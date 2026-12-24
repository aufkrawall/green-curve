// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Reading one logical record from a file this process holds no writer's lock
// for: the shared profile bank, in an unelevated process. Its writers replace
// the whole file by rename, so every single read sees one version, but the
// many reads that make up a profile can straddle a replacement.
//
// The file's identity (volume, file id, size, last write) is taken before and
// after the reads. Equal identities mean no replacement lay between them, so
// the record is one version; otherwise the whole read runs again. There is no
// delay between passes: a publication is a handful of replacements, and a file
// that keeps changing is reported instead of being read half and half.

#ifndef GREEN_CURVE_CONFIG_STABLE_READ_POLICY_H
#define GREEN_CURVE_CONFIG_STABLE_READ_POLICY_H

#define CONFIG_STABLE_READ_MAX_PASSES 16

struct ConfigStableReadResult {
    bool stable;  // `value` was read from one version of the file
    bool value;   // what the read itself returned
    int passes;
};

template <class StampFn, class EqualFn, class ReadFn>
static inline ConfigStableReadResult config_stable_read(int maxPasses, StampFn stamp,
                                                        EqualFn equal, ReadFn read) {
    ConfigStableReadResult result = {false, false, 0};
    auto before = stamp();
    while (result.passes < maxPasses) {
        ++result.passes;
        result.value = read();
        auto after = stamp();
        if (equal(before, after)) {
            result.stable = true;
            return result;
        }
        before = after;
    }
    result.value = false;
    return result;
}

#endif  // GREEN_CURVE_CONFIG_STABLE_READ_POLICY_H
