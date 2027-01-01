// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// One serialized GUI service-I/O coordinator.  The worker owns SCM/pipe work
// and immutable request/response copies, plus owned profile-file jobs. AppData,
// HWND and tray mutations happen after completions reach the window thread;
// file jobs use the synchronized storage adapter without GUI state access.

#include "gui_mutation_queue_policy.h"
#include "gui_service_io_queue_policy.h"
// Queue wording and completion presentation for the manual Apply / Reset paths.
// Included here rather than in ui_mutation_completion.cpp because the queue text
// and the result text share one vocabulary and must not drift apart.
#include "gui_mutation_result_policy.h"

#include "gui_service_io_types.h"
#include "gui_passive_capture.h"
#include "gui_service_io_log.h"
#include "gui_profile_transfer_work.h"
#include "profile_slot_io_windows.h"

static CRITICAL_SECTION g_guiMutationLock;
static bool g_guiMutationLockReady = false;
static HANDLE g_guiMutationEvent = nullptr;
static HANDLE g_guiMutationThread = nullptr;
static bool g_guiWorkerBusy = false;
static bool g_guiMutationActive = false;
static bool g_guiMutationDispatched = false;
static bool g_guiMutationPending = false;
static bool g_guiFullSyncPending = false;
static bool g_guiTelemetryPending = false;
static bool g_guiCapturePending = false;
static GuiPassiveCaptureWork g_guiCaptureWork{};
static std::unique_ptr<GuiProfileTransferWork> g_guiProfileTransferPending;
static std::unique_ptr<GuiProfileTransferWork> g_guiProfileTransferCompleted;
static bool g_guiProfileTransferActive = false;
static bool g_guiAdminTogglePending = false;
static bool g_guiAdminToggleEnable = false;
static bool g_guiAdminToggleRepair = false;
static char g_guiAdminToggleConfigPath[MAX_PATH] = {};
static bool g_guiTelemetryRedrawControls = false;
static bool g_guiMutationShuttingDown = false;
static GuiMutationWork g_guiMutationActiveWork = {};
static GuiMutationWork g_guiMutationPendingWork = {};
static char g_guiFullSyncReason[96] = {};
// The GPU every full state read asks the service to show while set
// (gui_gpu_selection_sync.cpp owns it; gpu_selection_sync_policy.h).
static GpuAdapterInfo g_guiFullSyncTarget = {}; static int g_guiFullSyncSharedSlot = 0;
static volatile LONG g_guiMutationGpuEpoch = 1;
static volatile LONGLONG g_guiServiceConnectionEpoch = 1;
static volatile LONG g_guiServicePresentationEpoch = 1;
static gc_u64 g_guiWorkerServiceInstanceId = 0;
static HWND g_guiServiceNotifyWindow = nullptr;

static LONG gui_mutation_gpu_epoch() {
    return InterlockedExchangeAdd(&g_guiMutationGpuEpoch, 0);
}

static gc_u64 gui_service_io_connection_epoch() {
    return (gc_u64)InterlockedCompareExchange64(
        &g_guiServiceConnectionEpoch, 0, 0);
}

static LONG gui_service_presentation_epoch() {
    return InterlockedExchangeAdd(&g_guiServicePresentationEpoch, 0);
}

static void gui_service_advance_presentation_epoch(const char* reason) {
    LONG epoch = InterlockedIncrement(&g_guiServicePresentationEpoch);
    debug_log("GUI service I/O: presentation epoch advanced to %ld (%s)\n",
        epoch, reason && reason[0] ? reason : "presentation invalidated");
}

static bool gui_worker_dispatchable_locked() {
    if (g_guiMutationShuttingDown || g_guiWorkerBusy) return false;
    if (g_guiMutationActive) return !g_guiMutationDispatched;
    return g_guiAdminTogglePending || g_guiFullSyncPending ||
        g_guiCapturePending || g_guiProfileTransferPending || g_guiTelemetryPending;
}

static void gui_worker_signal_if_dispatchable_locked() {
    if (gui_worker_dispatchable_locked() && g_guiMutationEvent)
        SetEvent(g_guiMutationEvent);
}

static HWND gui_worker_notification_window() {
    EnterCriticalSection(&g_guiMutationLock);
    HWND window = g_guiServiceNotifyWindow;
    LeaveCriticalSection(&g_guiMutationLock);
    return window;
}

