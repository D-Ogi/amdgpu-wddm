/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_GDI_RENDER_H
#define BC250_GDI_RENDER_H
#include "gdi_pixel.h"
/*
 * The contract layer of DxgkDdiRenderGdi: what the OS may ask for, what this driver admits, and
 * where in memory each admitted sub-rectangle lands. Plain C over plain integers, like
 * blit_plan.h, so that it is host-tested on this PC and not on the lab. wddm.c owns the one thin
 * step this file deliberately does not: copying the WDK's DXGK_RENDERKM_COMMAND fields into
 * BC250_GDI_OP, with C_ASSERTs tying every constant below to the WDK's own ABI.
 *
 * RenderGdi, not RenderKm: ref/ddi-display/d3dkmddi.md DXGKDDI_RENDERGDI says "DxgkDdiRenderGdi is
 * used when submitting Windows Graphics Device Interface (GDI) commands for contexts that support
 * virtual addressing", and every context this adapter creates declares VirtualAddressing (GpuMmu).
 * DXGKARG_RENDERGDI carries DmaBufferGpuVirtualAddress and has no patch-location list at all,
 * which is why nothing here patches and the context keeps Caps.NoPatchingRequired.
 *
 * Geometry only, and offsets only. Nothing here is a GPU virtual address and nothing here proves
 * residency, allocation lifetime or cache state; the caller adds the allocation-list base and
 * carries those obligations, exactly as the Present producer does.
 */

/* DXGK_RENDERKM_OPERATION, d3dkmddi.h line 605. */
#define BC250_GDIOP_BITBLT         1u
#define BC250_GDIOP_COLORFILL      2u
#define BC250_GDIOP_ALPHABLEND     3u
#define BC250_GDIOP_STRETCHBLT     4u
#define BC250_GDIOP_ESCAPE         5u
#define BC250_GDIOP_TRANSPARENTBLT 6u
#define BC250_GDIOP_CLEARTYPEBLEND 7u

/* D3DKMDT_GDISURFACETYPE, d3dkmdt.h line 1380, for the types this driver admits. Types 5..8 are
 * refused at CreateAllocation (gdi_private.h, WddmGdiAllocationPolicy), so they cannot appear in
 * an allocation list; the admission below still names them rather than trust that. */
#define BC250_GDISURFACE_TEXTURE            1u
#define BC250_GDISURFACE_STAGING_CPUVISIBLE 2u
#define BC250_GDISURFACE_STAGING            3u
#define BC250_GDISURFACE_LOOKUPTABLE        4u

/* Wingdi.h stretch modes. HALFTONE and STRETCH_HALFTONE "will never be set" (the STRETCHBLT
 * Remarks); BLACKONWHITE and WHITEONBLACK arrive only for a driver that set
 * SupportMonoStretchBltModes, which this one does not. 0 is what a command that carries no mode
 * leaves behind and is read as COLORONCOLOR. */
#define BC250_GDI_STRETCH_BLACKONWHITE 1u
#define BC250_GDI_STRETCH_WHITEONBLACK 2u
#define BC250_GDI_STRETCH_COLORONCOLOR 3u

/* The gamma lookup allocation's fixed shape, from the CLEARTYPEBLEND GammaSurfAllocationIndex
 * field: "8 bits per pixel, and the resolution is 512 x 16 pixels. Each row ... contains two
 * tables: gamma and inverse gamma. Each table has 256 entries." The entry count itself is
 * BC250_GDI_GAMMA_ENTRIES of gdi_pixel.h, which the kernels read too. */
#define BC250_GDI_GAMMA_WIDTH   512u
#define BC250_GDI_GAMMA_HEIGHT  16u

typedef struct BC250_GDI_RECT {
    int Left, Top, Right, Bottom;
} BC250_GDI_RECT;

/* One allocation of the command's allocation list, as this driver knows it: its LB7A record plus
 * the channel order its D3DDDIFORMAT implies. Pitch and Bytes are the allocation's own; the DDI
 * may override the pitch for the two CPU-visible types, which Bc250GdiEffectivePitch resolves. */
typedef struct BC250_GDI_SURFACE {
    unsigned int Width, Height, Pitch, Bpp;     /* Bpp 4 for the colour formats, 1 for A8 */
    unsigned long long Bytes;
    unsigned int RedFirst;                      /* 1 for A8B8G8R8 and X8B8G8R8 */
    unsigned int Type;                          /* BC250_GDISURFACE_* */
    unsigned int Present;                       /* 0 when the allocation-list slot is empty */
} BC250_GDI_SURFACE;

