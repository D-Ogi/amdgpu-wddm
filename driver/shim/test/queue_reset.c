/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Host check of the per-queue resets of driver/shim/bc250_gfx.c (bc250_gfx_reset_kcq and
 * bc250_gfx_reset_kgq, docs/design/queue-reset.md section 8, the shim half).
 *
 * The model: a register file, a KIQ ring and one compute and one gfx ring in host memory. A ring test
 * writes 0xCAFEDEAD to SCRATCH_REG0 and polls for 0xDEADBEEF. The model answers each ring test in
 * the order the code runs them, and a case can make any one of them stay silent. CP_HQD_ACTIVE and
 * CP_GFX_HQD_ACTIVE read 1 under the queue select until the model lets them go. RLC safe mode and
 * GRBM_GFX_INDEX are tracked so every exit path is checked for clean restoration.
 *
 * What is checked:
 *   1. the packet words on the KIQ: UNMAP_QUEUES and MAP_QUEUES for compute, and the 5-dword
 *      WRITE_DATA CP_VMID_RESET (WR_ONE_ADDR, no WR_CONFIRM, no blocking WAIT_REG_MEM) for gfx,
 *      against an encoding written out here from nvd.h.
 *   2. the order: unmap/vmid_reset, CPU HQD poll (+ direct-MMIO fallback when still active), map,
 *      ring test of the queue. No map after a failed unmap/vmid_reset.
 *   3. each step fails in turn: the step is named, no later step runs, selectors and RLC safe mode
 *      are restored, and KIQ stays unwedged when GFX fails to deactivate.
 *   4. success: the ring is at 0 and clean, the MQD read pointer is 0.
 *
 * Nothing here needs a device or the lab.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "bc250_gfx.h"
#include "bc250_gmc.h"
#include "generated/rlc_cg_flags.h"
#include "nv.h"
#include "nvd.h"
#include "gc/gc_10_1_0_offset.h"
#include "gc/gc_10_1_0_sh_mask.h"
#include "soc15_common.h"
#include "v10_structs.h"
#include <navi10_enum.h>

static unsigned int g_checks, g_failures, g_verbose;

static void check(int ok, const char *what)
{
	g_checks++;
	if (!ok) {
		g_failures++;
		printf("  FAIL  %s\n", what);
	} else if (g_verbose)
		printf("  ok    %s\n", what);
}

/* ---------------------------------------------------------------------------------------------
 * The model
 * ------------------------------------------------------------------------------------------- */

static struct amdgpu_device g_adev;
static u32 g_regs[0x40000];

#define RING_DW 1024u
static u32 g_kiq_mem[RING_DW], g_kcq_mem[RING_DW], g_kgq_mem[RING_DW];
static u64 g_kiq_wb, g_kcq_wb, g_kgq_wb;
static struct v10_compute_mqd g_kcq_mqd;
static struct v10_gfx_mqd g_kgq_mqd;
static const struct amdgpu_ring_funcs g_kiq_funcs = { AMDGPU_RING_TYPE_KIQ, 0u, 0xFFFF1000u };
static const struct amdgpu_ring_funcs g_kcq_funcs = { AMDGPU_RING_TYPE_COMPUTE, 0u, 0xFFFF1000u };
static const struct amdgpu_ring_funcs g_kgq_funcs = { AMDGPU_RING_TYPE_GFX, 0u, 0xFFFF1000u };
static struct amdgpu_ring *g_kiq, *g_kcq, *g_kgq;

#define GRBM_GFX_INDEX_FULL_BROADCAST \
	(GRBM_GFX_INDEX__INSTANCE_BROADCAST_WRITES_MASK | \
	 GRBM_GFX_INDEX__SA_BROADCAST_WRITES_MASK | \
	 GRBM_GFX_INDEX__SE_BROADCAST_WRITES_MASK)
#define GRBM_GFX_INDEX_SE_BROADCAST \
	(1u << GRBM_GFX_INDEX__SE_BROADCAST_WRITES__SHIFT)
#define GRBM_SOFT_RESET_FORBIDDEN_MASK \
	(GRBM_SOFT_RESET__SOFT_RESET_CP_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_RLC_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_CPC_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_CPF_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_CAC_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_CPAXI_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_EA_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_SDMA0_MASK | \
	 GRBM_SOFT_RESET__SOFT_RESET_SDMA1_MASK)
#define CP_ME_CNTL_HALT_ALL \
	(CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK | CP_ME_CNTL__CE_HALT_MASK)

#define WLOG_MAX 64u
static u32 g_wlog_reg[WLOG_MAX], g_wlog_val[WLOG_MAX], g_wlog_n;
static u32 g_kiq_rptr_wb;

static u32 g_scratch, g_grbm_cntl, g_grbm_select_writes, g_hqd_polls_until_idle, g_hqd_selected_reads;
static u32 g_gfx_hqd_polls_until_idle, g_gfx_hqd_selected_reads;
static u32 g_vmid_reset_polls_until_clear, g_vmid_reset_sticky_value;
static u32 g_vmid_reset_mmio_writes, g_vmid_reset_mmio_last, g_vmid_reset_mmio_saw_broadcast;
static u32 g_gfx_fallback_frees;
static u32 g_grbm_gfx_index_writes, g_grbm_gfx_index_last;
static u32 g_rlc_safe_enter_writes, g_rlc_safe_exit_writes, g_rlc_safe_active;
static u32 g_grbm_soft_reset_writes, g_grbm_soft_reset_last, g_grbm_soft_reset_ever_bits;
static u32 g_cp_soft_reset_cntl_writes, g_cp_soft_reset_cntl_last;
static u32 g_cp_me_cntl_writes, g_cp_me_cntl_last;
static u32 g_sreset_frees_stage, g_sreset_asserted_mask;
static u32 g_sreset_kiq_test_saw_clean_state;
static u32 g_cpc_busy_reads, g_cpc_busy_value, g_cpc_status_reads, g_udelay_us;
static unsigned int g_ring_tests, g_silent_test;	/* 1-based index of the ring test that fails */
static u32 g_scratch_reads, g_scratch_first_read;	/* the read-back of the seed; see case_ring_test_flush() */
static int g_select_left_set;
static u32 g_dequeue_writes, g_dequeue_last, g_fallback_frees;	/* the compute fallback of 5.3 */

static u32 expected_grbm_cntl(const struct amdgpu_ring *r)
{
	u32 v = 0;
	v = REG_SET_FIELD(v, GRBM_GFX_CNTL, PIPEID, r->pipe);
	v = REG_SET_FIELD(v, GRBM_GFX_CNTL, MEID, r->me);
	v = REG_SET_FIELD(v, GRBM_GFX_CNTL, QUEUEID, r->queue);
	return v;
}

unsigned int bc250_shim_rreg(struct amdgpu_device *adev, unsigned int i)
{
	adev = &g_adev;
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmSCRATCH_REG0)) {
		if (g_scratch_reads == 0)
			g_scratch_first_read = g_scratch;
		g_scratch_reads++;
		return g_scratch;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_HQD_ACTIVE)) {
		if (g_grbm_cntl == 0)
			return 0;
		g_hqd_selected_reads++;
		if (g_hqd_polls_until_idle == 0)
			return 0;
		g_hqd_polls_until_idle--;
		return 1;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_GFX_HQD_ACTIVE)) {
		if (g_grbm_select_writes == 0 || g_grbm_cntl != expected_grbm_cntl(g_kgq))
			return 0;
		g_gfx_hqd_selected_reads++;
		if (g_gfx_hqd_polls_until_idle == 0)
			return 0;
		if (g_gfx_hqd_polls_until_idle != 0xFFFFFFFFu)
			g_gfx_hqd_polls_until_idle--;
		return 1;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_VMID_RESET)) {
		if (g_vmid_reset_polls_until_clear == 0)
			return 0;
		if (g_vmid_reset_polls_until_clear != 0xFFFFFFFFu)
			g_vmid_reset_polls_until_clear--;
		return g_vmid_reset_sticky_value;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_CPC_STATUS)) {
		g_cpc_status_reads++;
		if (g_cpc_busy_reads > 0) {
			if (g_cpc_busy_reads != 0xFFFFFFFFu)
				g_cpc_busy_reads--;
			return g_cpc_busy_value;
		}
		return g_regs[i];
	}
	return i < 0x40000u ? g_regs[i] : 0;
}

