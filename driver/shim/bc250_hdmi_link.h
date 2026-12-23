/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Same-timing DVI -> HDMI conversion on an already powered DCN201 DIG0 link.
 * No PHY/PLL writes, no timing writes, no hot-plug. The caller owns PnP lifetime
 * and excludes flips. Failure requires Restore, even if the final write failed. */
#ifndef BC250_HDMI_LINK_H
#define BC250_HDMI_LINK_H
#include "bc250_atom.h"
#include "bc250_hdr_packet.h"

#define BC250_HDMI_LINK_REGS 48u
#define BC250_HDMI_SLOT_FREESYNC_SPD 4u
#define BC250_HDMI_SLOT_HDR_DRM      5u
#define BC250_HDMI_SLOT_VTEM         6u
struct BC250_HDMI_PREFLIGHT;
typedef struct BC250_HDMI_RESTORE_DETAIL {
    uint32_t Valid, Operation, Register, Wanted, Readback, Mask, ReadbackValid;
} BC250_HDMI_RESTORE_DETAIL;
typedef struct BC250_HDMI_LINK {
    BC250_ATOM_CALLBACKS Io;
    uint32_t Offset[BC250_HDMI_LINK_REGS], Before[BC250_HDMI_LINK_REGS];
    unsigned Count, Dirty, PacketDirty, Active, PacketAdmitted;
    unsigned Packet4Dirty, Packet4Admitted;
    unsigned Packet5Dirty, Packet5Admitted;
    unsigned Packet6Dirty, Packet6Admitted;
    uint32_t FailureRegister, RestoreRegister;
    uint32_t FailureOperation, FailureWanted, FailureReadback, FailureMask;
    int Error;
    BC250_ATOM_RESULT Atom;
    /* Private to the shadow evaluator. Live Start always resets this pointer. */
    struct BC250_HDMI_PREFLIGHT* Shadow;
    /* First restore failure, retained across retries separately from Start.
     * Readback is meaningful only when ReadbackValid is nonzero. */
    BC250_HDMI_RESTORE_DETAIL RestoreFailure;
    /* Runtime stream failure, retained across Restore. Operations 1..6 match
     * the register failures. Operation 7 is invalid arguments (no readback);
     * operation 8 reports software Dirty, with Register=0. */
    BC250_HDMI_RESTORE_DETAIL StreamFailure;
    /* 1 admission, 2 route, 3 mute, 4 attributes, 5 RAM power, 6 AVI/DRM, 7 unmute, 8 live HDR update. */
    uint32_t StreamStage;
} BC250_HDMI_LINK;

/* Direct callbacks use DWORD offsets, like ATOM. Allowed is independently
 * enforced here and again by the hardware wrapper. No parameter selects a register. */
int Bc250HdmiLinkAllowed(uint32_t dword, int write);
/* Exhaustive generated policy; unknown fields are not evidence of writability. */
typedef struct BC250_HDMI_FIELD_POLICY {
    uint32_t Register, Configuration, Command, Status, Unknown, PacketData;
} BC250_HDMI_FIELD_POLICY;
const BC250_HDMI_FIELD_POLICY *Bc250HdmiLinkPolicy(uint32_t dword);
unsigned Bc250HdmiLinkPolicyCount(void);
const BC250_HDMI_FIELD_POLICY *Bc250HdmiLinkPolicyAt(unsigned index);

#define BC250_HDMI_SNAPSHOT_REGS 32u
#define BC250_HDMI_PREFLIGHT_REFUSALS 64u
typedef struct BC250_HDMI_SNAPSHOT_ENTRY {
    uint32_t Register, Value;
    int Status; /* zero only after a successful read; unreadable is never zero data */
} BC250_HDMI_SNAPSHOT_ENTRY;
typedef struct BC250_HDMI_SNAPSHOT {
    unsigned Count, Complete;
    BC250_HDMI_SNAPSHOT_ENTRY Entries[BC250_HDMI_SNAPSHOT_REGS];
} BC250_HDMI_SNAPSHOT;
typedef struct BC250_HDMI_REFUSAL {
    uint32_t Register, Operation, Wanted, Before, Mask;
} BC250_HDMI_REFUSAL;
typedef struct BC250_HDMI_PREFLIGHT {
    unsigned Complete, Fatal, Count, Events, Overflow;
    unsigned Reads, Writes, DelayUs;
    uint64_t ElapsedUs;
    BC250_HDMI_REFUSAL Refusals[BC250_HDMI_PREFLIGHT_REFUSALS];
    BC250_HDMI_REFUSAL Last;
    BC250_ATOM_RESULT Atom;
} BC250_HDMI_PREFLIGHT;
/* Captures configuration/control registers and read-only entry prerequisites,
 * including each read failure. Indexed packet data is not configuration and
 * has no immediate-readback guarantee in the imported AMD sequence.
 * No write or delay callback is invoked. Caller excludes concurrent owners. */
