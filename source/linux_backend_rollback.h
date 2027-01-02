// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Linux rollback: restoring the hardware snapshot a failed transaction
// captured, and the one decision that makes it safe -- whether the clock
// restriction holding the restored curve down may be released.
//
// Split out of linux_backend_mutation.cpp for the file-size guidance and
// included from the exact position it occupied, so definition order in the
// amalgamated translation unit is unchanged.
#ifndef GREEN_CURVE_LINUX_BACKEND_ROLLBACK_H
#define GREEN_CURVE_LINUX_BACKEND_ROLLBACK_H

#include <initializer_list>

#include "linux_vf_rollback_mask_policy.h"

// The scalar offset adds to the VF offsets, so restoring a higher scalar while
// the failed request's VF offsets are still there would run points faster than
// either setting.  Take down whatever lies above the snapshot first; the full
// restore below writes and verifies the rest.  False: raised points are still
// there, so the scalar offset must not go up.
static bool linux_rollback_offset_rises(LinuxGpuState* g, const LinuxHardwareSnapshot* snapshot) {
    const NvmlClockOffsetReadback live = nvml_read_clock_offset(g, NVML_CLOCK_GRAPHICS);
    if (!snapshot->gpuOffsetValid || !live.offsetValid || snapshot->gpuOffsetMHz > live.offsetMHz) return true;
    for (const gc_u32 surface : {(gc_u32)CLOCK_OFFSET_SURFACE_P0, (gc_u32)CLOCK_OFFSET_SURFACE_GLOBAL}) {
        const gc_u32 bit = graphics_scalar_recovery_bit(surface);
        if (!(g->graphicsRecovery.attempted & snapshot->graphicsPreimage.validMask & bit)) continue;
        const auto now = nvml_exact_clock_read(g->nvml, g->nvmlDevice, NVML_CLOCK_GRAPHICS, surface);
        const int before = surface == CLOCK_OFFSET_SURFACE_P0 ? snapshot->graphicsPreimage.p0MHz
                                                              : snapshot->graphicsPreimage.globalMHz;
        if (!now.valid || before > now.value) return true;
    }
    return false;
}

static bool linux_rollback_lower_vf_first(LinuxGpuState* g, const LinuxHardwareSnapshot* snapshot) {
    if (!snapshot->curveValid) return true;
    if (!linux_rollback_refresh_vf(g) && !linux_rollback_refresh_vf(g)) {
        const bool rises = linux_rollback_offset_rises(g, snapshot);
        lb_log("rollback: the VF curve cannot be read before the scalar offset is restored%s\n",
               rises ? "; the offset stays as it is" : "");
        return !rises;
    }
    bool editable[VF_NUM_POINTS] = {}, exact[VF_NUM_POINTS] = {}, lower[VF_NUM_POINTS] = {};
    (void)linux_vf_rollback_masks(g->curve, g->vfMask, snapshot->curveMask, snapshot->curveOffsetsHz,
        snapshot->curveOffsetsExact, editable, exact);
    int points = 0;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        lower[i] = editable[i] && g->freqOffsets[i] > snapshot->curveOffsets[i];
        points += lower[i] ? 1 : 0;
        exact[i] = exact[i] && lower[i];
    }
    if (!points) return true;
    bool ok = false;
    for (int round = 0; !ok && round < 2; ++round)
        ok = apply_curve_offsets_verified(g, snapshot->curveOffsets, lower, 25,
            snapshot->curveOffsetsExact ? snapshot->curveOffsetsHz : nullptr,
            snapshot->curveOffsetsExact ? exact : nullptr);
    lb_log("rollback: lowered %d VF point(s) before the scalar offset is restored: %s\n", points, ok ? "ok" : "incomplete");
    if (ok) return true;
    const bool rises = linux_rollback_offset_rises(g, snapshot);
    if (rises) lb_log("rollback: raised VF points could not be taken down; the scalar offset stays as it is\n");
    return !rises;
}