void bc250_shim_wreg(struct amdgpu_device *adev, unsigned int i, unsigned int v)
{
	adev = &g_adev;
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmSCRATCH_REG0)) {
		if (v == 0xCAFEDEADu) {
			g_ring_tests++;
			if (g_grbm_soft_reset_writes > 0 && g_grbm_cntl == 0 && g_rlc_safe_active == 0)
				g_sreset_kiq_test_saw_clean_state = 1;
		}
		g_scratch = v;
		return;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmGRBM_GFX_CNTL)) {
		g_grbm_select_writes++;
		g_grbm_cntl = v;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmGRBM_GFX_INDEX)) {
		g_grbm_gfx_index_writes++;
		g_grbm_gfx_index_last = v;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmRLC_SAFE_MODE)) {
		if (v & (1u << RLC_SAFE_MODE__MESSAGE__SHIFT)) {
			g_rlc_safe_enter_writes++;
			g_rlc_safe_active = 1;
		} else {
			g_rlc_safe_exit_writes++;
			g_rlc_safe_active = 0;
		}
		/* Acknowledge safe-mode command immediately (CMD bit clears). */
		g_regs[i] = v & ~RLC_SAFE_MODE__CMD_MASK;
		return;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_ME_CNTL)) {
		g_cp_me_cntl_writes++;
		g_cp_me_cntl_last = v;
		if (g_wlog_n < WLOG_MAX) {
			g_wlog_reg[g_wlog_n] = i;
			g_wlog_val[g_wlog_n++] = v;
		}
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_SOFT_RESET_CNTL)) {
		g_cp_soft_reset_cntl_writes++;
		g_cp_soft_reset_cntl_last = v;
		if (g_wlog_n < WLOG_MAX) {
			g_wlog_reg[g_wlog_n] = i;
			g_wlog_val[g_wlog_n++] = v;
		}
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmGRBM_SOFT_RESET)) {
		u32 prev = g_regs[i];
		g_grbm_soft_reset_writes++;
		g_grbm_soft_reset_last = v;
		g_grbm_soft_reset_ever_bits |= v;
		if (g_wlog_n < WLOG_MAX) {
			g_wlog_reg[g_wlog_n] = i;
			g_wlog_val[g_wlog_n++] = v;
		}
		if (v != 0 && (g_cp_me_cntl_last & CP_ME_CNTL_HALT_ALL) == CP_ME_CNTL_HALT_ALL &&
		    (g_cp_soft_reset_cntl_last & CP_SOFT_RESET_CNTL__GFX_ONLY_SOFT_RESET_MASK) != 0 &&
		    g_grbm_cntl == 0) {
			g_sreset_asserted_mask = v;
		}
		if (prev != 0 && v == 0) {
			if (prev & GRBM_SOFT_RESET__SOFT_RESET_CPG_MASK) {
				/* Simulate CPG soft reset resetting CP_MAX_CONTEXT and CP_DEVICE_ID. */
				g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_MAX_CONTEXT)] = 0;
				g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_DEVICE_ID)] = 0;
			}
			if ((g_sreset_frees_stage == 1u &&
			     (g_sreset_asserted_mask & GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK) != 0) ||
			    (g_sreset_frees_stage == 2u &&
			     (g_sreset_asserted_mask & GRBM_SOFT_RESET__SOFT_RESET_CPG_MASK) != 0)) {
				g_gfx_hqd_polls_until_idle = 2;
				g_vmid_reset_polls_until_clear = 1;
				g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS)] = 0x00003028u;
				g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_STAT)] = 0u;
			}
		}
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_HQD_DEQUEUE_REQUEST)) {
		g_dequeue_writes++;
		g_dequeue_last = v;
		/* a case can let the direct request end what the KIQ unmap did not */
		if (v == 1 && g_fallback_frees && g_grbm_cntl != 0)
			g_hqd_polls_until_idle = 2;
	}
	if (i == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_VMID_RESET)) {
		g_vmid_reset_mmio_writes++;
		g_vmid_reset_mmio_last = v;
		if (g_grbm_select_writes > 0 && g_grbm_cntl == expected_grbm_cntl(g_kgq) &&
		    g_rlc_safe_active != 0 &&
		    g_grbm_gfx_index_last == GRBM_GFX_INDEX_SE_BROADCAST)
			g_vmid_reset_mmio_saw_broadcast = 1;
		if (v != 0 && g_gfx_fallback_frees && g_vmid_reset_mmio_saw_broadcast) {
			g_gfx_hqd_polls_until_idle = 2;
			g_vmid_reset_polls_until_clear = 1;
			g_vmid_reset_sticky_value = v;
		}
	}
	if (i < 0x40000u)
		g_regs[i] = v;
}

/* The CP: a doorbell on a ring retires a pending ring test, unless the case silences that one. */
void bc250_shim_wdoorbell64(struct amdgpu_device *adev, unsigned int index, unsigned long long value)
{
	(void)adev; (void)index; (void)value;
	if (g_scratch == 0xCAFEDEADu && g_ring_tests != g_silent_test)
		g_scratch = 0xDEADBEEFu;
}

void bc250_shim_wdoorbell32(struct amdgpu_device *adev, unsigned int index, unsigned int value)
{ bc250_shim_wdoorbell64(adev, index, value); }

int bc250_shim_mem_alloc(struct amdgpu_device *adev, enum bc250_mem_domain domain, unsigned int size,
			 unsigned int align, struct bc250_mem *out)
{
	(void)adev; (void)domain; (void)size; (void)align;
	memset(out, 0, sizeof(*out));
	return -12;
}

void bc250_shim_mem_free(struct amdgpu_device *adev, struct bc250_mem *m)
{ (void)adev; if (m) memset(m, 0, sizeof(*m)); }

void bc250_shim_udelay(unsigned int usec) { g_udelay_us += usec; }

