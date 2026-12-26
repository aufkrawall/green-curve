// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "app_shared.h"
#include "gpu_selection_policy.h"

// trim_ascii, streqi_ascii, parse_int_strict, set_message, parse_cli_point_arg_w,
// parse_fan_value and config_section_header_matches_ascii moved to
// config_text_utils.cpp: they are platform-neutral, and this file is a Win32
// implementation (named-mutex config locking + Unicode INI storage).  Keeping
// them here made them unreachable from the Linux binary and from the
// config_strings fuzz target on a Linux host.

#include "config_storage_lock_win32.h"

static volatile LONG g_configMutexTestTimeoutMs = -1;

void config_storage_lock_set_test_timeout_ms(int timeoutMs) {
    InterlockedExchange(&g_configMutexTestTimeoutMs,
        timeoutMs >= 0 ? (LONG)timeoutMs : -1);
}

static DWORD config_lock_timeout_ms() {
    const LONG testTimeout = InterlockedCompareExchange(
        &g_configMutexTestTimeoutMs, -1, -1);
    return testTimeout >= 0 ? (DWORD)testTimeout : CONFIG_LOCK_DEFAULT_TIMEOUT_MS;
}

// The GUI runs in an interactive WTS session while the service runs in session
// 0, and several accounts may be signed in at once.  The lock that serializes
// config files is therefore neither session-local nor shared by every
// account: see config_storage_lock_win32.h for the account and machine locks
// and the order they are taken in.
bool config_storage_lock_prepare(char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    HANDLE account = nullptr;
    HANDLE machine = nullptr;
    if (config_lock_process_handles(&account, &machine)) return true;
    set_message(err, errSize, "Config lock setup failed");
    return false;
}

bool enter_config_storage_lock(HANDLE* acquiredMutex) {
    if (!acquiredMutex) return false;
    *acquiredMutex = nullptr;
    t_configLockTimedOut = nullptr;
    EnterCriticalSection(&g_configLock);

    HANDLE account = nullptr;
    HANDLE machine = nullptr;
    if (!config_lock_process_handles(&account, &machine)) {
        LeaveCriticalSection(&g_configLock);
        return false;
    }
    const DWORD timeout = config_lock_timeout_ms();
    if (account && !config_lock_wait_logged(account, timeout, nullptr, "account")) {
        LeaveCriticalSection(&g_configLock);
        return false;
    }
    if (machine && !config_lock_wait_logged(machine, timeout, nullptr, "machine")) {
        if (account) ReleaseMutex(account);
        LeaveCriticalSection(&g_configLock);
        return false;
    }
    ++t_configLockDepth;
    // A non-null token for leave_config_storage_lock(); the handles it
    // releases are the process's own, fixed after their first open.
    *acquiredMutex = account ? account : machine;
    return true;
}

void leave_config_storage_lock(HANDLE acquiredMutex) {
    if (acquiredMutex) {
        const ConfigLockProcessState* s = &g_configLockState;
        if (s->takeMachine && s->machineMutex) ReleaseMutex(s->machineMutex);
        if (s->takeAccount && s->accountMutex) ReleaseMutex(s->accountMutex);
        --t_configLockDepth;
    }
    LeaveCriticalSection(&g_configLock);
}

