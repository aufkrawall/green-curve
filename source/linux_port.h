// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_LINUX_PORT_H
#define GREEN_CURVE_LINUX_PORT_H

#include <stddef.h>
#include <stdio.h>

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

#define APP_NAME "Green Curve"
#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif
#define CONFIG_FILE_NAME "config.ini"
#define APP_LINUX_PROBE_FILE "greencurve_linux_probe.md"
#define APP_LINUX_ASSETS_DIR "linux-artifacts"

#define LINUX_PATH_MAX 4096

// Shared GPU/IPC data model: VF_NUM_POINTS, FAN_CURVE_MAX_*, CONFIG_NUM_SLOTS,
// CONFIG_DEFAULT_SLOT, FAN_MODE_*, FanCurvePoint, FanCurveConfig, LockMode and
// DesiredSettings all come from gpu_core.h so the Linux client and the daemon
// share one definition (and the wire protocol struct).
#include "gpu_core.h"
// initialize_desired_settings_defaults() / normalize_desired_settings_for_ui():
// pure, header-only, and covered by the regression harness.
#include "desired_settings_ui_policy.h"
#include "linux_cli_fan_override_policy.h"
// LinuxGpuSelectionRecord and LinuxConfiguredGpu: config.ini's GPU selection.
#include "linux_gpu_selection.h"

// What `--startup-profile` / `--show-startup` asked the client to do with the
// daemon's boot-apply policy.  The policy modes themselves are the shared
// SERVICE_STARTUP_POLICY_* values, because the daemon owns the record.
enum LinuxStartupPolicyAction {
    LINUX_STARTUP_POLICY_ACTION_NONE = 0,  // not requested on this command line
    LINUX_STARTUP_POLICY_ACTION_SHOW = 1,
    LINUX_STARTUP_POLICY_ACTION_SET = 2,
};

struct LinuxCliOptions {
    bool recognized;
    bool showHelp;
    // Set by the terminal relaunch (linux_terminal_launch.cpp) and by the
    // generated .desktop entries.  Guards against relaunching forever and makes
    // an error hold the window open instead of closing it unread.
    bool fromDesktop;
    int startupPolicyAction;  // LinuxStartupPolicyAction
    int startupPolicyMode;    // ServiceStartupPolicyMode when action == SET
    int startupPolicySlot;    // 1..CONFIG_NUM_SLOTS when mode == PROFILE
    bool dump;
    bool json;
    bool dumpLive;
    bool jsonLive;
    bool probe;
    bool reset;
    bool saveConfig;
    bool applyConfig;
    bool writeAssets;
    bool tui;
    bool daemon;
    bool serviceInstall;
    bool serviceRemove;
    // Sent by greencurve-resume.service after the machine wakes up.  Not a
    // user-facing verb in the same sense as the others; it is listed in --help
    // so an administrator reading the unit can find out what it does.
    bool resumeRestore;
    // Run by greencurve-boot-end.service as the boot shuts down
    // (linux_boot_end_policy.h); listed in --help for the same reason.
    bool bootEndShutdown;
    bool selfTest;
    bool clkDomainDump;
    bool hasConfigPath;
    bool hasProbeOutputPath;
    bool hasAssetsDir;
    bool hasProfileSlot;
    bool hasGpuTarget;
    int profileSlot;
    GpuAdapterInfo gpuTarget;
    char configPath[LINUX_PATH_MAX];
    char probeOutputPath[LINUX_PATH_MAX];
    char assetsDir[LINUX_PATH_MAX];
    char error[256];
    DesiredSettings desired;
    LinuxFanCliOverrideMask fanOverrides;
};

struct ProbeSummary {
    bool completed;
    bool isRoot;
    bool hasWayland;
    bool hasDisplay;
    bool hasNvidiaSmi;
    bool hasSystemctl;
    bool hasSudo;
    bool hasPkexec;
    char sessionType[32];
    char currentDesktop[128];
    char reportPath[LINUX_PATH_MAX];
    char summary[256];
};

