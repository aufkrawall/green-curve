// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

// Typed GUI/CLI service commands, including the settings-free logon handoff.

static bool generate_client_operation_id(gc_u64* operationIdOut) {
    if (!operationIdOut) return false;
    *operationIdOut = 0;
    for (int attempt = 0; attempt < 4 && *operationIdOut == 0; attempt++) {
        if (BCryptGenRandom(nullptr, (PUCHAR)operationIdOut,
                sizeof(*operationIdOut),
                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
            *operationIdOut = 0;
            return false;
        }
    }
    return *operationIdOut != 0;
}

static bool service_client_query_operation(gc_u64 operationId,
    ServiceResponse* response, char* err, size_t errSize) {
    if (!operationId || !response) return false;
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = SERVICE_CMD_GET_OPERATION_RESULT;
    request.operationId = operationId;
    request.callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request.callerPid, &request.callerSessionId);
    StringCchCopyA(request.source, ARRAY_COUNT(request.source),
        "client operation query");
    // Derived, not picked: this query is dispatched under the same serialized
    // lock as the mutation it is recovering, so it has to outlast that mutation
    // rather than merely outlast the framing. See
    // service_operation_recovery_response_timeout_ms().
    return service_send_request(&request, response,
        (DWORD)service_operation_recovery_response_timeout_ms(),
        err, errSize);
}

static bool service_client_recover_operation_result(gc_u64 operationId,
    ServiceResponse* response, char* result, size_t resultSize) {
    char queryErr[256] = {};
    if (!service_client_query_operation(operationId, response, queryErr,
            sizeof(queryErr))) {
        set_message(result, resultSize,
            "Operation %llu outcome is unknown after transport timeout: %s. Do not retry it with a new operation ID.",
            (unsigned long long)operationId,
            queryErr[0] ? queryErr : "result query failed");
        return false;
    }
    if (response->operationState == SERVICE_OPERATION_IN_PROGRESS ||
        response->operationState == SERVICE_OPERATION_OUTCOME_UNKNOWN) {
        set_message(result, resultSize,
            "Operation %llu is still pending or its outcome is unknown. Do not retry it with a new operation ID.",
            (unsigned long long)operationId);
        return false;
    }
    return true;
}

static bool service_client_ping(char* err, size_t errSize) {
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = SERVICE_CMD_PING;
    request.callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request.callerPid, &request.callerSessionId);
    StringCchCopyA(request.source, ARRAY_COUNT(request.source), "client ping");
    ServiceResponse response = {};
    // Never called from a thread with a window on it (CLI paths plus one
    // pre-window GUI startup probe), so it takes the service's own contract
    // rather than a number picked for UI responsiveness. A ping expiring while
    // the service is merely busy is reported to the user as "installed but not
    // responding", which is a repair prompt for a healthy machine.
    if (!service_send_request_split(&request, &response,
            (DWORD)service_health_probe_response_timeout_ms(), err, errSize))
        return false;
    if (response.status != SERVICE_STATUS_OK) {
        set_message(err, errSize, "%s", response.message[0] ? response.message : "Service ping failed");
        return false;
    }
    response.serviceVersion[ARRAY_COUNT(response.serviceVersion) - 1] = '\0';
    if (strcmp(response.serviceVersion, APP_VERSION) != 0) {
        debug_log("service_client_ping: identity mismatch gui=%s build=%lu service=%s build=%lu protocol=%lu\n",
            APP_VERSION,
            (unsigned long)APP_BUILD_NUMBER,
            response.serviceVersion[0] ? response.serviceVersion : "<missing>",
            (unsigned long)response.serviceBuildNumber,
            (unsigned long)response.version);
        set_message(err, errSize,
            "Background service version mismatch (GUI %s build %lu, service %s build %lu). Reinstall or restart the background service.",
            APP_VERSION,
            (unsigned long)APP_BUILD_NUMBER,
            response.serviceVersion[0] ? response.serviceVersion : "<unknown>",
            (unsigned long)response.serviceBuildNumber);
        return false;
    }
    if (response.serviceBuildNumber != (DWORD)APP_BUILD_NUMBER) {
        debug_log("service_client_ping: compatible build mismatch accepted gui=%s build=%lu service=%s build=%lu protocol=%lu\n",
            APP_VERSION,
            (unsigned long)APP_BUILD_NUMBER,
            response.serviceVersion[0] ? response.serviceVersion : "<missing>",
            (unsigned long)response.serviceBuildNumber,
            (unsigned long)response.version);
    }
    return true;
}

