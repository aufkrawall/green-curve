// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// profile_format_scenarios.h -- every kind of value a profile slot can hold,
// written to a real file by the production writer, read back by the production
// reader and written again.  Nothing may drift, on Windows and Linux alike.

#ifndef GREEN_CURVE_TESTS_PROFILE_FORMAT_SCENARIOS_H
#define GREEN_CURVE_TESTS_PROFILE_FORMAT_SCENARIOS_H

#include "desired_settings_ui_policy.h"
#include "gpu_core.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace profile_formats {

struct Form {
    const char* name;
    DesiredSettings value;
};

inline DesiredSettings empty_profile(gc_u32 scope) {
    DesiredSettings d{};
    d.lockCi = -1;
    d.fanAuto = true;
    d.fanMode = FAN_MODE_AUTO;
    d.applicationScope = scope;
    return d;
}

inline void set_point(DesiredSettings* d, int ci, unsigned int mhz, bool fromOffset) {
    d->hasCurvePoint[ci] = true;
    d->curvePointMHz[ci] = mhz;
    d->curvePointFromGpuOffset[ci] = fromOffset;
}

inline std::vector<Form> forms() {
    std::vector<Form> all;
    const auto add = [&](const char* name, gc_u32 scope, const std::function<void(DesiredSettings&)>& fill) {
        Form f{name, empty_profile(scope)};
        fill(f.value);
        all.push_back(f);
    };
    const gc_u32 included = DESIRED_SCOPE_UPDATE_INCLUDED, replacement = DESIRED_SCOPE_REPLACE_PROFILE;
    add("replacement, uniform offset", replacement, [](DesiredSettings& d) {
        d.hasGpuOffset = true; d.gpuOffsetMHz = -30; });
    add("replacement, selective offset", replacement, [](DesiredSettings& d) {
        d.hasGpuOffset = true; d.gpuOffsetMHz = 95; d.gpuOffsetExcludeLowCount = 40; });
    add("included power only", included, [](DesiredSettings& d) { d.hasPowerLimit = true; d.powerLimitPct = 87; });
    add("exact power ratio", included, [](DesiredSettings& d) {
        desired_power_set_ratio(&d, tuning_power_ratio_from_mw(249000, 250000)); });
    add("half-MHz memory offset", replacement, [](DesiredSettings& d) {
        desired_memory_set_precise(&d, 333500000LL, CLOCK_OFFSET_SURFACE_P0); });
    add("negative memory offset", included, [](DesiredSettings& d) { d.hasMemOffset = true; d.memOffsetMHz = -250; });
    for (const int mode : {(int)LOCK_MODE_FLATTEN, (int)LOCK_MODE_HARD})
        for (const bool tracks : {false, true})
            add(mode == LOCK_MODE_HARD ? "pin" : "flatten", replacement, [=](DesiredSettings& d) {
                d.hasLock = true; d.lockMode = (LockMode)mode; d.lockCi = 62; d.lockMHz = 1815;
                d.lockTracksAnchor = tracks; });
    add("typed and offset points under a lock", replacement, [](DesiredSettings& d) {
        d.hasGpuOffset = true; d.gpuOffsetMHz = 45;
        for (int ci = 50; ci < 60; ++ci) set_point(&d, ci, 1200u + (unsigned)ci * 5u, ci & 1);
        d.hasLock = true; d.lockMode = LOCK_MODE_FLATTEN; d.lockCi = 60; d.lockMHz = 1530; });
    add("captured points", replacement, [](DesiredSettings& d) {
        d.curvePointCaptured[70] = d.curvePointCaptured[71] = 1;
        d.curvePointCapturedOffsetHz[70] = 45000000; d.curvePointCapturedOffsetHz[71] = -7500000; });
    add("advanced clocks", included, [](DesiredSettings& d) {
        d.hasXbarOffsetKhz = true; d.xbarOffsetKhz = 60000;
        d.hasXbarMsvddOffsetUv = true; d.xbarMsvddOffsetUv = -12500;
        d.hasSysClkOffsetKhz = true; d.sysClkOffsetKhz = 45000;
        d.hasVideoClkOffsetKhz = true; d.videoClkOffsetKhz = -30000; });
    add("fixed fan", included, [](DesiredSettings& d) {
        d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_FIXED; d.fanPercent = 47; });
    for (const bool zeroRpm : {false, true})
        add(zeroRpm ? "zero-RPM fan curve" : "fan curve", replacement, [=](DesiredSettings& d) {
            d.hasFan = true; d.fanAuto = false; d.fanMode = FAN_MODE_CURVE;
            fan_curve_set_default(&d.fanCurve);
            // Within every board's range; a reader raises lower points to the minimum.
            for (FanCurvePoint& point : d.fanCurve.points)
                if (point.enabled && point.fanPercent < 40) point.fanPercent = 40;
            d.fanCurve.hysteresisC = 5;
            d.fanCurve.pollIntervalMs = 500;
            d.fanCurve.zeroRpmEnabled = zeroRpm;
            if (zeroRpm) d.fanCurve.zeroRpmHysteresisC = 7;
            fan_curve_normalize(&d.fanCurve); });
    return all;
}

