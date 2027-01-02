// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_LINUX_TUI_INTERNAL_H
#define GREEN_CURVE_LINUX_TUI_INTERNAL_H

#include "linux_daemon.h"
#include "linux_port.h"
#include "linux_tui_authority.h"
#include "linux_tui_edit_policy.h"
#include "linux_tui_layout.h"
#include "linux_tui_diagnostic_policy.h"
#include "linux_startup_sync.h"
#include "profile_editor_transfer.h"
#include "profile_capture_proposals.h"
#include "linux_tui_review_context.h"
#include "fan_fault_notice_policy.h"
#include "fan_heat_notice_policy.h"
#include "linux_tui_draft_origin.h"
#include "linux_tui_draft_rebase.h"
#include "fan_recovery_policy.h"
#include "unverified_domains_policy.h"

#include <string>
#include <vector>

struct TuiEditState {
    bool active;
    TuiField field;
    int index;
    char text[32];
    // Whole contents pre-selected, so the next accepted keystroke replaces the
    // value instead of appending to it.  Set on entry, dropped by a second
    // click into the same field.  See linux_tui_edit_policy.h.
    bool selectAll;
};

struct TuiState {
    DesiredSettings desired;
    DesiredSettings acceptedDesired;
    ServiceResponse service;
    bool serviceOnline;
    bool draftAttached;
    LinuxTuiDraftBinding draftBinding;
    bool dirty;
    bool loadedProfile;
    // The record the editor last read from or wrote to a slot; a Load asks
    // before replacing the editor only when the draft differs from it
    // (linux_tui_draft_origin.h).
    TuiSlotRecord slotRecord;
    bool profileLoadPending;
    bool profileLoadPresented;
    int pendingProfileSlot;
    DesiredSettings pendingProfile;
    // Save into a slot another profile lives in (linux_tui_profile_save.h).
    bool saveConfirmPending;
    bool saveConfirmPresented;
    int pendingSaveSlot;
    DesiredSettings pendingSave;
    TuiCaptureView capture;
    bool capturePresented;
    std::unique_ptr<HardwareCaptureObservation> captureObservation;
    std::unique_ptr<ProfileCaptureProposals> captureProposals;
    ProfileCaptureProposalContext captureProposalContext{};
    LinuxTuiReviewContext captureReviewContext{};
    std::unique_ptr<PinObservationResult> capturePinObservation;
    std::vector<std::string> captureLines;
    TuiTransferView transfer;
    bool transferPresented = false;
    std::string transferPath;
    std::unique_ptr<ProfileEditorTransferProbe> transferProbe;
    std::vector<std::string> transferLines;
    int currentSlot;
    // Live sensor strip in header row 2 (key i); config.ini [ui] live_sensors.
    bool showSensors;
    // Last logged live-sensor availability (tui_log_live_sensor_transition).
    unsigned long long sensorLogKey;
    TuiTab tab;
    int selectedPoint;
    // Selection the auto-reveal last scrolled into view.  -1 forces one reveal
    // on the first frame; after that only a real selection change re-reveals,
    // so scrolling is never undone.
    int revealedPoint;
    int vfScroll;
    int fanScroll;
    int focusIndex;
    bool running;
    bool forceFullRender;
    int renderedWidth;
    int renderedHeight;
    unsigned long long nextTelemetryMs;
    unsigned long long escapePendingSince;
    char configPath[LINUX_PATH_MAX];
    // What the daemon would write at the next boot when the policy is
    // `profile N`, read back with GET_STARTUP_POLICY rather than assumed.  It
    // is refreshed only when something can have moved it (init, a profile
    // write, a policy change), never on the 1 Hz telemetry tick.
    DesiredSettings startupSnapshot;
    bool startupSnapshotKnown;
    StartupSnapshotState startupSnapshotState;
    TuiStartupPickerView startupPicker;
    char status[512];
    // The automatic-restore lockout this TUI last saw in an answered snapshot
    // (gc_auto_restore_notice_observe); a disconnect does not reset it.
    gc_u32 noticeObservedLockout;
    // The v39 fan fault this TUI last announced (gc_fan_fault_observe).
    GcFanFaultObserver fanFaultObserver;
    GcFanHeatObserver fanHeatObserver;
    // Whether the fan the editor shows was chosen by the user since the last
    // fan failure (fan_recovery_policy.h).
    FanRecoveryChoice fanChoice;
    // What the last refresh merged into a staged draft.
    TuiDraftRebase lastRebase;
    ProbeSummary probe;
    GpuAdapterInfo targetGpu;
    // config.ini's GPU, resolved against the first adapter list the daemon
    // answers with (tui_adopt_configured_gpu), or the one `--gpu` or the
    // selector chose.  Apply, Reset and a startup-profile bind are blocked
    // until it resolves AND is the GPU shown (linux_tui_shown_gpu_write).
    // The selector steps from it (linux_tui_selector_origin).
    LinuxConfiguredGpu configuredGpu;
    // The last adoption step, so its log line and status line change only on
    // a transition instead of once per telemetry tick.  Reset when the daemon
    // goes offline, so a reconnect says again why writes are blocked.
    LinuxTuiGpuAdoption gpuAdoption;
    // The last switch to the selected GPU the daemon answered with a refusal,
    // and its reason; not asked again until something it depends on changes.
    LinuxTuiSwitchRefusal switchRefusal;
    char switchRefusalReason[192];
    // A daemon without a GPU backend was asked once (per daemon instance, or
    // again on an explicit Refresh) to bring it up for config.ini's GPU
    // (linux_configured_gpu_bring_up_target).
    bool backendBringUpAsked;
    gc_u64 backendBringUpInstance;
    TuiEditState edit;
    TuiLayout layout;
    std::vector<std::string> renderedRows;
    std::string inputBuffer;
};

