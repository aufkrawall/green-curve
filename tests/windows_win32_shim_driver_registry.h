// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// The Win32 shim: driver DLLs, version queries and the HKLM registry.
// Included by windows_full_sim_win32_shim.h only.
#pragma once

namespace win_sim_rt {

// ---- Virtual Driver DLLs & Version Queries ----
inline HMODULE sim_LoadLibraryA(LPCSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_a(path, "nvml.dll")) {
            if (!w->nvmlInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvmlMapped) {
                rt().nvmlMapped = true;
                rt().mappedNvmlVerMs = w->driverVersionMs;
                rt().mappedNvmlVerLs = w->driverVersionLs;
            }
            return sim_nvml_module();
        }
        if (ends_with_ci_a(path, "nvapi64.dll") || ends_with_ci_a(path, "nvapia64.dll") ||
            ends_with_ci_a(path, "nvapi.dll")) {
            if (!w->nvapiInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvapiMapped) {
                rt().nvapiMapped = true;
                rt().mappedNvapiVerMs = w->driverVersionMs;
                rt().mappedNvapiVerLs = w->driverVersionLs;
            }
            return sim_nvapi_module();
        }
    }
    return ::LoadLibraryA(path);
}

inline HMODULE sim_LoadLibraryW(LPCWSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_w(path, L"nvml.dll")) {
            if (!w->nvmlInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvmlMapped) {
                rt().nvmlMapped = true;
                rt().mappedNvmlVerMs = w->driverVersionMs;
                rt().mappedNvmlVerLs = w->driverVersionLs;
            }
            return sim_nvml_module();
        }
        if (ends_with_ci_w(path, L"nvapi64.dll") || ends_with_ci_w(path, L"nvapia64.dll")) {
            if (!w->nvapiInstalled) { ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
            if (!rt().nvapiMapped) {
                rt().nvapiMapped = true;
                rt().mappedNvapiVerMs = w->driverVersionMs;
                rt().mappedNvapiVerLs = w->driverVersionLs;
            }
            return sim_nvapi_module();
        }
    }
    return ::LoadLibraryW(path);
}

inline BOOL sim_FreeLibrary(HMODULE hMod) {
    if (hMod == sim_nvml_module() || hMod == sim_nvapi_module()) return TRUE;
    return ::FreeLibrary(hMod);
}

inline FARPROC sim_GetProcAddress(HMODULE hMod, LPCSTR procName) {
    if (hMod == sim_nvml_module()) {
        return reinterpret_cast<FARPROC>(gc_sim::sim_nvml_symbol(procName));
    }
    if (hMod == sim_nvapi_module()) {
        if (procName && !IS_INTRESOURCE(procName) &&
            std::strcmp(procName, "nvapi_QueryInterface") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(gc_sim::sim_nvapi_query_interface));
        }
        return nullptr;
    }
    if (procName && !IS_INTRESOURCE(procName)) {
        if (std::strcmp(procName, "QueryUnbiasedInterruptTime") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(sim_QueryUnbiasedInterruptTime));
        }
        if (std::strcmp(procName, "QueryServiceDynamicInformation") == 0) {
            return reinterpret_cast<FARPROC>(reinterpret_cast<void*>(sim_QueryServiceDynamicInformation));
        }
    }
    return ::GetProcAddress(hMod, procName);
}

inline bool sim_module_mapped_version(HMODULE mod, DWORD* outMs, DWORD* outLs) {
    if (!mod || !outMs || !outLs) return false;
    if (mod == sim_nvml_module()) {
        *outMs = rt().mappedNvmlVerMs;
        *outLs = rt().mappedNvmlVerLs;
        return (*outMs != 0 || *outLs != 0);
    }
    if (mod == sim_nvapi_module()) {
        *outMs = rt().mappedNvapiVerMs;
        *outLs = rt().mappedNvapiVerLs;
        return (*outMs != 0 || *outLs != 0);
    }
    const ULONG_PTR handle = (ULONG_PTR)mod;
    if ((handle & 3) == 1) return false;
    const unsigned char* data = nullptr;
    size_t size = 0;
    uint32_t ms = 0, ls = 0;
    if (!gc_pe_image_version_resource((const unsigned char*)(handle & ~(ULONG_PTR)3), SIZE_MAX,
                                      &data, &size) ||
        !gc_version_resource_file_version(data, size, &ms, &ls)) return false;
    *outMs = ms;
    *outLs = ls;
    return true;
}

