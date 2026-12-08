// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Trust-boundary validation of the response's update-state record.  Split out
// of service_protocol_validation.h (source-size guideline); included from its
// top and not meant to be included directly.
#ifndef GREEN_CURVE_SERVICE_UPDATE_STATE_VALIDATION_H
#define GREEN_CURVE_SERVICE_UPDATE_STATE_VALIDATION_H

static inline bool validate_service_update_state_for_ipc(ServiceUpdateState* update) {
    if (!update) return false;
    canonicalize_gc_bool8(&update->packageStaged);
    canonicalize_gc_bool8(&update->packageVerified);
    canonicalize_gc_bool8(&update->installRunning);
    canonicalize_gc_bool8(&update->isInstalledCopy);
    canonicalize_gc_bool8(&update->workerRunning);
    canonicalize_gc_bool8(&update->guiShutdownRequested);
    for (unsigned int i = 0; i < sizeof(update->updateReserved); ++i)
        if (update->updateReserved[i] != 0) return false;
    if (update->phase > SERVICE_UPDATE_PHASE_FAILED) return false;
    if (update->decision > GC_UPDATE_DECISION_NO_ASSET) return false;
    if (update->autoCheck > GC_UPDATE_AUTO_CHECK_ON) return false;
    if (update->intervalSeconds != 0 &&
        (update->intervalSeconds < GC_UPDATE_INTERVAL_MIN_SECONDS ||
         update->intervalSeconds > GC_UPDATE_INTERVAL_MAX_SECONDS)) return false;
    if (update->lastRefusal > GC_UPDATE_INSTALL_ALREADY_RUNNING) return false;
    if (update->channelState > GC_UPDATE_CHANNEL_REGRESSED) return false;
    if (!service_wire_string_is_terminated(update->availableVersion,
            (unsigned int)sizeof(update->availableVersion)) ||
        !service_wire_string_is_terminated(update->installedVersion,
            (unsigned int)sizeof(update->installedVersion)) ||
        !service_wire_string_is_terminated(update->detail,
            (unsigned int)sizeof(update->detail))) return false;
    return true;
}

#endif // GREEN_CURVE_SERVICE_UPDATE_STATE_VALIDATION_H