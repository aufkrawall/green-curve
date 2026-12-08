// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// "Prepare compatible curve", operation A (curve_prefix_repair.h), and the
// lock window and edge offers (curve_plan_suggestion.h), on the manual Apply
// path.  Included from ui_main_apply.cpp only.
//
// When the planner proves that earlier points rise above a lock, the GUI
// offers to lower them in the editor draft instead of sending a request the
// service would refuse.  Nothing here writes hardware: an accepted repair is
// typed into the point fields through the ordinary user-edit path, so the
// draft owns plain absolute targets and Apply, Save and automatic restore
// replay that intent, never this algorithm.  The judgement uses the exact
// planner input the service's pre-write check builds
// (apply_curve_plan_pre_write_input), over the state mirrored from the
// service; the service still re-plans on a fresh read at Apply.

#include "curve_prefix_repair_message.h"
#include "curve_plan_suggestion.h"

static void gui_curve_prepare_log_line(const char* line) {
    debug_log("%s", line ? line : "");
}

// The lock's own constraints (tail reach, anchor range) and typed points
// beyond the offset range: offer the nearest clock that holds at each, or a
// pin when the flat tail cannot come down to the requested clock
// (curve_plan_suggestion.h).  An accepted offer
// edits the draft through the ordinary user paths; nothing is applied until
// Apply is pressed again.
static bool gui_curve_window_set_clock(const DesiredSettings* desired, unsigned int clockMHz) {
    const int vi = g_app.lockedVi;
    if (vi < 0 || vi >= g_app.numVisible || !g_app.hEditsMhz[vi]) return false;
    const int ci = g_app.visibleMap[vi];
    // The field may hold the anchor before a GPU-offset component the lock
    // tracks: move it by the same amount the lock has to move.
    const int fieldMHz = g_app.guiDraft.attached && g_app.guiDraft.curveValueValid[ci]
        ? (int)g_app.guiDraft.curveMHz[ci] : (int)g_app.lockedFreq;
    const int nextMHz = fieldMHz + ((int)clockMHz - (int)desired->lockMHz);
    if (fieldMHz <= 0 || nextMHz <= 0) return false;
    char text[16] = {};
    StringCchPrintfA(text, ARRAY_COUNT(text), "%d", nextMHz);
    SetWindowTextA(g_app.hEditsMhz[vi], text);  // EN_CHANGE: a typed edit
    return true;
}

static void gui_curve_window_use_pin() {
    const int vi = g_app.lockedVi;
    g_app.lockMode = LOCK_MODE_HARD;
    if (g_app.hLocks[vi]) InvalidateRect(g_app.hLocks[vi], nullptr, FALSE);
    set_gui_state_dirty(true);
    // Same as the lock menu: the dirty transition re-snapshots the draft.
    gui_pending_changes_refresh();
    invalidate_main_window();
}

// The editor row of each point fix, all or none.
static bool gui_curve_point_fix_rows(const CurvePlanSuggestion& s, int* rows) {
    for (int k = 0; k < s.pointFixCount; ++k) {
        rows[k] = -1;
        for (int vi = 0; vi < g_app.numVisible; ++vi) {
            if (g_app.visibleMap[vi] == s.pointFixes[k].ci) {
                rows[k] = vi;
                break;
            }
        }
        if (rows[k] < 0 || !g_app.hEditsMhz[rows[k]]) {
            debug_log("curve-window: point ci=%d has no editor row (numVisible=%d); no point"
                      " offer\n", s.pointFixes[k].ci, g_app.numVisible);
            return false;
        }
    }
    return true;
}

