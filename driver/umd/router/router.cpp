// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// bc250d3d_router.dll - D3D10/D3D11 UMD router for UserModeDriverName entries 1 and 2 (D3D10/D3D11 runtimes).
//
// Desktop (unchanged from router 5BBEB783): dwm.exe (and any HostedClients entry) goes to the hosted GPU UMD
// bc250d3d_zink.dll, or to the CPU UMD by the kill switch or the KMD switches. Applications (every other process) go
// to the application GPU UMD (the DXVK-based amdgpu_wddm_d3d11.dll) or to the CPU UMD by the AppRouter policy. The
// route is decided at every OpenAdapter10/OpenAdapter10_2 call from:
//
//   HKLM\SOFTWARE\amdgpu-wddm\DesktopRouter   (the GPU DWM kit's fixed interface; read for every process)
//     CpuUmdPath          REG_SZ     test loader only (BC250_ROUTER_TEST_LOADER_OVERRIDES); the shipped router
//                                    reads no UMD path and loads the CPU UMD beside this router
//                                    (32-bit router: CpuUmdPathWow, default bc250d3d.dll next to this DLL)
//     HostedUmdPath       REG_SZ     test loader only, as CpuUmdPath; the shipped router loads the hosted UMD
//                                    bc250d3d_zink.dll next to this DLL (32-bit router: HostedUmdPathWow)
//     DxvkUmdPath         REG_SZ     test loader only, as CpuUmdPath; the shipped router resolves
//                                    ../d3d11/<shell> beside this package's desktop folder, independent of AppRouter
//                                    (32-bit router: DxvkUmdPathWow)
//     DwmUseDxvk          REG_DWORD  desktop DXVK switch: non-zero routes dwm.exe and HostedClients on
//                                    OpenAdapter10_2 directly to the DXVK D3D11 UMD without the D3D11_1 front, with
//                                    fallback to bc250d3d_zink.dll and then bc250d3d.dll; 0 = off (hosted zink);
//                                    absent = kDwmUseDxvkDefault; any other type/size = invalid (fail safe to zink)
//     DwmForceCpu         REG_DWORD  kill switch: any value other than 0 (or any other type) sends every hosted
//                                    client to the CPU UMD; absent = 0
//     RequireKmdSwitches  REG_DWORD  0 = ignore the KMD desktop switches; absent, 1 or any other value = require
//                                    both of them
//     HostedClients       REG_MULTI_SZ  further image base names routed like dwm.exe (test clients)
//     RouteLogDirectory   REG_SZ     when set: one line per OpenAdapter call to route-<exe>-<pid>.log there
//     DirectFlipFront     REG_DWORD  M15.14: non-zero puts the D3D11_1 front (front-adapter.h) in front of the
//                                    hosted UMD on the desktop route, so that the operating system can ask
//                                    pfnCheckDirectFlipSupport. Absent = on from this release, because the
//                                    front is finished and rides the desktop; 0 = off, which is the router that
//                                    shipped, byte for byte, and is this feature's bisect switch; any other
//                                    value kind = invalid, which is also off
//     FrontWddm13         REG_DWORD  BD-223: the interface the front publishes besides D3D11_1. Absent = follow
//                                    (stays on D3D11_1: the legacy Zink front is permanently MPO-inert because
//                                    DXVK WDDM 2.9 is the sole MPO3 compositor); 1 = diagnostic override to publish
//                                    D3DWDDM1_3 and its DXGI1_3 table while keeping MPO caps inert (BD-198 S_OK);
//                                    0 = D3D11_1 front alone; any other value kind = 0. Read with DirectFlipFront
//                                    and only when the front is on; the front's own log names the level (installed ... level=)
//   HKLM\SOFTWARE\amdgpu-wddm\AppRouter      (applications only; never read for dwm.exe or a HostedClients entry)
//     Mode                REG_SZ     cpu | allowlist | gpu-default. Absent = cpu (the application kill switch); any
//                                    other string or value kind = invalid, which routes like cpu
//     GpuUmdPath          REG_SZ     test loader only, as CpuUmdPath; the shipped router loads
//                                    ../d3d11/<shell> beside this package's desktop folder.
//                                    Invalid explicit overrides refuse the GPU route (app-gpu-umd-unset).
//                                    (32-bit router: GpuUmdPathWow)
//     Allow               REG_MULTI_SZ  image base names routed to the GPU UMD in allowlist mode
//     Deny                REG_MULTI_SZ  image base names kept on the CPU UMD in both modes (Deny wins over Allow).
//                                    A Deny or Allow value that cannot be read (other kind, too long) makes the mode
//                                    invalid (fail safe: CPU).
//     RouteLogDirectory   REG_SZ     application route lines go there; absent = DesktopRouter's RouteLogDirectory
//   HKLM\SOFTWARE\amdgpu-wddm\Graphics and Graphics\Applications\<image>   (applications only; app-settings-core.h)
//     RenderOnCpu         REG_DWORD  1 = the CPU UMD (reason app-render-on-cpu), checked after the protected list
//                                    and before Deny; the environment variable AMDGPU_WDDM_RENDER_ON_CPU wins over
//                                    the application key, which wins over the global key. It adds to Deny, which
//                                    keeps working as before; 0 never moves an application off the CPU UMD.
//     ProtectedGpu        REG_DWORD  the logon images' GPU route. Absent or 1 = on:
//                                    LogonUI.exe, consent.exe, LockApp.exe and CredentialUIBroker.exe pass the
//                                    gates below and then follow Mode, Allow, Deny and RenderOnCpu like any image.
//                                    0 or any other value or kind = off: they stay on the CPU UMD (app-protected),
//                                    the router that shipped before, and this feature's bisect switch
//   Built in (router-policy.h ProtectedKindOf): winlogon.exe always stays on the CPU UMD (app-protected); it opens no
//   adapter. The four logon images take the application GPU UMD only when all gates are open, each with its reason:
//     desktop   Decide() would send dwm.exe to the hosted GPU UMD, and the session's desktop-route record does not
//               say the compositor ended on the CPU UMD                               (app-protected-desktop-cpu)
//     start     the kernel driver confirmed this start: UnconfirmedStarts 0 and GuardBoot\Confirmed 1, or the start
//               is the provisional first start of a boot after a confirmed one: UnconfirmedStarts 1 and no
//               GuardBoot\Confirmed, with a provisional record that the image can write (app-protected-unconfirmed)
//               and that is not off for this GPU UMD (app-protected-provisional-off; router-provisional.h)
//     latch     router-latch.h: no GPU process of the image ended without a clean exit in this boot
//               (app-protected-faulted), no adapter restart after the latch base (app-protected-reset), and for
//               LogonUI.exe and consent.exe a store that can be written (app-protected-unlatched)
//   The route line ends with protected=<word>: no, off, or the state of the gates
//   (desktop:..,start:..,latch:..,prov:<state>/<offcount>/<since>/<action>,armed:N; latch:unread when the start
//   gate was closed; router-provisional.h).
//   HKLM\SOFTWARE\amdgpu-wddm\ProtectedStart   Pending, Off   REG_SZ, the provisional record (router-provisional.h)
//   OpenAdapter10 always goes to the CPU UMD: the application GPU UMD
//   exports OpenAdapter10_2 only. The Direct3D 10.0 runtime of Windows 11 does not call OpenAdapter10 when
//   OpenAdapter10_2 is exported: it opens this router through OpenAdapter10_2 and creates a D3D11-family device,
//   so a D3D10.0 application takes the AppRouter decision like a D3D11 one (BD-081, measured 2026-10-07).
//   Shared service state through driver/state/client.h
//     InteropLastState    REG_DWORD, KMD 0.7.181 and later (driver/kmd/interop.c InteropStart): effective bits |
//                         requested bits << 8, written at every full adapter start. Both switches count as on
//                         when the effective bits 1 (EnableGpuPresentBlit) and 2 (EnableCddDwmInterop) are both
//                         set: the start-latched state, after the KMD's own closes (invalid setting, unclean boot,
//                         registry failure). Present but not a REG_DWORD: off.
//     EnableGpuPresentBlit, EnableCddDwmInterop   REG_DWORD, read only when InteropLastState is absent (KMD 0.7.180
//                         and earlier, whose wddm.c latched "value == 1" at adapter start): each on only when 1.
//     UnconfirmedStarts, GuardBoot\Confirmed, HangRecovery\AdapterRestarts   REG_DWORD, read for the logon images
//                         only (router-state.h ReadRouterStartState)
//
// Process-name test: the base name of GetModuleFileNameW(NULL) compared case-insensitively with "dwm.exe" (and
// with each HostedClients, Allow and Deny entry). A failed GPU load or a failed GPU OpenAdapter (hosted UMD for the
// desktop, application GPU UMD for applications) falls back to the CPU UMD with the caller's arguments restored, so
// a broken GPU path leaves the process on the CPU UMD; the route line says fallback=1 with the GPU HRESULT. A failure
// after OpenAdapter (CreateDevice, the engine or ICD load inside the GPU UMD) cannot be re-routed: the runtime has
// already negotiated the adapter's caps with the GPU UMD. Modules are loaded once per path and never unloaded
// (adapters opened through them may outlive any call here). Every decision is also sent to OutputDebugString (one
// line per OpenAdapter call). The desktop line is byte-compatible with router 5BBEB783 (the kit parses it).
//
// M15.14: in dwm.exe every desktop decision is also written to the session's desktop-route record
// (driver/contract/bc250_desktop_route.h): gpu, cpu-kill-switch, cpu-switches-off or cpu-fallback. The application
// shells read it before they ask for a scan-out primary, because the CPU compositor cannot read one, and a fallback
// to the CPU UMD is visible nowhere else. A HostedClients entry writes nothing: it is a test client, and its route
// is not the compositor's.

