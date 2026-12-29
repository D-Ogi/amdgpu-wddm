<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# H.264 decoder on GPU compute

This page is the design of the D3D11 video decoder of the driver. The decoder decodes H.264 with the CPU and with
compute passes on the 3-D engine. It does not use a hardware video block. The status words are those of
[the evidence rules](../01-evidence-rules.md): each claim below is documented, measured or inferred, and says
which. The lab build exposes the decoder for tests. The release build does not expose it.

## Why a compute decoder

The driver does not drive the VCN block of this GPU (facts M46, M804), and Media Foundation on unit A has no
hardware decoder today. In the release build, `driver/umd/dxvk/ddi-video-decode.cpp` reports zero profiles.
The lab build supports H.264 VLD with NV12 output. The WHCP requirement
`Device.Graphics.WDDM12.Render.D3D11VideoDecoding` makes H.264 VLD mandatory, with NV12 and `DXGI_FORMAT_420_OPAQUE`
output (documented, the WHCP 25H2 requirement text). The `DXGK_ENGINE_TYPE` page lets H.264 decode work run on the
3-D engine (documented, `ne-d3dkmdt-dxgk_engine_type.md`). Thus decode work on node 0 fits the contract without a
change of the node metadata.

The encoder MFT (`driver/umd/mft-h264`) already does the same split for encoding: entropy coding on the CPU,
prediction, transforms and deblocking in D3D11 compute shaders. The decoder reuses that method and its normative
parts.

## The contract

### DDI call order

The D3D11 runtime calls the decoder entries in this order (documented, the `d3d10umddi` pages of
`ref/windows-driver-docs-ddi`):

1. `GetVideoDecoderProfileCount` and `GetVideoDecoderProfile`.
2. `CheckVideoDecoderFormat` for each output format of interest.
3. `GetVideoDecoderConfigCount` and `GetVideoDecoderConfig` for one `D3D11_1DDI_VIDEO_DECODER_DESC`.
4. `GetVideoDecoderBufferTypeCount` and `GetVideoDecoderBufferInfo`. The runtime then makes the compressed buffers
   with `CreateResource`, `D3D11_DDI_BIND_DECODER` and a `DecoderBufferType`.
5. `CalcPrivateVideoDecoderSize` and `CreateVideoDecoder`.
6. `CalcPrivateVideoDecoderOutputViewSize` and `CreateVideoDecoderOutputView` for each output array slice.
7. For each picture: `VideoDecoderBeginFrame`, one or more `VideoDecoderSubmitBuffers` (or the 2.0 and 2.4
   variants), then `VideoDecoderEndFrame`. The frame entries come in pairs, and the pairs do not nest.

`VideoDecoderSubmitBuffers` does not honour a D3D11 predicate (documented). `CreateVideoDecoder` may return S_OK,
`D3DDDIERR_DEVICEREMOVED` or E_OUTOFMEMORY. `VideoDecoderBeginFrame` and `VideoDecoderSubmitBuffers` may return S_OK
or E_OUTOFMEMORY. `VideoDecoderEndFrame` returns nothing. The decoder must fail a call that names another device
than the device that made the decoder (documented, `CreateVideoDecoder` remarks).

### What the decoder reports

| Query | Answer | Basis |
|---|---|---|
| Profiles | `D3D11_DECODER_PROFILE_H264_VLD_NOFGT` (`DXVA_ModeH264_E`) only | WHCP accepts it alone. FGT and FMO/ASO stay unreported |
| Output formats | NV12. `DXGI_FORMAT_420_OPAQUE` after a host and lab check of the engine | WHCP asks for both |
| Configs | Two: `ConfigBitstreamRaw` 2 (short slice control) first, then 1 (long slice control) | See below |
| Encryption | `DXVA_NoEncrypt` in all three GUIDs | No crypto session yet |
| Size limit | Width and height at most 4096, at most 36864 macroblocks a picture | The level 5.2 `MaxFS` of Annex A |
| Real time | `D3D11_VIDEO_DECODER_CAPS_NON_REAL_TIME` above 1920x1088 until a lab measurement shows real time | No claim without a measurement |
| Histogram | No component | Not in this design |

Every config sets `ConfigMBcontrolRasterOrder`, the residual fields and `ConfigMinRenderTargetBuffCount` to 0.
A desc outside the size limit gets a config count of 0, so the runtime cannot make the decoder.

