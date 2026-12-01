// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Secure filesystem-write helpers split out of main_diagnostics.cpp (F-MAINT-1):
// reparse/junction verification and the service-side safe writer for
// caller-supplied paths. Compiled as a shard included immediately after
// main_diagnostics.cpp (no behavior change; pure move).

#include "log_redaction_policy.h"
// Verify that the parent directory of the given path does not contain reparse points
// (symlinks, junctions, mount points) that could redirect the write to an unexpected
// location. Scans each path component from the root downward.

static bool verify_parent_no_reparse_point(const char* path, char* err, size_t errSize) {
    if (!path || !path[0]) {
        set_message(err, errSize, "Empty path");
        return false;
    }
    char probe[MAX_PATH] = {};
    if (FAILED(StringCchCopyA(probe, ARRAY_COUNT(probe), path))) {
        set_message(err, errSize, "Path is too long");
        return false;
    }
    size_t len = strlen(probe);
    size_t rootLen = 0;
    if (len >= 3 && probe[1] == ':' && (probe[2] == '\\' || probe[2] == '/')) {
        rootLen = 3; // "C:\"
    } else if (len >= 2 && probe[0] == '\\' && probe[1] == '\\') {
        const char* serverEnd = strpbrk(probe + 2, "\\/");
        if (serverEnd) {
            const char* shareEnd = strpbrk(serverEnd + 1, "\\/");
            if (shareEnd) rootLen = (size_t)(shareEnd - probe + 1);
        }
    }
    if (rootLen == 0 || rootLen >= len) return true; // Cannot determine root, skip check
    for (size_t i = rootLen; i < len; i++) {
        if (probe[i] != '\\' && probe[i] != '/') continue;
        char saved = probe[i];
        probe[i] = 0;
        DWORD attrs = gc_GetFileAttributesUtf8(probe);
        probe[i] = saved;
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            set_message(err, errSize, "Path crosses a reparse point");
            return false;
        }
    }
    return true;
}

static bool write_all_to_handle(HANDLE h, const char* data, size_t dataSize, const char* path, char* err, size_t errSize);

static bool secure_random_temp_suffix(gc_u64* suffixOut, char* err,
    size_t errSize) {
    if (!suffixOut) return false;
    *suffixOut = 0;
    NTSTATUS status = BCryptGenRandom(nullptr, (PUCHAR)suffixOut,
        sizeof(*suffixOut), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        set_message(err, errSize,
            "Secure temporary-name generation failed (status 0x%08lx)",
            (unsigned long)status);
        return false;
    }
    return true;
}

