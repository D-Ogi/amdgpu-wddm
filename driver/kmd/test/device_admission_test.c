/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of the device admission by the PCI identity: device_admission.h, and the kernel function of
 * device_admission.c with stand-ins for the four kernel calls it makes. The runner puts the real source in at
 * ACTUAL_ADMISSION. A stand-in for a hardware access does not exist here, so an access would not compile. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <devpkey.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "device_admission.h"
#include "test/device_rows.h"

typedef LONG NTSTATUS;
typedef void* PDEVICE_OBJECT;
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0L
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define PASSIVE_LEVEL 0
#define POOL_FLAG_PAGED 0x100u
#define BC250_TAG 0u

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- the kernel calls ------------------------------------------------------------------------------------------ */
static UCHAR irql;
static BOOL poolFails;
static unsigned allocations, frees, queries, logs;
static NTSTATUS propertyStatus;
static DEVPROPTYPE propertyType;
static WCHAR property[512];
static ULONG propertyBytes;
static char lastLog[256];

static UCHAR KeGetCurrentIrql(void) { return irql; }
static void* PoolAllocate(size_t bytes) { allocations++; return poolFails ? NULL : calloc(1, bytes); }
static void PoolFree(void* p) { frees++; free(p); }
#define ExAllocatePool2(flags, bytes, tag) PoolAllocate(bytes)
#define ExFreePoolWithTag(p, tag) PoolFree(p)
static void GuardLog(const char* format, ...)
{
    va_list arguments;
    logs++;
    va_start(arguments, format);
    vsnprintf(lastLog, sizeof(lastLog), format, arguments);
    va_end(arguments);
}
static NTSTATUS IoGetDevicePropertyData(PDEVICE_OBJECT device, const DEVPROPKEY* key, LCID locale, ULONG flags,
                                        ULONG capacity, PVOID out, PULONG needed, DEVPROPTYPE* type)
{
    queries++;
    CHECK(device == (PDEVICE_OBJECT)1 && locale == LOCALE_NEUTRAL && flags == 0);
    CHECK(IsEqualGUID(&key->fmtid, &DEVPKEY_Device_HardwareIds.fmtid) && key->pid == DEVPKEY_Device_HardwareIds.pid);
    CHECK(capacity >= sizeof(property));
    *needed = propertyBytes;
    *type = propertyType;
    if (NT_SUCCESS(propertyStatus) && propertyBytes <= sizeof(property)) memcpy(out, property, propertyBytes);
    return propertyStatus;
}

/* ACTUAL_ADMISSION */

/* ---- the text of Windows --------------------------------------------------------------------------------------- */
/* The list of the PCI bus driver: the string and a shorter one behind it, each with its end, then the end of the
 * list. */
static void List(const WCHAR* first)
{
    static const WCHAR second[] = L"PCI\\VEN_1002&DEV_13FE";
    size_t n = wcslen(first);
    memset(property, 0, sizeof(property));
    memcpy(property, first, n * sizeof(WCHAR));
    memcpy(property + n + 1, second, sizeof(second));
    propertyBytes = (ULONG)((n + 1) * sizeof(WCHAR) + sizeof(second) + sizeof(WCHAR));
}
static void Reset(const WCHAR* first)
{
    irql = PASSIVE_LEVEL; poolFails = FALSE; allocations = frees = queries = logs = 0;
    propertyStatus = STATUS_SUCCESS; propertyType = DEVPROP_TYPE_STRING_LIST; lastLog[0] = 0;
    List(first);
}
static int Parses(const WCHAR* text, BC250_PCI_IDENTITY* id)
{
    return Bc250PciIdentityParse((const unsigned short*)text, (unsigned)wcslen(text) + 1, id);
}