static bool service_client_build_state_request(ServiceCommand command,
    ServiceResponse* response, const char* source, ServiceRequest* request,
    char* err, size_t errSize) {
    if (!response || !request ||
        (command != SERVICE_CMD_GET_SNAPSHOT &&
         command != SERVICE_CMD_GET_TELEMETRY &&
         command != SERVICE_CMD_GET_ACTIVE_DESIRED)) {
        set_message(err, errSize, "Invalid service state request");
        return false;
    }
    *request = {};
    request->magic = SERVICE_PROTOCOL_MAGIC;
    request->version = SERVICE_PROTOCOL_VERSION;
    request->command = command;
    request->callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request->callerPid, &request->callerSessionId);
    StringCchCopyA(request->source, ARRAY_COUNT(request->source),
        source && source[0] ? source : "client state envelope");
    *response = {};
    return true;
}

static bool service_client_check_state_response(const ServiceResponse* response,
    char* err, size_t errSize) {
    if (response->status != SERVICE_STATUS_OK) {
        set_message(err, errSize, "%s",
            response->message[0] ? response->message :
            "Service state request failed");
        return false;
    }
    return true;
}

static bool service_client_get_state_envelope(ServiceCommand command,
    ServiceResponse* response, DWORD timeoutMs, const char* source,
    char* err, size_t errSize) {
    ServiceRequest request = {};
    if (!service_client_build_state_request(command, response, source,
            &request, err, errSize)) return false;
    if (!service_send_request(&request, response, timeoutMs, err, errSize))
        return false;
    return service_client_check_state_response(response, err, errSize);
}

// The same envelope read on the service's own deadline contract instead of a
// caller-picked number, with availability and turnaround budgeted separately.
// For callers with no window to freeze; see service_request_deadline_policy.h.
static bool service_client_get_state_envelope_contracted(ServiceCommand command,
    ServiceResponse* response, const char* source, char* err, size_t errSize) {
    ServiceRequest request = {};
    if (!service_client_build_state_request(command, response, source,
            &request, err, errSize)) return false;
    if (!service_send_state_read_request(&request, response,
            command == SERVICE_CMD_GET_SNAPSHOT, err, errSize)) return false;
    return service_client_check_state_response(response, err, errSize);
}

static bool service_client_check_ready_state(const ServiceResponse* response,
    char* err, size_t errSize) {
    if (response->state.gpuPhase != SERVICE_GPU_PHASE_READY ||
        (response->state.validSections &
            SERVICE_STATE_SECTION_READY_REQUIRED) !=
                SERVICE_STATE_SECTION_READY_REQUIRED) {
        set_message(err, errSize,
            "Selected GPU state is not ready (service phase %lu, validity 0x%02lX)",
            (unsigned long)response->state.gpuPhase,
            (unsigned long)response->state.validSections);
        return false;
    }
    return true;
}

static bool service_client_get_ready_state(ServiceResponse* response,
    DWORD timeoutMs, const char* source, char* err, size_t errSize) {
    if (!service_client_get_state_envelope(SERVICE_CMD_GET_SNAPSHOT,
            response, timeoutMs, source, err, errSize)) return false;
    return service_client_check_ready_state(response, err, errSize);
}

// Ready-state read on the service's deadline contract. Used by the CLI and by
// the pre-window startup path -- neither has a window to freeze, so neither has
// any reason to give up before the service's own bound.
static bool service_client_get_ready_state_contracted(ServiceResponse* response,
    const char* source, char* err, size_t errSize) {
    if (!service_client_get_state_envelope_contracted(SERVICE_CMD_GET_SNAPSHOT,
            response, source, err, errSize)) return false;
    return service_client_check_ready_state(response, err, errSize);
}

