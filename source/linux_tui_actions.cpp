// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "linux_tui_internal.h"

#include "linux_debug_log.h"
#include "linux_cli_profile_load.h"
#include "linux_gpu_selection.h"
#include "linux_transaction.h"
#include "linux_vf_baseline_policy.h"
// The lockout notice tui_refresh_service() puts on the status line.
#include "linux_auto_restore_policy.h"
#include "auto_apply_failure_notice_policy.h"
#include "profile_save_policy.h"
#include "linux_tui_profile_load.h"
#include "linux_tui_slot_state.h"
#include "profile_slot_cycle_policy.h"
#include "linux_tui_transfer.h"
#include "profile_slot_io_linux.h"
#include "profile_document_slot.h"
#include "platform.h"
#include "nvml_pin_observation_sampler.h"
#include "desired_scalar_editor.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {

int clamp_int(int value, int minimum, int maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

const GpuAdapterInfo* selected_adapter(const ServiceResponse& response) {
    return linux_tui_authoritative_gpu(&response);
}

#include "linux_tui_desired_runtime.cpp"

int useful_initial_point(const ServiceResponse& response,
                         const DesiredSettings& desired) {
    if (desired.hasLock && desired.lockCi >= 0 && desired.lockCi < VF_NUM_POINTS &&
        response.snapshot.curve[desired.lockCi].freq_kHz != 0) return desired.lockCi;
    int best = -1;
    unsigned int bestDistance = 0;
    for (int i = 0; i < VF_NUM_POINTS; ++i) {
        if (response.snapshot.curve[i].freq_kHz == 0) continue;
        unsigned int mv = response.snapshot.curve[i].volt_uV / 1000u;
        unsigned int distance = mv > 925 ? mv - 925 : 925 - mv;
        if (best < 0 || distance < bestDistance) {
            best = i;
            bestDistance = distance;
        }
    }
    return best >= 0 ? best : 0;
}

#include "linux_tui_authority_runtime.cpp"

TuiViewModel view_for_state(const TuiState& state) {
    TuiViewModel vm = {};
    vm.desired = &state.desired;
    vm.service = state.serviceOnline ? &state.service : nullptr;
    vm.currentSlot = state.currentSlot;
    vm.showSensors = state.showSensors;
    vm.tab = state.tab;
    vm.selectedPoint = state.selectedPoint;
    vm.vfScroll = state.vfScroll;
    vm.fanScroll = state.fanScroll;
    vm.serviceOnline = state.serviceOnline;
    vm.draftAttached = state.draftAttached;
    if (state.serviceOnline)
        vm.intentReadback = compare_intent_to_readback(&state.service);
    return vm;
}

int current_field_value(const TuiState& state, TuiField field, int index) {
    switch (field) {
        case TUI_FIELD_GPU_OFFSET: return state.desired.gpuOffsetMHz;
        case TUI_FIELD_EXCLUDED_POINTS:
            return state.desired.gpuOffsetExcludeLowCount;
        case TUI_FIELD_MEMORY_OFFSET: return state.desired.memOffsetMHz;
        case TUI_FIELD_POWER_LIMIT: return state.desired.powerLimitPct;
        case TUI_FIELD_FAN_FIXED: return state.desired.fanPercent;
        case TUI_FIELD_FAN_POLL: return state.desired.fanCurve.pollIntervalMs;
        case TUI_FIELD_FAN_HYSTERESIS:
            return state.desired.fanCurve.hysteresisC;
        case TUI_FIELD_FAN_ZERO_RPM_HYSTERESIS:
            return state.desired.fanCurve.zeroRpmHysteresisC;
        case TUI_FIELD_FAN_TEMPERATURE:
            return index >= 0 && index < FAN_CURVE_MAX_POINTS
                ? state.desired.fanCurve.points[index].temperatureC : 0;
        case TUI_FIELD_FAN_PERCENT:
            return index >= 0 && index < FAN_CURVE_MAX_POINTS
                ? state.desired.fanCurve.points[index].fanPercent : 0;
        case TUI_FIELD_XBAR_OFFSET:
            return state.desired.xbarOffsetKhz / 1000;
        case TUI_FIELD_XBAR_MSVDD:
            return state.desired.xbarMsvddOffsetUv / 1000;
        case TUI_FIELD_SYS_CLK_OFFSET:
            return state.desired.sysClkOffsetKhz / 1000;
        case TUI_FIELD_VIDEO_CLK_OFFSET:
            return state.desired.videoClkOffsetKhz / 1000;
        case TUI_FIELD_VF_TARGET: {
            TuiViewModel vm = view_for_state(state);
            return tui_point_values(vm, index).targetMHz;
        }
        default: return 0;
    }
}

int previous_enabled_fan_point(const DesiredSettings& desired, int index) {
    for (int i = index - 1; i >= 0; --i)
        if (desired.fanCurve.points[i].enabled) return i;
    return -1;
}

int next_enabled_fan_point(const DesiredSettings& desired, int index) {
    for (int i = index + 1; i < FAN_CURVE_MAX_POINTS; ++i)
        if (desired.fanCurve.points[i].enabled) return i;
    return -1;
}

void set_field_value(TuiState* state, TuiField field, int index, int value) {
    if (!field_edit_available(state, field)) return;
    DesiredSettings& desired = state->desired;
    DesiredSettings previousSettings = desired;
    switch (field) {
        case TUI_FIELD_GPU_OFFSET:
            desired.hasGpuOffset = true;
            desired.gpuOffsetMHz = clamp_int(value, -1000, 1000);
            break;
        case TUI_FIELD_EXCLUDED_POINTS:
            desired.hasGpuOffset = true;
            desired.gpuOffsetExcludeLowCount = clamp_int(value, 0,
                state->serviceOnline ? state->service.snapshot.numPopulated
                                     : VF_NUM_POINTS);
            break;
        case TUI_FIELD_MEMORY_OFFSET:
            if (!desired_memory_edit_physical_mhz(&desired, clamp_int(value, -3000, 3000))) {
                snprintf(state->status, sizeof(state->status), "Memory edit refused: stored control intent is invalid");
                linux_debug_logf("tui-edit: memory refused invalid stored intent"); return;
            }
            break;
        case TUI_FIELD_POWER_LIMIT:
            if (!desired_power_edit_percent(&desired, clamp_power_limit_pct(value))) {
                snprintf(state->status, sizeof(state->status), "Power edit refused: stored control intent is invalid");
                linux_debug_logf("tui-edit: power refused invalid stored intent"); return;
            }
            break;
        case TUI_FIELD_XBAR_OFFSET:
            desired.hasXbarOffsetKhz = true;
            desired.xbarOffsetKhz = clamp_int(value, -1000, 1000) * 1000;
            break;
        case TUI_FIELD_XBAR_MSVDD:
            desired.hasXbarMsvddOffsetUv = true;
            desired.xbarMsvddOffsetUv = clamp_int(value, -100, 100) * 1000;
            break;
        case TUI_FIELD_SYS_CLK_OFFSET:
            desired.hasSysClkOffsetKhz = true;
            desired.sysClkOffsetKhz = clamp_int(value, -1000, 1000) * 1000;
            break;
        case TUI_FIELD_VIDEO_CLK_OFFSET:
            desired.hasVideoClkOffsetKhz = true;
            desired.videoClkOffsetKhz = clamp_int(value, -1000, 1000) * 1000;
            break;
        case TUI_FIELD_VF_TARGET: {
            if (index < 0 || index >= VF_NUM_POINTS) return;
            int target = clamp_int(value, 1, 5000);
            TuiViewModel vm = view_for_state(*state);
            for (int i = index - 1; i >= 0; --i) {
                TuiPointValues previous = tui_point_values(vm, i);
                if (!previous.populated) continue;
                if (target < previous.targetMHz) target = previous.targetMHz;
                break;
            }
            for (int i = index + 1; i < VF_NUM_POINTS; ++i) {
                TuiPointValues next = tui_point_values(vm, i);
                if (!next.populated) continue;
                if (target > next.targetMHz &&
                    !(desired.hasLock && index >= desired.lockCi))
                    target = next.targetMHz;
                break;
            }
            if (desired.hasLock && index >= desired.lockCi) {
                desired.lockMHz = (unsigned int)target;
            } else {
                desired.hasCurvePoint[index] = true;
                desired.curvePointMHz[index] = (unsigned int)target;
                // Typed by hand: an absolute target from here on, whatever the
                // point may have been projected from before (Windows does the
                // same in ui_main_window.cpp).
                desired.curvePointFromGpuOffset[index] = 0;
            }
            state->selectedPoint = index;
            break;
        }
        case TUI_FIELD_FAN_FIXED:
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_FIXED;
            desired.fanAuto = false;
            desired.fanPercent = clamp_int(value, 0, 100);
            break;
        case TUI_FIELD_FAN_POLL:
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_CURVE;
            desired.fanCurve.pollIntervalMs =
                clamp_int(((value + 125) / 250) * 250, 250, 5000);
            break;
        case TUI_FIELD_FAN_HYSTERESIS:
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_CURVE;
            desired.fanCurve.hysteresisC = clamp_int(
                value, 0, FAN_CURVE_MAX_HYSTERESIS_C);
            break;
        case TUI_FIELD_FAN_ZERO_RPM_HYSTERESIS:
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_CURVE;
            desired.fanCurve.zeroRpmHysteresisC = (gc_u8)clamp_int(
                value, FAN_ZERO_RPM_MIN_HYSTERESIS_C,
                FAN_ZERO_RPM_MAX_HYSTERESIS_C);
            break;
        case TUI_FIELD_FAN_TEMPERATURE: {
            if (index < 0 || index >= FAN_CURVE_MAX_POINTS) return;
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_CURVE;
            desired.fanCurve.points[index].enabled = true;
            int minimum = 0, maximum = 100;
            int previous = previous_enabled_fan_point(desired, index);
            int next = next_enabled_fan_point(desired, index);
            if (previous >= 0)
                minimum = desired.fanCurve.points[previous].temperatureC + 1;
            if (next >= 0)
                maximum = desired.fanCurve.points[next].temperatureC - 1;
            desired.fanCurve.points[index].temperatureC =
                clamp_int(value, minimum, maximum);
            break;
        }
        case TUI_FIELD_FAN_PERCENT: {
            if (index < 0 || index >= FAN_CURVE_MAX_POINTS) return;
            desired.hasFan = true;
            desired.fanMode = FAN_MODE_CURVE;
            desired.fanCurve.points[index].enabled = true;
            int minimum = 0, maximum = 100;
            int previous = previous_enabled_fan_point(desired, index);
            int next = next_enabled_fan_point(desired, index);
            if (previous >= 0)
                minimum = desired.fanCurve.points[previous].fanPercent;
            if (next >= 0)
                maximum = desired.fanCurve.points[next].fanPercent;
            desired.fanCurve.points[index].fanPercent =
                clamp_int(value, minimum, maximum);
            break;
        }
        default:
            return;
    }
    if (state->serviceOnline) {
        gc_u32 missing = service_snapshot_missing_mutation_domains(
            &desired, &state->service.snapshot);
        if (missing != 0) {
            desired = previousSettings;
            snprintf(state->status, sizeof(state->status),
                "Edit would create a mixed unavailable request (missing domains=0x%02x); no value was staged",
                missing);
            return;
        }
    }
    if (field == TUI_FIELD_MEMORY_OFFSET)
        linux_debug_logf("tui-edit: memory physicalHz=%lld surface=%u", desired_memory_hz(desired),
            (unsigned)(desired.memOffsetPrecise ? desired.memOffsetSurface : 0));
    else if (field == TUI_FIELD_POWER_LIMIT) {
        const auto ratio = desired_power_ratio(desired);
        linux_debug_logf("tui-edit: power percent=%d ratio=%lld/%lld", desired.powerLimitPct, ratio.numerator, ratio.denominator);
    }
    tui_recompute_dirty(state);
    bind_current_draft(state);
    snprintf(state->status, sizeof(state->status),
             "Staged %s value: %d",
             field == TUI_FIELD_VF_TARGET ? "absolute VF target" : "control",
             current_field_value(*state, field, index));
}

void apply_lock_action(TuiState* state, int index, int requestedMode) {
    if (!state || !vf_editing_available(*state)) {
        if (state && state->serviceOnline)
            set_gpu_health_status(state, "VF tail editing disabled");
        else if (state)
            snprintf(state->status, sizeof(state->status),
                "VF tail editing disabled: daemon/topology unavailable");
        return;
    }
    if (index < 0 || index >= VF_NUM_POINTS) index = state->selectedPoint;
    TuiViewModel vm = view_for_state(*state);
    TuiPointValues values = tui_point_values(vm, index);
    if (!values.populated) {
        snprintf(state->status, sizeof(state->status),
                 "Select a populated VF point first");
        return;
    }
    int mode = requestedMode;
    if (requestedMode == 3) {
        if (!state->desired.hasLock || state->desired.lockCi != index)
            mode = LOCK_MODE_FLATTEN;
        else if (state->desired.lockMode == LOCK_MODE_FLATTEN)
            mode = LOCK_MODE_HARD;
        else
            mode = LOCK_MODE_NONE;
    }
    if (mode == LOCK_MODE_NONE) {
        state->desired.hasLock = false;
        state->desired.lockCi = -1;
        state->desired.lockMHz = 0;
        state->desired.lockMode = LOCK_MODE_NONE;
    } else {
        state->desired.hasLock = true;
        state->desired.lockCi = index;
        state->desired.lockMHz = (unsigned int)values.targetMHz;
        state->desired.lockMode = (LockMode)mode;
        state->desired.lockTracksAnchor = true;
        state->selectedPoint = index;
    }
    tui_recompute_dirty(state);
    bind_current_draft(state);
    snprintf(state->status, sizeof(state->status), "VF point #%d tail mode: %s",
             index, mode == LOCK_MODE_FLATTEN ? "flatten" :
             mode == LOCK_MODE_HARD ? "hard pin" : "off");
}

void set_daemon_failure(TuiState* state, const char* fallback,
                        const char* detail) {
    linux_tui_format_failure(state->status, sizeof(state->status),
                             fallback, detail);
}

#include "linux_tui_mutation_actions.cpp"
#include "linux_tui_startup_actions.cpp"

}  // namespace

