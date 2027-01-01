/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket D1: Firmware, Microcode, and PSP Services (owner: Inventory/Firmware, ADR 0022).
 */
#include "nagi_phx_internal.h"
#include "mp/mp_13_0_4_offset.h"

static void append_u32_dec(char *dst, size_t cap, size_t *pos, uint32_t v)
{
    char rev[16];
    size_t n = 0u;
    if (v == 0u) {
        rev[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(rev)) {
            rev[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && (*pos + 1u) < cap) {
        dst[(*pos)++] = rev[--n];
    }
    if (cap > 0u) {
        dst[*pos] = '\0';
    }
}

static void append_str(char *dst, size_t cap, size_t *pos, const char *s)
{
    if (!s || cap == 0u) {
        return;
    }
    while (*s && (*pos + 1u) < cap) {
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = '\0';
}

typedef struct NagiPhxFwWrap {
    NagiPhxAdapter  *owner;
    struct firmware  fw;
} NagiPhxFwWrap;

int amdgpu_ucode_request(struct amdgpu_device *adev, const struct firmware **fw,
                         enum amdgpu_ucode_required required, const char *fmt, ...)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    NagiPhxFwWrap *wrap;
    const uint8_t *data = NULL;
    size_t size = 0;
    char formatted[160];
    size_t pos = 0u;
    va_list ap;
    int rc;

    (void)required;
    if (!a || !fw || !fmt) {
        return -EINVAL;
    }
    *fw = NULL;
    if (nagi_phx_require_irql(a, "amdgpu_ucode_request", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!a->ops.load_firmware) {
        return nagi_phx_record_trap(a, "amdgpu_ucode_request", NAGI_PHX_ERR_NOTSUPP);
    }

    /* Format %s/%u/%d specifiers safely into bounded stack buffer (signed %d handled properly). */
    formatted[0] = '\0';
    va_start(ap, fmt);
    for (const char *p = fmt; *p && (pos + 1u) < sizeof(formatted); p++) {
        if (*p == '%' && p[1] != '\0') {
            p++;
            if (*p == 's') {
                const char *s = va_arg(ap, const char *);
                append_str(formatted, sizeof(formatted), &pos, s ? s : "");
            } else if (*p == 'u') {
                uint32_t v = va_arg(ap, uint32_t);
                append_u32_dec(formatted, sizeof(formatted), &pos, v);
            } else if (*p == 'd') {
                int sv = va_arg(ap, int);
                uint32_t uv;
                if (sv < 0 && (pos + 1u) < sizeof(formatted)) {
                    formatted[pos++] = '-';
                    uv = (uint32_t)(-(sv + 1)) + 1u;
                } else {
                    uv = (uint32_t)sv;
                }
                append_u32_dec(formatted, sizeof(formatted), &pos, uv);
            } else if (*p == '%') {
                formatted[pos++] = '%';
            } else {
                va_end(ap);
                return nagi_phx_record_trap(a, "amdgpu_ucode_request", NAGI_PHX_ERR_INVALID);
            }
        } else {
            formatted[pos++] = *p;
        }
    }
    formatted[pos] = '\0';
    va_end(ap);

    /* Normalize Linux "amdgpu/" prefix to flat DriverStore filename matching nagi_phx_fw_list() & INF. */
    const char *req_name = (nagi_phx_strncmp(formatted, "amdgpu/", 7u) == 0) ? (formatted + 7u) : formatted;
    if (req_name[0] == '\0') {
        return -EINVAL;
    }

    rc = a->ops.load_firmware(a->ops.ctx, req_name, &data, &size);
    if (rc != NAGI_PHX_OK || !data || size == 0u) {
        return (rc < 0) ? rc : -ENOENT;
    }
    wrap = (NagiPhxFwWrap *)nagi_phx_alloc_for(a, sizeof(*wrap), "amdgpu_ucode_request");
    if (!wrap) {
        if (a->ops.release_firmware) {
            a->ops.release_firmware(a->ops.ctx, data);
        }
        return -ENOMEM;
    }
    wrap->owner = a;
    wrap->fw.data = data;
    wrap->fw.size = size;
    *fw = &wrap->fw;
    return 0;
}

void amdgpu_ucode_release(const struct firmware **fw)
{
    NagiPhxFwWrap *wrap;
    NagiPhxAdapter *a;
    const struct firmware *old_fw;
    if (!fw || !*fw) {
        return;
    }
    old_fw = *fw;
    wrap = container_of((struct firmware *)(uintptr_t)old_fw, NagiPhxFwWrap, fw);
    a = wrap->owner;
    if (a && a->magic == NAGI_PHX_ADAPTER_MAGIC) {
        if (nagi_phx_require_irql(a, "amdgpu_ucode_release", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
            return;
        }
        /* Clear any matching ucode[] references so no dangling firmware pointer remains. */
        for (uint32_t i = 0u; i < (uint32_t)AMDGPU_UCODE_ID_MAXIMUM; i++) {
            if (a->adev.firmware.ucode[i].fw == old_fw) {
                a->adev.firmware.ucode[i].fw = NULL;
            }
        }
        if (a->adev.gfx.rlc_fw == old_fw) {
            nagi_phx_clear_rlc_fw_ptrs(&a->adev);
        }
        if (a->dmub_fw == old_fw) {
            a->dmub_fw = NULL;
        }
        if (a->ops.release_firmware && wrap->fw.data) {
            a->ops.release_firmware(a->ops.ctx, wrap->fw.data);
        }
    }
    kfree(wrap);
    *fw = NULL;
}

bool amdgpu_ucode_hdr_version(union amdgpu_firmware_header *hdr, uint16_t hdr_major, uint16_t hdr_minor)
{
    if (!hdr) {
        return false;
    }
    return (hdr->common.header_version_major == hdr_major &&
            hdr->common.header_version_minor == hdr_minor);
}

void amdgpu_ucode_ip_version_decode(struct amdgpu_device *adev, int block_type, char *ucode_prefix, int len)
{
    const char *ip_name = "unknown";
    u32 ver = 0u;
    size_t pos = 0u;
    if (!ucode_prefix || len <= 0) {
        return;
    }
    ucode_prefix[0] = '\0';
    if (!adev || block_type < 0 || block_type >= MAX_HWIP) {
        return;
    }
    ver = adev->ip_versions[block_type][0];
    switch (block_type) {
    case GC_HWIP:    ip_name = "gc"; break;
    case SDMA0_HWIP: ip_name = "sdma"; break;
    case MP0_HWIP:   ip_name = "psp"; break;
    case MP1_HWIP:   ip_name = "smu"; break;
    case DCE_HWIP:   ip_name = "dcn"; break;
    case UVD_HWIP:   ip_name = "vcn"; break;
    default:         ip_name = "ip"; break;
    }
    append_str(ucode_prefix, (size_t)len, &pos, ip_name);
    append_str(ucode_prefix, (size_t)len, &pos, "_");
    append_u32_dec(ucode_prefix, (size_t)len, &pos, (ver >> 24) & 0xFFu);
    append_str(ucode_prefix, (size_t)len, &pos, "_");
    append_u32_dec(ucode_prefix, (size_t)len, &pos, (ver >> 16) & 0xFFu);
    append_str(ucode_prefix, (size_t)len, &pos, "_");
    append_u32_dec(ucode_prefix, (size_t)len, &pos, (ver >> 8) & 0xFFu);
}

void amdgpu_ucode_print_gfx_hdr(const struct common_firmware_header *hdr) { (void)hdr; }
void amdgpu_ucode_print_rlc_hdr(const struct common_firmware_header *hdr) { (void)hdr; }
void amdgpu_ucode_print_sdma_hdr(const struct common_firmware_header *hdr) { (void)hdr; }
void amdgpu_ucode_print_smc_hdr(const struct common_firmware_header *hdr) { (void)hdr; }

bool amdgpu_is_kicker_fw(struct amdgpu_device *adev)
{
    (void)adev;
    return false;
}

int psp_init_toc_microcode(struct psp_context *psp, const char *chip_name)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    const struct psp_firmware_header_v1_0 *toc_hdr;
    uint32_t arr_off, ucode_sz;
    int rc;
    if (!a || !chip_name) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "psp_init_toc_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* Match Linux v7.3 amdgpu_psp.c:3992-4018: load TOC firmware and populate psp->toc descriptors. */
    rc = amdgpu_ucode_request(psp->adev, &psp->toc_fw, AMDGPU_UCODE_REQUIRED, "%s_toc.bin", chip_name);
    if (rc != 0) {
        amdgpu_ucode_release(&psp->toc_fw);
        return rc;
    }
    if (!psp->toc_fw || !psp->toc_fw->data || psp->toc_fw->size < sizeof(*toc_hdr)) {
        amdgpu_ucode_release(&psp->toc_fw);
        return -EINVAL;
    }
    toc_hdr = (const struct psp_firmware_header_v1_0 *)psp->toc_fw->data;
    arr_off = le32_to_cpu(toc_hdr->header.ucode_array_offset_bytes);
    ucode_sz = le32_to_cpu(toc_hdr->header.ucode_size_bytes);
    if (arr_off < sizeof(*toc_hdr) || ucode_sz == 0u ||
        (uint64_t)arr_off + (uint64_t)ucode_sz > (uint64_t)psp->toc_fw->size) {
        amdgpu_ucode_release(&psp->toc_fw);
        return -EINVAL;
    }
    psp->toc.fw_version = le32_to_cpu(toc_hdr->header.ucode_version);
    psp->toc.feature_version = le32_to_cpu(toc_hdr->sos.fw_version);
    psp->toc.size_bytes = ucode_sz;
    psp->toc.start_addr = (uint8_t *)(uintptr_t)toc_hdr + arr_off;
    return 0;
}

static bool ta_slice_valid(size_t fw_size, uint32_t base_off, uint32_t rel_off, uint32_t sz)
{
    uint64_t start = (uint64_t)base_off + (uint64_t)rel_off;
    return (start <= (uint64_t)fw_size) && ((uint64_t)sz <= ((uint64_t)fw_size - start));
}

int psp_init_ta_microcode(struct psp_context *psp, const char *chip_name)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    const struct common_firmware_header *hdr;
    uint16_t major;
    int rc;
    if (!a || !chip_name) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "psp_init_ta_microcode", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* Match Linux v7.3 amdgpu_psp.c:4448-4480: validate TA v1/v2 headers & populate descriptors. */
    rc = amdgpu_ucode_request(psp->adev, &psp->ta_fw, AMDGPU_UCODE_REQUIRED, "%s_ta.bin", chip_name);
    if (rc != 0) {
        amdgpu_ucode_release(&psp->ta_fw);
        return rc;
    }
    if (!psp->ta_fw || !psp->ta_fw->data || psp->ta_fw->size < sizeof(*hdr)) {
        amdgpu_ucode_release(&psp->ta_fw);
        return -EINVAL;
    }
    hdr = (const struct common_firmware_header *)psp->ta_fw->data;
    major = le16_to_cpu(hdr->header_version_major);
    if (major == 1u) {
        const struct ta_firmware_header_v1_0 *ta1 = (const struct ta_firmware_header_v1_0 *)psp->ta_fw->data;
        uint32_t arr_off;
        if (psp->ta_fw->size < sizeof(*ta1)) {
            amdgpu_ucode_release(&psp->ta_fw);
            return -EINVAL;
        }
        arr_off = le32_to_cpu(ta1->header.ucode_array_offset_bytes);
        if (arr_off < sizeof(*ta1) ||
            !ta_slice_valid(psp->ta_fw->size, arr_off, 0u, le32_to_cpu(ta1->xgmi.size_bytes)) ||
            !ta_slice_valid(psp->ta_fw->size, arr_off, le32_to_cpu(ta1->ras.offset_bytes), le32_to_cpu(ta1->ras.size_bytes)) ||
            !ta_slice_valid(psp->ta_fw->size, arr_off, 0u, le32_to_cpu(ta1->hdcp.size_bytes)) ||
            !ta_slice_valid(psp->ta_fw->size, arr_off, le32_to_cpu(ta1->dtm.offset_bytes), le32_to_cpu(ta1->dtm.size_bytes)) ||
            !ta_slice_valid(psp->ta_fw->size, arr_off, le32_to_cpu(ta1->securedisplay.offset_bytes), le32_to_cpu(ta1->securedisplay.size_bytes))) {
            amdgpu_ucode_release(&psp->ta_fw);
            return -EINVAL;
        }
        uint8_t *base_ptr = (uint8_t *)(uintptr_t)ta1 + arr_off;
        psp->xgmi_context.context.bin_desc.fw_version = le32_to_cpu(ta1->xgmi.fw_version);
        psp->xgmi_context.context.bin_desc.size_bytes = le32_to_cpu(ta1->xgmi.size_bytes);
        psp->xgmi_context.context.bin_desc.start_addr = base_ptr;
        psp->ras_context.context.bin_desc.fw_version = le32_to_cpu(ta1->ras.fw_version);
        psp->ras_context.context.bin_desc.size_bytes = le32_to_cpu(ta1->ras.size_bytes);
        psp->ras_context.context.bin_desc.start_addr = base_ptr + le32_to_cpu(ta1->ras.offset_bytes);
        psp->hdcp_context.context.bin_desc.fw_version = le32_to_cpu(ta1->hdcp.fw_version);
        psp->hdcp_context.context.bin_desc.size_bytes = le32_to_cpu(ta1->hdcp.size_bytes);
        psp->hdcp_context.context.bin_desc.start_addr = base_ptr;
        psp->dtm_context.context.bin_desc.fw_version = le32_to_cpu(ta1->dtm.fw_version);
        psp->dtm_context.context.bin_desc.size_bytes = le32_to_cpu(ta1->dtm.size_bytes);
        psp->dtm_context.context.bin_desc.start_addr = base_ptr + le32_to_cpu(ta1->dtm.offset_bytes);
        psp->securedisplay_context.context.bin_desc.fw_version = le32_to_cpu(ta1->securedisplay.fw_version);
        psp->securedisplay_context.context.bin_desc.size_bytes = le32_to_cpu(ta1->securedisplay.size_bytes);
        psp->securedisplay_context.context.bin_desc.start_addr = base_ptr + le32_to_cpu(ta1->securedisplay.offset_bytes);
        psp->ta_fw_version = le32_to_cpu(ta1->header.ucode_version);
        return 0;
    }
    if (major == 2u) {
        const struct ta_firmware_header_v2_0 *ta2 = (const struct ta_firmware_header_v2_0 *)psp->ta_fw->data;
        uint32_t arr_off, cnt;
        if (psp->ta_fw->size < sizeof(*ta2)) {
            amdgpu_ucode_release(&psp->ta_fw);
            return -EINVAL;
        }
        arr_off = le32_to_cpu(ta2->header.ucode_array_offset_bytes);
        cnt = le32_to_cpu(ta2->ta_fw_bin_count);
        if (cnt >= UCODE_MAX_PSP_PACKAGING) {
            amdgpu_ucode_release(&psp->ta_fw);
            return -EINVAL;
        }
        /* ta_fw_bin[] is a flexible array member: verify full descriptor array fits before arr_off and fw->size. */
        size_t needed_hdr = sizeof(*ta2) + (size_t)cnt * sizeof(ta2->ta_fw_bin[0]);
        if (needed_hdr > psp->ta_fw->size || arr_off < needed_hdr) {
            amdgpu_ucode_release(&psp->ta_fw);
            return -EINVAL;
        }
        for (uint32_t i = 0u; i < cnt; i++) {
            const struct psp_fw_bin_desc *desc = &ta2->ta_fw_bin[i];
            uint32_t off = le32_to_cpu(desc->offset_bytes);
            uint32_t sz = le32_to_cpu(desc->size_bytes);
            uint32_t ver = le32_to_cpu(desc->fw_version);
            if (!ta_slice_valid(psp->ta_fw->size, arr_off, off, sz)) {
                amdgpu_ucode_release(&psp->ta_fw);
                return -EINVAL;
            }
            uint8_t *addr = (uint8_t *)(uintptr_t)ta2 + arr_off + off;
            switch (le32_to_cpu(desc->fw_type)) {
            case TA_FW_TYPE_PSP_ASD:
                psp->asd_context.bin_desc.fw_version = ver;
                psp->asd_context.bin_desc.feature_version = ver;
                psp->asd_context.bin_desc.size_bytes = sz;
                psp->asd_context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_XGMI:
            case TA_FW_TYPE_PSP_XGMI_AUX:
                psp->xgmi_context.context.bin_desc.fw_version = ver;
                psp->xgmi_context.context.bin_desc.size_bytes = sz;
                psp->xgmi_context.context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_RAS:
                psp->ras_context.context.bin_desc.fw_version = ver;
                psp->ras_context.context.bin_desc.size_bytes = sz;
                psp->ras_context.context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_HDCP:
                psp->hdcp_context.context.bin_desc.fw_version = ver;
                psp->hdcp_context.context.bin_desc.size_bytes = sz;
                psp->hdcp_context.context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_DTM:
                psp->dtm_context.context.bin_desc.fw_version = ver;
                psp->dtm_context.context.bin_desc.size_bytes = sz;
                psp->dtm_context.context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_RAP:
                psp->rap_context.context.bin_desc.fw_version = ver;
                psp->rap_context.context.bin_desc.size_bytes = sz;
                psp->rap_context.context.bin_desc.start_addr = addr;
                break;
            case TA_FW_TYPE_PSP_SECUREDISPLAY:
                psp->securedisplay_context.context.bin_desc.fw_version = ver;
                psp->securedisplay_context.context.bin_desc.size_bytes = sz;
                psp->securedisplay_context.context.bin_desc.start_addr = addr;
                break;
            default:
                break;
            }
        }
        psp->ta_fw_version = le32_to_cpu(ta2->header.ucode_version);
        return 0;
    }
    amdgpu_ucode_release(&psp->ta_fw);
    return -EINVAL;
}

int psp_copy_fw(struct psp_context *psp, uint8_t *start_addr, uint32_t bin_size)
{
    if (!psp || !psp->adev || !start_addr || bin_size == 0u) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(nagi_phx_from_adev(psp->adev), "psp_copy_fw", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!psp->fw_pri_buf || !psp->fw_pri_bo || (size_t)bin_size > psp->fw_pri_bo->tbo.base.size) {
        return -ENOMEM;
    }
    memcpy(psp->fw_pri_buf, start_addr, bin_size);
    return 0;
}

/* Exact Linux v7.3 amdgpu_psp.c:609-639 semantics:
 * - PSP_WAITREG_CHANGED (BIT(0)): succeeds when unmasked val != reg_val
 * - Otherwise: succeeds when (val & mask) == reg_val
 * - PSP_WAITREG_NOVERBOSE (BIT(1)): suppresses timeout log, NEVER inverts check_changed! */
int psp_wait_for(struct psp_context *psp, uint32_t reg_index, uint32_t reg_val, uint32_t mask, uint32_t flags)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    bool check_changed = (flags & PSP_WAITREG_CHANGED) != 0u;
    bool verbose = (flags & PSP_WAITREG_NOVERBOSE) == 0u;
    uint32_t timeout, before_traps;
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "psp_wait_for", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (!a->ops.stall_us) {
        return nagi_phx_record_trap(a, "psp_wait_for", NAGI_PHX_ERR_NOTSUPP);
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    timeout = psp->adev->usec_timeout ? psp->adev->usec_timeout : 100000u;
    uint32_t last_val = 0u;
    uint32_t elapsed_us = 0u;
    while (elapsed_us < timeout) {
        uint32_t val = amdgpu_device_rreg(psp->adev, reg_index, 0u);
        last_val = val;
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return __atomic_load_n(&a->last_error, __ATOMIC_ACQUIRE);
        }
        if (check_changed) {
            if (val != reg_val) {
                return 0;
            }
        } else {
            if ((val & mask) == reg_val) {
                return 0;
            }
        }
        if (elapsed_us < 100u || !a->ops.sleep_ms) {
            a->ops.stall_us(a->ops.ctx, 1u);
            elapsed_us += 1u;
        } else {
            a->ops.sleep_ms(a->ops.ctx, 1u);
            elapsed_us += 1000u;
        }
    }
    if (verbose) {
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "psp_wait_for timed out reg=0x%x val=0x%08x mask=0x%08x exp=0x%08x chg=%d",
                 reg_index, last_val, mask, reg_val, check_changed ? 1 : 0);
        nagi_phx_log(a, 3u, msg);
    }
    return -ETIME;
}

