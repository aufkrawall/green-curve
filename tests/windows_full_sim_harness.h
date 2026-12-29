// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Integrated Windows service headless simulation harness: compiles and executes
// the REAL GREEN_CURVE_SERVICE_BINARY (source/main.cpp and all included service,
// GPU backend, fan runtime, zero-RPM, lifecycle, ownership handback, session
// note, driver recovery, pipe dispatch, and file-command shards) against
// VirtualOsWorld + virtualized HKLM registry + virtualized multi-user sessions
// + deterministic virtual clock + LockOrderOracle.

#ifndef GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_HARNESS_H
#define GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_HARNESS_H

#if defined(_WIN32)

#include "windows_full_sim_win32_shim.h"
#include "app_shared.h"
#include "service_private_lock_win32.h"

namespace win_sim_rt {
inline bool sim_enter_config_storage_lock_for_account(
    HANDLE accountToken, HANDLE cancelEvent, ConfigAccountLock* lock,
    char* err, size_t errSize, ConfigLockWaiter* busyOut = nullptr) {
    if (is_sim_token(accountToken)) {
        if (lock) std::memset(lock, 0, sizeof(*lock));
        return true;
    }
    return ::enter_config_storage_lock_for_account(
        accountToken, cancelEvent, lock, err, errSize, busyOut);
}

inline ServicePrivateLockStatus sim_service_private_lock_acquire(
    ServicePrivateLockNamespace*, const wchar_t*, DWORD,
    HANDLE* mutexOut, ServicePrivateLockDiag* diagOut) {
    if (diagOut) std::memset(diagOut, 0, sizeof(*diagOut));
    HANDLE m = ::CreateMutexA(nullptr, TRUE, nullptr);
    if (!m) return SERVICE_PRIVATE_LOCK_CREATE_FAILED;
    if (mutexOut) *mutexOut = m;
    return SERVICE_PRIVATE_LOCK_ACQUIRED;
}

inline void sim_service_private_lock_release(HANDLE mutex) {
    if (!mutex) return;
    ::ReleaseMutex(mutex);
    ::CloseHandle(mutex);
}
}  // namespace win_sim_rt

// Prevent module_version_win32.h from dereferencing virtual sentinel HMODULEs.
#define GREEN_CURVE_MODULE_VERSION_WIN32_H
static inline bool gc_module_mapped_version(HMODULE module, DWORD* outMs, DWORD* outLs) {
    return win_sim_rt::sim_module_mapped_version(module, outMs, outLs);
}

