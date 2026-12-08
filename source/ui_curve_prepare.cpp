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
// service; the service still re-plans on a fresh read at Apply.  When the
// curve carries offsets that plan proves nothing, and the offers are judged
// over the GUI's stock estimate instead (curve_plan_estimate.h), always beside
// "apply as asked".

#include "curve_prefix_repair_message.h"
#include "curve_plan_estimate.h"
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
//
// The offer is planned against capture's lock target, which already carries
// any GPU-offset component a tracking lock adds (desired->lockMHz).  The typed
// edit makes the lock absolute (EN_CHANGE clears guiLockTracksAnchor), and an
// absolute lock resolves to its field as-is, so the field takes the offered
// clock itself.  Moving the field by (offer - request) instead kept the
// tracking lock's pre-offset base and dropped the component: under a pending
// +1000 MHz offset a 2410 MHz offer became an absolute 1410 MHz lock.
//
// Returns the lock target the draft resolves to afterwards, or 0 when the
// field could not be typed (the draft untouched).
static unsigned int gui_curve_window_set_clock(const DesiredSettings* desired,
                                               unsigned int clockMHz) {
    const int vi = g_app.lockedVi;
    if (vi < 0 || vi >= g_app.numVisible || !g_app.hEditsMhz[vi] || clockMHz == 0) return 0;
    const bool trackedBefore = g_app.guiLockTracksAnchor;
    const unsigned int draftBefore = gui_pending_graph_lock_target_mhz();
    char text[16] = {};
    StringCchPrintfA(text, ARRAY_COUNT(text), "%u", clockMHz);
    SetWindowTextA(g_app.hEditsMhz[vi], text);  // EN_CHANGE: a typed edit
    const unsigned int resolved = gui_pending_graph_lock_target_mhz();
    debug_log("curve-window: lock field ci=%d typed=%u resolved=%u request=%u draftBefore=%u"
              " tracked=%d->%d%s\n", g_app.visibleMap[vi], clockMHz, resolved, desired->lockMHz,
        draftBefore, trackedBefore ? 1 : 0, g_app.guiLockTracksAnchor ? 1 : 0,
        resolved == clockMHz ? "" : " MISMATCH");
    return resolved;
}

// Places an accepted lock clock, telling the user when the editor did not
// take it.  The draft is untouched only when the field could not be typed.
static bool gui_curve_window_place_clock(const DesiredSettings* desired, unsigned int clockMHz) {
    const unsigned int resolved = gui_curve_window_set_clock(desired, clockMHz);
    if (resolved == clockMHz) return true;
    if (resolved == 0) {
        gc_message_box(g_app.hMainWnd, "The lock clock could not be placed in the editor, so"
            " the draft was not changed. Refresh and try again.", "Adjust Lock",
            MB_OK | MB_ICONWARNING);
        return false;
    }
    char message[256] = {};
    StringCchPrintfA(message, ARRAY_COUNT(message), "The editor's lock now reads %u MHz instead"
        " of the offered %u MHz. Check the lock before pressing Apply.", resolved, clockMHz);
    gc_message_box(g_app.hMainWnd, message, "Adjust Lock", MB_OK | MB_ICONWARNING);
    set_profile_status_text("Check the lock clock in the editor before pressing Apply.");
    return false;
}

static bool gui_curve_window_use_pin(int expectedLockCi) {
    const int vi = g_app.lockedVi;
    if (vi < 0 || vi >= g_app.numVisible || vi >= VF_NUM_POINTS ||
        g_app.visibleMap[vi] != expectedLockCi) {
        debug_log("curve-window: pin aborted -- locked row moved (lockedVi=%d numVisible=%d"
                  " expectedCi=%d)\n", vi, g_app.numVisible, expectedLockCi);
        return false;
    }
    g_app.lockMode = LOCK_MODE_HARD;
    if (g_app.hLocks[vi]) InvalidateRect(g_app.hLocks[vi], nullptr, FALSE);
    set_gui_state_dirty(true);
    // Same as the lock menu: the dirty transition re-snapshots the draft.
    gui_pending_changes_refresh();
    invalidate_main_window();
    return true;
}

