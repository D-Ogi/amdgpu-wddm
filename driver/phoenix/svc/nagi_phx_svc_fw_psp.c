/*
 * Bucket D1: Firmware, Microcode, and PSP Services (owner: Inventory/Firmware, ADR 0022).
 */
#include "nagi_phx_internal.h"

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
    for (uint32_t i = 0; i < timeout; i++) {
        uint32_t val = amdgpu_device_rreg(psp->adev, reg_index, 0u);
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
        a->ops.stall_us(a->ops.ctx, 1u);
    }
    if (verbose) {
        nagi_phx_log(a, 3u, "psp_wait_for timed out");
    }
    return -ETIME;
}

int psp_reg_program(struct psp_context *psp, enum psp_reg_prog_id reg, uint32_t reg_value)
{
    NagiPhxAdapter *a = (psp && psp->adev) ? nagi_phx_from_adev(psp->adev) : NULL;
    (void)reg;
    (void)reg_value;
    return nagi_phx_record_trap(a, "psp_reg_program", NAGI_PHX_ERR_NOTSUPP);
}

int amdgpu_pm_load_smu_firmware(struct amdgpu_device *adev, uint32_t *smu_version)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (smu_version) {
        *smu_version = 0u;
    }
    return nagi_phx_record_trap(a, "amdgpu_pm_load_smu_firmware", NAGI_PHX_ERR_NOTSUPP);
}
