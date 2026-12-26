// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Failure log and small Win32 helpers for the setup program.
//
// The log is buffered in memory for the whole run and written out only if a
// step failed.  A successful install must leave nothing behind next to the
// setup file, but a failed one has to explain itself without asking the user to
// reproduce the problem under a debugger — so the full transcript, including
// the steps that succeeded, is kept until the outcome is known.

#include "installer_common.h"
#include "log_path_redaction.h"
#if !defined(GREEN_CURVE_UNINSTALLER)
#include "service_acl.h"
#endif

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// GcInstallContext progress and failure reporting
//
// Shared by installer_apply.cpp, installer_stop.cpp, and the transaction shard
// (included by apply).  They used to be static in installer_apply.cpp; making
// installer_stop.cpp a real translation unit in both binaries is what lets the
// uninstaller drop the install orchestrator entirely.
// ---------------------------------------------------------------------------

void gc_report(GcInstallContext* context, int percent, const char* status) {
    gc_log_step("[%3d%%] %s", percent, status ? status : "");
    if (context && context->progress) context->progress(context->progressContext, percent, status);
}

void gc_set_error(GcInstallContext* context, const char* fmt, ...) {
    if (!context) return;
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(context->error, sizeof(context->error), fmt, args);
    va_end(args);
    if (written < 0) context->error[0] = 0;
    context->error[sizeof(context->error) - 1] = 0;
    gc_log_fail("%s", context->error);
}

// Enough for the whole transcript of an install; older lines are dropped rather
// than growing without bound, and the drop is recorded so a truncated log never
// looks complete.
#define GC_LOG_CAPACITY 32768

static char s_logBuffer[GC_LOG_CAPACITY];
static size_t s_logUsed = 0;
static bool s_logTruncated = false;
static bool s_logFailed = false;
static WCHAR s_logPath[MAX_PATH] = {};
static bool s_logPathResolved = false;
static CRITICAL_SECTION s_logLock;
static bool s_logLockReady = false;

[[gnu::format(printf, 2, 0)]]
static void gc_log_append(const char* prefix, const char* fmt, va_list args) {
    char line[1024] = {};
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    // snprintf (C99) rather than the _s variants: llvm-mingw's ucrt headers only
    // declare those behind __STDC_WANT_SECURE_LIB__, and truncation is handled
    // explicitly below anyway.
    int header = snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u] %s",
                          now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, prefix);
    if (header < 0) header = 0;
    if ((size_t)header >= sizeof(line)) header = (int)sizeof(line) - 1;
    int body = vsnprintf(line + header, sizeof(line) - (size_t)header, fmt, args);
    if (body < 0) body = 0;
    size_t length = (size_t)header + (size_t)body;
    if (length + 2 >= sizeof(line)) length = sizeof(line) - 2;
    line[length++] = '\n';
    line[length] = 0;
    char redacted[sizeof(line)] = {};
    length = gc_log_redact_paths(line, redacted, sizeof(redacted));

    if (s_logLockReady) EnterCriticalSection(&s_logLock);
    if (s_logUsed + length + 1 >= sizeof(s_logBuffer)) {
        s_logTruncated = true;
    } else {
        memcpy(s_logBuffer + s_logUsed, redacted, length);
        s_logUsed += length;
        s_logBuffer[s_logUsed] = 0;
    }
    if (s_logLockReady) LeaveCriticalSection(&s_logLock);

    OutputDebugStringA(redacted);
}

void gc_log_init(const WCHAR* overridePath) {
    if (!s_logLockReady) {
        InitializeCriticalSection(&s_logLock);
        s_logLockReady = true;
    }
    if (overridePath && overridePath[0]) {
        WCHAR directory[MAX_PATH] = {};
        if (gc_module_directory(directory, GC_ARRAY_COUNT(directory)) &&
            gc_join_path(directory, overridePath, s_logPath,
                         GC_ARRAY_COUNT(s_logPath))) {
            s_logPathResolved = true;
        }
    }
    if (!s_logPathResolved) {
        // Next to the setup executable, which is where a user looking for "the
        // log" will actually look.
        WCHAR directory[MAX_PATH] = {};
        if (gc_module_directory(directory, GC_ARRAY_COUNT(directory)) &&
            gc_join_path(directory, GC_INSTALLER_LOG_BASENAME_W L".log",
                         s_logPath, GC_ARRAY_COUNT(s_logPath))) {
            s_logPathResolved = true;
        }
    }
#if defined(GREEN_CURVE_UNINSTALLER)
    gc_log_step("Green Curve uninstaller " APP_VERSION " starting");
#else
    gc_log_step("Green Curve setup " APP_VERSION " starting");
#endif
}

