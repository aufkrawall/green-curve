// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Recovery proof clock. QueryUnbiasedInterruptTime advances only while Windows
// is awake, so standby/hibernate cannot satisfy the driver-recovery proof.

#include "service_recovery_policy.h"
#include "service_boot_session_policy.h"
#include "service_boot_session_win32.h"

#define SERVICE_OC_STABILIZATION_WINDOW_MS AUTO_RESTORE_STABILITY_WINDOW_MS

static bool service_auto_restore_is_locked_out(DWORD* reasonOut);
static void service_latch_auto_restore_lockout(DWORD reason, const char* context);
// Driver image versions (main_service_runtime_identity.cpp).
static bool service_get_file_version(const WCHAR* path, DWORD* outMs, DWORD* outLs);
static bool service_get_module_version(HMODULE mod, DWORD* outMs, DWORD* outLs);
static bool service_get_nvapi_disk_path(WCHAR* out, size_t outCount);
static volatile LONG g_serviceOcProofInvalidated = 0;

static bool service_query_unbiased_time_100ns(ULONGLONG* out) {
    if (!out) return false;
    *out = 0;
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!kernel32) return false;
    typedef BOOL (WINAPI *QueryUnbiasedInterruptTimeFn)(PULONGLONG);
    QueryUnbiasedInterruptTimeFn query = reinterpret_cast<QueryUnbiasedInterruptTimeFn>(
        GetProcAddress(kernel32, "QueryUnbiasedInterruptTime"));
    if (!query) return false;
    ULONGLONG value = 0;
    if (!query(&value) || value == 0) return false;
    *out = value;
    return true;
}

// What every persisted record means by "this boot" (service_boot_session_policy.h):
// a token minted once per kernel session and kept as the class of a volatile
// key under the service's own HKLM key. Resolved once per process; the token
// cannot change while the kernel session lives, so the cache can never go
// stale in a way a fresh process would not see too.
static INIT_ONCE g_serviceBootSessionOnce = INIT_ONCE_STATIC_INIT;
static ServiceBootIdentity g_serviceBootSessionIdentity = {};

static BOOL CALLBACK service_resolve_boot_session_once(PINIT_ONCE, PVOID, PVOID*) {
    uint8_t random[12] = {};
    NTSTATUS rng = BCryptGenRandom(nullptr, random, sizeof(random),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (rng < 0) {
        debug_log("boot session: RNG failed (status 0x%08lx); this boot cannot be identified\n",
            (unsigned long)rng);
        return FALSE;
    }
    const ServiceBootIdentity candidate = service_boot_session_token_from_random(random);
    SecureZeroMemory(random, sizeof(random));
    ServiceBootSessionRegistryStore store = {};
    store.root = HKEY_LOCAL_MACHINE;
    store.parentPath = L"SOFTWARE\\GreenCurve";
    store.view = KEY_WOW64_64KEY;
    const ServiceBootSessionOutcome outcome =
        service_boot_session_resolve(store, candidate);
    if (outcome.resolution != SERVICE_BOOT_SESSION_CREATED &&
        outcome.resolution != SERVICE_BOOT_SESSION_REUSED) {
        // Retried by the next caller (a failed INIT_ONCE stays uninitialized);
        // logged on the 1st, 2nd, 4th, 8th ... failure so a registry that
        // stays broken cannot flood the log.
        static volatile LONG s_failures = 0;
        const LONG n = InterlockedIncrement(&s_failures);
        if ((n & (n - 1)) == 0) debug_log("boot session: unresolved (failure %ld: %s, key %u, %u malformed, step=%s status=%ld); this boot cannot be identified, so every same-boot check fails closed\n",
            (long)n, service_boot_session_resolution_name(outcome.resolution), outcome.keyIndex,
            outcome.malformedKeys, store.lastStep ? store.lastStep : "-",
            (long)store.lastStatus);
        return FALSE;
    }
    g_serviceBootSessionIdentity = outcome.identity;
    debug_log("boot session: %s token %08x (key %u, %u malformed key(s) skipped)\n",
        service_boot_session_resolution_name(outcome.resolution),
        (unsigned)service_boot_session_fingerprint(outcome.identity),
        outcome.keyIndex, outcome.malformedKeys);
    return TRUE;
}

static bool service_query_boot_identity(ServiceBootIdentity* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!InitOnceExecuteOnce(&g_serviceBootSessionOnce,
            service_resolve_boot_session_once, nullptr, nullptr))
        return false;
    *out = g_serviceBootSessionIdentity;
    return service_boot_identity_is_session_token(*out);
}