/* A DXGK_RENDERKM_COMMAND with its union flattened: every field of all six DXGK_GDIARG_*
 * structures, named as the DDI names them. wddm.c fills only the members the opcode has and zeroes
 * the rest, so an unset member is 0 here and the admission below says which ones it reads. */
typedef struct BC250_GDI_OP {
    unsigned int OpCode;
    BC250_GDI_RECT SrcRect, DstRect;
    unsigned int SrcAllocationIndex, DstAllocationIndex;
    unsigned int TmpSurfAllocationIndex, GammaSurfAllocationIndex, AlphaSurfAllocationIndex;
    unsigned int NumSubRects;
    unsigned int Rop, Rop3;                     /* BITBLT and COLORFILL */
    /* The surface's own format, which is what the WDK header says of each of these fields: "Color
     * in the format of the destination surface" on DXGK_GDIARG_COLORFILL and "Foreground color in
     * a 32-bit surface format" on the two ClearType colours. The DDI reference page documents all
     * three in A8R8G8B8 instead ("in 32-bit ARGB unsigned pixel format"); a header of the WDK the
     * build uses wins over a page (CLAUDE.md, References), so this driver reads them as the header
     * does. The two readings differ only for a red-first destination (A8B8G8R8, X8B8G8R8), which no
     * CDD surface seen so far is, and wddm.c counts that case so the lab can say whether it ever
     * happens. Who converts what is gdi_dispatch.c's Bc250GdiKernarg. */
    unsigned int Color, Color2;
    unsigned int Gamma;                         /* row index, or BC250_GDI_INVALID_GAMMA */
    int DstToAlphaOffsetX, DstToAlphaOffsetY;
    unsigned int SourceConstantAlpha, SourceHasAlpha;   /* ALPHABLEND */
    unsigned int HonorAlpha;                    /* TRANSPARENTBLT, D3DKM_TRANSPARENTBLTFLAGS */
    unsigned int Mode, MirrorX, MirrorY;        /* STRETCHBLT */
    unsigned int SrcPitch, DstPitch, AlphaSurfPitch;    /* the DDI's own pitch members */
} BC250_GDI_OP;

/* Why a command was refused. The mapping to an NTSTATUS is wddm.c's and follows the
 * DXGKDDI_RENDERKM return table: a parameter the hardware cannot support is
 * STATUS_INVALID_PARAMETER, a bad allocation-list index or an absent allocation is
 * STATUS_INVALID_HANDLE, and anything structurally wrong in the buffer is
 * STATUS_ILLEGAL_INSTRUCTION. A format pair that would need a channel conversion the DDI cannot
 * ask for is STATUS_GRAPHICS_CANNOTCOLORCONVERT, as the Present producer already answers. */
enum bc250_gdi_refusal {
    Bc250GdiOk = 0,
    Bc250GdiSkip,           /* DXGK_GDIOP_ESCAPE: "Driver ignores this command" */
    Bc250GdiBadOpCode,
    Bc250GdiBadRop,         /* INVALID, or ROP3 without SupportAllBltRops */
    Bc250GdiBadMode,        /* a stretch mode or mirror bit this driver did not advertise */
    Bc250GdiBadIndex,       /* an allocation-list index out of range, or an absent allocation */
    Bc250GdiBadSurface,     /* geometry, pitch or type the driver cannot address */
    Bc250GdiBadFormat,      /* source and destination channel order differ */
    Bc250GdiBadRect,        /* a rectangle that is not well ordered, or empty where it may not be */
    Bc250GdiBadGamma,       /* the gamma row or the lookup allocation's shape */
    Bc250GdiBadSameSurface, /* one allocation twice, for an operation whose No*SameBitmap* cap is set */
    Bc250GdiRefusals
};

/* What the command stream does with an admitted command. COPY and FILL are exactly representable
 * by the CP's DMA_DATA engine and are byte operations with no arithmetic, so they are emitted
 * directly; everything else needs a per-pixel kernel. */
