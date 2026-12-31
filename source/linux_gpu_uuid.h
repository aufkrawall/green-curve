// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#ifndef GREEN_CURVE_LINUX_GPU_UUID_H
#define GREEN_CURVE_LINUX_GPU_UUID_H

#include "linux_gpu_selection.h"

// Optional physical-device identity. Kept outside GpuAdapterInfo so adding it
// does not change the client wire or any frozen record embedding that struct.
struct LinuxGpuUuid { char text[96]; };

static inline bool linux_gpu_uuid_valid(const LinuxGpuUuid* uuid) {
    if (!uuid || memcmp(uuid->text, "GPU-", 4) != 0) return false;
    bool nonZero = false;
    for (unsigned int i = 4; i < 40; ++i) {
        char c = uuid->text[i];
        if (i == 12 || i == 17 || i == 22 || i == 27) {
            if (c != '-') return false;
        } else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
            if (c != '0') nonZero = true;
        } else {
            return false;
        }
    }
    return nonZero && uuid->text[40] == 0;
}

// Canonical all-zero UUID text that older builds could persist before nil UUIDs
// were normalized to absent; callers decoding persisted records clear it rather
// than discarding the rest of the record's binding.
static inline bool linux_gpu_uuid_is_nil(const LinuxGpuUuid* uuid) {
    return uuid && strcmp(uuid->text, "GPU-00000000-0000-0000-0000-000000000000") == 0;
}

static inline LinuxGpuUuid linux_gpu_uuid_parse(const char* text) {
    LinuxGpuUuid uuid = {};
    if (!text) return uuid;
    for (unsigned int i = 0; i < sizeof(uuid.text) - 1 && text[i]; ++i) {
        char c = text[i];
        uuid.text[i] = i >= 4 && c >= 'A' && c <= 'F' ? (char)(c + 'a' - 'A') : c;
    }
    return linux_gpu_uuid_valid(&uuid) ? uuid : LinuxGpuUuid{};
}

using LinuxGetGpuUuid = nvmlReturn_t (*)(nvmlDevice_t, char*, unsigned int);
static inline bool linux_gpu_uuid_compatible(const LinuxGpuUuid* stored,
                                              const LinuxGpuUuid* observed) {
    if (!stored || !observed ||
        !linux_gpu_uuid_valid(stored) || !linux_gpu_uuid_valid(observed)) return true;
    return strcmp(stored->text, observed->text) == 0;
}

// Startup policy binding may name an adapter other than the telemetry GPU.
// Never attach the selected adapter's UUID to a different requested target.
static inline const LinuxGpuUuid* linux_gpu_uuid_for_target(
    const GpuAdapterInfo* target, const GpuAdapterInfo* adapters,
    unsigned int count, const LinuxGpuUuid* uuids) {
    const LinuxGpuUuid* found = nullptr;
    for (unsigned int i = 0; adapters && uuids && i < count && i < MAX_GPU_ADAPTERS; ++i) {
        if (!linux_gpu_identity_matches(target, &adapters[i])) continue;
        if (found) return nullptr;
        found = &uuids[i];
    }
    return found;
}
static inline LinuxGpuUuid linux_gpu_read_uuid(LinuxGetGpuUuid query,
                                               nvmlDevice_t device) {
    char text[sizeof(LinuxGpuUuid::text)] = {};
    if (!query || query(device, text, sizeof(text)) != NVML_SUCCESS) return {};
    // A successful driver response must terminate inside its declared buffer.
    if (!memchr(text, 0, sizeof(text))) return {};
    return linux_gpu_uuid_parse(text);
}

