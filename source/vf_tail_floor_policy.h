// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_VF_TAIL_FLOOR_POLICY_H
#define GREEN_CURVE_VF_TAIL_FLOOR_POLICY_H

// The effective flatten-tail floor: how far below its stock clock the driver
// actually lets a VF point go.  Pure; shared by the Windows apply, the GUI and
// the tests.
//
// FLATTEN writes one uniform offset (the VF range minimum: -2500 MHz whenever
// the scalar range permits negative offsets, vf_offset_range_policy.h) on every
// tail point and relies on the driver's monotonic rule to collapse the tail
// onto the anchor.  The driver accepts that value and reads it back unchanged,
// but on Blackwell (RTX 5070, 2026-12-08) every tail point dropped only
// ~1005 MHz below stock -- 875 mV 2205 -> 1200, 920 mV 2452 -> 1447,
// 1240 mV 3187 -> 2182 MHz -- so a flatten below ~2182 MHz left the upper tail
// standing whatever voltage it was anchored at.  Pascal GP102 honoured the full
// -2500 MHz.  No driver API reports the effective depth, so it is measured from
// an apply's own readback against its post-reset stock baseline and kept per
// VF topology and driver build.  The planner then judges the tail with the
// measured depth instead of the accepted one (curve_feasibility_plan.h).
//
// The measurement never widens anything: a measured floor can only be
// shallower than the range minimum, and vf_tail_floor_effective_khz() never
// returns a value below the range.

#include <ctype.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    // Unclamped tail points needed before a depth counts as measured.
    VF_TAIL_FLOOR_MIN_SAMPLES = 3,
    // A depth this much shallower than the written offset is a driver limit,
    // not bin quantization (two 15 MHz Blackwell temperature bins).
    VF_TAIL_FLOOR_LIMITED_SLACK_KHZ = 30000,
    // A tail point within this of the plateau collapsed onto it and carries
    // no depth evidence (the strict lock-tail verification tolerance).
    VF_TAIL_FLOOR_PLATEAU_TOL_KHZ = 8000,
    // Shared bounds for both config.ini persistence and protocol v41 wire
    // validation so a record loaded from disk is never rejected on the wire.
    VF_TAIL_FLOOR_MIN_WRITTEN_KHZ = -10000000,
    VF_TAIL_FLOOR_MAX_SAMPLES = 1024,
};

struct VfTailFloorMeasurement {
    bool measured;            // enough unclamped tail points carried the written offset
    bool driverLimited;       // and they sit clearly above stock + written offset
    int samples;
    int collapsedOnPlateau;   // tail points that reached the plateau (no depth evidence)
    int skippedNotWritten;    // tail points whose programmed offset is not the written one
    long long writtenKHz;
    long long effectiveMinKHz;  // median (live - stock) over the samples
    long long shallowestKHz;    // spread of the samples, for the log
    long long deepestKHz;
    long long reachedKHz;       // highest tail readback: the lowest plateau this tail held
    int reachedCi;
    int firstSampleCi;
};

static inline long long vf_tail_floor_median(long long* values, int count) {
    if (!values || count <= 0) return 0;
    for (int i = 1; i < count; ++i) {
        const long long key = values[i];
        int j = i - 1;
        while (j >= 0 && values[j] > key) {
            values[j + 1] = values[j];
            --j;
        }
        values[j + 1] = key;
    }
    return values[count / 2];
}