static bool service_oc_apply_stamp_path(char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    char dir[MAX_PATH] = {};
    if (!resolve_service_machine_data_dir(dir, sizeof(dir))) return false;
    return SUCCEEDED(StringCchPrintfA(out, outSize, "%s\\service_oc_apply_stamp.bin", dir));
}

static bool service_clear_oc_apply_stamp() {
    InterlockedExchange(&g_serviceOcProofInvalidated, 1);
    char path[MAX_PATH] = {};
    if (!service_oc_apply_stamp_path(path, sizeof(path))) return false;
    if (gc_DeleteFileUtf8(path)) return true;
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static bool service_invalidate_oc_apply_proof_before_write() {
    bool ok = service_clear_oc_apply_stamp();
    if (!ok) {
        debug_log("oc stabilization: old proof could not be invalidated before hardware write; automatic restore is locked out\n");
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "old stability proof could not be invalidated before a hardware write");
    }
    return ok;
}

static bool service_commit_oc_apply_stamp(
    const ServiceOcApplyProofStamp& stamp, const char* successKind) {
    if (stamp.magic != SERVICE_OC_APPLY_STAMP_MAGIC ||
        stamp.version != SERVICE_OC_APPLY_STAMP_VERSION ||
        stamp.size != sizeof(stamp) || stamp.reserved != 0 ||
        !service_boot_identity_valid(stamp.bootIdentity) ||
        stamp.awakeTime100ns == 0) {
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "invalid stability proof could not be committed");
        return false;
    }
    char path[MAX_PATH] = {};
    if (!service_oc_apply_stamp_path(path, sizeof(path))) {
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof path could not be resolved");
        return false;
    }
    char pathErr[256] = {};
    if (!ensure_parent_directory_for_file(path, pathErr, sizeof(pathErr))) {
        debug_log("oc stabilization: cannot create proof directory: %s\n",
            pathErr[0] ? pathErr : "unknown error");
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof directory could not be created");
        return false;
    }

    char tempPath[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(tempPath, ARRAY_COUNT(tempPath), "%s.tmp.%lu.%llu", path,
            (unsigned long)GetCurrentProcessId(),
            (unsigned long long)GetTickCount64()))) {
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof temporary path could not be formed");
        return false;
    }
    HANDLE h = gc_CreateFileUtf8(tempPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        debug_log("oc stabilization: proof temp create failed (error=%lu)\n", GetLastError());
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof file could not be created");
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(h, &stamp, sizeof(stamp), &written, nullptr) &&
        written == sizeof(stamp) && FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (ok) {
        ok = gc_MoveFileExUtf8(tempPath, path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!ok) {
        DWORD error = GetLastError();
        gc_DeleteFileUtf8(tempPath);
        service_clear_oc_apply_stamp();
        debug_log("oc stabilization: proof commit failed (error=%lu); no proof retained\n", error);
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof commit failed");
        return false;
    }
    debug_log("oc stabilization: %s v%u proof boot=%016llx-%016llx awake100ns=%llu (window=%llu ms)\n",
        successKind && successKind[0] ? successKind : "committed",
        (unsigned)SERVICE_OC_APPLY_STAMP_VERSION,
        (unsigned long long)stamp.bootIdentity.high,
        (unsigned long long)stamp.bootIdentity.low,
        (unsigned long long)stamp.awakeTime100ns,
        (unsigned long long)SERVICE_OC_STABILIZATION_WINDOW_MS);
    InterlockedExchange(&g_serviceOcProofInvalidated, 0);
    return true;
}

static bool service_record_oc_apply_stamp() {
    ServiceOcApplyProofStamp stamp = {};
    stamp.magic = SERVICE_OC_APPLY_STAMP_MAGIC;
    stamp.version = SERVICE_OC_APPLY_STAMP_VERSION;
    stamp.size = sizeof(stamp);
    // The driver the settings were applied under; unknown stays 0/0, which only
    // forgoes the driver-update exemption.
    DWORD driverMs = 0, driverLs = 0;
    if (service_get_module_version(g_app.hNvApi, &driverMs, &driverLs)) {
        stamp.driverVersionMs = driverMs;
        stamp.driverVersionLs = driverLs;
    }
    if (!service_query_boot_identity(&stamp.bootIdentity) ||
        !service_query_unbiased_time_100ns(&stamp.awakeTime100ns)) {
        debug_log("oc stabilization: proof clock unavailable; deleting prior proof (fail closed)\n");
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "new stability proof clock was unavailable");
        return false;
    }
    return service_commit_oc_apply_stamp(stamp, "recorded fresh");
}

