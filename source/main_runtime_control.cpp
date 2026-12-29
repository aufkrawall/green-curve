    bool lockTracksAnchor = g_app.guiLockTracksAnchor;
    if (hasLock) {
        lockCi = g_app.visibleMap[g_app.lockedVi];
        effectiveLockTargetMHz = (int)g_app.lockedFreq;
        {
            if (g_app.guiDraft.attached) {
                if (!g_app.guiDraft.curveValueValid[lockCi]) {
                    set_message(err, errSize, "Invalid MHz value for point %d", lockCi);
                    return false;
                }
                effectiveLockTargetMHz =
                    (int)g_app.guiDraft.curveMHz[lockCi];
            }
            if (effectiveLockTargetMHz <= 0) {
                set_message(err, errSize, "Invalid or missing MHz value for point %d", lockCi);
                return false;
            }
        }
        int currentLockGpuOffsetMHz = gpu_offset_component_mhz_for_point(lockCi, currentGpuOffsetMHz, currentActiveGpuOffsetExcludeLowCount);
        int desiredLockGpuOffsetMHz = gpu_offset_component_mhz_for_point(lockCi, gpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount);
        if (lockTracksAnchor && desiredLockGpuOffsetMHz != currentLockGpuOffsetMHz) {
            debug_log("capture lock: anchor tracks offset: base=%u + desiredOff=%d - currentOff=%d -> %u\n",
                effectiveLockTargetMHz, desiredLockGpuOffsetMHz, currentLockGpuOffsetMHz,
                (unsigned int)(effectiveLockTargetMHz + desiredLockGpuOffsetMHz - currentLockGpuOffsetMHz));
            effectiveLockTargetMHz += desiredLockGpuOffsetMHz - currentLockGpuOffsetMHz;
            if (effectiveLockTargetMHz <= 0) effectiveLockTargetMHz = 1;
        } else {
            debug_log("capture lock: tracksAnchor=%d desiredOff=%d currentOff=%d lockMHz=%u\n",
                lockTracksAnchor ? 1 : 0, desiredLockGpuOffsetMHz, currentLockGpuOffsetMHz, g_app.lockedFreq);
        }
        desired->hasLock = true;
        desired->lockCi = lockCi;
        desired->lockMHz = (unsigned int)effectiveLockTargetMHz;
        desired->lockMode = g_app.lockMode;
        desired->lockTracksAnchor = lockTracksAnchor;
    }

    for (int vi = 0; vi < g_app.numVisible; vi++) {
        int ci = g_app.visibleMap[vi];
        int mhz = 0;
        if (hasLock && expandLockedTail && vi >= g_app.lockedVi) {
            mhz = effectiveLockTargetMHz;
        } else if (hasLock && vi > g_app.lockedVi) {
            continue;
        } else {
            const char* pointText = g_app.guiDraft.curveText[ci];
            if (!g_app.guiDraft.curveValueValid[ci] ||
                !parse_int_strict(pointText, &mhz) || mhz <= 0) {
                set_message(err, errSize, "Invalid MHz value for point %d", ci);
                return false;
            }
        }
        parsedCurveMHz[ci] = mhz;
        parsedCurveHave[ci] = true;
    }

    int previousRequestedCurveMHz = 0;
    int previousRequestedCurveCi = -1;
    GuiCurveOrderPoint previousOrder;

    // If any pre-tail point was explicitly set from a profile load, don't
    // infer pre-tail points from previous applied state (would merge old profile).
    bool inferPreTailFromApplied = hasLock;
    if (hasLock) {
        inferPreTailFromApplied = true;
        for (int pi = 0; pi < g_app.lockedVi && inferPreTailFromApplied; pi++) {
            int pci = g_app.visibleMap[pi];
            if (g_app.guiCurvePointExplicit[pci]) inferPreTailFromApplied = false;
        }
    }
    const DesiredSettings* editorBase = gui_editor_base_current();
    const int activeLockCi = g_app.serviceActiveDesiredValid
        ? (g_app.serviceActiveDesired.hasLock ? g_app.serviceActiveDesired.lockCi : -1)
        : g_app.appliedLockCi;
    int capturedFromBaseCount = 0;
    for (int vi = 0; vi < g_app.numVisible; vi++) {
        int ci = g_app.visibleMap[vi];
        if (!parsedCurveHave[ci]) continue;
        bool lockTailPoint = hasLock && expandLockedTail && vi >= g_app.lockedVi;
        int mhz = lockTailPoint ? effectiveLockTargetMHz : parsedCurveMHz[ci];
        int effectiveMHz = mhz;
        const bool serviceHasActive = g_app.serviceActiveDesiredValid;
        const GuiPreTailPointDecision preTail = gui_pre_tail_point_decision(
            inferPreTailFromApplied && !lockTailPoint && vi < g_app.lockedVi &&
                gui_pre_tail_retention_applies(
                    g_app.guiEditorBaseMode != GUI_EDITOR_BASE_ACTIVE, activeLockCi, ci),
            g_app.guiCurvePointExplicit[ci],
            g_app.appliedCurveMHz[ci],
            g_app.appliedCurveFromGpuOffset[ci],
            serviceHasActive && g_app.serviceActiveDesired.hasCurvePoint[ci] != 0,
            serviceHasActive ? g_app.serviceActiveDesired.curvePointMHz[ci] : 0u,
            serviceHasActive && g_app.serviceActiveDesired.curvePointFromGpuOffset[ci] != 0,
            serviceHasActive && g_app.serviceActiveDesired.curvePointCaptured[ci] != 0,
            serviceHasActive ? g_app.serviceActiveDesired.curvePointCapturedOffsetHz[ci] : 0LL);
        if (preTail.retain && preTail.captured) {
            desired->curvePointCaptured[ci] = 1;
            desired->curvePointCapturedOffsetHz[ci] = preTail.capturedOffsetHz;
            continue;
        }
        // An untouched captured-offset point from the loaded/active explicit
        // base record (e.g. "Copy every curve point exactly") carries an exact
        // programmed offset, not a hand-typed MHz target; its projected preview
        // may dip below a lower-voltage neighbor under thermal Boost rounding
        // or negative tail deltas, so carry the captured offset directly and
        // bypass hand-typed monotonicity refusal.
        if (!lockTailPoint &&
            gui_editor_base_owns_captured_point(editorBase, g_app.guiCurvePointTyped, ci)) {
            desired->curvePointCaptured[ci] = 1;
            desired->curvePointCapturedOffsetHz[ci] = editorBase->curvePointCapturedOffsetHz[ci];
            ++capturedFromBaseCount;
            continue;
        }
        if (preTail.retain && preTail.overrideMHz > 0) {
            effectiveMHz = (int)preTail.overrideMHz;
        }
        bool explicitPoint = g_app.guiCurvePointExplicit[ci]
            || (hasLock && ci == lockCi && !lockTracksAnchor) || preTail.retain;
        int projectedMHz = 0;
        if (!explicitPoint && !lockTailPoint) {
            const int stockKHz = curve_stock_base_khz_for_point(ci);
            if (stockKHz > 0) {
                projectedMHz = (stockKHz + 500) / 1000 + gpu_offset_component_mhz_for_point(
                    ci, gpuOffsetMHz, desiredActiveGpuOffsetExcludeLowCount);
            }
        }
        const GuiCurveOrderPoint order = gui_curve_order_point(
            effectiveMHz, explicitPoint || lockTailPoint, projectedMHz);
        if (previousRequestedCurveCi >= 0 &&
            (lockTailPoint ? effectiveMHz < previousOrder.lowMHz
                           : gui_curve_order_violated(previousOrder, order,
                                 // The tolerance is half a grid step.
                                 2 * (int)nvmax(curve_point_verify_tolerance_mhz(ci),
                                     curve_point_verify_tolerance_mhz(previousRequestedCurveCi))))) {
            if (lockTailPoint) {
                effectiveMHz = previousOrder.lowMHz;
                effectiveLockTargetMHz = effectiveMHz;
            } else {
                set_message(err, errSize,
                    "Curve point %d (%d MHz) is below point %d (%d MHz). The VF curve must remain non-decreasing.",
                    ci, effectiveMHz, previousRequestedCurveCi, previousRequestedCurveMHz);
                return false;
            }
        }
        if (previousRequestedCurveCi < 0 || order.lowMHz >= previousOrder.lowMHz) {
            previousOrder = order;
            if (lockTailPoint) previousOrder.lowMHz = previousOrder.highMHz = effectiveMHz;
            previousRequestedCurveMHz = effectiveMHz;
            previousRequestedCurveCi = ci;
        }
        if (lockTailPoint || explicitPoint) {
            desired->hasCurvePoint[ci] = true;
            desired->curvePointMHz[ci] = (unsigned int)effectiveMHz;
            // The number above is only an absolute TARGET when it came from the
            // user. Two ways it did not: the editor is showing a value carried
            // in from a base_plus_gpu_offset profile (or from an applied intent
            // that was), and preTail retention of Green Curve's own projected
            // pre-anchor intent. Neither reads external live offsets.
            desired->curvePointFromGpuOffset[ci] = gc_bool8_from_bool(
                !lockTailPoint &&
                ((preTail.retain && preTail.fromGpuOffset) || g_app.guiCurvePointFromGpuOffset[ci]));
        }
    }
    if (capturedFromBaseCount > 0) {
        debug_log("capture_gui_desired_settings: retained %d untouched captured point(s) from editor base\n",
            capturedFromBaseCount);
    }

    if (!desired->hasLock && g_app.guiHasUserModifiedValues) {
        int inferredLockCi = -1;
        unsigned int inferredLockMHz = 0;
        infer_profile_lock_from_curve(desired, &inferredLockCi, &inferredLockMHz);
        if (inferredLockCi >= 0 && inferredLockMHz > 0) {
            desired->hasLock = true;
            desired->lockCi = inferredLockCi;
            desired->lockMHz = inferredLockMHz;
            desired->lockTracksAnchor = true;
            debug_log("capture_gui_desired_settings: inferred lock ci=%d mhz=%u from loaded flat tail\n",
                inferredLockCi,
                inferredLockMHz);
        }
    }

    if (includeCurrentGlobals || forceExplicitGlobals || gpuOffsetMHz != currentGpuOffsetMHz || gpuOffsetExcludeLowCount != currentGpuOffsetExcludeLowCount) {
        desired->hasGpuOffset = true;
        desired->gpuOffsetMHz = gpuOffsetMHz;
        desired->gpuOffsetExcludeLowCount = gpuOffsetExcludeLowCount;
    }

    int currentMemOffsetMHz = haveControlState && control.hasMemOffset ? control.memOffsetMHz : mem_display_mhz_from_driver_khz(g_app.memClockOffsetkHz);
    int memOffsetMHz = currentMemOffsetMHz;
    if (gui_state_dirty()) {
        if (!parse_int_strict(g_app.guiDraft.memOffsetText,
                &memOffsetMHz)) {
            set_message(err, errSize, "Invalid memory offset");
            return false;
        }
    }
    if (includeCurrentGlobals || forceExplicitGlobals || memOffsetMHz != currentMemOffsetMHz) {
        desired->hasMemOffset = true;
        desired->memOffsetMHz = memOffsetMHz;
    }

    int currentPowerLimitPct = haveControlState && control.hasPowerLimit ? control.powerLimitPct : g_app.powerLimitPct;
    int powerLimitPct = currentPowerLimitPct;
    if (gui_state_dirty()) {
        if (!parse_int_strict(g_app.guiDraft.powerLimitText,
                &powerLimitPct)) {
            set_message(err, errSize, "Invalid power limit");
            return false;
        }
    }
    if (includeCurrentGlobals || forceExplicitGlobals || powerLimitPct != currentPowerLimitPct) {
        desired->hasPowerLimit = true;
        desired->powerLimitPct = powerLimitPct;
    }

    int selectedFanMode = g_app.guiFanMode;
    if (app_fan_control_known_absent() && selectedFanMode != FAN_MODE_AUTO) {
        // The fan controls are disabled on this GPU, so this mode cannot be the
        // user's choice here (fan_request_policy.h); capturing it would only
        // get the whole Apply refused with no control left to change it.
        debug_log("capture_gui_desired_settings: GPU has no controllable fan; editor fan"
                  " mode %d captured as Auto\n", selectedFanMode);
        selectedFanMode = fan_editor_adoptable_mode(selectedFanMode, true);
    }
    int fanPercent = g_app.guiFanFixedPercent;
    if (selectedFanMode == FAN_MODE_FIXED) {
        if (gui_state_dirty() &&
            !parse_int_strict(g_app.guiDraft.fanFixedText, &fanPercent)) {
            set_message(err, errSize, "Invalid fixed fan percentage");
            return false;
        }
        fanPercent = clamp_percent(fanPercent);
    } else if (selectedFanMode == FAN_MODE_AUTO) {
        fanPercent = 0;
    }

    FanCurveConfig guiCurve = g_app.guiFanCurve;
    fan_curve_normalize(&guiCurve);
    if (!fan_curve_validate(&guiCurve, err, errSize)) {
        return false;
    }

    if (includeCurrentGlobals || forceExplicitGlobals || !fan_setting_matches_current(selectedFanMode, fanPercent, &guiCurve)) {
        desired->hasFan = true;
        desired->fanMode = selectedFanMode;
        desired->fanAuto = selectedFanMode == FAN_MODE_AUTO;
        desired->fanPercent = fanPercent;
        copy_fan_curve(&desired->fanCurve, &guiCurve);
    }

    // XBAR clock and voltage offsets (schema-gated). Draft stores MHz / mV text.
    // On an unavailable surface, own nothing: otherwise every unrelated Apply
    // or saved profile would carry a zero request the backend must refuse.
    if (g_app.xbarProbeValid) {
        int currentXbarOffsetKhz = 0;
        int currentXbarMsvddUv = 0;
        if (haveControlState) {
            if (control.hasXbarOffset) currentXbarOffsetKhz = control.xbarOffsetKhz;
            if (control.hasXbarMsvddOffset) currentXbarMsvddUv = control.xbarMsvddOffsetUv;
        } else {
            currentXbarOffsetKhz = g_app.xbarFreqOffsetKhz;
            currentXbarMsvddUv = g_app.xbarMsvddOffsetUv;
        }
        int xbarOffsetKhz = currentXbarOffsetKhz;
        int xbarMsvddUv = currentXbarMsvddUv;
        if (gui_state_dirty()) {
            if (g_app.guiDraft.xbarOffsetText[0]) {
                int vMhz = 0;
                if (!parse_int_strict(g_app.guiDraft.xbarOffsetText, &vMhz)) {
                    set_message(err, errSize, "Invalid XBAR clock offset");
                    return false;
                }
                xbarOffsetKhz = vMhz * 1000;
            } else {
                xbarOffsetKhz = g_app.guiXbarOffsetKhz;
            }
            if (g_app.guiDraft.xbarMsvddOffsetText[0]) {
                int vMv = 0;
                if (!parse_int_strict(g_app.guiDraft.xbarMsvddOffsetText, &vMv)) {
                    set_message(err, errSize, "Invalid XBAR voltage offset");
                    return false;
                }
                xbarMsvddUv = vMv * 1000;
            } else {
                xbarMsvddUv = g_app.guiXbarMsvddOffsetUv;
            }
        }
        g_app.guiXbarOffsetKhz = xbarOffsetKhz;
        g_app.guiXbarMsvddOffsetUv = xbarMsvddUv;
        bool xbarFreqChanged = xbarOffsetKhz != currentXbarOffsetKhz;
        bool xbarVoltChanged = xbarMsvddUv != currentXbarMsvddUv;
        // The hardware transaction owns both fields as one domain.  Emitting
        // only the changed side would make the backend preserve that side while
        // silently resetting its sibling.
        if (includeCurrentGlobals || forceExplicitGlobals ||
            xbarFreqChanged || xbarVoltChanged) {
            desired->hasXbarOffsetKhz = true;
            desired->xbarOffsetKhz = xbarOffsetKhz;
            desired->hasXbarMsvddOffsetUv = true;
            desired->xbarMsvddOffsetUv = xbarMsvddUv;
        }
        debug_log("capture_gui: xbar current=%d kHz / %d uV -> desired=%d kHz / %d uV hasFreq=%d hasVolt=%d\n",
            currentXbarOffsetKhz, currentXbarMsvddUv, xbarOffsetKhz, xbarMsvddUv,
            desired->hasXbarOffsetKhz ? 1 : 0, desired->hasXbarMsvddOffsetUv ? 1 : 0);
    }

    // SYS clock offset capture (same ClkDomains block; frequency only).
    // On an unavailable surface, own nothing: otherwise every unrelated Apply
    // or saved profile would carry a zero request the backend must refuse.
    if (g_app.sysClkProbeValid) {
        int currentSysKhz = 0;
        if (haveControlState) {
            if (control.hasSysClkOffset) currentSysKhz = control.sysClkOffsetKhz;
        } else {
            currentSysKhz = g_app.sysClkFreqOffsetKhz;
        }
        int sysKhz = currentSysKhz;
        if (gui_state_dirty()) {
            if (g_app.guiDraft.sysClkOffsetText[0]) {
                int vMhz = 0;
                if (!parse_int_strict(g_app.guiDraft.sysClkOffsetText, &vMhz)) {
                    set_message(err, errSize, "Invalid SYS clock offset");
                    return false;
                }
                sysKhz = vMhz * 1000;
            } else {
                sysKhz = g_app.guiSysClkOffsetKhz;
            }
        }
        g_app.guiSysClkOffsetKhz = sysKhz;
        bool sysChanged = sysKhz != currentSysKhz;
        if (includeCurrentGlobals || forceExplicitGlobals || sysChanged) {
            desired->hasSysClkOffsetKhz = true;
            desired->sysClkOffsetKhz = sysKhz;
        }
        debug_log("capture_gui: sys current=%d kHz -> desired=%d kHz has=%d\n",
            currentSysKhz, sysKhz, desired->hasSysClkOffsetKhz ? 1 : 0);
    }

    // VIDEO clock offset capture (pinned entry 4).
    if (g_app.videoClkProbeValid) {
        int currentVideoKhz = 0;
        if (haveControlState) {
            if (control.hasVideoClkOffset) currentVideoKhz = control.videoClkOffsetKhz;
        } else {
            currentVideoKhz = g_app.videoClkFreqOffsetKhz;
        }
        int videoKhz = currentVideoKhz;
        if (gui_state_dirty()) {
            if (g_app.guiDraft.videoClkOffsetText[0]) {
                int vMhz = 0;
                if (!parse_int_strict(g_app.guiDraft.videoClkOffsetText, &vMhz)) {
                    set_message(err, errSize, "Invalid VIDEO clock offset");
                    return false;
                }
                videoKhz = vMhz * 1000;
            } else {
                videoKhz = g_app.guiVideoClkOffsetKhz;
            }
        }
        g_app.guiVideoClkOffsetKhz = videoKhz;
        bool videoChanged = videoKhz != currentVideoKhz;
        if (includeCurrentGlobals || forceExplicitGlobals || videoChanged) {
            desired->hasVideoClkOffsetKhz = true;
            desired->videoClkOffsetKhz = videoKhz;
        }
        debug_log("capture_gui: video current=%d kHz -> desired=%d kHz has=%d\n",
            currentVideoKhz, videoKhz, desired->hasVideoClkOffsetKhz ? 1 : 0);
    }

    char capturedCurvePoints[256] = {};
    build_point_list_from_flags(desired->hasCurvePoint, capturedCurvePoints, sizeof(capturedCurvePoints));
    debug_log("capture_gui_desired_settings: serviceMode=%d includeCurrent=%d forceExplicit=%d hasGpu=%d gpu=%d exclude=%d hasMem=%d mem=%d hasPower=%d power=%d hasFan=%d fanMode=%d fanPct=%d hasLock=%d lockCi=%d lockMHz=%u curvePoints=%d (%s)\n",
        g_app.usingBackgroundService ? 1 : 0,
        includeCurrentGlobals ? 1 : 0,
        forceExplicitGlobals ? 1 : 0,
        desired->hasGpuOffset ? 1 : 0,
        desired->gpuOffsetMHz,
        desired->gpuOffsetExcludeLowCount,
        desired->hasMemOffset ? 1 : 0,
        desired->memOffsetMHz,
        desired->hasPowerLimit ? 1 : 0,
        desired->powerLimitPct,
        desired->hasFan ? 1 : 0,
        desired->fanMode,
        desired->fanPercent,
        desired->hasLock ? 1 : 0,
        desired->hasLock ? desired->lockCi : -1,
        desired->hasLock ? desired->lockMHz : 0u,
        desired_curve_point_count(desired),
        capturedCurvePoints);

    return true;
}

