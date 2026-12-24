// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The registry half of service_boot_session_policy.h: volatile keys whose
// class string is the session token. The service passes HKLM and its own
// SOFTWARE key; the native regression fixture passes a throwaway volatile key
// under HKCU, so both exercise the same calls.
//
// The parent is created NON-volatile on purpose. RegCreateKeyEx applies the
// volatile option to every key it creates on the way, and a volatile parent
// would take the service's persisted HKLM lockout value with it at the next
// restart.

#ifndef GREEN_CURVE_SERVICE_BOOT_SESSION_WIN32_H
#define GREEN_CURVE_SERVICE_BOOT_SESSION_WIN32_H

#if defined(_WIN32)

#include <windows.h>
#include <stddef.h>
#include <strsafe.h>
#include <wchar.h>

#include "service_boot_session_policy.h"

struct ServiceBootSessionRegistryStore {
    HKEY root;
    // Created non-volatile when missing; null uses `root` itself (the test
    // fixture's own volatile key, under which nothing non-volatile may live).
    const wchar_t* parentPath;
    REGSAM view;                // KEY_WOW64_64KEY for the service, 0 in tests
    LSTATUS lastStatus;
    const char* lastStep;

    // Key names: "BootSession", then "BootSession.1" ... (policy header).
    static bool key_name(unsigned index, wchar_t* out, size_t outCount) {
        if (!out || outCount < 16) return false;
        if (index == 0)
            return SUCCEEDED(StringCchCopyW(out, outCount, L"BootSession"));
        if (index > 9) return false;
        if (FAILED(StringCchCopyW(out, outCount, L"BootSession.0"))) return false;
        out[12] = (wchar_t)(L'0' + index);
        return true;
    }

    bool fail(const char* step, LSTATUS status) {
        lastStep = step;
        lastStatus = status;
        return false;
    }

    bool create_or_open(unsigned index, const char* candidateClass,
            bool* created, char* classOut, size_t classOutCount,
            size_t* classLength) {
        if (created) *created = false;
        if (classLength) *classLength = 0;
        if (!candidateClass || !created || !classOut || classOutCount == 0 ||
            !classLength) return fail("arguments", ERROR_INVALID_PARAMETER);
        classOut[0] = 0;
        wchar_t name[16] = {};
        if (!key_name(index, name, 16)) return fail("key name", ERROR_INVALID_PARAMETER);
        wchar_t candidate[SERVICE_BOOT_SESSION_CLASS_CHARS + 1] = {};
        for (unsigned i = 0; i < SERVICE_BOOT_SESSION_CLASS_CHARS; ++i) {
            if (!candidateClass[i]) return fail("candidate", ERROR_INVALID_PARAMETER);
            candidate[i] = (wchar_t)(unsigned char)candidateClass[i];
        }
        if (candidateClass[SERVICE_BOOT_SESSION_CLASS_CHARS])
            return fail("candidate", ERROR_INVALID_PARAMETER);

        HKEY parent = root;
        DWORD disposition = 0;
        LSTATUS status = ERROR_SUCCESS;
        if (parentPath) {
            parent = nullptr;
            status = RegCreateKeyExW(root, parentPath, 0, nullptr,
                REG_OPTION_NON_VOLATILE, KEY_CREATE_SUB_KEY | view, nullptr,
                &parent, &disposition);
            if (status != ERROR_SUCCESS) return fail("parent", status);
        }
        HKEY key = nullptr;
        disposition = 0;
        // The class is set only if this call creates the key.
        status = RegCreateKeyExW(parent, name, 0, candidate,
            REG_OPTION_VOLATILE, KEY_QUERY_VALUE | view, nullptr, &key,
            &disposition);
        if (parent != root) RegCloseKey(parent);
        if (status != ERROR_SUCCESS) return fail("session key", status);
        wchar_t cls[64] = {};
        DWORD clsChars = (DWORD)(sizeof(cls) / sizeof(cls[0]));
        status = RegQueryInfoKeyW(key, cls, &clsChars, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        RegCloseKey(key);
        *created = disposition == REG_CREATED_NEW_KEY;
        if (status == ERROR_MORE_DATA) {
            // Longer than any token: report it as such and let the policy
            // skip the key.
            *classLength = classOutCount;
            lastStatus = status;
            lastStep = "class too long";
            return true;
        }
        if (status != ERROR_SUCCESS) return fail("class query", status);
        size_t n = clsChars;
        if (n >= classOutCount) n = classOutCount - 1;
        for (size_t i = 0; i < n; ++i)
            classOut[i] = cls[i] < 0x80 ? (char)cls[i] : '?';
        classOut[n] = 0;
        *classLength = clsChars;
        lastStatus = ERROR_SUCCESS;
        lastStep = "ok";
        return true;
    }
};

#endif  // _WIN32

#endif