void bc250_shim_log(int level, void *dev, const char *fmt, ...)
{
	va_list ap;

	if (!g_verbose)
		return;
	(void)level; (void)dev;
	printf("        log: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

static void ring_init(struct amdgpu_ring *r, const struct amdgpu_ring_funcs *f, u32 *mem, u64 *wb,
		      u32 me, u32 pipe, u32 queue, u32 doorbell, u64 gpu)
{
	memset(r, 0, sizeof(*r));
	r->adev = &g_adev;
	r->funcs = f;
	r->ring = mem;
	r->ring_size = RING_DW * 4u;
	r->max_dw = RING_DW;
	r->buf_mask = RING_DW - 1u;
	r->ptr_mask = ~(u64)0;
	r->use_doorbell = true;
	r->doorbell_index = doorbell;
	r->wptr_cpu_addr = wb;
	r->me = me;
	r->pipe = pipe;
	r->queue = queue;
	r->gpu_addr = gpu;
	r->mqd_gpu_addr = gpu + 0x100000u;
}

static void model_reset(void)
{
	memset(&g_adev, 0, sizeof(g_adev));
	amdgpu_early_init_rlc_reg_funcs(&g_adev);
	cyan_skillfish_reg_base_init(&g_adev);
	g_adev.ip_versions[GC_HWIP][0] = IP_VERSION(10, 1, 3);
	g_adev.usec_timeout = 100000;
	g_adev.cg_flags = AMD_CG_SUPPORT_GFX_CGCG;
	g_adev.gfx.num_compute_rings = 1;
	g_adev.gfx.num_gfx_rings = 1;
	g_adev.gfx.async_gfx_ring = true;
	memset(g_regs, 0, sizeof(g_regs));
	{	/* the stale read pointers the hung queues leave behind (0x737: E12 run 001) */
		struct amdgpu_device *adev = &g_adev;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_HQD_PQ_RPTR)] = 0x737u;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_GFX_HQD_RPTR)] = 0x737u;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmRLC_CNTL)] = RLC_CNTL__RLC_ENABLE_F32_MASK;
	}
	memset(g_kiq_mem, 0xCC, sizeof(g_kiq_mem));
	memset(g_kcq_mem, 0x77, sizeof(g_kcq_mem));
	memset(g_kgq_mem, 0x77, sizeof(g_kgq_mem));
	memset(&g_kcq_mqd, 0x55, sizeof(g_kcq_mqd));
	memset(&g_kgq_mqd, 0x55, sizeof(g_kgq_mqd));
	g_kiq = &g_adev.gfx.kiq[0].ring;
	g_kcq = &g_adev.gfx.compute_ring[0];
	g_kgq = &g_adev.gfx.gfx_ring[0];
	ring_init(g_kiq, &g_kiq_funcs, g_kiq_mem, &g_kiq_wb, 2, 1, 0, 0x10, 0x400000000ULL);
	ring_init(g_kcq, &g_kcq_funcs, g_kcq_mem, &g_kcq_wb, 1, 0, 0, 0x18, 0x500000000ULL);
	ring_init(g_kgq, &g_kgq_funcs, g_kgq_mem, &g_kgq_wb, 0, 0, 0, 0x08, 0x600000000ULL);
	g_kcq->mqd_ptr = &g_kcq_mqd;
	g_kgq->mqd_ptr = &g_kgq_mqd;
	g_kcq->wptr = 0x40; g_kcq_wb = 0x40;
	g_kgq->wptr = 0x80; g_kgq_wb = 0x80;
	g_scratch = 0;
	g_grbm_cntl = 0;
	g_grbm_select_writes = 0;
	g_hqd_polls_until_idle = 3;
	g_hqd_selected_reads = 0;
	g_gfx_hqd_polls_until_idle = 3;
	g_gfx_hqd_selected_reads = 0;
	g_vmid_reset_polls_until_clear = 0;
	g_vmid_reset_sticky_value = 0;
	g_vmid_reset_mmio_writes = 0;
	g_vmid_reset_mmio_last = 0;
	g_vmid_reset_mmio_saw_broadcast = 0;
	g_gfx_fallback_frees = 0;
	g_grbm_gfx_index_writes = 0;
	g_grbm_gfx_index_last = 0x1234u;	/* non-broadcast sentinel before any write */
	g_rlc_safe_enter_writes = 0;
	g_rlc_safe_exit_writes = 0;
	g_rlc_safe_active = 0;
	g_grbm_soft_reset_writes = 0;
	g_grbm_soft_reset_last = 0;
	g_grbm_soft_reset_ever_bits = 0;
	g_cp_soft_reset_cntl_writes = 0;
	g_cp_soft_reset_cntl_last = 0;
	g_cp_me_cntl_writes = 0;
	g_cp_me_cntl_last = 0;
	g_sreset_frees_stage = 0;
	g_sreset_asserted_mask = 0;
	g_sreset_kiq_test_saw_clean_state = 0;
	g_cpc_busy_reads = 0;
	g_cpc_busy_value = 0;
	g_cpc_status_reads = 0;
	g_udelay_us = 0;
	g_wlog_n = 0;
	g_kiq_rptr_wb = 0;
	g_ring_tests = 0;
	g_silent_test = 0;
	g_scratch_reads = 0;
	g_scratch_first_read = 0;
	g_dequeue_writes = 0;
	g_dequeue_last = 0xFFFFFFFFu;
	g_fallback_frees = 0;
	{	/* the ring base and IB pointer that the witness must report */
		struct amdgpu_device *adev = &g_adev;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_HQD_PQ_BASE)] = 0x05000000u;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_HQD_IB_RPTR)] = 0x123u;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_MAX_CONTEXT)] = 7u;
		g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_DEVICE_ID)] = 1u;
	}
	(void)g_select_left_set;
}

/* ---------------------------------------------------------------------------------------------
 * Expected KIQ words, from nvd.h: PACKET3(op, n) = 0xC0000000 | (n << 16) | (op << 8)
 * ------------------------------------------------------------------------------------------- */

static const u32 RING_TEST_WORDS = 3u;	/* SET_UCONFIG_REG, offset, 0xDEADBEEF */

static int ring_test_at(const u32 *w)
{
	return w[0] == (u32)PACKET3(PACKET3_SET_UCONFIG_REG, 1) && w[2] == 0xDEADBEEFu;
}

static int unmap_at(const u32 *w, u32 eng_sel, u32 doorbell)
{
	return w[0] == (u32)PACKET3(PACKET3_UNMAP_QUEUES, 4) &&
	       w[1] == (PACKET3_UNMAP_QUEUES_ACTION(1) | PACKET3_UNMAP_QUEUES_ENGINE_SEL(eng_sel) |
			PACKET3_UNMAP_QUEUES_NUM_QUEUES(1)) &&	/* action 1 = RESET_QUEUES, nvd.h:628 */
	       w[2] == PACKET3_UNMAP_QUEUES_DOORBELL_OFFSET0(doorbell) &&
	       w[3] == 0 && w[4] == 0 && w[5] == 0;
}

static int map_at(const u32 *w, const struct amdgpu_ring *r, u32 eng_sel)
{
	return w[0] == (u32)PACKET3(PACKET3_MAP_QUEUES, 5) &&
	       w[1] == (PACKET3_MAP_QUEUES_QUEUE(r->queue) | PACKET3_MAP_QUEUES_PIPE(r->pipe) |
			PACKET3_MAP_QUEUES_ME(r->me == 1 ? 0u : 1u) | PACKET3_MAP_QUEUES_ENGINE_SEL(eng_sel) |
			PACKET3_MAP_QUEUES_NUM_QUEUES(1)) &&
	       w[2] == PACKET3_MAP_QUEUES_DOORBELL_OFFSET(r->doorbell_index) &&
	       w[3] == lower_32_bits(r->mqd_gpu_addr) && w[4] == upper_32_bits(r->mqd_gpu_addr) &&
	       w[5] == lower_32_bits(r->wptr_gpu_addr) && w[6] == upper_32_bits(r->wptr_gpu_addr);
}

static int kiq_has_wait_reg_mem(const u32 *w, u32 ndw)
{
	u32 i;
	for (i = 0; i < ndw; i++)
		if (w[i] == (u32)PACKET3(PACKET3_WAIT_REG_MEM, 5))
			return 1;
	return 0;
}

/* ---------------------------------------------------------------------------------------------
 * The cases
 * ------------------------------------------------------------------------------------------- */

static int ring_is_clean(const u32 *mem, u32 nop)
{
	u32 i;
	for (i = 0; i < RING_DW; i++)
		if (mem[i] != nop && !(i < RING_TEST_WORDS))
			return 0;
	return 1;
}

