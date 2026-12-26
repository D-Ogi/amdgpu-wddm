/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Offline unit tests for nagi-winpe-core.c covering all BLOCKER, MUST-FIX, and SHOULD-FIX invariants. */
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

static void test_strict_parsers(void)
{
    int v = -1;
    /* BLOCKER-3: strict integer and exact YES parsers. */
    check(nagi_parse_nonneg_int("0\r\n", &v) == 1 && v == 0, "parse '0' succeeds");
    check(nagi_parse_nonneg_int("  12  ", &v) == 1 && v == 12, "parse '  12  ' succeeds");
    check(nagi_parse_nonneg_int("", &v) == 0, "empty input refused (never maps to Disk 0)");
    check(nagi_parse_nonneg_int("\r\n", &v) == 0, "blank newline refused");
    check(nagi_parse_nonneg_int("q\n", &v) == 0, "'q' refused (never maps to Disk 0)");
    check(nagi_parse_nonneg_int("nvme0", &v) == 0, "'nvme0' refused");
    check(nagi_parse_nonneg_int("0abc", &v) == 0, "trailing garbage '0abc' refused");
    check(nagi_parse_nonneg_int("-1", &v) == 0, "negative '-1' refused");
    check(nagi_parse_nonneg_int("99999999999999999999", &v) == 0, "overflow integer refused");

    check(nagi_is_exact_yes("YES\r\n") == 1, "exact 'YES' accepted");
    check(nagi_is_exact_yes("  YES  \n") == 1, "trimmed 'YES' accepted");
    check(nagi_is_exact_yes("YESNO\n") == 0, "'YESNO' refused");
    check(nagi_is_exact_yes("yes\n") == 0, "lowercase 'yes' refused");
    check(nagi_is_exact_yes("") == 0, "empty confirmation refused");

    /* MUST-FIX-5: --usb drive argument validation. */
    check(nagi_is_valid_drive_arg("E:") == 1 && nagi_is_valid_drive_arg("d:") == 1, "valid drive args accepted");
    check(nagi_is_valid_drive_arg("E:\\") == 0 && nagi_is_valid_drive_arg("1:") == 0 && nagi_is_valid_drive_arg("E: & calc") == 0,
          "malformed --usb args refused");
}

static void test_edition_cks_filter(void)
{
    char reason[256];

    check(nagi_is_cks_supported_edition_ex("Windows 11 Pro", NULL, 26100u, reason, sizeof(reason)) == 1,
          "Pro 24H2 accepted");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Enterprise", NULL, 26200u, reason, sizeof(reason)) == 1,
          "Enterprise 25H2 accepted");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Education", NULL, 26100u, reason, sizeof(reason)) == 1,
          "Education accepted");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Pro for Workstations", NULL, 26100u, reason, sizeof(reason)) == 1,
          "Pro for Workstations accepted");
    check(nagi_is_cks_supported_edition_ex("Windows 11 IoT Enterprise", NULL, 26100u, reason, sizeof(reason)) == 1,
          "IoT Enterprise accepted");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Localized", "Professional", 26100u, reason, sizeof(reason)) == 1,
          "localized name accepted via invariant Edition=Professional");

    /* BLOCKER-5: fail closed on missing build (0) and < 26100. */
    check(nagi_is_cks_supported_edition_ex("Windows 11 Pro", NULL, 0u, reason, sizeof(reason)) == 0,
          "missing build (0) fails closed");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Pro", NULL, 22631u, reason, sizeof(reason)) == 0,
          "Windows 11 23H2 (build 22631) refused");
    check(nagi_is_cks_supported_edition_ex("Windows 11 Home", NULL, 26100u, reason, sizeof(reason)) == 0 &&
          strstr(reason, "CKS") != NULL,
          "Home refused with CKS explanation");
    check(nagi_is_cks_supported_edition_ex("Core", NULL, 26100u, reason, sizeof(reason)) == 0, "Core refused");
    check(nagi_is_cks_supported_edition_ex("CoreSingleLanguage", NULL, 26100u, reason, sizeof(reason)) == 0, "CoreSingleLanguage refused");
    check(nagi_is_cks_supported_edition_ex("CoreN", NULL, 26100u, reason, sizeof(reason)) == 0, "CoreN refused");
}