unsigned long long tui_monotonic_ms() {
    struct timespec now = {};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (unsigned long long)now.tv_sec * 1000ULL +
           (unsigned long long)now.tv_nsec / 1000000ULL;
}

// A loaded slot the daemon already runs is not a pending change, although its
// fields never equal the projected accepted intent (linux_tui_draft_origin.h).
void tui_recompute_dirty(TuiState* state) {
    if (!state) return;
    const bool wasDirty = state->dirty;
    bool slotRuns = false;
    char detail[192] = {};
    state->dirty = tui_draft_dirty(state->desired, state->acceptedDesired,
        state->loadedProfile, state->serviceOnline, state->service,
        &slotRuns, detail, sizeof(detail));
    // Change-gated: the refresh tick recomputes this once a second.
    if (wasDirty != state->dirty)
        linux_debug_logf("tui-draft: dirty %d->%d loaded=%d slot=%d slotRuns=%d detail=%s",
                         wasDirty ? 1 : 0, state->dirty ? 1 : 0,
                         state->loadedProfile ? 1 : 0, state->currentSlot,
                         slotRuns ? 1 : 0, detail[0] ? detail : "-");
}
void tui_answer_profile_load(TuiState* state, bool discard) {
    if (state) tui_finish_profile_load(*state, discard,
        [](TuiState& draft) { bind_current_draft(&draft); tui_recompute_dirty(&draft); });
}