enum TuiInputType {
    TUI_INPUT_NONE = 0,
    TUI_INPUT_CHARACTER,
    TUI_INPUT_ESCAPE,
    TUI_INPUT_ENTER,
    TUI_INPUT_BACKSPACE,
    TUI_INPUT_TAB,
    TUI_INPUT_SHIFT_TAB,
    TUI_INPUT_UP,
    TUI_INPUT_DOWN,
    TUI_INPUT_LEFT,
    TUI_INPUT_RIGHT,
    TUI_INPUT_PAGE_UP,
    TUI_INPUT_PAGE_DOWN,
    TUI_INPUT_CTRL_PAGE_UP,
    TUI_INPUT_CTRL_PAGE_DOWN,
    TUI_INPUT_HOME,
    TUI_INPUT_END,
    TUI_INPUT_F1,
    TUI_INPUT_MOUSE,
};

struct TuiInputEvent {
    TuiInputType type;
    char character;
    int mouseX;
    int mouseY;
    int mouseButton;
    bool mousePress;
};

unsigned long long tui_monotonic_ms();
bool tui_refresh_service(TuiState* state, bool userRequested,
                         const GpuAdapterInfo* requestedTarget = nullptr);
// False, with the reason on the status line, while config.ini's GPU has not
// resolved and no GPU was selected in the TUI, or while the selected GPU is
// not the one shown.
bool tui_configured_gpu_allows_write(TuiState* state, const char* action);
// The GPU selector: one step of `delta` adapters from the selected GPU, true
// once the daemon shows the chosen GPU and it became the session's selection.
bool tui_select_gpu_step(TuiState* state, int delta);
void tui_recompute_dirty(TuiState* state);
// Read the daemon's boot-apply snapshot back and compare it with the profile
// slot the policy names.  Cheap and explicit: one request, only at the points
// where the answer can have changed.
void tui_refresh_startup_snapshot(TuiState* state);
void tui_apply_action(TuiState* state, const ClickAction& action);
void tui_answer_profile_load(TuiState* state, bool discard);
void tui_answer_profile_save(TuiState* state, bool replace);
void tui_begin_edit(TuiState* state, TuiField field, int index);
void tui_commit_edit(TuiState* state);
void tui_cancel_edit(TuiState* state);
void tui_handle_character(TuiState* state, char character);
void tui_handle_event(TuiState* state, const TuiInputEvent& event);
void tui_render(TuiState* state);
// Bound a candidate VF scroll offset to [0, last page of populated points].
int tui_clamp_vf_scroll(const TuiState& state, int candidate);
bool tui_read_input(TuiState* state);
bool tui_parse_next_event(std::string* buffer, TuiInputEvent* event);

#endif