static bool service_client_build_apply_request(const DesiredSettings* desired,
    const char* source, bool interactive, ServiceApplyOrigin origin,
    ServiceProfileSource profileSource, int profileSlot,
    ServiceRequest* request, char* result, size_t resultSize) {
    if (!request) return false;
    *request = {};
    request->magic = SERVICE_PROTOCOL_MAGIC;
    request->version = SERVICE_PROTOCOL_VERSION;
    request->command = SERVICE_CMD_APPLY;
    if (!generate_client_operation_id(&request->operationId)) {
        set_message(result, resultSize, "Failed generating a secure operation ID");
        return false;
    }
    request->flags = interactive ? SERVICE_REQUEST_FLAG_INTERACTIVE : 0u;
    request->applyOrigin = (gc_u32)origin;
    request->profileSource = (gc_u32)profileSource;
    request->profileSlot = (profileSlot >= 1 && profileSlot <= CONFIG_NUM_SLOTS)
        ? (gc_u32)profileSlot : 0u;
    if (service_client_uses_loaded_shared_reference(profileSource, g_app.loadedSharedSlot, g_app.guiHasUserModifiedValues)) {
        request->flags |= SERVICE_REQUEST_FLAG_SHARED_SLOT |
            (((DWORD)g_app.loadedSharedSlot & SERVICE_REQUEST_SHARED_SLOT_MASK)
                << SERVICE_REQUEST_SHARED_SLOT_SHIFT);
        request->profileSource = SERVICE_PROFILE_SOURCE_SHARED_SLOT;
        request->profileSlot = (gc_u32)g_app.loadedSharedSlot;
    }
    request->callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request->callerPid, &request->callerSessionId);
    if (desired) {
        request->desired = *desired;
        request->resetOcBeforeApply = desired->resetOcBeforeApply ? 1u : 0u;
        // The window's editor also shows fan values nobody chose; every other
        // explicit command names its settings.  Automatic work never does.
        const bool fanChosen = origin == SERVICE_APPLY_ORIGIN_GUI
            ? g_app.guiFanChoice.chosen && g_app.guiFanChoice.holdSerial != 0
            : service_apply_origin_is_explicit(origin);
        fan_recovery_mark_request(request, fanChosen, origin == SERVICE_APPLY_ORIGIN_GUI
            ? g_app.guiFanChoice.holdSerial : fan_recovery_shown_serial(g_app.serviceFanFault));
    }
    request->targetGpu = g_app.selectedGpu;
    StringCchCopyA(request->source, ARRAY_COUNT(request->source),
        source && source[0] ? source : "service apply");
    return true;
}

static bool service_client_build_reset_request(ServiceRequest* request,
    char* result, size_t resultSize) {
    if (!request) return false;
    *request = {};
    request->magic = SERVICE_PROTOCOL_MAGIC;
    request->version = SERVICE_PROTOCOL_VERSION;
    request->command = SERVICE_CMD_RESET;
    if (!generate_client_operation_id(&request->operationId)) {
        set_message(result, resultSize, "Failed generating a secure operation ID");
        return false;
    }
    request->callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request->callerPid, &request->callerSessionId);
    request->targetGpu = g_app.selectedGpu;
    StringCchCopyA(request->source, ARRAY_COUNT(request->source), "client reset");
    return true;
}

