/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket B: MMIO, Doorbell, Indirect Register, and PCI Services (27 symbols, owner: phoenix_mmio_pci_svc).
 *
 * All hardware accesses go strictly through the per-adapter NagiPhxHostOps callbacks
 * and honor adapter BAR lengths and allow-lists (ADR 0022).
 */
#include "nagi_phx_internal.h"

static bool check_mmio_access(NagiPhxAdapter *a, uint32_t reg, bool is_write, const char *sym)
{
    if (!a) {
        (void)nagi_phx_record_trap(NULL, sym, NAGI_PHX_ERR_TRAP);
        return false;
    }
    /* ADR 0022: after lost access (D3 / HIBERNATE), zero MMIO reads or writes are permitted. */
    if (nagi_phx_hw_access_lost(a)) {
        (void)nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_NOT_READY);
        return false;
    }
    uint64_t byte_off = (uint64_t)reg << 2;
    if (byte_off + 4ULL > a->inv.bar5_mmio_len) {
        (void)nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_ALLOWLIST);
        return false;
    }
    if (a->ops.allow_mmio && !a->ops.allow_mmio(a->ops.ctx, reg, is_write)) {
        (void)nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_ALLOWLIST);
        return false;
    }
    return true;
}

u32 amdgpu_device_rreg(struct amdgpu_device *adev, uint32_t reg, uint32_t acc_flags)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_mmio_access(a, reg, false, "amdgpu_device_rreg")) {
        return 0xFFFFFFFFu;
    }
    return a->ops.rreg32(a->ops.ctx, reg, acc_flags);
}

void amdgpu_device_wreg(struct amdgpu_device *adev, uint32_t reg, uint32_t v, uint32_t acc_flags)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_mmio_access(a, reg, true, "amdgpu_device_wreg")) {
        return;
    }
    a->ops.wreg32(a->ops.ctx, reg, v, acc_flags);
}

static bool check_aux_reg_access(NagiPhxAdapter *a, const char *sym)
{
    if (!a) {
        (void)nagi_phx_record_trap(NULL, sym, NAGI_PHX_ERR_TRAP);
        return false;
    }
    if (nagi_phx_require_irql(a, sym, NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return false;
    }
    if (nagi_phx_hw_access_lost(a)) {
        (void)nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_NOT_READY);
        return false;
    }
    return true;
}

u32 amdgpu_device_indirect_rreg(struct amdgpu_device *adev, u32 reg_addr)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_device_indirect_rreg")) {
        return 0xFFFFFFFFu;
    }
    if (a->ops.indirect_rreg32) {
        return a->ops.indirect_rreg32(a->ops.ctx, reg_addr);
    }
    /* Never fall back silently to direct BAR5 MMIO (byte vs dword transport mismatch, ADR 0022). */
    (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_rreg", NAGI_PHX_ERR_NOTSUPP);
    return 0xFFFFFFFFu;
}

void amdgpu_device_indirect_wreg(struct amdgpu_device *adev, u32 reg_addr, u32 reg_data)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_device_indirect_wreg")) {
        return;
    }
    if (a->ops.indirect_wreg32) {
        a->ops.indirect_wreg32(a->ops.ctx, reg_addr, reg_data);
        return;
    }
    (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_wreg", NAGI_PHX_ERR_NOTSUPP);
}

u64 amdgpu_device_indirect_rreg64(struct amdgpu_device *adev, u32 reg_addr)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_device_indirect_rreg64")) {
        return ~0ULL;
    }
    if (reg_addr > UINT32_MAX - 4u) {
        (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_rreg64", NAGI_PHX_ERR_OVERFLOW);
        return ~0ULL;
    }
    if (a->ops.indirect_rreg64) {
        return a->ops.indirect_rreg64(a->ops.ctx, reg_addr);
    }
    if (!a->ops.indirect_rreg32) {
        (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_rreg64", NAGI_PHX_ERR_NOTSUPP);
        return ~0ULL;
    }
    /* Indirect register addresses are byte-addressed: upper dword is reg_addr + 4 (amdgpu_reg_access.c:848). */
    u64 lo = (u64)a->ops.indirect_rreg32(a->ops.ctx, reg_addr);
    u64 hi = (u64)a->ops.indirect_rreg32(a->ops.ctx, reg_addr + 4u);
    return lo | (hi << 32);
}

void amdgpu_device_indirect_wreg64(struct amdgpu_device *adev, u32 reg_addr, u64 reg_data)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_device_indirect_wreg64")) {
        return;
    }
    if (reg_addr > UINT32_MAX - 4u) {
        (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_wreg64", NAGI_PHX_ERR_OVERFLOW);
        return;
    }
    if (a->ops.indirect_wreg64) {
        a->ops.indirect_wreg64(a->ops.ctx, reg_addr, reg_data);
        return;
    }
    if (!a->ops.indirect_wreg32) {
        (void)nagi_phx_record_trap(a, "amdgpu_device_indirect_wreg64", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->ops.indirect_wreg32(a->ops.ctx, reg_addr, (u32)(reg_data & 0xFFFFFFFFULL));
    a->ops.indirect_wreg32(a->ops.ctx, reg_addr + 4u, (u32)(reg_data >> 32));
}

u32 amdgpu_reg_pcie_rd32(struct amdgpu_device *adev, u32 reg)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_reg_pcie_rd32")) {
        return 0xFFFFFFFFu;
    }
    if (a->ops.pcie_rreg32) {
        return a->ops.pcie_rreg32(a->ops.ctx, reg);
    }
    (void)nagi_phx_record_trap(a, "amdgpu_reg_pcie_rd32", NAGI_PHX_ERR_NOTSUPP);
    return 0xFFFFFFFFu;
}