static void case_kcq_success(void)
{
	struct bc250_qreset_result res;
	int r;

	printf("\ncompute: unmap, HQD idle, MQD, map, ring test\n");
	model_reset();
	r = bc250_gfx_reset_kcq(g_kcq, &res);
	check(r == 0 && res.step == BC250_QRESET_STEP_DONE, "the reset passes and says DONE");
	check(unmap_at(g_kiq_mem, 0, g_kcq->doorbell_index), "UNMAP_QUEUES RESET_QUEUES for the queue, 6 dwords");
	check(ring_test_at(g_kiq_mem + 6), "the KIQ ring test follows the unmap");
	check(g_kiq_mem[9] == (u32)PACKET3(PACKET3_MAP_QUEUES, 5), "MAP_QUEUES follows the KIQ ring test");
	check(map_at(g_kiq_mem + 9, g_kcq, 0), "MAP_QUEUES names the queue, its doorbell and its MQD");
	check(ring_test_at(g_kiq_mem + 16), "the KIQ ring test follows the map");
	check(g_kiq_mem[19] == 0xCCCCCCCCu, "nothing else is written to the KIQ");
	check(g_ring_tests == 3, "three ring tests: KIQ, KIQ, the queue");
	check(ring_test_at(g_kcq_mem) && g_kcq->wptr == RING_TEST_WORDS,
	      "the queue restarts at 0: the ring test is at dword 0");
	check(ring_is_clean(g_kcq_mem, g_kcq_funcs.nop), "the rest of the ring is cleared to NOPs");
	check(g_kcq_mqd.cp_hqd_pq_rptr == 0, "the MQD read pointer is 0");
	check(g_hqd_selected_reads >= 4, "the HQD poll ran under the queue select until it read 0");
	check(g_grbm_cntl == 0, "the queue select is back at 0");
	check(g_rlc_safe_enter_writes == 1 && g_rlc_safe_exit_writes == 1 && g_rlc_safe_active == 0,
	      "RLC_SAFE_MODE entered and exited cleanly");
	check(res.hqd_active_before == 1, "the witness before reads the HQD active");
	check(res.before.pq_base == 0x05000000u && res.before.ib_rptr == 0x123u,
	      "the witness before reads PQ_BASE and IB_RPTR");
	check(res.after.active == 0, "the witness after the poll reads the HQD inactive");
	check(res.fallback == BC250_QRESET_FALLBACK_NONE && g_dequeue_writes == 0,
	      "no direct dequeue request when the unmap made the HQD inactive");
}

/* The fallback of queue-reset.md 5.3: the HQD stays active after the KIQ unmap. */
static void case_kcq_fallback(int frees)
{
	struct bc250_qreset_result res;
	int r;

	model_reset();
	g_hqd_polls_until_idle = 0xFFFFFFFFu;
	g_fallback_frees = (u32)frees;
	r = bc250_gfx_reset_kcq(g_kcq, &res);
	check(g_dequeue_writes == 2 && g_dequeue_last == 0,
	      "the fallback writes DEQUEUE_REQUEST 1, then puts it back to 0");
	check(res.after.active == 1, "the witness after the first poll reads the HQD still active");
	check(g_grbm_cntl == 0, "the queue select is back at 0 after the fallback");
	check(g_rlc_safe_enter_writes == 1 && g_rlc_safe_exit_writes == 1 && g_rlc_safe_active == 0,
	      "RLC_SAFE_MODE exited cleanly after compute fallback");
	if (frees) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE && res.fallback == BC250_QRESET_FALLBACK_IDLE,
		      "a fallback that ends the HQD lets the reset go on to DONE");
		check(map_at(g_kiq_mem + 9, g_kcq, 0), "MAP_QUEUES follows the fallback");
	} else {
		check(r != 0 && res.step == BC250_QRESET_STEP_HQD && res.fallback == BC250_QRESET_FALLBACK_ACTIVE,
		      "a fallback that does not end the HQD fails at HQD");
		check(g_kiq_mem[9] == 0xCCCCCCCCu && g_kcq->wptr == 0x40,
		      "no MAP_QUEUES and an untouched ring after a failed fallback");
	}
}

static void case_kcq_fail(unsigned int silent, u32 polls, u32 want_step, const char *what)
{
	struct bc250_qreset_result res;
	int r;

	model_reset();
	g_silent_test = silent;
	g_hqd_polls_until_idle = polls;
	r = bc250_gfx_reset_kcq(g_kcq, &res);
	check(r != 0 && res.step == want_step, what);
	check(g_grbm_cntl == 0, "the queue select is back at 0 after the failure");
	check(g_rlc_safe_active == 0, "RLC_SAFE_MODE is not left active after the failure");
	if (want_step == BC250_QRESET_STEP_UNMAP || want_step == BC250_QRESET_STEP_HQD)
		check(g_kiq_mem[9] == 0xCCCCCCCCu, "no MAP_QUEUES after a failed unmap or HQD poll");
	if (want_step == BC250_QRESET_STEP_UNMAP || want_step == BC250_QRESET_STEP_HQD)
		check(g_kcq->wptr == 0x40, "the ring is not touched before the HQD is proven idle");
	if (want_step == BC250_QRESET_STEP_MAP)
		check(g_ring_tests == 2, "no ring test of the queue after a failed map");
}

static void case_kgq_success(void)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	u32 vmid = 13;
	u32 want_vmid_reset;
	int r;

	printf("\ngfx: KIQ WRITE_DATA CP_VMID_RESET (WR_ONE_ADDR, no WAIT_REG_MEM), CPU poll, MQD, map, ring test\n");
	model_reset();
	r = bc250_gfx_reset_kgq(g_kgq, vmid, &res);
	want_vmid_reset = (1u << vmid) | (1u << CP_VMID_RESET__PIPE0_QUEUES__SHIFT);
	check(r == 0 && res.step == BC250_QRESET_STEP_DONE, "the reset passes and says DONE");
	check(BC250_KGQ_RESET_DWORDS == 5u, "the KIQ submission is 5 dwords (no blocking WAIT_REG_MEM)");
	check(g_kiq_mem[0] == 0xC0033700u && g_kiq_mem[1] == 0x00010000u &&
	      (g_kiq_mem[1] & 0x00100000u) == 0u &&
	      g_kiq_mem[2] == SOC15_REG_OFFSET(GC, 0, mmCP_VMID_RESET) && g_kiq_mem[3] == 0 &&
	      g_kiq_mem[4] == want_vmid_reset,
	      "WRITE_DATA CP_VMID_RESET uses WR_ONE_ADDR (0x00010000, no WR_CONFIRM)");
	check(!kiq_has_wait_reg_mem(g_kiq_mem, 18), "no blocking WAIT_REG_MEM emitted on KIQ");
	check(ring_test_at(g_kiq_mem + 5), "the KIQ ring test follows the 5-dword WRITE_DATA");
	check(g_kiq_mem[8] == (u32)PACKET3(PACKET3_MAP_QUEUES, 5) && map_at(g_kiq_mem + 8, g_kgq, 4),
	      "MAP_QUEUES with engine select 4 follows");
	check(ring_test_at(g_kiq_mem + 15) && g_kiq_mem[18] == 0xCCCCCCCCu, "the KIQ ring test ends it");
	check(ring_test_at(g_kgq_mem) && g_kgq->wptr == RING_TEST_WORDS, "the gfx ring restarts at 0");
	check(g_kgq_mqd.cp_gfx_hqd_rptr == 0, "the MQD read pointer is 0");
	check(g_gfx_hqd_selected_reads >= 4, "the CPU poll read CP_GFX_HQD_ACTIVE under the queue select");
	check(res.hqd_active_before == 1 && res.hqd_active_after == 0 && res.vmid_reset_after == 0,
	      "witnesses record HQD active before and idle/cleared after");
	check(res.hqd_poll_us == 2, "hqd_poll_us records CPU poll iterations before idle");
	check(res.fallback == BC250_QRESET_FALLBACK_NONE && g_vmid_reset_mmio_writes == 0,
	      "no direct MMIO fallback when KIQ write deactivated the HQD");
	check(res.soft_reset == BC250_QRESET_SRESET_NONE && g_grbm_soft_reset_writes == 0 &&
	      g_cp_soft_reset_cntl_writes == 0 && g_cp_me_cntl_writes == 0,
	      "no GFX-only soft reset fallback when CP_VMID_RESET succeeded");
	check((g_grbm_soft_reset_ever_bits & GRBM_SOFT_RESET_FORBIDDEN_MASK) == 0,
	      "forbidden GRBM_SOFT_RESET bits never written");
	check(g_grbm_cntl == 0, "the queue select is back at 0");
	check(g_rlc_safe_enter_writes == 1 && g_rlc_safe_exit_writes == 1 && g_rlc_safe_active == 0,
	      "RLC_SAFE_MODE entered and exited cleanly");

	model_reset();
	g_kgq->pipe = 1;
	g_kgq->queue = 0;
	check(bc250_gfx_vmid_reset_value(g_kgq, 3) ==
	      ((1u << 3) | (1u << CP_VMID_RESET__PIPE1_QUEUES__SHIFT)), "pipe 1 uses PIPE1_QUEUES");
}