// Transport-only mutation execution. This function never reads or writes
// AppData and is therefore safe for the GUI mutation worker.
static bool service_client_execute_mutation_request(const ServiceRequest* request,
    ServiceResponse* response, char* result, size_t resultSize) {
    if (!request || !response ||
        (request->command != SERVICE_CMD_APPLY &&
         request->command != SERVICE_CMD_RESET)) {
        set_message(result, resultSize, "Invalid background mutation request");
        return false;
    }
    // The single choke point for every hardware write this process asks for.
    // An unstamped mutation is refused HERE rather than on the wire: the
    // service answers a zeroed precondition with a protocol-level refusal that
    // carries no operation state, which the caller can only read as "outcome
    // unknown". Failing before the send keeps the outcome knowable — nothing
    // was attempted — and names the real defect in the log.
    if (!service_client_mutation_is_stamped(request)) {
        set_message(result, resultSize,
            "This request was not bound to a ready GPU state and was not sent. "
            "Refresh the background service state and retry.");
        debug_log("service client mutation: refused to send operation=%llu command=%lu "
            "without reconnect preconditions (instance=%llu generation=%llu topology=%llu)\n",
            (unsigned long long)request->operationId,
            (unsigned long)request->command,
            (unsigned long long)request->expectedServiceInstanceId,
            (unsigned long long)request->expectedGpuGeneration,
            (unsigned long long)request->expectedTopologySignature);
        return false;
    }
    char err[256] = {};
    ServiceClientSendOutcome sendOutcome = service_client_send_outcome_initial();
    const ServiceRequestDeadlines deadlines = { SERVICE_APPLY_CLIENT_TIMEOUT_MS,
        SERVICE_APPLY_CLIENT_TIMEOUT_MS, SERVICE_APPLY_CLIENT_TIMEOUT_MS };
    if (!service_send_request_deadlines(request, response, deadlines,
            err, sizeof(err), &sendOutcome)) {
        debug_log("service client mutation: operation=%llu command=%lu requestSubmitted=%d initial transport failed: %s\n",
            (unsigned long long)request->operationId,
            (unsigned long)request->command,
            sendOutcome.requestSubmitted ? 1 : 0,
            err[0] ? err : "unknown");
        // Without the whole request the service cannot have run it. That is a
        // known failure; the journal could only answer "unknown".
        if (!sendOutcome.requestSubmitted) {
            set_message(result, resultSize,
                "The request did not reach the background service, so nothing was changed: %s",
                err[0] ? err : "connection failed");
            return false;
        }
        if (!service_client_recover_operation_result(request->operationId,
                response, result, resultSize)) return false;
    }
    set_message(result, resultSize, "%s",
        response->message[0] ? response->message :
        (request->command == SERVICE_CMD_RESET
            ? "Background service reset failed"
            : "Background service apply failed"));
    return response->status == SERVICE_STATUS_OK;
}

// Synchronous apply: CLI verbs, the installer's settings restore, and any other
// caller without the window's GuiServiceModel. The window path builds the same
// request but stamps it from that model (gui_mutation_stamp_request) instead.
static bool service_client_apply_desired(const DesiredSettings* desired, const char* source,
    bool interactive, ServiceApplyOrigin origin, ServiceProfileSource profileSource,
    int profileSlot, char* result, size_t resultSize, ServiceSnapshot* snapshotOut) {
    ServiceRequest request = {};
    if (!service_client_build_apply_request(desired, source, interactive, origin,
            profileSource, profileSlot, &request, result, resultSize)) return false;
    if (!service_client_stamp_mutation_preconditions(&request,
            &g_syncClientStateIdentity)) {
        set_message(result, resultSize,
            "The background service has not published a ready GPU state for this "
            "client, so the settings were not applied. Retry once the service reports ready.");
        debug_log("service client apply: no stamped service state identity; "
            "the caller must read a READY envelope before applying\n");
        return false;
    }
    ServiceResponse response = {};
    bool ok = service_client_execute_mutation_request(&request, &response,
        result, resultSize);
    if (snapshotOut) *snapshotOut = response.snapshot;
    // A refusal answered before authorization publishes no state at all.
    // Projecting that emptiness would report "the service holds no intent",
    // wiping the client's view of settings the service is in fact still
    // holding — so only an answer that carries an envelope updates it.
    if (response.state.serviceInstanceId != 0) {
        g_app.serviceActiveDesiredValid = response.state.activeDesiredValid;
        if (response.state.activeDesiredValid)
            g_app.serviceActiveDesired = response.desired;
        else
            memset(&g_app.serviceActiveDesired, 0,
                sizeof(g_app.serviceActiveDesired));
        if ((response.state.validSections &
                SERVICE_STATE_SECTION_APPLIED_CONTROLS) != 0)
            apply_control_state_to_gui(&response.controlState);
    }
    return ok;
}

static VOID CALLBACK service_status_change_callback(PVOID) {
    // NotifyServiceStatusChangeW delivers this callback as an APC to the
    // registering thread.  The notification structure itself is inspected by
    // that thread after SleepEx returns; the callback must not call SCM APIs.
}

