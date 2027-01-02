// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Ownership marker and the once-per-crash handback (ownership_handback_policy.h).
//
// The marker is written durably at the same pre-write boundary that already
// invalidates the stability proof, and removed only by a successful reset to
// stock (graceful stop or explicit Reset).  Finding it at startup is the
// evidence that the previous instance of this service died while owning GPU
// state.  The handback returns that state to the driver exactly once:
//   - the lifecycle worker runs it as soon as the GPU is ready;
//   - any other hardware write that arrives first runs it before itself, so
//     nothing is ever layered over a dead instance's half-owned state.

#include "ownership_handback_policy.h"
#include "fan_runtime_policy.h"

static volatile LONG g_serviceOwnershipMarkerCommitted = 0;
static GpuAdapterInfo g_serviceOwnershipMarkerTarget = {};
static gc_u32 g_serviceOwnershipGraphicsSurfaces = 0;
static unsigned int g_serviceOwnershipOwnedFanCount = 0;
// Guarded by the runtime lock.
static OwnershipHandbackScope g_serviceHandbackPendingScope =
    OWNERSHIP_HANDBACK_SCOPE_NONE;
static ServiceOwnershipMarker g_serviceHandbackMarker = {};
static volatile LONG g_serviceHandbackPending = 0;
// Set while the handback itself writes, so its own reset does not re-stamp the
// marker (which would clear the in-flight flag the crash-loop guard relies on).
static bool g_serviceHandbackRunning = false;
static void service_ownership_handback_finish_locked();

#include "main_service_session_note.cpp"

// A marker is on disk for this process's writes or for a pending handback.
// Lock-free: the SCM control handler asks before a suspend.
static bool service_session_marker_outstanding() {
    return InterlockedExchangeAdd(&g_serviceOwnershipMarkerCommitted, 0) != 0 ||
        InterlockedExchangeAdd(&g_serviceHandbackPending, 0) != 0;
}

static bool service_ownership_marker_path(char* out, size_t outSize) {
    if (!out || outSize == 0) return false;
    char dir[MAX_PATH] = {};
    if (!resolve_service_machine_data_dir(dir, sizeof(dir))) return false;
    return SUCCEEDED(StringCchPrintfA(out, outSize,
        "%s\\service_ownership_marker.bin", dir));
}

