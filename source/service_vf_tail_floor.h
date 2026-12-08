// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Protocol v41 wire record, split out of service_protocol.h (size ratchet);
// included by it right before ServiceSnapshot, which carries it last.
#ifndef GREEN_CURVE_SERVICE_VF_TAIL_FLOOR_H
#define GREEN_CURVE_SERVICE_VF_TAIL_FLOOR_H

#include "vf_tail_floor_policy.h"

// v41: the flatten-tail depth the producer measured for the GPU it drives
// (vf_tail_floor_policy.h).  Published only while it applies to that GPU and
// driver, so a client that plans a draft with it (the GUI's check before Apply,
// its lock tooltips) judges with exactly the depth the apply will use.  All
// zero means nothing measured: the VF range minimum rules.  The producer's
// topology/driver identity stays private to the producer.
struct ServiceVfTailFloor {
    gc_bool8 valid;
    gc_u8 reserved[3];
    int effectiveMinKHz;
    int writtenKHz;
    gc_u32 samples;
};
static_assert(sizeof(ServiceVfTailFloor) == 16, "ServiceVfTailFloor is a fixed wire record");

// The deepest written value any range this application builds can produce,
// with margin: shared with vf_tail_floor_policy.h so disk and wire agree.
enum { SERVICE_VF_TAIL_FLOOR_WIRE_MIN_KHZ = VF_TAIL_FLOOR_MIN_WRITTEN_KHZ };

static inline bool service_vf_tail_floor_wire_valid(const ServiceVfTailFloor* r) {
    if (!r) return false;
    if (r->reserved[0] || r->reserved[1] || r->reserved[2]) return false;
    if (r->valid == 0)
        return r->effectiveMinKHz == 0 && r->writtenKHz == 0 && r->samples == 0;
    if (r->valid != 1 || r->writtenKHz < SERVICE_VF_TAIL_FLOOR_WIRE_MIN_KHZ ||
        r->samples > (gc_u32)VF_TAIL_FLOOR_MAX_SAMPLES) return false;
    VfTailFloor f = {};
    f.valid = true;
    f.effectiveMinKHz = r->effectiveMinKHz;
    f.writtenKHz = r->writtenKHz;
    f.samples = (int)r->samples;
    return vf_tail_floor_record_sane(f);
}

static inline bool service_vf_tail_floor_is_zero(const ServiceVfTailFloor& r) {
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(&r);
    for (unsigned int i = 0; i < sizeof(r); ++i)
        if (bytes[i]) return false;
    return true;
}

// Producer: the record for a depth that applies (`applies` false: all zero).
static inline ServiceVfTailFloor service_vf_tail_floor_publish(const VfTailFloor& f,
                                                               bool applies) {
    ServiceVfTailFloor r = {};
    if (!applies || !vf_tail_floor_record_sane(f)) return r;
    r.valid = 1;
    r.effectiveMinKHz = f.effectiveMinKHz;
    r.writtenKHz = f.writtenKHz;
    r.samples = (gc_u32)f.samples;
    return r;
}

// Client: the depth as the client's own record, without producer identity.
static inline VfTailFloor service_vf_tail_floor_adopt(const ServiceVfTailFloor& r) {
    VfTailFloor f = {};
    if (!service_vf_tail_floor_wire_valid(&r) || !r.valid) return f;
    f.valid = true;
    f.effectiveMinKHz = r.effectiveMinKHz;
    f.writtenKHz = r.writtenKHz;
    f.samples = (int)r.samples;
    return f;
}

#endif // GREEN_CURVE_SERVICE_VF_TAIL_FLOOR_H