#include "linux_tui_refresh.cpp"
#include "linux_tui_capture_transport.h"
#include "linux_tui_capture_draft.h"

void tui_begin_edit(TuiState* state, TuiField field, int index) {
    if (!state || field == TUI_FIELD_NONE) return;
    if (!field_edit_available(state, field)) return;
    state->edit.active = true;
    state->edit.field = field;
    state->edit.index = index;
    snprintf(state->edit.text, sizeof(state->edit.text), "%d",
             current_field_value(*state, field, index));
    // Opening a field selects its contents, so the first digit typed replaces
    // the value rather than being appended to it.  A second click into the same
    // field drops the selection; see linux_tui_edit_policy.h.
    state->edit.selectAll = true;
    snprintf(state->status, sizeof(state->status),
             "Editing numeric value • typing replaces • click again to append • Enter commits • Esc cancels");
}

void tui_commit_edit(TuiState* state) {
    if (!state || !state->edit.active) return;
    int value = 0;
    if (!parse_int_strict(state->edit.text, &value)) {
        snprintf(state->status, sizeof(state->status),
                 "Invalid numeric value; edit remains active");
        return;
    }
    TuiField field = state->edit.field;
    int index = state->edit.index;
    state->edit = TuiEditState{};
    set_field_value(state, field, index, value);
}