static bool save_desired_to_config(const char* path, const DesiredSettings* desired, bool useCurrentForUnset, char* err, size_t errSize) {
    return save_desired_to_config_with_startup(path, desired, useCurrentForUnset, CONFIG_STARTUP_PRESERVE, err, errSize);
}

static bool save_current_gui_state_to_config(int startupState, char* err, size_t errSize) {
    DesiredSettings desired = {};
    if (!capture_gui_config_settings(&desired, err, errSize)) return false;
    return save_desired_to_config_with_startup(g_app.configPath, &desired, false, startupState, err, errSize);
}

static bool save_current_gui_state_for_startup(char* err, size_t errSize) {
    return save_current_gui_state_to_config(CONFIG_STARTUP_ENABLE, err, errSize);
}

static bool desired_requires_resident_runtime(const DesiredSettings* desired) {
    return desired && desired->hasFan && desired->fanMode != FAN_MODE_AUTO;
}

static bool logon_profile_requires_resident_runtime(const char* path) {
    if (!path || !*path) return false;

    int logonSlot = get_config_int(path, "profiles", "logon_slot", 0);
    if (logonSlot < 1 || logonSlot > CONFIG_NUM_SLOTS) return false;

    DesiredSettings desired = {};
    char err[256] = {};
    if (!load_profile_from_config(path, logonSlot, &desired, err, sizeof(err))) {
        return false;
    }
    return desired_requires_resident_runtime(&desired);
}