#include <windows.h>
#pragma warning(push)
#pragma warning(disable:4201)
#define D3D10DDI_MINOR_HEADER_VERSION 2
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d10umddi.h>
#pragma warning(pop)
#include <cstdio>
#include <cwchar>
#include "router-policy.h"
#include "router-state.h"
#include "router-latch.h"
#include "router-provisional.h"
#include "router-identity.h"
#include "front-adapter.h"
#include "router-compositor.h"
#include "../app-settings/app-settings-core.h"
#include "../../contract/bc250_desktop_route.h"
#include "../../contract/amdgpu_driver_package.h"

#pragma comment(lib, "advapi32.lib")

using namespace bc250router;

// Only the test loader overrides read the UMD path values; the shipped router takes its UMDs from the package.
#ifdef _WIN64
#ifdef BC250_ROUTER_TEST_LOADER_OVERRIDES
static const wchar_t CpuUmdPathValue[] = L"CpuUmdPath";
static const wchar_t HostedUmdPathValue[] = L"HostedUmdPath";
static const wchar_t DxvkUmdPathValue[] = L"DxvkUmdPath";
static const wchar_t GpuUmdPathValue[] = L"GpuUmdPath";
#endif
static const REGSAM RegistryView = 0;
#else
// The 32-bit router (UserModeDriverNameWow, BD-064) reads the same keys and the same policy values as the 64-bit
// one: KEY_WOW64_64KEY keeps HKLM\SOFTWARE from being redirected to WOW6432Node, so Mode, Allow, Deny, DwmForceCpu
// and the rest have one copy for both. Only the UMD paths differ, because a 32-bit process needs 32-bit UMDs:
// CpuUmdPathWow, HostedUmdPathWow, DxvkUmdPathWow and GpuUmdPathWow. An absent CpuUmdPathWow means bc250d3d.dll next
// to this DLL (there is no lab path to default to); an absent HostedUmdPathWow means bc250d3d_zink.dll next to this
// DLL, as in the 64-bit router. DWM is a 64-bit process, so the hosted route serves only 32-bit HostedClients entries.
#ifdef BC250_ROUTER_TEST_LOADER_OVERRIDES
static const wchar_t CpuUmdPathValue[] = L"CpuUmdPathWow";
static const wchar_t HostedUmdPathValue[] = L"HostedUmdPathWow";
static const wchar_t DxvkUmdPathValue[] = L"DxvkUmdPathWow";
static const wchar_t GpuUmdPathValue[] = L"GpuUmdPathWow";
#endif
static const REGSAM RegistryView = KEY_WOW64_64KEY;
#endif
static const wchar_t RouterKey[] = L"SOFTWARE\\amdgpu-wddm\\DesktopRouter";
static const wchar_t AppRouterKey[] = L"SOFTWARE\\amdgpu-wddm\\AppRouter";
static const wchar_t DefaultCpuUmdFile[] = AMDGPU_CPU_UMD_FILE;
static const wchar_t HostedUmdFile[] = AMDGPU_HOSTED_UMD_FILE;
static const size_t PathChars = 1024;
static const DWORD ClientsBytes = 4096;
static const DWORD AppListBytes = 16384;

// The DirectFlipFront request. An absent value means Requested from this release: the front is a finished
// feature and rides the desktop on, with the value 0 as the one switch that puts the shipped router back (the
// project's release rule). Off is the router that shipped: no front, no raised DDI, nothing to
// roll back. A value of another kind is Invalid and is still treated as off, because a desktop that cannot read
// its own switch must take the route that needs nothing of this release.
enum class Front { Off, Requested, Invalid };

// The DwmUseDxvk switch. Absent takes kDwmUseDxvkDefault; wrong type/size is Invalid and fails safe to zink.
enum class DwmDxvk { Off, On, Invalid };

struct Config {
    wchar_t cpu[PathChars];
    const char *cpu_source;
    wchar_t hosted[PathChars];
    const char *hosted_source;
    wchar_t dxvk[PathChars];
    const char *dxvk_source;
    wchar_t clients[ClientsBytes / sizeof(wchar_t)];
    wchar_t log_directory[PathChars];
    DWORD force_cpu, require_switches;
    bool blit_on, interop_on;
    const char *switch_source; // "latched" (InteropLastState), "settings" (older KMD), "latched-invalid", "unreadable"
    Front front;
    bc250front::FrontWddm13 wddm13;
    DwmDxvk dwm_dxvk;
};

// The application policy (AppRouter key), read only for processes the desktop decision does not route.
struct AppConfig {
    AppMode mode;
    const char *mode_source;     // "absent", "registry", "registry-invalid", "list-invalid", "key-absent"
    wchar_t gpu[PathChars];
    const char *gpu_source;      // "registry", "registry-invalid", "absent"
    wchar_t allow[AppListBytes / sizeof(wchar_t)];
    wchar_t deny[AppListBytes / sizeof(wchar_t)];
    wchar_t log_directory[PathChars];
    bool protected_gpu;          // ProtectedGpu absent or 1
};

static bool IsAbsolute(const wchar_t *p)
{
    return ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' && p[2] == L'\\';
}

