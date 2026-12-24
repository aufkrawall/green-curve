// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows path of the GPU record store (gpu_record_store_policy.h). Included
// from main.cpp ahead of main_gpu_state.cpp and vf_tail_floor_runtime.h, the
// two writers. Both hold the ordinary config lock around their file access;
// for the service's file that is the machine lock, so nothing an account
// holds can delay it.

#include "gpu_record_store_policy.h"

static bool resolve_service_machine_data_dir(char* out, size_t outSize);
static bool ensure_parent_directory_for_file(const char* path, char* err, size_t errSize);

static GpuRecordStore gpu_record_store() {
    return gpu_record_store_select(app_is_service_process(), g_app.usingBackgroundService);
}

// False when this process keeps no record (or its place cannot be named).
// No file I/O.
static bool gpu_record_store_path(char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    out[0] = 0;
    switch (gpu_record_store()) {
        case GPU_RECORD_STORE_SERVICE_DATA: {
            char dir[MAX_PATH] = {};
            if (!resolve_service_machine_data_dir(dir, sizeof(dir)) ||
                FAILED(StringCchPrintfA(out, outSize, "%s\\%s", dir, GPU_RECORD_STORE_FILE_NAME))) {
                out[0] = 0;
                return false;
            }
            return true;
        }
        case GPU_RECORD_STORE_OWN_CONFIG:
            EnterCriticalSection(&g_appLock);
            StringCchCopyA(out, outSize, g_app.configPath);
            LeaveCriticalSection(&g_appLock);
            return out[0] != 0;
        case GPU_RECORD_STORE_NONE:
        default:
            return false;
    }
}

// Replace one section of the store (a double-NUL key=value list), or remove it
// with a null list. Failures are logged; the caller's in-memory value stands.
static bool gpu_record_store_write(const char* section, const char* keyValues) {
    char path[MAX_PATH] = {};
    if (!gpu_record_store_path(path, sizeof(path))) return false;
    char err[256] = {};
    if (!ensure_parent_directory_for_file(path, err, sizeof(err))) {
        debug_log("gpu records: [%s] not stored, folder unavailable: %s\n", section, err);
        return false;
    }
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        debug_log("gpu records: [%s] not %s, config lock unavailable; kept in memory only\n",
            section, keyValues ? "stored" : "cleared");
        return false;
    }
    const BOOL ok = keyValues
        ? gc_WritePrivateProfileSectionUtf8(section, keyValues, path)
        : gc_WritePrivateProfileStringUtf8(section, nullptr, nullptr, path);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    leave_config_storage_lock(configMutex);
    // Clearing a section of a file that does not exist yet is not a failure.
    if (!ok && !(keyValues == nullptr && error == ERROR_FILE_NOT_FOUND))
        debug_log("gpu records: [%s] %s failed (error %lu)\n", section,
            keyValues ? "store" : "clear", (unsigned long)error);
    return ok != FALSE;
}