static void gui_mutation_advance_gpu_epoch(const char* reason, bool queueFullSync) {
    LONG epoch = InterlockedIncrement(&g_guiMutationGpuEpoch);
    bool notifySuperseded = false;
    GuiMutationWork superseded = {};
    if (g_guiMutationLockReady) {
        EnterCriticalSection(&g_guiMutationLock);
        if (g_guiMutationPending) {
            superseded = g_guiMutationPendingWork;
            g_guiMutationPending = false;
            notifySuperseded = true;
        }
        g_guiTelemetryPending = false;
        g_guiTelemetryRedrawControls = false;
        if (queueFullSync) {
            g_guiFullSyncPending = true;
            StringCchCopyA(g_guiFullSyncReason,
                ARRAY_COUNT(g_guiFullSyncReason),
                reason && reason[0] ? reason : "GPU generation changed");
            gui_worker_signal_if_dispatchable_locked();
        }
        LeaveCriticalSection(&g_guiMutationLock);
    }
    debug_log("GUI service I/O: GPU epoch advanced to %ld; pendingMutationDropped=%d queueFullSync=%d (%s)\n",
        epoch, notifySuperseded ? 1 : 0, queueFullSync ? 1 : 0,
        reason && reason[0] ? reason : "state change");
    if (notifySuperseded) {
        gui_mutation_pending_was_superseded(superseded.context,
            superseded.profileSlot, superseded.origin,
            superseded.request.operationId);
    }
}

static bool gui_mutation_work_context_is_current(const GuiMutationWork* work,
    char* result, size_t resultSize) {
    if (!work) return false;
    DWORD currentSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) ||
        currentSession != work->sessionId) {
        set_message(result, resultSize,
            "Queued GPU operation rejected because the client session changed");
        return false;
    }
    LONG epoch = gui_mutation_gpu_epoch();
    if (epoch != work->gpuEpoch) {
        set_message(result, resultSize,
            "Queued GPU operation rejected because the GPU generation changed");
        return false;
    }
    return true;
}

static gc_u64 gui_worker_record_connection_result(
    bool success, const ServiceResponse* response) {
    // An unanswered request proves nothing about which service process is on
    // the other end, so a failure leaves the tracked instance untouched
    // (service_request_deadline_policy.h). Zeroing it here made every transient
    // miss look exactly like a service restart and advance the connection epoch
    // twice, wiping the model's revision/generation/topology each time.
    gc_u64 nextInstance = service_client_tracked_instance_after_request(
        g_guiWorkerServiceInstanceId, success && response != nullptr,
        response ? response->state.serviceInstanceId : 0);
    if (nextInstance != g_guiWorkerServiceInstanceId) {
        gc_u64 previous = g_guiWorkerServiceInstanceId;
        g_guiWorkerServiceInstanceId = nextInstance;
        InterlockedIncrement64(&g_guiServiceConnectionEpoch);
        debug_log("GUI service I/O: connection epoch advanced to %llu instance=%llu (previous=%llu success=%d)\n",
            (unsigned long long)gui_service_io_connection_epoch(),
            (unsigned long long)nextInstance,
            (unsigned long long)previous, success ? 1 : 0);
    }
    return gui_service_io_connection_epoch();
}

static bool gui_worker_send_state_request(GuiServiceIoKind kind,
    const GpuAdapterInfo* target, int sharedSlot, ServiceResponse* response,
    char* err, size_t errSize, ServiceClientSendOutcome* outcome) {
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = kind == GUI_SERVICE_IO_FULL_SYNC
        ? SERVICE_CMD_GET_SNAPSHOT : SERVICE_CMD_GET_TELEMETRY;
    request.callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request.callerPid, &request.callerSessionId);
    if (kind == GUI_SERVICE_IO_FULL_SYNC && target && target->valid)
        request.targetGpu = *target;
    if (kind == GUI_SERVICE_IO_FULL_SYNC && sharedSlot >= 1)
        service_request_set_shared_slot_select(&request, sharedSlot, target);
    StringCchCopyA(request.source, ARRAY_COUNT(request.source),
        kind == GUI_SERVICE_IO_FULL_SYNC
            ? "GUI async full sync" : "GUI async telemetry");
    // Availability and turnaround are separate budgets on purpose: a stopped
    // service is still reported after SERVICE_ASYNC_CONNECT_TIMEOUT_MS, while a
    // running one gets the full turnaround its own handlers are allowed to
    // take. The literals that used to sit here (500 / 2000) were below the
    // service's own bound, so a healthy slow answer presented as a lost
    // connection -- see service_request_deadline_policy.h.
    return service_send_state_read_request(&request, response,
        kind == GUI_SERVICE_IO_FULL_SYNC, err, errSize, outcome);
}

static void gui_worker_release_after_mutation_post_failure() {
    EnterCriticalSection(&g_guiMutationLock);
    g_guiWorkerBusy = false;
    g_guiMutationActive = false;
    g_guiMutationDispatched = false;
    if (!g_guiMutationShuttingDown && g_guiMutationPending) {
        g_guiMutationActiveWork = g_guiMutationPendingWork;
        g_guiMutationPending = false;
        g_guiMutationActive = true;
    }
    g_guiFullSyncPending = true;
    StringCchCopyA(g_guiFullSyncReason, ARRAY_COUNT(g_guiFullSyncReason),
        "mutation completion post failure");
    gui_worker_signal_if_dispatchable_locked();
    LeaveCriticalSection(&g_guiMutationLock);
}

