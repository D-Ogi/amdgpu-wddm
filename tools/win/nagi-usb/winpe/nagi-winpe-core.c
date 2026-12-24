/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Pure testable core of nagi-winpe.exe: strict parsers, fail-closed edition CKS filter, fixed-internal bus
 * allowlist, diskpart/dism/bcdboot/live-bcdedit command builders, FIPS 180-4 SHA-256, and nagi-usb.json verifier. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "nagi-winpe.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const kHomeRefusal =
    "Microsoft Custom Kernel Signers (CKS) requires Windows 11 Pro, Enterprise, Education, "
    "Pro for Workstations, or IoT Enterprise (24H2 or newer). Windows 11 Home is not supported.";

static void set_msg(char *buf, size_t cap, const char *msg)
{
    if (buf == NULL || cap == 0) return;
    if (msg == NULL) {
        buf[0] = '\0';
        return;
    }
    snprintf(buf, cap, "%s", msg);
}

/* ---- FIPS 180-4 SHA-256 ---------------------------------------------------------------------------------------- */

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

struct sha256_ctx {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  block[64];
    size_t   block_len;
};

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(struct sha256_ctx *ctx, const uint8_t block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    int i;

    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->state[0]; b = ctx->state[1]; c = ctx->state[2]; d = ctx->state[3];
    e = ctx->state[4]; f = ctx->state[5]; g = ctx->state[6]; h = ctx->state[7];

    for (i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(struct sha256_ctx *ctx)
{
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->block_len = 0;
}

static void sha256_update(struct sha256_ctx *ctx, const uint8_t *data, size_t len)
{
    size_t i = 0;
    while (i < len) {
        size_t take = 64u - ctx->block_len;
        if (take > len - i) take = len - i;
        memcpy(ctx->block + ctx->block_len, data + i, take);
        ctx->block_len += take;
        i += take;
        if (ctx->block_len == 64u) {
            sha256_transform(ctx, ctx->block);
            ctx->bitlen += 512u;
            ctx->block_len = 0;
        }
    }
}

static void sha256_final_hex(struct sha256_ctx *ctx, char out_hex[65])
{
    static const char kHex[] = "0123456789ABCDEF";
    uint64_t total_bits = ctx->bitlen + (uint64_t)ctx->block_len * 8u;
    uint8_t digest[32];
    int i;

    ctx->block[ctx->block_len++] = 0x80u;
    if (ctx->block_len > 56u) {
        while (ctx->block_len < 64u) ctx->block[ctx->block_len++] = 0;
        sha256_transform(ctx, ctx->block);
        ctx->block_len = 0;
    }
    while (ctx->block_len < 56u) ctx->block[ctx->block_len++] = 0;
    for (i = 0; i < 8; i++) {
        ctx->block[56 + i] = (uint8_t)(total_bits >> (56 - i * 8));
    }
    sha256_transform(ctx, ctx->block);

    for (i = 0; i < 8; i++) {
        digest[i * 4]     = (uint8_t)(ctx->state[i] >> 24);
        digest[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        digest[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        digest[i * 4 + 3] = (uint8_t)(ctx->state[i]);
    }
    for (i = 0; i < 32; i++) {
        out_hex[i * 2]     = kHex[digest[i] >> 4];
        out_hex[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    out_hex[64] = '\0';
}

void nagi_sha256_buffer(const uint8_t *data, size_t len, char out_hex[65])
{
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    if (data != NULL && len > 0) sha256_update(&ctx, data, len);
    sha256_final_hex(&ctx, out_hex);
}

int nagi_sha256_file_ex(const char *path, char out_hex[65], uint64_t *out_bytes)
{
    FILE *fp;
    struct sha256_ctx ctx;
    uint8_t buf[16384];
    uint64_t total = 0;
    size_t n;

    if (out_bytes != NULL) *out_bytes = 0;
    if (path == NULL || out_hex == NULL) return 0;
    fp = fopen(path, "rb");
    if (fp == NULL) return 0;
    sha256_init(&ctx);
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        sha256_update(&ctx, buf, n);
        total += (uint64_t)n;
    }
    if (ferror(fp)) {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    sha256_final_hex(&ctx, out_hex);
    if (out_bytes != NULL) *out_bytes = total;
    return 1;
}

int nagi_sha256_file(const char *path, char out_hex[65])
{
    return nagi_sha256_file_ex(path, out_hex, NULL);
}

/* ---- Strict Input Parsers (BLOCKER-3, MUST-FIX-5) -------------------------------------------------------------- */

int nagi_parse_nonneg_int(const char *s, int *out_val)
{
    const char *p = s;
    char *end = NULL;
    long v;

    if (out_val != NULL) *out_val = -1;
    if (s == NULL) return 0;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == '\0' || *p < '0' || *p > '9') return 0;

    errno = 0;
    v = strtol(p, &end, 10);
    if (errno == ERANGE || end == p || v < 0L || v > (long)INT_MAX) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (*end != '\0') return 0;
    if (out_val != NULL) *out_val = (int)v;
    return 1;
}

int nagi_is_exact_yes(const char *s)
{
    const char *p = s;
    if (s == NULL) return 0;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "YES", 3) != 0) return 0;
    p += 3;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return *p == '\0';
}

int nagi_is_valid_drive_arg(const char *s)
{
    if (s == NULL) return 0;
    return isalpha((unsigned char)s[0]) && s[1] == ':' && s[2] == '\0';
}

/* ---- Policies (BLOCKER-5, MUST-FIX-2) -------------------------------------------------------------------------- */

static int has_token(const char *lower, const char *token)
{
    size_t tlen = strlen(token);
    const char *p = lower;
    while ((p = strstr(p, token)) != NULL) {
        int left_ok = (p == lower) || !isalnum((unsigned char)p[-1]);
        int right_ok = (p[tlen] == '\0') || !isalnum((unsigned char)p[tlen]);
        if (left_ok && right_ok) return 1;
        p += 1;
    }
    return 0;
}

int nagi_is_cks_supported_edition_ex(const char *edition_name, const char *edition_id, unsigned build_number, char *reason, size_t reason_cap)
{
    char combined[384];
    char lower[384];
    size_t i, n;
    int has_name = (edition_name != NULL && edition_name[0] != '\0');
    int has_id = (edition_id != NULL && edition_id[0] != '\0');

    set_msg(reason, reason_cap, "");
    if (!has_name && !has_id) {
        set_msg(reason, reason_cap, "edition name is empty");
        return 0;
    }
    snprintf(combined, sizeof(combined), "%s %s", has_id ? edition_id : "", has_name ? edition_name : "");
    n = strlen(combined);
    if (n >= sizeof(lower)) n = sizeof(lower) - 1;
    for (i = 0; i < n; i++) lower[i] = (char)tolower((unsigned char)combined[i]);
    lower[n] = '\0';

    if (has_token(lower, "home") ||
        has_token(lower, "core") ||
        has_token(lower, "coresinglelanguage") ||
        has_token(lower, "coren") ||
        has_token(lower, "corecountryspecific")) {
        set_msg(reason, reason_cap, kHomeRefusal);
        return 0;
    }

    /* BLOCKER-5: Fail CLOSED when build number is missing (0) or older than Windows 11 24H2 (26100). */
    if (build_number < NAGI_MIN_WINDOWS_BUILD) {
        if (reason != NULL && reason_cap > 0) {
            if (build_number == 0u) {
                snprintf(reason, reason_cap,
                         "Windows build number could not be verified (requires Windows 11 24H2 build 26100 or newer). %s",
                         kHomeRefusal);
            } else {
                snprintf(reason, reason_cap,
                         "Windows build %u is older than Windows 11 24H2 (build 26100). %s",
                         build_number, kHomeRefusal);
            }
        }
        return 0;
    }

    if (has_token(lower, "pro") ||
        strstr(lower, "professional") != NULL ||
        strstr(lower, "enterprise") != NULL ||
        has_token(lower, "education") ||
        strstr(lower, "workstation") != NULL) {
        return 1;
    }

    set_msg(reason, reason_cap, kHomeRefusal);
    return 0;
}

int nagi_is_cks_supported_edition(const char *edition_name, unsigned build_number, char *reason, size_t reason_cap)
{
    return nagi_is_cks_supported_edition_ex(edition_name, NULL, build_number, reason, reason_cap);
}

static int is_allowed_fixed_internal_bus(uint32_t bus_type)
{
    return bus_type == NAGI_BUS_NVME ||
           bus_type == NAGI_BUS_SATA ||
           bus_type == NAGI_BUS_SAS ||
           bus_type == NAGI_BUS_ATA ||
           bus_type == NAGI_BUS_SCSI ||
           bus_type == NAGI_BUS_RAID;
}

int nagi_is_eligible_target_disk(const struct nagi_disk_info *disk, char *reason, size_t reason_cap)
{
    uint64_t min_bytes = NAGI_MIN_TARGET_DISK_GIB * 1024ULL * 1024ULL * 1024ULL;

    set_msg(reason, reason_cap, "");
    if (disk == NULL || disk->disk_number < 0) {
        set_msg(reason, reason_cap, "invalid disk descriptor");
        return 0;
    }
    if (!disk->property_ok) {
        set_msg(reason, reason_cap, "storage bus property query failed (fail closed)");
        return 0;
    }
    if (disk->is_usb || disk->bus_type == NAGI_BUS_USB) {
        set_msg(reason, reason_cap, "USB disk is excluded as a Windows installation target");
        return 0;
    }
    if (disk->is_removable) {
        set_msg(reason, reason_cap, "removable media is excluded as a Windows installation target");
        return 0;
    }
    if (disk->is_boot_or_usb) {
        set_msg(reason, reason_cap, "installer source disk is excluded");
        return 0;
    }
    if (!is_allowed_fixed_internal_bus(disk->bus_type)) {
        set_msg(reason, reason_cap, "bus type is not on the fixed internal disk allowlist");
        return 0;
    }
    if (disk->size_bytes < min_bytes) {
        set_msg(reason, reason_cap, "disk is smaller than 16 GiB");
        return 0;
    }
    return 1;
}

int nagi_disk_identity_matches(const struct nagi_disk_info *expected, const struct nagi_disk_info *current, char *reason, size_t reason_cap)
{
    set_msg(reason, reason_cap, "");
    if (expected == NULL || current == NULL) {
        set_msg(reason, reason_cap, "disk identity snapshot is missing");
        return 0;
    }
    if (!nagi_is_eligible_target_disk(current, reason, reason_cap)) return 0;
    if (expected->disk_number != current->disk_number) {
        set_msg(reason, reason_cap, "disk number changed before partition");
        return 0;
    }
    if (expected->bus_type != current->bus_type) {
        set_msg(reason, reason_cap, "disk bus type changed before partition");
        return 0;
    }
    if (expected->size_bytes != current->size_bytes) {
        set_msg(reason, reason_cap, "disk size changed before partition");
        return 0;
    }
    if (strcmp(expected->model, current->model) != 0) {
        set_msg(reason, reason_cap, "disk model changed before partition");
        return 0;
    }
    return 1;
}

static int is_hex_digit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

int nagi_is_valid_cks_policy_name(const char *name)
{
    size_t i;
    if (name == NULL || strlen(name) != 42u) return 0;
    if (name[0] != '{' || name[37] != '}') return 0;
    if (strcmp(name + 38, ".cip") != 0) return 0;
    for (i = 1; i <= 36; i++) {
        if (i == 9 || i == 14 || i == 19 || i == 24) {
            if (name[i] != '-') return 0;
        } else {
            if (!is_hex_digit(name[i])) return 0;
        }
    }
    return 1;
}

/* ---- Free Drive Letter Chooser (SHOULD-FIX-3) ------------------------------------------------------------------ */

static int letter_free(uint32_t used_mask, char letter)
{
    int idx = toupper((unsigned char)letter) - 'A';
    if (idx < 0 || idx >= 26) return 0;
    return (used_mask & (1u << idx)) == 0u;
}

int nagi_pick_drive_letters(uint32_t used_mask, char *out_esp, char *out_win)
{
    static const char kEspPrefs[] = "STUVYZRQPONMLKJIHGFEDC";
    static const char kWinPrefs[] = "WVRQPONMLKJIHGFEDCTUYZ";
    char esp = 0, win = 0;
    size_t i;

    if (out_esp == NULL || out_win == NULL) return 0;
    for (i = 0; kEspPrefs[i] != '\0'; i++) {
        if (letter_free(used_mask, kEspPrefs[i])) { esp = kEspPrefs[i]; break; }
    }
    if (esp == 0) return 0;
    for (i = 0; kWinPrefs[i] != '\0'; i++) {
        if (kWinPrefs[i] != esp && letter_free(used_mask, kWinPrefs[i])) { win = kWinPrefs[i]; break; }
    }
    if (win == 0) return 0;
    *out_esp = esp;
    *out_win = win;
    return 1;
}

/* ---- Command & Script Builders --------------------------------------------------------------------------------- */

int nagi_build_diskpart_script(int disk_number, char esp_letter, char win_letter, char *out, size_t out_cap)
{
    int written;
    if (disk_number < 0 || !isalpha((unsigned char)esp_letter) || !isalpha((unsigned char)win_letter) ||
        toupper((unsigned char)esp_letter) == toupper((unsigned char)win_letter) ||
        out == NULL || out_cap == 0) {
        return 0;
    }
    written = snprintf(out, out_cap,
        "select disk %d\r\n"
        "clean\r\n"
        "convert gpt\r\n"
        "create partition efi size=300\r\n"
        "format quick fs=fat32 label=\"System\"\r\n"
        "assign letter=%c\r\n"
        "create partition msr size=16\r\n"
        "create partition primary\r\n"
        "shrink minimum=1024\r\n"
        "format quick fs=ntfs label=\"Windows\"\r\n"
        "assign letter=%c\r\n"
        "create partition primary\r\n"
        "format quick fs=ntfs label=\"Recovery\"\r\n"
        "set id=\"de94bba4-06d1-4270-a16a-bfd50179d6ac\"\r\n"
        "gpt attributes=0x8000000000000001\r\n"
        "exit\r\n",
        disk_number,
        (char)toupper((unsigned char)esp_letter),
        (char)toupper((unsigned char)win_letter));
    return written > 0 && (size_t)written < out_cap;
}

int nagi_build_dism_apply_cmd(const char *image_path, int image_index, const char *swm_pattern, const char *apply_dir, char *out, size_t out_cap)
{
    int written;
    if (image_path == NULL || apply_dir == NULL || image_index <= 0 || out == NULL || out_cap == 0) return 0;
    if (swm_pattern != NULL && swm_pattern[0] != '\0') {
        written = snprintf(out, out_cap,
            "dism.exe /Apply-Image /ImageFile:\"%s\" /SWMFile:\"%s\" /Index:%d /ApplyDir:%s",
            image_path, swm_pattern, image_index, apply_dir);
    } else {
        written = snprintf(out, out_cap,
            "dism.exe /Apply-Image /ImageFile:\"%s\" /Index:%d /ApplyDir:%s",
            image_path, image_index, apply_dir);
    }
    return written > 0 && (size_t)written < out_cap;
}

int nagi_build_bcdboot_cmd(const char *win_dir, const char *esp_letter, char *out, size_t out_cap)
{
    int written;
    if (win_dir == NULL || esp_letter == NULL || out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap, "bcdboot.exe \"%s\" /s %s /f UEFI", win_dir, esp_letter);
    return written > 0 && (size_t)written < out_cap;
}

/* BLOCKER-1: Live UEFI firmware BCD commands without /store ({fwbootmgr} exists only in live firmware store). */
int nagi_build_bcdedit_copy_cmd(char *out, size_t out_cap)
{
    int written;
    if (out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap, "bcdedit.exe /copy {bootmgr} /d \"%s\"", NAGI_STAGE_BOOT_DESC);
    return written > 0 && (size_t)written < out_cap;
}

int nagi_build_bcdedit_set_device_cmd(const char *guid, const char *esp_letter, char *out, size_t out_cap)
{
    int written;
    if (guid == NULL || esp_letter == NULL || out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap, "bcdedit.exe /set %s device partition=%s", guid, esp_letter);
    return written > 0 && (size_t)written < out_cap;
}

int nagi_build_bcdedit_set_path_cmd(const char *guid, char *out, size_t out_cap)
{
    int written;
    if (guid == NULL || out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap, "bcdedit.exe /set %s path %s", guid, NAGI_STAGE_EFI_PATH);
    return written > 0 && (size_t)written < out_cap;
}

int nagi_build_bcdedit_displayorder_cmd(const char *guid, char *out, size_t out_cap)
{
    int written;
    if (guid == NULL || out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap, "bcdedit.exe /set {fwbootmgr} displayorder %s /addfirst", guid);
    return written > 0 && (size_t)written < out_cap;
}

int nagi_parse_bcd_guid(const char *bcd_output, char *out_guid, size_t out_cap)
{
    const char *p;
    if (bcd_output == NULL || out_guid == NULL || out_cap < 39u) return 0;
    for (p = bcd_output; *p != '\0'; p++) {
        if (*p == '{' && strlen(p) >= 38u && p[37] == '}') {
            int ok = 1;
            size_t i;
            for (i = 1; i <= 36; i++) {
                if (i == 9 || i == 14 || i == 19 || i == 24) {
                    if (p[i] != '-') { ok = 0; break; }
                } else {
                    if (!is_hex_digit(p[i])) { ok = 0; break; }
                }
            }
            if (ok) {
                memcpy(out_guid, p, 38u);
                out_guid[38] = '\0';
                return 1;
            }
        }
    }
    return 0;
}

int nagi_build_desktop_cmd_text(char *out, size_t out_cap)
{
    int written;
    if (out == NULL || out_cap == 0) return 0;
    written = snprintf(out, out_cap,
        "@echo off\r\n"
        "echo Launching Nagi Graphics Driver Setup...\r\n"
        "if exist \"C:\\amdgpu-wddm-setup\\setup.exe\" (\r\n"
        "    start \"\" \"C:\\amdgpu-wddm-setup\\setup.exe\"\r\n"
        ") else (\r\n"
        "    echo Setup package not found at C:\\amdgpu-wddm-setup\\setup.exe\r\n"
        "    pause\r\n"
        ")\r\n");
    return written > 0 && (size_t)written < out_cap;
}

/* ---- DISM /English /Get-WimInfo Parsers (BLOCKER-5) ------------------------------------------------------------ */

static void trim_inplace(char *s)
{
    size_t len;
    char *start = s;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') start++;
    if (start != s) memmove(s, start, strlen(start) + 1u);
    len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
}

size_t nagi_parse_dism_wim_info(const char *dism_output, struct nagi_edition_info *out_editions, size_t max_editions)
{
    size_t count = 0;
    int cur = -1;
    const char *p = dism_output;

    if (dism_output == NULL || out_editions == NULL || max_editions == 0) return 0;
    while (*p != '\0') {
        char line[512];
        size_t len = 0;
        const char *colon;

        while (*p != '\0' && *p != '\n') {
            if (len + 1u < sizeof(line)) line[len++] = *p;
            p++;
        }
        if (*p == '\n') p++;
        line[len] = '\0';
        trim_inplace(line);
        if (line[0] == '\0') continue;

        colon = strchr(line, ':');
        if (colon == NULL) continue;
        {
            char key[64];
            char val[384];
            size_t klen = (size_t)(colon - line);
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, line, klen);
            key[klen] = '\0';
            trim_inplace(key);
            snprintf(val, sizeof(val), "%s", colon + 1);
            trim_inplace(val);

            if (strcmp(key, "Index") == 0) {
                int idx = -1;
                if (nagi_parse_nonneg_int(val, &idx) && idx > 0 && count < max_editions) {
                    cur = (int)count++;
                    memset(&out_editions[cur], 0, sizeof(out_editions[cur]));
                    out_editions[cur].index = idx;
                } else {
                    cur = -1;
                }
            } else if (cur >= 0 && strcmp(key, "Name") == 0) {
                snprintf(out_editions[cur].name, sizeof(out_editions[cur].name), "%s", val);
            } else if (cur >= 0 && strcmp(key, "Description") == 0) {
                snprintf(out_editions[cur].description, sizeof(out_editions[cur].description), "%s", val);
            } else if (cur >= 0 && strcmp(key, "Edition") == 0) {
                snprintf(out_editions[cur].edition_id, sizeof(out_editions[cur].edition_id), "%s", val);
            } else if (cur >= 0 && strcmp(key, "Version") == 0) {
                unsigned maj = 0, min = 0, bld = 0;
                if (sscanf(val, "%u.%u.%u", &maj, &min, &bld) == 3) {
                    out_editions[cur].build_number = bld;
                }
            }
        }
    }

    for (size_t i = 0; i < count; i++) {
        out_editions[i].cks_supported = nagi_is_cks_supported_edition_ex(
            out_editions[i].name,
            out_editions[i].edition_id,
            out_editions[i].build_number,
            out_editions[i].refusal,
            sizeof(out_editions[i].refusal));
    }
    return count;
}

int nagi_parse_dism_index_details(const char *dism_idx_output, struct nagi_edition_info *edition)
{
    const char *p = dism_idx_output;
    int got_version = 0;

    if (dism_idx_output == NULL || edition == NULL) return 0;
    while (*p != '\0') {
        char line[512];
        size_t len = 0;
        const char *colon;

        while (*p != '\0' && *p != '\n') {
            if (len + 1u < sizeof(line)) line[len++] = *p;
            p++;
        }
        if (*p == '\n') p++;
        line[len] = '\0';
        trim_inplace(line);
        if (line[0] == '\0') continue;

        colon = strchr(line, ':');
        if (colon == NULL) continue;
        {
            char key[64];
            char val[384];
            size_t klen = (size_t)(colon - line);
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, line, klen);
            key[klen] = '\0';
            trim_inplace(key);
            snprintf(val, sizeof(val), "%s", colon + 1);
            trim_inplace(val);

            if (strcmp(key, "Version") == 0) {
                unsigned maj = 0, min = 0, bld = 0;
                if (sscanf(val, "%u.%u.%u", &maj, &min, &bld) == 3) {
                    edition->build_number = bld;
                    got_version = 1;
                }
            } else if (strcmp(key, "Edition") == 0) {
                snprintf(edition->edition_id, sizeof(edition->edition_id), "%s", val);
            }
        }
    }

    edition->cks_supported = nagi_is_cks_supported_edition_ex(
        edition->name,
        edition->edition_id,
        edition->build_number,
        edition->refusal,
        sizeof(edition->refusal));
    return got_version;
}

/* ---- Manifest JSON Parser & Directory Verifier (SHOULD-FIX-2) -------------------------------------------------- */

static int extract_json_string(const char *start, const char *end, const char *key, char *out, size_t out_cap)
{
    char pat[96];
    const char *p, *q;
    size_t len = 0;

    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(start, pat);
    if (p == NULL || (end != NULL && p >= end)) return 0;
    p += strlen(pat);
    while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')) p++;
    if (p >= end || *p != '"') return 0;
    p++;
    q = p;
    while (q < end && *q != '"') {
        if (*q == '\\' && (q + 1) < end) q++;
        if (len + 1u < out_cap) out[len++] = *q;
        q++;
    }
    if (q >= end || *q != '"') return 0;
    out[len] = '\0';
    return 1;
}

static int extract_json_uint64(const char *start, const char *end, const char *key, uint64_t *out_val)
{
    char pat[96];
    const char *p;
    char *after = NULL;
    unsigned long long v;

    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(start, pat);
    if (p == NULL || (end != NULL && p >= end)) return 0;
    p += strlen(pat);
    while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')) p++;
    if (p >= end || !isdigit((unsigned char)*p)) return 0;
    v = strtoull(p, &after, 10);
    if (after == p) return 0;
    *out_val = (uint64_t)v;
    return 1;
}

static const char *find_unquoted_char(const char *start, const char *end, char target)
{
    int in_str = 0;
    const char *p = start;
    while (p < end && *p != '\0') {
        if (*p == '\\' && in_str && (p + 1) < end) {
            p += 2;
            continue;
        }
        if (*p == '"') {
            in_str = !in_str;
        } else if (!in_str && *p == target) {
            return p;
        }
        p++;
    }
    return NULL;
}

int nagi_parse_manifest_json(const char *json_text, struct nagi_manifest *out, char *err, size_t err_cap)
{
    const char *end;
    const char *files_pos;
    const char *arr_start;
    const char *arr_end;
    const char *obj;
    uint64_t schema_val = 0;

    set_msg(err, err_cap, "");
    if (json_text == NULL || out == NULL) {
        set_msg(err, err_cap, "manifest JSON input is null");
        return 0;
    }
    memset(out, 0, sizeof(*out));
    end = json_text + strlen(json_text);

    if (!extract_json_uint64(json_text, end, "schema", &schema_val) || schema_val != 1u) {
        set_msg(err, err_cap, "manifest schema must be 1");
        return 0;
    }
    out->schema = (int)schema_val;
    extract_json_string(json_text, end, "version", out->version, sizeof(out->version));
    if (!extract_json_string(json_text, end, "cks_policy", out->cks_policy, sizeof(out->cks_policy)) ||
        !nagi_is_valid_cks_policy_name(out->cks_policy)) {
        set_msg(err, err_cap, "manifest cks_policy is missing or invalid");
        return 0;
    }

    files_pos = strstr(json_text, "\"files\"");
    if (files_pos == NULL) {
        set_msg(err, err_cap, "manifest has no files array");
        return 0;
    }
    arr_start = find_unquoted_char(files_pos + 7, end, '[');
    if (arr_start == NULL) {
        set_msg(err, err_cap, "manifest files array is malformed");
        return 0;
    }
    arr_end = find_unquoted_char(arr_start + 1, end, ']');
    if (arr_end == NULL) {
        set_msg(err, err_cap, "manifest files array is unterminated");
        return 0;
    }

    obj = arr_start + 1;
    while ((obj = find_unquoted_char(obj, arr_end, '{')) != NULL) {
        const char *obj_end = find_unquoted_char(obj + 1, arr_end, '}');
        struct nagi_manifest_file *ent;
        size_t k;

        if (obj_end == NULL || obj_end > arr_end) {
            set_msg(err, err_cap, "manifest file entry is unterminated");
            return 0;
        }
        if (out->file_count >= NAGI_MAX_MANIFEST_FILES) {
            set_msg(err, err_cap, "manifest exceeds maximum file entry limit");
            return 0;
        }
        ent = &out->files[out->file_count];
        memset(ent, 0, sizeof(*ent));
        if (!extract_json_string(obj, obj_end, "name", ent->name, sizeof(ent->name)) || ent->name[0] == '\0') {
            set_msg(err, err_cap, "manifest entry missing name");
            return 0;
        }
        if (strchr(ent->name, '\\') != NULL || strchr(ent->name, '/') != NULL || strstr(ent->name, "..") != NULL) {
            set_msg(err, err_cap, "manifest entry name contains path traversal characters");
            return 0;
        }
        if (!extract_json_string(obj, obj_end, "sha256", ent->sha256_hex, sizeof(ent->sha256_hex)) ||
            strlen(ent->sha256_hex) != 64u) {
            set_msg(err, err_cap, "manifest entry has invalid sha256 digest");
            return 0;
        }
        for (k = 0; k < 64u; k++) {
            if (!is_hex_digit(ent->sha256_hex[k])) {
                set_msg(err, err_cap, "manifest entry sha256 contains non-hex characters");
                return 0;
            }
            ent->sha256_hex[k] = (char)toupper((unsigned char)ent->sha256_hex[k]);
        }
        if (!extract_json_uint64(obj, obj_end, "bytes", &ent->bytes) || ent->bytes == 0u) {
            set_msg(err, err_cap, "manifest entry has invalid byte count");
            return 0;
        }
        out->file_count++;
        obj = obj_end + 1;
    }

    if (out->file_count == 0) {
        set_msg(err, err_cap, "manifest contains zero file entries");
        return 0;
    }
    return 1;
}

static int manifest_has_file(const struct nagi_manifest *m, const char *name)
{
    size_t i;
    for (i = 0; i < m->file_count; i++) {
        if (strcmp(m->files[i].name, name) == 0) return 1;
    }
    return 0;
}

/* Require all 7 core EFI files, the additional terms of the loader and the CKS .cip policy in the
   manifest, and verify exact byte size + SHA-256. Whoever gets a copy of the loader gets the terms,
   so a payload that does not name them does not reach an ESP. */
int nagi_verify_manifest_directory(const char *efi_dir, const struct nagi_manifest *manifest, char *err, size_t err_cap)
{
    static const char *const kRequired[] = {
        "bc250-stage.efi", "pk.esl", "kek.esl", "db.esl", "dbx.esl", "bc250-stage.cfg", "bc250-stage.json",
        "LICENSE-EFI-TPM.md"
    };
    size_t i;

    set_msg(err, err_cap, "");
    if (efi_dir == NULL || manifest == NULL || manifest->file_count == 0) {
        set_msg(err, err_cap, "invalid manifest verification arguments");
        return 0;
    }
    for (i = 0; i < sizeof(kRequired) / sizeof(kRequired[0]); i++) {
        if (!manifest_has_file(manifest, kRequired[i])) {
            if (err != NULL && err_cap > 0) {
                snprintf(err, err_cap, "manifest is missing required file entry: %s", kRequired[i]);
            }
            return 0;
        }
    }
    if (!manifest_has_file(manifest, manifest->cks_policy)) {
        if (err != NULL && err_cap > 0) {
            snprintf(err, err_cap, "manifest is missing CKS policy entry: %s", manifest->cks_policy);
        }
        return 0;
    }

    for (i = 0; i < manifest->file_count; i++) {
        char path[512];
        char actual_hex[65];
        uint64_t actual_bytes = 0;
        int n;
        const struct nagi_manifest_file *ent = &manifest->files[i];

        n = snprintf(path, sizeof(path), "%s\\%s", efi_dir, ent->name);
        if (n <= 0 || (size_t)n >= sizeof(path)) {
            set_msg(err, err_cap, "staged file path exceeds buffer capacity");
            return 0;
        }
        if (!nagi_sha256_file_ex(path, actual_hex, &actual_bytes)) {
            if (err != NULL && err_cap > 0) {
                snprintf(err, err_cap, "missing or unreadable staged file: %s", ent->name);
            }
            return 0;
        }
        if (actual_bytes != ent->bytes) {
            if (err != NULL && err_cap > 0) {
                snprintf(err, err_cap, "byte length mismatch for %s (expected %llu, got %llu)",
                         ent->name, (unsigned long long)ent->bytes, (unsigned long long)actual_bytes);
            }
            return 0;
        }
        if (strcmp(actual_hex, ent->sha256_hex) != 0) {
            if (err != NULL && err_cap > 0) {
                snprintf(err, err_cap, "SHA-256 mismatch for %s (expected %.12s, got %.12s)",
                         ent->name, ent->sha256_hex, actual_hex);
            }
            return 0;
        }
    }
    return 1;
}