// Re-plan the request with the clock and point fixes taken; an offer the
// planner would still refuse (an earlier point above the moved lock, say) is
// withdrawn, the pin kept.
static void gui_curve_window_verify(const CurvePlanInput& input, CurvePlanSuggestion* s) {
    if (!s->setClock && s->pointFixCount == 0) return;
    auto scratch = std::make_unique<DesiredSettings>();
    const CurvePlanResult after = curve_plan_suggestion_replan(input, *s, scratch.get());
    curve_plan_log(after, "gui-offer", gui_curve_prepare_log_line);
    if (after.disposition != CURVE_PLAN_REFUSED && after.disposition != CURVE_PLAN_UNAVAILABLE)
        return;
    debug_log("curve-window: offer withdrawn -- the request with clock=%u and %d point fix(es)"
              " is still %s\n", s->setClock ? s->clockMHz : 0u, s->pointFixCount,
        curve_plan_disposition_name(after.disposition));
    s->setClock = false;
    s->clockMHz = 0;
    s->pointFixCount = 0;
}

GC_NOINLINE static bool gui_curve_window_intercept(const DesiredSettings* desired,
                                                   const CurvePlanResult& plan,
                                                   const CurvePlanInput& input) {
    CurvePlanSuggestion s = curve_plan_suggest_fix(plan);
    gui_curve_window_verify(input, &s);
    debug_log("curve-window: phase=gui-draft lockCi=%d lockMHz=%u mode=%s setClock=%d clock=%u"
              " usePin=%d points=%d lockedVi=%d\n", plan.lockCi, plan.lockMHz,
        lock_mode_name(plan.lockMode), s.setClock ? 1 : 0, s.clockMHz, s.usePin ? 1 : 0,
        s.pointFixCount, g_app.lockedVi);
    // Nothing to offer: the service states the same refusal before any write.
    if (!curve_plan_suggestion_any(s)) return false;
    if ((s.setClock || s.usePin) &&
        (g_app.lockedVi < 0 || g_app.lockedVi >= g_app.numVisible ||
         g_app.visibleMap[g_app.lockedVi] != desired->lockCi)) {
        debug_log("curve-window: the draft lock is not the editor's locked row; no offer\n");
        return false;
    }
    int pointRows[CURVE_PLAN_MAX_POINT_LIMITS] = {};
    if (!gui_curve_point_fix_rows(s, pointRows)) return false;
    constexpr size_t kMessageSize = 2048;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    char* message = messageBuf.get();
    curve_plan_format_message(plan, true, message, kMessageSize);
    const char* lockNoun = plan.lockMode == LOCK_MODE_HARD ? "pin" : "flat tail";
    char points[192] = {};
    curve_plan_format_point_fixes(s, points, sizeof(points));
    UINT buttons = MB_YESNO;
    if (s.setClock && s.usePin) {
        buttons = MB_YESNOCANCEL;
        curve_plan_appendf(message, kMessageSize,
            "\n\nYes: set the %s to %u MHz.\nNo: pin %u MHz instead (Pin holds a fixed clock"
            " through NVML).\nCancel: change nothing.", lockNoun, s.clockMHz, s.pinMHz);
    } else if (s.setClock && s.pointFixCount > 0) {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSet the %s to %u MHz and %s in the editor? Review it, then press Apply.",
            lockNoun, s.clockMHz, points);
    } else if (s.setClock) {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSet the %s to %u MHz in the editor? Review it, then press Apply.",
            lockNoun, s.clockMHz);
    } else if (s.pointFixCount > 0) {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSet %s in the editor? Review it, then press Apply.", points);
    } else {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSwitch this lock to Pin (hard lock) at %u MHz in the editor? Review it, then"
            " press Apply.", s.pinMHz);
    }
    const int answer = gc_message_box(g_app.hMainWnd, message, "Adjust Lock",
        buttons | MB_ICONQUESTION);
    const bool takeClock = s.setClock && answer == IDYES;
    const bool takePoints = s.pointFixCount > 0 && answer == IDYES;
    const bool takePin = s.usePin && (s.setClock ? answer == IDNO : answer == IDYES);
    // The clock first: its field is the only one that can refuse, and then the
    // draft stays untouched.  The point rows were checked before asking.
    const bool clockPlaced = takeClock && gui_curve_window_set_clock(desired, s.clockMHz);
    if (clockPlaced)
        record_ui_action("lock window: set lock ci=%d to %u MHz (was %u)", desired->lockCi,
            s.clockMHz, desired->lockMHz);
    if (takePoints && (clockPlaced || !takeClock)) {
        for (int k = 0; k < s.pointFixCount; ++k) {
            char text[16] = {};
            StringCchPrintfA(text, ARRAY_COUNT(text), "%u", s.pointFixes[k].toMHz);
            // EN_CHANGE: a typed (absolute) edit, as the user would make it.
            SetWindowTextA(g_app.hEditsMhz[pointRows[k]], text);
            record_ui_action("lock window: set point ci=%d to %u MHz (was %u)",
                s.pointFixes[k].ci, s.pointFixes[k].toMHz, s.pointFixes[k].fromMHz);
        }
    }
    if (clockPlaced && takePoints) {
        set_profile_status_text("Lock set to %u MHz and %d point%s moved in the draft. Review,"
            " then press Apply.", s.clockMHz, s.pointFixCount, s.pointFixCount == 1 ? "" : "s");
        return true;
    }
    if (clockPlaced) {
        set_profile_status_text("Lock set to %u MHz in the draft. Review, then press Apply.",
            s.clockMHz);
        return true;
    }
    if (takePoints && !takeClock) {
        set_profile_status_text("%d point%s set to clocks that hold in the draft. Review, then"
            " press Apply.", s.pointFixCount, s.pointFixCount == 1 ? "" : "s");
        return true;
    }
    if (takePin) {
        gui_curve_window_use_pin();
        record_ui_action("lock window: pin ci=%d at %u MHz instead of flatten", desired->lockCi,
            s.pinMHz);
        set_profile_status_text("Lock switched to Pin at %u MHz in the draft. Review, then"
            " press Apply.", s.pinMHz);
        return true;
    }
    if (takeClock) {
        gc_message_box(g_app.hMainWnd, "The lock clock could not be placed in the editor, so the"
            " draft was not changed. Refresh and try again.", "Adjust Lock",
            MB_OK | MB_ICONWARNING);
        return true;
    }
    record_ui_action("lock window offer declined (lock ci=%d %u MHz, %d point fix(es))",
        desired->lockCi, desired->lockMHz, s.pointFixCount);
    if (s.setClock || s.usePin)
        set_profile_status_text("Apply cancelled: this voltage cannot hold that lock. Nothing"
            " was changed.");
    else
        set_profile_status_text("Apply cancelled: some points ask for clocks they cannot hold."
            " Nothing was changed.");
    return true;
}