void amdgpu_reg_pcie_wr32(struct amdgpu_device *adev, u32 reg, u32 v)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_reg_pcie_wr32")) {
        return;
    }
    if (a->ops.pcie_wreg32) {
        a->ops.pcie_wreg32(a->ops.ctx, reg, v);
        return;
    }
    (void)nagi_phx_record_trap(a, "amdgpu_reg_pcie_wr32", NAGI_PHX_ERR_NOTSUPP);
}

u32 amdgpu_reg_pciep_rd32(struct amdgpu_device *adev, u32 reg)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_reg_pciep_rd32")) {
        return 0xFFFFFFFFu;
    }
    if (a->ops.pciep_rreg32) {
        return a->ops.pciep_rreg32(a->ops.ctx, reg);
    }
    (void)nagi_phx_record_trap(a, "amdgpu_reg_pciep_rd32", NAGI_PHX_ERR_NOTSUPP);
    return 0xFFFFFFFFu;
}

void amdgpu_reg_pciep_wr32(struct amdgpu_device *adev, u32 reg, u32 v)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!check_aux_reg_access(a, "amdgpu_reg_pciep_wr32")) {
        return;
    }
    if (a->ops.pciep_wreg32) {
        a->ops.pciep_wreg32(a->ops.ctx, reg, v);
        return;
    }
    (void)nagi_phx_record_trap(a, "amdgpu_reg_pciep_wr32", NAGI_PHX_ERR_NOTSUPP);
}

u32 amdgpu_device_pcie_port_rreg(struct amdgpu_device *adev, u32 reg)
{
    return amdgpu_reg_pciep_rd32(adev, reg);
}

void amdgpu_device_pcie_port_wreg(struct amdgpu_device *adev, u32 reg, u32 v)
{
    amdgpu_reg_pciep_wr32(adev, reg, v);
}

void soc15_program_register_sequence(struct amdgpu_device *adev,
                                     const struct soc15_reg_golden *regs,
                                     const u32 array_size)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    uint32_t before_traps;
    if (!adev || !a || !regs) {
        return;
    }
    if (nagi_phx_require_irql(a, "soc15_program_register_sequence", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return;
    }
    before_traps = __atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < array_size; i++) {
        const struct soc15_reg_golden *e = &regs[i];
        if (e->hwip >= MAX_HWIP || e->instance >= HWIP_MAX_INSTANCE ||
            e->segment >= NAGI_PHX_MAX_BASES || !adev->reg_offset[e->hwip][e->instance]) {
            (void)nagi_phx_record_trap(a, "soc15_program_register_sequence", NAGI_PHX_ERR_ALLOWLIST);
            return;
        }
        u32 base = adev->reg_offset[e->hwip][e->instance][e->segment];
        if (e->reg > UINT32_MAX - base) {
            (void)nagi_phx_record_trap(a, "soc15_program_register_sequence", NAGI_PHX_ERR_OVERFLOW);
            return;
        }
        u32 reg = base + e->reg;
        /* Exact Linux v7.3 soc15.c:467-475 mask semantics; halt immediately on any MMIO trap. */
        if (e->and_mask == 0xFFFFFFFFu) {
            amdgpu_device_wreg(adev, reg, e->or_mask, 0u);
        } else {
            u32 tmp = amdgpu_device_rreg(adev, reg, 0u);
            if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
                return;
            }
            u32 val = (tmp & ~e->and_mask) | (e->or_mask & e->and_mask);
            amdgpu_device_wreg(adev, reg, val, 0u);
        }
        if (__atomic_load_n(&a->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
            return;
        }
    }
}

/* ---- Doorbells: bounds-checked strictly against adapter Bar2Length (ADR 0022) ---- */
void amdgpu_mm_wdoorbell(struct amdgpu_device *adev, u32 index, u32 v)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        (void)nagi_phx_record_trap(NULL, "amdgpu_mm_wdoorbell", NAGI_PHX_ERR_TRAP);
        return;
    }
    if (nagi_phx_hw_access_lost(a)) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell", NAGI_PHX_ERR_NOT_READY);
        return;
    }
    uint64_t byte_off = (uint64_t)index << 2;
    if (byte_off + 4ULL > a->inv.bar2_doorbell_len) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (!a->ops.wdoorbell32) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->ops.wdoorbell32(a->ops.ctx, index, v);
}