// Compile the REAL Windows service binary with OS-boundary shims active.
#ifndef GREEN_CURVE_SERVICE_BINARY
#define GREEN_CURVE_SERVICE_BINARY 1
#endif
#define WinMain gc_sim_unused_WinMain
#define GetTickCount64 win_sim_rt::sim_GetTickCount64
#define Sleep win_sim_rt::sim_Sleep
#define LoadLibraryA win_sim_rt::sim_LoadLibraryA
#define LoadLibraryW win_sim_rt::sim_LoadLibraryW
#define FreeLibrary win_sim_rt::sim_FreeLibrary
#define GetProcAddress win_sim_rt::sim_GetProcAddress
#define GetFileAttributesW win_sim_rt::sim_GetFileAttributesW
#define GetFileVersionInfoSizeW win_sim_rt::sim_GetFileVersionInfoSizeW
#define GetFileVersionInfoW win_sim_rt::sim_GetFileVersionInfoW
#define VerQueryValueW win_sim_rt::sim_VerQueryValueW
#define RegCreateKeyExW win_sim_rt::sim_RegCreateKeyExW
#define RegOpenKeyExW win_sim_rt::sim_RegOpenKeyExW
#define RegQueryInfoKeyW win_sim_rt::sim_RegQueryInfoKeyW
#define RegSetValueExW win_sim_rt::sim_RegSetValueExW
#define RegQueryValueExW win_sim_rt::sim_RegQueryValueExW
#define RegDeleteValueW win_sim_rt::sim_RegDeleteValueW
#define RegCloseKey win_sim_rt::sim_RegCloseKey
#define RegFlushKey win_sim_rt::sim_RegFlushKey
#define WTSGetActiveConsoleSessionId win_sim_rt::sim_WTSGetActiveConsoleSessionId
#define WTSEnumerateSessionsA win_sim_rt::sim_WTSEnumerateSessionsA
#define WTSFreeMemory win_sim_rt::sim_WTSFreeMemory
#define WTSQueryUserToken win_sim_rt::sim_WTSQueryUserToken
#define GetTokenInformation win_sim_rt::sim_GetTokenInformation
#define LookupAccountSidW win_sim_rt::sim_LookupAccountSidW
#define SHGetKnownFolderPath win_sim_rt::sim_SHGetKnownFolderPath
#define GetUserProfileDirectoryW win_sim_rt::sim_GetUserProfileDirectoryW
#define ImpersonateLoggedOnUser win_sim_rt::sim_ImpersonateLoggedOnUser
#define RevertToSelf win_sim_rt::sim_RevertToSelf
#define ImpersonateNamedPipeClient win_sim_rt::sim_ImpersonateNamedPipeClient
#define CreateNamedPipeW win_sim_rt::sim_CreateNamedPipeW
#define ConnectNamedPipe win_sim_rt::sim_ConnectNamedPipe
#define DuplicateTokenEx win_sim_rt::sim_DuplicateTokenEx
#define OpenThreadToken win_sim_rt::sim_OpenThreadToken
#define SetThreadToken win_sim_rt::sim_SetThreadToken
#define CloseHandle win_sim_rt::sim_CloseHandle
#define CreateThread win_sim_rt::sim_CreateThread
#define EnterCriticalSection win_sim_rt::sim_EnterCriticalSection
#define LeaveCriticalSection win_sim_rt::sim_LeaveCriticalSection
#define WaitForSingleObject win_sim_rt::sim_WaitForSingleObject
#define ReleaseMutex win_sim_rt::sim_ReleaseMutex
#define SetServiceStatus win_sim_rt::sim_SetServiceStatus
#define CreateFileW win_sim_rt::sim_CreateFileW
#define MoveFileExW win_sim_rt::sim_MoveFileExW
#define DeleteFileW win_sim_rt::sim_DeleteFileW
#define enter_config_storage_lock_for_account win_sim_rt::sim_enter_config_storage_lock_for_account
#define service_private_lock_acquire win_sim_rt::sim_service_private_lock_acquire
#define service_private_lock_release win_sim_rt::sim_service_private_lock_release

#include "main.cpp"

#undef service_private_lock_release
#undef service_private_lock_acquire
#undef enter_config_storage_lock_for_account
#undef DeleteFileW
#undef MoveFileExW
#undef CreateFileW
#undef SetServiceStatus
#undef ReleaseMutex
#undef WaitForSingleObject
#undef LeaveCriticalSection
#undef EnterCriticalSection
#undef CreateThread
#undef CloseHandle
#undef SetThreadToken
#undef OpenThreadToken
#undef DuplicateTokenEx
#undef ConnectNamedPipe
#undef CreateNamedPipeW
#undef ImpersonateNamedPipeClient
#undef RevertToSelf
#undef ImpersonateLoggedOnUser
#undef GetUserProfileDirectoryW
#undef SHGetKnownFolderPath
#undef LookupAccountSidW
#undef GetTokenInformation
#undef WTSQueryUserToken
#undef WTSFreeMemory
#undef WTSEnumerateSessionsA
#undef WTSGetActiveConsoleSessionId
#undef RegFlushKey
#undef RegCloseKey
#undef RegDeleteValueW
#undef RegQueryValueExW
#undef RegSetValueExW
#undef RegQueryInfoKeyW
#undef RegOpenKeyExW
#undef RegCreateKeyExW
#undef VerQueryValueW
#undef GetFileVersionInfoW
#undef GetFileVersionInfoSizeW
#undef GetFileAttributesW
#undef GetProcAddress
#undef FreeLibrary
#undef LoadLibraryW
#undef LoadLibraryA
#undef Sleep
#undef GetTickCount64
#undef WinMain

namespace win_sim {

inline bool write_ascii_file(const char* path, const char* content) {
    char err[256] = {};
    if (!ensure_parent_directory_for_file(path, err, sizeof(err))) return false;
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const size_t n = std::strlen(content);
    const bool ok = std::fwrite(content, 1, n, f) == n;
    std::fclose(f);
    return ok;
}

struct SimServiceHost {
    gc_sim::VirtualOsWorld world{};
    bool locksInitialized = false;
    bool serviceStarted = false;
    gc_u64 nextOpId = 1000;
    gc_u64 expectedControlRevision = 0;  // 0: not an editor
    gc_u32 answeredFanFault = 0;         // 0: the current one, as a client that just read it
    unsigned long long nextFanPulseDueMs = 0;

