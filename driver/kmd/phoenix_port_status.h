/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Interpret saved physical pin and transport observations only. No register
 * access, ownership, interrupt acknowledgement or Windows target publication. */
#ifndef BC250_PHOENIX_PORT_STATUS_H
#define BC250_PHOENIX_PORT_STATUS_H
#include "phoenix_ports.h"
#include "dpaux.h"

typedef struct PHX_PORT_PIN_MAP {
    PHX_PIN Pin;
    unsigned Engine;
} PHX_PORT_PIN_MAP;

typedef struct PHX_PORT_ROUTE {
    unsigned Connector, HpdEngine, AuxEngine;
} PHX_PORT_ROUTE;

/* The caller supplies independent DCN pin maps. DataIndex is a lookup
 * key only. Neither an ATOM path index nor one engine selects the other. */
static inline int PhxPortEngine(const PHX_PIN *pin, const PHX_PORT_PIN_MAP *map,
    unsigned count, unsigned *engine)
{
    unsigned i, found = PHX_DDC_ENGINES;
    if (!map || !count || count > PHX_DDC_ENGINES || pin->Shift >= 32 || pin->MaskShift >= 32)
        return 0;
    for (i = 0; i < count; ++i) {
        const PHX_PIN *p = &map[i].Pin;
        if (p->Id != pin->Id || p->DataIndex != pin->DataIndex ||
            p->Shift != pin->Shift || p->MaskShift != pin->MaskShift) continue;
        if (found != PHX_DDC_ENGINES || map[i].Engine >= PHX_DDC_ENGINES) return 0;
        found = map[i].Engine;
    }
    if (found == PHX_DDC_ENGINES) return 0;
    *engine = found;
    return 1;
}

/* Input comes from PhxPortsRead. A missing or ambiguous pin invalidates
 * the complete route, including a previous successful result. */
static inline int PhxPortResolve(const PHX_PORT *port,
    const PHX_PORT_PIN_MAP *hpd, unsigned hpdCount,
    const PHX_PORT_PIN_MAP *aux, unsigned auxCount, PHX_PORT_ROUTE *out)
{
    PHX_PORT_ROUTE route = {0};
    if (!out) return 0;
    *out = route;
    if (!port || !port->Connector ||
        !PhxPortEngine(&port->Hpd, hpd, hpdCount, &route.HpdEngine) ||
        !PhxPortEngine(&port->Aux, aux, auxCount, &route.AuxEngine)) return 0;
    route.Connector = port->Connector;
    *out = route;
    return 1;
}

typedef struct PHX_PORT_SAMPLE {
    PHX_PORT_ROUTE Route;
    uint32_t Generation;
    /* Physical excludes tunnels. Both sense values have the same polarity.
     * The producer normalizes them once. A set value means asserted. */
    unsigned Physical, Valid, HpdEnabled, Sense, SenseDelayed, RxIrq;
    /* Optional result and reply nibble of an attempt in this same sample. */
    unsigned AuxValid, AuxResult, AuxReply;
} PHX_PORT_SAMPLE;

typedef enum PHX_HPD_STATE {
    PHX_HPD_UNKNOWN, PHX_HPD_RECHECK, PHX_HPD_LOW, PHX_HPD_HIGH
} PHX_HPD_STATE;

typedef enum PHX_AUX_STATE {
    PHX_AUX_UNKNOWN, PHX_AUX_ACK, PHX_AUX_NACK, PHX_AUX_DEFER,
    PHX_AUX_UNPLUG, PHX_AUX_TIMEOUT, PHX_AUX_BUSY, PHX_AUX_ERROR
} PHX_AUX_STATE;

typedef struct PHX_PORT_STATUS {
    PHX_HPD_STATE Hpd;
    PHX_AUX_STATE Aux;
} PHX_PORT_STATUS;

static inline PHX_AUX_STATE PhxPortAux(unsigned result, unsigned reply)
{
    switch (result) {
    case BC250_AUX_HPD_DISCON: return PHX_AUX_UNPLUG;
    case BC250_AUX_TIMEOUT: return PHX_AUX_TIMEOUT;
    case BC250_AUX_ENGINE_BUSY: return PHX_AUX_BUSY;
    case BC250_AUX_OK:
        switch (reply) {
        case BC250_AUX_REPLY_ACK: return PHX_AUX_ACK;
        case BC250_AUX_REPLY_NACK:
        case BC250_AUX_REPLY_I2C_NACK: return PHX_AUX_NACK;
        case BC250_AUX_REPLY_DEFER:
        case BC250_AUX_REPLY_I2C_DEFER: return PHX_AUX_DEFER;
        default: return PHX_AUX_ERROR;
        }
    default: return PHX_AUX_ERROR;
    }
}

/* A stable pin describes the line alone. A pulse requires service even
 * with two low samples. Only a separate sink check can establish presence. */
static inline PHX_PORT_STATUS PhxPortObserve(const PHX_PORT_ROUTE *route,
    const PHX_PORT_SAMPLE *s, uint32_t generation)
{
    PHX_PORT_STATUS status = { PHX_HPD_UNKNOWN, PHX_AUX_UNKNOWN };
    if (!route || !s || !route->Connector ||
        route->HpdEngine >= PHX_DDC_ENGINES || route->AuxEngine >= PHX_DDC_ENGINES ||
        s->Physical != 1 || s->Valid != 1 || s->Generation != generation ||
        s->Route.Connector != route->Connector || s->Route.HpdEngine != route->HpdEngine ||
        s->Route.AuxEngine != route->AuxEngine) return status;
    if (s->HpdEnabled == 1 && s->Sense <= 1 && s->SenseDelayed <= 1 && s->RxIrq <= 1) {
        if (s->RxIrq || s->Sense != s->SenseDelayed) status.Hpd = PHX_HPD_RECHECK;
        else status.Hpd = s->Sense ? PHX_HPD_HIGH : PHX_HPD_LOW;
    }
    if (s->AuxValid == 1) status.Aux = PhxPortAux(s->AuxResult, s->AuxReply);
    return status;
}
#endif
