<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# driver/umd/h264-decode

The H.264 decoder that uses GPU compute and no video block. The design is in
`docs/design/h264-compute-decoder.md`. The code follows ITU-T Rec. H.264 (06/2026) clause by clause. It does
not come from another decoder.

| Directory | Contents |
|---|---|
| `syntax` | the bit reader, the slice header, CAVLC, CABAC, the reference lists, the scaling matrices and the macroblock layer. The output is the records of `records.h` |
| `reference` | the CPU reference reconstruction. It is the oracle of the GPU passes |
| `gpu` | the GPU back end: the pass planner, the shaders, the picture store and the passes of a picture on a device the caller owns. It also holds the test's own device. `gpu/README.md` describes it |
| `dxva` | the DXVA structures of a picture, in the types of `syntax`. The only directory here that reads `dxva.h`, so that the library stays platform neutral. `dxva/README.md` describes it |
| `tests` | `h264dec_host.exe` and the host model, which does the work of a DXVA application |

The tables of the standard that the encoder also uses are in `driver/umd/h264`.

## Build and test

```
pwsh driver\umd\h264-decode\build.ps1 -Kits $env:BC250_ROOT\toolchain\nuget [-Streams <directory>]
```

The build runs `h264dec_host --selftest`. With `-Streams`, each subdirectory that holds a `.264` stream and a
`ref.yuv` decode of it is decoded and compared byte by byte. The streams are test data of the workspace and stay
outside the repository.

## Status

- Bit exact on 74 streams of ITU-T H.264.1 (68 of the AVCv1 set, 6 of the FRExt set), on the streams of our encoder
  and on generated High profile CAVLC streams: I, P and B slices, CAVLC and CABAC, direct prediction (spatial and
  temporal), the 4x4 and 8x8 transforms, Intra_8x8 prediction, the scaling matrices of the sequence and the picture
  with both fall-back rules, deblocking, I_PCM, explicit and implicit weighted prediction, multiple reference frames
  and frame cropping.
- The progressive CAVLC packages of the FRExt set (HPCV*_BRCM) are about 50 MB each, so the gate covers the CAVLC
  8x8 transform and the default scaling matrices with generated streams instead.
- Not decoded: field and MBAFF coding, and chroma formats other than 4:2:0 (the output is NV12). The decoder
  conceals such a picture and gives the reason ("unsupported"). The host test gives exit code 3 for a stream that
  uses a feature that is not decoded yet.
