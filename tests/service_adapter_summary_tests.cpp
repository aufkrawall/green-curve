// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Protocol v42 adapter summaries (service_adapter_summary.h): UUID text and
// binary forms, the shared producer builder, and the envelope validator that
// keeps each entry coherent with itself and with the selected snapshot.
// Codes 15700-15729, both hosts (15727-15729: the Windows NVML matcher).

#include "gpu_core.h"
#include "linux_gpu_uuid.h"
#include "ownership_handback_policy.h"
#include "nvml_adapter_uuid_policy.h"
#include <cstdio>
#include <cstring>

namespace {

ServiceResponse summary_test_response() {
    ServiceResponse r = {};
    r.state.serviceInstanceId = 7;
    r.state.stateRevision = 1;
    r.state.gpuGeneration = 1;
    r.state.gpuPhase = SERVICE_GPU_PHASE_DEGRADED;
    r.snapshot.adapterCount = 3;
    r.snapshot.selectedAdapterIndex = 1;
    for (unsigned int i = 0; i < 3; ++i) {
        r.snapshot.adapters[i].valid = true;
        r.snapshot.adapters[i].pciInfoValid = true;
        r.snapshot.adapters[i].deviceId = 0x1E07;
        r.snapshot.adapters[i].pciBus = 0x21 + i;
        r.snapshot.adapters[i].nvapiIndex = r.snapshot.adapters[i].nvmlIndex = i;
    }
    return r;
}

bool summary_test_envelope_valid(ServiceResponse& r) {
    return validate_service_state_envelope_for_ipc(&r.state, &r.snapshot, &r.desired,
                                                   &r.controlState);
}

}  // namespace

