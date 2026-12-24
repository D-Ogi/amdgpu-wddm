/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * GFX10 CP, KIQ and ring bring-up for Cyan Skillfish (milestone M5 part B, ADR 0002).
 *
 * This is what amdgpu's gfx_v10_0_hw_init() does on this part, minus everything that is not the
 * hardware: no firmware loading (the PSP has already done it), no scheduler, no interrupts, no
 * buffer-object manager. Every function in bc250_gfx.c names the upstream function and line it
 * follows, at kernel tag v6.18, commit 7d0a66e4bb9081d75c82ec4957c50034cb0ea449. The upstream file
 * itself is in driver/amdgpu-import/gfx_v10_0.c, reference only, so those citations can be checked
 * without a kernel checkout.
 *
 * Why this is transcribed rather than imported: gfx_v10_0.c calls about ninety functions it does
 * not define - the BO allocator, the writeback allocator, amdgpu_ring_init, the DRM scheduler,
 * dma_fence, request_firmware, irq registration, sysfs, debugfs, delayed work. See
 * driver/amdgpu-import/PROVENANCE.md. The data it uses - the golden register table, the clear-state
 * tables, the MQD layouts, the PM4 definitions - is imported unmodified and used as it is.
 *
 * The caller must:
 *   - zero `adev` and run bc250_gmc_setup() and bc250_gmc_gart_enable() first (the rings and their
 *     writeback slots live in GART memory, so the GART has to be up);
 *   - provide bc250_shim_mem_alloc/free, bc250_shim_wdoorbell64 and the M4 backend functions;
 *   - serialize: none of this takes a lock. Upstream holds adev->srbm_mutex around every GRBM
 *     select, adev->grbm_idx_mutex around the RB discovery and kiq->ring_lock around KIQ
 *     submission. A second thread touching GRBM_GFX_CNTL or the KIQ ring during bring-up would
 *     corrupt both.
 */
#ifndef BC250_GFX_H
#define BC250_GFX_H

#include "amdgpu.h"

/* Negative return codes, the errno values upstream returns, so that a caller that logs the number
 * sees the same number amdgpu would have logged. bc250_gmc.h defines EINVAL and ETIME. */
#define BC250_ENOMEM	(-12)
#define BC250_EIO	(-5)

/*
 * What bc250_gfx_setup() cannot read off the hardware.
 *
 * The first four come from the GC discovery table, which the driver reads from the IP discovery
 * ROM. On unit A they are in the kernel log of experiment E03
 * (evidence/linux/2026-09-21-E03-init-trace/dmesg.txt:1038):
 *
 *     amdgpu: SE 2, SH per SE 2, CU per SH 10, active_cu_number 24
 *
 * `max_backends_per_se` is not in that line and is not observable in the register trace either: it
 * only scales the mask in gfx_v10_0_get_rb_active_bitmap() and, through num_rbs, the
 * PA_SC_TILE_STEERING_OVERRIDE value that ends up in the clear-state PM4 stream. It is declared
 * here rather than guessed inside the code, and the replay test says what it was given.
 *
 * The two booleans are Linux module parameters. Both are stated by the trace, not assumed:
 *   async_gfx_ring  the window has no CP_RB0_BASE/CP_RB0_CNTL programming at all, only CP_GFX_MQD
 *                   reads and a KIQ MAP_QUEUES, which is the async path. Upstream default is 1.
 *   pp_gfxoff       gfx_v10_0_rlc_start() writes RLC_PG_CNTL a second time when this is false. The
 *                   trace has exactly one RLC_PG_CNTL write, the zero from rlc_resume, so it was
 *                   true. Upstream default is on.
 */
struct bc250_gfx_inputs {
	u32  max_shader_engines;
	u32  max_sh_per_se;
	u32  max_cu_per_sh;
	u32  max_backends_per_se;

	bool async_gfx_ring;
	bool pp_gfxoff;
};

