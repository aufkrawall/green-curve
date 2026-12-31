// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Shortened inputs of the two-GPU campaign that once failed on Windows, one per defect.
// Every campaign replays them first, on both systems.  Bytes past the end count as 0,
// so a change of the decoding makes them test something else: keep the fixed scenarios
// in sim_left_out_scenarios.h, too.
#ifndef GREEN_CURVE_TESTS_WIDE_SIM_CORPUS_H
#define GREEN_CURVE_TESTS_WIDE_SIM_CORPUS_H
#include <stddef.h>
#include <stdint.h>

struct WideCorpusInput {
    const char* name;
    size_t size;
    uint8_t bytes[64];
};

static const WideCorpusInput kWideCorpus[] = {
    {"low points keep the outgoing offset", 30,
     {0,238,0,0,49,105,0,85,0,0,0,0,134,14,0,0,0,0,0,0,0,0,240,14,0,0,0,0,201,204}},
    {"a lost exact write passes", 21,
     {0,0,0,0,0,0,177,0,0,0,0,0,231,135,0,181,0,0,0,43,159}},
    {"offset rewritten under raised points", 18,
     {48,0,0,0,0,0,175,53,0,15,0,0,0,0,67,0,0,103}},
    {"offset after a failed recovery, points", 17,
     {0,0,0,0,0,167,54,0,0,0,0,0,0,165,75,0,69}},
    {"offset after a failed recovery, tail", 23,
     {0,0,0,0,0,0,30,245,0,0,0,0,245,21,233,249,0,0,0,116,196,0,77}},
    {"offset after a failed recovery, other tail", 21,
     {0,0,0,0,0,0,147,0,0,0,0,8,153,0,56,0,0,81,196,0,205}},
    {"own offset misread", 48,
     {0,0,0,50,124,83,0,234,0,0,0,0,0,0,7,85,123,168,151,0,0,0,0,204,74,6,22,0,0,0,0,0,0,231,118,114,0,0,0,243,0,0,0,0,130,0,0,237}},
    {"flat tail without a lock", 26,
     {0,0,0,0,0,0,178,124,0,0,103,0,76,146,0,46,0,0,0,0,0,0,0,0,67,206}},
    {"offset after a failed Reset", 20,
     {0,0,0,112,140,45,58,0,0,0,153,68,92,0,0,234,153,0,0,197}},
    {"an offset that never arrived", 31,
     {208,0,0,0,0,0,195,45,0,223,0,0,0,0,0,0,0,0,0,0,230,195,71,105,0,255,0,188,186,0,14}},
};

#endif