// The service's way to touch one account's config: that account's lock, taken
// by impersonating the account (only its token can create the namespace),
// with a bounded wait the cancel event interrupts.  Refused on a thread that
// is inside a config transaction or already impersonating, so it never waits
// while holding g_configLock.  The caller then enters the ordinary lock.
bool enter_config_storage_lock_for_account(HANDLE accountToken, HANDLE cancelEvent,
    ConfigAccountLock* lock, char* err, size_t errSize, ConfigLockWaiter* busyOut) {
    if (err && errSize) err[0] = 0;
    if (busyOut) memset(busyOut, 0, sizeof(*busyOut));
    if (!lock) return false;
    memset(lock, 0, sizeof(*lock));
    if (!accountToken) {
        set_message(err, errSize, "no account token");
        return false;
    }
    if (t_configLockDepth > 0) {
        set_message(err, errSize, "refused inside a config transaction");
        return false;
    }
    if (config_lock_thread_is_impersonating()) {
        set_message(err, errSize, "refused on an impersonating thread");
        return false;
    }
    BYTE accountSid[SECURITY_MAX_SID_SIZE] = {};
    BYTE systemSid[SECURITY_MAX_SID_SIZE] = {};
    DWORD size = sizeof(systemSid);
    DWORD error = ERROR_SUCCESS;
    if (!config_lock_token_user(accountToken, accountSid, sizeof(accountSid), &error) ||
        !CreateWellKnownSid(WinLocalSystemSid, nullptr, systemSid, &size)) {
        set_message(err, errSize, "account identity unavailable (error %lu)",
            (unsigned long)(error != ERROR_SUCCESS ? error : GetLastError()));
        return false;
    }
    HANDLE impersonation = nullptr;
    if (!DuplicateTokenEx(accountToken, TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr,
            SecurityImpersonation, TokenImpersonation, &impersonation)) {
        set_message(err, errSize, "account token duplication failed (error %lu)",
            (unsigned long)GetLastError());
        return false;
    }
    static volatile LONG64 s_accountAliasSeq = 0;
    const LONG64 aliasSeq = InterlockedIncrement64(&s_accountAliasSeq);
    wchar_t alias[64] = {};
    StringCchPrintfW(alias, ARRAY_COUNT(alias), L"GreenCurveConfigAccount-%lu-%llu",
        (unsigned long)GetCurrentThreadId(), (unsigned long long)aliasSeq);
    ServicePrivateLockNamespace ns = SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(
        CONFIG_ACCOUNT_LOCK_BOUNDARY, alias, (PSID)accountSid, (PSID)systemSid,
        CONFIG_ACCOUNT_LOCK_LABEL);
    HANDLE mutex = nullptr;
    ServicePrivateLockDiag diag = {};
    ServicePrivateLockStatus status = SERVICE_PRIVATE_LOCK_NAMESPACE_FAILED;
    if (!SetThreadToken(nullptr, impersonation)) {
        diag.step = "impersonate";
        diag.error = GetLastError();
    } else {
        status = service_private_lock_open(&ns, CONFIG_LOCK_LEAF, &mutex, &diag);
        if (!RevertToSelf()) {
            // Never continue on a thread whose identity is not the process's.
            OutputDebugStringA("[GreenCurve] FATAL: config account lock could not restore the thread identity\n");
            TerminateProcess(GetCurrentProcess(), ERROR_CANNOT_IMPERSONATE);
            ExitProcess(ERROR_CANNOT_IMPERSONATE);
        }
    }
    CloseHandle(impersonation);
    if (status != SERVICE_PRIVATE_LOCK_ACQUIRED) {
        if (ns.handle) ClosePrivateNamespace(ns.handle, 0);
        if (ns.boundary) DeleteBoundaryDescriptor(ns.boundary);
        set_message(err, errSize, "account lock %s (step=%s error=%lu)",
            service_private_lock_status_name(status), diag.step ? diag.step : "?",
            (unsigned long)diag.error);
        return false;
    }
    const DWORD timeout = config_lock_timeout_ms();
    status = service_private_lock_wait(mutex, timeout, cancelEvent, &diag);
    if (!service_private_lock_status_held(status)) {
        set_message(err, errSize, "account lock %s after %lu ms",
            service_private_lock_status_name(status), (unsigned long)timeout);
        ConfigLockWaiter waiter = {{mutex, ns.handle, ns.boundary}};
        if (busyOut && status == SERVICE_PRIVATE_LOCK_TIMEOUT) *busyOut = waiter;
        else config_lock_waiter_close(&waiter);
        return false;
    }
    if (status == SERVICE_PRIVATE_LOCK_ACQUIRED_ABANDONED) {
        OutputDebugStringA("[GreenCurve] WARNING: config account lock was abandoned by an exited process; continuing with ownership\n");
    }
    lock->mutex = mutex;
    lock->ns = ns.handle;
    lock->boundary = ns.boundary;
    return true;
}