int run_service_adapter_summary_tests() {
    if (sizeof(ServiceAdapterSummary) != 40 ||
        offsetof(ServiceSnapshot, adapterSummaries) % 4 != 0 ||
        offsetof(ServiceSnapshot, adapterSummaries) + sizeof(ServiceAdapterSummary) * MAX_GPU_ADAPTERS !=
            sizeof(ServiceSnapshot)) return 15700;

    // UUID text: exactly NVML's GPU form, either case, canonical lower-case out.
    ServiceGpuUuid uuid = {};
    if (!service_gpu_uuid_parse("GPU-0123abcd-4567-89AB-cdef-0123456789ab", &uuid)) return 15701;
    if (uuid.bytes[0] != 0x01 || uuid.bytes[3] != 0xcd || uuid.bytes[6] != 0x89 ||
        uuid.bytes[15] != 0xab) return 15702;
    char text[41] = {};
    if (!service_gpu_uuid_format(uuid, text, sizeof(text)) ||
        strcmp(text, "GPU-0123abcd-4567-89ab-cdef-0123456789ab")) return 15703;
    char tooSmall[40] = {};
    if (service_gpu_uuid_format(uuid, tooSmall, sizeof(tooSmall))) return 15704;
    const char* refused[] = {
        nullptr, "", "MIG-0123abcd-4567-89ab-cdef-0123456789ab",
        "GPU-0123abcd-4567-89ab-cdef-0123456789a",    // short
        "GPU-0123abcd-4567-89ab-cdef-0123456789abc",  // long
        "GPU-0123abcd_4567-89ab-cdef-0123456789ab",   // separator
        "GPU-0123abcg-4567-89ab-cdef-0123456789ab",   // digit
        "GPU-00000000-0000-0000-0000-000000000000",   // all zero is absent
    };
    for (const char* bad : refused) {
        ServiceGpuUuid out = uuid;
        if (service_gpu_uuid_parse(bad, &out) || service_gpu_uuid_present(out)) return 15705;
        // Linux physical-identity parser agrees with the wire parser on every
        // refused input, including the all-zero nil UUID (15737).
        const LinuxGpuUuid linuxParsed = linux_gpu_uuid_parse(bad);
        if (linux_gpu_uuid_valid(&linuxParsed)) return 15737;
    }
    LinuxGpuUuid rawNil = {};
    snprintf(rawNil.text, sizeof(rawNil.text), "%s", "GPU-00000000-0000-0000-0000-000000000000");
    if (linux_gpu_uuid_valid(&rawNil)) return 15737;

    // The builder: UUIDs per adapter, a shared UUID withheld from both, the
    // owner marked ACTIVE with its profile, the served card's runtime summary.
    ServiceGpuUuid uuids[3] = {};
    service_gpu_uuid_parse("GPU-11111111-1111-1111-1111-111111111111", &uuids[0]);
    service_gpu_uuid_parse("GPU-22222222-2222-2222-2222-222222222222", &uuids[1]);
    ServiceAdapterSummaryInputs in = {};
    in.uuids = uuids;
    in.count = 3;
    in.ownerIndex = 1;
    in.servedIndex = 1;
    in.fanHandbackIndex = 0;
    in.uncertain = true;
    in.fanOwned = true;
    in.gpuPhase = SERVICE_GPU_PHASE_DEGRADED;
    in.healthReason = SERVICE_GPU_HEALTH_STATE_UNCERTAIN;
    in.autoRestoreLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED;
    in.activeProfileSource = SERVICE_PROFILE_SOURCE_USER_SLOT;
    in.activeProfileSlot = 3;
    ServiceResponse r = summary_test_response();
    r.snapshot.health.reason = SERVICE_GPU_HEALTH_STATE_UNCERTAIN;
    if (service_adapter_summaries_build(in, r.snapshot.adapterSummaries) != 0) return 15706;
    const ServiceAdapterSummary* s = r.snapshot.adapterSummaries;
    if (s[0].flags != (SERVICE_ADAPTER_UUID | SERVICE_ADAPTER_FAN_HANDBACK) || s[2].flags != 0 ||
        s[1].flags != (SERVICE_ADAPTER_UUID | SERVICE_ADAPTER_RUNTIME | SERVICE_ADAPTER_ACTIVE |
                       SERVICE_ADAPTER_UNCERTAIN | SERVICE_ADAPTER_FAN_OWNED) ||
        s[1].activeProfileSlot != 3 || s[1].gpuPhase != SERVICE_GPU_PHASE_DEGRADED) return 15707;
    if (!summary_test_envelope_valid(r)) return 15708;
    {
        // What nobody confirmed is a mask of known settings, and the rest is reserved.
        ServiceResponse open = r;
        open.state.unverifiedDomains = SERVICE_MUTATION_DOMAIN_ALL;
        if (!summary_test_envelope_valid(open)) return 15740;
        open.state.unverifiedDomains = ~(gc_u32)SERVICE_MUTATION_DOMAIN_ALL;
        if (summary_test_envelope_valid(open)) return 15741;
        open.state.unverifiedDomains = 0;
        open.state.reservedEnvelope = 1;
        if (summary_test_envelope_valid(open)) return 15742;
        ServiceStateEnvelope none = {};
        if (!service_state_envelope_is_zero(none)) return 15743;
        none.unverifiedDomains = SERVICE_MUTATION_DOMAIN_FAN;
        if (service_state_envelope_is_zero(none)) return 15743;
    }
    ServiceGpuUuid twins[3] = {uuids[0], uuids[0], uuids[1]};
    in.uuids = twins;
    ServiceAdapterSummary shared[MAX_GPU_ADAPTERS] = {};
    in.fanHandbackIndex = -1;
    if (service_adapter_summaries_build(in, shared) != 2 ||
        (shared[0].flags & SERVICE_ADAPTER_UUID) || (shared[1].flags & SERVICE_ADAPTER_UUID) ||
        !(shared[2].flags & SERVICE_ADAPTER_UUID)) return 15709;
    // Nothing known: identity alone is coherent, and a zero list is zero.
    ServiceResponse idle = summary_test_response();
    if (!summary_test_envelope_valid(idle)) return 15710;
    if (!service_adapter_summaries_are_zero(idle.snapshot.adapterSummaries) ||
        service_adapter_summaries_are_zero(r.snapshot.adapterSummaries)) return 15711;
    // A runtime on a card other than the selected one is allowed (a service
    // that runs every card needs no new wire rule), with its own phase.
    ServiceResponse other = r;
    other.snapshot.adapterSummaries[2].flags = SERVICE_ADAPTER_RUNTIME;
    other.snapshot.adapterSummaries[2].gpuPhase = SERVICE_GPU_PHASE_READY;
    if (!summary_test_envelope_valid(other)) return 15712;

    // Windows: NVML devices are matched to NvAPI adapters by PCI identity, one
    // to one, never by ordinal (15727-15729).
    GpuAdapterInfo nvapi[3] = {};
    for (unsigned int i = 0; i < 3; ++i) {
        nvapi[i].valid = nvapi[i].pciInfoValid = true;
        nvapi[i].deviceId = 0x1E07;
        nvapi[i].pciBus = 0x21 + i;
    }
    NvmlUuidCandidate nvml[3] = {};
    for (unsigned int i = 0; i < 3; ++i) {
        nvml[i].pciValid = true;
        nvml[i].deviceId = 0x1E0710DE;  // NVML packs the vendor word
        nvml[i].bus = 0x23 - i;         // enumerated in the opposite order
        nvml[i].uuid = uuids[0];
        nvml[i].uuid.bytes[15] = (gc_u8)(0x30 + i);
    }
    ServiceGpuUuid assigned[3] = {};
    if (nvml_adapter_uuid_assign(nvapi, 3, nvml, 3, assigned) != 3 ||
        assigned[0].bytes[15] != 0x32 || assigned[2].bytes[15] != 0x30) return 15727;
    // A second NVML device at an adapter's location, or a device without a
    // UUID or PCI identity, or a different PCI domain/function, assigns nothing.
    nvml[2].domain = 1;
    if (nvml_adapter_uuid_assign(nvapi, 3, nvml, 3, assigned) != 2 ||
        service_gpu_uuid_present(assigned[0])) return 15728;
    nvml[2].domain = 0;
    nvml[2].functionValid = true;
    nvml[2].function = 1;
    if (nvml_adapter_uuid_assign(nvapi, 3, nvml, 3, assigned) != 2 ||
        service_gpu_uuid_present(assigned[0])) return 15728;
    nvml[2].functionValid = false;
    nvml[2].function = 0;
    nvml[1].bus = 0x21;
    nvml[0].uuid = ServiceGpuUuid{};
    if (nvml_adapter_uuid_assign(nvapi, 3, nvml, 3, assigned) != 0 ||
        service_gpu_uuid_present(assigned[0]) || service_gpu_uuid_present(assigned[1])) return 15728;
    // A published entry needs the adapter in that slot to still be that card.
    GpuAdapterInfo moved = nvapi[0];
    moved.pciBus = 0x40;
    GpuAdapterInfo otherDomain = nvapi[0];
    otherDomain.pciDomain = 1;
    GpuAdapterInfo otherFn = nvapi[0];
    otherFn.pciFunction = 1;
    if (!nvml_adapter_uuid_identity_equal(nvapi[0], nvapi[0]) ||
        nvml_adapter_uuid_identity_equal(nvapi[0], moved) ||
        nvml_adapter_uuid_identity_equal(nvapi[0], otherDomain) ||
        nvml_adapter_uuid_identity_equal(nvapi[0], otherFn) ||
        nvml_adapter_uuid_identity_equal(GpuAdapterInfo{}, GpuAdapterInfo{})) return 15729;

    // The validator, one broken rule at a time against the coherent response.
    struct Case { int code; void (*breakIt)(ServiceResponse&); };
    const Case cases[] = {
        {15713, [](ServiceResponse& x) { x.snapshot.adapterSummaries[3].flags = SERVICE_ADAPTER_RUNTIME; }},
        {15714, [](ServiceResponse& x) { x.snapshot.adapterSummaries[4].uuid.bytes[0] = 1; }},
        {15715, [](ServiceResponse& x) { x.snapshot.adapterSummaries[0].flags |= 0x80u; }},
        {15716, [](ServiceResponse& x) { x.snapshot.adapterSummaries[2].flags = SERVICE_ADAPTER_UUID; }},
        {15717, [](ServiceResponse& x) { x.snapshot.adapterSummaries[0].flags &= ~(gc_u32)SERVICE_ADAPTER_UUID; }},
        {15718, [](ServiceResponse& x) {
             x.snapshot.adapterSummaries[2].uuid = x.snapshot.adapterSummaries[0].uuid;
             x.snapshot.adapterSummaries[2].flags = SERVICE_ADAPTER_UUID; }},
        {15719, [](ServiceResponse& x) { x.snapshot.adapterSummaries[0].gpuPhase = SERVICE_GPU_PHASE_READY; }},
        {15720, [](ServiceResponse& x) { x.snapshot.adapterSummaries[0].flags |= SERVICE_ADAPTER_FAN_FAULT; }},
        {15721, [](ServiceResponse& x) { x.snapshot.adapterSummaries[1].gpuPhase = SERVICE_GPU_PHASE_DEGRADED + 1; }},
        {15722, [](ServiceResponse& x) { x.snapshot.adapterSummaries[1].autoRestoreLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_MAX + 1; }},
        {15723, [](ServiceResponse& x) { x.snapshot.adapterSummaries[0].activeProfileSlot = 2; }},
        {15724, [](ServiceResponse& x) { x.snapshot.adapterSummaries[1].activeProfileSource = SERVICE_PROFILE_SOURCE_AD_HOC + 1; }},
        // The selected card's runtime entry must agree with its envelope and snapshot.
        {15725, [](ServiceResponse& x) { x.state.gpuPhase = SERVICE_GPU_PHASE_STARTING; }},
        {15726, [](ServiceResponse& x) { x.snapshot.health.reason = SERVICE_GPU_HEALTH_NONE; }},
    };
    for (const Case& c : cases) {
        ServiceResponse broken = r;
        c.breakIt(broken);
        if (summary_test_envelope_valid(broken)) return c.code;
    }

    // 15738: a persisted v2 fan ownership marker carrying canonical nil UUID
    // text from an earlier build decodes cleanly with targetUuid normalized to
    // absent (preserving PCI binding and attempt count), while genuinely
    // malformed UUID text is still rejected.
    {
        GpuAdapterInfo bound{};
        bound.valid = true;
        bound.pciInfoValid = true;
        bound.deviceId = 0x268410DEu;
        bound.pciBus = 1;
        LinuxFanOwnershipMarker legacyNil{};
        linux_fan_ownership_marker_initialize(&legacyNil, "boot-nil-uuid", &bound,
            GPU_LOCATION_ROLE_REQUIRED);
        legacyNil.handbackAttempts = 1;
        snprintf(legacyNil.targetUuid.text, sizeof(legacyNil.targetUuid.text),
                 "%s", "GPU-00000000-0000-0000-0000-000000000000");
        LinuxFanOwnershipMarker decoded{};
        if (!linux_fan_ownership_marker_decode(&legacyNil, sizeof(legacyNil), &decoded) ||
            decoded.targetUuid.text[0] != 0 ||
            !linux_gpu_identity_matches(&decoded.targetGpu, &bound) ||
            decoded.handbackAttempts != 1)
            return 15738;
        LinuxFanOwnershipMarker badUuid = legacyNil;
        snprintf(badUuid.targetUuid.text, sizeof(badUuid.targetUuid.text),
                 "%s", "GPU-zzzzzzzz-0000-0000-0000-000000000000");
        if (linux_fan_ownership_marker_decode(&badUuid, sizeof(badUuid), &decoded))
            return 15738;
        // Frozen V2 (336-byte) marker with nil UUID decodes to V3 (ownedFanCount==0),
        // while V3 preserves ownedFanCount across restarts and rejects > MAX_GPU_FANS.
        LinuxFanOwnershipMarkerV2 v2Nil{};
        v2Nil.magic = LINUX_FAN_OWNERSHIP_MARKER_MAGIC;
        v2Nil.version = 2u;
        v2Nil.size = (gc_u32)sizeof(v2Nil);
        v2Nil.handbackAttempts = 1;
        snprintf(v2Nil.bootId, sizeof(v2Nil.bootId), "%s", "boot-v2-nil");
        v2Nil.targetGpu = bound;
        v2Nil.targetLocationRole = (gc_u32)GPU_LOCATION_ROLE_REQUIRED;
        snprintf(v2Nil.targetUuid.text, sizeof(v2Nil.targetUuid.text),
                 "%s", "GPU-00000000-0000-0000-0000-000000000000");
        if (!linux_fan_ownership_marker_decode(&v2Nil, sizeof(v2Nil), &decoded) ||
            decoded.version != LINUX_FAN_OWNERSHIP_MARKER_VERSION ||
            decoded.ownedFanCount != 0 || decoded.targetUuid.text[0] != 0 ||
            !linux_gpu_identity_matches(&decoded.targetGpu, &bound))
            return 15738;
        LinuxFanOwnershipMarker v3TwoFans{};
        linux_fan_ownership_marker_initialize(&v3TwoFans, "boot-v3-fans", &bound,
            GPU_LOCATION_ROLE_REQUIRED, nullptr, 2u);
        if (!linux_fan_ownership_marker_decode(&v3TwoFans, sizeof(v3TwoFans), &decoded) ||
            decoded.ownedFanCount != 2u)
            return 15738;
        v3TwoFans.ownedFanCount = MAX_GPU_FANS + 1u;
        if (linux_fan_ownership_marker_decode(&v3TwoFans, sizeof(v3TwoFans), &decoded))
            return 15738;
    }
    return 0;
}

#ifdef GC_ADAPTER_SUMMARY_TEST_MAIN
int main() {
    const int failure = run_service_adapter_summary_tests();
    printf("adapter summary regression: %d\n", failure);
    return failure;
}
#endif
