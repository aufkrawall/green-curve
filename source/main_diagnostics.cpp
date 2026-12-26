// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "debug_log_rotation_policy.h"
#include "debug_log_queue_policy.h"
#include "log_redaction_policy.h"
#include "log_path_redaction.h"

// The hand-off into the writer thread (main_debug_log_writer.cpp), which is
// included after this file because it needs the path helpers below.
static void debug_log_enqueue(const char* line);

// The handle, the rotation check, the write, the flush and close_debug_log_file()
// all live in main_debug_log_writer.cpp now, on one dedicated thread. This file
// keeps only what a PRODUCER may do: resolve the path and format the line.
// See debug_log_queue_policy.h for why that separation exists.

static DWORD debug_log_file_attributes() {
    return FILE_ATTRIBUTE_NORMAL | (app_is_service_process() ? FILE_FLAG_WRITE_THROUGH : 0);
}

static HANDLE open_debug_log_file_locked(const char* debugPath, bool userDestination) {
    if (!debugPath || !debugPath[0]) return INVALID_HANDLE_VALUE;
    char pathErr[256] = {};
    if (userDestination ? !gc_debug_log_user_parent(debugPath) :
        !ensure_parent_directory_for_file(debugPath, pathErr, sizeof(pathErr)))
        return INVALID_HANDLE_VALUE;
    HANDLE h = gc_CreateFileUtf8(debugPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, debug_log_file_attributes(), nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        StringCchCopyA(g_debugLogOpenPath, ARRAY_COUNT(g_debugLogOpenPath), debugPath);
    }
    return h;
}

static const char* debug_log_path() {
    return g_debugLogPath[0] ? g_debugLogPath : APP_DEBUG_LOG_FILE;
}

static const char* service_early_debug_log_path() {
    if (g_debugEarlyLogPath[0]) return g_debugEarlyLogPath;

    char dir[MAX_PATH] = {};
    if (!resolve_service_machine_data_dir(dir, sizeof(dir))) {
        return APP_DEBUG_LOG_FILE; // last-resort relative path
    }
    StringCchPrintfA(g_debugEarlyLogPath, ARRAY_COUNT(g_debugEarlyLogPath),
        "%s\\%s", dir, APP_DEBUG_LOG_FILE);
    return g_debugEarlyLogPath;
}

static const char* json_snapshot_path() {
    return g_jsonPath[0] ? g_jsonPath : APP_JSON_FILE;
}

static char g_errorEarlyLogPath[MAX_PATH] = {};

static const char* service_early_error_log_path() {
    if (g_errorEarlyLogPath[0]) return g_errorEarlyLogPath;

    char dir[MAX_PATH] = {};
    if (!resolve_service_machine_data_dir(dir, sizeof(dir))) {
        return APP_LOG_FILE; // last-resort relative path
    }
    StringCchPrintfA(g_errorEarlyLogPath, ARRAY_COUNT(g_errorEarlyLogPath),
        "%s\\%s", dir, APP_LOG_FILE);
    return g_errorEarlyLogPath;
}

static const char* effective_error_log_path() {
    if (app_is_service_process() && !g_serviceUserPathsResolved) {
        return service_early_error_log_path();
    }
    return g_errorLogPath[0] ? g_errorLogPath : APP_LOG_FILE;
}

static const char* error_log_path() {
    return effective_error_log_path();
}

static const char* effective_debug_log_path() {
    if (app_is_service_process() && !g_serviceUserPathsResolved) {
        return service_early_debug_log_path();
    }
    return debug_log_path();
}

// The printf attribute is what makes -Wformat=2 / -Wformat-security /
// -Wformat-nonliteral mean anything at this call site.  debug_log is the
// most-called logger in the product and it is routinely handed
// ServiceRequest/ServiceResponse-derived strings, so without the annotation
// every one of those hundreds of call sites is silently unchecked -- a
// future debug_log(userString) would be a format-string bug in a LocalSystem
// process that the compiler would never see.  The other loggers in the tree
// (set_message, gc_snprintf, gc_log_step, dlog) already carry theirs.
static void debug_log(const char* fmt, ...)
    __attribute__((format(printf, 1, 2)));