Both slice formats go through the same parser. The short format gives only the place and the size of each slice
NAL unit, so the decoder parses the slice header itself. The long format adds the parsed header, but the NAL unit
is still in the bitstream buffer, so the decoder parses it the same way. A lab diagnostic compares the reference
lists of the long format with the decoder's own lists. Hosts prefer the short format (inferred from public host
behaviour, to check on the lab with the inbox decoder MFT).

### Buffers

| Buffer type | Size | Contents |
|---|---|---|
| `PICTURE_PARAMETERS` | `sizeof(DXVA_PicParams_H264)` | the picture parameters |
| `INVERSE_QUANTIZATION_MATRIX` | `sizeof(DXVA_Qmatrix_H264)` | the scaling lists |
| `SLICE_CONTROL` | `sizeof(DXVA_Slice_H264_Long)` for each macroblock of the picture | one entry for each slice |
| `BITSTREAM` | 400 bytes for each macroblock, and 64 KiB more | the slice NAL units with their start codes |

The bitstream size is an upper bound (inferred): Annex A limits each macroblock of an 8-bit 4:2:0 picture to 3200
bits, and the 64 KiB holds the slice headers. The implementation checks that clause against the standard before
it commits the number.

The structures are those of `dxva.h` in the SDK the build uses (`10.0.26100.0`, lines 716-843). The picture
parameters carry every SPS and PPS field that slice parsing needs: the frame number and POC fields, the entropy
mode, the reference counts, the weighted prediction flags, `transform_8x8_mode_flag` and the QP offsets. The
`RefFrameList`, `FrameNumList`, `FieldOrderCntList` and `UsedForReferenceFlags` arrays give the DPB state.

A `RefFrameList` entry names a picture by `Index7Bits`. The decoder reads that index as the array slice of a
decoder output view of the current output texture (inferred from host behaviour, to check on the host test with
the inbox decoder MFT).

## Components

```
driver/umd/h264/            shared normative library (encoder and decoder)
driver/umd/h264-decode/
    syntax/                 pure C++: DXVA input model, slice header, reference lists, CAVLC, CABAC,
                            macroblock layer, motion vector and intra mode derivation, scaling
    reference/              pure C++: the CPU reconstruction (the oracle of the GPU path)
    gpu/                    the D3D11 compute back end: shaders, pass planner, D3D11 executor
    tests/                  h264dec-host.exe: self test, conformance, GPU against CPU
driver/umd/dxvk/ddi-video-decode.*   the DDI glue in the D3D11 shell
```

### The shared normative library

`driver/umd/h264/` holds what the standard defines and both directions need:

- The CAVLC tables of clause 9.2, the coded block pattern table of clause 9.1.2, the zig-zag scans, the
  dequantisation tables and the chroma QP table. These move from `mft-h264/src/h264_tables.*`.
- The CABAC tables of clause 9.3 (context initialisation, `rangeTabLPS`, state transitions). These are new.
- A bit reader with emulation prevention removal, beside the encoder's bit writer.
- `h264_norm.hlsli`: the quarter-sample luma filter and the chroma filter of clause 8.4.2.2, the inverse
  transforms of clause 8.5, and the sample filters of clause 8.7.2. These move from `mft-h264/shaders/h264_common.hlsli`.

Each move is one refactor commit before the decoder code that needs it. The C++ tables move first, before the
syntax library. The HLSL functions move at the start of the GPU back end, because the decoder's shaders decide
their interface. The test of each move is the encoder's own: the encoder binaries and every DXBC blob are the same
bytes before and after, and `mfthost --selftest` passes. Each move also adds `driver/umd/h264` to the inputs of
the encoder's release recipe.

### The syntax library

The syntax library is a pure function of its inputs. It takes the picture parameters, the scaling lists and the
slice NAL units of one picture, and it gives the macroblock records of the next section. It has no D3D type in its
interface. The DDI glue converts the DXVA structures into the library's own picture parameter type, so a D3D12
decoder can use the same library later.

It does these steps, in the order of the standard:

1. NAL header and emulation prevention (clause 7.3.1, 7.4.1).
2. Slice header (clause 7.3.3), with the SPS and PPS fields from the picture parameters.
3. Reference picture lists: initialisation, modification and long-term handling (clause 8.2.4), from
   `RefFrameList`, `FrameNumList`, `FieldOrderCntList` and the slice header.
