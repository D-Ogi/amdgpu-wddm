/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// residual_block_cavlc() of clause 7.3.5.3.2 and the parsing process of clause 9.2.
#pragma once
#include "bitreader.h"
#include <stdint.h>

namespace bc250::h264dec {

// Decodes one block. `nC` is the value of clause 9.2.1, -1 for chroma DC of 4:2:0. `coeffLevel` receives
// maxNumCoeff levels, indexed from startIdx as the syntax does. `totalCoeff` is TotalCoeff(coeff_token).
// Returns false on a code that no table holds, a count above maxNumCoeff, or a read past the end.
bool ReadResidualBlockCavlc(BitReader &r, int nC, unsigned startIdx, unsigned endIdx, unsigned maxNumCoeff,
                            int32_t *coeffLevel, unsigned &totalCoeff);

// The structural self test of the decode direction: every coeff_token, total_zeros and run_before
// code of the shared tables decodes back to its own entry. Returns the number of failures.
unsigned CavlcSelfTest();

} // namespace bc250::h264dec
