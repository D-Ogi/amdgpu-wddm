/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Emit a Rust 2021 library that checks its layout against the C compiler. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "../sensor_snapshot.h"

/* Every byte, including any alignment gap at the end, must be a named field. */
#define FIELD_BYTES(type, name) + sizeof(type)
typedef char SensorSnapshotNoImplicitPadding[
    (0 BC250_SENSOR_FIELDS(FIELD_BYTES)) == sizeof(BC250_SENSOR_SNAPSHOT) ? 1 : -1];
#undef FIELD_BYTES

/* Freeze the v1 offsets independently of the generated Rust declaration.
 * The cache test also checks every data word against its original slot. */
#define V1_SLOT(name, offset) typedef char V1_##name[offsetof(BC250_SENSOR_SNAPSHOT, name) == (offset) ? 1 : -1]
V1_SLOT(Magic, 0);
V1_SLOT(Command, 4);
V1_SLOT(Status, 8);
V1_SLOT(NtStatus, 12);
V1_SLOT(AbiVersion, 16);
V1_SLOT(Size, 20);
V1_SLOT(Valid, 24);
V1_SLOT(TableStale, 28);
V1_SLOT(AdapterLuid, 32);
V1_SLOT(Epoch, 40);
V1_SLOT(Sequence, 48);
V1_SLOT(CopyTime, 56);
V1_SLOT(ClockTime, 64);
V1_SLOT(TableTime, 72);
V1_SLOT(GfxMHz, 80);
V1_SLOT(FclkMHz, 84);
V1_SLOT(TableGfxMHz, 88);
V1_SLOT(AverageGfxMHz, 92);
V1_SLOT(AverageFclkMHz, 96);
V1_SLOT(SocMHz, 100);
V1_SLOT(MemoryMHz, 104);
V1_SLOT(ActivityCenti, 108);
V1_SLOT(GfxTempCentiC, 112);
V1_SLOT(SocTempCentiC, 116);
V1_SLOT(SkinTempCentiC, 120);
V1_SLOT(ThrottlerStatus, 124);
V1_SLOT(SocketMilliwatts, 128);
V1_SLOT(AverageSocketMilliwatts, 132);
V1_SLOT(ApuMilliwatts, 136);
V1_SLOT(StapmOpnWatts, 140);
V1_SLOT(StapmCurrentWatts, 144);
V1_SLOT(GfxLimitMHz, 148);
V1_SLOT(CpuLimitMHz, 152);
V1_SLOT(MetricsCounter, 156);
#undef V1_SLOT

#define RUST_TYPE_uint32_t "u32"
#define RUST_TYPE_uint64_t "u64"
#define RUST_FIELD(type, name) puts("    pub " #name ": " RUST_TYPE_##type ",");
#define RUST_OFFSET(type, name) \
    printf("    assert!(core::mem::offset_of!(SensorSnapshot, " #name ") == %zu);\n", \
           offsetof(BC250_SENSOR_SNAPSHOT, name));

int main(void)
{
    puts("#[repr(C)]");
    puts("#[allow(non_snake_case)]");
    puts("pub struct SensorSnapshot {");
    BC250_SENSOR_FIELDS(RUST_FIELD)
    puts("}");
    puts("const _: () = {");
    printf("    assert!(core::mem::size_of::<SensorSnapshot>() == %zu);\n",
           sizeof(BC250_SENSOR_SNAPSHOT));
    printf("    assert!(core::mem::align_of::<SensorSnapshot>() == %zu);\n",
           (size_t)__alignof(BC250_SENSOR_SNAPSHOT));
    BC250_SENSOR_FIELDS(RUST_OFFSET)
    puts("};");
    return fflush(stdout) != 0 || ferror(stdout);
}
