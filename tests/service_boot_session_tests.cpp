// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The Windows service's per-boot identity (service_boot_session_policy.h) and
// the pause it enables after a boot that ended with settings applied
// (ownership_handback_other_boot_pauses_auto_restore), assertion codes
// 14960-14989.
//
// Field evidence 2026-12-24: SystemBootEnvironmentInformation's BootIdentifier
// was one value across two weeks of daily cold boots and the boot after a
// bugcheck, so every "same boot" check passed across reboots. 14960-14975 pin
// the token format and the lock-free create-or-reuse protocol over a fake
// store, 14976-14979 the pause decision, and 14980-14986 the registry
// behaviour the protocol depends on, against real volatile keys under a
// throwaway HKCU key (Windows only; removed at the end, and volatile anyway).

#include <initializer_list>
#include <stdio.h>
#include <string.h>

#include "fan_curve.h"
#include "service_boot_session_policy.h"
#include "ownership_handback_policy.h"
#include "service_lifecycle_policy.h"
#if defined(_WIN32)
#include "service_boot_session_win32.h"
#endif

namespace {

ServiceBootIdentity token_from(uint8_t seed) {
    uint8_t random[12];
    for (int i = 0; i < 12; ++i) random[i] = (uint8_t)(seed + 17 * i + 1);
    return service_boot_session_token_from_random(random);
}

// One shared "registry" of class strings; several FakeStore views of it act
// as separate processes.
struct FakeRegistry {
    bool exists[SERVICE_BOOT_SESSION_MAX_KEYS];
    char cls[SERVICE_BOOT_SESSION_MAX_KEYS][64];
    unsigned calls;
};

struct FakeStore {
    FakeRegistry* reg;
    bool failAt[SERVICE_BOOT_SESSION_MAX_KEYS];
    bool lieAboutCreated;  // reports "created" for an existing key
    bool create_or_open(unsigned key, const char* candidate, bool* created,
            char* out, size_t outCount, size_t* length) {
        reg->calls++;
        if (key >= SERVICE_BOOT_SESSION_MAX_KEYS || failAt[key]) return false;
        *created = !reg->exists[key];
        if (!reg->exists[key]) {
            reg->exists[key] = true;
            snprintf(reg->cls[key], sizeof(reg->cls[key]), "%s", candidate);
        } else if (lieAboutCreated) {
            *created = true;
        }
        snprintf(out, outCount, "%s", reg->cls[key]);
        *length = strlen(reg->cls[key]);
        return true;
    }
};

}  // namespace

#if defined(_WIN32)
static int run_boot_session_registry_cases();
#endif

