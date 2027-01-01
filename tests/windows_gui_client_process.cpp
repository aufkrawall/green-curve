// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The production Windows GUI as a test process.
//
// source/main.cpp is compiled as the ordinary GUI build and its own WinMain
// runs: real window, real controls and their handlers, real drafts, profile
// files, mutation queue, worker thread, pipe client and response adoption.  The
// test starts it on a private desktop and gives it work through shared memory;
// the work is done on the window thread, between two messages.
//
// Replaced are only the calls that would reach outside the test: registry,
// service manager, tray, hot keys, tasks, other processes, driver libraries,
// the user's folders and the public pipe name.  Timers never fire by
// themselves, so nothing happens that the test did not ask for.

#if !defined(_WIN32)
int main() { return 0; }
#else

#include "windows_gui_link.h"

// Every system header the program uses, before their functions are replaced.
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winsvc.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <objbase.h>
#include <winhttp.h>
#include <wtsapi32.h>
#include <dbghelp.h>
#include <taskschd.h>
#include <commctrl.h>
#include <commdlg.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gui_client {

using namespace win_gui_link;

static Link* g_link = nullptr;
static HANDLE g_command = nullptr;
static HANDLE g_done = nullptr;
static HANDLE g_held = nullptr;
static HANDLE g_release = nullptr;
static HANDLE g_pipe = nullptr;       // the exchange in progress
static thread_local Fault t_fault = FAULT_NONE;
static thread_local bool t_reading = false;
static volatile LONGLONG g_tickOffset = 0;
static bool g_actionPending = false;

// The test asked for something the window did not offer.
static void not_offered(const char* what) {
    if (!g_link) return;
    InterlockedIncrement(&g_link->notOffered);
    StringCchCopyA(g_link->blocked, ARRAYSIZE(g_link->blocked), what);
}
// The window tried to reach something outside the test.
static void refuse(const char* what) {
    if (!g_link) return;
    InterlockedIncrement(&g_link->blockedCalls);
    StringCchCopyA(g_link->blocked, ARRAYSIZE(g_link->blocked), what);
}

// ---- Window thread: messages, message boxes, test commands ----

static bool window_idle();
static void perform_command();
static void report();

struct BoxSearch { HWND hwnd; };
static BOOL CALLBACK find_box(HWND hwnd, LPARAM param) {
    char name[64] = {};
    ::GetClassNameA(hwnd, name, sizeof(name));
    if (std::strcmp(name, "GreenCurveMessageBox")) return TRUE;
    reinterpret_cast<BoxSearch*>(param)->hwnd = hwnd;
    return FALSE;
}

static BOOL sim_GetMessageA(MSG* msg, HWND hwnd, UINT first, UINT last);

// Nobody looks at the window.  Without this a rebuild of its several hundred
// controls repaints for seconds.
static bool main_window(HWND hwnd) {
    char name[64] = {};
    ::GetClassNameA(hwnd, name, sizeof(name));
    return !std::strcmp(name, APP_CLASS_NAME);
}

// The screen the window believes in, from GC_GUI_SCREEN ("1024x728").  Layout,
// scrolling and dialog placement must not depend on the machine running this.
static SIZE g_screen = {1920, 1040};
// The size is given for 100 % scaling, so a scaled desktop shows as much.
static SIZE screen_size() { return {MulDiv(g_screen.cx, g_dpi, 96), MulDiv(g_screen.cy, g_dpi, 96)}; }
static RECT screen_area() { const SIZE s = screen_size(); return {0, 0, s.cx, s.cy}; }
static BOOL WINAPI sim_GetMonitorInfoA(HMONITOR, LPMONITORINFO info) {
    info->rcMonitor = info->rcWork = screen_area();
    info->dwFlags = MONITORINFOF_PRIMARY;
    return TRUE;
}
static BOOL WINAPI sim_SystemParametersInfoA(UINT action, UINT param, PVOID data, UINT flags) {
    if (action != SPI_GETWORKAREA) return ::SystemParametersInfoA(action, param, data, flags);
    *static_cast<RECT*>(data) = screen_area();
    return TRUE;
}
static BOOL WINAPI sim_GetCursorPos(POINT* at) { at->x = screen_size().cx / 2; at->y = screen_size().cy / 2; return TRUE; }

