// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Getter-only cases, included inside the serialized daemon command switch.
case SERVICE_CMD_CAPTURE_CURRENT:
    daemon_handle_capture(ctl, req, resp);
    break;
case SERVICE_CMD_GET_ACTIVE_DESIRED:
    if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
    resp->status = SERVICE_STATUS_OK;
    break;
case SERVICE_CMD_GET_OPERATION_RESULT: {
    resp->operationId = req->operationId;
    const ServiceOperationRecord* record = service_operation_find(
        &ctl.operationTracker, req->operationId);
    if (!record) {
        resp->status = SERVICE_STATUS_ERROR;
        resp->operationState = SERVICE_OPERATION_OUTCOME_UNKNOWN;
        gc_strlcpy(resp->message, sizeof(resp->message),
            "operation outcome is unknown to this daemon generation");
    } else {
        resp->status = record->responseStatus;
        resp->operationState = record->state;
        resp->outcomeSeverity = record->outcomeSeverity;
        gc_strlcpy(resp->message, sizeof(resp->message),
            record->message[0] ? record->message : "operation result available");
    }
    if (daemon_active_intent_on_served(ctl)) resp->desired = ctl.activeDesired;
    populate_snapshot(ctl, &resp->snapshot, &resp->controlState);
    break;
}