void amdgpu_mm_wdoorbell64(struct amdgpu_device *adev, u32 index, u64 v)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    if (!a) {
        (void)nagi_phx_record_trap(NULL, "amdgpu_mm_wdoorbell64", NAGI_PHX_ERR_TRAP);
        return;
    }
    if (nagi_phx_hw_access_lost(a)) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell64", NAGI_PHX_ERR_NOT_READY);
        return;
    }
    uint64_t byte_off = (uint64_t)index << 2;
    if (byte_off + 8ULL > a->inv.bar2_doorbell_len) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell64", NAGI_PHX_ERR_ALLOWLIST);
        return;
    }
    if (!a->ops.wdoorbell64) {
        (void)nagi_phx_record_trap(a, "amdgpu_mm_wdoorbell64", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->ops.wdoorbell64(a->ops.ctx, index, v);
}

/* ---- PCI & Discovery bridge (PASSIVE_LEVEL, no wait) ---- */
static NagiPhxAdapter *adapter_from_pdev(const struct pci_dev *pdev)
{
    if (!pdev) {
        return nagi_phx_scope_current();
    }
    NagiPhxAdapter *a = container_of((struct pci_dev *)pdev, struct NagiPhxAdapter, pci_dev);
    return (a->magic == NAGI_PHX_ADAPTER_MAGIC) ? a : nagi_phx_scope_current();
}

u64 pci_resource_start_(struct pci_dev *pdev, int bar)
{
    if (!pdev || bar < 0 || bar >= 7) {
        return 0ULL;
    }
    return pdev->resource[bar].start;
}

u64 pci_resource_len_(struct pci_dev *pdev, int bar)
{
    if (!pdev || bar < 0 || bar >= 7) {
        return 0ULL;
    }
    if (pdev->resource[bar].end < pdev->resource[bar].start) {
        return 0ULL;
    }
    if (pdev->resource[bar].end == 0ULL && pdev->resource[bar].start == 0ULL) {
        return 0ULL;
    }
    return pdev->resource[bar].end - pdev->resource[bar].start + 1ULL;
}

int pci_read_config_dword(const struct pci_dev *pdev, int where, u32 *val)
{
    NagiPhxAdapter *a = adapter_from_pdev(pdev);
    if (!val) {
        return -EINVAL;
    }
    *val = 0u;
    if (!a || nagi_phx_require_irql(a, "pci_read_config_dword", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return -EIO;
    }
    if (a->ops.pci_read_config32) {
        return a->ops.pci_read_config32(a->ops.ctx, where, val);
    }
    return nagi_phx_record_trap(a, "pci_read_config_dword", NAGI_PHX_ERR_NOTSUPP);
}

int pci_is_enabled(struct pci_dev *pdev)
{
    return pdev ? 1 : 0;
}

void pci_set_master(struct pci_dev *pdev)
{
    NagiPhxAdapter *a = adapter_from_pdev(pdev);
    if (!a) {
        (void)nagi_phx_record_trap(NULL, "pci_set_master", NAGI_PHX_ERR_TRAP);
        return;
    }
    if (nagi_phx_require_irql(a, "pci_set_master", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (!a->ops.pci_set_master) {
        (void)nagi_phx_record_trap(a, "pci_set_master", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->ops.pci_set_master(a->ops.ctx);
}

int pci_domain_nr(struct pci_bus *bus)
{
    (void)bus;
    return 0;
}

struct pci_dev *pci_get_domain_bus_and_slot(int domain, unsigned int bus, unsigned int devfn)
{
    (void)domain;
    (void)bus;
    (void)devfn;
    return NULL;
}

void pci_dev_put(struct pci_dev *pdev)
{
    (void)pdev;
}

int dma_set_mask_and_coherent(struct device *dev, u64 mask)
{
    (void)dev;
    return (mask >= DMA_BIT_MASK(32)) ? 0 : -EIO;
}

bool drm_need_swiotlb(int dma_bits)
{
    (void)dma_bits;
    return false;
}

u32 amdgpu_device_get_rev_id(struct amdgpu_device *adev)
{
    NagiPhxAdapter *a = nagi_phx_from_adev(adev);
    return a ? (u32)a->inv.revision_id : 0u;
}

struct amdgpu_ip_block *amdgpu_device_ip_get_ip_block(struct amdgpu_device *adev,
                                                      enum amd_ip_block_type type)
{
    if (!adev) {
        return NULL;
    }
    for (int i = 0; i < adev->num_ip_blocks; i++) {
        if (adev->ip_blocks[i].version && adev->ip_blocks[i].version->type == type) {
            return &adev->ip_blocks[i];
        }
    }
    return NULL;
}

/* Public negative-test boundary helper for doorbell BAR2 bounds enforcement (zero global scope). */
int nagi_phx_check_doorbell_bounds(NagiPhxAdapter *adapter, uint32_t index, uint32_t val)
{
    uint32_t before_traps;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    amdgpu_mm_wdoorbell(&adapter->adev, index, val);
    return (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps)
               ? __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE)
               : NAGI_PHX_OK;
}
