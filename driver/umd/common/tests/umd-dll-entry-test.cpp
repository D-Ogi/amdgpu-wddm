// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

typedef int (__cdecl *arm_fn)(HANDLE);
typedef int (__cdecl *touch_fn)(volatile LONG*);
typedef void (__cdecl *canary_fn)(const char*);

static int run_child_mode(const char* mode, const char* dll_path,
                          const char* canary_dll, const char* marker_path) {
    if (canary_dll && canary_dll[0] != '\0' && std::strcmp(canary_dll, "-") != 0) {
        HMODULE cmod = LoadLibraryA(canary_dll);
        if (!cmod) return 8;
        auto cfn = reinterpret_cast<canary_fn>(GetProcAddress(cmod, "canary_set_marker"));
        if (!cfn) return 9;
        cfn(marker_path);
    }
    HMODULE mod = LoadLibraryA(dll_path);
    if (!mod) {
        std::fprintf(stderr, "child: LoadLibraryA(%s) failed err=%lu\n", dll_path, GetLastError());
        return 10;
    }
    if (std::strcmp(mode, "child-real-exit") == 0) {
        ExitProcess(0);
    }
    const char* sym = nullptr;
    if (std::strcmp(mode, "child-etw-srwlock") == 0) sym = "test_etw_arm_srwlock";
    else if (std::strcmp(mode, "child-etw-unreg-wait") == 0) sym = "test_etw_arm_unreg_wait";
    else if (std::strcmp(mode, "child-mutex-lock") == 0) sym = "test_mutex_arm_lock";
    else if (std::strcmp(mode, "child-mutex-wait") == 0) sym = "test_mutex_arm_wait";
    else return 20;

    auto fn = reinterpret_cast<arm_fn>(GetProcAddress(mod, sym));
    if (!fn) return 11;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return 12;
    if (fn(ev) != 0) return 13;
    if (WaitForSingleObject(ev, 5000) != WAIT_OBJECT_0) return 14;
    ExitProcess(0);
}

static bool file_exists(const char* path) {
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static int run_parent_spawn(const char* self_exe, const char* child_mode, const char* dll_path,
                            const char* canary_dll, const char* marker_path,
                            DWORD timeout_ms, const char* expect) {
    if (marker_path && marker_path[0] != '\0' && std::strcmp(marker_path, "-") != 0) {
        DeleteFileA(marker_path);
    }
    char cmd[3072];
    std::snprintf(cmd, sizeof(cmd), "\"%s\" %s \"%s\" \"%s\" \"%s\"",
                  self_exe, child_mode, dll_path,
                  canary_dll ? canary_dll : "-",
                  marker_path ? marker_path : "-");
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    if (!CreateProcessA(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        std::printf("FAIL CreateProcessA err=%lu\n", GetLastError());
        return 1;
    }
    DWORD wr = WaitForSingleObject(pi.hProcess, timeout_ms);
    QueryPerformanceCounter(&t1);
    double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
    bool timed_out = (wr == WAIT_TIMEOUT);
    DWORD code = 999;
    if (timed_out) {
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 5000);
    } else {
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    bool canary_ran = (marker_path && std::strcmp(marker_path, "-") != 0)
                          ? file_exists(marker_path)
                          : false;
    if (timed_out) {
        std::printf("RESULT %s: WAIT_TIMEOUT (%.1f ms, terminated cleanly, canary_detach=%d)\n",
                    child_mode, ms, canary_ran ? 1 : 0);
    } else {
        std::printf("RESULT %s: EXIT=%lu (%.1f ms, canary_detach=%d)\n",
                    child_mode, code, ms, canary_ran ? 1 : 0);
    }

    if (std::strcmp(expect, "timeout") == 0)
        return (timed_out && !canary_ran) ? 0 : 2;
    if (std::strcmp(expect, "abort-or-timeout") == 0)
        return (!canary_ran) ? 0 : 3;
    if (std::strcmp(expect, "clean-with-canary") == 0)
        return (!timed_out && code == 0 && canary_ran) ? 0 : 4;
    if (std::strcmp(expect, "clean-exit") == 0)
        return (!timed_out && code == 0) ? 0 : 5;
    return 6;
}

static int run_freelibrary_cycles(const char* dll_path, const char* sym, int cycles) {
    volatile LONG total = 0;
    for (int i = 0; i < cycles; ++i) {
        volatile LONG count = 0;
        HMODULE mod = LoadLibraryA(dll_path);
        if (!mod) {
            std::printf("FAIL LoadLibraryA(%s) cycle %d err=%lu\n", dll_path, i, GetLastError());
            return 1;
        }
        auto fn = reinterpret_cast<touch_fn>(GetProcAddress(mod, sym));
        if (!fn) {
            std::printf("FAIL GetProcAddress(%s) cycle %d\n", sym, i);
            FreeLibrary(mod);
            return 2;
        }
        if (fn(&count) != 0) {
            std::printf("FAIL %s returned non-zero cycle %d\n", sym, i);
            FreeLibrary(mod);
            return 3;
        }
        if (!FreeLibrary(mod)) {
            std::printf("FAIL FreeLibrary cycle %d err=%lu\n", i, GetLastError());
            return 4;
        }
        if (count != 1) {
            std::printf("FAIL cycle %d expected teardown count=1, got %ld\n", i, count);
            return 5;
        }
        total += count;
    }
    std::printf("RESULT freelibrary (%s): %d/%d cycles OK (total=%ld)\n", sym, cycles, cycles, total);
    return 0;
}

static int run_real_dll_check(const char* self_exe, const char* dll_path, const char* export_name) {
    for (int i = 0; i < 3; ++i) {
        HMODULE mod = LoadLibraryA(dll_path);
        if (!mod) {
            std::printf("FAIL real LoadLibraryA(%s) cycle %d err=%lu\n", dll_path, i, GetLastError());
            return 1;
        }
        FARPROC proc = GetProcAddress(mod, export_name);
        if (!proc) {
            std::printf("FAIL real GetProcAddress(%s, %s) cycle %d\n", dll_path, export_name, i);
            FreeLibrary(mod);
            return 2;
        }
        if (!FreeLibrary(mod)) {
            std::printf("FAIL real FreeLibrary(%s) cycle %d err=%lu\n", dll_path, i, GetLastError());
            return 3;
        }
    }
    std::printf("RESULT real-load-free (%s): 3/3 cycles OK\n", export_name);
    return run_parent_spawn(self_exe, "child-real-exit", dll_path, "-", "-", 5000, "clean-exit");
}

int main(int argc, char** argv) {
    if (argc < 3) return 99;
    const char* mode = argv[1];
    if (std::strncmp(mode, "child-", 6) == 0) {
        const char* canary = (argc >= 4) ? argv[3] : "-";
        const char* marker = (argc >= 5) ? argv[4] : "-";
        return run_child_mode(mode, argv[2], canary, marker);
    }
    if (std::strcmp(mode, "spawn") == 0 && argc >= 8) {
        return run_parent_spawn(argv[0], argv[2], argv[3], argv[4], argv[5],
                                static_cast<DWORD>(std::strtoul(argv[6], nullptr, 10)), argv[7]);
    }
    if (std::strcmp(mode, "freelibrary") == 0 && argc >= 4) {
        return run_freelibrary_cycles(argv[2], argv[3], 3);
    }
    if (std::strcmp(mode, "real-dll") == 0 && argc >= 4) {
        return run_real_dll_check(argv[0], argv[2], argv[3]);
    }
    return 98;
}