inline DWORD sim_GetFileAttributesW(LPCWSTR path) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path) {
        if (ends_with_ci_w(path, L"\\nvapi64.dll") || ends_with_ci_w(path, L"\\nvapia64.dll")) {
            if (w->nvapiInstalled) return FILE_ATTRIBUTE_NORMAL;
            ::SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_FILE_ATTRIBUTES;
        }
        if (ends_with_ci_w(path, L"\\nvml.dll")) {
            if (w->nvmlInstalled) return FILE_ATTRIBUTE_NORMAL;
            ::SetLastError(ERROR_FILE_NOT_FOUND);
            return INVALID_FILE_ATTRIBUTES;
        }
    }
    return ::GetFileAttributesW(path);
}

struct SimFakeVerInfo {
    DWORD magic;
    VS_FIXEDFILEINFO fixed;
};
static constexpr DWORD kSimFakeVerMagic = 0x53564649u;

inline DWORD sim_GetFileVersionInfoSizeW(LPCWSTR path, LPDWORD handleOut) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path && (ends_with_ci_w(path, L"\\nvml.dll") ||
                      ends_with_ci_w(path, L"\\nvapi64.dll") ||
                      ends_with_ci_w(path, L"\\nvapia64.dll"))) {
        if (handleOut) *handleOut = 0;
        const bool present = ends_with_ci_w(path, L"\\nvml.dll") ? w->nvmlInstalled : w->nvapiInstalled;
        return present ? (DWORD)sizeof(SimFakeVerInfo) : 0u;
    }
    return ::GetFileVersionInfoSizeW(path, handleOut);
}

inline BOOL sim_GetFileVersionInfoW(LPCWSTR path, DWORD handle, DWORD len, LPVOID data) {
    gc_sim::VirtualOsWorld* w = gc_sim::active_world();
    if (w && path && (ends_with_ci_w(path, L"\\nvml.dll") ||
                      ends_with_ci_w(path, L"\\nvapi64.dll") ||
                      ends_with_ci_w(path, L"\\nvapia64.dll"))) {
        if (!data || len < sizeof(SimFakeVerInfo)) return FALSE;
        auto* info = reinterpret_cast<SimFakeVerInfo*>(data);
        std::memset(info, 0, sizeof(*info));
        info->magic = kSimFakeVerMagic;
        info->fixed.dwSignature = 0xFEEF04BDu;
        info->fixed.dwFileVersionMS = w->driverVersionMs;
        info->fixed.dwFileVersionLS = w->driverVersionLs;
        return TRUE;
    }
    return ::GetFileVersionInfoW(path, handle, len, data);
}

inline BOOL sim_VerQueryValueW(LPCVOID block, LPCWSTR subBlock, LPVOID* outBuf, PUINT outLen) {
    if (block && subBlock && std::wcscmp(subBlock, L"\\") == 0) {
        const auto* info = reinterpret_cast<const SimFakeVerInfo*>(block);
        if (info->magic == kSimFakeVerMagic) {
            if (outBuf) *outBuf = const_cast<VS_FIXEDFILEINFO*>(&info->fixed);
            if (outLen) *outLen = sizeof(VS_FIXEDFILEINFO);
            return TRUE;
        }
    }
    return ::VerQueryValueW(block, subBlock, outBuf, outLen);
}

// ---- Virtual HKLM\SOFTWARE\GreenCurve Registry ----
inline bool is_greencurve_hklm_subkey(LPCWSTR subKey) {
    if (!subKey) return false;
    return _wcsnicmp(subKey, L"SOFTWARE\\GreenCurve", 19) == 0;
}

