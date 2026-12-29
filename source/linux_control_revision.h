// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_control_revision.h -- whether an editor still sees the settings the
// daemon runs.  The generation and topology checks prove the same GPU, not the
// same settings: another client may have applied something in between, and the
// editor would then write its older values back.  Included by linux_daemon.cpp.

#ifndef GREEN_CURVE_LINUX_CONTROL_REVISION_H
#define GREEN_CURVE_LINUX_CONTROL_REVISION_H

#include "intent_readback_status.h"
#include "service_control_review_revision.h"

static void daemon_describe_unverified(const LinuxGpuController& ctl, char* out, size_t size) {
    char names[96] = {};
    intent_readback_domain_list(ctl.uncertainDomains, names, sizeof(names));
    gc_snprintf(out, size, "not confirmed on the GPU: %s; explicit Apply/Reset is required",
                names[0] ? names : "daemon state");
}

// The owned-intent fingerprint an editor's Apply is checked against.  It also
// moves with the recovery state: a draft made before a failure was reviewed
// against something that no longer holds.
static gc_u64 linux_daemon_control_revision(const LinuxGpuController& ctl) {
    gc_u64 basis = 14695981039346656037ull;
    const auto feed = [&](gc_u64 value) { basis = (basis ^ value) * 1099511628211ull; };
    feed(linux_daemon_unverified_domains(ctl));
    feed(ctl.stateUncertain ? 1u : 0u);
    feed(linux_daemon_fan_in_emergency_hold(ctl) ? 1u : 0u);
    feed(ctl.fanFault.serial);
    return service_control_review_revision(basis,
        ctl.hasActiveDesired ? &ctl.activeDesired : nullptr);
}

static bool daemon_control_revision_matches(const LinuxGpuController& ctl,
    const ServiceRequest* req, ServiceResponse* resp) {
    if (!req->expectedControlRevision) return true;
    const gc_u64 current = linux_daemon_control_revision(ctl);
    if (current == req->expectedControlRevision) return true;
    resp->status = SERVICE_STATUS_STALE_STATE;
    gc_strlcpy(resp->message, sizeof(resp->message),
        "the active settings changed since this editor read them; nothing was written."
        " Review the refreshed values and apply again");
    dlog("daemon mutation rejected before write: control revision expected=%016llx current=%016llx"
         " uncertain=0x%x lost=0x%x hold=%d\n",
         (unsigned long long)req->expectedControlRevision, (unsigned long long)current,
         (unsigned)ctl.uncertainDomains, (unsigned)ctl.lifecycleLostDomains,
         linux_daemon_fan_in_emergency_hold(ctl) ? 1 : 0);
    return false;
}

#endif  // GREEN_CURVE_LINUX_CONTROL_REVISION_H