bool config_storage_lock_busy_waiter(ConfigLockWaiter* busyOut) {
    if (!busyOut) return false;
    memset(busyOut, 0, sizeof(*busyOut));
    // The process keeps its own handle; the waiter owns a duplicate.
    return t_configLockTimedOut &&
        DuplicateHandle(GetCurrentProcess(), t_configLockTimedOut, GetCurrentProcess(),
            &busyOut->lock.mutex, 0, FALSE, DUPLICATE_SAME_ACCESS) != FALSE;
}

void config_lock_waiter_release(ConfigLockWaiter* waiter) {
    if (waiter) leave_config_storage_lock_for_account(&waiter->lock);
}

void config_lock_waiter_close(ConfigLockWaiter* waiter) {
    if (!waiter) return;
    if (waiter->lock.mutex) CloseHandle(waiter->lock.mutex);
    waiter->lock.mutex = nullptr;
    leave_config_storage_lock_for_account(&waiter->lock);
}

// Test hook: the security descriptor the machine lock's namespace and mutex
// are created with (LocalFree it). The test process need not be able to
// create that namespace to check what it would carry.
void* config_storage_lock_machine_descriptor_for_test() {
    ConfigLockProcessState* s = &g_configLockState;
    AcquireSRWLockExclusive(&s->lock);
    bool resolved = config_lock_resolve_locked();
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD error = ERROR_SUCCESS;
    if (resolved && !service_private_lock_make_descriptor(s->machineNs.boundarySid,
            s->machineNs.grantSid, s->machineNs.label, &sd, &error)) sd = nullptr;
    ReleaseSRWLockExclusive(&s->lock);
    return sd;
}

// Test hook: a second handle to this process's account lock, opened through
// its own namespace view the way another process of the account would.
HANDLE config_storage_lock_open_account_peer_for_test() {
    HANDLE account = nullptr;
    HANDLE machine = nullptr;
    if (!config_lock_process_handles(&account, &machine) || !account) return nullptr;
    wchar_t alias[64] = {};
    StringCchPrintfW(alias, ARRAY_COUNT(alias), L"GreenCurveConfigAccountPeer-%lu",
        (unsigned long)GetCurrentThreadId());
    ServicePrivateLockNamespace ns = SERVICE_PRIVATE_LOCK_NAMESPACE_INIT_EX(
        CONFIG_ACCOUNT_LOCK_BOUNDARY, alias, (PSID)g_configLockState.accountSid,
        (PSID)g_configLockState.systemSid, CONFIG_ACCOUNT_LOCK_LABEL);
    HANDLE peer = nullptr;
    if (service_private_lock_open(&ns, CONFIG_LOCK_LEAF, &peer, nullptr) !=
            SERVICE_PRIVATE_LOCK_ACQUIRED) peer = nullptr;
    // The process's own view keeps the namespace, the handle keeps the object.
    if (ns.handle) ClosePrivateNamespace(ns.handle, 0);
    if (ns.boundary) DeleteBoundaryDescriptor(ns.boundary);
    return peer;
}

void leave_config_storage_lock_for_account(ConfigAccountLock* lock) {
    if (!lock) return;
    if (lock->mutex) {
        ReleaseMutex(lock->mutex);
        CloseHandle(lock->mutex);
    }
    if (lock->ns) ClosePrivateNamespace(lock->ns, 0);
    if (lock->boundary) DeleteBoundaryDescriptor(lock->boundary);
    memset(lock, 0, sizeof(*lock));
}