// A value of the wanted type that fits; false for absent, other type or too large.
static bool ReadString(HKEY key, const wchar_t *name, wchar_t *out, size_t chars)
{
    DWORD bytes = (DWORD)(chars * sizeof(wchar_t));
    out[0] = 0;
    LSTATUS s = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, out, &bytes);
    if (s != ERROR_SUCCESS) out[0] = 0;
    return s == ERROR_SUCCESS && out[0];
}

enum class Dword { Absent, Value, Other };
static Dword ReadDword(HKEY key, const wchar_t *name, DWORD *value)
{
    DWORD bytes = sizeof(*value), type = 0;
    *value = 0;
    LSTATUS s = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)value, &bytes);
    if (s == ERROR_FILE_NOT_FOUND) return Dword::Absent;
    if (s == ERROR_SUCCESS && type == REG_DWORD && bytes == sizeof(*value)) return Dword::Value;
    *value = 0;
    return Dword::Other;
}

// Absent, a value of the kind that fits (stored in out, NUL-terminated; a multi-string also double-NUL-terminated),
// or anything else (other kind, too long, unreadable). out is empty unless Value.
enum class Text { Absent, Value, Other };
static Text ReadText(HKEY key, const wchar_t *name, DWORD flags, wchar_t *out, DWORD bytes)
{
    const DWORD chars = bytes / sizeof(wchar_t);
    ZeroMemory(out, bytes);
    DWORD size = bytes - 2 * sizeof(wchar_t); // keep two terminating NULs whatever the stored data holds
    LSTATUS s = RegGetValueW(key, nullptr, name, flags, nullptr, out, &size);
    out[chars - 1] = out[chars - 2] = 0;
    if (s == ERROR_FILE_NOT_FOUND) return Text::Absent;
    if (s == ERROR_SUCCESS) return Text::Value;
    ZeroMemory(out, bytes);
    return Text::Other;
}

static void ModuleDirectory(wchar_t *out, size_t chars)
{
    HMODULE self = nullptr;
    out[0] = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&ModuleDirectory, &self)) return;
    DWORD n = GetModuleFileNameW(self, out, (DWORD)chars);
    wchar_t *slash = n && n < chars ? wcsrchr(out, L'\\') : nullptr;
    if (slash) *slash = 0; else out[0] = 0;
}

static void ReadConfig(Config *c)
{
    ZeroMemory(c, sizeof(*c));
    c->require_switches = 1;
    // An absent key has the defaults of absent values (BD-274). The installer writes the key in its second phase,
    // after DWM has loaded the router, so the first start after an install has no key.
    c->front = Front::Requested;
    c->wddm13 = bc250front::FrontWddm13::Follow;
    c->dwm_dxvk = kDwmUseDxvkDefault ? DwmDxvk::On : DwmDxvk::Off;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, RouterKey, 0, KEY_QUERY_VALUE | RegistryView, &key) == ERROR_SUCCESS) {
#ifdef BC250_ROUTER_TEST_LOADER_OVERRIDES
        if (ReadString(key, CpuUmdPathValue, c->cpu, PathChars) && IsAbsolute(c->cpu)) c->cpu_source = "registry";
        else c->cpu[0] = 0;
        if (ReadString(key, HostedUmdPathValue, c->hosted, PathChars)) {
            // A present but unusable value must not silently pick the default: the hosted load then fails and
            // the route falls back to the CPU UMD, visible in the route line.
            c->hosted_source = IsAbsolute(c->hosted) ? "registry" : "registry-invalid";
        }
        switch (ReadText(key, DxvkUmdPathValue, RRF_RT_REG_SZ, c->dxvk, sizeof(c->dxvk))) {
        case Text::Absent: break;
        case Text::Value:
            c->dxvk_source = c->dxvk[0] && IsAbsolute(c->dxvk) ? "registry" : "registry-invalid";
            if (strcmp(c->dxvk_source, "registry")) c->dxvk[0] = 0;
            break;
        case Text::Other:
            c->dxvk_source = "registry-invalid";
            c->dxvk[0] = 0;
            break;
        }
#endif
        DWORD v = 0;
        // Fail safe: a kill switch of the wrong type counts as set; a requirement of the wrong type as required.
        switch (ReadDword(key, L"DwmForceCpu", &v)) {
        case Dword::Absent: c->force_cpu = 0; break;
        case Dword::Value: c->force_cpu = v; break;
        case Dword::Other: c->force_cpu = 1; break;
        }
        c->require_switches = ReadDword(key, L"RequireKmdSwitches", &v) == Dword::Value && v == 0 ? 0 : 1;
        switch (ReadDword(key, L"DirectFlipFront", &v)) {
        case Dword::Absent: c->front = Front::Requested; break;
        case Dword::Value: c->front = v ? Front::Requested : Front::Off; break;
        case Dword::Other: c->front = Front::Invalid; break;
        }
        // Fail safe the other way round from DirectFlipFront's absent value: a value that cannot be read
        // keeps the D3D11_1 front, the one that shipped before BD-223.
        switch (ReadDword(key, L"FrontWddm13", &v)) {
        case Dword::Absent: c->wddm13 = bc250front::FrontWddm13::Follow; break;
        case Dword::Value: c->wddm13 = v ? bc250front::FrontWddm13::On : bc250front::FrontWddm13::Off; break;
        case Dword::Other: c->wddm13 = bc250front::FrontWddm13::Off; break;
        }
        // Fail safe to hosted zink when DwmUseDxvk has the wrong type or size.
        switch (ReadDword(key, L"DwmUseDxvk", &v)) {
        case Dword::Absent: c->dwm_dxvk = kDwmUseDxvkDefault ? DwmDxvk::On : DwmDxvk::Off; break;
        case Dword::Value: c->dwm_dxvk = v ? DwmDxvk::On : DwmDxvk::Off; break;
        case Dword::Other: c->dwm_dxvk = DwmDxvk::Invalid; break;
        }
        DWORD bytes = ClientsBytes;
        if (RegGetValueW(key, nullptr, L"HostedClients", RRF_RT_REG_MULTI_SZ, nullptr, c->clients, &bytes) != ERROR_SUCCESS)
            c->clients[0] = c->clients[1] = 0;
        c->clients[ARRAYSIZE(c->clients) - 1] = 0;
        c->clients[ARRAYSIZE(c->clients) - 2] = 0;
        if (!ReadString(key, L"RouteLogDirectory", c->log_directory, PathChars) || !IsAbsolute(c->log_directory))
            c->log_directory[0] = 0;
        RegCloseKey(key);
    }
    if (!c->cpu[0]) {
        wchar_t dir[PathChars];
        ModuleDirectory(dir, PathChars);
        if (dir[0] && _snwprintf_s(c->cpu, PathChars, _TRUNCATE, L"%ls\\%ls", dir, DefaultCpuUmdFile) > 0)
            c->cpu_source = "router-directory";
        else {
            c->cpu[0] = 0;
            c->cpu_source = "unavailable";
        }
    }
    if (!c->hosted_source) {
        wchar_t dir[PathChars];
        ModuleDirectory(dir, PathChars);
        if (dir[0] && _snwprintf_s(c->hosted, PathChars, _TRUNCATE, L"%ls\\%ls", dir, HostedUmdFile) > 0)
            c->hosted_source = "router-directory";
        else {
            c->hosted[0] = 0;
            c->hosted_source = "unavailable";
        }
    }
    if (!c->dxvk_source) {
        // Resolve the DXVK D3D11 UMD relative to this router's package directory, completely independent of AppRouter.
        wchar_t dir[PathChars], candidate[PathChars];
        ModuleDirectory(dir, PathChars);
        if (dir[0] && _snwprintf_s(candidate, PathChars, _TRUNCATE, L"%ls\\%ls", dir, AMDGPU_APP_UMD_RELATIVE) > 0) {
            const DWORD n = GetFullPathNameW(candidate, PathChars, c->dxvk, nullptr);
            if (n && n < PathChars) c->dxvk_source = "router-directory";
            else {
                c->dxvk[0] = 0;
                c->dxvk_source = "unavailable";
            }
        } else {
            c->dxvk[0] = 0;
            c->dxvk_source = "unavailable";
        }
    }
    const RouterKmdState kmd = ReadRouterKmdState();
    c->switch_source = kmd.source;
    c->blit_on = kmd.blit_on;
    c->interop_on = kmd.interop_on;
}