// Fields whose flag is off mean nothing; readers may fill in defaults there.
inline DesiredSettings meaningful(DesiredSettings d) {
    if (!d.hasPowerLimit) d.powerLimitPct = 0;
    if (!d.hasLock) { d.lockCi = -1; d.lockMHz = 0; d.lockMode = LOCK_MODE_NONE; d.lockTracksAnchor = false; }
    if (!d.hasFan) { d.fanAuto = true; d.fanMode = FAN_MODE_AUTO; }
    if (!d.hasFan || d.fanMode != FAN_MODE_FIXED) d.fanPercent = 0;
    if (!d.hasFan || d.fanMode != FAN_MODE_CURVE) d.fanCurve = FanCurveConfig{};
    return d;
}

inline std::string difference(const DesiredSettings& a, const DesiredSettings& b) {
    std::string out;
    const auto field = [&](const char* name, long long x, long long y) {
        if (x == y) return;
        char text[96];
        std::snprintf(text, sizeof(text), " %s %lld -> %lld", name, x, y);
        out += text;
    };
#define GC_FORM_FIELD(f) field(#f, (long long)a.f, (long long)b.f)
    GC_FORM_FIELD(applicationScope); GC_FORM_FIELD(hasGpuOffset); GC_FORM_FIELD(gpuOffsetMHz);
    GC_FORM_FIELD(gpuOffsetExcludeLowCount); GC_FORM_FIELD(hasMemOffset); GC_FORM_FIELD(memOffsetMHz);
    GC_FORM_FIELD(memOffsetPrecise); GC_FORM_FIELD(memOffsetHz); GC_FORM_FIELD(memOffsetSurface);
    GC_FORM_FIELD(hasPowerLimit); GC_FORM_FIELD(powerLimitPct); GC_FORM_FIELD(powerLimitRatio);
    GC_FORM_FIELD(powerRatioNumerator); GC_FORM_FIELD(powerRatioDenominator); GC_FORM_FIELD(hasFan);
    GC_FORM_FIELD(fanAuto); GC_FORM_FIELD(fanMode); GC_FORM_FIELD(fanPercent); GC_FORM_FIELD(hasLock);
    GC_FORM_FIELD(lockCi); GC_FORM_FIELD(lockMHz); GC_FORM_FIELD(lockMode); GC_FORM_FIELD(lockTracksAnchor);
    GC_FORM_FIELD(hasXbarOffsetKhz); GC_FORM_FIELD(xbarOffsetKhz); GC_FORM_FIELD(hasXbarMsvddOffsetUv);
    GC_FORM_FIELD(xbarMsvddOffsetUv); GC_FORM_FIELD(hasSysClkOffsetKhz); GC_FORM_FIELD(sysClkOffsetKhz);
    GC_FORM_FIELD(hasVideoClkOffsetKhz); GC_FORM_FIELD(videoClkOffsetKhz);
    GC_FORM_FIELD(fanCurve.hysteresisC); GC_FORM_FIELD(fanCurve.pollIntervalMs);
    GC_FORM_FIELD(fanCurve.zeroRpmEnabled); GC_FORM_FIELD(fanCurve.zeroRpmHysteresisC);
    for (int ci = 0; ci < VF_NUM_POINTS && out.size() < 300; ++ci) {
        GC_FORM_FIELD(hasCurvePoint[ci]); GC_FORM_FIELD(curvePointMHz[ci]); GC_FORM_FIELD(curvePointFromGpuOffset[ci]);
        GC_FORM_FIELD(curvePointCaptured[ci]); GC_FORM_FIELD(curvePointCapturedOffsetHz[ci]);
    }
    for (int i = 0; i < FAN_CURVE_MAX_POINTS && out.size() < 300; ++i) {
        GC_FORM_FIELD(fanCurve.points[i].enabled); GC_FORM_FIELD(fanCurve.points[i].temperatureC);
        GC_FORM_FIELD(fanCurve.points[i].fanPercent);
    }
    if (!desired_authoring_equal(a.authoring, b.authoring)) out += " authoring";
#undef GC_FORM_FIELD
    return out;
}