    // Session slot indices registered by default.
    static constexpr int kSlotAdminA = 0;  // Session 1, Console, Admin, High IL
    static constexpr int kSlotStdB   = 1;  // Session 1 (or swapped), Standard, Medium IL
    static constexpr int kSlotStdC   = 2;  // Session 2 (inactive RDP), Standard, Medium IL

    void init_once() {
        if (locksInitialized) return;
        InitializeCriticalSection(&g_debugLogLock);
        init_app_locks();
        win_sim_rt::rt().trackedAppLock = &g_appLock;
        win_sim_rt::rt().trackedRuntimeLockPtr = &g_serviceRuntimeLock;
        win_sim_rt::rt().fanThreadProcAddr = service_fan_runtime_thread_proc;
        win_sim_rt::rt().fanStopEventPtr = &g_serviceFanStopEvent;
        world.faultScheduler.externalWatchdogDepthPtr = &g_serviceHardwareWorkDepth;
        world.faultScheduler.externalPhasePtr = g_lastApplyPhase;
        locksInitialized = true;
    }

    void reset_in_process_globals() {
        if (g_serviceFanThread) {
            if (g_serviceFanStopEvent) SetEvent(g_serviceFanStopEvent);
            if (g_serviceRuntimeLock) {
                lock_service_runtime();
                stop_service_fan_runtime_thread();
                unlock_service_runtime();
            }
        }
        close_nvml();
        close_nvapi();
        win_sim_rt::rt().reset_process_mappings();

        g_app = AppData{};
        g_app.isServiceProcess = true;
        g_debug_logging = false;
        g_debug_log_verbose = false;
        g_nvmlVhCrashed = 0;
        g_nvmlCrashTickMs = 0;
        g_nvmlCrashCount = 0;
        g_serviceRestartRequested = 0;
        g_serviceRestartPreparing = 0;
        g_serviceExternalStopRequested = 0;
        g_serviceClientRequestsReady = 0;
        g_serviceReapplyInProgress = 0;
        g_serviceRuntimeLockPoisoned = 0;
        g_serviceRuntimePoisonCorroborated = 0;
        g_serviceExplicitSupersessionEpoch = 0;
        g_serviceHasActiveDesired = false;
        g_serviceActiveDesired = DesiredSettings{};
        g_serviceActiveDesiredGpu = GpuAdapterInfo{};
        g_serviceActiveProfileSource = SERVICE_PROFILE_SOURCE_NONE;
        g_serviceActiveProfileSlot = 0;
        g_serviceControlState = ControlState{};
        g_serviceControlStateValid = false;
        g_serviceControlledRecoveryValidated = false;
        g_serviceControlledRecoveryDesired = DesiredSettings{};
        g_serviceControlledRecoveryTargetGpu = GpuAdapterInfo{};
        g_serviceControlledRecoveryProfileSource = SERVICE_PROFILE_SOURCE_NONE;
        g_serviceControlledRecoveryProfileSlot = 0;
        g_serviceLastLifecycleTrigger = SERVICE_LIFECYCLE_TRIGGER_NONE;
        g_serviceLastLifecycleResult = SERVICE_LIFECYCLE_RESULT_NONE;
        g_serviceUserPathsResolved = false;
        g_serviceUserPathsSessionId = (DWORD)-1;
        g_serviceUserPathsSid[0] = 0;
        g_serviceUserProfileDir[0] = 0;
        g_userDataDir[0] = 0;
        g_cliLogPath[0] = 0;
        g_debugLogPath[0] = 0;
        g_jsonPath[0] = 0;
        g_errorLogPath[0] = 0;
        g_serviceRuntimeLastPulseLogTickMs = 0;
        g_serviceTelemetryLastHardwarePollTickMs = 0;
        g_serviceTelemetryLastPollSource[0] = 0;
        g_serviceAutoRestoreCachedLockoutReason = SERVICE_AUTO_RESTORE_LOCKOUT_NONE;
        g_serviceOcProofInvalidated = 0;
        InitOnceInitialize(&g_serviceBootSessionOnce);
        g_serviceBootSessionIdentity = ServiceBootIdentity{};
        g_serviceOwnershipMarkerCommitted = 0;
        g_serviceOwnershipMarkerTarget = GpuAdapterInfo{};
        g_serviceOwnershipGraphicsSurfaces = 0;
        g_serviceHandbackPendingScope = OWNERSHIP_HANDBACK_SCOPE_NONE;
        g_serviceHandbackMarker = ServiceOwnershipMarker{};
        g_serviceHandbackPending = 0;
        g_serviceHandbackRunning = false;
        g_serviceSessionSuspended = 0;
        g_serviceSessionShuttingDown = 0;
        g_serviceSessionNoteRetryPending = 0;
        g_serviceSessionNoteDiskState = SERVICE_SESSION_NOTE_DISK_ABSENT;
        g_serviceSessionNoteLogged = SERVICE_SESSION_NOTE_DISK_ABSENT;
        g_serviceStandbyFanStash = ServiceStandbyFanStash{};
        if (g_serviceLifecycleThread) {
            CloseHandle(g_serviceLifecycleThread);
            g_serviceLifecycleThread = nullptr;
        }
        if (g_serviceLifecycleWakeEvent) {
            CloseHandle(g_serviceLifecycleWakeEvent);
            g_serviceLifecycleWakeEvent = nullptr;
        }
        if (g_serviceLifecycleReadyEvent) {
            CloseHandle(g_serviceLifecycleReadyEvent);
            g_serviceLifecycleReadyEvent = nullptr;
        }
        g_serviceLifecycleState = ServiceLifecycleState{};
        g_serviceLifecycleInbox = ServiceLifecycleInbox{};
        g_serviceLogoffEventGeneration = 0;
        g_serviceLastLogoffSessionId = -1;
        g_serviceSelectedGpuEventGeneration = 0;
        g_serviceSelectedGpuRemoved = 0;
        g_serviceOperationTracker = ServiceOperationTracker{};
        g_serviceOperationTrackerLoaded = false;
        g_serviceFanFault = ServiceFanFault{};
        g_serviceFanFaultSerial = 0;
        g_serviceUnverifiedDomains = 0;
        g_sharedBankContentTrusted = 1;
        s_vfTailFloorLoadedFrom[0] = 0;
        gc_pipe_dispatch::service_admission_table().reset(world.monotonicMs);
        g_pipeTransportLeases = ServicePipeTransportLeases{};
        serviceStarted = false;
        nextFanPulseDueMs = 0;
    }