/*
 * Fill adev's gfx state and allocate everything the CP needs: the KIQ, the eight compute queues
 * and the gfx queue with their ring buffers, MQDs and EOP buffers, and the RLC clear-state buffer.
 * Reads registers, writes none. Returns 0 or a negative code; on failure it has already released
 * whatever it managed to allocate.
 *
 * This stands in for the parts of gfx_v10_0_early_init() and gfx_v10_0_sw_init() that survive on
 * this part, which are exactly the ones that decide sizes and addresses.
 */
int bc250_gfx_setup(struct amdgpu_device *adev, const struct bc250_gfx_inputs *in);

/* Release what bc250_gfx_setup() allocated. Safe on a partially set up adev. */
void bc250_gfx_teardown(struct amdgpu_device *adev);

/*
 * The bring-up, in gfx_v10_0_hw_init()'s order (gfx_v10_0.c:7474):
 *   golden registers -> GRBM CAM probe -> constants -> RLC -> CP.
 * Returns 0 or a negative code.
 */
int bc250_gfx_hw_init(struct amdgpu_device *adev);

/* The stages, exposed so the replay test can compare them one at a time and so the miniport can
 * stop after any of them. bc250_gfx_hw_init() is these five in order. */
int bc250_gfx_init_golden_registers(struct amdgpu_device *adev);
int bc250_gfx_grbm_cam_probe(struct amdgpu_device *adev, bool *already_remapped);
int bc250_gfx_constants_init(struct amdgpu_device *adev);
int bc250_gfx_rlc_resume(struct amdgpu_device *adev);
/* Opt-in unpublished reload experiment: 0 skipped, 1 reset, negative refused. */
int bc250_gfx_rlc_reload_reset(struct amdgpu_device *adev);
/* Same guard, explicit AMD post-write reset reads (M352 experiment). */
int bc250_gfx_rlc_reload_reset_readback(struct amdgpu_device *adev);
int bc250_gfx_cp_resume(struct amdgpu_device *adev);
/* Ordered init-only boundaries; caller must stop on failure and retain ownership. */
enum bc250_cp_step {
	BC250_CP_KIQ_INIT = 1,
	BC250_CP_COMPUTE_INIT,
	BC250_CP_KCQ_ENABLE,
	BC250_CP_GFX_QUEUE_INIT,
	BC250_CP_KGQ_ENABLE,
	BC250_CP_GFX_START,
	BC250_CP_GFX_TEST,
	BC250_CP_COMPUTE_TEST,
};
int bc250_gfx_cp_resume_step(struct amdgpu_device *adev, unsigned int step);
/* Optional synchronous diagnostics. Callback must not reenter the GPU or change
 * its selection/state; caller retains serialization for the entire step. */
typedef void (*bc250_gfx_checkpoint_fn)(const char *phase);
int bc250_gfx_cp_resume_step_traced(struct amdgpu_device *adev, unsigned int step,
                                  bc250_gfx_checkpoint_fn checkpoint);



/*
 * The undo, in gfx_v10_0_hw_fini()'s order: the three fault interrupts off, UNMAP_QUEUES through
 * the KIQ for the gfx and compute rings, the nine queues' pointer registers put back, the KIQ's own
 * HQD dequeued while the MEC still runs, the CP and MEC halted, then the RLC stopped.
 *
 * Frees nothing. After it, bc250_gfx_hw_init() can run again on the same adev with no PSP reload,
 * which is the point: a second PSP load in one boot leaves the RLC disabled and busy (facts M35).
 *
 * Returns the first failure, or 0 if the whole undo ran. Every step is attempted whatever the
 * earlier ones did, so the value is for the caller to report and not to act on: there is nothing
 * left to try. The one that matters is BC250_ETIME from the KIQ dequeue, which says the MEC did not
 * answer the handshake and the next bring-up will have to recover instead (bc250_kiq_dequeue()).
 *
 * The RLC stop and the two queue steps are ours, not upstream's - see the comments on the functions
 * for why they are here.
 */
