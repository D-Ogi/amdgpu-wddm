/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* access_hook.h - in the lab flavour, each kernel function that touches the hardware goes through access_record.c.
 *
 * The names stay as they are, so no caller changes and the release flavour is the same code as before: there this
 * file is empty. access_record.c reaches a real function as (NAME)(arguments), which the preprocessor leaves alone.
 * bc250kmd.h includes this file last. A source that uses one of the names without bc250kmd.h includes it itself.
 * tools/quality/access_forms.py fails on an access form that is not in this list. */
#ifndef BC250_ACCESS_HOOK_H
#define BC250_ACCESS_HOOK_H

#ifdef AMDGPU_WDDM_LAB_FLAVOUR
UCHAR AccessReadUchar(volatile UCHAR* Register);
ULONG AccessReadUlong(volatile ULONG* Register);
ULONG64 AccessReadUlong64(volatile ULONG64* Register);
void AccessWriteUchar(volatile UCHAR* Register, UCHAR Value);
void AccessWriteUlong(volatile ULONG* Register, ULONG Value);
void AccessWriteUlong64(volatile ULONG64* Register, ULONG64 Value);
UCHAR AccessReadPort(PUCHAR Port);
void AccessWritePort(PUCHAR Port, UCHAR Value);
PVOID AccessMap(PHYSICAL_ADDRESS Physical, SIZE_T Bytes, ULONG Protect);
void AccessUnmap(PVOID Base, SIZE_T Bytes);
ULONG AccessBusData(BUS_DATA_TYPE Type, ULONG Bus, ULONG Slot, PVOID Buffer, ULONG Offset, ULONG Length);
NTSTATUS AccessPhysicalCopy(PVOID Target, MM_COPY_ADDRESS Source, SIZE_T Bytes, ULONG Flags, PSIZE_T Copied);
void AccessStall(ULONG Microseconds);
NTSTATUS AccessSleep(KPROCESSOR_MODE Mode, BOOLEAN Alertable, PLARGE_INTEGER Interval);

#define READ_REGISTER_UCHAR(Register) AccessReadUchar(Register)
#define READ_REGISTER_ULONG(Register) AccessReadUlong(Register)
#define READ_REGISTER_ULONG64(Register) AccessReadUlong64(Register)
#define WRITE_REGISTER_UCHAR(Register, Value) AccessWriteUchar(Register, Value)
#define WRITE_REGISTER_ULONG(Register, Value) AccessWriteUlong(Register, Value)
#define WRITE_REGISTER_ULONG64(Register, Value) AccessWriteUlong64(Register, Value)
#define READ_PORT_UCHAR(Port) AccessReadPort(Port)
#define WRITE_PORT_UCHAR(Port, Value) AccessWritePort(Port, Value)
#define MmMapIoSpaceEx(Physical, Bytes, Protect) AccessMap(Physical, Bytes, Protect)
#define MmUnmapIoSpace(Base, Bytes) AccessUnmap(Base, Bytes)
#define HalGetBusDataByOffset(Type, Bus, Slot, Buffer, Offset, Length) \
    AccessBusData(Type, Bus, Slot, Buffer, Offset, Length)
#define MmCopyMemory(Target, Source, Bytes, Flags, Copied) AccessPhysicalCopy(Target, Source, Bytes, Flags, Copied)
#define KeStallExecutionProcessor(Microseconds) AccessStall(Microseconds)
#define KeDelayExecutionThread(Mode, Alertable, Interval) AccessSleep(Mode, Alertable, Interval)
#endif

#endif /* BC250_ACCESS_HOOK_H */
