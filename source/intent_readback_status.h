// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Pure intended-vs-actual GPU state comparison shared by the Linux TUI,
// machine-readable live output, and the regression harness.  Active desired
// settings describe Green Curve's last successful write; they are not proof
// that another controller has not subsequently replaced that hardware state.

#ifndef GREEN_CURVE_INTENT_READBACK_STATUS_H
#define GREEN_CURVE_INTENT_READBACK_STATUS_H

#include "gpu_core.h"
#include "control_readback_policy.h"
#include "fan_zero_rpm_policy.h"
#include "service_inert_request_domains.h"

#include <stdio.h>

#define INTENT_VF_READBACK_TOLERANCE_MHZ 30

struct IntentReadbackStatus {
    gc_u32 requestedDomains;
    gc_u32 checkedDomains;
    gc_u32 divergedDomains;
    gc_u32 unavailableDomains;
    // Owned by the intent yet satisfied without a control surface, by the same
    // rule Apply and every mutation gate use (service_inert_request_domains.h):
    // board-default power on a board with no power target, Auto fan on a GPU
    // with no controllable fan.  A saved profile always carries both keys, so
    // reporting them as unavailable left a notebook on "READBACK PARTIAL" after
    // every clean apply.  Never checked, never unavailable, never diverged.
    gc_u32 inertDomains;
    int maxVfDeltaMHz;
    // Diagnostics only: how many owned VF points exceeded the tolerance and
    // the first of them (-1 when none), plus the hard-pin anchor/tail points
    // left out of the comparison because the pin, not the raw table, owns them.
    int vfDivergedPoints;
    int firstVfDivergedCi;
    int hardPinTailPointsSkipped;
};

// A HARD pin owns the frequency at and above its anchor through the driver's
// locked clock range, not through a flat raw VF table. The tail it writes is
// offset-programmed, so the driver's temperature-dependent base curve moves
// the live MHz of those points by tens of MHz without anything having touched
// them, while the pin keeps capping the clock. Same rule as the apply-time
// verifier (gpu_backend_apply_verify.h / linux_curve_targets.h): such a point
// is never compared with the lock frequency.
static inline bool intent_point_is_hard_pin_tail(
    const DesiredSettings* desired, int index) {
    return desired && desired->hasLock &&
        desired->lockMode == LOCK_MODE_HARD &&
        desired->lockCi >= 0 && index >= desired->lockCi &&
        desired->lockMHz > 0;
}

static inline int intent_abs_int(int value) {
    return value < 0 ? -value : value;
}

static inline int intent_point_base_mhz(
    const ServiceSnapshot* snapshot, int index) {
    if (!snapshot || index < 0 || index >= VF_NUM_POINTS) return 0;
    long long base = (long long)snapshot->curve[index].freq_kHz -
                     (long long)snapshot->freqOffsets[index];
    return (int)((base >= 0 ? base + 500 : base - 500) / 1000);
}

static inline int intent_point_live_mhz(
    const ServiceSnapshot* snapshot, int index) {
    if (!snapshot || index < 0 || index >= VF_NUM_POINTS) return 0;
    return (int)((snapshot->curve[index].freq_kHz + 500u) / 1000u);
}

// Returns true only for a point the active intent owns.  Unowned curve points
// are telemetry and must not be compared with themselves or treated as drift.
static inline bool intent_owned_point_target_mhz(
    const ServiceResponse* response, int index, int* targetMHz) {
    if (!response || !response->state.activeDesiredValid ||
        index < 0 || index >= VF_NUM_POINTS ||
        response->snapshot.curve[index].freq_kHz == 0) return false;
    const DesiredSettings* desired = &response->desired;
    // Not owned for comparison, and must not fall through to the offset or
    // explicit-point rules below: the pin's tail write replaced those targets.
    if (intent_point_is_hard_pin_tail(desired, index)) return false;
    if (desired->hasLock && desired->lockCi >= 0 &&
        index >= desired->lockCi && desired->lockMHz > 0) {
        if (targetMHz) *targetMHz = (int)desired->lockMHz;
        return true;
    }
    if (desired->curvePointCaptured[index]) {
        if (targetMHz) *targetMHz = intent_point_base_mhz(&response->snapshot, index) +
            (int)(desired->curvePointCapturedOffsetHz[index] / 1000000);
        return true;
    }
    if (desired->hasCurvePoint[index] &&
        desired->curvePointMHz[index] > 0) {
        if (targetMHz) *targetMHz = (int)desired->curvePointMHz[index];
        return true;
    }
    if (!desired->hasGpuOffset ||
        (service_desired_mutation_domains(desired) &
            SERVICE_MUTATION_DOMAIN_VF_CURVE) == 0) return false;
    int ordinal = 0;
    for (int i = 0; i < index; ++i)
        if (response->snapshot.curve[i].freq_kHz != 0) ++ordinal;
    if (ordinal < desired->gpuOffsetExcludeLowCount) return false;
    if (targetMHz) {
        *targetMHz = intent_point_base_mhz(&response->snapshot, index) +
                     desired->gpuOffsetMHz;
    }
    return true;
}