static void test_fixed_disk_allowlist(void)
{
    struct nagi_disk_info d, d2;
    char reason[128];

    memset(&d, 0, sizeof(d));
    d.disk_number = 0;
    d.size_bytes = 512ULL * 1024ULL * 1024ULL * 1024ULL;
    d.property_ok = 1;
    snprintf(d.model, sizeof(d.model), "Samsung 990 PRO");

    /* MUST-FIX-2: Explicit allowlist buses accepted. */
    d.bus_type = NAGI_BUS_NVME; check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "NVMe accepted");
    d.bus_type = NAGI_BUS_SATA; check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "SATA accepted");
    d.bus_type = NAGI_BUS_SAS;  check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "SAS accepted");
    d.bus_type = NAGI_BUS_ATA;  check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "ATA accepted");
    d.bus_type = NAGI_BUS_SCSI; check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "SCSI accepted");
    d.bus_type = NAGI_BUS_RAID; check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 1, "RAID accepted");

    /* Negative controls: USB, SD(12), MMC(13), FileBackedVirtual(15), Unknown(0), property_ok=0, removable, small. */
    d.bus_type = NAGI_BUS_USB; check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "USB bus refused");
    d.bus_type = 12u;          check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "SD bus refused");
    d.bus_type = 13u;          check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "MMC bus refused");
    d.bus_type = 15u;          check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "FileBacked virtual bus refused");
    d.bus_type = 0u;           check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "Unknown bus (0) refused");

    d.bus_type = NAGI_BUS_NVME;
    d.property_ok = 0;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "property_ok=0 fails closed");
    d.property_ok = 1;

    d.is_removable = 1;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "removable disk refused");
    d.is_removable = 0;

    d.is_boot_or_usb = 1;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "installer source disk refused");
    d.is_boot_or_usb = 0;

    d.size_bytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
    check(nagi_is_eligible_target_disk(&d, reason, sizeof(reason)) == 0, "8 GiB disk refused");
    d.size_bytes = 512ULL * 1024ULL * 1024ULL * 1024ULL;

    /* Pre-diskpart identity re-check. */
    d2 = d;
    check(nagi_disk_identity_matches(&d, &d2, reason, sizeof(reason)) == 1, "disk identity matches");
    d2.size_bytes = 256ULL * 1024ULL * 1024ULL * 1024ULL;
    check(nagi_disk_identity_matches(&d, &d2, reason, sizeof(reason)) == 0, "disk identity mismatch refused");
}

static void test_command_builders_and_letters(void)
{
    char buf[1024];
    char guid[64];
    char esp = 0, win = 0;

    /* SHOULD-FIX-3: Drive letter picker defaults to S/W when free, avoids collisions when taken. */
    check(nagi_pick_drive_letters(0u, &esp, &win) == 1 && esp == 'S' && win == 'W',
          "drive picker chooses S and W when free");
    check(nagi_pick_drive_letters((1u << ('S' - 'A')) | (1u << ('W' - 'A')), &esp, &win) == 1 &&
          esp != 'S' && esp != 'W' && win != 'S' && win != 'W' && esp != win,
          "drive picker avoids occupied S and W");

    check(nagi_build_diskpart_script(0, 'T', 'V', buf, sizeof(buf)) == 1, "diskpart script built");
    check(strstr(buf, "select disk 0") != NULL &&
          strstr(buf, "convert gpt") != NULL &&
          strstr(buf, "create partition efi size=300") != NULL &&
          strstr(buf, "assign letter=T") != NULL &&
          strstr(buf, "create partition msr size=16") != NULL &&
          strstr(buf, "shrink minimum=1024") != NULL &&
          strstr(buf, "assign letter=V") != NULL &&
          strstr(buf, "label=\"Recovery\"") != NULL,
          "diskpart GPT layout uses chosen ESP/Windows letters");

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
    check(nagi_parse_bcd_guid("No guid here", guid, sizeof(guid)) == 0, "missing GUID refused");

    /* BLOCKER-1: All bcdedit commands MUST target live firmware BCD store (ZERO /store!). */
    check(nagi_build_bcdedit_copy_cmd(buf, sizeof(buf)) == 1 &&
          strstr(buf, "/store") == NULL &&
          strcmp(buf, "bcdedit.exe /copy {bootmgr} /d \"BC-250 EFI Stage\"") == 0,
          "bcdedit copy command uses live BCD store (no /store)");
    check(nagi_build_bcdedit_set_device_cmd(guid, "S:", buf, sizeof(buf)) == 1 &&
          strstr(buf, "/store") == NULL &&
          strstr(buf, "device partition=S:") != NULL,
          "bcdedit set device command uses live BCD store (no /store)");
    check(nagi_build_bcdedit_set_path_cmd(guid, buf, sizeof(buf)) == 1 &&
          strstr(buf, "/store") == NULL &&
          strstr(buf, "path \\EFI\\BC250\\bc250-stage.efi") != NULL,
          "bcdedit set path command uses live BCD store (no /store)");
    check(nagi_build_bcdedit_displayorder_cmd(guid, buf, sizeof(buf)) == 1 &&
          strstr(buf, "/store") == NULL &&
          strstr(buf, "/set {fwbootmgr} displayorder {a1b2c3d4-1111-2222-3333-444455556666} /addfirst") != NULL,
          "bcdedit displayorder /addfirst targets live {fwbootmgr} (no /store)");
}

