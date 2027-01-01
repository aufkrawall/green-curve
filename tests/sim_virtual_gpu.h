// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// One simulated GPU: registers, VF curve, fans, temperature and overdrive watchdog.
#pragma once

#include "sim_gpu_profiles.h"
#include "sim_fault_scheduler.h"
#include "nvapi_client_lock_table.h"
#include "vf_curve_units.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace gc_sim {

struct VirtualFanState {
    unsigned int policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
    unsigned int targetDutyPct = 0;    // driver intended duty when manual
    unsigned int measuredDutyPct = 0;  // physical/reported duty (0 in zero-RPM)
    unsigned int rpm = 0;
    bool vbiosZeroRpmStopped = true;

    // Injectable per-fan hardware / driver faults.
    bool seized = false;              // motor stuck at 0 RPM even under manual duty
    bool writeRefused = false;        // setFanSpeed returns error
    bool autoRefused = false;         // setDefaultFanSpeed / auto policy returns error
    bool policyReadFails = false;     // getFanControlPolicy returns operational error
    bool policyReadUnsupported = false;
    bool policyWriteUnsupported = false;  // the entry point exists, the GPU has no fan policy
    bool targetReadUnsupported = false;
    bool rpmUnsupported = false;
    bool spinUpLagNextRead = false;   // measured reads 0 on first read after manual write
    // Hardware-model fidelity (inferred/synthetic; disabled when rampPctPerSec == 0).
    int physicalDutyMilliPct = 0;     // achieved rotor duty (lags targetDutyPct)
    int fanRampPctPerSec = 0;         // 0 = instantaneous (fast default); e.g. 35 = realistic inertia
};

struct OverdriveExcursion {
    bool occurred = false;
    unsigned int gpuIndex = 0;
    unsigned int livePeakMHz = 0;
    unsigned int ceilingMHz = 0;
    bool pinActive = false;
    char phase[96] = {};
};

struct VirtualGpuDevice {
    SimGpuProfile profile{};
    bool present = true;
    unsigned int handleGeneration = 1;

    // Clock / VF / power / lock registers.
    int rawControlDelta[VF_NUM_POINTS] = {};
    int scalarGpuOffsetP0MHz = 0;
    int scalarGpuOffsetGlobalMHz = 0;
    int scalarMemOffsetP0EffMHz = 0;
    int scalarMemOffsetGlobalEffMHz = 0;
    unsigned int powerLimitMw = 250000;
    bool pinActive = false;
    unsigned int pinMinMHz = 0;
    unsigned int pinMaxMHz = 0;
    bool voltageLockActive = false;
    unsigned int voltageLockUv = 0;
    int xbarOffsetKhz = 0;
    int xbarMsvddOffsetUv = 0;
    int sysClkOffsetKhz = 0;
    int videoClkOffsetKhz = 0;

    // Fan and thermal physics state (integer milli-degC for determinism).
    VirtualFanState fans[MAX_GPU_FANS] = {};
    int ambientTempMilliC = 25000;
    int gpuTempMilliC = 38000;
    // Nonzero: the test sets the temperature instead of the thermal model.
    int holdTemperatureMilliC = 0;
    int loadWatts = 18;
    unsigned int utilizationGpuPct = 4;
    unsigned int utilizationMemPct = 6;
    int manualBoostShiftKHz = 0; // explicit extra boost offset for deterministic tests

    // Injectable driver quirks and transient faults.
    bool memoryWipesVfTable = false;
    bool memoryMovesTopology = false;
    bool onePointPerBatchWrite = false;
    bool ignoreBatchWrites = false;
    bool ignoreVfMask[VF_NUM_POINTS] = {};
    // Keeps curve offsets in steps of this size, and none above the highest one (0: as written).
    int vfOffsetStepKHz = 0;
    int vfOffsetHighestKHz = 0;
    // Points the driver lists as not editable; it ignores writes to them.
    bool notEditable[VF_NUM_POINTS] = {};
    bool tempReadFails = false;
    bool clockOffsetReadFails = false;
    bool clockOffsetWriteFails = false;
    bool memOffsetWriteFails = false;
    bool powerReadFails = false;
    bool powerWriteFails = false;
    bool lockWriteRefused = false;
    bool lockResetRefused = false;
    bool vfStatusFails = false;
    // The status read succeeds but only the first points are filled in (-1: all are).
    int vfStatusFilledPoints = -1;
    bool vfControlFails = false;
    bool vfSetFails = false;
    bool gpuLost = false;
    bool nvapiHandleInvalidated = false;
    int topologyVoltShiftUv = 0;

