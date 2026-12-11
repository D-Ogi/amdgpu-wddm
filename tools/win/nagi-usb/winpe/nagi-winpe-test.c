/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Offline unit tests for nagi-winpe-core.c (edition CKS filter, fixed-disk filter, diskpart/dism/bcdboot/bcdedit
 * command builders, SHA-256 vectors, and nagi-usb.json manifest verification with positive and negative controls). */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS 1
#endif
#include "nagi-winpe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>

static int g_passed = 0;
static int g_failed = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        g_passed++;
    } else {
        g_failed++;
        printf("FAIL: %s\n", name);
    }
}

static void test_sha256_vectors(void)
{
    char hex[65];

    nagi_sha256_buffer((const uint8_t *)"", 0, hex);
    check(strcmp(hex, "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855") == 0,
          "SHA-256 empty vector");

    nagi_sha256_buffer((const uint8_t *)"abc", 3, hex);
    check(strcmp(hex, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") == 0,
          "SHA-256 'abc' vector");

    {
        const char *msg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        nagi_sha256_buffer((const uint8_t *)msg, strlen(msg), hex);
        check(strcmp(hex, "248D6A61D20638B8E5C026930C3E6039A33CE45964FF2167F6ECEDD419DB06C1") == 0,
              "SHA-256 multi-block vector");
    }
}

static void test_edition_cks_filter(void)
{
    char reason[256];

    check(nagi_is_cks_supported_edition("Windows 11 Pro", 26100u, reason, sizeof(reason)) == 1,
          "Pro 24H2 accepted");
    check(nagi_is_cks_supported_edition("Windows 11 Enterprise", 26200u, reason, sizeof(reason)) == 1,
          "Enterprise 25H2 accepted");
    check(nagi_is_cks_supported_edition("Windows 11 Education", 26100u, reason, sizeof(reason)) == 1,
          "Education accepted");
    check(nagi_is_cks_supported_edition("Windows 11 Pro for Workstations", 26100u, reason, sizeof(reason)) == 1,
          "Pro for Workstations accepted");
    check(nagi_is_cks_supported_edition("Windows 11 IoT Enterprise", 26100u, reason, sizeof(reason)) == 1,
          "IoT Enterprise accepted");

    check(nagi_is_cks_supported_edition("Windows 11 Home", 26100u, reason, sizeof(reason)) == 0 &&
          strstr(reason, "CKS") != NULL,
          "Home refused with CKS explanation");
    check(nagi_is_cks_supported_edition("Core", 26100u, reason, sizeof(reason)) == 0,
          "Core refused");
    check(nagi_is_cks_supported_edition("CoreSingleLanguage", 26100u, reason, sizeof(reason)) == 0,
          "CoreSingleLanguage refused");
    check(nagi_is_cks_supported_edition("CoreN", 26100u, reason, sizeof(reason)) == 0,
          "CoreN refused");
    check(nagi_is_cks_supported_edition("Windows 11 Pro", 22631u, reason, sizeof(reason)) == 0,
          "Windows 11 23H2 (build 22631) refused");
}

static void test_fixed_disk_filter(void)
{
    struct nagi_disk_info d;
    char reason[128];

    memset(&d, 0, sizeof(d));
    d.disk_number = 0;
    d.size_bytes = 512ULL * 1024ULL * 1024ULL * 1024ULL;
    d.bus_type = 17u; /* NVMe */
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "NVMe 512 GiB accepted");

    d.bus_type = 7u; /* USB */
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "USB bus refused");

    d.bus_type = 11u; /* SATA */
    d.is_usb = 1;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "is_usb flag refused");

    d.is_usb = 0;
    d.is_removable = 1;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "removable disk refused");

    d.is_removable = 0;
    d.is_boot_or_usb = 1;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "installer source disk refused");

    d.is_boot_or_usb = 0;
    d.size_bytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "8 GiB disk refused");
}

static void test_command_builders(void)
{
    char buf[1024];
    char guid[64];

    check(nagi_build_diskpart_script(0, buf, sizeof(buf)) == 1, "diskpart script built");
    check(strstr(buf, "select disk 0") != NULL &&
          strstr(buf, "convert gpt") != NULL &&
          strstr(buf, "create partition efi size=300") != NULL &&
          strstr(buf, "assign letter=S") != NULL &&
          strstr(buf, "create partition msr size=16") != NULL &&
          strstr(buf, "shrink minimum=1024") != NULL &&
          strstr(buf, "assign letter=W") != NULL &&
          strstr(buf, "label=\"Recovery\"") != NULL,
          "diskpart GPT layout contains ESP 300 MB S:, MSR 16 MB, Windows W:, Recovery 1024 MB");

    check(nagi_build_dism_apply_cmd("E:\\sources\\install.swm", 6, "E:\\sources\\install*.swm", "W:\\", buf, sizeof(buf)) == 1 &&
          strstr(buf, "/SWMFile:\"E:\\sources\\install*.swm\"") != NULL &&
          strstr(buf, "/Index:6") != NULL,
          "dism apply command for split SWM");

    check(nagi_build_dism_apply_cmd("E:\\sources\\install.wim", 3, NULL, "W:\\", buf, sizeof(buf)) == 1 &&
          strstr(buf, "/SWMFile:") == NULL,
          "dism apply command for single WIM");

    check(nagi_build_bcdboot_cmd("W:\\Windows", "S:", buf, sizeof(buf)) == 1 &&
          strcmp(buf, "bcdboot.exe \"W:\\Windows\" /s S: /f UEFI") == 0,
          "bcdboot command");

    check(nagi_parse_bcd_guid("The entry was successfully copied to {a1b2c3d4-1111-2222-3333-444455556666}.", guid, sizeof(guid)) == 1 &&
          strcmp(guid, "{a1b2c3d4-1111-2222-3333-444455556666}") == 0,
          "bcdedit GUID parsed");
    check(nagi_parse_bcd_guid("No guid here", guid, sizeof(guid)) == 0,
          "missing GUID refused");

    check(nagi_build_bcdedit_copy_cmd("S:\\EFI\\Microsoft\\Boot\\BCD", buf, sizeof(buf)) == 1 &&
          strstr(buf, "/copy {bootmgr} /d \"BC-250 EFI Stage\"") != NULL,
          "bcdedit copy command");
    check(nagi_build_bcdedit_set_device_cmd("S:\\EFI\\Microsoft\\Boot\\BCD", guid, "S:", buf, sizeof(buf)) == 1 &&
          strstr(buf, "device partition=S:") != NULL,
          "bcdedit set device command");
    check(nagi_build_bcdedit_set_path_cmd("S:\\EFI\\Microsoft\\Boot\\BCD", guid, buf, sizeof(buf)) == 1 &&
          strstr(buf, "path \\EFI\\BC250\\bc250-stage.efi") != NULL,
          "bcdedit set path command");
    check(nagi_build_bcdedit_displayorder_cmd("S:\\EFI\\Microsoft\\Boot\\BCD", guid, buf, sizeof(buf)) == 1 &&
          strstr(buf, "displayorder {a1b2c3d4-1111-2222-3333-444455556666} /addfirst") != NULL,
          "bcdedit displayorder /addfirst command");
}

