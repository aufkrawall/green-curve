// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Driver-boundary VF writes, included after the atomic reader. Executed with
// fake driver dependencies in tests/linux_vf_write_tests.cpp.

#ifndef GREEN_CURVE_LINUX_BACKEND_VF_WRITE_H
#define GREEN_CURVE_LINUX_BACKEND_VF_WRITE_H
#include "vf_control_write_policy.h"

// Write verification needs a fresh CONTROL table before the full status read
// performed at transaction completion.
static bool nvapi_read_offsets(LinuxGpuState* g) {
    g->vfOffsetsHzValid = false;
    LinuxVfReadCandidate candidate = {};
    if (!nvapi_read_offsets_candidate(g, &candidate)) return false;
    memcpy(g->freqOffsets, candidate.offsets, sizeof(g->freqOffsets));
    memcpy(g->freqOffsetsHz, candidate.offsetsHz, sizeof(g->freqOffsetsHz));
    g->vfOffsetsHzValid = candidate.offsetsHzValid;
    return true;
}

// ports get_curve_offset_range_khz() / clamp_freq_delta_khz()
static void curve_offset_range_khz(LinuxGpuState* g, int* minKHz, int* maxKHz) {
    VfOffsetRange r = vf_offset_range_fallback();
    if (g->curveOffsetRangeKnown && g->curveOffsetMinKHz <= g->curveOffsetMaxKHz) {
        r = vf_offset_range_for_vf_points(
            vf_offset_range_from_probe(true, g->curveOffsetMinKHz, g->curveOffsetMaxKHz));
    } else if (g->gpuOffsetMinMHz <= g->gpuOffsetMaxMHz && (g->gpuOffsetMinMHz || g->gpuOffsetMaxMHz)) {
        r = vf_offset_range_for_vf_points(
            vf_offset_range_from_probe(true, g->gpuOffsetMinMHz * 1000, g->gpuOffsetMaxMHz * 1000));
    }
    if (minKHz) *minKHz = r.minKHz;
    if (maxKHz) *maxKHz = r.maxKHz;
}

