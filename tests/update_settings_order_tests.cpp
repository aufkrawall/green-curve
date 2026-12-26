// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The updater's persisted settings under two writers, assertion codes
// 15190-15195 (Windows only). Drives the production load and save
// (main_service_update_state.cpp) against a real settings file. The competing
// save runs at one exact point, while the first one is about to enter the
// config lock, so the order that loses data is reproduced every time.

#if defined(_WIN32)

#include <stdio.h>
#include <string.h>

#include "app_shared.h"
#include "update_freshness_policy.h"
#include "service_acl.h"

namespace {

char g_settingsPath[MAX_PATH] = {};
// What the other thread does while this one waits for the config lock.
void (*g_beforeConfigLock)() = nullptr;
bool g_configReadUnderStateLock = false;
bool state_lock_held();

bool fixture_enter_config_storage_lock(HANDLE* mutex) {
    if (void (*competitor)() = g_beforeConfigLock) {
        g_beforeConfigLock = nullptr;
        competitor();
    }
    return enter_config_storage_lock(mutex);
}
int fixture_get_config_int(const char* path, const char* section, const char* key, int fallback) {
    if (state_lock_held()) g_configReadUnderStateLock = true;
    return get_config_int(path, section, key, fallback);
}
bool fixture_get_config_string(const char* path, const char* section, const char* key,
                               const char* fallback, char* out, DWORD outSize) {
    if (state_lock_held()) g_configReadUnderStateLock = true;
    return get_config_string(path, section, key, fallback, out, outSize);
}
bool fixture_machine_config_path(char* out, size_t outSize) {
    return SUCCEEDED(StringCchCopyA(out, outSize, g_settingsPath));
}
bool resolve_machine_config_dir(char*, size_t) { return false; }
bool ensure_machine_config_directory(char*, size_t) { return true; }
bool harden_machine_config_file_required(const WCHAR*, const char*, char*, size_t) { return true; }
void log_machine_dir_claim(const char*, int, const char*, volatile LONG*) {}
void debug_log(const char*, ...) {}

#define enter_config_storage_lock fixture_enter_config_storage_lock
#define get_config_int fixture_get_config_int
#define get_config_string fixture_get_config_string
#define resolve_machine_config_path fixture_machine_config_path
#include "main_service_update_state.cpp"
#undef resolve_machine_config_path
#undef get_config_string
#undef get_config_int
#undef enter_config_storage_lock

// Declared by the shard, defined by later ones; no case here reaches them.
bool service_update_launch_name_is_ours(const char*) { return false; }
bool service_update_remove_stale_launch_dir(const char*) { return false; }
bool service_update_is_installed_copy(char*, size_t) { return false; }

bool state_lock_held() {
    return g_updateState.lockReady &&
        g_updateState.lock.OwningThread == (HANDLE)(ULONG_PTR)GetCurrentThreadId();
}

void set_state(int autoCheck, int failures, long long lastCheck, const char* highest) {
    GcUpdateStateLock guard;
    g_updateState.autoCheck = (GcUpdateAutoCheck)autoCheck;
    g_updateState.consecutiveFailures = failures;
    g_updateState.lastCheckUnix = lastCheck;
    StringCchCopyA(g_updateState.highestSeenVersion,
                   sizeof(g_updateState.highestSeenVersion), highest);
}

// The update worker finishing a check: it raises the mark and stores it.
void worker_records_newer_version() {
    set_state(GC_UPDATE_AUTO_CHECK_ON, 0, 5000000000ll, "0.42.0");
    service_update_save_settings();
}

int run() {
    // 15190: a policy save that has to wait for the config lock stores what is
    // current once it has it, not what it saw before the worker's save.
    set_state(GC_UPDATE_AUTO_CHECK_ON, 3, 4000000000ll, "0.41.0");
    g_beforeConfigLock = worker_records_newer_version;
    service_update_save_settings();
    if (g_beforeConfigLock) return 15190;
    char stored[GC_UPDATE_VERSION_MAX_CHARS] = {};
    get_config_string(g_settingsPath, GC_UPDATE_CONFIG_SECTION, "highest_seen_version", "",
                      stored, sizeof(stored));
    if (strcmp(stored, "0.42.0") != 0) {
        fprintf(stderr, "update settings: stored version mark '%s'\n", stored);
        return 15191;
    }
    // 15192: the settings saved with it follow the same rule.
    if (get_config_int(g_settingsPath, GC_UPDATE_CONFIG_SECTION, "consecutive_failures", -1) != 0 ||
        gc_update_join_timestamp(
            get_config_int(g_settingsPath, GC_UPDATE_CONFIG_SECTION, "last_check_high", 0),
            get_config_int(g_settingsPath, GC_UPDATE_CONFIG_SECTION, "last_check_low", 0)) !=
            5000000000ll) return 15192;
    // 15193: a restart reads the same values back.
    set_state(GC_UPDATE_AUTO_CHECK_UNSET, 9, 1, "");
    service_update_load_settings();
    if (strcmp(g_updateState.highestSeenVersion, "0.42.0") != 0 ||
        g_updateState.autoCheck != GC_UPDATE_AUTO_CHECK_ON ||
        g_updateState.consecutiveFailures != 0 ||
        g_updateState.lastCheckUnix != 5000000000ll) return 15193;
    // 15194: one lock order. Saving takes the config lock, then the state lock;
    // a load that read the file under the state lock would take them in reverse.
    if (g_configReadUnderStateLock) return 15194;
    return 0;
}

}  // namespace

int run_update_settings_order_tests(const char* configPath) {
    if (FAILED(StringCchPrintfA(g_settingsPath, sizeof(g_settingsPath), "%s.updates",
                                configPath))) return 15195;
    DeleteFileA(g_settingsPath);
    const int failure = run();
    DeleteFileA(g_settingsPath);
    return failure;
}

#else
int run_update_settings_order_tests(const char*) { return 0; }
#endif