// An accepted lock that sits closer to a window limit than the stock clock
// drifts (curve_plan_edge_offer()): it may verify a bin short and be undone.
// Offer the nearest clock with headroom; "No" applies the request as asked.
// Returns true when this Apply must stop here.
GC_NOINLINE static bool gui_curve_edge_intercept(const DesiredSettings* desired,
                                                 const CurvePlanResult& plan) {
    const CurvePlanEdgeOffer o = curve_plan_edge_offer(plan);
    if (o.edge == 0) return false;
    debug_log("curve-window: phase=gui-draft edge=%s lockCi=%d lockMHz=%u limit=%u offer=%u"
              " evidence=%s lockedVi=%d\n", o.edge > 0 ? "high" : "low", plan.lockCi,
        plan.lockMHz, o.limitMHz, o.clockMHz, curve_plan_evidence_name(plan.evidence),
        g_app.lockedVi);
    if (g_app.lockedVi < 0 || g_app.lockedVi >= g_app.numVisible ||
        g_app.visibleMap[g_app.lockedVi] != desired->lockCi) {
        debug_log("curve-window: the draft lock is not the editor's locked row; no edge offer\n");
        return false;
    }
    constexpr size_t kMessageSize = 1536;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    char* message = messageBuf.get();
    curve_plan_format_edge_message(plan, o, message, kMessageSize);
    const char* lockNoun = plan.lockMode == LOCK_MODE_HARD ? "pin" : "flat tail";
    // With nothing to offer the choice is only: apply as asked, or not.
    if (o.clockMHz == 0) {
        curve_plan_appendf(message, kMessageSize, "\n\nApply %u MHz anyway?", plan.lockMHz);
        if (gc_message_box(g_app.hMainWnd, message, "Adjust Lock", MB_YESNO | MB_ICONQUESTION)
                == IDYES) {
            record_ui_action("lock edge: applying ci=%d at %u MHz as asked (limit %u MHz,"
                " no offer)", desired->lockCi, plan.lockMHz, o.limitMHz);
            return false;
        }
        record_ui_action("lock edge: apply cancelled (lock ci=%d %u MHz)", desired->lockCi,
            plan.lockMHz);
        set_profile_status_text("Apply cancelled. Nothing was changed.");
        return true;
    }
    curve_plan_appendf(message, kMessageSize, "\n\nYes: set the %s to %u MHz.\nNo: apply the"
        " %s at %u MHz anyway.\nCancel: change nothing.", lockNoun, o.clockMHz, lockNoun,
        plan.lockMHz);
    const int answer = gc_message_box(g_app.hMainWnd, message, "Adjust Lock",
        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer == IDNO) {
        record_ui_action("lock edge: applying ci=%d at %u MHz as asked (limit %u MHz)",
            desired->lockCi, plan.lockMHz, o.limitMHz);
        return false;
    }
    if (answer == IDYES) {
        if (gui_curve_window_set_clock(desired, o.clockMHz)) {
            record_ui_action("lock edge: set lock ci=%d to %u MHz (was %u, limit %u)",
                desired->lockCi, o.clockMHz, plan.lockMHz, o.limitMHz);
            set_profile_status_text("Lock set to %u MHz in the draft. Review, then press Apply.",
                o.clockMHz);
        } else {
            gc_message_box(g_app.hMainWnd, "The lock clock could not be placed in the editor, so"
                " the draft was not changed. Refresh and try again.", "Adjust Lock",
                MB_OK | MB_ICONWARNING);
        }
        return true;
    }
    record_ui_action("lock edge offer cancelled (lock ci=%d %u MHz)", desired->lockCi,
        plan.lockMHz);
    set_profile_status_text("Apply cancelled. Nothing was changed.");
    return true;
}