ConfigSectionPresence config_section_presence(const char* path, const char* section) {
    if (!path || !section) return CONFIG_SECTION_PRESENCE_ABSENT;

    char keys[256] = {};
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return CONFIG_SECTION_PRESENCE_LOCK_FAILED;
    DWORD n = gc_GetPrivateProfileStringUtf8(section, nullptr, "", keys, ARRAY_COUNT(keys), path);
    leave_config_storage_lock(configMutex);
    return (n > 0 && keys[0] != 0)
        ? CONFIG_SECTION_PRESENCE_PRESENT
        : CONFIG_SECTION_PRESENCE_ABSENT;
}

bool config_section_has_keys(const char* path, const char* section) {
    return config_section_presence(path, section) == CONFIG_SECTION_PRESENCE_PRESENT;
}

int get_config_int(const char* path, const char* section, const char* key, int defaultVal) {
    if (!path || !section || !key) return defaultVal;

    char buf[32] = {};
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return defaultVal;
    DWORD n = gc_GetPrivateProfileStringUtf8(section, key, "", buf, sizeof(buf), path);
    leave_config_storage_lock(configMutex);
    if (n >= sizeof(buf) - 1) return defaultVal;
    trim_ascii(buf);
    if (!buf[0]) return defaultVal;

    int value = 0;
    if (!parse_int_strict(buf, &value)) return defaultVal;
    return value;
}

bool set_config_int(const char* path, const char* section, const char* key, int value) {
    if (!path || !section || !key) return false;

    char buf[32] = {};
    StringCchPrintfA(buf, ARRAY_COUNT(buf), "%d", value);
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return false;
    bool ok = gc_WritePrivateProfileStringUtf8(section, key, buf, path) != FALSE;
    if (ok) {
        // Force the Win32 profile cache to the backing file before claiming the
        // preference was saved, then verify the exact value while the
        // cross-session lock still excludes competing writers.
        (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr, path);
        char readback[32] = {};
        DWORD length = gc_GetPrivateProfileStringUtf8(
            section, key, "", readback, ARRAY_COUNT(readback), path);
        int parsed = 0;
        ok = length > 0 && length < ARRAY_COUNT(readback) - 1 &&
            parse_int_strict(readback, &parsed) && parsed == value;
    }
    leave_config_storage_lock(configMutex);
    if (ok) invalidate_tray_profile_cache();
    return ok;
}

static bool profiles_section_entry_has_key(const char* entry, const char* key) {
    if (!entry || !key) return false;
    const char* equals = strchr(entry, '=');
    if (!equals) return false;
    const char* keyEnd = equals;
    while (keyEnd > entry && (keyEnd[-1] == ' ' || keyEnd[-1] == '\t')) --keyEnd;
    const char* keyBegin = entry;
    while (keyBegin < keyEnd && (*keyBegin == ' ' || *keyBegin == '\t')) ++keyBegin;
    size_t actualLength = (size_t)(keyEnd - keyBegin);
    size_t expectedLength = strlen(key);
    return actualLength == expectedLength && _strnicmp(keyBegin, key, expectedLength) == 0;
}

