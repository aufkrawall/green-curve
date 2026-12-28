// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// One meaning of ServiceRequest.targetGpu on both platforms (protocol v42):
// the command route table, the shared wire rule, the step-3 serving decision
// and the matcher both dispatchers use. Codes 15600-15629, 15637-15638, 15641-15646.

#include "gpu_core.h"
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {

GpuAdapterInfo route_test_gpu(unsigned int bus) {
    GpuAdapterInfo gpu = {};
    gpu.valid = true;
    gpu.pciInfoValid = true;
    gpu.deviceId = 0x1E07;
    gpu.subSystemId = 0x12FF10DE;
    gpu.pciRevisionId = 0xA1;
    gpu.pciBus = bus;
    gpu.nvapiIndex = bus;
    gpu.nvmlIndex = bus;
    snprintf(gpu.name, sizeof(gpu.name), "%s", "NVIDIA GeForce RTX 2080 Ti");
    return gpu;
}

ServiceRequest route_test_request(gc_u32 command) {
    ServiceRequest request = {};
    request.magic = SERVICE_PROTOCOL_MAGIC;
    request.version = SERVICE_PROTOCOL_VERSION;
    request.command = command;
    request.callerPid = 4242;
    return request;
}

}  // namespace

int run_service_gpu_route_tests() {
    // The table: every command has exactly one class, independent of platform.
    struct Row { gc_u32 command; ServiceGpuRoute route; };
    const Row rows[] = {
        {SERVICE_CMD_PING, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_GET_SNAPSHOT, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_GET_TELEMETRY, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_APPLY, SERVICE_GPU_ROUTE_REQUIRED},
        {SERVICE_CMD_RESET, SERVICE_GPU_ROUTE_REQUIRED},
        {SERVICE_CMD_GET_ACTIVE_DESIRED, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_WRITE_LOG_SNAPSHOT, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_WRITE_JSON_SNAPSHOT, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_WRITE_PROBE_REPORT, SERVICE_GPU_ROUTE_OPTIONAL},
        {SERVICE_CMD_LOGON_HANDOFF, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_GET_OPERATION_RESULT, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_GET_STARTUP_POLICY, SERVICE_GPU_ROUTE_POLICY},
        {SERVICE_CMD_SET_STARTUP_POLICY, SERVICE_GPU_ROUTE_POLICY},
        {SERVICE_CMD_REFRESH_STARTUP_PROFILE, SERVICE_GPU_ROUTE_POLICY},
        {SERVICE_CMD_RESUME_RESTORE, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_GET_UPDATE_STATE, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_CHECK_FOR_UPDATE, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_INSTALL_UPDATE, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_SET_UPDATE_POLICY, SERVICE_GPU_ROUTE_MACHINE},
        {SERVICE_CMD_CAPTURE_CURRENT, SERVICE_GPU_ROUTE_OPTIONAL},
    };
    unsigned int covered = 0;
    for (const Row& row : rows) {
        if (service_command_gpu_route(row.command) != row.route) return 15600;
        ++covered;
    }
    // A new command must be classified here, not fall through unnoticed.
    if (covered != SERVICE_CMD_CAPTURE_CURRENT - SERVICE_CMD_PING + 1) return 15601;

    // The wire rule: a machine-wide command refuses a target; every routed
    // command accepts one. Built from otherwise-valid requests.
    const GpuAdapterInfo served = route_test_gpu(0x21);
    const GpuAdapterInfo other = route_test_gpu(0x4B);
    for (gc_u32 command : {SERVICE_CMD_PING, SERVICE_CMD_GET_UPDATE_STATE,
                           SERVICE_CMD_CHECK_FOR_UPDATE, SERVICE_CMD_RESUME_RESTORE}) {
        ServiceRequest request = route_test_request(command);
        if (!validate_service_request_for_ipc(&request)) return 15602;
        request.targetGpu = served;
        if (validate_service_request_for_ipc(&request)) return 15603;
    }
    ServiceRequest logon = route_test_request(SERVICE_CMD_LOGON_HANDOFF);
    logon.applyOrigin = SERVICE_APPLY_ORIGIN_LOGON;
    if (!validate_service_request_for_ipc(&logon)) return 15604;
    logon.targetGpu = served;
    const char* logonReason = service_request_reject_reason(&logon);
    if (!logonReason || strcmp(logonReason, "machine-wide command carries a target GPU"))
        return 15605;
    for (gc_u32 command : {SERVICE_CMD_GET_SNAPSHOT, SERVICE_CMD_GET_TELEMETRY,
                           SERVICE_CMD_GET_ACTIVE_DESIRED, SERVICE_CMD_WRITE_LOG_SNAPSHOT,
                           SERVICE_CMD_WRITE_JSON_SNAPSHOT, SERVICE_CMD_WRITE_PROBE_REPORT}) {
        ServiceRequest request = route_test_request(command);
        request.targetGpu = other;
        if (!validate_service_request_for_ipc(&request)) return 15606;
    }
    ServiceRequest capture = route_test_request(SERVICE_CMD_CAPTURE_CURRENT);
    capture.captureDomains = 1;
    capture.targetGpu = other;
    if (!validate_service_request_for_ipc(&capture)) return 15607;
    // An operation result is looked up by its id alone, whichever GPU it wrote.
    ServiceRequest operation = route_test_request(SERVICE_CMD_GET_OPERATION_RESULT);
    operation.operationId = 77;
    if (!validate_service_request_for_ipc(&operation)) return 15608;
    operation.targetGpu = other;
    if (validate_service_request_for_ipc(&operation)) return 15638;
    // The daemon-wide boot policy keeps its own target rules: PROFILE names
    // its binding, the other modes carry none, and a refresh may name the
    // card its stored binding must be; an attachment must be complete.
    ServiceRequest none = route_test_request(SERVICE_CMD_SET_STARTUP_POLICY);
    none.startupMode = SERVICE_STARTUP_POLICY_NONE;
    if (!validate_service_request_for_ipc(&none)) return 15609;
    none.targetGpu = served;
    if (validate_service_request_for_ipc(&none)) return 15610;
    ServiceRequest refresh = route_test_request(SERVICE_CMD_REFRESH_STARTUP_PROFILE);
    refresh.profileSlot = 1;
    refresh.targetGpu = served;
    if (!validate_service_request_for_ipc(&refresh)) return 15611;
    refresh.expectedServiceInstanceId = 3;
    refresh.expectedGpuGeneration = 4;
    if (validate_service_request_for_ipc(&refresh)) return 15612;
    refresh.expectedTopologySignature = 5;
    if (!validate_service_request_for_ipc(&refresh)) return 15613;
    ServiceRequest getPolicy = route_test_request(SERVICE_CMD_GET_STARTUP_POLICY);
    getPolicy.targetGpu = served;
    const char* getPolicyReason = service_request_reject_reason(&getPolicy);
    if (validate_service_request_for_ipc(&getPolicy) || !getPolicyReason ||
        strcmp(getPolicyReason, "startup policy query carries a target GPU")) return 15637;

    // The matcher: a route must resolve to exactly one live adapter, the
    // served one. An absent route addresses the served GPU; nothing is
    // addressed when nothing is served; another location is another GPU even
    // for the identical model; identical cards at an unknown location are
    // ambiguous and never resolved by guessing.
    const GpuAdapterInfo none_gpu = {};
    GpuAdapterInfo live[3] = {served, other, route_test_gpu(0x65)};
    if (!service_gpu_route_addresses(none_gpu, live, 2, 0)) return 15614;
    if (service_gpu_route_addresses(served, live, 2, -1) ||
        service_gpu_route_addresses(none_gpu, live, 2, -1)) return 15615;
    if (service_gpu_route_addresses(served, live, 2, 2)) return 15616;
    if (!service_gpu_route_addresses(served, live, 2, 0)) return 15617;
    if (service_gpu_route_addresses(other, live, 2, 0) ||
        !service_gpu_route_addresses(other, live, 2, 1)) return 15618;
    GpuAdapterInfo renamed = served;
    snprintf(renamed.name, sizeof(renamed.name), "%s", "renamed by the driver");
    renamed.nvapiIndex = 7;
    if (!service_gpu_route_addresses(renamed, live, 2, 0)) return 15619;
    GpuAdapterInfo noPci = served;
    noPci.pciInfoValid = false;
    if (service_gpu_route_addresses(noPci, live, 2, 0)) return 15620;
    if (gpu_adapter_route_index(&live[2], live, 2) != -1) return 15621;
    GpuAdapterInfo twins[2] = {served, served};
    twins[0].pciBus = twins[1].pciBus = 0;
    twins[1].nvapiIndex = twins[1].nvmlIndex = 9;
    GpuAdapterInfo twinRoute = twins[0];
    if (gpu_adapter_route_index(&twinRoute, twins, 2) != -1 ||
        service_gpu_route_addresses(twinRoute, twins, 2, 0)) return 15629;

    // The step-3 serving decision.
    if (service_gpu_route_disposition(SERVICE_CMD_GET_SNAPSHOT, true, false) !=
            SERVICE_GPU_ROUTE_SELECT) return 15622;
    if (service_gpu_route_disposition(SERVICE_CMD_GET_SNAPSHOT, false, false) !=
            SERVICE_GPU_ROUTE_SERVE) return 15623;
    for (gc_u32 command : {SERVICE_CMD_APPLY, SERVICE_CMD_RESET})
        if (service_gpu_route_disposition(command, true, false) !=
                SERVICE_GPU_ROUTE_BOUND) return 15624;
    for (gc_u32 command : {SERVICE_CMD_GET_TELEMETRY, SERVICE_CMD_GET_ACTIVE_DESIRED,
                           SERVICE_CMD_WRITE_LOG_SNAPSHOT, SERVICE_CMD_WRITE_JSON_SNAPSHOT,
                           SERVICE_CMD_WRITE_PROBE_REPORT, SERVICE_CMD_CAPTURE_CURRENT}) {
        if (service_gpu_route_disposition(command, true, false) !=
                SERVICE_GPU_ROUTE_NOT_SERVED) return 15625;
        if (service_gpu_route_disposition(command, true, true) !=
                SERVICE_GPU_ROUTE_SERVE) return 15626;
        if (service_gpu_route_disposition(command, false, false) !=
                SERVICE_GPU_ROUTE_SERVE) return 15627;
    }
    // A routed answer must describe the GPU it was routed to (15641-15643):
    // a retarget between the route gate and the handler leaves an OK answer
    // published for another card, which the dispatcher then refuses.
    ServiceRequest routedTelemetry = route_test_request(SERVICE_CMD_GET_TELEMETRY);
    routedTelemetry.targetGpu = served;
    static ServiceResponse answer;
    answer = ServiceResponse{};
    answer.status = SERVICE_STATUS_OK;
    answer.state.validSections = SERVICE_STATE_SECTION_ADAPTER_IDENTITY;
    answer.snapshot.adapterCount = 2;
    answer.snapshot.adapters[0] = served;
    answer.snapshot.adapters[1] = other;
    answer.snapshot.selectedAdapterIndex = 0;
    if (service_gpu_route_answer_mismatch(routedTelemetry, answer)) return 15641;
    answer.snapshot.selectedAdapterIndex = 1;
    if (!service_gpu_route_answer_mismatch(routedTelemetry, answer)) return 15642;
    // Not routed, not OK, or a command with its own binding: nothing to check.
    ServiceRequest unrouted = route_test_request(SERVICE_CMD_GET_TELEMETRY);
    ServiceRequest stateRead = routedTelemetry;
    stateRead.command = SERVICE_CMD_GET_SNAPSHOT;
    ServiceResponse failed = answer;
    failed.status = SERVICE_STATUS_ERROR;
    if (service_gpu_route_answer_mismatch(unrouted, answer) ||
        service_gpu_route_answer_mismatch(stateRead, answer) ||
        service_gpu_route_answer_mismatch(routedTelemetry, failed)) return 15643;

    // Machine-wide commands and the daemon-wide policy are never route-refused:
    // the validator already refused a stray target, and a policy binding is
    // checked by its own handler against live adapters.
    for (gc_u32 command : {SERVICE_CMD_PING, SERVICE_CMD_GET_OPERATION_RESULT,
                           SERVICE_CMD_SET_STARTUP_POLICY, SERVICE_CMD_REFRESH_STARTUP_PROFILE})
        if (service_gpu_route_disposition(command, true, false) !=
                SERVICE_GPU_ROUTE_SERVE) return 15628;

    // Restricted shared-slot Apply: an untargeted request adopts the
    // administrator-published GPU, a matching request proceeds, and a request
    // naming another GPU (or an unlocated twin) is refused (15644-15646).
    if (!service_gpu_route_matches_published_binding(none_gpu, served, live, 2) ||
        !service_gpu_route_matches_published_binding(served, served, live, 2) ||
        service_gpu_route_matches_published_binding(served, none_gpu, live, 2)) return 15644;
    if (service_gpu_route_matches_published_binding(other, served, live, 2)) return 15645;
    GpuAdapterInfo unlocated = served;
    unlocated.pciBus = 0;
    if (service_gpu_route_matches_published_binding(unlocated, served, live, 2) ||
        !service_gpu_route_matches_published_binding(unlocated, served, live, 1)) return 15646;
    GpuAdapterInfo noPciA = noPci, noPciB = noPci;
    noPciA.nvapiIndex = 0;
    noPciB.nvapiIndex = 1;
    if (!service_gpu_route_matches_published_binding(noPciA, noPciA, &noPciA, 1) ||
        service_gpu_route_matches_published_binding(noPciB, noPciA, &noPciA, 1) ||
        service_gpu_route_matches_published_binding(noPciA, noPciA, live, 2)) return 15646;

    // 15652: authorized shared-slot GET_SNAPSHOT selection wire rule: coherent
    // shared-slot metadata is accepted on GET_SNAPSHOT (with or without targetGpu
    // and with or without INTERACTIVE), while malformed slots, other read-only
    // commands, or extra mutation fields are rejected.
    ServiceRequest snapSlot = route_test_request(SERVICE_CMD_GET_SNAPSHOT);
    if (service_request_set_shared_slot_select(&snapSlot, 0, &other) ||
        service_request_set_shared_slot_select(&snapSlot, CONFIG_NUM_SLOTS + 1, &other) ||
        !service_request_set_shared_slot_select(&snapSlot, 2, nullptr) ||
        !service_request_shared_slot_coherent(&snapSlot) ||
        !validate_service_request_for_ipc(&snapSlot)) return 15652;
    snapSlot.targetGpu = other;
    snapSlot.flags |= SERVICE_REQUEST_FLAG_INTERACTIVE;
    if (!validate_service_request_for_ipc(&snapSlot)) return 15652;
    ServiceRequest badSnap = snapSlot;
    badSnap.profileSlot = 1;
    if (validate_service_request_for_ipc(&badSnap)) return 15652;
    badSnap = snapSlot;
    badSnap.profileSource = SERVICE_PROFILE_SOURCE_USER_SLOT;
    if (validate_service_request_for_ipc(&badSnap)) return 15652;
    badSnap = snapSlot;
    badSnap.operationId = 55;
    if (validate_service_request_for_ipc(&badSnap)) return 15652;
    badSnap = snapSlot;
    badSnap.command = SERVICE_CMD_GET_TELEMETRY;
    if (validate_service_request_for_ipc(&badSnap)) return 15652;

    // 15653: SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY allows topologySignature==0
    // on SERVICE_CMD_RESET when operationId + base preconditions + targetGpu
    // are valid; plain Reset without the flag still rejects topologySignature==0,
    // and non-Reset commands reject the flag.
    ServiceRequest ownedReset = route_test_request(SERVICE_CMD_RESET);
    ownedReset.flags = SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    ownedReset.operationId = 42;
    ownedReset.expectedServiceInstanceId = 1;
    ownedReset.expectedGpuGeneration = 2;
    ownedReset.expectedTopologySignature = 0;
    ownedReset.targetGpu = served;
    if (!validate_service_request_for_ipc(&ownedReset)) return 15653;
    ServiceRequest badOwned = ownedReset;
    badOwned.flags = 0u;
    if (validate_service_request_for_ipc(&badOwned)) return 15653;
    badOwned = ownedReset;
    badOwned.flags = SERVICE_REQUEST_FLAG_INTERACTIVE | SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY;
    if (validate_service_request_for_ipc(&badOwned)) return 15653;
    badOwned = ownedReset;
    badOwned.targetGpu.valid = false;
    if (validate_service_request_for_ipc(&badOwned)) return 15653;
    badOwned = ownedReset;
    badOwned.command = SERVICE_CMD_APPLY;
    badOwned.applyOrigin = SERVICE_APPLY_ORIGIN_GUI;
    badOwned.desired.hasPowerLimit = 1;
    badOwned.desired.powerLimitPct = 85;
    if (validate_service_request_for_ipc(&badOwned)) return 15653;
    return 0;
}

#ifdef GC_GPU_ROUTE_TEST_MAIN
int main() {
    const int failure = run_service_gpu_route_tests();
    printf("service GPU route regression: %d\n", failure);
    return failure;
}
#endif