static bool wait_for_background_service_running_notification(
    DWORD timeoutMs, char* err, size_t errSize)
{
    ScopedServiceHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!scm.valid()) {
        set_message(err, errSize, "Could not open the Windows Service Control Manager (error %lu)", GetLastError());
        return false;
    }
    ScopedServiceHandle svc(OpenServiceW(scm.get(), L"GreenCurveService", SERVICE_QUERY_STATUS));
    if (!svc.valid()) {
        set_message(err, errSize, "Green Curve background service is not installed (error %lu)", GetLastError());
        return false;
    }

    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    DWORD lastState = 0;
    DWORD lastServiceError = ERROR_SUCCESS;
    for (;;) {
        SERVICE_STATUS_PROCESS status = {};
        DWORD needed = 0;
        if (!QueryServiceStatusEx(svc.get(), SC_STATUS_PROCESS_INFO,
                (LPBYTE)&status, sizeof(status), &needed)) {
            set_message(err, errSize,
                "Could not query Green Curve service status (error %lu)",
                GetLastError());
            return false;
        }
        lastState = status.dwCurrentState;
        lastServiceError = status.dwWin32ExitCode;
        if (lastState == SERVICE_RUNNING) return true;

        ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            set_message(err, errSize,
                "Green Curve background service did not reach RUNNING within %lu seconds (last state=%lu service error=%lu)",
                (unsigned long)(timeoutMs / 1000),
                (unsigned long)lastState, (unsigned long)lastServiceError);
            return false;
        }

        // A logon task can run in the narrow interval where SCM still reports
        // STOPPED but is about to begin the automatic service start.  Waiting
        // only for RUNNING/STOPPED would fire immediately on that current
        // STOPPED state and recreate the original race.  Instead, subscribe to
        // the next START_PENDING transition while stopped, then subscribe to
        // RUNNING or a terminal STOPPED transition once startup is underway.
        DWORD notifyMask = SERVICE_NOTIFY_RUNNING |
            SERVICE_NOTIFY_DELETE_PENDING;
        if (lastState == SERVICE_STOPPED) {
            notifyMask |= SERVICE_NOTIFY_START_PENDING;
        } else {
            notifyMask |= SERVICE_NOTIFY_STOPPED;
        }

        SERVICE_NOTIFYW notification = {};
        notification.dwVersion = SERVICE_NOTIFY_STATUS_CHANGE;
        notification.pfnNotifyCallback = service_status_change_callback;
        DWORD notifyResult = NotifyServiceStatusChangeW(
            svc.get(), notifyMask, &notification);
        if (notifyResult != ERROR_SUCCESS) {
            set_message(err, errSize,
                "Could not subscribe to Green Curve service readiness (error %lu)",
                notifyResult);
            return false;
        }

        DWORD remaining = (DWORD)(deadline - now);
        while (notification.dwNotificationTriggered == 0 &&
               notification.dwNotificationStatus == ERROR_SUCCESS) {
            DWORD waitResult = SleepEx(remaining, TRUE);
            if (waitResult == 0) {
                // The SERVICE_NOTIFY buffer is stack-owned and must remain
                // valid until delivery or cancellation. Close the service
                // handle explicitly while it is still in scope; relying on
                // return-time destruction would end the buffer lifetime first.
                svc.reset();
                set_message(err, errSize,
                    "Green Curve background service did not reach RUNNING within %lu seconds (last state=%lu service error=%lu)",
                    (unsigned long)(timeoutMs / 1000),
                    (unsigned long)lastState, (unsigned long)lastServiceError);
                return false;
            }
            if (waitResult != WAIT_IO_COMPLETION) {
                DWORD waitError = GetLastError();
                svc.reset();
                set_message(err, errSize,
                    "Waiting for Green Curve service readiness failed (wait=%lu error=%lu)",
                    waitResult, waitError);
                return false;
            }
            now = GetTickCount64();
            if (now >= deadline) {
                svc.reset();
                set_message(err, errSize,
                    "Green Curve background service did not reach RUNNING within %lu seconds (last state=%lu service error=%lu)",
                    (unsigned long)(timeoutMs / 1000),
                    (unsigned long)lastState, (unsigned long)lastServiceError);
                return false;
            }
            remaining = (DWORD)(deadline - now);
        }
        if (notification.dwNotificationStatus != ERROR_SUCCESS) {
            DWORD notificationError = notification.dwNotificationStatus;
            svc.reset();
            set_message(err, errSize,
                "Green Curve service readiness notification failed (error %lu)",
                notificationError);
            return false;
        }
        // Notifications are one-shot.  Loop through a fresh SCM status query
        // and subscription for START_PENDING -> RUNNING/STOPPED without
        // polling or sleeping between states.
    }
}

