/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The check of the IP discovery table (ip_discovery.h). */
#include <stddef.h>
#include <string.h>
#include "asic_ip.h"
#include "ip_discovery.h"

/* What AMD's header takes from the headers of Linux. The kernel CRT of the WDK has no <stdint.h>. */
#if defined(_KERNEL_MODE)
typedef unsigned char    uint8_t;
typedef unsigned short   uint16_t;
typedef unsigned int     uint32_t;
typedef unsigned __int64 uint64_t;
#else
#include <stdint.h>
#endif
#define LITTLEENDIAN_CPU
#define __packed                                    /* the header sets the packing with a pragma */
#define __counted_by(member)
#define DECLARE_FLEX_ARRAY(type, name) type name[1] /* in a union, where C has no array without a length */
#pragma warning(push)
#pragma warning(disable: 4200 4201 4214)            /* an array without a length, a union without a name, small bit fields */
#include "discovery.h"
#include "soc15_hw_ip.h"
#pragma warning(pop)

/* A record is these eight bytes and then its bases, in each version of the table. */
#define RECORD_BYTES 8u
typedef char Bc250IpRecordBytes[sizeof(ip) == RECORD_BYTES && sizeof(ip_v3) == RECORD_BYTES &&
                                offsetof(ip_v4, base_address) == RECORD_BYTES ? 1 : -1];

/* The only read of the image. End is the length of the part that may be read, never more than the array has. */
static int Take(const BC250_IP_TABLE* Table, unsigned End, unsigned At, void* Out, unsigned Bytes)
{
    if (At > End || Bytes > End - At) return 0;
    memcpy(Out, Table->Image + At, Bytes);
    return 1;
}

static unsigned Sum(const unsigned char* Bytes, unsigned Count)
{
    unsigned i, sum = 0;
    for (i = 0; i < Count; i++) sum += Bytes[i];
    return sum & 0xFFFFu;
}

/* amdgpu_discovery_table_check: the signature of one table, its length and the sum of its bytes. */
static const char* CheckTable(const BC250_IP_TABLE* Table, unsigned Id, const table_info* Info)
{
    union {
        uint32_t signature;                         /* the first field of each table */
        ip_discovery_header ip;
        struct gpu_info_header gpu;                 /* vcn_info_header has the same fields */
        harvest_info_header harvest;
    } head;
    uint32_t expected, length;

    if (!Take(Table, Table->Bytes, Info->offset, &head, Id == IP_DISCOVERY ? sizeof(head.ip) :
              Id == HARVEST_INFO ? sizeof(head.harvest) : sizeof(head.gpu))) return "a table begins behind the end of the image";
    switch (Id) {
    case IP_DISCOVERY: expected = DISCOVERY_TABLE_SIGNATURE; length = head.ip.size; break;
    case GC:           expected = GC_TABLE_ID;               length = head.gpu.size; break;
    case VCN_INFO:     expected = VCN_INFO_TABLE_ID;         length = head.gpu.size; break;
    default:           expected = HARVEST_TABLE_SIGNATURE;   length = sizeof(harvest_table); break;  /* has no field for it */
    }
    if (head.signature != expected) return "a table has another signature";
    if (length > Table->Bytes - Info->offset) return "a table ends behind the end of the image";
    if (Sum(Table->Image + Info->offset, length) != Info->checksum) return "the checksum of a table";
    return NULL;
}

/* The records of one die. End is the end of the IP table. */
static const char* ReadDie(BC250_IP_TABLE* Table, unsigned Die, unsigned At, unsigned End)
{
    die_header head;
    unsigned i;

    if (!Take(Table, End, At, &head, sizeof(head))) return "a die begins behind the end of the IP table";
    if (head.die_id != Die) return "the number of a die";
    At += sizeof(head);
    for (i = 0; i < head.num_ips; i++) {
        BC250_IP_BLOCK* block = &Table->Blocks[Table->Count];
        ip_v3 record;
        unsigned revision;

        if (!Take(Table, End, At, &record, RECORD_BYTES) ||
            record.num_base_address * Table->BaseBytes > End - At - RECORD_BYTES)
            return "a block ends behind the end of the IP table";
        if (Table->Count == BC250_IP_BLOCKS) return "more blocks than this driver holds";
        /* The two high bits of a VCN revision say if the encoder and the decoder work. They are no part of the version,
         * and Linux takes them out as well. The record in the image keeps them. */
        revision = record.hw_id == VCN_HWID ? record.revision & 0x3Fu : record.revision;
        /* Before version 3 the last byte of a record has other fields. */
        block->Version = Table->Version < 3u ? BC250_IP_VERSION(record.major, record.minor, revision)
                                             : BC250_IP_VERSION_FULL(record.major, record.minor, revision, record.variant,
                                                                     record.sub_revision);
        block->HwId = record.hw_id;
        block->At = (unsigned short)At;
        block->Die = (unsigned char)Die;
        block->Instance = record.instance_number;
        block->Bases = record.num_base_address;
        block->Harvest = BC250_IP_UNKNOWN;
        Table->Count++;
        At += RECORD_BYTES + record.num_base_address * Table->BaseBytes;
    }
    return NULL;
}

/* Linux 7.3 amdgpu_discovery_read_from_harvest_table and amdgpu_discovery_get_harvest_info
 * use one mask for all of DMU. Other entries identify an instance of the block.
 * The list has no die number. Do not infer the state on a multi-die chip or one that needs the
 * legacy per-IP bits. The new record's variant bits never say that a block is disabled. */
