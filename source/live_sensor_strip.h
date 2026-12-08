// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Live sensor strip: "what the driver is doing right now" in one line.
//
// One readout and one formatter for every client: the Linux TUI header row,
// the Windows graph header, and the Linux --dump-live text.  Pure and
// terminal/GDI-free, so truncation is covered by the regression harness
// (tests/live_sensor_tests.cpp) at every width the TUI can have.
//
// Rules the formatter guarantees:
//   - a value that was not read is shown as "--" (or the segment dropped when
//     space runs out), never as a fabricated 0;
//   - the core voltage is always labelled as an estimate ("~812 mV est.");
//   - the result never exceeds the column budget (UTF-8 display columns, the
//     degree sign counts as one), and segments are dropped whole, never cut.
#ifndef GREEN_CURVE_LIVE_SENSOR_STRIP_H
#define GREEN_CURVE_LIVE_SENSOR_STRIP_H

#include <stdio.h>
#include <string.h>

#include "service_protocol.h"
#include "service_inert_request_domains.h"
#include "vf_voltage_estimate_policy.h"

enum LiveSensorFanState {
    LIVE_SENSOR_FAN_UNKNOWN = 0,  // a fan exists but its speed was not read
    LIVE_SENSOR_FAN_MEASURED,
    LIVE_SENSOR_FAN_NONE,         // no controllable fan (fanless notebook)
};

struct LiveSensorReadout {
    bool online;
    bool gfxValid;
    unsigned int gfxMHz;
    bool memValid;
    unsigned int memMHz;
    bool tempValid;
    int tempC;
    LiveSensorFanState fan;
    unsigned int fanPct;
    bool fanRpmValid;
    unsigned int fanRpm;
    bool powerValid;
    unsigned int powermW;
    bool limitValid;          // the board has a current power limit
    unsigned int limitmW;
    bool utilValid;
    unsigned int utilPct;
    VfVoltageEstimate volt;
};

// Compact input view for live_sensor_readout_from_fields(), avoiding a 4.6 KB
// ServiceSnapshot copy/allocation when the caller already holds the fields
// (Windows GUI paint/telemetry and --dump/--json).
struct LiveSensorReadoutInput {
    bool initialized;
    ServiceLiveSensors liveSensors;
    bool gpuTemperatureValid;
    int gpuTemperatureC;
    unsigned int fanCount;
    bool fanControlKnownAbsent;
    unsigned int fan0Percent;
    unsigned int fan0Rpm;
    int powerLimitCurrentmW;
    const VFCurvePoint* curve;
};

static inline LiveSensorReadout live_sensor_readout_from_fields(
    const LiveSensorReadoutInput& in) {
    LiveSensorReadout r = {};
    r.volt = vf_estimate_active_voltage(nullptr, 0, false, 0);
    if (!in.initialized) return r;
    r.online = true;
    const ServiceLiveSensors& s = in.liveSensors;
    r.gfxValid = (s.validMask & SERVICE_SENSOR_GRAPHICS_CLOCK) != 0;
    r.gfxMHz = r.gfxValid ? s.graphicsClockMHz : 0;
    r.memValid = (s.validMask & SERVICE_SENSOR_MEMORY_CLOCK) != 0;
    r.memMHz = r.memValid ? s.memoryClockMHz : 0;
    r.tempValid = in.gpuTemperatureValid;
    r.tempC = r.tempValid ? in.gpuTemperatureC : 0;
    if (in.fanControlKnownAbsent) {
        r.fan = LIVE_SENSOR_FAN_NONE;
    } else if (in.fanCount > 0 && (s.fanPercentValidMask & 1u)) {
        r.fan = LIVE_SENSOR_FAN_MEASURED;
        r.fanPct = in.fan0Percent;
        r.fanRpmValid = (s.fanRpmValidMask & 1u) != 0;
        r.fanRpm = r.fanRpmValid ? in.fan0Rpm : 0;
    }
    r.powerValid = (s.validMask & SERVICE_SENSOR_POWER_DRAW) != 0;
    r.powermW = r.powerValid ? s.powerDrawmW : 0;
    r.limitValid = in.powerLimitCurrentmW > 0;
    r.limitmW = r.limitValid ? (unsigned int)in.powerLimitCurrentmW : 0;
    r.utilValid = (s.validMask & SERVICE_SENSOR_GPU_UTIL) != 0;
    r.utilPct = r.utilValid ? s.gpuUtilPct : 0;
    r.volt = vf_estimate_active_voltage(in.curve, VF_NUM_POINTS, r.gfxValid, r.gfxMHz);
    return r;
}

