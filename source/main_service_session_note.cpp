// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The session note on disk (service_session_note_policy.h). Included by
// main_service_ownership_handback.cpp, whose marker it explains.
//
// The SCM control handler only sets flags, with one exception: the suspend
// note is written there. The system may suspend as soon as the handler
// returns, and a note still queued for a worker would be lost with the
// session it describes. It is one 32-byte file, and only while a marker is
// outstanding. The result is logged by the lifecycle worker, not there.

#include "service_session_note_policy.h"

static bool service_session_marker_outstanding();

static volatile LONG g_serviceSessionSuspended = 0;
static volatile LONG g_serviceSessionShuttingDown = 0;
static volatile LONG g_serviceSessionNoteRetryPending = 0;
// Serializes the file and the two values below.
static SRWLOCK g_serviceSessionNoteLock = SRWLOCK_INIT;
static ServiceSessionNoteDiskState g_serviceSessionNoteDiskState =
    SERVICE_SESSION_NOTE_DISK_ABSENT;
static ServiceSessionNoteDiskState g_serviceSessionNoteLogged =
    SERVICE_SESSION_NOTE_DISK_ABSENT;

static bool service_session_note_retry_pending() {
    return InterlockedCompareExchange(&g_serviceSessionNoteRetryPending, 0, 0) != 0;
}

static bool service_session_note_path(char* out, size_t outSize) {
    char dir[MAX_PATH] = {};
    return resolve_service_machine_data_dir(dir, sizeof(dir)) &&
        SUCCEEDED(StringCchPrintfA(out, outSize, "%s\\service_session_note.bin", dir));
}

static bool service_session_note_write_file(const char* path, ServiceSessionNote note,
                                            DWORD* errorOut) {
    ServiceBootIdentity boot = {};
    if (!service_query_boot_identity(&boot)) {
        *errorOut = ERROR_NOT_READY;
        return false;
    }
    ServiceSessionNoteRecord record = {};
    service_session_note_initialize(&record, note, boot);
    char tempPath[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(tempPath, ARRAY_COUNT(tempPath), "%s.tmp", path))) {
        *errorOut = ERROR_FILENAME_EXCED_RANGE;
        return false;
    }
    // One fixed temporary name: every writer holds g_serviceSessionNoteLock.
    HANDLE h = gc_CreateFileUtf8(tempPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        *errorOut = GetLastError();
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(h, &record, sizeof(record), &written, nullptr) &&
        written == sizeof(record) && FlushFileBuffers(h) != FALSE;
    if (!ok) *errorOut = GetLastError();
    CloseHandle(h);
    if (ok) {
        ok = gc_MoveFileExUtf8(tempPath, path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!ok) *errorOut = GetLastError();
    }
    if (!ok) gc_DeleteFileUtf8(tempPath);
    return ok;
}

// Makes the file match the session's state now. No logging: the suspend path
// runs in the SCM control handler.
static ServiceSessionNoteAction service_session_note_apply(bool* okOut, DWORD* errorOut) {
    *okOut = true;
    *errorOut = ERROR_SUCCESS;
    AcquireSRWLockExclusive(&g_serviceSessionNoteLock);
    const ServiceSessionNote wanted = service_session_note_wanted(
        InterlockedExchangeAdd(&g_serviceSessionSuspended, 0) != 0,
        InterlockedExchangeAdd(&g_serviceSessionShuttingDown, 0) != 0);
    const ServiceSessionNoteAction action = service_session_note_action_for_disk(
        wanted, g_serviceSessionNoteDiskState, service_session_marker_outstanding());
    char path[MAX_PATH] = {};
    if (action != SERVICE_SESSION_NOTE_KEEP && !service_session_note_path(path, sizeof(path))) {
        *okOut = false;
        *errorOut = ERROR_PATH_NOT_FOUND;
    } else if (action == SERVICE_SESSION_NOTE_STORE) {
        *okOut = service_session_note_write_file(path, wanted, errorOut);
        if (*okOut) {
            g_serviceSessionNoteDiskState =
                service_session_note_disk_state_for_current(wanted);
        }
    } else if (action == SERVICE_SESSION_NOTE_REMOVE) {
        if (!gc_DeleteFileUtf8(path)) *errorOut = GetLastError();
        *okOut = *errorOut == ERROR_SUCCESS || *errorOut == ERROR_FILE_NOT_FOUND ||
            *errorOut == ERROR_PATH_NOT_FOUND;
        if (*okOut) g_serviceSessionNoteDiskState = SERVICE_SESSION_NOTE_DISK_ABSENT;
    }
    InterlockedExchange(&g_serviceSessionNoteRetryPending, *okOut ? 0 : 1);
    ReleaseSRWLockExclusive(&g_serviceSessionNoteLock);
    return action;
}