    // Hardware-model fidelity parameters (explicit provenance):
    //   * sensorLagTauMs: inferred (thermal diode + EC filtering)
    //   * sensorQuantStepC: documented (integer degC NVML reporting)
    //   * sensorFrozen / sensorFrozenTempC: synthetic fault (stale plausible telemetry)
    //   * tjMaxMilliC / hwThrottled: documented protective thermal throttling
    //   * delayedWrite*: synthetic driver-apply latency
    int sensorLagTauMs = 0;
    int reportedTempMilliC = 38000;
    int sensorQuantStepC = 1;
    bool sensorFrozen = false;
    int sensorFrozenTempC = 45;
    int tjMaxMilliC = 93000;
    bool hwThrottled = false;
    int lastReadTempC = 38;
    int writeDelayMs = 0;  // a graphics offset is accepted now and takes effect this much later
    bool delayedWritePending = false;
    unsigned long long delayedWriteApplyAtMs = 0;
    int delayedWriteScalarGpuMHz = 0;

    // Stability / overdrive monitoring across active transitions.
    bool monitorOverdrive = false;
    unsigned int safeTransitionCeilingMHz = 0;
    OverdriveExcursion firstExcursion{};
    OverdriveExcursion maxExcursion{};
    OverdriveExcursion excursions[8]{};
    int overdriveExcursionCount = 0;

    void reset_overdrive() {
        firstExcursion = OverdriveExcursion{};
        maxExcursion = OverdriveExcursion{};
        std::memset(excursions, 0, sizeof(excursions));
        overdriveExcursionCount = 0;
        std::memset(pointPeakKHz, 0, sizeof(pointPeakKHz));
    }

    // Return true and clear excursions ONLY when every recorded excursion fits
    // within `boundMHz` and no excursion overflowed the 8-slot capture buffer.
    bool clear_excursions_if_all_bounded(unsigned int boundMHz) {
        if (overdriveExcursionCount <= 0) return false;
        if (overdriveExcursionCount > 8) return false;
        if (maxExcursion.occurred && maxExcursion.livePeakMHz > boundMHz) return false;
        for (int i = 0; i < overdriveExcursionCount; ++i) {
            if (excursions[i].livePeakMHz > boundMHz) return false;
        }
        reset_overdrive();
        return true;
    }

    // Telemetry & mutation counters for isolation / runaway assertions.
    int peakTempMilliC = 38000;
    unsigned long long timeAbove85CMs = 0;
    unsigned long long timeAbove92CMs = 0;
    // Observation-window stats consumed by the upgraded thermal oracle so
    // transient excursions that cool before verification cannot escape.
    int windowPeakTempMilliC = 38000;
    unsigned long long windowAbove85CMs = 0;
    unsigned long long windowAbove92CMs = 0;
    unsigned long long windowElapsedMs = 0;
    // Excursion-time cooling snapshots so post-recovery fan state cannot erase
    // evidence of an unsafe thermal period (Finding N).
    bool windowExcursionUnderCooling = false;
    bool windowExcursionAllFansHealthy = false;
    bool windowExcursionAllFansSeized = false;
    int windowExcursionMinHealthyPct = 100;
    int excursionTempThresholdC = 86;
    int excursionSafeDutyPct = 85;
    int totalHardwareWrites = 0;
    int vfWriteCount = 0;
    int scalarGpuWriteCount = 0;
    int scalarMemWriteCount = 0;
    int powerWriteCount = 0;
    int lockWriteCount = 0;
    int fanWriteCount = 0;
    int xbarWriteCount = 0;