static bool service_ownership_marker_store(const ServiceOwnershipMarker* marker) {
    if (!service_ownership_marker_valid(marker)) return false;
    char path[MAX_PATH] = {};
    if (!service_ownership_marker_path(path, sizeof(path))) return false;
    char pathErr[256] = {};
    if (!ensure_parent_directory_for_file(path, pathErr, sizeof(pathErr))) {
        debug_log("ownership marker: cannot create directory: %s\n",
            pathErr[0] ? pathErr : "unknown error");
        return false;
    }
    char tempPath[MAX_PATH] = {};
    if (FAILED(StringCchPrintfA(tempPath, ARRAY_COUNT(tempPath), "%s.tmp.%lu.%llu",
            path, (unsigned long)GetCurrentProcessId(),
            (unsigned long long)GetTickCount64()))) return false;
    HANDLE h = gc_CreateFileUtf8(tempPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        debug_log("ownership marker: temp create failed (error=%lu)\n", GetLastError());
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(h, marker, sizeof(*marker), &written, nullptr) &&
        written == sizeof(*marker) && FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (ok) {
        ok = gc_MoveFileExUtf8(tempPath, path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!ok) {
        debug_log("ownership marker: commit failed (error=%lu)\n", GetLastError());
        gc_DeleteFileUtf8(tempPath);
    }
    return ok;
}

// 0 = absent, 1 = valid, -1 = present but unreadable/corrupt.
static int service_ownership_marker_load(ServiceOwnershipMarker* out) {
    memset(out, 0, sizeof(*out));
    char path[MAX_PATH] = {};
    if (!service_ownership_marker_path(path, sizeof(path))) return -1;
    HANDLE h = gc_CreateFileUtf8(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return 0;
        debug_log("ownership marker: unreadable (error=%lu)\n", error);
        return -1;
    }
    DWORD read = 0;
    BYTE bytes[sizeof(ServiceOwnershipMarker)]{};
    BYTE trailing = 0;
    DWORD trailingRead = 0;
    bool ok = ReadFile(h, bytes, sizeof(bytes), &read, nullptr) &&
        ReadFile(h, &trailing, sizeof(trailing), &trailingRead, nullptr) &&
        trailingRead == 0;
    CloseHandle(h);
    if (!ok || !service_ownership_marker_decode(bytes, read, out)) {
        memset(out, 0, sizeof(*out));
        return -1;
    }
    return 1;
}

static bool service_ownership_marker_clear(const char* reason) {
    InterlockedExchange(&g_serviceOwnershipMarkerCommitted, 0);
    memset(&g_serviceOwnershipMarkerTarget, 0, sizeof(g_serviceOwnershipMarkerTarget));
    g_serviceOwnershipGraphicsSurfaces = 0;
    g_serviceOwnershipOwnedFanCount = 0;
    g_app.persistedOwnedFanCount = 0;
    char path[MAX_PATH] = {};
    if (!service_ownership_marker_path(path, sizeof(path))) return false;
    bool ok = gc_DeleteFileUtf8(path) != FALSE;
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) {
        return true;
    }
    debug_log("ownership marker: %s (%s)\n",
        ok ? "retired" : "could not be retired",
        reason && reason[0] ? reason : "unspecified");
    return ok;
}

// Whether this process has committed the marker for GPU state it wrote (or is
// writing).  Lock-free: read by the poisoned-runtime exit, which may not wait.
static bool service_ownership_marker_committed() {
    return InterlockedExchangeAdd(&g_serviceOwnershipMarkerCommitted, 0) != 0;
}

static bool service_ownership_current_target(GpuAdapterInfo* out) {
    memset(out, 0, sizeof(*out));
    if (g_app.selectedGpu.valid) {
        *out = g_app.selectedGpu;
    } else if (g_app.selectedGpuIndex < g_app.adapterCount &&
               g_app.adapters[g_app.selectedGpuIndex].valid) {
        *out = g_app.adapters[g_app.selectedGpuIndex];
    }
    return out->valid != 0;
}

static void service_ownership_marker_note_owned_fans(unsigned int count) {
    if (!app_is_service_process() || count == 0) return;
    if (count > MAX_GPU_FANS) count = MAX_GPU_FANS;
    if (g_serviceHandbackRunning) {
        if (count <= g_serviceHandbackMarker.ownedFanCount || !g_serviceHandbackMarker.targetGpu.valid) return;
        g_serviceHandbackMarker.ownedFanCount = count;
        g_app.persistedOwnedFanCount = count;
        ServiceOwnershipMarker updated = g_serviceHandbackMarker;
        if (!service_ownership_marker_store(&updated)) {
            debug_log("ownership marker: could not persist handback ownedFanCount=%u\n", count);
        }
        return;
    }
    if (InterlockedExchangeAdd(&g_serviceOwnershipMarkerCommitted, 0) == 0 ||
        count <= g_serviceOwnershipOwnedFanCount || !g_serviceOwnershipMarkerTarget.valid) return;
    ServiceBootIdentity boot = {};
    if (!service_query_boot_identity(&boot)) return;
    ServiceOwnershipMarker marker = {};
    service_ownership_marker_initialize(&marker, boot, &g_serviceOwnershipMarkerTarget);
    marker.graphicsControlSurfaces = g_serviceOwnershipGraphicsSurfaces;
    marker.ownedFanCount = count;
    if (service_ownership_marker_store(&marker)) {
        g_serviceOwnershipOwnedFanCount = count;
        g_app.persistedOwnedFanCount = count;
        debug_log("ownership marker: recorded ownedFanCount=%u\n", count);
    } else {
        debug_log("ownership marker: could not persist ownedFanCount=%u\n", count);
    }
}

// The pre-write boundary.  Fail closed like the proof invalidation beside it:
// a write whose ownership cannot be recorded is a write a crash could strand.
static bool service_ownership_marker_ensure_before_write(bool forReset) {
    if (!app_is_service_process() || g_serviceHandbackRunning) return true;
    g_app.onOwnedFanCount = &service_ownership_marker_note_owned_fans;
    // A note that this session ended in order no longer holds once it writes.
    service_session_note_sync("hardware write");
    bool namedResetTakeover = false;
    if (InterlockedExchangeAdd(&g_serviceHandbackPending, 0) != 0) {
        if (g_serviceHandbackMarker.graphicsControlSurfaces) {
            if (!forReset || !service_ownership_handback_superseded_by_reset_locked()) {
                debug_log("graphics recovery: inherited named controls remain pending; refusing a superseding write\n");
                return false;
            }
            namedResetTakeover = true;
        } else {
            // Legacy pending markers keep their established takeover policy.
            debug_log("ownership handback: superseded by a newer hardware write before it could run\n");
            service_ownership_handback_finish_locked();
        }
    }
    GpuAdapterInfo target = {};
    service_ownership_current_target(&target);
    if (!namedResetTakeover && InterlockedExchangeAdd(&g_serviceOwnershipMarkerCommitted, 0) != 0 &&
        (!target.valid || !g_serviceOwnershipMarkerTarget.valid ||
         gpu_adapter_has_same_pci_identity(&target, &g_serviceOwnershipMarkerTarget))) {
        return true;
    }
    ServiceBootIdentity boot = {};
    if (!service_query_boot_identity(&boot)) {
        debug_log("ownership marker: boot identity unavailable; refusing the hardware write\n");
        return false;
    }
    ServiceOwnershipMarker marker = {};
    service_ownership_marker_initialize(&marker, boot, target.valid ? &target : nullptr);
    marker.graphicsControlSurfaces = g_app.gpuOffsetRecoverySurfaces;
    const bool sameTargetAsOld = target.valid && g_serviceOwnershipMarkerTarget.valid &&
        gpu_adapter_has_same_pci_identity(&target, &g_serviceOwnershipMarkerTarget);
    marker.ownedFanCount = sameTargetAsOld ? g_serviceOwnershipOwnedFanCount : 0u;
    if (!service_ownership_marker_store(&marker)) {
        debug_log("ownership marker: could not be committed; refusing the hardware write"
                  " (a crash after it could not be handed back)\n");
        return false;
    }
    g_serviceOwnershipMarkerTarget = target;
    g_serviceOwnershipGraphicsSurfaces = marker.graphicsControlSurfaces;
    g_serviceOwnershipOwnedFanCount = marker.ownedFanCount;
    g_app.persistedOwnedFanCount = marker.ownedFanCount;
    InterlockedExchange(&g_serviceOwnershipMarkerCommitted, 1);
    if (namedResetTakeover) service_ownership_handback_finish_locked();
    // A session already suspending or shutting down notes the new marker too.
    service_session_note_sync("marker committed");
    debug_log("ownership marker: committed before the first hardware write (target=%s)\n",
        target.valid && target.name[0] ? target.name : "<current selection>");
    return true;
}

static bool service_ownership_marker_note_graphics_surface_before_write(gc_u32 surface) {
    if (!app_is_service_process()) return true;
    const gc_u32 bit = graphics_scalar_recovery_bit(surface);
    if (!bit) return false;
    if (g_serviceHandbackRunning)
        return (g_serviceHandbackMarker.graphicsControlSurfaces & bit) != 0;
    if (!service_ownership_marker_ensure_before_write()) return false;
    return graphics_scalar_recovery_prepare(g_serviceOwnershipGraphicsSurfaces, surface, [&](gc_u32 mask) {
        ServiceBootIdentity boot{};
        if (!g_serviceOwnershipMarkerTarget.valid || !service_query_boot_identity(&boot)) {
            debug_log("graphics recovery: target or boot binding unavailable; refusing named control surface=%u\n", (unsigned)surface);
            return false;
        }
        ServiceOwnershipMarker marker{};
        service_ownership_marker_initialize(&marker, boot, &g_serviceOwnershipMarkerTarget);
        marker.graphicsControlSurfaces = mask;
        marker.ownedFanCount = g_serviceOwnershipOwnedFanCount;
        if (!service_ownership_marker_store(&marker)) {
            debug_log("graphics recovery: durable preparation failed surface=%u; refusing named control\n", (unsigned)surface);
            return false;
        }
        debug_log("graphics recovery: durable control coverage=0x%X before surface=%u\n", (unsigned)mask, (unsigned)surface);
        return true;
    });
}

// Startup, file I/O only, before RUNNING.  Decides; never writes hardware.
static void service_ownership_handback_prepare_at_startup(bool controlledRecoveryValidated) {
    ServiceOwnershipMarker marker = {};
    int loaded = service_ownership_marker_load(&marker);
    ServiceBootIdentity currentBoot = {};
    bool bootKnown = service_query_boot_identity(&currentBoot);
    OwnershipHandbackInputs in = {};
    in.markerPresent = loaded != 0;
    in.markerValid = loaded == 1;
    in.currentBootKnown = bootKnown;
    in.sameBoot = loaded == 1 && bootKnown &&
        service_boot_identity_equal(marker.bootIdentity, currentBoot);
    in.previousAttempts = loaded == 1 ? (unsigned int)marker.handbackAttempts : 0u;
    const ServiceSessionNote endNote =
        service_session_note_read_at_startup(marker.bootIdentity);
    OwnershipHandbackPlan plan = ownership_handback_plan(in,
        ownership_handback_windows_start_scope(controlledRecoveryValidated));
    if (plan.verdict == OWNERSHIP_HANDBACK_NO_MARKER) {
        service_session_note_sync("no marker at startup");
        debug_log("ownership handback: no marker; the previous instance returned what it owned\n");
        return;
    }
    // Whether the marker names a boot at all: records written before
    // 2026-12-24 carry the boot-invariant BootIdentifier.
    const bool markerBootToken = loaded == 1 &&
        service_boot_identity_is_session_token(marker.bootIdentity);
    debug_log("ownership handback: previous instance left GPU state it owned;"
              " verdict=%s scope=%s markerValid=%d bootKnown=%d sameBoot=%d"
              " markerBootToken=%d sessionNote=%s previousAttempts=%u/%u retry=%d controlledRecovery=%d\n",
        ownership_handback_verdict_name(plan.verdict),
        ownership_handback_scope_name(plan.scope), in.markerValid ? 1 : 0,
        in.currentBootKnown ? 1 : 0, in.sameBoot ? 1 : 0, markerBootToken ? 1 : 0,
        service_session_note_name(endNote), in.previousAttempts, (unsigned int)OWNERSHIP_HANDBACK_MAX_ATTEMPTS,
        plan.retry ? 1 : 0, controlledRecoveryValidated ? 1 : 0);
    if (ownership_handback_other_boot_pauses_auto_restore(plan, markerBootToken, endNote)) {
        // The previous Windows session ended while these settings were
        // applied (ownership_handback_policy.h): do not apply them again at
        // the next logon without the user asking.
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_AUTOMATIC_APPLY_FAILED,
            "the previous Windows session ended while Green Curve's settings were applied");
        char logErr[256] = {};
        write_error_report_log("Automatic profile restore paused after Windows stopped unexpectedly",
            "The previous Windows session ended without an orderly shutdown (for example"
            " a crash, a power loss or a forced restart) while Green Curve's settings"
            " were applied. The cause is not known, so"
            " the settings are not applied again automatically: if they caused it,"
            " that would repeat at every logon. Press Apply in Green Curve to apply"
            " them and re-enable automatic restore.", logErr, sizeof(logErr));
        debug_log("ownership handback: previous boot ended with settings applied;"
                  " automatic restore paused until an explicit Apply\n");
    } else if (plan.verdict == OWNERSHIP_HANDBACK_DISCARD_OTHER_BOOT &&
               endNote != SERVICE_SESSION_NOTE_NONE) {
        debug_log("ownership handback: the marker's session was %s when it was last seen,"
                  " not crashed; automatic restore stays on\n", service_session_note_name(endNote));
    }
    if (plan.verdict == OWNERSHIP_HANDBACK_GIVE_UP_PREVIOUS_ATTEMPT_DIED) {
        // Tells the GUI to ask the user for a Reset (protocol v28).
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE,
            "every allowed handback attempt died before returning the GPU state");
        char logErr[256] = {};
        write_error_report_log("Returning GPU settings to stock was abandoned",
            "The background service stopped unexpectedly, and each attempt to"
            " return the GPU to stock afterwards stopped or hung as well. It did"
            " not try again, to avoid a restart loop. Use Reset in Green Curve to"
            " return the GPU to stock.", logErr, sizeof(logErr));
    }
    if (plan.deleteMarker) {
        // The note goes after the marker it explains; both stay if the marker does.
        if (service_ownership_marker_clear(ownership_handback_verdict_name(plan.verdict)))
            service_session_note_sync("marker discarded at startup");
        return;
    }
    // Same boot: this session is running, whatever was noted about it.
    service_session_note_sync("handback in the same boot");
    g_serviceHandbackMarker = marker;
    g_serviceHandbackPendingScope = plan.scope;
    InterlockedExchange(&g_serviceHandbackPending, 1);
}