enum bc250_gdi_work {
    Bc250GdiWorkNone = 0,
    Bc250GdiWorkCopy,       /* BITBLT, SRCCOPY, equal extents, one channel order: DMA_DATA copy */
    Bc250GdiWorkFill,       /* COLORFILL, PATCOPY: DMA_DATA fill from an immediate dword */
    Bc250GdiWorkKernel,     /* a compute dispatch; Kernel says which */
    /* A BITBLT whose source and destination are the same pixels of one allocation (BD-306): SRCCOPY,
     * SRCAND and SRCOR leave every destination word as it is (S = D, and D & D = D | D = D), so the
     * item draws nothing and emits nothing. SRCINVERT is not a no-op (D ^ D = 0) and is a kernel. */
    Bc250GdiWorkSkip
};

/* The kernels, one per arithmetic class. Numbered, not derived from the opcode, because BITBLT and
 * COLORFILL split by ROP and STRETCHBLT shares its kernel with the stretching forms of the other
 * blits. The names are the entry points in gdi_kernels.cl. */
enum bc250_gdi_kernel {
    Bc250GdiKernelNone = 0,
    Bc250GdiKernelBitBltRop,        /* gdi_bitblt_rop:   SRCINVERT/SRCAND/SRCOR, equal extents */
    Bc250GdiKernelColorFillRop,     /* gdi_colorfill_rop */
    Bc250GdiKernelAlphaBlend,       /* gdi_alphablend,     with or without stretch */
    Bc250GdiKernelStretchBlt,       /* gdi_stretchblt:     a point resample, any ROP-free copy */
    Bc250GdiKernelTransparentBlt,   /* gdi_transparentblt, with or without stretch */
    Bc250GdiKernelClearTypeBlend,   /* gdi_cleartypeblend */
    Bc250GdiKernelBitBltOrdered,    /* gdi_bitblt_ordered: one surface, overlapping blocks, any ROP */
    Bc250GdiKernels
};

/* One admitted sub-rectangle, ready to be turned into packets or dispatched. Offsets are byte
 * offsets inside their allocations and are proved to lie inside Bytes for every row the item
 * names, including the last.
 *
 * The source mapping is held as the four extents of the contract's own formula rather than as a
 * step, because the formula is exact rational arithmetic and a fixed-point step is not:
 *     Xs = truncate((Xd - DstRect.left + 0.5) * Ws/Wd + SrcRect.left)
 *        = SrcLeft + (2*(Xd - DstLeft0) + 1) * Ws / (2*Wd)       (integers, exact)
 * where DstLeft0 is the ORIGINAL DstRect.left and not this sub-rectangle's left edge, so a
 * clipped sub-rectangle samples the same source pixels it would have without the clip.
 * Bc250GdiSourceX/Y evaluate it; the host test checks them against a double-precision oracle.
 */
typedef struct BC250_GDI_ITEM {
    unsigned int DstLeft, DstTop, DstWidth, DstHeight;
    unsigned long long DstOffset;        /* byte offset of (DstLeft, DstTop) */
    unsigned int DstPitch;

    unsigned long long SrcBase;          /* byte offset of the source surface origin (0,0) */
    unsigned int SrcPitch;
    int DstLeft0, DstTop0;               /* the command's DstRect origin */
    int SrcLeft, SrcTop;                 /* the command's SrcRect origin */
    unsigned int Ws, Wd, Hs, Hd;         /* the command's source and destination extents */
    unsigned int Stretch;                /* 0 when Ws==Wd and Hs==Hd: a plain translation */
    /* The translated source origin and the row stride of the copy, valid when Stretch is 0. */
    unsigned long long SrcOffset;
    unsigned int RowBytes;

    /* ClearTypeBlend only. */
    unsigned long long AlphaOffset;      /* byte offset of the alpha pixel under (DstLeft, DstTop) */
    unsigned int AlphaPitch;
    unsigned long long GammaOffset;      /* byte offset of the selected gamma row */
    unsigned int GammaValid;

    unsigned int Work;                   /* bc250_gdi_work */
    unsigned int Kernel;                 /* bc250_gdi_kernel */

    /* BITBLT inside one allocation (BD-306). Same is 1 when the source and the destination are one
     * allocation. Ddx and Ddy are the command's translation, destination minus source, in pixels.
     * Ordered is 1 when the source block of this item meets its destination block and they are not
     * the same block: the item must then run in the bands of gdi_pixel.h (Bc250GdiBand*), as an
     * engine copy with a CP_SYNC between bands or as gdi_bitblt_ordered, and never as an ordinary
     * dispatch, whose work items run in no order. */
    unsigned int Same, Ordered;
    int Ddx, Ddy;
} BC250_GDI_ITEM;