/* ---- M5 PSP 13.0.4 Runtime Orchestrator (KM ring, LOAD_TOC, SETUP_TMR, LOAD_IP_FW, AUTOLOAD_RLC) ---- */
/* Compile-time verification of ALL 25 required Phoenix PSP 13.0.4 numeric GFX_FW_TYPE_* IDs. */
_Static_assert(GFX_FW_TYPE_SDMA_UCODE_TH0 == 71, "SDMA_TH0 must be 71");
_Static_assert(GFX_FW_TYPE_SDMA_UCODE_TH1 == 72, "SDMA_TH1 must be 72");
_Static_assert(GFX_FW_TYPE_IMU_I == 68, "IMU_I must be 68");
_Static_assert(GFX_FW_TYPE_IMU_D == 69, "IMU_D must be 69");
_Static_assert(GFX_FW_TYPE_RS64_PFP == 87, "RS64_PFP must be 87");
_Static_assert(GFX_FW_TYPE_RS64_ME == 88, "RS64_ME must be 88");
_Static_assert(GFX_FW_TYPE_RS64_MEC == 89, "RS64_MEC must be 89");
_Static_assert(GFX_FW_TYPE_RS64_PFP_P0_STACK == 90, "RS64_PFP_P0_STACK must be 90");
_Static_assert(GFX_FW_TYPE_RS64_PFP_P1_STACK == 91, "RS64_PFP_P1_STACK must be 91");
_Static_assert(GFX_FW_TYPE_RS64_ME_P0_STACK == 92, "RS64_ME_P0_STACK must be 92");
_Static_assert(GFX_FW_TYPE_RS64_ME_P1_STACK == 93, "RS64_ME_P1_STACK must be 93");
_Static_assert(GFX_FW_TYPE_RS64_MEC_P0_STACK == 94, "RS64_MEC_P0_STACK must be 94");
_Static_assert(GFX_FW_TYPE_RS64_MEC_P1_STACK == 95, "RS64_MEC_P1_STACK must be 95");
_Static_assert(GFX_FW_TYPE_RS64_MEC_P2_STACK == 96, "RS64_MEC_P2_STACK must be 96");
_Static_assert(GFX_FW_TYPE_RS64_MEC_P3_STACK == 97, "RS64_MEC_P3_STACK must be 97");
_Static_assert(GFX_FW_TYPE_CP_MES == 33, "PSP 13.0.4 CP_MES must be 33 (NOT 76)");
_Static_assert(GFX_FW_TYPE_MES_STACK == 34, "PSP 13.0.4 MES_STACK must be 34 (NOT 77)");
_Static_assert(GFX_FW_TYPE_CP_MES_KIQ == 81, "PSP 13.0.4 CP_MES_KIQ must be 81 (NOT 78)");
_Static_assert(GFX_FW_TYPE_MES_KIQ_STACK == 82, "PSP 13.0.4 MES_KIQ_STACK must be 82 (NOT 79)");
_Static_assert(GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL == 22, "RLC_RESTORE_LIST_SRM_CNTL must be 22");
_Static_assert(GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM == 20, "RLC_RESTORE_LIST_GPM_MEM must be 20");
_Static_assert(GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM == 21, "RLC_RESTORE_LIST_SRM_MEM must be 21");
_Static_assert(GFX_FW_TYPE_RLC_IRAM == 26, "RLC_IRAM must be 26");
_Static_assert(GFX_FW_TYPE_RLC_DRAM_BOOT == 48, "RLC_DRAM_BOOT must be 48");
_Static_assert(GFX_FW_TYPE_RLC_G == 8, "RLC_G must be 8");
_Static_assert(GFX_FW_TYPE_VCN == 13, "VCN must be 13");
_Static_assert(GFX_FW_TYPE_VCN0_RAM == 49, "VCN0_RAM must be 49");
_Static_assert(GFX_FW_TYPE_DMUB == 51, "DMUB must be 51");