static void ReadHarvest(BC250_IP_TABLE* Table, unsigned At)
{
    harvest_table disabled;
    unsigned i, n, count, gc = 0;

    if (!At || !Take(Table, Table->Bytes, At, &disabled, sizeof(disabled))) return;
    if (Table->Version <= 2u) {
        for (i = 0; i < Table->Count; ++i) {
            const BC250_IP_BLOCK* block = &Table->Blocks[i];
            if (block->HwId == GC_HWID && block->Instance == 0) gc = block->Version;
        }
        if (gc < BC250_IP_VERSION(10, 2, 0)) return;
    }
    for (count = 0; count < sizeof(disabled.list) / sizeof(disabled.list[0]); ++count) {
        if (!disabled.list[count].hw_id) break;
        if (disabled.list[count].number_instance >= 32u) return;
    }
    for (i = 0; i < Table->Count; ++i) {
        BC250_IP_BLOCK* block = &Table->Blocks[i];
        if (block->Instance >= 32u) continue;
        block->Harvest = BC250_IP_PRESENT;
        for (n = 0; n < count; ++n) {
            if (disabled.list[n].hw_id == block->HwId &&
                (block->HwId == DMU_HWID || disabled.list[n].number_instance == block->Instance)) {
                block->Harvest = BC250_IP_DISABLED;
                break;
            }
        }
    }
}

static const char* ReadBlocks(BC250_IP_TABLE* Table, unsigned At, unsigned Harvest)
{
    ip_discovery_header head;
    unsigned die, end;

    if (!Take(Table, Table->Bytes, At, &head, sizeof(head)) || head.size < sizeof(head))
        return "the length of the IP table";
    end = At + head.size;                           /* inside the image: CheckTable */
    if (head.version > 4u) return "the version of the IP table";
    if (head.num_dies == 0 || head.num_dies > sizeof(head.die_info) / sizeof(head.die_info[0])) return "the number of dies";
    Table->Version = head.version;
    Table->BaseBytes = head.version == 4u && head.base_addr_64_bit ? 8u : 4u;
    for (die = 0; die < head.num_dies; die++) {
        const char* fault;
        if (head.die_info[die].die_offset < At + sizeof(head)) return "a die begins before the end of the table header";
        fault = ReadDie(Table, die, head.die_info[die].die_offset, end);
        if (fault) return fault;
    }
    if (head.num_dies == 1 && (Harvest >= end || Harvest + sizeof(harvest_table) <= At))
        ReadHarvest(Table, Harvest);
    return NULL;
}

static const char* CheckImage(BC250_IP_TABLE* Table)
{
    /* The sum of the image begins behind its own field, which is at the same place in both headers. */
    const unsigned summed = offsetof(binary_header, binary_checksum) + sizeof(uint16_t);
    unsigned id, list = offsetof(binary_header, table_list), tables = TOTAL_TABLES, blocks = 0, harvest = 0;
    binary_header head;

    memcpy(&head, Table->Image, sizeof(head));
    if (head.version_major == 2u) list = sizeof(binary_header_v2);
    else if (head.version_major > 2u) return "the version of the image";
    if (head.binary_size > sizeof(Table->Image) || head.binary_size < (head.version_major == 2u ? list : summed))
        return "the length of the image";
    if (Sum(Table->Image + summed, head.binary_size - summed) != head.binary_checksum) return "the checksum of the image";
    Table->Bytes = head.binary_size;
    if (head.version_major == 2u) {
        binary_header_v2 second;
        memcpy(&second, Table->Image, sizeof(second));
        tables = second.num_tables;
    }

    /* Linux checks these four, and an offset of zero says that the table is not there. The tables behind them have no
     * reader in this driver. */
    for (id = IP_DISCOVERY; id <= VCN_INFO && id < tables; id++) {
        const char* fault;
        table_info info;
        if (!Take(Table, Table->Bytes, list + id * (unsigned)sizeof(info), &info, sizeof(info)))
            return "the list of tables ends behind the end of the image";
        if (info.offset == 0) continue;
        fault = CheckTable(Table, id, &info);
        if (fault) return fault;
        if (id == IP_DISCOVERY) blocks = info.offset;
        if (id == HARVEST_INFO && info.offset >= list + tables * sizeof(info)) harvest = info.offset;
    }
    if (blocks == 0) return "no IP table in the image";
    return ReadBlocks(Table, blocks, harvest);
}

BC250_IP_ANSWER Bc250IpTableCheck(BC250_IP_TABLE* Table)
{
    uint32_t signature;

    Table->Bytes = Table->Version = Table->BaseBytes = Table->Count = 0;
    Table->Fault = NULL;
    memcpy(&signature, Table->Image, sizeof(signature));
    if (signature != BINARY_SIGNATURE) return BC250_IP_MISSING;
    Table->Fault = CheckImage(Table);
    if (!Table->Fault) return BC250_IP_GOOD;
    Table->Count = 0;
    return BC250_IP_DAMAGED;
}

int Bc250IpTableBase(const BC250_IP_TABLE* Table, const BC250_IP_BLOCK* Block, unsigned Index, unsigned* Base)
{
    uint32_t low;                                   /* first in memory, also of a base with 64 bits */

    if (Index >= Block->Bases ||
        !Take(Table, Table->Bytes, Block->At + RECORD_BYTES + Index * Table->BaseBytes, &low, sizeof(low))) return 0;
    /* Of a base with 64 bits, Linux keeps the low 32 and clears the two highest of them: the unit is a dword. */
    *Base = Table->BaseBytes == 8u ? low & 0x3FFFFFFFu : low;
    return 1;
}