// The AppRouter key. Fail safe throughout: anything unreadable keeps applications on the CPU UMD.
static void ReadAppConfig(AppConfig *a)
{
    ZeroMemory(a, sizeof(*a));
    a->mode = AppMode::Cpu;
    a->mode_source = "key-absent";
    a->gpu_source = "absent";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, AppRouterKey, 0, KEY_QUERY_VALUE | RegistryView, &key) != ERROR_SUCCESS) return;
    wchar_t text[64];
    switch (ReadText(key, L"Mode", RRF_RT_REG_SZ, text, sizeof(text))) {
    case Text::Absent: a->mode = AppMode::Cpu; a->mode_source = "absent"; break;
    case Text::Value:
        a->mode = ParseAppMode(text);
        a->mode_source = a->mode == AppMode::Invalid ? "registry-invalid" : "registry";
        break;
    case Text::Other: a->mode = AppMode::Invalid; a->mode_source = "registry-invalid"; break;
    }
    // Production modules stay inside the package which Windows selected.
    // Overrides exist only in the private-hive host fixture, never in the DLL
    // linked with the real state client or shipped by the release recipe.
#ifdef BC250_ROUTER_TEST_LOADER_OVERRIDES
    const Text pathValue = ReadText(key, GpuUmdPathValue, RRF_RT_REG_SZ, a->gpu, sizeof(a->gpu));
#else
    const Text pathValue = Text::Absent;
#endif
    switch (pathValue) {
    case Text::Absent: {
        // A package update chooses a new FileRepository directory. The default
        // must follow this router, not a registry path to the preceding package.
        wchar_t dir[PathChars], candidate[PathChars];
        ModuleDirectory(dir, PathChars);
        if (dir[0] && _snwprintf_s(candidate, PathChars, _TRUNCATE, L"%ls\\%ls", dir, AMDGPU_APP_UMD_RELATIVE) > 0) {
            const DWORD n = GetFullPathNameW(candidate, PathChars, a->gpu, nullptr);
            if (n && n < PathChars) a->gpu_source = "router-directory";
            else a->gpu[0] = 0;
        }
        break;
    }
    case Text::Value:
        a->gpu_source = a->gpu[0] && IsAbsolute(a->gpu) ? "registry" : "registry-invalid";
        break;
    case Text::Other: a->gpu_source = "registry-invalid"; break;
    }
    if (strcmp(a->gpu_source, "registry") && strcmp(a->gpu_source, "router-directory")) a->gpu[0] = 0;
    // A list that exists but cannot be read must not widen the GPU route: the whole mode turns invalid.
    const Text deny = ReadText(key, L"Deny", RRF_RT_REG_MULTI_SZ, a->deny, sizeof(a->deny));
    const Text allow = ReadText(key, L"Allow", RRF_RT_REG_MULTI_SZ, a->allow, sizeof(a->allow));
    if ((deny == Text::Other || allow == Text::Other) && a->mode != AppMode::Cpu) {
        a->mode = AppMode::Invalid;
        a->mode_source = "list-invalid";
    }
    if (ReadText(key, L"RouteLogDirectory", RRF_RT_REG_SZ, a->log_directory, sizeof(a->log_directory)) != Text::Value ||
        !IsAbsolute(a->log_directory))
        a->log_directory[0] = 0;
    // Absent or 1: on. 0, any other number and any other kind: off, the CPU UMD as before this feature.
    DWORD v = 0;
    const Dword pg = ReadDword(key, L"ProtectedGpu", &v);
    a->protected_gpu = pg == Dword::Absent || (pg == Dword::Value && v == 1);
    RegCloseKey(key);
}

static const wchar_t *ExeBase(wchar_t *buffer, size_t chars)
{
    DWORD n = GetModuleFileNameW(nullptr, buffer, (DWORD)chars);
    if (!n || n >= chars) return L"";
    const wchar_t *slash = wcsrchr(buffer, L'\\');
    return slash ? slash + 1 : buffer;
}

// Loaded modules by path; never freed.
static SRWLOCK ModulesLock = SRWLOCK_INIT;
static struct { wchar_t path[PathChars]; HMODULE module; } Modules[8];

static HMODULE Load(const wchar_t *path, DWORD *error)
{
    *error = 0;
    if (!path[0] || !IsAbsolute(path)) { *error = ERROR_BAD_PATHNAME; return nullptr; }
    AcquireSRWLockExclusive(&ModulesLock);
    HMODULE found = nullptr;
    size_t freeSlot = ARRAYSIZE(Modules);
    for (size_t i = 0; i < ARRAYSIZE(Modules); ++i) {
        if (Modules[i].module && !_wcsicmp(Modules[i].path, path)) { found = Modules[i].module; break; }
        if (!Modules[i].module && freeSlot == ARRAYSIZE(Modules)) freeSlot = i;
    }
    if (!found) {
        // Altered search path: the UMD's own dependencies resolve from its directory first.
        found = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!found) *error = GetLastError();
        else if (freeSlot < ARRAYSIZE(Modules)) { wcscpy_s(Modules[freeSlot].path, path); Modules[freeSlot].module = found; }
    }
    ReleaseSRWLockExclusive(&ModulesLock);
    return found;
}

static void WriteRouteLine(const wchar_t *directory, const wchar_t *exe, const char *line, int n)
{
    OutputDebugStringA(line);
    if (!directory[0]) return;
    wchar_t path[PathChars];
    if (_snwprintf_s(path, PathChars, _TRUNCATE, L"%ls\\route-%ls-%lu.log", directory, exe[0] ? exe : L"unknown",
                     GetCurrentProcessId()) < 0) return;
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, line, (DWORD)n, &written, nullptr);
    CloseHandle(f);
}

static const char *RouteWord(Route r)
{
    switch (r) {
    case Route::Cpu: return "cpu";
    case Route::Hosted: return "hosted";
    case Route::Dxvk: return "dxvk";
    }
    return "cpu";
}

static const char *DwmDxvkWord(DwmDxvk d)
{
    switch (d) {
    case DwmDxvk::Off: return "0";
    case DwmDxvk::On: return "1";
    case DwmDxvk::Invalid: return "invalid";
    }
    return "invalid";
}