int bc250_gfx_hw_fini(struct amdgpu_device *adev);
/* CP-only phase; retain RLC buffers/firmware until explicit RLC stop. */
int bc250_gfx_hw_fini_keep_rlc(struct amdgpu_device *adev);

/* Stop the RLC and nothing else. For the kmd, before a second PSP firmware load in one boot. */
void bc250_gfx_rlc_stop(struct amdgpu_device *adev);

/* ---------------------------------------------------------------------------------------------
 * The fence: raising one end-of-pipe interrupt on purpose (milestone M6)
 *
 * This is the smallest submission that makes the hardware both write a value the driver can read
 * and raise an interrupt, which together are the proof that the rings this file brought up and the
 * interrupt ring in bc250_ih.c are connected to each other. Nothing above needs it; it exists to be
 * fired once, by hand, with the IH ring already up.
 *
 * gfx and compute rings get a RELEASE_MEM (gfx_v10_0.c:8712); the KIQ gets two WRITE_DATA packets
 * (gfx_v10_0.c:8780), because it has no end-of-pipe and signals by writing CPC_INT_STATUS.
 *
 * What comes back on the interrupt ring:
 *   gfx ring      client SOC15_IH_CLIENTID_GRBM_CP, src GFX_10_1__SRCID__CP_EOP_INTERRUPT,
 *                 ring_id me 0   -> bc250_ih_is_gfx_eop()
 *   compute ring  the same client and source, ring_id me 1 -> bc250_ih_is_compute_eop(), with
 *                 pipe and queue in the rest of ring_id (bc250_ih_eop_ring_id())
 *   KIQ           src GFX_10_1__SRCID__CP_IB2_INTERRUPT_PKT -> bc250_ih_is_kiq()
 * The matching enable has to be on first: bc250_irq_hw_init(), or one of the bc250_irq_set_*()
 * calls for the single ring being fired.
 * ------------------------------------------------------------------------------------------- */

/* Flags are AMDGPU_FENCE_FLAG_64BIT and AMDGPU_FENCE_FLAG_INT, in amdgpu.h. Without _INT the packet
 * still writes the value but raises nothing, which is the useful control: the same code path, one
 * bit different, and no interrupt should arrive. */

/* How many dwords bc250_gfx_emit_fence() will write for this ring and these flags. */
unsigned int bc250_gfx_fence_size(const struct amdgpu_ring *ring, unsigned int flags);

/* Emit into a ring amdgpu_ring_alloc() has already reserved space in. Returns 0, or BC250_EINVAL
 * with nothing written: a misaligned `addr` (4 bytes, or 8 with _64BIT), or _64BIT on the KIQ,
 * which upstream BUG_ON()s in both cases. */
int bc250_gfx_emit_fence(struct amdgpu_ring *ring, u64 addr, u64 seq, unsigned int flags);

/* alloc + emit + commit. The one call the miniport makes; the doorbell is rung on return. */
int bc250_gfx_signal_fence(struct amdgpu_ring *ring, u64 addr, u64 seq, unsigned int flags);

/* alloc + the memory WAIT_REG_MEM of gfx_v10_0_ring_emit_pipeline_sync() on a caller-named address and value +
 * commit, no fence. A gfx or compute ring; BC250_EINVAL for another ring or an address that is 0 or not 4-byte
 * aligned. Lab use only: queue-reset.md rows Q3 and Q6. */
int bc250_gfx_submit_mem_wait(struct amdgpu_ring *ring, u64 addr, u32 ref, u32 mask);
int bc250_gfx_prepare_mem_wait(struct amdgpu_ring *ring, u64 addr, u32 ref, u32 mask, u64 *wptr_out);

/*
 * The GTT slots the fence value lands in, one page cut into 8-byte slots so that a 64-bit fence is
 * legal in any of them. Allocated on its own, not by bc250_gfx_setup(): the traced bring-up does
 * not need it, and allocating it there would move every MC address that window programs.
 *
 * The slot number is the caller's to choose - there is no per-ring slot, because there is no fence
 * driver here to own one. Ring index is the obvious choice and is what the replay test uses.
 */