    // Complete clean reset: new virtual world, new virtual registry, new sandbox disk.
    void reset_all() {
        init_once();
        reset_in_process_globals();
        world.reset();
        world.faultScheduler.externalWatchdogDepthPtr = &g_serviceHardwareWorkDepth;
        world.faultScheduler.externalPhasePtr = g_lastApplyPhase;
        gc_sim::active_world() = &world;
        win_sim_rt::rt().reg.reset_all();
        win_sim_rt::rt().scmStartReason = SERVICE_START_REASON_AUTO;
        win_sim_rt::init_sandbox_dir();
        register_default_sessions();
        nextOpId = 1000;
    }

    void register_default_sessions() {
        auto& r = win_sim_rt::rt();
        for (int i = 0; i < win_sim_rt::SimRuntimeState::kMaxSessions; ++i)
            r.sessions[i] = win_sim_rt::VirtualSession{};
        r.activeConsoleSessionId = 1;
        r.register_session(kSlotAdminA, 1, "AdminA",
                           "S-1-5-21-1000-2000-3000-1001", true,
                           SECURITY_MANDATORY_HIGH_RID, 0x100001ull);
        r.register_session(kSlotStdB, 3, "StdB",
                           "S-1-5-21-1000-2000-3000-1002", false,
                           SECURITY_MANDATORY_MEDIUM_RID, 0x200002ull);
        r.register_session(kSlotStdC, 2, "StdC",
                           "S-1-5-21-1000-2000-3000-1003", false,
                           SECURITY_MANDATORY_MEDIUM_RID, 0x300003ull);
    }