// The desktop line. Every field of router 5BBEB783 is in the same place with the same spelling, and newer fields
// are appended at the end only (front=, record=, kmd=, then dwm_dxvk=, dxvk_hr=), so existing parsers keep working.
static void Report(const Config &c, const wchar_t *exe, const char *entry, const Decision &d, Route actual,
                   HRESULT hostedHr, HRESULT dxvkHr, bool fellBack, const wchar_t *module, HRESULT hr,
                   const char *front, const char *record, const char *kmd)
{
    char line[2048];
    int n = _snprintf_s(line, _TRUNCATE,
        "bc250d3d_router pid=%lu exe=%ls entry=%s route=%s reason=%s fallback=%u hosted_hr=%08lx hr=%08lx module=%ls "
        "cpu_source=%s hosted_source=%s force_cpu=%lu require_switches=%lu switch_source=%s blit=%u interop=%u "
        "front=%s record=%s kmd=%s dwm_dxvk=%s dxvk_hr=%08lx\n",
        GetCurrentProcessId(), exe, entry, RouteWord(actual),
        ReasonName(d.reason), fellBack ? 1u : 0u, (unsigned long)hostedHr, (unsigned long)hr, module,
        c.cpu_source, c.hosted_source, c.force_cpu, c.require_switches, c.switch_source, c.blit_on ? 1u : 0u,
        c.interop_on ? 1u : 0u, front, record, kmd, DwmDxvkWord(c.dwm_dxvk), (unsigned long)dxvkHr);
    if (n < 0) n = (int)strlen(line);
    WriteRouteLine(c.log_directory, exe, line, n);
}

// The desktop-route record of this compositor (driver/contract/bc250_desktop_route.h), made at the first desktop
// decision of dwm.exe and kept, with its section handle, until the process ends. A record that cannot be made is
// tried again at the next decision; until then the shells read no record and stay composed. What the record
// column says:
//   none           not dwm.exe (a HostedClients test client): nothing written
//   published      this decision is in the record
//   failed-<n>     the section could not be made or mapped, Win32 error n
static SRWLOCK RouteRecordLock = SRWLOCK_INIT;
static bc250_desktop_route *RouteRecord;

static const char *PublishRoute(const wchar_t *exe, unsigned route, HRESULT hostedHr, char *word, size_t chars)
{
    if (_wcsicmp(exe, L"dwm.exe")) return "none";
    DWORD error = 0;
    AcquireSRWLockExclusive(&RouteRecordLock);
    if (!RouteRecord) RouteRecord = bc250_desktop_route_create(BC250_DESKTOP_ROUTE_NAME, &error);
    if (RouteRecord) bc250_desktop_route_store(RouteRecord, route, GetCurrentProcessId(), (unsigned)hostedHr);
    const bool published = RouteRecord != nullptr;
    ReleaseSRWLockExclusive(&RouteRecordLock);
    if (published) return "published";
    _snprintf_s(word, chars, _TRUNCATE, "failed-%lu", error);
    return word;
}

// BD-296 part (b): the compositor report to the kernel driver (router-compositor.h), dwm.exe only, at every desktop
// decision: on a CPU route before the CPU UMD opens the adapter, on the GPU route after the hosted open. What the kmd
// column says: none (not dwm.exe), or the word of ReportCompositor. The test builds of the router
// (BC250_ROUTER_STATE_FIXTURE) answer with an adapter double that accepts every well-formed report, so that no test
// can send an escape to a real adapter of the machine that runs it.
#ifdef BC250_ROUTER_STATE_FIXTURE
static NTSTATUS APIENTRY FixtureOpen(D3DKMT_OPENADAPTERFROMLUID *o)
{
    o->hAdapter = 0x4B4D;
    return 0;
}
static NTSTATUS APIENTRY FixtureEscape(const D3DKMT_ESCAPE *e)
{
    if (e->hAdapter != 0x4B4D || e->Type != D3DKMT_ESCAPE_DRIVERPRIVATE ||
        e->PrivateDriverDataSize != sizeof(BC250_ESCAPE_DESKTOP_COMPOSITOR))
        return (NTSTATUS)0xC000000DL; // STATUS_INVALID_PARAMETER
    auto *d = (BC250_ESCAPE_DESKTOP_COMPOSITOR *)e->pPrivateDriverData;
    const bool valid = d->Magic == BC250_ESCAPE_MAGIC && d->Command == BC250_ESCAPE_SET_DESKTOP_COMPOSITOR &&
                       d->AbiVersion == BC250_DESKTOP_COMPOSITOR_ABI && d->Route >= BC250_DESKTOP_ROUTE_GPU &&
                       d->Route <= BC250_DESKTOP_ROUTE_FALLBACK && d->Pid == GetCurrentProcessId();
    d->Status = valid ? BC250_ESCAPE_STATUS_DONE : BC250_ESCAPE_STATUS_REFUSED;
    d->Reason = valid ? BC250_COMPOSITOR_REASON_ACCEPTED : BC250_COMPOSITOR_REASON_ROUTE;
    d->CpuCompositor = valid && d->Route != BC250_DESKTOP_ROUTE_GPU ? 1u : 0u;
    d->ApertureOffered = 1;
    return 0;
}
static NTSTATUS APIENTRY FixtureClose(const D3DKMT_CLOSEADAPTER *) { return 0; }
static bc250router::CompositorKmt RouterCompositorKmt() { return {FixtureOpen, FixtureEscape, FixtureClose}; }
#else
static bc250router::CompositorKmt RouterCompositorKmt() { return bc250router::SystemCompositorKmt(); }
#endif

static const char *TellCompositorHandle(const wchar_t *exe, HANDLE rtAdapter, PFND3DDDI_QUERYADAPTERINFOCB query,
                                        unsigned route, char *word, size_t chars)
{
    if (_wcsicmp(exe, L"dwm.exe")) return "none";
    return bc250router::ReportCompositor(rtAdapter, query, RouterCompositorKmt(), route, GetCurrentProcessId(), word,
                                         chars);
}

static const char *TellCompositor(const wchar_t *exe, const D3D10DDIARG_OPENADAPTER *args, unsigned route, char *word,
                                  size_t chars)
{
    const PFND3DDDI_QUERYADAPTERINFOCB query =
        args->pAdapterCallbacks ? args->pAdapterCallbacks->pfnQueryAdapterInfoCb : nullptr;
    return TellCompositorHandle(exe, args->hRTAdapter.handle, query, route, word, chars);
}

// The record's word for a desktop decision that ended on the CPU UMD.
static unsigned CpuRouteWord(const Decision &d)
{
    if (d.route == Route::Hosted || d.route == Route::Dxvk) return BC250_DESKTOP_ROUTE_FALLBACK; // the GPU open failed
    return d.reason == Reason::KillSwitch ? BC250_DESKTOP_ROUTE_KILL_SWITCH : BC250_DESKTOP_ROUTE_SWITCHES_OFF;
}

// Lightweight adapter-only observer for dwm.exe on Route::Dxvk: wraps only pfnCreateDevice and pfnCloseAdapter so
// that a failed DXVK CreateDevice latches process-local g_dwm_dxvk_device_failed and immediately switches the
// compositor report and desktop-route record to BC250_DESKTOP_ROUTE_FALLBACK before dwm.exe retries OpenAdapter10_2.
// Once a DXVK device has succeeded in this process (g_dwm_dxvk_device_succeeded != 0), auxiliary E_INVALIDARG or
// DXGI_ERROR_UNSUPPORTED refusals are logged only so they do not tear down a live DXVK compositor route.
static volatile LONG g_dwm_dxvk_device_failed;
static volatile LONG g_dwm_dxvk_device_succeeded;

struct DxvkAdapterObserver {
    void *drv_adapter;
    HANDLE rt_adapter;
    PFND3DDDI_QUERYADAPTERINFOCB query_cb;
    PFND3D10DDI_CREATEDEVICE create_device;
    PFND3D10DDI_CLOSEADAPTER close_adapter;
    bool used;
};

static SRWLOCK DxvkObserverLock = SRWLOCK_INIT;
static DxvkAdapterObserver DxvkObservers[16];

