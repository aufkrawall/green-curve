// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Windows service's identity for "this boot".
//
// The proof stamp, the controlled-restart authorization, the recovery ledger
// and the ownership marker are all bound to the boot they were written in. That
// binding used to be SystemBootEnvironmentInformation's BootIdentifier, on the
// assumption that Windows generates it per boot. It does not: on the field
// machine one value appeared in every proof record over two weeks of daily cold
// boots and in the boot after a bugcheck. It names the boot-loader entry, so
// every "same boot" check treated a later boot as the same boot.
//
// The identity is now a random token the service mints once per kernel session
// and keeps in a VOLATILE registry key, which Windows holds only in memory and
// drops at every restart. "Kernel session" is exactly what the records mean by
// a boot: a Fast Startup shutdown hibernates the session (services keep
// running, the key survives), a restart or a crash discards it.
//
// The token travels as the key's CLASS string. RegCreateKeyEx sets the class
// only when it creates the key and ignores it when the key exists, so creation
// and publication are one atomic step: two processes racing to mint a token
// both end up with the one that was created first, without a lock and without
// a window in which the key exists but its token does not.
//
// The high 32 bits carry a fixed tag, so a record bound to the old
// BootIdentifier (which carries no tag except by 2^-32 chance) can be told
// apart from one bound to a session token: an old record proves nothing about
// which boot it came from. Pure and host-neutral so the harness can drive it.

#ifndef GREEN_CURVE_SERVICE_BOOT_SESSION_POLICY_H
#define GREEN_CURVE_SERVICE_BOOT_SESSION_POLICY_H

#include <stddef.h>
#include <stdint.h>

#include "service_recovery_policy.h"

// 'GCSB': Green Curve session boot.
#define SERVICE_BOOT_SESSION_TAG 0x47435342u
// 16 hex digits per half, no separator.
#define SERVICE_BOOT_SESSION_CLASS_CHARS 32u

static inline bool service_boot_identity_is_session_token(
    const ServiceBootIdentity& identity) {
    return (uint32_t)(identity.high >> 32) == SERVICE_BOOT_SESSION_TAG &&
        ((identity.high & 0xFFFFFFFFull) != 0 || identity.low != 0);
}

// A fresh token from 12 random bytes: the tag plus 96 random bits.
static inline ServiceBootIdentity service_boot_session_token_from_random(
    const uint8_t random[12]) {
    ServiceBootIdentity identity = {};
    uint32_t mid = 0;
    for (int i = 0; i < 4; ++i) mid = (mid << 8) | random[i];
    uint64_t low = 0;
    for (int i = 4; i < 12; ++i) low = (low << 8) | random[i];
    identity.high = ((uint64_t)SERVICE_BOOT_SESSION_TAG << 32) | mid;
    identity.low = low;
    return identity;
}

// Lower-case hex, `out` holds SERVICE_BOOT_SESSION_CLASS_CHARS + 1 characters.
template <typename Char>
static inline bool service_boot_session_format_class(
    const ServiceBootIdentity& identity, Char* out, size_t outCount) {
    if (!out || outCount < SERVICE_BOOT_SESSION_CLASS_CHARS + 1) return false;
    static const char kHex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i)
        out[i] = (Char)kHex[(identity.high >> (60 - 4 * i)) & 0xF];
    for (unsigned i = 0; i < 16; ++i)
        out[16 + i] = (Char)kHex[(identity.low >> (60 - 4 * i)) & 0xF];
    out[SERVICE_BOOT_SESSION_CLASS_CHARS] = (Char)0;
    return true;
}

// Exactly 32 hex digits naming a tagged token; anything else is refused.
template <typename Char>
static inline bool service_boot_session_parse_class(const Char* text,
    size_t length, ServiceBootIdentity* out) {
    if (!out) return false;
    *out = ServiceBootIdentity();
    if (!text || length != SERVICE_BOOT_SESSION_CLASS_CHARS) return false;
    uint64_t halves[2] = {0, 0};
    for (unsigned i = 0; i < SERVICE_BOOT_SESSION_CLASS_CHARS; ++i) {
        const unsigned c = (unsigned)text[i];
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return false;
        halves[i / 16] = (halves[i / 16] << 4) | digit;
    }
    ServiceBootIdentity identity = {};
    identity.high = halves[0];
    identity.low = halves[1];
    if (!service_boot_identity_is_session_token(identity)) return false;
    *out = identity;
    return true;
}