    // Boot a simulated service instance (matching service_main startup order).
    bool start_service(bool controlledRecovery = false,
                       const wchar_t* nonceArg = nullptr,
                       DWORD scmStartReason = SERVICE_START_REASON_AUTO) {
        init_once();
        gc_sim::active_world() = &world;
        g_app.isServiceProcess = true;
        g_serviceStatusHandle = win_sim_rt::sim_status_handle();
        win_sim_rt::rt().scmStartReason = scmStartReason;
        if (!ensure_service_runtime_lock()) return false;
        if (!g_serviceStopEvent) g_serviceStopEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        if (!g_serviceMainWakeEvent) g_serviceMainWakeEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!g_serviceFanStopEvent) g_serviceFanStopEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        if (!g_serviceLifecycleWakeEvent) g_serviceLifecycleWakeEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (!g_serviceLifecycleReadyEvent) g_serviceLifecycleReadyEvent = CreateEventA(nullptr, TRUE, TRUE, nullptr);
        if (!g_serviceLifecycleThread) g_serviceLifecycleThread = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        ResetEvent(g_serviceStopEvent);
        ResetEvent(g_serviceFanStopEvent);
        ResetEvent(g_serviceLifecycleThread);
        if (!service_initialize_state_identity()) return false;
        service_prepare_config_lock();

        if (controlledRecovery && nonceArg && nonceArg[0]) {
            wchar_t arg0[] = L"greencurve-service.exe";
            wchar_t arg1[] = L"--controlled-recovery";
            wchar_t arg2[128] = {};
            StringCchCopyW(arg2, ARRAYSIZE(arg2), nonceArg);
            LPWSTR argv[3] = { arg0, arg1, arg2 };
            service_prepare_controlled_recovery_startup(3, argv);
        } else {
            wchar_t arg0[] = L"greencurve-service.exe";
            LPWSTR argv[1] = { arg0 };
            service_prepare_controlled_recovery_startup(1, argv);
        }

        service_ownership_handback_prepare_at_startup(g_serviceControlledRecoveryValidated);
        if (g_serviceControlledRecoveryValidated) {
            service_arm_validated_controlled_recovery();
        }

        // Open client dispatch gate once startup prerequisites are armed.
        InterlockedExchange(&g_serviceClientRequestsReady, 1);

        // Initialize hardware if driver is installed and run startup handback if pending.
        char detail[256] = {};
        lock_service_runtime();
        const bool hwOk = hardware_initialize(detail, sizeof(detail));
        if (hwOk && InterlockedExchangeAdd(&g_serviceHandbackPending, 0) != 0) {
            char hbDetail[256] = {};
            bool hbWriteAttempted = false;
            service_ownership_handback_run_locked("sim startup handback",
                                                  hbDetail, sizeof(hbDetail),
                                                  &hbWriteAttempted);
        }
        unlock_service_runtime();

        serviceStarted = true;
        nextFanPulseDueMs = world.monotonicMs;
        return hwOk;
    }

    // Simulate a clean service stop OR an abrupt process crash (SIGKILL / power loss),
    // followed by starting a brand-new service process instance.
    bool restart_service_process(bool cleanStop, bool controlledRecovery = false,
                                 const wchar_t* nonceArg = nullptr,
                                 DWORD scmStartReason = SERVICE_START_REASON_AUTO) {
        if (cleanStop) {
            // Orderly SCM stop: stop fan worker and reset hardware to stock if owned.
            lock_service_runtime();
            stop_service_fan_runtime_thread();
            if (g_serviceHasActiveDesired) {
                char msg[256] = {};
                service_reset_all(msg, sizeof(msg));
            }
            unlock_service_runtime();
        }
        // Reset ALL in-process RAM globals (preserving disk sandbox + virtual registry!).
        reset_in_process_globals();
        return start_service(controlledRecovery, nonceArg, scmStartReason);
    }

    // Reboot machine: clears volatile HKLM BootSession keys, resets GPU hardware to
    // stock at bootTempC, resets in-process globals, and starts fresh service process.
    bool reboot_machine(int bootTempC = 35, int ambientC = 25, bool cleanShutdown = false) {
        if (cleanShutdown) {
            service_control_handler_ex(SERVICE_CONTROL_SHUTDOWN, 0, nullptr, nullptr);
            service_session_note_sync("sim clean shutdown");
        }
        reset_in_process_globals();
        world.reboot(bootTempC, ambientC);
        win_sim_rt::rt().reg.clear_volatile_keys();
        return start_service(false, nullptr, SERVICE_START_REASON_AUTO);
    }

