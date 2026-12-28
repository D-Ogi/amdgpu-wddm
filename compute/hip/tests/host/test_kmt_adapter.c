/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Exercise both adapter paths without a Windows device. */
#include "test_common.h"
#include "kmt_device.h"

enum { PHOENIX = 1, CYAN, QUERY_FAIL, COUNT };
static uint8_t blobs[COUNT][BC250HSA_CAPS_BYTES];
static unsigned queries[COUNT], closed[COUNT], lists, opens;

static NTSTATUS fake_enum(D3DKMT_ENUMADAPTERS2* args)
{
    unsigned i;
    ++lists;
    if (args->pAdapters) {
        if (args->NumAdapters < COUNT - 1u) {
            return STATUS_UNSUCCESSFUL;
        }
        for (i = 1; i < COUNT; ++i) {
            args->pAdapters[i - 1u].hAdapter = i;
        }
    }
    args->NumAdapters = COUNT - 1u;
    return STATUS_SUCCESS;
}

static NTSTATUS fake_open(D3DKMT_OPENADAPTERFROMLUID* args)
{
    ++opens;
    if (args->AdapterLuid.LowPart >= COUNT || args->AdapterLuid.HighPart != 7) {
        return STATUS_UNSUCCESSFUL;
    }
    args->hAdapter = args->AdapterLuid.LowPart;
    return STATUS_SUCCESS;
}

static NTSTATUS fake_query(D3DKMT_QUERYADAPTERINFO* args)
{
    unsigned id = args->hAdapter;
    if (!id || id >= COUNT || args->Type != KMTQAITYPE_UMDRIVERPRIVATE ||
        args->PrivateDriverDataSize != BC250HSA_CAPS_BYTES || !args->pPrivateDriverData) {
        return STATUS_UNSUCCESSFUL;
    }
    ++queries[id];
    if (id == QUERY_FAIL) {
        return STATUS_UNSUCCESSFUL;
    }
    memcpy(args->pPrivateDriverData, blobs[id], sizeof(blobs[id]));
    return STATUS_SUCCESS;
}

static NTSTATUS fake_close(const D3DKMT_CLOSEADAPTER* args)
{
    if (!args->hAdapter || args->hAdapter >= COUNT) {
        CHECK(0);
        return STATUS_UNSUCCESSFUL;
    }
    ++closed[args->hAdapter];
    return STATUS_SUCCESS;
}

bc250hsa_status bc250hsa_os_status(const char* what, NTSTATUS status)
{
    (void)what;
    CHECK(!NT_SUCCESS(status));
    return BC250HSA_EOS;
}

#define D3DKMTEnumAdapters2 fake_enum
#define D3DKMTOpenAdapterFromLuid fake_open
#define D3DKMTQueryAdapterInfo fake_query
#define D3DKMTCloseAdapter fake_close
#include "kmt_adapter.h"

static void put(unsigned id, unsigned offset, uint32_t value)
{
    memcpy(blobs[id] + offset, &value, sizeof(value));
}

static void setup(void)
{
    unsigned id;
    memset(queries, 0, sizeof(queries));
    memset(closed, 0, sizeof(closed));
    lists = opens = 0;
    for (id = PHOENIX; id <= CYAN; ++id) {
        put(id, BC250HSA_CAPS_OFF_MAGIC, BC250HSA_CAPS_MAGIC);
        put(id, BC250HSA_CAPS_OFF_VERSION, 3u);
        put(id, BC250HSA_CAPS_OFF_SIZE, BC250HSA_CAPS_BYTES);
        put(id, BC250HSA_CAPS_OFF_HW_IP_MASK, 1u);
    }
    put(PHOENIX, BC250HSA_CAPS_OFF_GFX_IP_DISC_VER, 0x000B0001u);
    put(CYAN, BC250HSA_CAPS_OFF_GFX_IP_DISC_VER, 0x000A0103u);
}