// Windows limits a window to the real screen, which may be the smaller one.
static LRESULT CALLBACK unlimited_size(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    const LRESULT result = ::DefSubclassProc(hwnd, msg, w, l);
    if (msg == WM_GETMINMAXINFO) {
        MINMAXINFO* limits = reinterpret_cast<MINMAXINFO*>(l);
        limits->ptMaxTrackSize.x = limits->ptMaxTrackSize.y = 8192;
    }
    return result;
}
static void size_main_window(HWND hwnd);
static BOOL WINAPI sim_ShowWindow(HWND hwnd, int how) {
    if (!main_window(hwnd)) return ::ShowWindow(hwnd, how);
    if (!::GetPropA(hwnd, "gc-sim-sized")) {
        ::SetPropA(hwnd, "gc-sim-sized", hwnd);
        ::SetWindowSubclass(hwnd, unlimited_size, 0x51C3, 0);
        size_main_window(hwnd);
    }
    return TRUE;
}
static BOOL WINAPI sim_RedrawWindow(HWND, const RECT*, HRGN, UINT) { return TRUE; }
static BOOL WINAPI sim_UpdateWindow(HWND) { return TRUE; }
static BOOL WINAPI sim_IsWindowVisible(HWND hwnd) { return main_window(hwnd) ? TRUE : ::IsWindowVisible(hwnd); }
static BOOL WINAPI sim_Shell_NotifyIconA(DWORD, NOTIFYICONDATAA*) { return TRUE; }
static UINT_PTR WINAPI sim_SetTimer(HWND, UINT_PTR id, UINT, TIMERPROC) { return id ? id : 1; }
static BOOL WINAPI sim_KillTimer(HWND, UINT_PTR) { return TRUE; }
static BOOL WINAPI sim_RegisterHotKey(HWND, int, UINT, UINT) { return TRUE; }
static BOOL WINAPI sim_UnregisterHotKey(HWND, int) { return TRUE; }
static HWINEVENTHOOK WINAPI sim_SetWinEventHook(DWORD, DWORD, HMODULE, WINEVENTPROC, DWORD, DWORD, DWORD) { return nullptr; }
static HWND WINAPI sim_FindWindowA(LPCSTR, LPCSTR) { return nullptr; }
static int WINAPI sim_MessageBoxA(HWND, LPCSTR text, LPCSTR, UINT) { refuse(text ? text : "MessageBoxA"); return IDOK; }
static int WINAPI sim_MessageBoxW(HWND, LPCWSTR, LPCWSTR, UINT) { refuse("MessageBoxW"); return IDOK; }
static BOOL WINAPI sim_MessageBeep(UINT) { return TRUE; }
static LPWSTR WINAPI sim_GetCommandLineW() { static WCHAR line[] = L"greencurve.exe"; return line; }
static HANDLE WINAPI sim_CreateMutexA(LPSECURITY_ATTRIBUTES, BOOL owned, LPCSTR) {
    HANDLE h = ::CreateMutexA(nullptr, owned, nullptr);
    ::SetLastError(ERROR_SUCCESS);
    return h;
}
static HANDLE WINAPI sim_CreateEventA(LPSECURITY_ATTRIBUTES, BOOL manual, BOOL set, LPCSTR) { return ::CreateEventA(nullptr, manual, set, nullptr); }
static HANDLE WINAPI sim_CreateEventW(LPSECURITY_ATTRIBUTES, BOOL manual, BOOL set, LPCWSTR) { return ::CreateEventW(nullptr, manual, set, nullptr); }
static HANDLE WINAPI sim_OpenEventA(DWORD, BOOL, LPCSTR) { ::SetLastError(ERROR_FILE_NOT_FOUND); return nullptr; }

// ---- Nothing outside the test ----