#define BC250_GFX_FENCE_SLOTS	16u

int  bc250_gfx_fence_page_alloc(struct amdgpu_device *adev);
void bc250_gfx_fence_page_free(struct amdgpu_device *adev);

/* The MC address to pass as `addr`, or 0 if the page is not allocated or the slot is out of range. */
u64  bc250_gfx_fence_addr(struct amdgpu_device *adev, unsigned int slot);

/* What the CP wrote there. A 32-bit fence leaves the upper half at whatever it was, so a caller
 * that did not pass _64BIT should look at the low 32 bits only. */
u64  bc250_gfx_fence_read(struct amdgpu_device *adev, unsigned int slot);
int  bc250_gfx_fence_write(struct amdgpu_device *adev, unsigned int slot, u64 value);

/* One ring test: write 0xCAFEDEAD to SCRATCH_REG0, submit a SET_UCONFIG_REG packet writing
 * 0xDEADBEEF, poll for it. gfx_v10_0.c:4033 gfx_v10_0_ring_test_ring(). Returns 0 or BC250_ETIME.
 * Exposed because it is the only part of the sequence that needs a live CP, so a host replay has
 * to account for it explicitly rather than quietly. */
int bc250_gfx_ring_test(struct amdgpu_ring *ring);

/* ---------------------------------------------------------------------------------------------
 * The indirect buffer (ADR 0008 stage C)
 *
 * Everything the driver has submitted so far was written into the ring itself. An IB is a pointer
 * to packets somewhere else, fetched by the CP through a VMID - which is what makes it the one
 * packet that can reach a process's own address space, and the reason it comes before anything
 * that involves a page table of VidMm's. The long form of what is emitted and what upstream emits
 * around it is at the head of the implementation in bc250_gfx.c.
 *
 * The functions below are for the gfx ring only and refuse any other ring type.
 * gfx_v10_0_ring_emit_ib_compute() is a different packet (it sets INDIRECT_BUFFER_VALID); it is
 * bc250_gfx_emit_ib_compute(), with the compute job further down.
 * ------------------------------------------------------------------------------------------- */

/* How many dwords bc250_gfx_emit_ib() writes: 4 on a gfx ring, 0 on anything else, which is also
 * how a caller asks whether this ring takes an IB at all. */
unsigned int bc250_gfx_ib_size(const struct amdgpu_ring *ring);

/* Emit into a ring amdgpu_ring_alloc() has already reserved space in. Returns 0, or BC250_EINVAL
 * with nothing written: a gpu_addr that is not dword aligned (which upstream BUG_ON()s), a
 * length_dw of 0 or beyond the packet's 20-bit field, a vmid of 16 or more, or a ring that is not
 * a gfx ring. */
int bc250_gfx_emit_ib(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid);

/* alloc + emit_ib + emit_fence + commit: the one call the miniport makes for a submission, the
 * shape of bc250_gfx_signal_fence(). The doorbell is rung on return and nothing is waited for.
 * `flags` is the fence's: AMDGPU_FENCE_FLAG_INT for an end-of-pipe interrupt behind the IB. */
int bc250_gfx_submit_ib(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid,
			u64 fence_addr, u64 seq, unsigned int flags);

/* Multi-IB submission descriptor (matches BC250_UMD_SUBMIT_MAX_IBS = 16).
 * Even with 16 IBs plus a VM flush and fence, a GFX frame is <= 112 dwords and a compute frame
 * is <= 101 dwords - both fit inside one 256-dword aligned ring slot. */
#define BC250_GFX_MAX_SUBMIT_IBS	16u

struct bc250_gfx_ib {
	u64 gpu_addr;
	u32 length_dw;
};

/* Optional per-job GFX ring frame flags (Linux gfx_v10_0_ring_emit_cntxcntl /
 * gfx_v10_0_ring_emit_vm_flush). Legacy wrappers pass both flags for full backward compatibility. */