static bool parse_wide_int_arg(LPWSTR text, int* out) {
    if (!text || !out) return false;
    char buf[64] = {};
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, buf, (int)sizeof(buf), nullptr, nullptr);
    if (n <= 0) return false;
    trim_ascii(buf);
    return parse_int_strict(buf, out);
}

static bool copy_wide_to_utf8(LPWSTR text, char* out, int outSize) {
    if (!text || !out || outSize < 1) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, out, outSize, nullptr, nullptr);
    if (n <= 0) return false;
    trim_ascii(out);
    return true;
}

static bool copy_wide_to_ansi(LPWSTR text, char* out, int outSize) {
    if (!text || !out || outSize < 1) return false;
    int n = WideCharToMultiByte(CP_ACP, 0, text, -1, out, outSize, nullptr, nullptr);
    if (n <= 0) return false;
    trim_ascii(out);
    return true;
}

static bool utf8_to_wide(const char* text, WCHAR* out, int outCount) {
    if (!text || !out || outCount < 1) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, out, outCount);
    if (n <= 0) return false;
    out[outCount - 1] = 0;
    return true;
}

static bool get_current_user_sam_name(WCHAR* out, DWORD outCount) {
    if (!out || outCount == 0) return false;
    out[0] = 0;

    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(token);
        return false;
    }

    TOKEN_USER* user = (TOKEN_USER*)malloc(needed);
    if (!user) {
        CloseHandle(token);
        return false;
    }

    WCHAR name[256] = {};
    WCHAR domain[256] = {};
    DWORD nameLen = ARRAY_COUNT(name);
    DWORD domainLen = ARRAY_COUNT(domain);
    SID_NAME_USE use = SidTypeUnknown;
    bool ok = false;
    if (GetTokenInformation(token, TokenUser, user, needed, &needed) &&
        LookupAccountSidW(nullptr, user->User.Sid, name, &nameLen, domain, &domainLen, &use)) {
        if (domain[0]) ok = SUCCEEDED(StringCchPrintfW(out, outCount, L"%ls\\%ls", domain, name));
        else ok = SUCCEEDED(StringCchCopyW(out, outCount, name));
    }

    free(user);
    CloseHandle(token);
    return ok;
}

#include "main_runtime_capture.cpp"

