/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* A Nagi adapter inventory from one start. The file is little endian.
 * The input structures are in memory only. Do not write their object bytes.
 *
 * Offset  Size  Field
 *      0     4  "NAGI"
 *      4     2  Format version (1)
 *      6     2  Header size in bytes
 *      8     4  File size in bytes, including the end record
 *     12     4  ResourceBytes
 *     16     4  ImageBytes
 *     20     4  BlockCount
 *     24     8  Attempt
 *     32     8  Time100ns
 *     40     8  MemoryBytes
 *     48     8  ImageAt
 *     56     8  DriverVersion, four 16-bit numbers in display order
 *     64     4  StartStatus
 *     68     8  Vendor, Device, SubVendor, SubDevice (16 bits each)
 *     76     4  Revision, IpVersion, BaseBytes, Recorded (one byte each)
 *     80     4  DriverStamp (PE TimeDateStamp)
 *     84     4  DriverBytes (PE SizeOfImage)
 *
 * The Windows resource list, IP image and block records follow in that
 * order, without padding. A block has 12 bytes in the field order below.
 * The last eight bytes hold "DONE" and CRC-32 (as in zlib) of all bytes
 * up to and including "DONE". Write only the returned number of bytes. */
#ifndef NAGI_INVENTORY_REPORT_H
#define NAGI_INVENTORY_REPORT_H

#define NAGI_REPORT_HEADER_BYTES 88u
#define NAGI_REPORT_BLOCK_BYTES  12u
#define NAGI_REPORT_END_BYTES     8u
#define NAGI_REPORT_MAX_RESOURCES 65536u /* bytes */
#define NAGI_REPORT_MAX_IMAGE     10240u
#define NAGI_REPORT_MAX_BLOCKS      256u
#define NAGI_REPORT_MAX_BYTES (NAGI_REPORT_HEADER_BYTES + NAGI_REPORT_MAX_RESOURCES + \
                               NAGI_REPORT_MAX_IMAGE + NAGI_REPORT_MAX_BLOCKS * NAGI_REPORT_BLOCK_BYTES + \
                               NAGI_REPORT_END_BYTES)

enum {
    NAGI_REPORT_UNKNOWN = 0,
    NAGI_REPORT_PRESENT = 1,
    NAGI_REPORT_HARVESTED = 2
};

typedef struct _NAGI_INVENTORY_BLOCK {
    unsigned Version;       /* Full version including variant and sub-revision */
    unsigned short HwId;
    unsigned short At;      /* Byte offset of the eight-byte record in Image */
    unsigned char Die;
    unsigned char Instance;
    unsigned char Bases;    /* All bases follow the record in Image */
    unsigned char Harvest;  /* Effective state, independent of the version */
} NAGI_INVENTORY_BLOCK;

typedef struct _NAGI_INVENTORY_INPUT {
    unsigned long long Attempt;    /* Begin of the recording, or Time100ns when there is none */
    unsigned long long Time100ns;  /* Windows system time, UTC */
    unsigned long long MemoryBytes;
    unsigned long long ImageAt;    /* Byte offset from the start of video memory */
    unsigned short DriverVersion[4];
    unsigned StartStatus;          /* Exact NTSTATUS bits, including a planned stop */
    unsigned short Vendor, Device, SubVendor, SubDevice;
    unsigned char Revision;
    unsigned char IpVersion;
    unsigned char BaseBytes;       /* 4 or 8 */
    unsigned char Recorded;        /* 1 if Attempt comes from the access recorder */
    unsigned DriverStamp, DriverBytes;
    const void* Resources;         /* All bytes of x64 TranslatedResourceList, including interrupts */
    unsigned ResourceBytes;
    const unsigned char* Image;    /* Checked discovery image, without unused tail */
    unsigned ImageBytes;
    const NAGI_INVENTORY_BLOCK* Blocks;
    unsigned BlockCount;
} NAGI_INVENTORY_INPUT;

typedef enum _NAGI_REPORT_RESULT {
    NAGI_REPORT_OK = 0,
    NAGI_REPORT_NO_DATA,
    NAGI_REPORT_TOO_LONG,
    NAGI_REPORT_TOO_SMALL,
    NAGI_REPORT_INVALID
} NAGI_REPORT_RESULT;

/* Supply separate, stable input, output and Written storage. Use the checked
 * discovery table and the exact size of the Windows list. The packer does
 * not parse OS structures. On error the buffer stays intact and *Written
 * is zero. No allocation, I/O or WDK calls. */
NAGI_REPORT_RESULT NagiInventoryReportPack(const NAGI_INVENTORY_INPUT* Input, void* Buffer,
                                            unsigned Capacity, unsigned* Written);

#endif
