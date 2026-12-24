/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The register BAR of the GPU function: its index in the PCI configuration header and the length that is mapped.
 * driver/kmd/mmio.c maps it under Windows, and tools/efi/core-unlock reaches the same registers through the PCI I/O
 * or the PCI Root Bridge I/O protocol before Windows starts. One definition for both, so the two can never
 * disagree. The index is the dword of the header, not the BarIndex of the PCI I/O protocol: the reference
 * implementation of that protocol counts a 64-bit BAR as one index (tools/efi/core-unlock/src/cu_bar.h). */
#ifndef BC250_MMIO_BAR_H
#define BC250_MMIO_BAR_H
#define BC250_BAR5_INDEX 5
#define BC250_BAR5_LENGTH 0x80000ul
#define BC250_BAR5_MAX_LENGTH 0x1000000ul      /* 16 MiB upper bound for a 32-bit AMD register BAR */
#define BC250_DOORBELL_BAR_INDEX 2
#define BC250_DOORBELL_LENGTH 0x200000ul       /* 2 MiB minimum doorbell BAR (facts M14) */
#define BC250_DOORBELL_MAX_LENGTH 0x4000000ul  /* 64 MiB upper bound (covers 8 MiB Phoenix and newer APUs/dGPUs) */

/* Hardware-format BAR length checks (ADR 0022): power of two within the BAR format range. */
#if defined(_MSC_VER)
#define BC250_MMIO_BAR_INLINE static __inline
#else
#define BC250_MMIO_BAR_INLINE static inline
#endif

BC250_MMIO_BAR_INLINE int Bc250Bar5LengthValid(unsigned long length)
{
    return length >= BC250_BAR5_LENGTH && length <= BC250_BAR5_MAX_LENGTH && (length & (length - 1ul)) == 0ul;
}

BC250_MMIO_BAR_INLINE int Bc250DoorbellLengthValid(unsigned long length)
{
    return length >= BC250_DOORBELL_LENGTH && length <= BC250_DOORBELL_MAX_LENGTH && (length & (length - 1ul)) == 0ul;
}
#endif