bool update_logon_profile_selection_transaction(const char* path,
    int perUserSlot, int sharedSlot, ConfigProfilesSectionCommitFn commit,
    void* context, char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!path || !path[0] || !commit ||
        perUserSlot < 0 || perUserSlot > CONFIG_NUM_SLOTS ||
        sharedSlot < 0 || sharedSlot > CONFIG_NUM_SLOTS ||
        (perUserSlot > 0 && sharedSlot > 0)) {
        set_message(err, errSize, "Invalid logon profile selection transaction");
        return false;
    }

    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        set_message(err, errSize, "Failed to acquire the config lock for logon profile selection");
        return false;
    }

    const DWORD sectionCapacity = 32768;
    char* existing = (char*)calloc(sectionCapacity, 1);
    if (!existing) {
        leave_config_storage_lock(configMutex);
        set_message(err, errSize, "Out of memory reading the profiles section");
        return false;
    }
    DWORD sectionLength = gc_GetPrivateProfileSectionUtf8("profiles", existing, sectionCapacity, path);
    if (sectionLength >= sectionCapacity - 2) {
        free(existing);
        leave_config_storage_lock(configMutex);
        set_message(err, errSize, "The profiles section is too large to update safely");
        return false;
    }

    // Multi-string NUL separators become CRLF pairs, so allow up to twice the
    // section size plus the replacement keys.
    size_t outputCapacity = (size_t)sectionLength * 2 + 256;
    char* output = (char*)calloc(outputCapacity, 1);
    if (!output) {
        free(existing);
        leave_config_storage_lock(configMutex);
        set_message(err, errSize, "Out of memory building the profiles transaction");
        return false;
    }
    size_t outputUsed = 0;
    auto append_text = [&](const char* text) -> bool {
        size_t length = text ? strlen(text) : 0;
        if (!text || outputUsed + length + 1 > outputCapacity) return false;
        memcpy(output + outputUsed, text, length);
        outputUsed += length;
        output[outputUsed] = 0;
        return true;
    };

    bool built = append_text("[profiles]\r\n");
    for (const char* entry = existing; built && *entry; entry += strlen(entry) + 1) {
        if (profiles_section_entry_has_key(entry, "logon_slot") ||
            profiles_section_entry_has_key(entry, "logon_shared_slot")) {
            continue;
        }
        built = append_text(entry) && append_text("\r\n");
    }
    char selection[96] = {};
    StringCchPrintfA(selection, ARRAY_COUNT(selection),
        "logon_slot=%d\r\nlogon_shared_slot=%d\r\n\r\n", perUserSlot, sharedSlot);
    built = built && append_text(selection);
    free(existing);

    bool committed = false;
    if (built) {
        committed = commit(path, output, context, err, errSize);
    } else {
        set_message(err, errSize, "The profiles transaction buffer was unexpectedly too small");
    }
    free(output);

    bool verified = false;
    if (committed) {
        // write_config_sections_atomic replaces the file directly instead of
        // going through the profile APIs.  Flush their per-process cache while
        // the cross-session lock is still held so locked readback cannot observe
        // the section image from before the atomic rename.
        // This special all-null call returns zero when it *successfully flushes*
        // the cache as well as on failure, so its return value is intentionally
        // not interpreted.  The exact two-key readback below is the fail-closed
        // success criterion.
        (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr, path);
        char perUserText[32] = {};
        char sharedText[32] = {};
        DWORD perUserLength = gc_GetPrivateProfileStringUtf8(
            "profiles", "logon_slot", "", perUserText, ARRAY_COUNT(perUserText), path);
        DWORD sharedLength = gc_GetPrivateProfileStringUtf8(
            "profiles", "logon_shared_slot", "", sharedText, ARRAY_COUNT(sharedText), path);
        int readPerUser = -1;
        int readShared = -1;
        verified = perUserLength > 0 && perUserLength < ARRAY_COUNT(perUserText) - 1 &&
            sharedLength > 0 && sharedLength < ARRAY_COUNT(sharedText) - 1 &&
            parse_int_strict(perUserText, &readPerUser) &&
            parse_int_strict(sharedText, &readShared) &&
            readPerUser == perUserSlot && readShared == sharedSlot;
        if (!verified) {
            set_message(err, errSize,
                "Logon profile selection was committed but failed locked readback verification");
        }
    }
    leave_config_storage_lock(configMutex);
    return verified;
}

int logon_profile_selection_item_data(int perUserSlot, int sharedSlot) {
    if (sharedSlot >= 1 && sharedSlot <= CONFIG_NUM_SLOTS) {
        return LOGON_COMBO_SHARED_FLAG | sharedSlot;
    }
    if (perUserSlot >= 1 && perUserSlot <= CONFIG_NUM_SLOTS) return perUserSlot;
    return 0;
}