/* Direct-MMIO fallback (upstream gfx_v10_0_kiq_reset_hw_queue): KIQ write leaves CP_GFX_HQD_ACTIVE
 * set (or CP_VMID_RESET non-zero), so CPU writes GRBM_GFX_INDEX broadcast + CP_VMID_RESET directly. */
static void case_kgq_fallback(int frees, int stuck_vmid_reset, u32 pipe)
{
	struct bc250_qreset_result res;
	u32 vmid = 9;
	u32 want_vmid_reset;
	int r;

	model_reset();
	g_kgq->pipe = pipe;
	want_vmid_reset = (1u << vmid) |
		(pipe == 0 ? (1u << CP_VMID_RESET__PIPE0_QUEUES__SHIFT) :
			     (1u << CP_VMID_RESET__PIPE1_QUEUES__SHIFT));
	if (stuck_vmid_reset) {
		g_gfx_hqd_polls_until_idle = 1; /* step 1 reads 1, poll reads 0, but CP_VMID_RESET stays non-zero */
		g_vmid_reset_polls_until_clear = 0xFFFFFFFFu;
		g_vmid_reset_sticky_value = want_vmid_reset;
	} else {
		g_gfx_hqd_polls_until_idle = 0xFFFFFFFFu;
	}
	g_gfx_fallback_frees = (u32)frees;

	r = bc250_gfx_reset_kgq(g_kgq, vmid, &res);
	check(g_vmid_reset_mmio_writes == 1 && g_vmid_reset_mmio_last == want_vmid_reset,
	      "direct MMIO fallback writes CP_VMID_RESET once with expected value");
	check(g_vmid_reset_mmio_saw_broadcast == 1,
	      "direct MMIO CP_VMID_RESET runs under RLC_SAFE_MODE, queue select and SE_BROADCAST GRBM_GFX_INDEX (0x80000000)");
	check(g_grbm_gfx_index_writes >= 2 && g_grbm_gfx_index_last == GRBM_GFX_INDEX_FULL_BROADCAST,
	      "GRBM_GFX_INDEX is set to SE_BROADCAST before fallback and restored to 0xE0000000 on exit");
	check(g_grbm_cntl == 0, "the queue select is back at 0 after gfx fallback");
	check(g_rlc_safe_enter_writes >= 1 && g_rlc_safe_enter_writes == g_rlc_safe_exit_writes &&
	      g_rlc_safe_active == 0,
	      "RLC_SAFE_MODE is balanced and exited cleanly after gfx fallback");
	check(res.hqd_poll_us == g_adev.usec_timeout, "first CPU poll reached usec_timeout before fallback");

	if (frees) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE && res.fallback == BC250_QRESET_FALLBACK_IDLE,
		      "a direct MMIO fallback that clears the HQD completes to DONE");
		check(res.soft_reset == BC250_QRESET_SRESET_NONE && g_grbm_soft_reset_writes == 0,
		      "no GFX-only soft reset when direct-MMIO CP_VMID_RESET succeeded");
		check(res.fallback_poll_us < g_adev.usec_timeout && res.hqd_active_after == 0 &&
		      res.vmid_reset_after == 0,
		      "fallback poll witnesses idle HQD and cleared CP_VMID_RESET");
		check(map_at(g_kiq_mem + 8, g_kgq, 4), "MAP_QUEUES with engine select 4 follows fallback");
		check(ring_test_at(g_kiq_mem + 15) && g_kiq_mem[18] == 0xCCCCCCCCu,
		      "KIQ ring test ends fallback recovery");
		check(ring_test_at(g_kgq_mem) && g_kgq->wptr == RING_TEST_WORDS,
		      "gfx ring restarts at 0 after fallback");
		check(g_kgq_mqd.cp_gfx_hqd_rptr == 0, "MQD read pointer is 0 after fallback");
	} else {
		check(r == BC250_ETIME && res.step == BC250_QRESET_STEP_HQD &&
		      res.fallback == BC250_QRESET_FALLBACK_ACTIVE,
		      "timed-out fallback fails at HQD with BC250_ETIME");
		check(res.fallback_poll_us == g_adev.usec_timeout,
		      "fallback_poll_us records full timeout");
		check(stuck_vmid_reset ? (res.vmid_reset_after == want_vmid_reset) : (res.hqd_active_after == 1),
		      "after-witness captures the stuck register state");
		check(g_kiq_mem[8] == 0xCCCCCCCCu && g_kgq->wptr == 0x80,
		      "no MAP_QUEUES and gfx ring untouched after timed-out fallback");
		check(!kiq_has_wait_reg_mem(g_kiq_mem, 8),
		      "no blocking WAIT_REG_MEM on KIQ after timed-out fallback");
		check(bc250_gfx_ring_test(g_kiq) == 0,
		      "KIQ remains healthy and unwedged after a failed gfx reset");
	}
}

static void case_kgq_fail(unsigned int silent, u32 want_step, const char *what)
{
	struct bc250_qreset_result res;
	int r;

	model_reset();
	g_silent_test = silent;
	r = bc250_gfx_reset_kgq(g_kgq, 5, &res);
	check(r != 0 && res.step == want_step, what);
	if (want_step == BC250_QRESET_STEP_VMID_RESET) {
		check(g_kiq_mem[8] == 0xCCCCCCCCu, "no MAP_QUEUES after a failed VMID reset");
		check(g_kgq->wptr == 0x80, "the ring is not touched before the reset is proven");
	}
	check(g_grbm_cntl == 0, "the queue select is back at 0 after the failure");
	check(g_rlc_safe_active == 0, "RLC_SAFE_MODE is not left active after the failure");
}

static void case_kgq_rlc_safe_fail(void)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	int r;

	model_reset();
	g_regs[SOC15_REG_OFFSET(GC, 0, mmRLC_CNTL)] = 0;
	r = bc250_gfx_reset_kgq(g_kgq, 5, &res);
	check(r != 0 && res.step == BC250_QRESET_STEP_HQD,
	      "RLC safe-mode entry failure in Step 3 fails at HQD (not VMID_RESET)");
	check(g_kiq_mem[8] == 0xCCCCCCCCu && g_kgq->wptr == 0x80,
	      "no MAP_QUEUES and gfx ring untouched after RLC safe-mode failure");
	check(g_grbm_cntl == 0 && g_rlc_safe_active == 0,
	      "queue select and RLC_SAFE_MODE clean after RLC safe-mode failure");
	check(bc250_gfx_ring_test(g_kiq) == 0,
	      "KIQ remains healthy after RLC safe-mode failure");
}

/* Phase 3: GFX-only soft reset fallback when Step 3 CP_VMID_RESET times out with 3D pipe wedged
 * (Run 3502 / Run 3382 hang #2: GRBM_STATUS = 0xA2713028, CP_STAT = 0x81068E00, CP_CPC_STATUS = 0). */
