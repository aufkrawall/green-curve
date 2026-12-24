// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows half of vf_tail_floor_policy.h: the measured flatten-tail depth's
// lifetime in g_app, its one stored value, and the depth the planner and the
// service snapshot read.  Included from main.cpp after main_gpu_state.cpp and
// gpu_record_store.h (where the record is kept) and ahead of every reader.
//
// The process that owns the GPU (the service, or a GUI applying on its own)
// keeps the record with its VF topology and NvAPI image identity and loads it
// once per store path.  A GUI served by the service never reads the file: it
// adopts the value the service published for the GPU it actually drives
// (main_state_sync.cpp, protocol v41), so the two cannot judge a request with
// different depths.

#define VF_TAIL_FLOOR_CONFIG_SECTION "vf_tail_floor"
#define VF_TAIL_FLOOR_CONFIG_KEY "record"

static char s_vfTailFloorLoadedFrom[MAX_PATH] = {};

static unsigned int vf_tail_floor_current_topology_key() {
    return vf_floor_topology_key(g_app.curve, VF_NUM_POINTS, 0);
}

static void vf_tail_floor_log(const char* what, const VfTailFloor& f) {
    debug_log("tail floor: %s valid=%d effective=%d kHz written=%d kHz samples=%d"
              " topology=0x%08X driver=%u.%u\n",
        what, f.valid ? 1 : 0, f.effectiveMinKHz, f.writtenKHz, f.samples, f.topologyKey,
        f.driverVersionMs, f.driverVersionLs);
}

static void vf_tail_floor_persist();

// Once per store path.  Zero steady-state I/O: naming the store and the path
// compare under g_appLock are the only per-call cost.  While the service has
// no record of its own it reads the one an earlier build kept in the signed-in
// user's config.ini, once, and copies it into its store (gpu_record_load_step).
static void vf_tail_floor_load_if_needed() {
    char storePath[MAX_PATH] = {};
    if (!gpu_record_store_path(storePath, sizeof(storePath))) return;
    char userConfigPath[MAX_PATH] = {};
    EnterCriticalSection(&g_appLock);
    const bool load = vf_tail_floor_should_load_from_config(
        g_app.vfTailFloorAdopted, storePath, s_vfTailFloorLoadedFrom);
    if (load) StringCchCopyA(userConfigPath, ARRAY_COUNT(userConfigPath), g_app.configPath);
    LeaveCriticalSection(&g_appLock);
    if (!load) return;
    char buf[160] = {};
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        debug_log("tail floor: config lock unavailable while loading; will retry\n");
        return;
    }
    gc_GetPrivateProfileStringUtf8(VF_TAIL_FLOOR_CONFIG_SECTION, VF_TAIL_FLOOR_CONFIG_KEY, "",
        buf, sizeof(buf), storePath);
    trim_ascii(buf);
    const GpuRecordLoadStep step = gpu_record_load_step(gpu_record_store(), buf[0] != 0,
        userConfigPath[0] != 0);
    if (step == GPU_RECORD_LOAD_IMPORT) {
        gc_GetPrivateProfileStringUtf8(VF_TAIL_FLOOR_CONFIG_SECTION, VF_TAIL_FLOOR_CONFIG_KEY, "",
            buf, sizeof(buf), userConfigPath);
        trim_ascii(buf);
    }
    leave_config_storage_lock(configMutex);
    if (step == GPU_RECORD_LOAD_RETRY_LATER) {
        debug_log_on_change("tail floor: no stored record and no signed-in user yet; asked again later\n");
        return;
    }
    VfTailFloor stored = {};
    if (buf[0] && !vf_tail_floor_parse(buf, &stored)) {
        debug_log("tail floor: ignoring unreadable stored record (%u chars)\n",
            (unsigned int)strlen(buf));
    }
    bool applied = false;
    bool skippedConcurrent = false;
    EnterCriticalSection(&g_appLock);
    if (!g_app.vfTailFloorAdopted) {
        if (vf_tail_floor_should_load_from_config(
                g_app.vfTailFloorAdopted, storePath, s_vfTailFloorLoadedFrom)) {
            StringCchCopyA(s_vfTailFloorLoadedFrom, ARRAY_COUNT(s_vfTailFloorLoadedFrom), storePath);
            g_app.vfTailFloor = stored;
            applied = true;
        } else {
            skippedConcurrent = true;
        }
    }
    LeaveCriticalSection(&g_appLock);
    if (applied) {
        if (stored.valid) vf_tail_floor_log(
            step == GPU_RECORD_LOAD_IMPORT ? "imported from the user's config" : "loaded", stored);
        else debug_log("tail floor: no stored record\n");
        if (stored.valid && step == GPU_RECORD_LOAD_IMPORT) vf_tail_floor_persist();
    } else if (skippedConcurrent) {
        debug_log("tail floor: skipped stale load (already updated)\n");
    }
}