static DWORD WINAPI gui_mutation_worker_proc(void*) {
    for (;;) {
        if (WaitForSingleObject(g_guiMutationEvent, INFINITE) != WAIT_OBJECT_0)
            return 1;

        GuiMutationWork mutation = {};
        GuiPassiveCaptureWork capture{};
        std::unique_ptr<GuiProfileTransferWork> transfer;
        GuiServiceIoKind ioKind = GUI_SERVICE_IO_FULL_SYNC;
        GpuAdapterInfo readTarget = {}; int readSharedSlot = 0;
        bool executeMutation = false;
        bool executeRead = false;
        bool redrawControls = false;
        bool adminEnable = false;
        bool adminRepair = false;
        LONG presentationEpoch = 0;
        char reason[96] = {};
        char adminConfigPath[MAX_PATH] = {};

        EnterCriticalSection(&g_guiMutationLock);
        if (g_guiMutationShuttingDown) {
            LeaveCriticalSection(&g_guiMutationLock);
            return 0;
        }
        if (!g_guiWorkerBusy && g_guiMutationActive &&
            !g_guiMutationDispatched) {
            mutation = g_guiMutationActiveWork;
            g_guiMutationDispatched = true;
            g_guiWorkerBusy = true;
            executeMutation = true;
        } else if (!g_guiWorkerBusy && !g_guiMutationActive &&
                   g_guiAdminTogglePending) {
            g_guiAdminTogglePending = false;
            adminEnable = g_guiAdminToggleEnable;
            adminRepair = g_guiAdminToggleRepair;
            StringCchCopyA(adminConfigPath, ARRAY_COUNT(adminConfigPath),
                g_guiAdminToggleConfigPath);
            StringCchCopyA(reason, ARRAY_COUNT(reason),
                adminEnable ? "service install/repair" : "service removal");
            g_guiWorkerBusy = true;
            ioKind = GUI_SERVICE_IO_ADMIN_TOGGLE;
            executeRead = true;
            presentationEpoch = gui_service_presentation_epoch();
        } else if (!g_guiWorkerBusy && !g_guiMutationActive &&
                   g_guiFullSyncPending) {
            g_guiFullSyncPending = false;
            StringCchCopyA(reason, ARRAY_COUNT(reason),
                g_guiFullSyncReason[0] ? g_guiFullSyncReason : "full sync");
            g_guiFullSyncReason[0] = '\0';
            readTarget = g_guiFullSyncTarget; readSharedSlot = g_guiFullSyncSharedSlot;
            g_guiWorkerBusy = true;
            ioKind = GUI_SERVICE_IO_FULL_SYNC;
            executeRead = true;
            presentationEpoch = gui_service_presentation_epoch();
        } else if (!g_guiWorkerBusy && !g_guiMutationActive && g_guiCapturePending) {
            capture = g_guiCaptureWork; g_guiCapturePending = false;
            g_guiWorkerBusy = true; ioKind = GUI_SERVICE_IO_CAPTURE;
            executeRead = true; presentationEpoch = gui_service_presentation_epoch();
            StringCchCopyA(reason, ARRAY_COUNT(reason), "passive profile read");
        } else if (!g_guiWorkerBusy && !g_guiMutationActive && g_guiProfileTransferPending) {
            transfer = std::move(g_guiProfileTransferPending);
            g_guiProfileTransferActive = g_guiWorkerBusy = true;
        } else if (!g_guiWorkerBusy && !g_guiMutationActive &&
                   g_guiTelemetryPending) {
            g_guiTelemetryPending = false;
            redrawControls = g_guiTelemetryRedrawControls;
            g_guiTelemetryRedrawControls = false;
            StringCchCopyA(reason, ARRAY_COUNT(reason), "telemetry cadence");
            g_guiWorkerBusy = true;
            ioKind = GUI_SERVICE_IO_TELEMETRY;
            executeRead = true;
            presentationEpoch = gui_service_presentation_epoch();
        }
        LeaveCriticalSection(&g_guiMutationLock);
        if (transfer) {
            WindowsProfileSlotIO storage; gui_profile_transfer_execute(*transfer, storage);
            debug_log("profile-transfer: completed token=%llu kind=%s success=%d code=%d\n", (unsigned long long)transfer->token,
                transfer->kind == GUI_PROFILE_TRANSFER_PROBE ? "probe" : transfer->options.importing ? "import" : "export",
                transfer->success ? 1 : 0, transfer->preview ? transfer->preview->result : (transfer->success ? 0 : -1));
            EnterCriticalSection(&g_guiMutationLock);
            g_guiProfileTransferActive = g_guiWorkerBusy = false;
            HWND target = g_guiServiceNotifyWindow;
            if (!g_guiMutationShuttingDown) g_guiProfileTransferCompleted = std::move(transfer);
            gui_worker_signal_if_dispatchable_locked(); LeaveCriticalSection(&g_guiMutationLock);
            // The notification owns no object. A failed wake cannot lose the
            // completed job; the normal GUI message route drains the same slot.
            if (target && !PostMessageW(target, APP_WM_PROFILE_TRANSFER_COMPLETE, 0, 0))
                debug_log("profile-import: completion wake failed; result retained\n");
            continue;
        }
        if (!executeMutation && !executeRead) continue;

        if (executeMutation) {
            GuiMutationCompletion* completion =
                (GuiMutationCompletion*)HeapAlloc(GetProcessHeap(),
                    HEAP_ZERO_MEMORY, sizeof(GuiMutationCompletion));
            if (!completion) {
                gui_worker_release_after_mutation_post_failure();
                continue;
            }
            completion->work = mutation;
            query_background_service_state(&completion->serviceInstalled,
                &completion->serviceRunning);
            ULONGLONG started = GetTickCount64();
            if (gui_mutation_work_context_is_current(&mutation,
                    completion->result, sizeof(completion->result))) {
                completion->transportAttempted = true;
                completion->success = service_client_execute_mutation_request(
                    &mutation.request, &completion->response,
                    completion->result, sizeof(completion->result));
            }
            bool attemptedTransport = completion->transportAttempted;
            bool haveEnvelope = completion->response.state.serviceInstanceId != 0;
            completion->connectionEpoch = attemptedTransport
                ? gui_worker_record_connection_result(haveEnvelope,
                    haveEnvelope ? &completion->response : nullptr)
                : gui_service_io_connection_epoch();
            completion->durationMs = GetTickCount64() - started;
            debug_log("GUI service I/O: mutation operation=%llu origin=%lu durationMs=%llu final=%lu success=%d epoch=%llu\n",
                (unsigned long long)mutation.request.operationId,
                (unsigned long)mutation.origin,
                (unsigned long long)completion->durationMs,
                (unsigned long)completion->response.operationState,
                completion->success ? 1 : 0,
                (unsigned long long)completion->connectionEpoch);
            EnterCriticalSection(&g_guiMutationLock);
            g_guiWorkerBusy = false;
            LeaveCriticalSection(&g_guiMutationLock);
            if (!PostMessageW(mutation.notifyWindow,
                    APP_WM_MUTATION_COMPLETE, 0, (LPARAM)completion)) {
                HeapFree(GetProcessHeap(), 0, completion);
                gui_worker_release_after_mutation_post_failure();
            }
            continue;
        }

        GuiServiceIoCompletion* completion =
            (GuiServiceIoCompletion*)HeapAlloc(GetProcessHeap(),
                HEAP_ZERO_MEMORY, sizeof(GuiServiceIoCompletion));
        if (!completion) {
            HWND notifyWindow = gui_worker_notification_window();
            if (ioKind == GUI_SERVICE_IO_CAPTURE && notifyWindow)
                PostMessageW(notifyWindow, APP_WM_SERVICE_IO_COMPLETE, (WPARAM)capture.token, 0);
            EnterCriticalSection(&g_guiMutationLock);
            g_guiWorkerBusy = false;
            gui_worker_signal_if_dispatchable_locked();
            LeaveCriticalSection(&g_guiMutationLock);
            continue;
        }
        completion->kind = ioKind;
        completion->requestedTarget = readTarget; completion->requestedSharedSlot = readSharedSlot;
        completion->captureToken = capture.token;
        completion->redrawControls = redrawControls;
        completion->presentationEpoch = presentationEpoch;
        completion->adminEnable = adminEnable;
        completion->adminRepair = adminRepair;
        StringCchCopyA(completion->reason, ARRAY_COUNT(completion->reason), reason);
        ULONGLONG started = GetTickCount64();
        if (ioKind == GUI_SERVICE_IO_ADMIN_TOGGLE) {
            completion->adminReason = GC_SVC_ADMIN_UNKNOWN;
            // Already elevated: the reason comes back directly. Not elevated:
            // it travels back from the helper process as its exit code.
            completion->transportSuccess = is_elevated()
                ? service_install_or_remove(adminEnable, completion->error,
                    sizeof(completion->error), &completion->adminReason)
                : launch_service_admin_helper(adminEnable, adminConfigPath,
                    completion->error, sizeof(completion->error),
                    &completion->adminReason);
            if (completion->transportSuccess) {
                completion->adminReason = GC_SVC_ADMIN_OK;
            } else {
                // The raw call-site message is detail for the LOG; the dialog
                // gets the classified sentence plus the pointer to that log
                // (set_service_admin_reason_message). Composing for every
                // failure is the point: the elevated in-process path used to
                // show its raw Win32 message ("error 1072") with no remedy at
                // all, while only empty-message failures got the sentence.
                if (completion->error[0]) {
                    debug_log("GUI service I/O: admin failure detail: %s\n",
                        completion->error);
                }
                set_service_admin_reason_message(completion->adminReason,
                    completion->error, sizeof(completion->error));
            }
            query_background_service_state(&completion->serviceInstalled,
                &completion->serviceRunning);
            completion->connectionEpoch =
                gui_worker_record_connection_result(false, nullptr);
        } else {
            query_background_service_state(&completion->serviceInstalled,
                &completion->serviceRunning);
            if (ioKind == GUI_SERVICE_IO_CAPTURE) {
                completion->transportSuccess = service_send_state_read_request(&capture.request,
                    &completion->response, true, completion->error, sizeof(completion->error), &completion->sendOutcome);
            } else {
                completion->transportSuccess = gui_worker_send_state_request(ioKind,
                    &readTarget, readSharedSlot, &completion->response, completion->error,
                    sizeof(completion->error), &completion->sendOutcome);
            }
            completion->connectionEpoch = gui_worker_record_connection_result(
                completion->transportSuccess,
                completion->transportSuccess ? &completion->response : nullptr);
        }
        completion->durationMs = GetTickCount64() - started;
        gui_worker_log_read_completion(ioKind, completion);

        HWND notifyWindow = gui_worker_notification_window();
        // Initialization and shutdown share this handle with the worker. The
        // coordinator lock protects reads; the window owns posted completions.
        bool posted = notifyWindow && PostMessageW(notifyWindow,
            APP_WM_SERVICE_IO_COMPLETE, 0, (LPARAM)completion);
        if (!posted) HeapFree(GetProcessHeap(), 0, completion);
        EnterCriticalSection(&g_guiMutationLock);
        g_guiWorkerBusy = false;
        gui_worker_signal_if_dispatchable_locked();
        LeaveCriticalSection(&g_guiMutationLock);
    }
}

