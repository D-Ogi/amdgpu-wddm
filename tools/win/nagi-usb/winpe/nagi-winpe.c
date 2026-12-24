/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Standalone Win32 C WinPE deployer for the Nagi USB Windows 11 installer (docs/design/nagi-usb-installer.md).
 * Zero .NET or PowerShell dependency. Stages Nagi EFI, Secure Boot databases, CKS .cip policy, permanent
 * BootOrder entry via live UEFI BCD store, offline driver RunOnce, and PreventDeviceEncryption before Boot #1. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nagi-winpe.h"

/* ---- Process & File Helpers ------------------------------------------------------------------------------------ */

static int run_command_capture(const char *cmdline, char *out_buf, size_t out_cap, DWORD *out_exit)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE hRead = NULL, hWrite = NULL;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd_mut[1024];
    int cn;
    size_t total = 0;

    if (out_buf != NULL && out_cap > 0) out_buf[0] = '\0';
    if (out_exit != NULL) *out_exit = 1u;

    cn = snprintf(cmd_mut, sizeof(cmd_mut), "%s", cmdline);
    if (cn <= 0 || (size_t)cn >= sizeof(cmd_mut)) return 0;

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return 0;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessA(NULL, cmd_mut, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return 0;
    }
    CloseHandle(hWrite);
    hWrite = NULL;

    for (;;) {
        char chunk[4096];
        DWORD got = 0;
        if (!ReadFile(hRead, chunk, sizeof(chunk), &got, NULL) || got == 0) break;
        if (out_buf != NULL && out_cap > 1u && total + 1u < out_cap) {
            size_t avail = out_cap - 1u - total;
            size_t take = got < avail ? (size_t)got : avail;
            memcpy(out_buf + total, chunk, take);
            total += take;
            out_buf[total] = '\0';
        }
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    if (out_exit != NULL) GetExitCodeProcess(pi.hProcess, out_exit);

    CloseHandle(hRead);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 1;
}

static int run_command_passthrough(const char *cmdline, DWORD *out_exit)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char cmd_mut[1024];
    int cn;

    if (out_exit != NULL) *out_exit = 1u;
    cn = snprintf(cmd_mut, sizeof(cmd_mut), "%s", cmdline);
    if (cn <= 0 || (size_t)cn >= sizeof(cmd_mut)) return 0;

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessA(NULL, cmd_mut, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (out_exit != NULL) GetExitCodeProcess(pi.hProcess, out_exit);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 1;
}