inline bool build_virtual_reg_path(HKEY parent, LPCWSTR subKey, wchar_t* out, size_t outCount) {
    if (parent == HKEY_LOCAL_MACHINE && is_greencurve_hklm_subkey(subKey)) {
        StringCchCopyW(out, outCount, subKey);
        return true;
    }
    if (is_sim_reg_key(parent)) {
        const int idx = sim_reg_index(parent);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used) return false;
        if (subKey && subKey[0]) {
            StringCchPrintfW(out, outCount, L"%ls\\%ls", rt().reg.keys[idx].path, subKey);
        } else {
            StringCchCopyW(out, outCount, rt().reg.keys[idx].path);
        }
        return true;
    }
    return false;
}

inline LSTATUS sim_RegCreateKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD reserved, LPWSTR lpClass,
                                   DWORD dwOptions, REGSAM samDesired,
                                   const LPSECURITY_ATTRIBUTES lpSecAttr, PHKEY phkResult,
                                   LPDWORD lpdwDisposition) {
    const SharedGuard guard(rt().reg.lock);
    wchar_t fullPath[160] = {};
    if (build_virtual_reg_path(hKey, lpSubKey, fullPath, ARRAYSIZE(fullPath))) {
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegCreateKeyExW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        DWORD disp = 0;
        const bool isVol = (dwOptions & REG_OPTION_VOLATILE) != 0;
        const int idx = rt().reg.create_or_open(fullPath, lpClass, isVol, &disp);
        if (idx < 0) return ERROR_NOT_ENOUGH_MEMORY;
        if (phkResult) *phkResult = reinterpret_cast<HKEY>(kSimRegBaseVal + (uintptr_t)idx);
        if (lpdwDisposition) *lpdwDisposition = disp;
        return ERROR_SUCCESS;
    }
    return ::RegCreateKeyExW(hKey, lpSubKey, reserved, lpClass, dwOptions, samDesired,
                             lpSecAttr, phkResult, lpdwDisposition);
}

inline LSTATUS sim_RegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions,
                                 REGSAM samDesired, PHKEY phkResult) {
    const SharedGuard guard(rt().reg.lock);
    wchar_t fullPath[160] = {};
    if (build_virtual_reg_path(hKey, lpSubKey, fullPath, ARRAYSIZE(fullPath))) {
        if (rt().reg.failAllReads) return ERROR_ACCESS_DENIED;
        const int idx = rt().reg.find_key(fullPath);
        if (idx < 0) return ERROR_FILE_NOT_FOUND;
        if (phkResult) *phkResult = reinterpret_cast<HKEY>(kSimRegBaseVal + (uintptr_t)idx);
        return ERROR_SUCCESS;
    }
    return ::RegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
}

inline LSTATUS sim_RegQueryInfoKeyW(HKEY hKey, LPWSTR lpClass, LPDWORD lpcchClass,
                                    LPDWORD lpReserved, LPDWORD lpcSubKeys,
                                    LPDWORD lpcbMaxSubKeyLen, LPDWORD lpcbMaxClassLen,
                                    LPDWORD lpcValues, LPDWORD lpcbMaxValueNameLen,
                                    LPDWORD lpcbMaxValueLen, LPDWORD lpcbSecurityDescriptor,
                                    PFILETIME lpftLastWriteTime) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        const wchar_t* cls = rt().reg.keys[idx].className;
        const DWORD len = (DWORD)std::wcslen(cls);
        if (lpClass && lpcchClass) {
            if (*lpcchClass <= len) {
                *lpcchClass = len;
                return ERROR_MORE_DATA;
            }
            StringCchCopyW(lpClass, *lpcchClass, cls);
            *lpcchClass = len;
        }
        return ERROR_SUCCESS;
    }
    return ::RegQueryInfoKeyW(hKey, lpClass, lpcchClass, lpReserved, lpcSubKeys,
                              lpcbMaxSubKeyLen, lpcbMaxClassLen, lpcValues,
                              lpcbMaxValueNameLen, lpcbMaxValueLen,
                              lpcbSecurityDescriptor, lpftLastWriteTime);
}