// Every changed point must have an editor row before anything is typed, so an
// accepted repair is all-or-nothing.
static bool gui_curve_prepare_rows(const CurvePrefixRepair& repair, int* rows) {
    for (int k = 0; k < repair.changedCount; ++k) {
        const int ci = repair.points[k].ci;
        rows[k] = -1;
        const int lastRow = g_app.lockedVi >= 0 ? g_app.lockedVi : g_app.numVisible;
        for (int vi = 0; vi < lastRow && vi < g_app.numVisible; ++vi) {
            if (g_app.visibleMap[vi] == ci) {
                rows[k] = vi;
                break;
            }
        }
        if (rows[k] < 0 || !g_app.hEditsMhz[rows[k]]) {
            debug_log("curve-prepare: accept aborted -- ci=%d has no editor row before the"
                      " lock (lockedVi=%d numVisible=%d); draft unchanged\n",
                ci, g_app.lockedVi, g_app.numVisible);
            return false;
        }
    }
    return true;
}

static bool gui_curve_prepare_accept(const CurvePrefixRepair& repair) {
    int rows[VF_NUM_POINTS] = {};
    if (!gui_curve_prepare_rows(repair, rows)) return false;
    for (int k = 0; k < repair.changedCount; ++k) {
        char text[16] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text), "%u", repair.points[k].newMHz);
        // Not a programmatic update: EN_CHANGE takes the user-edit path and
        // records the point as a typed (absolute) target in the draft.
        SetWindowTextA(g_app.hEditsMhz[rows[k]], text);
    }
    return true;
}