#define BC250_GFX_JOB_PFP_SYNC    (1u << 0)
#define BC250_GFX_JOB_CTX_SWITCH  (1u << 1)
#define BC250_GFX_JOB_FLAGS_ALL   (BC250_GFX_JOB_PFP_SYNC | BC250_GFX_JOB_CTX_SWITCH)
/* PACKET3_CONTEXT_CONTROL dw1 payloads (gfx_v10_0_ring_emit_cntxcntl): full reload on context switch,
 * load_enable-only on consecutive same-context/VMID/root submissions. */
#define BC250_JOB_CONTEXT_CONTROL      0x81018003u
#define BC250_JOB_CONTEXT_CONTROL_SAME 0x80000000u

/* A real job, not the ring test. amdgpu_ib_schedule's order for a gfx job whose
 * ib_flags do not ask for a memory sync: optional PFP_SYNC_ME (when vm != NULL or
 * BC250_GFX_JOB_PFP_SYNC is set), CONTEXT_CONTROL (full reload on BC250_GFX_JOB_CTX_SWITCH,
 * 0x80000000 load_enable-only on consecutive same-context jobs), FRAME_CONTROL start (non-TMZ),
 * the IB(s), FRAME_CONTROL end, the same RELEASE_MEM fence, SWITCH_BUFFER. VMID 0 stays on submit_ib. */
int bc250_gfx_submit_job(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid,
			 u64 fence_addr, u64 seq, unsigned int flags);
int bc250_gfx_submit_job_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
			       u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq, unsigned int flags);
int bc250_gfx_prepare_job_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq, unsigned int flags,
				u64 *wptr_out);
int bc250_gfx_submit_job_multi_ex(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				  u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				  unsigned int flags, unsigned int job_flags);
int bc250_gfx_prepare_job_multi_ex(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				   u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				   unsigned int flags, unsigned int job_flags, u64 *wptr_out);

/* ---------------------------------------------------------------------------------------------
 * The VM flush on the ring
 *
 * bc250_gfx_submit_job() above expects the caller to have pointed the VMID at the page-directory
 * root and invalidated it by MMIO before the call (bc250_gmc_set_vmid_pd()). The two calls here do
 * the same two steps in the command stream, where the CP runs them in ring order behind the
 * previous job, which is what gmc_v10_0_emit_flush_gpu_tlb() and gfx_v10_0_ring_emit_vm_flush() do
 * upstream.
 *
 * `eng` is the invalidation engine. It must be the gfx ring's own (BC250_INV_ENG_GFX_RING,
 * bc250_gmc.h): the engine owns the request and the acknowledge, so an engine shared with the CPU
 * path would wait on an acknowledge the CPU path produced.
 * ------------------------------------------------------------------------------------------- */

/* How many dwords bc250_gfx_emit_vm_flush() writes: two WRITE_DATA for the root pair, and the
 * three packets of the invalidate request and its acknowledge wait. */
#define BC250_GFX_VM_FLUSH_DWORDS	(5u + 5u + 5u + 7u + 7u)

/* Emit into a gfx ring amdgpu_ring_alloc() has already reserved space in. root_phys is the page
 * directory's physical address without AMDGPU_PTE_VALID, exactly as bc250_gmc_set_vmid_pd() takes
 * it. Returns 0, or BC250_EINVAL with nothing written: a ring that is not a gfx ring, vmid 0 or 16
 * and over, a root_phys that is not page aligned, an engine of 18 or over, a hub whose init() has
 * not run, or a register offset outside the packet's 18-bit field. */
int bc250_gfx_emit_vm_flush(struct amdgpu_ring *ring, u32 vmid, u64 root_phys, u32 eng);

/* bc250_gfx_submit_job() with the flush above in front of the frame. The frame itself, from
 * PFP_SYNC_ME to SWITCH_BUFFER, is the same dwords as bc250_gfx_submit_job() writes. */
int bc250_gfx_submit_job_vm(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid,
			    u64 fence_addr, u64 seq, unsigned int flags, u64 root_phys, u32 eng);