static void service_ownership_handback_finish_locked() {
    g_serviceHandbackPendingScope = OWNERSHIP_HANDBACK_SCOPE_NONE;
    memset(&g_serviceHandbackMarker, 0, sizeof(g_serviceHandbackMarker));
    InterlockedExchange(&g_serviceHandbackPending, 0);
}

// An explicit Reset returns everything a pending handback would; it takes the
// handback over whatever its own outcome (a failed Reset is reported to the
// user who asked for it).
static bool service_ownership_handback_superseded_by_reset_locked() {
    if (InterlockedExchangeAdd(&g_serviceHandbackPending, 0) == 0 ||
        g_serviceHandbackRunning) return true;
    if (g_serviceHandbackMarker.graphicsControlSurfaces) {
        GpuAdapterInfo current{};
        const bool sameTarget = service_ownership_current_target(&current) &&
            gpu_adapter_has_same_pci_identity(&current, &g_serviceHandbackMarker.targetGpu);
        if (!graphics_scalar_recovery_adopt(g_app.gpuOffsetRecoverySurfaces,
                g_serviceHandbackMarker.graphicsControlSurfaces, sameTarget)) {
            debug_log("graphics recovery: explicit Reset cannot adopt a different or unresolved GPU target\n");
            return false;
        }
        // Keep pending authority until the Reset pre-write marker stores this
        // coverage durably. A failed preparation cannot discard the handback.
        return true;
    }
    debug_log("ownership handback: superseded by a Reset to stock\n");
    service_ownership_handback_finish_locked();
    return true;
}