void gc_log_step(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    gc_log_append("", fmt, args);
    va_end(args);
}

void gc_log_fail(const char* fmt, ...) {
    s_logFailed = true;
    va_list args;
    va_start(args, fmt);
    gc_log_append("FAILED: ", fmt, args);
    va_end(args);
}

bool gc_log_had_failure() { return s_logFailed; }

static HANDLE gc_create_new_log_file(WCHAR* path, size_t pathCount) {
    if (!path || pathCount == 0 || !path[0]) return INVALID_HANDLE_VALUE;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (file != INVALID_HANDLE_VALUE ||
        (GetLastError() != ERROR_FILE_EXISTS &&
         GetLastError() != ERROR_ALREADY_EXISTS)) return file;

    WCHAR directory[MAX_PATH] = {};
    if (!gc_directory_of(path, directory, GC_ARRAY_COUNT(directory)))
        return INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 8; ++attempt) {
        GUID id = {};
        if (FAILED(CoCreateGuid(&id))) break;
        WCHAR leaf[96] = {};
        if (FAILED(StringCchPrintfW(leaf, GC_ARRAY_COUNT(leaf),
                GC_INSTALLER_LOG_BASENAME_W L"-%08lx%04x%04x.log",
                id.Data1, id.Data2, id.Data3)) ||
            !gc_join_path(directory, leaf, path, pathCount)) break;
        file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr);
        if (file != INVALID_HANDLE_VALUE) return file;
        if (GetLastError() != ERROR_FILE_EXISTS &&
            GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    return INVALID_HANDLE_VALUE;
}

const WCHAR* gc_log_flush_on_failure() {
    if (!s_logFailed || !s_logPathResolved) return nullptr;
    HANDLE file = gc_create_new_log_file(
        s_logPath, GC_ARRAY_COUNT(s_logPath));
    if (file == INVALID_HANDLE_VALUE) {
        // Falling back to %TEMP% matters: the common failure mode is a setup
        // file launched from a read-only location such as a mounted image.
        WCHAR tempDir[MAX_PATH] = {};
        WCHAR fallback[MAX_PATH] = {};
        if (GetTempPathW(GC_ARRAY_COUNT(tempDir), tempDir) > 0 &&
            gc_join_path(tempDir, GC_INSTALLER_LOG_BASENAME_W L".log", fallback, GC_ARRAY_COUNT(fallback))) {
            file = gc_create_new_log_file(fallback, GC_ARRAY_COUNT(fallback));
            if (file != INVALID_HANDLE_VALUE) {
                StringCchCopyW(s_logPath, GC_ARRAY_COUNT(s_logPath), fallback);
            }
        }
        if (file == INVALID_HANDLE_VALUE) return nullptr;
    }
    const char* note = s_logTruncated
        ? "(earlier lines were dropped: the transcript exceeded the in-memory buffer)\r\n"
        : nullptr;
    DWORD written = 0;
    if (note) WriteFile(file, note, (DWORD)strlen(note), &written, nullptr);
    // The buffer holds LF line endings; expand to CRLF so Notepad shows it as
    // one line per step.
    size_t start = 0;
    for (size_t i = 0; i <= s_logUsed; i++) {
        if (i == s_logUsed || s_logBuffer[i] == '\n') {
            if (i > start) WriteFile(file, s_logBuffer + start, (DWORD)(i - start), &written, nullptr);
            if (i < s_logUsed) WriteFile(file, "\r\n", 2, &written, nullptr);
            start = i + 1;
        }
    }
    CloseHandle(file);
    return s_logPath;
}

// ---------------------------------------------------------------------------
// Path and process helpers
// ---------------------------------------------------------------------------

bool gc_utf8_to_wide(const char* utf8, WCHAR* out, int outCount) {
    if (!out || outCount <= 0) return false;
    out[0] = 0;
    if (!utf8) return false;
    if (!utf8[0]) return true;
    int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, out, outCount);
    if (written <= 0) {
        out[0] = 0;
        return false;
    }
    return true;
}

#if !defined(GREEN_CURVE_UNINSTALLER)
void gc_log_path_label(const WCHAR* path, char* out, size_t outSize) {
    if (!out || outSize == 0) return;
    out[0] = 0;
    if (!path || !path[0]) {
        StringCchCopyA(out, outSize, "(none)");
        return;
    }
    if (gc_path_is_under_user_profile(path)) {
        char token[32] = {};
        StringCchPrintfA(out, outSize, "user-profile folder %s",
                         gc_log_wide_identifier_token(path, token, sizeof(token)));
        return;
    }
    if (!gc_wide_to_utf8(path, out, (int)outSize)) StringCchCopyA(out, outSize, "(unprintable)");
}
#endif