// 14986-14989: sessions that end in order and leave the ownership marker
// (service_session_note_policy.h).
static int run_session_note_cases() {
    // 14986: end to end over the plan. A lost Fast Startup or hibernated
    // session, and a shutdown with a predecessor's handback still pending,
    // leave a marker bound to a token this boot does not have; the note about
    // that boot keeps automatic restore on. Without one it is a crash.
    {
        OwnershipHandbackInputs in = {};
        in.markerPresent = in.markerValid = in.currentBootKnown = true;
        in.sameBoot = service_boot_identity_equal(token_from(50), token_from(51));
        const OwnershipHandbackPlan plan = ownership_handback_plan(in,
            ownership_handback_windows_start_scope(false));
        for (ServiceSessionNote ended : {SERVICE_SESSION_NOTE_SUSPENDED,
                                         SERVICE_SESSION_NOTE_SHUTTING_DOWN}) {
            ServiceSessionNoteRecord record = {};
            service_session_note_initialize(&record, ended, token_from(50));
            const ServiceSessionNote note =
                service_session_note_for_boot(true, record, token_from(50));
            if (note != ended ||
                ownership_handback_other_boot_pauses_auto_restore(plan, true, note)) return 14986;
            // A note about any other boot, or an unreadable one, explains nothing.
            if (service_session_note_for_boot(true, record, token_from(52)) !=
                    SERVICE_SESSION_NOTE_NONE ||
                service_session_note_for_boot(false, record, token_from(50)) !=
                    SERVICE_SESSION_NOTE_NONE ||
                service_session_note_for_boot(true, record, ServiceBootIdentity{}) !=
                    SERVICE_SESSION_NOTE_NONE) return 14986;
        }
        if (!ownership_handback_other_boot_pauses_auto_restore(plan, true,
                SERVICE_SESSION_NOTE_NONE)) return 14986;
    }

    // 14987: a session's life on disk. `disk` follows the actions.
    {
        ServiceSessionNote disk = SERVICE_SESSION_NOTE_NONE;
        const auto step = [&](bool suspended, bool shuttingDown, bool marker) {
            const ServiceSessionNote wanted = service_session_note_wanted(suspended, shuttingDown);
            const ServiceSessionNoteAction action =
                service_session_note_action(wanted, disk, marker);
            if (action == SERVICE_SESSION_NOTE_STORE) disk = wanted;
            if (action == SERVICE_SESSION_NOTE_REMOVE) disk = SERVICE_SESSION_NOTE_NONE;
            return action;
        };
        // Nothing owned: a suspend writes nothing.
        if (step(true, false, false) != SERVICE_SESSION_NOTE_KEEP || disk) return 14987;
        // Suspended with settings applied, then resumed: the note is gone, so
        // a crash after the resume pauses again.
        if (step(true, false, true) != SERVICE_SESSION_NOTE_STORE ||
            step(true, false, true) != SERVICE_SESSION_NOTE_KEEP ||
            disk != SERVICE_SESSION_NOTE_SUSPENDED ||
            step(false, false, true) != SERVICE_SESSION_NOTE_REMOVE || disk) return 14987;
        // Shutdown wins over a suspend and is noted while the marker stands;
        // once the reset retired the marker the note is not needed either.
        if (step(true, false, true) != SERVICE_SESSION_NOTE_STORE ||
            step(true, true, true) != SERVICE_SESSION_NOTE_STORE ||
            disk != SERVICE_SESSION_NOTE_SHUTTING_DOWN ||
            step(true, true, true) != SERVICE_SESSION_NOTE_KEEP ||
            step(true, true, false) != SERVICE_SESSION_NOTE_REMOVE || disk) return 14987;
        // A manual stop is neither: no note, whatever is outstanding.
        if (step(false, false, true) != SERVICE_SESSION_NOTE_KEEP || disk) return 14987;
        // A note left by the previous process goes with the first sync of a
        // running session.
        disk = SERVICE_SESSION_NOTE_SHUTTING_DOWN;
        if (step(false, false, true) != SERVICE_SESSION_NOTE_REMOVE || disk) return 14987;
    }

    // 14988: only an intact record is a note.
    {
        ServiceSessionNoteRecord record = {}, out = {};
        service_session_note_initialize(&record, SERVICE_SESSION_NOTE_SUSPENDED, token_from(53));
        if (!service_session_note_decode(&record, sizeof(record), &out) ||
            out.note != SERVICE_SESSION_NOTE_SUSPENDED ||
            !service_boot_identity_equal(out.bootIdentity, token_from(53))) return 14988;
        unsigned char longer[sizeof(record) + 1] = {};
        memcpy(longer, &record, sizeof(record));
        if (service_session_note_decode(longer, sizeof(longer), &out) ||
            service_session_note_decode(&record, sizeof(record) - 1, &out) ||
            service_session_note_decode(nullptr, sizeof(record), &out)) return 14988;
        for (int field = 0; field < 6; ++field) {
            ServiceSessionNoteRecord bad = record;
            if (field == 0) bad.magic ^= 1u;
            if (field == 1) bad.version++;
            if (field == 2) bad.size--;
            if (field == 3) bad.note = SERVICE_SESSION_NOTE_NONE;
            if (field == 4) bad.note = 3u;
            if (field == 5) bad.bootIdentity = ServiceBootIdentity{};
            if (service_session_note_decode(&bad, sizeof(bad), &out)) return 14988;
        }
    }

    // 14989: the names used by the log lines.
    if (strcmp(service_session_note_name(SERVICE_SESSION_NOTE_NONE), "none") != 0 ||
        strcmp(service_session_note_name(SERVICE_SESSION_NOTE_SUSPENDED), "suspended") != 0 ||
        strcmp(service_session_note_name(SERVICE_SESSION_NOTE_SHUTTING_DOWN), "shutting-down") != 0 ||
        strcmp(service_session_note_disk_state_name(SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN),
               "unknown-or-foreign") != 0)
        return 14989;

    // 14990: a foreign-boot, corrupt, or unreadable session note on disk is
    // NEVER mistaken for a valid current-boot note: suspend/shutdown must
    // overwrite it (STORE) and a running session must delete it (REMOVE).
    {
        if (service_session_note_action_for_disk(
                SERVICE_SESSION_NOTE_NONE,
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN, true) !=
                SERVICE_SESSION_NOTE_REMOVE ||
            service_session_note_action_for_disk(
                SERVICE_SESSION_NOTE_SUSPENDED,
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN, false) !=
                SERVICE_SESSION_NOTE_REMOVE ||
            service_session_note_action_for_disk(
                SERVICE_SESSION_NOTE_SUSPENDED,
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN, true) !=
                SERVICE_SESSION_NOTE_STORE ||
            service_session_note_action_for_disk(
                SERVICE_SESSION_NOTE_SHUTTING_DOWN,
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN, true) !=
                SERVICE_SESSION_NOTE_STORE)
            return 14990;
    }

    // 14991: startup disk-state classification distinguishes current-boot notes
    // from previous-boot, corrupt, unreadable, and absent files.
    {
        const ServiceBootIdentity bootA = token_from(60);
        const ServiceBootIdentity bootB = token_from(61);
        ServiceSessionNoteRecord recA = {};
        service_session_note_initialize(&recA, SERVICE_SESSION_NOTE_SUSPENDED, bootA);
        if (service_session_note_disk_state_from_startup(false, false, recA, true, bootB) !=
                SERVICE_SESSION_NOTE_DISK_ABSENT ||
            service_session_note_disk_state_from_startup(true, false, recA, true, bootB) !=
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN ||
            service_session_note_disk_state_from_startup(true, true, recA, true, bootB) !=
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN ||
            service_session_note_disk_state_from_startup(true, true, recA, false, bootA) !=
                SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN ||
            service_session_note_disk_state_from_startup(true, true, recA, true, bootA) !=
                SERVICE_SESSION_NOTE_DISK_CURRENT_SUSPENDED)
            return 14991;
    }

    // 14992: cancelling automatic lifecycle work clears logon/readiness fields
    // without wiping pending selected-GPU PnP, suspend/resume diagnostics, or
    // session logoff events.
    {
        const gc_u32 kLogoff = 6u;
        const gc_u32 kLogon = 5u;
        ServiceLifecycleInbox inbox = {};
        inbox.sessionEventPending = true;
        inbox.sessionEventType = kLogon;
        inbox.sessionEventSessionId = 2u;
        inbox.logonSessionEventPending = true;
        inbox.logonSessionEventSessionId = 2u;
        inbox.logoffPending = true;
        inbox.logoffSessionId = 1u;
        inbox.unresolvedLogonPending = true;
        inbox.unresolvedLogonSessionId = 2u;
        inbox.unresolvedLogonTrigger = SERVICE_LIFECYCLE_TRIGGER_WTS_LOGON;
        inbox.taskHandoffPending = true;
        inbox.taskHandoffIdentity.valid = 1;
        inbox.prerequisiteSignalPending = true;
        inbox.devnodesChangedPending = true;
        inbox.selectedGpuRemovalPending = true;
        inbox.selectedGpuArrivalPending = true;
        inbox.suspendDiagnosticPending = true;
        inbox.suspendDiagnosticGeneration = 9u;
        inbox.resumeDiagnosticPending = true;
        inbox.resumeDiagnosticGeneration = 9u;
        inbox.resumeDiagnosticWake = true;
        memcpy(inbox.prerequisiteReason, "ready", 6);

        service_lifecycle_inbox_cancel_automatic_work(&inbox, kLogoff);
        if (inbox.sessionEventPending || inbox.logonSessionEventPending ||
            inbox.unresolvedLogonPending || inbox.taskHandoffPending ||
            inbox.taskHandoffIdentity.valid || inbox.prerequisiteSignalPending ||
            inbox.devnodesChangedPending || inbox.prerequisiteReason[0] != 0)
            return 14992;
        if (!inbox.logoffPending || inbox.logoffSessionId != 1u ||
            !inbox.selectedGpuRemovalPending || !inbox.selectedGpuArrivalPending ||
            !inbox.suspendDiagnosticPending || inbox.suspendDiagnosticGeneration != 9u ||
            !inbox.resumeDiagnosticPending || inbox.resumeDiagnosticGeneration != 9u ||
            !inbox.resumeDiagnosticWake)
            return 14992;
        // A pending LOGOFF in sessionEventPending also survives cancellation.
        inbox.sessionEventPending = true;
        inbox.sessionEventType = kLogoff;
        inbox.sessionEventSessionId = 3u;
        service_lifecycle_inbox_cancel_automatic_work(&inbox, kLogoff);
        if (!inbox.sessionEventPending || inbox.sessionEventType != kLogoff ||
            inbox.sessionEventSessionId != 3u)
            return 14992;
    }
    return 0;
}