// Returns true when this Apply must stop here: the user accepted (or
// declined) a draft repair, or the planner proved a prefix refusal the repair
// cannot fix and the user has been told why.  False lets the Apply continue
// to the service, which plans again on a fresh read.
GC_NOINLINE static bool gui_curve_prepare_intercept_apply(const DesiredSettings* desired) {
    if (!desired || !desired->resetOcBeforeApply) return false;
    if (!desired->hasLock || desired->lockCi < 0 || desired->lockMHz == 0) return false;
    if (!g_app.vfFloorBinding.bound) return false;
    const ApplyCurvePlanPreWriteRoute route = apply_curve_plan_pre_write_route(desired);
    auto componentKHzStorage = std::make_unique<int[]>(VF_NUM_POINTS);
    auto componentHzStorage = std::make_unique<gc_i64[]>(VF_NUM_POINTS);
    int* componentKHz = componentKHzStorage.get();
    gc_i64* componentHz = componentHzStorage.get();
    const CurvePlanInput input =
        apply_curve_plan_pre_write_input(desired, route, componentKHz, componentHz);
    const CurvePlanResult plan = curve_plan_evaluate(input);
    curve_plan_log(plan, "gui-draft", gui_curve_prepare_log_line);
    if (plan.disposition != CURVE_PLAN_REFUSED) return gui_curve_edge_intercept(desired, plan);
    bool provenPrefix = false;
    for (int k = 0; k < plan.issueCount; ++k) {
        if (plan.issues[k].reason == CURVE_PLAN_REASON_PREFIX_ABOVE_PLATEAU &&
            plan.issues[k].proven) provenPrefix = true;
    }
    // Anchor and tail refusals: offer a clock that works, or a pin.  Without
    // an offer the service's own check reports them before any write.
    if (!provenPrefix) return gui_curve_window_intercept(desired, plan, input);

    auto repairPtr = std::make_unique<CurvePrefixRepair>(curve_prefix_repair_prepare(input));
    const CurvePrefixRepair& repair = *repairPtr;
    curve_prefix_repair_log(repair, "gui-draft", gui_curve_prepare_log_line);
    if (repair.status == CURVE_PREFIX_REPAIR_NOT_NEEDED ||
        repair.status == CURVE_PREFIX_REPAIR_NO_LOCK) {
        return false;
    }
    constexpr size_t kMessageSize = 2048;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    if (repair.status == CURVE_PREFIX_REPAIR_PREPARED) {
        curve_prefix_repair_format_preview(repair, plan, messageBuf.get(), kMessageSize);
        const int answer = gc_message_box(g_app.hMainWnd, messageBuf.get(),
            "Prepare Compatible Curve", MB_YESNO | MB_ICONQUESTION);
        if (answer != IDYES) {
            record_ui_action("Prepare compatible curve declined (%d points)",
                repair.changedCount);
            set_profile_status_text(
                "Apply cancelled: earlier points rise above the lock. Nothing was changed.");
            return true;
        }
        if (!gui_curve_prepare_accept(repair)) {
            gc_message_box(g_app.hMainWnd,
                "The prepared points could not be placed in the editor, so the draft was"
                " not changed. Refresh and try again.",
                "Prepare Compatible Curve", MB_OK | MB_ICONWARNING);
            return true;
        }
        record_ui_action("Prepare compatible curve accepted (%d points, %u-%u mV)",
            repair.changedCount, repair.minVoltUv / 1000u, repair.maxVoltUv / 1000u);
        set_profile_status_text(
            "Prepared compatible curve: %d point%s lowered in the draft. Review, then press"
            " Apply.", repair.changedCount, repair.changedCount == 1 ? "" : "s");
        return true;
    }
    curve_plan_format_message(plan, true, messageBuf.get(), kMessageSize);
    constexpr size_t kWhySize = 768;
    auto whyBuf = std::make_unique<char[]>(kWhySize);
    curve_prefix_repair_format_refusal(repair, whyBuf.get(), kWhySize);
    if (whyBuf[0]) {
        curve_plan_appendf(messageBuf.get(), kMessageSize, "\n\n%s", whyBuf.get());
    }
    write_error_report_log_for_user_failure("GUI apply refused (curve prefix)", messageBuf.get());
    gc_message_box(g_app.hMainWnd, messageBuf.get(), "Green Curve", MB_OK | MB_ICONWARNING);
    set_profile_status_text(
        "Apply refused: earlier points rise above the lock. Nothing was changed.");
    return true;
}