static inline IntentReadbackStatus compare_intent_to_readback(
    const ServiceResponse* response) {
    IntentReadbackStatus status = {};
    status.firstVfDivergedCi = -1;
    if (!response || !response->state.activeDesiredValid) return status;
    const DesiredSettings* desired = &response->desired;
    const ServiceSnapshot* snapshot = &response->snapshot;
    const ControlState* actual = &response->controlState;
    status.requestedDomains =
        service_desired_mutation_domains(desired) &
        ~((gc_u32)SERVICE_MUTATION_DOMAIN_RESET_BASELINE);

    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_GPU_OFFSET) {
        if (actual->valid && actual->hasGpuOffset &&
            actual->gpuOffsetReadbackValid) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
            if (!nvml_clock_offset_readback_matches(
                    desired->gpuOffsetMHz, actual->gpuOffsetMHz,
                    nvml_clock_offset_grid_step(NVML_CLOCK_GRAPHICS))) {
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
            }
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_GPU_OFFSET;
        }
    }

    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) {
        if (actual->valid && actual->hasMemOffset &&
            actual->memOffsetReadbackValid) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
            if (!nvml_clock_offset_readback_matches(
                    desired->memOffsetMHz, actual->memOffsetMHz,
                    nvml_clock_offset_grid_step(NVML_CLOCK_MEM))) {
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
            }
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_MEM_OFFSET;
        }
    }

    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_POWER) {
        // A readable power target is compared FIRST, even when the power
        // domain is not writable: a board that refuses our writes can still
        // report a limit another tool changed, and that is an override, not
        // an inert request.  Inert applies only when nothing can be read.
        if (actual->valid && actual->hasPowerLimit &&
            power_limit_surface_available(actual->powerLimitReadbackValid != 0,
                                          snapshot->powerLimitDefaultmW,
                                          snapshot->powerLimitCurrentmW)) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_POWER;
            if (desired->powerLimitPct != actual->powerLimitPct)
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_POWER;
        } else if (service_snapshot_power_request_is_inert(desired, snapshot)) {
            status.inertDomains |= SERVICE_MUTATION_DOMAIN_POWER;
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_POWER;
        }
    }

    gc_u32 vfRequested = status.requestedDomains &
        (SERVICE_MUTATION_DOMAIN_VF_CURVE | SERVICE_MUTATION_DOMAIN_LOCK);
    if (vfRequested) {
        if (snapshot->loaded && snapshot->health.vfSnapshotFresh) {
            bool ownedPointFound = false;
            bool diverged = false;
            for (int i = 0; i < VF_NUM_POINTS; ++i) {
                if (snapshot->curve[i].freq_kHz != 0 &&
                    intent_point_is_hard_pin_tail(desired, i)) {
                    ++status.hardPinTailPointsSkipped;
                    continue;
                }
                int target = 0;
                if (!intent_owned_point_target_mhz(response, i, &target))
                    continue;
                ownedPointFound = true;
                int delta = intent_abs_int(
                    intent_point_live_mhz(snapshot, i) - target);
                if (delta > status.maxVfDeltaMHz)
                    status.maxVfDeltaMHz = delta;
                if (delta > INTENT_VF_READBACK_TOLERANCE_MHZ) {
                    diverged = true;
                    if (status.vfDivergedPoints++ == 0)
                        status.firstVfDivergedCi = i;
                }
            }
            if (ownedPointFound) {
                status.checkedDomains |= vfRequested;
                if (diverged) status.divergedDomains |= vfRequested;
            } else {
                status.unavailableDomains |= vfRequested;
            }
        } else {
            status.unavailableDomains |= vfRequested;
        }
    }

    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_FAN) {
        // Only Auto is inert on a fanless GPU; Fixed/Curve there stays
        // unavailable, because nothing can hold it.  Inert needs fanCount == 0
        // (fan_control_known_absent()), and the readback branch below needs
        // fanCount > 0, so checking inert first can never hide a fan override.
        if (service_snapshot_fan_request_disposition(desired, snapshot) ==
                FAN_REQUEST_INERT_NO_FAN) {
            status.inertDomains |= SERVICE_MUTATION_DOMAIN_FAN;
        } else if (snapshot->fanSupported && snapshot->fanCount > 0 &&
            actual->fanPolicyReadbackValid) {
            bool diverged = false;
            bool targetUnreadable = false;
            for (unsigned int i = 0;
                 i < snapshot->fanCount && i < MAX_GPU_FANS; ++i) {
                bool expectAuto = desired->fanMode == FAN_MODE_AUTO ||
                                  desired->fanAuto;
                bool isAuto = snapshot->fanPolicy[i] ==
                    NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
                bool policyExpectationKnown = true;
                bool policyMatches = expectAuto == isAuto;
                if (desired->fanMode == FAN_MODE_CURVE &&
                    desired->fanCurve.zeroRpmEnabled) {
                    if (!snapshot->gpuTemperatureValid) {
                        policyExpectationKnown = false;
                    } else {
                        int startC = fan_curve_first_enabled_temperature(
                            &desired->fanCurve);
                        int stopC = startC - fan_curve_zero_rpm_hysteresis(
                            &desired->fanCurve);
                        if (stopC < 0) stopC = 0;
                        // Both policies are valid inside the hysteresis band:
                        // auto stays auto until startC, while a running manual
                        // fan stays manual until stopC.
                        policyMatches = isAuto
                            ? snapshot->gpuTemperatureC < startC
                            : snapshot->gpuTemperatureC > stopC;
                    }
                }
                if (!policyExpectationKnown) {
                    targetUnreadable = true;
                    continue;
                }
                if (!policyMatches) {
                    // The policy itself was taken over.  Some drivers stop
                    // answering the target getter once a fan is back on the
                    // automatic curve, so demanding a duty readback here would
                    // downgrade a detected override into "unknown".
                    diverged = true;
                    continue;
                }
                if (desired->fanMode != FAN_MODE_FIXED || expectAuto) continue;
                if (!actual->fanTargetReadbackValid) {
                    targetUnreadable = true;
                    continue;
                }
                int expected = desired->fanPercent;
                if (snapshot->fanRangeKnown) {
                    if (expected < (int)snapshot->fanMinPct)
                        expected = (int)snapshot->fanMinPct;
                    if (expected > (int)snapshot->fanMaxPct)
                        expected = (int)snapshot->fanMaxPct;
                }
                if ((int)snapshot->fanTargetPercent[i] != expected)
                    diverged = true;
            }
            if (diverged) {
                status.checkedDomains |= SERVICE_MUTATION_DOMAIN_FAN;
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_FAN;
            } else if (targetUnreadable) {
                status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_FAN;
            } else {
                status.checkedDomains |= SERVICE_MUTATION_DOMAIN_FAN;
            }
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_FAN;
        }
    }
    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_XBAR) {
        bool freqReadable = !desired->hasXbarOffsetKhz ||
            (actual->valid && actual->hasXbarOffset &&
             actual->xbarOffsetReadbackValid);
        bool voltageReadable = !desired->hasXbarMsvddOffsetUv ||
            (actual->valid && actual->hasXbarMsvddOffset &&
             actual->xbarMsvddOffsetReadbackValid);
        if (freqReadable && voltageReadable) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_XBAR;
            if ((desired->hasXbarOffsetKhz &&
                 desired->xbarOffsetKhz != actual->xbarOffsetKhz) ||
                (desired->hasXbarMsvddOffsetUv &&
                 desired->xbarMsvddOffsetUv !=
                    actual->xbarMsvddOffsetUv)) {
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_XBAR;
            }
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_XBAR;
        }
    }
    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_SYS_CLK) {
        if (actual->valid && actual->hasSysClkOffset &&
            actual->sysClkOffsetReadbackValid) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_SYS_CLK;
            if (desired->sysClkOffsetKhz != actual->sysClkOffsetKhz)
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_SYS_CLK;
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_SYS_CLK;
        }
    }
    if (status.requestedDomains & SERVICE_MUTATION_DOMAIN_VIDEO_CLK) {
        if (actual->valid && actual->hasVideoClkOffset &&
            actual->videoClkOffsetReadbackValid) {
            status.checkedDomains |= SERVICE_MUTATION_DOMAIN_VIDEO_CLK;
            if (desired->videoClkOffsetKhz != actual->videoClkOffsetKhz)
                status.divergedDomains |= SERVICE_MUTATION_DOMAIN_VIDEO_CLK;
        } else {
            status.unavailableDomains |= SERVICE_MUTATION_DOMAIN_VIDEO_CLK;
        }
    }
    return status;
}

static inline bool intent_readback_matches(
    const IntentReadbackStatus* status) {
    return status && status->requestedDomains != 0 &&
           status->divergedDomains == 0 &&
           status->unavailableDomains == 0;
}

// Comma-separated domain names for a mask ("power-limit,fan"), using the
// self-test's names so a status line, a log line and a probe report agree.
// Truncates to `size` and returns the number of names written.
static inline int intent_readback_domain_list(gc_u32 mask, char* out,
                                              size_t size) {
    if (!out || size == 0) return 0;
    out[0] = 0;
    int written = 0;
    size_t used = 0;
    for (int bit = 0; bit < 32 && used + 1 < size; ++bit) {
        if ((mask & (1u << bit)) == 0) continue;
        int n = snprintf(out + used, size - used, "%s%s",
                         written ? "," : "", gpu_capability_domain_name(bit));
        if (n < 0) break;
        if ((size_t)n >= size - used) {
            out[size - 1] = 0;
            ++written;
            break;
        }
        used += (size_t)n;
        ++written;
    }
    return written;
}

#endif  // GREEN_CURVE_INTENT_READBACK_STATUS_H