4. Prediction weight tables (clause 7.3.3.2), and the implicit weights of clause 8.4.2.3.
5. Macroblock layer with CAVLC (clause 9.2) or CABAC (clause 9.3).
6. Intra prediction mode derivation (clause 8.3.1.1, 8.3.2.1) and motion vector prediction, with direct spatial
   and direct temporal modes (clause 8.4.1).
7. Scaling of the transform coefficient levels (clause 8.5.6 to 8.5.12, without the inverse transform), and the
   luma and chroma DC transforms.

Slices of one picture are independent for parsing, because a neighbour in another slice is not available
(clause 6.4.x). The library therefore parses the slices of one picture in parallel when there is more than one.
Arbitrary slice order needs no special path for the same reason.

### The CPU reference reconstruction

`reference/` reconstructs a picture from the macroblock records: intra prediction (clause 8.3), inter prediction
with weighted prediction (clause 8.4), the inverse transforms (clause 8.5) and the deblocking filter (clause 8.7).
It is the oracle of the GPU back end and of the host tests. The driver does not ship it as a decode path.

### The GPU back end

The back end reconstructs a picture from the same records on the GPU. It has two parts:

- The pass planner. A pure function that takes the records of one picture and gives the list of passes: the
  dispatches, their thread group counts, their constants and their buffer bindings. The host test checks the
  plan without a GPU.
- The D3D11 executor. It runs a plan on an `ID3D11Device` and an `ID3D11DeviceContext`. In the shell this is the
  engine device. In the host test it is a device of the development PC.

The pictures live in `ByteAddressBuffer` planes, as in the encoder, with a padded stride. The reason is the same as
the encoder's: a codec needs exact integer arithmetic and byte addresses, and typed UAV stores to `R8_UNORM` are not
a guaranteed D3D11 capability.

The passes of one picture:

| Pass | Work | Dispatches |
|---|---|---|
| Upload | Write the records and the coefficients into one dynamic buffer | none |
| Inter | Motion compensation (six-tap luma filter, bilinear chroma filter), weighted prediction, inverse transform and the residual, for every inter macroblock | 1 |
| Intra | Intra prediction, inverse transform and the residual, one wavefront of `t = mbx + 2 * mby` a dispatch | one for each wavefront that holds an intra macroblock |
| Deblock | Boundary strength from the records, then the filter of clause 8.7, in the encoder's wavefront schedule | one for each wavefront |
| Export | Write the filtered picture into the application's NV12 array slice | 1 |

The inter pass comes first. An intra macroblock reads its neighbours before deblocking, and with
`constrained_intra_pred_flag` 0 those neighbours can be inter macroblocks. An inter macroblock reads only reference
pictures, so the inter pass has no order inside the picture. One dispatch a wavefront follows the encoder's audit
finding A11: D3D11 does not promise that the thread groups of one dispatch run at the same time, so no group waits
for another group of the same dispatch.

#### The export pass

The export pass is one dispatch that writes the two planes of the output slice through two unordered access
views: plane 0 as `R8_UINT` and plane 1 as `R8G8_UINT`. Each thread of the dispatch writes one luma sample, and
a quarter of the threads also write one chroma pair, which is where the Cb plane and the Cr plane of the store
become the one interleaved plane of NV12.

The route first planned was two draws into plane render target views, and it would work. A dispatch was taken
for two reasons:

- a draw brings the whole graphics state with it: two programs, the targets, the viewport, the rasterizer, the
  blend and the depth state, and the topology. The decoder shares the device with the application and gives the
  state back with `RestoreContextState`, and what the engine was measured to restore is the compute state
  (see "Deferred context" below). A dispatch stays inside what is measured. A draw
  would need that measurement widened first.
- the store is bound as an unordered access view while the passes run, and a shader resource view of the same
  resource cannot be bound at the same time. A pixel shader would therefore need a second view of the store, or
  a measurement of whether reading the unordered access view costs more. The dispatch reads the store through
  the view that is already there, so the question does not arise.

The views are UINT and not UNORM on purpose. A UNORM view would make the shader divide a sample by 255 and the
hardware multiply it back, and a decoded sample has to reach the surface byte for byte. The typed UINT write
puts the byte itself in the surface and leaves nothing to rounding.

What is measured, on WARP on the development PC:

