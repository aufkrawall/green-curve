// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Pure, terminal-I/O-free layout model for the dependency-free Linux TUI.
// Rendering and hit testing consume the same cell grid and action rectangles;
// resizing can therefore never leave stale or offset mouse targets.

#ifndef GREEN_CURVE_LINUX_TUI_LAYOUT_H
#define GREEN_CURVE_LINUX_TUI_LAYOUT_H

#include <stdint.h>
#include <string>
#include <vector>

#include "gpu_core.h"
#include "profile_capture_representation.h"
#include "intent_readback_status.h"
#include "startup_snapshot_policy.h"

enum TuiTab {
    TUI_TAB_VF = 0,
    TUI_TAB_FAN = 1,
    TUI_TAB_PROFILES = 2,
    TUI_TAB_ADVANCED = 3,
    TUI_TAB_COUNT = 4,
};

enum TuiBreakpoint {
    TUI_BREAKPOINT_TOO_SMALL = 0,
    TUI_BREAKPOINT_COMPACT = 1,
    TUI_BREAKPOINT_MEDIUM = 2,
    TUI_BREAKPOINT_WIDE = 3,
    // Below the full view's 72x24: slot, state, Load and Apply only.
    TUI_BREAKPOINT_MINI = 4,
};

enum { TUI_FULL_COLS = 72, TUI_FULL_ROWS = 24, TUI_MINI_COLS = 40, TUI_MINI_ROWS = 8 };

static inline const char* tui_breakpoint_name(TuiBreakpoint breakpoint) {
    switch (breakpoint) {
        case TUI_BREAKPOINT_TOO_SMALL: return "too-small";
        case TUI_BREAKPOINT_COMPACT: return "compact";
        case TUI_BREAKPOINT_MEDIUM: return "medium";
        case TUI_BREAKPOINT_WIDE: return "wide";
        case TUI_BREAKPOINT_MINI: return "mini";
        default: return "unknown";
    }
}

enum TuiStyle : uint8_t {
    TUI_STYLE_DEFAULT = 0,
    TUI_STYLE_PANEL,
    TUI_STYLE_BORDER,
    TUI_STYLE_TITLE,
    TUI_STYLE_TEXT,
    TUI_STYLE_MUTED,
    TUI_STYLE_DIM,
    TUI_STYLE_GREEN,
    TUI_STYLE_CYAN,
    TUI_STYLE_ORANGE,
    TUI_STYLE_RED,
    TUI_STYLE_VIOLET,
    TUI_STYLE_BUTTON,
    TUI_STYLE_BUTTON_SELECTED,
    TUI_STYLE_FIELD,
    TUI_STYLE_FIELD_ACTIVE,
    // Pre-selected contents of an open field: the next keystroke replaces them.
    // Inverted against FIELD_ACTIVE so the state is visible rather than being
    // something the user only discovers by typing.
    TUI_STYLE_FIELD_SELECTED,
    TUI_STYLE_ROW_ALT,
    TUI_STYLE_ROW_SELECTED,
    TUI_STYLE_ROW_LOCKED,
    TUI_STYLE_COUNT,
};

enum TuiField {
    TUI_FIELD_NONE = 0,
    TUI_FIELD_GPU_OFFSET,
    TUI_FIELD_EXCLUDED_POINTS,
    TUI_FIELD_MEMORY_OFFSET,
    TUI_FIELD_POWER_LIMIT,
    TUI_FIELD_VF_TARGET,
    TUI_FIELD_FAN_FIXED,
    TUI_FIELD_FAN_POLL,
    TUI_FIELD_FAN_HYSTERESIS,
    TUI_FIELD_FAN_ZERO_RPM_HYSTERESIS,
    TUI_FIELD_FAN_TEMPERATURE,
    TUI_FIELD_FAN_PERCENT,
    TUI_FIELD_XBAR_OFFSET,
    TUI_FIELD_XBAR_MSVDD,
    TUI_FIELD_SYS_CLK_OFFSET,
    TUI_FIELD_VIDEO_CLK_OFFSET,
};