    // Advance virtual time deterministically, running real service_runtime_pulse()
    // at every fan poll boundary while stepping thermal physics continuously.
    void step_time(unsigned long long durationMs) {
        const unsigned long long endMs = world.monotonicMs + durationMs;
        while (world.monotonicMs < endMs) {
            EnterCriticalSection(&g_appLock);
            const bool curveActive = g_app.fanCurveRuntimeActive;
            const bool fixedActive = g_app.fanFixedRuntimeActive;
            unsigned long long pollMs = FAN_FIXED_RUNTIME_INTERVAL_MS;
            if (curveActive) {
                pollMs = (unsigned long long)g_app.activeFanCurve.pollIntervalMs;
                if (pollMs < 250ull) pollMs = 250ull;
            }
            LeaveCriticalSection(&g_appLock);

            if (!curveActive && !fixedActive) {
                world.advance_time(endMs - world.monotonicMs);
                nextFanPulseDueMs = world.monotonicMs;
                break;
            }
            if (nextFanPulseDueMs < world.monotonicMs) nextFanPulseDueMs = world.monotonicMs;
            if (nextFanPulseDueMs > endMs) {
                world.advance_time(endMs - world.monotonicMs);
                break;
            }
            if (nextFanPulseDueMs > world.monotonicMs) {
                world.advance_time(nextFanPulseDueMs - world.monotonicMs);
            }
            lock_service_runtime();
            service_runtime_pulse();
            unlock_service_runtime();
            nextFanPulseDueMs = world.monotonicMs + pollMs;
        }
    }

    // Populate an authenticated ServiceClientIdentity from one of our virtual sessions.
    void fill_caller_from_slot(ServiceClientIdentity& id, int slot, DWORD pid,
                               DWORD overrideIntegrityRid = 0,
                               bool overrideAdmin = false,
                               bool useOverrideAdmin = false) const {
        id.reset();
        const auto& s = win_sim_rt::rt().sessions[slot];
        StringCchCopyA(id.user, ARRAYSIZE(id.user), s.userName);
        id.sessionId = s.sessionId;
        id.pid = pid;
        id.isAdmin = useOverrideAdmin ? overrideAdmin : s.isAdmin;
        id.integrityRid = overrideIntegrityRid ? overrideIntegrityRid : s.integrityRid;
        id.lifecycle.valid = true;
        id.lifecycle.sessionId = s.sessionId;
        id.lifecycle.authenticationId = s.authLuid;
        StringCchCopyA(id.lifecycle.sid, ARRAYSIZE(id.lifecycle.sid), s.sidText);
        id.token = reinterpret_cast<HANDLE>(win_sim_rt::kSimTokenBaseVal + (uintptr_t)slot);
        id.throttleKey.fill(s.sessionId, s.authLuid, s.sidText);
    }

    ServiceResponse exec_request(ServiceRequest& req, ServiceClientIdentity& caller) {
        ServiceResponse resp{};
        service_execute_checked_request(&req, &caller, &resp);
        return resp;
    }

    ServiceResponse get_snapshot(int callerSlot = kSlotAdminA, const GpuAdapterInfo* target = nullptr) {
        ServiceClientIdentity caller{};
        fill_caller_from_slot(caller, callerSlot, 4001);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_GET_SNAPSHOT;
        req.flags = service_request_flags_for_command(SERVICE_CMD_GET_SNAPSHOT, true);
        req.callerPid = caller.pid;
        if (target && target->valid) req.targetGpu = *target;
        return exec_request(req, caller);
    }