int bc250_gfx_submit_job_vm_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				  u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				  unsigned int flags, u64 root_phys, u32 eng);
int bc250_gfx_prepare_job_vm_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				   u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				   unsigned int flags, u64 root_phys, u32 eng, u64 *wptr_out);
int bc250_gfx_submit_job_vm_multi_ex(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				     u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				     unsigned int flags, u64 root_phys, u32 eng,
				     unsigned int job_flags);
int bc250_gfx_prepare_job_vm_multi_ex(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				      u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				      unsigned int flags, u64 root_phys, u32 eng,
				      unsigned int job_flags, u64 *wptr_out);

/* ---------------------------------------------------------------------------------------------
 * A job on a compute (MEC) ring, at a VMID with page tables of its own (WDDM node 2)
 *
 * The same flush as above, with the compute form of WRITE_DATA (no PFP: engine select 0), and the
 * compute form of the IB packet. `eng` must be the compute rings' own engine
 * (BC250_INV_ENG_COMPUTE_RING, bc250_gmc.h).
 * ------------------------------------------------------------------------------------------- */

/* The dwords of bc250_gfx_emit_ib_compute(): the header, the two address halves, the control. */
#define BC250_GFX_COMPUTE_IB_DWORDS	4u

/* bc250_gfx_emit_vm_flush() for a compute ring; refuses every ring that is not a compute ring. */
int bc250_gfx_emit_vm_flush_compute(struct amdgpu_ring *ring, u32 vmid, u64 root_phys, u32 eng);

/* gfx_v10_0_ring_emit_ib_compute(): control = INDIRECT_BUFFER_VALID | length | vmid << 24. The
 * refusals of bc250_gfx_emit_ib(), with "not a compute ring" in place of "not a gfx ring". */
int bc250_gfx_emit_ib_compute(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid);

/* alloc + [flush] + IB(s) + fence + commit on a compute ring. `flush` 0 leaves the VMID's root and
 * TLB as they are (root_phys and eng are then not read). VMID 0 is refused. */
int bc250_gfx_submit_job_compute(struct amdgpu_ring *ring, u64 gpu_addr, u32 length_dw, u32 vmid,
				 u64 fence_addr, u64 seq, unsigned int flags, int flush,
				 u64 root_phys, u32 eng);
int bc250_gfx_submit_job_compute_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
				       u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
				       unsigned int flags, int flush, u64 root_phys, u32 eng);
int bc250_gfx_prepare_job_compute_multi(struct amdgpu_ring *ring, const struct bc250_gfx_ib *ibs,
					u32 num_ibs, u32 vmid, u64 fence_addr, u64 seq,
					unsigned int flags, int flush, u64 root_phys, u32 eng,
					u64 *wptr_out);

/* The first SET_SH_REG of COMPUTE_PGM_LO in a PM4 dword stream. *hi_written is 0 when the
 * packet stored only LO, which leaves COMPUTE_PGM_HI at whatever the preamble wrote.
 * *byte_addr is (hi << 40) | (lo << 8) when HI was in the packet, otherwise just lo << 8.
 * Returns 1 when the register was found. */
int bc250_pm4_shader_addr(const u32 *dw, u32 ndw, u64 *byte_addr, u32 *lo, u32 *hi,
			  u32 *hi_written);

/* One GTT page to build an indirect buffer in, and the ring test as an indirect buffer: the first
 * submission of stage C, whose result is already known from the same hardware by another route.
 * bc250_gfx_ib_ring_test_build() seeds SCRATCH_REG0 with 0xCAFEDEAD and writes the three dwords;
 * bc250_gfx_ib_ring_test_result() returns 0 once the register holds 0xDEADBEEF, BC250_ETIME while
 * it does not. Both read or write one register, so both belong to the caller's sequence. */
int  bc250_gfx_ib_page_alloc(struct amdgpu_device *adev);
void bc250_gfx_ib_page_free(struct amdgpu_device *adev);
u64  bc250_gfx_ib_addr(const struct amdgpu_device *adev);
int  bc250_gfx_ib_ring_test_build(struct amdgpu_device *adev, u32 *length_dw);
int  bc250_gfx_ib_ring_test_result(struct amdgpu_device *adev);

