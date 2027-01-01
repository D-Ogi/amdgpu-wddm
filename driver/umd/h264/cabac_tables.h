/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The tables of clause 9.3 (CABAC) of ITU-T Rec. H.264. The encoder and the decoder can both use them.
#pragma once
#include <stdint.h>

namespace bc250h264 {

// Tables 9-12 to 9-33: m and n of clause 9.3.1.1. [ctxIdx][0] is for I and SI slices, [ctxIdx][1 + cabac_init_idc]
// for P, SP and B slices; [..][..][0] is m and [..][..][1] is n.
extern const int8_t kCabacInitMN[1024][4][2];

// Table 9-44: rangeTabLPS[pStateIdx][qCodIRangeIdx].
extern const uint8_t kRangeTabLps[64][4];

// Table 9-45: the next pStateIdx after a least or a most probable symbol.
extern const uint8_t kTransIdxLps[64];
extern const uint8_t kTransIdxMps[64];

} // namespace bc250h264
