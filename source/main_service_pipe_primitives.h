// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "service_pipe_access.h"

static ServiceOperationTracker g_serviceOperationTracker = {};
static bool g_serviceOperationTrackerLoaded = false;

static void ensure_service_operation_tracker_loaded() {
    if (g_serviceOperationTrackerLoaded) return;
    g_serviceOperationTrackerLoaded = true;
    if (!service_load_operation_record(&g_serviceOperationTracker)) {
        debug_log("service operation: no valid persisted result was loaded\n");
    }
}

class ServiceOperationRequestGuard {
public:
    ServiceOperationRequestGuard(const ServiceRequest* request,
        ServiceResponse* response, const char* commandName)
        : request_(request), response_(response), commandName_(commandName),
          started_(false), execute_(false), startedAt_(GetTickCount64()) {
        if (!request_ || !response_) return;
        ensure_service_operation_tracker_loaded();
        response_->operationId = request_->operationId;
        const ServiceOperationRecord* existing = nullptr;
        ServiceOperationBeginResult begin = service_operation_begin(
            &g_serviceOperationTracker, request_->operationId, &existing);
        if (begin == SERVICE_OPERATION_BEGIN_STARTED) {
            started_ = true;
            execute_ = true;
            response_->operationState = SERVICE_OPERATION_IN_PROGRESS;
            debug_log("service operation: id=%llu command=%s state=in-progress\n",
                (unsigned long long)request_->operationId,
                commandName_ ? commandName_ : "mutation");
            if (!service_store_operation_record(request_->operationId,
                    SERVICE_OPERATION_IN_PROGRESS, SERVICE_STATUS_ERROR,
                    SERVICE_OUTCOME_SEVERITY_ERROR, "operation started")) {
                debug_log("service operation: id=%llu could not persist in-progress correlation\n",
                    (unsigned long long)request_->operationId);
            }
            return;
        }
        if (begin == SERVICE_OPERATION_BEGIN_DUPLICATE && existing) {
            response_->operationState = existing->state;
            response_->status = existing->responseStatus;
            // The replay is the same answer, severity included: a retry after a
            // lost response must not read as cleaner than the original.
            response_->outcomeSeverity = existing->outcomeSeverity;
            StringCchCopyA(response_->message, ARRAY_COUNT(response_->message),
                existing->message[0] ? existing->message :
                (existing->state == SERVICE_OPERATION_IN_PROGRESS
                    ? "Operation is still in progress" : "Operation result cached"));
            debug_log("service operation: id=%llu command=%s deduplicated state=%u\n",
                (unsigned long long)request_->operationId,
                commandName_ ? commandName_ : "mutation",
                (unsigned int)existing->state);
            return;
        }
        response_->status = SERVICE_STATUS_ERROR;
        response_->operationState = SERVICE_OPERATION_OUTCOME_UNKNOWN;
        StringCchCopyA(response_->message, ARRAY_COUNT(response_->message),
            "Mutation request is missing a valid operation ID");
    }

    ~ServiceOperationRequestGuard() {
        if (!started_ || !request_ || !response_) return;
        // Resolve here rather than only at the write-out stamp: this is what
        // gets PERSISTED, so the record a later retry replays has to hold the
        // same severity the live answer carries.  The resolver is idempotent,
        // so the write-out stamp still runs harmlessly over it.
        response_->outcomeSeverity = service_response_resolve_outcome_severity(
            response_->status, response_->outcomeSeverity);
        service_operation_complete(&g_serviceOperationTracker,
            request_->operationId, response_->status,
            response_->outcomeSeverity, response_->message);
        response_->operationState = response_->status == SERVICE_STATUS_OK
            ? SERVICE_OPERATION_SUCCEEDED : SERVICE_OPERATION_FAILED;
        if (!service_store_operation_record(request_->operationId,
                response_->operationState, response_->status,
                response_->outcomeSeverity, response_->message)) {
            debug_log("service operation: id=%llu could not persist completion\n",
                (unsigned long long)request_->operationId);
        }
        debug_log("service operation: id=%llu command=%s state=%s severity=%s durationMs=%llu\n",
            (unsigned long long)request_->operationId,
            commandName_ ? commandName_ : "mutation",
            response_->status == SERVICE_STATUS_OK ? "succeeded" : "failed",
            service_outcome_severity_name(response_->outcomeSeverity),
            (unsigned long long)(GetTickCount64() - startedAt_));
    }

    bool execute() const { return execute_; }

private:
    const ServiceRequest* request_;
    ServiceResponse* response_;
    const char* commandName_;
    bool started_;
    bool execute_;
    ULONGLONG startedAt_;
};

static bool create_restricted_pipe_security_descriptor(PSECURITY_DESCRIPTOR* outSd) {
    *outSd = nullptr;
    // SYSTEM/Administrators have full access; authenticated local users may
    // connect, exchange messages and set the read mode, but not create pipe
    // instances (service_pipe_access.h).  Authorization remains server-side
    // after reading the request: session/PID/integrity checks own the
    // security decision.  A transition-scoped or rate-limited listener must
    // not depend on resolving an SID before this point; the 2026-08-22 live
    // regression showed that turning availability into a prerequisite makes
    // every GUI request unreliable.
    const WCHAR* sddl = SERVICE_PIPE_SDDL;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, outSd, nullptr) == FALSE) {
        debug_log("pipe_server: failed building pipe security descriptor (error %lu)\n", GetLastError());
        *outSd = nullptr;
        return false;
    }
    return true;
}

// The historical single-handle CAS-close helper (service_close_owned_pipe)
// was replaced by the fixed per-worker slot scheme in
// main_service_pipe_listener.cpp: every worker atomically publishes its current
// instance handle, unpublishes before closing, and the watchdog reclaims the
// slot of a VEH-killed worker. Exactly one side ever wins the close.

static HANDLE g_servicePipeReadyEvent = nullptr;
static volatile LONG g_servicePipeStartupError = ERROR_IO_PENDING;

// Reject cheaply before spending the full request deadline on a connection that
// no command could authorize.  The scheduled handoff may arrive before its
// session is WTS-active, so active-session state intentionally remains a
// per-command decision; medium integrity, however, is required by every command
// and can be checked without trusting any payload bytes.