static void psp_record_load(NagiPhxAdapter *a, uint32_t fw_type)
{
    if (a && a->psp_load_count < NAGI_PHX_MAX_PSP_CMDS) {
        a->psp_load_log[a->psp_load_count++] = fw_type;
    }
}

static int psp_submit_cmd(NagiPhxAdapter *a,
                          const struct psp_gfx_cmd_resp *src_cmd,
                          struct amdgpu_firmware_info *ucode)
{
    struct psp_context *psp = &a->adev.psp;
    struct psp_ring *ring = &psp->km_ring;
    struct psp_gfx_rb_frame *frame;
    uint32_t wptr_dw, next_wptr_dw, fence_val, timeout;
    uint32_t before_traps;
    uint64_t wptr_bytes;

    if (!a || !src_cmd || !a->psp_ring_active || !ring->ring_mem ||
        !psp->cmd_buf_mem || !psp->fence_buf || !psp->funcs ||
        !psp->funcs->ring_get_wptr || !psp->funcs->ring_set_wptr) {
        return -EINVAL;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    /* Match Linux v7.3 amdgpu_psp.c:739-741 & 3954-3962: zero full cmd buffer, copy src_cmd,
     * and leave buf_size/buf_version/frame->cmd_buf_size zeroed as upstream Linux does. */
    memset(psp->cmd_buf_mem, 0, PSP_CMD_BUFFER_SIZE);
    memcpy(psp->cmd_buf_mem, src_cmd, sizeof(*src_cmd));
    psp->cmd_buf_mem->resp.status = 0u;

    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    wptr_dw = psp->funcs->ring_get_wptr(psp);
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return nagi_phx_first_or_last_error(a);
    }
    /* C2: promote to uint64_t BEFORE multiplying by 4; fail closed on OOB or unaligned wptr (NEVER wrap to 0!). */
    wptr_bytes = (uint64_t)wptr_dw * 4ULL;
    if (ring->ring_size < sizeof(*frame) ||
        (wptr_bytes % (uint64_t)sizeof(*frame)) != 0ULL ||
        wptr_bytes > (uint64_t)ring->ring_size - (uint64_t)sizeof(*frame)) {
        return -EIO;
    }
    frame = (struct psp_gfx_rb_frame *)((uint8_t *)ring->ring_mem + (size_t)wptr_bytes);
    memset(frame, 0, sizeof(*frame));
    fence_val = (uint32_t)__atomic_add_fetch(&psp->fence_value.counter, 1, __ATOMIC_ACQ_REL);
    if (fence_val == 0u) {
        fence_val = (uint32_t)__atomic_add_fetch(&psp->fence_value.counter, 1, __ATOMIC_ACQ_REL);
    }
    frame->cmd_buf_addr_lo = lower_32_bits(psp->cmd_buf_mc_addr);
    frame->cmd_buf_addr_hi = upper_32_bits(psp->cmd_buf_mc_addr);
    frame->fence_addr_lo = lower_32_bits(psp->fence_buf_mc_addr);
    frame->fence_addr_hi = upper_32_bits(psp->fence_buf_mc_addr);
    frame->fence_value = fence_val;
    mb();