static void TestParse(void)
{
    static const WCHAR* const bad[] = {
        L"", L"PCI", L"PCI\\VEN_1002&DEV_13FE", L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022",
        L"PCI\\VEN_1002&DEV_13FE&REV_00", L"PCI\\VEN_1002&DEV_13FE&CC_030000",
        L"PCI\\VEN_102&DEV_13FE&SUBSYS_00001022&REV_00", L"PCI\\VEN_1002&DEV_13FG&SUBSYS_00001022&REV_00",
        L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_0", L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_000",
        L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00\\3&11583659&0&08",      /* an instance ID is not a hardware ID */
        L"USB\\VID_1002&PID_13FE&SUBSYS_00001022&REV_00", L" PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00",
        L"PCI\\VEN_10020&DEV_13FE&SUBSYS_00001022&REV_00",
    };
    BC250_PCI_IDENTITY id;
    unsigned i;

    CHECK(Parses(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00", &id));
    CHECK(id.Vendor == 0x1002u && id.Device == 0x13FEu && id.Subsystem == 0x00001022u && id.Revision == 0u);
    CHECK(Parses(L"pci\\ven_1002&dev_15bf&subsys_381217aa&rev_04", &id));
    CHECK(id.Vendor == 0x1002u && id.Device == 0x15BFu && id.Subsystem == 0x381217AAu && id.Revision == 4u);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        memset(&id, 0x5A, sizeof(id));
        if (Parses(bad[i], &id)) { failures++; printf("FAIL accepted \"%ls\"\n", bad[i]); }
        CHECK(id.Vendor == 0x5A5A5A5Au && id.Revision == 0x5A5A5A5Au);          /* no half result */
    }
    /* The count of characters ends the text also when no terminator is in it: nothing behind it is read. */
    CHECK(!Bc250PciIdentityParse((const unsigned short*)L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00", 44u, &id));
    CHECK(!Bc250PciIdentityParse(NULL, 45u, &id));
}

static void TestDecision(void)
{
    static const BC250_DEVICE_PROFILE rows[] = {
        { 0x1002u, 0x13FEu, "one board", 0, BC250_IP_VERSION(10, 1, 3), BC250_IP_VERSION(5, 0, 1), BC250_DCN_2_01,
          2u, 2u, 5u, 24u, 40u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE, BC250_BUDGET_DISCRETE_SPLIT,
          BC250_CU_UNLOCK_NONE, 0u, 0ul, BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION, 0x381217AAu, 4u },
        { 0x1002u, 0x15BFu, "no procedure", 0, BC250_IP_VERSION(11, 0, 1), BC250_IP_VERSION(6, 0, 1), BC250_DCN_NONE,
          1u, 2u, 3u, 12u, 12u, BC250_PLATFORM_GENERIC_AMD, BC250_DISPLAY_NONE, BC250_BUDGET_UMA_UNIFIED,
          BC250_CU_UNLOCK_NONE, 0u, 0ul, 0u, 0u, 0u },
    };
    const BC250_DEVICE_PROFILE* row = rows;
    BC250_PCI_IDENTITY id = { 0x1002u, 0x13FEu, 0x381217AAu, 4u };

    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_ADMITTED && row == &rows[0]);
    id.Subsystem = 0x381317AAu; row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_OTHER_BOARD && row == NULL);
    id.Subsystem = 0x381217AAu; id.Revision = 5u; row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_OTHER_BOARD && row == NULL);
    id.Device = 0x15BFu; row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && row == NULL);
    id.Device = 0x744Cu; row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_NO_ROW && row == NULL);
    id.Device = 0x13FEu; id.Vendor = 0x10DEu; row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, &id, &row) == BC250_ADMISSION_NO_ROW && row == NULL);
    row = rows;
    CHECK(Bc250DeviceAdmitFrom(rows, 2u, NULL, &row) == BC250_ADMISSION_NO_IDENTITY && row == NULL);
}

/* The start programs the shader topology of the row. A row with the right block versions and one part of the topology
 * at zero does not start, whichever part it is. */