static bool gui_curve_request_has_targets(const DesiredSettings* desired) {
    if (!desired) return false;
    if (desired->hasLock && desired->lockCi >= 0 && desired->lockMHz > 0) return true;
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci)
        if (desired_curve_point_has_target(desired, ci)) return true;
    return false;
}

static void gui_curve_offer_dialog_stale_notice(const char* what) {
    debug_log("curve-window: %s aborted -- editor state changed while dialog was open;"
              " draft untouched\n", what ? what : "offer");
    set_profile_status_text("The editor changed while the dialog was open, so the draft was"
        " not modified.");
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
// withdrawn, the pin kept.  Over a stock estimate nothing is ever refused,
// so there the fixed request must come out clean.
static void gui_curve_window_verify(const CurvePlanInput& input, CurvePlanSuggestion* s) {
    if (!s->setClock && s->pointFixCount == 0) return;
    auto scratch = std::make_unique<DesiredSettings>();
    const CurvePlanResult after = curve_plan_suggestion_replan(input, *s, scratch.get());
    curve_plan_log(after, "gui-offer", gui_curve_prepare_log_line);
    const bool holds = curve_plan_estimated(after)
        ? after.disposition == CURVE_PLAN_REPRESENTABLE
        : after.disposition != CURVE_PLAN_REFUSED && after.disposition != CURVE_PLAN_UNAVAILABLE;
    if (holds) return;
    debug_log("curve-window: offer withdrawn -- the request with clock=%u and %d point fix(es)"
              " is still %s\n", s->setClock ? s->clockMHz : 0u, s->pointFixCount,
        curve_plan_disposition_name(after.disposition));
    s->setClock = false;
    s->clockMHz = 0;
    s->pointFixCount = 0;
}

// The editor rows an offer would type into: the locked row for a clock or a
// pin, and every point fix's row.  All or none.
static bool gui_curve_offer_rows(const DesiredSettings* desired, const CurvePlanSuggestion& s,
                                 int* pointRows) {
    if ((s.setClock || s.usePin) &&
        (g_app.lockedVi < 0 || g_app.lockedVi >= g_app.numVisible ||
         g_app.visibleMap[g_app.lockedVi] != desired->lockCi)) {
        debug_log("curve-window: the draft lock is not the editor's locked row; no offer\n");
        return false;
    }
    return gui_curve_point_fix_rows(s, pointRows);
}

// Types the accepted clock and point fixes into the draft.  The clock goes
// first: its field is the only one that can refuse, and then the draft stays
// untouched.  False (after telling the user) when it refused.
static bool gui_curve_take_fixes(const DesiredSettings* desired, const CurvePlanSuggestion& s,
                                 const int* pointRows, const char* what) {
    if (s.setClock) {
        if (!gui_curve_window_place_clock(desired, s.clockMHz)) return false;
        record_ui_action("%s: set lock ci=%d to %u MHz (was %u)", what, desired->lockCi,
            s.clockMHz, desired->lockMHz);
    }
    for (int k = 0; k < s.pointFixCount; ++k) {
        char text[16] = {};
        StringCchPrintfA(text, ARRAY_COUNT(text), "%u", s.pointFixes[k].toMHz);
        // EN_CHANGE: a typed (absolute) edit, as the user would make it.
        SetWindowTextA(g_app.hEditsMhz[pointRows[k]], text);
        record_ui_action("%s: set point ci=%d to %u MHz (was %u)", what, s.pointFixes[k].ci,
            s.pointFixes[k].toMHz, s.pointFixes[k].fromMHz);
    }
    if (s.setClock && s.pointFixCount > 0)
        set_profile_status_text("Lock set to %u MHz and %d point%s moved in the draft. Review,"
            " then press Apply.", s.clockMHz, s.pointFixCount, s.pointFixCount == 1 ? "" : "s");
    else if (s.setClock)
        set_profile_status_text("Lock set to %u MHz in the draft. Review, then press Apply.",
            s.clockMHz);
    else
        set_profile_status_text("%d point%s set to clocks that hold in the draft. Review, then"
            " press Apply.", s.pointFixCount, s.pointFixCount == 1 ? "" : "s");
    return true;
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
    int pointRows[CURVE_PLAN_MAX_POINT_LIMITS] = {};
    if (!gui_curve_offer_rows(desired, s, pointRows)) return false;
    constexpr size_t kMessageSize = 2048;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    char* message = messageBuf.get();
    curve_plan_format_message(plan, true, message, kMessageSize);
    const char* lockNoun = plan.lockMode == LOCK_MODE_HARD ? "pin" : "flat tail";
    char fixes[256] = {};
    curve_plan_format_fixes(s, lockNoun, fixes, sizeof(fixes));
    UINT buttons = MB_YESNO;
    if (s.setClock && s.usePin) {
        buttons = MB_YESNOCANCEL;
        curve_plan_appendf(message, kMessageSize,
            "\n\nYes: set %s.\nNo: pin %u MHz instead (Pin holds a fixed clock through NVML)."
            "\nCancel: change nothing.", fixes, s.pinMHz);
    } else if (fixes[0]) {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSet %s in the editor? Review it, then press Apply.", fixes);
    } else {
        curve_plan_appendf(message, kMessageSize,
            "\n\nSwitch this lock to Pin (hard lock) at %u MHz in the editor? Review it, then"
            " press Apply.", s.pinMHz);
    }
    const char* title = (s.setClock || s.usePin) ? "Adjust Lock" : "Adjust Curve";
    const int answer = gc_message_box(g_app.hMainWnd, message, title,
        buttons | MB_ICONQUESTION);
    if (fixes[0] && answer == IDYES) {
        if (!gui_curve_offer_rows(desired, s, pointRows)) {
            gui_curve_offer_dialog_stale_notice("lock window");
            return true;
        }
        gui_curve_take_fixes(desired, s, pointRows, "lock window");
        return true;
    }
    if (s.usePin && (s.setClock ? answer == IDNO : answer == IDYES)) {
        if (!gui_curve_window_use_pin(desired->lockCi)) {
            gui_curve_offer_dialog_stale_notice("lock window pin");
            return true;
        }
        record_ui_action("lock window: pin ci=%d at %u MHz instead of flatten", desired->lockCi,
            s.pinMHz);
        set_profile_status_text("Lock switched to Pin at %u MHz in the draft. Review, then"
            " press Apply.", s.pinMHz);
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

// The curve carries offsets, so the plan above proves nothing and the
// service would reset first and judge after it (curve_plan_estimate.h).
// Over the GUI's stock estimate, a request that clearly misses gets the same
// offer with the estimate's headroom, beside "apply as asked".  Returns true
// when this Apply must stop here.
GC_NOINLINE static bool gui_curve_estimate_intercept(const DesiredSettings* desired,
                                                     const CurvePlanInput& live) {
    auto est = std::make_unique<CurvePlanStockEstimate>();
    curve_plan_stock_estimate_build(g_app.stockBaseEstimate, g_app.curve,
        g_app.vfFloorBinding.floor.graphicsEnd, g_app.gpuClockOffsetkHz, est.get());
    debug_log("curve-estimate: status=%s ci=%d cachedStock=%d aligned=%d thermalDelta=%lld kHz"
              " refs=%d scalar=%d kHz\n", curve_plan_estimate_status_name(est->status),
        est->guessedCi, g_app.stockBaseEstimate.usedCachedStock ? 1 : 0,
        g_app.stockBaseEstimate.thermalAligned ? 1 : 0, g_app.stockBaseEstimate.thermalDeltaKHz,
        g_app.stockBaseEstimate.referenceCount, g_app.gpuClockOffsetkHz);
    if (est->status != CURVE_PLAN_ESTIMATE_USABLE) return false;
    const CurvePlanInput in = curve_plan_estimate_input(live, *est);
    const CurvePlanResult plan = curve_plan_evaluate(in);
    curve_plan_log(plan, "gui-estimate", gui_curve_prepare_log_line);
    if (plan.disposition == CURVE_PLAN_REPRESENTABLE) return false;
    CurvePlanSuggestion s = curve_plan_suggest_fix(plan);
    gui_curve_window_verify(in, &s);
    debug_log("curve-window: phase=gui-estimate lockCi=%d lockMHz=%u setClock=%d clock=%u"
              " usePin=%d points=%d lockedVi=%d\n", plan.lockCi, plan.lockMHz,
        s.setClock ? 1 : 0, s.clockMHz, s.usePin ? 1 : 0, s.pointFixCount, g_app.lockedVi);
    // Not a clear miss, or nothing that fixes it: the service decides.
    if (!curve_plan_suggestion_any(s)) return false;
    int pointRows[CURVE_PLAN_MAX_POINT_LIMITS] = {};
    if (!gui_curve_offer_rows(desired, s, pointRows)) return false;
    constexpr size_t kMessageSize = 2048;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    char* message = messageBuf.get();
    curve_plan_format_message(plan, false, message, kMessageSize);
    char fixes[256] = {};
    curve_plan_format_fixes(s, plan.lockMode == LOCK_MODE_HARD ? "pin" : "flat tail", fixes,
        sizeof(fixes));
    if (fixes[0]) {
        curve_plan_appendf(message, kMessageSize,
            "\n\nYes: set %s in the editor.\nNo: apply as asked. Apply checks it exactly after"
            " resetting the curve; if it cannot work, the GPU is left at default settings."
            "\nCancel: change nothing.", fixes);
    } else {
        curve_plan_appendf(message, kMessageSize,
            "\n\nYes: switch this lock to Pin (hard lock) at %u MHz in the editor (Pin holds a"
            " fixed clock through NVML).\nNo: apply as asked. Apply checks it exactly after"
            " resetting the curve; if it cannot work, the GPU is left at default settings."
            "\nCancel: change nothing.", s.pinMHz);
    }
    const char* title = (s.setClock || s.usePin) ? "Adjust Lock" : "Adjust Curve";
    const int answer = gc_message_box(g_app.hMainWnd, message, title,
        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer == IDYES) {
        if (!gui_curve_offer_rows(desired, s, pointRows)) {
            gui_curve_offer_dialog_stale_notice("estimate offer");
            return true;
        }
        if (fixes[0]) {
            gui_curve_take_fixes(desired, s, pointRows, "estimate offer");
        } else {
            if (!gui_curve_window_use_pin(desired->lockCi)) {
                gui_curve_offer_dialog_stale_notice("estimate offer pin");
                return true;
            }
            record_ui_action("estimate offer: pin ci=%d at %u MHz instead of flatten",
                desired->lockCi, s.pinMHz);
            set_profile_status_text("Lock switched to Pin at %u MHz in the draft. Review, then"
                " press Apply.", s.pinMHz);
        }
        return true;
    }
    if (answer == IDNO) {
        record_ui_action("estimate offer: applying as asked (lock ci=%d %u MHz, %d point fix(es)"
            " offered, pin=%d)", desired->lockCi, desired->lockMHz, s.pointFixCount,
            s.usePin ? 1 : 0);
        return false;
    }
    record_ui_action("estimate offer cancelled (lock ci=%d %u MHz)", desired->lockCi,
        desired->lockMHz);
    set_profile_status_text("Apply cancelled. Nothing was changed.");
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
        if (g_app.lockedVi < 0 || g_app.lockedVi >= g_app.numVisible ||
            g_app.visibleMap[g_app.lockedVi] != desired->lockCi) {
            gui_curve_offer_dialog_stale_notice("lock edge");
            return true;
        }
        if (gui_curve_window_place_clock(desired, o.clockMHz)) {
            record_ui_action("lock edge: set lock ci=%d to %u MHz (was %u, limit %u)",
                desired->lockCi, o.clockMHz, plan.lockMHz, o.limitMHz);
            set_profile_status_text("Lock set to %u MHz in the draft. Review, then press Apply.",
                o.clockMHz);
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
    if (!gui_curve_request_has_targets(desired)) return false;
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
    if (plan.disposition != CURVE_PLAN_REFUSED) {
        // A curve that carries offsets proves nothing here: judge the stock
        // estimate instead, for an offer only.
        if (route.evidence == CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE)
            return gui_curve_estimate_intercept(desired, input);
        return gui_curve_edge_intercept(desired, plan);
    }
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

// Confirm the editor draft still matches the rejected Apply before offering to
// edit it: never clobber edits the user made while the Apply was in flight.
static bool gui_curve_post_refusal_draft_matches(const DesiredSettings* desired,
                                                 const CurvePlanSuggestion& s,
                                                 const int* pointRows) {
    if (!g_app.guiDraft.attached || g_app.guiDraft.detached || !gui_state_dirty()) return false;
    if (s.setClock || s.usePin) {
        const LockMode desiredMode = desired->lockMode == LOCK_MODE_HARD
            ? LOCK_MODE_HARD : LOCK_MODE_FLATTEN;
        if (g_app.lockMode != desiredMode) {
            debug_log("curve-window: post-refusal skipped -- editor lock mode changed (%s != %s)\n",
                lock_mode_name(g_app.lockMode), lock_mode_name(desiredMode));
            return false;
        }
        const unsigned int draftTarget = gui_pending_graph_lock_target_mhz();
        const unsigned int draftAnchor =
            (desired->lockCi >= 0 && desired->lockCi < VF_NUM_POINTS &&
             g_app.guiDraft.curveValueValid[desired->lockCi])
                ? g_app.guiDraft.curveMHz[desired->lockCi] : 0u;
        const bool gpuOffsetChanged = desired->hasGpuOffset &&
            (g_guiPendingChanges.pendingGpuOffsetMHz != desired->gpuOffsetMHz ||
             (desired->gpuOffsetMHz != 0 &&
              g_guiPendingChanges.pendingGpuOffsetExcludeLowCount !=
                  desired->gpuOffsetExcludeLowCount));
        if (!curve_plan_post_refusal_lock_matches(g_app.guiLockTracksAnchor,
                draftTarget, draftAnchor, desired->lockMHz, gpuOffsetChanged)) {
            debug_log("curve-window: post-refusal skipped -- draft lock moved (draft=%u"
                      " anchor=%u request=%u tracked=%d offsetChanged=%d)\n",
                draftTarget, draftAnchor, desired->lockMHz,
                g_app.guiLockTracksAnchor ? 1 : 0, gpuOffsetChanged ? 1 : 0);
            return false;
        }
    }
    for (int k = 0; k < s.pointFixCount; ++k) {
        char buf[32] = {};
        GetWindowTextA(g_app.hEditsMhz[pointRows[k]], buf, (int)ARRAY_COUNT(buf));
        trim_ascii(buf);
        char* end = nullptr;
        const unsigned long parsed = buf[0] ? strtoul(buf, &end, 10) : 0ul;
        if (!end || *end != '\0' || parsed != (unsigned long)s.pointFixes[k].fromMHz) {
            debug_log("curve-window: post-refusal skipped -- point ci=%d edit moved (text=%s"
                      " expected=%u)\n", s.pointFixes[k].ci, buf, s.pointFixes[k].fromMHz);
            return false;
        }
    }
    return true;
}

// After a manual Apply fails on the service and its response snapshot has been
// adopted (carrying a newly learned flatten-tail floor or the post-reset stock
// curve): re-plan the rejected request once.  When the fresh state proves a
// lock/point fix (or a clear estimate fix if recovery restored a shaped curve),
// offer "Adjust Lock" beside the service's refusal/recovery text instead of a
// dead-end OK dialog.  Returns true when this function presented the dialog.
GC_NOINLINE static bool gui_curve_offer_after_apply_failure(
    const DesiredSettings* desired, const char* serviceMessage,
    bool envelopeAccepted, bool contextCurrent) {
    if (!desired || !desired->resetOcBeforeApply) return false;
    if (!gui_curve_request_has_targets(desired)) return false;
    if (!envelopeAccepted || !contextCurrent || !g_app.vfFloorBinding.bound) return false;
    if (!g_app.guiDraft.attached || g_app.guiDraft.detached || !gui_state_dirty()) return false;

    const ApplyCurvePlanPreWriteRoute route = apply_curve_plan_pre_write_route(desired);
    auto componentKHzStorage = std::make_unique<int[]>(VF_NUM_POINTS);
    auto componentHzStorage = std::make_unique<gc_i64[]>(VF_NUM_POINTS);
    int* componentKHz = componentKHzStorage.get();
    gc_i64* componentHz = componentHzStorage.get();
    const CurvePlanInput liveInput =
        apply_curve_plan_pre_write_input(desired, route, componentKHz, componentHz);

    auto estStorage = std::make_unique<CurvePlanStockEstimate>();
    CurvePlanInput planInput = liveInput;
    CurvePlanResult plan = curve_plan_evaluate(liveInput);
    const char* phase = "gui-post-refusal";
    if (plan.disposition != CURVE_PLAN_REFUSED) {
        if (route.evidence != CURVE_PLAN_EVIDENCE_LIVE_SHAPED_ESTIMATE) return false;
        curve_plan_stock_estimate_build(g_app.stockBaseEstimate, g_app.curve,
            g_app.vfFloorBinding.floor.graphicsEnd, g_app.gpuClockOffsetkHz, estStorage.get());
        debug_log("curve-estimate: phase=post-refusal status=%s ci=%d scalar=%d kHz\n",
            curve_plan_estimate_status_name(estStorage->status), estStorage->guessedCi,
            g_app.gpuClockOffsetkHz);
        if (estStorage->status != CURVE_PLAN_ESTIMATE_USABLE) return false;
        planInput = curve_plan_estimate_input(liveInput, *estStorage);
        plan = curve_plan_evaluate(planInput);
        phase = "gui-post-refusal-estimate";
        if (plan.disposition == CURVE_PLAN_REPRESENTABLE) return false;
    }
    curve_plan_log(plan, phase, gui_curve_prepare_log_line);
    CurvePlanSuggestion s = curve_plan_suggest_fix(plan);
    gui_curve_window_verify(planInput, &s);
    debug_log("curve-window: phase=%s lockCi=%d lockMHz=%u mode=%s setClock=%d clock=%u"
              " usePin=%d points=%d lockedVi=%d\n", phase, plan.lockCi, plan.lockMHz,
        lock_mode_name(plan.lockMode), s.setClock ? 1 : 0, s.clockMHz,
        s.usePin ? 1 : 0, s.pointFixCount, g_app.lockedVi);
    if (!curve_plan_suggestion_any(s)) return false;
    int pointRows[CURVE_PLAN_MAX_POINT_LIMITS] = {};
    if (!gui_curve_offer_rows(desired, s, pointRows)) return false;
    if (!gui_curve_post_refusal_draft_matches(desired, s, pointRows)) return false;

    constexpr size_t kMessageSize = 2048;
    auto messageBuf = std::make_unique<char[]>(kMessageSize);
    const CurvePlanPostRefusalButtons layout = curve_plan_post_refusal_format_prompt(
        plan, s, serviceMessage, messageBuf.get(), kMessageSize);
    if (layout == CURVE_PLAN_POST_REFUSAL_NONE) return false;
    const UINT buttons = layout == CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC
        ? MB_YESNOCANCEL : MB_YESNO;
    const char* title = (s.setClock || s.usePin) ? "Adjust Lock" : "Adjust Curve";
    const int answer = gc_message_box(g_app.hMainWnd, messageBuf.get(), title,
        buttons | MB_ICONWARNING);
    if ((layout == CURVE_PLAN_POST_REFUSAL_FIX_YESNO ||
         layout == CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC) && answer == IDYES) {
        if (!gui_curve_offer_rows(desired, s, pointRows) ||
            !gui_curve_post_refusal_draft_matches(desired, s, pointRows)) {
            gui_curve_offer_dialog_stale_notice("post-refusal offer");
            return true;
        }
        gui_curve_take_fixes(desired, s, pointRows, "post-refusal offer");
        return true;
    }
    if ((layout == CURVE_PLAN_POST_REFUSAL_PIN_YESNO && answer == IDYES) ||
        (layout == CURVE_PLAN_POST_REFUSAL_FIX_OR_PIN_YNC && answer == IDNO)) {
        if (!gui_curve_offer_rows(desired, s, pointRows) ||
            !gui_curve_post_refusal_draft_matches(desired, s, pointRows) ||
            !gui_curve_window_use_pin(desired->lockCi)) {
            gui_curve_offer_dialog_stale_notice("post-refusal pin");
            return true;
        }
        record_ui_action("post-refusal offer: pin ci=%d at %u MHz instead of flatten",
            desired->lockCi, s.pinMHz);
        set_profile_status_text("Lock switched to Pin at %u MHz in the draft. Review, then"
            " press Apply.", s.pinMHz);
        return true;
    }
    record_ui_action("post-refusal offer declined (lock ci=%d %u MHz, %d point fix(es),"
        " pin=%d)", desired->lockCi, desired->lockMHz, s.pointFixCount, s.usePin ? 1 : 0);
    return true;
}