bool gc_wide_to_utf8(const WCHAR* wide, char* out, int outCount) {
    if (!out || outCount <= 0) return false;
    out[0] = 0;
    if (!wide) return false;
    if (!wide[0]) return true;
    int written = WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, outCount, nullptr, nullptr);
    if (written <= 0) {
        out[0] = 0;
        return false;
    }
    return true;
}

bool gc_module_path(WCHAR* out, size_t outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;
    DWORD length = GetModuleFileNameW(nullptr, out, (DWORD)outCount);
    if (length == 0 || length >= outCount) {
        out[0] = 0;
        return false;
    }
    return true;
}

bool gc_directory_of(const WCHAR* filePath, WCHAR* out, size_t outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;
    if (!filePath || !filePath[0]) return false;
    if (FAILED(StringCchCopyW(out, outCount, filePath))) return false;
    WCHAR* slash = wcsrchr(out, L'\\');
    WCHAR* forward = wcsrchr(out, L'/');
    if (forward && (!slash || forward > slash)) slash = forward;
    if (!slash) {
        out[0] = 0;
        return false;
    }
    *slash = 0;
    return out[0] != 0;
}

bool gc_module_directory(WCHAR* out, size_t outCount) {
    WCHAR path[MAX_PATH] = {};
    if (!gc_module_path(path, GC_ARRAY_COUNT(path))) return false;
    return gc_directory_of(path, out, outCount);
}

bool gc_join_path(const WCHAR* directory, const WCHAR* leaf, WCHAR* out, size_t outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;
    if (!directory || !directory[0] || !leaf || !leaf[0]) return false;
    size_t length = wcslen(directory);
    while (length > 0 && (directory[length - 1] == L'\\' || directory[length - 1] == L'/')) length--;
    if (length == 0) return false;
    if (FAILED(StringCchCopyNW(out, outCount, directory, length))) return false;
    if (FAILED(StringCchCatW(out, outCount, L"\\"))) return false;
    return SUCCEEDED(StringCchCatW(out, outCount, leaf));
}

bool gc_file_exists(const WCHAR* path) {
    if (!path || !path[0]) return false;
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool gc_directory_exists(const WCHAR* path) {
    if (!path || !path[0]) return false;
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool gc_create_private_temp_directory(WCHAR* out, size_t outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;
    PWSTR tempRoot = nullptr;
    if (FAILED(SHGetKnownFolderPath(
            FOLDERID_ProgramFiles, 0, nullptr, &tempRoot)) || !tempRoot)
        return false;

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1,
            &descriptor, nullptr)) {
        CoTaskMemFree(tempRoot);
        return false;
    }
    SECURITY_ATTRIBUTES security = {
        sizeof(security), descriptor, FALSE,
    };
    bool created = false;
    for (int attempt = 0; attempt < 8 && !created; ++attempt) {
        GUID id = {};
        if (FAILED(CoCreateGuid(&id))) break;
        WCHAR leaf[96] = {};
        if (FAILED(StringCchPrintfW(leaf, GC_ARRAY_COUNT(leaf),
                L"greencurve-setup-%08lx%04x%04x%02x%02x",
                id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1])) ||
            !gc_join_path(tempRoot, leaf, out, outCount)) break;
        if (CreateDirectoryW(out, &security)) {
            created = true;
            break;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    LocalFree(descriptor);
    CoTaskMemFree(tempRoot);
    if (!created) {
        out[0] = 0;
        return false;
    }
    DWORD attributes = GetFileAttributesW(out);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        RemoveDirectoryW(out);
        out[0] = 0;
        return false;
    }
    return true;
}