// `snapshot` is the latest published state; nullptr (offline) yields a readout
// with online=false and nothing valid.  `curve` lets a client estimate against
// the VF table it displays (the GUI's own copy); nullptr uses the snapshot's.
static inline LiveSensorReadout live_sensor_readout(const ServiceSnapshot* snapshot,
                                                    const VFCurvePoint* curve = nullptr) {
    LiveSensorReadoutInput in = {};
    if (!snapshot || !snapshot->initialized) return live_sensor_readout_from_fields(in);
    in.initialized = true;
    in.liveSensors = snapshot->liveSensors;
    in.gpuTemperatureValid = snapshot->gpuTemperatureValid != 0;
    in.gpuTemperatureC = snapshot->gpuTemperatureC;
    in.fanCount = snapshot->fanCount;
    in.fanControlKnownAbsent = service_snapshot_fan_control_known_absent(snapshot);
    in.fan0Percent = snapshot->fanPercent[0];
    in.fan0Rpm = snapshot->fanRpm[0];
    in.powerLimitCurrentmW = snapshot->powerLimitCurrentmW;
    in.curve = curve ? curve : snapshot->curve;
    return live_sensor_readout_from_fields(in);
}

enum LiveSensorSegmentKind {
    LIVE_SENSOR_SEG_GPU_CLOCK = 0,
    LIVE_SENSOR_SEG_VOLTAGE,
    LIVE_SENSOR_SEG_TEMPERATURE,
    LIVE_SENSOR_SEG_POWER,
    LIVE_SENSOR_SEG_FAN,
    LIVE_SENSOR_SEG_MEMORY_CLOCK,
    LIVE_SENSOR_SEG_UTIL,
    LIVE_SENSOR_SEG_COUNT,
};

struct LiveSensorStripSegment {
    LiveSensorSegmentKind kind;
    bool available;       // a real reading (false: "--" or "no fan control")
    int startColumn;      // 0-based display column within the strip
    int columns;
};

struct LiveSensorStrip {
    char text[256];
    int columns;
    int segmentCount;
    bool compact;         // short forms were needed
    LiveSensorStripSegment segments[LIVE_SENSOR_SEG_COUNT];
};

// One column per UTF-8 leading byte, none for a continuation byte.  Indexed
// rather than a walking pointer: clang-analyzer's string-literal extent
// excludes the terminator, so a pointer walk over the separators the formatter
// passes ("", " ", "  ") reads as out of bounds.
static inline int live_sensor_display_columns(const char* text) {
    if (!text) return 0;
    int columns = 0;
    for (size_t i = 0; text[i]; ++i)
        if (((unsigned char)text[i] & 0xC0) != 0x80) ++columns;
    return columns;
}

static inline unsigned int live_sensor_watts(unsigned int mW) {
    return (mW + 500u) / 1000u;
}

