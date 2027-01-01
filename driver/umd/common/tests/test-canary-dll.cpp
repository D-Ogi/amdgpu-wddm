// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static char g_marker_path[MAX_PATH] = {};

extern "C" __declspec(dllexport) void __cdecl canary_set_marker(const char* path) {
    lstrcpynA(g_marker_path, path, MAX_PATH);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_DETACH && reserved != nullptr && g_marker_path[0] != '\0') {
        HANDLE f = CreateFileA(g_marker_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            const char msg[] = "DETACH_RAN\n";
            DWORD written = 0;
            WriteFile(f, msg, sizeof(msg) - 1, &written, nullptr);
            CloseHandle(f);
        }
    }
    return TRUE;
}