static void case_kgq_soft_reset(u32 frees_stage, unsigned int silent_kiq, u32 cpc_status, int lag_kiq_rptr)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	u32 vmid = 6;
	u32 want_vmid_reset;
	int r;

	model_reset();
	want_vmid_reset = (1u << vmid) | (1u << CP_VMID_RESET__PIPE0_QUEUES__SHIFT);
	g_gfx_hqd_polls_until_idle = 0xFFFFFFFFu;
	g_vmid_reset_polls_until_clear = 0xFFFFFFFFu;
	g_vmid_reset_sticky_value = want_vmid_reset;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS)] = 0xA2713028u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS2)] = 0x50000008u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_STAT)] = 0x81068E00u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_CPC_STATUS)] = cpc_status;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_GFX_HQD_DEQUEUE_REQUEST)] = 0x00000400u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_GFX_HQD_HQ_STATUS0)] = 0x00000000u;
	g_sreset_frees_stage = frees_stage;
	g_silent_test = silent_kiq;
	if (lag_kiq_rptr) {
		g_kiq_rptr_wb = 0;
		g_kiq->rptr_cpu_addr = &g_kiq_rptr_wb;
	}

	r = bc250_gfx_reset_kgq(g_kgq, vmid, &res);

	check((g_grbm_soft_reset_ever_bits & GRBM_SOFT_RESET_FORBIDDEN_MASK) == 0,
	      "forbidden GRBM_SOFT_RESET bits (CP/RLC/CPC/CPF/SDMA) never written");
	check(g_grbm_cntl == 0, "queue select restored to 0 after Phase 3");
	check(g_rlc_safe_active == 0 && g_rlc_safe_enter_writes == g_rlc_safe_exit_writes,
	      "RLC_SAFE_MODE balanced and exited after Phase 3");

	if (cpc_status != 0 || lag_kiq_rptr) {
		check(r == BC250_ETIME && res.step == BC250_QRESET_STEP_HQD &&
		      res.soft_reset == BC250_QRESET_SRESET_SKIPPED,
		      "CPC busy or lagging KIQ skips GFX-only soft reset and fails at HQD");
		check(g_grbm_soft_reset_writes == 0 && g_cp_soft_reset_cntl_writes == 0 &&
		      g_cp_me_cntl_writes == 0,
		      "skipped Phase 3 touches none of GRBM_SOFT_RESET, CP_SOFT_RESET_CNTL, CP_ME_CNTL");
		check(res.sreset_before.grbm_status == 0xA2713028u &&
		      res.sreset_before.cp_cpc_status == cpc_status,
		      "pre-reset witnesses captured even when skipped");
		if (cpc_status != 0)
			check(g_cpc_status_reads > 1u,
			      "persistent CPC busy was polled across the settle window before skipping");
		check(g_kiq_mem[8] == 0xCCCCCCCCu && g_kgq->wptr == 0x80,
		      "no MAP_QUEUES and gfx ring untouched when Phase 3 skipped");
		return;
	}

	/* Verify exact register write order of Stage 1 pulse:
	 * CP_ME_CNTL halt -> CP_SOFT_RESET_CNTL assert -> GRBM_SOFT_RESET assert ->
	 * GRBM_SOFT_RESET deassert -> CP_SOFT_RESET_CNTL clear -> CP_ME_CNTL unhalt. */
	check(g_wlog_n >= 6, "Stage 1 emitted all 6 ordered soft-reset register writes");
	if (g_wlog_n >= 6) {
		check(g_wlog_reg[0] == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_ME_CNTL) &&
		      (g_wlog_val[0] & CP_ME_CNTL_HALT_ALL) == CP_ME_CNTL_HALT_ALL,
		      "write 0: CP_ME_CNTL halts ME|PFP|CE");
		check(g_wlog_reg[1] == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_SOFT_RESET_CNTL) &&
		      (g_wlog_val[1] & CP_SOFT_RESET_CNTL__GFX_ONLY_SOFT_RESET_MASK) != 0,
		      "write 1: CP_SOFT_RESET_CNTL sets GFX_ONLY_SOFT_RESET");
		check(g_wlog_reg[2] == (u32)SOC15_REG_OFFSET(GC, 0, mmGRBM_SOFT_RESET) &&
		      g_wlog_val[2] == GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK,
		      "write 2: GRBM_SOFT_RESET asserts SOFT_RESET_GFX only");
		check(g_wlog_reg[3] == (u32)SOC15_REG_OFFSET(GC, 0, mmGRBM_SOFT_RESET) &&
		      g_wlog_val[3] == 0u,
		      "write 3: GRBM_SOFT_RESET clears back to 0");
		check(g_wlog_reg[4] == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_SOFT_RESET_CNTL) &&
		      (g_wlog_val[4] & CP_SOFT_RESET_CNTL__GFX_ONLY_SOFT_RESET_MASK) == 0,
		      "write 4: CP_SOFT_RESET_CNTL clears GFX_ONLY_SOFT_RESET");
		check(g_wlog_reg[5] == (u32)SOC15_REG_OFFSET(GC, 0, mmCP_ME_CNTL) &&
		      (g_wlog_val[5] & CP_ME_CNTL_HALT_ALL) == 0,
		      "write 5: CP_ME_CNTL unhalts ME|PFP|CE");
	}
	check(g_sreset_kiq_test_saw_clean_state == 1,
	      "KIQ health ring test ran after RLC_SAFE_MODE exit and GRBM_GFX_CNTL restore");
	check(res.sreset_before.grbm_status == 0xA2713028u &&
	      res.sreset_before.cp_stat == 0x81068E00u &&
	      res.sreset_before.cp_cpc_status == 0u &&
	      res.sreset_before.hqd_active == 1u &&
	      res.sreset_before.hqd_dequeue_request == 0x00000400u,
	      "pre-reset witnesses captured Run 3502 state");

	if (silent_kiq != 0) {
		check(r == BC250_ETIME && res.step == BC250_QRESET_STEP_KIQ_DEAD &&
		      res.soft_reset == BC250_QRESET_SRESET_KIQ_DEAD,
		      "dead KIQ after soft reset returns BC250_QRESET_STEP_KIQ_DEAD");
		check(g_kgq->wptr == 0x80, "gfx ring untouched when KIQ died after soft reset");
		return;
	}

	if (frees_stage == 1u) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE &&
		      res.soft_reset == BC250_QRESET_SRESET_IDLE,
		      "Stage 1 SOFT_RESET_GFX clears HQD and completes to DONE");
		check(res.soft_reset_mask == GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK &&
		      g_grbm_soft_reset_writes == 2u,
		      "Stage 1 clears without escalating to SOFT_RESET_CPG");
		check(res.sreset_after.grbm_status == 0x00003028u && res.sreset_after.cp_stat == 0u &&
		      res.sreset_after.hqd_active == 0u && res.sreset_after.cp_vmid_reset == 0u,
		      "post-reset witnesses record cleared 3D pipe, CP_STAT, HQD and CP_VMID_RESET");
		check(ring_test_at(g_kiq_mem + 8), "post-soft-reset KIQ health ring test ran");
		check(map_at(g_kiq_mem + 11, g_kgq, 4), "MAP_QUEUES eng_sel 4 follows KIQ health test");
		check(ring_test_at(g_kiq_mem + 18) && g_kiq_mem[21] == 0xCCCCCCCCu,
		      "final KIQ ring test follows MAP_QUEUES");
		check(ring_test_at(g_kgq_mem) && g_kgq->wptr == RING_TEST_WORDS,
		      "gfx ring restarts cleanly at 0 after Stage 1 soft reset");
		check(g_kgq_mqd.cp_gfx_hqd_rptr == 0, "MQD read pointer is 0 after Stage 1 soft reset");
	} else if (frees_stage == 2u) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE &&
		      res.soft_reset == BC250_QRESET_SRESET_IDLE,
		      "Stage 2 escalation (SOFT_RESET_GFX|CPG) clears HQD and completes to DONE");
		check(res.soft_reset_mask ==
		      (GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK | GRBM_SOFT_RESET__SOFT_RESET_CPG_MASK) &&
		      g_grbm_soft_reset_writes == 4u,
		      "Stage 2 pulsed SOFT_RESET_GFX first then escalated to SOFT_RESET_GFX|CPG");
		check(g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_MAX_CONTEXT)] == 7u &&
		      g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_DEVICE_ID)] == 1u,
		      "Stage 2 preserved/restored CP_MAX_CONTEXT and CP_DEVICE_ID across CPG reset");
		check(ring_test_at(g_kgq_mem) && g_kgq->wptr == RING_TEST_WORDS,
		      "gfx ring restarts cleanly at 0 after Stage 2 soft reset");
	} else {
		check(r == BC250_ETIME && res.step == BC250_QRESET_STEP_HQD &&
		      res.soft_reset == BC250_QRESET_SRESET_ACTIVE,
		      "stuck HQD after both soft-reset stages with KIQ alive returns STEP_HQD (not KIQ_DEAD)");
		check(g_kgq->wptr == 0x80, "gfx ring untouched when soft reset did not clear HQD");
		check(bc250_gfx_ring_test(g_kiq) == 0, "KIQ stays alive after failed soft-reset fallback");
	}
}