int applied_user_slot_from_service_profile(ServiceProfileSource source,
    unsigned int slot) {
    if (source != SERVICE_PROFILE_SOURCE_USER_SLOT ||
        slot < 1 || slot > CONFIG_NUM_SLOTS) {
        return 0;
    }
    return (int)slot;
}

// Read a free-form string value.  Returns true when a non-truncated value was
// found (out holds the trimmed value); false leaves out set to defaultVal (or
// empty when defaultVal is null).  Unlike get_config_int this can carry exe
// names, window-title/class patterns, and hotkey strings for the auto-profile
// feature, which do not fit the 32-byte integer buffer.
bool get_config_string(const char* path, const char* section, const char* key,
                       const char* defaultVal, char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    if (defaultVal) StringCchCopyA(out, outSize, defaultVal);
    if (!path || !section || !key) return false;

    // GetPrivateProfileString truncates silently; read into a generous scratch
    // buffer and report truncation rather than persisting a half value.
    char buf[512] = {};
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return false;
    DWORD n = gc_GetPrivateProfileStringUtf8(section, key, "", buf, sizeof(buf), path);
    leave_config_storage_lock(configMutex);
    if (n == 0) return false;                 // key absent → keep defaultVal
    if (n >= sizeof(buf) - 1) return false;   // truncated in scratch → treat as absent
    trim_ascii(buf);
    if (!buf[0]) return false;
    if (strlen(buf) >= outSize) return false; // would truncate in caller buffer
    StringCchCopyA(out, outSize, buf);
    return true;
}

bool set_config_string(const char* path, const char* section, const char* key, const char* value) {
    if (!path || !section || !key) return false;
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return false;
    // A null/empty value deletes the key (WritePrivateProfileString with a null
    // value string removes the entry) so cleared patterns do not linger.
    const char* persistedValue = (value && value[0]) ? value : nullptr;
    bool ok = gc_WritePrivateProfileStringUtf8(section, key, persistedValue, path) != FALSE;
    if (ok) {
        (void)gc_WritePrivateProfileStringUtf8(nullptr, nullptr, nullptr, path);
        char readback[512] = {};
        DWORD length = gc_GetPrivateProfileStringUtf8(
            section, key, "", readback, ARRAY_COUNT(readback), path);
        ok = persistedValue
            ? (length < ARRAY_COUNT(readback) - 1 && strcmp(readback, persistedValue) == 0)
            : (length == 0);
    }
    leave_config_storage_lock(configMutex);
    if (ok) invalidate_tray_profile_cache();
    return ok;
}

static bool parse_config_uint_hex_locked(const char* path, const char* section,
    const char* key, unsigned int* valueOut) {
    if (!path || !section || !key || !valueOut) return false;
    char text[32] = {};
    DWORD length = gc_GetPrivateProfileStringUtf8(
        section, key, "", text, ARRAY_COUNT(text), path);
    if (length == 0 || length >= ARRAY_COUNT(text) - 1) return false;
    trim_ascii(text);
    if (!text[0]) return false;
    size_t digitCount = strlen(text);
    if (digitCount == 0 || digitCount > 8) return false;
    for (size_t i = 0; i < digitCount; ++i) {
        if (!isxdigit((unsigned char)text[i])) return false;
    }
    char* end = nullptr;
    errno = 0;
    unsigned long value = strtoul(text, &end, 16);
    if (errno == ERANGE || !end || *end != 0) return false;
    *valueOut = (unsigned int)value;
    return true;
}

static bool read_config_int_value_locked(const char* path, const char* section,
    const char* key, int defaultValue, int* valueOut) {
    if (!path || !section || !key || !valueOut) return false;
    char text[32] = {};
    DWORD length = gc_GetPrivateProfileStringUtf8(
        section, key, "", text, ARRAY_COUNT(text), path);
    if (length >= ARRAY_COUNT(text) - 1) return false;
    trim_ascii(text);
    if (!text[0]) {
        *valueOut = defaultValue;
        return true;
    }
    return parse_int_strict(text, valueOut);
}

