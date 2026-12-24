// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Where the process that writes the GPU keeps its two records about it: the
// selective GPU offset it last applied ([runtime]) and the measured
// flatten-tail depth ([vf_tail_floor]).
//
// The service keeps them in its own data folder. They describe the GPU, not
// an account, and config.ini belongs to the signed-in user: that account's
// processes rewrite the whole file under a lock LocalSystem does not take
// (config_storage_lock_win32.h), so the service only ever reads it. A window
// served by the service has no record of its own; it shows what the service
// reports. Only a process that applies without the service uses its own
// account's config.ini.

#ifndef GREEN_CURVE_GPU_RECORD_STORE_POLICY_H
#define GREEN_CURVE_GPU_RECORD_STORE_POLICY_H

#define GPU_RECORD_STORE_FILE_NAME "gpu-records.ini"

enum GpuRecordStore {
    GPU_RECORD_STORE_NONE = 0,       // not this process's record
    GPU_RECORD_STORE_SERVICE_DATA,   // the service's own data folder
    GPU_RECORD_STORE_OWN_CONFIG,     // this process's own account config.ini
};

static inline GpuRecordStore gpu_record_store_select(bool isServiceProcess,
                                                     bool servedByService) {
    if (isServiceProcess) return GPU_RECORD_STORE_SERVICE_DATA;
    return servedByService ? GPU_RECORD_STORE_NONE : GPU_RECORD_STORE_OWN_CONFIG;
}

enum GpuRecordLoadStep {
    GPU_RECORD_LOAD_USE_STORE = 0,   // the store decides, with or without a record
    GPU_RECORD_LOAD_IMPORT,          // no record yet: read the one kept in config.ini
    GPU_RECORD_LOAD_RETRY_LATER,     // no record and no signed-in user known yet
};

// Records used to be kept in the signed-in user's config.ini. While the
// service has none of its own it reads that one once; before a user is known
// the question stays open, so an early Apply does not settle it.
static inline GpuRecordLoadStep gpu_record_load_step(GpuRecordStore store, bool storeHasRecord,
                                                     bool userConfigKnown) {
    if (store != GPU_RECORD_STORE_SERVICE_DATA || storeHasRecord)
        return GPU_RECORD_LOAD_USE_STORE;
    return userConfigKnown ? GPU_RECORD_LOAD_IMPORT : GPU_RECORD_LOAD_RETRY_LATER;
}

#endif  // GREEN_CURVE_GPU_RECORD_STORE_POLICY_H