bool gc_create_directory_tree(const WCHAR* path) {
    if (!path || !path[0]) return false;
    if (gc_directory_exists(path)) return true;
    WCHAR work[GC_INSTALLER_MAX_PATH_CHARS] = {};
    if (FAILED(StringCchCopyW(work, GC_ARRAY_COUNT(work), path))) return false;
    // Walk forwards creating each component.  Starting after the root avoids
    // trying to "create" C:\ or a UNC share, which always fails.
    size_t index = 0;
    if (work[0] && work[1] == L':') {
        index = 2;
        if (work[2] == L'\\' || work[2] == L'/') index = 3;
    } else if ((work[0] == L'\\' || work[0] == L'/') && (work[1] == L'\\' || work[1] == L'/')) {
        // \\server\share — skip both components; neither can be created.
        index = 2;
        int seen = 0;
        while (work[index] && seen < 2) {
            if (work[index] == L'\\' || work[index] == L'/') seen++;
            index++;
        }
    }
    for (; work[index]; index++) {
        if (work[index] != L'\\' && work[index] != L'/') continue;
        WCHAR saved = work[index];
        work[index] = 0;
        if (work[0] && !gc_directory_exists(work)) {
            if (!CreateDirectoryW(work, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                gc_log_fail("could not create directory %ls (error %lu)", work, GetLastError());
                return false;
            }
        }
        work[index] = saved;
    }
    if (!CreateDirectoryW(work, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        gc_log_fail("could not create directory %ls (error %lu)", work, GetLastError());
        return false;
    }
    return gc_directory_exists(path);
}

bool gc_service_image_directory(WCHAR* out, size_t outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;
    GcScopedServiceHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!scm.valid()) return false;
    GcScopedServiceHandle service(OpenServiceW(scm.get(), GC_SETUP_SERVICE_NAME, SERVICE_QUERY_CONFIG));
    if (!service.valid()) return false;
    DWORD needed = 0;
    QueryServiceConfigW(service.get(), nullptr, 0, &needed);
    if (needed == 0) return false;
    BYTE* buffer = (BYTE*)HeapAlloc(GetProcessHeap(), 0, needed);
    if (!buffer) return false;
    bool ok = false;
    if (QueryServiceConfigW(service.get(), (QUERY_SERVICE_CONFIGW*)buffer, needed, &needed)) {
        const QUERY_SERVICE_CONFIGW* config = (const QUERY_SERVICE_CONFIGW*)buffer;
        const WCHAR* imagePath = config->lpBinaryPathName;
        if (imagePath && imagePath[0]) {
            // The registered command line is `"<path>" --service-run`; take the
            // quoted program and drop everything after it.
            WCHAR exePath[GC_INSTALLER_MAX_PATH_CHARS] = {};
            if (imagePath[0] == L'"') {
                const WCHAR* closing = wcschr(imagePath + 1, L'"');
                if (closing && closing > imagePath + 1) {
                    size_t length = (size_t)(closing - (imagePath + 1));
                    if (length < GC_ARRAY_COUNT(exePath)) {
                        StringCchCopyNW(exePath, GC_ARRAY_COUNT(exePath), imagePath + 1, length);
                    }
                }
            } else {
                const WCHAR* space = wcschr(imagePath, L' ');
                size_t length = space ? (size_t)(space - imagePath) : wcslen(imagePath);
                if (length > 0 && length < GC_ARRAY_COUNT(exePath)) {
                    StringCchCopyNW(exePath, GC_ARRAY_COUNT(exePath), imagePath, length);
                }
            }
            if (exePath[0]) ok = gc_directory_of(exePath, out, outCount);
        }
    }
    HeapFree(GetProcessHeap(), 0, buffer);
    return ok;
}

bool gc_run_and_wait(const WCHAR* exePath, const WCHAR* commandLine, DWORD timeoutMs,
                     DWORD* exitCodeOut) {
    if (exitCodeOut) *exitCodeOut = (DWORD)-1;
    if (!exePath || !exePath[0]) return false;
    WCHAR mutableCommandLine[2048] = {};
    if (FAILED(StringCchCopyW(mutableCommandLine, GC_ARRAY_COUNT(mutableCommandLine),
                              commandLine ? commandLine : exePath))) {
        gc_log_fail("command line for %ls is too long", exePath);
        return false;
    }
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process = {};
    if (!CreateProcessW(exePath, mutableCommandLine, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        gc_log_fail("could not start %ls (error %lu)", exePath, GetLastError());
        return false;
    }
    GcScopedHandle processHandle(process.hProcess);
    GcScopedHandle threadHandle(process.hThread);
    DWORD wait = WaitForSingleObject(processHandle.get(), timeoutMs);
    if (wait != WAIT_OBJECT_0) {
        // Never leave the child behind.  A helper that outlives its timeout
        // would still be holding files setup is about to replace, and (when it
        // is greencurve.exe) may be showing a window the user did not ask for.
        gc_log_fail("%ls did not finish within %lu ms (wait result %lu); terminating it",
                    exePath, timeoutMs, wait);
        TerminateProcess(processHandle.get(), 1);
        WaitForSingleObject(processHandle.get(), 5000);
        return false;
    }
    DWORD exitCode = (DWORD)-1;
    if (!GetExitCodeProcess(processHandle.get(), &exitCode)) {
        gc_log_fail("could not read the exit code of %ls (error %lu)", exePath, GetLastError());
        return false;
    }
    if (exitCodeOut) *exitCodeOut = exitCode;
    return true;
}