enum LinuxGpuUuidVerdict {
    LINUX_GPU_UUID_FALLBACK, LINUX_GPU_UUID_MATCHED,
    LINUX_GPU_UUID_MISMATCH, LINUX_GPU_UUID_AMBIGUOUS,
};
static inline const char* linux_gpu_uuid_verdict_name(LinuxGpuUuidVerdict verdict) {
    switch (verdict) {
        case LINUX_GPU_UUID_MATCHED: return "matched";
        case LINUX_GPU_UUID_MISMATCH: return "mismatch";
        case LINUX_GPU_UUID_AMBIGUOUS: return "ambiguous";
        default: return "fallback";
    }
}

// No new prerequisite: absent/unreadable UUIDs preserve the previous resolver.
// Positive evidence overrides PCI location, including a required location:
// the physical GPU can move, but an identical replacement is a different GPU.
static inline LinuxGpuInitSelection linux_gpu_restore_selection(
    const GpuAdapterInfo* target, GpuLocationRole role,
    const GpuAdapterInfo* adapters, unsigned int count,
    const LinuxGpuUuid* stored, const LinuxGpuUuid* live,
    LinuxGpuUuidVerdict* verdict) {
    if (verdict) *verdict = LINUX_GPU_UUID_FALLBACK;
    LinuxGpuInitSelection fallback = linux_gpu_init_selection(target, adapters, count, role);
    if (!linux_gpu_uuid_valid(stored) || !live || !target || !target->valid || !adapters)
        return fallback;
    int match = -1;
    for (unsigned int i = 0; i < count && i < MAX_GPU_ADAPTERS; ++i) {
        if (!adapters[i].valid || !linux_gpu_uuid_valid(&live[i]) ||
            strcmp(stored->text, live[i].text) != 0) continue;
        if (match >= 0) {
            if (verdict) *verdict = LINUX_GPU_UUID_AMBIGUOUS;
            return {-2, false, false};
        }
        match = (int)i;
    }
    if (match >= 0 && (!linux_gpu_model_known(target) ||
        linux_gpu_model_matches(target, &adapters[match]))) {
        if (verdict) *verdict = LINUX_GPU_UUID_MATCHED;
        return {match, true, !linux_gpu_bdf_equal(target, &adapters[match])};
    }
    if (match >= 0 || (fallback.index >= 0 &&
        linux_gpu_uuid_valid(&live[fallback.index]))) {
        if (verdict) *verdict = LINUX_GPU_UUID_MISMATCH;
        return {-1, false, false};
    }
    return fallback;
}

// Rediscovery keeps what an earlier discovery learned: an adapter whose UUID
// query failed this time inherits the UUID previously read for the adapter at
// the same exact PCI identity and location. A failed read is no evidence; it
// must never turn a known contradiction into a location-only match.
static inline unsigned int linux_gpu_uuid_carry_forward(const GpuAdapterInfo* previous,
    const LinuxGpuUuid* previousUuids, unsigned int previousCount,
    const GpuAdapterInfo* adapters, LinuxGpuUuid* uuids, unsigned int count) {
    if (!previous || !previousUuids || !adapters || !uuids) return 0;
    // Decide against this discovery's own reads only, never against a copy
    // made a moment ago, so carried evidence cannot vouch for itself.
    LinuxGpuUuid fresh[MAX_GPU_ADAPTERS] = {};
    for (unsigned int i = 0; i < count && i < MAX_GPU_ADAPTERS; ++i) fresh[i] = uuids[i];
    unsigned int carried = 0;
    for (unsigned int i = 0; i < count && i < MAX_GPU_ADAPTERS; ++i) {
        if (linux_gpu_uuid_valid(&fresh[i])) continue;
        for (unsigned int j = 0; j < previousCount && j < MAX_GPU_ADAPTERS; ++j) {
            // Same location; device IDs agree where both are known (missing
            // optional metadata does not detach the evidence).
            if (!linux_gpu_uuid_valid(&previousUuids[j]) ||
                !linux_gpu_bdf_valid(&adapters[i]) || !linux_gpu_bdf_equal(&previous[j], &adapters[i]) ||
                (previous[j].deviceId && adapters[i].deviceId &&
                 !gpu_pci_nvidia_device_ids_match(previous[j].deviceId, adapters[i].deviceId)))
                continue;
            // A UUID this discovery read elsewhere is that card's now, and one
            // the earlier discovery saw on two adapters stays ambiguous.
            bool unusable = false;
            for (unsigned int k = 0; k < count && k < MAX_GPU_ADAPTERS; ++k)
                if (k != i && linux_gpu_uuid_valid(&fresh[k]) &&
                    strcmp(fresh[k].text, previousUuids[j].text) == 0) unusable = true;
            for (unsigned int k = 0; k < previousCount && k < MAX_GPU_ADAPTERS; ++k)
                if (k != j && linux_gpu_uuid_valid(&previousUuids[k]) &&
                    strcmp(previousUuids[k].text, previousUuids[j].text) == 0) unusable = true;
            if (!unusable) {
                uuids[i] = previousUuids[j];
                ++carried;
            }
            break;
        }
    }
    return carried;
}

