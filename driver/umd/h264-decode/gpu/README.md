<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# driver/umd/h264-decode/gpu

The GPU back end of the compute decoder. The CPU side gives it the records of one picture
(`syntax/records.h`), and it reconstructs the samples.

| File | Contents |
|---|---|
| `passes.{h,cpp}` | the pass planner. `PlanPicture` is a pure function from the records to the list of passes and the layout of the one upload buffer. It needs no device, so a host test checks the plan |
| `shaders/dec_constants.hlsli` | the constant buffer and the buffers of every pass. One layout for all of them, so two passes cannot disagree about a field |
| `shaders/cs_intra.hlsl` | the intra pass: I_PCM, Intra_4x4, Intra_8x8, Intra_16x16 with its chroma, and a concealed macroblock, which copies the conceal surface |
| `shaders/cs_inter.hlsl` | the inter pass of clause 8.4.2: the interpolation of each list, the weighted prediction of 8.4.2.3, and the residual |
| `shaders/cs_deblock.hlsl` | the deblocking pass of clause 8.7, with the boundary strength of 8.7.2.1 |
| `shaders/cs_export.hlsl` | the export pass: one picture of the store into the two planes of an NV12 surface. The views are typed and unsigned, so a sample reaches the surface byte for byte |
| `shaders/gen/` | the compiled shaders, as headers. `build.ps1` makes them with fxc |
| `dec_constants.h` | the C++ side of the one constant buffer layout. The passes and the export fill it |
| `pass_runner.{h,cpp}` | the passes of one picture on a device somebody else owns. It holds the shaders, the upload buffer of the records and the dispatch loop of the plan, and owns no picture. Both back ends use it |
| `picture_store.{h,cpp}` | every picture in one buffer, one slot each, written and read through one unordered access view. The current picture's slot is one of them |
| `export_pass.{h,cpp}` | one slot of the store into the two plane views the caller gives it. It makes no view of the application's surface and the array slice is part of the views, not of the shader |
| `decoder.{h,cpp}` | a sequence of pictures with the pictures kept on the GPU between them, which is the driver's case. The slot of a surface is its index. The DDI decoder object is this plus the DXVA conversion and the frame entries |
| `raw_buffer.h` | a raw byte address buffer and its view, which both back ends make |
| `d3d11_executor.{h,cpp}` | a device of its own and the slot assignment of the test, for the byte-equality test on a development PC |

## Who owns the device

The two back ends differ only in whose device it is, so the passes are in `PassRunner` and neither back
end holds a copy of them. `PassRunner` records on the context it is given and makes no device, which is
what separates the two cases:

- the test makes its own device and records on the immediate context, then reads the picture back.
- the driver has no device of its own. It is a Direct3D 11 user mode driver, so the device is the
  engine's, and the application has state on its immediate context. The driver therefore records on a
  deferred context and runs the command list with `RestoreContextState` TRUE. `tests/submit_gate.cpp`
  measures that pattern against WARP, and the engine honours it as well
  (`docs/design/d3d11-ddi-engine.md`). The flag restores the compute bindings of the immediate context,
  so the passes bind what they need on the deferred context and save nothing first. FALSE is the other
  way: it returns the immediate context to its default state, so the decoder must never run its list
  with FALSE while an application owns the device.

The constant buffer is mapped with `WRITE_DISCARD` once per dispatch. That gives each dispatch its own
version of the buffer on a deferred context as well, so the recorded dispatches do not all read the
values of the last one.

## The picture store

Every picture is in one buffer, `bufStore`, with one slot each: the reference pictures and the current
one. The passes write the slot `gOffCur` names and the inter pass reads the others, so a decoded
picture is a reference picture at once and nothing is copied between the two roles. `bufRefTable` gives
a surface's byte offset by its index in the records. Every reference picture of a sequence has the
dimensions of the current one, so the plane offsets inside a slot follow from the picture size and need
no table of their own.

It is one unordered access view, not a writable view for the current picture and a shader resource
view for the references, because a shader resource view and an unordered access view of one resource
cannot be bound together. Two things follow. No thread reads what another writes, since the reference
reads are of other slots and each sample of the current slot belongs to one thread. And a picture must
not reference its own slot, which `TableIsSafe` refuses: no conformant stream does it (clause 8.2.4
builds the lists from decoded pictures), but the DXVA picture parameters are an application's input.
The test never reaches that refusal, because it gives the current picture a slot after the references,
so a pure function carries the check and a host test calls it directly.

