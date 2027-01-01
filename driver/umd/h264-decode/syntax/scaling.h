/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The scaling matrices of the High profiles: the scaling_list() syntax of the SPS and the PPS (clause 7.3.2.1.1.1),
// the fall-back rules of Table 7-2 (clauses 7.4.2.1.1 and 7.4.2.2), the default lists of Tables 7-3 and 7-4, and the
// tables of the 8x8 scaling process (clauses 8.5.7 and 8.5.9).
//
// The DDI glue gets the final lists from DXVA_Qmatrix_H264, because the application applies the fall-back rules.
// The host test parses the parameter sets itself, so it uses the derivation here.
#pragma once
#include "bitreader.h"
#include "params.h"
#include <stdint.h>

namespace bc250::h264dec {

// Clause 8.5.7, Figure 8-9 (a): the 8x8 zig-zag scan. kZigZag8x8[scanPos] = raster index inside the 8x8 block.
extern const uint8_t kZigZag8x8[64];
// Equation 8-318: v of normAdjust8x8, [qP % 6][class]. The class of the raster position comes from Norm8x8Class.
extern const uint8_t kNormAdjust8x8[6][6];
// Equation 8-317: the column of v for row i and column j of the 8x8 block.
unsigned Norm8x8Class(unsigned i, unsigned j);

// Tables 7-3 and 7-4, in the zig-zag order of the scaling_list() syntax.
extern const uint8_t kDefault4x4Intra[16];
extern const uint8_t kDefault4x4Inter[16];
extern const uint8_t kDefault8x8Intra[64];
extern const uint8_t kDefault8x8Inter[64];

// The scaling matrix syntax of one SPS or PPS, as it was read. Index i is the scaling list index of Table 7-2:
// 0..5 are the 4x4 lists, 6..11 the 8x8 lists.
struct ScalingMatrixSyntax {
    bool present = false;          // seq_scaling_matrix_present_flag or pic_scaling_matrix_present_flag
    bool listPresent[12] = {};     // seq_scaling_list_present_flag or pic_scaling_list_present_flag
    bool useDefault[12] = {};      // UseDefaultScalingMatrix4x4Flag or UseDefaultScalingMatrix8x8Flag
    uint8_t list4x4[6][16] = {};   // the lists that were present and do not use the default
    uint8_t list8x8[6][64] = {};
};

// The flags and the lists of one parameter set after its *_scaling_matrix_present_flag of 1. `count` is the
// number of lists in the syntax: 8 or 12 in an SPS, 6 + 2 * transform_8x8_mode_flag (4:2:0) in a PPS.
// Returns false at a syntax error.
bool ParseScalingMatrix(BitReader &r, unsigned count, ScalingMatrixSyntax &m);

// The lists of a picture: the sequence-level lists from the SPS with fall-back rule A, then the picture-level
// lists from the PPS with fall-back rule B. Only the lists that 4:2:0 uses are in the result.
ScalingLists DeriveScalingLists(const ScalingMatrixSyntax &sps, const ScalingMatrixSyntax &pps);

// Structural checks of the tables above, and of the fall-back rules on known cases. Returns the number of failures.
int ScalingSelfTest();

} // namespace bc250::h264dec
