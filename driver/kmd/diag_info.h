/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* diag_info.h - the black box of DxgkDdiCollectDiagnosticInfo (WDDM 2.6), built from a plain snapshot.
 *
 * docs/design/collect-diagnostic-info.md is the design: the contract as read, the box format, the size rule, the
 * bucketing strings and what the box leaves out. diag_collect.c fills the snapshot in the kernel and calls
 * Bc250DiagBuild; this header and diag_info.c have no WDK type and no kernel call, so that the host test
 * (driver/kmd/test/diag_info_test.c) compiles them as they are.
 *
 * The snapshot holds only values that a level-zero call may read: tier 1 (image statics) always, tier 2 (scalars
 * embedded in the device block) only when diag_collect.c could prove the block is the caller's. Each value is an
 * independent sample. The comment of each field names its owner.
 */
#ifndef BC250_DIAG_INFO_H
#define BC250_DIAG_INFO_H

#include "start_record.h"

/* DXGK_DUMP_BUCKETING_BUFFER_SIZE and DXGK_DUMP_DESCRIPTION_BUFFER_SIZE of dispmprt.h (diag_collect.c asserts both). */
#define BC250_DIAG_BUCKET_CHARS         64u
#define BC250_DIAG_DESCRIPTION_CHARS    128u

/* DXGK_DIAGNOSTICINFO_TYPE (dispmprt.h:2647-2652; diag_collect.c asserts the values). */
#define BC250_DIAG_TYPE_ADDDEVICE       1u
#define BC250_DIAG_TYPE_STARTDEVICE     2u
#define BC250_DIAG_TYPE_BLACKSCREEN     3u

/* The answers, as NTSTATUS values (diag_collect.c asserts them against the WDK names). */
#define BC250_DIAG_STATUS_SUCCESS       0L
#define BC250_DIAG_STATUS_NOT_SUPPORTED ((long)0xC00000BBL)

/* The box. Little-endian, every field written on its own. */
#define BC250_DIAG_MAGIC                0x49444B42u     /* the bytes 'B' 'K' 'D' 'I' */
#define BC250_DIAG_FORMAT               1u
#define BC250_DIAG_HEADER_BYTES         32u
#define BC250_DIAG_SECTION_HEADER_BYTES 8u
#define BC250_DIAG_NAME_BYTES           32u             /* a step name: ASCII, zero-terminated, zero-filled */

#define BC250_DIAG_FLAG_ADAPTER         0x1u    /* tier 2 was read */
#define BC250_DIAG_FLAG_HADAPTER_NULL   0x2u    /* hAdapter was NULL */
#define BC250_DIAG_FLAG_HADAPTER_UNUSED 0x4u    /* hAdapter was given and not used: not the owner, or another device */
#define BC250_DIAG_FLAG_PDO_NULL        0x8u    /* PhysicalDeviceObject was NULL */

#define BC250_DIAG_SECTION_IMAGE        1u
#define BC250_DIAG_SECTION_ADD          2u
#define BC250_DIAG_SECTION_START        3u
#define BC250_DIAG_SECTION_ADAPTER      4u
#define BC250_DIAG_SECTION_DISPLAY      5u
#define BC250_DIAG_SECTION_VERSION      1u      /* the version of every section of format 1 */

/* The payload bytes of each section. */
#define BC250_DIAG_IMAGE_BYTES          (4u * 4u)
#define BC250_DIAG_ADD_BYTES            (2u * 4u + BC250_DIAG_NAME_BYTES)
#define BC250_DIAG_START_BYTES          (4u * 4u + 2u * BC250_DIAG_NAME_BYTES)
#define BC250_DIAG_ADAPTER_BYTES        (7u * 4u)
#define BC250_DIAG_DISPLAY_BYTES        (14u * 4u)
#define BC250_DIAG_MAX_BYTES (BC250_DIAG_HEADER_BYTES + 5u * BC250_DIAG_SECTION_HEADER_BYTES + BC250_DIAG_IMAGE_BYTES + \
                              BC250_DIAG_ADD_BYTES + BC250_DIAG_START_BYTES + BC250_DIAG_ADAPTER_BYTES +              \
                              BC250_DIAG_DISPLAY_BYTES)

