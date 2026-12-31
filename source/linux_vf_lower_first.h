// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// The driver's own graphics offset adds to every VF point, so raising it lifts
// points that are raised already above both the old and the new settings.  They
// come down first; lowered points stay, they are what holds the curve down.
#ifndef GREEN_CURVE_LINUX_VF_LOWER_FIRST_H
#define GREEN_CURVE_LINUX_VF_LOWER_FIRST_H

// Whether taking the captured offsets back to zero raises the clocks.
static bool linux_snapshot_offset_is_negative(const LinuxHardwareSnapshot& s) {
    return (s.gpuOffsetValid && s.gpuOffsetMHz < 0) ||
        ((s.graphicsPreimage.validMask & GRAPHICS_SCALAR_RECOVERY_P0) && s.graphicsPreimage.p0MHz < 0) ||
        ((s.graphicsPreimage.validMask & GRAPHICS_SCALAR_RECOVERY_GLOBAL) && s.graphicsPreimage.globalMHz < 0);
}

// Takes raised points down to stock; `only` limits it to points that are written
// again afterwards.  False: some may still be raised, so the offset must not go
// up.  `wrote`: the curve was written and belongs into a rollback.
static bool linux_vf_lower_raised_points(LinuxGpuState* g, const bool* only, const char* what, bool* wrote) {
    if (!linux_rollback_refresh_vf(g)) {
        lb_log("%s: the VF curve cannot be read; the GPU offset stays as it is\n", what);
        return false;
    }
    int zeros[VF_NUM_POINTS] = {}, count = 0;
    bool raised[VF_NUM_POINTS] = {};
    for (int ci = 0; ci < VF_NUM_POINTS; ++ci) {
        raised[ci] = g->curve[ci].freq_kHz != 0 && g->freqOffsets[ci] > 0 &&
            (g->vfMask[ci / 8] & (1u << (ci % 8))) != 0 && (!only || only[ci]);
        count += raised[ci] ? 1 : 0;
    }
    if (!count) return true;
    if (wrote) *wrote = true;
    bool ok = false;
    for (int round = 0; !ok && round < 2; ++round) ok = apply_curve_offsets_verified(g, zeros, raised, 25);
    const bool read = linux_rollback_refresh_vf(g);
    lb_log("%s: lowered %d raised VF point(s) before the GPU offset rises: ok=%d read=%d%s\n", what, count,
           ok ? 1 : 0, read ? 1 : 0, ok && read ? "" : "; the offset stays as it is");
    return ok && read;
}

#endif // GREEN_CURVE_LINUX_VF_LOWER_FIRST_H