// Runtime lock held.  Returns true when nothing is pending or the handback
// completed.  `*writeAttemptedOut` distinguishes "not ready yet" (retry on the
// next readiness cue) from a terminal outcome.
static bool service_ownership_handback_run_locked(const char* origin,
    char* detail, size_t detailSize, bool* writeAttemptedOut) {
    if (writeAttemptedOut) *writeAttemptedOut = false;
    if (detail && detailSize) detail[0] = 0;
    if (InterlockedExchangeAdd(&g_serviceHandbackPending, 0) == 0) return true;
    const OwnershipHandbackScope scope = g_serviceHandbackPendingScope;
    // Watched by the service wedge watchdog: a handback stuck inside a dead
    // driver is restarted into a fresh process instead of hanging forever.
    ServiceHardwareWorkScope hardwareWork("ownership handback");

    set_last_apply_phase("ownership handback: hardware initialize");
    if (!hardware_initialize(detail, detailSize) || g_app.deviceRemoved) {
        debug_log("ownership handback (%s): GPU not ready; stays pending: %s\n",
            origin, detail && detail[0] ? detail : "device removed");
        return false;
    }
    if (g_serviceHandbackMarker.targetGpu.valid) {
        char selectErr[256] = {};
        if (!service_select_restart_reapply_gpu(&g_serviceHandbackMarker.targetGpu,
                selectErr, sizeof(selectErr))) {
            // The adapter that was written is gone.  Its re-arrival
            // re-initializes it, so there is nothing left to hand back here.
            debug_log("ownership handback (%s): owned GPU is not present (%s);"
                      " retiring the marker without a write\n", origin, selectErr);
            service_ownership_marker_clear("owned GPU not present");
            service_ownership_handback_finish_locked();
            return true;
        }
    }
    ServiceSelectedGpuWriteEpoch gpuEpoch = service_selected_gpu_capture_write_epoch();

    // Write-before-act: if this attempt dies (crash, or a hang the watchdog
    // restarts), the next start sees the count and retries at most up to
    // OWNERSHIP_HANDBACK_MAX_ATTEMPTS instead of looping forever.
    ServiceOwnershipMarker inFlight = g_serviceHandbackMarker;
    inFlight.handbackAttempts = g_serviceHandbackMarker.handbackAttempts + 1u;
    if (!service_ownership_marker_store(&inFlight)) {
        set_message(detail, detailSize,
            "The handback could not record itself durably, so it was not attempted");
        debug_log("ownership handback (%s): in-flight record failed; not writing"
                  " (an unguarded handback could crash-loop)\n", origin);
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE,
            "ownership handback could not be recorded before writing");
        service_ownership_handback_finish_locked();
        return false;
    }
    if (!service_selected_gpu_write_epoch_is_current(gpuEpoch)) {
        // Nothing was written: this attempt does not count.
        inFlight.handbackAttempts = g_serviceHandbackMarker.handbackAttempts;
        service_ownership_marker_store(&inFlight);
        debug_log("ownership handback (%s): selected GPU changed before the write; stays pending\n",
            origin);
        return false;
    }
    if (writeAttemptedOut) *writeAttemptedOut = true;
    g_app.onOwnedFanCount = &service_ownership_marker_note_owned_fans;
    g_app.persistedOwnedFanCount = g_serviceHandbackMarker.ownedFanCount;
    g_app.gpuOffsetRecoverySurfaces |= g_serviceHandbackMarker.graphicsControlSurfaces;
    g_serviceHandbackRunning = true;
    debug_log("ownership handback (%s): returning %s GPU state to the driver"
              " (attempt %u of %u)\n", origin, ownership_handback_scope_name(scope),
        (unsigned int)inFlight.handbackAttempts,
        (unsigned int)OWNERSHIP_HANDBACK_MAX_ATTEMPTS);

    // Fan first: it is the only owned state that is unsafe without a
    // controller.  Idempotent when the driver already owns the fan.
    // Non-transactional emergency handback ensures one failing fan never
    // strands other controllable fans or rolls back verified protection.
    bool fanOk = true;
    char fanDetail[192] = {};
    FanEmergencyHandbackReport fanReport = {};
    set_last_apply_phase("ownership handback: fan to driver auto");
    fanOk = nvml_emergency_fan_handback(&fanReport, fanDetail, sizeof(fanDetail));
    if (fanOk) {
        g_app.fanIsAuto = true;
        g_app.activeFanMode = FAN_MODE_AUTO;
        g_app.activeFanFixedPercent = 0;
        g_app.persistedOwnedFanCount = 0;
    } else {
        debug_log("ownership handback (%s): fan handback incomplete outcome=%s %s\n",
            origin, fan_emergency_handback_outcome_name(fanReport.outcome),
            fanReport.summary[0] ? fanReport.summary : "unknown");
    }
    debug_log("ownership handback (%s): fan -> driver auto ok=%d%s%s\n", origin,
        fanOk ? 1 : 0, fanDetail[0] ? " detail=" : "", fanDetail);

    bool resetOk = true;
    char resetDetail[512] = {};
    if (scope == OWNERSHIP_HANDBACK_SCOPE_FULL) {
        set_last_apply_phase("ownership handback: reset to stock");
        bool resetAttempted = false;
        resetOk = service_reset_all(resetDetail, sizeof(resetDetail), &resetAttempted);
        debug_log("ownership handback (%s): reset to stock ok=%d attempted=%d detail=%s\n",
            origin, resetOk ? 1 : 0, resetAttempted ? 1 : 0,
            resetDetail[0] ? resetDetail : "none");
        if (resetOk && !fanOk) {
            // Reset verified driver control itself and retired marker and fault.
            fanOk = true;
            debug_log("ownership handback (%s): the Reset returned the fan the first attempt could not\n", origin);
        }
    }
    g_serviceHandbackRunning = false;

    const bool success = fanOk && resetOk;
    if (success && ownership_handback_retires_marker(scope, false)) {
        // service_reset_all() already retired it; make that unconditional.
        service_ownership_marker_clear("handback returned the owned state");
    } else {
        // Survived: this attempt returned, so it must not count as one that
        // died.  A FAN_ONLY handback leaves a controlled recovery owning intent.
        inFlight.handbackAttempts = 0u;
        if (service_ownership_marker_store(&inFlight)) {
            g_serviceOwnershipMarkerTarget = inFlight.targetGpu;
            g_serviceOwnershipGraphicsSurfaces = inFlight.graphicsControlSurfaces;
            g_serviceOwnershipOwnedFanCount = inFlight.ownedFanCount;
            InterlockedExchange(&g_serviceOwnershipMarkerCommitted, 1);
        }
    }
    if (!fanOk) {
        // The emergency duty is this process's now: every client sees the
        // failure, and a fan setting chosen before the restart cannot answer it.
        ServiceFanFault fault = {};
        fault.kind = SERVICE_FAN_FAULT_REPEATED_FAILURES;
        fault.handback = fan_emergency_handback_to_wire(fanReport.outcome);
        fault.serial = 1;
        set_message(fault.detail, sizeof(fault.detail), "%s; %s handback",
            fanReport.summary[0] ? fanReport.summary : "emergency handback incomplete", origin);
        service_fan_runtime_handback_publish(&fault, scope == OWNERSHIP_HANDBACK_SCOPE_FULL);
        service_publish_control_state();
    }
    if (!success) {
        set_message(detail, detailSize, "%s%s%s",
            !fanOk ? "The fan could not be returned to driver control. " : "",
            !resetOk ? "The GPU could not be fully returned to stock: " : "",
            !resetOk ? resetDetail : "");
        service_latch_auto_restore_lockout(
            SERVICE_AUTO_RESTORE_LOCKOUT_HANDBACK_INCOMPLETE,
            "ownership handback after an unexpected stop did not complete");
        char logErr[256] = {};
        write_error_report_log(
            "Returning GPU settings to stock after an unexpected stop failed",
            detail, logErr, sizeof(logErr));
    }
    debug_log("ownership handback (%s): %s scope=%s\n", origin,
        success ? "complete" : "FAILED", ownership_handback_scope_name(scope));
    service_ownership_handback_finish_locked();
    return success;
}

