// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The constant buffer and the buffers of every pass of the compute decoder. One layout for all of them,
// so that a pass does not need its own and two passes cannot disagree about a field. The C++ side of it
// is `Constants` in gpu/pass_runner.cpp, which checks its own size.
//
// The byte offsets come from the pass planner (gpu/passes.h), which puts every array of a picture in one
// upload buffer at a 16-byte boundary. gOffCur and the table come from the picture store
// (gpu/picture_store.h), which owns the slots.
//
// Include h264/h264_norm.hlsli before this file: the sample accessors below use LoadByteRW from it.
#ifndef BC250_H264_DEC_CONSTANTS_HLSLI
#define BC250_H264_DEC_CONSTANTS_HLSLI

cbuffer DecodeConstants : register(b0)
{
    uint gWidthMbs;     // the picture in macroblocks
    uint gHeightMbs;
    uint gWave;         // the anti-diagonal of this dispatch, t of h264/compute_schedule.h
    uint gFirstRow;     // the macroblock row of group 0 of this dispatch

    uint gOffMbs;       // byte offsets of the arrays in bufUpload
    uint gOffMotion;
    uint gOffCoeffs;
    uint gOffPcm;

    uint gOffSlices;
    uint gOffWeights;
    uint gLumaStride;   // bytes of one luma line, which is gWidthMbs * 16
    uint gChromaStride; // bytes of one chroma line, which is gWidthMbs * 8

    uint gOffCur;       // byte offset of the current picture's slot in bufStore
    uint gOffConceal;   // the slot a concealed macroblock copies, in bufStore, or kRefAbsent
    uint gPad0;
    uint gPad1;
};

// The records of the picture.
ByteAddressBuffer bufUpload : register(t0);

// Every picture, in one buffer: the current one and the reference pictures, one slot each. A slot
// holds the luma plane first, then Cb, then Cr, each with the stride of the picture and no padding,
// so a slot has the layout of Frame in the CPU reference. gOffCur is the slot the passes write.
//
// It is one unordered access view and not a view to write plus a shader resource view to read,
// because a shader resource view and an unordered access view of one resource cannot be bound
// together. So the reference reads below go through the same view the passes write. They read other
// slots, never the current one: gpu/picture_store.h refuses a picture that references its own slot.
//
// bufRefTable gives the byte offset of a surface's slot by its index in the records
// (MbMotion::refSurface), or kRefAbsent when the picture does not reference that surface. Every
// reference picture of a sequence has the dimensions of the current one, so the plane offsets inside a
// slot follow from gWidthMbs and gHeightMbs and need no table of their own.
RWByteAddressBuffer bufStore : register(u0);
ByteAddressBuffer bufRefTable : register(t1);
static const uint kRefAbsent = 0xFFFFFFFFu;

// The planes of the current picture. Only these four functions know where a plane of a slot starts,
// so no pass computes an address into the store.
uint CurAddrY(uint a) { return gOffCur + a; }
uint CurAddrC(uint c, uint a)
{
    const uint lumaBytes = uint(gWidthMbs) * 16u * uint(gHeightMbs) * 16u;
    const uint chromaBytes = uint(gWidthMbs) * 8u * uint(gHeightMbs) * 8u;
    return gOffCur + lumaBytes + c * chromaBytes + a;
}
uint CurLoadY(uint a) { return bufStore.Load(CurAddrY(a)); }
void CurStoreY(uint a, uint v) { bufStore.Store(CurAddrY(a), v); }
uint CurByteY(uint a) { return LoadByteRW(bufStore, CurAddrY(a)); }
uint CurLoadC(uint c, uint a) { return bufStore.Load(CurAddrC(c, a)); }
void CurStoreC(uint c, uint a, uint v) { bufStore.Store(CurAddrC(c, a), v); }
uint CurByteC(uint c, uint a) { return LoadByteRW(bufStore, CurAddrC(c, a)); }

// A reference sample, with the coordinates clamped to the picture as Plane::Clamped of the CPU
// reference does. The clamping is what lets a motion vector point outside the picture, which clause
// 8.4.2.2.1 requires. `base` is the byte offset of a slot in bufStore.
int RefY(uint base, int x, int y)
{
    const int w = int(gWidthMbs) * 16, h = int(gHeightMbs) * 16;
    const uint a = base + uint(clamp(y, 0, h - 1)) * uint(w) + uint(clamp(x, 0, w - 1));
    return int(LoadByteRW(bufStore, a));
}
int RefC(uint base, uint c, int x, int y)
{
    const int w = int(gWidthMbs) * 8, h = int(gHeightMbs) * 8;
    // A slot holds the luma plane first, then Cb, then Cr.
    const uint plane = base + uint(gWidthMbs) * 16u * uint(gHeightMbs) * 16u + c * uint(w) * uint(h);
    const uint a = plane + uint(clamp(y, 0, h - 1)) * uint(w) + uint(clamp(x, 0, w - 1));
    return int(LoadByteRW(bufStore, a));
}

#endif // BC250_H264_DEC_CONSTANTS_HLSLI