static bool service_client_logon_handoff(char* result, size_t resultSize) {
    char waitErr[256] = {};
    if (!wait_for_background_service_running_notification(120000, waitErr, sizeof(waitErr))) {
        set_message(result, resultSize, "%s", waitErr[0] ? waitErr : "Background service was not ready for logon handoff");
        debug_log("logon handoff: service readiness failed: %s\n", result && result[0] ? result : "unknown");
        return false;
    }

    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = SERVICE_CMD_LOGON_HANDOFF;
    request.applyOrigin = SERVICE_APPLY_ORIGIN_LOGON;
    request.callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request.callerPid, &request.callerSessionId);
    StringCchCopyA(request.source, ARRAY_COUNT(request.source), "scheduled task logon handoff");
    ServiceResponse response = {};
    char sendErr[256] = {};
    if (!service_send_request(&request, &response, 5000, sendErr, sizeof(sendErr))) {
        set_message(result, resultSize, "%s", sendErr[0] ? sendErr : "Could not notify the background service");
        debug_log("logon handoff: IPC failed: %s\n", result && result[0] ? result : "unknown");
        return false;
    }
    set_message(result, resultSize, "%s", response.message[0] ? response.message : "Logon handoff failed");
    bool ok = response.status == SERVICE_STATUS_OK;
    debug_log("logon handoff: service response ok=%d message=%s\n", ok ? 1 : 0,
        result && result[0] ? result : "<none>");
    return ok;
}

// Read a READY envelope and adopt its identity for the mutations that follow.
// A single round trip, no retry: callers that must tolerate a service still
// bringing the GPU up own that wait themselves.
static bool service_client_refresh_state_identity(const char* source,
    char* err, size_t errSize) {
    ServiceResponse stateResponse = {};
    if (!service_client_get_ready_state(&stateResponse, 5000,
            source && source[0] ? source : "client state identity",
            err, errSize)) return false;
    apply_ready_service_envelope_to_app(&stateResponse);
    return service_client_identity_complete(&g_syncClientStateIdentity);
}

static bool service_client_reset(char* result, size_t resultSize, ServiceSnapshot* snapshotOut) {
    ServiceRequest request = {};
    if (!service_client_build_reset_request(&request, result, resultSize))
        return false;
    // A Reset derives nothing from the published state — it is "return this
    // GPU to stock" — so unlike an Apply it may fetch the identity it needs
    // right here.  --service-remove reaches this with no preamble at all, and
    // without the fetch its reset went out unstamped and was refused, leaving
    // the GPU overclocked after an uninstall.
    if (!service_client_identity_complete(&g_syncClientStateIdentity)) {
        char identityErr[256] = {};
        if (!service_client_refresh_state_identity("client reset",
                identityErr, sizeof(identityErr))) {
            set_message(result, resultSize,
                "The background service did not report a ready GPU, so nothing was reset: %s",
                identityErr[0] ? identityErr : "no ready state was published");
            debug_log("service client reset: no stamped service state identity: %s\n",
                identityErr[0] ? identityErr : "unknown");
            return false;
        }
    }
    if (!service_client_stamp_mutation_preconditions(&request,
            &g_syncClientStateIdentity)) {
        set_message(result, resultSize,
            "The background service state could not be bound to this reset, so nothing was reset.");
        return false;
    }
    ServiceResponse response = {};
    bool ok = service_client_execute_mutation_request(&request, &response,
        result, resultSize);
    if (snapshotOut) *snapshotOut = response.snapshot;
    // Same rule as the apply path: an answer that publishes no state must not
    // be projected as "the service holds nothing".
    if (response.state.serviceInstanceId != 0) {
        g_app.serviceActiveDesiredValid = response.state.activeDesiredValid;
        if (response.state.activeDesiredValid)
            g_app.serviceActiveDesired = response.desired;
        else
            memset(&g_app.serviceActiveDesired, 0,
                sizeof(g_app.serviceActiveDesired));
        if ((response.state.validSections &
                SERVICE_STATE_SECTION_APPLIED_CONTROLS) != 0)
            apply_control_state_to_gui(&response.controlState);
    }
    return ok;
}