    next_wptr_dw = (uint32_t)(((wptr_bytes + (uint64_t)sizeof(*frame)) % (uint64_t)ring->ring_size) / 4ULL);
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    psp->funcs->ring_set_wptr(psp, next_wptr_dw);
    if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return nagi_phx_first_or_last_error(a);
    }

    timeout = a->adev.usec_timeout ? a->adev.usec_timeout : 100000u;
    for (uint32_t i = 0u; i < timeout; i++) {
        if (__atomic_load_n((uint32_t *)psp->fence_buf, __ATOMIC_ACQUIRE) == fence_val) {
            rmb();
            uint32_t st = __atomic_load_n(&psp->cmd_buf_mem->resp.status, __ATOMIC_ACQUIRE);
            if (st != 0u) {
                dev_printk_("e", a, "psp cmd=0x%x resp=0x%x tmr=0x%x fw=%u",
                            src_cmd->cmd_id, st,
                            __atomic_load_n(&psp->cmd_buf_mem->resp.tmr_size, __ATOMIC_ACQUIRE),
                            (src_cmd->cmd_id == GFX_CMD_ID_LOAD_IP_FW) ? (uint32_t)src_cmd->cmd.cmd_load_ip_fw.fw_type : 0u);
                return -EIO;
            }
            /* Match Linux v7.3 amdgpu_psp.c:801-804: capture TMR address returned by PSP
             * for LOAD_IP_FW so consumers like vcn_v4_0_mc_resume() program the true TMR VA. */
            if (ucode) {
                ucode->tmr_mc_addr_lo = __atomic_load_n(&psp->cmd_buf_mem->resp.fw_addr_lo, __ATOMIC_ACQUIRE);
                ucode->tmr_mc_addr_hi = __atomic_load_n(&psp->cmd_buf_mem->resp.fw_addr_hi, __ATOMIC_ACQUIRE);
            }
            return 0;
        }
        if (i < 50u && a->ops.stall_us) {
            a->ops.stall_us(a->ops.ctx, 1u);
        } else if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
            i += 999u;
        } else if (a->ops.stall_us) {
            a->ops.stall_us(a->ops.ctx, 50u);
            i += 49u;
        } else {
            break;
        }
    }
    dev_printk_("e", a, "psp cmd=0x%x timeout fence=%u obs=%u",
                src_cmd->cmd_id, fence_val,
                __atomic_load_n((uint32_t *)psp->fence_buf, __ATOMIC_ACQUIRE));
    return -ETIME;
}