static void debug_log(const char* fmt, ...) {
    if (!g_debug_logging || !fmt) return;
    char message[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    StringCchVPrintfA(message, ARRAY_COUNT(message), fmt, ap);
    va_end(ap);
    char buf[gc_debug_log_queue::kMaxRecordBytes] = {};
    int prefixLen = format_log_timestamp_prefix(buf, ARRAY_COUNT(buf));
    StringCchCatA(buf + prefixLen, ARRAY_COUNT(buf) - prefixLen, message);
    // Hand the finished line to the writer thread and return.  No file handle,
    // no size check, no WriteFile, no FlushFileBuffers and no
    // OutputDebugStringA on this thread: every one of those can block for as
    // long as the volume or an attached debugger decides to, and this function
    // is called from inside the service's serialized dispatch lock, where a
    // stall stops the service answering anything at all.  That is precisely
    // what happened on 2026-09-12; see debug_log_queue_policy.h.
    char redacted[sizeof(buf)] = {};
    gc_log_redact_paths(buf, redacted, sizeof(redacted));
    debug_log_enqueue(redacted);
}

static void debug_log_session_marker(const char* phase, const char* kind, const char* extra) {
    if (!g_debug_logging) return;
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    DWORD pid = GetCurrentProcessId();
    DWORD sessionId = 0;
    ProcessIdToSessionId(pid, &sessionId);
    char configPath[MAX_PATH] = {};
    copy_current_config_path_locked(configPath, ARRAY_COUNT(configPath));
    char configToken[32] = {};
    gc_log_path_token(configPath, configToken, sizeof(configToken));
    debug_log("\n===== SESSION %s =====\n", phase ? phase : "MARK");
    debug_log("time=%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu session=%lu kind=%s version=%s build=%lu protocol=%lu elevated=%d serviceProcess=%d serviceInstalled=%d serviceRunning=%d serviceAvailable=%d config=%s\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
        pid,
        sessionId,
        kind ? kind : "unknown",
        APP_VERSION,
        (unsigned long)APP_BUILD_NUMBER,
        (unsigned long)SERVICE_PROTOCOL_VERSION,
        is_elevated() ? 1 : 0,
        app_is_service_process() ? 1 : 0,
        g_app.backgroundServiceInstalled ? 1 : 0,
        g_app.backgroundServiceRunning ? 1 : 0,
        g_app.backgroundServiceAvailable ? 1 : 0,
        configToken);
    debug_log("debug logging is enabled by default. This log may contain GPU identifiers, path fingerprints, and applied settings.\n");
    debug_log("Set GREEN_CURVE_DEBUG=0 or [debug] enabled=0 to disable logging.\n");
    if (extra && extra[0]) {
        debug_log("details=%s\n", extra);
    }
    debug_log("========================\n");
}

// Stamped wherever the service's hardware gate demonstrably moves.  The wedge
// watchdog reads it instead of the queued fan pulse's age, so a slow-but-live
// apply is not mistaken for a driver hang.  Plain store of a volatile tick: one
// writer at a time by construction (the gate is held), and a torn or slightly
// stale read can only DELAY recovery by one watchdog interval, never suppress
// it -- a genuine wedge stops stamping entirely.
static void service_note_hardware_progress() {
    g_serviceHardwareProgressMs = GetTickCount64();
}

static void set_last_apply_phase(const char* phase, bool logPhase) {
    // An apply advancing a phase is the clearest proof the gate holder is alive.
    service_note_hardware_progress();
    // Per-phase apply timing (logging only, no behaviour change): log how long the
    // PREVIOUS phase took so profile-apply latency can be attributed precisely
    // (reset/settle vs each ~1s VF setControl vs correction vs fan) when measuring
    // and comparing profile-switch speedups. Single applier thread → a static tick
    // is safe. Reset to 0 on the terminal empty-phase call so a new apply starts fresh.
    static ULONGLONG s_lastPhaseTickMs = 0;
    ULONGLONG nowMs = GetTickCount64();
    if (!phase || !phase[0]) {
        g_lastApplyPhase[0] = 0;
        s_lastPhaseTickMs = 0;
        return;
    }
    unsigned long long prevPhaseMs = (s_lastPhaseTickMs != 0 && nowMs >= s_lastPhaseTickMs)
        ? (unsigned long long)(nowMs - s_lastPhaseTickMs) : 0ull;
    StringCchCopyA(g_lastApplyPhase, ARRAY_COUNT(g_lastApplyPhase), phase);
    // A fan runtime tick is not an apply: it keeps the crash/wedge breadcrumb
    // current but neither logs nor disturbs the apply's phase timing.
    if (!logPhase) return;
    debug_log("apply phase: %s (previous phase took +%llums)\n", g_lastApplyPhase, prevPhaseMs);
    s_lastPhaseTickMs = nowMs;
}

// Crash breadcrumbs, minidumps, the fast-fail reporter and the NVML vectored
// handler moved to main_crash_artifacts.cpp — they share one location policy
// and one set of no-lock/no-heap constraints that do not apply to the logging
// above.
static void write_error_report_log_for_user_failure(const char* summary, const char* details) {
    char logErr[256] = {};
    if (!write_error_report_log(summary, details, logErr, sizeof(logErr)) && logErr[0]) {
        debug_log("error report log failed: %s\n", logErr);
    }
}

static const char* nvml_err_name(nvmlReturn_t r) {
    switch (r) {
        case NVML_SUCCESS: return "NVML_SUCCESS";
        case NVML_ERROR_UNINITIALIZED: return "NVML_ERROR_UNINITIALIZED";
        case NVML_ERROR_INVALID_ARGUMENT: return "NVML_ERROR_INVALID_ARGUMENT";
        case NVML_ERROR_NOT_SUPPORTED: return "NVML_ERROR_NOT_SUPPORTED";
        case NVML_ERROR_NO_PERMISSION: return "NVML_ERROR_NO_PERMISSION";
        case NVML_ERROR_ALREADY_INITIALIZED: return "NVML_ERROR_ALREADY_INITIALIZED";
        case NVML_ERROR_NOT_FOUND: return "NVML_ERROR_NOT_FOUND";
        case NVML_ERROR_INSUFFICIENT_SIZE: return "NVML_ERROR_INSUFFICIENT_SIZE";
        case NVML_ERROR_FUNCTION_NOT_FOUND: return "NVML_ERROR_FUNCTION_NOT_FOUND";
        case NVML_ERROR_GPU_IS_LOST: return "NVML_ERROR_GPU_IS_LOST";
        case NVML_ERROR_ARG_VERSION_MISMATCH: return "NVML_ERROR_ARGUMENT_VERSION_MISMATCH";
        default: return "NVML_ERROR_OTHER";
    }
}
