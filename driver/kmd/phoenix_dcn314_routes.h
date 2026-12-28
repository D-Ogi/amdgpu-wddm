/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* PROVENANCE: AMD DCN 3.1.4 offset and sh_mask headers in Linux c03c1a14507d (MIT).
 * Match the complete GPIO tuples. These values are lookup keys only.
 * A match grants no register access and says nothing about display presence. */
#ifndef BC250_PHOENIX_DCN314_ROUTES_H
#define BC250_PHOENIX_DCN314_ROUTES_H
#include "phoenix_port_status.h"

static inline int Phx314ResolvePins(const PHX_PORT *port, PHX_PORT_ROUTE *out)
{
    static const PHX_PORT_PIN_MAP Phx314HpdPins[PHX_DDC_ENGINES] = {
        {{0x5db5u, 1, 0, 0}, 0},
        {{0x5db5u, 2, 8, 8}, 1},
        {{0x5db5u, 3, 16, 16}, 2},
        {{0x5db5u, 4, 24, 20}, 3},
        {{0x5db5u, 5, 26, 24}, 4}
    };
    static const PHX_PORT_PIN_MAP Phx314AuxPins[PHX_DDC_ENGINES] = {
        {{0x5da1u, 0x94, 8, 8}, 4},
        {{0x5d9du, 0x93, 8, 8}, 3},
        {{0x5d99u, 0x92, 8, 8}, 2},
        {{0x5d95u, 0x91, 8, 8}, 1},
        {{0x5d91u, 0x90, 8, 8}, 0}
    };
    return PhxPortResolve(port, Phx314HpdPins, PHX_DDC_ENGINES, Phx314AuxPins, PHX_DDC_ENGINES, out);
}
#endif