static void case_kgq_wedged_pipe_after_idle_hqd(u32 frees_stage, u32 grbm_status)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	int r;

	model_reset();
	/* HQD and CP_VMID_RESET clear normally via KIQ (dump-3506 scenario: seq retired),
	 * while GRBM_STATUS still shows a wedged 3D pipe (or compute-only SPI|TA bits). */
	g_gfx_hqd_polls_until_idle = 2;
	g_vmid_reset_polls_until_clear = 0;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS)] = grbm_status;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_STAT)] = 0u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_CPC_STATUS)] = 0u;
	g_sreset_frees_stage = frees_stage;

	r = bc250_gfx_reset_kgq(g_kgq, 5, &res);
	check((g_grbm_soft_reset_ever_bits & GRBM_SOFT_RESET_FORBIDDEN_MASK) == 0,
	      "forbidden GRBM_SOFT_RESET bits never written on wedged-pipe escalation");
	check(g_grbm_cntl == 0 && g_rlc_safe_active == 0 &&
	      g_rlc_safe_enter_writes == g_rlc_safe_exit_writes,
	      "selectors and RLC_SAFE_MODE clean after wedged-pipe check");

	if ((grbm_status & (GRBM_STATUS__PA_BUSY_MASK | GRBM_STATUS__SC_BUSY_MASK |
			    GRBM_STATUS__BCI_BUSY_MASK | GRBM_STATUS__SX_BUSY_MASK |
			    GRBM_STATUS__DB_BUSY_MASK | GRBM_STATUS__CB_BUSY_MASK |
			    GRBM_STATUS__GE_BUSY_MASK | GRBM_STATUS__GE_BUSY_NO_DMA_MASK)) == 0u) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE &&
		      res.soft_reset == BC250_QRESET_SRESET_NONE &&
		      g_grbm_soft_reset_writes == 0u,
		      "compute-only SPI|TA busy does not false-trigger GFX-only soft reset");
		return;
	}

	check(g_grbm_soft_reset_writes >= 2u,
	      "wedged 3D pipe after idle HQD escalates to GFX-only soft reset");
	if (frees_stage == 1u) {
		check(r == 0 && res.step == BC250_QRESET_STEP_DONE &&
		      res.soft_reset == BC250_QRESET_SRESET_IDLE &&
		      res.soft_reset_mask == GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK,
		      "Stage 1 SOFT_RESET_GFX clears silently wedged 3D pipe and completes to DONE");
		check(res.sreset_after.grbm_status == 0x00003028u,
		      "post-reset GRBM_STATUS records unwedged 3D pipe");
	} else {
		check(r == BC250_ETIME && res.step == BC250_QRESET_STEP_HQD &&
		      res.soft_reset == BC250_QRESET_SRESET_ACTIVE,
		      "unrecovered 3D pipe wedge refuses at STEP_HQD instead of reopening wedged pipe");
		check(g_kgq->wptr == 0x80, "gfx ring untouched when wedged 3D pipe did not clear");
	}
}

/* Run 3518 scenario: CP_GFX_HQD_ACTIVE and CP_VMID_RESET clear via KIQ while 3D pipe stays
 * wedged (GRBM_STATUS = 0xA2713028), and CP_CPC_STATUS is transiently 0xA0000002 right after KIQ
 * finishes WRITE_DATA before settling to 0x00000000 on read 4. Also seeds GRBM_SOFT_RESET with
 * 0xFFFFFFFF to prove clean write (no RMW of forbidden/stray bits) and clean 0 deassert. */
static void case_kgq_transient_cpc_busy(void)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	int r;

	printf("\ngfx: Phase 3b Run 3518 transient CP_CPC_STATUS=0xA0000002 settles to 0 on read 4\n");
	model_reset();
	g_gfx_hqd_polls_until_idle = 1;	/* step 1 reads 1; step 3 poll reads 0 immediately */
	g_vmid_reset_polls_until_clear = 0;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS)] = 0xA2713028u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_STAT)] = 0u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_CPC_STATUS)] = 0u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_SOFT_RESET)] = 0xFFFFFFFFu;
	g_cpc_busy_reads = 3;
	g_cpc_busy_value = 0xA0000002u;
	g_sreset_frees_stage = 1u;

	r = bc250_gfx_reset_kgq(g_kgq, 5, &res);
	check(r == 0 && res.step == BC250_QRESET_STEP_DONE,
	      "transient CP_CPC_STATUS settles and reset completes to DONE");
	check(res.soft_reset == BC250_QRESET_SRESET_IDLE &&
	      res.soft_reset_mask == GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK,
	      "Stage 1 SOFT_RESET_GFX ran and cleared the wedged 3D pipe");
	check(res.sreset_before.cp_cpc_status == 0u && g_cpc_status_reads >= 4u,
	      "CP_CPC_STATUS was polled past 3 transient busy reads and recorded settled 0");
	check(g_grbm_soft_reset_writes == 2u &&
	      g_grbm_soft_reset_ever_bits == GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK &&
	      g_grbm_soft_reset_last == 0u,
	      "GRBM_SOFT_RESET wrote SOFT_RESET_GFX cleanly and deasserted to 0 (no 0xFFFFFFFF RMW)");
	check((g_grbm_soft_reset_ever_bits & GRBM_SOFT_RESET_FORBIDDEN_MASK) == 0u,
	      "forbidden GRBM_SOFT_RESET bits (incl. CAC/CPAXI/EA) never written");
	check(res.sreset_after.grbm_status == 0x00003028u,
	      "post-reset GRBM_STATUS records unwedged 3D pipe");
	check(ring_test_at(g_kgq_mem) && g_kgq->wptr == RING_TEST_WORDS,
	      "gfx ring passes Steps 4-6 and restarts at 0");
	check(g_grbm_cntl == 0 && g_rlc_safe_active == 0 &&
	      g_rlc_safe_enter_writes == g_rlc_safe_exit_writes,
	      "selectors and RLC_SAFE_MODE clean after Phase 3b recovery");
}

static void case_soft_reset_non_gc10(void)
{
	struct bc250_qreset_result res;
	struct amdgpu_device *adev = &g_adev;
	int r;

	printf("\ngfx: Phase 3 negative control (non-GC10 IP version skips cleanly)\n");
	model_reset();
	memset(&res, 0, sizeof(res));
	g_adev.ip_versions[GC_HWIP][0] = IP_VERSION(11, 0, 0);
	g_regs[SOC15_REG_OFFSET(GC, 0, mmGRBM_STATUS)] = 0xA2713028u;
	g_regs[SOC15_REG_OFFSET(GC, 0, mmCP_CPC_STATUS)] = 0u;
	r = bc250_gfx_soft_reset_gfx_only(g_kgq, &res);
	check(r == BC250_EINVAL && res.step == BC250_QRESET_STEP_HQD &&
	      res.soft_reset == BC250_QRESET_SRESET_SKIPPED,
	      "non-GC10 IP version skips GC10 GFX-only soft reset cleanly");
	check(g_grbm_soft_reset_writes == 0 && g_cp_soft_reset_cntl_writes == 0 &&
	      g_cp_me_cntl_writes == 0 && g_rlc_safe_enter_writes == 0,
	      "non-GC10 helper writes zero reset registers");
}