static bool service_read_oc_apply_proof(ServiceOcApplyProofStamp* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    char path[MAX_PATH] = {};
    if (!service_oc_apply_stamp_path(path, sizeof(path))) return false;
    HANDLE h = gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            debug_log("oc stabilization: proof unreadable (error=%lu); failing closed\n", error);
        }
        return false;
    }
    DWORD read = 0;
    BYTE trailing = 0;
    bool ok = ReadFile(h, out, sizeof(*out), &read, nullptr) && read == sizeof(*out);
    DWORD trailingRead = 0;
    if (ok) ok = ReadFile(h, &trailing, sizeof(trailing), &trailingRead, nullptr) && trailingRead == 0;
    CloseHandle(h);
    if (!ok || out->magic != SERVICE_OC_APPLY_STAMP_MAGIC ||
        out->version != SERVICE_OC_APPLY_STAMP_VERSION ||
        out->size != sizeof(*out) || out->reserved != 0 ||
        !service_boot_identity_valid(out->bootIdentity) ||
        out->awakeTime100ns == 0) {
        debug_log("oc stabilization: rejected legacy/corrupt proof stamp; a new successful apply is required\n");
        gc_DeleteFileUtf8(path);
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static bool service_capture_mature_oc_apply_proof(
    ServiceOcApplyProofStamp* out, ULONGLONG* proofAgeMsOut = nullptr) {
    if (out) memset(out, 0, sizeof(*out));
    if (proofAgeMsOut) *proofAgeMsOut = 0;
    if (!out || InterlockedExchangeAdd(&g_serviceOcProofInvalidated, 0) != 0 ||
        !service_read_oc_apply_proof(out)) return false;
    ServiceBootIdentity currentBoot = {};
    ULONGLONG currentAwake = 0;
    ULONGLONG ageMs = 0;
    bool valid = service_query_boot_identity(&currentBoot) &&
        service_query_unbiased_time_100ns(&currentAwake) &&
        service_compute_proof_age_ms(out, currentBoot, currentAwake, &ageMs);
    if (proofAgeMsOut) *proofAgeMsOut = ageMs;
    if (!service_should_preserve_proof_after_standby(valid, ageMs,
            SERVICE_OC_STABILIZATION_WINDOW_MS)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    debug_log("oc stabilization: standby captured mature proof age=%llu ms for preservation\n",
        (unsigned long long)ageMs);
    return true;
}

static bool service_restore_mature_oc_apply_proof(
    const ServiceOcApplyProofStamp& stamp) {
    ServiceBootIdentity currentBoot = {};
    ULONGLONG currentAwake = 0;
    ULONGLONG ageMs = 0;
    bool valid = service_query_boot_identity(&currentBoot) &&
        service_query_unbiased_time_100ns(&currentAwake) &&
        service_compute_proof_age_ms(&stamp, currentBoot, currentAwake, &ageMs);
    if (!service_should_preserve_proof_after_standby(valid, ageMs,
            SERVICE_OC_STABILIZATION_WINDOW_MS)) {
        service_clear_oc_apply_stamp();
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "mature standby proof could not be revalidated after restore");
        return false;
    }
    return service_commit_oc_apply_stamp(stamp, "preserved mature standby");
}

static bool service_auto_restore_allowed_after_driver_event(DWORD* lockoutReasonOut = nullptr,
    ULONGLONG* successfulApplyAgeMsOut = nullptr) {
    if (lockoutReasonOut) *lockoutReasonOut = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (successfulApplyAgeMsOut) *successfulApplyAgeMsOut = 0;
    if (InterlockedExchangeAdd(&g_serviceOcProofInvalidated, 0) != 0) return false;
    DWORD lockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
    if (service_auto_restore_is_locked_out(&lockoutReason)) {
        if (lockoutReasonOut) *lockoutReasonOut = lockoutReason;
        return false;
    }
    ServiceOcApplyProofStamp stamp = {};
    if (!service_read_oc_apply_proof(&stamp)) return false;
    ServiceBootIdentity bootIdentity = {};
    ULONGLONG awakeTime100ns = 0;
    if (!service_query_boot_identity(&bootIdentity) ||
        !service_query_unbiased_time_100ns(&awakeTime100ns)) {
        debug_log("oc stabilization: proof clock unavailable during eligibility check (fail closed)\n");
        return false;
    }
    ULONGLONG ageMs = 0;
    if (!service_compute_proof_age_ms(&stamp, bootIdentity, awakeTime100ns, &ageMs)) {
        debug_log("oc stabilization: proof boot/clock mismatch (proofBoot=%016llx-%016llx currentBoot=%016llx-%016llx proofAwake=%llu currentAwake=%llu; fail closed)\n",
            (unsigned long long)stamp.bootIdentity.high,
            (unsigned long long)stamp.bootIdentity.low,
            (unsigned long long)bootIdentity.high,
            (unsigned long long)bootIdentity.low,
            (unsigned long long)stamp.awakeTime100ns,
            (unsigned long long)awakeTime100ns);
        return false;
    }
    if (successfulApplyAgeMsOut) *successfulApplyAgeMsOut = ageMs;
    if (should_auto_restore_after_driver_event(true, ageMs, false)) return true;
    // Immature proof: allowed only when the driver was verifiably updated since
    // the apply (stamped image version vs the image now on disk).
    WCHAR nvapiPath[MAX_PATH] = {};
    DWORD diskMs = 0, diskLs = 0;
    const bool diskKnown = service_get_nvapi_disk_path(nvapiPath, ARRAY_COUNT(nvapiPath)) &&
        service_get_file_version(nvapiPath, &diskMs, &diskLs);
    const bool updated = diskKnown && service_driver_version_changed(
        stamp.driverVersionMs, stamp.driverVersionLs, diskMs, diskLs);
    const WCHAR* diskImage = wcsrchr(nvapiPath, L'\\');
    debug_log("oc stabilization: proof age %llu ms is below the %llu ms window; driver at apply %u.%u.%u.%u, on disk (%ls) %u.%u.%u.%u -> %s\n",
        (unsigned long long)ageMs, (unsigned long long)SERVICE_OC_STABILIZATION_WINDOW_MS,
        (unsigned)(stamp.driverVersionMs >> 16), (unsigned)(stamp.driverVersionMs & 0xFFFFu),
        (unsigned)(stamp.driverVersionLs >> 16), (unsigned)(stamp.driverVersionLs & 0xFFFFu),
        diskImage ? diskImage + 1 : L"none",
        (unsigned)(diskMs >> 16), (unsigned)(diskMs & 0xFFFFu),
        (unsigned)(diskLs >> 16), (unsigned)(diskLs & 0xFFFFu),
        updated ? "driver updated, accepted (not stability evidence)" : "refused");
    return service_driver_recovery_proof_accepts(ageMs, SERVICE_OC_STABILIZATION_WINDOW_MS, updated);
}
