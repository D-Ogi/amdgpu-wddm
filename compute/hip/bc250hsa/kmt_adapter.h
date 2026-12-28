/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Private adapter selection. The host test supplies the four KMT calls. */
#ifndef BC250HSA_KMT_ADAPTER_H
#define BC250HSA_KMT_ADAPTER_H

#include <stdlib.h>

#include "kmt_device.h"

static NTSTATUS query_caps(D3DKMT_HANDLE adapter, uint8_t* caps)
{
    D3DKMT_QUERYADAPTERINFO query;

    memset(caps, 0, BC250HSA_CAPS_BYTES);
    memset(&query, 0, sizeof(query));
    query.hAdapter = adapter;
    query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    query.pPrivateDriverData = caps;
    query.PrivateDriverDataSize = BC250HSA_CAPS_BYTES;
    return D3DKMTQueryAdapterInfo(&query);
}

/* The Phoenix contract publishes the ring separately from the IP bit.
 * The HW IP record is 40 bytes. Each CU bitmap row has four u32 entries.
 * Each active shader array contributes a 16-bit mask to its engine. */
static int compute_caps(struct bc250hsa_device* dev, const struct bc250hsa_profile* profile)
{
    const uint8_t* caps = dev->caps;
    const uint8_t* ip = caps + BC250HSA_CAPS_OFF_HW_IP + 40u * profile->ip_type;
    const uint8_t* device = caps + BC250HSA_CAPS_OFF_DEVICE;
    const uint32_t engines = bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_NUM_SE);
    const uint32_t arrays = bc250hsa_caps_word(device + 24u);
    bc250hsa_gfx11_topology topology = {0};
    uint32_t se, sa, count = 0u;

    if (!(bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_HW_IP_MASK) & (1u << profile->ip_type)) ||
        !(bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_SUBMITTABLE_NODES) & (1u << profile->node)) ||
        bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_HW_IP_MASK + 4u * (1u + profile->ip_type)) != 1u ||
        bc250hsa_caps_word(ip + 28u) != profile->discovery || !(bc250hsa_caps_word(ip + 24u) & 1u) ||
        bc250hsa_caps_word(ip + 16u) != 32u || bc250hsa_caps_word(ip + 20u) != 32u ||
        bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_WAVE_FRONT_SIZE) != 32u ||
        !engines || engines > 4u || !arrays || arrays > 2u) {
        return 0;
    }
    topology.num_se = engines;
    topology.lds_bytes = dev->lds_bytes_per_workgroup;
    for (se = 0; se < 4u; ++se) {
        for (sa = 0; sa < 4u; ++sa) {
            uint32_t bits = bc250hsa_caps_word(device + 56u + 16u * se + 4u * sa);
            if (se >= engines || sa >= arrays) {
                if (bits) { return 0; }
                continue;
            }
            if (bits > 0xffffu || (!sa && !bits)) { return 0; }
            topology.cu_mask[se] |= bits << (16u * sa);
            for (; bits; bits &= bits - 1u) { ++count; }
        }
    }
    if (count != bc250hsa_caps_word(caps + BC250HSA_CAPS_OFF_CU_ACTIVE)) { return 0; }
    dev->topology = topology;
    return 1;
}

/* Both discovery paths stop before context creation if the writer cannot
 * submit to this target. Keep the GFX10 stream off Phoenix. */
static int select_adapter(struct bc250hsa_device* dev, D3DKMT_HANDLE adapter)
{
    const struct bc250hsa_profile* profile;
    if (!NT_SUCCESS(query_caps(adapter, dev->caps))) {
        return 0;
    }
    profile = bc250hsa_caps_profile(dev->caps, (uint32_t)sizeof(dev->caps));
    if (!profile || profile->open_flag != (dev->flags & BC250HSA_OPEN_GFX1103) ||
        (profile->ip_type == BC250HSA_IP_COMPUTE && !compute_caps(dev, profile))) {
        return 0;
    }
    dev->profile = profile;
    dev->adapter = adapter;
    return 1;
}

static void close_adapter(D3DKMT_HANDLE adapter)
{
    D3DKMT_CLOSEADAPTER close;
    if (adapter == 0u) {
        return;
    }
    memset(&close, 0, sizeof(close));
    close.hAdapter = adapter;
    (void)D3DKMTCloseAdapter(&close);
}

/* The requested adapter, by its own capability blob. */
static bc250hsa_status find_adapter(const bc250hsa_open_params* params,
                                    struct bc250hsa_device* dev)
{
    D3DKMT_ENUMADAPTERS2 enumerate;
    D3DKMT_ADAPTERINFO*  list;
    NTSTATUS             status;
    ULONG                i;
    ULONG                count;

    if (params != NULL && (params->luid_low != 0u || params->luid_high != 0)) {
        D3DKMT_OPENADAPTERFROMLUID open;
        memset(&open, 0, sizeof(open));
        open.AdapterLuid.LowPart = params->luid_low;
        open.AdapterLuid.HighPart = params->luid_high;
        status = D3DKMTOpenAdapterFromLuid(&open);
        if (!NT_SUCCESS(status)) {
            return bc250hsa_os_status("OpenAdapterFromLuid", status);
        }
        if (!select_adapter(dev, open.hAdapter)) {
            bc250hsa_log(BC250HSA_LOG_ERROR, "the requested adapter has no supported HIP context");
            close_adapter(open.hAdapter);
            return BC250HSA_ENODEV;
        }
        return BC250HSA_OK;
    }

    memset(&enumerate, 0, sizeof(enumerate));
    status = D3DKMTEnumAdapters2(&enumerate);
    if (!NT_SUCCESS(status) || enumerate.NumAdapters == 0u) {
        return BC250HSA_ENODEV;
    }
    count = enumerate.NumAdapters;
    list = (D3DKMT_ADAPTERINFO*)calloc(count, sizeof(*list));
    if (list == NULL) {
        return BC250HSA_ENOMEM;
    }
    enumerate.NumAdapters = count;
    enumerate.pAdapters = list;
    status = D3DKMTEnumAdapters2(&enumerate);
    if (!NT_SUCCESS(status)) {
        free(list);
        return bc250hsa_os_status("EnumAdapters2", status);
    }
    for (i = 0; i < enumerate.NumAdapters; i++) {
        if (dev->adapter == 0u && select_adapter(dev, list[i].hAdapter)) {
            continue;
        }
        close_adapter(list[i].hAdapter);
    }
    free(list);
    if (dev->adapter == 0u) {
        bc250hsa_log(BC250HSA_LOG_ERROR, "no adapter has a supported HIP context");
        return BC250HSA_ENODEV;
    }
    return BC250HSA_OK;
}

#endif /* BC250HSA_KMT_ADAPTER_H */