static void case_args(void)
{
	struct bc250_qreset_result res;

	printf("\narguments\n");
	model_reset();
	check(bc250_gfx_reset_kcq(g_kgq, &res) != 0 && res.step == BC250_QRESET_STEP_ARGS,
	      "a compute reset of a gfx ring is refused");
	check(bc250_gfx_reset_kgq(g_kcq, 1, &res) != 0 && res.step == BC250_QRESET_STEP_ARGS,
	      "a gfx reset of a compute ring is refused");
	check(bc250_gfx_reset_kgq(g_kgq, 0, &res) != 0 && res.step == BC250_QRESET_STEP_ARGS,
	      "VMID 0 is refused");
	check(bc250_gfx_reset_kgq(g_kgq, 16, &res) != 0 && res.step == BC250_QRESET_STEP_ARGS,
	      "VMID 16 is refused");
	g_kgq->pipe = 2;
	check(bc250_gfx_reset_kgq(g_kgq, 1, &res) == BC250_EINVAL && res.step == BC250_QRESET_STEP_ARGS,
	      "pipe > 1 is refused before touching KIQ or MMIO");
	g_kgq->pipe = 0;
	g_kgq->queue = 8;
	check(bc250_gfx_reset_kgq(g_kgq, 1, &res) == BC250_EINVAL && res.step == BC250_QRESET_STEP_ARGS,
	      "queue >= 8 is refused before touching KIQ or MMIO");
	g_kgq->queue = 0;
	g_adev.ip_versions[GC_HWIP][0] = IP_VERSION(11, 0, 0);
	check(bc250_gfx_reset_kgq(g_kgq, 1, &res) == BC250_EINVAL && res.step == BC250_QRESET_STEP_ARGS,
	      "non-GC10 IP version is refused before touching KIQ or MMIO");
	check(g_kiq_mem[0] == 0xCCCCCCCCu, "a refused call writes nothing to the KIQ");
}

/*
 * The flush of the seed, upstream commit c128591d8c5a ("drm/amdgpu/gfx10: flush the scratch
 * register write in the ring test").
 *
 * The seed of SCRATCH_REG0 is a posted write. Nothing orders it against the write the CP makes from
 * the packet, so on hardware it can land afterwards, the poll reads 0xCAFEDEAD until it runs out,
 * and a ring test the CP did execute reports a failure. In this driver every ring test in
 * bc250_gfx.c is a step of a queue or pipe reset, so a false failure there escalates the recovery:
 * the four callers in bc250_gfx_reset_kcq() and bc250_gfx_reset_kgq() report
 * BC250_QRESET_STEP_RING_TEST, the KIQ health test reports BC250_QRESET_STEP_KIQ_DEAD, and a
 * bring-up test fails bc250_gfx_hw_init().
 *
 * This model cannot delay a write, so it checks the order instead. The read-back is the FIRST read
 * of the register in the test and it still sees the seed; the poll comes after the doorbell and sees
 * 0xDEADBEEF. Without the read-back there is only the poll, and the first read is already the CP's
 * value.
 */
static void case_ring_test_flush(void)
{
	printf("\nthe ring test flushes its seed\n");
	model_reset();
	check(bc250_gfx_ring_test(g_kiq) == 0, "a plain KIQ ring test passes");
	check(g_scratch_reads == 2,
	      "the ring test reads SCRATCH_REG0 twice: the flush and one poll");
	check(g_scratch_first_read == 0xCAFEDEADu,
	      "the first read is the flush of the seed, before the CP has run");
	check(g_scratch == 0xDEADBEEFu, "the CP's value is what the poll ends on");

	/* The IB variant seeds the same register and leaves the submission to its caller, so its own
	 * read-back is the only read it makes. */
	model_reset();
	{
		u32 length_dw = 0;

		g_adev.gfx.ib_mem.cpu = g_kcq_mem;	/* any writable page; the dwords are checked elsewhere */
		check(bc250_gfx_ib_ring_test_build(&g_adev, &length_dw) == 0 && length_dw == 3u,
		      "the IB ring test builds three dwords");
		check(g_scratch_reads == 1 && g_scratch_first_read == 0xCAFEDEADu,
		      "it reads the seed back once, before its caller submits");
		g_adev.gfx.ib_mem.cpu = NULL;
	}
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "-v") == 0)
		g_verbose = 1;

	case_ring_test_flush();
	case_kcq_success();
	printf("\ncompute: each step fails in turn\n");
	case_kcq_fail(1, 3, BC250_QRESET_STEP_UNMAP, "a silent KIQ after the unmap fails at UNMAP");
	case_kcq_fail(0, 0xFFFFFFFFu, BC250_QRESET_STEP_HQD, "an HQD that stays active fails at HQD");
	case_kcq_fail(2, 3, BC250_QRESET_STEP_MAP, "a silent KIQ after the map fails at MAP");
	printf("\ncompute: the fallback of 5.3\n");
	case_kcq_fallback(0);
	case_kcq_fallback(1);
	case_kcq_fail(3, 3, BC250_QRESET_STEP_RING_TEST, "a silent queue fails at RING_TEST");
	case_kgq_success();
	printf("\ngfx: direct-MMIO fallback (gfx_v10_0_kiq_reset_hw_queue)\n");
	case_kgq_fallback(1, 0, 0);
	case_kgq_fallback(1, 1, 0);
	case_kgq_fallback(0, 0, 0);
	case_kgq_fallback(0, 0, 1);	/* pipe 1 has non-zero GRBM_GFX_CNTL: proves restore to 0 */
	printf("\ngfx: Phase 3 GFX-only soft reset fallback\n");
	case_kgq_soft_reset(1u, 0u, 0u, 0);	/* Stage 1 SOFT_RESET_GFX clears */
	case_kgq_soft_reset(2u, 0u, 0u, 0);	/* Stage 2 SOFT_RESET_GFX|CPG escalation clears */
	case_kgq_soft_reset(0u, 0u, 0u, 0);	/* Still stuck, KIQ alive -> STEP_HQD */
	case_kgq_soft_reset(1u, 2u, 0u, 0);	/* KIQ dies on health ring test -> STEP_KIQ_DEAD */
	case_kgq_soft_reset(1u, 0u, 0x1u, 0);	/* Negative control: CP_CPC_STATUS != 0 skips */
	case_kgq_soft_reset(1u, 0u, 0u, 1);	/* Negative control: KIQ rptr != wptr skips */
	case_kgq_wedged_pipe_after_idle_hqd(1u, 0xA2713028u);	/* dump-3506: idle HQD + wedged 3D pipe -> SOFT_RESET_GFX clears */
	case_kgq_wedged_pipe_after_idle_hqd(1u, GRBM_STATUS__GE_BUSY_MASK);	/* GE_BUSY alone triggers soft reset */
	case_kgq_wedged_pipe_after_idle_hqd(0u, 0xA2713028u);	/* dump-3506: wedged 3D pipe stays stuck -> STEP_HQD refusal */
	case_kgq_wedged_pipe_after_idle_hqd(1u, GRBM_STATUS__SPI_BUSY_MASK | GRBM_STATUS__TA_BUSY_MASK); /* compute-only bits -> no soft reset */
	case_kgq_transient_cpc_busy();		/* Run 3518: transient CP_CPC_STATUS=0xA0000002 settles on read 4 */
	case_soft_reset_non_gc10();		/* Negative control: non-GC10 IP skips */
	printf("\ngfx: each step fails in turn\n");
	case_kgq_fail(1, BC250_QRESET_STEP_VMID_RESET, "a silent KIQ after the VMID reset fails at VMID_RESET");
	case_kgq_rlc_safe_fail();
	case_kgq_fail(2, BC250_QRESET_STEP_MAP, "a silent KIQ after the map fails at MAP");
	case_kgq_fail(3, BC250_QRESET_STEP_RING_TEST, "a silent queue fails at RING_TEST");
	case_args();

	printf("\n%u checks, %u failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
