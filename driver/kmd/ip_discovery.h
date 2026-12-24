/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The IP discovery table of an AMD GPU: which hardware blocks the chip has, in which versions and at which register
 * bases. The firmware leaves the table near the end of video memory. AMD's own header has the layout
 * (third_party/linux-amdgpu/discovery.h).
 *
 * Pure C and WDK-free, so the host test runs the code of the driver. The input is a copy that inventory.c read from the
 * hardware, and each byte of it can be wrong. Each read of the copy checks the end first, and the first rule that fails
 * ends the check with its name. Nothing here repairs or changes the copy.
 *
 * The rules are those of Linux 7.3 (amdgpu_discovery.c: amdgpu_discovery_init, _table_check, _reg_base_init). Ours are
 * stricter where Linux trusts a number of the table: a length must stay inside the copy, a die and a block inside the
 * IP table, and a version must be one that AMD's header describes. */
#ifndef BC250_IP_DISCOVERY_H
#define BC250_IP_DISCOVERY_H

/* Linux copies this many bytes from this far below the end of video memory (amdgpu_discovery.h, DISCOVERY_TMR_SIZE and
 * DISCOVERY_TMR_OFFSET). */
#define BC250_IP_IMAGE_BYTES     10240u
#define BC250_IP_IMAGE_BELOW_END 65536u

/* Unit A has 38 blocks. A table with more blocks than this is refused, and never cut. */
#define BC250_IP_BLOCKS 256u

typedef enum _BC250_IP_ANSWER {
    BC250_IP_GOOD = 0,
    BC250_IP_MISSING,          /* the copy does not begin with AMD's signature: there is no table */
    BC250_IP_DAMAGED           /* there is a table, and one rule failed (Fault) */
} BC250_IP_ANSWER;

/* Only a checked table of disabled blocks can establish that a block is present. */
enum { BC250_IP_UNKNOWN = 0, BC250_IP_PRESENT = 1, BC250_IP_DISABLED = 2 };

typedef struct _BC250_IP_BLOCK {
    unsigned Version;          /* BC250_IP_VERSION_FULL (asic_ip.h) */
    unsigned short HwId;       /* *_HWID of soc15_hw_ip.h */
    unsigned short At;         /* its record in Image: eight bytes, and the bases behind them */
    unsigned char Die;
    unsigned char Instance;
    unsigned char Bases;       /* how many register bases it has */
    unsigned char Harvest;     /* BC250_IP_UNKNOWN, BC250_IP_PRESENT or BC250_IP_DISABLED */
} BC250_IP_BLOCK;

typedef struct _BC250_IP_TABLE {
    unsigned char Image[BC250_IP_IMAGE_BYTES]; /* the copy; first, so that it can be filled in dwords */
    unsigned Bytes;            /* the length of the image in the copy. The bytes behind it have no meaning. */
    unsigned Version;          /* of the IP table */
    unsigned BaseBytes;        /* the length of one register base in the image: 4 or 8 */
    unsigned Count;            /* of Blocks; 0 unless the answer is BC250_IP_GOOD */
    const char* Fault;         /* the rule that failed, or NULL */
    BC250_IP_BLOCK Blocks[BC250_IP_BLOCKS];    /* in the order of the table */
} BC250_IP_TABLE;

/* Checks Image and fills in the rest. */
BC250_IP_ANSWER Bc250IpTableCheck(BC250_IP_TABLE* Table);

/* Register base Index of a block of a checked table, in dwords. 1 and the base, or 0 when the block has no such base. */
int Bc250IpTableBase(const BC250_IP_TABLE* Table, const BC250_IP_BLOCK* Block, unsigned Index, unsigned* Base);

#endif
