/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* access_record.h - the record of every access to the hardware in one driver entry, and its file (lab flavour).
 *
 * ADR 0022 makes three promises that a log line cannot prove: a refused device gets no access at all, the first
 * start on a new GPU writes nothing outside of its list, and a pure move of code leaves the sequence of accesses as
 * it was. access_record.c records the accesses, tools/trace/access_record.py reads the file and compares.
 *
 * The packets of the rings, the queue descriptors and the page tables are memory and not accesses to a register. They
 * are not in the recording, so the proof for a move of the code that writes them needs more than this file.
 *
 * The file is one BC250_ACCESS_HEADER and then Records records. A write is recorded just before it goes out and a read
 * just after it came back, so the records of one thread have its order. Addresses are the CPU addresses that the driver
 * used. The BC250_ACCESS_MAP records give the physical address behind each of them, and the BC250_ACCESS_RANGE records
 * the memory ranges of the device, so the reader can print "BAR5 + offset". Pure C, no includes. */
#ifndef BC250_ACCESS_RECORD_H
#define BC250_ACCESS_RECORD_H

#define BC250_ACCESS_MAGIC 0x43434142u      /* "BACC" */
#define BC250_ACCESS_VERSION 1u
#define BC250_ACCESS_CAPACITY 262144u       /* records of one recording: 8 MB of pool, only while it runs */
#define BC250_ACCESS_MAPS 128u              /* mappings that live at the same time */
#define BC250_ACCESS_RANGES 8u              /* memory ranges of the device that the recordings after a start have */

/* Kind. Address and Value of each one. */
#define BC250_ACCESS_READ 1u                /* register or mapped memory: the CPU address, the value read */
#define BC250_ACCESS_WRITE 2u               /* the CPU address, the value written */
#define BC250_ACCESS_PORT_READ 3u           /* the I/O port, the value read */
#define BC250_ACCESS_PORT_WRITE 4u          /* the I/O port, the value written */
#define BC250_ACCESS_CONFIG_READ 5u         /* the space (DXGK_WHICHSPACE_*) << 32 | offset, the value (Width 0: bytes) */
#define BC250_ACCESS_CONFIG_WRITE 6u        /* the same */
#define BC250_ACCESS_BUS_DATA 7u            /* HalGetBusDataByOffset: the bus data type << 48 | bus << 32 | slot << 16 | */
                                            /* offset, the value. 0xFFFF is a number that does not fit */
#define BC250_ACCESS_MAP 8u                 /* the CPU address (0 = the mapping failed), the physical address. Site 0: the */
                                            /* mapping is older than the recording. Thread, Irql, Processor and Time of */
                                            /* its two records are then the ones of the begin of the recording */
#define BC250_ACCESS_MAP_BYTES 9u           /* the CPU address, the length: the second record of the same mapping */
#define BC250_ACCESS_UNMAP 10u              /* the CPU address, the length */
#define BC250_ACCESS_STALL 11u              /* 0, microseconds of KeStallExecutionProcessor */
#define BC250_ACCESS_SLEEP 12u              /* 0, the interval of KeDelayExecutionThread in 100 ns units */
#define BC250_ACCESS_PHYSICAL_COPY 13u      /* MmCopyMemory: the physical address, the length that the driver asked for, */
                                            /* also when Windows refuses the copy or ends it early */
#define BC250_ACCESS_RANGE 14u              /* the physical address of a memory range of the device, its length. All of */
                                            /* them come again each time that the driver asks Windows for its resources. */
                                            /* Site 0: a recording begins with the ones of the last start, and the ones */
                                            /* that Windows gives in it take their place */
#define BC250_ACCESS_FAILED 15u             /* 0, the NTSTATUS: dxgkrnl refused the map or unmap that this thread recorded */
                                            /* just before */

typedef struct _BC250_ACCESS_RECORD {
    unsigned Thread;                        /* 0 = an interrupt, a DPC, or a thread at device IRQL */
    unsigned char Kind;
    unsigned char Width;                    /* bytes of a read or a write. 0 = more than 8, and Value is the byte count. */
                                            /* Always 0 for the kinds from BC250_ACCESS_MAP on: they have no width */
    unsigned char Irql;                     /* of the code that made the access */
    unsigned char Processor;                /* the lower 8 bits of its number */
    unsigned Time;                          /* microseconds from the begin of the recording */
    unsigned Site;                          /* the return address of the access, from the start of the driver image */
    unsigned long long Address;
    unsigned long long Value;
} BC250_ACCESS_RECORD;

typedef struct _BC250_ACCESS_HEADER {
    unsigned Magic, Version;
    unsigned RecordBytes, Records;
    unsigned Lost;                          /* Not 0: the recording is not complete. The accesses after the buffer was */
                                            /* full, the ones from before the recording that did not end in a second or */
                                            /* more, and the ones that still went on a second or more after its end. A */
                                            /* place that one of those took and did not fill has Kind 0 */
    unsigned MapsLost;                      /* mappings from before the recording that found no place among the */
                                            /* BC250_ACCESS_MAPS, or that dxgkrnl did not unmap, since the load of the */
                                            /* driver. Not 0: a mapping that still lives can be missing here, and its */
                                            /* addresses then have no range */
    unsigned Status;                        /* entry status before the access file write. Start can return a write error. */
    unsigned DriverVersion;
    unsigned ImageStamp, ImageBytes;        /* TimeDateStamp and SizeOfImage of the driver image: which build it was */
    unsigned long long Begin;               /* system time, 100 ns units since 1601 (UTC) */
    char Entry[24];                         /* "add", "start", "stop", "remove", "release" */
} BC250_ACCESS_HEADER;

#endif /* BC250_ACCESS_RECORD_H */
