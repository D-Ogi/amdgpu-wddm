// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Device and interface fixtures shared by the CLI and reader host tests.
#include <cfgmgr32.h>
#include <cfg.h>
#include <setupapi.h>
static unsigned fakeCount = 1, fakeOff, fakeOther, fakeReverse, fakeIdOffset, fakeFailAt = ~0u;
static DWORD fakeIndex, fakeOpened;
static unsigned fakeTwoPaths, fakeStartedProblem, fakeStopped;
static BOOL FakeInstance(DWORD index, WCHAR *buffer, DWORD size)
{
    return swprintf_s(buffer, size, L"fake-%lu", index) > 0;
}
static CONFIGRET FakeNode(PULONG state, PULONG problem, DWORD index)
{
    *problem = (fakeOff & (1u << index)) ? 31u : 0u;
    *state = *problem ? DN_HAS_PROBLEM : DN_STARTED;
    if (fakeStartedProblem) *state |= DN_STARTED;
    if (fakeStopped) *state = 0;
    return CR_SUCCESS;
}
static CONFIGRET FakeInterface(WCHAR *buffer, ULONG size)
{
    if (fakeTwoPaths) {
        static const WCHAR paths[] = L"one\0two\0";
        if (size < sizeof(paths) / sizeof(WCHAR)) return CR_BUFFER_SMALL;
        memcpy(buffer, paths, sizeof(paths));
        return CR_SUCCESS;
    }
    fakeOpened = fakeIndex;
    return FakeInstance(fakeIndex, buffer, size) ? CR_SUCCESS : CR_BUFFER_SMALL;
}
static BOOL WINAPI FakeEnumInfo(HDEVINFO set, DWORD index, PSP_DEVINFO_DATA info)
{
    (void)set;
    if (index >= fakeCount || index == fakeFailAt) {
        SetLastError(index == fakeFailAt ? ERROR_INVALID_DATA : ERROR_NO_MORE_ITEMS);
        return FALSE;
    }
    fakeIndex = fakeReverse ? fakeCount - index - 1 : index;
    info->DevInst = fakeIndex;
    return TRUE;
}

static BOOL WINAPI FakeInstanceId(HDEVINFO set, PSP_DEVINFO_DATA info, PWSTR buffer, DWORD size, PDWORD needed)
{
    (void)set; (void)needed;
    return FakeInstance(info->DevInst, buffer, size);
}

#define CM_Get_DevNode_Status(s,p,i,f) FakeNode(s,p,i)
#define CM_Get_Device_Interface_ListW(g,i,b,n,f) FakeInterface(b,n)
#define SetupDiEnumDeviceInfo FakeEnumInfo
#define SetupDiGetDeviceInstanceIdW FakeInstanceId