A block whose surface is absent predicts mid grey, which is what the CPU reference does for a missing
one. `kNoSurface` is 127 and not 255, because DXVA marks an unused reference with `bPicEntry` 0xFF and
its `Index7Bits` are 127. Both the shader and the executor refuse that index outright rather than only
leaving it out of the table, so that the two agree for a picture that fills all 128 slots.

The surface a concealed macroblock copies is chosen apart from the reference lists, so it has its own
offset in the constants rather than an index in the table. When it is also one of the reference
surfaces it shares their slot, and when it is not it takes a slot after them. Both ways reach the gate,
because they are different paths through the executor for the same bytes.

`PassRunner` owns no picture. It takes the views and the two offsets from the store, because the two
back ends fill the slots differently and both are right:

- the test holds reference pictures as `Frame` objects of the CPU reference, since that is what it
  compares against. It writes them into slots for each picture and gives the current picture a slot
  after them, so it allots only the slots the picture uses: a store of 128 slots would be hundreds of
  megabytes for a large picture.
- the driver keeps the slots for the life of the decoder and writes each picture into the slot of its
  output array slice. A decoded picture is already in the slot the passes wrote, so no reference sample
  crosses the bus.

The shaders cannot tell the two apart, and the host gate measures both for every picture of every
stream. It reports two lines, `gpu pictures` for the uploaded case and `store pictures` for the
resident one. The second is the claim the driver rests on, so it also reports how many pictures it had
to take from the CPU reference because the passes do not produce them (`uploaded`). That count is zero
on the whole conformance set today: every reference picture of every stream was read from the slot an
earlier dispatch of the same decoder wrote.

`Decoder::Put`, the path that count belongs to, is therefore reached by no stream of the gate. Its body
is `PictureStore::WriteSlot`, which every reference picture of the uploaded case goes through, so what
is untested is a bounds check and not the write. The counter is in the report so that the day a stream
needs it, the gate says so instead of staying quiet.

The normative arithmetic is not here. It is in `driver/umd/h264`, which the encoder shares:
`h264_norm.hlsli` holds the tables, the dequantisation, the inverse transforms, the interpolation of
clause 8.4.2.2 and the filter of clauses 8.7.2.3 and 8.7.2.4, `h264_intra.hlsli` the intra prediction
of clause 8.3, and `compute_schedule.h` the anti-diagonal schedule.

`InterpLumaWindow` there takes the 36 reference samples of one luma sample as an array, so it reads no
binding. It is the four-branch form of clause 8.4.2.2.1 rather than the sixteen-case table: a position
with no quarter part is one of the four half sample positions, and every other position is the average
of two of them. The encoder's `InterpLuma` already used that form, and all sixteen cases of the two
forms were checked against each other before the shared one was written.

The boundary strength of clause 8.7.2.1 is in `cs_deblock.hlsl` and not in the shared header, because
the encoder's own `DeriveBs` is a different function: that encoder makes a progressive frame with one
reference list and `refIdxL0` always 0, so its derivation leaves out the two-list rules that a decoder
needs. The filter below it is shared, because that part is the same for both.

## How a pass divides the work

A thread group takes one macroblock. The intra and deblocking passes run one dispatch for each
anti-diagonal `t = mbx + 2 * mby`, so every neighbour a macroblock reads is on a lower anti-diagonal
and the dispatch boundary is the whole synchronisation. `compute_schedule.h` says why that holds.

The inter pass needs none of that. It reads reference pictures and never a neighbour of the macroblock
it writes, so every inter macroblock of a picture is independent and the pass is one dispatch over the
whole picture. A group whose macroblock is not inter returns at once. That is also why the reference
pictures need no synchronisation with the reconstruction: nothing writes a surface that this pass
reads.

Inside a group, the sixteen threads take the sixteen samples of one 4x4 block. The blocks of an
Intra_4x4 macroblock run in order, because a block predicts from the reconstructed samples of the
blocks before it. An Intra_8x8 block has 64 samples, so there a thread takes four of them, which is
one dword of a row and makes the store its own.

The two inverse transforms divide the work differently, and the reason is the amount of arithmetic.
Every thread runs the whole 4x4 transform, which is sixteen times the work of a shared result but
needs no barrier. The 8x8 transform is too much to repeat sixteen times and takes two passes with a
barrier between them, so the group computes it once in group-shared memory.

