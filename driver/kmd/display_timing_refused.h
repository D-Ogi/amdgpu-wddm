/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// GitHub #38 (BD-122): a refused inherited timing names its registers in the ring and in the start record, so a
// tester's Code 43 shows which rule of DisplayDecodeTiming refused (OTG0 not enabled, pixel clock not on DP_DTO0,
// active size not the POST size, zero clock) and whether the firmware drove OTG1 instead. Read only: the reads
// DisplayTimingSnapshot already makes, plus OTG1_OTG_CONTROL from the same DCN read table.
#pragma once
#include "display_timing_snapshot.h"

static void DisplayLogRefusedTiming(_Inout_ BC250_DEVICE* Device, NTSTATUS Refusal)
{
    ULONG v[TimingCount], otg1 = 0xFFFFFFFFu;
    NTSTATUS read = STATUS_DEVICE_NOT_READY;

    if (Device->Mmio != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        read = DisplayTimingSnapshot(Device, v);
        if (NT_SUCCESS(read) && !NT_SUCCESS(MmioDcnRead(Device, BC250_REG_DMU_OTG1_OTG_CONTROL, &otg1)))
            otg1 = 0xFFFFFFFFu;
    }
    // The format types: an NTSTATUS and a register value are 32 bits of the type long (%08lX, the status as ULONG);
    // the fields of DXGK_DISPLAY_INFORMATION are UINT (%u).
    if (!NT_SUCCESS(read)) {
        GuardLog("display: inherited timing refused 0x%08lX, post %ux%u, registers not read 0x%08lX", (ULONG)Refusal,
                 Device->Post.Width, Device->Post.Height, (ULONG)read);
        GuardStartDetail(Device, L"timing 0x%08lX post %ux%u registers not read 0x%08lX", (ULONG)Refusal, Device->Post.Width,
                         Device->Post.Height, (ULONG)read);
        return;
    }
    GuardLog("display: inherited timing refused 0x%08lX, post %ux%u pitch %u", (ULONG)Refusal, Device->Post.Width,
             Device->Post.Height, Device->Post.Pitch);
    GuardLog("display: otg0 control %08lX htotal %08lX vtotal %08lX hblank %08lX vblank %08lX il %08lX vtc %08lX",
             v[TimingControl], v[TimingHTotal], v[TimingVTotal], v[TimingHBlank], v[TimingVBlank], v[TimingInterlace],
             v[TimingVTotalControl]);
    GuardLog("display: pixel rate control %08lX dto phase %08lX modulo %08lX reference %08lX, otg1 control %08lX",
             v[TimingPixelControl], v[TimingPhase], v[TimingModulo], v[TimingReference], otg1);
    GuardStartDetail(Device, L"timing 0x%08lX post %ux%u pitch %u otg0 ctl %08lX ht %08lX vt %08lX hb %08lX vb %08lX il %08lX "
                     L"vtc %08lX prc %08lX dto %08lX/%08lX ref %08lX otg1 ctl %08lX",
                     (ULONG)Refusal, Device->Post.Width, Device->Post.Height, Device->Post.Pitch, v[TimingControl],
                     v[TimingHTotal], v[TimingVTotal], v[TimingHBlank], v[TimingVBlank], v[TimingInterlace],
                     v[TimingVTotalControl], v[TimingPixelControl], v[TimingPhase], v[TimingModulo],
                     v[TimingReference], otg1);
}