// Is a rediscovered choice still unproven by what the earlier discovery knew?
// fresh[] holds only this discovery's own reads. The earlier reading at the
// chosen location must not have been a different UUID unless this read proves
// the stored one there, and every other earlier claimant of the stored UUID
// must be gone or now read something else. Without a stored UUID there is
// nothing to prove.
static inline bool linux_gpu_uuid_known_evidence_unresolved(const LinuxGpuUuid* stored,
    const GpuAdapterInfo* previous, const LinuxGpuUuid* previousUuids, unsigned int previousCount,
    const GpuAdapterInfo* adapters, const LinuxGpuUuid* fresh, unsigned int count, int chosen,
    bool discoveryComplete) {
    if (!linux_gpu_uuid_valid(stored) || !previous || !previousUuids || !adapters || !fresh ||
        chosen < 0 || (unsigned int)chosen >= count || (unsigned int)chosen >= MAX_GPU_ADAPTERS) return false;
    // Evidence belongs to a location; optional metadata a rediscovery failed to
    // read (a zero subsystem, say) never detaches it. Device IDs must agree
    // only where both sides know them.
    const auto sameLocation = [](const GpuAdapterInfo& a, const GpuAdapterInfo& b) {
        return linux_gpu_bdf_valid(&a) && linux_gpu_bdf_equal(&a, &b) &&
            (!a.deviceId || !b.deviceId || gpu_pci_nvidia_device_ids_match(a.deviceId, b.deviceId));
    };
    const bool freshProof = linux_gpu_uuid_valid(&fresh[chosen]) &&
        strcmp(fresh[chosen].text, stored->text) == 0;
    for (unsigned int j = 0; j < previousCount && j < MAX_GPU_ADAPTERS; ++j) {
        if (!linux_gpu_uuid_valid(&previousUuids[j])) continue;
        const bool storedClaim = strcmp(previousUuids[j].text, stored->text) == 0;
        if (sameLocation(previous[j], adapters[chosen])) {
            if (!storedClaim && !freshProof) return true;  // known mismatch, no new proof
            continue;
        }
        if (!storedClaim) continue;
        for (unsigned int k = 0; k < count && k < MAX_GPU_ADAPTERS; ++k) {
            if (!sameLocation(previous[j], adapters[k])) continue;
            // A card at the claimant's old location that has not freshly read
            // a different UUID may still be that claimant.
            if (!linux_gpu_uuid_valid(&fresh[k]) || strcmp(fresh[k].text, stored->text) == 0) return true;
        }
        // The claimant is not proven at its old location (nothing there, or a
        // card there reads another UUID, which rules out only that occupant).
        // It is gone only when discovery listed every reported device with a
        // usable location and no card of its model elsewhere could be it moved.
        if (!discoveryComplete) return true;
        for (unsigned int k = 0; k < count && k < MAX_GPU_ADAPTERS; ++k) {
            if ((int)k == chosen) continue;
            const bool sameModel = !previous[j].deviceId || !adapters[k].deviceId ||
                gpu_pci_nvidia_device_ids_match(previous[j].deviceId, adapters[k].deviceId);
            const bool ruledOut = linux_gpu_uuid_valid(&fresh[k]) && strcmp(fresh[k].text, stored->text) != 0;
            if (sameModel && !ruledOut) return true;
        }
    }
    return false;
}