enum ActionType {
    ACTION_NONE = 0,
    ACTION_QUIT,
    ACTION_TAB_SET,
    ACTION_GPU_SELECT_DELTA,
    ACTION_REFRESH,
    ACTION_APPLY,
    ACTION_APPLY_RESET,
    ACTION_FIELD_EDIT,
    ACTION_FIELD_STEP,
    ACTION_LOCK_CYCLE,
    ACTION_VF_SELECT,
    ACTION_VF_SCROLL,
    ACTION_FAN_MODE_SET,
    ACTION_FAN_POINT_ENABLE,
    ACTION_FAN_ZERO_RPM_TOGGLE,
    ACTION_SLOT_DELTA,
    ACTION_LOAD,
    ACTION_PROFILE_LOAD_DISCARD,
    ACTION_PROFILE_LOAD_KEEP,
    ACTION_PROFILE_SAVE_REPLACE,
    ACTION_PROFILE_SAVE_KEEP,
    ACTION_CAPTURE_SOURCE,
    ACTION_CAPTURE_DOMAIN,
    ACTION_CAPTURE_READ,
    ACTION_CAPTURE_REPRESENTATION,
    ACTION_CAPTURE_SLOT,
    ACTION_CAPTURE_OBSERVE_PIN,
    ACTION_CAPTURE_ACCEPT,
    ACTION_CAPTURE_CANCEL,
    ACTION_TRANSFER_BEGIN,
    ACTION_TRANSFER_PATH,
    ACTION_TRANSFER_MODE,
    ACTION_TRANSFER_RECORD,
    ACTION_TRANSFER_SLOT,
    ACTION_TRANSFER_FORMAT,
    ACTION_TRANSFER_MEMORY,
    ACTION_TRANSFER_CURVE,
    ACTION_TRANSFER_PREVIEW,
    ACTION_TRANSFER_COMMIT,
    ACTION_TRANSFER_CANCEL,
    ACTION_SAVE,
    ACTION_CLEAR_PROFILE,
    ACTION_RESET_DRAFT,
    ACTION_PROBE,
    ACTION_WRITE_ASSETS,
    ACTION_EXPORT_LIVE_TEXT,
    ACTION_EXPORT_LIVE_JSON,
    ACTION_STARTUP_POLICY_OPEN,
    ACTION_STARTUP_POLICY_SET,
    ACTION_STARTUP_POLICY_CANCEL,
    // Footer slot arrows: select the previous (-1) / next (+1) SAVED slot.
    // Selecting never loads; Load is its own key and button.
    ACTION_SLOT_STEP_SAVED,
    // Header row 2: switch between the live sensor strip and the GPU
    // metadata line (key i); remembered in config.ini [ui] live_sensors.
    ACTION_SENSOR_TOGGLE,
};

struct TuiRect {
    int x;
    int y;
    int width;
    int height;
};

struct TuiCell {
    char glyph[5];
    uint8_t style;
};

struct ClickAction {
    int x1;
    int y1;
    int x2;
    int y2;
    ActionType type;
    int index;
    int value;
    int context;
};

enum TuiPointRule {
    TUI_POINT_LIVE = 0,
    TUI_POINT_EXCLUDED,
    TUI_POINT_GPU_OFFSET,
    TUI_POINT_ABSOLUTE,
    TUI_POINT_FLATTEN_KNEE,
    TUI_POINT_FLATTEN_TAIL,
    TUI_POINT_HARD_PIN,
};

struct TuiPointValues {
    bool populated;
    int ordinal;
    unsigned int voltageMv;
    int baseMHz;
    int liveMHz;
    int liveOffsetMHz;
    int targetMHz;
    int deltaMHz;
    TuiPointRule rule;
};

// "Import current GPU settings": report holds one value line per capture
// group (profile_capture_save.h), then plain notes.
struct TuiCaptureView {
    bool active = false, hasObservation = false, failed = false, pinObservable = false;
    unsigned int included = 0, available = 0, shown = 0, representations = 0;
    ProfileCaptureRepresentation representation = PROFILE_CAPTURE_EXACT;
    int slot = 1, scroll = 0;
    std::string choice, destination;
    const std::vector<std::string>* report = nullptr;
};

// Export: rows are slots 1..5. Import: rows are the file's records, each with
// a destination slot. report holds one summary line per row, then notes.
struct TuiTransferView {
    bool active = false, importing = false, probed = false, pathEditing = false, selectAll = false;
    bool legacyFile = false, askMemory = false, askCurve = false, confirmOverwrite = false, canRun = false;
    int rows = 0, format = 0, memory = 0, curve = 0, scroll = 0;
    bool rowEnabled[5]{}, rowAvailable[5]{};
    int rowSlot[5]{1, 2, 3, 4, 5};
    std::string path;
    const std::vector<std::string>* report = nullptr;
};

struct TuiStartupPickerView {
    bool open;
    bool bankReadable;
    bool savedSlots[CONFIG_NUM_SLOTS];
};

