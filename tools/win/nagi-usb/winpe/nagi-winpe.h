/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Standalone WinPE deployer core contract for the Nagi USB Windows 11 installer (docs/design/nagi-usb-installer.md). */
#ifndef NAGI_WINPE_H
#define NAGI_WINPE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NAGI_MAX_DISKS            32
#define NAGI_MAX_EDITIONS         32
#define NAGI_MAX_MANIFEST_FILES   16
#define NAGI_MIN_TARGET_DISK_GIB  16ULL
#define NAGI_MIN_WINDOWS_BUILD    26100u

#define NAGI_STAGE_BOOT_DESC      "BC-250 EFI Stage"
#define NAGI_STAGE_EFI_PATH       "\\EFI\\BC250\\bc250-stage.efi"
#define NAGI_DEFAULT_CKS_POLICY   "{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip"

/* STORAGE_BUS_TYPE allowlist for fixed internal disks (MUST-FIX-2). */
#define NAGI_BUS_SCSI             1u
#define NAGI_BUS_ATA              3u
#define NAGI_BUS_USB              7u
#define NAGI_BUS_RAID             8u
#define NAGI_BUS_SAS              10u
#define NAGI_BUS_SATA             11u
#define NAGI_BUS_NVME             17u

struct nagi_disk_info {
    int      disk_number;
    uint64_t size_bytes;
    uint32_t bus_type;
    int      property_ok;    /* 1 only when IOCTL_STORAGE_QUERY_PROPERTY succeeded; 0 fails closed. */
    int      is_removable;
    int      is_usb;
    int      is_boot_or_usb; /* True when this disk hosts the USB installer medium itself. */
    char     model[128];
};

struct nagi_edition_info {
    int      index;
    unsigned build_number;
    int      cks_supported;
    char     name[128];
    char     edition_id[64];
    char     description[256];
    char     refusal[256];
};

struct nagi_manifest_file {
    char     name[96];
    char     sha256_hex[65];
    uint64_t bytes;
};

struct nagi_manifest {
    int                       schema;
    char                      version[64];
    char                      cks_policy[64];
    size_t                    file_count;
    struct nagi_manifest_file files[NAGI_MAX_MANIFEST_FILES];
};

/* FIPS 180-4 SHA-256 (uppercase hex) and file size helper. */
void nagi_sha256_buffer(const uint8_t *data, size_t len, char out_hex[65]);
int  nagi_sha256_file_ex(const char *path, char out_hex[65], uint64_t *out_bytes);
int  nagi_sha256_file(const char *path, char out_hex[65]);

/* Strict input parsers (BLOCKER-3, MUST-FIX-5). */
int  nagi_parse_nonneg_int(const char *s, int *out_val);
int  nagi_is_exact_yes(const char *s);
int  nagi_is_valid_drive_arg(const char *s);

/* Edition and target disk policies (fail-closed CKS 24H2+ build >= 26100; fixed-internal bus allowlist). */
int  nagi_is_cks_supported_edition(const char *edition_name, unsigned build_number, char *reason, size_t reason_cap);
int  nagi_is_cks_supported_edition_ex(const char *edition_name, const char *edition_id, unsigned build_number, char *reason, size_t reason_cap);
int  nagi_is_eligible_target_disk(const struct nagi_disk_info *disk, char *reason, size_t reason_cap);
int  nagi_disk_identity_matches(const struct nagi_disk_info *expected, const struct nagi_disk_info *current, char *reason, size_t reason_cap);
int  nagi_is_valid_cks_policy_name(const char *name);

/* Free drive letter chooser (SHOULD-FIX-3: prefers 'S' and 'W' when free). */
int  nagi_pick_drive_letters(uint32_t used_mask, char *out_esp, char *out_win);

/* Command and script builders (pure deterministic string generation, tested offline). */
int  nagi_build_diskpart_script(int disk_number, char esp_letter, char win_letter, char *out, size_t out_cap);
int  nagi_build_dism_apply_cmd(const char *image_path, int image_index, const char *swm_pattern, const char *apply_dir, char *out, size_t out_cap);
int  nagi_build_bcdboot_cmd(const char *win_dir, const char *esp_letter, char *out, size_t out_cap);
/* BLOCKER-1: Live firmware BCD store commands (NO /store; {fwbootmgr} exists only in live UEFI NVRAM). */
int  nagi_build_bcdedit_copy_cmd(char *out, size_t out_cap);
int  nagi_build_bcdedit_set_device_cmd(const char *guid, const char *esp_letter, char *out, size_t out_cap);
int  nagi_build_bcdedit_set_path_cmd(const char *guid, char *out, size_t out_cap);
int  nagi_build_bcdedit_displayorder_cmd(const char *guid, char *out, size_t out_cap);
int  nagi_parse_bcd_guid(const char *bcd_output, char *out_guid, size_t out_cap);
int  nagi_build_desktop_cmd_text(char *out, size_t out_cap);

/* DISM /English /Get-WimInfo output parsers and nagi-usb.json manifest verifier. */
size_t nagi_parse_dism_wim_info(const char *dism_output, struct nagi_edition_info *out_editions, size_t max_editions);
int    nagi_parse_dism_index_details(const char *dism_idx_output, struct nagi_edition_info *edition);
int    nagi_parse_manifest_json(const char *json_text, struct nagi_manifest *out, char *err, size_t err_cap);
int    nagi_verify_manifest_directory(const char *efi_dir, const struct nagi_manifest *manifest, char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* NAGI_WINPE_H */