// Full (`shortForm` false) or short text of one segment, and whether it is a
// real reading.
static inline bool live_sensor_segment_text(const LiveSensorReadout& r,
                                            LiveSensorSegmentKind kind,
                                            bool shortForm, char* out, size_t size) {
    if (!out || !size) return false;
    out[0] = 0;
    switch (kind) {
        case LIVE_SENSOR_SEG_GPU_CLOCK:
            if (!r.gfxValid) { snprintf(out, size, "GPU --"); return false; }
            snprintf(out, size, shortForm ? "%uMHz" : "GPU %u MHz", r.gfxMHz);
            return true;
        case LIVE_SENSOR_SEG_VOLTAGE:
            if (r.volt.result == VF_VOLTAGE_ESTIMATE_OK) {
                snprintf(out, size, shortForm ? "~%umV est p%d" : "~%u mV est. (pt %d)",
                         r.volt.voltageMv, r.volt.pointIndex);
                return true;
            }
            snprintf(out, size, "%s", r.volt.result == VF_VOLTAGE_ESTIMATE_ABOVE_CURVE
                ? (shortForm ? "V est >curve" : "V est. above curve")
                : (shortForm ? "V est --" : "V est. --"));
            return false;
        case LIVE_SENSOR_SEG_TEMPERATURE:
            if (!r.tempValid) { snprintf(out, size, "--\xC2\xB0" "C"); return false; }
            snprintf(out, size, "%d\xC2\xB0" "C", r.tempC);
            return true;
        case LIVE_SENSOR_SEG_POWER:
            if (!r.powerValid) { snprintf(out, size, "PWR --"); return false; }
            if (r.limitValid)
                snprintf(out, size, shortForm ? "%u/%uW" : "%u / %u W",
                         live_sensor_watts(r.powermW), live_sensor_watts(r.limitmW));
            else
                snprintf(out, size, shortForm ? "%uW" : "%u W", live_sensor_watts(r.powermW));
            return true;
        case LIVE_SENSOR_SEG_FAN:
            if (r.fan == LIVE_SENSOR_FAN_NONE) {
                snprintf(out, size, shortForm ? "no fan" : "no fan control");
                return false;
            }
            if (r.fan != LIVE_SENSOR_FAN_MEASURED) { snprintf(out, size, "FAN --"); return false; }
            if (r.fanRpmValid && !shortForm)
                snprintf(out, size, "FAN %u%% %u rpm", r.fanPct, r.fanRpm);
            else
                snprintf(out, size, "FAN %u%%", r.fanPct);
            return true;
        case LIVE_SENSOR_SEG_MEMORY_CLOCK:
            if (!r.memValid) { snprintf(out, size, "MEM --"); return false; }
            snprintf(out, size, shortForm ? "MEM %u" : "MEM %u MHz", r.memMHz);
            return true;
        case LIVE_SENSOR_SEG_UTIL:
            if (!r.utilValid) { snprintf(out, size, "LOAD --"); return false; }
            snprintf(out, size, "LOAD %u%%", r.utilPct);
            return true;
        default:
            return false;
    }
}

// Lay the strip out in at most `maxColumns` display columns.  Tries full forms
// with a two-space separator, then short forms, then a one-space separator,
// then drops whole segments least-important first (load, memory clock, fan,
// power, temperature, voltage); the graphics clock goes last.  Returns false
// (empty strip) when not even one segment fits or the readout is offline.
static inline bool live_sensor_strip_format(const LiveSensorReadout& r, int maxColumns,
                                            LiveSensorStrip* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!r.online || maxColumns <= 0) return false;
    // Display order left to right; drop order is the reverse of importance.
    static const LiveSensorSegmentKind order[LIVE_SENSOR_SEG_COUNT] = {
        LIVE_SENSOR_SEG_GPU_CLOCK, LIVE_SENSOR_SEG_VOLTAGE, LIVE_SENSOR_SEG_TEMPERATURE,
        LIVE_SENSOR_SEG_POWER, LIVE_SENSOR_SEG_FAN, LIVE_SENSOR_SEG_MEMORY_CLOCK,
        LIVE_SENSOR_SEG_UTIL,
    };
    for (int kept = LIVE_SENSOR_SEG_COUNT; kept >= 1; --kept) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            const bool shortForm = attempt >= 1;
            const char* separator = attempt == 2 ? " " : "  ";
            LiveSensorStrip candidate = {};
            candidate.compact = shortForm;
            size_t used = 0;
            int columns = 0;
            bool overflow = false;
            for (int i = 0; i < kept; ++i) {
                char piece[64] = {};
                const bool available =
                    live_sensor_segment_text(r, order[i], shortForm, piece, sizeof(piece));
                const char* sep = i == 0 ? "" : separator;
                const int sepColumns = live_sensor_display_columns(sep);
                const int pieceColumns = live_sensor_display_columns(piece);
                const size_t bytes = strlen(sep) + strlen(piece);
                if (columns + sepColumns + pieceColumns > maxColumns ||
                    used + bytes + 1 > sizeof(candidate.text)) {
                    overflow = true;
                    break;
                }
                memcpy(candidate.text + used, sep, strlen(sep));
                used += strlen(sep);
                columns += sepColumns;
                LiveSensorStripSegment& seg = candidate.segments[candidate.segmentCount++];
                seg.kind = order[i];
                seg.available = available;
                seg.startColumn = columns;
                seg.columns = pieceColumns;
                memcpy(candidate.text + used, piece, strlen(piece));
                used += strlen(piece);
                columns += pieceColumns;
            }
            if (overflow) continue;
            candidate.text[used] = 0;
            candidate.columns = columns;
            *out = candidate;
            return true;
        }
    }
    return false;
}

#endif  // GREEN_CURVE_LIVE_SENSOR_STRIP_H
