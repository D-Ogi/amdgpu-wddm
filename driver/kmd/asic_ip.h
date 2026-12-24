/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The IP versions of the AMD GPUs that this driver knows, by PCI id. Pure data and a lookup, no hardware access, so
 * the host tests (queue_reset_test.c, power_loss_test.c) read the same table as the driver.
 *
 * amdgpu reads the versions of 13FE (the BC-250) and of 143F from the IP discovery table of the card, and has a list in its
 * source for the other chips of the family (Linux 7.3, amdgpu_device.c and amdgpu_discovery.c, CHIP_CYAN_SKILLFISH). The
 * start of this driver compares the table of a BC-250 with the versions that it has code for (inventory.c).
 * Every per-IP decision (queue_reset_caps.h, power_loss.h) starts from a row of this table. A device that is not in
 * the table gets no per-IP capability at all. */
#ifndef BC250_ASIC_IP_H
#define BC250_ASIC_IP_H

/* The version of a block as one number, in amdgpu's packing (IP_VERSION_FULL, amdgpu_ip.h of Linux 7.3). */
#define BC250_IP_VERSION_FULL(maj, min, rev, variant, subrev) \
    (((unsigned)(maj) << 24) | ((unsigned)(min) << 16) | ((unsigned)(rev) << 8) | \
     ((unsigned)(variant) << 4) | (unsigned)(subrev))
#define BC250_IP_VERSION(maj, min, rev) BC250_IP_VERSION_FULL(maj, min, rev, 0, 0)
#define BC250_IP_MAJOR(v)    (((v) >> 24) & 0xFFu)
#define BC250_IP_MINOR(v)    (((v) >> 16) & 0xFFu)
#define BC250_IP_REVISION(v) (((v) >> 8) & 0xFFu)

/* The capability bits that a measurement on one device adds to amdgpu's list (queue_reset_caps.h). */
#define BC250_QRESET_CAP_COMPUTE  0x1u /* gfx_v10_0_reset_kcq: KIQ UNMAP_QUEUES RESET_QUEUES, MQD, MAP_QUEUES */
#define BC250_QRESET_CAP_GFX      0x2u /* gfx_v10_0_reset_kgq: CP_VMID_RESET through the KIQ, MQD, MAP_QUEUES */
#define BC250_QRESET_CAP_SDMA     0x4u /* sdma_v5_0_reset_queue: stop, GRBM soft reset of the instance, restart */

typedef struct _BC250_ASIC_IP {
    unsigned short PciDevice;
    unsigned Gc;
    unsigned Sdma;
    unsigned MeasuredCaps;  /* BC250_QRESET_CAP_* that a measurement on this device adds (queue_reset_caps.h) */
} BC250_ASIC_IP;

static const BC250_ASIC_IP g_Bc250AsicIp[] = {
    { 0x13FEu, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_QRESET_CAP_SDMA /* M943 */ },
    /* PS5 Oberon (Cyan Skillfish): GC 10.1.3 / SDMA 5.0.1; SDMA queue reset waits for Oberon measurement. */
    { 0x13FCu, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), 0u },
    { 0x13DBu, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), 0u },
    { 0x13F9u, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), 0u },
    { 0x13FAu, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), 0u },
    { 0x13FBu, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), 0u },
};

/* The PCI id as configuration dword 0 holds it: vendor in the low half, device in the high half. */
#define BC250_PCI_VENDOR(id) ((unsigned)(id) & 0xFFFFu)
#define BC250_PCI_DEVICE(id) (((unsigned)(id) >> 16) & 0xFFFFu)

/* 1 and the versions when the device is in the table, 0 otherwise. */
static __inline int Bc250AsicIpLookup(unsigned vendor, unsigned device, BC250_ASIC_IP* out)
{
    unsigned i;

    if (vendor != 0x1002u) return 0;
    for (i = 0; i < sizeof(g_Bc250AsicIp) / sizeof(g_Bc250AsicIp[0]); i++)
        if (g_Bc250AsicIp[i].PciDevice == device) {
            *out = g_Bc250AsicIp[i];
            return 1;
        }
    return 0;
}

#endif