static int file_exists_a(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static int dir_exists_a(const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static int ensure_dir_recursive(const char *path)
{
    char tmp[512];
    int n;
    size_t i, len;
    n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return 0;
    len = (size_t)n;
    for (i = 0; i < len; i++) {
        if (tmp[i] == '\\' && i > 2u) {
            tmp[i] = '\0';
            CreateDirectoryA(tmp, NULL);
            tmp[i] = '\\';
        }
    }
    return CreateDirectoryA(tmp, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static int copy_directory_recursive(const char *src_dir, const char *dst_dir)
{
    char pattern[512];
    WIN32_FIND_DATAA fd;
    HANDLE hFind;
    int pn;

    if (!ensure_dir_recursive(dst_dir)) return 0;
    pn = snprintf(pattern, sizeof(pattern), "%s\\*", src_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(pattern)) return 0;
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    do {
        char src_child[512];
        char dst_child[512];
        int sn, dn;
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        sn = snprintf(src_child, sizeof(src_child), "%s\\%s", src_dir, fd.cFileName);
        dn = snprintf(dst_child, sizeof(dst_child), "%s\\%s", dst_dir, fd.cFileName);
        if (sn <= 0 || (size_t)sn >= sizeof(src_child) || dn <= 0 || (size_t)dn >= sizeof(dst_child)) {
            FindClose(hFind);
            return 0;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_directory_recursive(src_child, dst_child)) {
                FindClose(hFind);
                return 0;
            }
        } else {
            if (!CopyFileA(src_child, dst_child, FALSE)) {
                FindClose(hFind);
                return 0;
            }
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
    return 1;
}

/* SHOULD-FIX-6: Refuse truncated or errored reads so a partial manifest can never be parsed. */
static int read_entire_text_file(const char *path, char *buf, size_t cap)
{
    FILE *fp;
    size_t n;
    int extra;

    if (path == NULL || buf == NULL || cap < 2u) return 0;
    fp = fopen(path, "rb");
    if (fp == NULL) return 0;
    n = fread(buf, 1, cap - 1u, fp);
    if (ferror(fp)) {
        fclose(fp);
        return 0;
    }
    extra = fgetc(fp);
    fclose(fp);
    if (extra != EOF) return 0; /* File exceeded buffer capacity. */
    buf[n] = '\0';
    return 1;
}

static int write_entire_text_file(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    size_t len;
    if (fp == NULL) return 0;
    len = strlen(text);
    if (len > 0 && fwrite(text, 1, len, fp) != len) {
        fclose(fp);
        return 0;
    }
    fclose(fp);
    return 1;
}

/* ---- USB & Fixed-Disk Discovery (Pure Win32 IOCTLs, MUST-FIX-2, MUST-FIX-5) ------------------------------------ */

static int get_volume_disk_number(const char *drive_root)
{
    char vol_path[32];
    HANDLE h;
    STORAGE_DEVICE_NUMBER sdn;
    DWORD bytes = 0;

    if (!nagi_is_valid_drive_arg(drive_root)) return -1;
    snprintf(vol_path, sizeof(vol_path), "\\\\.\\%c:", drive_root[0]);
    h = CreateFileA(vol_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    ZeroMemory(&sdn, sizeof(sdn));
    if (!DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &sdn, sizeof(sdn), &bytes, NULL)) {
        CloseHandle(h);
        return -1;
    }
    CloseHandle(h);
    return (int)sdn.DeviceNumber;
}

static int find_usb_root(char *out_root, size_t cap)
{
    char c;
    for (c = 'C'; c <= 'Z'; c++) {
        char probe[128];
        snprintf(probe, sizeof(probe), "%c:\\nagi-usb\\nagi-usb.json", c);
        if (file_exists_a(probe)) {
            snprintf(out_root, cap, "%c:", c);
            return 1;
        }
    }
    return 0;
}

static int query_single_disk(int disk_num, int usb_disk_number, struct nagi_disk_info *out_info)
{
    char path[64];
    HANDLE h;
    STORAGE_PROPERTY_QUERY q;
    BYTE prop_buf[1024];
    DISK_GEOMETRY_EX geom;
    DWORD bytes = 0;

    if (disk_num < 0 || out_info == NULL) return 0;
    snprintf(path, sizeof(path), "\\\\.\\PhysicalDrive%d", disk_num);
    h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;

    ZeroMemory(out_info, sizeof(*out_info));
    out_info->disk_number = disk_num;
    out_info->is_boot_or_usb = (usb_disk_number >= 0 && disk_num == usb_disk_number) ? 1 : 0;

    ZeroMemory(&geom, sizeof(geom));
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geom, sizeof(geom), &bytes, NULL)) {
        out_info->size_bytes = (uint64_t)geom.DiskSize.QuadPart;
    }

    ZeroMemory(&q, sizeof(q));
    q.PropertyId = StorageDeviceProperty;
    q.QueryType = PropertyStandardQuery;
    ZeroMemory(prop_buf, sizeof(prop_buf));
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), prop_buf, sizeof(prop_buf) - 1u, &bytes, NULL) &&
        bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const STORAGE_DEVICE_DESCRIPTOR *desc = (const STORAGE_DEVICE_DESCRIPTOR *)prop_buf;
        /* MUST-FIX-5: Force NUL termination before reading ProductIdOffset string. */
        prop_buf[sizeof(prop_buf) - 1u] = '\0';
        out_info->property_ok = 1;
        out_info->bus_type = (uint32_t)desc->BusType;
        out_info->is_removable = desc->RemovableMedia ? 1 : 0;
        out_info->is_usb = (desc->BusType == BusTypeUsb) ? 1 : 0;
        if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < bytes) {
            snprintf(out_info->model, sizeof(out_info->model), "%s", (const char *)(prop_buf + desc->ProductIdOffset));
        }
    } else {
        /* MUST-FIX-2: Fail CLOSED when IOCTL_STORAGE_QUERY_PROPERTY fails. */
        out_info->property_ok = 0;
    }
    CloseHandle(h);

    if (out_info->model[0] == '\0') snprintf(out_info->model, sizeof(out_info->model), "Fixed Disk %d", disk_num);
    return 1;
}

static size_t enumerate_disks(int usb_disk_number, struct nagi_disk_info *out_disks, size_t max_disks)
{
    size_t count = 0;
    int i;
    for (i = 0; i < 32 && count < max_disks; i++) {
        struct nagi_disk_info info;
        if (query_single_disk(i, usb_disk_number, &info)) {
            out_disks[count++] = info;
        }
    }
    return count;
}

/* ---- LabConfig Escape Hatch (BLOCKER-6) ------------------------------------------------------------------------ */