static bool is_safe_output_path(const char* path, char* err, size_t errSize,
                                char* resolvedOut = nullptr, size_t resolvedOutSize = 0) {
    if (resolvedOut && resolvedOutSize > 0) resolvedOut[0] = 0;
    if (!path || !path[0]) {
        set_message(err, errSize, "Empty output path");
        return false;
    }
    if (strchr(path, '*') || strchr(path, '?')) {
        set_message(err, errSize, "Output path contains wildcard characters");
        return false;
    }
    int colonCount = 0;
    for (const char* p = path; *p; ++p) {
        if (*p == ':') colonCount++;
    }
    if (colonCount > 1) {
        set_message(err, errSize, "Output path contains invalid colon characters");
        return false;
    }
    char absPath[MAX_PATH] = {};
    DWORD len = gc_GetFullPathNameUtf8(path, ARRAY_COUNT(absPath), absPath, nullptr);
    if (len == 0 || len >= ARRAY_COUNT(absPath)) {
        set_message(err, errSize, "Output path is invalid or too long");
        return false;
    }
    for (const char* p = absPath; *p; ++p) {
        if (*p == '<' || *p == '>' || *p == '"' || *p == '|') {
            set_message(err, errSize, "Output path contains invalid characters");
            return false;
        }
    }
    if (resolvedOut && resolvedOutSize > 0) {
        if (FAILED(StringCchCopyA(resolvedOut, resolvedOutSize, absPath))) {
            set_message(err, errSize, "Resolved output path is too long");
            return false;
        }
    }
    return true;
}

static bool service_client_write_file_command(DWORD command, const char* path, const char* source, char* result, size_t resultSize) {
    char resolvedPath[MAX_PATH] = {};
    if (path && path[0]) {
        char pathErr[256] = {};
        if (!is_safe_output_path(path, pathErr, sizeof(pathErr), resolvedPath, sizeof(resolvedPath))) {
            set_message(result, resultSize, "Path validation failed: %s", pathErr);
            return false;
        }
    }
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = command;
    request.callerPid = GetCurrentProcessId();
    ProcessIdToSessionId(request.callerPid, &request.callerSessionId);
    if (resolvedPath[0]) {
        // Send the client-resolved absolute path so the background service
        // does not resolve bare/relative filenames against System32.
        StringCchCopyA(request.path, ARRAY_COUNT(request.path), resolvedPath);
    }
    StringCchCopyA(request.source, ARRAY_COUNT(request.source), source && source[0] ? source : "client file command");
    ServiceResponse response = {};
    char err[256] = {};
    if (!service_send_request(&request, &response, 10000, err, sizeof(err))) {
        set_message(result, resultSize, "%s", err);
        return false;
    }
    set_message(result, resultSize, "%s", response.message[0] ? response.message : "Background service command failed");
    return response.status == SERVICE_STATUS_OK;
}

// Keep the GUI window painted and non-"hung" while a service install/start or
// elevated helper blocks the GUI thread for several seconds (up to
// ELEVATED_HELPER_TIMEOUT_MS). Without pumping, the window cannot service
// WM_PAINT, so occlusion-revealed regions show stale/garbage content and the DWM
// marks the window "not responding" (ghosting) — the visual corruption seen when
// starting/restarting the service with the window open.
//
// UiInputGuard disables the main window for the duration so the pumped messages
// cannot re-enter command handlers (same pattern a modal dialog uses); the window
// still repaints while disabled. In the service process (no window) it is inert.
struct UiInputGuard {
    HWND hwnd;
    bool disabled;
    UiInputGuard() : hwnd(g_app.hMainWnd), disabled(false) {
        if (hwnd && IsWindow(hwnd) && IsWindowEnabled(hwnd)) {
            EnableWindow(hwnd, FALSE);
            disabled = true;
        }
    }
    ~UiInputGuard() {
        if (disabled && hwnd && IsWindow(hwnd)) {
            EnableWindow(hwnd, TRUE);
        }
    }
    UiInputGuard(const UiInputGuard&) = delete;
    UiInputGuard& operator=(const UiInputGuard&) = delete;
};

// Wait up to timeoutMs for waitObject (optional) to signal while pumping the GUI
// message queue. Returns true iff the object signaled. With waitObject == nullptr
// it is a message-pumping sleep (returns false on timeout). Falls back to a plain
// wait when there is no GUI window (service process).