struct TuiViewModel {
    const DesiredSettings* desired;
    const ServiceResponse* service;
    int currentSlot;
    // The slot the editor's content came from (0: none of them), which the
    // selected slot need not be (linux_tui_draft_origin.h).
    int editorSlot;
    TuiTab tab;
    int selectedPoint;
    int vfScroll;
    int fanScroll;
    int focusIndex;
    bool dirty;
    bool profileLoadPending;
    int pendingProfileSlot;
    bool saveConfirmPending;
    int pendingSaveSlot;
    TuiCaptureView capture;
    TuiTransferView transfer;
    bool serviceOnline;
    bool draftAttached;
    bool editing;
    TuiField editField;
    int editIndex;
    const char* editText;
    // Whole value pre-selected, so it renders highlighted and the next
    // keystroke replaces it.  See linux_tui_edit_policy.h.
    bool editSelectAll;
    const char* configPath;
    const char* status;
    const char* selectedGpu;
    unsigned int gpuCount;
    bool probeCompleted;
    const char* probeSummary;
    const char* probeReportPath;
    // Daemon boot-apply policy as last published in the state envelope.
    unsigned int startupPolicyMode;
    unsigned int startupPolicySlot;
    TuiStartupPickerView startupPicker;
    // Whether the snapshot the daemon would write at the next boot still equals
    // the profile it names. Rendered as a warning on the control itself,
    // because "PROFILE 1" otherwise reads as "profile 1 as it is now".
    StartupSnapshotState startupSnapshotState;
    // Comparison of active Green Curve intent with the latest hardware
    // readback. The editor intentionally keeps showing configured intent;
    // presentation must separately disclose overrides and unavailable reads.
    IntentReadbackStatus intentReadback;
    // Header row 2 shows the live sensor strip (live_sensor_strip.h) instead
    // of the VF-point/phase/generation line.
    bool showSensors;
};

struct TuiLayout {
    int width;
    int height;
    TuiBreakpoint breakpoint;
    bool tooSmall;  // Below the mini view: no controls, no keys but leaving.
    std::vector<TuiCell> cells;
    std::vector<ClickAction> actions;
    TuiRect graphRect;
    int vfFirstVisible;
    int vfVisibleRows;
    bool captureVisible = false;
    int captureVisibleRows = 0, captureLineCount = 0;
    bool transferVisible = false;
    int transferVisibleRows = 0, transferLineCount = 0;
    bool startupPickerVisible = false;
    // Rows the fan-point table can draw; zero when the fan tab is not laid out.
    // Used to stop wheel/page scrolling at the end of that list too.
    int fanVisibleRows;
};

int tui_display_columns(const std::string& text);
// Slot selector text: "SLOT 3" (selected only), "SLOT 3 (loaded)" or
// "SLOT 3 (editor 2)" when the editor still holds another slot.
enum { TUI_SLOT_LABEL_COLUMNS = 17 };
void tui_slot_label(char* out, size_t size, int currentSlot, int editorSlot);
extern const char* const TUI_KEY_HELP;
int tui_column_to_byte_offset(const std::string& text, int column);
// Header readback banner: `label` followed by the affected domains
// ("... READBACK PARTIAL: vf-curve,clock-lock "), or `label` alone when the
// named form would not fit in `width` columns.  Returns `out`.
const char* tui_readback_banner(char* out, size_t size, const char* label,
                                gc_u32 domains, int width);
bool tui_rect_contains(const TuiRect& rect, int x, int y);
bool tui_layout_actions_valid(const TuiLayout& layout);
const char* tui_point_rule_label(TuiPointRule rule);
TuiPointValues tui_point_values(const TuiViewModel& vm, int pointIndex);
// Largest first-visible VF index that still fills `visibleRows` with populated
// points, i.e. the scroll position showing the end of the list.  Pure, so the
// wheel/page clamp is covered by the regression harness.
int tui_vf_max_first_visible(const TuiViewModel& vm, int visibleRows);

// First-visible index that brings `selectedPoint` on screen near the top, with
// a bounded amount of context above it, clamped to the end of the list.
int tui_vf_reveal_first_visible(const TuiViewModel& vm, int selectedPoint,
                                int visibleRows);

// Lowest index the VF table lists. The driver's flat low-voltage floor (45
// consecutive 180 MHz points on an RTX 5070) is not listed: those rows are
// identical and any target written there is clamped straight back to the floor.
// A selection inside the floor lowers the bound, so what the user points at is
// never invisible.
// The floor rule is shared with the daemon's anchor/target validation and the
// Windows editor: vf_writable_point_policy.h (VF_MIN_FLAT_FLOOR_RUN).
int tui_vf_first_listed_point(const TuiViewModel& vm);
// Populated points the bound above hides, for the "N flat pts hidden" note.
int tui_vf_hidden_low_point_count(const TuiViewModel& vm);

// Reveal-on-select, never reveal-on-render.
//
// Scrolling the selected point off screen is exactly what the user asked for by
// turning the wheel, so the auto-reveal must fire only when the *selection*
// moved since it was last honoured.  Running it every frame made the wheel
// unusable: the view walked down a few rows and snapped straight back to the
// selected point, over and over.
static inline bool tui_selection_needs_reveal(int selectedPoint,
                                              int revealedPoint) {
    return selectedPoint >= 0 && selectedPoint != revealedPoint;
}
int tui_nearest_graph_point(const TuiViewModel& vm, const TuiRect& graph,
                            int mouseX);
void build_tui_layout(const TuiViewModel& vm, int width, int height,
                      TuiLayout* out);

#endif  // GREEN_CURVE_LINUX_TUI_LAYOUT_H