static bool gui_mutation_initialize(char* err, size_t errSize) {
    if (g_guiMutationThread) return true;
    g_guiServiceNotifyWindow = g_app.hMainWnd;
    if (!g_guiMutationLockReady) {
        InitializeCriticalSection(&g_guiMutationLock);
        g_guiMutationLockReady = true;
    }
    g_guiMutationEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_guiMutationEvent) {
        set_message(err, errSize,
            "Could not create the GPU worker event (error %lu)", GetLastError());
        return false;
    }
    g_guiMutationThread = CreateThread(nullptr, 0,
        gui_mutation_worker_proc, nullptr, 0, nullptr);
    if (!g_guiMutationThread) {
        DWORD error = GetLastError();
        CloseHandle(g_guiMutationEvent);
        g_guiMutationEvent = nullptr;
        set_message(err, errSize,
            "Could not create the GPU worker thread (error %lu)", error);
        return false;
    }
    return true;
}

#include "gui_passive_capture_queue.cpp"
#include "gui_profile_transfer_queue.cpp"

static void gui_service_io_set_full_sync_target(const GpuAdapterInfo* target, int sharedSlot) {
    char err[192] = {};
    if (!gui_mutation_initialize(err, sizeof(err))) return;
    EnterCriticalSection(&g_guiMutationLock);
    g_guiFullSyncTarget = target && target->valid ? *target : GpuAdapterInfo{};
    g_guiFullSyncSharedSlot = (sharedSlot >= 1 && sharedSlot <= CONFIG_NUM_SLOTS) ? sharedSlot : 0;
    LeaveCriticalSection(&g_guiMutationLock);
}

