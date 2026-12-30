/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

extern "C" BOOL WINAPI _DllMainCRTStartup(HINSTANCE inst, DWORD reason, LPVOID reserved);

// Skip CRT atexit and static C++ destructors during process termination
// (reserved != nullptr) so loader-lock teardown cannot deadlock on a mutex or
// SRW lock held by a thread that ExitProcess already terminated. Explicit
// FreeLibrary (reserved == nullptr) still runs full CRT teardown.
extern "C" __declspec(safebuffers) BOOL WINAPI Bc250UmdDllEntry(
    HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH && reserved != nullptr)
        return TRUE;
    return _DllMainCRTStartup(inst, reason, reserved);
}
