<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# driver/umd/h264-decode/dxva

The DXVA structures of one picture, in the types of `syntax/`. This is the only directory of the
decoder that reads `dxva.h`.

| File | Contents |
|---|---|
| `picture_params.{h,cpp}` | `DXVA_PicParams_H264`, `DXVA_Qmatrix_H264` and the two slice control forms, converted, with the checks of the conversion |
| `frame_decoder.{h,cpp}` | one DXVA decoder object: BeginFrame, SubmitBuffers and EndFrame in the decoder's own terms, with the submission on a deferred context |

## Why it is a directory of its own

`syntax/` and `reference/` take no platform header: they need `stdint.h` and nothing else. That is worth
keeping, because it is what lets the host tests run the whole decoder without Windows, and it keeps the
standard's arithmetic apart from one operating system's way of describing a picture.

The conversion cannot be platform neutral, so it sits beside the library instead of inside it. It is
also not part of either shell: the D3D11 video decode DDI and D3D12 video decode both pass the same
DXVA structures, so a second front end converts them the same way.

## What the conversion does not do

It refuses nothing. A picture this decoder cannot decode, such as a field picture or an FMO stream, is
concealed by the picture decoder, which is where that decision belongs. The conversion only says what
the structure holds.

It also infers nothing. Each field of `PictureParams` comes from one field of the DXVA structure, and
the two that have no field here are named in the code with the reason: `MbsConsecutiveFlag` describes
the macroblock order of an FMO stream, and `MinLumaBipredSize8x8Flag` is a constraint the stream already
obeys.

## The four places the header is not enough

- `UsedForReferenceFlags` holds the top field of entry `i` in bit `2i` and the bottom field in bit
  `2i+1`, so the sixteen entries use all 32 bits. `dxva.h` says nothing about it. The DXVA
  specification does.
- `num_ref_idx_l0_active_minus1` is the PPS default of clause 7.4.2.2, not the count in force. A slice
  header may override it, and the slice parser reads that from the bits.
- `wBadSliceChopping` is 0 for a whole slice, 1 when the beginning is missing, 2 when the end is and 3
  for both. Anything but 0 gives no slice here, because a parser cannot start in the middle of one.
- `BSNALunitDataLocation` names the start code prefix of the slice, `00 00 01` or `00 00 00 01`. The
  conversion gives the NAL unit after it, because the syntax library takes NAL units without a prefix.

## The frame decoder

`FrameDecoder` is the substance of the shell's decoder entries, so that the host gate reaches it.
`h264dec_host --decode --gpu` makes the DXVA buffers of every picture from the host model
(`tests/dxva_frames.cpp`), gives them to a `FrameDecoder` as the entries would, and compares the NV12
surface with the CPU reference. That is the `dxva pictures` line of the gate. The store is sized from the
array size of the output texture, so the shell makes the object at the first BeginFrame, when the output
view names that texture.

## The checks

`DxvaParamsSelfTest` runs in `h264dec_host --selftest`. Every field of the test structure gets a
distinct value, so a field read from the wrong place gives a wrong answer. A structure of zeros would
pass for almost any mistake. The reference entries matter most, and three properties of the test are
deliberate:

- the used-top and used-bottom patterns are different functions of the entry index, so a conversion
  that read one bit for both fields fails. Entry 0 is top only and entry 2 is bottom only.
- entry 15 reaches bits 30 and 31, the last two of the word.
- the POC pair differs between the two fields of each entry, and the frame numbers differ between
  entries.

The slice cases cover a slice inside the buffer, one that ends one byte past it, a chopped slice, an
empty slice and a null buffer. One case gives a location and a size whose 32-bit sum wraps: without the
64-bit sum in the code, that pair looks like a slice that fits and the decoder would read far outside
the buffer.