static bool gui_service_io_queue_full_sync(const char* reason) {
    char err[192] = {};
    if (!gui_mutation_initialize(err, sizeof(err))) {
        debug_log("GUI service I/O: full sync queue failed: %s\n", err);
        return false;
    }
    EnterCriticalSection(&g_guiMutationLock);
    GuiServiceReadQueueDecision decision =
        gui_full_sync_queue_decide(g_guiFullSyncPending);
    g_guiFullSyncPending = true;
    g_guiTelemetryPending = false;
    g_guiTelemetryRedrawControls = false;
    StringCchCopyA(g_guiFullSyncReason, ARRAY_COUNT(g_guiFullSyncReason),
        reason && reason[0] ? reason : "full sync");
    gui_worker_signal_if_dispatchable_locked();
    LeaveCriticalSection(&g_guiMutationLock);
    debug_log_on_change("GUI service I/O: full sync %s (%s)\n",
        decision == GUI_SERVICE_READ_COALESCE ? "coalesced" : "pending",
        reason && reason[0] ? reason : "full sync");
    return true;
}

// Whether the worker already holds work whose completion carries fresh state
// or that an unsolicited read must not delay: a write (active or queued), a
// full sync, a capture, a service change or a profile transfer.
static bool gui_service_io_work_outstanding() {
    if (!g_guiMutationLockReady) return false;
    EnterCriticalSection(&g_guiMutationLock);
    const bool outstanding = g_guiMutationActive || g_guiMutationPending ||
        g_guiFullSyncPending || g_guiCapturePending || g_guiAdminTogglePending ||
        g_guiProfileTransferActive || g_guiProfileTransferPending != nullptr;
    LeaveCriticalSection(&g_guiMutationLock);
    return outstanding;
}