// The key is absent in records written before the role existed; that reads
// as GPU_LOCATION_ROLE_UNRECORDED. Any other spelling is malformed rather than
// silently weakened or strengthened.
static bool read_config_location_role_locked(const char* path,
    const char* section, GpuLocationRole* roleOut) {
    if (!path || !section || !roleOut) return false;
    char text[32] = {};
    DWORD length = gc_GetPrivateProfileStringUtf8(section,
        "selected_pci_location_role", "", text, ARRAY_COUNT(text), path);
    if (length >= ARRAY_COUNT(text) - 1) return false;
    trim_ascii(text);
    return configured_gpu_location_role_parse(text, roleOut);
}

bool load_configured_gpu_selection_from_section(const char* path,
    const char* section, ConfiguredGpuSelection* selectionOut,
    char* err, size_t errSize, bool* lockFailedOut) {
    if (err && errSize) err[0] = 0;
    if (lockFailedOut) *lockFailedOut = false;
    if (!path || !path[0] || !section || !section[0] || !selectionOut) {
        set_message(err, errSize, "Invalid configured GPU selection arguments");
        return false;
    }
    memset(selectionOut, 0, sizeof(*selectionOut));
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        if (lockFailedOut) *lockFailedOut = true;
        set_message(err, errSize, "Failed to acquire the config lock for GPU selection");
        return false;
    }

    int selectedIndex = 0;
    int identityVersion = 0;
    bool ok = read_config_int_value_locked(path, section, "selected_index", 0,
            &selectedIndex) && selectedIndex >= 0 &&
        selectedIndex < MAX_GPU_ADAPTERS &&
        read_config_int_value_locked(path, section, "selected_identity_version", 0,
            &identityVersion) && identityVersion >= 0 && identityVersion <= 1;
    selectionOut->legacyIndex = ok ? (unsigned int)selectedIndex : 0;

    if (ok && identityVersion == 1) {
        int bdfValid = 0;
        int domain = 0, bus = 0, device = 0, function = 0;
        GpuLocationRole locationRole = GPU_LOCATION_ROLE_UNRECORDED;
        GpuAdapterInfo identity = {};
        ok = parse_config_uint_hex_locked(path, section, "selected_device_id", &identity.deviceId) &&
            parse_config_uint_hex_locked(path, section, "selected_subsystem_id", &identity.subSystemId) &&
            parse_config_uint_hex_locked(path, section, "selected_revision_id", &identity.pciRevisionId) &&
            parse_config_uint_hex_locked(path, section, "selected_ext_device_id", &identity.extDeviceId) &&
            read_config_int_value_locked(path, section, "selected_bdf_valid", 0, &bdfValid) &&
            (bdfValid == 0 || bdfValid == 1) && identity.deviceId != 0;
        if (ok && bdfValid) {
            ok = read_config_int_value_locked(path, section, "selected_pci_domain", 0, &domain) &&
                read_config_int_value_locked(path, section, "selected_pci_bus", 0, &bus) &&
                read_config_int_value_locked(path, section, "selected_pci_device", 0, &device) &&
                read_config_int_value_locked(path, section, "selected_pci_function", 0, &function) &&
                domain >= 0 && domain <= 0xFFFF && bus >= 0 && bus <= 255 &&
                device >= 0 && device <= 31 && function >= 0 && function <= 7 &&
                (domain != 0 || bus != 0 || device != 0 || function != 0) &&
                read_config_location_role_locked(path, section, &locationRole);
            if (ok) {
                identity.pciDomain = (unsigned int)domain;
                identity.pciBus = (unsigned int)bus;
                identity.pciDevice = (unsigned int)device;
                identity.pciFunction = (unsigned int)function;
            }
        }
        if (ok) {
            identity.valid = true;
            identity.pciInfoValid = true;
            selectionOut->stableIdentityPresent = true;
            selectionOut->identity = identity;
            selectionOut->locationRole = locationRole;
        }
    }
    leave_config_storage_lock(configMutex);
    if (!ok) {
        memset(selectionOut, 0, sizeof(*selectionOut));
        set_message(err, errSize,
            "Configured GPU selection is malformed or outside supported bounds");
    }
    return ok;
}