- an NV12 texture with `D3D11_BIND_UNORDERED_ACCESS` is created, and plane unordered access views are made for
  plane 0 as `R8_UINT` and `R8_UNORM` and for plane 1 as `R8G8_UINT`. `CheckFormatSupport` for NV12 reports
  `TYPED_UNORDERED_ACCESS_VIEW`.
- the samples the pass writes land where NV12 says: the luma plane first at the row pitch of the map, then the
  interleaved chroma plane of half the height. Every one of the 9976 pictures of the conformance set exports
  byte-equal to the NV12 bytes of the CPU reference.
- `MipLevels` must be 1 and both sides must be even. A picture in macroblocks always is.
- `D3D11_BIND_DECODER` together with `D3D11_BIND_UNORDERED_ACCESS` is refused. The runtime never sends both
  (the DDI forbids it), and the engine image carries the flag it needs on its own side (see "The engine image
  of a decoder texture" below).

A probe on the development PC's own driver adds measurements that WARP cannot give, with the
variables separated (the kit is outside the repository, and its results are quoted here because they
bear on the route). The probe makes a device of the D3D11 runtime on that driver, not an engine device, so
each result is one of the runtime and that driver:

- a typed plane store into a one-slice NV12 texture put the three written values in luma, Cb and Cr, in
  the right planes. So the method of this pass holds on real hardware and not only on a software
  rasterizer.
- an NV12 array of 17 slices is created **only** with `D3D11_BIND_DECODER`, or with that flag and
  `D3D11_BIND_UNORDERED_ACCESS` together. `DECODER` with `RENDER_TARGET` is refused, and the refusal is
  the same at 4096x2304 and at 64x32, so it is the array and not the size. The refusal comes from above the
  shell: the engine itself accepts `DECODER|RENDER_TARGET` on an NV12 array of 17 slices (engine test of the
  development PC, clean under the Khronos validation layer). So the draw route that was first planned is
  closed by the layers an application goes through, not by the engine.
- the same store into the array with `DECODER` faulted inside that driver, although
  `CheckFeatureSupport` reports a typed unordered access store for both plane view formats. One
  vendor's driver is not a contract, and the one that matters is ours, but it is the reason the
  measurement on the unit must carry its control: the fault belongs to the decoder array, not to the
  store.

The engine image of a decoder texture carries the usage that the plane unordered access views need. This is
measured through the engine on the development PC, for the shape of the decoder: an NV12 array of 17 slices
with `DECODER|UNORDERED_ACCESS|SHADER_RESOURCE`, and `TEXTURE2DARRAY` plane views of slice 7 (plane 0 as
`R8_UINT`, plane 1 as `R8G8_UINT`). One dispatch wrote both planes of slice 7, and the slices on each side
kept their values. The engine test is clean under the Khronos validation layer. The reason it is sound and
not chance: the engine makes every multi-plane image with `MUTABLE_FORMAT` and `EXTENDED_USAGE`, so the
storage support comes from the plane view format and not from NV12, which reports none
(`src/d3d11/d3d11_texture.cpp:151` and `src/ddi/ddi_device.cpp:468` of the engine at 4a6c0c02c). The plane
UINT view formats are upstream. So the lab flavour of the shell adds `D3D11_BIND_UNORDERED_ACCESS` beside
`D3D11_BIND_RENDER_TARGET` (`kEngineDecoderTextureBind` in `ddi-resource.h`), and the release flavour keeps
`RENDER_TARGET` only until the decoder ships in it. No engine change is necessary.

One part of the export is not settled by a run here:

- WARP refuses an NV12 texture with `ArraySize` above 1, which a decoder output array is, while it accepts
  `R8_UNORM` and `R8G8_UNORM` arrays of the same size, so the refusal is NV12 arrays and not arrays.
  `CheckFormatSupport` does not predict it and the creation call is the only answer. The slice is a parameter
  of the views the caller makes and not of the shader, so the slice addressing costs nothing to write and has
  to be shown on the hardware.

#### Deferred context

The decoder records dispatches on a deferred context of the application device.
ExecuteCommandList must set RestoreContextState to TRUE. The immediate context must
recover its compute shader, unordered access view, shader resource view, constant buffer
and sampler. With FALSE, the context returns to its default state.

The test in driver/umd/h264-decode/tests/submit_gate.cpp uses WARP. It checks the calls.
Repeat the test on the target engine before use. Check that only the decoder view receives
the write and that all five bindings return. Run a control with FALSE to check that the
test detects the loss of state.

### The picture store

The decoder keeps its own copy of each picture in a padded buffer slot. A slot belongs to one output array
slice. The motion compensation reads reference pictures only from these slots, never from the application's
texture. The application cannot change a reference picture under the decoder, and the shaders keep the encoder's
padded layout.

It is the picture store and not the reference store, because the current picture has a slot of the store as well.
That is the whole point of the design below: the passes write the current picture into its slot, and the picture is
a reference picture from that moment on, with nothing copied and nothing moved.

A picture with `RefPicFlag` 0 uses a scratch slot, because no later picture refers to it. The store makes its slots
when a slice is first used as an output. At 1920x1088 one slot holds about 3.2 MB, so 17 slots hold about 54 MB
(inferred from the layout). A reference index that names an empty slot reads a mid-grey slot, and the picture
counts as concealed.

The slots stay on the GPU between pictures, which decides the interface of `PassRunner`. A decoded picture is
already in the slot the passes wrote, so the driver must not copy a reference picture through the CPU to make the
buffer the inter pass reads. `PassRunner` therefore owns no picture at all: `PictureStore` (`gpu/picture_store.h`)
owns them, and the passes get its view, the table view and two byte offsets (the current picture's slot, and the
conceal surface).

#### One buffer, written through one unordered access view

The passes write the current picture's slot of the store and the inter pass reads the other slots of the same
buffer. There is no copy and no upload between the two roles of a picture. The alternative was to keep the planes
of the passes separate and copy them into the slot afterwards, which is about 3.1 MB a picture at 1920x1088 and
needs no shader change. That copy buys nothing: it exists only to move bytes from one buffer of ours to another.

The store is one resource and one unordered access view, not a writable view for the current picture and a shader
resource view for the references, because a shader resource view and an unordered access view of one resource
cannot be bound at the same time. So the reference reads go through the same view the passes write. `gOffCur` of
`dec_constants.hlsli` says which slot is the current one, and four functions there are the only code that knows
where a plane of a slot starts.

Two consequences are worth stating, because neither is obvious:

- **No thread reads what another writes.** The reference reads are of other slots, and within the current slot
  each sample belongs to one thread of one dispatch. The absent ordering between the threads of a dispatch
  therefore does not matter, exactly as it did not when the planes were separate.
- **A picture must not reference its own slot.** Then the inter pass would read samples that the passes of the
  same picture are writing, and the result would depend on the order of the groups. Clause 8.2.4 builds the
  reference lists from pictures that are already decoded, so no conformant stream asks for it, but the DXVA
  picture parameters are an application's input and a corrupt or hostile stream can. `TableIsSafe` refuses it,
  with a pure function so that the refusal is tested without a device.

The two back ends then differ in how the slots are filled, and each is right for its case:

- the test holds reference pictures as `Frame` objects of the CPU reference, because that is what it compares
  against. It writes them into slots for each picture and gives the current picture a slot of its own after them,
  which costs an upload of a few small pictures and makes the comparison exact.
- the driver keeps the slots for the life of the decoder and writes each picture into the slot of its output array
  slice. No reference sample crosses the bus.

The shaders cannot tell the two apart, and the table is almost constant in the driver: a surface index keeps one
slot for as long as the decoder lives, so its byte offset does not change, and the table is rewritten only when a
slot is made for a surface index that had none.

One size question stays open and belongs to a measurement rather than to this note. The largest buffer a
Direct3D 11 device must accept is `min(max(128, 0.25 * dedicated video memory), 2048)` megabytes, so only 128 MB is
guaranteed. Seventeen slots of a 4096 by 2304 picture are about 240 MB. The store refuses more than 2048 MB, and
anything above 128 MB needs a check on the target before the decoder claims that size in its capabilities.

### The DDI glue

`ddi-video-decode.cpp` takes the decoder entries out of `ddi-video.cpp`. The move is its own commit, with the
existing `ddi-video-test.cpp` checks unchanged. Then the glue does this:

- The profile, format, config and buffer queries come from one pure table, the way `ddi-video-caps.h` holds the
  answers of the video processor. `CheckFormatSupport` adds `D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT` from the
  same table.
- `CreateVideoDecoder` makes the decoder object: the syntax library state, the reference store, the back end
  executor and a deferred context of the engine device.
- `CreateVideoDecoderOutputView` records the texture and the array slice, and makes the two plane unordered
  access views of the export pass (`R8_UINT` and `R8G8_UINT`, one slice each).
- `VideoDecoderBeginFrame` records the output view. A content key is refused, because no crypto session exists.
- `VideoDecoderSubmitBuffers` reads the compressed buffers on the CPU. When the picture parameters, the slice
  control and the bitstream are present, it starts the slice parsing.
- `VideoDecoderEndFrame` joins the parsing, records the passes on the deferred context, and runs the command list
  on the engine's immediate context with `RestoreContextState` TRUE. The application's context state is therefore
  the same after the call.

Two changes in the shell's resource path are necessary. They stay inside the shell and change no engine interface:

- A buffer with `D3D11_DDI_BIND_DECODER` holds its bytes in host memory of the shell. The runtime maps it for the
  application, and the decoder reads it without a GPU readback.
- A texture with `D3D11_DDI_BIND_DECODER` gets the engine bind flags `kEngineDecoderTextureBind` as well:
  `D3D11_BIND_RENDER_TARGET`, and in the lab flavour `D3D11_BIND_UNORDERED_ACCESS` for the export pass. The
  runtime never sees these flags. The DDI forbids the runtime to send both flags together
  (documented, `d3d10_ddi_resource_bind_flag`), and that rule binds the runtime, not the engine allocation.
  The shared-surface record takes its bind flags from the converted description (`convert_runtime_resource`
  in `ddi-resource.cpp`). The glue therefore adds the flag to the engine description only, after the record
  is made, and never in `convert_resource`. A host test asserts that the record of a `BIND_DECODER` texture
  has the runtime's bind flags. An opener of a shared decoder texture makes its image without the flag, so a
  host check compares the row pitch of the two images that share the memory: the creator's image with the
  flag and the opener's image without it. If the pitches differ, the shared-surface pitch rule needs the
  bind flags as an input (the owner of that rule is the record-pair work).

### A Media Foundation source reader client

The HLK test `Validate Decode content runs on Decode Engine` (ff478052) runs `dxvp.exe -i TestFile.wmv`. It reads the
file through the Media Foundation source reader with D3D11 video (found by the BD-409 work in the test binary). The
codec of that file is not read yet. A WMV file makes VC-1 probable. This design does not include VC-1. For a source
reader client the glue must expose the items below. Each is inferred from the documented MFT and DXVA contracts and
must be confirmed on the lab with the inbox decoder MFT:

- The decoder MFT that the source reader loads makes the decoder through `ID3D11VideoDevice`. It does the queries of
  the call order above itself. The profile of the codec of the file must be in the profile list, or the MFT falls
  back to software decode and the GPU does no work. For H.264 that profile is `H264_VLD_NOFGT`. For a WMV file it is
  a VC-1 profile.
- The MFT makes the output texture array itself, with `D3D11_BIND_DECODER` and often `D3D11_BIND_SHADER_RESOURCE`.
  The glue must accept that combination, and an array size that the MFT selects.
- The client gets each picture as an array slice of that texture. It gives the slice to a video processor or copies
  it. The glue must therefore accept a video processor input view of a decoder texture, and
  `CopySubresourceRegion` from one array slice of NV12 to a staging texture.
- The MFT calls from its own worker threads, with the device in multithread protected mode. The glue must not keep
  state that belongs to one thread.
- The test checks the engine that runs the work. This decoder records its passes on the compute path of the engine
  device, so the work runs on the 3D node. The test passes with 3D node work and no hardware decoder (measured, HLK
  development result 1130, BD-409), so it does not depend on this decoder.

## Data from the CPU to the GPU

Each macroblock has two fixed records, so the shaders address them by the macroblock address. The layout lives in
`driver/umd/h264-decode/syntax/records.h`. The GPU stage gives the HLSL code the same layout, as `mb_layout.h`
does for the encoder.

| Record | Part | Size | Contents |
|---|---|---|---|
| `MbRecord` | Header | 12 bytes | macroblock class, flags (`transform_size_8x8_flag`), intra 16x16 mode, chroma intra mode, coded block pattern, QP of Y, Cb and Cr, slice index, neighbour and deblocking flags |
| `MbRecord` | Intra modes | 8 bytes | sixteen 4-bit intra 4x4 or four intra 8x8 modes |
| `MbRecord` | Coefficients | 8 bytes | offset of the first coded block, and a mask of the coded 4x4 blocks of Y, Cb and Cr |
| `MbRecord` | Non-zero mask | 4 bytes | the 4x4 blocks with non-zero levels, for the boundary strength |
| `MbMotion` | Motion | 144 bytes | for each list: a motion vector for each 4x4 block (two 16-bit parts), and a reference surface and index for each 8x8 partition |

The coefficients of the coded blocks follow in a separate array of 16-bit values, 16 for a 4x4 block and 64 for an
8x8 block. They are the scaled values `d` of clause 8.5.12.1, so the GPU only does the transform. The standard
keeps those values inside 16 bits for a conforming 8-bit stream, and the CPU clamps a value outside that range.
A per-slice table holds the deblocking offsets and the prediction weights.

At 1920x1088 the records take about 1.4 MB a picture (inferred from the table). The coefficients take from about
0.2 MB to about 6 MB, as the bit rate goes up (inferred).

## Threading

The DDI entries run on the application's thread. The slice parsing starts in `VideoDecoderSubmitBuffers`. A picture
with more than one slice parses on a small pool of worker threads, one slice a task. `VideoDecoderEndFrame` waits
for the pool, then records the GPU passes. A picture with one slice parses on one thread only, because the CABAC
of one slice is serial.

A later decode of picture N+1 while picture N is on the GPU is not in this design. The GPU passes of a picture must
go into the immediate context at `VideoDecoderEndFrame`, in the order of the application's own work. The design
gives a deeper pipeline only if a measurement shows that the CPU stage is the limit.

## Errors, concealment and refusal

The parser reads a slice through a bounded reader. A syntax error stops that slice, and its remaining macroblocks
are concealed: they copy the co-located macroblock of the nearest reference slot, or mid-grey in an IDR picture.
A concealed macroblock gets no deblocking. Each picture with a concealed macroblock writes one line through the
shell's bounded diagnostic, with the count. The GPU passes read only indices that the CPU checked, so a damaged
stream cannot make a GPU fault.

The decision for each stream feature that the first stages do not decode:

| Feature | Decision |
|---|---|
| Field pictures (PAFF) and MBAFF | Not in the first stages. The picture is concealed and counted. A later stage adds them, because the profile includes interlaced streams |
| FMO (`num_slice_groups_minus1` above 0) | Concealed. The FMO/ASO profile stays unreported |
| Arbitrary slice order | Decoded. The parser does not depend on the slice order |
| Redundant slices (`redundant_pic_cnt` above 0) | Skipped. The standard lets a decoder ignore redundant pictures |
| SP and SI slices | Concealed (Extended profile only) |
| Profiles above High, `chroma_format_idc` other than 1, bit depth above 8 | Concealed. Those streams use other profile GUIDs, which stay unreported |
| Sizes above the limit | No config, so the runtime cannot make the decoder |
| Content key or encrypted buffer | `VideoDecoderBeginFrame` or `VideoDecoderSubmitBuffers` returns E_OUTOFMEMORY, the status its page names, with one line |

A concealed picture is not a decode. The report of a stage counts it as a failure.

## Level and speed

The goal is 1920x1080 High profile at 30 pictures a second, and at 60 if the CPU stage allows it. The limits are the
CPU's CABAC rate for a single-slice stream and the dispatch count of the intra and deblocking wavefronts.

What I expect, before a measurement (inferred): about 5 to 10 ms of CPU a 1080p picture at 10 Mbit/s for one
slice, and about 3 to 6 ms of GPU on unit A for a P picture. The intra wavefronts of an I picture add up to 254
dispatches at 1080p. The encoder's lab run of 2026-10-06 measured 22 to 24 ms of GPU for its encoder passes on
unit A, so the GPU figure above has a large error.

The measurement:

- The host test reports the CPU time of each stage a picture (parse, records, upload) and the GPU time with
  timestamp queries, as the encoder's `BC250_MFT_STAGE_TIMING` does.
- On the development PC the numbers rank revisions only. They say nothing about unit A.
- On unit A the lead runs the host test under the driver's UMD, so the GPU path goes through the engine. The
  streams are 1080p High profile at 8 and 20 Mbit/s, with one slice and with four slices. The result is the
  decode time of each picture, its median and its 95th percentile, against 33.3 ms and 16.7 ms.

## Power and thermals

The decoder adds no new power path. The CPU work is on one core, or on one core a slice. The GPU work is short
compute dispatches and two draws a picture on the 3-D engine, so the 3-D engine stays busy for some milliseconds
each picture. The driver's thermal throttle and the runner's stop limits apply as for any GPU load. The lab
playback runs keep the bounds of the lab rules: at most 3 minutes a trial.

## Test plan

Every test fails first against the code before it, or against a deliberately broken variant.

1. Shared library: the existing encoder tests, and identical DXBC bytes, before and after the move. New CABAC
   tables get the structural checks of the encoder's tables: every state transition stays inside 0 to 63, and
   `rangeTabLPS` falls along each row.
2. Syntax and CPU reference: `h264dec-host --conformance` decodes each stream and compares the MD5 of every picture
   with a reference decode. The streams come in this order: Constrained Baseline CAVLC I and P (made by the
   project's own encoder), then Main profile CABAC with B pictures, then High profile with 8x8 transforms, then
   scaling lists. The second source is the ITU-T H.264.1 conformance suite. The reference decode is the inbox
   Windows H.264 decoder MFT in software mode, and the conformance suite's own MD5 files where they exist.
3. GPU back end: `h264dec-host --gpu` runs the back end on a D3D11 device and compares every plane byte with the
   CPU reference, picture by picture. The plan check runs without a GPU. Each picture is compared twice, once
   with the reference pictures uploaded for it and once with the pictures resident in the store between them,
   because the second is what the driver does and only it shows that a decoded picture serves as a reference
   where the passes left it. The second comparison also counts the pictures it had to take from the CPU
   reference, which must stay at zero for the claim to mean what it says. The export pass is in this gate as a
   third comparison: the slot that matched the reference is exported into an NV12 surface and compared with the
   frame of the CPU reference converted to NV12 on the CPU. Only a slot that already matched is exported, so a
   difference there is the export's own. The slice is one, because WARP refuses an NV12 array, so the slice
   addressing belongs to the lab.
4. DDI glue: `ddi-video-test.cpp` checks the profile, format, config and buffer answers, the refusal statuses
   against the pages, and the decoder create and view create. A host test drives the inbox decoder MFT with our
   decoder, where the shell's test pattern allows it.
5. Run the host test and inbox MFT playback on the target.

Test streams in the repository stay small: a few pictures at a small size. Larger streams stay in the workspace,
with a PROVENANCE line each.

## HLK coverage

The table maps HLK test names to decoder stages. Confirm each mapping on the target.

| Stage | Tests it addresses |
|---|---|
| DDI answers and decoder create | the decoder caps parts of the D3D11 decoding tests, and `Test CreateDecodeSwapChain For CompositionSurfaceHandle` together with the decode swap chain |
| Baseline, Main and High decode | `H264 Playback DXGISwapchain` tests 1, 4, 23 and 24 |
| Work on node 0 | None. `Validate Decode content runs on Decode Engine` (BD-409) passes with 3D node work and no hardware decoder (measured, HLK development result 1130) |

What stays open:

- VC-1 and WMV decode, which WHCP lists as optional.
- The AES-128 crypto session that WHCP asks for with H.264, and `NegotiateCryptoSessionKeyExchangeMT`. The design
  has a place for it: the decryption runs on the CPU before the parser.
- D3D12 video decode, which most H.264 tests of the selection use (`D3D12 H264 playback` 1 to 18, the fuzz tests,
  `SingleDecodeH264`). The syntax library, the CPU reference and the shaders carry over. The D3D12 shell needs its
  own executor and DDI glue.
- The decode histogram (`D3D11 - Decode Histogram`, `D3D12 - Decode Histogram`). The decoder reports no histogram
  component.
- PAFF and MBAFF.
- MJPEG, which is the work of another lane.

## References

- ITU-T Rec. H.264 (V16) (06/2026), the decoding process. The decoder is written from it. No code of another
  decoder is read as a template. The local copy is `ref/itu-t-h264`, as a PDF and as a text extraction.
- `ref/windows-driver-docs-ddi`, the `d3d10umddi` video decoder pages.
- `dxva.h` of SDK `10.0.26100.0`, the DXVA H.264 structures.
- The WHCP 25H2 requirement `Device.Graphics.WDDM12.Render.D3D11VideoDecoding`.
- [The encoder MFT](../../driver/umd/mft-h264/README.md), for the compute method and the audit finding A11.