/* GC10.1 safe-mode scope when GFX clock gating requires it.
 * Zero/unrelated cg_flags succeed without a request; failed entry may set requested.
 * Caller serializes, pairs exit even on failure, and checks backend faults. */
int bc250_gfx_rlc_safe_enter(struct amdgpu_device *adev, bool *requested);
void bc250_gfx_rlc_safe_exit(struct amdgpu_device *adev, bool requested);

/* M15.12 stage 1: kill every wave on one VMID (amdgpu gfx_v10_0_ring_soft_recovery). Best-effort;
 * the caller judges success only by the job's fence retiring afterwards. See the implementation's
 * PROVENANCE note. */
void bc250_gfx_soft_recover_vmid(struct amdgpu_device *adev, u32 vmid);

/* BD-188 D-2: read or write the power-loss witness register. The id values are BC250_POWER_WITNESS_* of the KMD's
 * driver/kmd/power_loss.h (the KMD checks them at compile time). 0, or BC250_EINVAL for an unknown id. */
#define BC250_GFX_POWER_WITNESS_SCRATCH_REG1 1u
int bc250_gfx_power_witness(struct amdgpu_device *adev, unsigned id, bool write, u32 *value);

/* Stage 2 of the hang recovery: one queue taken off its HQD by the KIQ and mapped again
 * (gfx_v10_0_reset_kcq / gfx_v10_0_reset_kgq, docs/design/queue-reset.md). The caller holds the
 * lock that serializes KIQ submissions and queue selects (GartLock in the KMD). 0 only when every
 * step passed, the last one a ring test of the queue itself. On a failure, res->step names the step
 * that failed and no later step ran. */
enum bc250_qreset_step {
	BC250_QRESET_STEP_NONE = 0,
	BC250_QRESET_STEP_ARGS,
	BC250_QRESET_STEP_UNMAP,	/* compute: UNMAP_QUEUES RESET_QUEUES + KIQ ring test */
	BC250_QRESET_STEP_HQD,		/* compute/gfx step 3: RLC safe mode, HQD poll, direct-MMIO or GFX soft-reset fallback */
	BC250_QRESET_STEP_VMID_RESET,	/* gfx step 2: KIQ WRITE_DATA CP_VMID_RESET + KIQ ring test */
	BC250_QRESET_STEP_MQD,
	BC250_QRESET_STEP_MAP,		/* MAP_QUEUES + KIQ ring test */
	BC250_QRESET_STEP_RING_TEST,	/* ring test on the reset queue */
	BC250_QRESET_STEP_DONE,
	BC250_QRESET_STEP_KIQ_DEAD = 11,/* gfx step 3 soft-reset fallback left KIQ unresponsive */
};

/* The compute HQD registers of one queue, read under its select (compute only). Lab Q2 of
 * 2026-11-04 read CP_HQD_ACTIVE 1 with rptr 0 and wptr 0 on a ring at sequence 12038, and the HQD
 * stayed active for 100 ms after an unmap that the KIQ answered: three registers cannot tell a CP
 * that waits inside an indirect buffer from a select of another HQD. PQ_BASE against the ring's
 * address says which HQD it is; the IB registers say where the CP is; DEQUEUE_REQUEST and
 * DEQUEUE_STATUS say what happened to the request of the unmap. */
struct bc250_hqd_witness {
	u32 active, vmid, persistent_state, pq_base, pq_base_hi, pq_control, pq_rptr, pq_wptr_lo,
	    pq_wptr_hi, doorbell_control, ib_base, ib_base_hi, ib_rptr, ib_control, dequeue_request,
	    dequeue_status;
};

/* GFX-only soft reset witnesses captured before and after the Phase 3 fallback (gfx only). */
struct bc250_gfx_sreset_witness {
	u32 grbm_status;
	u32 grbm_status2;
	u32 cp_stat;
	u32 cp_cpc_status;
	u32 cp_me_cntl;
	u32 cp_vmid_reset;
	u32 hqd_active;
	u32 hqd_dequeue_request;
	u32 hqd_status0;
};