/* Whether this driver image can perform EVERY operation of DXGK_RENDERKM_OPERATION, which is what
 * DXGK_PRESENTATIONCAPS.SupportKernelModeCommandBuffer promises: the structure has no "cannot" bit
 * for an individual operation, so a driver that sets the bit is sent all seven and DxgkDdiRenderGdi
 * has no way to refuse one (its return table bugchecks on any status but STATUS_SUCCESS).
 *
 * The answer is the presence of the seven gfx1013 kernels of gdi_kernels.cl in this driver image, so
 * the function lives beside them in gdi_dispatch.c and reads the generated table rather than a
 * constant: an image that lost a kernel answers 0, the capability bit stays clear, and the caps
 * answer is byte for byte what the release before this one gave. It is a function and not a #if so
 * that the gate, the capability and the log line all read the same fact at a start. */
int Bc250GdiKernelsPresent(void);

/* Whether an opcode reads a source allocation at all: BITBLT, ALPHABLEND, STRETCHBLT and
 * TRANSPARENTBLT do, COLORFILL, ESCAPE and CLEARTYPEBLEND do not. Exported because the caller
 * resolves the allocation-list slots a command names and must agree with the admission about which
 * ones those are. 0 for an opcode outside the table. */
int Bc250GdiOpHasSource(unsigned int OpCode);

/* The pitch that addresses a surface in this command: the DDI's member for the two CPU-visible
 * types, the allocation's own for every other type. "Pitch should be ignored for other allocation
 * types" (the BITBLT Remarks). 0 means the pair is not addressable and the caller refuses. */
unsigned int Bc250GdiEffectivePitch(const BC250_GDI_SURFACE* Surface, unsigned int DdiPitch);

/* Admission of one command against its allocation list. Surfaces is indexed by allocation-list
 * index and Count is AllocationListSize. Nothing is written on a refusal. */
int Bc250GdiAdmitOp(const BC250_GDI_OP* Op, const BC250_GDI_SURFACE* Surfaces, unsigned int Count);

/* The plan of one sub-rectangle of an admitted command. SubRect is in destination coordinates and
 * must lie inside the destination surface, which the DDI guarantees and this checks. Returns a
 * bc250_gdi_refusal; Bc250GdiOk with Item->DstWidth 0 means the rectangle is empty after clipping
 * to DstRect, which is not an error and emits nothing. */
int Bc250GdiPlanItem(const BC250_GDI_OP* Op, const BC250_GDI_SURFACE* Surfaces, unsigned int Count,
                     const BC250_GDI_RECT* SubRect, BC250_GDI_ITEM* Item);

/* Turn an engine item into the kernel item of the same operation, for the one caller that needs a
 * bounded cost: gdi_batch.c, when the rows of a Bc250GdiWorkCopy or Bc250GdiWorkFill item would
 * spend the capacity the sub-rectangles behind it are owed. The arithmetic is the same operation,
 * so the choice is an optimisation and never a change of what is drawn:
 *
 *   - a BITBLT copy is SRCCOPY, which gdi_bitblt_rop performs ("Dst = Src");
 *   - a 1:1 STRETCHBLT copy is the point resample of gdi_stretchblt at Ws == Wd and Hs == Hd;
 *   - a COLORFILL fill is PATCOPY, which gdi_colorfill_rop performs ("Dst = Color").
 *
 * An Ordered item (a BITBLT inside one allocation whose source and destination blocks meet) becomes
 * gdi_bitblt_ordered and never gdi_bitblt_rop: the work items of an ordinary dispatch run in no
 * order and could write a pixel before another work item reads it. Every other same-surface item
 * has disjoint source and destination blocks, or the same block, and is safe in any order.
 * Returns 0 for anything else, leaving Item alone. An item that already is a kernel item is left
 * as it is and answers 1.
 */
int Bc250GdiItemToKernel(const BC250_GDI_OP* Op, BC250_GDI_ITEM* Item);

