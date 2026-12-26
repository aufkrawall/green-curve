// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#define SERVICE_OPERATION_RECORD_MAGIC 0x47434f50u /* GCOP */
// v2 records the answer's ServiceOutcomeSeverity alongside its status. A v1
// file fails the version check and is discarded, which is the already-handled
// "no valid persisted result" path: the worst case is one retried operation
// answered as outcome-unknown, never a wrong answer.
#define SERVICE_OPERATION_RECORD_VERSION 2u

struct ServicePersistedOperationRecord {
    DWORD magic;
    DWORD version;
    DWORD size;
    DWORD state;
    gc_u64 operationId;
    DWORD responseStatus;
    DWORD outcomeSeverity;
    char message[512];
    DWORD checksum;
};

static DWORD service_operation_record_checksum(
    const ServicePersistedOperationRecord* record) {
    const unsigned char* bytes = (const unsigned char*)record;
    DWORD hash = 2166136261u;
    for (size_t i = 0;
         record && i < offsetof(ServicePersistedOperationRecord, checksum); i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static bool service_operation_record_path(char* out, size_t outSize) {
    char directory[MAX_PATH] = {};
    return out && outSize &&
        resolve_service_machine_data_dir(directory, sizeof(directory)) &&
        SUCCEEDED(StringCchPrintfA(out, outSize,
            "%s\\service_operation.bin", directory));
}

static bool service_store_operation_record(gc_u64 operationId, DWORD state,
    DWORD responseStatus, DWORD outcomeSeverity, const char* message) {
    if (!operationId || state < SERVICE_OPERATION_IN_PROGRESS ||
        state > SERVICE_OPERATION_OUTCOME_UNKNOWN) return false;
    ServicePersistedOperationRecord record = {};
    record.magic = SERVICE_OPERATION_RECORD_MAGIC;
    record.version = SERVICE_OPERATION_RECORD_VERSION;
    record.size = sizeof(record);
    record.state = state;
    record.operationId = operationId;
    record.responseStatus = responseStatus;
    record.outcomeSeverity = service_response_resolve_outcome_severity(
        responseStatus, outcomeSeverity);
    StringCchCopyA(record.message, ARRAY_COUNT(record.message),
        message ? message : "");
    record.checksum = service_operation_record_checksum(&record);
    char path[MAX_PATH] = {};
    char directoryError[128] = {};
    if (!service_operation_record_path(path, sizeof(path)) ||
        !ensure_parent_directory_for_file(path, directoryError,
            sizeof(directoryError))) return false;
    gc_u64 suffix = 0;
    if (BCryptGenRandom(nullptr, (PUCHAR)&suffix, sizeof(suffix),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) return false;
    char temporary[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(temporary, ARRAY_COUNT(temporary),
            "%s.tmp.%016llx", path, (unsigned long long)suffix))) return false;
    HANDLE file = gc_CreateFileUtf8(temporary, GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, &record, sizeof(record), &written, nullptr) &&
        written == sizeof(record) && FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    if (ok) ok = gc_MoveFileExUtf8(temporary, path,
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) gc_DeleteFileUtf8(temporary);
    return ok;
}

static bool service_load_operation_record(ServiceOperationTracker* tracker) {
    if (!tracker) return false;
    char path[MAX_PATH] = {};
    if (!service_operation_record_path(path, sizeof(path))) return false;
    HANDLE file = gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    ServicePersistedOperationRecord record = {};
    DWORD read = 0, trailingRead = 0;
    BYTE trailing = 0;
    bool exactSize = ReadFile(file, &record, sizeof(record), &read, nullptr) &&
        read == sizeof(record) &&
        ReadFile(file, &trailing, sizeof(trailing), &trailingRead, nullptr) &&
        trailingRead == 0;
    CloseHandle(file);
    bool ok = exactSize && record.magic == SERVICE_OPERATION_RECORD_MAGIC &&
        record.version == SERVICE_OPERATION_RECORD_VERSION &&
        record.size == sizeof(record) && record.operationId != 0 &&
        record.state >= SERVICE_OPERATION_IN_PROGRESS &&
        record.state <= SERVICE_OPERATION_OUTCOME_UNKNOWN &&
        memchr(record.message, 0, sizeof(record.message)) != nullptr &&
        record.checksum == service_operation_record_checksum(&record);
    if (!ok) {
        debug_log("service operation persist: rejected invalid record (exactSize=%d read=%lu trailing=%lu)\n",
            exactSize ? 1 : 0, (unsigned long)read, (unsigned long)trailingRead);
        return false;
    }
    DWORD restoredState = record.state == SERVICE_OPERATION_IN_PROGRESS
        ? SERVICE_OPERATION_OUTCOME_UNKNOWN : record.state;
    return service_operation_restore(tracker, record.operationId,
        restoredState, record.responseStatus, record.outcomeSeverity,
        restoredState == SERVICE_OPERATION_OUTCOME_UNKNOWN
            ? "operation outcome became uncertain across service restart"
            : record.message);
}
