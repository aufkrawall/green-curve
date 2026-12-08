// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Windows half of vf_tail_floor_policy.h: the measured flatten-tail depth's
// lifetime in g_app, its one config.ini value, and the depth the planner and
// the service snapshot read.  Included from main.cpp after main_gpu_state.cpp
// (config storage lock) and ahead of every reader.
//
// The process that owns the GPU (the service, or a GUI applying on its own)
// keeps the record with its VF topology and NvAPI image identity and loads it
// once per config path.  A GUI served by the service never reads the file: it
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

// Once per config path (the service re-points it on a user switch).  Zero
// steady-state I/O: the path compare is the only per-call cost.
static void vf_tail_floor_load_if_needed() {
    if (g_app.vfTailFloorAdopted || !g_app.configPath[0]) return;
    if (strcmp(s_vfTailFloorLoadedFrom, g_app.configPath) == 0) return;
    char buf[160] = {};
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) return;
    gc_GetPrivateProfileStringUtf8(VF_TAIL_FLOOR_CONFIG_SECTION, VF_TAIL_FLOOR_CONFIG_KEY, "",
        buf, sizeof(buf), g_app.configPath);
    leave_config_storage_lock(configMutex);
    StringCchCopyA(s_vfTailFloorLoadedFrom, ARRAY_COUNT(s_vfTailFloorLoadedFrom), g_app.configPath);
    trim_ascii(buf);
    VfTailFloor stored = {};
    if (buf[0] && !vf_tail_floor_parse(buf, &stored)) {
        debug_log("tail floor: ignoring unreadable stored record (%u chars)\n",
            (unsigned int)strlen(buf));
    }
    g_app.vfTailFloor = stored;
    if (stored.valid) vf_tail_floor_log("loaded", stored);
}

static void vf_tail_floor_persist() {
    if (g_app.vfTailFloorAdopted || !g_app.configPath[0]) return;
    char value[160] = {};
    const bool store = vf_tail_floor_format(g_app.vfTailFloor, value, sizeof(value));
    HANDLE configMutex = nullptr;
    if (!enter_config_storage_lock(&configMutex)) {
        debug_log("tail floor: config lock unavailable; record kept in memory only\n");
        return;
    }
    if (store) {
        char section[192] = {};
        StringCchPrintfA(section, ARRAY_COUNT(section), "%s=%s%c%c",
            VF_TAIL_FLOOR_CONFIG_KEY, value, '\0', '\0');
        gc_WritePrivateProfileSectionUtf8(VF_TAIL_FLOOR_CONFIG_SECTION, section, g_app.configPath);
    } else {
        gc_WritePrivateProfileStringUtf8(VF_TAIL_FLOOR_CONFIG_SECTION, nullptr, nullptr,
            g_app.configPath);
    }
    leave_config_storage_lock(configMutex);
    StringCchCopyA(s_vfTailFloorLoadedFrom, ARRAY_COUNT(s_vfTailFloorLoadedFrom), g_app.configPath);
    debug_log("tail floor: %s config record\n", store ? "stored" : "cleared");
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
    return vf_tail_floor_current_khz();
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
static VfTailFloorUpdate vf_tail_floor_record_measurement(const VfTailFloorMeasurement& m) {
    if (g_app.vfTailFloorAdopted) return VF_TAIL_FLOOR_UPDATE_NONE;
    vf_tail_floor_load_if_needed();
    const VfTailFloorUpdate update = vf_tail_floor_update(&g_app.vfTailFloor, m,
        vf_tail_floor_current_topology_key(), g_app.nvapiImageVersionMs,
        g_app.nvapiImageVersionLs);
    debug_log("tail floor: measurement %s\n", vf_tail_floor_update_name(update));
    if (update == VF_TAIL_FLOOR_UPDATE_NONE) return update;
    if (update == VF_TAIL_FLOOR_UPDATE_LEARNED) vf_tail_floor_log("learned", g_app.vfTailFloor);
    vf_tail_floor_persist();
    return update;
}
