/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Standalone Win32 C WinPE deployer for the Nagi USB Windows 11 installer (docs/design/nagi-usb-installer.md).
 * Zero .NET or PowerShell dependency. Stages Nagi EFI, Secure Boot databases, CKS .cip policy, permanent
 * BootOrder entry, offline driver RunOnce, and PreventDeviceEncryption before Boot #1. */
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
    size_t total = 0;

    if (out_buf != NULL && out_cap > 0) out_buf[0] = '\0';
    if (out_exit != NULL) *out_exit = 1u;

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
    snprintf(cmd_mut, sizeof(cmd_mut), "%s", cmdline);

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

    if (out_exit != NULL) *out_exit = 1u;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    snprintf(cmd_mut, sizeof(cmd_mut), "%s", cmdline);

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
    size_t i, len;
    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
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

    if (!ensure_dir_recursive(dst_dir)) return 0;
    snprintf(pattern, sizeof(pattern), "%s\\*", src_dir);
    hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    do {
        char src_child[512];
        char dst_child[512];
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        snprintf(src_child, sizeof(src_child), "%s\\%s", src_dir, fd.cFileName);
        snprintf(dst_child, sizeof(dst_child), "%s\\%s", dst_dir, fd.cFileName);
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

static int read_entire_text_file(const char *path, char *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    size_t n;
    if (fp == NULL || cap == 0) return 0;
    n = fread(buf, 1, cap - 1u, fp);
    fclose(fp);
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

/* ---- USB & Fixed-Disk Discovery (Pure Win32 IOCTLs) ------------------------------------------------------------ */

static int get_volume_disk_number(const char *drive_root)
{
    char vol_path[32];
    HANDLE h;
    STORAGE_DEVICE_NUMBER sdn;
    DWORD bytes = 0;

    if (drive_root == NULL || strlen(drive_root) < 2u) return -1;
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

static size_t enumerate_disks(int usb_disk_number, struct nagi_disk_info *out_disks, size_t max_disks)
{
    size_t count = 0;
    int i;

    for (i = 0; i < 32 && count < max_disks; i++) {
        char path[64];
        HANDLE h;
        STORAGE_PROPERTY_QUERY q;
        BYTE prop_buf[1024];
        DISK_GEOMETRY_EX geom;
        DWORD bytes = 0;
        struct nagi_disk_info info;

        snprintf(path, sizeof(path), "\\\\.\\PhysicalDrive%d", i);
        h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;

        ZeroMemory(&info, sizeof(info));
        info.disk_number = i;
        info.is_boot_or_usb = (usb_disk_number >= 0 && i == usb_disk_number) ? 1 : 0;

        ZeroMemory(&geom, sizeof(geom));
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geom, sizeof(geom), &bytes, NULL)) {
            info.size_bytes = (uint64_t)geom.DiskSize.QuadPart;
        }

        ZeroMemory(&q, sizeof(q));
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        ZeroMemory(prop_buf, sizeof(prop_buf));
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), prop_buf, sizeof(prop_buf), &bytes, NULL)) {
            const STORAGE_DEVICE_DESCRIPTOR *desc = (const STORAGE_DEVICE_DESCRIPTOR *)prop_buf;
            info.bus_type = (uint32_t)desc->BusType;
            info.is_removable = desc->RemovableMedia ? 1 : 0;
            info.is_usb = (desc->BusType == BusTypeUsb) ? 1 : 0;
            if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < bytes) {
                snprintf(info.model, sizeof(info.model), "%s", (const char *)(prop_buf + desc->ProductIdOffset));
            }
        }
        CloseHandle(h);

        if (info.model[0] == '\0') snprintf(info.model, sizeof(info.model), "Fixed Disk %d", i);
        out_disks[count++] = info;
    }
    return count;
}

/* ---- LabConfig Escape Hatch ------------------------------------------------------------------------------------ */