The deblocking pass takes the same schedule, and for the same reason: clause 8.7 filters a macroblock
after its left and its top neighbour, which are on anti-diagonals `t-1` and `t-2`. Two macroblocks of
one anti-diagonal differ by `(+2,-1)`, and the columns one of them changes reach three samples into its
left neighbour, which is still four columns short of the other. There a thread takes one line across
the edge, not one sample.

A plane is a byte address buffer with the stride of the picture and no padding, so it has the layout of
`Frame` in the CPU reference and the readback compares without a copy. A byte store to such a buffer is
a read, a change and a write, so two threads storing two bytes of one dword would lose one of them. No
shader here stores one byte where that could happen. A 4x4 block row is four bytes and starts at a
multiple of four, so one thread of each row packs the row and stores it as a dword.

The deblocking pass has the same hazard in one direction only. For a vertical edge the line a thread
filters is a row, so no other thread of the group writes into that row and the thread changes the bytes
in place. For a horizontal edge the line is a column, and the six samples the thread writes each sit in
a row that all sixteen threads share. There the threads put their results in group-shared memory and
one thread of each four packs four columns into a dword.

## The gate

The GPU output must be byte-equal to the CPU reference, which is the oracle. Two things make the
comparison say something:

- `tests/gpu_gate.cpp` builds pictures that hold each macroblock kind and each prediction mode, and
  compares the two reconstructions. It counts the cases that reached the comparison, so it cannot pass
  by doing nothing.
- Sixteen of those pictures carry one coefficient each. An impulse like that names the coefficient that
  a back end reads wrongly. A picture with a full residual cannot: the rounding of clause 8.5.14 hides
  a small error in one coefficient and shows it in another sample. The first four impulses are also
  compared with the result of clause 8.5.12.2 worked out by hand, because a comparison of two
  implementations says only that they disagree, not which one is wrong.

- Each prediction case runs twice, once with `disable_deblocking_filter_idc` 1 and no filter bit, and
  once filtered. A difference in the unfiltered case is the prediction or the residual, and a
  difference that appears only in the filtered one is clause 8.7. That is worth the extra cases: the
  filter reads the samples the prediction wrote, so without the pair a single number would have to
  answer for both.
- The filtered cases would pass for the wrong reason if the filter changed nothing, because two
  implementations that do nothing agree. So the gate reconstructs one picture with the filter off and
  on and requires the two to differ. It reports how many samples the filter changed.

`--decode --gpu` over a stream is the gate that counts, and `build.ps1 -Streams` runs it over every
stream of the conformance packages. It reconstructs each picture a second time with these passes and
compares. A picture that needs a pass which does not exist yet is counted apart, not failed, so the
measurement grows with the passes instead of waiting for the last one.

The export has its own line of the report, because it answers a different question from the passes.
The slot that already matched the reference is exported into an NV12 surface the test makes, and the
bytes of that surface are compared with the frame of the CPU reference converted to NV12 on the CPU.
Only a matching slot is exported, so a difference there belongs to the export and not to a pass. The
report reads `export: byte-equal N, differ N`, and `build.ps1` adds the streams up into
`export pictures`. One array slice is all a WARP device gives, so the slice addressing of the views
waits for the hardware while the samples are measured here.

A measurement that passes on the first run says little by itself, so the export was also run with Cb
and Cr exchanged in the shader. That run reported `export pictures: byte-equal 85, differ 9891`, every
one of the 79 streams failed, and every first difference named a chroma sample and none a luma sample,
while the pass comparisons stayed byte-equal. The 85 that still matched are the pictures whose Cb and
Cr planes hold the same samples, where exchanging them changes nothing.

## What is still missing

Nothing of the frame path. Every macroblock kind of a 4:2:0 progressive stream has a pass, so does a
concealed macroblock, and the picture leaves through the export pass, so `D3d11Executor::Supported`
now refuses only a picture the planner itself refuses. What a stream of the gate still does not
reconstruct is what the decoder itself does not decode, which is a different question from what these
passes cover.

Two things the export needs are outside this directory. The engine image of a decoder texture carries
the usage its plane views need: this is measured through the engine, and the lab flavour of the shell
adds the unordered access flag for it. The array slice has to be shown on hardware, which the lab run
of the D3D11 video path does. `docs/design/h264-compute-decoder.md` holds both.