static void vf_tail_floor_persist() {
    char storePath[MAX_PATH] = {};
    if (!gpu_record_store_path(storePath, sizeof(storePath))) return;
    VfTailFloor snapshot = {};
    EnterCriticalSection(&g_appLock);
    const bool canPersist = !g_app.vfTailFloorAdopted;
    if (canPersist) snapshot = g_app.vfTailFloor;
    LeaveCriticalSection(&g_appLock);
    if (!canPersist) return;
    char value[160] = {};
    const bool store = vf_tail_floor_format(snapshot, value, sizeof(value));
    char section[192] = {};
    if (store) StringCchPrintfA(section, ARRAY_COUNT(section), "%s=%s%c%c",
        VF_TAIL_FLOOR_CONFIG_KEY, value, '\0', '\0');
    if (!gpu_record_store_write(VF_TAIL_FLOOR_CONFIG_SECTION, store ? section : nullptr)) return;
    EnterCriticalSection(&g_appLock);
    if (!g_app.vfTailFloorAdopted)
        StringCchCopyA(s_vfTailFloorLoadedFrom, ARRAY_COUNT(s_vfTailFloorLoadedFrom), storePath);
    LeaveCriticalSection(&g_appLock);
    debug_log("tail floor: %s record\n", store ? "stored" : "cleared");
}

// The in-memory depth (kHz, < 0) for this GPU and driver, or 0.  No I/O: the
// service snapshot reads this on every state request.
static int vf_tail_floor_current_khz() {
    if (g_app.vfTailFloorAdopted)
        return vf_tail_floor_record_sane(g_app.vfTailFloor) ? g_app.vfTailFloor.effectiveMinKHz : 0;
    if (!vf_tail_floor_matches(g_app.vfTailFloor, vf_tail_floor_current_topology_key(),
            g_app.nvapiImageVersionMs, g_app.nvapiImageVersionLs)) return 0;
    return g_app.vfTailFloor.effectiveMinKHz;
}

// The depth the planner judges a FLATTEN tail with on this GPU, or 0 when
// nothing applies (the range minimum then rules).  Planning happens on Apply
// and on the GUI's draft check, never per tick, so it may load the record.
static int vf_tail_floor_plan_khz() {
    vf_tail_floor_load_if_needed();
    EnterCriticalSection(&g_appLock);
    const int khz = vf_tail_floor_current_khz();
    LeaveCriticalSection(&g_appLock);
    return khz;
}

// GUI served by the service: take the depth the service applies.  Logged
// once per change of the adopted value.
static void vf_tail_floor_adopt_from_service(const ServiceVfTailFloor& record) {
    const VfTailFloor next = service_vf_tail_floor_adopt(record);
    const bool changed = !g_app.vfTailFloorAdopted ||
        next.valid != g_app.vfTailFloor.valid ||
        next.effectiveMinKHz != g_app.vfTailFloor.effectiveMinKHz ||
        next.writtenKHz != g_app.vfTailFloor.writtenKHz;
    g_app.vfTailFloor = next;
    g_app.vfTailFloorAdopted = true;
    if (changed) vf_tail_floor_log("adopted from service", next);
}

// Fold one measurement into the stored record and persist a change.
// Synchronizes g_app.vfTailFloor under g_appLock while keeping disk I/O
// strictly outside the lock.
static VfTailFloorUpdate vf_tail_floor_record_measurement(const VfTailFloorMeasurement& m) {
    vf_tail_floor_load_if_needed();
    const unsigned int topoKey = vf_tail_floor_current_topology_key();
    VfTailFloorUpdate update = VF_TAIL_FLOOR_UPDATE_NONE;
    VfTailFloor learnedSnapshot = {};
    EnterCriticalSection(&g_appLock);
    if (!g_app.vfTailFloorAdopted) {
        update = vf_tail_floor_update(&g_app.vfTailFloor, m, topoKey,
            g_app.nvapiImageVersionMs, g_app.nvapiImageVersionLs);
        if (update == VF_TAIL_FLOOR_UPDATE_LEARNED) learnedSnapshot = g_app.vfTailFloor;
    }
    LeaveCriticalSection(&g_appLock);
    debug_log("tail floor: measurement %s\n", vf_tail_floor_update_name(update));
    if (update == VF_TAIL_FLOOR_UPDATE_NONE) return update;
    if (update == VF_TAIL_FLOOR_UPDATE_LEARNED) vf_tail_floor_log("learned", learnedSnapshot);
    vf_tail_floor_persist();
    return update;
}
