/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* PROVENANCE: AMD atomfirmware.h (MIT), displayobjectinfo 1.4/1.5 and gpio_pin_lut 2.1.
 * Inventory only. GPIO IDs and offsets are firmware data, never MMIO permissions. */
#ifndef BC250_PHOENIX_PORTS_H
#define BC250_PHOENIX_PORTS_H
#include "../shim/bc250_atom_image.h"
#include <string.h>

/* Five physical DDC engines on DCN 3.1.4. This does not count connected sinks. */
#define PHX_DDC_ENGINES 5u
#define PHX_PORT_USB_C 0x100u

typedef struct PHX_PIN {
    uint32_t DataIndex;
    uint8_t Id, Shift, MaskShift;
} PHX_PIN;

typedef struct PHX_PORT {
    PHX_PIN Aux, Hpd;
    uint32_t EncoderCaps;
    uint16_t Connector, Encoder, DeviceTag;
    uint8_t Path, PlugState, HasCaps;
} PHX_PORT;

typedef struct PHX_PORTS {
    PHX_PORT Items[PHX_DDC_ENGINES];
    unsigned Count;
} PHX_PORTS;

static inline unsigned PhxPortWord(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static inline uint32_t PhxPortDword(const uint8_t *p)
{
    return PhxPortWord(p) | (PhxPortWord(p + 2) << 16);
}

/* Bound each record list by the next list, including lists of non-display objects.
 * Version 1.5 reserves the old encoder record fields. */
static inline unsigned PhxPortLimit(const uint8_t *table, unsigned size, unsigned start)
{
    unsigned i, j;
    for (i = 0; i < table[6]; ++i) {
        const uint8_t *path = table + 8 + 16 * i;
        const unsigned fields[] = {2, 8, 10};
        for (j = 0; j < (table[3] == 4 ? 3u : 1u); ++j) {
            unsigned off = PhxPortWord(path + fields[j]);
            if (off > start && off < size) size = off;
        }
    }
    return size;
}

static inline BC250_ATOM_STATUS PhxPortPin(const uint8_t *lut, unsigned size, PHX_PIN *pin)
{
    unsigned i, found = 0;
    for (i = 4; i < size; i += 8) {
        const uint8_t *row = lut + i;
        if (row[6] != pin->Id) continue;
        if (++found > 1) return BC250_ATOM_AMBIGUOUS;
        if (row[4] >= 32 || row[5] >= 32) return BC250_ATOM_BOUNDS;
        pin->DataIndex = PhxPortDword(row);
        pin->Shift = row[4];
        pin->MaskShift = row[5];
    }
    return found ? BC250_ATOM_OK : BC250_ATOM_NOT_FOUND;
}

static inline BC250_ATOM_STATUS PhxPortField(const uint8_t *r, int encoder,
    PHX_PORT *port, unsigned *seen)
{
    if (!encoder && r[0] == 1) {
        if (*seen & 1u) return BC250_ATOM_AMBIGUOUS;
        if (r[1] != 4 || r[3] != 0) return BC250_ATOM_VERSION;
        port->Aux.Id = r[2];
        *seen |= 1u;
    } else if (!encoder && r[0] == 2) {
        if (r[1] != 4 || r[3] > 1) return BC250_ATOM_VERSION;
        if (*seen & 2u) return BC250_ATOM_AMBIGUOUS;
        port->Hpd.Id = r[2];
        port->PlugState = r[3];
        *seen |= 2u;
    } else if (encoder && r[0] == 20) {
        if (r[1] != 6) return BC250_ATOM_VERSION;
        if (*seen & 4u) return BC250_ATOM_AMBIGUOUS;
        port->EncoderCaps = PhxPortDword(r + 2);
        port->HasCaps = 1;
        *seen |= 4u;
    }
    return BC250_ATOM_OK;
}

static inline BC250_ATOM_STATUS PhxPortRecords(const uint8_t *table, unsigned size,
    unsigned off, int encoder, PHX_PORT *port)
{
    unsigned limit, seen = 0;
    if (off < 8u + 16u * table[6] || off >= size) return BC250_ATOM_BOUNDS;
    limit = PhxPortLimit(table, size, off);
    while (off < limit) {
        const uint8_t *r = table + off;
        unsigned length;
        BC250_ATOM_STATUS status;
        /* On this IP 0xff can be a single byte immediately before another list. */
        if (r[0] == 0xff)
            return seen == (encoder ? 4u : 3u) ? BC250_ATOM_OK : BC250_ATOM_NOT_FOUND;
        if (limit - off < 2) return BC250_ATOM_BOUNDS;
        length = r[1];
        if (length < 2 || length > limit - off) return BC250_ATOM_BOUNDS;
        status = PhxPortField(r, encoder, port, &seen);
        if (status != BC250_ATOM_OK) return status;
        off += length;
    }
    return BC250_ATOM_BOUNDS;
}

static inline BC250_ATOM_STATUS PhxPortDecode(const uint8_t *d, unsigned size,
    const uint8_t *lut, unsigned bytes, unsigned i, PHX_PORT *port)
{
    const uint8_t *path = d + 8 + 16 * i;
    BC250_ATOM_STATUS status;
    port->Path = (uint8_t)i;
    port->Connector = (uint16_t)PhxPortWord(path);
    port->Encoder = (uint16_t)PhxPortWord(path + 4);
    port->DeviceTag = (uint16_t)PhxPortWord(path + 12);
    if ((port->Encoder >> 12) != 2 || !(port->Encoder & 0x700) ||
        !(port->Connector & 0x700) || !port->DeviceTag ||
        (port->DeviceTag & PhxPortWord(d + 4)) != port->DeviceTag)
        return BC250_ATOM_IDENTITY_MISMATCH;
    /* Do not collapse a second encoder onto the first. */
    if (d[3] == 4 && (PhxPortWord(path + 6) || PhxPortWord(path + 10))) return BC250_ATOM_VERSION;
    status = PhxPortRecords(d, size, PhxPortWord(path + 2), 0, port);
    if (status != BC250_ATOM_OK) return status;
    if (d[3] == 4) {
        status = PhxPortRecords(d, size, PhxPortWord(path + 8), 1, port);
        if (status != BC250_ATOM_OK) return status;
    }
    status = PhxPortPin(lut, bytes, &port->Aux);
    if (status != BC250_ATOM_OK) return status;
    return PhxPortPin(lut, bytes, &port->Hpd);
}

/* Image comes from Bc250AtomImageOpen. Publish only a complete value copy. */
static inline BC250_ATOM_STATUS PhxPortsRead(const BC250_ATOM_IMAGE *image, PHX_PORTS *out)
{
    BC250_ATOM_TABLE disp, gpio;
    BC250_ATOM_STATUS status;
    PHX_PORTS ports;
    const uint8_t *d;
    unsigned i, j;
    if (!out) return BC250_ATOM_ARGUMENT;
    memset(out, 0, sizeof(*out));
    memset(&ports, 0, sizeof(ports));
    status = Bc250AtomGetTable(image, 22, 0, &disp);
    if (status != BC250_ATOM_OK) return status;
    status = Bc250AtomGetTable(image, 12, 0, &gpio);
    if (status != BC250_ATOM_OK) return status;
    if (disp.Format != 1 || (disp.Content != 4 && disp.Content != 5) ||
        gpio.Format != 2 || gpio.Content != 1) return BC250_ATOM_VERSION;
    if (disp.Length < 8 || (gpio.Length - 4u) % 8u ||
        (gpio.Offset < disp.Offset + disp.Length && disp.Offset < gpio.Offset + gpio.Length))
        return BC250_ATOM_BOUNDS;
    d = image->Bytes + disp.Offset;
    if (d[6] > (disp.Length - 8u) / 16u) return BC250_ATOM_BOUNDS;
    for (i = 0; i < d[6]; ++i) {
        const uint8_t *path = d + 8 + 16 * i;
        unsigned id = PhxPortWord(path);
        /* Classify by object type. Decode must check the encoder of every connector. */
        if ((id >> 12) != 3) continue;
        if (ports.Count == PHX_DDC_ENGINES) return BC250_ATOM_BOUNDS;
        for (j = 0; j < ports.Count; ++j)
            if (ports.Items[j].Connector == id) return BC250_ATOM_AMBIGUOUS;
        status = PhxPortDecode(d, disp.Length, image->Bytes + gpio.Offset, gpio.Length,
                               i, &ports.Items[ports.Count]);
        if (status != BC250_ATOM_OK) return status;
        ++ports.Count;
    }
    if (!ports.Count) return BC250_ATOM_NOT_FOUND;
    *out = ports;
    return BC250_ATOM_OK;
}
#endif