static bool extract_ucode_slice(struct amdgpu_device *adev,
                                enum AMDGPU_UCODE_ID id,
                                enum psp_gfx_fw_type *out_fw_type,
                                const uint8_t **out_ptr,
                                uint32_t *out_size)
{
    const struct firmware *fw = adev->firmware.ucode[id].fw;
    const struct common_firmware_header *hdr;
    if (!fw || !fw->data || fw->size < sizeof(*hdr)) {
        return false;
    }
    hdr = (const struct common_firmware_header *)fw->data;
    switch (id) {
    case AMDGPU_UCODE_ID_SDMA_UCODE_TH0: {
        const struct sdma_firmware_header_v2_0 *s2 = (const struct sdma_firmware_header_v2_0 *)fw->data;
        uint32_t off = le32_to_cpu(s2->header.ucode_array_offset_bytes);
        uint32_t sz = le32_to_cpu(s2->ctx_ucode_size_bytes);
        if (fw->size < sizeof(*s2) || sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_SDMA_UCODE_TH0;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_SDMA_UCODE_TH1: {
        const struct sdma_firmware_header_v2_0 *s2 = (const struct sdma_firmware_header_v2_0 *)fw->data;
        uint32_t off = le32_to_cpu(s2->ctl_ucode_offset);
        uint32_t sz = le32_to_cpu(s2->ctl_ucode_size_bytes);
        if (fw->size < sizeof(*s2) || sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_SDMA_UCODE_TH1;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_IMU_I:
    case AMDGPU_UCODE_ID_IMU_D: {
        const struct imu_firmware_header_v1_0 *ih = (const struct imu_firmware_header_v1_0 *)fw->data;
        uint32_t off = le32_to_cpu(ih->header.ucode_array_offset_bytes);
        uint32_t i_sz = le32_to_cpu(ih->imu_iram_ucode_size_bytes);
        uint32_t d_sz = le32_to_cpu(ih->imu_dram_ucode_size_bytes);
        if (fw->size < sizeof(*ih)) return false;
        if (id == AMDGPU_UCODE_ID_IMU_I) {
            if (i_sz == 0u || (uint64_t)off + i_sz > fw->size) return false;
            *out_fw_type = GFX_FW_TYPE_IMU_I;
            *out_ptr = fw->data + off;
            *out_size = i_sz;
            return true;
        }
        if (d_sz == 0u || (uint64_t)off + i_sz + d_sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_IMU_D;
        *out_ptr = fw->data + off + i_sz;
        *out_size = d_sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_PFP:
    case AMDGPU_UCODE_ID_CP_ME: {
        uint32_t off = le32_to_cpu(hdr->ucode_array_offset_bytes);
        uint32_t sz = le32_to_cpu(hdr->ucode_size_bytes);
        if (sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = (id == AMDGPU_UCODE_ID_CP_PFP) ? GFX_FW_TYPE_CP_PFP : GFX_FW_TYPE_CP_ME;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_MEC1: {
        const struct gfx_firmware_header_v1_0 *g1;
        uint32_t off;
        uint32_t total_sz;
        uint64_t jt_sz;
        uint32_t sz;
        if (fw->size < sizeof(*g1)) return false;
        g1 = (const struct gfx_firmware_header_v1_0 *)fw->data;
        off = le32_to_cpu(hdr->ucode_array_offset_bytes);
        total_sz = le32_to_cpu(hdr->ucode_size_bytes);
        jt_sz = (uint64_t)le32_to_cpu(g1->jt_size) * 4ULL;
        if (jt_sz >= (uint64_t)total_sz) return false;
        sz = total_sz - (uint32_t)jt_sz;
        if (sz == 0u || (uint64_t)off + (uint64_t)sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_CP_MEC;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_MEC1_JT: {
        const struct gfx_firmware_header_v1_0 *g1;
        uint64_t base_off;
        uint64_t jt_off;
        uint64_t jt_sz;
        if (fw->size < sizeof(*g1)) return false;
        g1 = (const struct gfx_firmware_header_v1_0 *)fw->data;
        base_off = (uint64_t)le32_to_cpu(hdr->ucode_array_offset_bytes);
        jt_off = (uint64_t)le32_to_cpu(g1->jt_offset) * 4ULL;
        jt_sz = (uint64_t)le32_to_cpu(g1->jt_size) * 4ULL;
        if (jt_sz == 0ULL || jt_sz > UINT32_MAX ||
            jt_off > (uint64_t)fw->size ||
            base_off > (uint64_t)fw->size - jt_off ||
            jt_sz > (uint64_t)fw->size - (base_off + jt_off)) return false;
        *out_fw_type = GFX_FW_TYPE_CP_MEC_ME1;
        *out_ptr = fw->data + base_off + jt_off;
        *out_size = (uint32_t)jt_sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_RS64_PFP:
    case AMDGPU_UCODE_ID_CP_RS64_ME:
    case AMDGPU_UCODE_ID_CP_RS64_MEC: {
        const struct gfx_firmware_header_v2_0 *g2 = (const struct gfx_firmware_header_v2_0 *)fw->data;
        uint32_t off = le32_to_cpu(g2->ucode_offset_bytes);
        uint32_t sz = le32_to_cpu(g2->ucode_size_bytes);
        if (fw->size < sizeof(*g2) || sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = (id == AMDGPU_UCODE_ID_CP_RS64_PFP) ? GFX_FW_TYPE_RS64_PFP :
                       (id == AMDGPU_UCODE_ID_CP_RS64_ME)  ? GFX_FW_TYPE_RS64_ME :
                                                             GFX_FW_TYPE_RS64_MEC;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK:
    case AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK: {
        const struct gfx_firmware_header_v2_0 *g2 = (const struct gfx_firmware_header_v2_0 *)fw->data;
        uint32_t off = le32_to_cpu(g2->data_offset_bytes);
        uint32_t sz = le32_to_cpu(g2->data_size_bytes);
        if (fw->size < sizeof(*g2) || sz == 0u || (uint64_t)off + sz > fw->size) return false;
        switch (id) {
        case AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK: *out_fw_type = GFX_FW_TYPE_RS64_PFP_P0_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK: *out_fw_type = GFX_FW_TYPE_RS64_PFP_P1_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK:  *out_fw_type = GFX_FW_TYPE_RS64_ME_P0_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK:  *out_fw_type = GFX_FW_TYPE_RS64_ME_P1_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK: *out_fw_type = GFX_FW_TYPE_RS64_MEC_P0_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK: *out_fw_type = GFX_FW_TYPE_RS64_MEC_P1_STACK; break;
        case AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK: *out_fw_type = GFX_FW_TYPE_RS64_MEC_P2_STACK; break;
        default:                                   *out_fw_type = GFX_FW_TYPE_RS64_MEC_P3_STACK; break;
        }
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_CP_MES:
    case AMDGPU_UCODE_ID_CP_MES_DATA:
    case AMDGPU_UCODE_ID_CP_MES1:
    case AMDGPU_UCODE_ID_CP_MES1_DATA: {
        const struct mes_firmware_header_v1_0 *mh = (const struct mes_firmware_header_v1_0 *)fw->data;
        bool is_data = (id == AMDGPU_UCODE_ID_CP_MES_DATA || id == AMDGPU_UCODE_ID_CP_MES1_DATA);
        uint32_t off = le32_to_cpu(is_data ? mh->mes_ucode_data_offset_bytes : mh->mes_ucode_offset_bytes);
        uint32_t sz = le32_to_cpu(is_data ? mh->mes_ucode_data_size_bytes : mh->mes_ucode_size_bytes);
        if (fw->size < sizeof(*mh) || sz == 0u || (uint64_t)off + sz > fw->size) return false;
        if (id == AMDGPU_UCODE_ID_CP_MES) *out_fw_type = GFX_FW_TYPE_CP_MES;
        else if (id == AMDGPU_UCODE_ID_CP_MES_DATA) *out_fw_type = GFX_FW_TYPE_MES_STACK;
        else if (id == AMDGPU_UCODE_ID_CP_MES1) *out_fw_type = GFX_FW_TYPE_CP_MES_KIQ;
        else *out_fw_type = GFX_FW_TYPE_MES_KIQ_STACK;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL:
        if (!adev->gfx.rlc.save_restore_list_cntl || !adev->gfx.rlc.save_restore_list_cntl_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL;
        *out_ptr = adev->gfx.rlc.save_restore_list_cntl;
        *out_size = adev->gfx.rlc.save_restore_list_cntl_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_RESTORE_LIST_GPM_MEM:
        if (!adev->gfx.rlc.save_restore_list_gpm || !adev->gfx.rlc.save_restore_list_gpm_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM;
        *out_ptr = adev->gfx.rlc.save_restore_list_gpm;
        *out_size = adev->gfx.rlc.save_restore_list_gpm_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_RESTORE_LIST_SRM_MEM:
        if (!adev->gfx.rlc.save_restore_list_srm || !adev->gfx.rlc.save_restore_list_srm_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM;
        *out_ptr = adev->gfx.rlc.save_restore_list_srm;
        *out_size = adev->gfx.rlc.save_restore_list_srm_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_IRAM:
        if (!adev->gfx.rlc.rlc_iram_ucode || !adev->gfx.rlc.rlc_iram_ucode_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_IRAM;
        *out_ptr = adev->gfx.rlc.rlc_iram_ucode;
        *out_size = adev->gfx.rlc.rlc_iram_ucode_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_DRAM:
        if (!adev->gfx.rlc.rlc_dram_ucode || !adev->gfx.rlc.rlc_dram_ucode_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_DRAM_BOOT;
        *out_ptr = adev->gfx.rlc.rlc_dram_ucode;
        *out_size = adev->gfx.rlc.rlc_dram_ucode_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_P:
        if (!adev->gfx.rlc.rlcp_ucode || !adev->gfx.rlc.rlcp_ucode_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_P;
        *out_ptr = adev->gfx.rlc.rlcp_ucode;
        *out_size = adev->gfx.rlc.rlcp_ucode_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_V:
        if (!adev->gfx.rlc.rlcv_ucode || !adev->gfx.rlc.rlcv_ucode_size_bytes) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_V;
        *out_ptr = adev->gfx.rlc.rlcv_ucode;
        *out_size = adev->gfx.rlc.rlcv_ucode_size_bytes;
        return true;
    case AMDGPU_UCODE_ID_RLC_G: {
        uint32_t off = le32_to_cpu(hdr->ucode_array_offset_bytes);
        uint32_t sz = le32_to_cpu(hdr->ucode_size_bytes);
        if (sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_RLC_G;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    case AMDGPU_UCODE_ID_VCN: {
        /* Linux v7.3 amdgpu_psp.c:3509-3513: VCN 4.0.2 common header payload -> GFX_FW_TYPE_VCN (13). */
        uint32_t off = le32_to_cpu(hdr->ucode_array_offset_bytes);
        uint32_t sz = le32_to_cpu(hdr->ucode_size_bytes);
        if (sz == 0u || (uint64_t)off + sz > fw->size) return false;
        *out_fw_type = GFX_FW_TYPE_VCN;
        *out_ptr = fw->data + off;
        *out_size = sz;
        return true;
    }
    default:
        return false;
    }
}

int nagi_phx_psp_hw_init(NagiPhxAdapter *a)
{
    static const enum AMDGPU_UCODE_ID k_load_order[] = {
        AMDGPU_UCODE_ID_SDMA_UCODE_TH0,
        AMDGPU_UCODE_ID_SDMA_UCODE_TH1,
        AMDGPU_UCODE_ID_IMU_I,
        AMDGPU_UCODE_ID_IMU_D,
        AMDGPU_UCODE_ID_CP_PFP,
        AMDGPU_UCODE_ID_CP_ME,
        AMDGPU_UCODE_ID_CP_MEC1,
        /* Linux v7.3 amdgpu_psp.c:3491 fw_load_skip_check(): skip CP_MEC1_JT when RLC autoload is enabled. */
        AMDGPU_UCODE_ID_CP_RS64_PFP,
        AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK,
        AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK,
        AMDGPU_UCODE_ID_CP_RS64_ME,
        AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK,
        AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK,
        AMDGPU_UCODE_ID_CP_RS64_MEC,
        AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK,
        AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK,
        AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK,
        AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK,
        AMDGPU_UCODE_ID_CP_MES,
        AMDGPU_UCODE_ID_CP_MES_DATA,
        AMDGPU_UCODE_ID_CP_MES1,
        AMDGPU_UCODE_ID_CP_MES1_DATA,
        AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL,
        AMDGPU_UCODE_ID_RLC_RESTORE_LIST_GPM_MEM,
        AMDGPU_UCODE_ID_RLC_RESTORE_LIST_SRM_MEM,
        AMDGPU_UCODE_ID_RLC_IRAM,
        AMDGPU_UCODE_ID_RLC_DRAM,
        AMDGPU_UCODE_ID_RLC_P,
        AMDGPU_UCODE_ID_RLC_V,
        AMDGPU_UCODE_ID_RLC_G,
        AMDGPU_UCODE_ID_VCN,
    };
    struct amdgpu_device *adev;
    struct psp_context *psp;
    struct psp_gfx_cmd_resp *cmd;
    uint32_t tmr_size;
    bool loaded_mes0 = false, loaded_mes0_data = false;
    bool loaded_mes1 = false, loaded_mes1_data = false, loaded_rlc_g = false;
    int rc;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(a, "nagi_phx_psp_hw_init", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    if (nagi_phx_hw_access_lost(a)) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    adev = &a->adev;
    psp = &adev->psp;
    if (!psp->funcs || !psp->funcs->init_microcode || !psp->funcs->ring_create) {
        return NAGI_PHX_ERR_NOTSUPP;
    }

    /* C1: verify PSP SOS alive (C2PMSG_81 != 0) BEFORE allocating or creating KM ring! */
    {
        uint32_t before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
        uint32_t sol_reg = RREG32_SOC15(MP0, 0, regMP0_SMN_C2PMSG_81);
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return nagi_phx_first_or_last_error(a);
        }
        if (sol_reg == 0u) {
            return -ENODEV;
        }
    }

    a->psp_load_count = 0u;
    a->psp_autoload_issued = false;
    a->psp_ring_active = false;
    __atomic_store_n(&psp->fence_value.counter, 0, __ATOMIC_RELEASE);

    /* 1. Load PSP 13.0.4 TOC + TA microcode if not already loaded. */
    if (!psp->toc_fw) {
        rc = psp->funcs->init_microcode(psp);
        if (rc != 0) {
            return rc;
        }
    }
    if (!psp->toc.start_addr || psp->toc.size_bytes == 0u) {
        return -EINVAL;
    }

    /* 2. Allocate staging BO (fw_pri_bo), KM ring BO, command buffer BO, and fence BO. */
    rc = amdgpu_bo_create_kernel(adev, NAGI_PHX_PSP_FIXED_STAGING, PAGE_SIZE,
                                 AMDGPU_GEM_DOMAIN_GTT,
                                 &psp->fw_pri_bo, &psp->fw_pri_mc_addr, &psp->fw_pri_buf);
    if (rc != 0) {
        goto err_fail;
    }
    psp->km_ring.ring_type = PSP_RING_TYPE__KM;
    psp->km_ring.ring_size = PAGE_SIZE;
    rc = amdgpu_bo_create_kernel(adev, psp->km_ring.ring_size, PAGE_SIZE,
                                 AMDGPU_GEM_DOMAIN_GTT,
                                 &adev->firmware.rbuf, &psp->km_ring.ring_mem_mc_addr,
                                 (void **)&psp->km_ring.ring_mem);
    if (rc != 0) {
        goto err_fail;
    }
    rc = amdgpu_bo_create_kernel(adev, PSP_CMD_BUFFER_SIZE, PAGE_SIZE,
                                 AMDGPU_GEM_DOMAIN_GTT,
                                 &psp->cmd_buf_bo, &psp->cmd_buf_mc_addr,
                                 (void **)&psp->cmd_buf_mem);
    if (rc != 0) {
        goto err_fail;
    }
    rc = amdgpu_bo_create_kernel(adev, PSP_FENCE_BUFFER_SIZE, PAGE_SIZE,
                                 AMDGPU_GEM_DOMAIN_GTT,
                                 &psp->fence_buf_bo, &psp->fence_buf_mc_addr,
                                 &psp->fence_buf);
    if (rc != 0) {
        goto err_fail;
    }
    memset(psp->fence_buf, 0, PSP_FENCE_BUFFER_SIZE);

    /* 3. Create KM ring via compiled psp_v13_0_4_ring_create. */
    rc = psp->funcs->ring_create(psp, PSP_RING_TYPE__KM);
    if (rc != 0) {
        /* ring_create may have programmed C2PMSG_69/70/64 with adev->firmware.rbuf before
         * timing out/failing — quarantine rbuf and forbid same-boot rebind instead of freeing it
         * while PSP hardware may still read it! */
        if (adev->firmware.rbuf) {
            nagi_phx_quarantine_tracked_bo(a, adev->firmware.rbuf);
            __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
            nagi_phx_sync_journal_quarantine(a);
        }
        goto err_fail;
    }
    a->psp_ring_active = true;

    /* 4. LOAD_TOC using off-stack a->psp_cmd_buf (C1: NEVER fabricate tmr_size < PAGE_SIZE!). */
    cmd = &a->psp_cmd_buf;
    rc = psp_copy_fw(psp, psp->toc.start_addr, psp->toc.size_bytes);
    if (rc != 0) {
        goto err_fail;
    }
    nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
    memset(cmd, 0, sizeof(*cmd));
    cmd->cmd_id = GFX_CMD_ID_LOAD_TOC;
    cmd->cmd.cmd_load_toc.toc_phy_addr_lo = lower_32_bits(psp->fw_pri_mc_addr);
    cmd->cmd.cmd_load_toc.toc_phy_addr_hi = upper_32_bits(psp->fw_pri_mc_addr);
    cmd->cmd.cmd_load_toc.toc_size = psp->toc.size_bytes;
    rc = psp_submit_cmd(a, cmd, NULL);
    if (rc == 0) {
        tmr_size = __atomic_load_n(&psp->cmd_buf_mem->resp.tmr_size, __ATOMIC_ACQUIRE);
    }
    nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
    if (rc != 0) {
        goto err_fail;
    }
    /* scope psp_load_log strictly to GFX_CMD_ID_LOAD_IP_FW numeric fw_type values
     * (never record LOAD_TOC / SETUP_TMR / AUTOLOAD_RLC in the LOAD_IP_FW trace!). */
    if (tmr_size < PAGE_SIZE || tmr_size > 0x4000000u) {
        dev_printk_("e", a, "psp load_toc bad tmr_size=0x%x", tmr_size);
        rc = -EIO;
        goto err_fail;
    }
    dev_printk_("i", a, "psp load_toc ok tmr_size=0x%x", tmr_size);

    /* 5. Allocate TMR BO (1 MiB PSP_TMR_ALIGNMENT) and issue SETUP_TMR with APU system_phy_addr
     *    matching Linux v7.3 amdgpu_psp.c:838-848 & 913-916. */
    rc = amdgpu_bo_create_kernel(adev, tmr_size, PSP_TMR_ALIGNMENT,
                                 AMDGPU_GEM_DOMAIN_VRAM,
                                 &psp->tmr_bo, &psp->tmr_mc_addr, NULL);
    if (rc != 0) {
        dev_printk_("e", a, "psp tmr alloc fail sz=0x%x rc=%d", tmr_size, rc);
        goto err_fail;
    }
    {
        uint64_t tmr_pa = 0ULL;
        if (a->inv.is_apu) {
            if (psp->tmr_mc_addr < adev->gmc.vram_start ||
                (psp->tmr_mc_addr - adev->gmc.vram_start) > (UINT64_MAX - adev->vm_manager.vram_base_offset)) {
                rc = -EINVAL;
                goto err_fail;
            }
            tmr_pa = (psp->tmr_mc_addr - adev->gmc.vram_start) + adev->vm_manager.vram_base_offset;
        }
        nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
        memset(cmd, 0, sizeof(*cmd));
        cmd->cmd_id = GFX_CMD_ID_SETUP_TMR;
        cmd->cmd.cmd_setup_tmr.buf_phy_addr_lo = lower_32_bits(psp->tmr_mc_addr);
        cmd->cmd.cmd_setup_tmr.buf_phy_addr_hi = upper_32_bits(psp->tmr_mc_addr);
        cmd->cmd.cmd_setup_tmr.buf_size = tmr_size;
        if (a->inv.is_apu) {
            cmd->cmd.cmd_setup_tmr.bitfield.virt_phy_addr = 1u;
            cmd->cmd.cmd_setup_tmr.system_phy_addr_lo = lower_32_bits(tmr_pa);
            cmd->cmd.cmd_setup_tmr.system_phy_addr_hi = upper_32_bits(tmr_pa);
        }
        rc = psp_submit_cmd(a, cmd, NULL);
        nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
        if (rc != 0) {
            goto err_fail;
        }
        dev_printk_("i", a, "psp setup_tmr ok mc=0x%llx pa=0x%llx sz=0x%x",
                    (unsigned long long)psp->tmr_mc_addr, (unsigned long long)tmr_pa, tmr_size);
    }

    /* 6. LOAD_IP_FW in exact Phoenix PSP 13.0.4 dependency order (fail closed on ANY
     *    missing/malformed required ucode slice; MES 33/34 & 81/82 strictly BEFORE RLC_G 8). */
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(k_load_order) / sizeof(k_load_order[0])); i++) {
        enum AMDGPU_UCODE_ID uid = k_load_order[i];
        enum psp_gfx_fw_type fw_type = GFX_FW_TYPE_NONE;
        const uint8_t *fw_ptr = NULL;
        uint32_t fw_sz = 0u;
        bool is_f32_cp = (uid == AMDGPU_UCODE_ID_CP_PFP || uid == AMDGPU_UCODE_ID_CP_ME ||
                          uid == AMDGPU_UCODE_ID_CP_MEC1 || uid == AMDGPU_UCODE_ID_CP_MEC1_JT);
        bool is_rs64_cp = (uid == AMDGPU_UCODE_ID_CP_RS64_PFP ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_PFP_P0_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_PFP_P1_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_ME ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_ME_P0_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_ME_P1_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_MEC ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_MEC_P0_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_MEC_P1_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_MEC_P2_STACK ||
                           uid == AMDGPU_UCODE_ID_CP_RS64_MEC_P3_STACK);
        if ((adev->gfx.rs64_enable && is_f32_cp) || (!adev->gfx.rs64_enable && is_rs64_cp)) {
            continue;
        }
        if (uid == AMDGPU_UCODE_ID_VCN &&
            (!a->inv.enable_vcn || a->vcn_state != NAGI_PHX_HARVEST_PRESENT)) {
            continue;
        }
        bool is_optional = (uid == AMDGPU_UCODE_ID_RLC_RESTORE_LIST_CNTL ||
                            uid == AMDGPU_UCODE_ID_RLC_P ||
                            uid == AMDGPU_UCODE_ID_RLC_V);
        if (!extract_ucode_slice(adev, uid, &fw_type, &fw_ptr, &fw_sz)) {
            if (is_optional) {
                continue;
            }
            dev_printk_("e", a, "psp extract_ucode fail uid=%u rs64=%u",
                        (uint32_t)uid, (uint32_t)(adev->gfx.rs64_enable ? 1u : 0u));
            rc = -EINVAL;
            goto err_fail;
        }
        /* Hard invariant: ALL 4 MES sections (33,34,81,82) MUST load before RLC_G (8)! */
        if (fw_type == GFX_FW_TYPE_RLC_G && adev->enable_mes &&
            (!loaded_mes0 || !loaded_mes0_data || !loaded_mes1 || !loaded_mes1_data)) {
            rc = NAGI_PHX_ERR_INVALID;
            goto err_fail;
        }
        rc = psp_copy_fw(psp, (uint8_t *)(uintptr_t)fw_ptr, fw_sz);
        if (rc != 0) {
            goto err_fail;
        }
        nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
        memset(cmd, 0, sizeof(*cmd));
        cmd->cmd_id = GFX_CMD_ID_LOAD_IP_FW;
        cmd->cmd.cmd_load_ip_fw.fw_phy_addr_lo = lower_32_bits(psp->fw_pri_mc_addr);
        cmd->cmd.cmd_load_ip_fw.fw_phy_addr_hi = upper_32_bits(psp->fw_pri_mc_addr);
        cmd->cmd.cmd_load_ip_fw.fw_size = fw_sz;
        cmd->cmd.cmd_load_ip_fw.fw_type = fw_type;
        rc = psp_submit_cmd(a, cmd, &adev->firmware.ucode[uid]);
        nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
        if (rc != 0) {
            goto err_fail;
        }
        if (uid == AMDGPU_UCODE_ID_VCN &&
            (adev->firmware.ucode[uid].tmr_mc_addr_lo | adev->firmware.ucode[uid].tmr_mc_addr_hi) == 0u) {
            dev_printk_("e", a, "psp load vcn returned zero tmr_mc_addr");
            rc = -EIO;
            goto err_fail;
        }
        psp_record_load(a, (uint32_t)fw_type);
        if (fw_type == GFX_FW_TYPE_CP_MES) {
            loaded_mes0 = true;
        } else if (fw_type == GFX_FW_TYPE_MES_STACK) {
            loaded_mes0_data = true;
        } else if (fw_type == GFX_FW_TYPE_CP_MES_KIQ) {
            loaded_mes1 = true;
        } else if (fw_type == GFX_FW_TYPE_MES_KIQ_STACK) {
            loaded_mes1_data = true;
        } else if (fw_type == GFX_FW_TYPE_RLC_G) {
            loaded_rlc_g = true;
        }
    }

    if (adev->enable_mes && (!loaded_mes0 || !loaded_mes0_data || !loaded_mes1 || !loaded_mes1_data || !loaded_rlc_g)) {
        rc = NAGI_PHX_ERR_INVALID;
        goto err_fail;
    }

    /* 7. AUTOLOAD_RLC (only after MES0/1 + RLC_G are authenticated into TMR). */
    nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
    memset(cmd, 0, sizeof(*cmd));
    cmd->cmd_id = GFX_CMD_ID_AUTOLOAD_RLC;
    rc = psp_submit_cmd(a, cmd, NULL);
    nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
    if (rc != 0) {
        goto err_fail;
    }
    a->psp_autoload_issued = true;
    dev_printk_("i", a, "psp hw_init ok loaded=%u rs64=%u",
                a->psp_load_count, (uint32_t)(adev->gfx.rs64_enable ? 1u : 0u));
    return NAGI_PHX_OK;

err_fail:
    (void)nagi_phx_psp_hw_fini(a, nagi_phx_hw_access_lost(a));
    return rc;
}

int nagi_phx_psp_hw_fini(NagiPhxAdapter *a, bool hw_access_lost)
{
    struct amdgpu_device *adev;
    struct psp_context *psp;
    int first_err = NAGI_PHX_OK;
    bool lost;
    bool need_quarantine = false;

    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    adev = &a->adev;
    psp = &adev->psp;
    lost = hw_access_lost || nagi_phx_hw_access_lost(a);

    if (a->psp_ring_active) {
        if (lost) {
            /* cannot stop active PSP KM ring or destroy TMR when hw_access_lost!
             * Quarantine all PSP DMA BOs until confirmed GPU halt and forbid same-boot rebind. */
            first_err = NAGI_PHX_ERR_NOT_READY;
            need_quarantine = true;
        } else {
            if (psp->tmr_bo) {
                struct psp_gfx_cmd_resp *cmd = &a->psp_cmd_buf;
                int trc;
                nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
                memset(cmd, 0, sizeof(*cmd));
                cmd->cmd_id = GFX_CMD_ID_DESTROY_TMR;
                trc = psp_submit_cmd(a, cmd, NULL);
                nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
                if (trc != 0) {
                    if (first_err == NAGI_PHX_OK) {
                        first_err = trc;
                    }
                    need_quarantine = true;
                }
            }
            if (psp->funcs && psp->funcs->ring_destroy) {
                int drc = psp->funcs->ring_destroy(psp, PSP_RING_TYPE__KM);
                if (drc != 0) {
                    if (first_err == NAGI_PHX_OK) {
                        first_err = drc;
                    }
                    need_quarantine = true;
                }
            }
        }
    }
    a->psp_ring_active = false;
    a->psp_autoload_issued = false;

    if (need_quarantine && !__atomic_load_n(&a->gpu_halt_confirmed, __ATOMIC_ACQUIRE)) {
        if (psp->tmr_bo) {
            nagi_phx_quarantine_tracked_bo(a, psp->tmr_bo);
        }
        if (psp->fence_buf_bo) {
            nagi_phx_quarantine_tracked_bo(a, psp->fence_buf_bo);
        }
        if (psp->cmd_buf_bo) {
            nagi_phx_quarantine_tracked_bo(a, psp->cmd_buf_bo);
        }
        if (adev->firmware.rbuf) {
            nagi_phx_quarantine_tracked_bo(a, adev->firmware.rbuf);
        }
        if (psp->fw_pri_bo) {
            nagi_phx_quarantine_tracked_bo(a, psp->fw_pri_bo);
        }
        __atomic_store_n(&a->same_boot_rebind_forbidden, true, __ATOMIC_RELEASE);
        nagi_phx_sync_journal_quarantine(a);
    }

    if (psp->tmr_bo) {
        amdgpu_bo_free_kernel(&psp->tmr_bo, &psp->tmr_mc_addr, NULL);
    }
    if (psp->fence_buf_bo) {
        amdgpu_bo_free_kernel(&psp->fence_buf_bo, &psp->fence_buf_mc_addr, &psp->fence_buf);
    }
    if (psp->cmd_buf_bo) {
        amdgpu_bo_free_kernel(&psp->cmd_buf_bo, &psp->cmd_buf_mc_addr, (void **)&psp->cmd_buf_mem);
    }
    if (adev->firmware.rbuf) {
        amdgpu_bo_free_kernel(&adev->firmware.rbuf, &psp->km_ring.ring_mem_mc_addr,
                              (void **)&psp->km_ring.ring_mem);
    }
    if (psp->fw_pri_bo) {
        amdgpu_bo_free_kernel(&psp->fw_pri_bo, &psp->fw_pri_mc_addr, &psp->fw_pri_buf);
    }
    if (psp->toc_fw) {
        amdgpu_ucode_release(&psp->toc_fw);
        memset(&psp->toc, 0, sizeof(psp->toc));
    }
    if (psp->ta_fw) {
        amdgpu_ucode_release(&psp->ta_fw);
    }
    return first_err;
}

int nagi_phx_psp_get_load_trace(const NagiPhxAdapter *adapter,
                                uint32_t *out_fw_types,
                                uint32_t max_entries,
                                uint32_t *out_count,
                                bool *out_autoload_issued)
{
    uint32_t copy_n;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    copy_n = adapter->psp_load_count;
    if (copy_n > NAGI_PHX_MAX_PSP_CMDS) {
        copy_n = NAGI_PHX_MAX_PSP_CMDS;
    }
    if (out_fw_types && max_entries > 0u) {
        uint32_t n = (copy_n < max_entries) ? copy_n : max_entries;
        for (uint32_t i = 0u; i < n; i++) {
            out_fw_types[i] = adapter->psp_load_log[i];
        }
    }
    if (out_count) {
        *out_count = copy_n;
    }
    if (out_autoload_issued) {
        *out_autoload_issued = adapter->psp_autoload_issued;
    }
    return NAGI_PHX_OK;
}

int nagi_phx_psp_load_dmub_fw(NagiPhxAdapter *adapter,
                              const uint8_t *ucode_data,
                              uint32_t ucode_size)
{
    struct psp_context *psp;
    struct psp_gfx_cmd_resp *cmd;
    int rc;

    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC ||
        !ucode_data || ucode_size == 0u || ucode_size > NAGI_PHX_PSP_FIXED_STAGING) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_psp_load_dmub_fw", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }

    psp = &adapter->adev.psp;
    nagi_phx_mutex_lock_for(adapter, &adapter->psp_cmd_mutex);
    if (!adapter->psp_ring_active || !psp->tmr_bo || !psp->fw_pri_bo || !psp->fw_pri_buf ||
        nagi_phx_hw_access_lost(adapter) || nagi_phx_forward_op_blocked(adapter)) {
        nagi_phx_mutex_unlock_for(adapter, &adapter->psp_cmd_mutex);
        nagi_phx_scope_leave(adapter);
        return NAGI_PHX_ERR_NOT_READY;
    }
    if ((size_t)ucode_size > psp->fw_pri_bo->tbo.base.size) {
        nagi_phx_mutex_unlock_for(adapter, &adapter->psp_cmd_mutex);
        nagi_phx_scope_leave(adapter);
        return NAGI_PHX_ERR_NOMEM;
    }

    rc = psp_copy_fw(psp, (uint8_t *)(uintptr_t)ucode_data, ucode_size);
    if (rc == 0) {
        /* Ensure staged DMUB firmware bytes are visible to PSP DMA before submitting LOAD_IP_FW. */
        mb();
        cmd = &adapter->psp_cmd_buf;
        memset(cmd, 0, sizeof(*cmd));
        cmd->cmd_id = GFX_CMD_ID_LOAD_IP_FW;
        cmd->cmd.cmd_load_ip_fw.fw_phy_addr_lo = lower_32_bits(psp->fw_pri_mc_addr);
        cmd->cmd.cmd_load_ip_fw.fw_phy_addr_hi = upper_32_bits(psp->fw_pri_mc_addr);
        cmd->cmd.cmd_load_ip_fw.fw_size = ucode_size;
        cmd->cmd.cmd_load_ip_fw.fw_type = GFX_FW_TYPE_DMUB;
        rc = psp_submit_cmd(adapter, cmd, &adapter->adev.firmware.ucode[AMDGPU_UCODE_ID_DMCUB]);
        if (rc == 0) {
            psp_record_load(adapter, (uint32_t)GFX_FW_TYPE_DMUB);
        }
    }
    nagi_phx_mutex_unlock_for(adapter, &adapter->psp_cmd_mutex);
    nagi_phx_scope_leave(adapter);
    return rc;
}

int psp_execute_ip_fw_load(struct psp_context *psp, struct amdgpu_firmware_info *ucode)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    enum psp_gfx_fw_type fw_type;
    struct psp_gfx_cmd_resp *cmd;
    int rc;

    if (!a || !psp || !ucode) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "psp_execute_ip_fw_load", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (nagi_phx_hw_access_lost(a) || nagi_phx_forward_op_blocked(a) || !a->psp_ring_active) {
        return NAGI_PHX_ERR_NOT_READY;
    }
    if (ucode->ucode_id == AMDGPU_UCODE_ID_VCN0_RAM) {
        fw_type = GFX_FW_TYPE_VCN0_RAM;
    } else {
        return -EINVAL;
    }
    {
        uint32_t max_sz = 512u; /* AMDGPU_VCN_DPG_SRAM_SIZE = 64 * 2 * sizeof(u32) = 512 B */
        struct amdgpu_bo *sram_bo = a->adev.vcn.inst[0].dpg_sram_bo;
        if (sram_bo && sram_bo->tbo.base.size > 0u && sram_bo->tbo.base.size < max_sz) {
            max_sz = (uint32_t)sram_bo->tbo.base.size;
        }
        if (ucode->mc_addr == 0ULL || ucode->ucode_size == 0u ||
            ucode->ucode_size > max_sz || (ucode->ucode_size & 7u) != 0u) {
            return -EINVAL;
        }
    }

    /* Flush CPU writes to the DPG SRAM BO before PSP DMA reads ucode->mc_addr. */
    mb();

    nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
    cmd = &a->psp_cmd_buf;
    memset(cmd, 0, sizeof(*cmd));
    cmd->cmd_id = GFX_CMD_ID_LOAD_IP_FW;
    cmd->cmd.cmd_load_ip_fw.fw_phy_addr_lo = lower_32_bits(ucode->mc_addr);
    cmd->cmd.cmd_load_ip_fw.fw_phy_addr_hi = upper_32_bits(ucode->mc_addr);
    cmd->cmd.cmd_load_ip_fw.fw_size = ucode->ucode_size;
    cmd->cmd.cmd_load_ip_fw.fw_type = fw_type;
    rc = psp_submit_cmd(a, cmd, ucode);
    if (rc == 0) {
        psp_record_load(a, (uint32_t)fw_type);
    }
    nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
    return rc;
}

int psp_reg_program(struct psp_context *psp, enum psp_reg_prog_id reg, uint32_t reg_value)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    if (!a || !psp) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "psp_reg_program", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    if (a->psp_ring_active) {
        struct psp_gfx_cmd_resp *cmd = &a->psp_cmd_buf;
        int rc;
        nagi_phx_mutex_lock_for(a, &a->psp_cmd_mutex);
        memset(cmd, 0, sizeof(*cmd));
        cmd->cmd_id = GFX_CMD_ID_PROG_REG;
        cmd->cmd.cmd_setup_reg_prog.reg_id = (uint32_t)reg;
        cmd->cmd.cmd_setup_reg_prog.reg_value = reg_value;
        rc = psp_submit_cmd(a, cmd, NULL);
        nagi_phx_mutex_unlock_for(a, &a->psp_cmd_mutex);
        return rc;
    }
    if (psp->funcs && psp->funcs->reg_program_no_ring) {
        return psp->funcs->reg_program_no_ring(psp, reg_value, reg);
    }
    return -EOPNOTSUPP;
}

int amdgpu_pm_load_smu_firmware(struct amdgpu_device *adev, uint32_t *smu_version)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        return -EINVAL;
    }
    if (nagi_phx_require_irql(a, "amdgpu_pm_load_smu_firmware", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NAGI_PHX_ERR_IRQL;
    }
    /* On Phoenix APU, MP1 13.0.4 firmware is already loaded by BIOS/PSP before OS handoff. */
    if (smu_version) {
        *smu_version = a->smu.smc_fw_version;
    }
    return 0;
}