static HRESULT APIENTRY DxvkObservedCreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE *pCreateData)
{
    PFND3D10DDI_CREATEDEVICE create = nullptr;
    HANDLE rtAdapter = nullptr;
    PFND3DDDI_QUERYADAPTERINFOCB queryCb = nullptr;
    AcquireSRWLockShared(&DxvkObserverLock);
    for (size_t i = 0; i < ARRAYSIZE(DxvkObservers); ++i) {
        if (DxvkObservers[i].used && DxvkObservers[i].drv_adapter == hAdapter.pDrvPrivate) {
            create = DxvkObservers[i].create_device;
            rtAdapter = DxvkObservers[i].rt_adapter;
            queryCb = DxvkObservers[i].query_cb;
            break;
        }
    }
    ReleaseSRWLockShared(&DxvkObserverLock);
    if (!create) return E_UNEXPECTED;
    const HRESULT hr = create(hAdapter, pCreateData);
    if (SUCCEEDED(hr)) {
        InterlockedExchange(&g_dwm_dxvk_device_succeeded, 1);
    } else {
        const bool hadSuccess = InterlockedCompareExchange(&g_dwm_dxvk_device_succeeded, 0, 0) != 0;
        if (hadSuccess && (hr == E_INVALIDARG || hr == DXGI_ERROR_UNSUPPORTED)) {
            char note[256];
            _snprintf_s(note, _TRUNCATE,
                        "bc250d3d_router dwm dxvk auxiliary CreateDevice refused hr=%08lx (live device kept)\n",
                        (unsigned long)hr);
            OutputDebugStringA(note);
            return hr;
        }
        InterlockedExchange(&g_dwm_dxvk_device_failed, 1);
        char kmdWord[48];
        char recordWord[32];
        const char *kmd = TellCompositorHandle(L"dwm.exe", rtAdapter, queryCb, BC250_DESKTOP_ROUTE_FALLBACK, kmdWord,
                                               sizeof(kmdWord));
        const char *record = PublishRoute(L"dwm.exe", BC250_DESKTOP_ROUTE_FALLBACK, hr, recordWord, sizeof(recordWord));
        char note[256];
        _snprintf_s(note, _TRUNCATE,
                    "bc250d3d_router dwm dxvk CreateDevice failed hr=%08lx kmd=%s record=%s\n",
                    (unsigned long)hr, kmd, record);
        OutputDebugStringA(note);
    }
    return hr;
}

static HRESULT APIENTRY DxvkObservedCloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    PFND3D10DDI_CLOSEADAPTER close = nullptr;
    AcquireSRWLockExclusive(&DxvkObserverLock);
    for (size_t i = 0; i < ARRAYSIZE(DxvkObservers); ++i) {
        if (DxvkObservers[i].used && DxvkObservers[i].drv_adapter == hAdapter.pDrvPrivate) {
            close = DxvkObservers[i].close_adapter;
            ZeroMemory(&DxvkObservers[i], sizeof(DxvkObservers[i]));
            break;
        }
    }
    ReleaseSRWLockExclusive(&DxvkObserverLock);
    return close ? close(hAdapter) : S_OK;
}

static void InstallDxvkObserver(D3D10DDIARG_OPENADAPTER *args)
{
    if (!args || !args->hAdapter.pDrvPrivate || !args->pAdapterFuncs || !args->pAdapterFuncs->pfnCreateDevice ||
        !args->pAdapterFuncs->pfnCloseAdapter)
        return;
    if (args->pAdapterFuncs->pfnCreateDevice == DxvkObservedCreateDevice ||
        args->pAdapterFuncs->pfnCloseAdapter == DxvkObservedCloseAdapter)
        return;
    const PFND3DDDI_QUERYADAPTERINFOCB queryCb =
        args->pAdapterCallbacks ? args->pAdapterCallbacks->pfnQueryAdapterInfoCb : nullptr;
    AcquireSRWLockExclusive(&DxvkObserverLock);
    size_t slot = ARRAYSIZE(DxvkObservers);
    for (size_t i = 0; i < ARRAYSIZE(DxvkObservers); ++i) {
        if (DxvkObservers[i].used && DxvkObservers[i].drv_adapter == args->hAdapter.pDrvPrivate) {
            slot = i;
            break;
        }
        if (!DxvkObservers[i].used && slot == ARRAYSIZE(DxvkObservers)) slot = i;
    }
    if (slot < ARRAYSIZE(DxvkObservers)) {
        DxvkObservers[slot].drv_adapter = args->hAdapter.pDrvPrivate;
        DxvkObservers[slot].rt_adapter = args->hRTAdapter.handle;
        DxvkObservers[slot].query_cb = queryCb;
        DxvkObservers[slot].create_device = args->pAdapterFuncs->pfnCreateDevice;
        DxvkObservers[slot].close_adapter = args->pAdapterFuncs->pfnCloseAdapter;
        DxvkObservers[slot].used = true;
        args->pAdapterFuncs->pfnCreateDevice = DxvkObservedCreateDevice;
        args->pAdapterFuncs->pfnCloseAdapter = DxvkObservedCloseAdapter;
    }
    ReleaseSRWLockExclusive(&DxvkObserverLock);
}

// What the front column says, and what the words mean:
//   off          DirectFlipFront is zero. The hosted UMD's own D3D10.0 table reached the runtime.
//   invalid      the value is of another kind. Treated as off; the word says the switch could not be read.
//   on           the front is installed over the hosted adapter table and the runtime may offer D3D11_1.
//   unavailable  the front was asked for and is NOT in the path: the D3D10.0 adapter entry (the front needs
//                the 10_2 table), an incomplete or missing hosted adapter table, no free adapter slot, or a
//                route that ended on the CPU UMD. The desktop then behaves as it did with front=off.
static const char *InstallFront(const Config &c, const char *entry, D3D10DDIARG_OPENADAPTER *args,
                                const wchar_t *exe)
{
    if (c.front == Front::Invalid) return "invalid";
    if (c.front != Front::Requested) return "off";
    if (strcmp(entry, "OpenAdapter10_2")) return "unavailable";
    return bc250front::Install(args, c.log_directory, exe, c.wddm13) ? "on" : "unavailable";
}

// The application line: the same leading fields, gpu_hr in place of hosted_hr, then the AppRouter state, then the
// RenderOnCpu setting ("unset" or <value>/<source>), then whether the image is a Windows component (yes, no, or unknown
// when its path or the Windows directory cannot be resolved; reported only, the route does not depend on it).
static void ReportApp(const Config &c, const AppConfig &a, const wchar_t *exe, const char *entry, const AppDecision &d,
                      HRESULT gpuHr, bool fellBack, const wchar_t *module, HRESULT hr,
                      const amdgpu_wddm::app_settings::Value &renderOnCpu, Component component,
                      const char *protectedWord)
{
    char setting[48] = "unset";
    if (renderOnCpu.set())
        _snprintf_s(setting, _TRUNCATE, "%u/%s", renderOnCpu.value,
                    amdgpu_wddm::app_settings::source_name(renderOnCpu.source));
    char line[2048];
    int n = _snprintf_s(line, _TRUNCATE,
        "bc250d3d_router pid=%lu exe=%ls entry=%s route=%s reason=%s fallback=%u gpu_hr=%08lx hr=%08lx module=%ls "
        "app_mode=%s mode_source=%s gpu_source=%s cpu_source=%s render_on_cpu=%s component=%s protected=%s\n",
        GetCurrentProcessId(), exe, entry, d.route == AppRoute::Gpu && !fellBack ? "gpu" : "cpu",
        AppReasonName(d.reason), fellBack ? 1u : 0u, (unsigned long)gpuHr, (unsigned long)hr, module,
        AppModeName(a.mode), a.mode_source, a.gpu_source, c.cpu_source, setting, ComponentName(component),
        protectedWord);
    if (n < 0) n = (int)strlen(line);
    WriteRouteLine(a.log_directory[0] ? a.log_directory : c.log_directory, exe, line, n);
}