/* The order of the sub-rectangles of a BITBLT inside one allocation (BD-306). Each item is done in
 * bands (gdi_pixel.h), but two items of one command can also meet: item i can write pixels that
 * item j reads. j must then run before i, because the copy must read every source pixel before it
 * writes any destination pixel. CDD gives the sub-rectangles of a scroll in such an order already
 * (it enumerates the clip region with a direction); this function does not depend on that. It
 * writes into Order[0..Count) the order to visit Subs in, and returns
 *   1  the given order is safe, and Order is 0, 1, 2, ...;
 *   2  another order was needed, and Order holds it;
 *   0  no order of whole items is safe, or Count is above BC250_GDI_ORDER_LIMIT, or Work is too
 *      small, or the arguments are invalid. Order is then 0, 1, 2, ... (when Order can hold it)
 *      and the caller counts it.
 * Any command that is not a same-surface BITBLT answers 1. The order between items that do not
 * meet is unchanged, and the items of one command have disjoint destinations, so no
 * write-after-write order exists between them.
 *
 * Any Count up to BC250_GDI_ORDER_LIMIT is ordered. The caller gives the work space: Work must be
 * 8-byte aligned and hold BC250_GDI_ORDER_BYTES(Count) bytes (the clipped rectangles, a count of
 * waiting predecessors, the items sorted by top edge and a bit per item; about 20 bytes per item).
 * The function allocates nothing, so the caller decides where the space comes from and what a
 * failed allocation does. The edges are not stored: each is found again when an item is placed,
 * which keeps the space linear in Count. A query looks only at the blocks whose top edge is inside
 * the tallest block's height of it, so strips and cells cost about Count * log(Count); the worst
 * case (one tall block, or blocks that cross) stays below 2 * Count * Count rectangle tests. */
#define BC250_GDI_ORDER_LIMIT 65535u
#define BC250_GDI_ORDER_BYTES(Count) \
    ((unsigned int)(Count) * 16u + (((unsigned int)(Count) * 2u + 7u) & ~7u) * 2u + \
     (((unsigned int)(Count) + 63u) / 64u) * 8u)
int Bc250GdiSameSurfaceOrder(const BC250_GDI_OP* Op, const BC250_GDI_RECT* Subs, unsigned int Count,
                             unsigned short* Order, void* Work, unsigned int WorkBytes);

/* The contract's destination-to-source transform, exactly. Xd and Yd are absolute destination
 * coordinates. Both are total: with Ws==Wd they reduce to the translation the BITBLT Remarks give. */
int Bc250GdiSourceX(const BC250_GDI_ITEM* Item, int Xd);
int Bc250GdiSourceY(const BC250_GDI_ITEM* Item, int Yd);

/* The command-buffer walk's arithmetic, apart from the field reads, so that the one place a
 * malformed buffer can overrun is host-tested. CommandBytes is the current command's CommandSize
 * and Offset its start; *Next is Offset + CommandBytes. 0 means the buffer does not hold this
 * command: a size below the minimum, a size that is not a multiple of four, or an end past
 * BufferBytes. MinBytes is the fixed size of this command's opcode, which gdi_walk.c passes from
 * the WDK's own layout (Bc250GdiOpMinBytes). */
int Bc250GdiWalkStep(unsigned int BufferBytes, unsigned int Offset, unsigned int CommandBytes,
                     unsigned int MinBytes, unsigned int* Next);

/* One command's structure, as both passes of RenderGdi must read it. The pass which counts
 * sub-rectangles and the pass which translates them walk the same buffer, so a command the
 * translation drops may not be counted either: one malformed SubCount would otherwise raise the
 * budget of the whole call, and a call whose budget cannot be guaranteed draws nothing. That is a
 * total loss built out of one bad command, which review r2 of 2026-10-14 found.
 *
 * The count that comes out of this is therefore bounded by the command buffer itself. A command
 * carries its own sub-rectangle array (DXGK_RENDERKM_COMMAND.CommandSize, d3dkmddi.md:27128 and
 * :27169), so an admitted command of L bytes offers at most (L - HeaderBytes) / RectBytes of them.
 * The floor is the header and not the fixed part, because the array may overlap the fixed part: a
 * producer inside dxgkrnl builds an 80-byte BitBlt whose pSubRects points at its own embedded
 * DstRect (docs/design/gdi-hw-accel.md, "The second producer, and the shape it builds"). Such a
 * command is read safely, because the array still lies inside the command, and it is admitted.
 *
 * The two stages of this record are the order of gdi_walk.h, and the split is not decoration: the
 * sizes are checked before any field of the body exists. Bc250GdiCommandSize reads BufferBytes,
 * Offset, CommandBytes, MinBytes and HeaderBytes, which come from the header and the opcode alone.
 * Bc250GdiCommandRects reads the rest, which the caller may fill in only after the first stage has
 * said yes.
 *
 * Base and First are addresses and not offsets, because an array outside the command buffer must
 * not become an offset first. RectBytes is sizeof(RECT), MinBytes the fixed part of this opcode's
 * command and HeaderBytes the fixed part of DXGK_RENDERKM_COMMAND itself, all passed from the WDK's
 * own layout by the caller. Escape and HaveRects are field reads of the caller: the opcode table
 * and the sub-rectangle pointer are WDK types, which this header does not have. */