static void test_dism_parser_and_manifest(const char *tmp_dir)
{
    const char *sample =
        "Details for image : E:\\sources\\install.wim\r\n"
        "Index : 1\r\n"
        "Name : Windows 11 Home\r\n"
        "Description : Windows 11 Home\r\n"
        "Index : 2\r\n"
        "Name : Windows 11 Pro\r\n"
        "Description : Windows 11 Pro\r\n";
    struct nagi_edition_info eds[8];
    size_t n = nagi_parse_dism_wim_info(sample, eds, 8);

    check(n == 2u, "parsed 2 editions from dism output");
    check(eds[0].index == 1 && eds[0].cks_supported == 0, "Home marked unsupported in dism parser");
    check(eds[1].index == 2 && eds[1].cks_supported == 1, "Pro marked supported in dism parser");

    /* Manifest positive and negative controls on disk. */
    {
        char efi_dir[512];
        char f1[512], f2[512];
        char h1[65], h2[65];
        char json[1024];
        char err[256];
        struct nagi_manifest m;
        FILE *fp;

        snprintf(efi_dir, sizeof(efi_dir), "%s\\efi-test", tmp_dir);
        _mkdir(efi_dir);
        snprintf(f1, sizeof(f1), "%s\\bc250-stage.cfg", efi_dir);
        snprintf(f2, sizeof(f2), "%s\\%s", efi_dir, NAGI_DEFAULT_CKS_POLICY);

        fp = fopen(f1, "wb");
        if (fp) { fputs("unlock=1\ntpm=1\n", fp); fclose(fp); }
        fp = fopen(f2, "wb");
        if (fp) { fputs("SIGNED_CIP_PAYLOAD", fp); fclose(fp); }

        check(nagi_sha256_file(f1, h1) == 1 && nagi_sha256_file(f2, h2) == 1, "sha256_file succeeds");

        snprintf(json, sizeof(json),
            "{\n"
            "  \"schema\": 1,\n"
            "  \"version\": \"39v5\",\n"
            "  \"cks_policy\": \"%s\",\n"
            "  \"files\": [\n"
            "    {\"name\": \"bc250-stage.cfg\", \"sha256\": \"%s\", \"bytes\": 15},\n"
            "    {\"name\": \"%s\", \"sha256\": \"%s\", \"bytes\": 18}\n"
            "  ]\n"
            "}\n",
            NAGI_DEFAULT_CKS_POLICY, h1, NAGI_DEFAULT_CKS_POLICY, h2);

        check(nagi_parse_manifest_json(json, &m, err, sizeof(err)) == 1 && m.file_count == 2u,
              "manifest JSON parsed cleanly");
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 1,
              "manifest directory verification passes on intact files");

        /* Negative control: corrupt one byte of bc250-stage.cfg -> must fail. */
        fp = fopen(f1, "wb");
        if (fp) { fputs("unlock=0\ntpm=1\n", fp); fclose(fp); }
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 0 &&
              strstr(err, "SHA-256 mismatch") != NULL,
              "manifest directory verification refuses tampered file");

        /* Negative control: path traversal in manifest JSON refused. */
        {
            const char *bad_json =
                "{\"schema\": 1, \"cks_policy\": \"{8DB63A71-EC1E-4EC2-B1CB-C1AA3FC32629}.cip\", "
                "\"files\": [{\"name\": \"..\\\\evil.efi\", \"sha256\": "
                "\"E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855\", \"bytes\": 1}]}";
            check(nagi_parse_manifest_json(bad_json, &m, err, sizeof(err)) == 0,
                  "manifest parser refuses path traversal");
        }
    }
}

int main(int argc, char **argv)
{
    const char *tmp_dir = (argc >= 2) ? argv[1] : ".";
    test_sha256_vectors();
    test_edition_cks_filter();
    test_fixed_disk_filter();
    test_command_builders();
    test_dism_parser_and_manifest(tmp_dir);
    printf("nagi-winpe-test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
