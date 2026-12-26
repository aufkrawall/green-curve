// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Platform-neutral INI section replacement/merge helper shared by atomic
// config section writes and pure regression tests.

#ifndef GREEN_CURVE_CONFIG_SECTIONS_MERGE_H
#define GREEN_CURVE_CONFIG_SECTIONS_MERGE_H

#include <stdlib.h>
#include <string.h>
#include "app_shared.h"

static inline bool config_section_should_be_preserved(
    const char* line, const char* const* replaceSections, int replaceCount) {
    if (!line || line[0] != '[') return true;
    for (int i = 0; i < replaceCount; i++) {
        if (config_section_header_matches_ascii(line, replaceSections[i])) return false;
    }
    return true;
}

// Merge `newSectionsData` onto `preserved` (which may be null/empty), stripping
// every section named in `replaceSections`.  Guarantees a CRLF boundary before
// appended sections when preserved content does not end with `\n`, so a file
// lacking a trailing newline never fuses `key=val[section]`.
// Caller frees `*outBuf` with free().
static inline bool config_sections_merge_text(
    const char* preserved, size_t preservedSize,
    const char* newSectionsData, size_t newSectionsSize,
    const char* const* replaceSections, int replaceCount,
    char** outBuf, size_t* outSize) {
    if (!outBuf || !outSize || (!newSectionsData && newSectionsSize > 0)) return false;
    *outBuf = nullptr;
    *outSize = 0;

    size_t outCapacity = preservedSize + newSectionsSize + 256;
    char* out = (char*)malloc(outCapacity);
    if (!out) return false;
    size_t outUsed = 0;

    auto appendOut = [&](const char* data, size_t len) -> bool {
        if (len == 0) return true;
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

    if (preserved && preservedSize > 0) {
        const char* p = preserved;
        while (*p) {
            const char* end = p;
            while (*end && *end != '\r' && *end != '\n') end++;
            size_t lineLen = (size_t)(end - p);

            if (p[0] == '[' &&
                config_section_should_be_preserved(p, replaceSections, replaceCount)) {
                if (!appendOut(p, lineLen)) { free(out); return false; }
                if (*end == '\r') { if (!appendOut("\r", 1)) { free(out); return false; } end++; }
                if (*end == '\n') { if (!appendOut("\n", 1)) { free(out); return false; } end++; }
                p = end;
                while (*p) {
                    const char* nextEnd = p;
                    while (*nextEnd && *nextEnd != '\r' && *nextEnd != '\n') nextEnd++;
                    if (p[0] == '[') break;
                    if (!appendOut(p, (size_t)(nextEnd - p))) { free(out); return false; }
                    if (*nextEnd == '\r') { if (!appendOut("\r", 1)) { free(out); return false; } nextEnd++; }
                    if (*nextEnd == '\n') { if (!appendOut("\n", 1)) { free(out); return false; } nextEnd++; }
                    p = nextEnd;
                }
            } else if (p[0] == '[') {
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
                if (!appendOut(p, lineLen)) { free(out); return false; }
                if (*end == '\r') { if (!appendOut("\r", 1)) { free(out); return false; } end++; }
                if (*end == '\n') { if (!appendOut("\n", 1)) { free(out); return false; } end++; }
                p = end;
            }
        }
    }

    if (outUsed > 0 && newSectionsSize > 0 && out[outUsed - 1] != '\n') {
        if (!appendOut("\r\n", 2)) { free(out); return false; }
    }
    if (!appendOut(newSectionsData, newSectionsSize)) { free(out); return false; }
    if (outUsed == 0 || out[outUsed - 1] != '\n') {
        if (!appendOut("\r\n", 2)) { free(out); return false; }
    }
    out[outUsed] = '\0';
    *outBuf = out;
    *outSize = outUsed;
    return true;
}

#endif // GREEN_CURVE_CONFIG_SECTIONS_MERGE_H