bool load_configured_gpu_selection(const char* path,
    ConfiguredGpuSelection* selectionOut, char* err, size_t errSize,
    bool* lockFailedOut) {
    return load_configured_gpu_selection_from_section(
        path, "gpu", selectionOut, err, errSize, lockFailedOut);
}

bool format_configured_gpu_selection_section(const char* section,
    const ConfiguredGpuSelection* selection, char* out, size_t outSize,
    char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!section || !section[0] || !selection || !out || outSize == 0 ||
        strchr(section, '[') || strchr(section, ']') ||
        selection->legacyIndex >= MAX_GPU_ADAPTERS) {
        set_message(err, errSize, "Invalid configured GPU section arguments");
        return false;
    }
    const GpuAdapterInfo& identity = selection->identity;
    bool stable = selection->stableIdentityPresent;
    bool bdf = stable && identity.pciInfoValid &&
        identity.pciDomain <= 0xFFFFu && identity.pciBus <= 255u &&
        identity.pciDevice <= 31u && identity.pciFunction <= 7u &&
        (identity.pciDomain != 0 || identity.pciBus != 0 ||
         identity.pciDevice != 0 || identity.pciFunction != 0);
    if (stable && (!identity.valid || !identity.pciInfoValid ||
        identity.deviceId == 0)) {
        set_message(err, errSize, "Configured GPU stable identity is incomplete");
        return false;
    }
    // The role only qualifies a stored location; an unrecorded role writes no
    // key, so the record keeps reading exactly as it was written.
    char roleLine[64] = {};
    if (bdf && selection->locationRole != GPU_LOCATION_ROLE_UNRECORDED) {
        if (selection->locationRole != GPU_LOCATION_ROLE_ADVISORY &&
            selection->locationRole != GPU_LOCATION_ROLE_REQUIRED) {
            set_message(err, errSize, "Configured GPU location role is invalid");
            return false;
        }
        StringCchPrintfA(roleLine, ARRAY_COUNT(roleLine),
            "selected_pci_location_role=%s\r\n",
            configured_gpu_location_role_name(selection->locationRole));
    }
    HRESULT result = StringCchPrintfA(out, outSize,
        "[%s]\r\n"
        "selected_index=%u\r\n"
        "selected_identity_version=%d\r\n"
        "selected_device_id=%08X\r\n"
        "selected_subsystem_id=%08X\r\n"
        "selected_revision_id=%08X\r\n"
        "selected_ext_device_id=%08X\r\n"
        "selected_bdf_valid=%d\r\n"
        "selected_pci_domain=%u\r\n"
        "selected_pci_bus=%u\r\n"
        "selected_pci_device=%u\r\n"
        "selected_pci_function=%u\r\n"
        "%s\r\n",
        section, selection->legacyIndex, stable ? 1 : 0,
        stable ? identity.deviceId : 0u,
        stable ? identity.subSystemId : 0u,
        stable ? identity.pciRevisionId : 0u,
        stable ? identity.extDeviceId : 0u,
        bdf ? 1 : 0,
        bdf ? identity.pciDomain : 0u,
        bdf ? identity.pciBus : 0u,
        bdf ? identity.pciDevice : 0u,
        bdf ? identity.pciFunction : 0u,
        roleLine);
    if (FAILED(result)) {
        if (outSize) out[0] = 0;
        set_message(err, errSize, "Configured GPU section serialization overflow");
        return false;
    }
    return true;
}