// Measure the depth from one flatten write.  `stockKHz` is the apply's
// post-reset baseline (unshaped, so it IS the stock curve), `liveKHz` and
// `programmedKHz` the readback after the write, `tailMask` the locked tail
// (anchor included; the anchor itself is skipped).  Only points that carry
// exactly the written offset and did not collapse onto the plateau count.
static inline VfTailFloorMeasurement vf_tail_floor_measure(
    const int* stockKHz, const unsigned int* liveKHz, const int* programmedKHz,
    const bool* tailMask, int count, int anchorCi, long long plateauKHz,
    long long writtenKHz) {
    VfTailFloorMeasurement m = {};
    m.writtenKHz = writtenKHz;
    m.reachedCi = -1;
    m.firstSampleCi = -1;
    if (!stockKHz || !liveKHz || !programmedKHz || !tailMask || count <= 0 ||
        anchorCi < 0 || writtenKHz >= 0) return m;
    long long deltas[256] = {};
    const int capacity = (int)(sizeof(deltas) / sizeof(deltas[0]));
    for (int ci = anchorCi + 1; ci < count; ++ci) {
        if (!tailMask[ci] || stockKHz[ci] <= 0 || liveKHz[ci] == 0) continue;
        const long long live = (long long)liveKHz[ci];
        if (live > m.reachedKHz) {
            m.reachedKHz = live;
            m.reachedCi = ci;
        }
        if ((long long)programmedKHz[ci] != writtenKHz) {
            ++m.skippedNotWritten;
            continue;
        }
        if (live <= plateauKHz + VF_TAIL_FLOOR_PLATEAU_TOL_KHZ) {
            ++m.collapsedOnPlateau;
            continue;
        }
        const long long delta = live - (long long)stockKHz[ci];
        if (m.samples == 0) {
            m.shallowestKHz = delta;
            m.deepestKHz = delta;
            m.firstSampleCi = ci;
        }
        if (delta > m.shallowestKHz) m.shallowestKHz = delta;
        if (delta < m.deepestKHz) m.deepestKHz = delta;
        if (m.samples < capacity) deltas[m.samples] = delta;
        ++m.samples;
    }
    if (m.samples < VF_TAIL_FLOOR_MIN_SAMPLES) return m;
    m.measured = true;
    m.effectiveMinKHz = vf_tail_floor_median(deltas,
        m.samples < capacity ? m.samples : capacity);
    m.driverLimited = m.effectiveMinKHz < 0 &&
        m.effectiveMinKHz > writtenKHz + VF_TAIL_FLOOR_LIMITED_SLACK_KHZ;
    return m;
}

// The learned depth for one GPU: VF topology (voltages and membership, never
// frequencies, vf_floor_topology_key() with generation 0) and driver build.
struct VfTailFloor {
    bool valid;
    int effectiveMinKHz;   // < 0, shallower than writtenKHz
    int writtenKHz;        // the uniform offset the measurement wrote
    int samples;
    unsigned int topologyKey;
    unsigned int driverVersionMs;
    unsigned int driverVersionLs;
};

static inline bool vf_tail_floor_record_sane(const VfTailFloor& f) {
    return f.valid && f.effectiveMinKHz < 0 && f.writtenKHz < 0 &&
        f.writtenKHz >= VF_TAIL_FLOOR_MIN_WRITTEN_KHZ &&
        f.effectiveMinKHz > f.writtenKHz &&
        f.samples >= VF_TAIL_FLOOR_MIN_SAMPLES &&
        f.samples <= VF_TAIL_FLOOR_MAX_SAMPLES;
}

static inline bool vf_tail_floor_matches(const VfTailFloor& f, unsigned int topologyKey,
    unsigned int driverVersionMs, unsigned int driverVersionLs) {
    return vf_tail_floor_record_sane(f) && f.topologyKey == topologyKey &&
        f.driverVersionMs == driverVersionMs && f.driverVersionLs == driverVersionLs;
}

enum VfTailFloorUpdate {
    VF_TAIL_FLOOR_UPDATE_NONE = 0,     // no evidence either way: keep what is stored
    VF_TAIL_FLOOR_UPDATE_LEARNED = 1,  // a driver limit was measured: store it
    VF_TAIL_FLOOR_UPDATE_CLEARED = 2,  // the written depth took effect: forget a stored limit
};

static inline const char* vf_tail_floor_update_name(VfTailFloorUpdate u) {
    switch (u) {
        case VF_TAIL_FLOOR_UPDATE_LEARNED: return "learned";
        case VF_TAIL_FLOOR_UPDATE_CLEARED: return "cleared";
        default: return "unchanged";
    }
}

// Fold one measurement into the stored record for the same GPU.
static inline VfTailFloorUpdate vf_tail_floor_update(VfTailFloor* stored,
    const VfTailFloorMeasurement& m, unsigned int topologyKey,
    unsigned int driverVersionMs, unsigned int driverVersionLs) {
    if (!stored || !m.measured) return VF_TAIL_FLOOR_UPDATE_NONE;
    if (!m.driverLimited) {
        // Clear a stored limit only when the written negative depth actually
        // took effect.  A non-negative median (e.g. driver ignored the write
        // or stock rose) is not proof that the written floor holds.
        if (m.effectiveMinKHz >= 0 ||
            m.effectiveMinKHz > m.writtenKHz + VF_TAIL_FLOOR_LIMITED_SLACK_KHZ)
            return VF_TAIL_FLOOR_UPDATE_NONE;
        const bool had = vf_tail_floor_matches(*stored, topologyKey, driverVersionMs,
                                               driverVersionLs);
        if (!had) return VF_TAIL_FLOOR_UPDATE_NONE;
        *stored = VfTailFloor{};
        return VF_TAIL_FLOOR_UPDATE_CLEARED;
    }
    if (m.effectiveMinKHz < INT_MIN || m.writtenKHz < INT_MIN) return VF_TAIL_FLOOR_UPDATE_NONE;
    VfTailFloor f = {};
    f.valid = true;
    f.effectiveMinKHz = (int)m.effectiveMinKHz;
    f.writtenKHz = (int)m.writtenKHz;
    f.samples = m.samples;
    f.topologyKey = topologyKey;
    f.driverVersionMs = driverVersionMs;
    f.driverVersionLs = driverVersionLs;
    if (!vf_tail_floor_record_sane(f)) return VF_TAIL_FLOOR_UPDATE_NONE;
    *stored = f;
    return VF_TAIL_FLOOR_UPDATE_LEARNED;
}