void tui_cancel_edit(TuiState* state) {
    if (!state) return;
    state->edit = TuiEditState{};
    snprintf(state->status, sizeof(state->status), "Edit cancelled");
}

namespace {
// One read path for every Load: the footer, the Profiles tab and the quick
// switch.  Imported profiles load like any other slot; captures bound to
// curve voltages map onto the shown GPU's live curve.
bool read_profile_slot_for_load(TuiState* state, int slot, DesiredSettings& loaded,
                                char* why, size_t size) {
    LinuxProfileSlotIO io; ProfileCodecError error; bool found = false;
    auto source = std::make_unique<ProfileDocument>();
    if (!profile_document_slot_load(io, state->configPath, slot, *source, found, error)) {
        snprintf(why, size, "%s", error.message); return false;
    }
    if (!found) return load_profile_from_config_path(state->configPath, slot, &loaded, why, size);
    auto live = std::make_unique<ProfileDestinationTopology>();
    const auto& snapshot = state->service.snapshot;
    const bool haveLive = state->serviceOnline && profile_destination_from_vf_curve(snapshot.curve,
        vf_floor_topology_compute(snapshot.curve, snapshot.freqOffsets, VF_NUM_POINTS), *live);
    const bool repairedFlatTailOffset =
        !profile_document_requires_destination(*source) &&
        profile_indexed_document_has_legacy_flat_tail_offset_artifact(*source);
    if (!profile_slot_document_runtime(*source, haveLive ? live.get() : nullptr, loaded, why, size)) return false;
    if (repairedFlatTailOffset) {
        linux_debug_logf("profile load: slot %d repaired legacy flat-tail graphics offset artifact "
                         "(rawOffsetHz=%lld exclude=%d lockCi=%d lockMHz=%u -> 0 MHz)",
            slot, source->graphicsOffset.offsetHz,
            source->graphicsOffset.exclusionPolicy == PROFILE_EXCLUDE_LEGACY_COUNT
                ? source->graphicsOffset.excludeLowCount : 0,
            loaded.lockCi, loaded.lockMHz);
    }
    normalize_desired_settings_for_ui(&loaded);
    linux_debug_logf("profile load: slot %d converted portable record live=%d", slot, haveLive ? 1 : 0);
    return true;
}

void request_profile_slot_load(TuiState* state, int slot) {
    tui_request_profile_load_slot(*state, slot,
        [&](int target, DesiredSettings& loaded, char* why, size_t size) {
            return read_profile_slot_for_load(state, target, loaded, why, size);
        },
        [](TuiState& draft) { bind_current_draft(&draft); tui_recompute_dirty(&draft); });
}

// Quick switch: step to the previous/next SAVED slot and load it in one
// action, through the same read and unsaved-draft confirmation as Load.
void quick_switch_profile_slot(TuiState* state, int direction) {
    bool saved[CONFIG_NUM_SLOTS + 1] = {};
    LinuxProfileSlotIO io;
    ProfileCodecError error;
    if (!tui_profile_slots_read(io, state->configPath, saved, error)) {
        linux_debug_logf("profile-draft: quick switch slot read failed: %.160s", error.message);
        snprintf(state->status, sizeof(state->status),
                 "Profile slots could not be read: %.200s", error.message);
        return;
    }
    const int target = profile_slot_cycle_saved(state->currentSlot, direction,
                                                CONFIG_NUM_SLOTS, saved);
    linux_debug_logf("profile-draft: quick switch from=%d direction=%d target=%d",
                     state->currentSlot, direction, target);
    if (target == 0) {
        snprintf(state->status, sizeof(state->status),
                 "No saved profile slot to switch to; save one first");
        return;
    }
    request_profile_slot_load(state, target);
}

}  // namespace

