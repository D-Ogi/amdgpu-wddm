/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
/* Clean-room DRM/TTM/scheduler type declarations for the isolated Phoenix MIT library (ADR 0022). */
typedef size_t __kernel_size_t;
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>
#include <drm/amdgpu_drm.h>
struct drm_driver; struct drm_minor { struct device *kdev; int index; }; struct drm_file { struct drm_minor *minor; void *driver_priv; u64 client_id; }; struct drm_ioctl_desc; struct drm_mode_fb_cmd2;
struct drm_vblank_crtc; struct drm_mode_config { struct mutex mutex; struct list_head connector_list, crtc_list; int num_crtc, num_connector; void *funcs; bool poll_enabled; }; struct drm_device { struct device *dev; struct drm_driver *driver; void *dev_private; struct drm_minor *primary, *render; bool registered; int unplugged; struct drm_mode_config mode_config; u32 driver_features; struct drm_vblank_crtc *vblank; spinlock_t event_lock; char *unique; atomic_t open_count; struct mutex struct_mutex, filelist_mutex; struct list_head filelist; void *anon_inode; void *debugfs_root; };
struct drm_printer { void (*printfn)(struct drm_printer *, void *); void *arg; const char *prefix; }; void drm_printf(struct drm_printer *, const char *, ...); void drm_puts(struct drm_printer *, const char *);
int drm_dev_enter(struct drm_device *, int *); void drm_dev_exit(int); bool drm_dev_is_unplugged(struct drm_device *);
#define DRM_ERROR(f, ...) printk_(f, ##__VA_ARGS__)
#define DRM_WARN DRM_ERROR
#define DRM_INFO DRM_ERROR
#define DRM_NOTE DRM_ERROR
#define DRM_DEBUG DRM_ERROR
#define DRM_DEBUG_DRIVER DRM_ERROR
#define DRM_DEBUG_KMS DRM_ERROR
#define DRM_DEBUG_ATOMIC DRM_ERROR
#define DRM_DEBUG_DP DRM_ERROR
#define DRM_DEBUG_VBL DRM_ERROR
#define DRM_INFO_ONCE DRM_ERROR
#define DRM_WARN_ONCE DRM_ERROR
#define DRM_ERROR_RATELIMITED DRM_ERROR
#define DRM_DEBUG_KMS_RATELIMITED DRM_ERROR
#define DRM_DEV_ERROR(d, f, ...) dev_err(d, f, ##__VA_ARGS__)
#define DRM_DEV_INFO(d, f, ...)  dev_info(d, f, ##__VA_ARGS__)
#define DRM_DEV_DEBUG(d, f, ...) dev_dbg(d, f, ##__VA_ARGS__)
#define drm_err(d, f, ...) dev_err((d)->dev, f, ##__VA_ARGS__)
#define drm_warn(d, f, ...) dev_warn((d)->dev, f, ##__VA_ARGS__)
#define drm_info(d, f, ...) dev_info((d)->dev, f, ##__VA_ARGS__)
#define drm_dbg(d, f, ...) dev_dbg((d)->dev, f, ##__VA_ARGS__)
#define drm_notice(d, f, ...) dev_info((d)->dev, f, ##__VA_ARGS__)
#define drm_dbg_driver drm_dbg
#define drm_dbg_kms drm_dbg
#define drm_dbg_dp drm_dbg
#define drm_dbg_atomic drm_dbg
#define drm_dbg_core drm_dbg
#define drm_dbg_vbl drm_dbg
#define drm_dbg_state drm_dbg
#define drm_err_ratelimited drm_err
#define drm_dbg_ratelimited drm_dbg
#define drm_info_once drm_info
#define drm_warn_once drm_warn
#define drm_err_once drm_err
#define drm_WARN_ON(d, c) (!!(c))
#define drm_WARN_ON_ONCE(d, c) (!!(c))
#define drm_WARN(d, c, ...) (!!(c))
#define drm_WARN_ONCE(d, c, ...) (!!(c))
struct drm_mm_node { u64 start, size; void *w[8]; }; struct drm_mm { void *w[16]; }; struct drm_vma_offset_node { void *w[8]; }; struct drm_vma_offset_manager; struct drm_gem_object_funcs; struct drm_gem_object { struct kref refcount; unsigned handle_count; struct drm_device *dev; size_t size; struct dma_buf *dma_buf; struct dma_buf_attachment *import_attach; struct dma_resv *resv, _resv; const struct drm_gem_object_funcs *funcs; struct drm_vma_offset_node vma_node; }; struct drm_exec { void *w[8]; }; struct drm_gpuvm { int x; }; struct drm_syncobj; struct drm_suballoc_manager { void *w[8]; }; struct drm_suballoc { struct drm_suballoc_manager *manager; size_t soffset, eoffset; struct dma_fence *fence; }; struct drm_buddy { void *w[8]; }; struct gpu_buddy { void *w[8]; }; struct drm_buddy_block; struct gpu_buddy_block; struct drm_client_dev { int x; }; struct drm_exec_object;
struct ttm_place { unsigned fpfn, lpfn; u32 mem_type, flags; }; struct ttm_placement { unsigned num_placement; const struct ttm_place *placement; }; struct ttm_bus_placement { void *addr; u64 offset; bool is_iomem; int caching; }; struct ttm_resource { unsigned long start; size_t size; u32 mem_type, placement; struct ttm_bus_placement bus; struct ttm_buffer_object *bo; struct list_head lru; }; struct ttm_resource_manager { bool use_type, use_tt; u64 size, usage; void *func; struct dma_fence *move; void *bdev; struct mutex eviction_lock; struct list_head lru[4]; }; struct ttm_bo_kmap_obj { void *virtual; struct page *page; int bo_kmap_type; void *bo; }; struct ttm_tt { struct page **pages; u32 page_flags, num_pages; struct sg_table *sg; dma_addr_t *dma_address; int caching; }; struct ttm_device { void *funcs; struct list_head device_list; void *wq; void *dev_mapping; }; struct ttm_buffer_object { struct drm_gem_object base; struct ttm_device *bdev; int type; u32 page_alignment; struct kref kref; struct ttm_resource *resource; struct ttm_tt *ttm; bool deleted; unsigned pin_count; struct sg_table *sg; void *bulk_move; }; struct ttm_lru_bulk_move { void *w[32]; }; struct ttm_operation_ctx { bool interruptible, no_wait_gpu, gfp_retry_mayfail, allow_res_evict; struct dma_resv *resv; u64 bytes_moved; }; struct ttm_pool { int x; }; struct ttm_validate_buffer { int x; }; enum ttm_bo_type { ttm_bo_type_device, ttm_bo_type_kernel, ttm_bo_type_sg }; enum ttm_caching { ttm_uncached, ttm_write_combined, ttm_cached }; struct ttm_resource_cursor; struct ttm_resource_manager_func;
#define TTM_PL_SYSTEM 0
#define TTM_PL_TT 1
#define TTM_PL_VRAM 2
#define TTM_PL_PRIV 3
#define TTM_NUM_MEM_TYPES 9
#define TTM_MAX_BO_PRIORITY 4
#define TTM_TT_FLAG_USERPTR 1
void *ttm_kmap_obj_virtual(struct ttm_bo_kmap_obj *, bool *); int ttm_bo_reserve(struct ttm_buffer_object *, bool, bool, struct ww_acquire_ctx *); void ttm_bo_unreserve(struct ttm_buffer_object *); int ttm_bo_reserve_slowpath(struct ttm_buffer_object *, bool, struct ww_acquire_ctx *);
enum drm_sched_priority { DRM_SCHED_PRIORITY_KERNEL, DRM_SCHED_PRIORITY_HIGH, DRM_SCHED_PRIORITY_NORMAL, DRM_SCHED_PRIORITY_LOW, DRM_SCHED_PRIORITY_COUNT }; struct drm_sched_backend_ops; struct drm_gpu_scheduler; struct drm_sched_rq { struct drm_gpu_scheduler *sched; void *w[4]; }; struct drm_gpu_scheduler { const void *ops; const char *name; long timeout; bool ready; struct workqueue_struct *submit_wq, *timeout_wq; void *w[16]; struct list_head pending_list; spinlock_t job_list_lock; struct device *dev; atomic_t *score; u32 num_rqs; struct delayed_work work_tdr; }; struct drm_sched_entity { void *w[16]; struct dma_fence *last_scheduled; int priority; spinlock_t lock; atomic_t *guilty; struct drm_sched_rq *rq; }; struct drm_sched_fence { struct dma_fence scheduled, finished; struct dma_fence *parent; struct drm_gpu_scheduler *sched; void *owner; }; struct drm_sched_job { struct drm_sched_fence *s_fence; struct drm_gpu_scheduler *sched; u64 id; atomic_t karma; struct drm_sched_entity *entity; struct dma_fence_cb cb; struct work_struct work; struct list_head list; void *w[4]; }; enum drm_gpu_sched_stat { DRM_GPU_SCHED_STAT_NONE, DRM_GPU_SCHED_STAT_RESET, DRM_GPU_SCHED_STAT_ENODEV, DRM_GPU_SCHED_STAT_NO_HANG };
bool drm_sched_wqueue_ready(struct drm_gpu_scheduler *); void drm_sched_wqueue_stop(struct drm_gpu_scheduler *); void drm_sched_wqueue_start(struct drm_gpu_scheduler *);
/* KMS objects that amdgpu_mode.h holds by value */
struct drm_modeset_lock { struct ww_mutex mutex; }; struct drm_modeset_acquire_ctx { void *w[16]; }; struct drm_property; struct drm_property_blob; struct drm_display_mode { int clock; u16 hdisplay, hsync_start, hsync_end, htotal, hskew, vdisplay, vsync_start, vsync_end, vtotal, vscan; u32 flags; int crtc_clock; u16 crtc_hdisplay, crtc_vdisplay, crtc_htotal, crtc_vtotal, crtc_vblank_start, crtc_vblank_end; u8 type; char name[32]; u16 width_mm, height_mm; struct list_head head; int picture_aspect_ratio; }; struct drm_framebuffer { struct drm_device *dev; const struct drm_format_info *format; u32 pitches[4], offsets[4]; u64 modifier; unsigned width, height; struct drm_gem_object *obj[4]; int flags; }; struct drm_format_info { u32 format; u8 num_planes, cpp[4]; bool is_yuv; }; struct drm_crtc_state; struct drm_plane_state; struct drm_connector_state; struct drm_atomic_state { struct drm_device *dev; void *w[8]; bool allow_modeset, legacy_cursor_update, async_update; }; struct drm_private_state { void *w[2]; }; struct drm_private_obj { void *w[8]; };
struct drm_crtc { struct drm_device *dev; struct list_head head; struct drm_modeset_lock mutex; bool enabled; struct drm_plane *primary, *cursor; unsigned index; struct drm_crtc_state *state; struct drm_display_mode mode, hwmode; int x, y; char *name; }; struct drm_plane { struct drm_device *dev; struct drm_plane_state *state; int type; struct drm_modeset_lock mutex; }; struct drm_encoder { struct drm_device *dev; struct list_head head; u32 encoder_type, possible_crtcs, possible_clones; struct drm_crtc *crtc; void *helper_private; }; struct drm_bridge; struct drm_hdr_metadata; struct drm_display_info { unsigned width_mm, height_mm, bpc; u32 color_formats; bool is_hdmi, has_audio; int max_tmds_clock; void *w[16]; }; struct drm_connector { struct drm_device *dev; struct device *kdev; struct list_head head; int connector_type, connector_type_id, status; u8 polled; struct drm_connector_state *state; struct drm_display_info display_info; struct drm_encoder *encoder; char *name; void *edid_blob_ptr; struct i2c_adapter *ddc; int force; u8 eld[128]; struct { int base_x; } base; struct list_head modes, probed_modes; }; struct drm_dp_aux { const char *name; struct i2c_adapter ddc; struct device *dev; struct mutex hw_mutex; void *w[8]; }; struct drm_dp_mst_topology_mgr { void *w[64]; bool mst_state; struct drm_device *dev; struct mutex lock; int max_dpcd_transaction_bytes; void *mst_primary; }; struct drm_dp_mst_port; struct drm_dp_mst_atomic_payload; struct drm_dp_mst_topology_state; struct drm_dp_mst_branch; struct drm_writeback_connector { struct drm_connector base; struct drm_encoder encoder; }; struct drm_writeback_job; struct drm_audio_component; struct drm_audio_component_ops; struct drm_color_lut; struct drm_color_ctm; struct drm_edid; struct drm_pending_vblank_event; struct drm_flip_work { int x; }; struct drm_plane_size_hint; struct drm_self_refresh; struct hdcp_port_data; struct drm_i2c_encoder_driver; struct drm_dp_vcpi; struct drm_vblank_work { int x[8]; }; struct drm_colorop { int x[32]; }; struct drm_colorop_state; struct drm_modeset_acquire; struct drm_rect { int x1, y1, x2, y2; };
struct drm_plane_funcs; struct drm_crtc_funcs; struct drm_mode_config_funcs { void *w[8]; }; struct drm_client; enum drm_connector_status { connector_status_connected = 1, connector_status_disconnected = 2, connector_status_unknown = 3 }; enum drm_mode_status { MODE_OK }; enum drm_plane_type { DRM_PLANE_TYPE_OVERLAY, DRM_PLANE_TYPE_PRIMARY, DRM_PLANE_TYPE_CURSOR }; enum drm_scaling_filter { DRM_SCALING_FILTER_DEFAULT }; enum drm_connector_force { DRM_FORCE_UNSPECIFIED };  struct drm_scanout_buffer;
struct drm_mode_object { u32 id, type; void *properties; struct kref refcount; }; enum drm_minor_type { DRM_MINOR_PRIMARY, DRM_MINOR_CONTROL, DRM_MINOR_RENDER };
struct dma_fence; struct drm_gem_dma_object; struct drm_panel; enum drm_panel_orientation { DRM_MODE_PANEL_ORIENTATION_UNKNOWN = -1 };
/* second pass: what the amdgpu headers still name */
typedef struct { u32 full; } fixed20_12;
#define dfixed_const(A) (u32)(((A) << 12))
#define dfixed_trunc(A) ((A).full >> 12)
#define DP_RECEIVER_CAP_SIZE 0xf
#define DP_MAX_DOWNSTREAM_PORTS 0x10
#define DP_DSC_RECEIVER_CAP_SIZE 0x10
#define DP_PSR_ERROR_STATUS 0x2006
#define GPU_BUDDY_CLEARED (1ull << 9)
#define GPU_BUDDY_CLEAR_ALLOCATION (1ull << 5)
#define DRM_BUDDY_CLEARED GPU_BUDDY_CLEARED
#define TTM_NUM_MOVE_FENCES 8
struct hmm_range { u64 notifier_seq, start, end; unsigned long *hmm_pfns; void *w[4]; };
struct task_barrier { unsigned n; atomic_t count; struct semaphore enter, exit; };
struct drm_wedge_task_info { pid_t pid; char comm[16]; };
struct drm_memory_stats { u64 shared, private, resident, purgeable, active; };
struct drm_plane_state { struct drm_plane *plane; struct drm_crtc *crtc; struct drm_framebuffer *fb; int crtc_x, crtc_y; u32 crtc_w, crtc_h, src_x, src_y, src_w, src_h; u16 alpha, pixel_blend_mode; unsigned rotation, zpos, normalized_zpos; int color_encoding, color_range; struct drm_rect src, dst; bool visible; void *w[8]; };
struct drm_crtc_state { struct drm_crtc *crtc; bool enable, active, planes_changed, mode_changed, active_changed, connectors_changed, zpos_changed, color_mgmt_changed; u32 plane_mask, connector_mask, encoder_mask; struct drm_display_mode adjusted_mode, mode; void *w[16]; };
struct drm_connector_state { struct drm_connector *connector; struct drm_crtc *crtc; struct drm_encoder *best_encoder; int link_status; void *w[16]; };
#define X86_FEATURE_HYPERVISOR 31
#define boot_cpu_has(x) 0
struct dmi_header { u8 type, length; u16 handle; };
enum dmi_field { DMI_BIOS_VERSION = 1 };
const char *dmi_get_system_info(int field);
struct dev_pagemap { void *w[8]; };
struct debugfs_blob_wrapper { void *data; unsigned long size; };
typedef int suspend_state_t;
struct drm_ioctl_desc { unsigned cmd, flags; void *func; const char *name; };
struct gpu_buddy_block { u64 header; void *private; struct list_head link; }; struct drm_buddy_block { u64 header; void *private; struct list_head link; };
u64 gpu_buddy_block_offset(struct gpu_buddy_block *); u64 gpu_buddy_block_size(struct gpu_buddy *, struct gpu_buddy_block *); unsigned gpu_buddy_block_order(struct gpu_buddy_block *); bool gpu_buddy_block_is_clear(struct gpu_buddy_block *);
#define PCI_COMMAND 4
#define PCI_COMMAND_MASTER 4
#define PCI_COMMAND_MEMORY 2
#define DEFINE_FREE(n, t, f)
struct ttm_range_mgr_node { struct ttm_resource base; struct drm_mm_node mm_nodes[1]; };
#define to_ttm_range_mgr_node(r) container_of(r, struct ttm_range_mgr_node, base)
unsigned memalloc_noreclaim_save(void); void memalloc_noreclaim_restore(unsigned); unsigned memalloc_nofs_save(void); void memalloc_nofs_restore(unsigned);
unsigned drm_suballoc_soffset(struct drm_suballoc *); unsigned drm_suballoc_eoffset(struct drm_suballoc *); unsigned long bitmap_read(const unsigned long *, unsigned long, unsigned long); void bitmap_write(unsigned long *, unsigned long, unsigned long, unsigned long);
#define PCI_POSSIBLE_ERROR(v) ((v) == (typeof(v))~0)
struct dma_fence *dma_fence_get_rcu_safe(struct dma_fence **); spinlock_t *dma_fence_spinlock(struct dma_fence *); u64 drm_vma_node_offset_addr(struct drm_vma_offset_node *); int rwsem_is_contended(struct rw_semaphore *); bool bitmap_intersects(const unsigned long *, const unsigned long *, unsigned);
#define print_hex_dump_debug(...) ((void)0)
int dma_set_mask_and_coherent(struct device *, u64); void orderly_poweroff(bool); int pci_is_enabled(struct pci_dev *); int printk_ratelimit(void); bool drm_need_swiotlb(int);
#define DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))
#define DIV_ROUND_DOWN_ULL(n, d) ((u64)(n) / (d))
#define typecheck(t, x) 1
#define DUMP_PREFIX_NONE 0
#define DUMP_PREFIX_OFFSET 2
#define MILLIDEGREE_PER_DEGREE 1000
#define HZ_PER_MHZ 1000000UL
#define HZ_PER_KHZ 1000UL
struct freq_band_range { u64 start, end; };
#define KFD_MMIO_REMAP_HDP_MEM_FLUSH_CNTL 0
#define KFD_MMIO_REMAP_HDP_REG_FLUSH_CNTL 4
#define TP_PROTO(...) __VA_ARGS__
#define TP_ARGS(...) __VA_ARGS__
#define DECLARE_EVENT_CLASS(...)
#define DEFINE_EVENT(...)
#include <drm/amd_asic_type.h>
#define MILLIWATT_PER_WATT 1000
#define SZ_4 4
#define SZ_8 8
void drm_sched_fault(struct drm_gpu_scheduler *); bool pm_resume_via_firmware(void); void *i2c_get_adapdata(const struct i2c_adapter *); void i2c_set_adapdata(struct i2c_adapter *, void *);
#define I2C_M_RD 1
#define I2C_M_STOP 0x8000
#define PCI_CLASS_SERIAL_USB_XHCI 0x0c0330
#define DL_FLAG_STATELESS 1
#define DL_FLAG_PM_RUNTIME 4
struct device_link; struct device_link *device_link_add(struct device *, struct device *, u32); void device_link_del(struct device_link *); struct pci_dev *pci_get_class(unsigned, struct pci_dev *);
bool dev_is_removable(struct device *); void atomic_set_release(atomic_t *, int); int atomic_read_acquire(const atomic_t *); bool pci_is_pcie(struct pci_dev *); const char *pci_name(const struct pci_dev *); int topology_num_cores_per_package(void); int devm_i2c_add_adapter(struct device *, struct i2c_adapter *);
#define PCI_EXP_LNKCTL 16
#define PCI_EXP_LNKCTL_HAWD 0x200
#define PCI_EXP_DEVSTA 10
#define PCI_EXP_DEVSTA_TRPND 0x20
#define PCI_EXP_LNKCTL2 48
#define PCI_EXP_LNKCTL2_ENTER_COMP 0x10
#define PCI_EXP_LNKCTL2_TX_MARGIN 0x380
#define PCI_EXP_LNKCTL2_TLS 0xf
#define PCI_EXP_LNKCTL2_TLS_2_5GT 1
#define PCI_EXP_LNKCTL2_TLS_5_0GT 2
#define PCI_EXP_LNKCTL2_TLS_8_0GT 3
#define I2C_FUNC_I2C 1
#define I2C_FUNC_SMBUS_EMUL 2
#define I2C_AQ_COMB 1
#define I2C_AQ_COMB_SAME_ADDR 2
#define I2C_AQ_NO_ZERO_LEN 4
struct i2c_algorithm { int (*master_xfer)(struct i2c_adapter *, struct i2c_msg *, int); int (*xfer)(struct i2c_adapter *, struct i2c_msg *, int); u32 (*functionality)(struct i2c_adapter *); }; struct i2c_adapter_quirks { u64 flags; int max_num_msgs; u16 max_write_len, max_read_len, max_comb_1st_msg_len, max_comb_2nd_msg_len; };
int pcie_capability_read_dword(struct pci_dev *, int, u32 *);
#define PCI_EXP_LNKCAP 12
#define PCI_EXP_LNKCAP_CLKPM 0x40000
/* ---- third pass: the helper files of amdgpu above the cut (amdgpu_gfx.c, _ring, _ucode, _ih, _gmc, _sdma, _mes, _psp, atom.c) ---- */
void *dev_get_drvdata(const struct device *); void dev_set_drvdata(struct device *, void *); void *pci_get_drvdata(struct pci_dev *);
#define kobj_to_dev(k) container_of(k, struct device, kobj)
int sysfs_create_group(struct kobject *, const struct attribute_group *); void sysfs_remove_group(struct kobject *, const struct attribute_group *); int sysfs_create_file(struct kobject *, const struct attribute *); void sysfs_remove_file(struct kobject *, const struct attribute *); int devm_device_add_group(struct device *, const struct attribute_group *); int sysfs_create_bin_file(struct kobject *, const struct bin_attribute *); void sysfs_remove_bin_file(struct kobject *, const struct bin_attribute *);
#define S_IWUSR 0200
#define S_IWGRP 020
#define S_IWOTH 02
#define S_IRUGO 0444
int strncasecmp(const char *, const char *, size_t); int atomic_fetch_inc(atomic_t *); int drm_sched_entity_init(struct drm_sched_entity *, int, struct drm_gpu_scheduler **, unsigned, atomic_t *); void drm_sched_entity_destroy(struct drm_sched_entity *); bool drm_sched_is_stopped(struct drm_gpu_scheduler *);
struct dma_fence *dma_fence_get_stub(void); bool dma_fence_is_signaled_locked(struct dma_fence *); void dma_fence_init(struct dma_fence *, const struct dma_fence_ops *, spinlock_t *, u64, u64); u64 dma_fence_context_alloc(unsigned); long dma_fence_wait(struct dma_fence *, bool);
#define dma_fence_lock_irqsave(f, x) ((x) = 0)
#define dma_fence_unlock_irqrestore(f, x) ((void)(x))
struct radix_tree_iter { unsigned long index; }; void *radix_tree_delete(struct radix_tree_root *, unsigned long);
#define wait_event_interruptible_timeout(w, c, t) ({ \
    long _rem = (t); \
    while (!(c) && _rem > 0) { msleep(1); _rem--; } \
    ((c) ? (_rem > 0 ? _rem : 1L) : 0L); \
})
#define wait_event_interruptible(w, c) ({ while (!(c)) msleep(1); 0; })
#define wait_event_timeout wait_event_interruptible_timeout
#define wait_event(w, c) wait_event_interruptible(w, c)
int hypervisor_is_type(int); u32 hash_64(u64, unsigned); unsigned long *bitmap_zalloc(unsigned, gfp_t); void bitmap_free(const unsigned long *); void ida_init(struct ida *); void ida_destroy(struct ida *);
#define X86_HYPER_MS_HYPERV 3
#define PCI_VENDOR_ID_APPLE 0x106b
#define PCI_VENDOR_ID_ATI 0x1002
#define PCI_VENDOR_ID_AMD 0x1022
#define NUMA_NO_NODE (-1)
void *dma_alloc_coherent(struct device *, size_t, dma_addr_t *, gfp_t); void dma_free_coherent(struct device *, size_t, void *, dma_addr_t); u64 pci_resource_flags(struct pci_dev *, int);
#define IORESOURCE_UNSET 0x20000000
#define ELOOP 40
#define OPTIMIZER_HIDE_VAR(v) ((void)(v))
u32 get_unaligned_le32(const void *); u16 get_unaligned_le16(const void *); bool drm_can_sleep(void); const char *str_yes_no(bool); const char *str_enabled_disabled(bool); const char *str_on_off(bool);
void trace_amdgpu_device_rreg(u32, u32, u32); void trace_amdgpu_device_wreg(u32, u32, u32);
#define trace_amdgpu_ib_pipe_sync(...) ((void)0)
#define trace_amdgpu_iv(...) ((void)0)
int drm_exec_lock_obj(struct drm_exec *, struct drm_gem_object *); void drm_exec_init(struct drm_exec *, u32, unsigned); void drm_exec_fini(struct drm_exec *);
#define drm_exec_until_all_locked(e) for (;;)
#define drm_exec_retry_on_contention(e) ((void)0)
#define DRM_EXEC_INTERRUPTIBLE_WAIT 1
#define IS_BUILTIN(x) 0
#define IS_MODULE(x) 0
#define TASK_UNINTERRUPTIBLE 2
void usleep_range_state(unsigned long, unsigned long, unsigned);
struct drm_panel; struct cec_adapter;
/* Per-adapter RLC autoload table accessor (used by patches/0001-gfx-v11-0-per-adapter-rlc-autoload-info.patch). */
struct amdgpu_device;
void *nagi_phx_int_rlc_autoload_buf(struct amdgpu_device *adev);
/* Flag bit passed to amdgpu_wb_free() on MES timeout to quarantine the WB slot (patch 0003). */
#define NAGI_PHX_WB_QUARANTINE_FLAG 0x80000000u
#include <drm/display/drm_dp_helper.h>
#include <drm/display/drm_dsc.h>
#define kvmalloc_obj(x, ...) kvzalloc_obj(x)
void *krealloc_array(const void *, size_t, size_t, gfp_t);
static inline void le16_add_cpu(__le16 *p, u16 v) { *p = (u16)(*p + v); }
#include <linux/hdmi.h>