using OpenAdapterFn = HRESULT(APIENTRY *)(D3D10DDIARG_OPENADAPTER *);

static HRESULT CallEntry(HMODULE module, const char *entry, D3D10DDIARG_OPENADAPTER *args)
{
    auto fn = (OpenAdapterFn)GetProcAddress(module, entry);
    return fn ? fn(args) : E_NOINTERFACE;
}

// One GPU attempt: the caller's arguments and function table are restored when it fails, so that the CPU UMD sees
// exactly what the runtime passed.
static HRESULT TryGpu(const wchar_t *path, const char *entry, D3D10DDIARG_OPENADAPTER *args, size_t tableBytes)
{
    const D3D10DDIARG_OPENADAPTER savedArgs = *args;
    BYTE savedTable[sizeof(D3D10_2DDI_ADAPTERFUNCS)] = {};
    void *table = args->pAdapterFuncs;
    if (table) memcpy(savedTable, table, tableBytes);
    DWORD error = 0;
    HMODULE gpu = Load(path, &error);
    const HRESULT hr = gpu ? CallEntry(gpu, entry, args) : HRESULT_FROM_WIN32(error);
    if (FAILED(hr)) {
        *args = savedArgs;
        if (table) memcpy(table, savedTable, tableBytes);
    }
    return hr;
}

static HRESULT ForwardCpu(const Config &c, const char *entry, D3D10DDIARG_OPENADAPTER *args)
{
    DWORD error = 0;
    HMODULE cpu = Load(c.cpu, &error);
    return cpu ? CallEntry(cpu, entry, args) : HRESULT_FROM_WIN32(error);
}

// Successful GPU opens of a logon image in this process (router-latch.h).
static volatile LONG ProtectedGpuOpens;

static HRESULT ForwardApp(const Config &c, const wchar_t *image, const wchar_t *exe, const char *entry,
                          D3D10DDIARG_OPENADAPTER *args, size_t tableBytes)
{
    AppConfig a;
    ReadAppConfig(&a);
    const bool entry_10_2 = !strcmp(entry, "OpenAdapter10_2");
    wchar_t windows[PathChars];
    const UINT wn = GetSystemWindowsDirectoryW(windows, PathChars);
    if (!wn || wn >= PathChars) windows[0] = 0; // ClassifyComponent: Unknown (reported on the route line only)
    const Component component = ClassifyComponent(image, windows);
    // Read at every call, as the AppRouter key is (the shells read the other settings once per process).
    namespace as = amdgpu_wddm::app_settings;
    as::Settings settings;
    as::resolve(exe, as::system_sources(), settings);
    const as::Value renderOnCpu = settings[as::Setting::RenderOnCpu];
    AppInputs in = {exe, a.mode, a.allow, a.deny, entry_10_2, a.gpu[0] != 0, component, as::render_on_cpu(settings)};
    // The logon images' gates (router-policy.h ProtectedKindOf). Read only for them, in the order of the decision, so
    // that a closed gate reads nothing after it: the start state only on a desktop that takes the GPU, the provisional
    // record only on a start state that could be read, and the latch only on a start that passed the start gate. A
    // latch base is therefore taken at the first decision of the boot that passed both.
    const ProtectedKind kind = ProtectedKindOf(exe);
    const bool gated = kind == ProtectedKind::GatedLatchRequired || kind == ProtectedKind::GatedLatchBestEffort;
    LatchStore store = {nullptr, "none"};
    ProvisionalView provisional = {false, false, false, false, 0, 0, "unread", "none"};
    bool latchRead = false;
    char protectedWord[320] = "no";
    if (kind == ProtectedKind::Never) strcpy_s(protectedWord, "never");
    else if (gated && !a.protected_gpu) strcpy_s(protectedWord, "off");
    else if (gated) {
        in.protected_gpu = true;
        bc250_desktop_route record;
        const unsigned status = bc250_desktop_route_read_session(&record);
        const DesktopRecord recorded = status != BC250_DESKTOP_ROUTE_READ_OK || record.route == BC250_DESKTOP_ROUTE_NONE
                                           ? DesktopRecord::Unknown
                                       : record.route == BC250_DESKTOP_ROUTE_GPU ? DesktopRecord::Gpu
                                                                                 : DesktopRecord::Cpu;
        in.desktop_gpu = DesktopAdmitsGpu({exe, c.clients, c.force_cpu, c.require_switches, c.blit_on, c.interop_on,
                                           c.dwm_dxvk == DwmDxvk::On, true},
                                          recorded);
        RouterStartState s = {};
        if (in.desktop_gpu) {
            s = ReadRouterStartState();
            in.start = StartHealthOf(s.unconfirmed_known, s.unconfirmed, s.boot_known, s.boot);
            // Every decision that read a start state carries out the provisional record (a confirmed start clears
            // Pending, a start after an unconfirmed one turns an earlier boot's Pending into Off).
            if (in.start != StartHealth::Unreadable)
                provisional = ReadProvisional(RegistryView, in.start, s.unconfirmed, a.gpu);
            in.provisional_store = provisional.store;
            in.provisional_off = provisional.off;
        }
        const bool provisionalOpen = in.start == StartHealth::Provisional && provisional.store && !provisional.off;
        if (in.desktop_gpu && (in.start == StartHealth::Confirmed || provisionalOpen)) {
            store = OpenLatchStore(RegistryView);
            in.latch = LatchOf(ReadLatch(store.key, exe, s.restarts_known, s.restarts));
            latchRead = true;
        }
        // latch:unread = the start gate is closed, so the latch was not read (and no base was taken).
        _snprintf_s(protectedWord, _TRUNCATE, "desktop:%s/%s,start:%s/%lu/%lu,latch:%s/%s/%lu",
                    in.desktop_gpu ? "gpu" : "cpu", bc250_desktop_route_text(status, record.route),
                    StartHealthName(in.start), s.unconfirmed_known ? s.unconfirmed : 0xFFFFFFFFul,
                    s.boot_known ? s.boot : 0xFFFFFFFFul, latchRead ? LatchName(in.latch) : "unread", store.where,
                    s.restarts_known ? s.restarts : 0xFFFFFFFFul);
    }
    AppDecision d = DecideApp(in);
    // A provisional GPU route writes its record first (on the disk, flushed), so that a hang inside the GPU open or
    // later in the boot is found by the next boot. An image that cannot write it waits for the confirmation.
    if (gated && d.route == AppRoute::Gpu && in.start == StartHealth::Provisional) {
        const bool already = provisional.pending_this_boot;
        if (WriteProvisional(RegistryView, store, a.gpu, already))
            provisional.action = already                                ? "kept"
                                 : !strcmp(provisional.action, "retry-ok") ? "retry-ok+written"
                                                                           : "written";
        else {
            provisional.action = "write-failed";
            d = {AppRoute::Cpu, AppReason::ProtectedUnconfirmed};
        }
    }
    // A logon image on its way to the GPU UMD arms its marker first, so that a fault inside the GPU open is caught
    // as well. LogonUI.exe and consent.exe go to the CPU UMD when the marker cannot be armed: their latch is required.
    bool armed = false;
    if (gated && d.route == AppRoute::Gpu) {
        armed = ArmLatch(store.key, exe);
        if (!armed && kind == ProtectedKind::GatedLatchRequired) d = {AppRoute::Cpu, AppReason::ProtectedUnlatched};
    }
    if (store.key) RegCloseKey(store.key);
    if (gated && in.protected_gpu) {
        const size_t used = strlen(protectedWord);
        _snprintf_s(protectedWord + used, sizeof(protectedWord) - used, _TRUNCATE, ",prov:%s/%lu/%lu/%s,armed:%u",
                    provisional.state, provisional.off_count, provisional.since, provisional.action,
                    armed ? 1u : 0u);
    }
    HRESULT gpuHr = S_FALSE; // not tried
    if (d.route == AppRoute::Gpu) {
        gpuHr = TryGpu(a.gpu, entry, args, tableBytes);
        if (SUCCEEDED(gpuHr)) {
            if (gated) InterlockedIncrement(&ProtectedGpuOpens);
            ReportApp(c, a, exe, entry, d, gpuHr, false, a.gpu, gpuHr, renderOnCpu, component, protectedWord);
            return gpuHr;
        }
        // The process goes on with the CPU UMD: its later end is not a GPU fault, unless an earlier open of this
        // process is on the GPU UMD.
        if (armed && !ProtectedGpuOpens) DisarmLatch();
    }
    const HRESULT hr = ForwardCpu(c, entry, args);
    ReportApp(c, a, exe, entry, d, gpuHr, d.route == AppRoute::Gpu, c.cpu, hr, renderOnCpu, component, protectedWord);
    return hr;
}