void trim_ascii(char* s);
bool streqi_ascii(const char* a, const char* b);
bool parse_int_strict(const char* s, int* out);
void set_message(char* dst, size_t dstSize, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
bool parse_fan_value(const char* text, bool* isAuto, int* pct);
const char* fan_mode_label(int mode);
// The fan-curve math is declared by fan_curve.h and defined once in
// fan_curve.cpp, which the Linux binary now links.  Redeclaring it here is what
// let a diverged private copy live in linux_port.cpp unnoticed.
#include "fan_curve.h"
bool desired_has_any_action(const DesiredSettings* desired);
bool get_executable_path(char* dst, size_t dstSize);
bool default_linux_config_path(char* dst, size_t dstSize);
bool default_probe_output_path(const char* configPath, char* dst, size_t dstSize);
bool default_assets_output_dir(const char* configPath, char* dst, size_t dstSize);
void merge_desired_settings(DesiredSettings* base, const DesiredSettings* incoming);
bool merge_linux_cli_desired_settings(DesiredSettings* base,
                                      const LinuxCliOptions* opts,
                                      char* err, size_t errSize);
bool parse_linux_cli_options(int argc, char** argv, LinuxCliOptions* opts);
void print_linux_help();
struct ProfileDestinationTopology;
int load_selected_profile_slot(const char* path);
// The first element represents slot 1. Reads slot presence without decoding profiles.
bool load_saved_profile_slots(const char* path, bool (&saved)[CONFIG_NUM_SLOTS],
                              char* err, size_t errSize);
bool load_profile_from_config_path_for_destination(const char* path, int slot,
    const ProfileDestinationTopology* destination, DesiredSettings* desired,
    char* err, size_t errSize, bool* needsLiveOut = nullptr);
bool load_default_or_selected_profile_for_destination(const char* path, int* slot,
    const ProfileDestinationTopology* destination, DesiredSettings* desired,
    char* err, size_t errSize, bool* needsLiveOut = nullptr);
bool load_profile_from_config_path(const char* path, int slot, DesiredSettings* desired, char* err, size_t errSize);
bool load_default_or_selected_profile(const char* path, int* slot, DesiredSettings* desired, char* err, size_t errSize);
bool save_profile_to_config_path(const char* path, int slot, const DesiredSettings* desired, char* err, size_t errSize);
bool clear_profile_from_config_path(const char* path, int slot,
                                    char* err, size_t errSize);
// `[debug] enabled` from config.ini; returns `defaultValue` when the file or
// the key is absent (the config is optional on Linux).
int load_linux_debug_enabled(const char* configPath, int defaultValue);
// config.ini [ui] presentation preferences (the TUI's live sensor strip).
// A missing file or key yields defaultValue; save keeps every other key.
int load_linux_ui_int(const char* configPath, const char* key, int defaultValue);
bool save_linux_ui_int(const char* configPath, const char* key, int value,
                       char* err, size_t errSize);
bool parse_linux_gpu_bdf(const char* text, GpuAdapterInfo* target);
void format_linux_gpu_bdf(const GpuAdapterInfo* target, char* text, size_t textSize);
// config.ini [gpu]: the selected adapter plus its location role (see
// GpuLocationRole); an absent role loads as GPU_LOCATION_ROLE_UNRECORDED.  A
// damaged or unreadable record is MALFORMED, not absent
// (linux_gpu_selection_record_parse).
LinuxGpuSelectionRecord load_linux_gpu_selection(const char* path,
                                                 GpuAdapterInfo* target,
                                                 GpuLocationRole* roleOut = nullptr);
bool save_linux_gpu_selection(const char* path, const GpuAdapterInfo* target,
                              GpuLocationRole role, char* err, size_t errSize);
// linux_gpu_target_config.cpp: `--gpu` validation and persistence, and
// config.ini's selection (LinuxConfiguredGpu, linux_gpu_selection.h) for
// client requests.  Resolution rewrites a moved or role-less record.
bool linux_gpu_target_select_exact(const char* configPath,
                                   GpuAdapterInfo* target,
                                   char* err, size_t errSize);
// `explicitTarget` (from --gpu) wins over the record in config.ini.
void linux_configured_gpu_load(const char* configPath,
                               const GpuAdapterInfo* explicitTarget,
                               LinuxConfiguredGpu* gpu);
// Resolves a pending or unvalidated selection against an adapter list the
// caller already holds (the TUI's refreshed snapshot).
void linux_configured_gpu_resolve_against(const char* configPath,
                                          LinuxConfiguredGpu* gpu,
                                          const GpuAdapterInfo* adapters,
                                          unsigned int count);
// The target a read names: the live adapter, or none (the daemon's current
// GPU) when the selection did not resolve.
const GpuAdapterInfo* linux_gpu_target_for_read(const char* configPath,
                                                LinuxConfiguredGpu* gpu);
// The target a write names; false, with the reason in `err`, when the
// selection did not resolve and the write must not reach the daemon.
bool linux_gpu_target_for_write(const char* configPath,
                                LinuxConfiguredGpu* gpu,
                                const GpuAdapterInfo** target,
                                char* err, size_t errSize);
bool run_linux_probe(const char* outputPath, ProbeSummary* summary, char* err, size_t errSize);
bool write_linux_assets(const char* outputDir, const char* execPath, const char* configPath, char* err, size_t errSize);
void print_desired_settings_text(FILE* out, int slot, const DesiredSettings* desired);
void print_desired_settings_json(FILE* out, int slot, const DesiredSettings* desired);
void print_linux_live_state_text(FILE* out, const ServiceResponse* response);
void print_linux_live_state_json(FILE* out, const ServiceResponse* response);
// `configured` is config.ini's selection as loaded; the TUI resolves it against
// the first adapter list the daemon answers with.
int linux_run_tui(const char* configPath, int initialSlot, DesiredSettings* initialDesired,
                  const LinuxConfiguredGpu* configured);

#endif