// Keys tried in order. A key that exists but names no token (a registry
// import recreates the key without its class, and an import also makes it
// non-volatile) is never rewritten: whatever it named must keep failing
// closed, and two processes deleting and re-minting it at once could each end
// up with a different token. Every process walks the same names in the same
// order and stops at the first that holds a token or that it creates, so they
// all converge on one token without a lock.
#define SERVICE_BOOT_SESSION_MAX_KEYS 4u

enum ServiceBootSessionResolution {
    SERVICE_BOOT_SESSION_CREATED = 0,   // this call minted the session's token
    SERVICE_BOOT_SESSION_REUSED = 1,    // another process (or this one) did
    SERVICE_BOOT_SESSION_STORE_FAILED = 2,
    SERVICE_BOOT_SESSION_MALFORMED = 3, // every key exists and names no token
};

static inline const char* service_boot_session_resolution_name(
    ServiceBootSessionResolution resolution) {
    switch (resolution) {
        case SERVICE_BOOT_SESSION_CREATED: return "created";
        case SERVICE_BOOT_SESSION_REUSED: return "reused";
        case SERVICE_BOOT_SESSION_STORE_FAILED: return "store-failed";
        case SERVICE_BOOT_SESSION_MALFORMED: return "malformed";
    }
    return "unknown";
}

struct ServiceBootSessionOutcome {
    ServiceBootSessionResolution resolution;
    ServiceBootIdentity identity;  // zero unless CREATED or REUSED
    unsigned keyIndex;             // the key that settled it
    unsigned malformedKeys;        // keys skipped on the way
};

// `store.create_or_open(keyIndex, candidateClass, &created, classOut,
// classOutCount, &classLength)` creates volatile key `keyIndex` with the
// candidate as its class, or opens it when it exists, and returns the class
// the key carries either way; false only for a registry failure.
template <typename Store>
static inline ServiceBootSessionOutcome service_boot_session_resolve(
    Store& store, const ServiceBootIdentity& candidate) {
    ServiceBootSessionOutcome outcome = {};
    outcome.resolution = SERVICE_BOOT_SESSION_STORE_FAILED;
    char candidateClass[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
    if (!service_boot_identity_is_session_token(candidate) ||
        !service_boot_session_format_class(candidate, candidateClass,
            sizeof(candidateClass)))
        return outcome;
    for (unsigned key = 0; key < SERVICE_BOOT_SESSION_MAX_KEYS; ++key) {
        outcome.keyIndex = key;
        bool created = false;
        char existing[64] = {};
        size_t existingLength = 0;
        if (!store.create_or_open(key, candidateClass, &created, existing,
                sizeof(existing), &existingLength)) {
            outcome.resolution = SERVICE_BOOT_SESSION_STORE_FAILED;
            return outcome;
        }
        ServiceBootIdentity identity = {};
        const bool parsed = service_boot_session_parse_class(existing,
            existingLength, &identity);
        // A key this call created carries this call's class, or the store is
        // broken; never adopt anything else under "created".
        if (created && (!parsed || !service_boot_identity_equal(identity, candidate))) {
            outcome.resolution = SERVICE_BOOT_SESSION_STORE_FAILED;
            return outcome;
        }
        if (!parsed) {
            ++outcome.malformedKeys;
            continue;
        }
        outcome.identity = identity;
        outcome.resolution = created ? SERVICE_BOOT_SESSION_CREATED
                                     : SERVICE_BOOT_SESSION_REUSED;
        return outcome;
    }
    outcome.resolution = SERVICE_BOOT_SESSION_MALFORMED;
    return outcome;
}

// 8 hex digits of the random part, for log lines: enough to tell sessions
// apart, too little to matter.
static inline uint32_t service_boot_session_fingerprint(
    const ServiceBootIdentity& identity) {
    return (uint32_t)(identity.high & 0xFFFFFFFFull) ^
        (uint32_t)(identity.low >> 32) ^ (uint32_t)identity.low;
}

#endif