    void reset_thermal_window() {
        windowPeakTempMilliC = gpuTempMilliC;
        windowAbove85CMs = 0;
        windowAbove92CMs = 0;
        windowElapsedMs = 0;
        windowExcursionUnderCooling = false;
        windowExcursionAllFansHealthy = false;
        windowExcursionAllFansSeized = false;
        windowExcursionMinHealthyPct = 100;
    }

    void init(const SimGpuProfile& prof, int initialTempC = 38, int ambientC = 25) {
        *this = VirtualGpuDevice{};
        profile = prof;
        powerLimitMw = prof.powerDefaultMw;
        ambientTempMilliC = ambientC * 1000;
        gpuTempMilliC = initialTempC * 1000;
        reportedTempMilliC = gpuTempMilliC;
        lastReadTempC = initialTempC;
        peakTempMilliC = gpuTempMilliC;
        windowPeakTempMilliC = gpuTempMilliC;
        for (unsigned int i = 0; i < MAX_GPU_FANS; ++i) {
            fans[i] = VirtualFanState{};
            fans[i].policyReadUnsupported = fans[i].policyWriteUnsupported = !prof.supportsFanPolicyApi;
            fans[i].targetReadUnsupported = !prof.supportsFanTargetApi;
            fans[i].rpmUnsupported = !prof.supportsFanRpmApi;
        }
        update_fan_kinematics();
    }

    // Clocks, curve, offsets, limits and power; the fans stay as they are.
    void reset_clocks_to_stock() {
        delayedWritePending = false;  // nothing is left of a write that had not landed
        std::memset(rawControlDelta, 0, sizeof(rawControlDelta));
        scalarGpuOffsetP0MHz = 0;
        scalarGpuOffsetGlobalMHz = 0;
        scalarMemOffsetP0EffMHz = 0;
        scalarMemOffsetGlobalEffMHz = 0;
        powerLimitMw = profile.powerDefaultMw;
        pinActive = false;
        pinMinMHz = 0;
        pinMaxMHz = 0;
        voltageLockActive = false;
        voltageLockUv = 0;
        xbarOffsetKhz = 0;
        xbarMsvddOffsetUv = 0;
        sysClkOffsetKhz = 0;
        videoClkOffsetKhz = 0;
    }