// ports apply_curve_offsets_verified(): batch per-point writes with readback
// verification.  The set-control mask carries multiple bits per pass on Windows;
// on a driver that rejects multi-bit masks the verify loop converges via
// repeated single-changed-point passes.
static bool apply_curve_offsets_verified(LinuxGpuState* g, const int* targetOffsets,
    const bool* pointMask, int maxBatchPasses, const gc_i64* exactHz = nullptr,
    const bool* exactMask = nullptr, VfControlWritePolicy policy = VF_WRITE_EXISTING_STRATEGY) {
    const VfBackendSpec* b = g->backend;
    if (!vf_control_write_policy_valid(policy) || !b || !b->writeSupported || !targetOffsets || !pointMask) return false;
    if (policy == VF_WRITE_SINGLE_BATCH) maxBatchPasses = 1;

    bool desiredMask[VF_NUM_POINTS] = {};
    int desiredOffsets[VF_NUM_POINTS] = {};
    int desiredRaw[VF_NUM_POINTS] = {};
    gc_i64 desiredHz[VF_NUM_POINTS] = {};
    bool pendingMask[VF_NUM_POINTS] = {};
    bool driverRefused[VF_NUM_POINTS] = {};
    int desiredCount = 0;
    int rangeMinKHz = 0, rangeMaxKHz = 0;
    curve_offset_range_khz(g, &rangeMinKHz, &rangeMaxKHz);
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (!pointMask[i]) continue;
        const bool precise = exactMask && exactMask[i];
        if (g->curve[i].freq_kHz == 0 || !(g->vfMask[i / 8] & (1u << (i % 8)))) {
            if (precise || policy == VF_WRITE_SINGLE_BATCH) {
                lb_log("curve: requested exact point is unavailable; ci=%d\n", i); return false;
            }
            lb_log("curve: point %d not in vfMask, skipping\n", i);
            continue;
        }
        // The shared planner already proved this target representable
        // before any setter ran; silently clamping an out-of-range value
        // here would hide a mismatch between that proof and the write
        // surface's own range instead of surfacing it (contract 12).
        if (precise && !exactHz) return false;
        desiredHz[i] = precise ? exactHz[i] : (gc_i64)targetOffsets[i] * 1000;
        if (desiredHz[i] < (gc_i64)rangeMinKHz * 1000 ||
            desiredHz[i] > (gc_i64)rangeMaxKHz * 1000) {
            lb_log("curve: point %d target %lld Hz outside range [%lld, %lld] Hz; refusing\n",
                   i, desiredHz[i], (gc_i64)rangeMinKHz * 1000, (gc_i64)rangeMaxKHz * 1000);
            return false;
        }
        if (!vf_graphics_offset_driver_units_hz(b, desiredHz[i], &desiredRaw[i])) {
            lb_log("curve: point %d target %lld Hz is not representable on this surface\n",
                i, desiredHz[i]);
            return false;
        }
        desiredMask[i] = pendingMask[i] = true;
        desiredOffsets[i] = targetOffsets[i];
        desiredCount++;
    }
    if (desiredCount == 0) return true;
    if (maxBatchPasses < 1) maxBatchPasses = 1;

    auto setFunc = (nvapi_buf_t)g->nvapiQi(b->setControlId);
    if (!setFunc) return false;
    if (b->controlBufferSize > LB_CONTROL_BUF_SIZE) return false;

    unsigned char* baseControl = (unsigned char*)calloc(1, LB_CONTROL_BUF_SIZE);
    unsigned char* batchBuf = (unsigned char*)calloc(1, LB_CONTROL_BUF_SIZE);
    bool ok = false;
    if (baseControl && batchBuf && nvapi_read_control_table(g, baseControl, LB_CONTROL_BUF_SIZE)) {
        bool landedEver = false;
        for (int pass = 0; pass < maxBatchPasses; pass++) {
            memcpy(batchBuf, baseControl, b->controlBufferSize);
            unsigned char writeMask[32] = {};
            bool anyPendingWrite = false;
            int pointsInPass = 0;
            int minPassOffsetKHz = 0, maxPassOffsetKHz = 0;
            for (int i = 0; i < VF_NUM_POINTS; i++) {
                if (!pendingMask[i]) continue;
                int cur = 0;
                unsigned int off = b->controlEntryBaseOffset + (unsigned int)i * b->controlEntryStride + b->controlEntryDeltaOffset;
                if (off + sizeof(cur) > b->controlBufferSize) {
                    lb_log("curve: point %d control offset %u exceeds buffer size %u\n",
                           i, off, b->controlBufferSize);
                    free(baseControl);
                    free(batchBuf);
                    return false;
                }
                memcpy(&cur, batchBuf + off, sizeof(cur));
                const bool precise = exactMask && exactMask[i];
                if (precise ? cur == desiredRaw[i] : vf_graphics_offset_khz(b, cur) == desiredOffsets[i]) {
                    pendingMask[i] = false;
                    continue;
                }
                int rawDelta = desiredRaw[i];
                if (!precise && !vf_graphics_offset_driver_units(b, desiredOffsets[i], &rawDelta)) {
                    lb_log("curve: point %d offset %d kHz exceeds driver unit range\n",
                           i, desiredOffsets[i]);
                    free(baseControl);
                    free(batchBuf);
                    return false;
                }
                memcpy(batchBuf + off, &rawDelta, sizeof(rawDelta));
                writeMask[i / 8] |= (unsigned char)(1u << (i % 8));
                const int passOffKHz = precise ? (int)(desiredHz[i] / 1000) : desiredOffsets[i];
                if (pointsInPass == 0) {
                    minPassOffsetKHz = maxPassOffsetKHz = passOffKHz;
                } else {
                    if (passOffKHz < minPassOffsetKHz) minPassOffsetKHz = passOffKHz;
                    if (passOffKHz > maxPassOffsetKHz) maxPassOffsetKHz = passOffKHz;
                }
                anyPendingWrite = true;
                pointsInPass++;
            }
            if (!anyPendingWrite) { ok = true; break; }
            memcpy(batchBuf + b->controlMaskOffset, writeMask, sizeof(writeMask));
            int setRet = setFunc(g->gpuHandle, batchBuf);
            lb_log("curve batch pass %d: points=%d offsetRange=%d..%dkHz ret=%d\n",
                   pass + 1, pointsInPass, minPassOffsetKHz, maxPassOffsetKHz, setRet);
            if (setRet != 0) break;

            bool readOk = false;
            for (int t = 0; t < 6; t++) {
                if (t > 0) pl_sleep_ms(10);
                if (nvapi_read_offsets(g)) { readOk = true; break; }
            }
            if (!readOk) break;

            bool anyPending = false;
            int exactPending = 0, firstExactPending = -1;
            bool converged[VF_NUM_POINTS] = {}, benignZero[VF_NUM_POINTS] = {};
            for (int i = 0; i < VF_NUM_POINTS; i++) {
                if (!desiredMask[i]) continue;
                const bool precise = exactMask && exactMask[i];
                converged[i] = precise ? g->vfOffsetsHzValid && g->freqOffsetsHz[i] == desiredHz[i]
                                       : g->freqOffsets[i] == desiredOffsets[i];
                benignZero[i] = !converged[i] && !precise &&
                    vf_offset_zero_readback_is_benign(desiredOffsets[i],
                        g->freqOffsets[i], g->curve[i].freq_kHz, VF_PLACEHOLDER_MAX_FREQ_MHz * 1000u);
            }
            const bool refusalProven = vf_zero_readbacks_prove_refusal(pendingMask, converged, benignZero,
                VF_NUM_POINTS, pass > 0 || maxBatchPasses == 1, &landedEver);
            if (!landedEver && !refusalProven)
                lb_log("curve batch pass %d: no written point moved; the driver dropped the write, repeating it\n",
                       pass + 1);
            for (int i = 0; i < VF_NUM_POINTS; i++) {
                if (!desiredMask[i]) continue;
                const bool precise = exactMask && exactMask[i];
                pendingMask[i] = !converged[i];
                // Same rule as the Windows writer (main_runtime_gpu.cpp): an
                // idle placeholder entry below the operating range that the
                // driver pins at offset 0 can never converge.  Without this the
                // loop spent every remaining pass (~1 s each) rewriting it and
                // then failed -- and rolled back -- a curve that had landed.
                if (benignZero[i] && refusalProven) {
                    if (!driverRefused[i]) {
                        driverRefused[i] = true;
                        lb_log("curve offset: driver refuses point %d (wrote %dkHz, readback pinned at 0, liveFreq=%ukHz); accepting as non-offsettable placeholder\n",
                               i, desiredOffsets[i], g->curve[i].freq_kHz);
                    }
                    pendingMask[i] = false;
                }
                if (pendingMask[i]) {
                    anyPending = true;
                    if (precise) {
                        if (!exactPending) firstExactPending = i;
                        ++exactPending;
                    } else lb_log("curve batch pass %d unconverged: ci=%d wroteOffset=%dkHz readbackOffset=%dkHz\n",
                           pass + 1, i, desiredOffsets[i], g->freqOffsets[i]);
                }
            }
            if (exactPending) lb_log("curve exact verification: pass=%d pending=%d firstCi=%d targetHz=%lld readbackHz=%lld valid=%d\n",
                pass + 1, exactPending, firstExactPending, desiredHz[firstExactPending],
                g->freqOffsetsHz[firstExactPending], g->vfOffsetsHzValid ? 1 : 0);
            if (!anyPending) { ok = true; break; }
            // Keep driver units in the raw preimage, including sub-kHz values.
            if (!nvapi_read_control_table(g, baseControl, LB_CONTROL_BUF_SIZE)) break;
        }
    }
    free(baseControl);
    free(batchBuf);
    if (!ok && policy == VF_WRITE_SINGLE_BATCH) lb_log("curve: single-batch policy prevents further writes\n");
    return ok;
}

#endif // GREEN_CURVE_LINUX_BACKEND_VF_WRITE_H