// Confirms a rediscovered choice against both discoveries' UUID evidence:
// earlier reads still veto (never becoming this card's identity), so a failed
// query cannot turn a known mismatch or ambiguity into a location-only match.
static inline bool linux_gpu_uuid_confirm_rediscovery(const GpuAdapterInfo* target,
    GpuLocationRole role, const LinuxGpuUuid* stored, LinuxGpuUuidVerdict knownVerdict,
    const GpuAdapterInfo* previous, const LinuxGpuUuid* previousUuids, unsigned int previousCount,
    const GpuAdapterInfo* adapters, const LinuxGpuUuid* fresh, unsigned int count,
    unsigned int reportedCount, int chosen, LinuxGpuUuidVerdict* outVerdict, unsigned int* outCarried) {
    LinuxGpuUuid evidenceUuids[MAX_GPU_ADAPTERS] = {};
    for (unsigned int i = 0; i < count && i < MAX_GPU_ADAPTERS; ++i) evidenceUuids[i] = fresh[i];
    const unsigned int carried = linux_gpu_uuid_carry_forward(previous, previousUuids,
        previousCount, adapters, evidenceUuids, count);
    if (outCarried) *outCarried = carried;
    LinuxGpuUuidVerdict merged = LINUX_GPU_UUID_FALLBACK;
    const LinuxGpuInitSelection confirmed = linux_gpu_restore_selection(target, role,
        adapters, count, stored, evidenceUuids, &merged);
    // A known ambiguity or mismatch stands until fresh evidence matches.
    const bool knownAmbiguous = knownVerdict == LINUX_GPU_UUID_AMBIGUOUS && merged != LINUX_GPU_UUID_MATCHED;
    const bool knownMismatch = knownVerdict == LINUX_GPU_UUID_MISMATCH && merged != LINUX_GPU_UUID_MATCHED;
    // Absent means proven absent: every reported device listed with a usable location.
    bool everyLocated = count == reportedCount;
    for (unsigned int i = 0; everyLocated && i < count && i < MAX_GPU_ADAPTERS; ++i)
        everyLocated = adapters[i].pciInfoValid && linux_gpu_bdf_valid(&adapters[i]);
    const bool stillAmbiguous = knownAmbiguous || knownMismatch ||
        linux_gpu_uuid_known_evidence_unresolved(stored, previous, previousUuids, previousCount,
            adapters, fresh, count, chosen, everyLocated);
    if (stillAmbiguous || (carried && (!confirmed.writeResolved || confirmed.index < 0 ||
                    confirmed.index != chosen))) {
        if (knownAmbiguous || (stillAmbiguous && merged == LINUX_GPU_UUID_MATCHED))
            merged = LINUX_GPU_UUID_AMBIGUOUS;
        if (outVerdict) *outVerdict = merged == LINUX_GPU_UUID_AMBIGUOUS ? merged : LINUX_GPU_UUID_MISMATCH;
        return false;
    }
    if (outVerdict) *outVerdict = carried && merged == LINUX_GPU_UUID_MATCHED ? merged : LINUX_GPU_UUID_FALLBACK;
    return true;
}

// A transient query failure must not erase a previously learned binding.
static inline LinuxGpuUuid linux_gpu_uuid_retain(const LinuxGpuUuid* observed,
                                                 const LinuxGpuUuid* previous) {
    if (observed && linux_gpu_uuid_valid(observed)) return *observed;
    if (previous && linux_gpu_uuid_valid(previous)) return *previous;
    return {};
}
#endif