    void reset_hardware_to_stock(int newTempC = -1) {
        reset_clocks_to_stock();
        for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
            fans[i].policy = NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW;
            fans[i].targetDutyPct = 0;
        }
        if (newTempC >= 0) gpuTempMilliC = newTempC * 1000;
        update_fan_kinematics();
    }

    void set_workload(int watts, unsigned int gpuUtilPct, unsigned int memUtilPct = 25) {
        loadWatts = watts < 5 ? 5 : watts;
        utilizationGpuPct = gpuUtilPct > 100 ? 100 : gpuUtilPct;
        utilizationMemPct = memUtilPct > 100 ? 100 : memUtilPct;
    }

    int effective_temp_c() const { return (gpuTempMilliC + 500) / 1000; }

    int reported_sensor_temp_c() const {
        if (sensorFrozen) return sensorFrozenTempC;
        const int baseC = sensorLagTauMs > 0
            ? (reportedTempMilliC + 500) / 1000
            : effective_temp_c();
        const int step = sensorQuantStepC > 1 ? sensorQuantStepC : 1;
        return (baseC / step) * step;
    }

    int healthy_fan_count() const {
        int healthy = 0;
        for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
            if (!fans[i].seized && !fans[i].writeRefused) ++healthy;
        }
        return healthy;
    }

    int compute_thermal_boost_shift_khz() const {
        if (profile.boostKHzPerDegC == 0) return manualBoostShiftKHz;
        const int deltaMilliC = profile.referenceTempMilliC - gpuTempMilliC;
        long long shift = ((long long)deltaMilliC * (long long)profile.boostKHzPerDegC) / 1000LL;
        if (shift > profile.maxColdBoostKHz) shift = profile.maxColdBoostKHz;
        if (shift < profile.maxHotDropKHz) shift = profile.maxHotDropKHz;
        return (int)shift + manualBoostShiftKHz;
    }

    int active_scalar_gpu_offset_mhz() const {
        return profile.modernClockOffsetsApi ? scalarGpuOffsetP0MHz : scalarGpuOffsetGlobalMHz;
    }

    void evaluate_live_curve(VFCurvePoint* outCurve, int* outOffsetsKHz,
                             gc_i64* outOffsetsHz = nullptr) const {
        std::memset(outCurve, 0, sizeof(VFCurvePoint) * VF_NUM_POINTS);
        if (outOffsetsKHz) std::memset(outOffsetsKHz, 0, sizeof(int) * VF_NUM_POINTS);
        if (outOffsetsHz) std::memset(outOffsetsHz, 0, sizeof(gc_i64) * VF_NUM_POINTS);
        const int boostKHz = compute_thermal_boost_shift_khz();
        const int scalarKHz = active_scalar_gpu_offset_mhz() * 1000;
        unsigned int runningFloorKHz = 0;
        for (int i = 0; i < profile.pointCount && i < VF_NUM_POINTS; ++i) {
            const int rawOffKHz = vf_graphics_offset_khz(profile.backend, rawControlDelta[i]);
            gc_i64 rawOffHz = 0;
            (void)vf_graphics_offset_hz(profile.backend, rawControlDelta[i], &rawOffHz);
            int physicalOffKHz = rawOffKHz;
            if (profile.driverFlattenTailCapKHz < 0 &&
                physicalOffKHz < profile.driverFlattenTailCapKHz) {
                physicalOffKHz = profile.driverFlattenTailCapKHz;
            }
            const unsigned int voltUv = profile.baseVoltUv[i] +
                (unsigned int)(topologyVoltShiftUv >= 0 ? topologyVoltShiftUv : 0);
            const int ptBoost = voltUv >= profile.boostShiftMinVoltUv ? boostKHz : 0;
            // Another clock domain behind the graphics curve: it reads its own clock and
            // takes no part in offsets or in the rising order.
            if (profile.graphicsPoints > 0 && i >= profile.graphicsPoints) {
                outCurve[i].freq_kHz = profile.stockBaseKHz[i];
                outCurve[i].volt_uV = voltUv;
                continue;
            }
            long long effKHz = (long long)profile.stockBaseKHz[i] + ptBoost +
                (long long)scalarKHz + physicalOffKHz;
            if (effKHz < 135000LL) effKHz = 135000LL;
            if (profile.boostBinStepKHz > 0) {
                const long long step = (long long)profile.boostBinStepKHz;
                effKHz = ((effKHz + step / 2) / step) * step;
            }
            unsigned int liveKHz = (unsigned int)effKHz;
            if (liveKHz < runningFloorKHz) liveKHz = runningFloorKHz;
            runningFloorKHz = liveKHz;
            outCurve[i].freq_kHz = liveKHz;
            outCurve[i].volt_uV = voltUv;
            if (outOffsetsKHz) outOffsetsKHz[i] = rawOffKHz;
            if (outOffsetsHz) outOffsetsHz[i] = rawOffHz;
        }
    }

    // The highest point of the graphics curve.
    int top_point() const {
        const int count = profile.graphicsPoints > 0 ? profile.graphicsPoints : profile.pointCount;
        return count > VF_NUM_POINTS ? VF_NUM_POINTS - 1 : count > 0 ? count - 1 : 0;
    }

    bool on_curve(int ci) const { return ci >= 0 && ci <= top_point() && profile.stockBaseKHz[ci] != 0; }

    unsigned int current_live_operating_clock_mhz() const {
        VFCurvePoint live[VF_NUM_POINTS]{};
        evaluate_live_curve(live, nullptr, nullptr);
        if (profile.pointCount <= 0) return 0;
        unsigned int peakKHz = live[top_point()].freq_kHz;
        if (utilizationGpuPct < 15 && profile.pointCount > 4) {
            peakKHz = live[2].freq_kHz;
        }
        unsigned int mhz = peakKHz / 1000u;
        if (pinActive && pinMaxMHz > 0 && mhz > pinMaxMHz) mhz = pinMaxMHz;
        if (pinActive && pinMinMHz > 0 && mhz < pinMinMHz) mhz = pinMinMHz;
        return mhz;
    }

    // What each voltage point could run at after a write, a clock limit
    // included.  Also on GPUs that have no clock limit to protect them.
    void capped_curve_khz(unsigned int out[VF_NUM_POINTS]) const {
        VFCurvePoint live[VF_NUM_POINTS]{};
        evaluate_live_curve(live, nullptr, nullptr);
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            out[ci] = live[ci].freq_kHz;
            if (pinActive && pinMaxMHz > 0 && out[ci] > pinMaxMHz * 1000u) out[ci] = pinMaxMHz * 1000u;
        }
    }
    unsigned int pointPeakKHz[VF_NUM_POINTS] = {};
    char pointPeakPhase[VF_NUM_POINTS][32] = {};
    void note_point_peaks(const char* phase) {
        unsigned int now[VF_NUM_POINTS] = {};
        capped_curve_khz(now);
        for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
            if (now[ci] <= pointPeakKHz[ci]) continue;
            pointPeakKHz[ci] = now[ci];
            std::snprintf(pointPeakPhase[ci], sizeof(pointPeakPhase[ci]), "%s", phase ? phase : "write");
        }
    }

    void check_overdrive(unsigned int gpuIdx, const char* phase) {
        if (monitorOverdrive && loadWatts >= 100) note_point_peaks(phase);
        if (!monitorOverdrive || !profile.supportsHardPin || loadWatts < 100 ||
            safeTransitionCeilingMHz == 0) {
            return;
        }
        VFCurvePoint live[VF_NUM_POINTS]{};
        evaluate_live_curve(live, nullptr, nullptr);
        unsigned int uncappedPeakMHz = profile.pointCount > 0
            ? live[top_point()].freq_kHz / 1000u : 0u;
        unsigned int effectivePeakMHz = uncappedPeakMHz;
        if (pinActive && pinMaxMHz > 0 && effectivePeakMHz > pinMaxMHz) {
            effectivePeakMHz = pinMaxMHz;
        }
        // Allow 30 MHz (2 Boost bins) headroom for discrete bin quantization.
        if (effectivePeakMHz > safeTransitionCeilingMHz + 30u) {
            OverdriveExcursion rec{};
            rec.occurred = true;
            rec.gpuIndex = gpuIdx;
            rec.livePeakMHz = effectivePeakMHz;
            rec.ceilingMHz = safeTransitionCeilingMHz;
            rec.pinActive = pinActive;
            std::snprintf(rec.phase, sizeof(rec.phase), "%s", phase ? phase : "write");
            if (overdriveExcursionCount < 8) {
                excursions[overdriveExcursionCount] = rec;
            }
            ++overdriveExcursionCount;
            if (!firstExcursion.occurred) firstExcursion = rec;
            if (!maxExcursion.occurred || rec.livePeakMHz >= maxExcursion.livePeakMHz) {
                maxExcursion = rec;
            }
        }
    }

    unsigned int vbios_auto_duty_pct(int tempC, bool& zeroRpmStopped) const {
        if (profile.supportsZeroRpm) {
            if (zeroRpmStopped) {
                if (tempC < profile.vbiosZeroRpmStartC) return 0;
                zeroRpmStopped = false;
            } else if (tempC <= profile.vbiosZeroRpmStopC) {
                zeroRpmStopped = true;
                return 0;
            }
        } else {
            zeroRpmStopped = false;
        }
        if (tempC <= 45) return profile.fanMinPct;
        if (tempC >= 82) return profile.fanMaxPct;
        const int spanT = 82 - 45;
        const int spanD = (int)profile.fanMaxPct - (int)profile.fanMinPct;
        int duty = (int)profile.fanMinPct + ((tempC - 45) * spanD) / spanT;
        if (duty < (int)profile.fanMinPct) duty = (int)profile.fanMinPct;
        if (duty > (int)profile.fanMaxPct) duty = (int)profile.fanMaxPct;
        return (unsigned int)duty;
    }

    void update_fan_kinematics(unsigned long long stepMs = 0) {
        const int tempC = effective_temp_c();
        for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
            VirtualFanState& f = fans[i];
            unsigned int cmdDuty = 0;
            if (f.policy == NVML_FAN_POLICY_MANUAL) {
                f.vbiosZeroRpmStopped = false;
                cmdDuty = f.targetDutyPct;
            } else {
                cmdDuty = vbios_auto_duty_pct(tempC, f.vbiosZeroRpmStopped);
            }
            const int targetMilli = (int)cmdDuty * 1000;
            if (f.fanRampPctPerSec > 0 && stepMs > 0) {
                const int maxStepMilli = (int)(((long long)f.fanRampPctPerSec * 1000LL *
                                                (long long)stepMs) / 1000LL);
                if (f.physicalDutyMilliPct < targetMilli) {
                    f.physicalDutyMilliPct += maxStepMilli;
                    if (f.physicalDutyMilliPct > targetMilli) f.physicalDutyMilliPct = targetMilli;
                } else if (f.physicalDutyMilliPct > targetMilli) {
                    f.physicalDutyMilliPct -= maxStepMilli;
                    if (f.physicalDutyMilliPct < targetMilli) f.physicalDutyMilliPct = targetMilli;
                }
            } else if (f.fanRampPctPerSec == 0) {
                f.physicalDutyMilliPct = targetMilli;
            }
            const unsigned int achievedDuty = (unsigned int)((f.physicalDutyMilliPct + 500) / 1000);
            if (f.seized) {
                // Real hardware quirk (confirmed): NVML measured duty may still
                // echo the intended PWM while tach RPM is 0.
                f.measuredDutyPct = cmdDuty;
                f.rpm = 0;
            } else if (f.spinUpLagNextRead) {
                f.measuredDutyPct = 0;
                f.rpm = 0;
            } else {
                f.measuredDutyPct = achievedDuty;
                f.rpm = achievedDuty == 0 ? 0u : (500u + achievedDuty * 25u);
            }
        }
    }

    void step_thermal(unsigned long long dtMs) {
        if (!present || dtMs == 0) return;
        unsigned long long remaining = dtMs;
        while (remaining > 0) {
            const unsigned long long stepMs = remaining > 500ull ? 500ull : remaining;
            remaining -= stepMs;
            update_fan_kinematics(stepMs);
            if (holdTemperatureMilliC) {
                gpuTempMilliC = reportedTempMilliC = holdTemperatureMilliC;
                note_temperature(stepMs);
                continue;
            }

            // Compute effective spinning fan duty fraction [0..1000] (milli-fraction).
            long long activeCoolingFrac = 0;
            if (profile.fanCount > 0) {
                long long sumSpinning = 0;
                for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
                    const VirtualFanState& f = fans[i];
                    if (f.seized) continue;
                    unsigned int effectiveDuty = f.fanRampPctPerSec > 0
                        ? (unsigned int)((f.physicalDutyMilliPct + 500) / 1000)
                        : (f.policy == NVML_FAN_POLICY_MANUAL ? f.targetDutyPct : f.measuredDutyPct);
                    sumSpinning += (long long)effectiveDuty * 10LL; // 0..1000
                }
                activeCoolingFrac = sumSpinning / (long long)profile.fanCount;
            } else {
                // Fanless laptop EC tracks load & temp automatically.
                activeCoolingFrac = 750;
            }

            // Thermal conductance (mW per C above ambient).
            const long long conductanceMwPerC =
                (long long)profile.passiveCoolingMwPerC +
                ((long long)profile.maxActiveCoolingMwPerC * activeCoolingFrac) / 1000LL;
            const long long deltaMilliC = (long long)gpuTempMilliC - (long long)ambientTempMilliC;
            const long long coolingMw = (deltaMilliC * conductanceMwPerC) / 1000LL;
            // Apply power limit cap to effective heat input.
            long long effectiveWatts = loadWatts;
            const long long capWatts = (long long)(powerLimitMw / 1000u);
            if (capWatts > 0 && effectiveWatts > capWatts) effectiveWatts = capWatts;
            // Documented NVIDIA hardware thermal throttling engages near TjMax.
            if (tjMaxMilliC > 0 && gpuTempMilliC >= tjMaxMilliC) {
                hwThrottled = true;
                effectiveWatts = (effectiveWatts * 75LL) / 100LL;
            } else if (tjMaxMilliC > 0 && gpuTempMilliC <= tjMaxMilliC - 3000) {
                hwThrottled = false;
            }
            const long long netMw = effectiveWatts * 1000LL - coolingMw;
            // dT (milli-C) = (netMw * stepMs) / thermalMassMjPerC.
            const long long mass = profile.thermalMassMjPerC > 1000 ? profile.thermalMassMjPerC : 100000;
            const long long dMilliC = (netMw * (long long)stepMs) / mass;
            gpuTempMilliC += (int)dMilliC;
            if (gpuTempMilliC < ambientTempMilliC) gpuTempMilliC = ambientTempMilliC;
            if (gpuTempMilliC > 115000) gpuTempMilliC = 115000;
            if (sensorLagTauMs > 0) {
                const long long diff = (long long)gpuTempMilliC - (long long)reportedTempMilliC;
                reportedTempMilliC += (int)((diff * (long long)stepMs) /
                                            ((long long)sensorLagTauMs + (long long)stepMs));
            } else {
                reportedTempMilliC = gpuTempMilliC;
            }
            note_temperature(stepMs);
        }
        update_fan_kinematics(0);
    }

    // What the thermal oracles judge, for a held temperature as well.
    void note_temperature(unsigned long long stepMs) {
        if (gpuTempMilliC > peakTempMilliC) peakTempMilliC = gpuTempMilliC;
        if (gpuTempMilliC > windowPeakTempMilliC) windowPeakTempMilliC = gpuTempMilliC;
        windowElapsedMs += stepMs;
        if (gpuTempMilliC >= 85000) {
            timeAbove85CMs += stepMs;
            windowAbove85CMs += stepMs;
            if (profile.fanCount > 0 && !profile.fanCountRefused) {
                int h = 0, seized = 0, under = 0, minPct = 100;
                const int safeDuty = (profile.fanMaxPct > 0 && (int)profile.fanMaxPct < excursionSafeDutyPct)
                    ? (int)profile.fanMaxPct : excursionSafeDutyPct;
                for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
                    const VirtualFanState& f = fans[i];
                    if (f.seized) { ++seized; continue; }
                    const bool isAuto = (f.policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW);
                    const int pct = isAuto ? 100 : (int)f.targetDutyPct;
                    if (f.writeRefused && !isAuto && pct < safeDuty) {
                        ++under;
                        if (pct < minPct) minPct = pct;
                        continue;
                    }
                    ++h;
                    if (!isAuto && pct < safeDuty) {
                        ++under;
                        if (pct < minPct) minPct = pct;
                    }
                }
                if (gpuTempMilliC > excursionTempThresholdC * 1000) {
                    if (under > 0) {
                        windowExcursionUnderCooling = true;
                        if (minPct < windowExcursionMinHealthyPct)
                            windowExcursionMinHealthyPct = minPct;
                    }
                    if (seized == 0) windowExcursionAllFansHealthy = true;
                    if (seized >= (int)profile.fanCount) windowExcursionAllFansSeized = true;
                }
                (void)h;
            }
        }
        if (gpuTempMilliC >= 92000) {
            timeAbove92CMs += stepMs;
            windowAbove92CMs += stepMs;
        }
    }

    bool all_fans_auto_or_emergency() const {
        if (profile.fanCount == 0 || profile.fanCountRefused) return true;
        for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
            if (fans[i].policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) continue;
            if (fans[i].policy == NVML_FAN_POLICY_MANUAL &&
                fans[i].targetDutyPct >= profile.fanMaxPct) continue;
            return false;
        }
        return true;
    }

    bool all_fans_auto() const {
        if (profile.fanCount == 0 || profile.fanCountRefused) return true;
        for (unsigned int i = 0; i < profile.fanCount && i < MAX_GPU_FANS; ++i) {
            if (fans[i].policy != NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) return false;
        }
        return true;
    }
};

}  // namespace gc_sim