/* The owner relation of the IMAGE section: is the caller's device object the one that owns this image? */
#define BC250_DIAG_OWNER_NONE           0u
#define BC250_DIAG_OWNER_CURRENT        1u

/* The ADAPTER state bits and the DISPLAY bits, in the order of the box. */
#define BC250_DIAG_ADAPTER_STARTED          0x1u
#define BC250_DIAG_ADAPTER_STOP_DONE        0x2u
#define BC250_DIAG_ADAPTER_FULL_WDDM        0x4u
#define BC250_DIAG_ADAPTER_STOP_UNCONFIRMED 0x8u

#define BC250_DIAG_DISPLAY_SOURCE_VISIBLE   0x001u
#define BC250_DIAG_DISPLAY_START_HOLD       0x002u
#define BC250_DIAG_DISPLAY_MODE_ACTIVE      0x004u
#define BC250_DIAG_DISPLAY_PRESENT_SEEN     0x008u
#define BC250_DIAG_DISPLAY_COMMIT_SEEN      0x010u
#define BC250_DIAG_DISPLAY_BLANKED          0x020u
#define BC250_DIAG_DISPLAY_DIVERGED         0x040u
#define BC250_DIAG_DISPLAY_FLIP_ENABLED     0x080u
#define BC250_DIAG_DISPLAY_INHERITED_VALID  0x100u
#define BC250_DIAG_DISPLAY_RUNTIME_VALID    0x200u
#define BC250_DIAG_DISPLAY_RUNTIME_CHANGED  0x400u
#define BC250_DIAG_DISPLAY_CONNECTOR_ON     0x800u

/* Tier 2: scalars of BC250_DEVICE (bc250kmd.h). Booleans are 0 or 1. */
typedef struct BC250_DIAG_ADAPTER {
    unsigned long PciId;                /* pnp.c PnpReadIdentity, once per start: configuration dword 0 */
    unsigned long WddmLevel;            /* wddm.c WddmLevelStart, once per start */
    unsigned long WddmLevelSource;      /* the same (wddm_level.h, BC250_WDDM_LEVEL_FROM_*) */
    unsigned long Started;              /* pnp.c */
    unsigned long StopDone;             /* pnp.c */
    unsigned long FullWddm;             /* wddm.c, before the first start */
    unsigned long StopUnconfirmed;      /* GpuStopUnconfirmed: the stop paths of gart.c, gfx.c, ih.c, psp.c; sticky */
    unsigned long PowerPhase;           /* power.c RetainedPowerPhase, BC250_POWER_* (power_phase.h), interlocked */
    /* RetainedDownState is out: no D0 path reads it yet, and kmd_ism_controls.txt keeps that as a positive control
       of the kmd-ism gate (audit entry 1). A read here would hide it. */
    unsigned long DownFailed;           /* power.c RetainedDownFailed, bit k-1 for a failed step k */
    unsigned long InterruptCount;       /* ih.c, pnp.c; interlocked */
} BC250_DIAG_ADAPTER;