static bool gui_service_io_queue_admin_toggle(bool enable, bool repair,
    const char* configPath, char* status, size_t statusSize) {
    if (!configPath || !configPath[0]) {
        set_message(status, statusSize,
            "Cannot change the background service without a configuration path");
        return false;
    }
    if (!gui_mutation_initialize(status, statusSize)) return false;
    service_admin_reset_wait_cancel();
    EnterCriticalSection(&g_guiMutationLock);
    if (g_guiMutationActive || g_guiAdminTogglePending) {
        LeaveCriticalSection(&g_guiMutationLock);
        set_message(status, statusSize, g_guiMutationActive
            ? "Wait for the active GPU write before changing the service"
            : "A background service change is already pending");
        return false;
    }
    g_guiAdminTogglePending = true;
    g_guiAdminToggleEnable = enable;
    g_guiAdminToggleRepair = repair;
    StringCchCopyA(g_guiAdminToggleConfigPath,
        ARRAY_COUNT(g_guiAdminToggleConfigPath), configPath);
    g_guiTelemetryPending = false;
    g_guiTelemetryRedrawControls = false;
    gui_worker_signal_if_dispatchable_locked();
    LeaveCriticalSection(&g_guiMutationLock);
    set_message(status, statusSize, enable
        ? (repair ? "Repairing the background service..."
                  : "Installing the background service...")
        : "Removing the background service...");
    debug_log("GUI service I/O: admin change queued enable=%d repair=%d\n",
        enable ? 1 : 0, repair ? 1 : 0);
    return true;
}

static bool gui_service_io_queue_telemetry(bool redrawControls) {
    char err[192] = {};
    if (!gui_mutation_initialize(err, sizeof(err))) {
        debug_log("GUI service I/O: telemetry queue failed: %s\n", err);
        return false;
    }
    EnterCriticalSection(&g_guiMutationLock);
    GuiServiceReadQueueDecision decision = gui_telemetry_queue_decide(
        g_guiFullSyncPending || g_guiCapturePending, g_guiMutationActive, g_guiAdminTogglePending,
        g_guiWorkerBusy,
        g_guiTelemetryPending);
    if (decision == GUI_SERVICE_READ_DROP_BEHIND_PRIORITY_WORK) {
        debug_log_on_change("GUI service I/O: telemetry dropped behind write/full sync (activeMutation=%d fullSync=%d busy=%d)\n",
            g_guiMutationActive ? 1 : 0,
            g_guiFullSyncPending ? 1 : 0,
            g_guiWorkerBusy ? 1 : 0);
        LeaveCriticalSection(&g_guiMutationLock);
        return true;
    }
    g_guiTelemetryPending = true;
    g_guiTelemetryRedrawControls =
        g_guiTelemetryRedrawControls || redrawControls;
    gui_worker_signal_if_dispatchable_locked();
    LeaveCriticalSection(&g_guiMutationLock);
    if (decision == GUI_SERVICE_READ_COALESCE)
        debug_log_on_change("GUI service I/O: telemetry request coalesced\n");
    return true;
}

// The single place the "a hardware write is in flight" presentation is driven
// from, so the tray icon theme, the tray tooltip, and the main window's status
// line always flip together.  Both transitions happen on the window thread: the
// enqueue runs from Apply / the tray-profile pick / the app-start apply, and the
// acknowledge runs from handle_gui_mutation_completion().
//
// Driving it here rather than from each apply path is deliberate: the queue is
// the one point every mutation passes through, including a pending request that
// is only dispatched once the active one finishes, so the surface cannot be
// left showing a stale state by a path that forgot to refresh it.
static void gui_apply_in_flight_presentation_changed(bool inFlight,
    const char* reason) {
    gui_profile_tools_service_changed();
    debug_log("GUI apply presentation: changes-pending state -> %d (%s)\n",
        inFlight ? 1 : 0, reason && reason[0] ? reason : "queue transition");
    update_tray_icon();
    update_background_service_controls();
    // Apply follows the in-flight state, so the button has to be re-asserted at
    // BOTH transitions. Without this the gate would only flip on the next
    // unrelated editor change, which for a queued write is never -- the button
    // stayed live for the whole write and a second click queued a second apply.
    gui_pending_changes_refresh();
    // The status line alone was reported as invisible -- it sits at the bottom
    // edge of the window and is easy to miss entirely.  The banner over the
    // graph is the surface that actually gets noticed.
    gui_apply_in_flight_set_animation(inFlight);
}