static void write_file_and_hash(const char *dir, const char *name, const char *content, char out_hex[65], uint64_t *out_len)
{
    char path[512];
    FILE *fp;
    snprintf(path, sizeof(path), "%s\\%s", dir, name);
    fp = fopen(path, "wb");
    if (fp) { fputs(content, fp); fclose(fp); }
    nagi_sha256_file_ex(path, out_hex, out_len);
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
    const char *idx1 = "Edition : Core\r\nVersion : 10.0.26100\r\n";
    const char *idx2_old = "Edition : Professional\r\nVersion : 10.0.22631\r\n";
    const char *idx2_new = "Edition : Professional\r\nVersion : 10.0.26100\r\n";
    struct nagi_edition_info eds[8];
    size_t n = nagi_parse_dism_wim_info(sample, eds, 8);

    check(n == 2u, "parsed 2 editions from dism output");
    /* Without /Index:N version query yet, build_number==0 -> fail closed! */
    check(eds[0].cks_supported == 0 && eds[1].cks_supported == 0,
          "dism summary without version fails closed until /Index:N populates build");
    nagi_parse_dism_index_details(idx1, &eds[0]);
    check(eds[0].cks_supported == 0 && eds[0].build_number == 26100u, "Home 26100 refused after /Index:1");
    nagi_parse_dism_index_details(idx2_old, &eds[1]);
    check(eds[1].cks_supported == 0 && eds[1].build_number == 22631u, "Pro 22631 refused after /Index:2");
    nagi_parse_dism_index_details(idx2_new, &eds[1]);
    check(eds[1].cks_supported == 1 && eds[1].build_number == 26100u, "Pro 26100 accepted after /Index:2");

    /* Complete manifest verification of the nine files, with a wrong size, a file that the manifest
       does not name and a tampered file as negative controls. The nine are the seven core files, the
       additional terms of the loader and the signed policy. */
    {
        static const char *const kNames[9] = {
            "bc250-stage.efi", "pk.esl", "kek.esl", "db.esl", "dbx.esl",
            "bc250-stage.cfg", "bc250-stage.json", "LICENSE-EFI-TPM.md", NAGI_DEFAULT_CKS_POLICY
        };
        char efi_dir[512];
        char hexes[9][65];
        uint64_t lens[9];
        char json[4096];
        char err[256];
        struct nagi_manifest m;
        size_t i, off = 0;

        snprintf(efi_dir, sizeof(efi_dir), "%s\\efi-test", tmp_dir);
        _mkdir(efi_dir);
        for (i = 0; i < 9; i++) {
            char body[64];
            snprintf(body, sizeof(body), "PAYLOAD_CONTENT_FOR_INDEX_%u", (unsigned)i);
            write_file_and_hash(efi_dir, kNames[i], body, hexes[i], &lens[i]);
        }

        off += (size_t)snprintf(json + off, sizeof(json) - off,
            "{\n  \"schema\": 1,\n  \"version\": \"39v5\",\n  \"cks_policy\": \"%s\",\n  \"files\": [\n",
            NAGI_DEFAULT_CKS_POLICY);
        for (i = 0; i < 9; i++) {
            off += (size_t)snprintf(json + off, sizeof(json) - off,
                "    {\"name\": \"%s\", \"sha256\": \"%s\", \"bytes\": %llu}%s\n",
                kNames[i], hexes[i], (unsigned long long)lens[i], (i + 1 < 9) ? "," : "");
        }
        snprintf(json + off, sizeof(json) - off, "  ]\n}\n");

        check(nagi_parse_manifest_json(json, &m, err, sizeof(err)) == 1 && m.file_count == 9u,
              "complete nine-file manifest JSON parsed cleanly");
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 1,
              "complete nine-file manifest verification passes on intact files");

        /* Negative control: wrong expected byte size refused. */
        m.files[0].bytes += 1u;
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 0 &&
              strstr(err, "byte length mismatch") != NULL,
              "manifest verification refuses byte-length mismatch");
        m.files[0].bytes -= 1u;

        /* Negative control: missing required file entry in manifest refused. */
        m.file_count = 8u; /* drops CKS policy entry */
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 0 &&
              strstr(err, "missing CKS policy entry") != NULL,
              "manifest verification refuses manifest missing CKS policy");

        /* The additional terms of the loader are a required entry: a payload that does not name them
           does not reach an ESP, because the reader of the medium would get no terms. */
        m.file_count = 7u; /* drops the terms of the loader and the CKS policy */
        check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 0 &&
              strstr(err, "LICENSE-EFI-TPM.md") != NULL,
              "manifest verification refuses a manifest without the additional terms of the loader");
        m.file_count = 9u;

        /* Negative control: tampered file content refused. */
        {
            char cfg_path[512];
            FILE *fp;
            snprintf(cfg_path, sizeof(cfg_path), "%s\\bc250-stage.cfg", efi_dir);
            fp = fopen(cfg_path, "wb");
            if (fp) { fputs("TAMPERED_CONTENT_SAME_LEN_5", fp); fclose(fp); }
            check(nagi_verify_manifest_directory(efi_dir, &m, err, sizeof(err)) == 0 &&
                  strstr(err, "SHA-256 mismatch") != NULL,
                  "manifest directory verification refuses tampered file");
        }

        /* Negative control: path traversal refused. */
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
    test_strict_parsers();
    test_edition_cks_filter();
    test_fixed_disk_allowlist();
    test_command_builders_and_letters();
    test_dism_parser_and_manifest(tmp_dir);
    printf("nagi-winpe-test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