/* What the direct-MMIO fallback did (compute 5.3 DEQUEUE_REQUEST or gfx CP_VMID_RESET): not run
 * (KIQ alone made the HQD inactive), ran and the HQD went inactive, ran and the HQD stayed active. */
#define BC250_QRESET_FALLBACK_NONE	0u
#define BC250_QRESET_FALLBACK_IDLE	1u
#define BC250_QRESET_FALLBACK_ACTIVE	2u

/* What the Phase 3 GFX-only soft reset fallback did when Step 3 CP_VMID_RESET timed out. */
#define BC250_QRESET_SRESET_NONE	0u	/* not needed (CP_VMID_RESET succeeded) */
#define BC250_QRESET_SRESET_SKIPPED	1u	/* preconditions unmet (non-GC10, 3D idle, or CPC/KIQ busy) */
#define BC250_QRESET_SRESET_IDLE	2u	/* soft reset cleared HQD and CP_VMID_RESET, KIQ stayed alive */
#define BC250_QRESET_SRESET_ACTIVE	3u	/* soft reset ran, KIQ stayed alive, HQD/CP_VMID_RESET still stuck */
#define BC250_QRESET_SRESET_KIQ_DEAD	4u	/* soft reset ran and KIQ ring test failed afterwards */

struct bc250_qreset_result {
	u32 step;		/* enum bc250_qreset_step */
	int error;
	u32 hqd_active_before;	/* CP_HQD_ACTIVE or CP_GFX_HQD_ACTIVE, under the queue select */
	u32 rptr_before;
	u32 wptr_before;
	u32 vmid_reset_before;	/* gfx only: CP_VMID_RESET before step 2 */
	u32 hqd_active_after;	/* gfx only: CP_GFX_HQD_ACTIVE after the last poll */
	u32 vmid_reset_after;	/* gfx only: CP_VMID_RESET after the last poll */
	u32 hqd_poll_us;	/* first CPU poll (compute unmap or gfx KIQ CP_VMID_RESET write) */
	u32 fallback;		/* BC250_QRESET_FALLBACK_* (compute and gfx) */
	u32 fallback_poll_us;
	u32 soft_reset;		/* BC250_QRESET_SRESET_* (gfx only) */
	u32 soft_reset_mask;	/* GRBM_SOFT_RESET bits actually pulsed (gfx only) */
	u32 soft_reset_poll_us;	/* total CPU poll us after GFX-only soft reset (gfx only) */
	struct bc250_hqd_witness before;	/* compute only: step 1 */
	struct bc250_hqd_witness after;	/* compute only: after the poll of step 3, before the fallback */
	struct bc250_gfx_sreset_witness sreset_before;	/* gfx only: before Phase 3 soft reset */
	struct bc250_gfx_sreset_witness sreset_after;	/* gfx only: after Phase 3 soft reset */
};

/* The KIQ submission of reset_kgq: WRITE_DATA CP_VMID_RESET (5 dwords, WR_ONE_ADDR, no
 * WR_CONFIRM). Deactivation and CP_VMID_RESET completion are polled by the CPU under RLC safe mode
 * and queue select so that a stuck GFX HQD cannot wedge the KIQ behind a blocking WAIT_REG_MEM. */
#define BC250_KGQ_RESET_DWORDS	5u

u32 bc250_gfx_vmid_reset_value(const struct amdgpu_ring *ring, u32 vmid);
int bc250_gfx_soft_reset_gfx_only(struct amdgpu_ring *ring, struct bc250_qreset_result *res);
int bc250_gfx_reset_kcq(struct amdgpu_ring *ring, struct bc250_qreset_result *res);
int bc250_gfx_reset_kgq(struct amdgpu_ring *ring, u32 vmid, struct bc250_qreset_result *res);

#endif /* BC250_GFX_H */