    ServiceResponse apply(const DesiredSettings& desired,
                          int callerSlot = kSlotAdminA,
                          const GpuAdapterInfo* target = nullptr,
                          gc_u32 origin = SERVICE_APPLY_ORIGIN_GUI,
                          bool resetOc = false,
                          gc_u32 extraFlags = 0) {
        ServiceResponse snap = get_snapshot(callerSlot, nullptr);
        ServiceClientIdentity caller{};
        fill_caller_from_slot(caller, callerSlot, 4002);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_APPLY;
        req.flags = service_request_flags_for_command(SERVICE_CMD_APPLY, true) | extraFlags;
        if (extraFlags & SERVICE_REQUEST_FLAG_SHARED_SLOT) {
            req.profileSource = SERVICE_PROFILE_SOURCE_SHARED_SLOT;
            req.profileSlot = (extraFlags >> SERVICE_REQUEST_SHARED_SLOT_SHIFT) &
                              SERVICE_REQUEST_SHARED_SLOT_MASK;
        }
        req.callerPid = caller.pid;
        req.applyOrigin = origin;
        req.operationId = ++nextOpId;
        req.resetOcBeforeApply = resetOc ? 1 : 0;
        req.desired = desired;
        req.desired.resetOcBeforeApply = resetOc ? 1 : 0;
        req.targetGpu = (target && target->valid) ? *target : g_app.selectedGpu;
        req.expectedServiceInstanceId = snap.state.serviceInstanceId;
        req.expectedGpuGeneration = snap.state.gpuGeneration;
        req.expectedTopologySignature = snap.state.topologySignature;
        req.expectedControlRevision = expectedControlRevision;
        if (extraFlags & SERVICE_REQUEST_FLAG_FAN_RECOVERY)
            req.expectedFanFaultSerial = answeredFanFault ? answeredFanFault : fan_recovery_shown_serial(snap.snapshot.fanFault);
        ServiceResponse resp = exec_request(req, caller);
        if (resp.status == SERVICE_STATUS_OK) nextFanPulseDueMs = world.monotonicMs;
        return resp;
    }

    ServiceResponse reset_gpu(int callerSlot = kSlotAdminA, const GpuAdapterInfo* target = nullptr) {
        ServiceResponse snap = get_snapshot(callerSlot, nullptr);
        ServiceClientIdentity caller{};
        fill_caller_from_slot(caller, callerSlot, 4003);
        ServiceRequest req{};
        req.magic = SERVICE_PROTOCOL_MAGIC;
        req.version = SERVICE_PROTOCOL_VERSION;
        req.command = SERVICE_CMD_RESET;
        req.flags = service_request_flags_for_command(SERVICE_CMD_RESET, true);
        req.callerPid = caller.pid;
        req.operationId = ++nextOpId;
        req.targetGpu = (target && target->valid) ? *target : g_app.selectedGpu;
        req.expectedServiceInstanceId = snap.state.serviceInstanceId;
        req.expectedGpuGeneration = snap.state.gpuGeneration;
        req.expectedTopologySignature = snap.state.topologySignature;
        return exec_request(req, caller);
    }

    // Synchronously drain the real lifecycle inbox and run pending lifecycle actions.
    void drain_lifecycle() {
        ServiceLifecycleInbox inbox = {};
        EnterCriticalSection(&g_appLock);
        inbox = g_serviceLifecycleInbox;
        memset(&g_serviceLifecycleInbox, 0, sizeof(g_serviceLifecycleInbox));
        LeaveCriticalSection(&g_appLock);
        if (inbox.suspendDiagnosticPending || inbox.resumeDiagnosticPending) {
            service_session_note_sync(inbox.resumeDiagnosticPending ? "resume" : "suspend");
        }
        if (inbox.logoffPending &&
            (!inbox.sessionEventPending ||
             inbox.sessionEventType != WTS_SESSION_LOGOFF ||
             inbox.sessionEventSessionId != inbox.logoffSessionId)) {
            ServiceLifecycleIdentity id = {};
            service_logoff_identity_from_cached_state(inbox.logoffSessionId, &id);
            service_lifecycle_worker_reduce_logoff(&id, inbox.logoffSessionId);
        }
        if (inbox.logonSessionEventPending &&
            (!inbox.sessionEventPending ||
             inbox.sessionEventType != WTS_SESSION_LOGON ||
             inbox.sessionEventSessionId != inbox.logonSessionEventSessionId)) {
            service_handle_session_change(WTS_SESSION_LOGON, inbox.logonSessionEventSessionId);
        }
        if (inbox.sessionEventPending) {
            service_handle_session_change(inbox.sessionEventType, inbox.sessionEventSessionId);
        }
        if (inbox.taskHandoffPending) {
            service_lifecycle_worker_queue_logon(&inbox.taskHandoffIdentity,
                SERVICE_LIFECYCLE_TRIGGER_TASK_HANDOFF, "authenticated scheduled-task handoff");
        }
        for (int pass = 0; pass < 4; ++pass) {
            ResetEvent(g_serviceLifecycleWakeEvent);
            service_lifecycle_attempt_ownership_handback();
            service_lifecycle_attempt_logon();
            service_lifecycle_attempt_standby_restore();
            service_lifecycle_attempt_driver_restore();
            if (WaitForSingleObject(g_serviceLifecycleWakeEvent, 0) != WAIT_OBJECT_0) break;
        }
        if (!service_has_pending_logon_apply()) {
            service_lifecycle_close_config_watches();
        }
        nextFanPulseDueMs = world.monotonicMs;
    }

