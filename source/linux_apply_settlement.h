// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_apply_settlement.h -- what the daemon knows after a hardware write.
//
// Two separate reasons make a setting unverified:
//   * uncertainDomains: a write or its rollback failed.  The value on the GPU
//     may be anything.
//   * lifecycleLostDomains: the GPU went through suspend and the settings were
//     not put back.  The intent is still wanted but not on the GPU.
// Only a write that covers a domain, a complete restore, or a Reset ends
// either one.  A partial Apply must not vouch for a domain it left alone:
// the next resume would then replay settings nobody confirmed.
//
// Included by linux_daemon.cpp after linux_fan_ownership.h.

#ifndef GREEN_CURVE_LINUX_APPLY_SETTLEMENT_H
#define GREEN_CURVE_LINUX_APPLY_SETTLEMENT_H

#include <memory>
#include <new>

#include "fan_recovery_policy.h"
#include "intent_readback_status.h"

// The previous intent an Apply builds on: the one in memory, else what the saved
// journal contributes (daemon_effective_apply_previous).  After a failure the
// old manual fan is dormant, so nothing may inherit it from either.
static const DesiredSettings* linux_daemon_apply_basis(const LinuxGpuController& ctl, bool fanHold,
    bool hadPrevious, const DesiredSettings* previousDesired, const LinuxJournalPin& journal,
    DesiredSettings* basisOut) {
    DesiredSettings disk = {};
    const DesiredSettings* previous = daemon_effective_apply_previous(
        ctl, hadPrevious, previousDesired, journal, &disk);
    if (!previous) return nullptr;
    DesiredSettings& basis = *basisOut;
    basis = *previous;
    if ((fanHold || linux_daemon_fan_dormant(ctl)) && daemon_desired_takes_manual_fan(&basis)) {
        dlog("daemon apply: dormant fan intent left out (hold=%d uncertain=%d mode=%d)\n",
             fanHold ? 1 : 0, ctl.stateUncertain ? 1 : 0, (int)basis.fanMode);
        fan_intent_strip(&basis);
    }
    return &basis;
}

// Settings only the saved journal remembers were not restored by this run.  They
// usually are still on the GPU, but a suspend or a driver restart takes them
// away; what the readback contradicts must not be reported as in force.
static gc_u32 linux_daemon_contradicted_basis_domains(LinuxGpuController& ctl, const DesiredSettings* basis) {
    if (!basis) return 0u;
    std::unique_ptr<ServiceResponse> live(new (std::nothrow) ServiceResponse());
    if (!live) return linux_daemon_request_domains(*basis);
    populate_snapshot(ctl, &live->snapshot, &live->controlState);
    live->desired = *basis;
    live->state.activeDesiredValid = 1;
    gc_u32 gone = compare_intent_to_readback(live.get()).divergedDomains &
        ~(gc_u32)SERVICE_MUTATION_DOMAIN_FAN;
    // The driver has no way to read a clock pin back.
    if (basis->hasLock && basis->lockMode == LOCK_MODE_HARD) gone |= (gc_u32)SERVICE_MUTATION_DOMAIN_LOCK;
    if (gone) dlog("daemon apply: saved settings 0x%x are not on the GPU any more and stay unconfirmed\n", (unsigned)gone);
    return gone;
}

// Checked before any write.
static bool daemon_fan_request_allowed(const LinuxGpuController& ctl, const DesiredSettings& hardware,
    const ServiceRequest* req, gc_u32 unverifiedBefore, bool fanHold, char* why, size_t whySize) {
    const FanRecoveryVerdict verdict = fan_recovery_request_verdict(fanHold, fan_recovery_shown_serial(ctl.fanFault),
        hardware, req->flags, req->expectedFanFaultSerial);
    if (verdict != FAN_RECOVERY_ALLOWED) {
        gc_snprintf(why, whySize, "Apply refused: %s", fan_recovery_refusal_text(verdict));
        dlog("daemon apply: manual fan refused during the emergency hold (mode=%d percent=%d flags=0x%x"
             " answers=%u current=%u)\n", (int)hardware.fanMode, hardware.fanPercent,
             (unsigned)req->flags, (unsigned)req->expectedFanFaultSerial, (unsigned)ctl.fanFault.serial);
        return false;
    }
    if (!fan_request_is_manual(hardware)) return true;
    gc_u32 remaining = linux_daemon_remaining_unverified_after_apply(
        unverifiedBefore, ctl.uncertainDomains, hardware, fanHold);
    // A leftover clock limit only keeps the GPU cooler.
    if (ctl.lockOpenByLimitOnly) remaining &= ~(gc_u32)SERVICE_MUTATION_DOMAIN_LOCK;
    if (!remaining) return true;
    char names[96] = {};
    intent_readback_domain_list(remaining, names, sizeof(names));
    gc_snprintf(why, whySize,
        "Apply aborted before hardware write: manual fan control cannot start while other"
        " settings are unconfirmed (%s); use Auto fan, set those as well, or Reset", names);
    dlog("daemon apply: manual fan refused; unverified after apply=0x%x\n", (unsigned)remaining);
    return false;
}