static bool gui_mutation_enqueue(const GuiMutationWork* work,
    char* status, size_t statusSize) {
    if (!work || !work->notifyWindow) return false;
    if (!gui_mutation_initialize(status, statusSize)) return false;

    bool notifySuperseded = false;
    GuiMutationWork superseded = {};
    EnterCriticalSection(&g_guiMutationLock);
    g_guiTelemetryPending = false;
    g_guiTelemetryRedrawControls = false;
    GuiMutationQueueDecision decision = gui_mutation_queue_decide(
        g_guiMutationActive, g_guiMutationPending,
        g_guiMutationPending ? g_guiMutationPendingWork.kind :
            GUI_MUTATION_APPLY,
        work->kind);
    if (decision == GUI_MUTATION_QUEUE_START) {
        g_guiMutationActiveWork = *work;
        g_guiMutationActive = true;
        g_guiMutationDispatched = false;
        gui_worker_signal_if_dispatchable_locked();
        // Names what is being applied and says a result is still coming. The
        // wording it replaced announced an unnamed operation running somewhere
        // else, which told the user neither of those. The completion then
        // overwrites this line with the outcome.
        char queueLabel[64] = {};
        gui_mutation_result_profile_label(queueLabel, sizeof(queueLabel),
            (unsigned int)work->profileSource, work->profileSlot,
            CONFIG_NUM_SLOTS);
        char queued[256] = {};
        gui_mutation_queued_status_text(queued, sizeof(queued), work->kind,
            queueLabel);
        set_message(status, statusSize, "%s", queued);
    } else if (decision == GUI_MUTATION_QUEUE_KEEP_PENDING_RESET) {
        set_message(status, statusSize,
            "Reset is already pending and takes precedence over this Apply");
        LeaveCriticalSection(&g_guiMutationLock);
        return false;
    } else {
        if (decision == GUI_MUTATION_QUEUE_REPLACE_PENDING) {
            superseded = g_guiMutationPendingWork;
            notifySuperseded = true;
            debug_log("GUI service I/O: superseded pending operation=%llu with operation=%llu kind=%d\n",
                (unsigned long long)g_guiMutationPendingWork.request.operationId,
                (unsigned long long)work->request.operationId,
                (int)work->kind);
        }
        g_guiMutationPendingWork = *work;
        g_guiMutationPending = true;
        set_message(status, statusSize,
            decision == GUI_MUTATION_QUEUE_REPLACE_PENDING
                ? "Latest GPU operation replaced the previous pending request"
                : "GPU operation queued behind the active hardware write");
    }
    LeaveCriticalSection(&g_guiMutationLock);
    bool wasInFlight = g_app.applyInFlight;
    g_app.applyInFlight = true;
    if (!wasInFlight)
        gui_apply_in_flight_presentation_changed(true, "mutation queued");
    if (notifySuperseded) {
        gui_mutation_pending_was_superseded(superseded.context,
            superseded.profileSlot, superseded.origin,
            superseded.request.operationId);
    }
    return true;
}

#include "gui_mutation_request_binding.h"

static bool gui_mutation_queue_apply(const DesiredSettings* desired,
    bool interactive, ServiceApplyOrigin origin,
    ServiceProfileSource profileSource, int profileSlot,
    GuiMutationUiContext context, const char* source,
    char* status, size_t statusSize, gc_u64 reviewedControls) {
    GuiMutationWork work = {};
    work.kind = GUI_MUTATION_APPLY;
    work.context = context;
    work.desired = *desired;
    work.profileSource = profileSource;
    work.origin = origin;
    work.profileSlot = profileSlot;
    work.gpuEpoch = gui_mutation_gpu_epoch();
    work.presentationEpoch = gui_service_presentation_epoch();
    ProcessIdToSessionId(GetCurrentProcessId(), &work.sessionId);
    work.queuedTickMs = GetTickCount64();
    work.notifyWindow = g_app.hMainWnd;
    if (!service_client_build_apply_request(desired, source, interactive,
            origin, profileSource, profileSlot, &work.request, status, statusSize)) return false;
    work.fanHoldSerial = g_app.guiFanChoice.holdSerial; work.draftRevision = g_app.guiDraftRevision;
    work.baseRevision = g_app.serviceControlRevision;
    // The editor's values are based on this exact state; a tray or rule pick is a whole profile.
    if (context == GUI_MUTATION_CONTEXT_MANUAL_APPLY) work.request.expectedControlRevision = work.baseRevision;
    work.request.expectedControlFingerprint = reviewedControls;
    work.request.expectedControlDomains = reviewedControls ? 511u : 0u;
    if (!gui_mutation_stamp_request(&work.request, status, statusSize))
        return false;
    return gui_mutation_enqueue(&work, status, statusSize);
}