static void launch_standard_windows_setup_fallback(void)
{
    HKEY hKey = NULL;
    DWORD one = 1u;
    DWORD exit_code = 0;

    printf("\nWriting LabConfig bypass values and starting standard Windows Setup...\n");
    if (RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\Setup\\LabConfig", 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        RegSetValueExA(hKey, "BypassTPMCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegSetValueExA(hKey, "BypassSecureBootCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegSetValueExA(hKey, "BypassRAMCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegSetValueExA(hKey, "BypassCPUCheck", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegCloseKey(hKey);
    }
    run_command_passthrough("X:\\sources\\setup.exe", &exit_code);
}

/* ---- Offline Registry Injection -------------------------------------------------------------------------------- */

static int inject_offline_registry(void)
{
    DWORD exit_code = 0;
    HKEY hKey = NULL;
    const char *setup_cmd = "\"C:\\amdgpu-wddm-setup\\setup.exe\"";
    DWORD one = 1u;
    int ok = 1;

    /* 1. SOFTWARE hive -> RunOnce\NagiDriverSetup */
    if (!run_command_capture("reg.exe load HKLM\\NAGI_SW W:\\Windows\\System32\\config\\SOFTWARE", NULL, 0, &exit_code) || exit_code != 0) {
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
    run_command_capture("reg.exe unload HKLM\\NAGI_SW", NULL, 0, &exit_code);
    if (!ok) {
        fprintf(stderr, "ERROR: failed to write offline RunOnce\\NagiDriverSetup\n");
        return 0;
    }

    /* 2. SYSTEM hive -> ControlSet001\Control\BitLocker\PreventDeviceEncryption = 1 */
    if (!run_command_capture("reg.exe load HKLM\\NAGI_SYS W:\\Windows\\System32\\config\\SYSTEM", NULL, 0, &exit_code) || exit_code != 0) {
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
    run_command_capture("reg.exe unload HKLM\\NAGI_SYS", NULL, 0, &exit_code);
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

/* ---- Main Deploy Flow ------------------------------------------------------------------------------------------ */

static int stage_efi_and_cks_to_esp(const char *usb_root, const struct nagi_manifest *manifest)
{
    char src_efi_dir[256];
    char err[256];
    size_t i;

    snprintf(src_efi_dir, sizeof(src_efi_dir), "%s\\nagi-usb\\efi", usb_root);
    if (!nagi_verify_manifest_directory(src_efi_dir, manifest, err, sizeof(err))) {
        fprintf(stderr, "ERROR: source payload verification failed: %s\n", err);
        return 0;
    }
    if (!ensure_dir_recursive("S:\\EFI\\BC250") ||
        !ensure_dir_recursive("S:\\EFI\\Microsoft\\Boot\\CiPolicies\\Active")) {
        fprintf(stderr, "ERROR: failed to create ESP directories on S:\n");
        return 0;
    }

    for (i = 0; i < manifest->file_count; i++) {
        char src_path[512];
        char dst_path[512];
        char actual_hex[65];
        const struct nagi_manifest_file *ent = &manifest->files[i];

        snprintf(src_path, sizeof(src_path), "%s\\%s", src_efi_dir, ent->name);
        if (strcmp(ent->name, manifest->cks_policy) == 0) {
            snprintf(dst_path, sizeof(dst_path), "S:\\EFI\\Microsoft\\Boot\\CiPolicies\\Active\\%s", ent->name);
        } else {
            snprintf(dst_path, sizeof(dst_path), "S:\\EFI\\BC250\\%s", ent->name);
        }
        if (!CopyFileA(src_path, dst_path, FALSE)) {
            fprintf(stderr, "ERROR: failed to copy %s to %s\n", src_path, dst_path);
            return 0;
        }
        if (!nagi_sha256_file(dst_path, actual_hex) || strcmp(actual_hex, ent->sha256_hex) != 0) {
            fprintf(stderr, "ERROR: post-copy SHA-256 mismatch on %s\n", dst_path);
            return 0;
        }
    }
    return 1;
}

static int register_permanent_boot_entry(void)
{
    const char *bcd_store = "S:\\EFI\\Microsoft\\Boot\\BCD";
    char cmd[512];
    char out[4096];
    char guid[64];
    DWORD exit_code = 0;

    if (!nagi_build_bcdedit_copy_cmd(bcd_store, cmd, sizeof(cmd))) return 0;
    if (!run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit /copy {bootmgr} failed (exit %lu): %s\n", (unsigned long)exit_code, out);
        return 0;
    }
    if (!nagi_parse_bcd_guid(out, guid, sizeof(guid))) {
        fprintf(stderr, "ERROR: could not parse new boot entry GUID from bcdedit output: %s\n", out);
        return 0;
    }
    printf("Created UEFI boot entry %s (%s)\n", guid, NAGI_STAGE_BOOT_DESC);

    if (!nagi_build_bcdedit_set_device_cmd(bcd_store, guid, "S:", cmd, sizeof(cmd)) ||
        !run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit set device failed: %s\n", out);
        return 0;
    }
    if (!nagi_build_bcdedit_set_path_cmd(bcd_store, guid, cmd, sizeof(cmd)) ||
        !run_command_capture(cmd, out, sizeof(out), &exit_code) || exit_code != 0) {
        fprintf(stderr, "ERROR: bcdedit set path failed: %s\n", out);
        return 0;
    }
    if (!nagi_build_bcdedit_displayorder_cmd(bcd_store, guid, cmd, sizeof(cmd)) ||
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

    for (i = 1; i < (size_t)argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--unattended") == 0) {
            unattended = 1;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--usb") == 0 && i + 1 < (size_t)argc) {
            snprintf(usb_root, sizeof(usb_root), "%.2s", argv[++i]);
        } else if (strcmp(argv[i], "--disk") == 0 && i + 1 < (size_t)argc) {
            req_disk = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--index") == 0 && i + 1 < (size_t)argc) {
            req_index = atoi(argv[++i]);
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

    /* Enumerate fixed internal disks (never USB/removable). */
    usb_disk_num = get_volume_disk_number(usb_root);
    disk_count = enumerate_disks(usb_disk_num, all_disks, NAGI_MAX_DISKS);
    for (i = 0; i < disk_count; i++) {
        char why[128];
        if (nagi_is_eligible_target_disk(&all_disks[i], why, sizeof(why))) {
            eligible_disks[eligible_count++] = all_disks[i];
        }
    }
    if (eligible_count == 0) {
        fprintf(stderr, "ERROR: no eligible internal fixed disk found (USB and removable disks are excluded).\n");
        return 1;
    }

    /* Enumerate Windows editions via dism /Get-WimInfo. */
    {
        char cmd[512];
        char dism_out[32768];
        DWORD exit_code = 0;
        snprintf(cmd, sizeof(cmd), "dism.exe /Get-WimInfo /WimFile:\"%s\"", image_path);
        if (!run_command_capture(cmd, dism_out, sizeof(dism_out), &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: dism /Get-WimInfo failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
        edition_count = nagi_parse_dism_wim_info(dism_out, editions, NAGI_MAX_EDITIONS);
        for (i = 0; i < edition_count; i++) {
            if (editions[i].cks_supported) supported_count++;
        }
    }

    if (supported_count == 0) {
        fprintf(stderr, "ERROR: no CKS-supported Windows 11 edition found in %s.\n", image_path);
        fprintf(stderr, "Microsoft Custom Kernel Signers (CKS) requires Windows 11 Pro, Enterprise, Education, "
                        "Pro for Workstations, or IoT Enterprise (24H2 or newer). Windows 11 Home is not supported.\n");
        return 1;
    }

    if (unattended) {
        if (req_disk >= 0) {
            for (i = 0; i < eligible_count; i++) {
                if (eligible_disks[i].disk_number == req_disk) { chosen_disk = req_disk; break; }
            }
            if (chosen_disk < 0) {
                fprintf(stderr, "ERROR: requested --disk %d is not an eligible fixed internal disk.\n", req_disk);
                return 1;
            }
        } else if (eligible_count == 1) {
            chosen_disk = eligible_disks[0].disk_number;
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
        printf("  [A] Escape hatch: write LabConfig bypass keys and start standard Windows Setup UI\n");
        printf("Select target disk number (or A): ");
        if (fgets(line, sizeof(line), stdin) == NULL) return 1;
        if (line[0] == 'A' || line[0] == 'a') {
            launch_standard_windows_setup_fallback();
            return 0;
        }
        chosen_disk = atoi(line);
        {
            int found = 0;
            for (i = 0; i < eligible_count; i++) {
                if (eligible_disks[i].disk_number == chosen_disk) { found = 1; break; }
            }
            if (!found) {
                fprintf(stderr, "ERROR: Disk %d is not an eligible internal fixed disk.\n", chosen_disk);
                return 1;
            }
        }

        printf("\nWindows editions in %s:\n", image_path);
        for (i = 0; i < edition_count; i++) {
            if (editions[i].cks_supported) {
                printf("  [%d] %s (SUPPORTED)\n", editions[i].index, editions[i].name);
            } else {
                printf("  [%d] %s (REFUSED: Home/unsupported by Microsoft CKS)\n", editions[i].index, editions[i].name);
            }
        }
        printf("Select supported edition index: ");
        if (fgets(line, sizeof(line), stdin) == NULL) return 1;
        chosen_index = atoi(line);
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
                fprintf(stderr, "ERROR: invalid edition index %d.\n", chosen_index);
                return 1;
            }
        }

        printf("\nWARNING: Disk %d will be completely erased and partitioned as GPT.\n", chosen_disk);
        printf("Type YES to confirm and begin installation: ");
        if (fgets(line, sizeof(line), stdin) == NULL || strncmp(line, "YES", 3) != 0) {
            printf("Cancelled by user.\n");
            return 0;
        }
    }

    printf("\nTarget Disk: %d | Image Index: %d | DryRun: %s\n", chosen_disk, chosen_index, dry_run ? "yes" : "no");
    if (dry_run) {
        char dp[1024], cmd[512];
        nagi_build_diskpart_script(chosen_disk, dp, sizeof(dp));
        printf("--- diskpart script ---\n%s", dp);
        nagi_build_dism_apply_cmd(image_path, chosen_index, swm_pattern, "W:\\", cmd, sizeof(cmd));
        printf("DISM: %s\n", cmd);
        nagi_build_bcdboot_cmd("W:\\Windows", "S:", cmd, sizeof(cmd));
        printf("BCDBOOT: %s\n", cmd);
        printf("Dry-run complete. No disk writes performed.\n");
        return 0;
    }

    /* 1. Partition target internal disk with diskpart. */
    {
        char dp_script[1024];
        const char *dp_path = "X:\\nagi-diskpart.txt";
        char cmd[256];
        DWORD exit_code = 0;

        if (!nagi_build_diskpart_script(chosen_disk, dp_script, sizeof(dp_script)) ||
            !write_entire_text_file(dp_path, dp_script)) {
            fprintf(stderr, "ERROR: failed to prepare diskpart script\n");
            return 1;
        }
        snprintf(cmd, sizeof(cmd), "diskpart.exe /s \"%s\"", dp_path);
        printf("\n[1/7] Partitioning Disk %d (GPT: 300 MB ESP S:, 16 MB MSR, Windows W:, 1024 MB Recovery)...\n", chosen_disk);
        if (!run_command_passthrough(cmd, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: diskpart failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
    }

    /* 2. Apply Windows image with DISM. */
    {
        char cmd[512];
        DWORD exit_code = 0;
        if (!nagi_build_dism_apply_cmd(image_path, chosen_index, swm_pattern, "W:\\", cmd, sizeof(cmd))) {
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
        char cmd[256];
        DWORD exit_code = 0;
        if (!nagi_build_bcdboot_cmd("W:\\Windows", "S:", cmd, sizeof(cmd))) return 1;
        printf("\n[3/7] Creating UEFI boot files on S:...\n");
        if (!run_command_passthrough(cmd, &exit_code) || exit_code != 0) {
            fprintf(stderr, "ERROR: bcdboot failed (exit %lu)\n", (unsigned long)exit_code);
            return 1;
        }
    }

    /* 4. Stage SHA-256-verified \EFI\BC250\* and CKS .cip policy BEFORE Boot #1. */
    printf("\n[4/7] Staging SHA-256-verified Nagi EFI stage, Secure Boot databases, and CKS policy...\n");
    if (!stage_efi_and_cks_to_esp(usb_root, &manifest)) return 1;

    /* 5. Register permanent UEFI "BC-250 EFI Stage" entry FIRST in BootOrder. */
    printf("\n[5/7] Registering permanent UEFI '%s' boot entry first in BootOrder...\n", NAGI_STAGE_BOOT_DESC);
    if (!register_permanent_boot_entry()) return 1;

    /* 6. Stage driver package + offline RunOnce + PreventDeviceEncryption + Desktop launcher. */
    printf("\n[6/7] Staging Nagi driver package and offline Windows settings...\n");
    {
        char src_drv[256];
        char desktop_cmd[512];
        snprintf(src_drv, sizeof(src_drv), "%s\\nagi-usb\\amdgpu-wddm-setup", usb_root);
        if (dir_exists_a(src_drv)) {
            if (!copy_directory_recursive(src_drv, "W:\\amdgpu-wddm-setup")) {
                fprintf(stderr, "ERROR: failed to copy %s to W:\\amdgpu-wddm-setup\n", src_drv);
                return 1;
            }
        }
        if (!inject_offline_registry()) return 1;
        ensure_dir_recursive("W:\\Users\\Public\\Desktop");
        if (nagi_build_desktop_cmd_text(desktop_cmd, sizeof(desktop_cmd))) {
            write_entire_text_file("W:\\Users\\Public\\Desktop\\Install Nagi Driver.cmd", desktop_cmd);
        }
        /* Keep W:\Windows\Panther\unattend.xml absent so OOBE runs natively. */
        if (file_exists_a("W:\\Windows\\Panther\\unattend.xml")) {
            DeleteFileA("W:\\Windows\\Panther\\unattend.xml");
        }
    }

    /* 7. Flush volumes and reboot via wpeutil. */
    printf("\n[7/7] Flushing volumes and restarting into Nagi EFI + Windows 11 OOBE...\n");
    flush_volume('S');
    flush_volume('W');
    {
        DWORD exit_code = 0;
        run_command_passthrough("wpeutil.exe reboot", &exit_code);
    }
    return 0;
}