static void check_list(void)
{
    struct bc250hsa_device dev = {0};
    setup();
    CHECK(find_adapter(NULL, &dev) == BC250HSA_OK);
    CHECK(dev.adapter == CYAN && dev.profile == &bc250hsa_profiles[0]);
    CHECK(lists == 2 && !opens);
    CHECK(queries[PHOENIX] == 1 && queries[CYAN] == 1 && !queries[QUERY_FAIL]);
    CHECK(closed[PHOENIX] == 1 && !closed[CYAN] && closed[QUERY_FAIL] == 1);
    close_adapter(dev.adapter);
    CHECK(closed[CYAN] == 1);

    setup();
    memset(&dev, 0, sizeof(dev));
    put(CYAN, BC250HSA_CAPS_OFF_SIZE, BC250HSA_CAPS_BYTES - 1u);
    CHECK(find_adapter(NULL, &dev) == BC250HSA_ENODEV);
    CHECK(!dev.adapter && !dev.profile);
    CHECK(queries[PHOENIX] == 1 && queries[CYAN] == 1 && queries[QUERY_FAIL] == 1);
    CHECK(closed[PHOENIX] == 1 && closed[CYAN] == 1 && closed[QUERY_FAIL] == 1);
}

static void check_luid(unsigned id, bc250hsa_status expected)
{
    bc250hsa_open_params params = {0};
    struct bc250hsa_device dev = {0};
    unsigned i;
    setup();
    put(CYAN, BC250HSA_CAPS_OFF_VERSION, 4u);
    put(CYAN, BC250HSA_CAPS_OFF_SIZE, BC250HSA_CAPS_BYTES + 4u);
    params.luid_low = id;
    params.luid_high = 7;
    CHECK(find_adapter(&params, &dev) == expected);
    CHECK(!lists && opens == 1);
    if (expected == BC250HSA_OK) {
        CHECK(dev.adapter == id && dev.profile == &bc250hsa_profiles[0]);
        CHECK(!closed[id]);
        close_adapter(dev.adapter);
    } else {
        CHECK(!dev.adapter && !dev.profile);
    }
    for (i = 1; i < COUNT; ++i) {
        unsigned used = (i == id) ? 1u : 0u;
        CHECK(queries[i] == used && closed[i] == used);
    }
}

static void check_compute(void)
{
    struct bc250hsa_device dev = {0};
    bc250hsa_open_params params = {0};
    /* Literal offsets from the KMD contract, independent of the reader. */
    static const unsigned offsets[] = {960, 1408, 968, 616, 620, 624, 628, 36, 40, 64, 72, 76, 256};
    static const unsigned values[] = {3, 5, 1, 32, 32, 1, 0x000B0001, 1, 2, 12, 63, 63, 32};
    unsigned i;
    setup();
    dev.flags = params.flags = BC250HSA_OPEN_GFX1103;
    dev.lds_bytes_per_workgroup = 65536u;
    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        put(PHOENIX, offsets[i], values[i]);
    }
    CHECK(find_adapter(&params, &dev) == BC250HSA_OK);
    CHECK(dev.adapter == PHOENIX && dev.profile && dev.profile->node == 2u && dev.profile->ip_type == 1u);
    CHECK(dev.topology.num_se == 1u && dev.topology.cu_mask[0] == 0x003f003fu);
    CHECK(closed[CYAN] == 1u && closed[QUERY_FAIL] == 1u && !closed[PHOENIX]);
    close_adapter(dev.adapter);
    dev.adapter = 0u;
    params.luid_high = 7;
    params.luid_low = CYAN;
    CHECK(find_adapter(&params, &dev) == BC250HSA_ENODEV);
    params.luid_low = PHOENIX;
    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        put(PHOENIX, offsets[i], 0u);
        CHECK(find_adapter(&params, &dev) == BC250HSA_ENODEV);
        put(PHOENIX, offsets[i], values[i]);
    }
    put(PHOENIX, 624u, 2u);
    CHECK(find_adapter(&params, &dev) == BC250HSA_ENODEV);
    put(PHOENIX, 624u, 1u);
    put(PHOENIX, 80u, 1u);
    CHECK(find_adapter(&params, &dev) == BC250HSA_ENODEV);
    put(PHOENIX, 80u, 0u);
    CHECK(find_adapter(&params, &dev) == BC250HSA_OK);
    CHECK(dev.adapter == PHOENIX && dev.profile && dev.profile->node == 2u);
    close_adapter(dev.adapter);
    CHECK(lists == 2u && closed[PHOENIX] == 17u);
}

int main(void)
{
    check_list();
    check_luid(PHOENIX, BC250HSA_ENODEV);
    check_luid(CYAN, BC250HSA_OK);
    check_luid(QUERY_FAIL, BC250HSA_ENODEV);
    check_luid(COUNT, BC250HSA_EOS);
    check_compute();
    return test_report("test_kmt_adapter");
}