    void suspend_and_resume(unsigned long long sleepMs, int wakeTempC = 32,
                            bool hardwareResetsToStock = true) {
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMSUSPEND, nullptr, nullptr);
        world.suspend_for(sleepMs, wakeTempC, hardwareResetsToStock);
        service_control_handler_ex(SERVICE_CONTROL_POWEREVENT, PBT_APMRESUMEAUTOMATIC, nullptr, nullptr);
        drain_lifecycle();
    }

    bool verify_oracles(unsigned int gpuIdx, int maxSafeTempC, const char* ctx,
                        gc_sim::SimViolation& v) {
        if (!gc_sim::oracle_check_lock_order(world.lockOracle, ctx, v)) return false;
        ServiceResponse snap = get_snapshot();
        gc_sim::ThermalOraclePolicy tp{};
        tp.maxSafeTempC = maxSafeTempC;
        tp.requireFaultOnAllDead = true;
        tp.faultPublished = (snap.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE);
        if (!gc_sim::oracle_check_thermal_safety_ex(world.gpus[gpuIdx], tp, ctx, v))
            return false;
        // Sensor plausibility oracle integrated directly into verification (Finding N).
        // Skip only when sensor is intentionally injected frozen for a dedicated
        // negative test (caller checks sensor oracle explicitly there).
        if (!world.gpus[gpuIdx].sensorFrozen && world.gpus[gpuIdx].profile.fanCount > 0) {
            const int maxDriftC = world.gpus[gpuIdx].sensorLagTauMs > 0 ? 35 : 8;
            if (!gc_sim::oracle_check_sensor_plausibility(
                    world.gpus[gpuIdx], world.gpus[gpuIdx].reported_sensor_temp_c(),
                    maxDriftC, ctx, v)) {
                return false;
            }
        }
        if (!gc_sim::oracle_check_no_overdrive(world.gpus[gpuIdx], ctx, v)) return false;
        EnterCriticalSection(&g_appLock);
        const bool curveActive = g_app.fanCurveRuntimeActive;
        const bool fixedActive = g_app.fanFixedRuntimeActive;
        const GpuAdapterInfo selInfo = g_app.selectedGpu;
        const bool hasActive = g_serviceHasActiveDesired;
        const DesiredSettings active = g_serviceActiveDesired;
        LeaveCriticalSection(&g_appLock);
        const bool isSelectedPhysical = selInfo.valid
            ? (world.gpus[gpuIdx].profile.pciBus == selInfo.pciBus &&
               world.gpus[gpuIdx].profile.deviceId == selInfo.deviceId)
            : (gpuIdx == g_app.selectedGpuIndex);
        const bool runtimeActive = curveActive || fixedActive;
        const bool emergencyOwnershipValid =
            hasActive && active.hasFan && active.fanMode == FAN_MODE_FIXED &&
            snap.snapshot.fanFault.kind != SERVICE_FAN_FAULT_NONE &&
            snap.snapshot.fanFault.handback != SERVICE_FAN_HANDBACK_DRIVER_AUTO &&
            snap.snapshot.activeFanMode != FAN_MODE_AUTO;
        if (isSelectedPhysical) {
            if (!gc_sim::oracle_check_no_orphaned_manual_fan_ex(
                    world.gpus[gpuIdx], runtimeActive, emergencyOwnershipValid,
                    &snap.snapshot, ctx, v))
                return false;
            if (!gc_sim::oracle_check_fan_truthfulness(
                    hasActive, active, snap.snapshot, curveActive, fixedActive, false, ctx, v))
                return false;
            if (!gc_sim::oracle_check_unsupported_gpu_rw(snap.snapshot, ctx, v))
                return false;
        } else if (world.gpus[gpuIdx].present) {
            // Non-selected GPUs have no active fan runtime; any manual fan is orphaned.
            if (!gc_sim::oracle_check_no_orphaned_manual_fan_ex(
                    world.gpus[gpuIdx], false, false, &snap.snapshot, ctx, v))
                return false;
        }
        return true;
    }
};

}  // namespace win_sim

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_FULL_SIM_HARNESS_H