inline std::string file_text(const char* path) {
    std::string text;
    if (FILE* f = std::fopen(path, "rb")) {
        char buffer[4096];
        for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) text.append(buffer, n);
        std::fclose(f);
    }
    return text;
}

// save/load: bool(slot, DesiredSettings*, char* why, size_t).  Slot 1 gets the
// form; slot 2 keeps the previous one, so that a slot cannot leak into another.
template <class Save, class Load>
int round_trips(const char* path, Save save, Load load, char* why, size_t size) {
    DesiredSettings neighbour = empty_profile(DESIRED_SCOPE_REPLACE_PROFILE);
    neighbour.hasGpuOffset = true;
    neighbour.gpuOffsetMHz = 15;
    char error[256] = {};
    for (const Form& form : forms()) {
        const auto fail = [&](const char* what, int line) {
            std::snprintf(why, size, "%s: %s%s%s", form.name, what, error[0] ? ": " : "", error);
            return line;
        };
        if (!save(2, &neighbour, error, sizeof(error))) return fail("saving the other slot failed", __LINE__);
        DesiredSettings current = form.value;
        std::string previous;
        for (int round = 0; round < 4; ++round) {
            if (!save(1, &current, error, sizeof(error))) return fail("saving failed", __LINE__);
            const std::string text = file_text(path);
            if (text.empty()) return fail("nothing was written", __LINE__);
            if (round > 1 && text != previous) return fail("the file changes when a loaded slot is saved again", __LINE__);
            previous = text;
            DesiredSettings read = empty_profile(DESIRED_SCOPE_LEGACY);
            if (!load(1, &read, error, sizeof(error))) return fail("loading failed", __LINE__);
            // What was asked for, exactly, however often it goes round.
            const DesiredSettings want = meaningful(round ? current : form.value), got = meaningful(read);
            if (!desired_settings_equal(&got, &want)) return fail(("other values came back:" + difference(want, got)).c_str(), __LINE__);
            current = read;
        }
        DesiredSettings other = empty_profile(DESIRED_SCOPE_LEGACY);
        if (!load(2, &other, error, sizeof(error))) return fail("loading the other slot failed", __LINE__);
        other = meaningful(other);
        neighbour = meaningful(neighbour);
        if (!desired_settings_equal(&other, &neighbour))
            return fail("the other slot changed", __LINE__);
        neighbour = current;
    }
    return 0;
}

}  // namespace profile_formats

#endif  // GREEN_CURVE_TESTS_PROFILE_FORMAT_SCENARIOS_H