static HRESULT Forward(const char *entry, D3D10DDIARG_OPENADAPTER *args, size_t tableBytes)
{
    if (!args) return E_INVALIDARG;
    Config c;
    ReadConfig(&c);
    wchar_t exeBuffer[PathChars];
    exeBuffer[0] = 0;
    const wchar_t *exe = ExeBase(exeBuffer, PathChars); // exeBuffer keeps the full image path
    const bool entry_10_2 = !strcmp(entry, "OpenAdapter10_2");
    const bool isDwm = !_wcsicmp(exe, L"dwm.exe");
    const bool dwmDxvkFailed = isDwm && InterlockedCompareExchange(&g_dwm_dxvk_device_failed, 0, 0) != 0;
    const Decision d = Decide({exe, c.clients, c.force_cpu, c.require_switches, c.blit_on, c.interop_on,
                               c.dwm_dxvk == DwmDxvk::On && !dwmDxvkFailed, entry_10_2});
    if (d.reason == Reason::NotHostedClient) return ForwardApp(c, exeBuffer, exe, entry, args, tableBytes);
    // Desktop: dwm.exe and HostedClients.
    HRESULT dxvkHr = S_FALSE;   // not tried
    HRESULT hostedHr = S_FALSE; // not tried
    char recordWord[32];
    char kmdWord[48];
    if (d.route == Route::Dxvk) {
        // Attempt 1: direct load of the DXVK D3D11 UMD (natively WDDM 2.9 / D3D11_1+; no front).
        dxvkHr = TryGpu(c.dxvk, entry, args, tableBytes);
        if (SUCCEEDED(dxvkHr)) {
            if (isDwm) InstallDxvkObserver(args);
            const char *kmd = TellCompositor(exe, args, BC250_DESKTOP_ROUTE_GPU, kmdWord, sizeof(kmdWord));
            Report(c, exe, entry, d, Route::Dxvk, hostedHr, dxvkHr, false, c.dxvk, dxvkHr, "native",
                   PublishRoute(exe, BC250_DESKTOP_ROUTE_GPU, dxvkHr, recordWord, sizeof(recordWord)), kmd);
            return dxvkHr;
        }
        // Attempt 2: DXVK OpenAdapter10_2 failed (TryGpu restored *args and adapter table); fall back to hosted zink.
        hostedHr = TryGpu(c.hosted, entry, args, tableBytes);
        if (SUCCEEDED(hostedHr)) {
            const char *front = InstallFront(c, entry, args, exe);
            const char *kmd = TellCompositor(exe, args, BC250_DESKTOP_ROUTE_GPU, kmdWord, sizeof(kmdWord));
            Report(c, exe, entry, d, Route::Hosted, hostedHr, dxvkHr, true, c.hosted, hostedHr, front,
                   PublishRoute(exe, BC250_DESKTOP_ROUTE_GPU, hostedHr, recordWord, sizeof(recordWord)), kmd);
            return hostedHr;
        }
    } else if (d.route == Route::Hosted) {
        hostedHr = TryGpu(c.hosted, entry, args, tableBytes);
        if (SUCCEEDED(hostedHr)) {
            // The front goes on only after the hosted open succeeded, so the hosted table it saves is the
            // real one and a failed hosted open still restores the caller's table untouched (TryGpu).
            const char *front = InstallFront(c, entry, args, exe);
            const char *kmd = TellCompositor(exe, args, BC250_DESKTOP_ROUTE_GPU, kmdWord, sizeof(kmdWord));
            Report(c, exe, entry, d, Route::Hosted, hostedHr, dxvkHr, false, c.hosted, hostedHr, front,
                   PublishRoute(exe, BC250_DESKTOP_ROUTE_GPU, hostedHr, recordWord, sizeof(recordWord)), kmd);
            return hostedHr;
        }
    }
    // Attempt 3 (or CPU route by policy): report CPU compositor before the CPU UMD opens the adapter, so that the
    // textures of its windows are created with the CPU view. TryGpu restored the caller's arguments.
    const char *kmd = TellCompositor(exe, args, CpuRouteWord(d), kmdWord, sizeof(kmdWord));
    const HRESULT hr = ForwardCpu(c, entry, args);
    Report(c, exe, entry, d, Route::Cpu, hostedHr, dxvkHr, d.route == Route::Hosted || d.route == Route::Dxvk, c.cpu,
           hr, c.front == Front::Invalid ? "invalid" : c.front == Front::Requested ? "unavailable" : "off",
           PublishRoute(exe, CpuRouteWord(d), hostedHr, recordWord, sizeof(recordWord)), kmd);
    return hr;
}

#ifdef _WIN64
#define UMD_EXPORT __declspec(dllexport)
#else
// x86: __stdcall decorates an exported name (_OpenAdapter10@4), and the D3D runtime asks GetProcAddress for the
// plain one. The linker exports the plain names instead (BD-064).
#define UMD_EXPORT
#pragma comment(linker, "/EXPORT:OpenAdapter10=_OpenAdapter10@4")
#pragma comment(linker, "/EXPORT:OpenAdapter10_2=_OpenAdapter10_2@4")
#endif
extern "C" UMD_EXPORT HRESULT APIENTRY OpenAdapter10(D3D10DDIARG_OPENADAPTER *args)
{
    return Forward("OpenAdapter10", args, sizeof(D3D10DDI_ADAPTERFUNCS));
}

extern "C" UMD_EXPORT HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *args)
{
    return Forward("OpenAdapter10_2", args, sizeof(D3D10_2DDI_ADAPTERFUNCS));
}

// The clean exit of a logon image on the GPU UMD removes its latch marker (router-latch.h). A non-null reserved
// argument is ExitProcess; a FreeLibrary cannot reach this after a marker is armed, because ArmLatch pins the module.
// TerminateProcess calls no DllMain, so a process ended that way keeps its marker, and that is the point.
// bc250d3d_router.dll intentionally keeps the default _DllMainCRTStartup entry (no process-exit /ENTRY: bypass)
// because DisarmLatchAtExit() must run on DLL_PROCESS_DETACH with reserved != nullptr, and the router has no worker
// threads or locking static C++ destructors.
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH && reserved) DisarmLatchAtExit();
    return TRUE;
}