void tui_handle_character(TuiState* state, char character) {
    if (!state) return;
    if (state->edit.active) {
        tui_edit_insert_character(state->edit.text, sizeof(state->edit.text),
                                  &state->edit.selectAll, character);
        return;
    }
    switch (character) {
        case 'q': case 'Q': state->running = false; break;
        case 'g': case 'G': apply_to_gpu(state); break;
        case 's': case 'S':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_SAVE,0,0,0});
            break;
        case 'l': case 'L':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_LOAD,0,0,0});
            break;
        case 'r': case 'R':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_REFRESH,0,0,0});
            break;
        case 'i': case 'I':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_SENSOR_TOGGLE,0,0,0});
            break;
        case '[':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_SLOT_QUICK_LOAD,0,-1,0});
            break;
        case ']':
            tui_apply_action(state, ClickAction{0,0,0,0,ACTION_SLOT_QUICK_LOAD,0,1,0});
            break;
        case '1': case '2': case '3': case '4': case '5':
            state->currentSlot = character - '0';
            snprintf(state->status, sizeof(state->status),
                     "Selected profile slot %d; press Load to stage it",
                     state->currentSlot);
            break;
        default: break;
    }
}

void tui_apply_action(TuiState* state, const ClickAction& action) {
    if (!state) return;
    if (state->startupPicker.open) {
        if (action.type == ACTION_STARTUP_POLICY_CANCEL ||
            (action.type == ACTION_STARTUP_POLICY_SET && state->layout.startupPickerVisible &&
             apply_startup_policy(state, (unsigned int)action.value, action.index))) {
            state->startupPicker.open = false;
            state->focusIndex = -1;
        }
        return;
    }
    LinuxProfileSlotIO transferStorage;
    if (tui_transfer_action(*state, action, transferStorage,
        [](TuiState& draft) { bind_current_draft(&draft); tui_recompute_dirty(&draft); })) return;
    const bool captureAction = action.type >= ACTION_CAPTURE_DOMAIN && action.type <= ACTION_CAPTURE_CANCEL;
    if (state->capture.active && !captureAction) return;
    if (!state->capture.active && captureAction) return;
    if (state->profileLoadPending) {
        if (action.type == ACTION_PROFILE_LOAD_DISCARD) tui_answer_profile_load(state, true);
        else if (action.type == ACTION_PROFILE_LOAD_KEEP) tui_answer_profile_load(state, false);
        return;
    }
    switch (action.type) {
        case ACTION_CAPTURE_SOURCE:
            tui_capture_begin(*state, [&](gc_u32 domains, HardwareCaptureObservation& out, ProfileCodecError& error) {
                return tui_read_capture(*state, domains, out, error, state->captureReviewContext, &state->captureProposalContext);
            }, transferStorage);
            break;
        case ACTION_CAPTURE_CANCEL: tui_capture_cancel(*state); break;
        case ACTION_CAPTURE_DOMAIN: (void)tui_capture_toggle_group(*state, action.index); break;
        case ACTION_CAPTURE_SLOT: (void)tui_capture_cycle_slot(*state, transferStorage); break;
        case ACTION_CAPTURE_READ:
            tui_capture_read(*state, [&](gc_u32 domains, HardwareCaptureObservation& out, ProfileCodecError& error) {
                return tui_read_capture(*state, domains, out, error, state->captureReviewContext, &state->captureProposalContext);
            });
            break;
        case ACTION_CAPTURE_REPRESENTATION:
            (void)tui_capture_cycle_representation(*state);
            break;
        case ACTION_CAPTURE_OBSERVE_PIN:
            (void)tui_capture_observe_pin(*state, [](const HardwareCaptureBinding& binding,
                    std::vector<PinWorkloadSample>& samples, char* err, size_t errSize) {
                return nvml_pin_observation_sample_burst(binding, PROFILE_PIN_OBS_DEFAULT_SAMPLES, samples, err, errSize,
                    []() -> void* { return pl_open_driver_library(PL_DRIVER_NVML); },
                    [](void* lib, const char* name) -> void* { return pl_lib_sym((PlLib)lib, name); },
                    [](void* lib) { pl_lib_close((PlLib)lib); });
            });
            break;
        case ACTION_CAPTURE_ACCEPT:
            (void)tui_capture_accept(*state, [&](int slot, const DesiredSettings& record, char* error, size_t size) {
                if (!save_profile_to_config_path(state->configPath, slot, &record, error, size)) return false;
                if (tui_slot_record_slot_rewritten(&state->slotRecord, slot))
                    linux_debug_logf("tui-draft: capture rewrote slot %d; editor copy is now unsaved", slot);
                sync_startup_snapshot_after_profile_write(state, slot, false);
                return true;
            });
            break;
        case ACTION_QUIT:
            state->running = false;
            break;
        case ACTION_TAB_SET:
            state->tab = (TuiTab)clamp_int(action.value,
                                           TUI_TAB_VF, TUI_TAB_ADVANCED);
            state->focusIndex = -1;
            break;
        case ACTION_GPU_SELECT_DELTA:
            tui_select_gpu_step(state, action.value);
            break;
        case ACTION_REFRESH:
            tui_refresh_service(state, true);
            break;
        case ACTION_APPLY:
            apply_to_gpu(state);
            break;
        case ACTION_APPLY_RESET:
            reset_gpu(state);
            break;
        case ACTION_FIELD_EDIT:
            tui_begin_edit(state, (TuiField)action.index, action.value);
            break;
        case ACTION_FIELD_STEP:
            set_field_value(state, (TuiField)action.index, action.context,
                current_field_value(*state, (TuiField)action.index,
                                    action.context) + action.value);
            break;
        case ACTION_LOCK_CYCLE:
            apply_lock_action(state, action.index, action.value);
            break;
        case ACTION_VF_SELECT:
            if (action.index >= 0) state->selectedPoint = action.index;
            break;
        case ACTION_VF_SCROLL:
            state->vfScroll = tui_clamp_vf_scroll(*state,
                state->vfScroll + action.value);
            break;
        case ACTION_FAN_MODE_SET:
            // Auto stays selectable on a GPU without a controllable fan: it is
            // the only fan state there, and a loaded Fixed/Curve profile would
            // otherwise be stuck with no way back (fan_request_policy.h).
            if (state->serviceOnline &&
                (state->service.snapshot.health.availableMutationDomains &
                    SERVICE_MUTATION_DOMAIN_FAN) == 0 &&
                !(action.value == FAN_MODE_AUTO &&
                  service_snapshot_fan_control_known_absent(
                      &state->service.snapshot))) {
                set_gpu_health_status(state, "Fan editing disabled");
                break;
            }
            state->desired.hasFan = true;
            state->desired.fanMode = action.value;
            state->desired.fanAuto = action.value == FAN_MODE_AUTO;
            tui_recompute_dirty(state);
            bind_current_draft(state);
            snprintf(state->status, sizeof(state->status), "Fan mode: %s",
                     fan_mode_label(action.value));
            break;
        case ACTION_FAN_POINT_ENABLE:
            if (action.index >= 0 && action.index < FAN_CURVE_MAX_POINTS) {
                if (state->serviceOnline &&
                    (state->service.snapshot.health.availableMutationDomains &
                        SERVICE_MUTATION_DOMAIN_FAN) == 0) {
                    set_gpu_health_status(state, "Fan editing disabled");
                    break;
                }
                state->desired.hasFan = true;
                state->desired.fanMode = FAN_MODE_CURVE;
                state->desired.fanCurve.points[action.index].enabled =
                    !state->desired.fanCurve.points[action.index].enabled;
                tui_recompute_dirty(state);
                bind_current_draft(state);
            }
            break;
        case ACTION_FAN_ZERO_RPM_TOGGLE:
            toggle_fan_zero_rpm(state);
            break;
        case ACTION_SLOT_DELTA:
            // Cycles 1..CONFIG_NUM_SLOTS like the footer quick switch.
            state->currentSlot = profile_slot_cycle(state->currentSlot,
                                                    action.value, CONFIG_NUM_SLOTS);
            snprintf(state->status, sizeof(state->status),
                     "Selected profile slot %d; press Load to stage it",
                     state->currentSlot);
            break;
        case ACTION_LOAD:
            request_profile_slot_load(state, state->currentSlot);
            break;
        case ACTION_SLOT_QUICK_LOAD:
            quick_switch_profile_slot(state, action.value);
            break;
        case ACTION_SENSOR_TOGGLE: {
            state->showSensors = !state->showSensors;
            char error[160] = {};
            const bool saved = save_linux_ui_int(state->configPath, "live_sensors",
                                                 state->showSensors ? 1 : 0, error, sizeof(error));
            linux_debug_logf("tui: live sensor strip %s saved=%d%s%s",
                             state->showSensors ? "on" : "off", saved ? 1 : 0,
                             saved ? "" : " error=", saved ? "" : error);
            snprintf(state->status, sizeof(state->status), "%s%s",
                     state->showSensors
                         ? "Live sensors shown (voltage is estimated from the VF curve); i hides them"
                         : "Live sensors hidden; i shows them",
                     saved ? "" : " (not remembered: config.ini could not be written)");
            break;
        }
        case ACTION_SAVE: {
            char error[256] = {};
            if (!save_profile_to_config_path(state->configPath,
                    state->currentSlot, &state->desired,
                    error, sizeof(error))) {
                set_daemon_failure(state, "Profile save failed", error);
                break;
            }
            // A draft without curve intent saves no curve.  Say so when the
            // GPU carries one Green Curve did not set, instead of reporting a
            // plain save over the curve the table shows (profile_save_policy.h).
            const DesiredSettings& saved = state->desired;
            bool draftHasCurve = saved.hasLock && saved.lockMHz > 0;
            for (int ci = 0; ci < VF_NUM_POINTS && !draftHasCurve; ++ci)
                draftHasCurve = (saved.hasCurvePoint[ci] && saved.curvePointMHz[ci] > 0) ||
                    saved.curvePointCaptured[ci] != 0;
            int omitted = 0;
            int firstOmitted = -1;
            if (!draftHasCurve && state->serviceOnline) {
                int componentKHz[VF_NUM_POINTS] = {};
                int ordinal = 0;
                for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
                    if (state->service.snapshot.curve[ci].freq_kHz == 0) continue;
                    if (saved.hasGpuOffset && ordinal >= saved.gpuOffsetExcludeLowCount)
                        componentKHz[ci] = saved.gpuOffsetMHz * 1000;
                    ++ordinal;
                }
                omitted = profile_save_count_unsaved_programmed_points(
                    state->service.snapshot.curve, state->service.snapshot.freqOffsets,
                    componentKHz, &firstOmitted);
            }
            // The editor now matches what the slot holds: switching away
            // loses nothing, even before an Apply.
            tui_slot_record_note(&state->slotRecord, state->currentSlot, state->desired);
            linux_debug_logf("profile-save: slot=%d source=staged-draft draftCurve=%d"
                             " omittedProgrammedPoints=%d firstOmitted=ci%d\n",
                             state->currentSlot, draftHasCurve ? 1 : 0, omitted,
                             firstOmitted);
            if (omitted > 0) {
                snprintf(state->status, sizeof(state->status),
                    "Saved slot %d without the GPU's current VF curve: it was not set by"
                    " Green Curve (%d programmed points); use Import current GPU settings",
                    state->currentSlot, omitted);
            } else {
                snprintf(state->status, sizeof(state->status),
                         "Saved staged values to profile slot %d",
                         state->currentSlot);
            }
            sync_startup_snapshot_after_profile_write(state,
                state->currentSlot, true);
            break;
        }
        case ACTION_CLEAR_PROFILE: {
            char error[256] = {};
            if (!clear_profile_from_config_path(state->configPath,
                    state->currentSlot, error, sizeof(error))) {
                set_daemon_failure(state, "Profile clear failed", error);
                break;
            }
            if (tui_slot_record_slot_rewritten(&state->slotRecord, state->currentSlot))
                linux_debug_logf("tui-draft: slot %d cleared; editor copy is now unsaved",
                                 state->currentSlot);
            snprintf(state->status, sizeof(state->status),
                     "Cleared profile slot %d", state->currentSlot);
            sync_startup_snapshot_after_profile_write(state,
                state->currentSlot, false);
            break;
        }
        case ACTION_RESET_DRAFT:
            state->desired = state->acceptedDesired;
            state->dirty = false;
            state->loadedProfile = false;
            tui_slot_record_forget(&state->slotRecord);
            bind_current_draft(state);
            snprintf(state->status, sizeof(state->status),
                     "Discarded staged changes and restored accepted live intent");
            break;
        case ACTION_PROBE: {
            char error[256] = {}, output[LINUX_PATH_MAX] = {};
            default_probe_output_path(state->configPath, output, sizeof(output));
            if (run_linux_probe(output, &state->probe,
                    error, sizeof(error)))
                snprintf(state->status, sizeof(state->status),
                         "Probe written to %s", output);
            else
                set_daemon_failure(state, "Probe failed", error);
            break;
        }
        case ACTION_WRITE_ASSETS: {
            char error[256] = {}, output[LINUX_PATH_MAX] = {};
            char executable[LINUX_PATH_MAX] = {};
            default_assets_output_dir(state->configPath, output, sizeof(output));
            if (!get_executable_path(executable, sizeof(executable)) ||
                !write_linux_assets(output, executable, state->configPath,
                                    error, sizeof(error)))
                set_daemon_failure(state, "Asset generation failed", error);
            else
                snprintf(state->status, sizeof(state->status),
                         "Linux assets written to %s", output);
            break;
        }
        case ACTION_EXPORT_LIVE_TEXT:
            export_live(state, false);
            break;
        case ACTION_EXPORT_LIVE_JSON:
            export_live(state, true);
            break;
        case ACTION_STARTUP_POLICY_OPEN:
            open_startup_picker(state);
            break;
        default:
            break;
    }
}