// Every caller but the control handler. Logs a change once, including one the
// handler made, and each failure.
static void service_session_note_sync(const char* origin) {
    bool ok = true;
    DWORD error = ERROR_SUCCESS;
    const ServiceSessionNoteAction action = service_session_note_apply(&ok, &error);
    AcquireSRWLockExclusive(&g_serviceSessionNoteLock);
    const ServiceSessionNoteDiskState now = g_serviceSessionNoteDiskState;
    const bool changed = now != g_serviceSessionNoteLogged;
    g_serviceSessionNoteLogged = now;
    ReleaseSRWLockExclusive(&g_serviceSessionNoteLock);
    if (!ok) debug_log("session note: %s failed (%s, error=%lu); on disk: %s (retry armed)\n",
        action == SERVICE_SESSION_NOTE_STORE ? "store" : "removal", origin,
        (unsigned long)error, service_session_note_disk_state_name(now));
    else if (changed) debug_log("session note: now %s (%s)\n",
        service_session_note_disk_state_name(now), origin);
}

// SCM control handler.
static void service_session_note_suspend_from_handler() {
    InterlockedExchange(&g_serviceSessionSuspended, 1);
    bool ok = true;
    DWORD error = ERROR_SUCCESS;
    // A failure is retried and logged by the lifecycle worker's sync.
    (void)service_session_note_apply(&ok, &error);
}
static void service_session_note_resume_from_handler() {
    InterlockedExchange(&g_serviceSessionSuspended, 0);
}
static void service_session_note_shutdown_from_handler() {
    InterlockedExchange(&g_serviceSessionShuttingDown, 1);
}

// Startup: what the previous session noted about the boot the marker belongs
// to. The file stays until the marker it explains is gone; the caller then
// syncs, which removes it.
static ServiceSessionNote service_session_note_read_at_startup(const ServiceBootIdentity& markerBoot) {
    char path[MAX_PATH] = {};
    if (!service_session_note_path(path, sizeof(path))) return SERVICE_SESSION_NOTE_NONE;
    HANDLE h = gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            AcquireSRWLockExclusive(&g_serviceSessionNoteLock);
            // File may still exist on disk; mark unknown so the next sync
            // removes or overwrites it rather than silently keeping it.
            g_serviceSessionNoteDiskState = SERVICE_SESSION_NOTE_DISK_UNKNOWN_OR_FOREIGN;
            g_serviceSessionNoteLogged = g_serviceSessionNoteDiskState;
            ReleaseSRWLockExclusive(&g_serviceSessionNoteLock);
            InterlockedExchange(&g_serviceSessionNoteRetryPending, 1);
            debug_log("session note: unreadable (error=%lu); marking unknown-or-foreign for cleanup\n",
                (unsigned long)error);
        }
        return SERVICE_SESSION_NOTE_NONE;
    }
    // One byte more than a record, so a longer file is not taken for one.
    BYTE bytes[sizeof(ServiceSessionNoteRecord) + 1] = {};
    DWORD read = 0;
    const bool readOk = ReadFile(h, bytes, sizeof(bytes), &read, nullptr) != FALSE;
    CloseHandle(h);
    ServiceSessionNoteRecord record = {};
    const bool valid = readOk && service_session_note_decode(bytes, read, &record);
    ServiceBootIdentity currentBoot = {};
    const bool currentBootKnown = service_query_boot_identity(&currentBoot);
    const ServiceSessionNoteDiskState diskState =
        service_session_note_disk_state_from_startup(
            true, valid, record, currentBootKnown, currentBoot);
    AcquireSRWLockExclusive(&g_serviceSessionNoteLock);
    g_serviceSessionNoteDiskState = diskState;
    g_serviceSessionNoteLogged = diskState;
    ReleaseSRWLockExclusive(&g_serviceSessionNoteLock);
    const ServiceSessionNote note = service_session_note_for_boot(valid, record, markerBoot);
    debug_log("session note: found %s (valid=%d, diskState=%s, about the marker's boot: %s)\n",
        valid ? service_session_note_name((ServiceSessionNote)record.note) : "an unreadable record",
        valid ? 1 : 0, service_session_note_disk_state_name(diskState),
        service_session_note_name(note));
    return note;
}
