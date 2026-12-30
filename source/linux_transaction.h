// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_LINUX_TRANSACTION_H
#define GREEN_CURVE_LINUX_TRANSACTION_H

enum LinuxMutationPhase {
    LINUX_MUTATION_RESET_BASELINE = 1u << 0,
    LINUX_MUTATION_GPU_OFFSET = 1u << 1,
    LINUX_MUTATION_MEM_OFFSET = 1u << 2,
    LINUX_MUTATION_POWER = 1u << 3,
    LINUX_MUTATION_CURVE = 1u << 4,
    LINUX_MUTATION_LOCK = 1u << 5,
    LINUX_MUTATION_FAN = 1u << 6,
    LINUX_MUTATION_XBAR = 1u << 7,
    LINUX_MUTATION_SYS_CLK = 1u << 8,
    LINUX_MUTATION_VIDEO_CLK = 1u << 9,
    // F-APPLY-CEILING (see apply_clock_ceiling_policy.h).  Arms the requested
    // lock target as a locked-clock CEILING before anything else runs, so the
    // reset-to-stock that drops the old ceiling, and the curve write that
    // raises the new one, both happen under a cap.  LINUX_MUTATION_LOCK stays
    // last and still establishes the authoritative final state.
    LINUX_MUTATION_LOCK_CEILING = 1u << 10,
};

// Optional advanced domains participate in Reset only when the backend has
// published exact readback plus a writable surface.  A readable-but-not-
// writable ClkDomains block must never make an otherwise valid core reset
// fail.
static inline unsigned int linux_advanced_phases_for_available_domains(
    unsigned int availableMutationDomains) {
    unsigned int phases = 0;
    if (availableMutationDomains & SERVICE_MUTATION_DOMAIN_XBAR)
        phases |= LINUX_MUTATION_XBAR;
    if (availableMutationDomains & SERVICE_MUTATION_DOMAIN_SYS_CLK)
        phases |= LINUX_MUTATION_SYS_CLK;
    if (availableMutationDomains & SERVICE_MUTATION_DOMAIN_VIDEO_CLK)
        phases |= LINUX_MUTATION_VIDEO_CLK;
    return phases;
}

// Required core mutation domains that every reset-capable GPU must provide.
// Power is deliberately optional: mobile/surfaceless GPUs expose no power
// control surface (or driver refuses power control), but can and should
// still reset the controls the driver exposes. Fan control can be omitted
// only when the driver has positively reported that there are no fans.
static inline unsigned int linux_reset_required_mutation_domains(bool fanKnownAbsent = false) {
    return SERVICE_MUTATION_DOMAIN_RESET_BASELINE |
           SERVICE_MUTATION_DOMAIN_GPU_OFFSET |
           SERVICE_MUTATION_DOMAIN_MEM_OFFSET |
           SERVICE_MUTATION_DOMAIN_VF_CURVE |
           SERVICE_MUTATION_DOMAIN_LOCK |
           (fanKnownAbsent ? 0u : SERVICE_MUTATION_DOMAIN_FAN);
}

static inline bool linux_reset_preflight_domains_supported(
    unsigned int availableMutationDomains, int powerLimitDefaultmW,
    bool fanKnownAbsent = false) {
    unsigned int required = linux_reset_required_mutation_domains(fanKnownAbsent);
    if ((availableMutationDomains & required) != required) return false;
    bool hasPower = (availableMutationDomains & SERVICE_MUTATION_DOMAIN_POWER) != 0;
    if (hasPower && powerLimitDefaultmW <= 0) return false;
    return true;
}

static inline bool linux_reset_owned_domains_supported(
    unsigned int ownedDomains, unsigned int availableMutationDomains,
    int powerLimitDefaultmW) {
    if (ownedDomains == 0) return false;
    if ((availableMutationDomains & ownedDomains) != ownedDomains) return false;
    if ((ownedDomains & SERVICE_MUTATION_DOMAIN_POWER) && powerLimitDefaultmW <= 0)
        return false;
    return true;
}

static inline unsigned int linux_reset_phases_for_owned_domains(
    unsigned int ownedDomains) {
    unsigned int phases = 0;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_LOCK) phases |= LINUX_MUTATION_LOCK;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_GPU_OFFSET) phases |= LINUX_MUTATION_GPU_OFFSET;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_MEM_OFFSET) phases |= LINUX_MUTATION_MEM_OFFSET;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_VF_CURVE) phases |= LINUX_MUTATION_CURVE;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_FAN) phases |= LINUX_MUTATION_FAN;
    if (ownedDomains & SERVICE_MUTATION_DOMAIN_POWER) phases |= LINUX_MUTATION_POWER;
    phases |= linux_advanced_phases_for_available_domains(ownedDomains);
    return phases;
}

static inline unsigned int linux_reset_phases_for_available_domains(
    unsigned int availableMutationDomains) {
    unsigned int phases = LINUX_MUTATION_LOCK | LINUX_MUTATION_GPU_OFFSET |
        LINUX_MUTATION_MEM_OFFSET | LINUX_MUTATION_CURVE;
    if (availableMutationDomains & SERVICE_MUTATION_DOMAIN_FAN)
        phases |= LINUX_MUTATION_FAN;
    if (availableMutationDomains & SERVICE_MUTATION_DOMAIN_POWER) {
        phases |= LINUX_MUTATION_POWER;
    }
    phases |= linux_advanced_phases_for_available_domains(availableMutationDomains);
    return phases;
}


struct LinuxMutationResult {
    bool success;
    bool anyWrite;
    bool rollbackAttempted;
    bool rollbackSucceeded;
    bool memoryReleased;
    unsigned int attemptedPhases;
    unsigned int completedPhases;
    unsigned int failedPhases;
};

typedef bool (*LinuxTransactionStepFn)(void* context, unsigned int phase);
typedef bool (*LinuxTransactionRollbackFn)(void* context, unsigned int attemptedPhases);

// Pure ordered transaction core. A failed phase may have partially written, so
// rollback receives every attempted phase, not only fully completed phases.
static inline LinuxMutationResult linux_execute_transaction(
    unsigned int requestedPhases, LinuxTransactionStepFn step,
    LinuxTransactionRollbackFn rollback, void* context, bool powerAfterCurve = false) {
    LinuxMutationResult result = {};
    const unsigned int order[] = {
        // F-APPLY-CEILING must be first: everything after it can raise a clock,
        // starting with the reset that removes whatever was capping it.
        LINUX_MUTATION_LOCK_CEILING,
        LINUX_MUTATION_RESET_BASELINE, LINUX_MUTATION_GPU_OFFSET,
        LINUX_MUTATION_MEM_OFFSET, powerAfterCurve ? 0u : LINUX_MUTATION_POWER,
        LINUX_MUTATION_XBAR, LINUX_MUTATION_SYS_CLK,
        LINUX_MUTATION_VIDEO_CLK, LINUX_MUTATION_CURVE,
        powerAfterCurve ? LINUX_MUTATION_POWER : 0u,
        LINUX_MUTATION_LOCK, LINUX_MUTATION_FAN,
    };
    if (!step) return result;
    for (unsigned int phase : order) {
        if (!(requestedPhases & phase)) continue;
        result.anyWrite = true;
        result.attemptedPhases |= phase;
        if (!step(context, phase)) {
            result.failedPhases |= phase;
            result.rollbackAttempted = true;
            result.rollbackSucceeded = rollback && rollback(context, result.attemptedPhases);
            return result;
        }
        result.completedPhases |= phase;
    }
    result.success = true;
    return result;
}

#endif