/* Writes LabConfig bypass keys and returns so nagi-winpe.exe exits 0 and the parent setup.exe continues natively. */
static int write_labconfig_escape_hatch(void)
{
    HKEY hKey = NULL;
    DWORD one = 1u;

    printf("\nWriting LabConfig bypass values and returning to standard Windows Setup UI...\n");
    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\Setup\\LabConfig", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        fprintf(stderr, "ERROR: failed to create HKLM\\SYSTEM\\Setup\\LabConfig\n");
        return 0;
    }
    RegSetValueExA(hKey, "BypassTPMCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    RegSetValueExA(hKey, "BypassSecureBootCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    RegSetValueExA(hKey, "BypassRAMCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    RegSetValueExA(hKey, "BypassCPUCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    RegFlushKey(hKey);
    RegCloseKey(hKey);
    return 1;
}

/* ---- Offline Registry Injection (MUST-FIX-6) ------------------------------------------------------------------- */

static int unload_hive_checked(const char *hive_path)
{
    char cmd[256];
    DWORD exit_code = 1u;
    int attempt;

    snprintf(cmd, sizeof(cmd), "reg.exe unload %s", hive_path);
    for (attempt = 0; attempt < 5; attempt++) {
        if (run_command_capture(cmd, NULL, 0, &exit_code) && exit_code == 0) {
            return 1;
        }
        Sleep(500);
    }
    fprintf(stderr, "ERROR: reg.exe unload %s failed after retries (exit %lu)\n", hive_path, (unsigned long)exit_code);
    return 0;
}

static int inject_offline_registry(char win_letter, int stage_driver_runonce)
{
    char cmd[512];
    DWORD exit_code = 0;
    HKEY hKey = NULL;
    const char *setup_cmd = "\"C:\\amdgpu-wddm-setup\\setup.exe\"";
    DWORD one = 1u;
    int ok = 1;

    /* 1. SOFTWARE hive -> RunOnce\NagiDriverSetup (ONLY when driver setup.exe was actually staged: MUST-FIX-6). */
    if (stage_driver_runonce) {
        snprintf(cmd, sizeof(cmd), "reg.exe load HKLM\\NAGI_SW %c:\\Windows\\System32\\config\\SOFTWARE", win_letter);
        if (!run_command_capture(cmd, NULL, 0, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: failed to load offline SOFTWARE hive (exit %lu)\n", (unsigned long)exit_code);
            return 0;
        }
        if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "NAGI_SW\\Microsoft\\Windows\\CurrentVersion\\RunOnce",
                            0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
            if (RegSetValueExA(hKey, "NagiDriverSetup", 0, REG_SZ,
                               (const BYTE *)setup_cmd, (DWORD)(strlen(setup_cmd) + 1u)) != ERROR_SUCCESS) {
                ok = 0;
            }
            RegFlushKey(hKey);
            RegCloseKey(hKey);
        } else {
            ok = 0;
        }
        if (!unload_hive_checked("HKLM\\NAGI_SW")) return 0;
        if (!ok) {
            fprintf(stderr, "ERROR: failed to write offline RunOnce\\NagiDriverSetup\n");
            return 0;
        }
    }

    /* 2. SYSTEM hive -> ControlSet001\Control\BitLocker\PreventDeviceEncryption = 1 (always). */
    snprintf(cmd, sizeof(cmd), "reg.exe load HKLM\\NAGI_SYS %c:\\Windows\\System32\\config\\SYSTEM", win_letter);
    if (!run_command_capture(cmd, NULL, 0, &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: failed to load offline SYSTEM hive (exit %lu)\n", (unsigned long)exit_code);
        return 0;
    }
    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "NAGI_SYS\\ControlSet001\\Control\\BitLocker",
                        0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        if (RegSetValueExA(hKey, "PreventDeviceEncryption", 0, REG_DWORD,
                           (const BYTE *)&one, sizeof(one)) != ERROR_SUCCESS) {
            ok = 0;
        }
        RegFlushKey(hKey);
        RegCloseKey(hKey);
    } else {
        ok = 0;
    }
    if (!unload_hive_checked("HKLM\\NAGI_SYS")) return 0;
    if (!ok) {
        fprintf(stderr, "ERROR: failed to write offline PreventDeviceEncryption\n");
        return 0;
    }
    return 1;
}

static void flush_volume(char letter)
{
    char vol[32];
    HANDLE h;
    snprintf(vol, sizeof(vol), "\\\\.\\%c:", letter);
    h = CreateFileA(vol, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(h);
        CloseHandle(h);
    }
}

/* ---- Main Deploy Helpers --------------------------------------------------------------------------------------- */

static int stage_efi_and_cks_to_esp(const char *usb_root, char esp_letter, const struct nagi_manifest *manifest)
{
    char src_efi_dir[256];
    char dst_bc250[64];
    char dst_ci_active[96];
    char err[256];
    size_t i;

    snprintf(src_efi_dir, sizeof(src_efi_dir), "%s\\nagi-usb\\efi", usb_root);
    if (!nagi_verify_manifest_directory(src_efi_dir, manifest, err, sizeof(err))) {
        fprintf(stderr, "ERROR: source payload verification failed: %s\n", err);
        return 0;
    }
    snprintf(dst_bc250, sizeof(dst_bc250), "%c:\\EFI\\BC250", esp_letter);
    snprintf(dst_ci_active, sizeof(dst_ci_active), "%c:\\EFI\\Microsoft\\Boot\\CiPolicies\\Active", esp_letter);
    if (!ensure_dir_recursive(dst_bc250) || !ensure_dir_recursive(dst_ci_active)) {
        fprintf(stderr, "ERROR: failed to create ESP directories on %c:\n", esp_letter);
        return 0;
    }

    for (i = 0; i < manifest->file_count; i++) {
        char src_path[512];
        char dst_path[512];
        char actual_hex[65];
        uint64_t actual_bytes = 0;
        const struct nagi_manifest_file *ent = &manifest->files[i];

        snprintf(src_path, sizeof(src_path), "%s\\%s", src_efi_dir, ent->name);
        if (strcmp(ent->name, manifest->cks_policy) == 0) {
            snprintf(dst_path, sizeof(dst_path), "%s\\%s", dst_ci_active, ent->name);
        } else {
            snprintf(dst_path, sizeof(dst_path), "%s\\%s", dst_bc250, ent->name);
        }
        if (!CopyFileA(src_path, dst_path, FALSE)) {
            fprintf(stderr, "ERROR: failed to copy %s to %s\n", src_path, dst_path);
            return 0;
        }
        if (!nagi_sha256_file_ex(dst_path, actual_hex, &actual_bytes) ||
            actual_bytes != ent->bytes ||
            strcmp(actual_hex, ent->sha256_hex) != 0) {
            fprintf(stderr, "ERROR: post-copy SHA-256/size mismatch on %s\n", dst_path);
            return 0;
        }
    }
    return 1;
}

/* BLOCKER-1: Register permanent UEFI firmware entry in LIVE BCD store (NO /store). */
static int register_permanent_boot_entry(char esp_letter)
{
    char esp_drive[4];
    char cmd[512];
    char out[4096];
    char guid[64];
    DWORD exit_code = 0;

    snprintf(esp_drive, sizeof(esp_drive), "%c:", esp_letter);
    if (!nagi_build_bcdedit_copy_cmd(cmd, sizeof(cmd))) return 0;
    if (!run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit /copy {bootmgr} failed (exit %lu): %s\n", (unsigned long)exit_code, out);
        return 0;
    }
    if (!nagi_parse_bcd_guid(out, guid, sizeof(guid))) {
        fprintf(stderr, "ERROR: could not parse new boot entry GUID from bcdedit output: %s\n", out);
        return 0;
    }
    printf("Created UEFI boot entry %s (%s)\n", guid, NAGI_STAGE_BOOT_DESC);

    if (!nagi_build_bcdedit_set_device_cmd(guid, esp_drive, cmd, sizeof(cmd)) ||
        !run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit set device failed: %s\n", out);
        return 0;
    }
    if (!nagi_build_bcdedit_set_path_cmd(guid, cmd, sizeof(cmd)) ||
        !run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit set path failed: %s\n", out);
        return 0;
    }
    if (!nagi_build_bcdedit_displayorder_cmd(guid, cmd, sizeof(cmd)) ||
        !run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit set displayorder failed: %s\n", out);
        return 0;
    }
    return 1;
}

static void print_usage(void)
{
    printf("Usage: nagi-winpe.exe [--usb <X:>] [--unattended] [--disk <N>] [--index <N>] [--dry-run]\n");
}

int main(int argc, char **argv)
{
    char usb_root[16] = { 0 };
    int unattended = 0;
    int dry_run = 0;
    int req_disk = -1;
    int req_index = -1;
    int usb_disk_num = -1;
    struct nagi_disk_info all_disks[NAGI_MAX_DISKS];
    struct nagi_disk_info eligible_disks[NAGI_MAX_DISKS];
    struct nagi_disk_info chosen_disk_snap;
    size_t disk_count, eligible_count = 0, i;
    struct nagi_edition_info editions[NAGI_MAX_EDITIONS];
    size_t edition_count, supported_count = 0;
    char image_path[256] = { 0 };
    char swm_pattern[256] = { 0 };
    char manifest_path[256];
    char manifest_text[32768];
    struct nagi_manifest manifest;
    char err[256];
    int chosen_disk = -1;
    int chosen_index = -1;
    char esp_letter = 'S';
    char win_letter = 'W';

    ZeroMemory(&chosen_disk_snap, sizeof(chosen_disk_snap));

    for (i = 1; i < (size_t)argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--unattended") == 0) {
            unattended = 1;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--usb") == 0 && i + 1 < (size_t)argc) {
            const char *u = argv[++i];
            if (!nagi_is_valid_drive_arg(u)) {
                fprintf(stderr, "ERROR: --usb must be a drive letter like E: (got '%s')\n", u);
                return 2;
            }
            snprintf(usb_root, sizeof(usb_root), "%c:", (char)toupper((unsigned char)u[0]));
        } else if (strcmp(argv[i], "--disk") == 0 && i + 1 < (size_t)argc) {
            if (!nagi_parse_nonneg_int(argv[++i], &req_disk)) {
                fprintf(stderr, "ERROR: --disk must be a non-negative integer\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--index") == 0 && i + 1 < (size_t)argc) {
            if (!nagi_parse_nonneg_int(argv[++i], &req_index) || req_index <= 0) {
                fprintf(stderr, "ERROR: --index must be a positive integer\n");
                return 2;
            }
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            print_usage();
            return 2;
        }
    }

    printf("=== Nagi WinPE Windows 11 Deployer (BC-250 CKS + Secure Boot + TPM 2.0 + 8C/16T + IOMMU) ===\n");
    if (usb_root[0] == '\0' && !find_usb_root(usb_root, sizeof(usb_root))) {
        fprintf(stderr, "ERROR: could not locate USB volume containing \\nagi-usb\\nagi-usb.json\n");
        return 1;
    }
    printf("Installer USB volume: %s\n", usb_root);

    snprintf(manifest_path, sizeof(manifest_path), "%s\\nagi-usb\\nagi-usb.json", usb_root);
    if (!read_entire_text_file(manifest_path, manifest_text, sizeof(manifest_text)) ||
        !nagi_parse_manifest_json(manifest_text, &manifest, err, sizeof(err))) {
        fprintf(stderr, "ERROR: invalid %s: %s\n", manifest_path, err);
        return 1;
    }

    /* Locate install.swm / install.wim / install.esd on USB. */
    {
        char probe[256];
        snprintf(probe, sizeof(probe), "%s\\sources\\install.swm", usb_root);
        if (file_exists_a(probe)) {
            snprintf(image_path, sizeof(image_path), "%s", probe);
            snprintf(swm_pattern, sizeof(swm_pattern), "%s\\sources\\install*.swm", usb_root);
        } else {
            snprintf(probe, sizeof(probe), "%s\\sources\\install.wim", usb_root);
            if (file_exists_a(probe)) {
                snprintf(image_path, sizeof(image_path), "%s", probe);
            } else {
                snprintf(probe, sizeof(probe), "%s\\sources\\install.esd", usb_root);
                if (file_exists_a(probe)) {
                    snprintf(image_path, sizeof(image_path), "%s", probe);
                } else {
                    fprintf(stderr, "ERROR: no sources\\install.swm, install.wim, or install.esd found on %s\n", usb_root);
                    return 1;
                }
            }
        }
    }

    /* MUST-FIX-2: Fail CLOSED if we cannot identify which physical disk hosts the installer USB volume. */
    usb_disk_num = get_volume_disk_number(usb_root);
    if (usb_disk_num < 0) {
        fprintf(stderr, "ERROR: could not resolve physical disk number of installer USB %s (failing closed).\n", usb_root);
        return 1;
    }
    disk_count = enumerate_disks(usb_disk_num, all_disks, NAGI_MAX_DISKS);
    for (i = 0; i < disk_count; i++) {
        char why[128];
        if (nagi_is_eligible_target_disk(&all_disks[i], why, sizeof(why))) {
            eligible_disks[eligible_count++] = all_disks[i];
        }
    }
    if (eligible_count == 0) {
        fprintf(stderr, "ERROR: no eligible internal fixed disk found (USB, removable, and unknown buses are excluded).\n");
        return 1;
    }

    /* BLOCKER-5: Enumerate editions with /English and query /Index:<N> per edition for build_number + invariant Edition. */
    {
        char cmd[512];
        char dism_out[32768];
        DWORD exit_code = 0;
        snprintf(cmd, sizeof(cmd), "dism.exe /English /Get-WimInfo /WimFile:\"%s\"", image_path);
        if (!run_command_capture(cmd, dism_out, sizeof(dism_out), &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: dism /English /Get-WimInfo failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
        edition_count = nagi_parse_dism_wim_info(dism_out, editions, NAGI_MAX_EDITIONS);
        for (i = 0; i < edition_count; i++) {
            char idx_cmd[512];
            char idx_out[16384];
            DWORD idx_exit = 0;
            snprintf(idx_cmd, sizeof(idx_cmd), "dism.exe /English /Get-WimInfo /WimFile:\"%s\" /Index:%d",
                     image_path, editions[i].index);
            if (run_command_capture(idx_cmd, idx_out, sizeof(idx_out), &idx_exit) && idx_exit == 0) {
                nagi_parse_dism_index_details(idx_out, &editions[i]);
            }
            if (editions[i].cks_supported) supported_count++;
        }
    }

    if (supported_count == 0) {
        fprintf(stderr, "ERROR: no CKS-supported Windows 11 24H2+ (build >= 26100) edition found in %s.\n", image_path);
        fprintf(stderr, "Microsoft Custom Kernel Signers (CKS) requires Windows 11 Pro, Enterprise, Education, "
                        "Pro for Workstations, or IoT Enterprise (24H2 or newer). Windows 11 Home is not supported.\n");
        return 1;
    }

    if (unattended) {
        if (req_disk >= 0) {
            for (i = 0; i < eligible_count; i++) {
                if (eligible_disks[i].disk_number == req_disk) {
                    chosen_disk = req_disk;
                    chosen_disk_snap = eligible_disks[i];
                    break;
                }
            }
            if (chosen_disk < 0) {
                fprintf(stderr, "ERROR: requested --disk %d is not an eligible fixed internal disk.\n", req_disk);
                return 1;
            }
        } else if (eligible_count == 1) {
            chosen_disk = eligible_disks[0].disk_number;
            chosen_disk_snap = eligible_disks[0];
        } else {
            fprintf(stderr, "ERROR: multiple internal fixed disks present; specify --disk <N> in --unattended mode.\n");
            return 1;
        }

        if (req_index > 0) {
            for (i = 0; i < edition_count; i++) {
                if (editions[i].index == req_index) {
                    if (!editions[i].cks_supported) {
                        fprintf(stderr, "ERROR: edition index %d (%s) refused: %s\n",
                                editions[i].index, editions[i].name, editions[i].refusal);
                        return 1;
                    }
                    chosen_index = req_index;
                    break;
                }
            }
            if (chosen_index <= 0) {
                fprintf(stderr, "ERROR: edition index %d not found.\n", req_index);
                return 1;
            }
        } else {
            for (i = 0; i < edition_count; i++) {
                if (editions[i].cks_supported) { chosen_index = editions[i].index; break; }
            }
        }
    } else {
        char line[64];
        printf("\nAvailable internal fixed disks:\n");
        for (i = 0; i < eligible_count; i++) {
            double gib = (double)eligible_disks[i].size_bytes / (1024.0 * 1024.0 * 1024.0);
            printf("  [%d] Disk %d - %s (%.1f GiB)\n",
                   eligible_disks[i].disk_number, eligible_disks[i].disk_number, eligible_disks[i].model, gib);
        }
        printf("  [A] Escape hatch: write LabConfig bypass keys and continue to standard Windows Setup UI\n");
        printf("Select target disk number (or A): ");
        if (fgets(line, sizeof(line), stdin) == NULL) return 1;
        if ((line[0] == 'A' || line[0] == 'a') && (line[1] == '\0' || line[1] == '\r' || line[1] == '\n')) {
            /* BLOCKER-6: Write LabConfig and exit 0 cleanly so parent setup.exe proceeds to standard UI. */
            return write_labconfig_escape_hatch() ? 0 : 1;
        }
        if (!nagi_parse_nonneg_int(line, &chosen_disk)) {
            fprintf(stderr, "ERROR: invalid disk selection (expected a non-negative disk number or A).\n");
            return 1;
        }
        {
            int found = 0;
            for (i = 0; i < eligible_count; i++) {
                if (eligible_disks[i].disk_number == chosen_disk) {
                    chosen_disk_snap = eligible_disks[i];
                    found = 1;
                    break;
                }
            }
            if (!found) {
                fprintf(stderr, "ERROR: Disk %d is not an eligible internal fixed disk.\n", chosen_disk);
                return 1;
            }
        }

        printf("\nWindows editions in %s:\n", image_path);
        for (i = 0; i < edition_count; i++) {
            if (editions[i].cks_supported) {
                printf("  [%d] %s (build %u, SUPPORTED)\n", editions[i].index, editions[i].name, editions[i].build_number);
            } else {
                printf("  [%d] %s (build %u, REFUSED: unsupported by Microsoft CKS)\n",
                       editions[i].index, editions[i].name, editions[i].build_number);
            }
        }
        printf("Select supported edition index: ");
        if (fgets(line, sizeof(line), stdin) == NULL) return 1;
        if (!nagi_parse_nonneg_int(line, &chosen_index) || chosen_index <= 0) {
            fprintf(stderr, "ERROR: invalid edition index.\n");
            return 1;
        }
        {
            int ok_ed = 0;
            for (i = 0; i < edition_count; i++) {
                if (editions[i].index == chosen_index) {
                    if (!editions[i].cks_supported) {
                        fprintf(stderr, "ERROR: %s\n", editions[i].refusal);
                        return 1;
                    }
                    ok_ed = 1;
                    break;
                }
            }
            if (!ok_ed) {
                fprintf(stderr, "ERROR: edition index %d not found.\n", chosen_index);
                return 1;
            }
        }

        printf("\nWARNING: Disk %d (%s) will be completely erased and partitioned as GPT.\n",
               chosen_disk, chosen_disk_snap.model);
        printf("Type YES to confirm and begin installation: ");
        if (fgets(line, sizeof(line), stdin) == NULL || !nagi_is_exact_yes(line)) {
            printf("Cancelled by user.\n");
            return 0;
        }
    }

    /* SHOULD-FIX-3: Pick two unused drive letters (preferring S: and W: when free). */
    if (!nagi_pick_drive_letters((uint32_t)GetLogicalDrives(), &esp_letter, &win_letter)) {
        fprintf(stderr, "ERROR: could not find two free drive letters for ESP and Windows partitions.\n");
        return 1;
    }

    printf("\nTarget Disk: %d | Image Index: %d | ESP: %c: | Windows: %c: | DryRun: %s\n",
           chosen_disk, chosen_index, esp_letter, win_letter, dry_run ? "yes" : "no");
    if (dry_run) {
        char dp[1024], cmd[512], win_dir[32], apply_dir[16], esp_drv[8];
        snprintf(win_dir, sizeof(win_dir), "%c:\\Windows", win_letter);
        snprintf(apply_dir, sizeof(apply_dir), "%c:\\", win_letter);
        snprintf(esp_drv, sizeof(esp_drv), "%c:", esp_letter);
        nagi_build_diskpart_script(chosen_disk, esp_letter, win_letter, dp, sizeof(dp));
        printf("--- diskpart script ---\n%s", dp);
        nagi_build_dism_apply_cmd(image_path, chosen_index, swm_pattern, apply_dir, cmd, sizeof(cmd));
        printf("DISM: %s\n", cmd);
        nagi_build_bcdboot_cmd(win_dir, esp_drv, cmd, sizeof(cmd));
        printf("BCDBOOT: %s\n", cmd);
        printf("Dry-run complete. No disk writes performed.\n");
        return 0;
    }

    /* MUST-FIX-2: Re-verify target disk identity & eligibility right before diskpart.exe! */
    {
        struct nagi_disk_info fresh_disk;
        char why[128];
        if (!query_single_disk(chosen_disk, usb_disk_num, &fresh_disk) ||
            !nagi_disk_identity_matches(&chosen_disk_snap, &fresh_disk, why, sizeof(why))) {
            fprintf(stderr, "ERROR: pre-diskpart target disk verification failed: %s\n",
                    why[0] ? why : "disk became unavailable");
            return 1;
        }
    }

    /* 1. Partition target internal disk with diskpart using temp path from GetTempPathA. */
    {
        char dp_script[1024];
        char tmp_dir[MAX_PATH];
        char dp_path[MAX_PATH + 32];
        char cmd[MAX_PATH + 64];
        DWORD exit_code = 0;

        if (GetTempPathA((DWORD)sizeof(tmp_dir), tmp_dir) == 0) {
            snprintf(tmp_dir, sizeof(tmp_dir), "X:\\");
        }
        snprintf(dp_path, sizeof(dp_path), "%snagi-diskpart.txt", tmp_dir);
        if (!nagi_build_diskpart_script(chosen_disk, esp_letter, win_letter, dp_script, sizeof(dp_script)) ||
            !write_entire_text_file(dp_path, dp_script)) {
            fprintf(stderr, "ERROR: failed to prepare diskpart script\n");
            return 1;
        }
        snprintf(cmd, sizeof(cmd), "diskpart.exe /s \"%s\"", dp_path);
        printf("\n[1/7] Partitioning Disk %d (GPT: 300 MB ESP %c:, 16 MB MSR, Windows %c:, 1024 MB Recovery)...\n",
               chosen_disk, esp_letter, win_letter);
        if (!run_command_passthrough(cmd, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: diskpart failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
    }

    /* 2. Apply Windows image with DISM. */
    {
        char apply_dir[16];
        char cmd[512];
        DWORD exit_code = 0;
        snprintf(apply_dir, sizeof(apply_dir), "%c:\\", win_letter);
        if (!nagi_build_dism_apply_cmd(image_path, chosen_index, swm_pattern, apply_dir, cmd, sizeof(cmd))) {
            fprintf(stderr, "ERROR: failed to build dism apply command\n");
            return 1;
        }
        printf("\n[2/7] Applying Windows 11 image (Index %d)...\n", chosen_index);
        if (!run_command_passthrough(cmd, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: dism /Apply-Image failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
    }

    /* 3. Populate UEFI boot files with bcdboot. */
    {
        char win_dir[32], esp_drv[8], cmd[256];
        DWORD exit_code = 0;
        snprintf(win_dir, sizeof(win_dir), "%c:\\Windows", win_letter);
        snprintf(esp_drv, sizeof(esp_drv), "%c:", esp_letter);
        if (!nagi_build_bcdboot_cmd(win_dir, esp_drv, cmd, sizeof(cmd))) return 1;
        printf("\n[3/7] Creating UEFI boot files on %c:...\n", esp_letter);
        if (!run_command_passthrough(cmd, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: bcdboot failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
    }

    /* 4. Stage SHA-256-verified \EFI\BC250\* and CKS .cip policy BEFORE Boot #1. */
    printf("\n[4/7] Staging SHA-256-verified Nagi EFI stage, Secure Boot databases, and CKS policy...\n");
    if (!stage_efi_and_cks_to_esp(usb_root, esp_letter, &manifest)) return 1;

    /* 5. Register permanent UEFI "BC-250 EFI Stage" entry FIRST in live UEFI BootOrder. */
    printf("\n[5/7] Registering permanent UEFI '%s' boot entry first in BootOrder...\n", NAGI_STAGE_BOOT_DESC);
    if (!register_permanent_boot_entry(esp_letter)) return 1;

    /* 6. Stage driver package + offline PreventDeviceEncryption + conditional RunOnce/Desktop launcher. */
    printf("\n[6/7] Staging Nagi driver package and offline Windows settings...\n");
    {
        char src_drv[256];
        char dst_drv[64];
        char dst_setup[96];
        char desktop_dir[64];
        char desktop_file[128];
        char panther_xml[64];
        char desktop_cmd[512];
        int staged_driver_setup = 0;

        snprintf(src_drv, sizeof(src_drv), "%s\\nagi-usb\\amdgpu-wddm-setup", usb_root);
        snprintf(dst_drv, sizeof(dst_drv), "%c:\\amdgpu-wddm-setup", win_letter);
        snprintf(dst_setup, sizeof(dst_setup), "%c:\\amdgpu-wddm-setup\\setup.exe", win_letter);
        if (dir_exists_a(src_drv)) {
            if (!copy_directory_recursive(src_drv, dst_drv)) {
                fprintf(stderr, "ERROR: failed to copy %s to %s\n", src_drv, dst_drv);
                return 1;
            }
            staged_driver_setup = file_exists_a(dst_setup);
        }

        if (!inject_offline_registry(win_letter, staged_driver_setup)) return 1;

        if (staged_driver_setup) {
            snprintf(desktop_dir, sizeof(desktop_dir), "%c:\\Users\\Public\\Desktop", win_letter);
            snprintf(desktop_file, sizeof(desktop_file), "%s\\Install Nagi Driver.cmd", desktop_dir);
            ensure_dir_recursive(desktop_dir);
            if (nagi_build_desktop_cmd_text(desktop_cmd, sizeof(desktop_cmd))) {
                write_entire_text_file(desktop_file, desktop_cmd);
            }
        }
        /* Keep Windows\Panther\unattend.xml absent so OOBE runs natively. */
        snprintf(panther_xml, sizeof(panther_xml), "%c:\\Windows\\Panther\\unattend.xml", win_letter);
        if (file_exists_a(panther_xml)) {
            DeleteFileA(panther_xml);
        }
    }

    /* 7. Flush volumes and reboot via wpeutil. */
    printf("\n[7/7] Flushing volumes and restarting into Nagi EFI + Windows 11 OOBE...\n");
    flush_volume(esp_letter);
    flush_volume(win_letter);
    {
        DWORD exit_code = 0;
        run_command_passthrough("wpeutil.exe reboot", &exit_code);
    }
    return 0;
}