// What a committed write did to a fan failure.  It is history once the manual
// setting it asked for runs, or once the driver confirmed the fan as its own.
// Until then the hold stays, and with it the record that tells clients about it.
// The marker says a manual duty may outlive this process; an intent without a
// fan does not end that.  `deliberate`: a user's Apply also ends a stall record.
static void daemon_settle_committed_fan(LinuxGpuController& ctl, const DesiredSettings& hardware,
    const DesiredSettings& committed, const char* why, bool deliberate) {
    auto settled = [&]() {
        ctl.fanRecoveryHold = false;
        if (deliberate && hardware.hasFan) daemon_fan_fault_clear(ctl, why);
        else linux_daemon_clear_stale_handback_fault(ctl);
    };
    if (daemon_desired_takes_manual_fan(&committed)) {
        if (hardware.hasFan) settled();
        return;
    }
    const bool held = linux_daemon_fan_in_emergency_hold(ctl);
    if (!ctl.fanOwnershipMarkerCommitted && !(held && hardware.hasFan)) {
        if (hardware.hasFan) settled();
        return;
    }
    // Without a policy getter the accepted Auto write is the only evidence.
    const bool driverOwned = linux_backend_fans_are_auto(&ctl.gpu) ||
        (hardware.hasFan && !ctl.gpu.nvml.getFanControlPolicy);
    if (driverOwned) {
        if (ctl.fanOwnershipMarkerCommitted) daemon_fan_ownership_retire(ctl, why);
        settled();
        return;
    }
    if (hardware.hasFan) {
        ctl.fanRecoveryHold = true;
        if (!fan_recovery_hold_published(ctl.fanFault))
            daemon_fan_fault_record(ctl, SERVICE_FAN_FAULT_REPEATED_FAILURES, SERVICE_FAN_HANDBACK_FAILED,
                                    0u, 0, 0ull, "the driver accepted automatic fan control but did not confirm it");
    }
    dlog("daemon fan ownership: marker %s (%s); a fan is still under manual control"
         " (fanWritten=%d hold=%d fault=%u)\n", ctl.fanOwnershipMarkerCommitted ? "retained" : "missing", why,
         hardware.hasFan ? 1 : 0, ctl.fanRecoveryHold ? 1 : 0, (unsigned)ctl.fanFault.serial);
}

// After a committed Apply: keep whatever it did not cover unverified.
static void daemon_settle_committed_domains(LinuxGpuController& ctl, gc_u32 remaining) {
    const bool wasUncertain = ctl.stateUncertain;
    const gc_u32 before = linux_daemon_unverified_domains(ctl);
    ctl.lifecycleLostDomains = 0;
    ctl.uncertainDomains = remaining;
    if (!(remaining & SERVICE_MUTATION_DOMAIN_LOCK)) ctl.lockOpenByLimitOnly = false;
    ctl.stateUncertain = remaining != 0;
    if (before || remaining) {
        char names[96] = {};
        intent_readback_domain_list(remaining, names, sizeof(names));
        dlog("daemon apply: unverified settings 0x%x -> 0x%x [%s]\n",
             (unsigned)before, (unsigned)remaining, names);
    }
    if (remaining && !wasUncertain) ++ctl.uncertainSerial;
}

// A resume whose restore wrote nothing left the retained settings unverified.
// This alone is not an uncertain state: nothing was disturbed, and the next
// resume may still put everything back.
static void daemon_note_settings_lost(LinuxGpuController& ctl, const char* why) {
    if (!ctl.hasActiveDesired) return;
    // The fan worker reasserts and verifies an owned fan by itself.
    const gc_u32 retained = linux_daemon_owned_domains_mask(ctl) &
        ~(gc_u32)(ctl.stateUncertain ? 0 : SERVICE_MUTATION_DOMAIN_FAN);
    if (ctl.stateUncertain) linux_daemon_add_uncertain(ctl, retained);
    else ctl.lifecycleLostDomains |= retained;
    dlog("daemon state: settings not restored (%s); uncertain=0x%x lost=0x%x\n",
         why && why[0] ? why : "unspecified", (unsigned)ctl.uncertainDomains,
         (unsigned)ctl.lifecycleLostDomains);
}

#endif  // GREEN_CURVE_LINUX_APPLY_SETTLEMENT_H