typedef struct BC250_DIAG_DISPLAY {
    unsigned long DisplayStart;         /* pnp.c, constant from start to stop: BC250_DISPLAY_START_* */
    unsigned long SourceVisible;        /* display.c, pnp.c, power.c, connector_link.c */
    unsigned long StartHold;            /* StartVisibilityPending: pnp.c, display.c, dcn.c, connector_link.c */
    unsigned long ModeActive;           /* display.c, pnp.c, power.c, connector.c, connector_link.c */
    unsigned long PresentSeen;          /* display.c, pnp.c */
    unsigned long CommitSeen;           /* display.c, pnp.c */
    unsigned long Blanked;              /* DcnBlanked: dcn.c */
    unsigned long Diverged;             /* DcnDiverged: dcn.c, mmio.c */
    unsigned long FlipEnabled;          /* VidPnFlipEnabled: mmio.c, at start */
    unsigned long InheritedValid;       /* InheritedSignalValid: pnp.c, display.c; constant from start to stop */
    unsigned long RuntimeValid;         /* RuntimePostValid: display.c, dcn.c, pnp.c and others; interlocked */
    unsigned long RuntimeChanged;       /* RuntimeDisplayChanged: the same writers; interlocked */
    unsigned long ConnectorEnabled;     /* connector.c ConnectorIsEnabled, an interlocked read */
    unsigned long PostWidth, PostHeight, PostPitch, PostFormat;     /* pnp.c start: the firmware mode, no address */
    unsigned long CommittedFormat, CommittedWidth, CommittedHeight; /* display.c, wddm.c: samples of one commit */
    unsigned long VisibilityCalls;      /* display.c; interlocked */
    unsigned long FlipsHardware;        /* DcnFlipsHardware: dcn.c, mmio.c; interlocked */
    unsigned long FlipRefused;          /* DcnFlipRefused: the same */
    unsigned long LockTimeouts;         /* DcnLockTimeouts: dcn.c; interlocked */
    unsigned long VsyncTicks;           /* DcnVsyncTicks: dcn.c, mmio.c; interlocked */
} BC250_DIAG_DISPLAY;

typedef struct BC250_DIAG_SNAPSHOT {
    /* Tier 1: the driver image, at every call. */
    unsigned long KmdVersion;           /* BC250_KMD_VERSION */
    unsigned long InterfaceVersion;     /* DXGKDDI_INTERFACE_VERSION of the build */
    unsigned long Flavour;              /* 0 release, 1 lab (AMDGPU_WDDM_LAB_FLAVOUR) */
    unsigned long Call;                 /* diag_collect.c: 1 for the first call of this load */
    unsigned long Flags;                /* BC250_DIAG_FLAG_HADAPTER_NULL, _HADAPTER_UNUSED, _PDO_NULL */
    unsigned long Owner;                /* BC250_DIAG_OWNER_*, adapter_owner.c AdapterOwnerIs */
    unsigned long LastStage;            /* guard.c GuardLastStage; read only for the owner */
    BC250_START_RECORD_VIEW Start;      /* guard.c GuardStartRecordView; Result NONE when Owner is NONE */
    BC250_ADD_RECORD_VIEW Add;          /* guard.c GuardAddRecordView for the caller's device object */
    /* Tier 2: valid only when HaveAdapter is not 0. */
    int HaveAdapter;
    BC250_DIAG_ADAPTER Adapter;
    BC250_DIAG_DISPLAY Display;
} BC250_DIAG_SNAPSHOT;

/* One answer of the DDI. Type is the DXGK_DIAGNOSTICINFO_TYPE as the OS gave it. Buffer may be NULL, which counts as
 * 0 bytes. On return *BytesOut is the size of the box (0 when the box does not fit or the type is not known), no
 * byte at or after *BytesOut was written, and Bucket (BC250_DIAG_BUCKET_CHARS) and Description
 * (BC250_DIAG_DESCRIPTION_CHARS) hold strings of the codes 0x21-0x7E, zero-terminated and zero-filled. Returns
 * BC250_DIAG_STATUS_SUCCESS for the three known types and BC250_DIAG_STATUS_NOT_SUPPORTED for any other.
 * No lock, no allocation, no call outside this file: any IRQL, any thread. */
long Bc250DiagBuild(const BC250_DIAG_SNAPSHOT* Snapshot, unsigned long Type, void* Buffer, unsigned long BufferBytes,
                    unsigned long* BytesOut, char* Bucket, char* Description);

#endif