static BOOL WINAPI sim_CreateProcessW(LPCWSTR app, LPWSTR command, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD,
                                      LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION) {
    // Asking whether a logon task exists is part of starting; there is none.
    const bool query = app && command && std::wcsstr(app, L"schtasks.exe") && std::wcsstr(command, L"/query");
    char what[128] = {};
    StringCchPrintfA(what, ARRAYSIZE(what), "CreateProcessW: %ls", command ? command : app ? app : L"?");
    if (!query) refuse(what);
    ::SetLastError(ERROR_ACCESS_DENIED); return FALSE;
}
static BOOL WINAPI sim_ShellExecuteExW(SHELLEXECUTEINFOW*) { refuse("ShellExecuteExW"); ::SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static HINSTANCE WINAPI sim_ShellExecuteA(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT) { refuse("ShellExecuteA"); return (HINSTANCE)(INT_PTR)SE_ERR_ACCESSDENIED; }
static LSTATUS WINAPI sim_RegOpenKeyExW(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY out) { if (out) *out = nullptr; return ERROR_FILE_NOT_FOUND; }
static LSTATUS WINAPI sim_RegOpenKeyExA(HKEY, LPCSTR, DWORD, REGSAM, PHKEY out) { if (out) *out = nullptr; return ERROR_FILE_NOT_FOUND; }
static LSTATUS WINAPI sim_RegCreateKeyExW(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, const LPSECURITY_ATTRIBUTES, PHKEY out, LPDWORD) {
    if (out) *out = nullptr;
    refuse("RegCreateKeyExW");
    return ERROR_ACCESS_DENIED;
}
static LSTATUS WINAPI sim_RegDeleteKeyExW(HKEY, LPCWSTR, REGSAM, DWORD) { refuse("RegDeleteKeyExW"); return ERROR_ACCESS_DENIED; }
static HRESULT WINAPI sim_CoCreateInstance(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID* out) { if (out) *out = nullptr; return REGDB_E_CLASSNOTREG; }
static HMODULE WINAPI sim_LoadLibraryA(LPCSTR name) {
    // The test machine can have a real GPU.  This process never needs one.
    if (name && (std::strstr(name, "nv") || std::strstr(name, "NV"))) { refuse("driver library"); ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
    return ::LoadLibraryA(name);
}
static HMODULE WINAPI sim_LoadLibraryW(LPCWSTR name) {
    if (name && (std::wcsstr(name, L"nv") || std::wcsstr(name, L"NV"))) { refuse("driver library"); ::SetLastError(ERROR_MOD_NOT_FOUND); return nullptr; }
    return ::LoadLibraryW(name);
}
static HRESULT WINAPI sim_SHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD, HANDLE, PWSTR* out) {
    // One folder each: a file in the wrong one must not be found.
    WCHAR path[MAX_PATH] = {};
    const bool machine = IsEqualGUID(id, FOLDERID_ProgramData), programs = IsEqualGUID(id, FOLDERID_ProgramFiles);
    *out = nullptr;
    if (!machine && !programs && !IsEqualGUID(id, FOLDERID_LocalAppData)) { refuse("another known folder"); return E_INVALIDARG; }
    StringCchPrintfW(path, ARRAYSIZE(path), L"%ls%ls", g_link->userFolder, machine ? L"\\ProgramData" : programs ? L"\\ProgramFiles" : L"");
    if (machine || programs) ::CreateDirectoryW(path, nullptr);
    const size_t bytes = (std::wcslen(path) + 1) * sizeof(WCHAR);
    *out = static_cast<PWSTR>(::CoTaskMemAlloc(bytes));
    if (!*out) return E_OUTOFMEMORY;
    std::memcpy(*out, path, bytes);
    return S_OK;
}
static HDEVINFO WINAPI sim_SetupDiGetClassDevsW(const GUID*, PCWSTR, HWND, DWORD) { ::SetLastError(ERROR_NO_MORE_ITEMS); return INVALID_HANDLE_VALUE; }
static CONFIGRET WINAPI sim_CM_Register_Notification(PCM_NOTIFY_FILTER, PVOID, PCM_NOTIFY_CALLBACK, PHCMNOTIFICATION out) { if (out) *out = nullptr; return CR_FAILURE; }

// The service manager knows one running service: the test.
static SC_HANDLE const kScm = reinterpret_cast<SC_HANDLE>(0x51C1);
static SC_HANDLE const kService = reinterpret_cast<SC_HANDLE>(0x51C2);
static SC_HANDLE WINAPI sim_OpenSCManagerW(LPCWSTR, LPCWSTR, DWORD) { return kScm; }
static SC_HANDLE WINAPI sim_OpenServiceW(SC_HANDLE, LPCWSTR, DWORD) { return kService; }
static BOOL WINAPI sim_CloseServiceHandle(SC_HANDLE) { return TRUE; }
static BOOL WINAPI sim_QueryServiceStatusEx(SC_HANDLE, SC_STATUS_TYPE, LPBYTE out, DWORD size, LPDWORD needed) {
    if (needed) *needed = sizeof(SERVICE_STATUS_PROCESS);
    if (!out || size < sizeof(SERVICE_STATUS_PROCESS)) { ::SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    SERVICE_STATUS_PROCESS s = {};
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = SERVICE_RUNNING;
    s.dwProcessId = g_link->servicePid;
    std::memcpy(out, &s, sizeof(s));
    return TRUE;
}
static BOOL WINAPI sim_QueryServiceConfigW(SC_HANDLE, LPQUERY_SERVICE_CONFIGW, DWORD, LPDWORD) { ::SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static SC_HANDLE WINAPI sim_CreateServiceW(SC_HANDLE, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD, DWORD, LPCWSTR, LPCWSTR, LPDWORD, LPCWSTR, LPCWSTR, LPCWSTR) {
    refuse("CreateServiceW"); ::SetLastError(ERROR_ACCESS_DENIED); return nullptr;
}
static BOOL WINAPI sim_StartServiceW(SC_HANDLE, DWORD, LPCWSTR*) { refuse("StartServiceW"); ::SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static BOOL WINAPI sim_ControlService(SC_HANDLE, DWORD, LPSERVICE_STATUS) { refuse("ControlService"); ::SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
static BOOL WINAPI sim_DeleteService(SC_HANDLE) { refuse("DeleteService"); ::SetLastError(ERROR_ACCESS_DENIED); return FALSE; }

// ---- The pipe: the test's name, and one broken exchange on demand ----

static ULONGLONG WINAPI sim_GetTickCount64() { return ::GetTickCount64() + (ULONGLONG)InterlockedCompareExchange64(&g_tickOffset, 0, 0); }

static void trust_service_process();

static HANDLE WINAPI sim_CreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                                     DWORD disposition, DWORD flags, HANDLE file) {
    if (!name || std::wcsncmp(name, L"\\\\.\\pipe\\", 9)) return ::CreateFileW(name, access, share, sa, disposition, flags, file);
    t_fault = FAULT_NONE;
    t_reading = false;
    if (g_link->fault == FAULT_REFUSE_CONNECT && g_link->faultExchanges > 0) {
        InterlockedDecrement(&g_link->faultExchanges);
        ::SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    trust_service_process();
    g_pipe = ::CreateFileW(g_link->pipeName, access, share, sa, disposition, flags, file);
    if (g_pipe != INVALID_HANDLE_VALUE) InterlockedIncrement(&g_link->exchanges);
    return g_pipe;
}
// Windows gives the number of a closed handle to the next file or event.
static BOOL WINAPI sim_CloseHandle(HANDLE h) {
    (void)::InterlockedCompareExchangePointer(&g_pipe, nullptr, h);
    return ::CloseHandle(h);
}
static BOOL WINAPI sim_WaitNamedPipeW(LPCWSTR, DWORD timeout) { return ::WaitNamedPipeW(g_link->pipeName, timeout); }

static BOOL WINAPI sim_WriteFile(HANDLE h, LPCVOID data, DWORD size, LPDWORD written, LPOVERLAPPED ov) {
    if (!h || h != g_pipe || size != sizeof(ServiceRequest)) return ::WriteFile(h, data, size, written, ov);
    const ServiceRequest* request = static_cast<const ServiceRequest*>(data);
    if (g_link->fault != FAULT_NONE && g_link->fault != FAULT_REFUSE_CONNECT && g_link->faultExchanges > 0 &&
        request->command != SERVICE_CMD_GET_SNAPSHOT && request->command != SERVICE_CMD_GET_TELEMETRY) {
        InterlockedDecrement(&g_link->faultExchanges);
        t_fault = (Fault)g_link->fault;
    }
    if (t_fault == FAULT_BREAK_REQUEST) return ::WriteFile(h, data, size / 2, written, ov);
    if (request->command == SERVICE_CMD_APPLY || request->command == SERVICE_CMD_RESET) {
        if (g_link->holdMutations) {
            // The write stays in progress until the test lets it go on.
            ::SetEvent(g_held);
            (void)::WaitForSingleObject(g_release, INFINITE);
        }
        g_link->lastMutation = *request;
        g_link->sentCommands[g_link->mutationsSent % ARRAYSIZE(g_link->sentCommands)] = (LONG)request->command;
        InterlockedIncrement(&g_link->mutationsSent);
    }
    return ::WriteFile(h, data, size, written, ov);
}
static BOOL WINAPI sim_ReadFile(HANDLE h, LPVOID data, DWORD size, LPDWORD read, LPOVERLAPPED ov) {
    // Half an answer: the client's buffer ends early, which it must refuse.
    if (h == g_pipe && t_fault == FAULT_CUT_RESPONSE) size /= 2;
    t_reading = h == g_pipe;
    return ::ReadFile(h, data, size, read, ov);
}
static BOOL WINAPI sim_GetOverlappedResult(HANDLE h, LPOVERLAPPED ov, LPDWORD bytes, BOOL wait) {
    const BOOL ok = ::GetOverlappedResult(h, ov, bytes, wait);
    // The service has answered, so the request is known to have been handled.
    if (h == g_pipe && t_fault == FAULT_LOSE_RESPONSE && bytes && *bytes == sizeof(ServiceResponse)) {
        *bytes = 0;
        ::SetLastError(ERROR_BROKEN_PIPE);
        return FALSE;
    }
    return ok;
}
static DWORD WINAPI sim_WaitForSingleObject(HANDLE h, DWORD ms) {
    if (t_fault != FAULT_SILENT_RESPONSE || !t_reading) return ::WaitForSingleObject(h, ms);
    // Wait for the answer, so the request is known to have been handled, then
    // let the client's own clock run past its deadline.
    t_reading = false;
    (void)::WaitForSingleObject(h, 20000);
    InterlockedExchangeAdd64(&g_tickOffset, (LONGLONG)ms + 1);
    return WAIT_TIMEOUT;
}

}  // namespace gui_client

#define gc_gui_shim(name) gui_client::sim_##name
#define WinMain gc_gui_WinMain
#define GetMessageA gc_gui_shim(GetMessageA)
#define Shell_NotifyIconA gc_gui_shim(Shell_NotifyIconA)
#define ShowWindow gc_gui_shim(ShowWindow)
#define GetMonitorInfoA gc_gui_shim(GetMonitorInfoA)
#define SystemParametersInfoA gc_gui_shim(SystemParametersInfoA)
#define GetCursorPos gc_gui_shim(GetCursorPos)
#define IsWindowVisible gc_gui_shim(IsWindowVisible)
#define RedrawWindow gc_gui_shim(RedrawWindow)
#define UpdateWindow gc_gui_shim(UpdateWindow)
#define SetTimer gc_gui_shim(SetTimer)
#define KillTimer gc_gui_shim(KillTimer)
#define RegisterHotKey gc_gui_shim(RegisterHotKey)
#define UnregisterHotKey gc_gui_shim(UnregisterHotKey)
#define SetWinEventHook gc_gui_shim(SetWinEventHook)
#define FindWindowA gc_gui_shim(FindWindowA)
#define MessageBoxA gc_gui_shim(MessageBoxA)
#define MessageBoxW gc_gui_shim(MessageBoxW)
#define MessageBeep gc_gui_shim(MessageBeep)
#define GetCommandLineW gc_gui_shim(GetCommandLineW)
#define CreateMutexA gc_gui_shim(CreateMutexA)
#define CreateEventA gc_gui_shim(CreateEventA)
#define CreateEventW gc_gui_shim(CreateEventW)
#define OpenEventA gc_gui_shim(OpenEventA)
#define CreateProcessW gc_gui_shim(CreateProcessW)
#define ShellExecuteExW gc_gui_shim(ShellExecuteExW)
#define ShellExecuteA gc_gui_shim(ShellExecuteA)
#define RegOpenKeyExW gc_gui_shim(RegOpenKeyExW)
#define RegOpenKeyExA gc_gui_shim(RegOpenKeyExA)
#define RegCreateKeyExW gc_gui_shim(RegCreateKeyExW)
#define RegDeleteKeyExW gc_gui_shim(RegDeleteKeyExW)
#define CoCreateInstance gc_gui_shim(CoCreateInstance)
#define LoadLibraryA gc_gui_shim(LoadLibraryA)
#define LoadLibraryW gc_gui_shim(LoadLibraryW)
#define SHGetKnownFolderPath gc_gui_shim(SHGetKnownFolderPath)
#define SetupDiGetClassDevsW gc_gui_shim(SetupDiGetClassDevsW)
#define CM_Register_Notification gc_gui_shim(CM_Register_Notification)
#define OpenSCManagerW gc_gui_shim(OpenSCManagerW)
#define OpenServiceW gc_gui_shim(OpenServiceW)
#define CloseServiceHandle gc_gui_shim(CloseServiceHandle)
#define QueryServiceStatusEx gc_gui_shim(QueryServiceStatusEx)
#define QueryServiceConfigW gc_gui_shim(QueryServiceConfigW)
#define CreateServiceW gc_gui_shim(CreateServiceW)
#define StartServiceW gc_gui_shim(StartServiceW)
#define ControlService gc_gui_shim(ControlService)
#define DeleteService gc_gui_shim(DeleteService)
#define GetTickCount64 gc_gui_shim(GetTickCount64)
#define CreateFileW gc_gui_shim(CreateFileW)
#define CloseHandle gc_gui_shim(CloseHandle)
#define WaitNamedPipeW gc_gui_shim(WaitNamedPipeW)
#define WriteFile gc_gui_shim(WriteFile)
#define ReadFile gc_gui_shim(ReadFile)
#define GetOverlappedResult gc_gui_shim(GetOverlappedResult)
#define WaitForSingleObject gc_gui_shim(WaitForSingleObject)

#include "main.cpp"
#include "profile_format_scenarios.h"

#undef GetMessageA
#undef Shell_NotifyIconA
#undef ShowWindow
#undef GetMonitorInfoA
#undef SystemParametersInfoA
#undef GetCursorPos
#undef IsWindowVisible
#undef RedrawWindow
#undef UpdateWindow
#undef SetTimer
#undef KillTimer
#undef RegisterHotKey
#undef UnregisterHotKey
#undef SetWinEventHook
#undef FindWindowA
#undef MessageBoxA
#undef MessageBoxW
#undef MessageBeep
#undef GetCommandLineW
#undef CreateMutexA
#undef CreateEventA
#undef CreateEventW
#undef OpenEventA
#undef CreateProcessW
#undef ShellExecuteExW
#undef ShellExecuteA
#undef RegOpenKeyExW
#undef RegOpenKeyExA
#undef RegCreateKeyExW
#undef RegDeleteKeyExW
#undef CoCreateInstance
#undef LoadLibraryA
#undef LoadLibraryW
#undef SHGetKnownFolderPath
#undef SetupDiGetClassDevsW
#undef CM_Register_Notification
#undef OpenSCManagerW
#undef OpenServiceW
#undef CloseServiceHandle
#undef QueryServiceStatusEx
#undef QueryServiceConfigW
#undef CreateServiceW
#undef StartServiceW
#undef ControlService
#undef DeleteService
#undef GetTickCount64
#undef CreateFileW
#undef WaitNamedPipeW
#undef WriteFile
#undef ReadFile
#undef GetOverlappedResult
#undef WaitForSingleObject
#undef WinMain

namespace gui_client {

static void trust_service_process() {
    // The identity check ends at an already authenticated process; the service
    // manager lookups before that need the installed program.
    FILETIME created = {};
    if (!service_process_creation_time(g_link->servicePid, &created)) return;
    AcquireSRWLockExclusive(&g_verifiedServicePipeLock);
    g_verifiedServicePipePid = g_link->servicePid;
    g_verifiedServicePipeCreationTime = created;
    ReleaseSRWLockExclusive(&g_verifiedServicePipeLock);
}

static void size_main_window(HWND hwnd) {
    const SIZE size = main_window_initial_size();
    ::SetWindowPos(hwnd, nullptr, (screen_size().cx - size.cx) / 2, (screen_size().cy - size.cy) / 2,
                   size.cx, size.cy, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Nothing running, nothing queued, no message waiting.
static bool window_idle() {
    if (!g_guiMutationLockReady) return true;
    EnterCriticalSection(&g_guiMutationLock);
    const bool working = g_guiWorkerBusy || g_guiMutationActive || g_guiMutationPending ||
        g_guiFullSyncPending || g_guiTelemetryPending || g_guiProfileTransferPending || g_guiCapturePending;
    LeaveCriticalSection(&g_guiMutationLock);
    return !working;
}

static HWND control(int id) { return GetDlgItem(g_app.hMainWnd, id); }

// How far the middle of a control lies outside the visible part of its parent
// and of the screen.  {0, 0}: a user can point at it.
static bool distance_out_of_view(HWND h, HWND parent, POINT* out) {
    RECT own = {}, area = {}, common = {};
    const RECT screen = screen_area();
    if (!GetWindowRect(h, &own) || !GetClientRect(parent, &area)) return false;
    MapWindowPoints(parent, nullptr, reinterpret_cast<POINT*>(&area), 2);
    if (!IntersectRect(&common, &area, &screen)) return false;
    const LONG x = own.left + (own.right - own.left) / 2, y = own.top + (own.bottom - own.top) / 2;
    out->x = x < common.left ? x - common.left : x >= common.right ? x - common.right + 1 : 0;
    out->y = y < common.top ? y - common.top : y >= common.bottom ? y - common.bottom + 1 : 0;
    return true;
}
// Scrolls like a user: by the scroll bar, only where the window shows one, and
// only while that still brings the control closer.
static bool scroll_to(HWND h, HWND parent) {
    POINT off = {};
    for (int step = 0; step < 400; ++step) {
        if (!distance_out_of_view(h, parent, &off)) return false;
        if (!off.x && !off.y) return true;
        const bool vertical = off.y != 0;
        const LONG before = vertical ? off.y : off.x;
        if (!(GetWindowLongPtrA(parent, GWL_STYLE) & (vertical ? WS_VSCROLL : WS_HSCROLL))) return false;
        SendMessageA(parent, vertical ? WM_VSCROLL : WM_HSCROLL, before > 0 ? SB_LINEDOWN : SB_LINEUP, 0);
        if (!distance_out_of_view(h, parent, &off)) return false;
        const LONG after = vertical ? off.y : off.x;
        if (std::labs(after) >= std::labs(before)) return false;
    }
    return false;
}
// A user can reach it: shown, enabled and, after scrolling, in view.
static bool usable(HWND h) {
    if (!h || !IsWindowEnabled(h) || !(GetWindowLongPtrA(h, GWL_STYLE) & WS_VISIBLE)) {
        char why[96] = {};
        StringCchPrintfA(why, ARRAYSIZE(why), "GUI driver: control %d is missing, disabled or hidden", h ? GetDlgCtrlID(h) : 0);
        not_offered(why);
        return false;
    }
    const HWND parent = GetParent(h);
    if (parent && IsWindowEnabled(parent) && scroll_to(h, parent)) return true;
    RECT own = {}, area = {};
    GetWindowRect(h, &own);
    if (parent) GetWindowRect(parent, &area);
    char why[256] = {};
    StringCchPrintfA(why, ARRAYSIZE(why), "GUI driver: control %d at %ld,%ld-%ld,%ld cannot be reached in window %ld,%ld-%ld,%ld (screen %ldx%ld, %d dpi)",
                 GetDlgCtrlID(h), own.left, own.top, own.right, own.bottom, area.left, area.top, area.right, area.bottom,
                 screen_size().cx, screen_size().cy, g_dpi);
    not_offered(why);
    return false;
}
// What the control itself sends when it is used, with its own number.
static bool notify(HWND child, int code) {
    if (!usable(child)) return false;
    SendMessageA(GetParent(child), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(child), code), (LPARAM)child);
    return true;
}
static bool click(HWND button) { return notify(button, BN_CLICKED); }
static bool choose(HWND combo, int index) {
    return usable(combo) && SendMessageA(combo, CB_SETCURSEL, (WPARAM)index, 0) == index && notify(combo, CBN_SELCHANGE);
}
static bool type_text(HWND edit, const char* text) { return usable(edit) && SetWindowTextA(edit, text); }

static int visible_index(int ci) {
    for (int vi = 0; vi < g_app.numVisible; ++vi) if (g_app.visibleMap[vi] == ci) return vi;
    return -1;
}

static bool pick_combo_value(HWND combo, int wanted, const int* field) {
    const int count = (int)SendMessageA(combo, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < count && *field != wanted; ++i) if (!choose(combo, i)) return false;
    return *field == wanted;
}

static bool edit_fan_curve(const FanCurveConfig& want) {
    if (!click(g_app.hFanCurveBtn)) return false;
    const HWND dialog = g_fanCurveDialog.hwnd;
    if (!dialog) return false;
    FanCurveConfig& now = g_fanCurveDialog.working;
    bool ok = true;
    for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i)
        if ((now.points[i].enabled != 0) != (want.points[i].enabled != 0))
            ok = click(g_fanCurveDialog.enableChecks[i]) && ok;
    // A point may not cross its neighbours, so some need a second try.
    for (int pass = 0; pass < FAN_CURVE_MAX_POINTS; ++pass) {
        for (int i = 0; i < FAN_CURVE_MAX_POINTS; ++i) {
            if (!want.points[i].enabled) continue;
            char text[16];
            StringCchPrintfA(text, ARRAYSIZE(text), "%d", want.points[i].temperatureC);
            ok = type_text(g_fanCurveDialog.tempEdits[i], text) && ok;
            StringCchPrintfA(text, ARRAYSIZE(text), "%d", want.points[i].fanPercent);
            ok = type_text(g_fanCurveDialog.percentEdits[i], text) && ok;
        }
    }
    ok = pick_combo_value(g_fanCurveDialog.intervalCombo, want.pollIntervalMs, &now.pollIntervalMs) &&
         pick_combo_value(g_fanCurveDialog.hysteresisCombo, want.hysteresisC, &now.hysteresisC) && ok;
    if ((now.zeroRpmEnabled != 0) != (want.zeroRpmEnabled != 0)) ok = click(g_fanCurveDialog.zeroRpmCheck) && ok;
    ok = click(GetDlgItem(dialog, FAN_DIALOG_OK_ID)) && ok;
    if (IsWindow(dialog)) {
        click(GetDlgItem(dialog, FAN_DIALOG_CANCEL_ID));
        ok = false;
    }
    return ok;
}

static bool edit_advanced(int which, const char* text) {
    if (!click(g_app.hXbarAdvancedBtn)) return false;
    const HWND dialog = g_xbarDialog.hwnd;
    if (!dialog) return false;
    HWND edit = which == ADVANCED_XBAR ? g_xbarDialog.hOffsetEdit : which == ADVANCED_SYS ? g_xbarDialog.hSysEdit : g_xbarDialog.hVideoEdit;
    const bool ok = type_text(edit, text);
    if (!click(GetDlgItem(dialog, ok ? XBAR_OK_BTN_ID : XBAR_CANCEL_BTN_ID))) return false;
    return ok && !IsWindow(dialog);
}

static bool edit_lock(int ci, int mode) {
    if (mode == LOCK_MODE_NONE) ci = g_app.lockedCi;
    if (ci < 0) return mode == LOCK_MODE_NONE;
    // Another anchor is reached by releasing the one that is set.
    for (int guard = 0; guard < 4 && g_app.lockedCi >= 0 && g_app.lockedCi != ci; ++guard) {
        const int held = visible_index(g_app.lockedCi);
        if (held < 0 || !click(g_app.hLocks[held])) return false;
    }
    const int vi = visible_index(ci);
    if (vi < 0) return false;
    for (int guard = 0; guard < 4; ++guard) {
        const int now = g_app.lockedCi == ci ? (int)g_app.lockMode : (int)LOCK_MODE_NONE;
        if (now == mode) return true;
        if (!click(g_app.hLocks[vi])) return false;
    }
    return false;
}

// Next to the test's own config.ini, never in it.
static bool profile_formats_survive(char* why, size_t size) {
    char path[MAX_PATH] = {};
    StringCchCopyA(path, ARRAYSIZE(path), g_app.configPath);
    char* slash = std::strrchr(path, '\\');
    if (!slash) { StringCchCopyA(why, size, "no configuration path"); return false; }
    slash[1] = 0;
    StringCchCatA(path, ARRAYSIZE(path), "profile-formats.ini");
    const auto save = [&](int slot, DesiredSettings* d, char* err, size_t errSize) {
        return save_profile_to_config(path, slot, d, err, errSize); };
    // As stored: what the editor adds from the live curve is not the file's.
    const auto load = [&](int slot, DesiredSettings* d, char* err, size_t errSize) {
        return load_profile_from_config(path, slot, d, err, errSize, PROFILE_READ_FOR_OWNERSHIP); };
    return profile_formats::round_trips(path, save, load, why, size) == 0;
}

static bool perform() {
    Link& k = *g_link;
    switch (k.command) {
        case CMD_LOOK: return true;
        case CMD_TEXT:
            return type_text(k.a == FIELD_OFFSET ? g_app.hGpuOffsetEdit : k.a == FIELD_EXCLUDE ? g_app.hGpuOffsetExcludeLowEdit :
                             k.a == FIELD_MEMORY ? g_app.hMemOffsetEdit : k.a == FIELD_POWER ? g_app.hPowerLimitEdit : g_app.hFanEdit, k.text);
        case CMD_POINT: {
            const int vi = visible_index(k.a);
            return vi >= 0 && type_text(g_app.hEditsMhz[vi], k.text);
        }
        case CMD_LOCK: return edit_lock(k.a, k.b);
        case CMD_FAN_MODE: return choose(g_app.hFanModeCombo, k.a);
        case CMD_FAN_CURVE: return edit_fan_curve(k.curve);
        case CMD_ADVANCED: return edit_advanced(k.a, k.text);
        case CMD_CLICK: return click(control(k.a));
        case CMD_SLOT: return choose(g_app.hProfileCombo, k.a - 1);
        case CMD_GPU: return choose(g_app.hGpuSelectCombo, k.a);
        case CMD_TIMER: SendMessageA(g_app.hMainWnd, WM_TIMER, (WPARAM)k.a, 0); return true;
        case CMD_FORMATS: return profile_formats_survive(k.note, sizeof(k.note));
        case CMD_QUIT: DestroyWindow(g_app.hMainWnd); return true;
        default: return false;
    }
}

static void perform_command() {
    g_actionPending = true;
    g_link->accepted = perform() ? 1 : 0;
}

static void report() {
    Link& k = *g_link;
    k.ready = gui_service_model_ready(&g_app.guiServiceModel) && g_app.guiDraft.attached;
    k.detached = g_app.guiDraft.detached;
    k.dirty = gui_state_dirty();
    k.busy = !window_idle();
    k.selectedSlot = (LONG)SendMessageA(g_app.hProfileCombo, CB_GETCURSEL, 0, 0) + 1;
    k.editorSlot = g_app.guiEditorBaseSlot;
    k.shownBus = g_app.selectedGpu.valid ? (LONG)g_app.selectedGpu.pciBus : -1;
    WCHAR wide[256] = {};
    GetWindowTextW(g_app.hProfileStatusLabel, wide, ARRAYSIZE(wide));
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, k.status, sizeof(k.status), nullptr, nullptr);
    HWND const fields[5] = {g_app.hGpuOffsetEdit, g_app.hGpuOffsetExcludeLowEdit, g_app.hMemOffsetEdit, g_app.hPowerLimitEdit, g_app.hFanEdit};
    for (int i = 0; i < 5; ++i) {
        k.fields[i][0] = 0;
        if (fields[i]) GetWindowTextA(fields[i], k.fields[i], sizeof(k.fields[i]));
        k.fieldEnabled[i] = fields[i] && IsWindowEnabled(fields[i]);
    }
    std::memset(k.pointShown, 0, sizeof(k.pointShown));
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        char text[24] = {};
        const int ci = g_app.visibleMap[vi];
        if (ci >= 0 && ci < 128 && g_app.hEditsMhz[vi] && GetWindowTextA(g_app.hEditsMhz[vi], text, sizeof(text)))
            k.pointShown[ci] = std::atol(text);
    }
    k.fanModeShown = (LONG)SendMessageA(g_app.hFanModeCombo, CB_GETCURSEL, 0, 0);
    k.fanCurveEnabled = g_app.hFanCurveBtn && IsWindowEnabled(g_app.hFanCurveBtn);
    k.captureError[0] = 0;
    StringCchCopyA(k.serviceError, ARRAYSIZE(k.serviceError), g_app.backgroundServiceError);
    k.shown = DesiredSettings{};
    k.shownValid = capture_gui_desired_settings(&k.shown, true, false, k.captureError, sizeof(k.captureError));
    k.activeValid = g_app.serviceActiveDesiredValid;
    k.active = g_app.serviceActiveDesired;
    k.fanFault = g_app.serviceFanFault;
    get_effective_control_state(&k.control);
    g_actionPending = false;
    ::SetEvent(g_done);
}

// Between two messages, so a value that only stands there for a moment counts too.
static void look_for_foreign_points() {
    if (!g_app.guiDraft.detached || !gui_state_dirty()) return;
    for (int vi = 0; vi < g_app.numVisible; ++vi) {
        const int ci = g_app.visibleMap[vi];
        char text[24] = {};
        if (ci < 0 || ci >= VF_NUM_POINTS || !g_app.hEditsMhz[vi] || !g_app.guiDraft.curveText[ci][0]) continue;
        GetWindowTextA(g_app.hEditsMhz[vi], text, sizeof(text));
        if (!std::strcmp(text, g_app.guiDraft.curveText[ci]) &&
            (unsigned)std::atol(text) != displayed_curve_mhz(g_app.curve[ci].freq_kHz)) ++g_link->foreignPoints;
    }
}

// The production message loops block here.  A command runs between messages,
// and its report waits until the window has nothing left to do.
static BOOL sim_GetMessageA(MSG* msg, HWND hwnd, UINT first, UINT last) {
    for (;;) {
        look_for_foreign_points();
        BoxSearch box = {};
        ::EnumThreadWindows(::GetCurrentThreadId(), find_box, reinterpret_cast<LPARAM>(&box));
        if (box.hwnd && IsWindowVisible(box.hwnd)) {
            const GcMessageBoxState* state = reinterpret_cast<GcMessageBoxState*>(::GetWindowLongPtrA(box.hwnd, GWLP_USERDATA));
            if (state && !state->done) {
                StringCchCopyA(g_link->box, ARRAYSIZE(g_link->box), state->text);
                ++g_link->boxes;
                int button = 0;
                if (g_link->answerNo)
                    for (int i = 0; i < state->buttons.count; ++i) if (state->buttons.id[i] == state->buttons.escapeId) button = i;
                ::SendMessageA(box.hwnd, WM_COMMAND, MAKEWPARAM(GC_MESSAGE_BOX_FIRST_BUTTON_ID + button, BN_CLICKED), 0);
                std::memset(msg, 0, sizeof(*msg));
                return TRUE;  // a null message lets the box's loop see its result
            }
        }
        // Busy is read before the queue: the worker posts its result first.
        const bool idle = window_idle();
        if (::PeekMessageA(msg, hwnd, first, last, PM_REMOVE)) {
            if (msg->message == WM_PAINT && ::ValidateRect(msg->hwnd, nullptr)) continue;
            return msg->message != WM_QUIT;
        }
        if (g_actionPending) {
            if (idle || !g_link->waitForIdle) { report(); continue; }
        }
        HANDLE wait[1] = {g_command};
        const DWORD r = ::MsgWaitForMultipleObjectsEx(g_actionPending ? 0u : 1u, wait, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (!g_actionPending && r == WAIT_OBJECT_0) perform_command();
    }
}

}  // namespace gui_client

int main(int argc, char** argv) {
    if (argc != 2) {
        std::puts("windows_gui_client_process: started by windows_gui_session_sim_fixture");
        return 0;
    }
    char name[96];
    std::snprintf(name, sizeof(name), "%s-link", argv[1]);
    HANDLE mapping = ::OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!mapping) return 10;
    gui_client::g_link = static_cast<win_gui_link::Link*>(::MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    std::snprintf(name, sizeof(name), "%s-command", argv[1]);
    gui_client::g_command = ::OpenEventA(SYNCHRONIZE, FALSE, name);
    std::snprintf(name, sizeof(name), "%s-done", argv[1]);
    gui_client::g_done = ::OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    std::snprintf(name, sizeof(name), "%s-held", argv[1]);
    gui_client::g_held = ::OpenEventA(EVENT_MODIFY_STATE, FALSE, name);
    std::snprintf(name, sizeof(name), "%s-release", argv[1]);
    gui_client::g_release = ::OpenEventA(SYNCHRONIZE, FALSE, name);
    if (!gui_client::g_link || !gui_client::g_command || !gui_client::g_done ||
        !gui_client::g_held || !gui_client::g_release) return 11;
    char screen[32] = {};
    int width = 0, height = 0;
    if (::GetEnvironmentVariableA("GC_GUI_SCREEN", screen, sizeof(screen)) &&
        std::sscanf(screen, "%dx%d", &width, &height) == 2 && width > 0 && height > 0)
        gui_client::g_screen = {width, height};
    // The test is the parent; without it this process has no purpose.
    gui_client::g_actionPending = true;  // the first report follows startup
    return gc_gui_WinMain(::GetModuleHandleW(nullptr), nullptr, nullptr, SW_SHOWNOACTIVATE);
}

#endif  // _WIN32
