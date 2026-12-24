// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The profile loader every caller uses. Included by config_profiles.cpp after
// load_profile_record_from_config(), which reads one slot with many INI calls.
//
// In an account's own config.ini the config lock keeps those calls on one
// version. The shared bank's writers hold the machine lock, which an
// unelevated process neither has nor can take, so a slot of the bank is read
// between two equal file identities and only once its publication is complete.

#include "config_stable_read_policy.h"

static bool machine_profile_slot_is_coherent(const char* machinePath, int slot);

static bool profile_path_is_shared_bank(const char* path) {
    const char* slash = path ? strrchr(path, '\\') : nullptr;
    if (!slash || _stricmp(slash + 1, MACHINE_CONFIG_FILE_NAME) != 0) return false;
    char machinePath[MAX_PATH] = {};
    return resolve_machine_config_path(machinePath, sizeof(machinePath)) &&
        _stricmp(path, machinePath) == 0;
}

static bool load_profile_from_config(const char* path, int slot, DesiredSettings* desired,
    char* err, size_t errSize, ProfileReadMode mode) {
    if (!desired || !profile_path_is_shared_bank(path))
        return load_profile_record_from_config(path, slot, desired, err, errSize, mode);
    const ConfigStableReadResult result = config_stable_read(CONFIG_STABLE_READ_MAX_PASSES,
        [&]() { return service_lifecycle_config_file_stamp(path); },
        [](const ServiceConfigFileStamp& a, const ServiceConfigFileStamp& b) {
            return service_lifecycle_config_stamp_equal(a, b);
        },
        [&]() {
            if (err && errSize) err[0] = 0;
            if (!machine_profile_slot_is_coherent(path, slot)) {
                set_message(err, errSize, "Shared profile %d is not completely published", slot);
                return false;
            }
            return load_profile_record_from_config(path, slot, desired, err, errSize, mode);
        });
    if (result.passes > 1 || !result.stable)
        debug_log("shared profile load: slot %d %s after %d passes (the bank was replaced while reading)\n",
            slot, result.stable ? "read" : "given up", result.passes);
    if (!result.stable) {
        // Nothing of a mixed read may reach the caller.
        initialize_desired_settings_defaults(desired);
        set_message(err, errSize,
            "Shared profile %d is being updated by an administrator. Try again.", slot);
        return false;
    }
    if (!result.value) initialize_desired_settings_defaults(desired);
    return result.value;
}