int Bc250HdmiLinkSnapshot(const BC250_ATOM_CALLBACKS* io,BC250_HDMI_SNAPSHOT* snapshot);
size_t Bc250HdmiLinkShadowSize(void);
/* Runs the same Start sequence against a private sampled register model.
 * No live callbacks are accepted. Policy refusals are collected while following
 * the intended writes; that counterfactual path is diagnostic, not admission.
 * A zero return requires a complete path and no refusals, overflow or fatal
 * error. It does not prove hardware command completion or replace live checks.
 * All workspace and result storage belongs to the caller, normally nonpaged pool. */
int Bc250HdmiLinkPreflight(const BC250_HDMI_SNAPSHOT* snapshot,
    const BC250_ATOM_IMAGE* image,BC250_ATOM_PLAN* plan,void* atomWorkspace,size_t atomBytes,
    void* shadowWorkspace,size_t shadowBytes,uint32_t pixelKHz,unsigned width,unsigned height,
    unsigned htotal,unsigned vtotal,BC250_HDMI_PREFLIGHT* result);
int Bc250HdmiLinkStart(BC250_HDMI_LINK *link, const BC250_ATOM_CALLBACKS *io,
    const BC250_ATOM_IMAGE *image, BC250_ATOM_PLAN *plan, void *workspace,
    size_t workspaceSize, uint32_t pixelKHz, unsigned width, unsigned height,
    unsigned htotal, unsigned vtotal);
int Bc250HdmiLinkRestore(BC250_HDMI_LINK *link);
/* Runtime cold modeset: outer owner selects DIG0 HDMI/FE0 with peer disabled.
 * TX may still be disabled; Bc250HdmiStreamProgramEx programs RGB 8/10 bpc
 * attributes, sRGB/BT.2020 AVI (slot 0), optional CTA-861.3 DRM InfoFrame
 * (slot 5), and leaves AVMUTE asserted. Active packet 0 or 5 can be retired
 * only with TX and OTG stopped. Their stopped controls form the restore
 * baseline; former RAM is not sampled or replayed. Slots 1..4 and 6..7 remain
 * untouched. Only controls are restored on exit; a previous HDMI mode must
 * rebuild its AVI/DRM from that mode's known timing.
 * Packet data write completion needs hardware validation, not an MMIO echo.
 * No ATOM, PHY, PLL or timing operation is performed by this entry point. */
int Bc250HdmiStreamProgramEx(BC250_HDMI_LINK *link,const BC250_ATOM_CALLBACKS *io,
    uint32_t pixelKHz,unsigned width,unsigned height,unsigned htotal,unsigned vtotal,
    unsigned bpc,int bt2020Rgb,const BC250_HDR_PACKET *hdrDrm);
int Bc250HdmiStreamProgram(BC250_HDMI_LINK *link,const BC250_ATOM_CALLBACKS *io,
    uint32_t pixelKHz,unsigned width,unsigned height,unsigned htotal,unsigned vtotal);
/* Live update (or stop when hdrDrm is NULL) of CTA-861.3 DRM InfoFrame on HDMI
 * generic packet slot 5 of an active HDMI stream. */
int Bc250HdmiStreamUpdateHdr(BC250_HDMI_LINK *link,const BC250_HDR_PACKET *hdrDrm);
/* Live update (or stop when packet is NULL) of VRR packet on HDMI generic
 * packet slot 4 (BC250_HDMI_SLOT_FREESYNC_SPD) or slot 6 (BC250_HDMI_SLOT_VTEM)
 * of an active HDMI stream. Independent of slot 0 (AVI) and slot 5 (HDR DRM). */
int Bc250HdmiStreamUpdateVrr(BC250_HDMI_LINK *link,unsigned slot,const BC250_HDR_PACKET *packet);
/* Unmute only after outer-owner TX enable and plane unblank; hardware TX enable
 * and symclk are checked here. Mute remains valid before/after TX enable. */
int Bc250HdmiStreamMute(BC250_HDMI_LINK *link,int muted);
/* Pure packers, used by the stream and by the known-vector host gate. */
void Bc250HdmiLinkAviEx(unsigned width, unsigned height, unsigned htotal,
    unsigned vtotal, unsigned bpc, int bt2020Rgb, uint8_t header[4], uint8_t payload[32]);
void Bc250HdmiLinkAvi(unsigned width, unsigned height, unsigned htotal,
    unsigned vtotal, uint8_t header[4], uint8_t payload[32]);
#endif