int run_service_boot_session_tests() {
    // 14960: a token carries the tag and 96 random bits; zero random bits are
    // not a token, and neither is an untagged (BootIdentifier-shaped) value.
    {
        const ServiceBootIdentity t = token_from(3);
        if ((uint32_t)(t.high >> 32) != SERVICE_BOOT_SESSION_TAG ||
            !service_boot_identity_is_session_token(t) ||
            !service_boot_identity_valid(t))
            return 14960;
        uint8_t zero[12] = {};
        if (service_boot_identity_is_session_token(
                service_boot_session_token_from_random(zero)))
            return 14960;
        ServiceBootIdentity legacy = {};
        legacy.high = 0x11f0aaaa12345678ull;  // made up, BootIdentifier-shaped
        legacy.low = 0x9abcdef012345678ull;
        if (service_boot_identity_is_session_token(legacy)) return 14960;
    }

    // 14961: different random bytes make different tokens; the fingerprint
    // follows the random part.
    {
        const ServiceBootIdentity a = token_from(3), b = token_from(4);
        if (service_boot_identity_equal(a, b)) return 14961;
        if (service_boot_session_fingerprint(a) == service_boot_session_fingerprint(b))
            return 14961;
        if (service_boot_session_fingerprint(a) != service_boot_session_fingerprint(token_from(3)))
            return 14961;
    }

    // 14962: the class string round-trips, in both character widths, and
    // upper-case digits are accepted.
    {
        const ServiceBootIdentity t = token_from(9);
        char narrow[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
        wchar_t wide[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
        if (!service_boot_session_format_class(t, narrow, sizeof(narrow)) ||
            !service_boot_session_format_class(t, wide, SERVICE_BOOT_SESSION_CLASS_CHARS + 1))
            return 14962;
        if (strlen(narrow) != SERVICE_BOOT_SESSION_CLASS_CHARS || strncmp(narrow, "47435342", 8) != 0)
            return 14962;
        ServiceBootIdentity back = {}, backWide = {}, backUpper = {};
        if (!service_boot_session_parse_class(narrow, strlen(narrow), &back) ||
            !service_boot_identity_equal(back, t))
            return 14962;
        if (!service_boot_session_parse_class(wide, SERVICE_BOOT_SESSION_CLASS_CHARS, &backWide) ||
            !service_boot_identity_equal(backWide, t))
            return 14962;
        char upper[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
        for (unsigned i = 0; i < SERVICE_BOOT_SESSION_CLASS_CHARS; ++i)
            upper[i] = (narrow[i] >= 'a' && narrow[i] <= 'f') ? (char)(narrow[i] - 32) : narrow[i];
        if (!service_boot_session_parse_class(upper, strlen(upper), &backUpper) ||
            !service_boot_identity_equal(backUpper, t))
            return 14962;
        char small[8] = {};
        if (service_boot_session_format_class(t, small, sizeof(small))) return 14962;
    }

    // 14963: anything that is not exactly a tagged 32-digit token is refused
    // and yields no identity.
    {
        const char* bad[] = {
            "",
            "47435342",
            "4743534200000001000000000000000",     // 31 digits
            "474353420000000100000000000000000",   // 33 digits
            "47435342000000010000000000000g00",   // non-hex
            "11f0aaaa123456789abcdef012345678",   // untagged
            "47435342000000000000000000000000",   // tag, no random bits
            "bogus",
        };
        for (const char* text : bad) {
            ServiceBootIdentity id = token_from(1);
            if (service_boot_session_parse_class(text, strlen(text), &id) ||
                service_boot_identity_valid(id))
                return 14963;
        }
        ServiceBootIdentity id = {};
        if (service_boot_session_parse_class((const char*)nullptr, 32, &id)) return 14963;
    }

    // 14964: a fresh session: the first resolution creates key 0 with its own
    // candidate.
    {
        FakeRegistry reg = {};
        FakeStore store = {&reg, {}, false};
        const ServiceBootIdentity a = token_from(20);
        const ServiceBootSessionOutcome o = service_boot_session_resolve(store, a);
        if (o.resolution != SERVICE_BOOT_SESSION_CREATED || o.keyIndex != 0 ||
            o.malformedKeys != 0 || !service_boot_identity_equal(o.identity, a))
            return 14964;
    }

    // 14965: every later process, with its own candidate, reuses the token
    // the first one created: one token per session, no lock.
    {
        FakeRegistry reg = {};
        FakeStore first = {&reg, {}, false}, second = {&reg, {}, false};
        const ServiceBootIdentity a = token_from(21), b = token_from(22);
        const ServiceBootSessionOutcome oa = service_boot_session_resolve(first, a);
        const ServiceBootSessionOutcome ob = service_boot_session_resolve(second, b);
        if (oa.resolution != SERVICE_BOOT_SESSION_CREATED ||
            ob.resolution != SERVICE_BOOT_SESSION_REUSED ||
            !service_boot_identity_equal(ob.identity, a) ||
            service_boot_identity_equal(ob.identity, b))
            return 14965;
    }

    // 14966: a key that names no token (a registry import recreates it
    // without its class) is skipped, never rewritten, and every process lands
    // on the same next key.
    {
        FakeRegistry reg = {};
        reg.exists[0] = true;  // class-less, as after an import
        FakeStore p1 = {&reg, {}, false}, p2 = {&reg, {}, false};
        const ServiceBootIdentity a = token_from(30), b = token_from(31);
        const ServiceBootSessionOutcome oa = service_boot_session_resolve(p1, a);
        const ServiceBootSessionOutcome ob = service_boot_session_resolve(p2, b);
        if (oa.resolution != SERVICE_BOOT_SESSION_CREATED || oa.keyIndex != 1 ||
            oa.malformedKeys != 1 || ob.resolution != SERVICE_BOOT_SESSION_REUSED ||
            ob.keyIndex != 1 || !service_boot_identity_equal(ob.identity, a))
            return 14966;
        if (reg.cls[0][0] != '\0') return 14966;  // key 0 left as it was
    }

    // 14967: a well-formed but garbage class ("bogus") is skipped the same way.
    {
        FakeRegistry reg = {};
        reg.exists[0] = true;
        snprintf(reg.cls[0], sizeof(reg.cls[0]), "bogus");
        FakeStore store = {&reg, {}, false};
        const ServiceBootSessionOutcome o = service_boot_session_resolve(store, token_from(32));
        if (o.resolution != SERVICE_BOOT_SESSION_CREATED || o.keyIndex != 1 ||
            strcmp(reg.cls[0], "bogus") != 0)
            return 14967;
    }

    // 14968: when every key is unusable the boot cannot be identified, and no
    // identity comes back.
    {
        FakeRegistry reg = {};
        for (unsigned i = 0; i < SERVICE_BOOT_SESSION_MAX_KEYS; ++i) reg.exists[i] = true;
        FakeStore store = {&reg, {}, false};
        const ServiceBootSessionOutcome o = service_boot_session_resolve(store, token_from(33));
        if (o.resolution != SERVICE_BOOT_SESSION_MALFORMED ||
            o.malformedKeys != SERVICE_BOOT_SESSION_MAX_KEYS ||
            service_boot_identity_valid(o.identity))
            return 14968;
    }

    // 14969: a registry failure stops at once: it does not move on to the
    // next key (another process would not), and yields no identity.
    {
        FakeRegistry reg = {};
        FakeStore store = {&reg, {}, false};
        store.failAt[0] = true;
        const ServiceBootSessionOutcome o = service_boot_session_resolve(store, token_from(34));
        if (o.resolution != SERVICE_BOOT_SESSION_STORE_FAILED || o.keyIndex != 0 ||
            reg.calls != 1 || reg.exists[1] || service_boot_identity_valid(o.identity))
            return 14969;
    }

    // 14970: a store that claims it created a key holding someone else's
    // token is broken; nothing is adopted under "created".
    {
        FakeRegistry reg = {};
        FakeStore first = {&reg, {}, false};
        service_boot_session_resolve(first, token_from(35));
        FakeStore liar = {&reg, {}, true};
        const ServiceBootSessionOutcome o = service_boot_session_resolve(liar, token_from(36));
        if (o.resolution != SERVICE_BOOT_SESSION_STORE_FAILED ||
            service_boot_identity_valid(o.identity))
            return 14970;
    }

    // 14971: an invalid candidate (no random bits) never reaches the store.
    {
        FakeRegistry reg = {};
        FakeStore store = {&reg, {}, false};
        uint8_t zero[12] = {};
        const ServiceBootSessionOutcome o = service_boot_session_resolve(store,
            service_boot_session_token_from_random(zero));
        if (o.resolution != SERVICE_BOOT_SESSION_STORE_FAILED || reg.calls != 0) return 14971;
    }

    // 14972: the resolution names used by the log line.
    if (strcmp(service_boot_session_resolution_name(SERVICE_BOOT_SESSION_CREATED), "created") != 0 ||
        strcmp(service_boot_session_resolution_name(SERVICE_BOOT_SESSION_REUSED), "reused") != 0 ||
        strcmp(service_boot_session_resolution_name(SERVICE_BOOT_SESSION_STORE_FAILED), "store-failed") != 0 ||
        strcmp(service_boot_session_resolution_name(SERVICE_BOOT_SESSION_MALFORMED), "malformed") != 0)
        return 14972;

    // 14973: the field case, as the handback plan sees it after the fix: a
    // marker from the previous session (different token) is another boot...
    {
        OwnershipHandbackInputs in = {};
        in.markerPresent = in.markerValid = in.currentBootKnown = true;
        in.sameBoot = service_boot_identity_equal(token_from(40), token_from(41));
        const OwnershipHandbackPlan plan = ownership_handback_plan(in,
            ownership_handback_windows_start_scope(false));
        if (in.sameBoot || plan.verdict != OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT ||
            !plan.deleteMarker || plan.scope != OWNERSHIP_HANDBACK_SCOPE_NONE)
            return 14973;
        // ...while one from this session still hands back in full.
        in.sameBoot = service_boot_identity_equal(token_from(40), token_from(40));
        const OwnershipHandbackPlan same = ownership_handback_plan(in,
            ownership_handback_windows_start_scope(false));
        if (same.verdict != OWNERSHIP_HANDBACK_RUN || same.scope != OWNERSHIP_HANDBACK_SCOPE_FULL)
            return 14973;
    }

    // 14976: a token-bound marker from another boot pauses automatic restore.
    {
        OwnershipHandbackPlan plan = {};
        plan.verdict = OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT;
        if (!ownership_handback_other_boot_pauses_auto_restore(plan, true, SERVICE_SESSION_NOTE_NONE))
            return 14976;
    }

    // 14977: a marker bound to the old boot-invariant identity proves nothing
    // about its boot: discarded, no pause (the first start after upgrading).
    {
        OwnershipHandbackPlan plan = {};
        plan.verdict = OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT;
        if (ownership_handback_other_boot_pauses_auto_restore(plan, false, SERVICE_SESSION_NOTE_NONE))
            return 14977;
    }

    // 14978: nothing else pauses: no marker, a same-boot handback, an
    // unprovable marker, or a handback that gave up (which has its own lockout).
    {
        const OwnershipHandbackVerdict others[] = {
            OWNERSHIP_HANDBACK_NO_MARKER, OWNERSHIP_HANDBACK_RUN,
            OWNERSHIP_HANDBACK_DISCARD_UNPROVEN,
            OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED,
        };
        for (OwnershipHandbackVerdict v : others) {
            OwnershipHandbackPlan plan = {};
            plan.verdict = v;
            if (ownership_handback_other_boot_pauses_auto_restore(plan, true,
                    SERVICE_SESSION_NOTE_NONE)) return 14978;
        }
    }

    // 14979: end to end over the plan: the legacy marker the first start
    // after upgrading may find compares unequal to the new token (another
    // boot) and still does not pause.
    {
        ServiceBootIdentity legacy = {};
        legacy.high = 0x11f0aaaa12345678ull;
        legacy.low = 0x9abcdef012345678ull;
        OwnershipHandbackInputs in = {};
        in.markerPresent = in.markerValid = in.currentBootKnown = true;
        in.sameBoot = service_boot_identity_equal(legacy, token_from(42));
        const OwnershipHandbackPlan plan = ownership_handback_plan(in,
            ownership_handback_windows_start_scope(false));
        if (plan.verdict != OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT ||
            ownership_handback_other_boot_pauses_auto_restore(plan,
                service_boot_identity_is_session_token(legacy), SERVICE_SESSION_NOTE_NONE))
            return 14979;
    }

    if (int rc = run_session_note_cases()) return rc;

#if defined(_WIN32)
    if (int rc = run_boot_session_registry_cases()) return rc;
#endif
    return 0;
}

#if defined(_WIN32)

namespace {

struct ScratchKey {
    wchar_t path[128] = {};
    HKEY key = nullptr;
    ~ScratchKey() {
        if (key) RegCloseKey(key);
        if (path[0]) RegDeleteTreeW(HKEY_CURRENT_USER, path);
    }
};

// The class a key carries, as the store would read it.
bool read_class(HKEY parent, const wchar_t* name, wchar_t* out, DWORD outChars) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(parent, name, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    DWORD chars = outChars;
    LSTATUS status = RegQueryInfoKeyW(key, out, &chars, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

}  // namespace

static int run_boot_session_registry_cases() {
    ScratchKey scratch;
    swprintf(scratch.path, 128, L"Software\\GreenCurveRegressionBootSession-%lu-%llu",
        (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, scratch.path, 0, nullptr, REG_OPTION_VOLATILE,
            KEY_ALL_ACCESS, nullptr, &scratch.key, &disposition) != ERROR_SUCCESS ||
        disposition != REG_CREATED_NEW_KEY)
        return 14980;

    ServiceBootSessionRegistryStore store = {};
    store.root = scratch.key;
    store.parentPath = nullptr;
    store.view = 0;

    // 14980: the first resolution creates the volatile key with its token as
    // the class.
    const ServiceBootIdentity a = token_from(50);
    const ServiceBootSessionOutcome oa = service_boot_session_resolve(store, a);
    if (oa.resolution != SERVICE_BOOT_SESSION_CREATED || oa.keyIndex != 0 ||
        !service_boot_identity_equal(oa.identity, a))
        return 14980;

    // 14981: a second "process" with another candidate gets the first token
    // back: Windows ignores the class for a key that exists, which is the
    // whole lock-free publication.
    ServiceBootSessionRegistryStore other = store;
    const ServiceBootSessionOutcome ob = service_boot_session_resolve(other, token_from(51));
    if (ob.resolution != SERVICE_BOOT_SESSION_REUSED ||
        !service_boot_identity_equal(ob.identity, a))
        return 14981;
    wchar_t cls[64] = {};
    wchar_t expected[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
    service_boot_session_format_class(a, expected, SERVICE_BOOT_SESSION_CLASS_CHARS + 1);
    if (!read_class(scratch.key, L"BootSession", cls, 64) || wcscmp(cls, expected) != 0)
        return 14981;

    // 14982: the session key really is volatile: Windows refuses a
    // non-volatile child under it, so it cannot outlive the boot.
    {
        HKEY session = nullptr, child = nullptr;
        if (RegOpenKeyExW(scratch.key, L"BootSession", 0, KEY_CREATE_SUB_KEY, &session) != ERROR_SUCCESS)
            return 14982;
        LSTATUS status = RegCreateKeyExW(session, L"probe", 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_READ, nullptr, &child, &disposition);
        if (child) RegCloseKey(child);
        RegCloseKey(session);
        if (status != ERROR_CHILD_MUST_BE_VOLATILE) return 14982;
    }

    // 14983: a key recreated without its class (a registry import) is skipped
    // and left alone; the next name takes the token, and a second process
    // converges on it.
    {
        ScratchKey second;
        swprintf(second.path, 128, L"%ls-import", scratch.path);
        if (RegCreateKeyExW(HKEY_CURRENT_USER, second.path, 0, nullptr, REG_OPTION_VOLATILE,
                KEY_ALL_ACCESS, nullptr, &second.key, &disposition) != ERROR_SUCCESS)
            return 14983;
        HKEY imported = nullptr;
        if (RegCreateKeyExW(second.key, L"BootSession", 0, nullptr, REG_OPTION_VOLATILE,
                KEY_READ, nullptr, &imported, &disposition) != ERROR_SUCCESS)
            return 14983;
        RegCloseKey(imported);
        ServiceBootSessionRegistryStore s1 = {}, s2 = {};
        s1.root = s2.root = second.key;
        const ServiceBootIdentity c = token_from(52);
        const ServiceBootSessionOutcome o1 = service_boot_session_resolve(s1, c);
        const ServiceBootSessionOutcome o2 = service_boot_session_resolve(s2, token_from(53));
        if (o1.resolution != SERVICE_BOOT_SESSION_CREATED || o1.keyIndex != 1 ||
            o1.malformedKeys != 1 || o2.resolution != SERVICE_BOOT_SESSION_REUSED ||
            o2.keyIndex != 1 || !service_boot_identity_equal(o2.identity, c))
            return 14983;
        if (!read_class(second.key, L"BootSession", cls, 64) || cls[0] != L'\0') return 14983;
        if (!read_class(second.key, L"BootSession.1", cls, 64)) return 14983;
    }

    // 14984: a registry failure (the parent cannot be opened) is reported as
    // such, with the failing step.
    {
        // A non-volatile parent cannot be created below the volatile scratch
        // key, which is a deterministic registry refusal.
        ServiceBootSessionRegistryStore broken = {};
        broken.root = HKEY_CURRENT_USER;
        broken.view = 0;
        wchar_t below[160] = {};
        swprintf(below, 160, L"%ls\\nonvolatile-parent", scratch.path);
        broken.parentPath = below;
        const ServiceBootSessionOutcome o = service_boot_session_resolve(broken, token_from(54));
        if (o.resolution != SERVICE_BOOT_SESSION_STORE_FAILED ||
            broken.lastStatus != ERROR_CHILD_MUST_BE_VOLATILE ||
            !broken.lastStep || strcmp(broken.lastStep, "parent") != 0)
            return 14984;
    }

    // 14985: key names are stable: "BootSession", then "BootSession.1".."9".
    {
        wchar_t name[16] = {};
        if (!ServiceBootSessionRegistryStore::key_name(0, name, 16) || wcscmp(name, L"BootSession") != 0 ||
            !ServiceBootSessionRegistryStore::key_name(3, name, 16) || wcscmp(name, L"BootSession.3") != 0 ||
            ServiceBootSessionRegistryStore::key_name(10, name, 16))
            return 14985;
    }
    return 0;
}

#endif