typedef struct _BC250_GDI_CMD_VIEW {
    unsigned int BufferBytes;       /* the whole command buffer */
    unsigned int Offset;            /* this command's start in it */
    unsigned int CommandBytes;      /* its CommandSize */
    unsigned int MinBytes;          /* the fixed part of this opcode's command */
    unsigned int HeaderBytes;       /* the fixed part of DXGK_RENDERKM_COMMAND, before the union */
    unsigned int SubCount;          /* its sub-rectangle count, as the command states it */
    unsigned int RectBytes;         /* sizeof(RECT) */
    unsigned long long Base;        /* the command buffer's address */
    unsigned long long First;       /* the sub-rectangle array's address */
    int Escape;                     /* the command is an escape, which this driver does not run */
    int HaveRects;                  /* the sub-rectangle pointer is not null */
} BC250_GDI_CMD_VIEW;

#define BC250_GDI_CMD_STOP 0        /* the buffer does not hold this command: both passes stop */
#define BC250_GDI_CMD_SKIP 1        /* walkable, paints nothing, and counts nothing */
#define BC250_GDI_CMD_DRAW 2        /* walkable, and SubCount sub-rectangles lie inside it */

#define BC250_GDI_WHY_MALFORMED 0   /* STOP: the size is not one the buffer holds */
#define BC250_GDI_WHY_ESCAPE 1      /* SKIP: an escape */
#define BC250_GDI_WHY_EMPTY 2       /* SKIP: no sub-rectangle at all */
#define BC250_GDI_WHY_OUTSIDE 3     /* SKIP: the array is not inside the command */
#define BC250_GDI_WHY_DRAW 4        /* DRAW */

/* Stage 0: the command buffer holds a command header at Offset, so OpCode and CommandSize may be
 * read. Nothing of the command may be read before this answers 1. */
int Bc250GdiHeaderFits(unsigned int BufferBytes, unsigned int Offset, unsigned int HeaderBytes);

/* Stage 1: the size of this command, from the header and the opcode. 1 means the whole command,
 * fixed part included, lies inside the buffer, and *Next is the offset of the command behind it.
 * 0 is BC250_GDI_CMD_STOP with *Why set, and then no field of the body may be read. */
int Bc250GdiCommandSize(const BC250_GDI_CMD_VIEW* View, unsigned int* Next, unsigned int* Why);

/* Stage 2: what the decoded body says about the sub-rectangle array. BC250_GDI_CMD_SKIP or _DRAW,
 * never _STOP: the walk continues either way, because stage 1 has already found the next command. */
int Bc250GdiCommandRects(const BC250_GDI_CMD_VIEW* View, unsigned int* Why);

/* MultipassOffset, packed as the Supporting Kernel-Mode Command Buffers page suggests: the high 16
 * bits are the index of the command being translated and the low 16 bits the number of
 * sub-rectangles of it already done. A command with more than 65535 sub-rectangles, or a buffer
 * with more than 65535 commands, cannot be resumed and is refused rather than silently truncated.
 *
 * NOTHING CALLS THIS TODAY, and that is deliberate. DXGKARG_RENDERGDI carries the field, but the
 * only status that asks the operating system for another DMA buffer,
 * STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER, is not in DxgkDdiRenderGdi's return table, where every
 * value but STATUS_SUCCESS bugchecks. gdi_batch.h guarantees one call in one buffer instead. The
 * packing stays because it is the resume state a multipass experiment would need, and it is
 * host-tested either way.
 */
#define BC250_GDI_PASS_MAX 0xFFFFu
unsigned int Bc250GdiPackPass(unsigned int Command, unsigned int SubRect);
unsigned int Bc250GdiPassCommand(unsigned int Pass);
unsigned int Bc250GdiPassSubRect(unsigned int Pass);

#endif