static bool write_text_file_atomic(const char* path, const char* data, size_t dataSize, char* err, size_t errSize) {
    if (app_is_service_process()) {
        if (g_serviceUserPathsResolved) {
            return write_text_file_atomic_service(path, data, dataSize, err, errSize);
        }
        if (service_path_is_within_machine_config(path, nullptr, 0)) {
            return write_text_file_atomic_service_scoped(
                path, data, dataSize, GC_SERVICE_WRITE_MACHINE_CONFIG, err, errSize);
        }
        char serviceDataDir[MAX_PATH] = {};
        if (resolve_service_machine_data_dir(serviceDataDir, sizeof(serviceDataDir)) &&
            service_path_is_within_directory(path, serviceDataDir, "Service machine data directory", nullptr, 0)) {
            return write_text_file_atomic_service_scoped(
                path, data, dataSize, GC_SERVICE_WRITE_MACHINE_DATA, err, errSize);
        }
        set_message(err, errSize, "Service user paths unresolved; un-scoped write refused");
        return false;
    }
    if (!path || !data) {
        set_message(err, errSize, "Invalid file write arguments");
        return false;
    }

    if (!verify_parent_no_reparse_point(path, err, errSize)) {
        return false;
    }

    if (!ensure_parent_directory_for_file(path, err, errSize)) {
        return false;
    }

    char tempPath[MAX_PATH] = {};
    HANDLE h = INVALID_HANDLE_VALUE;
    for (unsigned int attempt = 0; attempt < 32; attempt++) {
        gc_u64 suffix = 0;
        if (!secure_random_temp_suffix(&suffix, err, errSize)) return false;
        if (FAILED(StringCchPrintfA(tempPath, ARRAY_COUNT(tempPath),
                "%s.tmp.%016llx", path,
                (unsigned long long)suffix))) {
            set_message(err, errSize, "Temporary path is too long");
            return false;
        }
        h = gc_CreateFileUtf8(tempPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) {
            set_message(err, errSize, "Cannot create %s (error %lu)", tempPath, GetLastError());
            return false;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        set_message(err, errSize, "Cannot create a unique temporary output file");
        return false;
    }

    bool ok = write_all_to_handle(h, data, dataSize, tempPath, err, errSize);
    if (ok && !FlushFileBuffers(h)) {
        ok = false;
        set_message(err, errSize, "Failed flushing %s (error %lu)", tempPath, GetLastError());
    }
    CloseHandle(h);

    if (!ok) {
        gc_DeleteFileUtf8(tempPath);
        return false;
    }

    if (!gc_MoveFileExUtf8(tempPath, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        set_message(err, errSize, "Failed finalizing %s (error %lu)", path, GetLastError());
        gc_DeleteFileUtf8(tempPath);
        return false;
    }
    return true;
}

static bool write_all_to_handle(HANDLE h, const char* data, size_t dataSize, const char* path, char* err, size_t errSize) {
    if (h == INVALID_HANDLE_VALUE || !data) {
        set_message(err, errSize, "Invalid file write handle");
        return false;
    }
    size_t totalWritten = 0;
    while (totalWritten < dataSize) {
        size_t remaining = dataSize - totalWritten;
        DWORD toWrite = (DWORD)(remaining > (1u << 20) ? (1u << 20) : remaining);
        DWORD chunk = 0;
        if (!WriteFile(h, data + totalWritten, toWrite, &chunk, nullptr) || chunk == 0) {
            set_message(err, errSize, "Failed writing %s (error %lu)", path ? path : "output file", GetLastError());
            return false;
        }
        totalWritten += chunk;
    }
    return true;
}

static bool write_text_file_atomic_service_scoped(const char* path, const char* data,
    size_t dataSize, GcServiceWriteScope scope, char* err, size_t errSize) {
    if (!path || !data) {
        set_message(err, errSize, "Invalid file write arguments");
        return false;
    }

    if (!verify_parent_no_reparse_point(path, err, errSize)) {
        return false;
    }

    // Verify the parent directory is safe (not a reparse point) before creating any temp file.
    char parentDir[MAX_PATH] = {};
    if (FAILED(StringCchCopyA(parentDir, ARRAY_COUNT(parentDir), path))) {
        set_message(err, errSize, "Path is too long");
        return false;
    }
    char* lastSlash = strrchr(parentDir, '\\');
    if (!lastSlash) lastSlash = strrchr(parentDir, '/');
    if (lastSlash) *lastSlash = 0;
    // Keep the verified directory object pinned for the path-based write and
    // finalize sequence. In particular, do not share DELETE: allowing it would
    // permit the directory itself to be renamed/replaced while this handle is
    // supposedly anchoring the verified scope.
    ScopedHandle parentHandle(gc_CreateFileUtf8(parentDir,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!parentHandle.valid()) {
        set_message(err, errSize, "Cannot open parent directory %s (error %lu)", parentDir, GetLastError());
        return false;
    }
    BY_HANDLE_FILE_INFORMATION parentInfo = {};
    if (!GetFileInformationByHandle(parentHandle.get(), &parentInfo)) {
        set_message(err, errSize, "Cannot query parent directory information for %s", parentDir);
        return false;
    }
    if (parentInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        set_message(err, errSize, "Parent directory %s is a reparse point", parentDir);
        return false;
    }
    char parentFinalPath[MAX_PATH] = {};
    DWORD parentFinalLen = gc_GetFinalPathNameByHandleUtf8(parentHandle.get(), parentFinalPath, ARRAY_COUNT(parentFinalPath), FILE_NAME_NORMALIZED);
    if (parentFinalLen == 0 || parentFinalLen >= ARRAY_COUNT(parentFinalPath)) {
        set_message(err, errSize, "Cannot resolve parent directory path");
        return false;
    }
    bool parentInScope = false;
    if (scope == GC_SERVICE_WRITE_MACHINE_CONFIG) {
        parentInScope = service_path_is_within_machine_config(parentFinalPath, err, errSize);
    } else if (scope == GC_SERVICE_WRITE_MACHINE_DATA) {
        char serviceDataDir[MAX_PATH] = {};
        if (!resolve_service_machine_data_dir(serviceDataDir, sizeof(serviceDataDir))) {
            set_message(err, errSize, "Service machine data directory is unavailable");
            return false;
        }
        parentInScope = service_path_is_within_directory(parentFinalPath, serviceDataDir,
            "Path is outside the service machine data directory", err, errSize);
    } else {
        parentInScope = service_path_is_within_resolved_profile(parentFinalPath, err, errSize);
    }
    if (!parentInScope) return false;
    const char* scopeTag = scope == GC_SERVICE_WRITE_MACHINE_CONFIG ? "machine-scoped" :
                           scope == GC_SERVICE_WRITE_MACHINE_DATA ? "machine-data-scoped" : "caller-scoped";
    debug_log("write_text_file_atomic_service: %s parent directory verified (%s)\n",
              scopeTag, gc_log_path(parentFinalPath));

    if (!ensure_parent_directory_for_file(path, err, errSize)) return false;

    char tempPath[MAX_PATH] = {};
    HANDLE h = INVALID_HANDLE_VALUE;
    for (unsigned int attempt = 0; attempt < 32; attempt++) {
        gc_u64 suffix = 0;
        if (!secure_random_temp_suffix(&suffix, err, errSize)) return false;
        if (FAILED(StringCchPrintfA(tempPath, ARRAY_COUNT(tempPath),
                "%s.tmp.%016llx", path,
                (unsigned long long)suffix))) {
            set_message(err, errSize, "Temporary path is too long");
            return false;
        }
        // Keep the freshly-created object non-delete-shareable while it is
        // verified and populated. It is closed before the final rename.
        h = gc_CreateFileUtf8(tempPath,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) {
            set_message(err, errSize, "Cannot create %s (error %lu)", tempPath, GetLastError());
            return false;
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        set_message(err, errSize, "Cannot create a unique temporary output file");
        return false;
    }

    char verifyErr[256] = {};
    bool ok = service_verify_written_file_path_scoped(tempPath, scope, verifyErr,
                                                      sizeof(verifyErr));
    if (!ok) {
        CloseHandle(h);
        gc_DeleteFileUtf8(tempPath);
        StringCchCopyA(err, errSize, verifyErr[0] ? verifyErr : "Temporary output path failed verification");
        return false;
    }

    ok = write_all_to_handle(h, data, dataSize, tempPath, err, errSize);
    if (ok && !FlushFileBuffers(h)) {
        ok = false;
        set_message(err, errSize, "Failed flushing %s (error %lu)", tempPath, GetLastError());
    }
    CloseHandle(h);
    if (!ok) {
        gc_DeleteFileUtf8(tempPath);
        return false;
    }
    if (!service_verify_written_file_path_scoped(tempPath, scope, verifyErr,
                                                 sizeof(verifyErr))) {
        gc_DeleteFileUtf8(tempPath);
        StringCchCopyA(err, errSize, verifyErr[0] ? verifyErr : "Temporary output path failed final verification");
        return false;
    }
    if (!gc_MoveFileExUtf8(tempPath, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        set_message(err, errSize, "Failed finalizing %s (error %lu)", path, GetLastError());
        gc_DeleteFileUtf8(tempPath);
        return false;
    }
    if (!service_verify_written_file_path_scoped(path, scope, verifyErr,
                                                 sizeof(verifyErr))) {
        StringCchCopyA(err, errSize, verifyErr[0] ? verifyErr : "Written file failed final verification");
        return false;
    }
    return true;
}

// The historical spelling, and still the right default: everything that reaches
// this helper through a client request is caller-scoped.  Only the service's own
// machine-scope state passes GC_SERVICE_WRITE_MACHINE_CONFIG explicitly.
static bool write_text_file_atomic_service(const char* path, const char* data, size_t dataSize, char* err, size_t errSize) {
    return write_text_file_atomic_service_scoped(
        path, data, dataSize, GC_SERVICE_WRITE_CALLER_PROFILE, err, errSize);
}

static bool section_should_be_preserved(const char* line, const char* const* replaceSections, int replaceCount) {
    if (!line || line[0] != '[') return true;
    for (int i = 0; i < replaceCount; i++) {
        if (config_section_header_matches_ascii(line, replaceSections[i])) return false;
    }
    return true;
}

// `newSectionsData` is already on-disk encoded (write_config_sections_atomic).
static bool write_config_sections_atomic_encoded(const char* path, const char* newSectionsData, const char* const* replaceSections, int replaceCount, char* err, size_t errSize) {
    if (!path || !newSectionsData) {
        set_message(err, errSize, "Invalid config write arguments");
        return false;
    }

    // Read the existing file if present.  A failed read must abort the
    // transaction: treating it as an empty file would make a localized section
    // update silently erase every unrelated setting.
    char* preserved = nullptr;
    size_t preservedSize = 0;
    DWORD existingAttributes = gc_GetFileAttributesUtf8(path);
    bool existingFile = existingAttributes != INVALID_FILE_ATTRIBUTES;
    if (!existingFile) {
        DWORD attributeError = GetLastError();
        if (attributeError != ERROR_FILE_NOT_FOUND && attributeError != ERROR_PATH_NOT_FOUND) {
            set_message(err, errSize,
                "Could not inspect existing config for atomic update (error %lu)",
                attributeError);
            return false;
        }
    }
    if (existingFile && (existingAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        set_message(err, errSize, "Config path names a directory");
        return false;
    }
    HANDLE hExisting = existingFile
        ? gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)
        : INVALID_HANDLE_VALUE;
    if (existingFile && hExisting == INVALID_HANDLE_VALUE) {
        set_message(err, errSize, "Could not open existing config for atomic update (error %lu)", GetLastError());
        return false;
    }
    if (hExisting != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER fileSize = {};
        if (!GetFileSizeEx(hExisting, &fileSize)) {
            DWORD error = GetLastError();
            CloseHandle(hExisting);
            set_message(err, errSize, "Could not read existing config size (error %lu)", error);
            return false;
        }
        if (fileSize.QuadPart < 0 || fileSize.QuadPart >= 8LL * 1024 * 1024) {
            CloseHandle(hExisting);
            set_message(err, errSize, "Existing config is too large for atomic update");
            return false;
        }
        if (fileSize.QuadPart > 0) {
            preservedSize = (size_t)fileSize.QuadPart;
            preserved = (char*)malloc(preservedSize + 1);
            if (!preserved) {
                CloseHandle(hExisting);
                set_message(err, errSize, "Out of memory reading existing config");
                return false;
            }
            DWORD read = 0;
            if (!ReadFile(hExisting, preserved, (DWORD)preservedSize, &read, nullptr) ||
                read != preservedSize) {
                DWORD error = GetLastError();
                CloseHandle(hExisting);
                free(preserved);
                set_message(err, errSize, "Could not read existing config for atomic update (error %lu)", error);
                return false;
            }
            preserved[preservedSize] = 0;
            if (memchr(preserved, 0, preservedSize)) {
                CloseHandle(hExisting);
                free(preserved);
                set_message(err, errSize,
                    "Existing config contains embedded NUL data; refusing a lossy update");
                return false;
            }
        }
        CloseHandle(hExisting);
    }

    size_t newSectionsSize = strlen(newSectionsData);
    size_t outCapacity = preservedSize + newSectionsSize + 256;
    char* out = (char*)malloc(outCapacity);
    if (!out) {
        free(preserved);
        set_message(err, errSize, "Out of memory building config");
        return false;
    }
    size_t outUsed = 0;

    auto appendOut = [&](const char* data, size_t len) -> bool {
        if (outUsed + len + 1 > outCapacity) {
            size_t newCap = outCapacity * 2 + len + 256;
            char* tmp = (char*)realloc(out, newCap);
            if (!tmp) return false;
            out = tmp;
            outCapacity = newCap;
        }
        memcpy(out + outUsed, data, len);
        outUsed += len;
        return true;
    };

    // Copy preserved content, skipping replaced sections.
    if (preserved && preservedSize > 0) {
        const char* p = preserved;
        while (*p) {
            const char* end = p;
            while (*end && *end != '\r' && *end != '\n') end++;
            size_t lineLen = end - p;

            if (p[0] == '[' && section_should_be_preserved(p, replaceSections, replaceCount)) {
                // Copy this line and all subsequent lines until next section.
                if (!appendOut(p, lineLen)) { free(preserved); free(out); return false; }
                if (*end == '\r') { if (!appendOut("\r", 1)) { free(preserved); free(out); return false; } end++; }
                if (*end == '\n') { if (!appendOut("\n", 1)) { free(preserved); free(out); return false; } end++; }
                p = end;
                while (*p) {
                    const char* nextEnd = p;
                    while (*nextEnd && *nextEnd != '\r' && *nextEnd != '\n') nextEnd++;
                    if (p[0] == '[') break;
                    if (!appendOut(p, nextEnd - p)) { free(preserved); free(out); return false; }
                    if (*nextEnd == '\r') { if (!appendOut("\r", 1)) { free(preserved); free(out); return false; } nextEnd++; }
                    if (*nextEnd == '\n') { if (!appendOut("\n", 1)) { free(preserved); free(out); return false; } nextEnd++; }
                    p = nextEnd;
                }
            } else {
                // Skip this line (belongs to a replaced section or is not a section header).
                if (p[0] == '[') {
                    // Skip entire section.
                    if (*end == '\r') end++;
                    if (*end == '\n') end++;
                    p = end;
                    while (*p) {
                        const char* nextEnd = p;
                        while (*nextEnd && *nextEnd != '\r' && *nextEnd != '\n') nextEnd++;
                        if (p[0] == '[') break;
                        if (*nextEnd == '\r') nextEnd++;
                        if (*nextEnd == '\n') nextEnd++;
                        p = nextEnd;
                    }
                } else {
                    // Normal line outside any replaced section - copy it.
                    if (!appendOut(p, lineLen)) { free(preserved); free(out); return false; }
                    if (*end == '\r') { if (!appendOut("\r", 1)) { free(preserved); free(out); return false; } end++; }
                    if (*end == '\n') { if (!appendOut("\n", 1)) { free(preserved); free(out); return false; } end++; }
                    p = end;
                }
            }
        }
    }

    free(preserved);

    // Append new sections.
    if (!appendOut(newSectionsData, newSectionsSize)) { free(out); return false; }
    if (outUsed == 0 || out[outUsed - 1] != '\n') {
        if (!appendOut("\r\n", 2)) { free(out); return false; }
    }

    bool ok = write_text_file_atomic(path, out, outUsed, err, errSize);
    free(out);
    return ok;
}

// The new sections arrive as UTF-8, and the file is read back through the
// profile API in the ANSI code page (gc_utf8_to_ini_file_bytes).  Encoding
// first means a value that cannot be stored refuses the whole write before the
// existing file is touched, instead of committing text that reads back as a
// different string.
static bool encode_config_text_for_file(const char* utf8Text, const char* what,
    char** encodedOut, size_t* encodedSizeOut, char* err, size_t errSize) {
    GcIniEncodeResult encodeResult = gc_utf8_to_ini_file_bytes(
        utf8Text, encodedOut, encodedSizeOut);
    if (encodeResult == GC_INI_ENCODE_OK) return true;
    debug_log("config write: refused %s: %s (acp=%u)\n",
        what ? what : "update", gc_ini_encode_result_name(encodeResult),
        (unsigned)GetACP());
    set_message(err, errSize, encodeResult == GC_INI_ENCODE_UNREPRESENTABLE
        ? "A setting contains characters that the Windows language-for-non-Unicode-"
          "programs setting cannot store in the configuration file"
        : encodeResult == GC_INI_ENCODE_NO_MEMORY
            ? "Out of memory encoding config"
            : "A setting is not valid UTF-8 text");
    return false;
}

static bool write_config_sections_atomic(const char* path, const char* newSectionsData, const char* const* replaceSections, int replaceCount, char* err, size_t errSize) {
    if (!path || !newSectionsData) {
        set_message(err, errSize, "Invalid config write arguments");
        return false;
    }
    char* encodedSections = nullptr;
    size_t encodedSectionsSize = 0;
    char what[96] = {};
    StringCchPrintfA(what, ARRAY_COUNT(what), "section update (first section %s)",
        replaceCount > 0 && replaceSections && replaceSections[0]
            ? replaceSections[0] : "<none>");
    if (!encode_config_text_for_file(newSectionsData, what, &encodedSections,
            &encodedSectionsSize, err, errSize))
        return false;
    bool ok = write_config_sections_atomic_encoded(path, encodedSections,
        replaceSections, replaceCount, err, errSize);
    HeapFree(GetProcessHeap(), 0, encodedSections);
    return ok;
}

// A whole INI file built as UTF-8 text (every section read back through the
// UTF-8 wrappers), committed in the on-disk encoding.  Written raw, one profile
// save re-encoded every non-ASCII value in every section it never touched.
static bool write_config_text_atomic(const char* path, const char* utf8Text,
    char* err, size_t errSize) {
    if (!path || !utf8Text) {
        set_message(err, errSize, "Invalid config write arguments");
        return false;
    }
    char* encoded = nullptr;
    size_t encodedSize = 0;
    if (!encode_config_text_for_file(utf8Text, "whole-file config rewrite",
            &encoded, &encodedSize, err, errSize))
        return false;
    bool ok = write_text_file_atomic(path, encoded, encodedSize, err, errSize);
    HeapFree(GetProcessHeap(), 0, encoded);
    return ok;
}

static bool write_log_snapshot(const char* path, char* err, size_t errSize) {
    const size_t TEXT_SIZE = 65536;
    char* text = (char*)malloc(TEXT_SIZE);
    if (!text) {
        set_message(err, errSize, "Out of memory allocating log snapshot buffer");
        return false;
    }
    memset(text, 0, TEXT_SIZE);

    size_t used = 0;
    auto appendf = [&](const char* fmt, ...) -> bool {
        if (used >= TEXT_SIZE) return false;
        va_list ap;
        va_start(ap, fmt);
        int written = _vsnprintf_s(text + used, TEXT_SIZE - used, _TRUNCATE, fmt, ap);
        va_end(ap);
        if (written < 0) {
            used = TEXT_SIZE - 1;
            text[TEXT_SIZE - 1] = 0;
            return false;
        }
        used += (size_t)written;
        return true;
    };

    appendf("GPU: %s\r\n", g_app.gpuName);
    appendf("Populated points: %d\r\n\r\n", g_app.numPopulated);
    appendf("GPU offset: %d MHz", g_app.gpuClockOffsetkHz / 1000);
    if (g_app.gpuOffsetRangeKnown) appendf(" (range %d..%d)", g_app.gpuClockOffsetMinMHz, g_app.gpuClockOffsetMaxMHz);
    appendf("\r\n");
    int curveMinkHz = 0, curveMaxkHz = 0;
    get_curve_offset_range_khz(&curveMinkHz, &curveMaxkHz);
    appendf("VF curve delta clamp: %d..%d kHz%s\r\n", curveMinkHz, curveMaxkHz, vf_offset_range_current_label());
    appendf("Mem offset: %d MHz", mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz));
    if (g_app.memOffsetRangeKnown) appendf(" (range %d..%d)", g_app.memClockOffsetMinMHz, g_app.memClockOffsetMaxMHz);
    appendf("\r\n");
    appendf("Power limit: %d%% (%d mW current / %d mW default)\r\n", g_app.powerLimitPct, g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW);
    {   // Protocol v40 live sensors; the voltage is an estimate (live_sensor_strip.h).
        LiveSensorStrip strip;
        appendf("Live sensors: %s\r\n", live_sensor_strip_format(live_sensor_readout_from_app(), 200, &strip)
            ? strip.text : "unavailable");
        appendf("(core voltage estimated from the live VF curve and graphics clock, not measured)\r\n");
    }
    appendf("\r\nGUI state\r\n=========\r\n");
    appendf("GUI GPU offset: %d MHz\r\n", g_app.guiGpuOffsetMHz);
    appendf("GUI GPU exclude low 70: %s\r\n", g_app.guiGpuOffsetExcludeLowCount > 0 ? "yes" : "no");
    appendf("GUI fan mode: %s\r\n", fan_mode_label(g_app.guiFanMode));
    appendf("GUI fan fixed pct: %d\r\n", g_app.guiFanFixedPercent);
    appendf("Applied/session GPU offset: %d MHz\r\n", g_app.appliedGpuOffsetMHz);
    appendf("Applied/session GPU exclude low 70: %s\r\n", g_app.appliedGpuOffsetExcludeLowCount > 0 ? "yes" : "no");
    appendf("Active fan mode: %s\r\n", fan_mode_label(g_app.activeFanMode));
    appendf("Active fan fixed pct: %d\r\n", g_app.activeFanFixedPercent);
    if (g_app.serviceControlStateValid) {
        appendf("\r\nService control state\r\n====================\r\n");
        appendf("GPU offset: %d MHz\r\n", g_app.serviceControlState.gpuOffsetMHz);
        appendf("Exclude low 70: %s\r\n", g_app.serviceControlState.gpuOffsetExcludeLowCount > 0 ? "yes" : "no");
        appendf("Mem offset: %d MHz\r\n", g_app.serviceControlState.memOffsetMHz);
        appendf("Power limit: %d%%\r\n", g_app.serviceControlState.powerLimitPct);
        appendf("Fan mode: %s\r\n", fan_mode_label(g_app.serviceControlState.fanMode));
        appendf("Fan fixed pct: %d\r\n", g_app.serviceControlState.fanFixedPercent);
    }
    if (g_app.fanSupported) {
        appendf("Fan: %s\r\n", g_app.fanIsAuto ? "auto" : "manual");
        for (unsigned int fan = 0; fan < g_app.fanCount; fan++) {
            appendf("  Fan %u: %u%% / %u RPM / policy=%u signal=%u target=0x%X requested=%u%%\r\n",
                fan, g_app.fanPercent[fan], g_app.fanRpm[fan], g_app.fanPolicy[fan], g_app.fanControlSignal[fan], g_app.fanTargetMask[fan], g_app.fanTargetPercent[fan]);
        }
    } else {
        appendf("Fan: unsupported\r\n");
    }
    appendf("\r\n%-6s  %-10s  %-10s  %-12s\r\n", "Point", "Freq(MHz)", "Volt(mV)", "Offset(kHz)");
    appendf("------  ----------  ----------  ------------\r\n");
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (g_app.curve[i].freq_kHz > 0 || g_app.curve[i].volt_uV > 0) {
            appendf("%-6d  %-10u  %-10u  %-12d\r\n",
                i,
                displayed_curve_mhz(g_app.curve[i].freq_kHz),
                g_app.curve[i].volt_uV / 1000,
                g_app.freqOffsets[i]);
        }
    }

    bool ok = write_text_file_atomic(path, text, used, err, errSize);
    free(text);
    return ok;
}

// Write an error report log containing GPU runtime state (GPU name, all 128 VF curve
// points with offsets, power limits, fan state, and operation history). This data helps
// diagnose apply failures but includes GPU identifiers and runtime configuration.
// The log is written to the user's configured error log path.
static bool write_error_report_log(const char* summary, const char* details, char* err, size_t errSize) {
    // Zeroed heap memory, released on every return path.
    HeapBuffer textBuffer(73728);
    char* text = (char*)textBuffer.ptr;
    if (!text) {
        set_message(err, errSize, "Out of memory generating error log");
        return false;
    }

    size_t used = 0;
    auto appendf = [&](const char* fmt, ...) -> bool {
        if (used >= 73728) return false;
        va_list ap;
        va_start(ap, fmt);
        int written = _vsnprintf_s(text + used, 73728 - used, _TRUNCATE, fmt, ap);
        va_end(ap);
        if (written < 0) {
            used = 73727;
            text[73727] = 0;
            return false;
        }
        used += (size_t)written;
        return true;
    };

    SYSTEMTIME now = {};
    GetLocalTime(&now);
    appendf("Green Curve error report\r\n");
    appendf("Generated: %04u-%02u-%02u %02u:%02u:%02u\r\n\r\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    appendf("Config path: %s\r\n", g_app.configPath[0] ? g_app.configPath : "<unset>");
    appendf("Service mode: installed=%d running=%d available=%d using=%d broken=%d\r\n\r\n",
        g_app.backgroundServiceInstalled ? 1 : 0,
        g_app.backgroundServiceRunning ? 1 : 0,
        g_app.backgroundServiceAvailable ? 1 : 0,
        g_app.usingBackgroundService ? 1 : 0,
        g_app.backgroundServiceBroken ? 1 : 0);
    if (summary && *summary) appendf("Summary: %s\r\n", summary);
    if (details && *details) appendf("Details: %s\r\n", details);
    if (g_lastOperationIntent[0]) {
        appendf("\r\nOperation intent\r\n================\r\n%s", g_lastOperationIntent);
    }
    if (g_lastOperationPlan[0]) {
        appendf("\r\nApply plan\r\n==========\r\n%s", g_lastOperationPlan);
    }
    if (g_lastOperationBeforeSnapshot[0]) {
        appendf("\r\nState before apply\r\n==================\r\n%s", g_lastOperationBeforeSnapshot);
    }
    if (g_lastOperationAfterSnapshot[0]) {
        appendf("\r\nState after apply\r\n=================\r\n%s", g_lastOperationAfterSnapshot);
    }
    appendf("\r\nCurrent state snapshot\r\n======================\r\n");
    appendf("GPU: %s\r\n", g_app.gpuName);
    appendf("Populated points: %d\r\n\r\n", g_app.numPopulated);
    char liveOffsetState[256] = {};
    describe_live_gpu_offset_state(liveOffsetState, sizeof(liveOffsetState));
    appendf("GPU offset: %d MHz", g_app.gpuClockOffsetkHz / 1000);
    if (g_app.gpuOffsetRangeKnown) appendf(" (range %d..%d)", g_app.gpuClockOffsetMinMHz, g_app.gpuClockOffsetMaxMHz);
    appendf("\r\n");
    appendf("GPU offset state: %s\r\n", liveOffsetState);
    int curveMinkHz = 0, curveMaxkHz = 0;
    get_curve_offset_range_khz(&curveMinkHz, &curveMaxkHz);
    appendf("VF curve delta clamp: %d..%d kHz%s\r\n", curveMinkHz, curveMaxkHz, vf_offset_range_current_label());
    appendf("Mem offset: %d MHz", mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz));
    if (g_app.memOffsetRangeKnown) appendf(" (range %d..%d)", g_app.memClockOffsetMinMHz, g_app.memClockOffsetMaxMHz);
    appendf("\r\n");
    appendf("Power limit: %d%% (%d mW current / %d mW default)\r\n", g_app.powerLimitPct, g_app.powerLimitCurrentmW, g_app.powerLimitDefaultmW);
    if (g_app.fanSupported) {
        appendf("Fan: %s\r\n", g_app.fanIsAuto ? "auto" : "manual");
        for (unsigned int fan = 0; fan < g_app.fanCount; fan++) {
            appendf("  Fan %u: %u%% / %u RPM / policy=%u signal=%u target=0x%X requested=%u%%\r\n",
                fan, g_app.fanPercent[fan], g_app.fanRpm[fan], g_app.fanPolicy[fan], g_app.fanControlSignal[fan], g_app.fanTargetMask[fan], g_app.fanTargetPercent[fan]);
        }
    } else {
        appendf("Fan: unsupported\r\n");
    }
    appendf("\r\n%-6s  %-10s  %-10s  %-12s\r\n", "Point", "Freq(MHz)", "Volt(mV)", "Offset(kHz)");
    appendf("------  ----------  ----------  ------------\r\n");
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (g_app.curve[i].freq_kHz > 0 || g_app.curve[i].volt_uV > 0) {
            appendf("%-6d  %-10u  %-10u  %-12d\r\n",
                i,
                displayed_curve_mhz(g_app.curve[i].freq_kHz),
                g_app.curve[i].volt_uV / 1000,
                g_app.freqOffsets[i]);
        }
    }

    bool ok = write_text_file_atomic(error_log_path(), text, used, err, errSize);
    return ok;
}

static bool write_json_snapshot(const char* path, char* err, size_t errSize) {
    // Zeroed heap memory, released on every return path.
    HeapBuffer jsonBuffer(131072);
    char* json = (char*)jsonBuffer.ptr;
    if (!json) {
        set_message(err, errSize, "Out of memory generating JSON");
        return false;
    }

    size_t used = 0;
    auto append = [&](const char* fmt, ...) -> bool {
        if (used >= 131072) return false;
        va_list ap;
        va_start(ap, fmt);
        int written = _vsnprintf_s(json + used, 131072 - used, _TRUNCATE, fmt, ap);
        va_end(ap);
        if (written < 0) {
            used = 131071;
            json[131071] = 0;
            return false;
        }
        used += (size_t)written;
        return true;
    };

    append("{\n  \"gpu\": \"");
    for (const unsigned char* p = (const unsigned char*)g_app.gpuName; p && *p; ++p) {
        switch (*p) {
            case '\\': append("\\\\"); break;
            case '"': append("\\\""); break;
            case '\n': append("\\n"); break;
            case '\r': append("\\r"); break;
            case '\t': append("\\t"); break;
            default:
                if (*p < 32) append("\\u%04x", *p);
                else append("%c", *p);
                break;
        }
    }
    append("\",\n  \"populated\": %d,\n", g_app.numPopulated);
    append("  \"gpu_offset_mhz\": %d,\n", g_app.gpuClockOffsetkHz / 1000);
    append("  \"mem_offset_mhz\": %d,\n", mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz));
    append("  \"power_limit_pct\": %d,\n", g_app.powerLimitPct);
    append("%s", live_sensors_json_fields());  // protocol v40 live sensors
    if (g_app.fanSupported) {
        if (g_app.fanIsAuto) append("  \"fan\": \"auto\",\n");
        else append("  \"fan\": %u,\n", g_app.fanPercent[0]);
    } else {
        append("  \"fan\": null,\n");
    }
    append("  \"fans\": [\n");
    for (unsigned int fan = 0; fan < g_app.fanCount; fan++) {
        append("    {\"index\": %u, \"percent\": %u, \"requested_percent\": %u, \"rpm\": %u, \"policy\": %u, \"signal\": %u, \"target\": %u}%s\n",
            fan, g_app.fanPercent[fan], g_app.fanTargetPercent[fan], g_app.fanRpm[fan], g_app.fanPolicy[fan], g_app.fanControlSignal[fan], g_app.fanTargetMask[fan],
            (fan + 1 < g_app.fanCount) ? "," : "");
    }
    append("  ],\n  \"points\": [\n");
    bool first = true;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (g_app.curve[i].freq_kHz > 0 || g_app.curve[i].volt_uV > 0) {
            append("%s    {\"index\": %d, \"freq_mhz\": %u, \"volt_mv\": %u, \"offset_khz\": %d}",
                first ? "" : ",\n",
                i,
                displayed_curve_mhz(g_app.curve[i].freq_kHz),
                g_app.curve[i].volt_uV / 1000,
                g_app.freqOffsets[i]);
            first = false;
        }
    }
    append("\n  ]\n}\n");

    bool ok = write_text_file_atomic(path, json, used, err, errSize);
    return ok;
}