// The pre-write hook for every other hardware write: a dead instance's state
// is returned before anything is layered over it.  Runtime lock held.
static bool service_ownership_handback_before_write_locked(const char* origin,
    char* result, size_t resultSize) {
    if (InterlockedExchangeAdd(&g_serviceHandbackPending, 0) == 0 ||
        g_serviceHandbackRunning) return true;
    char detail[512] = {};
    bool attempted = false;
    bool ok = service_ownership_handback_run_locked(origin, detail, sizeof(detail),
        &attempted);
    if (ok || !attempted) return true;  // not ready: the write's own init decides
    set_message(result, resultSize,
        "Returning the GPU to stock after the service's unexpected stop failed,"
        " so nothing else was written: %s", detail[0] ? detail : "unknown error");
    return false;
}

// Lifecycle worker entry: run as soon as the GPU is ready.
static void service_lifecycle_attempt_ownership_handback() {
    if (InterlockedExchangeAdd(&g_serviceHandbackPending, 0) == 0) return;
    lock_service_runtime_as("ownership handback");
    if (service_update_install_release_and_block()) return;
    char detail[512] = {};
    bool attempted = false;
    bool ok = service_ownership_handback_run_locked("startup", detail,
        sizeof(detail), &attempted);
    if (ok || attempted) {
        populate_control_state(&g_serviceControlState);
        g_serviceControlStateValid = true;
        mark_service_telemetry_cache_updated("ownership handback");
    }
    unlock_service_runtime();
    if (!ok && !attempted) {
        debug_log("ownership handback: waiting for a real GPU readiness signal (%s)\n",
            detail[0] ? detail : "not ready");
    }
}
