/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Shared stand-in for ConnectorCecRequest (connector_link.c), for the harnesses
 * that extract the escape dispatcher but not the CEC handler: dcn_observe_test.c
 * and connector_dispatch_test.c.
 *
 * The contract of the production function, which this stand-in keeps:
 *   void ConnectorCecRequest(BC250_DEVICE*, BC250_ESCAPE_CEC*, BOOLEAN Admin, ULONG EscapeFlags)
 * The dispatcher calls it only for BC250_ESCAPE_RUN_CEC and only when the
 * packet is exactly sizeof(BC250_ESCAPE_CEC) bytes, then answers STATUS_SUCCESS;
 * the operation status of the request is in the reply the handler writes.
 * The handler always writes a reply, so the stand-in writes one too: a harness
 * that reads the reply sees a refusal, never the bytes it sent.
 *
 * Include after the harness's own BC250_DEVICE and after bc250kmd_escape.h.
 */
#ifndef BC250_TEST_ESCAPE_CEC_STUB_H
#define BC250_TEST_ESCAPE_CEC_STUB_H

static struct {
    unsigned Calls;                 /* how many times the dispatcher routed a packet here */
    const void* Device;             /* the adapter the dispatcher resolved */
    const void* Data;               /* the packet, which is the caller's buffer */
    BOOLEAN Admin;                  /* the caller's administrator state */
    ULONG EscapeFlags;              /* D3DDDI_ESCAPEFLAGS of the call, as a word */
    ULONG Magic, Command, AbiVersion, Op;   /* what the packet held on arrival */
} TestCec;

static void TestCecReset(void)
{
    memset(&TestCec, 0, sizeof(TestCec));
}

/* CallerAdmin and CallerFlags are the Admin and EscapeFlags parameters of the
   production function. They carry other names here because a harness has its own
   globals of those names, and a parameter that hides one is an error (C4459). */
static void ConnectorCecRequest(BC250_DEVICE* CecDevice, BC250_ESCAPE_CEC* CecData,
    BOOLEAN CallerAdmin, ULONG CallerFlags)
{
    BC250_ESCAPE_CEC* Data = CecData;
    ++TestCec.Calls;
    TestCec.Device = CecDevice;
    TestCec.Data = CecData;
    TestCec.Admin = CallerAdmin;
    TestCec.EscapeFlags = CallerFlags;
    if (!Data) return;
    TestCec.Magic = Data->Magic;
    TestCec.Command = Data->Command;
    TestCec.AbiVersion = Data->AbiVersion;
    TestCec.Op = Data->Op;
    Data->Status = BC250_ESCAPE_STATUS_REFUSED;
    Data->NtStatus = (ULONG)STATUS_INVALID_PARAMETER;
}

#endif /* BC250_TEST_ESCAPE_CEC_STUB_H */