inline LSTATUS sim_RegSetValueExW(HKEY hKey, LPCWSTR lpValueName, DWORD reserved, DWORD dwType,
                                  const BYTE* lpData, DWORD cbData) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegSetValueExW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        int slot = -1;
        for (int i = 0; i < 8; ++i) {
            if (k.values[i].used && _wcsicmp(k.values[i].name, name) == 0) { slot = i; break; }
            if (slot < 0 && !k.values[i].used) slot = i;
        }
        if (slot < 0) return ERROR_NOT_ENOUGH_MEMORY;
        VirtualRegValue& v = k.values[slot];
        if (cbData > sizeof(v.data)) {
            std::fprintf(stderr, "WIN_FULL_SIM: a registry value of %lu bytes does not fit the test\n", (unsigned long)cbData);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        if ((cbData && !lpData) || (dwType == REG_DWORD && cbData != sizeof(DWORD))) return ERROR_INVALID_PARAMETER;
        // Windows stores the bytes it is given, a missing terminator included.
        v = VirtualRegValue{};
        v.used = true;
        StringCchCopyW(v.name, ARRAYSIZE(v.name), name);
        v.type = dwType;
        v.size = cbData;
        if (cbData) std::memcpy(v.data, lpData, cbData);
        return ERROR_SUCCESS;
    }
    return ::RegSetValueExW(hKey, lpValueName, reserved, dwType, lpData, cbData);
}

inline LSTATUS sim_RegQueryValueExW(HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved,
                                    LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (rt().reg.failAllReads) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        for (int i = 0; i < 8; ++i) {
            if (!k.values[i].used || _wcsicmp(k.values[i].name, name) != 0) continue;
            if (lpType) *lpType = k.values[i].type;
            const VirtualRegValue& v = k.values[i];
            if (lpcbData) {
                const bool fits = !lpData || *lpcbData >= v.size;
                if (lpData && fits) std::memcpy(lpData, v.data, v.size);
                *lpcbData = v.size;
                if (!fits) return ERROR_MORE_DATA;
            }
            return ERROR_SUCCESS;
        }
        return ERROR_FILE_NOT_FOUND;
    }
    return ::RegQueryValueExW(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

inline LSTATUS sim_RegDeleteValueW(HKEY hKey, LPCWSTR lpValueName) {
    if (is_sim_reg_key(hKey)) {
        const SharedGuard guard(rt().reg.lock);
        if (gc_sim::VirtualOsWorld* w = gc_sim::active_world())
            w->lockOracle.check_disk_io("RegDeleteValueW");
        if (rt().reg.failAllWrites) return ERROR_ACCESS_DENIED;
        const int idx = sim_reg_index(hKey);
        if (idx < 0 || idx >= VirtualRegistry::kMaxKeys || !rt().reg.keys[idx].used)
            return ERROR_INVALID_HANDLE;
        auto& k = rt().reg.keys[idx];
        const wchar_t* name = lpValueName ? lpValueName : L"";
        for (int i = 0; i < 8; ++i) {
            if (k.values[i].used && _wcsicmp(k.values[i].name, name) == 0) {
                k.values[i] = VirtualRegValue{};
                return ERROR_SUCCESS;
            }
        }
        return ERROR_FILE_NOT_FOUND;
    }
    return ::RegDeleteValueW(hKey, lpValueName);
}

inline LSTATUS sim_RegCloseKey(HKEY hKey) {
    if (is_sim_reg_key(hKey)) return ERROR_SUCCESS;
    return ::RegCloseKey(hKey);
}

inline LSTATUS sim_RegFlushKey(HKEY hKey) {
    if (is_sim_reg_key(hKey)) return ERROR_SUCCESS;
    return ::RegFlushKey(hKey);
}

}  // namespace win_sim_rt