static bool gui_mutation_queue_reset(char* status, size_t statusSize) {
    GuiMutationWork work = {};
    work.kind = GUI_MUTATION_RESET;
    work.context = GUI_MUTATION_CONTEXT_MANUAL_RESET;
    work.draftRevision = g_app.guiDraftRevision; work.baseRevision = g_app.serviceControlRevision;
    work.origin = SERVICE_APPLY_ORIGIN_GUI;
    work.gpuEpoch = gui_mutation_gpu_epoch();
    work.presentationEpoch = gui_service_presentation_epoch();
    ProcessIdToSessionId(GetCurrentProcessId(), &work.sessionId);
    work.queuedTickMs = GetTickCount64();
    work.notifyWindow = g_app.hMainWnd;
    if (!service_client_build_reset_request(&work.request,
            status, statusSize) ||
        !gui_mutation_stamp_request(&work.request, status, statusSize))
        return false;
    return gui_mutation_enqueue(&work, status, statusSize);
}

// `resultRevision`: the state the finished operation left, 0 when it failed.
static void gui_mutation_acknowledge_and_dispatch_next(gc_u64 resultRevision) {
    const gc_u64 doneBase = g_guiMutationActiveWork.baseRevision;
    const GuiMutationKind doneKind = g_guiMutationActiveWork.kind;
    const GuiMutationUiContext doneContext = g_guiMutationActiveWork.context;
    bool idle = true;
    EnterCriticalSection(&g_guiMutationLock);
    g_guiMutationActive = false;
    g_guiMutationDispatched = false;
    if (!g_guiMutationShuttingDown && g_guiMutationPending) {
        g_guiMutationActiveWork = g_guiMutationPendingWork;
        g_guiMutationPending = false;
        g_guiMutationActive = true;
        idle = false;
        // Queued before the user could see that failure: no choice about its fan.
        if (g_guiMutationActiveWork.fanHoldSerial != g_app.guiFanChoice.holdSerial)
            fan_recovery_unmark_request(&g_guiMutationActiveWork.request);
        if (gui_mutation_queued_knows_result(doneKind, doneContext, doneBase, resultRevision,
                g_guiMutationActiveWork.baseRevision, g_guiMutationActiveWork.request.expectedControlRevision))
            g_guiMutationActiveWork.request.expectedControlRevision = resultRevision;
        else if (g_guiMutationActiveWork.request.expectedControlRevision && resultRevision)
            debug_log("GUI service I/O: queued operation=%llu keeps its base revision=%llu (previous kind=%d context=%d left %llu)\n",
                (unsigned long long)g_guiMutationActiveWork.request.operationId,
                (unsigned long long)g_guiMutationActiveWork.request.expectedControlRevision,
                (int)doneKind, (int)doneContext, (unsigned long long)resultRevision);
    }
    // A mutation result is followed by one full snapshot even when the result
    // itself was an error; this reconciles service-owned recovery/profile state.
    g_guiFullSyncPending = true;
    StringCchCopyA(g_guiFullSyncReason, ARRAY_COUNT(g_guiFullSyncReason),
        "post-mutation reconciliation");
    gui_worker_signal_if_dispatchable_locked();
    LeaveCriticalSection(&g_guiMutationLock);
    if (idle && g_app.applyInFlight) {
        g_app.applyInFlight = false;
        gui_apply_in_flight_presentation_changed(false, "mutation queue drained");
    }
}

#include "gui_mutation_drain.h"

static bool gui_mutation_shutdown() {
    if (!g_guiMutationLockReady) return true;
    EnterCriticalSection(&g_guiMutationLock);
    g_guiMutationShuttingDown = true;
    g_guiCapturePending = false;
    g_guiProfileTransferPending.reset();
    g_guiProfileTransferCompleted.reset();
    g_guiServiceNotifyWindow = nullptr;
    g_guiMutationPending = false;
    g_guiAdminTogglePending = false;
    g_guiFullSyncPending = false;
    g_guiTelemetryPending = false;
    LeaveCriticalSection(&g_guiMutationLock);
    service_admin_request_wait_cancel();
    if (g_guiMutationEvent) SetEvent(g_guiMutationEvent);
    if (!g_guiMutationThread) return true;
    CancelSynchronousIo(g_guiMutationThread);
    DWORD waitResult = WaitForSingleObject(g_guiMutationThread, 2500);
    if (waitResult != WAIT_OBJECT_0) {
        debug_log("GUI service I/O: coordinator did not stop within terminal shutdown grace (wait=%lu); process-lifetime synchronization objects will remain valid\n",
            (unsigned long)waitResult);
        return false;
    }
    CloseHandle(g_guiMutationThread);
    g_guiMutationThread = nullptr;
    if (g_guiMutationEvent) {
        CloseHandle(g_guiMutationEvent);
        g_guiMutationEvent = nullptr;
    }
    gui_mutation_drain_undelivered_completions();
    debug_log("GUI service I/O: coordinator stopped cleanly\n");
    return true;
}