static void TestTopology(void)
{
    BC250_PCI_IDENTITY id = { 0x1002u, 0x13FEu, 0u, 0u };
    BC250_DEVICE_PROFILE whole, part;
    const BC250_DEVICE_PROFILE* row = DeviceRow(0x1002u, 0x13FEu);
    CHECK(row != NULL);
    if (!row) return;
    whole = *row;
    CHECK(Bc250DeviceAdmitFrom(&whole, 1u, &id, &row) == BC250_ADMISSION_ADMITTED && row == &whole);
    part = whole; part.ShaderEngines = 0u; row = &whole;
    CHECK(Bc250DeviceAdmitFrom(&part, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && row == NULL);
    part = whole; part.ShPerSe = 0u; row = &whole;
    CHECK(Bc250DeviceAdmitFrom(&part, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && row == NULL);
    part = whole; part.WgpsPerSa = 0u; row = &whole;
    CHECK(Bc250DeviceAdmitFrom(&part, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && row == NULL);
}

/* The table of the driver: every chip that the INF binds starts, on any board of it. A chip that has a name and no
 * measured block versions does not. */
static void TestTable(void)
{
    static const unsigned starts[] = { 0x13FEu, 0x13FCu, 0x13DBu, 0x13F9u, 0x13FAu, 0x13FBu };
    static const unsigned named[] = { 0x13DAu, 0x13DCu };
    const BC250_DEVICE_PROFILE* row;
    unsigned i;
    for (i = 0; i < sizeof(starts) / sizeof(starts[0]); i++) {
        BC250_PCI_IDENTITY id = { 0x1002u, 0u, 0x12345678u, 0xABu };
        id.Device = starts[i];
        CHECK(Bc250DeviceAdmit(&id, &row) == BC250_ADMISSION_ADMITTED && row && row->PciDevice == starts[i]);
    }
    for (i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        BC250_PCI_IDENTITY id = { 0x1002u, 0u, 0u, 0u };
        id.Device = named[i];
        CHECK(Bc250DeviceAdmit(&id, &row) == BC250_ADMISSION_NO_PROCEDURE && !row);
    }
    {
        /* Both release and lab builds admit the Phoenix row for the exact subsystem and revision. */
        BC250_PCI_IDENTITY id = { 0x1002u, 0x15BFu, 0x381217AAu, 0x04u };
        CHECK(Bc250DeviceAdmit(&id, &row) == BC250_ADMISSION_ADMITTED && row != NULL);
        if (row) {
            const BC250_DEVICE_PROFILE* const phxRow = row;
            CHECK(phxRow->PciDevice == 0x15BFu &&
                  phxRow->Inventory == BC250_INVENTORY_TABLE &&
                  Bc250StartProcedureOf(phxRow) == BC250_PROCEDURE_GC_11_0_1 &&
                  phxRow->DmaAddressBits == 44u && phxRow->DmaRemappingCapable == 1u &&
                  phxRow->DisplayRoute == BC250_DISPLAY_DIRECT_DCN &&
                  phxRow->CuUnlockPolicy == BC250_CU_UNLOCK_NONE &&
                  phxRow->GcVersion == BC250_IP_VERSION(11, 0, 1) &&
                  phxRow->SdmaVersion == BC250_IP_VERSION(6, 0, 1) &&
                  phxRow->DcnVersion == BC250_DCN_3_1_4 &&
                  phxRow->PlatformKind == BC250_PLATFORM_GENERIC_AMD);
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
            {
                /* Lab flavour: synthetic InventoryOnly capture row exercises the == 1 and INVENTORY_TABLE bounds. */
                BC250_DEVICE_PROFILE cap = *phxRow;
                BC250_DEVICE_PROFILE bad;
                cap.GcVersion = 0u; cap.SdmaVersion = 0u; cap.DcnVersion = BC250_DCN_NONE;
                cap.DisplayRoute = BC250_DISPLAY_NONE;
                cap.Inventory = BC250_INVENTORY_TABLE;
                cap.InventoryOnly = 1u;
                CHECK(Bc250StartProcedureOf(&cap) == BC250_PROCEDURE_NONE);
                CHECK(Bc250DeviceAdmitFrom(&cap, 1u, &id, &row) == BC250_ADMISSION_ADMITTED && row == &cap);
                bad = cap; bad.InventoryOnly = 0u;
                CHECK(Bc250DeviceAdmitFrom(&bad, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && !row);
                bad = cap; bad.InventoryOnly = 2u;
                CHECK(Bc250DeviceAdmitFrom(&bad, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && !row);
                bad = cap; bad.Inventory = BC250_INVENTORY_FIXED;
                CHECK(Bc250DeviceAdmitFrom(&bad, 1u, &id, &row) == BC250_ADMISSION_NO_PROCEDURE && !row);
            }
#endif
        }
        id.Subsystem = 0x381317AAu;
        CHECK(Bc250DeviceAdmit(&id, &row) == BC250_ADMISSION_OTHER_BOARD && !row);
        id.Subsystem = 0x381217AAu; id.Revision = 0x05u;
        CHECK(Bc250DeviceAdmit(&id, &row) == BC250_ADMISSION_OTHER_BOARD && !row);
    }
}

/* The driver takes the first row that matches. So of two rows that can take the same function the first one is the
 * narrower one: it has each condition of the other row and at least one more. Any other order hides a board. */
static int InOrder(const BC250_DEVICE_PROFILE* rows, unsigned count)
{
    unsigned i, j;
    for (i = 0; i < count; i++) for (j = i + 1; j < count; j++) {
        const BC250_DEVICE_PROFILE* first = &rows[i];
        const BC250_DEVICE_PROFILE* other = &rows[j];
        const unsigned both = first->MatchFlags & other->MatchFlags;
        if (first->PciVendor != other->PciVendor || first->PciDevice != other->PciDevice) continue;
        if ((both & BC250_MATCH_SUBSYSTEM) != 0u && first->Subsystem != other->Subsystem) continue;
        if ((both & BC250_MATCH_REVISION) != 0u && first->Revision != other->Revision) continue;
        if (both != other->MatchFlags || first->MatchFlags == other->MatchFlags) return 0;
    }
    return 1;
}
static BC250_DEVICE_PROFILE Row(USHORT device, unsigned flags, unsigned subsystem, unsigned revision)
{
    BC250_DEVICE_PROFILE row = { 0x1002u, 0u, "a row" };
    row.PciDevice = device; row.MatchFlags = flags; row.Subsystem = subsystem; row.Revision = revision;
    return row;
}
static int Pair(BC250_DEVICE_PROFILE first, BC250_DEVICE_PROFILE second)
{
    BC250_DEVICE_PROFILE rows[2];
    rows[0] = first; rows[1] = second;
    return InOrder(rows, 2u);
}
static void TestOrder(void)
{
    const BC250_DEVICE_PROFILE every = Row(0x15BFu, 0u, 0u, 0u);
    const BC250_DEVICE_PROFILE subsystem = Row(0x15BFu, BC250_MATCH_SUBSYSTEM, 0x381217AAu, 0u);
    const BC250_DEVICE_PROFILE revision = Row(0x15BFu, BC250_MATCH_REVISION, 0u, 4u);
    const BC250_DEVICE_PROFILE board = Row(0x15BFu, BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION, 0x381217AAu, 4u);

    CHECK(InOrder(g_Bc250DeviceProfiles, sizeof(g_Bc250DeviceProfiles) / sizeof(g_Bc250DeviceProfiles[0])));
    CHECK(Pair(board, subsystem) && Pair(board, revision) && Pair(board, every) && Pair(subsystem, every) && Pair(revision, every));
    CHECK(!Pair(subsystem, board)); CHECK(!Pair(revision, board)); CHECK(!Pair(every, board));
    CHECK(!Pair(every, subsystem)); CHECK(!Pair(every, revision));
    /* Both of these rows take a board with the subsystem of the one and the revision of the other: no order is right. */
    CHECK(!Pair(subsystem, revision)); CHECK(!Pair(revision, subsystem));
    CHECK(!Pair(board, board)); CHECK(!Pair(every, every));
    /* Rows without a common function stand in any order. */
    CHECK(Pair(subsystem, Row(0x15BFu, BC250_MATCH_SUBSYSTEM, 0x381317AAu, 0u)));
    CHECK(Pair(revision, Row(0x15BFu, BC250_MATCH_SUBSYSTEM | BC250_MATCH_REVISION, 0x381217AAu, 5u)));
    CHECK(Pair(every, Row(0x15C8u, BC250_MATCH_REVISION, 0u, 4u)) && Pair(every, Row(0x15C8u, 0u, 0u, 0u)));
}
static void Refused(const WCHAR* first, NTSTATUS status, PCWSTR step)
{
    const BC250_DEVICE_PROFILE* row = g_Bc250DeviceProfiles;
    PCWSTR refusal = NULL;
    if (first) List(first);
    CHECK(DeviceAdmit((PDEVICE_OBJECT)1, &row, &refusal) == status);
    CHECK(!row && refusal && !wcscmp(refusal, step));
    CHECK(allocations == frees + (poolFails ? 1u : 0u));
}

static void TestKernel(void)
{
    const BC250_DEVICE_PROFILE* row = NULL;
    PCWSTR refusal = L"stale";

    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00");
    CHECK(DeviceAdmit((PDEVICE_OBJECT)1, &row, &refusal) == STATUS_SUCCESS);
    CHECK(row == DeviceRow(0x1002u, 0x13FEu) && !refusal && queries == 1 && allocations == 1 && frees == 1);
    CHECK(logs == 1 && strstr(lastLog, "1002:13FE") && strstr(lastLog, "admitted"));

    /* Phoenix (1002:15BF) is admitted in both release and lab on the exact subsystem and revision;
     * other subsystems/revisions are refused at DeviceRowBoard, and unlisted devices at DeviceRow. */
    Reset(L"PCI\\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_04");
    CHECK(DeviceAdmit((PDEVICE_OBJECT)1, &row, &refusal) == STATUS_SUCCESS);
    CHECK(row == DeviceRow(0x1002u, 0x15BFu) && !refusal && row &&
          Bc250StartProcedureOf(row) == BC250_PROCEDURE_GC_11_0_1 &&
          queries == 1 && allocations == 1 && frees == 1);
    CHECK(logs == 1 && strstr(lastLog, "1002:15BF") && strstr(lastLog, "admitted"));
    Reset(L"PCI\\VEN_1002&DEV_15BF&SUBSYS_381317AA&REV_04");
    Refused(NULL, STATUS_NOT_SUPPORTED, L"DeviceRowBoard");
    Reset(L"PCI\\VEN_1002&DEV_15BF&SUBSYS_381217AA&REV_05");
    Refused(NULL, STATUS_NOT_SUPPORTED, L"DeviceRowBoard");
    Reset(L"PCI\\VEN_1002&DEV_744C&SUBSYS_00001002&REV_C8");
    Refused(NULL, STATUS_NOT_SUPPORTED, L"DeviceRow");
    CHECK(strstr(lastLog, "1002:744C") && strstr(lastLog, "DeviceRow") && !strstr(lastLog, "admitted"));
    Reset(L"PCI\\VEN_1002&DEV_13DA&SUBSYS_00000000&REV_00");
    Refused(NULL, STATUS_NOT_SUPPORTED, L"StartProcedure");
    Reset(L"PCI\\VEN_1002&DEV_13FE&REV_00");
    Refused(NULL, STATUS_NOT_SUPPORTED, L"HardwareIdFormat");

    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); propertyStatus = STATUS_BUFFER_TOO_SMALL;
    Refused(NULL, STATUS_BUFFER_TOO_SMALL, L"HardwareIds");
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); propertyType = DEVPROP_TYPE_STRING;
    Refused(NULL, STATUS_DEVICE_CONFIGURATION_ERROR, L"HardwareIds");
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); propertyBytes = 2048u;
    Refused(NULL, STATUS_DEVICE_CONFIGURATION_ERROR, L"HardwareIds");
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); propertyBytes = 0u;
    Refused(NULL, STATUS_NOT_SUPPORTED, L"HardwareIdFormat");
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); poolFails = TRUE;
    Refused(NULL, STATUS_INSUFFICIENT_RESOURCES, L"ExAllocatePool2"); CHECK(!queries);
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00"); irql = 2;
    Refused(NULL, STATUS_INVALID_DEVICE_STATE, L"DeviceAdmit"); CHECK(!queries && !allocations);
    Reset(L"PCI\\VEN_1002&DEV_13FE&SUBSYS_00001022&REV_00");
    CHECK(DeviceAdmit(NULL, &row, &refusal) == STATUS_INVALID_DEVICE_STATE && !row && !queries && !wcscmp(refusal, L"DeviceAdmit"));
}

int main(void)
{
    TestParse();
    TestDecision();
    TestTopology();
    TestTable();
    TestOrder();
    TestKernel();
    printf("device_admission_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
