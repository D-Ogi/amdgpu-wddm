<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# driver/umd/h264

The parts that the encoder and the decoder both use. The encoder MFT (`driver/umd/mft-h264`) and the
compute decoder (`docs/design/h264-compute-decoder.md`) compile these files into their own binaries. This
directory has no build of its own. Both builds put it on the include path, so the files are included by
name.

Most of it is ITU-T Rec. H.264 itself. `compute_schedule.h` is not: it is how this driver dispatches the
work of the standard.

| File | Contents |
|---|---|
| `h264_tables.h`, `h264_tables.cpp` | the tables of clauses 6.4.3, 8, 9.1.2 and 9.2. See the list below |
| `cabac_tables.h`, `cabac_tables.cpp` | the tables of clause 9.3 (CABAC): m and n of the context initialisation, rangeTabLPS and the state transitions |
| `compute_schedule.h` | the anti-diagonal dispatch schedule of the macroblock and deblocking passes. Not part of the standard |
| `h264_norm.hlsli` | the shader companion of `h264_tables.cpp`. It holds `kNormAdjust`, the zig-zag scan, the 4x4 block scan and the byte helpers. It also holds the six-tap kernel, the dequantisation of clauses 8.5.10 to 8.5.12 and the inverse transforms. It holds the 8x8 inverse transform of clause 8.5.13.2 and the interpolation of clause 8.4.2.2. It holds Tables 8-16 and 8-17 and the filter of clauses 8.7.2.3 and 8.7.2.4. Both GPU back ends include it |
| `h264_intra.hlsli` | the intra prediction of clause 8.3 as pure functions. Each one gets the neighbour samples in arrays, so it reads no binding of the back end that calls it |

The tables:

- The variable length code tables of clause 9.2.
- The coded block pattern table of clause 9.1.2.
- The dequantisation and chroma QP tables of clause 8.
- The zig-zag scan, and the block scan of clause 6.4.3.

`kQuantCoef4x4` is the one table here that the standard does not define. It is the forward quantisation
companion of `kNormAdjust4x4`, and only the encoder uses it.

The encoder also still has its own `InterpLuma` and `InterpChroma` in `mft-h264/shaders/h264_common.hlsli`.
They read that encoder's reference texture through accessors of their own, so they are not shareable as
they stand. `InterpLumaWindow` in `h264_norm.hlsli` is the same arithmetic in the shareable form, taking
the 36 samples as an array, and all sixteen fractional cases of the two were checked against each other.
Folding the encoder onto it would leave one copy, but `cs_me.hlsl` deliberately avoids calling
`InterpLuma` per sample for speed, so that change needs its own measurement rather than the
identical-DXBC proof. The same proposal, and the same reason to wait, as the intra one below.

The encoder still has its own Intra_16x16 and chroma prediction in `mft-h264/shaders/cs_mb.hlsl`, which
precomputes the DC and the plane terms once for each macroblock in group-shared variables. Its
arithmetic agrees with `h264_intra.hlsli` term for term. Folding the two together needs a refactor of
the encoder, and the encoder's identical-DXBC proof cannot cover it, because the change replaces reads
of a global with parameters. The proposal is recorded and waits for a decision.

The structural checks of these tables run in `mft-h264/tests/mfthost.cpp --selftest`. `PROVENANCE.md`
states where the tables come from.