bool linux_backend_restore_snapshot(LinuxGpuState* g, LinuxApplyCeilingTransaction& t,
                                    const LinuxHardwareSnapshot* snapshot,
                                    unsigned int phaseMask, char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!g || !snapshot || !snapshot->valid) {
        gc_strlcpy(err, errSize, "rollback snapshot is invalid");
        return false;
    }
    // A binding whose write identity was revoked or contradicted may address
    // another card: nothing is rolled back onto it, and recovery state stays.
    if (!linux_backend_confirm_write_identity(g, err, errSize)) {
        if (err && !err[0])
            gc_strlcpy(err, errSize, "rollback refused: the GPU binding is no longer proven");
        return false;
    }
    const unsigned int clockPhases = LINUX_MUTATION_RESET_BASELINE |
        LINUX_MUTATION_GPU_OFFSET | LINUX_MUTATION_CURVE |
        LINUX_MUTATION_LOCK | LINUX_MUTATION_LOCK_CEILING;
    // A first guard that was unavailable or unsupported did not install a
    // restriction. There is no other phase to recover for this refusal.
    if (phaseMask == LINUX_MUTATION_LOCK_CEILING && !t.armed &&
        (t.armResult == APPLY_CEILING_ARM_UNSUPPORTED ||
         t.armResult == APPLY_CEILING_ARM_UNAVAILABLE))
        return true;
    // Nothing but the refused clamp was tried.  The driver may have set it all the
    // same, so the lock the daemon owns is written again; that undoes everything.
    if (phaseMask == LINUX_MUTATION_LOCK_CEILING && !t.armed && t.outgoingHadHardPin &&
        t.armResult == APPLY_CEILING_ARM_REFUSED && t.outgoingCeilingMHz > 0 &&
        !g->retainedTransitionCeilingMHz && g->nvml.setGpuLockedClocks) {
        const auto restored = g->nvml.setGpuLockedClocks(g->nvmlDevice, t.outgoingCeilingMHz, t.outgoingCeilingMHz);
        lb_log("rollback: hard lock at %u MHz written again after a refused clamp (nvml=%d)\n",
               t.outgoingCeilingMHz, (int)restored);
        if (restored == NVML_SUCCESS) return true;
    }
    bool noClockControl = linux_clock_control_proven_absent(g, t);
    if (phaseMask & (LINUX_MUTATION_RESET_BASELINE | LINUX_MUTATION_GPU_OFFSET)) {
        g->graphicsRecovery.covered |= g->graphicsRecovery.attempted;
        g->graphicsRecovery.uncertain |= g->graphicsRecovery.attempted;
    }
    if (phaseMask & clockPhases) {
        unsigned int bound = t.outgoingCeilingMHz;
        if (t.plan.ceilingMHz > 0 &&
            (bound == 0 || t.plan.ceilingMHz < bound))
            bound = t.plan.ceilingMHz;
        // A rejected first arm must leave the old restriction alone. Failed
        // writes may have side effects, so require protection before restoring
        // whenever this GPU has a locked-clock control. Pascal cannot install
        // one; restore and verify its prior snapshot without inventing a pin.
        const nvmlReturn_t clamp = !noClockControl && bound > 0 && g->nvml.setGpuLockedClocks
            ? g->nvml.setGpuLockedClocks(g->nvmlDevice, 0, bound) : NVML_ERROR_UNKNOWN;
        bool protectedRestore = clamp == NVML_SUCCESS;
        // A driver that answers "not supported" has no such control on any
        // generation (linux_release_locked_clocks()).
        const bool answeredAbsent = clamp == NVML_ERROR_NOT_SUPPORTED ||
            t.armResult == APPLY_CEILING_ARM_UNSUPPORTED || !g->nvml.setGpuLockedClocks;
        noClockControl |= !protectedRestore && apply_clock_control_proven_absent(answeredAbsent,
            t.armed || g->retainedTransitionCeilingMHz != 0, t.outgoingHadHardPin);
        if (!protectedRestore && !noClockControl && bound > 0 && t.outgoingHadHardPin &&
            g->nvml.setGpuLockedClocks)
            protectedRestore = g->nvml.setGpuLockedClocks(
                g->nvmlDevice, bound, bound) == NVML_SUCCESS;
        if (!protectedRestore && !noClockControl) {
            if (t.armResult == APPLY_CEILING_ARM_REFUSED) {
                t.limitMayRemain = true;
                if (bound > 0 && !g->retainedTransitionCeilingMHz)
                    g->retainedTransitionCeilingMHz = bound;
            }
            gc_strlcpy(err, errSize, "Rollback cannot establish clock protection; existing restriction preserved");
            lb_log("rollback: refusing clock restore without protection at %u MHz (limitMayRemain=%d retained=%u)\n",
                   bound, t.limitMayRemain ? 1 : 0, g->retainedTransitionCeilingMHz);
            return false;
        }
        if (protectedRestore) {
            t.armed = true;
            g->retainedTransitionCeilingMHz = bound;
            lb_log("rollback: clock protection established at %u MHz before restore\n", bound);
        } else {
            lb_log("rollback: this GPU has no clock limit control (nvml=%d); restoring"
                   " the previous snapshot without a transition pin\n", (int)clamp);
        }
    }
    bool ok = true;
    bool baseline = (phaseMask & LINUX_MUTATION_RESET_BASELINE) != 0;
    if ((baseline || ((phaseMask & LINUX_MUTATION_GPU_OFFSET) &&
                      (phaseMask & (LINUX_MUTATION_CURVE | LINUX_MUTATION_MEM_OFFSET)))) &&
        !linux_rollback_lower_vf_first(g, snapshot)) {
        ok = false;
    } else if ((baseline || (phaseMask & LINUX_MUTATION_GPU_OFFSET)) && g->graphicsRecovery.attempted) {
        ok &= graphics_scalar_restore(g->graphicsRecovery, snapshot->graphicsPreimage,
            [&](gc_u32 surface, int value) { return nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, value, surface); },
            [&](gc_u32 surface, int value) { return linux_named_graphics_matches(g, surface, value); });
    } else if ((baseline || (phaseMask & LINUX_MUTATION_GPU_OFFSET)) &&
        !snapshot->graphicsPreimage.validMask && snapshot->gpuOffsetValid) {
        if (snapshot->gpuOffsetExact && !snapshot->gpuOffsetSurface) {
            lb_log("graphics-offset: exact rollback surface is unavailable\n"); ok = false;
        } else ok &= nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, snapshot->gpuOffsetMHz,
            snapshot->gpuOffsetExact ? snapshot->gpuOffsetSurface : 0);
    } else if ((phaseMask & LINUX_MUTATION_GPU_OFFSET) &&
               !snapshot->graphicsPreimage.validMask) {
        lb_log("rollback: GPU offset preimage is unavailable\n");
        ok = false;
    }
    if (phaseMask & LINUX_MUTATION_MEM_OFFSET) {
        gc_u32 preimageBits = 0u;
        if (snapshot->resetMemory.validMask & (1u << CLOCK_OFFSET_SURFACE_P0))
            preimageBits |= GRAPHICS_SCALAR_RECOVERY_P0;
        if (snapshot->resetMemory.validMask & (1u << CLOCK_OFFSET_SURFACE_GLOBAL))
            preimageBits |= GRAPHICS_SCALAR_RECOVERY_GLOBAL;
        if (!snapshot->resetMemory.validMask && snapshot->memOffsetValid && snapshot->memOffsetExact)
            preimageBits |= graphics_scalar_recovery_bit(snapshot->memOffsetSurface);
        if (g->memoryAttemptedSurfaces & ~preimageBits) {
            lb_log("rollback: attempted memory surface(s) 0x%x lack captured preimage 0x%x\n",
                   (unsigned)g->memoryAttemptedSurfaces, (unsigned)preimageBits);
            ok = false;
        }
    }
    if ((phaseMask & LINUX_MUTATION_MEM_OFFSET) && snapshot->resetMemory.validMask) {
        ok &= linux_write_reset_memory(g, snapshot->resetMemory);
    } else if ((phaseMask & LINUX_MUTATION_MEM_OFFSET) && snapshot->memOffsetValid) {
        // Prefer the exact effective control over its legacy display projection.
        int restoreEffectiveMHz =
            snapshot->memOffsetExact ? snapshot->memOffsetEffectiveMHz :
                nvml_mem_effective_mhz_from_display_mhz(snapshot->memOffsetMHz);
        lb_log("offset: rollback domain=%u display=%d effective=%d\n",
               (unsigned int)NVML_CLOCK_MEM, snapshot->memOffsetMHz,
               restoreEffectiveMHz);
        if (snapshot->memOffsetExact && !snapshot->memOffsetSurface) {
            lb_log("offset: exact rollback refused; captured surface is unavailable\n");
            ok = false;
        } else ok &= nvml_set_clock_offset(g, NVML_CLOCK_MEM, restoreEffectiveMHz,
            snapshot->memOffsetExact ? snapshot->memOffsetSurface : 0);
    } else if (phaseMask & LINUX_MUTATION_MEM_OFFSET) {
        lb_log("rollback: memory offset preimage is unavailable\n");
        ok = false;
    }
    if (((baseline && (snapshot->availableMutationDomains &
                       SERVICE_MUTATION_DOMAIN_XBAR)) ||
         (phaseMask & LINUX_MUTATION_XBAR)) &&
        snapshot->xbarValid) {
        ok &= linux_xbar_write_owned(g, snapshot->xbarOffsetKhz,
                                     snapshot->xbarMsvddOffsetUv,
                                     true, true);
    } else if (phaseMask & LINUX_MUTATION_XBAR) {
        lb_log("rollback: XBAR preimage is unavailable\n");
        ok = false;
    }
    if (((baseline && (snapshot->availableMutationDomains &
                       SERVICE_MUTATION_DOMAIN_SYS_CLK)) ||
         (phaseMask & LINUX_MUTATION_SYS_CLK)) &&
        snapshot->sysClkValid) {
        ok &= linux_xbar_write_entry(g, XBAR_PINNED_SYS_ENTRY_INDEX,
                                     snapshot->sysClkOffsetKhz);
    } else if (phaseMask & LINUX_MUTATION_SYS_CLK) {
        lb_log("rollback: SYS_CLK preimage is unavailable\n");
        ok = false;
    }
    if (((baseline && (snapshot->availableMutationDomains &
                       SERVICE_MUTATION_DOMAIN_VIDEO_CLK)) ||
         (phaseMask & LINUX_MUTATION_VIDEO_CLK)) &&
        snapshot->videoClkValid) {
        ok &= linux_xbar_write_entry(g, XBAR_PINNED_VIDEO_ENTRY_INDEX,
                                     snapshot->videoClkOffsetKhz);
    } else if (phaseMask & LINUX_MUTATION_VIDEO_CLK) {
        lb_log("rollback: VIDEO_CLK preimage is unavailable\n");
        ok = false;
    }
    if (phaseMask & LINUX_MUTATION_POWER) {
        if (!snapshot->powerValid || !g->nvml.setPowerLimit) {
            lb_log("rollback: power preimage or setter is unavailable\n");
            ok = false;
        } else {
            bool powerOk = g->nvml.setPowerLimit(g->nvmlDevice, snapshot->powerLimitmW) == NVML_SUCCESS;
            if (powerOk) {
                unsigned int currentmW = 0;
                unsigned int defaultmW = 0;
                powerOk = linux_read_power_limit_pair(g, &currentmW, &defaultmW) &&
                          currentmW == snapshot->powerLimitmW;
                g->powerLimitCurrentmW = currentmW > 0 ? (int)currentmW : 0;
                g->powerLimitDefaultmW = defaultmW > 0 ? (int)defaultmW : 0;
            }
            ok &= powerOk;
        }
    }
    // Baseline preparation itself writes the VF table, even when failure
    // prevents the later CURVE phase from starting.
    if ((baseline || (phaseMask & (LINUX_MUTATION_CURVE | LINUX_MUTATION_MEM_OFFSET))) && snapshot->curveValid) {
        bool curveTopologyOk = true;
        if (snapshot->curveTopologyCaptured) {
            if (!linux_rollback_refresh_vf(g)) {
                lb_log("rollback: live VF snapshot unavailable before curve restore\n");
                curveTopologyOk = false;
            } else {
                for (int i = 0; i < VF_NUM_POINTS; ++i) {
                    const bool livePopulated = g->curve[i].freq_kHz != 0;
                    if (livePopulated != snapshot->curvePopulated[i] ||
                        (livePopulated && g->curve[i].volt_uV != snapshot->curveVoltages[i])) {
                        lb_log("rollback: live VF topology changed before curve restore at point %d\n", i);
                        curveTopologyOk = false;
                        break;
                    }
                }
            }
        }
        if (curveTopologyOk && (phaseMask & LINUX_MUTATION_MEM_OFFSET) && !baseline) {
            for (int i = 0; i < VF_NUM_POINTS; ++i) {
                if (g->curve[i].freq_kHz != 0 &&
                    (g->vfMask[i / 8] & (1u << (i % 8))) != 0 &&
                    !snapshot->curveMask[i]) {
                    lb_log("rollback: live VF mask expanded beyond memory-reset preimage at point %d\n", i);
                    curveTopologyOk = false;
                    break;
                }
            }
        }
        if (!curveTopologyOk) {
            ok = false;
        } else {
            bool restoreMask[VF_NUM_POINTS] = {};
            bool exactRestoreMask[VF_NUM_POINTS] = {};
            int skippedUnavailable = 0;
            (void)linux_vf_rollback_masks(g->curve, g->vfMask, snapshot->curveMask,
                snapshot->curveOffsetsHz, snapshot->curveOffsetsExact,
                restoreMask, exactRestoreMask, &skippedUnavailable);
            if (skippedUnavailable > 0)
                lb_log("rollback: skipped %d captured VF point(s) outside current editable vfMask\n",
                       skippedUnavailable);
            ok &= apply_curve_offsets_verified(g, snapshot->curveOffsets, restoreMask, 25,
                snapshot->curveOffsetsExact ? snapshot->curveOffsetsHz : nullptr,
                snapshot->curveOffsetsExact ? exactRestoreMask : nullptr);
            bool hasUnrestoredPoint = skippedUnavailable > 0;
            for (int i = 0; !hasUnrestoredPoint && i < VF_NUM_POINTS; ++i) {
                if ((snapshot->curvePopulated[i] || snapshot->curveMask[i]) && !restoreMask[i])
                    hasUnrestoredPoint = true;
            }
            if ((phaseMask & LINUX_MUTATION_MEM_OFFSET) && !baseline && hasUnrestoredPoint) {
                bool allUnrestoredOk = linux_rollback_refresh_vf(g);
                for (int i = 0; allUnrestoredOk && i < VF_NUM_POINTS; ++i) {
                    if (!(snapshot->curvePopulated[i] || snapshot->curveMask[i]) || restoreMask[i]) continue;
                    allUnrestoredOk = g->curve[i].freq_kHz != 0 &&
                        (!snapshot->curveTopologyCaptured || g->curve[i].volt_uV == snapshot->curveVoltages[i]) &&
                        (snapshot->curveOffsetsExact
                            ? (g->vfOffsetsHzValid && g->freqOffsetsHz[i] == snapshot->curveOffsetsHz[i])
                            : (g->freqOffsets[i] == snapshot->curveOffsets[i]));
                    if (!allUnrestoredOk)
                        lb_log("rollback: non-restored VF point %d is not proven unchanged after memory rollback\n", i);
                }
                if (!allUnrestoredOk) ok = false;
            }
        }
    } else if (baseline || (phaseMask & LINUX_MUTATION_CURVE)) {
        lb_log("rollback: VF curve preimage is unavailable\n");
        ok = false;
    }
    if (phaseMask & LINUX_MUTATION_FAN) {
        if (snapshot->fanValid && snapshot->fanCount > 0) {
            bool restoringManual = false;
            for (unsigned int i = 0; i < snapshot->fanCount && i < MAX_GPU_FANS; ++i)
                if (snapshot->fanPolicy[i] != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW)
                    restoringManual = true;
            if (restoringManual && snapshot->fanCount > g->ownedFanCount)
                g->ownedFanCount = snapshot->fanCount;
        }
        unsigned int liveFans = 0;
        const bool fanCountConsistent = snapshot->fanValid && snapshot->fanCount > 0 &&
            snapshot->fanCount >= g->ownedFanCount &&
            g->nvml.getNumFans && g->nvml.getNumFans(g->nvmlDevice, &liveFans) == NVML_SUCCESS &&
            liveFans > 0 && liveFans <= MAX_GPU_FANS && liveFans == snapshot->fanCount;
        if (!fanCountConsistent) {
            lb_log("rollback: fan preimage unavailable or count changed (valid=%d captured=%u live=%u owned=%u)\n",
                   snapshot->fanValid ? 1 : 0, snapshot->fanCount, liveFans, g->ownedFanCount);
            ok = false;
        } else for (unsigned int i = 0; i < snapshot->fanCount; ++i) {
            bool fanOk = false;
            if (snapshot->fanPolicy[i] == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) {
                if (g->nvml.setDefaultFanSpeed)
                    fanOk = g->nvml.setDefaultFanSpeed(g->nvmlDevice, i) == NVML_SUCCESS;
                else if (g->nvml.setFanControlPolicy)
                    fanOk = g->nvml.setFanControlPolicy(g->nvmlDevice, i,
                        NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) == NVML_SUCCESS;
            } else if (g->nvml.setFanSpeed) {
                fanOk = g->nvml.setFanSpeed(g->nvmlDevice, i, snapshot->fanTargetPercent[i]) == NVML_SUCCESS;
            }
            if (fanOk && snapshot->fanPolicy[i] == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) {
                unsigned int verifyPolicy = 0;
                fanOk = g->nvml.getFanControlPolicy &&
                        g->nvml.getFanControlPolicy(g->nvmlDevice, i, &verifyPolicy) == NVML_SUCCESS &&
                        verifyPolicy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
            } else if (fanOk) {
                // Same trap as the forward write: the measured duty is not a
                // readback.  Confirm the restored *intent* instead.
                int intended = 0;
                bool intendedKnown = nvml_read_fan_intent(g, i, &intended);
                int measured = nvml_read_fan_measured(g, i);
                fanOk = fan_manual_write_confirmed((int)snapshot->fanTargetPercent[i],
                    measured < 0 ? 0 : measured, intended, intendedKnown);
                if (!fanOk) {
                    lb_log("fan: rollback readback mismatch for fan %u "
                           "(want=%u intent=%s%d measured=%d)\n",
                           i, snapshot->fanTargetPercent[i],
                           intendedKnown ? "" : "unknown:", intended, measured);
                }
            }
            if (!fanOk) lb_log("fan: rollback verification failed for fan %u\n", i);
            ok &= fanOk;
        }
    }
    if ((phaseMask & LINUX_MUTATION_MEM_OFFSET) && snapshot->resetMemory.validMask)
        ok &= linux_reset_memory_matches(g, snapshot->resetMemory);
    if (phaseMask & (clockPhases | LINUX_MUTATION_MEM_OFFSET)) {
        const gc_u32 covered = g->graphicsRecovery.attempted | snapshot->graphicsPreimage.covered;
        ok &= graphics_scalar_verify_preimage(g->graphicsRecovery, snapshot->graphicsPreimage, covered,
            [&](gc_u32 surface, int value) { return linux_named_graphics_matches(g, surface, value); });
    }
    if ((phaseMask & clockPhases) && !noClockControl) {
        // A restored HARD curve needs its restriction even when failure happened
        // before the CURVE phase. Keep protection on all uncertain rollbacks;
        // the caller already reports rollback uncertainty to the user.
        lb_log("rollback: retaining clock protection (outgoing hard=%d, restore ok=%d)\n",
            linux_snapshot_curve_needs_a_pin(t, snapshot), ok);
        ok = false;
    }
    if (!ok) gc_strlcpy(err, errSize, "one or more GPU rollback phases failed");
    linux_backend_refresh(g);
    if (ok && (phaseMask & LINUX_MUTATION_MEM_OFFSET)) {
        g->memoryControlSurfaces = snapshot->memoryControlSurfaces;
        g->memoryAttemptedSurfaces = 0;
    }
    if (ok && !g->graphicsRecovery.attempted) {
        g->graphicsRecovery.covered = snapshot->graphicsPreimage.covered;
        g->graphicsRecovery.uncertain = snapshot->graphicsPreimage.uncertain;
        g->graphicsRecovery.ownedSurface = snapshot->graphicsPreimage.ownedSurface;
    }
    return ok;
}

#endif  // GREEN_CURVE_LINUX_BACKEND_ROLLBACK_H