// Persistence: one config value, "1,<topology hex>,<driver ms>,<driver ls>,
// <effective kHz>,<written kHz>,<samples>".  Anything else -- another version,
// trailing text, an insane record -- parses as nothing stored.
static inline bool vf_tail_floor_format(const VfTailFloor& f, char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    if (!vf_tail_floor_record_sane(f)) return false;
    const int n = snprintf(out, outSize, "1,%08x,%u,%u,%d,%d,%d", f.topologyKey,
        f.driverVersionMs, f.driverVersionLs, f.effectiveMinKHz, f.writtenKHz, f.samples);
    if (n <= 0 || (size_t)n >= outSize) {
        out[0] = 0;
        return false;
    }
    return true;
}

// One bounded field and its separator; strtoll saturates instead of
// overflowing, and the bounds reject the saturated value.
static inline bool vf_tail_floor_parse_field(const char** p, int base, long long lo,
                                             long long hi, char separator, long long* out) {
    const char* s = *p;
    if (!s || !*s || *s == ',' || *s == '+' || isspace((unsigned char)*s)) return false;
    char* end = nullptr;
    const long long v = strtoll(s, &end, base);
    if (end == s || v < lo || v > hi || *end != separator) return false;
    *out = v;
    *p = separator ? end + 1 : end;
    return true;
}

static inline bool vf_tail_floor_parse(const char* text, VfTailFloor* out) {
    if (!text || !out) return false;
    *out = VfTailFloor{};
    long long version = 0, key = 0, ms = 0, ls = 0, effective = 0, written = 0, samples = 0;
    const char* p = text;
    if (!vf_tail_floor_parse_field(&p, 10, 1, 1, ',', &version) ||
        !vf_tail_floor_parse_field(&p, 16, 0, UINT_MAX, ',', &key) ||
        !vf_tail_floor_parse_field(&p, 10, 0, UINT_MAX, ',', &ms) ||
        !vf_tail_floor_parse_field(&p, 10, 0, UINT_MAX, ',', &ls) ||
        !vf_tail_floor_parse_field(&p, 10, INT_MIN, INT_MAX, ',', &effective) ||
        !vf_tail_floor_parse_field(&p, 10, INT_MIN, INT_MAX, ',', &written) ||
        !vf_tail_floor_parse_field(&p, 10, 0, INT_MAX, 0, &samples)) return false;
    VfTailFloor f = {};
    f.valid = true;
    f.topologyKey = (unsigned int)key;
    f.driverVersionMs = (unsigned int)ms;
    f.driverVersionLs = (unsigned int)ls;
    f.effectiveMinKHz = (int)effective;
    f.writtenKHz = (int)written;
    f.samples = (int)samples;
    if (!vf_tail_floor_record_sane(f)) return false;
    *out = f;
    return true;
}

// The depth the planner judges a uniform-minimum tail with: the range minimum,
// or the measured floor when that is shallower.  `measuredKHz` 0 = none.
static inline long long vf_tail_floor_effective_khz(long long rangeMinKHz,
                                                    long long measuredKHz) {
    if (measuredKHz < 0 && measuredKHz > rangeMinKHz) return measuredKHz;
    return rangeMinKHz;
}

// Whether a process should read the stored flatten-tail depth (its place is
// gpu_record_store_policy.h's): only once per store path (strcmp fast path, zero steady-state I/O), and
// never in a GUI client that adopts the service's published value.
static inline bool vf_tail_floor_should_load_from_config(bool adopted, const char* configPath,
                                                         const char* loadedFrom) {
    if (adopted || !configPath || !configPath[0]) return false;
    if (loadedFrom && strcmp(loadedFrom, configPath) == 0) return false;
    return true;
}

#endif  // GREEN_CURVE_VF_TAIL_FLOOR_POLICY_H
