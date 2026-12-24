/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// Narrow, typed ATOM display commands for a serialized DCN201 DIG0/PHY-A owner.
#pragma once
#include "bc250_atom.h"

enum bc250_link_protocol { BC250_LINK_DP=0, BC250_LINK_DVI=2, BC250_LINK_HDMI=3 };
enum bc250_link_tx_action { BC250_LINK_TX_OFF, BC250_LINK_TX_ON, BC250_LINK_TX_DRIVE };
typedef struct BC250_LINK_ATOM {
    const BC250_ATOM_IMAGE* Image;
    BC250_ATOM_PLAN* Plan;
    void* Workspace;
    size_t WorkspaceSize;
    BC250_ATOM_CALLBACKS Io;
    BC250_ATOM_RESULT Last;
    unsigned Ready,Commands;
    /* Internal execution scope, cleared before returning to the caller. */
    unsigned ClockScope;
} BC250_LINK_ATOM;

// Checks all three table versions and call trees, with no register callbacks.
BC250_ATOM_STATUS Bc250LinkAtomValidate(BC250_LINK_ATOM* Link);
BC250_ATOM_STATUS Bc250LinkAtomReferenceClock(const BC250_ATOM_IMAGE* Image,unsigned* CrystalKhz);
// DP takes 25 MHz to BC250_DP_MAX_PIXEL_KHZ (864 MHz at 10 bpc), TMDS 25 to 300 MHz
// (240 MHz pixel clock at 10 bpc HDMI, 5:4 deep-color ratio). DVI admits 8 bpc only.
BC250_ATOM_STATUS Bc250LinkAtomClockBpc(BC250_LINK_ATOM* Link,unsigned Protocol,unsigned PixelKHz,unsigned Bpc);
BC250_ATOM_STATUS Bc250LinkAtomClock(BC250_LINK_ATOM* Link,unsigned Protocol,unsigned PixelKHz);
// Returns the HDMI TMDS symbol clock in kHz for 8 bpc (1:1) or 10 bpc (5:4), or 0 if invalid/>300 MHz.
unsigned Bc250LinkAtomHdmiSymbolClock(unsigned PixelKHz,unsigned Bpc);
BC250_ATOM_STATUS Bc250LinkAtomTransmitter(BC250_LINK_ATOM* Link,enum bc250_link_tx_action Action,
    unsigned Protocol,unsigned SymbolKHz,unsigned Lanes,unsigned Swing,unsigned PreEmphasis);
// The DP symbol clocks a transmitter call admits, in kHz: RBR, HBR, HBR2, HBR3.
int Bc250LinkAtomDpSymbolClock(unsigned SymbolKHz);
// Rate is DPCD LINK_BW_SET for DP (6, 10, 20, 30) and 0 for TMDS.
BC250_ATOM_STATUS Bc250LinkAtomStreamBpc(BC250_LINK_ATOM* Link,unsigned Protocol,
    unsigned PixelKHz,unsigned Lanes,unsigned Rate,unsigned Bpc);
BC250_ATOM_STATUS Bc250LinkAtomStream(BC250_LINK_ATOM* Link,unsigned Protocol,
    unsigned PixelKHz,unsigned Lanes,unsigned Rate);

/* Kernel transports retain owner/MMIO checks and OR this narrow scope with the
 * generic register policy. It is not a replacement for PSP lifetime exclusion. */
int Bc250LinkAtomScopedRegister(const BC250_LINK_ATOM* Link,uint32_t Dword,int Write);
