// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Host tests of bc250d3d_router.dll (desktop route and AppRouter application policy), of the registered hosted UMD
// bc250d3d_zink.dll and of the router in front of the DXVK shell amdgpu_wddm_d3d11.dll, without a device.
//
//   test-router.exe run <layout> <out>        every scenario, each in a fresh child process
//   test-router.exe child <scenario> <layout> one scenario (used by run)
//
// No machine state is touched: each child loads a private application hive from <layout>\hives
// (RegLoadAppKey) and overrides HKEY_LOCAL_MACHINE with it for the process (RegOverridePredefKey), so the
// router's and the UMD's HKLM reads see only the scenario's keys. The runtime's adapter callback is a double
// that returns the KMD's UMDRIVERPRIVATE identity trailer (or not). Layout: run-host-tests.ps1.

#include <windows.h>
#pragma warning(push)
#pragma warning(disable:4201)
#define D3D10DDI_MINOR_HEADER_VERSION 2
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d10umddi.h>
#pragma warning(pop)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <share.h>
#include <string>
#include <vector>
#include "../router-policy.h"
#include "../router-identity.h"
#include "../front-direct-flip.h"   // the front: front-adapter.h, front-resource.h and the pure flip rule
#include "../router-compositor.h"   // BD-296 part (b): the compositor report to the kernel driver
#include "bc250_adapter_identity.h" // driver/contract (build.ps1 /I)
#include "bc250_scanout_caps.h"
#include "bc250_scanout_primary.h"
#include "bc250_desktop_route.h"

#pragma comment(lib, "advapi32.lib")

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; printf("  check failed line %d: %s: ", __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------- policy (pure)

// The logon images (router-policy.h ProtectedKindOf): winlogon.exe never takes the GPU
// UMD; LogonUI.exe, consent.exe, LockApp.exe and CredentialUIBroker.exe take it only past the desktop, start and latch
// gates, and then follow the AppRouter policy like any image.
static void ProtectedTests()
{
    using namespace bc250router;
    CHECK(ProtectedKindOf(L"LogonUI.exe") == ProtectedKind::GatedLatchRequired &&
          ProtectedKindOf(L"consent.EXE") == ProtectedKind::GatedLatchRequired &&
          ProtectedKindOf(L"LockApp.exe") == ProtectedKind::GatedLatchBestEffort &&
          ProtectedKindOf(L"credentialuibroker.exe") == ProtectedKind::GatedLatchBestEffort &&
          ProtectedKindOf(L"WinLogon.exe") == ProtectedKind::Never, "protected kinds");
    CHECK(ProtectedKindOf(L"logonui") == ProtectedKind::None && ProtectedKindOf(L"xlogonui.exe") == ProtectedKind::None &&
          ProtectedKindOf(L"consent.exe.exe") == ProtectedKind::None && ProtectedKindOf(L"") == ProtectedKind::None &&
          ProtectedKindOf(nullptr) == ProtectedKind::None && ProtectedKindOf(L"notepad.exe") == ProtectedKind::None &&
          ProtectedKindOf(L"lockapp.exe") != ProtectedKind::None,
          "a neighbour of a logon image is protected");

    // The start gate: both values of the kernel driver must say confirmed.
    CHECK(StartHealthOf(true, 0, true, 1) == StartHealth::Confirmed, "0 unconfirmed, boot confirmed");
    CHECK(StartHealthOf(true, 1, true, 1) == StartHealth::Unconfirmed, "a runtime restart in a confirmed boot");
    CHECK(StartHealthOf(true, 0, true, 0) == StartHealth::Unconfirmed, "0 unconfirmed, boot mark absent");
    CHECK(StartHealthOf(true, 0, false, 1) == StartHealth::Unconfirmed, "boot mark unreadable");
    CHECK(StartHealthOf(true, 0, true, 2) == StartHealth::Unconfirmed, "boot mark of another value");
    CHECK(StartHealthOf(false, 0, true, 1) == StartHealth::Unreadable, "UnconfirmedStarts unreadable");
    // The provisional first start of a boot: its own count only, and no confirmation yet.
    CHECK(StartHealthOf(true, 1, true, 0) == StartHealth::Provisional, "the first start of a boot after a confirmed one");
    CHECK(StartHealthOf(true, 2, true, 0) == StartHealth::Unconfirmed, "a start after an unconfirmed one");
    CHECK(StartHealthOf(true, 3, true, 0) == StartHealth::Unconfirmed, "a count above the guard's limit");
    CHECK(StartHealthOf(true, 1, false, 0) == StartHealth::Unconfirmed, "count 1, boot mark unreadable");
    CHECK(StartHealthOf(true, 1, true, 2) == StartHealth::Unconfirmed, "count 1, boot mark of another value");

    // The latch.
    struct LatchCase { LatchView v; Latch want; };
    const LatchCase latches[] = {
        {{true, false, 0, true, 3, true, 3}, Latch::Clear},
        {{true, true, 0, true, 3, true, 3}, Latch::Faulted},
        {{true, false, 1, true, 3, true, 3}, Latch::Faulted},
        {{true, false, 0, true, 4, true, 3}, Latch::Reset},
        {{true, false, 0, true, 2, true, 3}, Latch::Reset},       // a count below the base: a cleared record
        {{true, false, 0, false, 0, true, 3}, Latch::Unavailable}, // AdapterRestarts unreadable
        {{true, false, 0, true, 3, false, 0}, Latch::Unavailable}, // no base could be written
        {{false, false, 0, true, 3, true, 3}, Latch::Unavailable}, // no store
        {{false, true, 1, true, 9, true, 3}, Latch::Unavailable},
    };
    for (const LatchCase &l : latches)
        CHECK(LatchOf(l.v) == l.want, "latch store=%d faulted=%d dead=%u restarts=%lu base=%lu got %s", l.v.store,
              l.v.faulted, l.v.dead_markers, l.v.restarts, l.v.base, LatchName(LatchOf(l.v)));

    // The desktop gate: Decide() for dwm.exe, whatever the image, and a record that says CPU closes it.
    const Inputs open = {L"logonui.exe", nullptr, 0, 1, true, true};
    CHECK(DesktopAdmitsGpu(open, DesktopRecord::Gpu) && DesktopAdmitsGpu(open, DesktopRecord::Unknown), "desktop open");
    CHECK(!DesktopAdmitsGpu(open, DesktopRecord::Cpu), "a CPU record (fallback) admits");
    CHECK(!DesktopAdmitsGpu({L"logonui.exe", nullptr, 1, 1, true, true}, DesktopRecord::Gpu), "kill switch admits");
    CHECK(!DesktopAdmitsGpu({L"logonui.exe", nullptr, 0, 1, true, false}, DesktopRecord::Unknown), "switches off admit");
    CHECK(DesktopAdmitsGpu({L"logonui.exe", nullptr, 0, 0, false, false}, DesktopRecord::Unknown), "switches not required");
    // DWM-on-DXVK: Route::Dxvk is a GPU desktop route, so DesktopAdmitsGpu admits logon images when DwmUseDxvk=1.
    const Inputs dxvkOpen = {L"logonui.exe", nullptr, 0, 1, true, true, true, true};
    CHECK(DesktopAdmitsGpu(dxvkOpen, DesktopRecord::Gpu) && DesktopAdmitsGpu(dxvkOpen, DesktopRecord::Unknown),
          "desktop dxvk open");
    CHECK(!DesktopAdmitsGpu(dxvkOpen, DesktopRecord::Cpu), "a CPU record (fallback) admits under dxvk");
    CHECK(!DesktopAdmitsGpu({L"logonui.exe", nullptr, 1, 1, true, true, true, true}, DesktopRecord::Gpu),
          "kill switch admits under dxvk");
    CHECK(!DesktopAdmitsGpu({L"logonui.exe", nullptr, 0, 1, true, false, true, true}, DesktopRecord::Unknown),
          "switches off admit under dxvk");
    CHECK(DesktopAdmitsGpu({L"logonui.exe", nullptr, 0, 0, false, false, true, true}, DesktopRecord::Unknown),
          "switches not required under dxvk");
    CHECK(DesktopAdmitsGpu({L"logonui.exe", nullptr, 0, 1, true, true, true, false}, DesktopRecord::Gpu),
          "entry_10_2=false still yields hosted GPU route");

    // The decision. Gates open: gpu-default, confirmed start, clear latch.
    const AppMode Al = AppMode::Allowlist, Gd = AppMode::GpuDefault;
    const StartHealth C = StartHealth::Confirmed, Un = StartHealth::Unconfirmed, Ur = StartHealth::Unreadable;
    const Latch Lc = Latch::Clear, Lf = Latch::Faulted, Lr = Latch::Reset, Lu = Latch::Unavailable;
    struct GateCase { const wchar_t *exe; AppMode mode; const wchar_t *allow, *deny; bool cpu, on, desktop;
                      StartHealth start; Latch latch; AppRoute route; AppReason reason; };
    const GateCase gates[] = {
        // Positive: every gated image takes the GPU UMD on a confirmed start with a clear latch.
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Gpu, AppReason::Default},
        {L"consent.exe", Gd, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Gpu, AppReason::Default},
        {L"LockApp.exe", Gd, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Gpu, AppReason::Default},
        {L"CredentialUIBroker.exe", Gd, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Gpu, AppReason::Default},
        {L"logonui.exe", Al, L"logonui.exe\0", nullptr, false, true, true, C, Lc, AppRoute::Gpu, AppReason::Allowed},
        // winlogon.exe: never, whatever the gates say.
        {L"winlogon.exe", Gd, L"winlogon.exe\0", nullptr, false, true, true, C, Lc, AppRoute::Cpu, AppReason::Protected},
        // ProtectedGpu off: the router before this feature.
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, false, true, C, Lc, AppRoute::Cpu, AppReason::Protected},
        {L"lockapp.exe", Gd, nullptr, nullptr, false, false, true, C, Lc, AppRoute::Cpu, AppReason::Protected},
        // One closed gate at a time, each with its reason.
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, false, C, Lc, AppRoute::Cpu, AppReason::ProtectedDesktopCpu},
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, Un, Lc, AppRoute::Cpu, AppReason::ProtectedUnconfirmed},
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, Ur, Lc, AppRoute::Cpu, AppReason::ProtectedUnconfirmed},
        {L"consent.exe", Gd, nullptr, nullptr, false, true, true, C, Lf, AppRoute::Cpu, AppReason::ProtectedFaulted},
        {L"LockApp.exe", Gd, nullptr, nullptr, false, true, true, C, Lf, AppRoute::Cpu, AppReason::ProtectedFaulted},
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, C, Lr, AppRoute::Cpu, AppReason::ProtectedReset},
        {L"CredentialUIBroker.exe", Gd, nullptr, nullptr, false, true, true, C, Lr, AppRoute::Cpu, AppReason::ProtectedReset},
        // An unavailable latch: required for LogonUI.exe and consent.exe, best effort for the other two.
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, C, Lu, AppRoute::Cpu, AppReason::ProtectedUnlatched},
        {L"consent.exe", Gd, nullptr, nullptr, false, true, true, C, Lu, AppRoute::Cpu, AppReason::ProtectedUnlatched},
        {L"LockApp.exe", Gd, nullptr, nullptr, false, true, true, C, Lu, AppRoute::Gpu, AppReason::Default},
        {L"CredentialUIBroker.exe", Gd, nullptr, nullptr, false, true, true, C, Lu, AppRoute::Gpu, AppReason::Default},
        // The gates come first: the first closed one names the reason.
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, false, Un, Lf, AppRoute::Cpu, AppReason::ProtectedDesktopCpu},
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, Un, Lf, AppRoute::Cpu, AppReason::ProtectedUnconfirmed},
        {L"LogonUI.exe", Gd, nullptr, nullptr, false, true, true, C, Lf, AppRoute::Cpu, AppReason::ProtectedFaulted},
        // Past the gates, the opt-outs of any image still apply: RenderOnCpu, Deny, allowlist, the mode.
        {L"LogonUI.exe", Gd, nullptr, nullptr, true, true, true, C, Lc, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"LogonUI.exe", Gd, nullptr, L"logonui.exe\0", false, true, true, C, Lc, AppRoute::Cpu, AppReason::Denied},
        {L"LogonUI.exe", Al, L"other.exe\0", nullptr, false, true, true, C, Lc, AppRoute::Cpu, AppReason::NotAllowed},
        {L"LogonUI.exe", AppMode::Cpu, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Cpu, AppReason::ModeCpu},
        {L"LogonUI.exe", AppMode::Invalid, nullptr, nullptr, false, true, true, C, Lc, AppRoute::Cpu, AppReason::ModeInvalid},
    };
    for (const GateCase &g : gates) {
        AppInputs in = {g.exe, g.mode, g.allow, g.deny, true, true, Component::Yes, g.cpu};
        in.protected_gpu = g.on;
        in.desktop_gpu = g.desktop;
        in.start = g.start;
        in.latch = g.latch;
        const AppDecision d = DecideApp(in);
        CHECK(d.route == g.route && d.reason == g.reason, "gate exe=%ls mode=%d on=%d desktop=%d start=%s latch=%s got %s",
              g.exe, (int)g.mode, g.on, g.desktop, StartHealthName(g.start), LatchName(g.latch), AppReasonName(d.reason));
    }
    // A provisional start: the record decides, then the latch as on a confirmed start.
    struct ProvisionalCase { const wchar_t *exe; bool store, off; Latch latch; AppRoute route; AppReason reason; };
    const ProvisionalCase provisionals[] = {
        {L"LogonUI.exe", true, false, Lc, AppRoute::Gpu, AppReason::Default},
        {L"consent.exe", true, false, Lc, AppRoute::Gpu, AppReason::Default},
        {L"LogonUI.exe", true, true, Lc, AppRoute::Cpu, AppReason::ProtectedProvisionalOff},
        {L"LogonUI.exe", false, true, Lc, AppRoute::Cpu, AppReason::ProtectedProvisionalOff},
        {L"LogonUI.exe", false, false, Lc, AppRoute::Cpu, AppReason::ProtectedUnconfirmed},
        {L"LockApp.exe", false, false, Lu, AppRoute::Cpu, AppReason::ProtectedUnconfirmed},
        {L"LogonUI.exe", true, false, Lf, AppRoute::Cpu, AppReason::ProtectedFaulted},
        {L"LogonUI.exe", true, false, Lr, AppRoute::Cpu, AppReason::ProtectedReset},
        {L"LogonUI.exe", true, false, Lu, AppRoute::Cpu, AppReason::ProtectedUnlatched},
    };
    for (const ProvisionalCase &p : provisionals) {
        AppInputs in = {p.exe, Gd, nullptr, nullptr, true, true, Component::Yes, false};
        in.protected_gpu = true;
        in.desktop_gpu = true;
        in.start = StartHealth::Provisional;
        in.latch = p.latch;
        in.provisional_store = p.store;
        in.provisional_off = p.off;
        const AppDecision d = DecideApp(in);
        CHECK(d.route == p.route && d.reason == p.reason, "provisional exe=%ls store=%d off=%d latch=%s got %s", p.exe,
              p.store, p.off, LatchName(p.latch), AppReasonName(d.reason));
    }
    // The provisional record does not open any other start state.
    {
        AppInputs in = {L"LogonUI.exe", Gd, nullptr, nullptr, true, true, Component::Yes, false};
        in.protected_gpu = in.desktop_gpu = in.provisional_store = true;
        in.latch = Lc;
        in.start = Un;
        CHECK(DecideApp(in).reason == AppReason::ProtectedUnconfirmed, "a record opened an unconfirmed start");
        in.start = Ur;
        CHECK(DecideApp(in).reason == AppReason::ProtectedUnconfirmed, "a record opened an unreadable start");
    }
    CHECK(!strcmp(AppReasonName(AppReason::ProtectedProvisionalOff), "app-protected-provisional-off") &&
          !strcmp(StartHealthName(StartHealth::Provisional), "provisional"), "provisional names");
    // A caller that fills no gate keeps every logon image on the CPU UMD.
    CHECK(DecideApp({L"LogonUI.exe", Gd, nullptr, nullptr, true, true}).reason == AppReason::Protected, "default gates");
    CHECK(!strcmp(AppReasonName(AppReason::ProtectedDesktopCpu), "app-protected-desktop-cpu") &&
          !strcmp(AppReasonName(AppReason::ProtectedUnconfirmed), "app-protected-unconfirmed") &&
          !strcmp(AppReasonName(AppReason::ProtectedFaulted), "app-protected-faulted") &&
          !strcmp(AppReasonName(AppReason::ProtectedReset), "app-protected-reset") &&
          !strcmp(AppReasonName(AppReason::ProtectedUnlatched), "app-protected-unlatched"), "protected reason names");
}

static void PolicyTests()
{
    using namespace bc250router;
    const wchar_t clients[] = L"gpu-window-control.exe\0Probe.EXE\0";
    struct Case { const wchar_t *exe; const wchar_t *clients; unsigned long force, require; bool blit, interop; Route route; Reason reason; };
    const Case cases[] = {
        {L"dwm.exe", nullptr, 0, 1, true, true, Route::Hosted, Reason::Hosted},
        {L"DWM.EXE", nullptr, 0, 1, true, true, Route::Hosted, Reason::Hosted},
        {L"dwm.exe", nullptr, 1, 1, true, true, Route::Cpu, Reason::KillSwitch},
        {L"dwm.exe", nullptr, 0xFFFFFFFF, 0, true, true, Route::Cpu, Reason::KillSwitch},
        {L"dwm.exe", nullptr, 0, 1, true, false, Route::Cpu, Reason::SwitchesOff},
        {L"dwm.exe", nullptr, 0, 1, false, true, Route::Cpu, Reason::SwitchesOff},
        {L"dwm.exe", nullptr, 0, 1, false, false, Route::Cpu, Reason::SwitchesOff},
        {L"dwm.exe", nullptr, 0, 0, false, false, Route::Hosted, Reason::Hosted},
        {L"explorer.exe", nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"dwm.exe.exe", nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"xdwm.exe", nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"dwm", nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"", nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {nullptr, nullptr, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"probe.exe", clients, 0, 1, true, true, Route::Hosted, Reason::Hosted},
        {L"gpu-window-control.exe", clients, 1, 1, true, true, Route::Cpu, Reason::KillSwitch},
        {L"other.exe", clients, 0, 1, true, true, Route::Cpu, Reason::NotHostedClient},
        {L"dwm.exe", clients, 0, 1, true, true, Route::Hosted, Reason::Hosted},
    };
    for (const Case &c : cases) {
        Decision d = Decide({c.exe, c.clients, c.force, c.require, c.blit, c.interop});
        CHECK(d.route == c.route && d.reason == c.reason, "exe=%ls force=%lu require=%lu blit=%d interop=%d got %s",
              c.exe ? c.exe : L"(null)", c.force, c.require, c.blit, c.interop, ReasonName(d.reason));
    }
    CHECK(kDwmUseDxvkDefault, "default for DwmUseDxvk must be true");
    CHECK(!strcmp(ReasonName(Reason::Dxvk), "dxvk"), "ReasonName(Dxvk)=%s", ReasonName(Reason::Dxvk));
    // Exhaustive DwmUseDxvk x DwmForceCpu x RequireKmdSwitches x KMD switches x entry_10_2 matrix.
    const wchar_t *matrixExes[] = {L"dwm.exe", L"probe.exe", L"explorer.exe"};
    for (const wchar_t *exe : matrixExes) {
        const bool hostedClient = !_wcsicmp(exe, L"dwm.exe") || !_wcsicmp(exe, L"probe.exe");
        for (int useDxvk = 0; useDxvk <= 1; ++useDxvk)
            for (unsigned long force = 0; force <= 1; ++force)
                for (unsigned long req = 0; req <= 1; ++req)
                    for (int blit = 0; blit <= 1; ++blit)
                        for (int interop = 0; interop <= 1; ++interop)
                            for (int e102 = 0; e102 <= 1; ++e102) {
                                const Decision got = Decide({exe, clients, force, req, blit != 0, interop != 0,
                                                             useDxvk != 0, e102 != 0});
                                Route wantRoute;
                                Reason wantReason;
                                if (!hostedClient) {
                                    wantRoute = Route::Cpu; wantReason = Reason::NotHostedClient;
                                } else if (force) {
                                    wantRoute = Route::Cpu; wantReason = Reason::KillSwitch;
                                } else if (req && !(blit && interop)) {
                                    wantRoute = Route::Cpu; wantReason = Reason::SwitchesOff;
                                } else if (useDxvk && e102) {
                                    wantRoute = Route::Dxvk; wantReason = Reason::Dxvk;
                                } else {
                                    wantRoute = Route::Hosted; wantReason = Reason::Hosted;
                                }
                                CHECK(got.route == wantRoute && got.reason == wantReason,
                                      "matrix exe=%ls dxvk=%d force=%lu req=%lu blit=%d interop=%d e102=%d got %s",
                                      exe, useDxvk, force, req, blit, interop, e102, ReasonName(got.reason));
                            }
    }

    // Application policy.
    const wchar_t allow[] = L"steamwebhelper.exe\0D3D11MT.EXE\0d3d11bench.exe\0";
    const wchar_t deny[] = L"witcher3.exe\0d3d11bench.exe\0";
    const wchar_t protectedAllowed[] = L"logonui.exe\0consent.exe\0lockapp.exe\0credentialuibroker.exe\0winlogon.exe\0";
    struct AppCase { const wchar_t *exe; AppMode mode; const wchar_t *allow, *deny; bool e102, gpu; AppRoute route; AppReason reason; };
    const AppMode Al = AppMode::Allowlist, Gd = AppMode::GpuDefault;
    const AppCase app[] = {
        {L"d3d11mt.exe", Al, allow, nullptr, true, true, AppRoute::Gpu, AppReason::Allowed},
        {L"D3D11mt.Exe", Al, allow, deny, true, true, AppRoute::Gpu, AppReason::Allowed},
        {L"steamwebhelper.exe", Al, allow, deny, true, true, AppRoute::Gpu, AppReason::Allowed},
        {L"notepad.exe", Al, allow, deny, true, true, AppRoute::Cpu, AppReason::NotAllowed},
        {L"d3d11mt", Al, allow, nullptr, true, true, AppRoute::Cpu, AppReason::NotAllowed},
        {L"xd3d11mt.exe", Al, allow, nullptr, true, true, AppRoute::Cpu, AppReason::NotAllowed},
        {L"d3d11mt.exe", Al, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::NotAllowed},
        {L"d3d11bench.exe", Al, allow, deny, true, true, AppRoute::Cpu, AppReason::Denied},
        {L"notepad.exe", Gd, nullptr, nullptr, true, true, AppRoute::Gpu, AppReason::Default},
        {L"notepad.exe", Gd, allow, deny, true, true, AppRoute::Gpu, AppReason::Default},
        {L"WITCHER3.EXE", Gd, allow, deny, true, true, AppRoute::Cpu, AppReason::Denied},
        {L"d3d11bench.exe", Gd, allow, deny, true, true, AppRoute::Cpu, AppReason::Denied},
        {L"d3d11mt.exe", AppMode::Cpu, allow, nullptr, true, true, AppRoute::Cpu, AppReason::ModeCpu},
        {L"d3d11mt.exe", AppMode::Invalid, allow, nullptr, true, true, AppRoute::Cpu, AppReason::ModeInvalid},
        {L"d3d11mt.exe", (AppMode)17, allow, nullptr, true, true, AppRoute::Cpu, AppReason::ModeInvalid},
        {L"d3d11mt.exe", Al, allow, nullptr, false, true, AppRoute::Cpu, AppReason::D3d10Entry},
        {L"notepad.exe", Gd, nullptr, nullptr, false, true, AppRoute::Cpu, AppReason::D3d10Entry},
        // BD-081: the Direct3D 10.0 runtime of Windows 11 opens the router through OpenAdapter10_2 (measured
        // 2026-10-07), so a D3D10.0 application is decided at e102=true: the GPU UMD under gpu-default and for an
        // allowed image, the CPU UMD for a denied or a not-allowed one, exactly as a D3D11 application.
        {L"d3d10probe.exe", Gd, nullptr, nullptr, true, true, AppRoute::Gpu, AppReason::Default},
        {L"d3d10probe.exe", Al, L"d3d10probe.exe\0", nullptr, true, true, AppRoute::Gpu, AppReason::Allowed},
        {L"d3d10probe.exe", Al, allow, nullptr, true, true, AppRoute::Cpu, AppReason::NotAllowed},
        {L"d3d10probe.exe", Gd, nullptr, L"d3d10probe.exe\0", true, true, AppRoute::Cpu, AppReason::Denied},
        {L"d3d11mt.exe", Al, allow, nullptr, true, false, AppRoute::Cpu, AppReason::GpuUmdUnset},
        {L"notepad.exe", Gd, nullptr, nullptr, true, false, AppRoute::Cpu, AppReason::GpuUmdUnset},
        {L"logonui.exe", Gd, protectedAllowed, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"LogonUI.exe", Al, protectedAllowed, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"consent.exe", Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"lockapp.exe", Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"CredentialUIBroker.exe", Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"winlogon.exe", Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"", Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::NoExe},
        {nullptr, Gd, nullptr, nullptr, true, true, AppRoute::Cpu, AppReason::NoExe},
    };
    for (const AppCase &c : app) {
        AppDecision d = DecideApp({c.exe, c.mode, c.allow, c.deny, c.e102, c.gpu});
        CHECK(d.route == c.route && d.reason == c.reason, "app exe=%ls mode=%d e102=%d gpu=%d got %s",
              c.exe ? c.exe : L"(null)", (int)c.mode, c.e102, c.gpu, AppReasonName(d.reason));
    }

    // Windows components take the GPU UMD under gpu-default since train b20 (BD-061 verified, BD-088), and since
    // 2026-11-02 so does an image whose path or the Windows directory cannot be resolved (Component::Unknown): since
    // BD-088 the CPU route is empty. The classification is still an input, so these rows prove that
    // no value of it changes the answer. Deny and the protected list still win.
    const wchar_t allowDx[] = L"dxdiag.exe\0";
    const Component Y = Component::Yes, N = Component::No, U = Component::Unknown;
    struct CompCase { const wchar_t *exe; AppMode mode; const wchar_t *allow, *deny; Component component; AppRoute route; AppReason reason; };
    const CompCase comp[] = {
        {L"notepad.exe", Gd, allowDx, nullptr, Y, AppRoute::Gpu, AppReason::Default},
        {L"dxdiag.exe", Gd, allowDx, nullptr, Y, AppRoute::Gpu, AppReason::Default},
        {L"game.exe", Gd, allowDx, nullptr, N, AppRoute::Gpu, AppReason::Default},
        {L"witcher3.exe", Gd, allowDx, deny, N, AppRoute::Cpu, AppReason::Denied},
        {L"dxdiag.exe", Gd, allowDx, L"dxdiag.exe\0", Y, AppRoute::Cpu, AppReason::Denied},
        {L"logonui.exe", Gd, protectedAllowed, nullptr, Y, AppRoute::Cpu, AppReason::Protected},
        {L"notepad.exe", Al, allowDx, nullptr, Y, AppRoute::Cpu, AppReason::NotAllowed},
        {L"dxdiag.exe", Al, allowDx, nullptr, Y, AppRoute::Gpu, AppReason::Allowed},
        // An unresolved image: the GPU UMD under gpu-default, with or without an Allow entry (BD-088 step 1; until
        // 2026-11-02 the first two rows gave the CPU UMD with reason app-component-unknown).
        {L"game.exe", Gd, allowDx, nullptr, U, AppRoute::Gpu, AppReason::Default},
        {L"game.exe", Gd, nullptr, nullptr, U, AppRoute::Gpu, AppReason::Default},
        {L"dxdiag.exe", Gd, allowDx, nullptr, U, AppRoute::Gpu, AppReason::Default},
        {L"dxdiag.exe", Gd, allowDx, L"dxdiag.exe\0", U, AppRoute::Cpu, AppReason::Denied},
        {L"logonui.exe", Gd, protectedAllowed, nullptr, U, AppRoute::Cpu, AppReason::Protected},
        {L"PickerHost.exe", Gd, nullptr, nullptr, U, AppRoute::Cpu, AppReason::DialogHost},
        {L"game.exe", Al, nullptr, nullptr, U, AppRoute::Cpu, AppReason::NotAllowed},
        {L"game.exe", Al, L"game.exe\0", nullptr, U, AppRoute::Gpu, AppReason::Allowed},
    };
    for (const CompCase &c : comp) {
        AppDecision d = DecideApp({c.exe, c.mode, c.allow, c.deny, true, true, c.component});
        CHECK(d.route == c.route && d.reason == c.reason, "component exe=%ls mode=%d comp=%s got %s",
              c.exe, (int)c.mode, ComponentName(c.component), AppReasonName(d.reason));
    }    // The route line names the classification; the names are part of the log format.
    CHECK(!strcmp(ComponentName(Y), "yes") && !strcmp(ComponentName(N), "no") && !strcmp(ComponentName(U), "unknown"),
          "component names %s %s %s", ComponentName(Y), ComponentName(N), ComponentName(U));
    // RenderOnCpu (the per-application graphics setting): the CPU UMD after the protected list and before Deny. It
    // never widens the GPU route: the mode, the protected list and the GPU UMD path keep their answers.
    struct CpuCase { const wchar_t *exe; AppMode mode; const wchar_t *allow, *deny; bool e102, gpu, cpu; AppRoute route; AppReason reason; };
    const CpuCase cpu[] = {
        {L"notepad.exe", Gd, nullptr, nullptr, true, true, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"notepad.exe", Gd, nullptr, nullptr, true, true, false, AppRoute::Gpu, AppReason::Default},
        {L"d3d11mt.exe", Al, allow, nullptr, true, true, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"d3d11bench.exe", Gd, nullptr, deny, true, true, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"d3d11bench.exe", Gd, nullptr, deny, true, true, false, AppRoute::Cpu, AppReason::Denied},
        {L"d3d11mt.exe", AppMode::Cpu, allow, nullptr, true, true, true, AppRoute::Cpu, AppReason::ModeCpu},
        {L"d3d11mt.exe", AppMode::Invalid, allow, nullptr, true, true, true, AppRoute::Cpu, AppReason::ModeInvalid},
        {L"logonui.exe", Gd, protectedAllowed, nullptr, true, true, true, AppRoute::Cpu, AppReason::Protected},
        {L"", Gd, nullptr, nullptr, true, true, true, AppRoute::Cpu, AppReason::NoExe},
        {L"notepad.exe", Gd, nullptr, nullptr, false, true, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"notepad.exe", Gd, nullptr, nullptr, true, false, true, AppRoute::Cpu, AppReason::RenderOnCpu},
    };
    for (const CpuCase &c : cpu) {
        AppDecision d = DecideApp({c.exe, c.mode, c.allow, c.deny, c.e102, c.gpu, Component::No, c.cpu});
        CHECK(d.route == c.route && d.reason == c.reason, "render-on-cpu exe=%ls mode=%d cpu=%d got %s",
              c.exe, (int)c.mode, c.cpu, AppReasonName(d.reason));
    }
    CHECK(!strcmp(AppReasonName(AppReason::RenderOnCpu), "app-render-on-cpu"), "reason name %s",
          AppReasonName(AppReason::RenderOnCpu));
    ProtectedTests();
    struct PathCase { const wchar_t *image, *windows; bool component; };
    const PathCase paths[] = {
        {L"C:\\Windows\\System32\\notepad.exe", L"C:\\Windows", true},
        {L"c:\\windows\\SystemApps\\Microsoft.Windows.StartMenuExperienceHost_cw5n1h2txyewy\\StartMenuExperienceHost.exe", L"C:\\Windows\\", true},
        {L"C:\\Windows\\explorer.exe", L"C:\\Windows", true},
        {L"C:\\Windows2\\game.exe", L"C:\\Windows", false},
        {L"C:\\Windows.old\\game.exe", L"C:\\Windows", false},
        {L"C:\\WindowsGames\\game.exe", L"C:\\Windows", false},
        {L"C:\\Program Files\\WindowsApps\\Microsoft.WindowsNotepad_11.2507.26.0_x64__8wekyb3d8bbwe\\Notepad\\Notepad.exe", L"C:\\Windows", true},
        {L"C:\\Program Files\\WindowsApps\\Microsoft.WindowsCalculator_11.2502.2.0_x64__8wekyb3d8bbwe\\CalculatorApp.exe", L"C:\\Windows", true},
        {L"C:\\Program Files\\WindowsApps\\MicrosoftWindows.Client.CBS_1000.0_x64__cw5n1h2txyewy\\x.exe", L"C:\\Windows", true},
        {L"D:\\WindowsApps\\Microsoft.Foo_1.0_x64__8wekyb3d8bbwe\\foo.exe", L"C:\\Windows", true},
        {L"C:\\Program Files\\WindowsApps\\BethesdaSoftworks.Game_1.0_x64__3275kfvn8vcwc\\game.exe", L"C:\\Windows", false},
        {L"C:\\XboxGames\\Game\\Content\\game.exe", L"C:\\Windows", false},
        {L"D:\\SteamLibrary\\steamapps\\common\\Factorio\\bin\\x64\\factorio.exe", L"C:\\Windows", false},
        {L"C:\\Program Files (x86)\\Steam\\bin\\cef\\cef.win64\\steamwebhelper.exe", L"C:\\Windows", false},
        {L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe", L"C:\\Windows", false},
        {L"C:\\Games\\MicrosoftWindowsApps\\game.exe", L"C:\\Windows", false},
        {L"C:\\Windows\\notepad.exe", L"", false},
        {L"", L"C:\\Windows", false},
        {nullptr, L"C:\\Windows", false},
    };
    for (const PathCase &p : paths)
        CHECK(IsWindowsComponentPath(p.image, p.windows) == p.component, "IsWindowsComponentPath(%ls, %ls) != %d",
              p.image ? p.image : L"(null)", p.windows, p.component);
    // BD-126: the router's built-in default Deny list. The Windows firewall notification dialog (PickerHost.exe,
    // the File Picker UI Host, which hosts FirewallNotificationDialogServer) stayed an empty white window with the
    // application icon for two minutes on the application GPU UMD under gpu-default, observed on 2026-10-12 on
    // tester.28, so the image takes the CPU UMD with no registry entry and with its own reason. The decision table
    // below is the whole claim of this change: a route, not a painted window. One image, not a class of images:
    // routing every Windows component to the CPU UMD cost FL 12_1 (the mitigation of 2026-10-04, BD-088); BD-061,
    // the defect behind that mitigation, is fixed since b20, so this failure is a new one.
    // An Allow entry is an explicit operator decision and lifts the built-in default, so the GPU route can be
    // measured again without a new router build. A registry Deny entry, the protected list, RenderOnCpu and the
    // allowlist's own "not in Allow" keep their answers over it.
    CHECK(IsCpuOnlyDialogHost(L"PickerHost.exe"), "PickerHost.exe is not on the built-in default Deny list");
    CHECK(IsCpuOnlyDialogHost(L"pickerhost.EXE"), "the built-in default Deny list is case-sensitive");
    CHECK(!IsCpuOnlyDialogHost(L"notepad.exe") && !IsCpuOnlyDialogHost(L"") && !IsCpuOnlyDialogHost(nullptr),
          "the built-in default Deny list matches an image it must not");
    // BD-168 class: the Windows Security app (SecHealthUI.exe) was on the built-in list from tester.31v3 to tester.35,
    // because opening it on the application GPU UMD made DWM crash in a loop (2026-10-20, tester.31v2). With the
    // BD-168 fix in the desktop zink it opened and painted on the GPU route with no DWM restart (lab run
    // 20261102T041155Z), so it is off the list and takes the GPU UMD like any other image.
    CHECK(!IsCpuOnlyDialogHost(L"SecHealthUI.exe") && !IsCpuOnlyDialogHost(L"sechealthui.EXE"),
          "SecHealthUI.exe is still on the built-in default Deny list");
    const wchar_t allowPicker[] = L"other.exe\0PICKERHOST.EXE\0";
    const wchar_t denyPicker[] = L"pickerhost.exe\0";
    // BD-168 class, GitHub #44: typing in the Start menu search (SearchHost.exe) on the application GPU UMD made DWM
    // crash every 3 to 7 s on 26300 (tester.32); with the image in the registry Deny list there was no crash, and
    // with the entry removed the crashes came back. It joins the built-in list with the same rules.
    CHECK(IsCpuOnlyDialogHost(L"SearchHost.exe") && IsCpuOnlyDialogHost(L"searchhost.EXE"),
          "SearchHost.exe is not on the built-in default Deny list");
    CHECK(!IsCpuOnlyDialogHost(L"SearchApp.exe") && !IsCpuOnlyDialogHost(L"SearchIndexer.exe") &&
          !IsCpuOnlyDialogHost(L"SearchHost"), "the built-in default Deny list matches a neighbour of SearchHost.exe");
    const wchar_t allowSecHealth[] = L"SECHEALTHUI.EXE\0";
    const wchar_t allowSearch[] = L"other.exe\0SEARCHHOST.EXE\0";
    const wchar_t denySearch[] = L"searchhost.exe\0";
    const wchar_t denySecHealth[] = L"sechealthui.exe\0";
    struct DialogCase { const wchar_t *exe; AppMode mode; const wchar_t *allow, *deny; bool cpu;
                        AppRoute route; AppReason reason; };
    const DialogCase dialogs[] = {
        {L"PickerHost.exe", Gd, nullptr, nullptr, false, AppRoute::Cpu, AppReason::DialogHost},
        {L"pickerhost.exe", Gd, nullptr, nullptr, false, AppRoute::Cpu, AppReason::DialogHost},
        {L"PICKERHOST.EXE", Gd, allowDx, deny, false, AppRoute::Cpu, AppReason::DialogHost},
        {L"PickerHost.exe", Gd, nullptr, nullptr, false, AppRoute::Cpu, AppReason::DialogHost},
        // Allowlist mode answers first and keeps its own reason: the built-in list adds nothing there, because
        // every unlisted image is already on the CPU UMD.
        {L"PickerHost.exe", Al, allowDx, nullptr, false, AppRoute::Cpu, AppReason::NotAllowed},
        {L"PickerHost.exe", Al, nullptr, nullptr, false, AppRoute::Cpu, AppReason::NotAllowed},
        // Allow lifts it; a registry Deny entry and RenderOnCpu still answer first, with their own reason.
        {L"PickerHost.exe", Gd, allowPicker, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"PickerHost.exe", Al, allowPicker, nullptr, false, AppRoute::Gpu, AppReason::Allowed},
        {L"PickerHost.exe", Gd, allowPicker, denyPicker, false, AppRoute::Cpu, AppReason::Denied},
        {L"PickerHost.exe", Gd, allowPicker, nullptr, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        {L"PickerHost.exe", AppMode::Cpu, allowPicker, nullptr, false, AppRoute::Cpu, AppReason::ModeCpu},
        // Negative controls: the match is the exact base name, so a neighbouring image keeps the GPU route. Each of
        // these fails if the built-in list ever becomes a prefix or substring test.
        {L"picker.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"xpickerhost.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"PickerHost.exe.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"pickerhost", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        // SecHealthUI.exe is off the built-in list: under gpu-default it takes the GPU UMD with the default reason, and
        // the user's own lists and RenderOnCpu keep their answers.
        {L"SecHealthUI.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"SECHEALTHUI.EXE", Gd, allowDx, deny, false, AppRoute::Gpu, AppReason::Default},
        {L"SecHealthUI.exe", Al, nullptr, nullptr, false, AppRoute::Cpu, AppReason::NotAllowed},
        {L"SecHealthUI.exe", Al, allowSecHealth, nullptr, false, AppRoute::Gpu, AppReason::Allowed},
        {L"SecHealthUI.exe", Gd, nullptr, denySecHealth, false, AppRoute::Cpu, AppReason::Denied},
        {L"SecHealthUI.exe", Gd, nullptr, nullptr, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        // SearchHost.exe (BD-168 class, GitHub #44), below SystemApps: the same answers. Allow lifts it.
        {L"SearchHost.exe", Gd, nullptr, nullptr, false, AppRoute::Cpu, AppReason::DialogHost},
        {L"SEARCHHOST.EXE", Gd, allowDx, deny, false, AppRoute::Cpu, AppReason::DialogHost},
        {L"SearchHost.exe", Al, nullptr, nullptr, false, AppRoute::Cpu, AppReason::NotAllowed},
        {L"SearchHost.exe", Gd, allowSearch, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"SearchHost.exe", Al, allowSearch, nullptr, false, AppRoute::Gpu, AppReason::Allowed},
        {L"SearchHost.exe", Gd, allowSearch, denySearch, false, AppRoute::Cpu, AppReason::Denied},
        {L"SearchHost.exe", Gd, allowSearch, nullptr, true, AppRoute::Cpu, AppReason::RenderOnCpu},
        // The older search image and the indexer keep the GPU route.
        {L"SearchApp.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
        {L"SearchIndexer.exe", Gd, nullptr, nullptr, false, AppRoute::Gpu, AppReason::Default},
    };
    for (const DialogCase &c : dialogs) {
        AppDecision d = DecideApp({c.exe, c.mode, c.allow, c.deny, true, true, Component::No, c.cpu});
        CHECK(d.route == c.route && d.reason == c.reason, "dialog-host exe=%ls mode=%d cpu=%d got %s",
              c.exe, (int)c.mode, c.cpu, AppReasonName(d.reason));
    }
    CHECK(!strcmp(AppReasonName(AppReason::DialogHost), "app-dialog-host"), "reason name %s",
          AppReasonName(AppReason::DialogHost));

    struct ModeCase { const wchar_t *text; AppMode mode; };
    const ModeCase modes[] = {
        {L"cpu", AppMode::Cpu}, {L"CPU", AppMode::Cpu}, {L"allowlist", AppMode::Allowlist}, {L"AllowList", AppMode::Allowlist},
        {L"gpu-default", AppMode::GpuDefault}, {L"GPU-Default", AppMode::GpuDefault},
        {L"gpu", AppMode::Invalid}, {L"gpu_default", AppMode::Invalid}, {L"", AppMode::Invalid}, {L" cpu", AppMode::Invalid},
        {L"allowlist ", AppMode::Invalid}, {nullptr, AppMode::Invalid},
    };
    for (const ModeCase &m : modes)
        CHECK(ParseAppMode(m.text) == m.mode, "ParseAppMode(%ls) = %s", m.text ? m.text : L"(null)", AppModeName(ParseAppMode(m.text)));
}

// ---------------------------------------------------------------- registry double

static HKEY Root;
static std::wstring Layout;

static HKEY Sub(const wchar_t *path)
{
    HKEY k = nullptr;
    LSTATUS s = RegCreateKeyExW(Root, path, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &k, nullptr);
    if (s != ERROR_SUCCESS) { printf("  RegCreateKeyEx %ls failed %ld\n", path, s); ExitProcess(3); }
    return k;
}
static const wchar_t RouterKey[] = L"SOFTWARE\\amdgpu-wddm\\DesktopRouter";
static const wchar_t HostedKey[] = L"SOFTWARE\\amdgpu-wddm\\HostedUmd";
static const wchar_t KmdKey[] = L"SOFTWARE\\amdgpu-wddm\\RouterTestState";
static const wchar_t AppKey[] = L"SOFTWARE\\amdgpu-wddm\\AppRouter";
static const wchar_t GraphicsKey[] = L"SOFTWARE\\amdgpu-wddm\\Graphics"; // app-settings-core.h
// The UMD path values of the router under test and of the other bitness (router.cpp, BD-064): a 32-bit router reads
// CpuUmdPathWow, HostedUmdPathWow and GpuUmdPathWow and must ignore the 64-bit names, and the other way round.
#ifdef _WIN64
static const wchar_t CpuUmdPathName[] = L"CpuUmdPath", HostedUmdPathName[] = L"HostedUmdPath",
                     DxvkUmdPathName[] = L"DxvkUmdPath", GpuUmdPathName[] = L"GpuUmdPath";
static const wchar_t OtherCpuUmdPathName[] = L"CpuUmdPathWow", OtherDxvkUmdPathName[] = L"DxvkUmdPathWow",
                     OtherGpuUmdPathName[] = L"GpuUmdPathWow";
static const wchar_t HostedUmdRel[] = L"router\\bc250d3d_zink.dll";
static const wchar_t RelocatedDxvkRel[] = L"relocated\\d3d11\\amdgpu_wddm_d3d11.dll";
#else
static const wchar_t CpuUmdPathName[] = L"CpuUmdPathWow", HostedUmdPathName[] = L"HostedUmdPathWow",
                     DxvkUmdPathName[] = L"DxvkUmdPathWow", GpuUmdPathName[] = L"GpuUmdPathWow";
static const wchar_t OtherCpuUmdPathName[] = L"CpuUmdPath", OtherDxvkUmdPathName[] = L"DxvkUmdPath",
                     OtherGpuUmdPathName[] = L"GpuUmdPath";
static const wchar_t HostedUmdRel[] = L"router\\bc250d3d_zink32.dll";
static const wchar_t RelocatedDxvkRel[] = L"relocated\\d3d11\\amdgpu_wddm_d3d1132.dll";
#endif

static void SetSz(const wchar_t *key, const wchar_t *name, const std::wstring &v)
{
    HKEY k = Sub(key);
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}
static void SetDw(const wchar_t *key, const wchar_t *name, DWORD v)
{
    HKEY k = Sub(key);
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
    RegCloseKey(k);
}
static void SetMulti(const wchar_t *key, const wchar_t *name, const std::vector<std::wstring> &items)
{
    std::wstring block;
    for (auto &i : items) { block += i; block.push_back(0); }
    block.push_back(0);
    HKEY k = Sub(key);
    RegSetValueExW(k, name, 0, REG_MULTI_SZ, (const BYTE *)block.data(), (DWORD)(block.size() * sizeof(wchar_t)));
    RegCloseKey(k);
}
static void Switches(bool blit, bool interop)
{
    SetDw(KmdKey, L"EnableGpuPresentBlit", blit ? 1 : 0);
    SetDw(KmdKey, L"EnableCddDwmInterop", interop ? 1 : 0);
}
// KMD 0.7.181+: the start-latched state, effective | requested << 8.
static void Latched(DWORD state) { SetDw(KmdKey, L"InteropLastState", state); }

static void OpenHive(const std::string &scenario)
{
    std::wstring path = Layout + L"\\hives\\" + std::wstring(scenario.begin(), scenario.end()) + L".dat";
    LSTATUS s = RegLoadAppKeyW(path.c_str(), &Root, KEY_ALL_ACCESS, 0, 0);
    if (s != ERROR_SUCCESS) { printf("  RegLoadAppKey failed %ld\n", s); ExitProcess(3); }
}
static void OverrideHklm()
{
    LSTATUS s = RegOverridePredefKey(HKEY_LOCAL_MACHINE, Root);
    if (s != ERROR_SUCCESS) { printf("  RegOverridePredefKey failed %ld\n", s); ExitProcess(3); }
}

// ---------------------------------------------------------------- runtime double

enum class Query { Trailer, NoTrailer, Fail, BadVersion, ZeroLuid, BadReserved };
static Query QueryMode = Query::Trailer;
// M15.14 increment 2: the scan-out caps trailer the double writes behind the identity, as the kernel driver
// does when EnableDirectFlipHandshake and every flip-path gate are on. Off (all zero) by default, which is
// what a kernel driver without the trailer and a start with the switch off both write. A scenario sets the
// three fields; ScanoutFlags 0 with a geometry is the torn shape a reader must refuse as well.
static bool ScanoutTrailer;
static unsigned ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
static unsigned ScanoutWidth, ScanoutHeight;
static UINT64 QueryLuid = 0x0000000100002A5FULL;
static unsigned QueryCalls;
static UINT QuerySize;
static HANDLE QueryHandle;

// The adapter query sizes a reader may legitimately ask for. The identity trailer alone is
// BC250_ADAPTER_CAPS_BYTES; a reader that also reads the M15.14 scan-out caps trailer must size its buffer
// BC250_SCANOUT_CAPS_TOTAL, because the kernel driver writes the trailer only into a buffer long enough to
// hold it (driver/contract/bc250_scanout_caps.h). Both are right, so the gate accepts either and the message
// names the one it saw.
static bool CapsQuerySize(UINT bytes)
{
    return bytes == BC250_ADAPTER_CAPS_BYTES || bytes == BC250_SCANOUT_CAPS_TOTAL;
}

static HRESULT APIENTRY FakeQueryAdapterInfo(HANDLE adapter, const D3DDDICB_QUERYADAPTERINFO *q)
{
    ++QueryCalls;
    QueryHandle = adapter;
    QuerySize = q->PrivateDriverDataSize;
    if (QueryMode == Query::Fail) return E_FAIL;
    if (QueryMode == Query::NoTrailer || q->PrivateDriverDataSize < BC250_ADAPTER_CAPS_BYTES) return S_OK;
    bc250_adapter_identity t = {BC250_ADAPTER_IDENTITY_MAGIC, BC250_ADAPTER_IDENTITY_VERSION, sizeof(t),
                                (unsigned)QueryLuid, (unsigned)(QueryLuid >> 32), 0};
    if (QueryMode == Query::BadVersion) t.version = 2;
    if (QueryMode == Query::ZeroLuid) t.luid_low = t.luid_high = 0;
    if (QueryMode == Query::BadReserved) t.reserved = 1;
    memcpy((BYTE *)q->pPrivateDriverData + BC250_ADAPTER_IDENTITY_OFFSET, &t, sizeof(t));
    // Whole or not at all, and only into a buffer that holds all of it (driver/kmd/wddm.c).
    if (ScanoutTrailer && q->PrivateDriverDataSize >= BC250_SCANOUT_CAPS_TOTAL) {
        bc250_scanout_caps c = {BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION, sizeof(c), ScanoutFlags,
                                ScanoutWidth, ScanoutHeight};
        memcpy((BYTE *)q->pPrivateDriverData + BC250_SCANOUT_CAPS_OFFSET, &c, sizeof(c));
    }
    return S_OK;
}

struct Opened {
    HRESULT hr;
    UINT_PTR tag;
    D3D10_2DDI_ADAPTERFUNCS funcs;
    D3D10DDI_HADAPTER adapter;
};

static Opened Open(HMODULE m, const char *entry)
{
    Opened o = {};
    static D3DDDI_ADAPTERCALLBACKS callbacks;
    callbacks.pfnQueryAdapterInfoCb = (PFND3DDDI_QUERYADAPTERINFOCB)FakeQueryAdapterInfo;
    D3D10DDIARG_OPENADAPTER a = {};
    a.hRTAdapter.handle = (HANDLE)(UINT_PTR)0x5A5A;
    a.Interface = D3D10_0_DDI_INTERFACE_VERSION;
    a.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
    a.pAdapterCallbacks = &callbacks;
    a.pAdapterFuncs_2 = &o.funcs;
    auto fn = (HRESULT(APIENTRY *)(D3D10DDIARG_OPENADAPTER *))GetProcAddress(m, entry);
    if (!fn) { o.hr = E_NOINTERFACE; return o; }
    o.hr = fn(&a);
    o.tag = (UINT_PTR)a.hAdapter.pDrvPrivate;
    o.adapter = a.hAdapter;
    return o;
}

static HMODULE LoadAt(const std::wstring &relative)
{
    std::wstring p = Layout + L"\\" + relative;
    HMODULE m = LoadLibraryExW(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { printf("  LoadLibrary %ls failed %lu\n", p.c_str(), GetLastError()); ExitProcess(3); }
    if (relative.find(L"bc250d3d_router.dll") != std::wstring::npos &&
        !GetProcAddress(m,"Bc250RouterStateFixture") && !GetProcAddress(m,"_Bc250RouterStateFixture@0")) {
        printf("  private-hive gate requires bc250d3d_router-test.dll\n");
        ExitProcess(3);
    }
    return m;
}
static bool Loaded(const std::wstring &relative) { return GetModuleHandleW((Layout + L"\\" + relative).c_str()) != nullptr; }
// The module the ROUTER loaded, never loaded again here: the front scenarios ask the hosted double what it
// recorded, and a second LoadLibrary of the same path would be the same module anyway.
static HMODULE ModuleAt(const std::wstring &relative) { return GetModuleHandleW((Layout + L"\\" + relative).c_str()); }
static bool Exists(const std::wstring &path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
static std::string ReadAll(const std::wstring &path)
{
    std::string s;
    FILE *f = nullptr;
    // Shared read: the UMD still holds its log open for writing, as a reader on the lab would find it.
    f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
    if (!f) return s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}
static std::wstring ExeBase()
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t *b = wcsrchr(exe, L'\\');
    return b ? b + 1 : exe;
}
static std::wstring RouteLog(const std::wstring &dir)
{
    return dir + L"\\route-" + ExeBase() + L"-" + std::to_wstring(GetCurrentProcessId()) + L".log";
}

// Tags of the fake UMDs (fake-umd.cpp): CPU 0xC0, hosted 0x60, application GPU 0xA0.
static const UINT_PTR CpuTag102 = 0xC0 * 1000 + 102, CpuTag10 = 0xC0 * 1000 + 10;
static const UINT_PTR HostedTag102 = 0x60 * 1000 + 102, HostedTag10 = 0x60 * 1000 + 10;
static const UINT_PTR AppTag102 = 0xA0 * 1000 + 102;

static std::wstring Upper(std::wstring s) { for (auto &c : s) c = (wchar_t)towupper(c); return s; }
static void DeleteValue(const wchar_t *key, const wchar_t *name)
{
    HKEY k = Sub(key);
    RegDeleteValueW(k, name);
    RegCloseKey(k);
}
// Application policy: the given mode, the application double as GPU UMD (relative to the layout), lines to applogs.
static void AppBase(const wchar_t *mode, const wchar_t *gpu = L"app\\amdgpu_wddm_d3d11.dll")
{
    if (mode) SetSz(AppKey, L"Mode", mode);
    if (gpu) SetSz(AppKey, GpuUmdPathName, Layout + L"\\" + gpu);
    SetSz(AppKey, L"RouteLogDirectory", Layout + L"\\applogs");
}
static std::string AppLog() { return ReadAll(RouteLog(Layout + L"\\applogs")); }
static bool Has(const std::string &log, const char *text) { return log.find(text) != std::string::npos; }

// The logon images (router-latch.h): the store in the private hive, and a kernel driver state with a confirmed start.
static const wchar_t LatchKey[] = L"SOFTWARE\\amdgpu-wddm\\ProtectedLatch";
static void SetQw(const wchar_t *key, const wchar_t *name, ULONGLONG v)
{
    HKEY k = Sub(key);
    RegSetValueExW(k, name, 0, REG_QWORD, (const BYTE *)&v, sizeof(v));
    RegCloseKey(k);
}
static bool LatchHas(const wchar_t *name)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(Root, LatchKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    const bool has = RegQueryValueExW(k, name, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(k);
    return has;
}
// The DWORD, or -1 when absent or of another kind.
static long LatchDword(const wchar_t *name)
{
    DWORD v = 0, bytes = sizeof(v), type = 0;
    HKEY k = nullptr;
    if (RegOpenKeyExW(Root, LatchKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return -1;
    const LSTATUS s = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)&v, &bytes);
    RegCloseKey(k);
    return s == ERROR_SUCCESS && type == REG_DWORD ? (long)v : -1;
}
static bool LatchQword(const wchar_t *name, ULONGLONG *v)
{
    DWORD bytes = sizeof(*v), type = 0;
    HKEY k = nullptr;
    if (RegOpenKeyExW(Root, LatchKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return false;
    const LSTATUS s = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)v, &bytes);
    RegCloseKey(k);
    return s == ERROR_SUCCESS && type == REG_QWORD;
}
// A process that started and ended: its id and creation time, as a marker that its process never removed.
static DWORD ExitedProcess(ULONGLONG *created)
{
    wchar_t cmd[MAX_PATH + 32];
    wchar_t system[MAX_PATH];
    if (!GetSystemDirectoryW(system, MAX_PATH)) return 0;
    swprintf_s(cmd, L"\"%ls\\cmd.exe\" /c exit 0", system);
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 0;
    WaitForSingleObject(pi.hProcess, 10000);
    FILETIME c, e, k, u;
    GetProcessTimes(pi.hProcess, &c, &e, &k, &u);
    *created = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
    const DWORD pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
}

// A handle as the front and the doubles print it, with printf's %p. The width is the pointer width of the
// build: 16 hex digits for x64, 8 for x86. An expected line must be composed, never written out, or the gate
// reads a 64-bit tree only (the x86 router gate failed front-on on exactly that).
static std::string Ptr(UINT_PTR value)
{
    char text[32];
    sprintf_s(text, "%p", (void *)value);
    return text;
}

// The desktop-route record (driver/contract/bc250_desktop_route.h). The router writes it only in dwm.exe, so the
// scenarios that check it run as <layout>\dwm\dwm.exe. The owner of the section is the default owner of this
// process's token (TokenOwner: the user, or the Administrators group for an elevated token); on the lab it is
// the compositor's account, Window Manager\DWM-<session>. ReadRecord reads with this process's owner, which is
// what the shells' reader does with the compositor's.
static std::vector<BYTE> TokenOwnerSid()
{
    std::vector<BYTE> sid;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return sid;
    DWORD bytes = 0;
    GetTokenInformation(token, TokenOwner, nullptr, 0, &bytes);
    std::vector<BYTE> info(bytes ? bytes : 1);
    if (bytes && GetTokenInformation(token, TokenOwner, info.data(), bytes, &bytes)) {
        const PSID owner = ((TOKEN_OWNER *)info.data())->Owner;
        sid.assign((const BYTE *)owner, (const BYTE *)owner + GetLengthSid(owner));
    }
    CloseHandle(token);
    return sid;
}
static unsigned ReadRecord(bc250_desktop_route *record)
{
    std::vector<BYTE> owner = TokenOwnerSid();
    return bc250_desktop_route_read(BC250_DESKTOP_ROUTE_NAME, owner.empty() ? nullptr : (PSID)owner.data(), record);
}
// What the shells' shared rule answers for a chain that the trailer admits (1920x1200 B8G8R8A8, the contract's
// pitch, DwmForceCpu 0), with the record as it is: the end-to-end question of the desktop-route record.
static unsigned RuleOverRecord()
{
    bc250_desktop_route record;
    const unsigned status = ReadRecord(&record);
    const bc250_scanout_caps caps = {BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION, sizeof(caps),
                                     BC250_SCANOUT_CAPS_DIRECT_FLIP, 1920, 1200};
    return bc250_scanout_primary_rule(&caps, 0, bc250_desktop_route_gpu(status, &record), 87, 1920, 1200,
                                      bc250_scanout_primary_pitch(1920, 4), 0);
}
// The record this process wrote: status OK, the given route, this pid, the hosted HRESULT and the decision count.
static void CheckRecord(unsigned route, HRESULT hostedHr, unsigned decisions)
{
    bc250_desktop_route r;
    const unsigned status = ReadRecord(&r);
    CHECK(status == BC250_DESKTOP_ROUTE_READ_OK && r.route == route && r.pid == GetCurrentProcessId() &&
          r.hosted_hr == (unsigned)hostedHr && r.decisions == decisions,
          "record: status %u (%s) route %u pid %u hosted_hr %08x decisions %u, expected route %u hr %08lx decisions %u",
          status, bc250_desktop_route_text(status, r.route), r.route, r.pid, r.hosted_hr, r.decisions, route,
          (unsigned long)hostedHr, decisions);
    // The shells' own reader asks for the compositor's account, which this process is not: the record is refused.
    bc250_desktop_route s;
    CHECK(bc250_desktop_route_read_session(&s) == BC250_DESKTOP_ROUTE_READ_OWNER && !s.route && !s.magic,
          "the session reader took a record from an account other than the compositor's");
}

// Common router key: fake CPU UMD, hosted UMD from the router's own directory (no HostedUmdPath).
// Explicitly pins DwmUseDxvk=0 so legacy hosted-zink scenarios isolate the hosted path; DWM-on-DXVK
// default-absent scenarios omit DwmUseDxvk directly.
static void RouterBase(bool clientIsSelf)
{
    SetSz(RouterKey, CpuUmdPathName, Layout + L"\\cpu\\bc250d3d.dll");
    SetDw(RouterKey, L"DwmForceCpu", 0);
    SetDw(RouterKey, L"RequireKmdSwitches", 1);
    SetDw(RouterKey, L"DwmUseDxvk", 0);
    if (clientIsSelf) SetMulti(RouterKey, L"HostedClients", {L"unrelated.exe", ExeBase()});
}

// A logon image under gpu-default with the desktop route open. confirmed: the kernel driver confirmed this start
// (UnconfirmedStarts 0, GuardBoot\Confirmed 1) and recorded two adapter restarts (HangRecovery\AdapterRestarts 2).
// The provisional record (router-provisional.h): a REG_SZ of it, empty when absent or of another kind.
static const wchar_t ProvisionalKey[] = L"SOFTWARE\\amdgpu-wddm\\ProtectedStart";
static std::wstring ProvisionalSz(const wchar_t *name)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(Root, ProvisionalKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return L"";
    wchar_t text[1024] = {};
    DWORD type = 0, bytes = sizeof(text) - sizeof(wchar_t);
    const LSTATUS s = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)text, &bytes);
    RegCloseKey(k);
    return s == ERROR_SUCCESS && type == REG_SZ ? std::wstring(text) : std::wstring();
}
// A provisional start: the first start of a boot after a confirmed one (UnconfirmedStarts 1, no boot mark).
static void ProvisionalStart(DWORD unconfirmed = 1)
{
    SetDw(KmdKey, L"UnconfirmedStarts", unconfirmed);
    SetDw(KmdKey, L"HangRecovery.AdapterRestarts", 2);
}
static std::wstring AppGpuPath() { return Layout + L"\\app\\amdgpu_wddm_d3d11.dll"; }
// A REG_DWORD of the provisional record, -1 when absent or of another kind.
static long ProvisionalDword(const wchar_t *name)
{
    DWORD v = 0, bytes = sizeof(v), type = 0;
    HKEY k = nullptr;
    if (RegOpenKeyExW(Root, ProvisionalKey, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return -1;
    const LSTATUS s = RegQueryValueExW(k, name, nullptr, &type, (BYTE *)&v, &bytes);
    RegCloseKey(k);
    return s == ERROR_SUCCESS && type == REG_DWORD ? (long)v : -1;
}
// The next boot in the same process: the volatile marks of a boot go (the fixture keeps the latch key on disk).
static void NewBoot()
{
    DeleteValue(LatchKey, L"Provisional");
    DeleteValue(LatchKey, L"BootCounted");
    DeleteValue(KmdKey, L"GuardBoot.Confirmed");
}
// Off of the application GPU UMD with its count, its time and the boot count now.
static void OffRecord(DWORD count, DWORD at, DWORD boots)
{
    SetSz(ProvisionalKey, L"Off", AppGpuPath());
    SetDw(ProvisionalKey, L"OffCount", count);
    SetDw(ProvisionalKey, L"OffAt", at);
    SetDw(ProvisionalKey, L"Boots", boots);
}

static void ProtectedBase(bool confirmed)
{
    RouterBase(false); Switches(true, true);
    AppBase(L"gpu-default");
    if (!confirmed) return;
    SetDw(KmdKey, L"UnconfirmedStarts", 0);
    SetDw(KmdKey, L"GuardBoot.Confirmed", 1);
    SetDw(KmdKey, L"HangRecovery.AdapterRestarts", 2);
}

// ---------------------------------------------------------------- image identity (router-identity.h)

// ClassifyComponent on real files: the spellings GetModuleFileNameW may return for one file must classify alike.
// Fixtures live in <layout>\identity (junctions made with mklink /J, which needs no privilege).
static void IdentityTests()
{
    using namespace bc250router;
    wchar_t windows[MAX_PATH];
    const UINT wn = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (!wn || wn >= MAX_PATH) { CHECK(false, "GetSystemWindowsDirectoryW failed"); return; }
    const std::wstring win = windows;
    const std::wstring cmdExe = win + L"\\System32\\cmd.exe";
    const std::wstring base = Layout + L"\\identity";
    CreateDirectoryW(base.c_str(), nullptr);

    struct Case { std::wstring image, windows_dir; Component want; const char *what; };
    std::vector<Case> cases = {
        {cmdExe, win, Component::Yes, "plain System32 image"},
        {L"\\\\?\\" + cmdExe, win, Component::Yes, "extended-prefix image"},
        {cmdExe, L"\\\\?\\" + win, Component::Yes, "extended-prefix Windows directory"},
        {cmdExe, win + L"\\", Component::Yes, "Windows directory with a trailing separator"},
        {cmdExe, L"", Component::Unknown, "Windows directory query failed (empty)"},
        {base + L"\\missing.exe", win, Component::Unknown, "image that cannot be opened"},
        {cmdExe, base + L"\\no-such-windows", Component::Unknown, "Windows directory that cannot be opened"},
    };

    // 8.3 alias of a long name below the Windows directory, when the volume has short names.
    const std::wstring longImage = win + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    wchar_t shortImage[MAX_PATH];
    const DWORD sn = GetShortPathNameW(longImage.c_str(), shortImage, MAX_PATH);
    if (sn && sn < MAX_PATH && _wcsicmp(shortImage, longImage.c_str()))
        cases.push_back({shortImage, win, Component::Yes, "8.3 alias image"});
    else
        printf("  note: no 8.3 alias for %ls (short names off on this volume); alias case skipped\n", longImage.c_str());

    // A junction outside the Windows directory that points into it.
    const std::wstring junction = base + L"\\winlink";
    RemoveDirectoryW(junction.c_str());
    const std::wstring mk = L"cmd /c mklink /J \"" + junction + L"\" \"" + win + L"\" >nul";
    if (_wsystem(mk.c_str()) == 0)
        cases.push_back({junction + L"\\System32\\cmd.exe", win, Component::Yes, "junction into the Windows directory"});
    else
        CHECK(false, "mklink /J %ls failed", junction.c_str());

    // Separator boundary on real directories: <base>\Windows is the "Windows directory" here.
    const wchar_t *dirs[] = {L"\\Windows", L"\\Windows2", L"\\Windows.old"};
    for (const wchar_t *d : dirs) {
        const std::wstring dir = base + d;
        CreateDirectoryW(dir.c_str(), nullptr);
        HANDLE f = CreateFileW((dir + L"\\game.exe").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    cases.push_back({base + L"\\Windows\\game.exe", base + L"\\Windows", Component::Yes, "fixture Windows directory"});
    // 8.3 alias inside the fixture (the layout's volume may have short names where the system volume has not).
    const std::wstring longDir = base + L"\\Windows\\Long Directory Name";
    CreateDirectoryW(longDir.c_str(), nullptr);
    HANDLE lf = CreateFileW((longDir + L"\\game.exe").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (lf != INVALID_HANDLE_VALUE) CloseHandle(lf);
    wchar_t shortFixture[MAX_PATH];
    const DWORD fn = GetShortPathNameW((longDir + L"\\game.exe").c_str(), shortFixture, MAX_PATH);
    if (fn && fn < MAX_PATH && !wcsstr(shortFixture, L"Long Directory Name"))
        cases.push_back({shortFixture, base + L"\\Windows", Component::Yes, "8.3 alias in the fixture"});
    else
        printf("  note: no 8.3 alias on the layout volume either; fixture alias case skipped\n");
    cases.push_back({base + L"\\Windows2\\game.exe", base + L"\\Windows", Component::No, "Windows2 sibling"});
    cases.push_back({base + L"\\Windows.old\\game.exe", base + L"\\Windows", Component::No, "Windows.old sibling"});
    wchar_t self[MAX_PATH];
    const DWORD selfn = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (selfn && selfn < MAX_PATH)
        cases.push_back({self, win, Component::No, "this test's image (outside the Windows directory)"});

    for (const Case &c : cases) {
        const Component got = ClassifyComponent(c.image.c_str(), c.windows_dir.empty() ? nullptr : c.windows_dir.c_str());
        CHECK(got == c.want, "%s: ClassifyComponent(%ls, %ls) = %d, want %d", c.what, c.image.c_str(),
              c.windows_dir.c_str(), (int)got, (int)c.want);
    }
    CHECK(ClassifyComponent(nullptr, win.c_str()) == Component::Unknown, "null image is not Unknown");
    CHECK(ClassifyComponent(cmdExe.c_str(), nullptr) == Component::Unknown, "null Windows directory is not Unknown");
    // Removes the junction only, never its target. A failure would leave a link into the Windows directory behind.
    // Already absent counts only for the two not-found errors; any other state (query denied) fails.
    if (!RemoveDirectoryW(junction.c_str())) {
        const DWORD removeError = GetLastError();
        const DWORD attributes = GetFileAttributesW(junction.c_str());
        const DWORD queryError = attributes == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
        const bool absent = attributes == INVALID_FILE_ATTRIBUTES &&
                            (queryError == ERROR_FILE_NOT_FOUND || queryError == ERROR_PATH_NOT_FOUND);
        CHECK(absent, "junction %ls not removed: RemoveDirectoryW error %lu, then attributes 0x%lx error %lu",
              junction.c_str(), removeError, attributes, queryError);
    }
}

// ---------------------------------------------------------------- the M15.14 front (pure)

// The two table fills, driven with a hosted table of distinct recognizable values. A slot of the front's
// published table is a FIELD COPY exactly when it holds one of those values, and the front's OWN body
// otherwise, so the gate can say which entries the front forwards without calling a single one of them.
static const UINT_PTR HostedDeviceSlotBase = 0x00D10000;
static const UINT_PTR HostedDxgiSlotBase = 0x00D20000;

// The four table shapes this gate counts over. They are compile-time facts of the WDK headers, so they are
// asserted at compile time and not at run time: a WDK bump that changes one of them must fail the build, not
// one scenario. front-adapter.h asserts the same for the three tables the front itself publishes.
static_assert(sizeof(D3D10DDI_DEVICEFUNCS) == 101 * sizeof(void *), "D3D10DDI_DEVICEFUNCS is not 101 entries");
static_assert(sizeof(D3D11_1DDI_DEVICEFUNCS) == 155 * sizeof(void *), "D3D11_1DDI_DEVICEFUNCS is not 155 entries");
static_assert(sizeof(DXGI_DDI_BASE_FUNCTIONS) == 7 * sizeof(void *), "DXGI_DDI_BASE_FUNCTIONS is not 7 entries");
static_assert(sizeof(DXGI1_2_DDI_BASE_FUNCTIONS) == 15 * sizeof(void *), "DXGI1_2_DDI_BASE_FUNCTIONS is not 15 entries");

static void FrontTableTests()
{
    using namespace bc250front;
    D3D10DDI_DEVICEFUNCS hosted;
    void **hostedSlots = (void **)&hosted;
    const unsigned hostedCount = (unsigned)(sizeof(hosted) / sizeof(void *));
    for (unsigned i = 0; i < hostedCount; ++i) hostedSlots[i] = (void *)(HostedDeviceSlotBase + i);

    // Completeness assert 1: every one of the device entries the front publishes is non-null. A null slot is
    // a call into address zero inside dwm.exe, and the whole front stands or falls on this.
    D3D11_1DDI_DEVICEFUNCS front;
    memset(&front, 0, sizeof(front));
    FillDeviceFuncs(&front, hosted);
    void **frontSlots = (void **)&front;
    const unsigned frontCount = (unsigned)(sizeof(front) / sizeof(void *));
    printf("  D3D11_1DDI_DEVICEFUNCS: %u entries here, %u in the WDK declaration (the two D3D10PSGP members "
           "are reserved for system use and are not declared)\n",
           (unsigned)kDeviceEntries, (unsigned)kDeviceEntriesWithPsgp);
    unsigned nulls = 0, copies = 0, own = 0;
    for (unsigned i = 0; i < frontCount; ++i) {
        const UINT_PTR v = (UINT_PTR)frontSlots[i];
        if (!v) { ++nulls; printf("  device entry %u is null\n", i); }
        else if (v >= HostedDeviceSlotBase && v < HostedDeviceSlotBase + hostedCount) ++copies;
        else ++own;
    }
    CHECK(nulls == 0, "%u of the %u D3D11_1 device entries are null", nulls, frontCount);
    printf("  front device table: %u entries, %u field copies, %u own bodies\n", frontCount, copies, own);
    CHECK(copies + own == frontCount, "%u + %u != %u", copies, own, frontCount);
    // The exact split, so that a change to the forwarding table shows up here and is reviewed entry by entry.
    // 75 of the published entries hold a hosted function itself. The other 80 are the front's own body: 32
    // thunks and hooks (an argument struct that grew, a semantic the front has to carry, or the resource map
    // and the device record), 43 entries a 3D pipeline level 10_0 device cannot reach, and 5 the front
    // answers itself. The two tables below name all 155 of them.
    CHECK(copies == 75 && own == 80, "the table splits %u field copies and %u own bodies, expected 75 and 80",
          copies, own);

    auto isCopy = [&](const void *p) {
        const UINT_PTR v = (UINT_PTR)p;
        return v >= HostedDeviceSlotBase && v < HostedDeviceSlotBase + hostedCount;
    };
    // EVERY field copy, by name, with the hosted slot it must hold. A count alone cannot see a mis-wire
    // inside a family that shares a typedef: `out->pfnVsSetSamplers = hosted.pfnGsSetSamplers` compiles and
    // passes a count, and the compiler is the only guard for a CROSS-typedef error. A wrong stage binding is
    // the likeliest hand-transcription error in a 155-member table and it would show up on the lab as wrong
    // textures on the desktop, not as a crash. With this table the 75 is a checked mapping, not a total.
    struct Pair { size_t front_at, hosted_at; const char *name; };
#define FRONT_COPY(member) \
    { offsetof(D3D11_1DDI_DEVICEFUNCS, member), offsetof(D3D10DDI_DEVICEFUNCS, member), #member }
#define FRONT_COPY_AS(member, hostedMember)                                                  \
    { offsetof(D3D11_1DDI_DEVICEFUNCS, member), offsetof(D3D10DDI_DEVICEFUNCS, hostedMember), \
      #member " = hosted." #hostedMember }
    static const Pair copyPairs[] = {
        FRONT_COPY(pfnPsSetShaderResources),
        FRONT_COPY(pfnPsSetShader),
        FRONT_COPY(pfnPsSetSamplers),
        FRONT_COPY(pfnVsSetShader),
        FRONT_COPY(pfnDrawIndexed),
        FRONT_COPY(pfnDraw),
        FRONT_COPY(pfnDynamicIABufferMapNoOverwrite),
        FRONT_COPY(pfnDynamicIABufferUnmap),
        FRONT_COPY(pfnDynamicConstantBufferMapDiscard),
        FRONT_COPY(pfnDynamicIABufferMapDiscard),
        FRONT_COPY(pfnDynamicConstantBufferUnmap),
        FRONT_COPY(pfnIaSetInputLayout),
        FRONT_COPY(pfnIaSetVertexBuffers),
        FRONT_COPY(pfnIaSetIndexBuffer),
        FRONT_COPY(pfnDrawIndexedInstanced),
        FRONT_COPY(pfnDrawInstanced),
        FRONT_COPY(pfnDynamicResourceMapDiscard),
        FRONT_COPY(pfnDynamicResourceUnmap),
        FRONT_COPY(pfnGsSetShader),
        FRONT_COPY(pfnIaSetTopology),
        FRONT_COPY(pfnStagingResourceMap),
        FRONT_COPY(pfnStagingResourceUnmap),
        FRONT_COPY(pfnVsSetShaderResources),
        FRONT_COPY(pfnVsSetSamplers),
        FRONT_COPY(pfnGsSetShaderResources),
        FRONT_COPY(pfnGsSetSamplers),
        FRONT_COPY(pfnShaderResourceViewReadAfterWriteHazard),
        FRONT_COPY(pfnResourceReadAfterWriteHazard),
        FRONT_COPY(pfnSetBlendState),
        FRONT_COPY(pfnSetDepthStencilState),
        FRONT_COPY(pfnSetRasterizerState),
        FRONT_COPY(pfnQueryEnd),
        FRONT_COPY(pfnQueryBegin),
        FRONT_COPY(pfnSoSetTargets),
        FRONT_COPY(pfnDrawAuto),
        FRONT_COPY(pfnSetViewports),
        FRONT_COPY(pfnSetScissorRects),
        FRONT_COPY(pfnClearRenderTargetView),
        FRONT_COPY(pfnClearDepthStencilView),
        FRONT_COPY(pfnSetPredication),
        FRONT_COPY(pfnQueryGetData),
        FRONT_COPY(pfnGenMips),
        FRONT_COPY(pfnResourceCopy),
        FRONT_COPY(pfnResourceResolveSubresource),
        FRONT_COPY(pfnResourceMap),
        FRONT_COPY(pfnResourceUnmap),
        FRONT_COPY(pfnResourceIsStagingBusy),
        FRONT_COPY(pfnCalcPrivateOpenedResourceSize),
        FRONT_COPY(pfnDestroyShaderResourceView),
        FRONT_COPY(pfnCalcPrivateRenderTargetViewSize),
        FRONT_COPY(pfnCreateRenderTargetView),
        FRONT_COPY(pfnDestroyRenderTargetView),
        FRONT_COPY(pfnDestroyDepthStencilView),
        FRONT_COPY(pfnCalcPrivateElementLayoutSize),
        FRONT_COPY(pfnCreateElementLayout),
        FRONT_COPY(pfnDestroyElementLayout),
        FRONT_COPY(pfnDestroyBlendState),
        FRONT_COPY(pfnCalcPrivateDepthStencilStateSize),
        FRONT_COPY(pfnCreateDepthStencilState),
        FRONT_COPY(pfnDestroyDepthStencilState),
        FRONT_COPY(pfnDestroyRasterizerState),
        FRONT_COPY(pfnDestroyShader),
        FRONT_COPY(pfnCalcPrivateSamplerSize),
        FRONT_COPY(pfnCreateSampler),
        FRONT_COPY(pfnDestroySampler),
        FRONT_COPY(pfnCalcPrivateQuerySize),
        FRONT_COPY(pfnCreateQuery),
        FRONT_COPY(pfnDestroyQuery),
        FRONT_COPY(pfnCheckFormatSupport),
        FRONT_COPY(pfnCheckMultisampleQualityLevels),
        FRONT_COPY(pfnCheckCounterInfo),
        FRONT_COPY(pfnCheckCounter),
        FRONT_COPY(pfnSetTextFilterSize),
        FRONT_COPY_AS(pfnResourceConvert, pfnResourceCopy),
        FRONT_COPY_AS(pfnDynamicConstantBufferMapNoOverwrite, pfnResourceMap),
    };
#undef FRONT_COPY
#undef FRONT_COPY_AS
    // The two deliberate cross-name forwards are in that table by name, so a reviewer reads them there:
    // pfnResourceConvert takes the hosted pfnResourceCopy (the 10.1 convert is a copy at this DDI) and
    // pfnDynamicConstantBufferMapNoOverwrite takes the generic hosted pfnResourceMap.
    static_assert(ARRAYSIZE(copyPairs) == 75, "the copy table must name all 75 field copies");
    std::vector<char> covered(frontCount, 0);
    for (const Pair &p : copyPairs) {
        const void *got = *(void **)((BYTE *)&front + p.front_at);
        const void *want = (const void *)(HostedDeviceSlotBase + p.hosted_at / sizeof(void *));
        CHECK(got == want, "%s is not the hosted entry it names (slot %Iu, got slot %Id)", p.name,
              p.hosted_at / sizeof(void *),
              (ptrdiff_t)((UINT_PTR)got - HostedDeviceSlotBase) / (ptrdiff_t)sizeof(void *));
        covered[p.front_at / sizeof(void *)] = 1;
    }
    // And no field copy outside that table: a new copy added to FillDeviceFuncs without a line here is a
    // forward nobody reviewed.
    for (unsigned i = 0; i < frontCount; ++i)
        CHECK(!isCopy(frontSlots[i]) || covered[i], "device entry %u is a field copy the gate does not name",
              i);

    // And every own body that is NOT a refusal, by name: the thunks, the four resource and device hooks and
    // the five answers the front gives itself. 37 names; the remaining 43 of the 80 own bodies are the
    // refusals, which is how the split below is checked rather than asserted.
    struct Own { size_t front_at; const char *name; };
#define FRONT_OWN(member) { offsetof(D3D11_1DDI_DEVICEFUNCS, member), #member }
    static const Own ownBodies[] = {
        FRONT_OWN(pfnDefaultConstantBufferUpdateSubresourceUP),
        FRONT_OWN(pfnVsSetConstantBuffers),
        FRONT_OWN(pfnPsSetConstantBuffers),
        FRONT_OWN(pfnGsSetConstantBuffers),
        FRONT_OWN(pfnSetRenderTargets),
        FRONT_OWN(pfnResourceCopyRegion),
        FRONT_OWN(pfnResourceUpdateSubresourceUP),
        FRONT_OWN(pfnFlush),
        FRONT_OWN(pfnRelocateDeviceFuncs),
        FRONT_OWN(pfnCalcPrivateResourceSize),
        FRONT_OWN(pfnCreateResource),
        FRONT_OWN(pfnOpenResource),
        FRONT_OWN(pfnDestroyResource),
        FRONT_OWN(pfnCalcPrivateShaderResourceViewSize),
        FRONT_OWN(pfnCreateShaderResourceView),
        FRONT_OWN(pfnCalcPrivateDepthStencilViewSize),
        FRONT_OWN(pfnCreateDepthStencilView),
        FRONT_OWN(pfnCalcPrivateBlendStateSize),
        FRONT_OWN(pfnCreateBlendState),
        FRONT_OWN(pfnCalcPrivateRasterizerStateSize),
        FRONT_OWN(pfnCreateRasterizerState),
        FRONT_OWN(pfnCalcPrivateShaderSize),
        FRONT_OWN(pfnCreateVertexShader),
        FRONT_OWN(pfnCreateGeometryShader),
        FRONT_OWN(pfnCreatePixelShader),
        FRONT_OWN(pfnCalcPrivateGeometryShaderWithStreamOutput),
        FRONT_OWN(pfnCreateGeometryShaderWithStreamOutput),
        FRONT_OWN(pfnDestroyDevice),
        FRONT_OWN(pfnResourceConvertRegion),
        FRONT_OWN(pfnCheckDeferredContextHandleSizes),
        FRONT_OWN(pfnPsSetShaderWithIfaces),
        FRONT_OWN(pfnVsSetShaderWithIfaces),
        FRONT_OWN(pfnGsSetShaderWithIfaces),
        FRONT_OWN(pfnDiscard),
        FRONT_OWN(pfnAssignDebugBinary),
        FRONT_OWN(pfnCheckDirectFlipSupport),
        FRONT_OWN(pfnClearView),
    };
#undef FRONT_OWN
    static_assert(ARRAYSIZE(ownBodies) == 37, "the own-body table must name all 37 non-refusal own bodies");
    // 75 + 37 + 43 = 155. The 43 refusals are the remainder, so this one line is what keeps the split in
    // front-device.cpp's header comment honest.
    static_assert(kDeviceEntries == ARRAYSIZE(copyPairs) + ARRAYSIZE(ownBodies) + 43,
                  "the three groups no longer add up to the published table");
    for (const Own &o : ownBodies) {
        const void *got = *(void **)((BYTE *)&front + o.front_at);
        CHECK(got != nullptr, "%s is null", o.name);
        CHECK(!isCopy(got), "%s is a field copy, but the front owes it a body of its own", o.name);
    }
    const unsigned refusals = frontCount - (unsigned)ARRAYSIZE(copyPairs) - (unsigned)ARRAYSIZE(ownBodies);
    printf("  front device table split: %u field copies, %u thunks hooks and own answers, %u refusals\n",
           (unsigned)ARRAYSIZE(copyPairs), (unsigned)ARRAYSIZE(ownBodies), refusals);

    // Completeness assert 2: the DXGI table. The hosted driver fills 7 of the 15 through the union member and
    // the front owes the rest; at build version 0 the last four are excluded by the operating system and
    // filled all the same, so that no slot is null whatever the assumption turns out to be.
    DXGI_DDI_BASE_FUNCTIONS hostedDxgi;
    void **hostedDxgiSlots = (void **)&hostedDxgi;
    const unsigned hostedDxgiCount = (unsigned)(sizeof(hostedDxgi) / sizeof(void *));
    for (unsigned i = 0; i < hostedDxgiCount; ++i) hostedDxgiSlots[i] = (void *)(HostedDxgiSlotBase + i);
    DXGI1_2_DDI_BASE_FUNCTIONS frontDxgi;
    memset(&frontDxgi, 0, sizeof(frontDxgi));
    FillDxgiFuncs(&frontDxgi, hostedDxgi);
    void **frontDxgiSlots = (void **)&frontDxgi;
    const unsigned frontDxgiCount = (unsigned)(sizeof(frontDxgi) / sizeof(void *));
    unsigned dxgiNulls = 0, dxgiCopies = 0, dxgiOwn = 0;
    for (unsigned i = 0; i < frontDxgiCount; ++i) {
        const UINT_PTR v = (UINT_PTR)frontDxgiSlots[i];
        if (!v) { ++dxgiNulls; printf("  DXGI entry %u is null\n", i); }
        else if (v >= HostedDxgiSlotBase && v < HostedDxgiSlotBase + hostedDxgiCount) {
            ++dxgiCopies;
            CHECK(i < hostedDxgiCount && v == HostedDxgiSlotBase + i, "DXGI entry %u copies the wrong slot", i);
        } else {
            ++dxgiOwn;
            CHECK(i >= hostedDxgiCount, "DXGI entry %u should be the hosted entry itself", i);
        }
    }
    CHECK(dxgiNulls == 0, "%u of the %u DXGI1_2 entries are null", dxgiNulls, frontDxgiCount);
    CHECK(dxgiCopies == 7 && dxgiOwn == 8, "DXGI: %u field copies and %u own bodies, expected 7 and 8",
          dxgiCopies, dxgiOwn);
    printf("  front DXGI table: %u entries, %u field copies, %u own bodies\n", frontDxgiCount, dxgiCopies, dxgiOwn);
    // Slot 7, pfnResolveSharedResource, arrived at DXGI1_1. Whether the hosted driver filled it depends on
    // IS_DXGI1_1_BASE_FUNCTIONS over the runtime's own `Version`, which the front does not control, so the
    // front keeps a non-null slot and installs its stub only in an empty one. The zeroed case above is the
    // stub; this is the other one.
    DXGI1_2_DDI_BASE_FUNCTIONS keptDxgi;
    memset(&keptDxgi, 0, sizeof(keptDxgi));
    void *const hostedResolve = (void *)(UINT_PTR)0x00D2BEEF;
    *((void **)&keptDxgi + 7) = hostedResolve;
    FillDxgiFuncs(&keptDxgi, hostedDxgi);
    CHECK((void *)keptDxgi.pfnResolveSharedResource == hostedResolve,
          "the front overwrote the hosted driver's own pfnResolveSharedResource");
    CHECK((void *)frontDxgi.pfnResolveSharedResource != hostedResolve &&
          frontDxgi.pfnResolveSharedResource != nullptr,
          "an empty pfnResolveSharedResource slot did not get the front's stub");
    unsigned keptNulls = 0;
    for (unsigned i = 0; i < frontDxgiCount; ++i) if (!*((void **)&keptDxgi + i)) ++keptNulls;
    CHECK(keptNulls == 0, "%u DXGI entries are null when slot 7 came from the hosted driver", keptNulls);
}

// ---------------------------------------------------------------- the WDDM 1.3 front (pure, BD-223)

static_assert(sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) == 164 * sizeof(void *), "D3DWDDM1_3DDI_DEVICEFUNCS is not 164 entries");
static_assert(sizeof(DXGI1_3_DDI_BASE_FUNCTIONS) == 18 * sizeof(void *), "DXGI1_3_DDI_BASE_FUNCTIONS is not 18 entries");

// The hosted pfnPresent that the WDDM 1.3 pfnPresent1 must reach. A real function, so that the translated
// argument is read back field by field. It answers a success code that is not S_OK, so a front that flattens
// the hosted result shows.
static DXGI_DDI_ARG_PRESENT LastPresent;
static unsigned PresentCalls;
static HRESULT APIENTRY RecordPresent(DXGI_DDI_ARG_PRESENT *args)
{
    ++PresentCalls;
    if (args) LastPresent = *args;
    return DXGI_STATUS_OCCLUDED;
}

static void FrontTableTests13()
{
    using namespace bc250front;
    D3D10DDI_DEVICEFUNCS hosted;
    void **hostedSlots = (void **)&hosted;
    const unsigned hostedCount = (unsigned)(sizeof(hosted) / sizeof(void *));
    for (unsigned i = 0; i < hostedCount; ++i) hostedSlots[i] = (void *)(HostedDeviceSlotBase + i);
    auto isCopy = [&](const void *p) {
        const UINT_PTR v = (UINT_PTR)p;
        return v >= HostedDeviceSlotBase && v < HostedDeviceSlotBase + hostedCount;
    };
    void *const guard = (void *)(UINT_PTR)0x6C6C6C6C;

    // The device table, filled into a buffer with a guard behind it: 164 entries are written and not one more.
    std::vector<void *> table(kDeviceEntries13 + 16, guard);
    for (unsigned i = 0; i < kDeviceEntries13; ++i) table[i] = nullptr;
    D3DWDDM1_3DDI_DEVICEFUNCS *front13 = (D3DWDDM1_3DDI_DEVICEFUNCS *)table.data();
    FillDeviceFuncs13(front13, hosted);
    unsigned past = 0;
    for (size_t i = kDeviceEntries13; i < table.size(); ++i) if (table[i] != guard) ++past;
    CHECK(past == 0, "%u slots past D3DWDDM1_3DDI_DEVICEFUNCS were written", past);
    // The head is the D3D11_1 fill, entry for entry, except the two members whose signature changed at WDDM 1.3.
    // So the review of the D3D11_1 table (FrontTableTests) carries over, and only the difference is checked here.
    D3D11_1DDI_DEVICEFUNCS front11;
    memset(&front11, 0, sizeof(front11));
    FillDeviceFuncs(&front11, hosted);
    void **slots11 = (void **)&front11;
    const size_t relocateAt = offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnRelocateDeviceFuncs) / sizeof(void *);
    const size_t msaaAt = offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnCheckMultisampleQualityLevels) / sizeof(void *);
    const size_t formatAt = offsetof(D3DWDDM1_3DDI_DEVICEFUNCS, pfnCheckFormatSupport) / sizeof(void *);
    unsigned nulls = 0, copies = 0, own = 0, differ = 0;
    for (unsigned i = 0; i < kDeviceEntries13; ++i) {
        const void *v = table[i];
        if (!v) { ++nulls; printf("  WDDM 1.3 device entry %u is null\n", i); }
        else if (isCopy(v)) ++copies;
        else ++own;
        if (i < kDeviceEntries && i != relocateAt && i != msaaAt && i != formatAt && v != slots11[i]) {
            ++differ;
            printf("  WDDM 1.3 device entry %u is not the D3D11_1 fill's entry\n", i);
        }
    }
    CHECK(nulls == 0, "%u of the %u WDDM 1.3 device entries are null", nulls, (unsigned)kDeviceEntries13);
    CHECK(differ == 0, "%u head entries of the WDDM 1.3 table differ from the D3D11_1 fill", differ);
    // 73 field copies: the 75 of D3D11_1 less pfnCheckMultisampleQualityLevels, whose Flags argument needs a
    // body, and pfnCheckFormatSupport, which adds the overlay format bit (BD-223 gate 2). 91 own bodies: the 80 of
    // D3D11_1, those two, and the nine appended entries.
    printf("  front WDDM 1.3 device table: %u entries, %u field copies, %u own bodies\n",
           (unsigned)kDeviceEntries13, copies, own);
    CHECK(copies == 73 && own == 91, "the WDDM 1.3 table splits %u field copies and %u own bodies, expected 73 and 91",
          copies, own);
    CHECK(front13->pfnCheckMultisampleQualityLevels && !isCopy((void *)front13->pfnCheckMultisampleQualityLevels),
          "pfnCheckMultisampleQualityLevels at WDDM 1.3 is the hosted entry, which takes no Flags argument");
    CHECK(front13->pfnCheckFormatSupport && !isCopy((void *)front13->pfnCheckFormatSupport) &&
              isCopy((void *)front11.pfnCheckFormatSupport),
          "pfnCheckFormatSupport: the WDDM 1.3 table must have the front's body and the D3D11_1 table the hosted entry");
    // The legacy Zink front is permanently MPO-inert (BD-223 / BD-198): FrontOverlayFormatSupport returns 0
    // for every format even when the KMD scan-out caps trailer sets MPO, DIRECT_FLIP, PLANE_FORMATS and
    // SOURCE_MODE_10BIT.
    {
        bc250_scanout_caps c = {};
        c.magic = BC250_SCANOUT_CAPS_MAGIC;
        c.version = BC250_SCANOUT_CAPS_VERSION;
        c.size = BC250_SCANOUT_CAPS_BYTES;
        c.post_width = 1920;
        c.post_height = 1200;
        c.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS | BC250_SCANOUT_CAPS_MPO |
                  BC250_SCANOUT_CAPS_MPO_PLANE1 | BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        CHECK(FrontOverlayFormatSupport(c, DXGI_FORMAT_B8G8R8A8_UNORM) == 0 &&
                  FrontOverlayFormatSupport(c, DXGI_FORMAT_R8G8B8A8_UNORM) == 0 &&
                  FrontOverlayFormatSupport(c, DXGI_FORMAT_R10G10B10A2_UNORM) == 0 &&
                  FrontOverlayFormatSupport(c, DXGI_FORMAT_R16G16B16A16_FLOAT) == 0 &&
                  FrontOverlayFormatSupport(c, DXGI_FORMAT_R32_FLOAT) == 0 &&
                  FrontOverlayFormatSupport(c, DXGI_FORMAT_UNKNOWN) == 0,
              "the legacy Zink front advertised MULTIPLANE_OVERLAY format support");
    }
    CHECK((void *)front13->pfnRelocateDeviceFuncs != (void *)front11.pfnRelocateDeviceFuncs,
          "pfnRelocateDeviceFuncs at WDDM 1.3 is the D3D11_1 body, which fills only the shorter table");
    struct Named { const void *p; const char *name; };
    const Named appended[] = {
        {(void *)front13->pfnUpdateTileMappings, "pfnUpdateTileMappings"},
        {(void *)front13->pfnCopyTileMappings, "pfnCopyTileMappings"},
        {(void *)front13->pfnCopyTiles, "pfnCopyTiles"},
        {(void *)front13->pfnUpdateTiles, "pfnUpdateTiles"},
        {(void *)front13->pfnTiledResourceBarrier, "pfnTiledResourceBarrier"},
        {(void *)front13->pfnGetMipPacking, "pfnGetMipPacking"},
        {(void *)front13->pfnResizeTilePool, "pfnResizeTilePool"},
        {(void *)front13->pfnSetMarker, "pfnSetMarker"},
        {(void *)front13->pfnSetMarkerMode, "pfnSetMarkerMode"},
    };
    static_assert(ARRAYSIZE(appended) == kDeviceEntries13 - kDeviceEntries, "the nine WDDM 1.3 entries by name");
    for (const Named &a : appended) CHECK(a.p && !isCopy(a.p), "%s is null or a field copy", a.name);

    // The DXGI table: 18 entries, the hosted driver's 7 and 11 of the front's own, in a guarded buffer.
    DXGI_DDI_BASE_FUNCTIONS hostedDxgi;
    void **hostedDxgiSlots = (void **)&hostedDxgi;
    const unsigned hostedDxgiCount = (unsigned)(sizeof(hostedDxgi) / sizeof(void *));
    for (unsigned i = 0; i < hostedDxgiCount; ++i) hostedDxgiSlots[i] = (void *)(HostedDxgiSlotBase + i);
    std::vector<void *> dxgiTable(kDxgiEntries13 + 8, guard);
    for (unsigned i = 0; i < kDxgiEntries13; ++i) dxgiTable[i] = nullptr;
    FillDxgiFuncs13((DXGI1_3_DDI_BASE_FUNCTIONS *)dxgiTable.data(), hostedDxgi);
    unsigned pastDxgi = 0;
    for (size_t i = kDxgiEntries13; i < dxgiTable.size(); ++i) if (dxgiTable[i] != guard) ++pastDxgi;
    CHECK(pastDxgi == 0, "%u slots past DXGI1_3_DDI_BASE_FUNCTIONS were written", pastDxgi);
    unsigned dxgiNulls = 0, dxgiCopies = 0, dxgiOwn = 0;
    for (unsigned i = 0; i < kDxgiEntries13; ++i) {
        const UINT_PTR v = (UINT_PTR)dxgiTable[i];
        if (!v) { ++dxgiNulls; printf("  WDDM 1.3 DXGI entry %u is null\n", i); }
        else if (v >= HostedDxgiSlotBase && v < HostedDxgiSlotBase + hostedDxgiCount) {
            ++dxgiCopies;
            CHECK(i < hostedDxgiCount && v == HostedDxgiSlotBase + i, "WDDM 1.3 DXGI entry %u copies the wrong slot", i);
        } else {
            ++dxgiOwn;
            CHECK(i >= hostedDxgiCount, "WDDM 1.3 DXGI entry %u should be the hosted entry itself", i);
        }
    }
    CHECK(dxgiNulls == 0, "%u of the %u WDDM 1.3 DXGI entries are null", dxgiNulls, (unsigned)kDxgiEntries13);
    CHECK(dxgiCopies == 7 && dxgiOwn == 11, "WDDM 1.3 DXGI: %u field copies and %u own bodies, expected 7 and 11",
          dxgiCopies, dxgiOwn);
    printf("  front WDDM 1.3 DXGI table: %u entries, %u field copies, %u own bodies\n", (unsigned)kDxgiEntries13,
           dxgiCopies, dxgiOwn);
    // The slots both interfaces share hold the same body. The two that changed meaning do not: slot 12 is the
    // group caps where DXGI1_2 had the filter range, and slot 13 is reserved where DXGI1_2 had the plane check.
    DXGI1_2_DDI_BASE_FUNCTIONS dxgi12;
    memset(&dxgi12, 0, sizeof(dxgi12));
    FillDxgiFuncs(&dxgi12, hostedDxgi);
    const DXGI1_3_DDI_BASE_FUNCTIONS &d13 = *(const DXGI1_3_DDI_BASE_FUNCTIONS *)dxgiTable.data();
    void **slots12 = (void **)&dxgi12;
    for (unsigned i : {7u, 8u, 9u, 10u, 11u, 14u})
        CHECK(dxgiTable[i] == slots12[i], "WDDM 1.3 DXGI entry %u is not the DXGI1_2 body of the same slot", i);
    CHECK((void *)d13.pfnGetMultiplaneOverlayGroupCaps != (void *)dxgi12.pfnGetMultiplaneOverlayFilterRange,
          "slot 12 at WDDM 1.3 is the DXGI1_2 filter-range body");
    CHECK((void *)d13.pfnReserved1 != (void *)dxgi12.pfnCheckMultiplaneOverlaySupport,
          "slot 13 at WDDM 1.3 is the DXGI1_2 plane-check body");
    // Slot 7 keeps a hosted pfnResolveSharedResource here as well.
    std::vector<void *> keptDxgi(kDxgiEntries13, nullptr);
    void *const hostedResolve = (void *)(UINT_PTR)0x00D2BEEF;
    keptDxgi[7] = hostedResolve;
    FillDxgiFuncs13((DXGI1_3_DDI_BASE_FUNCTIONS *)keptDxgi.data(), hostedDxgi);
    CHECK(keptDxgi[7] == hostedResolve, "the WDDM 1.3 fill overwrote the hosted driver's own pfnResolveSharedResource");
    unsigned keptNulls = 0;
    for (void *v : keptDxgi) if (!v) ++keptNulls;
    CHECK(keptNulls == 0, "%u WDDM 1.3 DXGI entries are null when slot 7 came from the hosted driver", keptNulls);

    // pfnPresent1 over a hosted pfnPresent that records.
    DXGI_DDI_BASE_FUNCTIONS liveHosted = hostedDxgi;
    liveHosted.pfnPresent = RecordPresent;
    DXGI1_3_DDI_BASE_FUNCTIONS live;
    memset(&live, 0, sizeof(live));
    FillDxgiFuncs13(&live, liveHosted);
    PresentCalls = 0;
    CHECK(live.pfnPresent1(nullptr) == E_INVALIDARG, "a null pfnPresent1 argument was not refused");
    DXGI_DDI_ARG_PRESENTSURFACE surfaces[3] = {{0x5101, 0}, {0x5102, 1}, {0x5103, 4}};
    const RECT dirty[2] = {{0, 0, 16, 16}, {32, 32, 64, 48}};
    DXGI_DDI_ARG_PRESENT1 p1;
    memset(&p1, 0, sizeof(p1));
    p1.hDevice = 0x7A10;
    p1.phSurfacesToPresent = surfaces;
    p1.SurfacesToPresent = 0;
    CHECK(live.pfnPresent1(&p1) == E_INVALIDARG, "a present of no surface was not refused");
    p1.SurfacesToPresent = 1;
    p1.phSurfacesToPresent = nullptr;
    CHECK(live.pfnPresent1(&p1) == E_INVALIDARG, "a present with no surface list was not refused");
    CHECK(PresentCalls == 0, "a refused pfnPresent1 reached the hosted pfnPresent %u times", PresentCalls);
    // One surface: every field the D3D10.0 present has is carried, and the dirty rectangles are not a reason
    // to fail.
    p1.phSurfacesToPresent = &surfaces[1];
    p1.hDstResource = 0x5200;
    p1.DstSubResourceIndex = 3;
    p1.pDXGIContext = (void *)(UINT_PTR)0x5300;
    p1.Flags.Flip = 1;
    p1.FlipInterval = DXGI_DDI_FLIP_INTERVAL_ONE;
    p1.pDirtyRects = dirty;
    p1.DirtyRects = 2;
    memset(&LastPresent, 0, sizeof(LastPresent));
    CHECK(live.pfnPresent1(&p1) == DXGI_STATUS_OCCLUDED, "pfnPresent1 did not return the hosted result");
    CHECK(PresentCalls == 1, "pfnPresent1 called the hosted pfnPresent %u times", PresentCalls);
    CHECK(LastPresent.hDevice == 0x7A10 && LastPresent.hSurfaceToPresent == 0x5102 &&
              LastPresent.SrcSubResourceIndex == 1 && LastPresent.hDstResource == 0x5200 &&
              LastPresent.DstSubResourceIndex == 3 && LastPresent.pDXGIContext == (void *)(UINT_PTR)0x5300 &&
              LastPresent.Flags.Value == p1.Flags.Value && LastPresent.FlipInterval == DXGI_DDI_FLIP_INTERVAL_ONE,
          "pfnPresent1 did not carry its fields: device %Ix surface %Ix sub %u dst %Ix dst_sub %u flags %08x",
          (UINT_PTR)LastPresent.hDevice, (UINT_PTR)LastPresent.hSurfaceToPresent, LastPresent.SrcSubResourceIndex,
          (UINT_PTR)LastPresent.hDstResource, LastPresent.DstSubResourceIndex, LastPresent.Flags.Value);
    // Three surfaces: the last one is the one presented (dxgiddi.h, DXGI_DDI_ARG_PRESENT1).
    p1.phSurfacesToPresent = surfaces;
    p1.SurfacesToPresent = 3;
    p1.hDstResource = 0;
    CHECK(live.pfnPresent1(&p1) == DXGI_STATUS_OCCLUDED, "a three-surface pfnPresent1 failed");
    CHECK(PresentCalls == 2 && LastPresent.hSurfaceToPresent == 0x5103 && LastPresent.SrcSubResourceIndex == 4 &&
              LastPresent.hDstResource == 0,
          "a three-surface pfnPresent1 presented surface %Ix sub %u, expected the last one",
          (UINT_PTR)LastPresent.hSurfaceToPresent, LastPresent.SrcSubResourceIndex);
    // The present-duration question: both outputs zero, which means no seamless refresh-rate change.
    CHECK(live.pfnCheckPresentDurationSupport(nullptr) == E_INVALIDARG, "a null duration argument was not refused");
    DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT duration;
    memset(&duration, 0, sizeof(duration));
    duration.DesiredPresentDuration = 166666;
    duration.ClosestSmallerDuration = 0xFFFF;
    duration.ClosestLargerDuration = 0xFFFF;
    CHECK(live.pfnCheckPresentDurationSupport(&duration) == S_OK && !duration.ClosestSmallerDuration &&
              !duration.ClosestLargerDuration,
          "pfnCheckPresentDurationSupport answered %u and %u, expected 0 and 0", duration.ClosestSmallerDuration,
          duration.ClosestLargerDuration);
    // BD-198 + BD-223: the overlay caps entries never return DXGI_ERROR_UNSUPPORTED (d3d11.dll treats any
    // non-S_OK return as DriverInternalError). They report MaxPlanes=1 / NumCapabilityGroups=0 or zeroed
    // group caps with S_OK, CheckMultiplaneOverlaySupport sets Supported=FALSE with S_OK, and FilterRange
    // answers S_OK. A null argument is still refused with E_INVALIDARG.
    CHECK(live.pfnGetMultiplaneOverlayCaps(nullptr) == E_INVALIDARG, "a null pfnGetMultiplaneOverlayCaps argument");
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS mpoCaps;
    memset(&mpoCaps, 0xA5, sizeof(mpoCaps));
    mpoCaps.hDevice = 0x7A10;
    CHECK(live.pfnGetMultiplaneOverlayCaps(&mpoCaps) == S_OK && mpoCaps.MultiplaneOverlayCaps.MaxPlanes == 1 &&
              mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups == 0,
          "pfnGetMultiplaneOverlayCaps over an unknown device: planes=%u groups=%u",
          mpoCaps.MultiplaneOverlayCaps.MaxPlanes, mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups);
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS groupCaps;
    memset(&groupCaps, 0xA5, sizeof(groupCaps));
    groupCaps.hDevice = 0x7A10;
    groupCaps.GroupIndex = 0;
    CHECK(live.pfnGetMultiplaneOverlayGroupCaps(nullptr) == E_INVALIDARG &&
              live.pfnGetMultiplaneOverlayGroupCaps(&groupCaps) == S_OK &&
              groupCaps.MultiplaneOverlayGroupCaps.NumPlanes == 0 &&
              groupCaps.MultiplaneOverlayGroupCaps.OverlayCaps == 0 &&
              groupCaps.MultiplaneOverlayGroupCaps.StereoCaps == 0 &&
              groupCaps.MultiplaneOverlayGroupCaps.MaxStretchFactor == 0.0f &&
              groupCaps.MultiplaneOverlayGroupCaps.MaxShrinkFactor == 0.0f,
          "pfnGetMultiplaneOverlayGroupCaps over an unknown device");
    DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT mpoCheck;
    memset(&mpoCheck, 0, sizeof(mpoCheck));
    mpoCheck.hDevice = 0x7A10;
    mpoCheck.Supported = TRUE;
    CHECK(dxgi12.pfnCheckMultiplaneOverlaySupport(nullptr) == E_INVALIDARG &&
              dxgi12.pfnCheckMultiplaneOverlaySupport(&mpoCheck) == S_OK && mpoCheck.Supported == FALSE,
          "pfnCheckMultiplaneOverlaySupport did not answer S_OK with Supported=FALSE");
    CHECK(dxgi12.pfnGetMultiplaneOverlayFilterRange(nullptr) == S_OK,
          "pfnGetMultiplaneOverlayFilterRange did not answer S_OK");
    CHECK(live.pfnReserved1(nullptr) == DXGI_ERROR_UNSUPPORTED, "pfnReserved1");
    DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY mpoPresent;
    memset(&mpoPresent, 0, sizeof(mpoPresent));
    mpoPresent.hDevice = 0x7A10;
    CHECK(live.pfnPresentMultiplaneOverlay(nullptr) == E_INVALIDARG &&
              live.pfnPresentMultiplaneOverlay(&mpoPresent) == E_INVALIDARG,
          "pfnPresentMultiplaneOverlay over an unknown device was not refused");
    CHECK(live.pfnReserved2(nullptr) == DXGI_ERROR_UNSUPPORTED, "pfnReserved2");
    CHECK(PresentCalls == 2, "an overlay entry reached the hosted pfnPresent");

    // The interface level of an adapter. On and Off are the registry's word. Follow stays on D3D11_1 even
    // when the kernel driver sets BC250_SCANOUT_CAPS_MPO: DXVK WDDM 2.9 is the sole MPO3 compositor, and
    // the legacy Zink fallback is permanently MPO-inert.
    bc250_scanout_caps none;
    memset(&none, 0, sizeof(none));
    bc250_scanout_caps all = none;
    all.magic = BC250_SCANOUT_CAPS_MAGIC;
    all.version = BC250_SCANOUT_CAPS_VERSION;
    all.flags = 0xFFFFFFFFu;
    CHECK(FrontLevelFor(FrontWddm13::On, none) == FrontLevel::Wddm1_3, "On did not give WDDM 1.3");
    CHECK(FrontLevelFor(FrontWddm13::Off, all) == FrontLevel::D3D11_1, "Off did not give D3D11_1");
    CHECK(FrontLevelFor(FrontWddm13::Follow, none) == FrontLevel::D3D11_1,
          "Follow gave WDDM 1.3 over an empty caps trailer");
    bc250_scanout_caps flipOnly = all, mpoOnly = all, mpo = all;
    flipOnly.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS |
                     BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
    mpoOnly.flags = BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1;
    mpo.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO;
    CHECK(!FrontOverlayAdmitted(none) && !FrontOverlayAdmitted(flipOnly) && !FrontOverlayAdmitted(mpoOnly) &&
              !FrontOverlayAdmitted(mpo) && !FrontOverlayAdmitted(all),
          "FrontOverlayAdmitted must stay false on the legacy Zink front");
    CHECK(FrontLevelFor(FrontWddm13::Follow, flipOnly) == FrontLevel::D3D11_1,
          "Follow gave WDDM 1.3 to a start without the MPO bit");
    CHECK(FrontLevelFor(FrontWddm13::Follow, mpoOnly) == FrontLevel::D3D11_1,
          "Follow gave WDDM 1.3 to an MPO bit without DIRECT_FLIP");
    CHECK(FrontLevelFor(FrontWddm13::Follow, mpo) == FrontLevel::D3D11_1,
          "Follow promoted legacy Zink to WDDM 1.3 under KMD MPO3");
    CHECK(FrontLevelFor(FrontWddm13::Follow, all) == FrontLevel::D3D11_1,
          "Follow promoted legacy Zink to WDDM 1.3 with all flags set");
    CHECK(FrontLevelFor(FrontWddm13::Off, mpo) == FrontLevel::D3D11_1, "Off did not win over the MPO bit");
}

// ---------------------------------------------------------------- the DirectFlip rule (pure)

// A record the two scannable derivations accept, built the way the contract says each side earns it.
static BC250_SURFACE_RESOURCE_PRIVATE FlipRecord(bool shared, unsigned long access)
{
    BC250_SURFACE_RESOURCE_PRIVATE r;
    memset(&r, 0, sizeof(r));
    r.Magic = BC250_SURFACE_RESOURCE_MAGIC;
    r.Version = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
    r.Shared = shared ? 1ul : 0ul;
    r.Access = access;
    return r;
}

static void FrontRuleTests()
{
    using namespace bc250front;
    bc250_scanout_caps caps;
    memset(&caps, 0, sizeof(caps));
    caps.magic = BC250_SCANOUT_CAPS_MAGIC;
    caps.version = BC250_SCANOUT_CAPS_VERSION;
    caps.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
    caps.post_width = 1920;
    caps.post_height = 1080;

    // The one pair that passes every clause: the application's buffer opened into the compositor's device
    // with its own SCANOUT bit, and the compositor's own front buffer, same geometry, same pitch, the POST
    // mode's geometry, one video present source, a scan-out storage row.
    Resource client;
    memset(&client, 0, sizeof(client));
    client.recorded = true;
    client.opened = true;
    client.primary = true;
    client.shared = true;
    client.vidpn_source = BC250_SCANOUT_VIDPN_SOURCE;
    client.width = 1920;
    client.height = 1080;
    client.pitch = 1920 * 4;
    client.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    client.record = FlipRecord(true, BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT);
    Resource compositor = client;
    compositor.opened = false;
    compositor.shared = false;
    compositor.record = FlipRecord(false, BC250_SURFACE_RESOURCE_PRIMARY);
    CHECK(FlipReason(caps, &client, &compositor, 0u) == FlipRefusal::none, "the admissible pair is refused: %s",
          FlipRefusalText(FlipReason(caps, &client, &compositor, 0u)));
    CHECK(FlipSupported(caps, &client, &compositor, 0u), "FlipSupported disagrees with FlipReason");

    // One refusal per clause, in the order the rule applies them. Each case changes exactly one thing.
    // `flags` is the CheckDirectFlipFlags of the question; 0 is the ordinary VSync one.
    auto run = [&](const bc250_scanout_caps &c, const Resource *a, const Resource *b, FlipRefusal want,
                   const char *what, unsigned flags = 0u) {
        const FlipRefusal got = FlipReason(c, a, b, flags);
        CHECK(got == want, "%s: rule says %s, expected %s", what, FlipRefusalText(got), FlipRefusalText(want));
    };
    run(caps, nullptr, &compositor, FlipRefusal::handle, "a null client handle");
    run(caps, &client, nullptr, FlipRefusal::handle, "a null compositor handle");
    run(caps, &client, &client, FlipRefusal::handle, "one surface given twice");
    {
        bc250_scanout_caps c = caps;
        c.magic = 0;
        run(c, &client, &compositor, FlipRefusal::gated, "no caps trailer");
        c = caps;
        c.version = BC250_SCANOUT_CAPS_VERSION + 1;
        run(c, &client, &compositor, FlipRefusal::gated, "a caps trailer of another version");
        c = caps;
        c.flags = 0;
        run(c, &client, &compositor, FlipRefusal::gated, "the kernel driver published no DirectFlip");
        c = caps;
        c.post_width = 1280;
        run(c, &client, &compositor, FlipRefusal::source_geometry, "a source mode of another width");
        c = caps;
        c.post_height = 720;
        run(c, &client, &compositor, FlipRefusal::source_geometry, "a source mode of another height");
        // No mode is built into the rule: the same pair at 1280x720 passes against a trailer that says
        // 1280x720, and the 1920x1200 POST mode of this lab is only one value of the trailer.
        Resource lowRes = client, lowResCompositor = compositor;
        lowRes.width = lowResCompositor.width = 1280;
        lowRes.height = lowResCompositor.height = 720;
        lowRes.pitch = lowResCompositor.pitch = HostedSurfacePitch(1280, 4);
        c = caps;
        c.post_width = 1280;
        c.post_height = 720;
        run(c, &lowRes, &lowResCompositor, FlipRefusal::none, "a 1280x720 pair against a 1280x720 source mode");
        run(caps, &lowRes, &lowResCompositor, FlipRefusal::source_geometry,
            "a 1280x720 pair against a 1920x1080 source mode");
    }
    {
        Resource a = client;
        a.recorded = false;
        run(caps, &a, &compositor, FlipRefusal::record, "a client the front never recorded");
        a = client;
        a.opened = false;
        run(caps, &a, &compositor, FlipRefusal::sides, "a client this device created itself");
        a = client;
        a.primary = false;
        run(caps, &a, &compositor, FlipRefusal::primary, "a client that is not a primary");
        // BD-223 step R3: a displayable buffer's scan-out record (SCANOUT | DISPLAYABLE, no PRIMARY) under a trailer
        // that opens it. DirectFlip still needs two primaries: the overlay present is its only route.
        a.record = FlipRecord(true, BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE);
        {
            bc250_scanout_caps open = caps;
            open.flags |= BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_DISPLAYABLE;
            run(open, &a, &compositor, FlipRefusal::primary, "a displayable client with no primary descriptor");
        }
        a = client;
        a.vidpn_source = 1;
        run(caps, &a, &compositor, FlipRefusal::vidpn_source, "a client on another video present source");
        // Asymmetric opened-resource VidPnSourceId truth table (P019.6 Pre 6c):
        // - Whenever MULTI_SOURCE is set (active_sources == 0 or >= 2), refuse ALL pairs (implicit or explicit).
        // - When active_sources == 1 (MULTI_SOURCE clear): admit only active_src (0 or nonzero e.g. 1 on a 4-source
        //   adapter), resolve vidpn_source_implicit to active_src, and reject any explicit source >= source_count.
        {
            bc250_scanout_caps multi = caps;
            multi.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 2u, 0u);
            bc250_scanout_caps zeroActive = caps;
            zeroActive.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 0u, 0u);
            bc250_scanout_caps src4Act0 = caps;
            src4Act0.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 1u, 0u);
            bc250_scanout_caps src4Act1 = caps;
            src4Act1.flags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 1u, 1u);
            Resource cl = client, cp = compositor;
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cp.vidpn_source = 0;
            // Legacy v1 trailer (bits 9..16 == 0) decodes to source_count = 1u, active_src = 0u.
            run(caps, &cl, &cp, FlipRefusal::none, "opened client UNINIT against compositor source 0 (legacy single)");
            run(src4Act0, &cl, &cp, FlipRefusal::none, "opened client UNINIT against source 0 (4-source active 0)");
            // MULTI_SOURCE (active_sources == 2 or 0) stands down ALL pairs.
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 0 (multi stand-down)");
            run(zeroActive, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 0 (0 active)");
            cl.vidpn_source = 0;
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "client 0 against source 0 (multi stand-down)");
            cp.vidpn_source = 1;
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 1 (multi stand-down)");
            cl.vidpn_source = 1;
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "client 1 against source 1 (multi stand-down)");
            // Single-source active 0 rejects explicit non-zero sources (1, 2, 4) in normal and IMMEDIATE modes.
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cp.vidpn_source = 1;
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 1 on legacy single");
            run(src4Act0, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 1 (4-source active 0)");
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against source 1 on single (IMMEDIATE)",
                kFlipCheckImmediate);
            cl.vidpn_source = 1;
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "client 1 against source 1 on legacy single");
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "client 1 against source 1 on single (IMMEDIATE)",
                kFlipCheckImmediate);
            cp.vidpn_source = 4;
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            run(src4Act0, &cl, &cp, FlipRefusal::vidpn_source, "out-of-range compositor source 4 on 4-source");
            // SourceCount = 4, active_sources = 1, single_active_source = 1 (external monitor alone on source 1).
            cp.vidpn_source = 1;
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            run(src4Act1, &cl, &cp, FlipRefusal::none, "opened client UNINIT against source 1 (4-source active 1)");
            cl.vidpn_source = 1;
            run(src4Act1, &cl, &cp, FlipRefusal::none, "client 1 against source 1 (4-source active 1)");
            cl.vidpn_source = 0;
            run(src4Act1, &cl, &cp, FlipRefusal::vidpn_source, "client 0 against source 1 (4-source active 1)");
            cl.vidpn_source = 4;
            run(src4Act1, &cl, &cp, FlipRefusal::vidpn_source, "out-of-range client source 4 (4-source active 1)");
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cp.vidpn_source = 0;
            run(src4Act1, &cl, &cp, FlipRefusal::vidpn_source, "compositor source 0 refused when active_src == 1");
            // Explicit UNINITIALIZED on compositor is refused on all topologies.
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cp.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cp.vidpn_source_implicit = false;
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "both UNINIT (explicit compositor UNINIT, single)");
            run(src4Act1, &cl, &cp, FlipRefusal::vidpn_source, "both UNINIT (explicit compositor UNINIT, active 1)");
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "both UNINIT (explicit compositor UNINIT, multi)");
            // Missing pPrimaryDesc (vidpn_source_implicit == true) resolves to active_src when single == 1,
            // and fails closed on MULTI_SOURCE.
            cp.vidpn_source_implicit = true;
            run(caps, &cl, &cp, FlipRefusal::none, "opened client UNINIT against implicit compositor (legacy single)");
            run(src4Act1, &cl, &cp, FlipRefusal::none, "opened client UNINIT against implicit compositor (active 1)");
            cl.vidpn_source = 1;
            run(src4Act1, &cl, &cp, FlipRefusal::none, "client 1 against implicit compositor (active 1)");
            cl.vidpn_source = 0;
            run(src4Act1, &cl, &cp, FlipRefusal::vidpn_source, "client 0 against implicit compositor (active 1)");
            run(caps, &cl, &cp, FlipRefusal::none, "client source 0 against implicit compositor on legacy single");
            cl.vidpn_source = 1;
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "client source 1 against implicit compositor on legacy single");
            cl.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            run(multi, &cl, &cp, FlipRefusal::vidpn_source, "opened client UNINIT against implicit compositor on multi");
            cp.vidpn_source_implicit = false;
            cp.vidpn_source = BC250_VIDPN_SOURCE_UNINITIALIZED;
            cl.vidpn_source = 0;
            run(caps, &cl, &cp, FlipRefusal::vidpn_source, "client source 0 against compositor explicit UNINIT");
        }
        a = client;
        a.record = FlipRecord(true, BC250_SURFACE_RESOURCE_PRIMARY);
        run(caps, &a, &compositor, FlipRefusal::client_scannable, "a client record with no SCANOUT bit");
        a = client;
        memset(&a.record, 0, sizeof(a.record));
        run(caps, &a, &compositor, FlipRefusal::client_scannable, "a client record that cannot be read");
        a = client;
        a.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        run(caps, &a, &compositor, FlipRefusal::format, "a storage row that is not a scan-out row");
        // M15.14 (0.7.216.20): RGBA8 and RGB10A2 are scan-out rows, but a row that is not the firmware's
        // own format needs the trailer's PLANE_FORMATS flag, because only that kernel driver programs the
        // plane's pixel format. With the flag, the client's row may differ from the compositor's BGRA8
        // row (the swizzle and the address latch in one VUPDATE); FP16 stays refused. The 10-bit row also
        // needs SOURCE_MODE_10BIT, the kernel driver's word that the committed mode is 10-bit (BD-224:
        // dxgkrnl flips a primary at the mode's pixel depth only, and under the 8-bit desktop mode a 10-bit
        // chain in the transition blanks the output twice a second).
        bc250_scanout_caps planes = caps;
        planes.flags |= BC250_SCANOUT_CAPS_PLANE_FORMATS;
        bc250_scanout_caps deep = planes;
        deep.flags |= BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        const DXGI_FORMAT newRows[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM};
        for (DXGI_FORMAT format : newRows) {
            const bool tenbit = format == DXGI_FORMAT_R10G10B10A2_UNORM;
            const bc250_scanout_caps &enough = tenbit ? deep : planes;
            a = client;
            a.format = format;
            run(caps, &a, &compositor, FlipRefusal::format, "a new scan-out row without PLANE_FORMATS");
            run(planes, &a, &compositor, tenbit ? FlipRefusal::format : FlipRefusal::none,
                "a new scan-out row with PLANE_FORMATS under an 8-bit mode");
            run(enough, &a, &compositor, FlipRefusal::none, "a new scan-out row with the flags it needs");
            Resource b = compositor;
            b.format = format;
            run(caps, &a, &b, FlipRefusal::format, "two new rows without PLANE_FORMATS");
            run(planes, &a, &b, tenbit ? FlipRefusal::format : FlipRefusal::none,
                "two new rows with PLANE_FORMATS under an 8-bit mode");
            run(enough, &a, &b, FlipRefusal::none, "two new rows with the flags they need");
            run(enough, &client, &b, FlipRefusal::none, "a BGRA8 client over a new compositor row");
        }
        a = client;
        run(planes, &a, &compositor, FlipRefusal::none, "BGRA8 with PLANE_FORMATS");
        a.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        a.pitch = HostedSurfacePitch(1920, 8);
        run(planes, &a, &compositor, FlipRefusal::format, "FP16 with PLANE_FORMATS");
        a = client;
        a.format = DXGI_FORMAT_A8_UNORM;
        run(planes, &a, &compositor, FlipRefusal::format, "A8 with PLANE_FORMATS");
        a = client;
        a.format = 0;
        run(planes, &a, &compositor, FlipRefusal::format, "a format the record and the blob disagree on");
        {
            Resource b = compositor;
            b.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            run(planes, &client, &b, FlipRefusal::format, "an FP16 compositor buffer (an HDR desktop)");
        }
        a = client;
        a.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        a.pitch = 1920 * 4 + 256;
        run(planes, &a, &compositor, FlipRefusal::pitch, "an RGBA8 client of another pitch");
        a = client;
        a.width = 1280;
        run(caps, &a, &compositor, FlipRefusal::geometry, "a client of another width");
        a = client;
        a.height = 720;
        run(caps, &a, &compositor, FlipRefusal::geometry, "a client of another height");
        a = client;
        a.pitch = 0;
        run(caps, &a, &compositor, FlipRefusal::pitch_unknown, "a client pitch that is not known here");
        a = client;
        a.pitch = 1920 * 4 + 256;
        run(caps, &a, &compositor, FlipRefusal::pitch, "two different pitches");
    }
    // The flag-by-format matrix of the IMMEDIATE clause (audit finding K4). The contract: "If the swizzle
    // can only be changed at every VSync interval, ensure that the CheckDirectFlipFlags parameter does not
    // have a value of D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE" (ref/ddi-display/d3d10umddi.md:8833-8838).
    // This plane changes the swizzle at VUPDATE alone, so every pair of two different rows is refused for
    // an IMMEDIATE question and admitted for an ordinary one. A pair of one row changes no swizzle and is
    // admitted either way.
    {
        bc250_scanout_caps planes = caps;
        planes.flags |= BC250_SCANOUT_CAPS_PLANE_FORMATS | BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        const DXGI_FORMAT rows[] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                    DXGI_FORMAT_R10G10B10A2_UNORM};
        for (DXGI_FORMAT one : rows) {
            for (DXGI_FORMAT other : rows) {
                Resource a = client, b = compositor;
                a.format = one;
                b.format = other;
                const bool same = one == other;
                run(planes, &a, &b, FlipRefusal::none, "a pair of scan-out rows at VSync", 0u);
                run(planes, &a, &b, same ? FlipRefusal::none : FlipRefusal::immediate_swizzle,
                    same ? "one row under IMMEDIATE" : "two rows under IMMEDIATE", kFlipCheckImmediate);
            }
        }
        // An unknown flag is not the IMMEDIATE bit and changes nothing; the bit itself is the WDK value
        // (front-device.cpp asserts the mirror against d3d10umddi.h, which this host test does not include).
        static_assert(kFlipCheckImmediate == 0x00000001u,
                      "kFlipCheckImmediate is not D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE");
        {
            Resource a = client, b = compositor;
            a.format = DXGI_FORMAT_R8G8B8A8_UNORM;
            run(planes, &a, &b, FlipRefusal::none, "two rows under an unknown flag", 0x80000000u);
            run(planes, &a, &b, FlipRefusal::immediate_swizzle, "two rows under IMMEDIATE and an unknown flag",
                kFlipCheckImmediate | 0x80000000u);
            // An earlier clause still names itself: the IMMEDIATE clause sits with the format clauses, so
            // it is not a new first answer for every refusal. The clauses after it (geometry, pitch) are
            // reached only by a pair whose two rows are the same one.
            a.record = FlipRecord(true, BC250_SURFACE_RESOURCE_PRIMARY);
            run(planes, &a, &b, FlipRefusal::client_scannable,
                "an IMMEDIATE question whose client record has no SCANOUT bit", kFlipCheckImmediate);
            a = client;
            a.width = 1280;
            run(planes, &a, &b, FlipRefusal::geometry, "an IMMEDIATE question whose pair differs in width",
                kFlipCheckImmediate);
        }
    }
    {
        Resource b = compositor;
        b.recorded = false;
        run(caps, &client, &b, FlipRefusal::record, "a compositor surface the front never recorded");
        b = compositor;
        b.opened = true;
        run(caps, &client, &b, FlipRefusal::sides, "a compositor surface that was opened, not created");
        b = compositor;
        b.primary = false;
        run(caps, &client, &b, FlipRefusal::primary, "a compositor surface that is not a primary");
        b = compositor;
        memset(&b.record, 0, sizeof(b.record));
        run(caps, &client, &b, FlipRefusal::compositor_scannable, "a compositor record that cannot be read");
        b = compositor;
        b.pitch = 0;
        run(caps, &client, &b, FlipRefusal::pitch_unknown, "a compositor pitch that is not known here");
        // The asymmetry itself: the compositor's own buffer never asks for scan-out, and demanding the bit of
        // it would refuse every pair the operating system can pass. Its record with the bit set is admitted
        // too, because WddmGdiCreatedScannable does not read the bit at all.
        b = compositor;
        b.record = FlipRecord(false, BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT);
        run(caps, &client, &b, FlipRefusal::none, "a compositor record that also asks for scan-out");
    }
    // The pair the other way round is a fail-safe FALSE and never a flip of the wrong buffer.
    run(caps, &compositor, &client, FlipRefusal::sides, "the pair given the other way round");
    // Every refusal has a name, including one the enum does not define.
    CHECK(!strcmp(FlipRefusalText(FlipRefusal::none), "supported"), "FlipRefusalText(none)");
    CHECK(!strcmp(FlipRefusalText((FlipRefusal)99), "unknown"), "FlipRefusalText of an unknown value");
    CHECK(!strcmp(FlipRefusalText(FlipRefusal::source_geometry), "source-geometry"),
          "FlipRefusalText(source_geometry)");

    // The compositor's pitch: the hosted driver's own line (the row in bytes rounded up to 256), and the
    // kernel driver's primary pitch for a 4-byte row. 1920 and 1280 are already whole multiples; 1366 is not.
    CHECK(HostedSurfacePitch(1920, 4) == 7680, "HostedSurfacePitch(1920, 4) = %u", HostedSurfacePitch(1920, 4));
    CHECK(HostedSurfacePitch(1280, 4) == 5120, "HostedSurfacePitch(1280, 4) = %u", HostedSurfacePitch(1280, 4));
    CHECK(HostedSurfacePitch(1366, 4) == 5632, "HostedSurfacePitch(1366, 4) = %u", HostedSurfacePitch(1366, 4));
    CHECK(HostedSurfacePitch(1, 4) == 256, "HostedSurfacePitch(1, 4) = %u", HostedSurfacePitch(1, 4));
    CHECK(HostedSurfacePitch(1920, 8) == 15360, "HostedSurfacePitch(1920, 8) = %u", HostedSurfacePitch(1920, 8));
    CHECK(HostedSurfacePitch(0, 4) == 0 && HostedSurfacePitch(1920, 0) == 0 &&
          HostedSurfacePitch(0x7FFFFFFFu, 4) == 0, "HostedSurfacePitch of no row is not 0");

    // The trailer decode. The negative controls first: each one is a reader that must see zeros.
    unsigned char buffer[BC250_SCANOUT_CAPS_TOTAL];
    bc250_scanout_caps read;
    const bc250_scanout_caps good = {BC250_SCANOUT_CAPS_MAGIC, BC250_SCANOUT_CAPS_VERSION, sizeof(good),
                                     BC250_SCANOUT_CAPS_DIRECT_FLIP, 2560, 1440};
    auto decoded = [&](const bc250_scanout_caps &trailer, size_t bytes) {
        memset(buffer, 0, sizeof(buffer));
        memcpy(buffer + BC250_SCANOUT_CAPS_OFFSET, &trailer, sizeof(trailer));
        memset(&read, 0xA5, sizeof(read));
        DecodeScanoutCaps(buffer, bytes, &read);
        return read;
    };
    auto zero = [](const bc250_scanout_caps &c) {
        return !c.magic && !c.version && !c.size && !c.flags && !c.post_width && !c.post_height;
    };
    CHECK(decoded(good, sizeof(buffer)).post_width == 2560 && read.post_height == 1440 &&
          read.flags == BC250_SCANOUT_CAPS_DIRECT_FLIP, "a whole trailer did not decode");
    CHECK(zero(decoded(good, sizeof(buffer) - 1)), "a buffer one byte short of the trailer decoded");
    bc250_scanout_caps torn = good;
    torn.magic = 0;
    CHECK(zero(decoded(torn, sizeof(buffer))), "a trailer with no magic decoded");
    torn = good;
    torn.version = BC250_SCANOUT_CAPS_VERSION + 1;
    CHECK(zero(decoded(torn, sizeof(buffer))), "a trailer of another version decoded");
    torn = good;
    torn.size = sizeof(torn) + 4;
    CHECK(zero(decoded(torn, sizeof(buffer))), "a trailer of another size decoded");
    torn = good;
    torn.post_height = 0;
    CHECK(zero(decoded(torn, sizeof(buffer))), "a trailer with no geometry decoded");
    memset(&read, 0xA5, sizeof(read));
    DecodeScanoutCaps(nullptr, sizeof(buffer), &read);
    CHECK(zero(read), "a null buffer decoded");
    // And the read through the adapter: no adapter, or one without a callback, is E_POINTER and zero.
    CHECK(ReadScanoutCaps(nullptr, &read) == E_POINTER && zero(read), "a read with no adapter");

    // M15.14 increment 3: the flip log (front-flip-log.h). A key that repeats writes no line, a changed key
    // writes one, the budget bounds the lines and counts the changes past it, every answer is counted under
    // its rule, and the periodic summary is due once per interval of the caller's clock.
    FlipLog log;
    memset(&log, 0, sizeof(log));
    const unsigned long long k1 = FlipKeyAdd(FlipKeyStart(), 1), k2 = FlipKeyAdd(FlipKeyStart(), 2);
    CHECK(k1 && k2 && k1 != k2, "two words gave one key");
    CHECK(FlipLogAnswer(&log, 0, false, k1) == FlipLine::change, "the first answer wrote no line");
    for (int i = 0; i < 99; ++i)
        CHECK(FlipLogAnswer(&log, 0, i % 2 == 0, k1) == FlipLine::none, "a repeated key wrote a line");
    CHECK(FlipLogAnswer(&log, (unsigned)FlipRefusal::source_geometry, false, k2) == FlipLine::change,
          "a changed key wrote no line");
    CHECK(FlipLogAnswer(&log, 0, false, k1) == FlipLine::change, "a key that came back wrote no line");
    CHECK(FlipLogAnswer(&log, 0, false, 0) == FlipLine::change && FlipLogAnswer(&log, 0, false, 0) == FlipLine::none,
          "the zero key is not a key of its own");
    FlipTotals totals = FlipLogTotals(&log);
    CHECK(totals.calls == 104 && totals.supported == 103 && totals.refused == 1 && totals.lines == 4 &&
              !totals.suppressed && log.unchanged == 100 && log.immediate == 50,
          "totals calls=%ld true=%ld false=%ld lines=%ld suppressed=%ld unchanged=%ld immediate=%ld", totals.calls,
          totals.supported, totals.refused, totals.lines, totals.suppressed, (long)log.unchanged, (long)log.immediate);
    char rules[256];
    FlipLogRules(&log, rules, sizeof(rules));
    CHECK(!strcmp(rules, "supported:103,source-geometry:1"), "rules text: %s", rules);
    FlipLog empty;
    memset(&empty, 0, sizeof(empty));
    FlipLogRules(&empty, rules, sizeof(rules));
    CHECK(!strcmp(rules, "none"), "rules text of no call: %s", rules);
    char tiny[8];
    FlipLogRules(&log, tiny, sizeof(tiny));
    CHECK(strlen(tiny) < sizeof(tiny), "a short buffer was overrun");
    // An answer that alternates forever: the lines stop at the budget, the changes do not.
    FlipLog flood;
    memset(&flood, 0, sizeof(flood));
    unsigned written = 0, held = 0;
    for (LONG i = 0; i < kFlipChangeLines + 44; ++i) {
        const FlipLine line = FlipLogAnswer(&flood, (unsigned)(i % 2 ? FlipRefusal::pitch : FlipRefusal::none), false,
                                            i % 2 ? k1 : k2);
        if (line == FlipLine::change) ++written;
        if (line == FlipLine::suppressed) ++held;
    }
    totals = FlipLogTotals(&flood);
    CHECK(written == (unsigned)kFlipChangeLines && held == 44 && totals.lines == kFlipChangeLines &&
              totals.suppressed == 44 && flood.rules[(unsigned)FlipRefusal::pitch] == (kFlipChangeLines + 44) / 2,
          "budget: written=%u held=%u lines=%ld suppressed=%ld", written, held, totals.lines, totals.suppressed);
    // The rule index past the enum is counted nowhere and faults nowhere.
    FlipLogAnswer(&flood, kFlipRules + 3, false, k1);
    CHECK(FlipLogTotals(&flood).calls == totals.calls, "an unknown rule index was counted");
    // The periodic summary: the first call starts the period, then one summary per interval, and only one
    // caller wins a period.
    FlipLog timed;
    memset(&timed, 0, sizeof(timed));
    CHECK(!FlipLogSummaryDue(&timed, 1000, 30000), "a summary was due at the first call");
    CHECK(!FlipLogSummaryDue(&timed, 30999, 30000), "a summary was due before the interval");
    CHECK(FlipLogSummaryDue(&timed, 31000, 30000), "no summary after the interval");
    CHECK(!FlipLogSummaryDue(&timed, 31000, 30000), "two summaries in one period");
    CHECK(!FlipLogSummaryDue(&timed, 60999, 30000) && FlipLogSummaryDue(&timed, 61000, 30000) &&
              timed.summaries == 2,
          "the second period: summaries=%ld", (long)timed.summaries);
}

// ---------------------------------------------------------------- the records and the resource map (pure)

static void FrontRecordTests()
{
    using namespace bc250front;
    BC250_SURFACE_RESOURCE_PRIVATE out;
    // E26R v1: 12 bytes, three words, no access word at all. It is normalized into a v3-shaped struct and
    // keeps the version it had, so that the DirectFlip rule cannot be fooled by a normalized v1 record.
    unsigned long v1[3] = {BC250_SURFACE_RESOURCE_MAGIC, 1ul, 1ul};
    CHECK(DecodeRecord(v1, sizeof(v1), &out), "a 12-byte v1 record was refused");
    CHECK(out.Magic == BC250_SURFACE_RESOURCE_MAGIC && out.Version == 1 && out.Shared == 1 && out.Access == 0,
          "v1 decode: version=%lu shared=%lu access=%lu", out.Version, out.Shared, out.Access);
    CHECK(!WddmGdiRecordScannable(&out, sizeof(out)), "a normalized v1 record must not be scannable");
    CHECK(!WddmGdiCreatedScannable(&out, sizeof(out)), "a normalized v1 record must not be scannable");
    // E26R v2: 16 bytes, with the access word.
    unsigned long v2[4] = {BC250_SURFACE_RESOURCE_MAGIC, 2ul, 1ul, BC250_SURFACE_RESOURCE_PRIMARY};
    CHECK(DecodeRecord(v2, sizeof(v2), &out), "a 16-byte v2 record was refused");
    CHECK(out.Version == 2 && out.Access == BC250_SURFACE_RESOURCE_PRIMARY, "v2 decode: version=%lu access=%lu",
          out.Version, out.Access);
    CHECK(!WddmGdiRecordScannable(&out, sizeof(out)), "a normalized v2 record must not be scannable");
    // E26R v3: 64 bytes, the whole texture description, copied through unchanged.
    BC250_SURFACE_RESOURCE_PRIVATE v3 = FlipRecord(true, BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT);
    v3.Width = 1920;
    v3.Height = 1080;
    v3.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHECK(DecodeRecord(&v3, sizeof(v3), &out), "a 64-byte v3 record was refused");
    CHECK(!memcmp(&out, &v3, sizeof(out)), "a v3 record was not copied through unchanged");
    CHECK(WddmGdiRecordScannable(&out, sizeof(out)), "a v3 SCANOUT record is not scannable");
    // BD-223 step R3: the record of a displayable surface with no primary descriptor, SCANOUT | DISPLAYABLE. The
    // front decodes it and finds it scannable, and the opened resource is not a primary (front-device.cpp reads
    // the PRIMARY bit), so the DirectFlip rule refuses it by "primary" (FrontRuleTests).
    BC250_SURFACE_RESOURCE_PRIVATE shown = FlipRecord(true, BC250_SURFACE_RESOURCE_SCANOUT |
                                                                BC250_SURFACE_RESOURCE_DISPLAYABLE);
    shown.Width = 1920;
    shown.Height = 1080;
    shown.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    CHECK(DecodeRecord(&shown, sizeof(shown), &out), "a v3 SCANOUT | DISPLAYABLE record was refused");
    CHECK(!memcmp(&out, &shown, sizeof(out)) && !(out.Access & BC250_SURFACE_RESOURCE_PRIMARY),
          "a displayable record was not copied through unchanged");
    CHECK(WddmGdiRecordScannable(&out, sizeof(out)), "a v3 SCANOUT | DISPLAYABLE record is not scannable");
    // The refusals. Each one leaves a zeroed record, which both derivations refuse.
    struct Bad { const void *data; unsigned int bytes; const char *what; };
    unsigned long noMagic[3] = {0x12345678ul, 3ul, 0ul};
    unsigned long badAccess[4] = {BC250_SURFACE_RESOURCE_MAGIC, 2ul, 1ul, 0x40ul};
    unsigned long scanoutNoPrimary[4] = {BC250_SURFACE_RESOURCE_MAGIC, 2ul, 1ul, BC250_SURFACE_RESOURCE_SCANOUT};
    unsigned long shownV2[4] = {BC250_SURFACE_RESOURCE_MAGIC, 2ul, 1ul,
                                BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE};
    BC250_SURFACE_RESOURCE_PRIVATE shownAlone = FlipRecord(true, BC250_SURFACE_RESOURCE_DISPLAYABLE);
    BC250_SURFACE_RESOURCE_PRIVATE shownPrimary = FlipRecord(true, BC250_SURFACE_RESOURCE_PRIMARY |
        BC250_SURFACE_RESOURCE_SCANOUT | BC250_SURFACE_RESOURCE_DISPLAYABLE);
    const Bad bad[] = {
        {shownV2, sizeof(shownV2), "a v2 record with DISPLAYABLE"},
        {&shownAlone, sizeof(shownAlone), "DISPLAYABLE without SCANOUT"},
        {&shownPrimary, sizeof(shownPrimary), "DISPLAYABLE next to PRIMARY"},
        {nullptr, 0, "a null blob"},
        {v1, 4, "four bytes"},
        {v1, 8, "eight bytes"},
        {noMagic, sizeof(noMagic), "a blob with no E26R magic"},
        {v2, 20, "a v2 record of the wrong length"},
        {&v3, 60, "a v3 record of the wrong length"},
        {badAccess, sizeof(badAccess), "an access word with an undefined bit"},
        {scanoutNoPrimary, sizeof(scanoutNoPrimary), "SCANOUT without PRIMARY"},
    };
    for (const Bad &b : bad) {
        memset(&out, 0xCC, sizeof(out));
        const bool got = DecodeRecord(b.data, b.bytes, &out);
        CHECK(!got, "%s was admitted as a record", b.what);
        BC250_SURFACE_RESOURCE_PRIVATE zero;
        memset(&zero, 0, sizeof(zero));
        CHECK(!memcmp(&out, &zero, sizeof(out)), "%s left a record behind", b.what);
    }

    // The LB7A allocation blob: 32 bytes, and the same 32-byte prefix inside a 48-byte GDI1 blob.
    unsigned int w = 0, h = 0, pitch = 0, format = 0;
    BC250_WDDM_ALLOCATION_PRIVATE lb7a;
    memset(&lb7a, 0, sizeof(lb7a));
    lb7a.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    lb7a.Version = 1;
    lb7a.Width = 1920;
    lb7a.Height = 1080;
    lb7a.Pitch = 1920 * 4;
    lb7a.Format = 21; // D3DDDIFMT_A8R8G8B8
    lb7a.Size = (unsigned long long)lb7a.Pitch * lb7a.Height;
    CHECK(DecodeAllocation(&lb7a, sizeof(lb7a), &w, &h, &pitch, &format) && w == 1920 && h == 1080 &&
          pitch == 1920 * 4 && format == 21, "LB7A v1 decode: %ux%u pitch=%u format=%u", w, h, pitch, format);
    BC250_GDI_PRIVATE gdi;
    memset(&gdi, 0, sizeof(gdi));
    gdi.Surface = lb7a;
    gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
    gdi.Type = 1;
    CHECK(DecodeAllocation(&gdi, sizeof(gdi), &w, &h, &pitch, &format) && w == 1920 && pitch == 1920 * 4,
          "a 48-byte GDI1 blob carries the same 32-byte prefix");
    lb7a.Magic = 0;
    CHECK(!DecodeAllocation(&lb7a, sizeof(lb7a), &w, &h, &pitch, &format), "a blob with no LB7A magic");
    CHECK(!DecodeAllocation(&lb7a, 16, &w, &h, &pitch, &format), "a blob shorter than LB7A v1");
    CHECK(!DecodeAllocation(nullptr, 32, &w, &h, &pitch, &format), "a null allocation blob");

    // The resource map: record, find a copy, forget, and a full table that refuses further surfaces instead
    // of growing. The handles are the shapes a private block has: aligned, far apart, and reused.
    ResetResources();
    CHECK(RecordedResources() == 0, "the map is not empty after ResetResources");
    Resource r;
    memset(&r, 0, sizeof(r));
    r.recorded = true;
    r.width = 1920;
    r.height = 1080;
    void *h1 = (void *)(UINT_PTR)0x20000000;
    void *h2 = (void *)(UINT_PTR)0x20000100;
    CHECK(RecordResource(nullptr, h1, r), "a first surface was not recorded");
    r.width = 1280;
    CHECK(RecordResource(nullptr, h2, r), "a second surface was not recorded");
    CHECK(RecordedResources() == 2, "the map holds %u entries, expected 2", RecordedResources());
    Resource got;
    CHECK(FindResource(h1, &got) && got.width == 1920, "the first surface came back wrong");
    CHECK(FindResource(h2, &got) && got.width == 1280, "the second surface came back wrong");
    CHECK(!FindResource((void *)(UINT_PTR)0x20000200, &got), "an unknown handle was found");
    CHECK(!FindResource(nullptr, &got), "a null handle was found");
    // A handle the runtime reused: the new record replaces the old one and the count does not grow.
    r.width = 640;
    CHECK(RecordResource(nullptr, h1, r) && RecordedResources() == 2, "a reused handle grew the map");
    CHECK(FindResource(h1, &got) && got.width == 640, "a reused handle kept the old record");
    // A deletion must not break the probe chain of an entry behind it: h1 and h3 share a slot by design.
    void *h3 = (void *)(UINT_PTR)(0x20000000 + (UINT_PTR)kResourceSlots * 16);
    CHECK(RecordResource(nullptr, h3, r), "a colliding surface was not recorded");
    ForgetResource(h1);
    CHECK(!FindResource(h1, &got), "a forgotten surface is still found");
    CHECK(FindResource(h3, &got), "a deletion broke the probe chain behind it");
    CHECK(RecordedResources() == 2, "the map holds %u entries after one deletion, expected 2", RecordedResources());
    // A full table. Every slot is taken and the next surface is refused, not dropped silently: the rule then
    // answers FALSE for it under the name "record".
    ResetResources();
    unsigned recorded = 0;
    for (unsigned i = 0; i < kResourceSlots + 8; ++i)
        if (RecordResource(nullptr, (void *)(UINT_PTR)(0x30000000 + (UINT_PTR)i * 16), r)) ++recorded;
    CHECK(recorded == kResourceSlots, "a full map took %u surfaces, expected %u", recorded,
          (unsigned)kResourceSlots);
    CHECK(RecordedResources() == kResourceSlots, "the map reports %u of %u", RecordedResources(),
          (unsigned)kResourceSlots);
    ResetResources();
    CHECK(RecordedResources() == 0, "the map is not empty at the end");
}

// ---------------------------------------------------------------- scenarios

// ---------------------------------------------------------------- M15.14 increment 2: the answer, end to end

// The front over the double, with surfaces the front recorded through its own CreateResource and
// OpenResource hooks, and the kernel driver's scan-out caps trailer in the adapter query. The positive case
// is the pair the operating system passes on the lab: hResource1 the application's swap-chain buffer opened
// into the compositor's device (LB7A blob plus an E26R v3 record with PRIMARY and SCANOUT, as the D3D12 shell
// writes it), hResource2 the compositor's own primary (a create with a primary descriptor). Each negative
// control changes one input and must turn the answer FALSE under the clause it names.
static void FrontAnswerChecks(const D3D11_1DDI_DEVICEFUNCS &device, D3D10DDI_HDEVICE hDevice,
                              const char *(*record)(void), void (*recordReset)(void))
{
    using namespace bc250front;
    const unsigned width = 1920, height = 1200;
    // The compositor's own front buffer.
    D3D10DDI_MIPINFO mip = {};
    mip.TexelWidth = width;
    mip.TexelHeight = height;
    mip.TexelDepth = 1;
    mip.PhysicalWidth = width;
    mip.PhysicalHeight = height;
    mip.PhysicalDepth = 1;
    DXGI_DDI_PRIMARY_DESC primary = {};
    primary.VidPnSourceId = 0;
    primary.ModeDesc.Width = width;
    primary.ModeDesc.Height = height;
    primary.ModeDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D11DDIARG_CREATERESOURCE create = {};
    create.pMipInfoList = &mip;
    create.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    create.Usage = D3D10_DDI_USAGE_DEFAULT;
    create.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT;
    create.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    create.SampleDesc.Count = 1;
    create.MipLevels = 1;
    create.ArraySize = 1;
    create.pPrimaryDesc = &primary;
    D3D10DDI_HRESOURCE compositor, client, other;
    compositor.pDrvPrivate = (void *)(UINT_PTR)0x41000000;
    client.pDrvPrivate = (void *)(UINT_PTR)0x41000100;
    other.pDrvPrivate = (void *)(UINT_PTR)0x41000200;
    D3D10DDI_HRTRESOURCE rt = {};
    recordReset();
    device.pfnCreateResource(hDevice, &create, compositor, rt);
    CHECK(strstr(record(), "create-resource") != nullptr, "CreateResource did not reach the hosted driver: %s",
          record());
    // The application's buffer, opened: the LB7A blob of its allocation and its E26R v3 resource record.
    BC250_WDDM_ALLOCATION_PRIVATE lb7a = {};
    lb7a.Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    lb7a.Version = 1;
    lb7a.Width = width;
    lb7a.Height = height;
    lb7a.Pitch = HostedSurfacePitch(width, 4);
    lb7a.Format = D3DDDIFMT_A8R8G8B8;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    BC250_SURFACE_RESOURCE_PRIVATE e26r = {};
    e26r.Magic = BC250_SURFACE_RESOURCE_MAGIC;
    e26r.Version = BC250_SURFACE_RESOURCE_TEXTURE_VERSION;
    e26r.Shared = 1;
    e26r.Access = BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT;
    e26r.Width = width;
    e26r.Height = height;
    e26r.MipLevels = 1;
    e26r.ArraySize = 1;
    e26r.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    e26r.SampleCount = 1;
    D3DDDI_OPENALLOCATIONINFO allocation = {};
    allocation.hAllocation = 0x1234;
    allocation.pPrivateDriverData = &lb7a;
    allocation.PrivateDriverDataSize = sizeof(lb7a);
    D3D10DDIARG_OPENRESOURCE open = {};
    open.NumAllocations = 1;
    open.pOpenAllocationInfo = &allocation;
    open.pPrivateDriverData = &e26r;
    open.PrivateDriverDataSize = sizeof(e26r);
    recordReset();
    device.pfnOpenResource(hDevice, &open, client, rt);
    CHECK(strstr(record(), "open-resource") != nullptr && strstr(record(), "private=64") != nullptr,
          "OpenResource did not reach the hosted driver: %s", record());

    const std::wstring logPath = Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                 std::to_wstring(GetCurrentProcessId()) + L".log";
    auto ask = [&](D3D10DDI_HRESOURCE a, D3D10DDI_HRESOURCE b, UINT flags) {
        BOOL supported = 2;
        device.pfnCheckDirectFlipSupport(hDevice, a, b, flags, &supported);
        CHECK(supported == TRUE || supported == FALSE, "CheckDirectFlipSupport wrote %d", supported);
        return supported;
    };
    auto lastLine = [&]() {
        const std::string log = ReadAll(logPath);
        const size_t end = log.rfind("check_direct_flip");
        return end == std::string::npos ? std::string() : log.substr(end, log.find('\n', end) - end);
    };

    // Negative control 1: no trailer at all (an older kernel driver, or EnableDirectFlipHandshake 0).
    ScanoutTrailer = false;
    CHECK(ask(client, compositor, 0) == FALSE, "TRUE with no scan-out caps trailer");
    CHECK(Has(lastLine(), "answer=0 rule=gated"), "no trailer: %s", lastLine().c_str());
    // Negative control 2: a trailer whose flag is clear. The kernel driver never writes this shape (it
    // writes nothing while the switch is off), so a reader that keys on the magic alone would be wrong.
    ScanoutTrailer = true;
    ScanoutFlags = 0;
    ScanoutWidth = width;
    ScanoutHeight = height;
    CHECK(ask(client, compositor, 0) == FALSE, "TRUE with the DirectFlip flag clear");
    CHECK(Has(lastLine(), "answer=0 rule=gated"), "flag clear: %s", lastLine().c_str());

    // The positive case: the trailer of a start that admits the flip, at this pair's geometry.
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
    CHECK(ask(client, compositor, 0) == TRUE, "the admissible pair was refused: %s", lastLine().c_str());
    const std::string yes = lastLine();
    CHECK(Has(yes, "answer=1 rule=supported caps_query=00000000 caps_flags=00000001 source=1920x1200"),
          "the TRUE line does not carry the answer, the rule and the source mode: %s", yes.c_str());
    const std::string clientPart = "client=" + Ptr(0x41000100) +
                                   " recorded=1 opened=1 primary=1 shared=1 1920x1200 pitch=7680 fmt=87 "
                                   "record_v=3 record_access=5";
    const std::string compositorPart = "compositor=" + Ptr(0x41000000) +
                                       " recorded=1 opened=0 primary=1 shared=0 1920x1200 pitch=7680 fmt=87 "
                                       "record_v=3 record_access=1";
    CHECK(Has(yes, clientPart.c_str()), "the client's half of the line: %s", yes.c_str());
    CHECK(Has(yes, compositorPart.c_str()), "the compositor's half of the line: %s", yes.c_str());
    // IMMEDIATE changes nothing for a pair of one and the same row: both buffers here are BGRA8, so no
    // swizzle has to change and the IMMEDIATE clause of audit finding K4 does not apply to them.
    CHECK(ask(client, compositor, D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE) == TRUE, "TRUE refused for IMMEDIATE");
    // The pair the other way round is never a flip of the wrong buffer.
    CHECK(ask(compositor, client, 0) == FALSE, "TRUE for the pair given the other way round");
    CHECK(Has(lastLine(), "answer=0 rule=sides"), "reversed pair: %s", lastLine().c_str());

    // Negative control 3: the source mode moved (a mode change the trailer reports at the next question).
    // The answer follows the trailer read at this call, not the one the adapter open saw.
    ScanoutWidth = 1920;
    ScanoutHeight = 1080;
    CHECK(ask(client, compositor, 0) == FALSE, "TRUE after the source mode moved to 1920x1080");
    CHECK(Has(lastLine(), "answer=0 rule=source-geometry") && Has(lastLine(), "source=1920x1080"),
          "source mode moved: %s", lastLine().c_str());
    ScanoutWidth = width;
    ScanoutHeight = height;
    CHECK(ask(client, compositor, 0) == TRUE, "TRUE did not come back with the source mode");

    // Negative control 4: the application's record never asked for scan-out (a composed client, which is
    // what the D3D12 shell writes without its scan-out mode, and what the D3D11 shell writes today).
    e26r.Access = BC250_SURFACE_RESOURCE_PRIMARY;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for a client record with no SCANOUT bit");
    CHECK(Has(lastLine(), "answer=0 rule=client-scannable"), "no SCANOUT: %s", lastLine().c_str());
    // Negative control 5: the 16-byte v2 record the D3D12 shell wrote before increment 2. The kernel driver
    // admits it, the user-mode rule does not: WddmGdiRecordScannable takes exactly 64 bytes of version 3.
    unsigned long v2[4] = {BC250_SURFACE_RESOURCE_MAGIC, 2ul, 1ul,
                           BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT};
    open.pPrivateDriverData = v2;
    open.PrivateDriverDataSize = sizeof(v2);
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for a v2 client record");
    CHECK(Has(lastLine(), "answer=0 rule=client-scannable") && Has(lastLine(), "record_v=2"),
          "v2 record: %s", lastLine().c_str());
    // Negative control 6: a client pitch the hosted driver would not give the compositor's buffer.
    e26r.Access = BC250_SURFACE_RESOURCE_PRIMARY | BC250_SURFACE_RESOURCE_SCANOUT;
    open.pPrivateDriverData = &e26r;
    open.PrivateDriverDataSize = sizeof(e26r);
    lb7a.Pitch = width * 4 + 256;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for two different pitches");
    CHECK(Has(lastLine(), "answer=0 rule=pitch"), "pitch: %s", lastLine().c_str());
    // M15.14 (0.7.216.20): an RGBA8 client, the W3 shape of lab session 458. The blob and the v3 record
    // both say RGBA8. Without PLANE_FORMATS the rule says format; with it the pair flips.
    lb7a.Pitch = width * 4;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    lb7a.Format = D3DDDIFMT_A8B8G8R8;
    e26r.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for RGBA8 without PLANE_FORMATS");
    CHECK(Has(lastLine(), "answer=0 rule=format") && Has(lastLine(), "fmt=28"), "RGBA8 no flag: %s",
          lastLine().c_str());
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS;
    CHECK(ask(other, compositor, 0) == TRUE, "RGBA8 with PLANE_FORMATS refused: %s", lastLine().c_str());
    CHECK(Has(lastLine(), "answer=1 rule=supported") && Has(lastLine(), "caps_flags=00000003") &&
          Has(lastLine(), "pitch=7680 fmt=28"), "RGBA8 with flag: %s", lastLine().c_str());
    // The same pair under IMMEDIATE is refused (audit finding K4, 0.7.216.26): the client's row is RGBA8 and
    // the compositor's is BGRA8, so the plane's pixel format and its red/blue crossbar have to change, and
    // this hardware changes them at VUPDATE alone. The contract: "If the swizzle can only be changed at every
    // VSync interval, ensure that the CheckDirectFlipFlags parameter does not have a value of
    // D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE" (ref/ddi-display/d3d10umddi.md:8833-8838).
    const BOOL immediateAnswer = ask(other, compositor, D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE);
    CHECK(immediateAnswer == FALSE, "RGBA8 IMMEDIATE answered %d", immediateAnswer);
    const std::string immediateLine = lastLine();
    CHECK(Has(immediateLine, "answer=0 rule=immediate-swizzle") && Has(immediateLine, "flags=00000001") &&
              Has(immediateLine, "fmt=28"),
          "RGBA8 IMMEDIATE: %s", immediateLine.c_str());
    // The negative check of the expectation this gate carried until 0.7.216.26 (BD-115): it asked for TRUE
    // here, which the rule now refuses. Both halves of that stale answer must fail, so a revert of the clause
    // cannot pass this suite in silence.
    CHECK(immediateAnswer != TRUE, "the stale expectation holds again: RGBA8 IMMEDIATE answered TRUE");
    CHECK(!Has(immediateLine, "answer=1 rule=supported"),
          "the stale expectation holds again: the RGBA8 IMMEDIATE line says supported: %s",
          immediateLine.c_str());
    // The sRGB view of the same storage in the record is the same row.
    e26r.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == TRUE, "an RGBA8 sRGB record refused: %s", lastLine().c_str());
    // A record that names another storage row than the kernel driver's blob is refused, not renamed.
    e26r.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for a BGRA8 record over an RGBA8 blob");
    CHECK(Has(lastLine(), "answer=0 rule=format") && Has(lastLine(), "fmt=0 "), "mismatch: %s",
          lastLine().c_str());
    // RGB10A2, the 10-bit swap chain: refused under PLANE_FORMATS alone (BD-224: the committed mode is 8-bit, and
    // dxgkrnl would never flip the 10-bit primary), admitted when the trailer also says the mode is 10-bit.
    lb7a.Format = D3DDDIFMT_A2B10G10R10;
    e26r.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "RGB10A2 admitted under an 8-bit mode: %s", lastLine().c_str());
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS |
                   BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
    CHECK(ask(other, compositor, 0) == TRUE, "RGB10A2 under a 10-bit mode refused: %s", lastLine().c_str());
    CHECK(Has(lastLine(), "fmt=24") && Has(lastLine(), "caps_flags=00000007"), "RGB10A2: %s", lastLine().c_str());
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS;
    // FP16 at its own 8-byte pitch: not a scan-out row, with or without the flag.
    lb7a.Format = D3DDDIFMT_A16B16G16R16F;
    lb7a.Pitch = width * 8;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    e26r.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE, "TRUE for an FP16 client");
    CHECK(Has(lastLine(), "answer=0 rule=format") && Has(lastLine(), "fmt=10"), "FP16: %s", lastLine().c_str());
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
    lb7a.Format = D3DDDIFMT_A8R8G8B8;
    lb7a.Pitch = width * 4;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    e26r.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    // The front-log scenario asks about `other` after this suite and expects the BGRA8 client of negative
    // control 6, whose pitch differs from the compositor's: open it in that shape again.
    lb7a.Pitch = width * 4 + 256;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    device.pfnOpenResource(hDevice, &open, other, rt);
    CHECK(ask(other, compositor, 0) == FALSE && Has(lastLine(), "answer=0 rule=pitch"),
          "the pitch-mismatch client again: %s", lastLine().c_str());
    lb7a.Pitch = width * 4;
    lb7a.Size = (unsigned long long)lb7a.Pitch * height;
    // Multi-source and single-source missing-descriptor checks against the opened client (vidpn_source == UNINIT):
    // - Explicit non-zero compositor primaries (VidPnSourceId = 1, 2) are refused on single-source source 0
    //   (normal and IMMEDIATE) and also stand down when BC250_SCANOUT_CAPS_MULTI_SOURCE is set (all pairs stand
    //   down until per-source trailer caps exist).
    // - Missing pPrimaryDesc (BIND_PRESENT, pPrimaryDesc == nullptr) preserves prior admission on confirmed
    //   single-source, and fails closed with rule=vidpn-source when BC250_SCANOUT_CAPS_MULTI_SOURCE is set.
    // - Explicit pPrimaryDesc->VidPnSourceId = D3DDDI_ID_UNINITIALIZED is ALWAYS refused even on single-source.
    {
        D3D10DDI_HRESOURCE compSrc1, compSrc2, compNoDesc, compExplicitUninit;
        compSrc1.pDrvPrivate = (void *)(UINT_PTR)0x41000300;
        compNoDesc.pDrvPrivate = (void *)(UINT_PTR)0x41000400;
        compExplicitUninit.pDrvPrivate = (void *)(UINT_PTR)0x41000500;
        compSrc2.pDrvPrivate = (void *)(UINT_PTR)0x41000600;
        DXGI_DDI_PRIMARY_DESC primary1 = primary;
        primary1.VidPnSourceId = 1;
        D3D11DDIARG_CREATERESOURCE create1 = create;
        create1.pPrimaryDesc = &primary1;
        device.pfnCreateResource(hDevice, &create1, compSrc1, rt);
        // Single-source rejects explicit VidPnSourceId = 1 (normal and IMMEDIATE).
        CHECK(ask(client, compSrc1, 0) == FALSE, "TRUE for single-source compositor source 1");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "single-source source 1: %s", lastLine().c_str());
        CHECK(ask(client, compSrc1, D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE) == FALSE,
              "TRUE for single-source compositor source 1 (IMMEDIATE)");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "single-source source 1 IMMEDIATE: %s",
              lastLine().c_str());
        // SourceCount = 4, active_sources = 1, single_active_source = 1 admits explicit VidPnSourceId = 1
        // and implicit compositor (missing pPrimaryDesc), while refusing compositor source 0.
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 1u, 1u);
        CHECK(ask(client, compSrc1, 0) == TRUE, "opened client against 4-source active-1 compositor refused: %s",
              lastLine().c_str());
        CHECK(Has(lastLine(), "answer=1 rule=supported"), "4-source active-1 compositor line: %s",
              lastLine().c_str());
        CHECK(ask(client, compositor, 0) == FALSE, "TRUE for compositor source 0 when active_src == 1");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "active-1 source 0 refusal: %s", lastLine().c_str());
        // Hotplug 2nd active screen (MULTI_SOURCE set): CheckDirectFlipSupport stands down to FALSE for ALL pairs.
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | bc250_scanout_pack_source_topology(4u, 2u, 0u);
        CHECK(ask(client, compSrc1, 0) == FALSE, "TRUE for multi-source compositor source 1 (must stand down)");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "multi-source source 1 stand-down: %s",
              lastLine().c_str());
        CHECK(ask(client, compositor, 0) == FALSE, "TRUE for multi-source compositor source 0 (must stand down)");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "multi-source source 0 stand-down: %s",
              lastLine().c_str());
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
        // Single-source rejects explicit VidPnSourceId = 2 (normal and IMMEDIATE).
        DXGI_DDI_PRIMARY_DESC primary2 = primary;
        primary2.VidPnSourceId = 2;
        D3D11DDIARG_CREATERESOURCE create2 = create;
        create2.pPrimaryDesc = &primary2;
        device.pfnCreateResource(hDevice, &create2, compSrc2, rt);
        CHECK(ask(client, compSrc2, 0) == FALSE, "TRUE for single-source compositor source 2");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "single-source source 2: %s", lastLine().c_str());
        CHECK(ask(client, compSrc2, D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE) == FALSE,
              "TRUE for single-source compositor source 2 (IMMEDIATE)");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "single-source source 2 IMMEDIATE: %s",
              lastLine().c_str());
        D3D11DDIARG_CREATERESOURCE createNoDesc = create;
        createNoDesc.pPrimaryDesc = nullptr;
        device.pfnCreateResource(hDevice, &createNoDesc, compNoDesc, rt);
        CHECK(ask(client, compNoDesc, 0) == TRUE, "single-source compositor without pPrimaryDesc regressed: %s",
              lastLine().c_str());
        CHECK(Has(lastLine(), "answer=1 rule=supported"), "single-source no-desc line: %s", lastLine().c_str());
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MULTI_SOURCE;
        CHECK(ask(client, compNoDesc, 0) == FALSE, "TRUE for multi-source compositor without pPrimaryDesc");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "multi-source compositor without pPrimaryDesc: %s",
              lastLine().c_str());
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
        DXGI_DDI_PRIMARY_DESC primaryUninit = primary;
        primaryUninit.VidPnSourceId = D3DDDI_ID_UNINITIALIZED;
        D3D11DDIARG_CREATERESOURCE createUninit = create;
        createUninit.pPrimaryDesc = &primaryUninit;
        device.pfnCreateResource(hDevice, &createUninit, compExplicitUninit, rt);
        CHECK(ask(client, compExplicitUninit, 0) == FALSE, "TRUE for compositor with explicit UNINITIALIZED");
        CHECK(Has(lastLine(), "answer=0 rule=vidpn-source"), "explicit UNINITIALIZED compositor: %s",
              lastLine().c_str());
        device.pfnDestroyResource(hDevice, compSrc1);
        device.pfnDestroyResource(hDevice, compSrc2);
        device.pfnDestroyResource(hDevice, compNoDesc);
        device.pfnDestroyResource(hDevice, compExplicitUninit);
    }
    // Negative control 7: a destroyed client is forgotten, so a reused handle is never answered from the
    // record of a buffer that is gone.
    device.pfnDestroyResource(hDevice, client);
    CHECK(ask(client, compositor, 0) == FALSE, "TRUE for a destroyed client");
    CHECK(Has(lastLine(), "answer=0 rule=record"), "destroyed client: %s", lastLine().c_str());
    ScanoutTrailer = false;
}

// M15.14 increment 3, the front-log scenario: the change lines and the summary of CheckDirectFlipSupport over
// the double. FrontAnswerChecks has run first, so the device holds the compositor's buffer (0x41000000) and
// an opened client (0x41000200) whose pitch differs from it, and the log already holds one line per change of
// that suite. The compositor asks the same question many times per second, and only a change writes a line.
static void FrontLogChecks(const D3D11_1DDI_DEVICEFUNCS &device, D3D10DDI_HDEVICE hDevice)
{
    const std::wstring logPath = Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                 std::to_wstring(GetCurrentProcessId()) + L".log";
    auto lines = [&]() {
        const std::string log = ReadAll(logPath);
        size_t n = 0;
        for (size_t at = log.find("check_direct_flip call="); at != std::string::npos;
             at = log.find("check_direct_flip call=", at + 1))
            ++n;
        return n;
    };
    D3D10DDI_HRESOURCE compositor, client;
    compositor.pDrvPrivate = (void *)(UINT_PTR)0x41000000;
    client.pDrvPrivate = (void *)(UINT_PTR)0x41000200;
    auto ask = [&](unsigned times) {
        for (unsigned i = 0; i < times; ++i) {
            BOOL supported = 2;
            device.pfnCheckDirectFlipSupport(hDevice, client, compositor, 0, &supported);
            CHECK(supported == FALSE, "the pitch-mismatch pair answered %d", supported);
        }
    };
    ScanoutTrailer = true;
    ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
    ScanoutWidth = 1920;
    ScanoutHeight = 1200;
    const size_t before = lines();
    ask(200);
    CHECK(lines() == before + 1, "200 equal answers wrote %Iu lines, expected 1", lines() - before);
    // The source mode moves, and back: one line each, however many questions follow.
    ScanoutHeight = 1080;
    ask(50);
    CHECK(lines() == before + 2, "a mode change wrote %Iu lines in all, expected 2", lines() - before);
    ScanoutHeight = 1200;
    ask(50);
    CHECK(lines() == before + 3, "the mode's return wrote %Iu lines in all, expected 3", lines() - before);
    ScanoutTrailer = false;
}

// BD-223: the WDDM 1.3 device create, through the adapter table the runtime holds. With FrontWddm13 1 the front
// publishes its 164 device and 18 DXGI entries over the hosted D3D10.0 device. With any other value a WDDM 1.3
// create is not one of the front's interfaces and goes to the hosted driver untouched; the double refuses every
// interface but D3D10.0, so a forwarded create is one that the double names.
static void FrontWddm13Checks(const Opened &o, bool admitted, const char *(*record)(void), void (*recordReset)(void),
                              SIZE_T (*fakeSize)(void))
{
    if (!record || !recordReset || !fakeSize) {
        CHECK(false, "the double has no record exports");
        return;
    }
    auto frontLog = [] {
        return ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" + std::to_wstring(GetCurrentProcessId()) +
                       L".log");
    };
    D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs = {};
    sizeArgs.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    sizeArgs.Version = D3DWDDM1_3_DDI_SUPPORTED & 0xFFFFFFFF;
    recordReset();
    const SIZE_T size = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &sizeArgs);
    if (admitted)
        CHECK(size > fakeSize() && strstr(record(), "calc-private-device-size") != nullptr,
              "a WDDM 1.3 private device size is %Iu (hosted %Iu): %s", (size_t)size, (size_t)fakeSize(), record());
    else
        CHECK(size == 0 && strstr(record(), "calc-size-wrong-interface") != nullptr,
              "a WDDM 1.3 size question on a D3D11_1 adapter was not forwarded untouched: %s", record());

    void *const guard = (void *)(UINT_PTR)0x6D6D6D6D;
    const unsigned deviceSlots = (unsigned)(sizeof(D3DWDDM1_3DDI_DEVICEFUNCS) / sizeof(void *));
    const unsigned dxgiSlots = (unsigned)(sizeof(DXGI1_3_DDI_BASE_FUNCTIONS) / sizeof(void *));
    std::vector<void *> table(deviceSlots + 32, guard);
    std::vector<void *> dxgiTable(dxgiSlots + 16, guard);
    for (unsigned i = 0; i < deviceSlots; ++i) table[i] = nullptr;
    for (unsigned i = 0; i < dxgiSlots; ++i) dxgiTable[i] = nullptr;
    std::vector<BYTE> block((size ? size : fakeSize()) + 256, 0x2F);
    D3D10DDI_CORELAYER_DEVICECALLBACKS um = {};
    PFND3D10DDI_RETRIEVESUBOBJECT retrieve = nullptr;
    D3D10DDIARG_CREATEDEVICE create = {};
    create.hRTDevice.handle = (HANDLE)(UINT_PTR)0x7A7D;
    create.Interface = D3DWDDM1_3_DDI_INTERFACE_VERSION;
    create.Version = D3DWDDM1_3_DDI_SUPPORTED & 0xFFFFFFFF;
    create.pWDDM1_3DeviceFuncs = (D3DWDDM1_3DDI_DEVICEFUNCS *)table.data();
    create.hDrvDevice.pDrvPrivate = block.data();
    create.DXGIBaseDDI.pDXGIDDIBaseFunctions4 = (DXGI1_3_DDI_BASE_FUNCTIONS *)dxgiTable.data();
    create.pUMCallbacks = &um;
    create.ppfnRetrieveSubObject = &retrieve;
    create.Flags = 0;
    recordReset();
    const HRESULT hr = o.funcs.pfnCreateDevice(o.adapter, &create);
    unsigned past = 0, pastDxgi = 0;
    for (size_t i = deviceSlots; i < table.size(); ++i) if (table[i] != guard) ++past;
    for (size_t i = dxgiSlots; i < dxgiTable.size(); ++i) if (dxgiTable[i] != guard) ++pastDxgi;
    CHECK(past == 0 && pastDxgi == 0, "%u device and %u DXGI slots past the WDDM 1.3 tables were written", past,
          pastDxgi);
    if (!admitted) {
        CHECK(hr == E_INVALIDARG && strstr(record(), "create-device-wrong-interface") != nullptr,
              "a WDDM 1.3 create on a D3D11_1 adapter was not forwarded untouched: hr=%08lx %s", hr, record());
        unsigned written = 0;
        for (unsigned i = 0; i < deviceSlots; ++i) if (table[i]) ++written;
        CHECK(written == 0, "the front filled %u entries of a WDDM 1.3 table it does not publish", written);
        const std::string log = frontLog();
        CHECK(Has(log, "create_device forwarded interface="), "the front log does not name the forwarded create: %s",
              log.c_str());
        return;
    }
    CHECK(hr == DXGI_STATUS_NO_REDIRECTION, "a WDDM 1.3 CreateDevice answered %08lx, expected the hosted %08lx", hr,
          (unsigned long)DXGI_STATUS_NO_REDIRECTION);
    CHECK(strstr(record(), "create-device\n") != nullptr, "the hosted CreateDevice was not called: %s", record());
    if (FAILED(hr)) return;
    unsigned nulls = 0, dxgiNulls = 0;
    for (unsigned i = 0; i < deviceSlots; ++i) if (!table[i]) ++nulls;
    for (unsigned i = 0; i < dxgiSlots; ++i) if (!dxgiTable[i]) ++dxgiNulls;
    CHECK(nulls == 0 && dxgiNulls == 0, "%u device and %u DXGI entries of the WDDM 1.3 tables are null", nulls,
          dxgiNulls);
    D3DWDDM1_3DDI_DEVICEFUNCS &dev = *(D3DWDDM1_3DDI_DEVICEFUNCS *)table.data();
    DXGI1_3_DDI_BASE_FUNCTIONS &dxgi = *(DXGI1_3_DDI_BASE_FUNCTIONS *)dxgiTable.data();
    const D3D10DDI_HDEVICE hDevice = create.hDrvDevice;

    // pfnCheckMultisampleQualityLevels with its WDDM 1.3 Flags: a tiled-resource question is answered here
    // with zero levels; an ordinary one reaches the hosted entry (which answers 7); an undefined bit is named
    // and dropped, and the question still reaches the hosted entry.
    UINT levels = 99;
    recordReset();
    dev.pfnCheckMultisampleQualityLevels(hDevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
                                         D3DWDDM1_3DDI_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE, &levels);
    CHECK(levels == 0 && !strstr(record(), "check-msaa"),
          "a tiled-resource quality question answered %u levels or reached the hosted driver: %s", levels, record());
    levels = 99;
    dev.pfnCheckMultisampleQualityLevels(hDevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, &levels);
    CHECK(levels == 7 && strstr(record(), "check-msaa format=28 samples=4") != nullptr,
          "an ordinary quality question did not reach the hosted entry (levels %u): %s", levels, record());
    levels = 99;
    dev.pfnCheckMultisampleQualityLevels(hDevice, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 0x80, &levels);
    CHECK(levels == 7, "a quality question with an undefined flag answered %u levels", levels);
    // The tiled-resource entries refuse; GetMipPacking also writes its two outputs.
    UINT mips = 9, tiles = 9;
    D3D10DDI_HRESOURCE noResource;
    noResource.pDrvPrivate = nullptr;
    dev.pfnGetMipPacking(hDevice, noResource, &mips, &tiles);
    CHECK(mips == 0 && tiles == 0, "pfnGetMipPacking left %u packed mips and %u tiles", mips, tiles);
    dev.pfnResizeTilePool(hDevice, noResource, 65536);
    dev.pfnTiledResourceBarrier(hDevice, D3D10DDI_HT_RESOURCE, nullptr, D3D10DDI_HT_RESOURCE, nullptr);
    // Markers: setting the mode to NONE asks for nothing and is not a refusal; a profile mode and a marker are.
    dev.pfnSetMarkerMode(hDevice, D3DWDDM1_3DDI_MARKER_TYPE_NONE, 0);
    std::string log = frontLog();
    CHECK(!Has(log, "refused pfnSetMarkerMode"), "SetMarkerMode NONE was counted as a refusal: %s", log.c_str());
    dev.pfnSetMarkerMode(hDevice, D3DWDDM1_3DDI_MARKER_TYPE_PROFILE, 0);
    dev.pfnSetMarker(hDevice);
    log = frontLog();
    for (const char *line : {"refused pfnGetMipPacking", "refused pfnResizeTilePool", "refused pfnTiledResourceBarrier",
                             "refused pfnSetMarkerMode", "refused pfnSetMarker:",
                             "pfnCheckMultisampleQualityLevels dropped a flag the WDK does not define"})
        CHECK(Has(log, line), "the front log has no '%s': %s", line, log.c_str());

    // pfnPresent1 through the published table reaches the hosted driver's own pfnPresent.
    DXGI_DDI_ARG_PRESENTSURFACE surface = {0x5103, 1};
    DXGI_DDI_ARG_PRESENT1 p1;
    memset(&p1, 0, sizeof(p1));
    p1.hDevice = (DXGI_DDI_HDEVICE)hDevice.pDrvPrivate;
    p1.phSurfacesToPresent = &surface;
    p1.SurfacesToPresent = 1;
    p1.Flags.Flip = 1;
    p1.FlipInterval = DXGI_DDI_FLIP_INTERVAL_ONE;
    recordReset();
    CHECK(dxgi.pfnPresent1(&p1) == S_OK, "pfnPresent1 over the hosted pfnPresent failed");
    CHECK(strstr(record(), "dxgi-present surface=5103 sub=1 dst=0 dst_sub=0") != nullptr,
          "pfnPresent1 did not reach the hosted pfnPresent: %s", record());
    DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT duration;
    memset(&duration, 0, sizeof(duration));
    duration.ClosestSmallerDuration = duration.ClosestLargerDuration = 1;
    CHECK(dxgi.pfnCheckPresentDurationSupport(&duration) == S_OK && !duration.ClosestSmallerDuration &&
              !duration.ClosestLargerDuration,
          "pfnCheckPresentDurationSupport did not answer zero and zero");
    // BD-198 + BD-223: even under explicit FrontWddm13=1 and with BC250_SCANOUT_CAPS_MPO set in the KMD
    // trailer, the legacy Zink front stays permanently MPO-inert and BD-198-compliant (S_OK, MaxPlanes=1,
    // NumCapabilityGroups=0, zeroed group caps, no MULTIPLANE_OVERLAY format bit).
    const unsigned savedFlags = ScanoutFlags;
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS overlayCaps;
    memset(&overlayCaps, 0xCC, sizeof(overlayCaps));
    overlayCaps.hDevice = (DXGI_DDI_HDEVICE)hDevice.pDrvPrivate;
    DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS groupCaps;
    memset(&groupCaps, 0xCC, sizeof(groupCaps));
    groupCaps.hDevice = overlayCaps.hDevice;
    groupCaps.GroupIndex = 0;
    for (unsigned flags : {BC250_SCANOUT_CAPS_DIRECT_FLIP,
                           BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO,
                           BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1,
                           BC250_SCANOUT_CAPS_MPO}) {
        ScanoutFlags = flags;
        overlayCaps.MultiplaneOverlayCaps.MaxPlanes = 99;
        overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups = 99;
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps) == S_OK &&
                  overlayCaps.MultiplaneOverlayCaps.MaxPlanes == 1 &&
                  overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups == 0,
              "flags %02x: overlay caps answered planes=%u groups=%u", flags,
              overlayCaps.MultiplaneOverlayCaps.MaxPlanes, overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups);
        memset(&groupCaps.MultiplaneOverlayGroupCaps, 0x5A, sizeof(groupCaps.MultiplaneOverlayGroupCaps));
        groupCaps.GroupIndex = 0;
        CHECK(dxgi.pfnGetMultiplaneOverlayGroupCaps(&groupCaps) == S_OK &&
                  groupCaps.MultiplaneOverlayGroupCaps.NumPlanes == 0 &&
                  groupCaps.MultiplaneOverlayGroupCaps.OverlayCaps == 0 &&
                  groupCaps.MultiplaneOverlayGroupCaps.StereoCaps == 0 &&
                  groupCaps.MultiplaneOverlayGroupCaps.MaxStretchFactor == 0.0f &&
                  groupCaps.MultiplaneOverlayGroupCaps.MaxShrinkFactor == 0.0f,
              "flags %02x: group 0 was not zeroed with S_OK", flags);
        groupCaps.GroupIndex = 1;
        CHECK(dxgi.pfnGetMultiplaneOverlayGroupCaps(&groupCaps) == S_OK &&
                  groupCaps.MultiplaneOverlayGroupCaps.NumPlanes == 0,
              "flags %02x: group 1 did not answer S_OK with zeroed caps", flags);
    }
    // Each caps answer is one line in the front log: DWM asks again at each composition rebuild, and only a change
    // of the trailer writes a new line.
    {
        const std::wstring logPath = Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                     std::to_wstring(GetCurrentProcessId()) + L".log";
        auto answers = [&](const char *entry) {
            const std::string log = ReadAll(logPath);
            const std::string key = std::string("dxgi caps answer ") + entry + " ";
            size_t n = 0;
            for (size_t at = log.find(key); at != std::string::npos; at = log.find(key, at + 1)) ++n;
            return n;
        };
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1;
        dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps);
        dxgi.pfnGetMultiplaneOverlayGroupCaps(&groupCaps);
        const size_t capsBefore = answers("pfnGetMultiplaneOverlayCaps");
        const size_t groupBefore = answers("pfnGetMultiplaneOverlayGroupCaps");
        for (int i = 0; i < 100; ++i) {
            dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps);
            dxgi.pfnGetMultiplaneOverlayGroupCaps(&groupCaps);
        }
        CHECK(answers("pfnGetMultiplaneOverlayCaps") == capsBefore &&
                  answers("pfnGetMultiplaneOverlayGroupCaps") == groupBefore,
              "100 equal answers wrote %Iu and %Iu lines", answers("pfnGetMultiplaneOverlayCaps") - capsBefore,
              answers("pfnGetMultiplaneOverlayGroupCaps") - groupBefore);
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO;
        for (int i = 0; i < 20; ++i) dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps);
        CHECK(answers("pfnGetMultiplaneOverlayCaps") == capsBefore + 1, "a changed trailer wrote %Iu lines, expected 1",
              answers("pfnGetMultiplaneOverlayCaps") - capsBefore);
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
        for (int i = 0; i < 20; ++i) dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps);
        CHECK(answers("pfnGetMultiplaneOverlayCaps") == capsBefore + 2,
              "a second trailer change wrote %Iu lines in all, expected 2",
              answers("pfnGetMultiplaneOverlayCaps") - capsBefore);
        const std::string log = ReadAll(logPath);
        CHECK(Has(log, "dxgi caps answer pfnGetMultiplaneOverlayCaps hr=00000000 planes=0 trailer=0x00000019") &&
                  Has(log, "dxgi caps answer pfnGetMultiplaneOverlayCaps hr=00000000 planes=0 trailer=0x00000009"),
              "the inert S_OK caps answers are not in the front log: %s", log.c_str());
    }
    // CheckFormatSupport stays strictly the hosted answer (7 from the double) and never adds
    // D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY even with MPO, PLANE_FORMATS and SOURCE_MODE_10BIT set.
    {
        UINT fmt = 0;
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_PLANE_FORMATS | BC250_SCANOUT_CAPS_MPO |
                       BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        recordReset();
        dev.pfnCheckFormatSupport(hDevice, DXGI_FORMAT_B8G8R8A8_UNORM, &fmt);
        CHECK(fmt == 7u && strstr(record(), "check-format format=87") != nullptr,
              "BGRA8 under MPO answered %08x: %s", fmt, record());
        dev.pfnCheckFormatSupport(hDevice, DXGI_FORMAT_R8G8B8A8_UNORM, &fmt);
        CHECK(fmt == 7u, "RGBA8 under MPO answered %08x", fmt);
        dev.pfnCheckFormatSupport(hDevice, DXGI_FORMAT_R10G10B10A2_UNORM, &fmt);
        CHECK(fmt == 7u, "RGB10A2 under MPO answered %08x", fmt);
        dev.pfnCheckFormatSupport(hDevice, DXGI_FORMAT_R16G16B16A16_FLOAT, &fmt);
        CHECK(fmt == 7u, "FP16 answered %08x", fmt);
        dev.pfnCheckFormatSupport(hDevice, DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM, &fmt);
        CHECK(fmt == (UINT)D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED, "a NOT_SUPPORTED answer became %08x", fmt);
        const std::string log = frontLog();
        CHECK(!Has(log, "check_format_support adds MULTIPLANE_OVERLAY"),
              "the legacy Zink front added MULTIPLANE_OVERLAY: %s", log.c_str());
    }
    ScanoutFlags = savedFlags;
    // The present reaches the hosted driver's own overlay present with the runtime's argument, and only it:
    // no pfnPresent first, which would be a second present to dxgkrnl.
    DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY planes[2];
    memset(planes, 0, sizeof(planes));
    planes[0].Enabled = TRUE;
    planes[0].hResource = 0x5103;
    planes[1].LayerIndex = 1;
    DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY overlay;
    memset(&overlay, 0, sizeof(overlay));
    overlay.hDevice = overlayCaps.hDevice;
    overlay.pDXGIContext = (void *)(UINT_PTR)0x5300;
    overlay.PresentPlaneCount = 2;
    overlay.pPresentPlanes = planes;
    recordReset();
    CHECK(dxgi.pfnPresentMultiplaneOverlay(&overlay) == S_OK &&
              strstr(record(), "mpo-present planes=2 first=5103 context=5300") != nullptr &&
              !strstr(record(), "dxgi-present"),
          "the overlay present did not reach the hosted overlay present alone: %s", record());

    // pfnRelocateDeviceFuncs at WDDM 1.3 fills the moved table in its full length, entry for entry the same.
    std::vector<void *> moved(deviceSlots + 16, guard);
    for (unsigned i = 0; i < deviceSlots; ++i) moved[i] = nullptr;
    recordReset();
    dev.pfnRelocateDeviceFuncs(hDevice, (D3DWDDM1_3DDI_DEVICEFUNCS *)moved.data());
    unsigned movedWrong = 0, movedPast = 0;
    for (unsigned i = 0; i < deviceSlots; ++i) if (moved[i] != table[i]) ++movedWrong;
    for (size_t i = deviceSlots; i < moved.size(); ++i) if (moved[i] != guard) ++movedPast;
    CHECK(movedWrong == 0 && movedPast == 0,
          "the relocated WDDM 1.3 table has %u entries that differ and %u slots written past it", movedWrong, movedPast);
    dev.pfnDestroyDevice(hDevice);
    CHECK(strstr(record(), "destroy-device") != nullptr, "the hosted DestroyDevice was not called: %s", record());
}

// ---------------------------------------------------------------- compositor report (BD-296 part (b), pure)

// The kernel driver double of the compositor report: what it was asked, and how it answers.
enum class Kmd { Cpu, Gpu, NoAperture, Refuse, OpenFails, EscapeFails };
static Kmd KmdMode;
static unsigned KmdOpens, KmdEscapes, KmdCloses;
static LUID KmdLuid;
static BC250_ESCAPE_DESKTOP_COMPOSITOR KmdSeen;
static UINT KmdSeenBytes;

static NTSTATUS APIENTRY KmdOpen(D3DKMT_OPENADAPTERFROMLUID *o)
{
    ++KmdOpens;
    KmdLuid = o->AdapterLuid;
    if (KmdMode == Kmd::OpenFails) return (NTSTATUS)0xC0000022L; // STATUS_ACCESS_DENIED
    o->hAdapter = 0x77;
    return 0;
}
static NTSTATUS APIENTRY KmdEscape(const D3DKMT_ESCAPE *e)
{
    ++KmdEscapes;
    KmdSeenBytes = e->PrivateDriverDataSize;
    if (e->hAdapter != 0x77 || e->Type != D3DKMT_ESCAPE_DRIVERPRIVATE || !e->pPrivateDriverData ||
        e->PrivateDriverDataSize != sizeof(BC250_ESCAPE_DESKTOP_COMPOSITOR))
        return (NTSTATUS)0xC000000DL;
    auto *d = (BC250_ESCAPE_DESKTOP_COMPOSITOR *)e->pPrivateDriverData;
    KmdSeen = *d;
    if (KmdMode == Kmd::EscapeFails) return (NTSTATUS)0xC00000BBL; // STATUS_NOT_SUPPORTED, an older KMD
    d->Status = KmdMode == Kmd::Refuse ? BC250_ESCAPE_STATUS_REFUSED : BC250_ESCAPE_STATUS_DONE;
    d->Reason = KmdMode == Kmd::Refuse ? BC250_COMPOSITOR_REASON_ACCOUNT : BC250_COMPOSITOR_REASON_ACCEPTED;
    d->CpuCompositor = KmdMode == Kmd::Cpu || KmdMode == Kmd::NoAperture ? 1u : 0u;
    d->ApertureOffered = KmdMode == Kmd::NoAperture ? 0u : 1u;
    d->Placed = 7;
    return 0;
}
static NTSTATUS APIENTRY KmdClose(const D3DKMT_CLOSEADAPTER *c)
{
    if (c->hAdapter == 0x77) ++KmdCloses;
    return 0;
}

static void CompositorTests()
{
    using namespace bc250router;
    const CompositorKmt kmt = {KmdOpen, KmdEscape, KmdClose};
    const HANDLE adapter = (HANDLE)(UINT_PTR)0x5A5A;
    const auto query = (PFND3DDDI_QUERYADAPTERINFOCB)FakeQueryAdapterInfo;
    char word[64];
    auto run = [&](Kmd mode, Query q, unsigned route) {
        KmdMode = mode; QueryMode = q;
        KmdOpens = KmdEscapes = KmdCloses = 0; KmdSeen = {}; KmdSeenBytes = 0; KmdLuid = {};
        return std::string(ReportCompositor(adapter, query, kmt, route, 4242, word, sizeof(word)));
    };

    // The request: header, command, ABI, route and pid; the out fields start at zero.
    std::string w = run(Kmd::Cpu, Query::Trailer, BC250_DESKTOP_ROUTE_KILL_SWITCH);
    CHECK(w == "cpu-7", "kill switch: %s", w.c_str());
    CHECK(KmdSeenBytes == 80 && KmdSeen.Magic == BC250_ESCAPE_MAGIC &&
          KmdSeen.Command == BC250_ESCAPE_SET_DESKTOP_COMPOSITOR && KmdSeen.AbiVersion == BC250_DESKTOP_COMPOSITOR_ABI &&
          KmdSeen.Route == BC250_DESKTOP_ROUTE_KILL_SWITCH && KmdSeen.Pid == 4242 && !KmdSeen.Status &&
          !KmdSeen.CpuCompositor && !KmdSeen.Placed,
          "request bytes %u magic %08lx command %lu abi %lu route %lu pid %lu", KmdSeenBytes, KmdSeen.Magic,
          KmdSeen.Command, KmdSeen.AbiVersion, KmdSeen.Route, KmdSeen.Pid);
    // The adapter is the one of the identity trailer, and it is closed again.
    CHECK(KmdLuid.LowPart == (DWORD)QueryLuid && KmdLuid.HighPart == (LONG)(QueryLuid >> 32),
          "LUID %08lx:%08lx", (unsigned long)KmdLuid.HighPart, KmdLuid.LowPart);
    CHECK(KmdOpens == 1 && KmdEscapes == 1 && KmdCloses == 1, "open %u escape %u close %u", KmdOpens, KmdEscapes,
          KmdCloses);
    CHECK(QuerySize == BC250_SCANOUT_CAPS_TOTAL && QueryHandle == adapter, "query size %u", QuerySize);

    // Each route word goes to the KMD unchanged.
    for (unsigned route : {(unsigned)BC250_DESKTOP_ROUTE_GPU, (unsigned)BC250_DESKTOP_ROUTE_SWITCHES_OFF,
                           (unsigned)BC250_DESKTOP_ROUTE_FALLBACK}) {
        w = run(route == BC250_DESKTOP_ROUTE_GPU ? Kmd::Gpu : Kmd::Cpu, Query::Trailer, route);
        CHECK(KmdSeen.Route == route && w == (route == BC250_DESKTOP_ROUTE_GPU ? "gpu-7" : "cpu-7"),
              "route %u: sent %lu, %s", route, KmdSeen.Route, w.c_str());
    }
    w = run(Kmd::NoAperture, Query::Trailer, BC250_DESKTOP_ROUTE_FALLBACK);
    CHECK(w == "cpu-noaperture-7", "no aperture: %s", w.c_str());
    w = run(Kmd::Refuse, Query::Trailer, BC250_DESKTOP_ROUTE_FALLBACK);
    CHECK(w == "refused-3" && KmdCloses == 1, "refused: %s close %u", w.c_str(), KmdCloses);
    w = run(Kmd::EscapeFails, Query::Trailer, BC250_DESKTOP_ROUTE_FALLBACK);
    CHECK(w == "escape-c00000bb" && KmdCloses == 1, "escape fails: %s close %u", w.c_str(), KmdCloses);
    w = run(Kmd::OpenFails, Query::Trailer, BC250_DESKTOP_ROUTE_FALLBACK);
    CHECK(w == "open-c0000022" && KmdEscapes == 0 && KmdCloses == 0, "open fails: %s escape %u", w.c_str(),
          KmdEscapes);

    // No identity: no adapter is opened. A failed query, no trailer, another version, a zero LUID, a reserved word.
    const struct { Query q; const char *word; } noIdentity[] = {
        {Query::Fail, "identity-80004005"},        {Query::NoTrailer, "identity-887a0004"},
        {Query::BadVersion, "identity-887a0004"},  {Query::ZeroLuid, "identity-887a0004"},
        {Query::BadReserved, "identity-887a0004"},
    };
    for (const auto &n : noIdentity) {
        w = run(Kmd::Cpu, n.q, BC250_DESKTOP_ROUTE_FALLBACK);
        CHECK(w == n.word && KmdOpens == 0, "query mode %d: %s, opens %u", (int)n.q, w.c_str(), KmdOpens);
    }
    w = std::string(ReportCompositor(nullptr, query, kmt, BC250_DESKTOP_ROUTE_GPU, 1, word, sizeof(word)));
    CHECK(w == "identity-80070057" && KmdOpens == 0, "no adapter handle: %s", w.c_str());
    w = std::string(ReportCompositor(adapter, nullptr, kmt, BC250_DESKTOP_ROUTE_GPU, 1, word, sizeof(word)));
    CHECK(w == "identity-80070057", "no query callback: %s", w.c_str());
    // gdi32 without the entry points: nothing is queried or opened.
    QueryCalls = 0;
    w = std::string(ReportCompositor(adapter, query, CompositorKmt{}, BC250_DESKTOP_ROUTE_GPU, 1, word, sizeof(word)));
    CHECK(w == "nokmt" && QueryCalls == 0, "no kmt: %s, queries %u", w.c_str(), QueryCalls);
    QueryMode = Query::Trailer;
}

static void Child(const std::string &s)
{
    if (s == "policy") { PolicyTests(); return; }
    if (s == "compositor") { CompositorTests(); return; }
    if (s == "identity") { IdentityTests(); return; }
    if (s == "front-tables") { FrontTableTests(); return; }
    if (s == "front-tables13") { FrontTableTests13(); return; }
    if (s == "front-rule") { FrontRuleTests(); return; }
    if (s == "front-record") { FrontRecordTests(); return; }
    OpenHive(s);
    // The scenarios share one layout and name their log files by process id. Windows reuses a process id as
    // soon as its process has gone, so a scenario may find the route or front log that an earlier scenario of
    // the same id left, and read or count it as its own (round 4 of tester.32: app-render-on-cpu-app-off found
    // another scenario's line in DesktopRouter's directory). Every scenario starts with no file of its id.
    for (const wchar_t *dir : {L"\\routelogs", L"\\applogs"}) {
        DeleteFileW(RouteLog(Layout + dir).c_str());
        DeleteFileW((Layout + dir + L"\\front-" + ExeBase() + L"-" + std::to_wstring(GetCurrentProcessId()) +
                     L".log").c_str());
    }

    // Router with doubles. The router lives in <layout>\router next to a double named bc250d3d_zink.dll.
    if (s == "route-not-client") {
        RouterBase(false); Switches(true, true); OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "hosted UMD loaded for a non-client");
        o = Open(r, "OpenAdapter10");
        CHECK(o.hr == S_OK && o.tag == CpuTag10, "OpenAdapter10 hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-client-hosted") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        o = Open(r, "OpenAdapter10");
        CHECK(o.hr == S_OK && o.tag == HostedTag10, "OpenAdapter10 hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"cpu\\bc250d3d.dll"), "CPU UMD loaded on the hosted route");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(log.find("entry=OpenAdapter10_2 route=hosted reason=hosted fallback=0 hosted_hr=00000000 hr=00000000") != std::string::npos &&
              log.find("hosted_source=router-directory") != std::string::npos &&
              log.find("entry=OpenAdapter10 route=hosted") != std::string::npos, "route log: %s", log.c_str());
        // A HostedClients entry is a test client, not the compositor: no desktop-route record of this process.
        bc250_desktop_route record;
        const unsigned status = ReadRecord(&record);
        CHECK(Has(log, "record=none kmd=none") && !Has(log, "record=published") &&
              (status != BC250_DESKTOP_ROUTE_READ_OK || record.pid != GetCurrentProcessId()),
              "a HostedClients entry wrote the record: status %u pid %u; route log: %s", status, record.pid, log.c_str());
    } else if (s == "route-kill-switch") {
        RouterBase(true); Switches(true, true); SetDw(RouterKey, L"DwmForceCpu", 1); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "hosted UMD loaded despite the kill switch");
    } else if (s == "route-kill-switch-wrong-type") {
        RouterBase(true); Switches(true, true); SetSz(RouterKey, L"DwmForceCpu", L"0"); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-kill-switch-toggle") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened a = Open(r, "OpenAdapter10_2");
        SetDw(RouterKey, L"DwmForceCpu", 1);
        Opened b = Open(r, "OpenAdapter10_2");
        SetDw(RouterKey, L"DwmForceCpu", 0);
        Opened c = Open(r, "OpenAdapter10_2");
        CHECK(a.tag == HostedTag102 && b.tag == CpuTag102 && c.tag == HostedTag102, "tags %llu %llu %llu",
              (unsigned long long)a.tag, (unsigned long long)b.tag, (unsigned long long)c.tag);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(log.find("route=cpu reason=kill-switch fallback=0 hosted_hr=00000001") != std::string::npos, "route log: %s", log.c_str());
    } else if (s == "route-switches-off") {
        RouterBase(true); Switches(true, false); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "hosted UMD loaded with a switch off");
    } else if (s == "route-switches-absent") {
        RouterBase(true); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-latched-on") {
        // The KMD latched both on at its start; the settings were changed to 0 since (a restart is pending).
        RouterBase(true); Switches(false, false); Latched(0x303);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(log.find("switch_source=latched blit=1 interop=1") != std::string::npos, "route log: %s", log.c_str());
    } else if (s == "route-latched-closed") {
        // Requested 1/1 but the KMD closed both at its start (unclean boot, invalid setting): CPU.
        RouterBase(true); Switches(true, true); Latched(0x300); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "hosted UMD loaded with the switches latched closed");
    } else if (s == "route-latched-partial") {
        RouterBase(true); Switches(true, true); Latched(0x301); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-latched-wrong-type") {
        RouterBase(true); Switches(true, true); SetSz(KmdKey, L"InteropLastState", L"771"); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-switches-not-required") {
        RouterBase(true); SetDw(RouterKey, L"RequireKmdSwitches", 0); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-require-wrong-type") {
        RouterBase(true); SetSz(RouterKey, L"RequireKmdSwitches", L"0"); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-hosted-fails") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, HostedUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        // E_UNEXPECTED here would mean the CPU double saw the failed hosted call's scribbles.
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        o = Open(r, "OpenAdapter10");
        CHECK(o.hr == S_OK && o.tag == CpuTag10, "OpenAdapter10 hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(log.find("route=cpu reason=hosted fallback=1 hosted_hr=80004005 hr=00000000") != std::string::npos, "route log: %s", log.c_str());
    } else if (s == "route-hosted-missing") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, HostedUmdPathName, Layout + L"\\absent\\bc250d3d_zink.dll");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-hosted-relative") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, HostedUmdPathName, L"bc250d3d_zink.dll");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "relative HostedUmdPath fell back to the default");
    } else if (s == "route-other-bitness-paths") {
        // The other bitness's UMD paths name the failing double: the router must not read them (BD-064).
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, OtherCpuUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        AppBase(L"gpu-default"); SetSz(AppKey, OtherGpuUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        o = Open(r, "OpenAdapter10");
        CHECK(o.hr == S_OK && o.tag == CpuTag10, "OpenAdapter10 hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"fail\\fake-fail.dll"), "the other bitness's UMD path was loaded");
        std::string log = AppLog();
        CHECK(Has(log, "route=gpu reason=app-default fallback=0 gpu_hr=00000000") && Has(log, "cpu_source=registry") &&
              Has(log, "component=no"), "route log: %s", log.c_str());
#ifndef _WIN64
    } else if (s == "route-wow-default-cpu-beside-router") {
        // 32-bit router without CpuUmdPathWow: bc250d3d.dll next to the router (router-wow holds the CPU double).
        Switches(false, false);
        SetSz(RouterKey, L"CpuUmdPath", Layout + L"\\fail\\fake-fail.dll");
        SetSz(AppKey, L"RouteLogDirectory", Layout + L"\\applogs");
        OverrideHklm();
        HMODULE r = LoadAt(L"router-wow\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = AppLog();
        CHECK(Has(log, "route=cpu reason=app-mode-cpu fallback=0") && Has(log, "cpu_source=router-directory"), "route log: %s", log.c_str());
#endif
    } else if (s == "route-relocated-cpu" || s == "route-relocated-gpu" ||
               s == "route-package-cpu-override" || s == "route-package-gpu-override") {
        // No path overrides: move the entire package and let the router find
        // its CPU sibling or the application UMD in the neighbouring folder.
        const bool cpu = s == "route-relocated-cpu" || s == "route-package-cpu-override";
        SetSz(AppKey, L"Mode", cpu ? L"cpu" : L"gpu-default");
        if (s == "route-package-cpu-override" || s == "route-package-gpu-override") {
            for (const auto name : {L"CpuUmdPath", L"CpuUmdPathWow", L"HostedUmdPath", L"HostedUmdPathWow"})
                SetSz(RouterKey, name, L"C:\\untrusted-package\\replacement.dll");
            for (const auto name : {L"GpuUmdPath", L"GpuUmdPathWow"})
                SetSz(AppKey, name, L"C:\\untrusted-package\\replacement.dll");
        }
        OverrideHklm();
        Opened o = Open(LoadAt(L"relocated\\desktop\\bc250d3d_router.dll"), "OpenAdapter10_2");
        const unsigned long long tag = cpu ? CpuTag102 : AppTag102;
        CHECK(o.hr == S_OK && o.tag == tag, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
    } else if (s == "route-default-cpu-path") {
        // No router key and no CPU sibling: fail closed instead of looking in
        // a previous package, the current directory or a compiled lab path.
        Switches(false, false); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND) || o.hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND),
              "hr=%08lx (expected missing sibling)", o.hr);
    } else if (s == "route-dwm-name") {
        // Run from <layout>\dwm\dwm.exe: the real process-name rule, no HostedClients.
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        bc250_desktop_route before;
        CHECK(ReadRecord(&before) == BC250_DESKTOP_ROUTE_READ_ABSENT, "a desktop-route record exists before the router ran");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        // M15.14: the compositor's GPU route is in the record, and the shells' rule admits over it.
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_ADMITTED, "rule over the GPU record: %s",
              bc250_scanout_primary_text(RuleOverRecord()));
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=hosted reason=hosted fallback=0") && Has(log, "record=published"), "route log: %s", log.c_str());
        // BD-296 part (b): the compositor report of the GPU route reached the adapter double.
        CHECK(Has(log, "record=published kmd=gpu-0"), "route log: %s", log.c_str());
    } else if (s == "route-dwm-name-kill") {
        RouterBase(false); Switches(true, true); SetDw(RouterKey, L"DwmForceCpu", 1); OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        // The kill switch is in the record too, so a shell that reads only the record stands down as well.
        CheckRecord(BC250_DESKTOP_ROUTE_KILL_SWITCH, S_FALSE, 1);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE, "rule over the kill-switch record: %s",
              bc250_scanout_primary_text(RuleOverRecord()));
    } else if (s == "route-dwm-name-fallback") {
        // The case no registry value shows (M15.14 risk 2): the hosted open fails in dwm.exe, the router falls back
        // to the CPU UMD (fallback=1), and the record says so. The shared rule stands a scan-out primary down
        // although DwmForceCpu is 0 and the trailer admits the chain.
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, HostedUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=cpu reason=hosted fallback=1 hosted_hr=80004005") && Has(log, "force_cpu=0") &&
              Has(log, "record=published"), "route log: %s", log.c_str());
        // BD-296 part (b): the fallback is the case the report exists for. The KMD is told the CPU compositor.
        CHECK(Has(log, "record=published kmd=cpu-0"), "route log: %s", log.c_str());
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, E_FAIL, 1);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE, "rule over the fallback record: %s",
              bc250_scanout_primary_text(RuleOverRecord()));
    }

    // The real hosted UMD in <layout>\umd with a placeholder amdgpu_wddm_radv.dll next to it (OpenAdapter only
    // checks that the ICD file exists; it is loaded at CreateDevice, which needs a device).
    else if (s.rfind("umd-", 0) == 0) {
        std::wstring dir = L"umd";
        if (s == "umd-no-icd") dir = L"umd-noicd";
        if (s == "umd-diag-default-dir") dir = L"umd-diag";
        if (s == "umd-registry-icd") SetSz(HostedKey, L"IcdPath", Layout + L"\\icd-alt\\alt-icd.dll");
        if (s == "umd-registry-icd-missing") SetSz(HostedKey, L"IcdPath", Layout + L"\\icd-alt\\missing.dll");
        if (s == "umd-diag-registry") {
            SetDw(HostedKey, L"Diagnostics", 1);
            SetSz(HostedKey, L"DiagnosticsDirectory", Layout + L"\\diaglogs");
        }
        if (s == "umd-diag-default-dir") SetDw(HostedKey, L"Diagnostics", 1);
        // BD-167: only a lab-flavour hosted UMD reads the trial environment (BC250_D3D_ZINK_LUID, BC250_UMD_DIAG,
        // BC250_UMD_DIAG_DIR). A release one must behave as with those variables unset. The flavour is told as the
        // release gate tells it: the variable's name is in the lab DLL and absent from the release one.
        const bool envRead = Has(ReadAll(Layout + L"\\" + dir + L"\\bc250d3d_zink.dll"), "BC250_D3D_ZINK_LUID");
        printf("  hosted UMD flavour: %s\n", envRead ? "lab" : "release");
        if (s == "umd-no-trailer" || s == "umd-env-luid-fallback") QueryMode = Query::NoTrailer;
        if (s == "umd-callback-fails") QueryMode = Query::Fail;
        if (s == "umd-bad-version") QueryMode = Query::BadVersion;
        if (s == "umd-zero-luid") QueryMode = Query::ZeroLuid;
        if (s == "umd-bad-reserved") QueryMode = Query::BadReserved;
        OverrideHklm();
        HMODULE m = LoadAt(dir + L"\\bc250d3d_zink.dll");
        Opened o = Open(m, s == "umd-openadapter10" ? "OpenAdapter10" : "OpenAdapter10_2");
        // Release: the LUID variable is not read, so a fallback without the trailer fails as umd-no-trailer does,
        // and a mismatched or invalid value no longer refuses the adapter's own identity.
        const bool envRejects = s == "umd-env-luid-mismatch" || s == "umd-env-luid-invalid";
        // BD-256: only a lab-flavour hosted UMD reads the registry values IcdPath, Diagnostics and
        // DiagnosticsDirectory too. A release one loads the ICD next to the DLL and has no diagnostics log, so a
        // missing IcdPath target does not refuse the adapter there.
        const bool registryRead = envRead;
        const bool icdMissing = s == "umd-no-icd" || (s == "umd-registry-icd-missing" && registryRead);
        const bool expectOk = s == "umd-identity" || (s == "umd-env-luid-fallback" && envRead) || s == "umd-env-luid-match" ||
                              (envRejects && !envRead) || (s == "umd-registry-icd-missing" && !registryRead) ||
                              s == "umd-registry-icd" || s == "umd-diag-registry" || s == "umd-diag-env" ||
                              s == "umd-diag-default-dir" || s == "umd-openadapter10";
        if (expectOk) {
            CHECK(o.hr == S_OK, "hr=%08lx", o.hr);
            CHECK(o.funcs.pfnCreateDevice && o.funcs.pfnCloseAdapter && o.funcs.pfnCalcPrivateDeviceSize, "adapter table incomplete");
            if (s != "umd-openadapter10")
                CHECK(o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetCaps, "10_2 table incomplete");
            if (o.funcs.pfnCloseAdapter) CHECK(o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
        } else {
            CHECK(FAILED(o.hr), "hr=%08lx, expected a failure", o.hr);
        }
        if (s == "umd-no-trailer" || (s == "umd-env-luid-fallback" && !envRead)) CHECK(o.hr == E_NOINTERFACE, "hr=%08lx", o.hr);
        if (envRejects && envRead) CHECK(o.hr == E_INVALIDARG, "hr=%08lx", o.hr);
        if (icdMissing) CHECK(o.hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), "hr=%08lx", o.hr);
        if (s == "umd-callback-fails") CHECK(o.hr == E_FAIL, "hr=%08lx", o.hr);
        if (s == "umd-zero-luid") CHECK(o.hr == E_UNEXPECTED, "hr=%08lx", o.hr);
        if (!icdMissing) {
            CHECK(QueryCalls == 1 && CapsQuerySize(QuerySize) && QueryHandle == (HANDLE)(UINT_PTR)0x5A5A,
                  "adapter query calls=%u size=%u handle=%p", QueryCalls, QuerySize, QueryHandle);
        } else {
            CHECK(QueryCalls == 0, "an unusable ICD must refuse the adapter before querying it");
        }
        // Diagnostics off (every scenario but the diag ones, and every diag one on a release UMD, which reads
        // neither the variables nor the registry values): no log directory or file may appear.
        const bool diag = s.rfind("umd-diag-", 0) == 0 && envRead;
        if (!diag) CHECK(!Exists(Layout + L"\\umd\\logs"), "diagnostics off created umd\\logs");
        std::wstring logName = L"\\bc250d3d_zink-" + ExeBase() + L"-" + std::to_wstring(GetCurrentProcessId()) + L".log";
        if (s == "umd-diag-env" && !envRead)
            CHECK(!Exists(Layout + L"\\diaglogs-env" + logName), "a release UMD followed BC250_UMD_DIAG_DIR");
        if (s == "umd-diag-registry" && !registryRead)
            CHECK(!Exists(Layout + L"\\diaglogs" + logName), "a release UMD followed DiagnosticsDirectory");
        if (s == "umd-diag-default-dir" && !registryRead)
            CHECK(!Exists(Layout + L"\\umd-diag\\logs" + logName), "a release UMD followed Diagnostics");
        std::wstring logDir = s == "umd-diag-registry" ? Layout + L"\\diaglogs" : s == "umd-diag-env" ? Layout + L"\\diaglogs-env" :
                              Layout + L"\\umd-diag\\logs";
        if (diag) {
            // No fflush here: every completed line must already be in the file for an outside reader.
            std::string log = ReadAll(logDir + logName);
            CHECK(log.find("BC250 hosted UMD config pid=") != std::string::npos && log.find("icd_status=00000000") != std::string::npos &&
                  log.find("BC250 hosted UMD adapter luid=0000000100002a5f source=identity") != std::string::npos,
                  "diagnostics log %ls: %s", (logDir + logName).c_str(), log.c_str());
        }
    }

    // Router in front of the real hosted UMD (<layout>\umd-router: router, real bc250d3d_zink.dll, placeholder ICD).
    else if (s == "stack-hosted" || s == "stack-hosted-no-identity") {
        RouterBase(true); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        if (s == "stack-hosted-no-identity") QueryMode = Query::NoTrailer;
        OverrideHklm();
        HMODULE r = LoadAt(L"umd-router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        if (s == "stack-hosted") {
            CHECK(o.hr == S_OK && Loaded(L"umd-router\\bc250d3d_zink.dll") && !Loaded(L"cpu\\bc250d3d.dll"), "hr=%08lx", o.hr);
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            CHECK(log.find("route=hosted reason=hosted fallback=0") != std::string::npos, "route log: %s", log.c_str());
        } else {
            // A KMD without the identity trailer: the hosted UMD refuses the adapter and the desktop stays on the CPU UMD.
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            CHECK(log.find("route=cpu reason=hosted fallback=1 hosted_hr=80004002") != std::string::npos, "route log: %s", log.c_str());
        }
    }

    // M15.14: the D3D11_1 front, installed by the router over the hosted UMD's adapter table. The doubles
    // (fake-umd.cpp) are a full D3D10.0 driver here: five adapter entries, 101 device entries and 7 DXGI
    // entries, and they record what the front forwarded.
    else if (s.rfind("front-", 0) == 0) {
        // BD-274: front-no-key runs as dwm.exe with no DesktopRouter key at all, as at the first start after an
        // install. The front must be on as with an absent value. Without the key there is no log directory, so
        // the scenario checks the adapter table only.
        const bool noKey = s == "front-no-key";
        Switches(true, true);
        if (!noKey) {
            RouterBase(true);
            SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        }
        if (s == "front-wrong-type") SetSz(RouterKey, L"DirectFlipFront", L"1");
        else if (s == "front-zero") SetDw(RouterKey, L"DirectFlipFront", 0);
        else if (s != "front-absent" && !noKey) SetDw(RouterKey, L"DirectFlipFront", 1);
        if (s == "front-cpu-route") SetDw(RouterKey, L"DwmForceCpu", 1);
        if (s == "front-wddm13") SetDw(RouterKey, L"FrontWddm13", 1);
        else if (s == "front-wddm13-zero") SetDw(RouterKey, L"FrontWddm13", 0);
        else if (s == "front-wddm13-wrong-type") SetSz(RouterKey, L"FrontWddm13", L"1");
        // The WDDM 1.3 scenarios run over a trailer of a start that flips. front-wddm13-follow has no
        // FrontWddm13 value, and its trailer admits an overlay plane from the adapter open on.
        if (s.rfind("front-wddm13", 0) == 0) {
            ScanoutTrailer = true;
            ScanoutWidth = 1920;
            ScanoutHeight = 1200;
            ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP;
            if (s == "front-wddm13-follow") ScanoutFlags |= BC250_SCANOUT_CAPS_MPO;
        }
        // front-answer is front-on with the scan-out caps trailer of a start that admits a client flip; the
        // adapter open sees it too, and its install line says so.
        if (s == "front-answer" || s == "front-log") {
            ScanoutTrailer = true;
            ScanoutWidth = 1920;
            ScanoutHeight = 1200;
        }
        OverrideHklm();
        const bool real = s == "front-stack";
        const std::wstring routerDll = real ? L"umd-router\\bc250d3d_router.dll" : L"router\\bc250d3d_router.dll";
        const std::wstring hostedDll = real ? L"umd-router\\bc250d3d_zink.dll" : L"router\\bc250d3d_zink.dll";
        const bool entry10 = s == "front-d3d10-entry";
        Opened o = Open(LoadAt(routerDll), entry10 ? "OpenAdapter10" : "OpenAdapter10_2");
        const std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        // What the one appended column must say for this scenario.
        // front-absent is "on" from 0.7.213.100-tester.15: the front rides the release, and only the value 0
        // (front-zero) or a value of another kind (front-wrong-type) puts the shipped router back.
        const char *wantColumn = s == "front-wrong-type" ? "front=invalid"
                                 : s == "front-zero" ? "front=off"
                                 : entry10 || s == "front-cpu-route" ? "front=unavailable"
                                                                     : "front=on";
        if (!noKey) {
            CHECK(Has(log, wantColumn), "route log has no %s: %s", wantColumn, log.c_str());
            // Every other field of the desktop line is where router 5BBEB783 put it, so the kit's parser still
            // reads it: the front column is appended, never inserted.
            CHECK(Has(log, "switch_source=settings blit=1 interop=1 front="), "the front column is not last: %s",
                  log.c_str());
        }
        if (s == "front-cpu-route") {
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            CHECK(!Loaded(hostedDll), "the hosted UMD was loaded although the kill switch is set");
            return;
        }
        CHECK(SUCCEEDED(o.hr), "hr=%08lx", o.hr);
        if (!real) CHECK(o.tag == (entry10 ? HostedTag10 : HostedTag102), "tag=%llu", (unsigned long long)o.tag);
        HMODULE hosted = ModuleAt(hostedDll);
        CHECK(hosted != nullptr, "the hosted UMD is not loaded");
        if (!hosted) return;
        auto record = (const char *(*)(void))GetProcAddress(hosted, "FakeRecord");
        auto recordReset = (void (*)(void))GetProcAddress(hosted, "FakeRecordReset");
        auto fakeSize = (SIZE_T(*)(void))GetProcAddress(hosted, "FakeDeviceSize");
        auto fakeFuncs = (void (*)(D3D10DDI_DEVICEFUNCS *))GetProcAddress(hosted, "FakeDeviceFuncs");
        if (!real) CHECK(record && recordReset && fakeSize && fakeFuncs, "the double has no record exports");

        // The adapter table the runtime now holds. With the front off it is the hosted driver's own, so the
        // version count is the hosted driver's; with the front on it is one longer, and the extra entry is
        // D3D11_1_DDI_SUPPORTED exactly (build version 0). With FrontWddm13 1 it is two longer, and
        // D3DWDDM1_3_DDI_SUPPORTED is last (BD-223).
        const bool on = !strcmp(wantColumn, "front=on");
        const bool wddm13 = s == "front-wddm13";
        if (entry10) {
            // The D3D10.0 entry has no GetSupportedVersions and no GetCaps, and the front needs both: the
            // route is unchanged and CalcPrivateDeviceSize is the hosted driver's own, with no front record
            // behind the device block.
            CHECK(o.funcs.pfnCalcPrivateDeviceSize != nullptr, "no CalcPrivateDeviceSize");
            D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs = {};
            sizeArgs.Interface = D3D10_0_DDI_INTERFACE_VERSION;
            sizeArgs.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
            const SIZE_T size = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &sizeArgs);
            CHECK(fakeSize && size == fakeSize(), "device size %Iu, expected the hosted driver's own", (size_t)size);
            return;
        }
        CHECK(o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetCaps, "the 10_2 table is incomplete");
        if (!o.funcs.pfnGetSupportedVersions || !o.funcs.pfnGetCaps) return;
        UINT32 count = 0;
        CHECK(o.funcs.pfnGetSupportedVersions(o.adapter, &count, nullptr) == S_OK, "the count query failed");
        const UINT32 hostedCount = real ? 3 : 2;
        const UINT32 added = on ? (wddm13 ? 2u : 1u) : 0u;
        CHECK(count == hostedCount + added, "%u versions, expected %u", count, hostedCount + added);
        UINT64 versions[8] = {};
        UINT32 n = 1;
        CHECK(o.funcs.pfnGetSupportedVersions(o.adapter, &n, versions) == E_OUTOFMEMORY,
              "a one-entry array was not refused");
        n = ARRAYSIZE(versions);
        CHECK(o.funcs.pfnGetSupportedVersions(o.adapter, &n, versions) == S_OK, "the fill query failed");
        CHECK(n == count, "the fill query wrote %u entries, the count query said %u", n, count);
        if (on && n >= added) {
            const UINT32 at = n - added;
            CHECK(versions[at] == D3D11_1_DDI_SUPPORTED, "the appended version is %016llx, expected %016llx",
                  (unsigned long long)versions[at], (unsigned long long)D3D11_1_DDI_SUPPORTED);
            for (UINT32 i = 0; i < at; ++i)
                CHECK(versions[i] != D3D11_1_DDI_SUPPORTED, "the hosted list already held D3D11_1");
            if (wddm13)
                CHECK(versions[n - 1] == D3DWDDM1_3_DDI_SUPPORTED, "the last version is %016llx, expected %016llx",
                      (unsigned long long)versions[n - 1], (unsigned long long)D3DWDDM1_3_DDI_SUPPORTED);
            for (UINT32 i = 0; i < n; ++i)
                CHECK(wddm13 ? (i == n - 1) == (versions[i] == D3DWDDM1_3_DDI_SUPPORTED)
                             : versions[i] != D3DWDDM1_3_DDI_SUPPORTED,
                      "WDDM 1.3 is at entry %u of %u, but FrontWddm13 is %s", i, n, wddm13 ? "1" : "not 1");
            // The adapter open names the level it decided, once, in the front log.
            if (noKey) return;
            const std::string installLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                                   std::to_wstring(GetCurrentProcessId()) + L".log");
            const char *wantLevel = s == "front-wddm13" ? "wddm13=on level=wddm1_3"
                                    : s == "front-wddm13-zero" || s == "front-wddm13-wrong-type"
                                        ? "wddm13=off level=d3d11_1"
                                        : "wddm13=follow level=d3d11_1";
            CHECK(Has(installLog, wantLevel), "the install line has no %s: %s", wantLevel, installLog.c_str());
            // The hosted overlay present was resolved exactly when the hosted module exports it: the double does,
            // and the real hosted UMD does from the BD-223 Mesa change on.
            const bool exportsMpo = GetProcAddress(hosted, "Bc250PresentMultiplaneOverlay") != nullptr;
            const char *wantMpo = exportsMpo ? "hosted_mpo=1" : "hosted_mpo=0";
            CHECK(Has(installLog, wantMpo) && (real || exportsMpo), "the install line has no %s: %s", wantMpo,
                  installLog.c_str());
        } else {
            for (UINT32 i = 0; i < n; ++i)
                CHECK(versions[i] != D3D11_1_DDI_SUPPORTED, "D3D11_1 is offered although the front is off");
        }

        // The caps the front answers itself, and the ones it forwards.
        D3D11DDI_3DPIPELINESUPPORT_CAPS pipeline = {0xFFFFFFFF};
        D3D10_2DDIARG_GETCAPS caps = {};
        caps.Type = D3D11DDICAPS_3DPIPELINESUPPORT;
        caps.pData = &pipeline;
        caps.DataSize = sizeof(pipeline);
        CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK, "3DPIPELINESUPPORT failed");
        if (on) {
            CHECK(pipeline.Caps == D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0),
                  "3DPIPELINESUPPORT = %08x, expected only level 10_0", pipeline.Caps);
            D3D11DDI_THREADING_CAPS threading = {0xFFFFFFFF};
            caps.Type = D3D11DDICAPS_THREADING;
            caps.pData = &threading;
            caps.DataSize = sizeof(threading);
            CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK && threading.Caps == 0,
                  "THREADING = %08x, expected 0 (no command lists, no deferred contexts)", threading.Caps);
            D3D11_1DDI_D3D11_OPTIONS_DATA options = {TRUE, TRUE};
            caps.Type = D3D11_1DDICAPS_D3D11_OPTIONS;
            caps.pData = &options;
            caps.DataSize = sizeof(options);
            CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK && !options.OutputMergerLogicOp &&
                  !options.AssignDebugBinarySupport, "D3D11_OPTIONS is not zeroed");
            // A buffer of another size is a different runtime's view of the structure: refused, never
            // half-written.
            caps.DataSize = sizeof(options) + 4;
            CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == E_INVALIDARG, "a caps buffer of the wrong size");
            // The two WDDM 1.3 types: no tiled resources (D3D11_OPTIONS1) and no markers (MARKER, NONE = 0). The
            // front answers them by name since BD-223, and the answer is still a zero, so a runtime that asks
            // them of a D3D11_1 device reads what it read before.
            UINT32 unknown = 0xFFFFFFFF;
            caps.Type = (D3D10_2DDICAPS_TYPE)136; // D3DWDDM1_3DDICAPS_D3D11_OPTIONS1
            caps.pData = &unknown;
            caps.DataSize = sizeof(unknown);
            CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK, "D3D11_OPTIONS1 was refused");
            CHECK(unknown == 0, "D3D11_OPTIONS1 publishes a tiled-resources tier");
            // And it is answered by the front, not forwarded: the hosted driver's GetCaps sees nothing.
            if (record && recordReset && !real) {
                recordReset();
                unknown = 0xFFFFFFFF;
                caps.Type = (D3D10_2DDICAPS_TYPE)137;
                CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK && unknown == 0,
                      "MARKER was refused or is not NONE");
                CHECK(!strstr(record(), "get-caps type=137"),
                      "a WDDM 1.3 caps type reached the hosted driver: %s", record());
            }
            // A legacy type still goes to the hosted driver, whose zeroing answer is the right one for it.
            if (record && recordReset && !real) {
                recordReset();
                caps.Type = (D3D10_2DDICAPS_TYPE)1;
                CHECK(o.funcs.pfnGetCaps(o.adapter, &caps) == S_OK, "a legacy caps type was refused");
                CHECK(strstr(record(), "get-caps type=1") != nullptr,
                      "a legacy caps type did not reach the hosted driver: %s", record());
            }
        }
        // The blocker of the DDI review, as a scenario: the runtime creates a D3D10.0 device from the list the
        // front appended to. The front must forward that create untouched. If it fills its 11.1 shapes into the
        // runtime's 101-entry table and 7-entry DXGI block instead, it writes 432 and 64 bytes past them and
        // answers S_OK, inside dwm.exe. The two tables here are oversized with a guard pattern, so an overrun
        // is caught by name instead of by a heap crash somewhere else.
        if (s.rfind("front-wddm13", 0) == 0) {
            FrontWddm13Checks(o, wddm13, record, recordReset, fakeSize);
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            return;
        }
        if (s == "front-d3d10-interface") {
            if (!record || !recordReset || !fakeSize || !fakeFuncs) return;
            void *const guard = (void *)(UINT_PTR)0x6A6A6A6A;
            const unsigned deviceSlots = (unsigned)(sizeof(D3D10DDI_DEVICEFUNCS) / sizeof(void *));
            const unsigned dxgiSlots = (unsigned)(sizeof(DXGI_DDI_BASE_FUNCTIONS) / sizeof(void *));
            std::vector<void *> table(deviceSlots + 64, guard);
            std::vector<void *> dxgiTable(dxgiSlots + 16, guard);
            D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs10 = {};
            sizeArgs10.Interface = D3D10_0_DDI_INTERFACE_VERSION;
            sizeArgs10.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
            const SIZE_T size10 = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &sizeArgs10);
            CHECK(fakeSize && size10 == fakeSize(),
                  "a D3D10.0 private device size is %Iu, expected the hosted driver's own %Iu", (size_t)size10,
                  (size_t)(fakeSize ? fakeSize() : 0));
            // The block is bigger than the hosted driver asked for, with a pattern behind it: a front record
            // written for a device the front does not front would show up there.
            std::vector<BYTE> block(size10 + 512, 0x3C);
            D3D10DDI_CORELAYER_DEVICECALLBACKS um10 = {};
            PFND3D10DDI_RETRIEVESUBOBJECT retrieve10 = nullptr;
            D3D10DDIARG_CREATEDEVICE create10 = {};
            create10.hRTDevice.handle = (HANDLE)(UINT_PTR)0x7A7B;
            create10.Interface = D3D10_0_DDI_INTERFACE_VERSION;
            create10.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
            create10.pDeviceFuncs = (D3D10DDI_DEVICEFUNCS *)table.data();
            create10.hDrvDevice.pDrvPrivate = block.data();
            create10.DXGIBaseDDI.pDXGIDDIBaseFunctions = (DXGI_DDI_BASE_FUNCTIONS *)dxgiTable.data();
            create10.pUMCallbacks = &um10;
            create10.ppfnRetrieveSubObject = &retrieve10;
            recordReset();
            const HRESULT hr10 = o.funcs.pfnCreateDevice(o.adapter, &create10);
            CHECK(hr10 == DXGI_STATUS_NO_REDIRECTION, "a D3D10.0 create answered %08lx", hr10);
            CHECK(strstr(record(), "create-device\n") != nullptr,
                  "the hosted CreateDevice was not reached: %s", record());
            CHECK(!strstr(record(), "create-device-wrong-interface"),
                  "the front rewrote Interface on a create it must forward: %s", record());
            unsigned past = 0;
            for (unsigned i = deviceSlots; i < table.size(); ++i) if (table[i] != guard) ++past;
            CHECK(past == 0, "%u slots past D3D10DDI_DEVICEFUNCS were written (%u bytes)", past,
                  (unsigned)(past * sizeof(void *)));
            unsigned pastDxgi = 0;
            for (unsigned i = dxgiSlots; i < dxgiTable.size(); ++i) if (dxgiTable[i] != guard) ++pastDxgi;
            CHECK(pastDxgi == 0, "%u slots past DXGI_DDI_BASE_FUNCTIONS were written (%u bytes)", pastDxgi,
                  (unsigned)(pastDxgi * sizeof(void *)));
            // The hosted driver's own table reached the runtime, entry for entry.
            D3D10DDI_DEVICEFUNCS hosted10;
            fakeFuncs(&hosted10);
            unsigned wrong = 0;
            for (unsigned i = 0; i < deviceSlots; ++i)
                if (table[i] != *((void **)&hosted10 + i)) ++wrong;
            CHECK(wrong == 0, "%u of the %u D3D10.0 device entries are not the hosted driver's own", wrong,
                  deviceSlots);
            // And no front record behind the hosted block: the pattern is untouched from the hosted size on.
            unsigned behind = 0;
            for (SIZE_T i = size10; i < block.size(); ++i) if (block[i] != 0x3C) ++behind;
            CHECK(behind == 0, "%u bytes behind the hosted device block were written", behind);
            const std::string log10 = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                              std::to_wstring(GetCurrentProcessId()) + L".log");
            CHECK(Has(log10, "create_device forwarded interface="),
                  "the front log does not name the forwarded create: %s", log10.c_str());
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            return;
        }
        if (real) {
            // The front over the REAL hosted UMD, through its device create. Everything below this line used
            // to be checked against fake-hosted.dll alone, which was written to match one reading of the Mesa
            // frontend's Device.cpp: the hosted private size, the 101 entries it fills, how many DXGI entries
            // it really writes and what it returns. This is a host-side call and needs no lab.
            D3D10DDIARG_CALCPRIVATEDEVICESIZE realSize = {};
            realSize.Interface = D3D11_1_DDI_INTERFACE_VERSION;
            realSize.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
            const SIZE_T frontSize = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &realSize);
            CHECK(frontSize > sizeof(bc250front::Device),
                  "the front's private device size over the real hosted UMD is %Iu", (size_t)frontSize);
            printf("  real hosted UMD: front private device size %Iu (the front's record is %Iu)\n", (size_t)frontSize,
                   sizeof(bc250front::Device));
            fflush(stdout);
            // The device create against the REAL hosted UMD needs the GPU: the Mesa frontend's CreateDevice
            // builds a gallium screen over the Vulkan ICD, and on this development host (placeholder ICD, no
            // BC-250) it faults inside the hosted driver before the front sees anything. Measured, not
            // assumed: with the create wired below the scenario died with 0xC0000005 while the same adapter's
            // CalcPrivateDeviceSize answered 10544. So the create is opt-in and runs where a GPU is, and the
            // host gate checks the arithmetic that needs no device.
            const bool realCreate = GetEnvironmentVariableW(L"BC250_ROUTER_REAL_CREATE_DEVICE", nullptr, 0) != 0;
            if (!realCreate)
                printf("  real hosted UMD: CreateDevice not driven here (set BC250_ROUTER_REAL_CREATE_DEVICE "
                       "on a host with the GPU and our KMD)\n");
            if (frontSize && realCreate) {
                void *const guard = (void *)(UINT_PTR)0x6B6B6B6B;
                const unsigned deviceSlots = (unsigned)(sizeof(D3D11_1DDI_DEVICEFUNCS) / sizeof(void *));
                const unsigned dxgiSlots = (unsigned)(sizeof(DXGI1_2_DDI_BASE_FUNCTIONS) / sizeof(void *));
                std::vector<void *> table(deviceSlots + 32, nullptr);
                std::vector<void *> dxgiTable(dxgiSlots + 16, nullptr);
                for (unsigned i = deviceSlots; i < table.size(); ++i) table[i] = guard;
                for (unsigned i = dxgiSlots; i < dxgiTable.size(); ++i) dxgiTable[i] = guard;
                std::vector<BYTE> block(frontSize + 256, 0x2E);
                D3D10DDI_CORELAYER_DEVICECALLBACKS um = {};
                PFND3D10DDI_RETRIEVESUBOBJECT retrieve = nullptr;
                D3D10DDIARG_CREATEDEVICE create = {};
                create.hRTDevice.handle = (HANDLE)(UINT_PTR)0x7A7C;
                create.Interface = D3D11_1_DDI_INTERFACE_VERSION;
                create.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
                create.p11_1DeviceFuncs = (D3D11_1DDI_DEVICEFUNCS *)table.data();
                create.hDrvDevice.pDrvPrivate = block.data();
                create.DXGIBaseDDI.pDXGIDDIBaseFunctions3 = (DXGI1_2_DDI_BASE_FUNCTIONS *)dxgiTable.data();
                create.pUMCallbacks = &um;
                create.ppfnRetrieveSubObject = &retrieve;
                printf("  real hosted UMD: calling CreateDevice\n");
                fflush(stdout);
                const HRESULT realHr = o.funcs.pfnCreateDevice(o.adapter, &create);
                printf("  real hosted UMD: CreateDevice hr=%08lx\n", (unsigned long)realHr);
                fflush(stdout);
                unsigned past = 0, pastDxgi = 0;
                for (unsigned i = deviceSlots; i < table.size(); ++i) if (table[i] != guard) ++past;
                for (unsigned i = dxgiSlots; i < dxgiTable.size(); ++i) if (dxgiTable[i] != guard) ++pastDxgi;
                CHECK(past == 0 && pastDxgi == 0, "%u device and %u DXGI slots past the runtime's tables were "
                      "written over the real hosted UMD", past, pastDxgi);
                unsigned behind = 0;
                for (SIZE_T i = frontSize; i < block.size(); ++i) if (block[i] != 0x2E) ++behind;
                CHECK(behind == 0, "%u bytes behind the front's device block were written", behind);
                if (SUCCEEDED(realHr)) {
                    // A success the lab will see: every published slot must be filled, and how many DXGI
                    // entries the real frontend wrote is the assumption the front's slot-7 rule rests on.
                    unsigned nulls = 0, dxgiNulls = 0, dxgiHosted = 0;
                    for (unsigned i = 0; i < deviceSlots; ++i) if (!table[i]) ++nulls;
                    for (unsigned i = 0; i < dxgiSlots; ++i) if (!dxgiTable[i]) ++dxgiNulls;
                    for (unsigned i = 0; i < 8; ++i) if (dxgiTable[i]) ++dxgiHosted;
                    CHECK(nulls == 0, "%u of the %u device entries are null over the real hosted UMD", nulls,
                          deviceSlots);
                    CHECK(dxgiNulls == 0, "%u DXGI entries are null over the real hosted UMD", dxgiNulls);
                    printf("  real hosted UMD: %u of the first 8 DXGI slots are filled\n", dxgiHosted);
                    D3D11_1DDI_DEVICEFUNCS *funcs = (D3D11_1DDI_DEVICEFUNCS *)table.data();
                    if (funcs->pfnDestroyDevice) funcs->pfnDestroyDevice(create.hDrvDevice);
                } else {
                    // A failure is a legitimate outcome on a host with no GPU: what the scenario then proves
                    // is that the front hands the hosted code back and writes nothing outside the buffers,
                    // which the three checks above have already done.
                    printf("  real hosted UMD: CreateDevice failed with %08lx, which this host may do\n",
                           (unsigned long)realHr);
                }
            }
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            return;
        }
        if (!on || !record || !recordReset || !fakeSize || !fakeFuncs) {
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            return;
        }

        // The device. The front's record goes AFTER the hosted driver's block, so the size grows and the
        // hosted block survives untouched.
        recordReset();
        D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs = {};
        sizeArgs.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        sizeArgs.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
        const SIZE_T size = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &sizeArgs);
        CHECK(size > fakeSize(), "device size %Iu, the hosted driver's own is %Iu", (size_t)size, (size_t)fakeSize());
        CHECK(strstr(record(), "calc-private-device-size") != nullptr,
              "the front did not rewrite Interface to the D3D10.0 pair: %s", record());
        std::vector<BYTE> block(size, 0);
        D3D11_1DDI_DEVICEFUNCS device;
        memset(&device, 0, sizeof(device));
        DXGI1_2_DDI_BASE_FUNCTIONS dxgi;
        memset(&dxgi, 0, sizeof(dxgi));
        D3D10DDI_CORELAYER_DEVICECALLBACKS um = {};
        PFND3D10DDI_RETRIEVESUBOBJECT retrieve = nullptr;
        D3D10DDIARG_CREATEDEVICE create = {};
        create.hRTDevice.handle = (HANDLE)(UINT_PTR)0x7A7A;
        create.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        create.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
        create.p11_1DeviceFuncs = &device;
        create.hDrvDevice.pDrvPrivate = block.data();
        create.DXGIBaseDDI.pDXGIDDIBaseFunctions3 = &dxgi;
        create.pUMCallbacks = &um;
        // The 3D pipeline level the runtime encodes in Flags. Level 10_0 is 0, which is the whole point: the
        // front publishes that level alone and every entry it refuses is one such a device cannot reach.
        create.Flags = 0;
        CHECK(D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(create.Flags) == D3D11DDI_3DPIPELINELEVEL_10_0,
              "Flags 0 is not pipeline level 10_0");
        create.ppfnRetrieveSubObject = &retrieve;
        recordReset();
        const HRESULT createHr = o.funcs.pfnCreateDevice(o.adapter, &create);
        // The hosted success code, not S_OK: DXGI_STATUS_NO_REDIRECTION keeps the compositor off the
        // shared-resource presentation path, which is the path this desktop was measured on.
        CHECK(createHr == DXGI_STATUS_NO_REDIRECTION, "CreateDevice hr=%08lx, expected the hosted code %08lx",
              createHr, (unsigned long)DXGI_STATUS_NO_REDIRECTION);
        CHECK(strstr(record(), "create-device\n") != nullptr, "the hosted CreateDevice was not called: %s", record());
        bool pattern = true;
        for (SIZE_T i = 0; i < fakeSize(); ++i) if (block[i] != 0x5D) pattern = false;
        CHECK(pattern, "the front overwrote the hosted driver's own device block");
        // Both published tables are complete: no slot is null and no call lands in address zero.
        unsigned nulls = 0;
        void **deviceSlots = (void **)&device;
        for (unsigned i = 0; i < sizeof(device) / sizeof(void *); ++i) if (!deviceSlots[i]) ++nulls;
        CHECK(nulls == 0, "%u of the %u device entries are null", nulls,
              (unsigned)(sizeof(device) / sizeof(void *)));
        unsigned dxgiNulls = 0;
        void **dxgiSlots = (void **)&dxgi;
        for (unsigned i = 0; i < sizeof(dxgi) / sizeof(void *); ++i) if (!dxgiSlots[i]) ++dxgiNulls;
        CHECK(dxgiNulls == 0, "%u of the %u DXGI entries are null", dxgiNulls,
              (unsigned)(sizeof(dxgi) / sizeof(void *)));
        // The hosted driver's own 7 DXGI entries came back through the union member unchanged.
        D3D10DDI_DEVICEFUNCS hostedFuncs;
        fakeFuncs(&hostedFuncs);
        CHECK((void *)device.pfnDraw == (void *)hostedFuncs.pfnDraw, "pfnDraw is not the hosted entry itself");
        CHECK((void *)device.pfnCheckDirectFlipSupport != nullptr, "pfnCheckDirectFlipSupport is null");

        // M15.14 increment 2: the TRUE answer and its controls, over surfaces the front recorded itself.
        if (s == "front-answer" || s == "front-log") {
            FrontAnswerChecks(device, create.hDrvDevice, record, recordReset);
            if (s == "front-log") FrontLogChecks(device, create.hDrvDevice);
            device.pfnDestroyDevice(create.hDrvDevice);
            if (s == "front-log") {
                // The destroy summary counts every answer of both suites under its rule: the 300 questions above
                // are pitch (250) and source-geometry (50), and the lines the change log held back are 0. The
                // TRUE answers are front-answer's three base TRUEs, three PLANE_FORMATS TRUEs (RGBA8, the
                // RGBA8 sRGB record and RGB10A2), one secondary-source (VidPnSourceId=1) TRUE, and one
                // single-source missing-pPrimaryDesc TRUE (8 total). The fourth question of the PLANE_FORMATS
                // block carried IMMEDIATE and is the one immediate-swizzle answer (audit finding K4): a revert
                // of that clause would produce 9 TRUEs.
                const std::string frontLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                                std::to_wstring(GetCurrentProcessId()) + L".log");
                const size_t at = frontLog.find("check_direct_flip summary");
                const std::string line = at == std::string::npos ? std::string()
                                                                 : frontLog.substr(at, frontLog.find('\n', at) - at);
                CHECK(Has(line, "at=destroy") && Has(line, "suppressed=0") && Has(line, "true=8 ") &&
                          Has(line, "immediate-swizzle:1") && Has(line, "source-geometry:51") &&
                          Has(line, "vidpn-source:6") && Has(line, "pitch:252"),
                      "the destroy summary: %s", line.c_str());
                // The negative check of the stale expectation: a ninth TRUE means the IMMEDIATE clause
                // regressed and counted the cross-swizzle IMMEDIATE answer as a TRUE.
                CHECK(!Has(line, "true=9 "),
                      "the stale expectation holds again: the summary counts the IMMEDIATE answer as a TRUE: %s",
                      line.c_str());
                CHECK(frontLog.find("check_direct_flip summary", at + 1) == std::string::npos,
                      "more than one summary line: %s", frontLog.c_str());
            }
            CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            return;
        }
        // The entry this increment exists for: counted, logged, answered. With no scan-out caps trailer in
        // the adapter query (this scenario's kernel driver writes the identity alone, as a start with
        // EnableDirectFlipHandshake 0 does), every answer is FALSE and the first clause says why.
        BOOL supported = TRUE;
        D3D10DDI_HRESOURCE r1, r2;
        r1.pDrvPrivate = (void *)(UINT_PTR)0x40000000;
        r2.pDrvPrivate = (void *)(UINT_PTR)0x40000100;
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, r1, r2, 0, &supported);
        CHECK(supported == FALSE, "CheckDirectFlipSupport answered TRUE with no scan-out caps trailer");
        supported = TRUE;
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, r1, r2, D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE,
                                        &supported);
        CHECK(supported == FALSE, "CheckDirectFlipSupport answered TRUE for an immediate flip");
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, r1, r2, 0, nullptr); // must not fault
        // A null or duplicated handle is `handle`; a handle the front never recorded reaches the next clause,
        // which here is `gated` (no caps trailer) with `recorded=0` beside it. The two facts print
        // differently, which is what a trial reads.
        supported = TRUE;
        D3D10DDI_HRESOURCE rNull;
        rNull.pDrvPrivate = nullptr;
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, rNull, r2, 0, &supported);
        CHECK(supported == FALSE, "a null handle answered TRUE");
        supported = TRUE;
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, r1, r1, 0, &supported);
        CHECK(supported == FALSE, "the same surface twice answered TRUE");
        const std::string frontLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                             std::to_wstring(GetCurrentProcessId()) + L".log");
        CHECK(Has(frontLog, "check_direct_flip call=1") && Has(frontLog, "answer=0") && Has(frontLog, "rule=gated") &&
                  Has(frontLog, "caps_query=00000000 caps_flags=00000000 source=0x0"),
              "the front log has no CheckDirectFlipSupport line for an unrecorded surface: %s", frontLog.c_str());
        const std::string gatedClient = "rule=gated caps_query=00000000 caps_flags=00000000 source=0x0 client=" +
                                        Ptr(0x40000000) + " recorded=0";
        CHECK(Has(frontLog, gatedClient.c_str()),
              "the line does not say that the front had no record for the surface: %s", frontLog.c_str());
        CHECK(Has(frontLog, "rule=handle"), "no line names a null or duplicated handle: %s", frontLog.c_str());
        // The DXGI side. At D3D11_1 the runtime holds pfnBlt1 and prefers it for a stretch, a convert or a
        // resolve present, so this entry is on the desktop's present path: it forwards to the hosted pfnBlt
        // for every shape, names a source rectangle it could not carry, and never refuses.
        recordReset();
        DXGI_DDI_ARG_BLT1 blt = {};
        blt.DstRight = 1920; blt.DstBottom = 1200;
        blt.SrcRight = 1920; blt.SrcBottom = 1200;
        blt.Flags.Present = 1;
        blt.Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY;
        CHECK(dxgi.pfnBlt1 != nullptr, "pfnBlt1 is null");
        CHECK(dxgi.pfnBlt1(&blt) == S_OK, "a whole-surface pfnBlt1 was refused");
        CHECK(strstr(record(), "dxgi-blt dst=0,0,1920,1200") != nullptr,
              "pfnBlt1 did not reach the hosted pfnBlt: %s", record());
        // A rotated blt: DXGI_DDI_ARG_BLT has its own Rotate field, so there is nothing to refuse.
        recordReset();
        blt.Rotate = DXGI_DDI_MODE_ROTATION_ROTATE90;
        CHECK(dxgi.pfnBlt1(&blt) == S_OK, "a rotated pfnBlt1 was refused");
        CHECK(strstr(record(), "rotate=2") != nullptr, "the rotation was not carried: %s", record());
        // A source sub-rectangle: forwarded all the same, and named once in the log.
        recordReset();
        blt.Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY;
        blt.SrcLeft = 16; blt.SrcTop = 8;
        CHECK(dxgi.pfnBlt1(&blt) == S_OK, "a sub-rectangle pfnBlt1 was refused");
        CHECK(strstr(record(), "dxgi-blt dst=0,0,1920,1200") != nullptr,
              "a sub-rectangle pfnBlt1 did not forward: %s", record());
        const std::string bltLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                           std::to_wstring(GetCurrentProcessId()) + L".log");
        CHECK(Has(bltLog, "pfnBlt1 dropped a source rectangle"),
              "the dropped source rectangle is not in the front log: %s", bltLog.c_str());
        // BD-198 + BD-223: the overlay caps over this device answer S_OK with MaxPlanes=1 and
        // NumCapabilityGroups=0 (never DXGI_ERROR_UNSUPPORTED), CheckMultiplaneOverlaySupport answers S_OK
        // with Supported=FALSE, and FilterRange answers S_OK.
        DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS overlayCaps;
        memset(&overlayCaps, 0xCC, sizeof(overlayCaps));
        overlayCaps.hDevice = (DXGI_DDI_HDEVICE)create.hDrvDevice.pDrvPrivate;
        CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&overlayCaps) == S_OK &&
                  overlayCaps.MultiplaneOverlayCaps.MaxPlanes == 1 &&
                  overlayCaps.MultiplaneOverlayCaps.NumCapabilityGroups == 0,
              "pfnGetMultiplaneOverlayCaps did not answer S_OK with 1 plane and 0 groups");
        DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT overlayCheck;
        memset(&overlayCheck, 0, sizeof(overlayCheck));
        overlayCheck.hDevice = overlayCaps.hDevice;
        overlayCheck.Supported = TRUE;
        CHECK(dxgi.pfnCheckMultiplaneOverlaySupport(&overlayCheck) == S_OK && overlayCheck.Supported == FALSE,
              "pfnCheckMultiplaneOverlaySupport did not answer S_OK with Supported=FALSE");
        CHECK(dxgi.pfnGetMultiplaneOverlayFilterRange(nullptr) == S_OK,
              "pfnGetMultiplaneOverlayFilterRange did not answer S_OK");
        const std::string mpoLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                           std::to_wstring(GetCurrentProcessId()) + L".log");
        CHECK(Has(mpoLog, "dxgi caps answer pfnGetMultiplaneOverlayCaps hr=00000000 planes=0"),
              "a DXGI caps answer did not reach the front log: %s", mpoLog.c_str());

        // What the front forwards, and what it does not. ClearView with no rectangle list is the whole-view
        // clear the D3D10.0 DDI has; with a rectangle list it cannot be expressed and is counted, not faked.
        recordReset();
        FLOAT color[4] = {0.5f, 0.25f, 0.125f, 1.0f};
        D3D10_DDI_RECT rect = {0, 0, 8, 8};
        device.pfnClearView(create.hDrvDevice, D3D10DDI_HT_RENDERTARGETVIEW, (void *)(UINT_PTR)0x50000000, color,
                            nullptr, 0);
        device.pfnClearView(create.hDrvDevice, D3D10DDI_HT_DEPTHSTENCILVIEW, (void *)(UINT_PTR)0x50000100, color,
                            nullptr, 0);
        device.pfnClearView(create.hDrvDevice, D3D10DDI_HT_RENDERTARGETVIEW, (void *)(UINT_PTR)0x50000000, color,
                            &rect, 1);
        const std::string cleared = record();
        const std::string clearRtv = "clear-rtv view=" + Ptr(0x50000000);
        const std::string clearDsv = "clear-dsv view=" + Ptr(0x50000100) + " flags=1";
        CHECK(strstr(cleared.c_str(), clearRtv.c_str()) != nullptr, "ClearView did not forward: %s",
              cleared.c_str());
        CHECK(strstr(cleared.c_str(), clearDsv.c_str()) != nullptr,
              "ClearView on a depth-stencil view did not forward: %s", cleared.c_str());
        size_t rtvs = 0;
        for (size_t at = cleared.find("clear-rtv"); at != std::string::npos; at = cleared.find("clear-rtv", at + 1))
            ++rtvs;
        CHECK(rtvs == 1, "%Iu whole-view clears forwarded, expected 1: a rectangle list must not be forwarded",
              rtvs);
        // Flush answers TRUE and reaches the hosted driver; RelocateDeviceFuncs re-fills the front's table and
        // must NOT reach it, because the hosted table never moved.
        recordReset();
        CHECK(device.pfnFlush(create.hDrvDevice, 0) == TRUE, "Flush did not answer TRUE");
        CHECK(strstr(record(), "flush") != nullptr, "Flush did not forward: %s", record());
        recordReset();
        D3D11_1DDI_DEVICEFUNCS moved;
        memset(&moved, 0, sizeof(moved));
        device.pfnRelocateDeviceFuncs(create.hDrvDevice, &moved);
        CHECK(!strstr(record(), "relocate-device-funcs"), "RelocateDeviceFuncs reached the hosted driver: %s",
              record());
        unsigned movedNulls = 0;
        void **movedSlots = (void **)&moved;
        for (unsigned i = 0; i < sizeof(moved) / sizeof(void *); ++i) if (!movedSlots[i]) ++movedNulls;
        CHECK(movedNulls == 0, "%u entries are null after RelocateDeviceFuncs", movedNulls);
        // THREADING 0 means no deferred contexts, so there are no handle sizes to report.
        UINT sizes = 0xFFFFFFFF;
        device.pfnCheckDeferredContextHandleSizes(create.hDrvDevice, &sizes, nullptr);
        CHECK(sizes == 0, "CheckDeferredContextHandleSizes reported %u handle sizes", sizes);

        recordReset();
        device.pfnDestroyDevice(create.hDrvDevice);
        CHECK(strstr(record(), "destroy-device") != nullptr, "DestroyDevice did not forward: %s", record());
        // After the device is retired the front still answers, and still answers FALSE.
        supported = TRUE;
        device.pfnCheckDirectFlipSupport(create.hDrvDevice, r1, r2, 0, &supported);
        CHECK(supported == FALSE, "a retired device answered TRUE");
        recordReset();
        CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
        CHECK(strstr(record(), "close-adapter") != nullptr, "CloseAdapter did not forward: %s", record());
    }

    else if (s == "stack-cpu-real") {
        // Router in front of the deployed CPU UMD build 4176D1DF (<layout>\cpu-real) for a non-client process.
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, CpuUmdPathName, Layout + L"\\cpu-real\\bc250d3d.dll");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && Loaded(L"cpu-real\\bc250d3d.dll") && !Loaded(L"router\\bc250d3d_zink.dll"), "hr=%08lx", o.hr);
        CHECK(o.funcs.pfnCreateDevice && o.funcs.pfnCloseAdapter && o.funcs.pfnGetCaps, "CPU UMD adapter table incomplete");
        if (o.funcs.pfnCloseAdapter) CHECK(o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
    }

    // Application policy (AppRouter) with doubles: <layout>\app holds the application double (tag 0xA0) under the
    // shell's file name. The harness itself is the application (test-router.exe), never dwm.exe or a HostedClient.
    else if (s.rfind("app-", 0) == 0) {
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        const std::wstring self = ExeBase();
        const char *entry = "OpenAdapter10_2";
        UINT_PTR expect = CpuTag102;
        std::vector<const char *> lines; // fragments the application route line must hold
        if (s == "app-absent-key") {
            // No AppRouter key: every application on the CPU UMD, the line in DesktopRouter's log directory.
            lines = {"route=cpu reason=app-mode-cpu fallback=0 gpu_hr=00000001 hr=00000000", "app_mode=cpu mode_source=key-absent gpu_source=absent cpu_source=registry"};
        } else if (s == "app-mode-absent") {
            AppBase(nullptr); SetMulti(AppKey, L"Allow", {self});
            lines = {"route=cpu reason=app-mode-cpu fallback=0", "app_mode=cpu mode_source=absent gpu_source=registry"};
        } else if (s == "app-mode-cpu") {
            AppBase(L"cpu"); SetMulti(AppKey, L"Allow", {self});
            lines = {"route=cpu reason=app-mode-cpu fallback=0", "app_mode=cpu mode_source=registry"};
        } else if (s == "app-mode-invalid") {
            AppBase(L"gpu"); SetMulti(AppKey, L"Allow", {self});
            lines = {"route=cpu reason=app-mode-invalid fallback=0", "app_mode=invalid mode_source=registry-invalid"};
        } else if (s == "app-mode-wrong-type") {
            AppBase(nullptr); SetDw(AppKey, L"Mode", 1); SetMulti(AppKey, L"Allow", {self});
            lines = {"route=cpu reason=app-mode-invalid fallback=0", "app_mode=invalid mode_source=registry-invalid"};
        } else if (s == "app-allowlist-hit") {
            AppBase(L"allowlist"); SetMulti(AppKey, L"Allow", {L"other.exe", Upper(self)});
            expect = AppTag102;
            lines = {"route=gpu reason=app-allowed fallback=0 gpu_hr=00000000 hr=00000000", "app_mode=allowlist mode_source=registry gpu_source=registry"};
        } else if (s == "app-allowlist-miss") {
            AppBase(L"allowlist"); SetMulti(AppKey, L"Allow", {L"other.exe", L"x" + self});
            lines = {"route=cpu reason=app-not-allowed fallback=0"};
        } else if (s == "app-allowlist-empty") {
            AppBase(L"allowlist");
            lines = {"route=cpu reason=app-not-allowed fallback=0"};
        } else if (s == "app-deny-wins") {
            AppBase(L"allowlist"); SetMulti(AppKey, L"Allow", {self}); SetMulti(AppKey, L"Deny", {L"other.exe", self});
            lines = {"route=cpu reason=app-denied fallback=0"};
        } else if (s == "app-gpu-default") {
            AppBase(L"GPU-Default"); SetMulti(AppKey, L"Deny", {L"other.exe"});
            expect = AppTag102;
            lines = {"route=gpu reason=app-default fallback=0 gpu_hr=00000000", "app_mode=gpu-default mode_source=registry"};
        } else if (s == "app-gpu-default-denied") {
            AppBase(L"gpu-default"); SetMulti(AppKey, L"Deny", {L"other.exe", Upper(self)});
            lines = {"route=cpu reason=app-denied fallback=0", "render_on_cpu=unset"};
        } else if (s == "app-render-on-cpu-app") {
            // The per-application graphics setting, in the application key named by the image (any case).
            AppBase(L"gpu-default");
            SetDw((std::wstring(GraphicsKey) + L"\\Applications\\" + Upper(self)).c_str(), L"RenderOnCpu", 1);
            lines = {"route=cpu reason=app-render-on-cpu fallback=0 gpu_hr=00000001", "render_on_cpu=1/application"};
        } else if (s == "app-render-on-cpu-global") {
            AppBase(L"allowlist"); SetMulti(AppKey, L"Allow", {self});
            SetDw(GraphicsKey, L"RenderOnCpu", 1);
            lines = {"route=cpu reason=app-render-on-cpu fallback=0", "render_on_cpu=1/global"};
        } else if (s == "app-render-on-cpu-app-off") {
            // An application 0 wins over a global 1.
            AppBase(L"gpu-default");
            SetDw(GraphicsKey, L"RenderOnCpu", 1);
            SetDw((std::wstring(GraphicsKey) + L"\\Applications\\" + self).c_str(), L"RenderOnCpu", 0);
            expect = AppTag102;
            lines = {"route=gpu reason=app-default fallback=0", "render_on_cpu=0/application"};
        } else if (s == "app-render-on-cpu-env") {
            // AMDGPU_WDDM_RENDER_ON_CPU=1 (scenario environment) wins over an application 0.
            AppBase(L"gpu-default");
            SetDw((std::wstring(GraphicsKey) + L"\\Applications\\" + self).c_str(), L"RenderOnCpu", 0);
            lines = {"route=cpu reason=app-render-on-cpu fallback=0", "render_on_cpu=1/environment"};
        } else if (s == "app-render-on-cpu-invalid") {
            // Out of range and of another type: ignored, the application decision stands.
            AppBase(L"gpu-default");
            SetDw(GraphicsKey, L"RenderOnCpu", 2);
            SetSz((std::wstring(GraphicsKey) + L"\\Applications\\" + self).c_str(), L"RenderOnCpu", L"1");
            expect = AppTag102;
            lines = {"route=gpu reason=app-default fallback=0", "render_on_cpu=unset"};
        } else if (s == "app-render-on-cpu-deny") {
            // The old Deny list still keeps an application on the CPU UMD with RenderOnCpu 0.
            AppBase(L"gpu-default"); SetMulti(AppKey, L"Deny", {self});
            SetDw((std::wstring(GraphicsKey) + L"\\Applications\\" + self).c_str(), L"RenderOnCpu", 0);
            lines = {"route=cpu reason=app-denied fallback=0", "render_on_cpu=0/application"};
        } else if (s == "app-dialog-host-builtin") {
            // BD-126, run from <layout>\pickerhost\PickerHost.exe: gpu-default with empty lists, the release
            // default, and the built-in default Deny list keeps the dialog host on the CPU UMD.
            CHECK(!_wcsicmp(self.c_str(), L"PickerHost.exe"), "not running as PickerHost.exe but as %ls", self.c_str());
            AppBase(L"gpu-default");
            lines = {"route=cpu reason=app-dialog-host fallback=0", "app_mode=gpu-default mode_source=registry"};
        } else if (s == "app-dialog-host-allow") {
            // The negative control for the same image: an Allow entry lifts the built-in default, so the lab can
            // put the dialog back on the GPU route (the BD-126 diagnosis step) without a new router build.
            AppBase(L"gpu-default"); SetMulti(AppKey, L"Allow", {self});
            expect = AppTag102;
            lines = {"route=gpu reason=app-default fallback=0 gpu_hr=00000000"};
        } else if (s == "app-deny-wrong-type") {
            // A Deny list that cannot be read must not widen the GPU route.
            AppBase(L"gpu-default"); SetSz(AppKey, L"Deny", L"other.exe");
            lines = {"route=cpu reason=app-mode-invalid fallback=0", "app_mode=invalid mode_source=list-invalid"};
        } else if (s == "app-allow-wrong-type") {
            AppBase(L"allowlist"); SetSz(AppKey, L"Allow", self);
            lines = {"route=cpu reason=app-mode-invalid fallback=0", "mode_source=list-invalid"};
        } else if (s == "app-gpu-umd-unset") {
            AppBase(L"gpu-default", nullptr);
            lines = {"route=cpu reason=app-default fallback=1", "gpu_source=router-directory"};
        } else if (s == "app-gpu-umd-relative") {
            AppBase(L"gpu-default", nullptr); SetSz(AppKey, GpuUmdPathName, L"amdgpu_wddm_d3d11.dll");
            lines = {"route=cpu reason=app-gpu-umd-unset fallback=0", "gpu_source=registry-invalid"};
        } else if (s == "app-gpu-umd-wrong-type") {
            AppBase(L"gpu-default", nullptr); SetDw(AppKey, GpuUmdPathName, 1);
            lines = {"route=cpu reason=app-gpu-umd-unset fallback=0", "gpu_source=registry-invalid"};
        } else if (s == "app-gpu-fails") {
            // E_UNEXPECTED here would mean the CPU double saw the failed GPU call's scribbles.
            AppBase(L"gpu-default", L"fail\\fake-fail.dll");
            lines = {"route=cpu reason=app-default fallback=1 gpu_hr=80004005 hr=00000000"};
        } else if (s == "app-gpu-missing") {
            AppBase(L"gpu-default", L"absent\\amdgpu_wddm_d3d11.dll");
            lines = {"route=cpu reason=app-default fallback=1 gpu_hr=8007", "hr=00000000"};
        } else if (s == "app-gpu-no-export") {
            AppBase(L"allowlist", L"app-noexport\\amdgpu_wddm_d3d11.dll"); SetMulti(AppKey, L"Allow", {self});
            lines = {"route=cpu reason=app-allowed fallback=1 gpu_hr=80004002 hr=00000000"};
        } else if (s == "app-d3d10-entry") {
            AppBase(L"gpu-default");
            entry = "OpenAdapter10";
            expect = CpuTag10;
            lines = {"entry=OpenAdapter10 route=cpu reason=app-d3d10-entry fallback=0"};
        } else if (s == "app-log-dir-fallback") {
            // No AppRouter RouteLogDirectory: the line goes to DesktopRouter's.
            SetSz(AppKey, L"Mode", L"gpu-default"); SetSz(AppKey, GpuUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
            expect = AppTag102;
            lines = {"route=gpu reason=app-default fallback=0"};
        } else if (s == "app-mode-toggle") {
            AppBase(L"allowlist"); SetMulti(AppKey, L"Allow", {self});
            OverrideHklm();
            HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
            Opened a = Open(r, "OpenAdapter10_2");
            SetSz(AppKey, L"Mode", L"cpu");
            Opened b = Open(r, "OpenAdapter10_2");
            SetSz(AppKey, L"Mode", L"gpu-default");
            Opened c = Open(r, "OpenAdapter10_2");
            DeleteValue(AppKey, L"Mode");
            Opened d = Open(r, "OpenAdapter10_2");
            CHECK(a.tag == AppTag102 && b.tag == CpuTag102 && c.tag == AppTag102 && d.tag == CpuTag102, "tags %llu %llu %llu %llu",
                  (unsigned long long)a.tag, (unsigned long long)b.tag, (unsigned long long)c.tag, (unsigned long long)d.tag);
            std::string log = AppLog();
            CHECK(Has(log, "reason=app-allowed") && Has(log, "reason=app-mode-cpu fallback=0 gpu_hr=00000001") &&
                  Has(log, "reason=app-default") && Has(log, "mode_source=absent"), "route log: %s", log.c_str());
            return;
        } else {
            printf("  unknown scenario\n");
            ++failures;
            return;
        }
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), entry);
        CHECK(o.hr == S_OK && o.tag == expect, "hr=%08lx tag=%llu expected %llu", o.hr, (unsigned long long)o.tag, (unsigned long long)expect);
        CHECK(!Loaded(L"router\\bc250d3d_zink.dll"), "hosted UMD loaded for an application");
        if (expect == AppTag102) CHECK(!Loaded(L"cpu\\bc250d3d.dll"), "CPU UMD loaded on the application GPU route");
        if (expect != AppTag102)
            CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "application GPU UMD loaded on a CPU decision");
        const bool desktopDir = s == "app-absent-key" || s == "app-log-dir-fallback";
        std::string log = desktopDir ? ReadAll(RouteLog(Layout + L"\\routelogs")) : AppLog();
        for (const char *l : lines) CHECK(Has(log, l), "route log lacks '%s': %s", l, log.c_str());
        CHECK(Has(log, "bc250d3d_router pid=") && !Has(log, "hosted_hr="), "not an application line: %s", log.c_str());
        if (!desktopDir) CHECK(!Exists(RouteLog(Layout + L"\\routelogs")), "application line in DesktopRouter's log directory");
    }

    // The desktop is not touched by the application policy: dwm.exe (run as <layout>\dwm\dwm.exe) and a HostedClients
    // entry keep the 5BBEB783 routes and line, whatever AppRouter says.
    else if (s == "desktop-dwm-unchanged" || s == "desktop-client-unchanged") {
        const bool dwm = s == "desktop-dwm-unchanged";
        RouterBase(!dwm); Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        AppBase(L"gpu-default"); SetMulti(AppKey, L"Allow", {L"dwm.exe", ExeBase()});
        OverrideHklm();
        if (dwm) CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened a = Open(r, "OpenAdapter10_2");
        SetDw(RouterKey, L"DwmForceCpu", 1);
        Opened b = Open(r, "OpenAdapter10_2");
        SetDw(RouterKey, L"DwmForceCpu", 0); Switches(true, false);
        Opened c = Open(r, "OpenAdapter10_2");
        CHECK(a.tag == HostedTag102 && b.tag == CpuTag102 && c.tag == CpuTag102, "tags %llu %llu %llu",
              (unsigned long long)a.tag, (unsigned long long)b.tag, (unsigned long long)c.tag);
        CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "application GPU UMD loaded for the desktop");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=hosted reason=hosted fallback=0 hosted_hr=00000000") && Has(log, "route=cpu reason=kill-switch fallback=0") &&
              Has(log, "route=cpu reason=kmd-switches-off fallback=0") && !Has(log, "app_mode=") && !Has(log, "gpu_hr="),
              "route log: %s", log.c_str());
        CHECK(!Exists(RouteLog(Layout + L"\\applogs")), "desktop line in AppRouter's log directory");
        // The record holds the last of the three desktop decisions; a test client writes none.
        if (dwm) {
            CheckRecord(BC250_DESKTOP_ROUTE_SWITCHES_OFF, S_FALSE, 3);
        } else {
            bc250_desktop_route record;
            const unsigned status = ReadRecord(&record);
            CHECK(Has(log, "record=none") && (status != BC250_DESKTOP_ROUTE_READ_OK || record.pid != GetCurrentProcessId()),
                  "a HostedClients entry wrote the record: status %u", status);
        }
    } else if (s == "protected-logonui") {
        // Run from <layout>\logonui\logonui.exe: listed in Allow, gpu-default, and the kernel driver's state holds no
        // start record: the start gate is closed, so the CPU UMD.
        RouterBase(false); Switches(true, true);
        AppBase(L"gpu-default"); SetMulti(AppKey, L"Allow", {L"logonui.exe"});
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"logonui.exe"), "not running as logonui.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "application GPU UMD loaded for logonui.exe");
        std::string log = AppLog();
        CHECK(Has(log, "route=cpu reason=app-protected-unconfirmed fallback=0") &&
              Has(log, "protected=desktop:gpu/absent,start:unreadable/") && Has(log, "latch:unread/none/") &&
              Has(log, "prov:unread/0/0/none,armed:0"),
              "route log: %s", log.c_str());
        CHECK(!LatchHas(L"Base"), "the latch base was written behind a closed start gate");
    } else if (s == "protected-confirmed" || s == "protected-lockapp" || s == "protected-consent") {
        // A confirmed start with an open desktop route: the gated image takes the application GPU UMD, its marker is
        // armed in the store and the base is taken. Another image's latch does not touch this one. The parent reads
        // the hive after this process ended: the clean exit removed the marker (RunAll, LatchAfterExit).
        const wchar_t *image = s == "protected-lockapp" ? L"lockapp.exe" : s == "protected-consent" ? L"consent.exe"
                                                                                                  : L"logonui.exe";
        ProtectedBase(true);
        SetDw(LatchKey, s == "protected-lockapp" ? L"logonui.exe" : L"lockapp.exe", 1);
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), image), "not running as %ls", image);
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        std::string log = AppLog();
        CHECK(Has(log, "route=gpu reason=app-default fallback=0 gpu_hr=00000000") &&
              Has(log, "protected=desktop:gpu/absent,start:confirmed/0/1,latch:clear/hklm/2,prov:on/0/0/none,armed:1"),
              "route log: %s", log.c_str());
        CHECK(ProvisionalSz(L"Pending").empty(), "a confirmed start wrote a provisional record");
        const std::wstring marker = std::wstring(image) + L"|" + std::to_wstring(GetCurrentProcessId());
        ULONGLONG created = 0, mine = 0;
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        mine = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CHECK(LatchQword(marker.c_str(), &created) && created == mine, "marker %ls: %llu, process %llu", marker.c_str(),
              (unsigned long long)created, (unsigned long long)mine);
        CHECK(LatchDword(L"Base") == 2, "base %ld", LatchDword(L"Base"));
        // A second open in the same process sees its own live marker: still the GPU UMD, no fault.
        Opened o2 = Open(GetModuleHandleW((Layout + L"\\router\\bc250d3d_router.dll").c_str()), "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == AppTag102 && LatchDword(image) == -1, "second open tag=%llu latch=%ld",
              (unsigned long long)o2.tag, LatchDword(image));
    } else if (s == "protected-gates") {
        // One closed gate at a time, each with its reason, then the opt-outs that apply past the gates. Every open
        // reads the registry again. The application GPU UMD is never loaded.
        ProtectedBase(false);
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        std::vector<std::string> expected;
        auto open = [&](const char *want) {
            Opened o = Open(r, "OpenAdapter10_2");
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "%s: hr=%08lx tag=%llu", want, o.hr, (unsigned long long)o.tag);
            expected.push_back(want);
        };
        open("route=cpu reason=app-protected-unconfirmed fallback=0");   // no start record
        SetDw(KmdKey, L"UnconfirmedStarts", 1); SetDw(KmdKey, L"GuardBoot.Confirmed", 1);
        open("route=cpu reason=app-protected-unconfirmed fallback=0");   // a start not confirmed yet
        SetDw(KmdKey, L"UnconfirmedStarts", 0); DeleteValue(KmdKey, L"GuardBoot.Confirmed");
        open("route=cpu reason=app-protected-unconfirmed fallback=0");   // no confirmation in this boot
        SetSz(KmdKey, L"GuardBoot.Confirmed", L"1");
        open("route=cpu reason=app-protected-unconfirmed fallback=0");   // a mark of the wrong kind
        SetDw(KmdKey, L"GuardBoot.Confirmed", 1); SetDw(RouterKey, L"DwmForceCpu", 1);
        open("route=cpu reason=app-protected-desktop-cpu fallback=0");   // the desktop kill switch
        SetDw(RouterKey, L"DwmForceCpu", 0); Latched(0x301);
        open("route=cpu reason=app-protected-desktop-cpu fallback=0");   // interop closed at this start
        Latched(0x303); SetDw(AppKey, L"ProtectedGpu", 0);
        open("route=cpu reason=app-protected fallback=0");               // the bisect switch
        SetSz(AppKey, L"ProtectedGpu", L"1");
        open("route=cpu reason=app-protected fallback=0");               // a switch of the wrong kind is off
        SetDw(AppKey, L"ProtectedGpu", 2);
        open("route=cpu reason=app-protected fallback=0");               // a value other than 1 is off
        CHECK(!LatchHas(L"Base"), "the latch base was written behind a closed gate");
        SetDw(AppKey, L"ProtectedGpu", 1); SetDw(GraphicsKey, L"RenderOnCpu", 1);
        open("route=cpu reason=app-render-on-cpu fallback=0");           // the global graphics setting
        DeleteValue(GraphicsKey, L"RenderOnCpu"); SetMulti(AppKey, L"Deny", {L"LOGONUI.EXE"});
        open("route=cpu reason=app-denied fallback=0");                  // a Deny entry
        DeleteValue(AppKey, L"Deny"); SetSz(AppKey, L"Mode", L"allowlist");
        open("route=cpu reason=app-not-allowed fallback=0");             // allowlist without an entry
        SetSz(AppKey, L"Mode", L"cpu");
        open("route=cpu reason=app-mode-cpu fallback=0");                // the application kill switch
        CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "application GPU UMD loaded");
        std::string log = AppLog();
        size_t at = 0;
        for (const std::string &want : expected) {
            const size_t found = log.find(want, at);
            CHECK(found != std::string::npos, "missing in order: %s\nlog: %s", want.c_str(), log.c_str());
            if (found != std::string::npos) at = found + want.size();
        }
        CHECK(Has(log, "protected=off"), "route log: %s", log.c_str());
        CHECK(!LatchHas((L"logonui.exe|" + std::to_wstring(GetCurrentProcessId())).c_str()), "a CPU route armed a marker");
    } else if (s == "protected-latch-dead" || s == "protected-latch-reused" || s == "protected-latch-set" ||
               s == "protected-latch-reset") {
        // A latch that is not clear: the CPU UMD with its reason.
        ProtectedBase(true);
        std::wstring stale;
        if (s == "protected-latch-dead") {
            // A real process that ended: its id is free and its marker was never removed.
            ULONGLONG created = 0;
            const DWORD pid = ExitedProcess(&created);
            CHECK(pid != 0, "no exited process");
            stale = L"logonui.exe|" + std::to_wstring(pid);
            SetQw(LatchKey, stale.c_str(), created);
        } else if (s == "protected-latch-reused") {
            // This process's id with another creation time: the id was used again after the marked process ended.
            stale = L"logonui.exe|" + std::to_wstring(GetCurrentProcessId());
            SetQw(LatchKey, stale.c_str(), 1);
        } else if (s == "protected-latch-set") {
            SetDw(LatchKey, L"logonui.exe", 1);
        } else {
            SetDw(LatchKey, L"Base", 1); // AdapterRestarts is 2: one adapter restart after the base
        }
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "application GPU UMD loaded");
        std::string log = AppLog();
        const char *want = s == "protected-latch-reset" ? "route=cpu reason=app-protected-reset fallback=0"
                                                         : "route=cpu reason=app-protected-faulted fallback=0";
        CHECK(Has(log, want) && Has(log, "armed:0"), "route log: %s", log.c_str());
        if (!stale.empty()) CHECK(!LatchHas(stale.c_str()) && LatchDword(L"logonui.exe") == 1, "stale marker kept or no latch");
        if (s == "protected-latch-reset") CHECK(LatchDword(L"logonui.exe") == -1, "a reset wrote the image latch");
    } else if (s == "protected-winlogon") {
        // winlogon.exe never takes the GPU UMD, with every gate open and an Allow entry.
        ProtectedBase(true);
        SetMulti(AppKey, L"Allow", {L"winlogon.exe"});
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = AppLog();
        CHECK(Has(log, "route=cpu reason=app-protected fallback=0") && Has(log, "protected=never"), "route log: %s",
              log.c_str());
    } else if (s == "protected-gpu-fails") {
        // The GPU open fails: the CPU UMD (fallback=1), and the marker goes, so that the later exit is no fault.
        ProtectedBase(true);
        AppBase(nullptr, L"fail\\fake-fail.dll");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        std::string log = AppLog();
        CHECK(Has(log, "route=cpu reason=app-default fallback=1") && Has(log, "armed:1"), "route log: %s", log.c_str());
        CHECK(!LatchHas((L"logonui.exe|" + std::to_wstring(GetCurrentProcessId())).c_str()), "marker kept after fallback");
    } else if (s == "protected-provisional") {
        // The sign-in screen of a cold boot: UnconfirmedStarts 1 and no confirmation yet. The GPU UMD, with the
        // record on the disk and the mark of this boot written before the GPU open, and the latch armed. A second
        // open of the same boot keeps the record as it is.
        ProtectedBase(false);
        ProvisionalStart();
        OverrideHklm();
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!_wcsicmp(ProvisionalSz(L"Pending").c_str(), AppGpuPath().c_str()) && LatchDword(L"Provisional") == 1 &&
              LatchDword(L"Base") == 2, "record pending=%ls mark=%ld base=%ld", ProvisionalSz(L"Pending").c_str(),
              LatchDword(L"Provisional"), LatchDword(L"Base"));
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == AppTag102, "second open tag=%llu", (unsigned long long)o2.tag);
        std::string log = AppLog();
        CHECK(Has(log, "route=gpu reason=app-default fallback=0 gpu_hr=00000000") &&
              Has(log, "protected=desktop:gpu/absent,start:provisional/1/0,latch:clear/hklm/2,prov:on/0/0/written,armed:1") &&
              Has(log, "prov:on/0/0/kept,armed:1"), "route log: %s", log.c_str());
    } else if (s == "protected-provisional-off" || s == "protected-provisional-set-off" ||
               s == "protected-provisional-cleared" || s == "protected-provisional-confirmed") {
        // What a decision does with a record that an earlier boot left (no mark of this boot).
        ProtectedBase(false);
        HMODULE r = nullptr;
        std::string log;
        if (s == "protected-provisional-off") {
            // Off names this GPU UMD: the provisional route stays off, the latch is not read.
            ProvisionalStart();
            SetSz(ProvisionalKey, L"Off", AppGpuPath());
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            log = AppLog();
            CHECK(Has(log, "route=cpu reason=app-protected-provisional-off fallback=0") &&
                  Has(log, "start:provisional/1/0,latch:unread/none/2,prov:off/1/0/none,armed:0"), "route log: %s", log.c_str());
            CHECK(!LatchHas(L"Base") && ProvisionalSz(L"Pending").empty(), "a closed provisional gate wrote the latch");
            // Off of another GPU UMD path (an earlier package) does not close the route.
            SetSz(ProvisionalKey, L"Off", Layout + L"\\old-package\\amdgpu_wddm_d3d11.dll");
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == AppTag102, "Off of another path: tag=%llu", (unsigned long long)o2.tag);
        } else if (s == "protected-provisional-set-off") {
            // An earlier boot took the provisional route and its start was never confirmed: this start reads 2.
            ProvisionalStart(2);
            SetSz(ProvisionalKey, L"Pending", AppGpuPath());
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            CHECK(!_wcsicmp(ProvisionalSz(L"Off").c_str(), AppGpuPath().c_str()) && ProvisionalSz(L"Pending").empty(),
                  "off=%ls pending=%ls", ProvisionalSz(L"Off").c_str(), ProvisionalSz(L"Pending").c_str());
            // The next boot after a confirmed one (count 1) keeps the provisional route off for that GPU UMD.
            SetDw(KmdKey, L"UnconfirmedStarts", 1);
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == CpuTag102, "provisional after set-off: tag=%llu", (unsigned long long)o2.tag);
            // A confirmed start is not touched by Off: the GPU UMD.
            SetDw(KmdKey, L"UnconfirmedStarts", 0); SetDw(KmdKey, L"GuardBoot.Confirmed", 1);
            Opened o3 = Open(r, "OpenAdapter10_2");
            CHECK(o3.tag == AppTag102, "confirmed with Off: tag=%llu", (unsigned long long)o3.tag);
            log = AppLog();
            CHECK(Has(log, "route=cpu reason=app-protected-unconfirmed fallback=0") &&
                  Has(log, "start:unconfirmed/2/0,latch:unread/none/2,prov:off/1/0/set-off,armed:0") &&
                  Has(log, "route=cpu reason=app-protected-provisional-off fallback=0") &&
                  Has(log, "start:confirmed/0/1,latch:clear/hklm/2,prov:off/1/1/none,armed:1"), "route log: %s", log.c_str());
        } else if (s == "protected-provisional-cleared") {
            // Pending of an earlier boot and count 1: the start before this one was confirmed. Pending goes, and this
            // decision writes its own.
            ProvisionalStart();
            SetSz(ProvisionalKey, L"Pending", Layout + L"\\old-package\\amdgpu_wddm_d3d11.dll");
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.tag == AppTag102, "tag=%llu", (unsigned long long)o.tag);
            CHECK(!_wcsicmp(ProvisionalSz(L"Pending").c_str(), AppGpuPath().c_str()) && ProvisionalSz(L"Off").empty() &&
                  LatchDword(L"Provisional") == 1, "pending=%ls off=%ls", ProvisionalSz(L"Pending").c_str(),
                  ProvisionalSz(L"Off").c_str());
            log = AppLog();
            CHECK(Has(log, "start:provisional/1/0,latch:clear/hklm/2,prov:on/0/0/written,armed:1"), "route log: %s", log.c_str());
        } else {
            // Pending of this boot (the mark is there) and then the confirmation: the confirmed decision removes it.
            ProvisionalStart();
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.tag == AppTag102 && !ProvisionalSz(L"Pending").empty(), "provisional tag=%llu", (unsigned long long)o.tag);
            SetDw(KmdKey, L"UnconfirmedStarts", 0); SetDw(KmdKey, L"GuardBoot.Confirmed", 1);
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == AppTag102 && ProvisionalSz(L"Pending").empty() && ProvisionalSz(L"Off").empty(),
                  "confirmed tag=%llu pending=%ls", (unsigned long long)o2.tag, ProvisionalSz(L"Pending").c_str());
            // A runtime restart in an unconfirmed boot (count 2) with Pending of this boot: no Off.
            SetDw(KmdKey, L"UnconfirmedStarts", 1); DeleteValue(KmdKey, L"GuardBoot.Confirmed");
            Opened o3 = Open(r, "OpenAdapter10_2");
            SetDw(KmdKey, L"UnconfirmedStarts", 2);
            Opened o4 = Open(r, "OpenAdapter10_2");
            CHECK(o3.tag == AppTag102 && o4.tag == CpuTag102 && ProvisionalSz(L"Off").empty() &&
                  !ProvisionalSz(L"Pending").empty(), "restart in the boot: tags %llu %llu off=%ls",
                  (unsigned long long)o3.tag, (unsigned long long)o4.tag, ProvisionalSz(L"Off").c_str());
            log = AppLog();
            CHECK(Has(log, "start:confirmed/0/1,latch:clear/hklm/2,prov:on/0/0/cleared,armed:1") &&
                  Has(log, "start:unconfirmed/2/0,latch:unread/none/2,prov:on/0/0/none,armed:0"), "route log: %s", log.c_str());
        }
        (void)r;
    } else if (s == "protected-provisional-retry" || s == "protected-provisional-retry-ok" ||
               s == "protected-provisional-retry-fail") {
        // The bounded retry of an Off path (router-provisional.h): one retry after ProvisionalRetryAfter (5) boots
        // that followed a confirmed start, Off goes when the retry is confirmed, and a failed retry is permanent.
        ProtectedBase(false);
        HMODULE r = nullptr;
        std::string log;
        if (s == "protected-provisional-retry") {
            // Off written at Boots 10. Boot 14 (four boots later): still off. Boot 15: the one retry, Pending written.
            ProvisionalStart();
            OffRecord(1, 10, 13);
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.tag == CpuTag102 && ProvisionalDword(L"Boots") == 14 && ProvisionalSz(L"Pending").empty(),
                  "boot 14: tag=%llu boots=%ld pending=%ls", (unsigned long long)o.tag, ProvisionalDword(L"Boots"),
                  ProvisionalSz(L"Pending").c_str());
            Opened o1 = Open(r, "OpenAdapter10_2");
            CHECK(o1.tag == CpuTag102 && ProvisionalDword(L"Boots") == 14, "boot 14 counted twice: boots=%ld",
                  ProvisionalDword(L"Boots"));
            NewBoot();
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == AppTag102 && ProvisionalDword(L"Boots") == 15 &&
                      !_wcsicmp(ProvisionalSz(L"Pending").c_str(), AppGpuPath().c_str()) &&
                      !_wcsicmp(ProvisionalSz(L"Off").c_str(), AppGpuPath().c_str()) && ProvisionalDword(L"OffCount") == 1,
                  "boot 15: tag=%llu boots=%ld pending=%ls off=%ls count=%ld", (unsigned long long)o2.tag,
                  ProvisionalDword(L"Boots"), ProvisionalSz(L"Pending").c_str(), ProvisionalSz(L"Off").c_str(),
                  ProvisionalDword(L"OffCount"));
            Opened o3 = Open(r, "OpenAdapter10_2");
            CHECK(o3.tag == AppTag102 && ProvisionalDword(L"Boots") == 15, "boot 15 second open: tag=%llu",
                  (unsigned long long)o3.tag);
            log = AppLog();
            CHECK(Has(log, "start:provisional/1/0,latch:unread/none/2,prov:off/1/4/none,armed:0") &&
                  Has(log, "route=gpu reason=app-default fallback=0") &&
                  Has(log, "start:provisional/1/0,latch:clear/hklm/2,prov:retry/1/5/written,armed:1") &&
                  Has(log, "prov:retry/1/5/kept,armed:1"), "route log: %s", log.c_str());
        } else if (s == "protected-provisional-retry-ok") {
            // The retry and then the confirmation in the same boot: Off, OffCount and OffAt go.
            ProvisionalStart();
            OffRecord(1, 0, 4);
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.tag == AppTag102 && !ProvisionalSz(L"Pending").empty(), "retry tag=%llu", (unsigned long long)o.tag);
            SetDw(KmdKey, L"UnconfirmedStarts", 0); SetDw(KmdKey, L"GuardBoot.Confirmed", 1);
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == AppTag102 && ProvisionalSz(L"Off").empty() && ProvisionalSz(L"Pending").empty() &&
                      ProvisionalDword(L"OffCount") == -1 && ProvisionalDword(L"OffAt") == -1,
                  "confirmed retry: off=%ls pending=%ls count=%ld at=%ld", ProvisionalSz(L"Off").c_str(),
                  ProvisionalSz(L"Pending").c_str(), ProvisionalDword(L"OffCount"), ProvisionalDword(L"OffAt"));
            // A retry boot with no decision after its confirmation: the next boot (count 1) finds Pending and Off of
            // the same path, clears Off and takes the provisional route again.
            OffRecord(1, 0, 5);
            SetSz(ProvisionalKey, L"Pending", AppGpuPath());
            NewBoot(); SetDw(KmdKey, L"UnconfirmedStarts", 1);
            Opened o3 = Open(r, "OpenAdapter10_2");
            CHECK(o3.tag == AppTag102 && ProvisionalSz(L"Off").empty() && ProvisionalDword(L"OffCount") == -1 &&
                      !_wcsicmp(ProvisionalSz(L"Pending").c_str(), AppGpuPath().c_str()),
                  "next boot: tag=%llu off=%ls pending=%ls", (unsigned long long)o3.tag, ProvisionalSz(L"Off").c_str(),
                  ProvisionalSz(L"Pending").c_str());
            log = AppLog();
            CHECK(Has(log, "prov:retry/1/5/written,armed:1") &&
                  Has(log, "start:confirmed/0/1,latch:clear/hklm/2,prov:on/0/0/retry-ok,armed:1") &&
                  Has(log, "start:provisional/1/0,latch:clear/hklm/2,prov:on/0/0/retry-ok+written,armed:1"),
                  "route log: %s", log.c_str());
        } else {
            // The retry boot was never confirmed: this start reads 2. OffCount 2, and no retry however many boots
            // follow. A new package path is open again, and a failure of it starts again at one.
            ProvisionalStart(2);
            OffRecord(1, 0, 5);
            SetSz(ProvisionalKey, L"Pending", AppGpuPath());
            OverrideHklm();
            Opened o = Open(r = LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
            CHECK(o.tag == CpuTag102 && !_wcsicmp(ProvisionalSz(L"Off").c_str(), AppGpuPath().c_str()) &&
                      ProvisionalDword(L"OffCount") == 2 && ProvisionalDword(L"OffAt") == 5 &&
                      ProvisionalSz(L"Pending").empty(),
                  "failed retry: tag=%llu off=%ls count=%ld at=%ld pending=%ls", (unsigned long long)o.tag,
                  ProvisionalSz(L"Off").c_str(), ProvisionalDword(L"OffCount"), ProvisionalDword(L"OffAt"),
                  ProvisionalSz(L"Pending").c_str());
            SetDw(ProvisionalKey, L"Boots", 500);
            NewBoot(); SetDw(KmdKey, L"UnconfirmedStarts", 1);
            Opened o2 = Open(r, "OpenAdapter10_2");
            CHECK(o2.tag == CpuTag102 && ProvisionalSz(L"Pending").empty(), "permanent off: tag=%llu",
                  (unsigned long long)o2.tag);
            SetSz(ProvisionalKey, L"Off", Layout + L"\\old-package\\amdgpu_wddm_d3d11.dll");
            NewBoot();
            Opened o3 = Open(r, "OpenAdapter10_2");
            CHECK(o3.tag == AppTag102, "a new package path: tag=%llu", (unsigned long long)o3.tag);
            NewBoot(); SetDw(KmdKey, L"UnconfirmedStarts", 2);
            Opened o4 = Open(r, "OpenAdapter10_2");
            CHECK(o4.tag == CpuTag102 && !_wcsicmp(ProvisionalSz(L"Off").c_str(), AppGpuPath().c_str()) &&
                      ProvisionalDword(L"OffCount") == 1,
                  "failure of the new path: tag=%llu off=%ls count=%ld", (unsigned long long)o4.tag,
                  ProvisionalSz(L"Off").c_str(), ProvisionalDword(L"OffCount"));
            log = AppLog();
            CHECK(Has(log, "start:unconfirmed/2/0,latch:unread/none/2,prov:off/2/0/set-off,armed:0") &&
                  Has(log, "route=cpu reason=app-protected-provisional-off fallback=0") &&
                  Has(log, "start:provisional/1/0,latch:unread/none/2,prov:off/2/496/none,armed:0") &&
                  Has(log, "start:provisional/1/0,latch:clear/hklm/2,prov:on/0/0/written,armed:1") &&
                  Has(log, "start:unconfirmed/2/0,latch:unread/none/2,prov:off/1/0/set-off,armed:0"),
                  "route log: %s", log.c_str());
        }
        (void)r;
    }

    // Router in front of the real DXVK shell E748418C (<layout>\app-real: shell and its config A9B498ED; the engine
    // and the ICD are loaded only at CreateDevice). The CPU UMD is the double, so a fallback shows as its tag.
    else if (s.rfind("stack-app-real", 0) == 0) {
        RouterBase(false); Switches(true, true);
        const bool noconfig = s == "stack-app-real-noconfig";
        AppBase(L"allowlist", noconfig ? L"app-real-noconfig\\amdgpu_wddm_d3d11.dll" : L"app-real\\amdgpu_wddm_d3d11.dll");
        SetMulti(AppKey, L"Allow", {ExeBase()});
        if (s == "stack-app-real-no-identity") QueryMode = Query::NoTrailer;
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        std::string log = AppLog();
        if (s == "stack-app-real") {
            CHECK(o.hr == S_OK && Loaded(L"app-real\\amdgpu_wddm_d3d11.dll") && !Loaded(L"cpu\\bc250d3d.dll"), "hr=%08lx", o.hr);
            CHECK(o.funcs.pfnCreateDevice && o.funcs.pfnCloseAdapter && o.funcs.pfnCalcPrivateDeviceSize &&
                  o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetCaps, "shell adapter table incomplete");
            // The DXVK shell sizes its query from the last trailer in driver/contract, so that a kernel
            // driver which writes a trailer only when all of it fits can reach it. CapsQuerySize accepts
            // either length where the caller may be the hosted UMD, which reads the identity alone; here
            // the caller is the shell, so the gate names the one length it must ask for.
            CHECK(QueryCalls == 1 && QuerySize == BC250_SCANOUT_CAPS_TOTAL && QueryHandle == (HANDLE)(UINT_PTR)0x5A5A,
                  "adapter query calls=%u size=%u handle=%p", QueryCalls, QuerySize, QueryHandle);
            if (o.funcs.pfnCloseAdapter) CHECK(o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
            CHECK(Has(log, "route=gpu reason=app-allowed fallback=0 gpu_hr=00000000 hr=00000000"), "route log: %s", log.c_str());
        } else if (noconfig) {
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            CHECK(QueryCalls == 0, "the shell queried the adapter without a config");
            CHECK(Has(log, "route=cpu reason=app-allowed fallback=1 gpu_hr=80070002 hr=00000000"), "route log: %s", log.c_str());
        } else {
            // A KMD without the identity trailer: the shell refuses the adapter, the application stays on the CPU UMD.
            CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
            CHECK(Has(log, "route=cpu reason=app-allowed fallback=1 gpu_hr=887a0004 hr=00000000"), "route log: %s", log.c_str());
        }
    }

    // DWM-on-DXVK routing: DesktopRouter\DwmUseDxvk (default on when absent), direct load without the D3D11_1 front,
    // 2-tier fallback (DXVK -> hosted zink -> CPU), adapter-only CreateDevice/CloseAdapter observer, and package-relative resolution.
    else if (s == "dwm-dxvk-absent") {
        SetSz(RouterKey, CpuUmdPathName, Layout + L"\\cpu\\bc250d3d.dll");
        SetDw(RouterKey, L"DwmForceCpu", 0);
        SetDw(RouterKey, L"RequireKmdSwitches", 1);
        Switches(true, true);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(HostedUmdRel) && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        if (o.funcs.pfnCloseAdapter) CHECK(o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-zero" || s == "dwm-dxvk-wrong-type") {
        RouterBase(false); Switches(true, true);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        if (s == "dwm-dxvk-zero") SetDw(RouterKey, L"DwmUseDxvk", 0);
        if (s == "dwm-dxvk-wrong-type") SetSz(RouterKey, L"DwmUseDxvk", L"1");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(HostedUmdRel) && !Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        const char *wantDxvk = s == "dwm-dxvk-wrong-type" ? "dwm_dxvk=invalid dxvk_hr=00000001"
                                                           : "dwm_dxvk=0 dxvk_hr=00000001";
        CHECK(Has(log, "route=hosted reason=hosted fallback=0 hosted_hr=00000000 hr=00000000") &&
              Has(log, "front=on record=published kmd=gpu-0 ") && Has(log, wantDxvk),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-zero-mpo") {
        // BD-198 + BD-223: DWM opt-out to legacy Zink (DwmUseDxvk=0) while the KMD scan-out caps trailer
        // advertises MPO3 (BC250_SCANOUT_CAPS_MPO). Zink must stay on D3D11_1 (no WDDM 1.3 promotion),
        // report MaxPlanes=1 / NumCapabilityGroups=0 with S_OK (never DXGI_ERROR_UNSUPPORTED), answer
        // CheckMultiplaneOverlaySupport with Supported=FALSE / S_OK, and never advertise
        // D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY.
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 0);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        ScanoutTrailer = true;
        ScanoutWidth = 1920;
        ScanoutHeight = 1200;
        ScanoutFlags = BC250_SCANOUT_CAPS_DIRECT_FLIP | BC250_SCANOUT_CAPS_MPO | BC250_SCANOUT_CAPS_MPO_PLANE1 |
                       BC250_SCANOUT_CAPS_PLANE_FORMATS | BC250_SCANOUT_CAPS_SOURCE_MODE_10BIT;
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(HostedUmdRel) && !Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "modules");
        // Must stay on D3D11_1 (no D3DWDDM1_3_DDI_SUPPORTED in the version list).
        UINT32 count = 0;
        CHECK(o.funcs.pfnGetSupportedVersions(o.adapter, &count, nullptr) == S_OK && count == 3,
              "supported version count=%u, expected 3 (hosted 2 + D3D11_1)", count);
        UINT64 versions[8] = {};
        UINT32 n = ARRAYSIZE(versions);
        CHECK(o.funcs.pfnGetSupportedVersions(o.adapter, &n, versions) == S_OK && n == 3, "fill versions");
        for (UINT32 i = 0; i < n; ++i)
            CHECK(versions[i] != D3DWDDM1_3_DDI_SUPPORTED, "Zink fallback offered WDDM 1.3 under KMD MPO3");
        // Create D3D11_1 device and verify BD-198 S_OK + MPO-inert answers under live KMD MPO trailer.
        D3D10DDIARG_CALCPRIVATEDEVICESIZE sizeArgs = {};
        sizeArgs.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        sizeArgs.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
        const SIZE_T devSize = o.funcs.pfnCalcPrivateDeviceSize(o.adapter, &sizeArgs);
        CHECK(devSize > 0, "CalcPrivateDeviceSize returned 0");
        std::vector<BYTE> block(devSize + 64, 0x33);
        D3D11_1DDI_DEVICEFUNCS dev = {};
        DXGI1_2_DDI_BASE_FUNCTIONS dxgi = {};
        D3D10DDI_CORELAYER_DEVICECALLBACKS um = {};
        PFND3D10DDI_RETRIEVESUBOBJECT retrieve = nullptr;
        D3D10DDIARG_CREATEDEVICE create = {};
        create.hRTDevice.handle = (HANDLE)(UINT_PTR)0x7B01;
        create.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        create.Version = D3D11_1_DDI_SUPPORTED & 0xFFFFFFFF;
        create.p11_1DeviceFuncs = &dev;
        create.hDrvDevice.pDrvPrivate = block.data();
        create.DXGIBaseDDI.pDXGIDDIBaseFunctions3 = &dxgi;
        create.pUMCallbacks = &um;
        create.ppfnRetrieveSubObject = &retrieve;
        const HRESULT createHr = o.funcs.pfnCreateDevice(o.adapter, &create);
        CHECK(SUCCEEDED(createHr), "D3D11_1 CreateDevice failed hr=%08lx", (unsigned long)createHr);
        if (SUCCEEDED(createHr)) {
            DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS mpoCaps;
            memset(&mpoCaps, 0xCC, sizeof(mpoCaps));
            mpoCaps.hDevice = (DXGI_DDI_HDEVICE)create.hDrvDevice.pDrvPrivate;
            CHECK(dxgi.pfnGetMultiplaneOverlayCaps(&mpoCaps) == S_OK &&
                      mpoCaps.MultiplaneOverlayCaps.MaxPlanes == 1 &&
                      mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups == 0,
                  "DwmUseDxvk=0 under KMD MPO: planes=%u groups=%u",
                  mpoCaps.MultiplaneOverlayCaps.MaxPlanes, mpoCaps.MultiplaneOverlayCaps.NumCapabilityGroups);
            DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT mpoCheck;
            memset(&mpoCheck, 0, sizeof(mpoCheck));
            mpoCheck.hDevice = mpoCaps.hDevice;
            mpoCheck.Supported = TRUE;
            CHECK(dxgi.pfnCheckMultiplaneOverlaySupport(&mpoCheck) == S_OK && mpoCheck.Supported == FALSE,
                  "DwmUseDxvk=0 CheckMultiplaneOverlaySupport did not answer S_OK + FALSE");
            CHECK(dxgi.pfnGetMultiplaneOverlayFilterRange(nullptr) == S_OK,
                  "DwmUseDxvk=0 FilterRange did not answer S_OK");
            for (DXGI_FORMAT fmt : {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                    DXGI_FORMAT_R10G10B10A2_UNORM}) {
                UINT capsBits = 0;
                dev.pfnCheckFormatSupport(create.hDrvDevice, fmt, &capsBits);
                CHECK((capsBits & D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY) == 0,
                      "DwmUseDxvk=0 advertised MULTIPLANE_OVERLAY for fmt=%u (%08x)", (unsigned)fmt, capsBits);
            }
            dev.pfnDestroyDevice(create.hDrvDevice);
        }
        if (o.funcs.pfnCloseAdapter) CHECK(o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
        const std::string frontLog = ReadAll(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" +
                                             std::to_wstring(GetCurrentProcessId()) + L".log");
        CHECK(Has(frontLog, "wddm13=follow level=d3d11_1"), "front log: %s", frontLog.c_str());
        ScanoutTrailer = false;
    } else if (s == "dwm-dxvk-on") {
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, OtherDxvkUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(HostedUmdRel) && !Loaded(L"cpu\\bc250d3d.dll") &&
              !Loaded(L"fail\\fake-fail.dll"), "modules");
        // No D3D11_1 front installed: GetSupportedVersions returns the double's own count (2), not 3 or 4.
        UINT32 count = 0;
        CHECK(o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetSupportedVersions(o.adapter, &count, nullptr) == S_OK &&
              count == 2, "versions count=%u (expected 2 without front)", count);
        CHECK(!Exists(Layout + L"\\routelogs\\front-" + ExeBase() + L"-" + std::to_wstring(GetCurrentProcessId()) +
                      L".log"), "front log created on DXVK route");
        // Observer forwards CreateDevice (preserving non-S_OK success) and CloseAdapter cleanly.
        std::vector<BYTE> devMem(512, 0);
        D3D10DDI_DEVICEFUNCS devFuncs = {};
        D3D10DDIARG_CREATEDEVICE cd = {};
        cd.Interface = D3D10_0_DDI_INTERFACE_VERSION;
        cd.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
        cd.hDrvDevice.pDrvPrivate = devMem.data();
        cd.pDeviceFuncs = &devFuncs;
        CHECK(o.funcs.pfnCreateDevice && o.funcs.pfnCreateDevice(o.adapter, &cd) == DXGI_STATUS_NO_REDIRECTION,
              "CreateDevice did not preserve DXGI_STATUS_NO_REDIRECTION");
        CHECK(o.funcs.pfnCloseAdapter && o.funcs.pfnCloseAdapter(o.adapter) == S_OK, "CloseAdapter");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_ADMITTED, "rule over GPU record");
        // Any non-zero REG_DWORD value enables DwmUseDxvk.
        SetDw(RouterKey, L"DwmUseDxvk", 2);
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == AppTag102, "DwmUseDxvk=2 hr=%08lx tag=%llu", o2.hr, (unsigned long long)o2.tag);
        if (o2.funcs.pfnCloseAdapter) CHECK(o2.funcs.pfnCloseAdapter(o2.adapter) == S_OK, "CloseAdapter 2");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-kill-switch" || s == "dwm-dxvk-switches-off") {
        RouterBase(false);
        Switches(true, s != "dwm-dxvk-switches-off");
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        if (s == "dwm-dxvk-kill-switch") SetDw(RouterKey, L"DwmForceCpu", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(!Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(HostedUmdRel), "GPU UMD loaded");
        const unsigned wantRec = s == "dwm-dxvk-kill-switch" ? BC250_DESKTOP_ROUTE_KILL_SWITCH
                                                              : BC250_DESKTOP_ROUTE_SWITCHES_OFF;
        CheckRecord(wantRec, S_FALSE, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        const char *wantReason = s == "dwm-dxvk-kill-switch" ? "route=cpu reason=kill-switch fallback=0 hosted_hr=00000001"
                                                              : "route=cpu reason=kmd-switches-off fallback=0 hosted_hr=00000001";
        CHECK(Has(log, wantReason) && Has(log, "front=unavailable record=published kmd=cpu-0 dwm_dxvk=1 dxvk_hr=00000001"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-openadapter10") {
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10");
        CHECK(o.hr == S_OK && o.tag == HostedTag10, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(HostedUmdRel) && !Loaded(L"app\\amdgpu_wddm_d3d11.dll"), "modules");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "entry=OpenAdapter10 route=hosted reason=hosted fallback=0 hosted_hr=00000000 hr=00000000") &&
              Has(log, "front=unavailable record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000001"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-hosted-client") {
        RouterBase(true); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(HostedUmdRel) && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        UINT32 count = 0;
        CHECK(o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetSupportedVersions(o.adapter, &count, nullptr) == S_OK &&
              count == 2, "versions count=%u", count);
        bc250_desktop_route record;
        const unsigned status = ReadRecord(&record);
        CHECK(status != BC250_DESKTOP_ROUTE_READ_OK || record.pid != GetCurrentProcessId(),
              "a HostedClients entry wrote the record");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=none kmd=none dwm_dxvk=1 dxvk_hr=00000000"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-ignores-approuter") {
        // DesktopRouter\DwmUseDxvk is completely independent of AppRouter (Mode=cpu, Deny, GpuUmdPath, RenderOnCpu).
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        AppBase(L"cpu", L"fail\\fake-fail.dll");
        SetMulti(AppKey, L"Deny", {L"dwm.exe"});
        SetDw(GraphicsKey, L"RenderOnCpu", 1);
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(L"fail\\fake-fail.dll") && !Loaded(HostedUmdRel),
              "modules");
        CHECK(!Exists(RouteLog(Layout + L"\\applogs")), "desktop line written to AppRouter log dir");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000") &&
              !Has(log, "app_mode="), "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-fallback-to-zink" || s == "dwm-dxvk-no-export") {
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        const std::wstring badDxvk = s == "dwm-dxvk-no-export" ? L"\\app-noexport\\amdgpu_wddm_d3d11.dll"
                                                               : L"\\fail\\fake-fail.dll";
        SetSz(RouterKey, DxvkUmdPathName, Layout + badDxvk);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        // E_UNEXPECTED would mean TryGpu did not restore *args / adapter table after the failed DXVK attempt.
        CHECK(o.hr == S_OK && o.tag == HostedTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(HostedUmdRel) && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        // Front is installed on the zink fallback: GetSupportedVersions adds D3D11_1 (2 + 1 = 3).
        UINT32 count = 0;
        CHECK(o.funcs.pfnGetSupportedVersions && o.funcs.pfnGetSupportedVersions(o.adapter, &count, nullptr) == S_OK &&
              count == 3, "zink fallback versions count=%u (expected 3 with front)", count);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        const char *wantDxvkHr = s == "dwm-dxvk-no-export" ? "dwm_dxvk=1 dxvk_hr=80004002"
                                                            : "dwm_dxvk=1 dxvk_hr=80004005";
        CHECK(Has(log, "route=hosted reason=dxvk fallback=1 hosted_hr=00000000 hr=00000000") &&
              Has(log, "front=on record=published kmd=gpu-0 ") && Has(log, wantDxvkHr),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-fallback-to-cpu") {
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        SetSz(RouterKey, HostedUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"router\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == CpuTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, E_FAIL, 1);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE, "rule over fallback record");
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=cpu reason=dxvk fallback=1 hosted_hr=80004005 hr=00000000") &&
              Has(log, "front=unavailable record=published kmd=cpu-0 dwm_dxvk=1 dxvk_hr=80004005"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-create-device-fail") {
        // Adapter-only observer in dwm.exe: an initial CreateDevice failure (before any DXVK device succeeded)
        // latches g_dwm_dxvk_device_failed, immediately reports BC250_DESKTOP_ROUTE_FALLBACK to KMD + session
        // record, and forces the next OpenAdapter10_2 to bypass DXVK -> hosted zink -> CPU.
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        QueryCalls = 0;
        Opened o1 = Open(r, "OpenAdapter10_2");
        CHECK(o1.hr == S_OK && o1.tag == AppTag102, "open1 hr=%08lx tag=%llu", o1.hr, (unsigned long long)o1.tag);
        CHECK(QueryCalls == 1, "open1 query calls=%u", QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        // Initial failing CreateDevice (g_dwm_dxvk_device_succeeded == 0) latches and publishes FALLBACK.
        D3D10DDI_DEVICEFUNCS devFuncs = {};
        D3D10DDIARG_CREATEDEVICE badCd = {};
        badCd.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        badCd.pDeviceFuncs = &devFuncs;
        CHECK(o1.funcs.pfnCreateDevice(o1.adapter, &badCd) == E_INVALIDARG, "failing CreateDevice hr");
        CHECK(QueryCalls == 2, "failing CreateDevice did not call TellCompositor (queries=%u)", QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, E_INVALIDARG, 2);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE, "rule after CreateDevice failure");
        CHECK(o1.funcs.pfnCloseAdapter(o1.adapter) == S_OK, "CloseAdapter 1");
        // Next OpenAdapter10_2 bypasses DXVK even though DwmUseDxvk is still 1, landing on hosted zink with front.
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == HostedTag102, "open2 hr=%08lx tag=%llu", o2.hr, (unsigned long long)o2.tag);
        UINT32 count = 0;
        CHECK(o2.funcs.pfnGetSupportedVersions && o2.funcs.pfnGetSupportedVersions(o2.adapter, &count, nullptr) == S_OK &&
              count == 3, "open2 zink versions count=%u (expected 3 with front)", count);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 3);
        // If hosted zink also fails after the latch, falls back to CPU.
        SetSz(RouterKey, HostedUmdPathName, Layout + L"\\fail\\fake-fail.dll");
        Opened o3 = Open(r, "OpenAdapter10_2");
        CHECK(o3.hr == S_OK && o3.tag == CpuTag102, "open3 hr=%08lx tag=%llu", o3.hr, (unsigned long long)o3.tag);
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, E_FAIL, 4);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000") &&
              Has(log, "route=hosted reason=hosted fallback=0 hosted_hr=00000000 hr=00000000") &&
              Has(log, "front=on record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000001") &&
              Has(log, "route=cpu reason=hosted fallback=1 hosted_hr=80004005 hr=00000000") &&
              Has(log, "front=unavailable record=published kmd=cpu-0 dwm_dxvk=1 dxvk_hr=00000001"),
              "route log: %s", log.c_str());
    } else if (s == "dwm-dxvk-live-device-guard") {
        // Live-device protection and double-wrap guard in DxvkObservedCreateDevice / InstallDxvkObserver:
        // (a) auxiliary E_INVALIDARG / DXGI_ERROR_UNSUPPORTED after a prior SUCCEEDED CreateDevice keeps DXVK
        //     active and does NOT report FALLBACK;
        // (b) post-success D3DDDIERR_DEVICEREMOVED still latches and reports FALLBACK;
        // (c) double-wrap guard preserves the underlying CreateDevice / CloseAdapter without recursion.
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        QueryCalls = 0;
        Opened o1 = Open(r, "OpenAdapter10_2");
        CHECK(o1.hr == S_OK && o1.tag == AppTag102 && QueryCalls == 1, "open1 hr=%08lx q=%u", o1.hr, QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        // Succeeding CreateDevice marks g_dwm_dxvk_device_succeeded = 1 without changing record/KMD.
        std::vector<BYTE> devMem(512, 0);
        D3D10DDI_DEVICEFUNCS devFuncs = {};
        D3D10DDIARG_CREATEDEVICE okCd = {};
        okCd.Interface = D3D10_0_DDI_INTERFACE_VERSION;
        okCd.Version = D3D10_0_DDI_SUPPORTED & 0xFFFFFFFF;
        okCd.hDrvDevice.pDrvPrivate = devMem.data();
        okCd.pDeviceFuncs = &devFuncs;
        CHECK(o1.funcs.pfnCreateDevice(o1.adapter, &okCd) == DXGI_STATUS_NO_REDIRECTION, "ok CreateDevice");
        CHECK(QueryCalls == 1, "ok CreateDevice sent escape");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        // (c) Double-wrap guard: OpenAdapter10_2 with already-wrapped pfnCreateDevice/pfnCloseAdapter must not
        // overwrite the stored underlying pointers with DxvkObservedCreateDevice/DxvkObservedCloseAdapter.
        {
            using Fn = HRESULT(APIENTRY *)(D3D10DDIARG_OPENADAPTER *);
            auto open102 = (Fn)GetProcAddress(r, "OpenAdapter10_2");
            CHECK(open102 != nullptr, "OpenAdapter10_2");
            D3DDDI_ADAPTERCALLBACKS cb = {};
            cb.pfnQueryAdapterInfoCb = (PFND3DDDI_QUERYADAPTERINFOCB)FakeQueryAdapterInfo;
            D3D10DDIARG_OPENADAPTER args = {};
            args.hRTAdapter.handle = (HANDLE)(UINT_PTR)0x5A5A;
            args.Interface = 0xDEAD0003u;
            args.pAdapterCallbacks = &cb;
            args.pAdapterFuncs_2 = &o1.funcs;
            CHECK(open102(&args) == S_OK, "double-wrap OpenAdapter10_2");
            CHECK(QueryCalls == 2, "double-wrap query calls=%u", QueryCalls);
            CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 2);
            // Calling CreateDevice again must still reach Fake CreateDeviceFn cleanly (no recursion).
            CHECK(o1.funcs.pfnCreateDevice(o1.adapter, &okCd) == DXGI_STATUS_NO_REDIRECTION, "post-double-wrap CreateDevice");
            CHECK(QueryCalls == 2, "post-double-wrap CreateDevice sent escape");
        }
        // (a1) Auxiliary E_INVALIDARG after a live device succeeded: no latch, no FALLBACK report.
        D3D10DDIARG_CREATEDEVICE badArgCd = {};
        badArgCd.Interface = D3D11_1_DDI_INTERFACE_VERSION;
        badArgCd.pDeviceFuncs = &devFuncs;
        CHECK(o1.funcs.pfnCreateDevice(o1.adapter, &badArgCd) == E_INVALIDARG, "aux E_INVALIDARG");
        CHECK(QueryCalls == 2, "aux E_INVALIDARG sent compositor escape (q=%u)", QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 2);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_ADMITTED, "rule after aux E_INVALIDARG");
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == AppTag102 && QueryCalls == 3, "open2 after aux E_INVALIDARG");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 3);
        // (a2) Auxiliary DXGI_ERROR_UNSUPPORTED after a live device succeeded: no latch, no FALLBACK report.
        D3D10DDIARG_CREATEDEVICE unsupCd = okCd;
        unsupCd.Version = 0xDEAD0001u;
        CHECK(o2.funcs.pfnCreateDevice(o2.adapter, &unsupCd) == DXGI_ERROR_UNSUPPORTED, "aux DXGI_ERROR_UNSUPPORTED");
        CHECK(QueryCalls == 3, "aux DXGI_ERROR_UNSUPPORTED sent compositor escape (q=%u)", QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 3);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_ADMITTED, "rule after aux DXGI_ERROR_UNSUPPORTED");
        Opened o3 = Open(r, "OpenAdapter10_2");
        CHECK(o3.hr == S_OK && o3.tag == AppTag102 && QueryCalls == 4, "open3 after aux DXGI_ERROR_UNSUPPORTED");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 4);
        // (b) Post-success D3DDDIERR_DEVICEREMOVED MUST still latch and immediately report FALLBACK.
        D3D10DDIARG_CREATEDEVICE lostCd = okCd;
        lostCd.Version = 0xDEAD0002u;
        CHECK(o3.funcs.pfnCreateDevice(o3.adapter, &lostCd) == D3DDDIERR_DEVICEREMOVED, "post-success DEVICEREMOVED");
        CHECK(QueryCalls == 5, "post-success DEVICEREMOVED did not call TellCompositor (q=%u)", QueryCalls);
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, D3DDDIERR_DEVICEREMOVED, 5);
        CHECK(RuleOverRecord() == BC250_SCANOUT_PRIMARY_DESKTOP_ROUTE, "rule after post-success DEVICEREMOVED");
        CHECK(o3.funcs.pfnCloseAdapter(o3.adapter) == S_OK, "CloseAdapter o3");
        // Next OpenAdapter10_2 bypasses DXVK and falls back to hosted zink with front.
        Opened o4 = Open(r, "OpenAdapter10_2");
        CHECK(o4.hr == S_OK && o4.tag == HostedTag102, "open4 hr=%08lx tag=%llu", o4.hr, (unsigned long long)o4.tag);
        UINT32 count = 0;
        CHECK(o4.funcs.pfnGetSupportedVersions && o4.funcs.pfnGetSupportedVersions(o4.adapter, &count, nullptr) == S_OK &&
              count == 3, "open4 zink versions count=%u (expected 3 with front)", count);
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 6);
        CHECK(o4.funcs.pfnCloseAdapter(o4.adapter) == S_OK, "CloseAdapter o4");
        CHECK(o2.funcs.pfnCloseAdapter(o2.adapter) == S_OK, "CloseAdapter o2");
        CHECK(o1.funcs.pfnCloseAdapter(o1.adapter) == S_OK, "CloseAdapter o1");
    } else if (s == "dwm-dxvk-relocated") {
        // Shipped package router (no BC250_ROUTER_TEST_LOADER_OVERRIDES): with DwmUseDxvk absent (default on),
        // resolves <router_dir>\..\d3d11\<shell> via GetFullPathNameW, ignoring any registry path overrides.
        Switches(true, true);
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        for (const auto name : {L"CpuUmdPath", L"CpuUmdPathWow", L"HostedUmdPath", L"HostedUmdPathWow",
                                L"DxvkUmdPath", L"DxvkUmdPathWow"})
            SetSz(RouterKey, name, L"C:\\untrusted-package\\replacement.dll");
        SetSz(AppKey, L"Mode", L"cpu");
        for (const auto name : {L"GpuUmdPath", L"GpuUmdPathWow"})
            SetSz(AppKey, name, L"C:\\untrusted-package\\replacement.dll");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        Opened o = Open(LoadAt(L"relocated\\desktop\\bc250d3d_router.dll"), "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(RelocatedDxvkRel), "relocated DXVK UMD not loaded");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000") &&
              !Has(log, "\\..\\"), "route log: %s", log.c_str());
    } else if (s == "protected-dwm-dxvk") {
        // LogonUI.exe with DesktopRouter\DwmUseDxvk=1: DesktopAdmitsGpu treats Route::Dxvk as a GPU desktop route,
        // so LogonUI.exe does not hit ProtectedDesktopCpu.
        ProtectedBase(true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"logonui.exe"), "not running as logonui.exe");
        HMODULE r = LoadAt(L"router\\bc250d3d_router.dll");
        Opened o = Open(r, "OpenAdapter10_2");
        CHECK(o.hr == S_OK && o.tag == AppTag102, "hr=%08lx tag=%llu", o.hr, (unsigned long long)o.tag);
        CHECK(Loaded(L"app\\amdgpu_wddm_d3d11.dll") && !Loaded(L"cpu\\bc250d3d.dll"), "modules");
        // Kill switch still closes the desktop gate even when DwmUseDxvk=1.
        SetDw(RouterKey, L"DwmForceCpu", 1);
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && o2.tag == CpuTag102, "kill switch hr=%08lx tag=%llu", o2.hr, (unsigned long long)o2.tag);
        std::string log = AppLog();
        CHECK(Has(log, "route=gpu reason=app-default fallback=0 gpu_hr=00000000") &&
              Has(log, "protected=desktop:gpu/absent,start:confirmed/0/1,latch:clear/hklm/2,prov:on/0/0/none,armed:1") &&
              Has(log, "route=cpu reason=app-protected-desktop-cpu fallback=0"),
              "route log: %s", log.c_str());
    } else if (s == "stack-dwm-dxvk-real") {
        // End-to-end with real binaries (DXVK shell + config, hosted zink, CPU UMD) as dwm.exe:
        // 1) Direct DXVK open (front=native), 2) DXVK without config -> fallback to real zink (front=on),
        // 3) No identity trailer -> DXVK & zink both refuse -> fallback to real CPU UMD.
        RouterBase(false); Switches(true, true);
        SetDw(RouterKey, L"DwmUseDxvk", 1);
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app-real\\amdgpu_wddm_d3d11.dll");
        SetSz(RouterKey, CpuUmdPathName, Layout + L"\\cpu-real\\bc250d3d.dll");
        SetSz(RouterKey, L"RouteLogDirectory", Layout + L"\\routelogs");
        OverrideHklm();
        CHECK(!_wcsicmp(ExeBase().c_str(), L"dwm.exe"), "not running as dwm.exe");
        HMODULE r = LoadAt(L"umd-router\\bc250d3d_router.dll");
        QueryCalls = 0;
        Opened o1 = Open(r, "OpenAdapter10_2");
        CHECK(o1.hr == S_OK && Loaded(L"app-real\\amdgpu_wddm_d3d11.dll") && !Loaded(L"umd-router\\bc250d3d_zink.dll") &&
              !Loaded(L"cpu-real\\bc250d3d.dll"), "open1 hr=%08lx", o1.hr);
        CHECK(o1.funcs.pfnCreateDevice && o1.funcs.pfnCloseAdapter && o1.funcs.pfnCalcPrivateDeviceSize &&
              o1.funcs.pfnGetSupportedVersions && o1.funcs.pfnGetCaps, "DXVK shell adapter table incomplete");
        UINT32 verCount = 0;
        CHECK(o1.funcs.pfnGetSupportedVersions && o1.funcs.pfnGetSupportedVersions(o1.adapter, &verCount, nullptr) == S_OK &&
              verCount > 0, "DXVK GetSupportedVersions count=%u", verCount);
        // 1 query from the real DXVK shell + 1 query from TellCompositor in dwm.exe.
        CHECK(QueryCalls == 2 && QuerySize == BC250_SCANOUT_CAPS_TOTAL && QueryHandle == (HANDLE)(UINT_PTR)0x5A5A,
              "open1 query calls=%u size=%u handle=%p", QueryCalls, QuerySize, QueryHandle);
        if (o1.funcs.pfnCloseAdapter) CHECK(o1.funcs.pfnCloseAdapter(o1.adapter) == S_OK, "CloseAdapter DXVK");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 1);
        // Tier-2 fallback to real hosted zink when DXVK shell has no config (ERROR_FILE_NOT_FOUND = 80070002).
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app-real-noconfig\\amdgpu_wddm_d3d11.dll");
        Opened o2 = Open(r, "OpenAdapter10_2");
        CHECK(o2.hr == S_OK && Loaded(L"umd-router\\bc250d3d_zink.dll") && !Loaded(L"cpu-real\\bc250d3d.dll"),
              "open2 hr=%08lx", o2.hr);
        if (o2.funcs.pfnCloseAdapter) CHECK(o2.funcs.pfnCloseAdapter(o2.adapter) == S_OK, "CloseAdapter zink");
        CheckRecord(BC250_DESKTOP_ROUTE_GPU, S_OK, 2);
        // Tier-3 fallback to real CPU UMD when identity trailer is absent (DXVK 887a0004, zink 80004002).
        SetSz(RouterKey, DxvkUmdPathName, Layout + L"\\app-real\\amdgpu_wddm_d3d11.dll");
        QueryMode = Query::NoTrailer;
        Opened o3 = Open(r, "OpenAdapter10_2");
        CHECK(o3.hr == S_OK && Loaded(L"cpu-real\\bc250d3d.dll"), "open3 hr=%08lx", o3.hr);
        if (o3.funcs.pfnCloseAdapter) CHECK(o3.funcs.pfnCloseAdapter(o3.adapter) == S_OK, "CloseAdapter cpu");
        CheckRecord(BC250_DESKTOP_ROUTE_FALLBACK, E_NOINTERFACE, 3);
        std::string log = ReadAll(RouteLog(Layout + L"\\routelogs"));
        CHECK(Has(log, "route=dxvk reason=dxvk fallback=0 hosted_hr=00000001 hr=00000000") &&
              Has(log, "front=native record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=00000000") &&
              Has(log, "route=hosted reason=dxvk fallback=1 hosted_hr=00000000 hr=00000000") &&
              Has(log, "front=on record=published kmd=gpu-0 dwm_dxvk=1 dxvk_hr=80070002") &&
              Has(log, "route=cpu reason=dxvk fallback=1 hosted_hr=80004002 hr=00000000") &&
              Has(log, "front=unavailable record=published kmd=identity-887a0004 dwm_dxvk=1 dxvk_hr=887a0004"),
              "route log: %s", log.c_str());
    } else {
        printf("  unknown scenario\n");
        ++failures;
    }
}

// ---------------------------------------------------------------- parent

struct Scenario { const char *name; const char *exe; std::vector<std::pair<std::wstring, std::wstring>> env; };

// After a logon image on the GPU UMD ended through ExitProcess: its marker is gone (the router's DllMain removed it)
// and the latch base of the boot stays. The fixture router keeps the store on disk for this read (router-latch.h).
static bool LatchAfterExit(const char *scenario)
{
    if (strcmp(scenario, "protected-confirmed") && strcmp(scenario, "protected-lockapp") &&
        strcmp(scenario, "protected-consent") && strcmp(scenario, "protected-provisional") &&
        strcmp(scenario, "protected-dwm-dxvk"))
        return true;
    const std::wstring path = Layout + L"\\hives\\" + std::wstring(scenario, scenario + strlen(scenario)) + L".dat";
    HKEY hive = nullptr, key = nullptr;
    if (RegLoadAppKeyW(path.c_str(), &hive, KEY_READ, 0, 0) != ERROR_SUCCESS) {
        printf("  %s: hive not loaded after exit\n", scenario);
        return false;
    }
    bool ok = RegOpenKeyExW(hive, L"SOFTWARE\\amdgpu-wddm\\ProtectedLatch", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS;
    unsigned markers = 0;
    DWORD base = 0, bytes = sizeof(base), type = 0;
    if (ok) {
        for (DWORD i = 0;; ++i) {
            wchar_t name[MAX_PATH + 16];
            DWORD chars = MAX_PATH + 16;
            if (RegEnumValueW(key, i, name, &chars, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            if (wcschr(name, L'|')) ++markers;
        }
        ok = RegQueryValueExW(key, L"Base", nullptr, &type, (BYTE *)&base, &bytes) == ERROR_SUCCESS && type == REG_DWORD &&
             base == 2 && markers == 0;
        RegCloseKey(key);
    }
    RegCloseKey(hive);
    if (!ok) printf("  %s: after a clean exit markers=%u base=%lu\n", scenario, markers, base);
    return ok;
}

// One scenario of the session at a time (BD-605). The router in a dwm.exe scenario writes the desktop-route record,
// and that record is one named section of the session (BC250_DESKTOP_ROUTE_NAME). Two runs of this program at once,
// such as the package gates of the release and the lab flavour, count each other's decisions, and a scenario that
// expects no record finds one. The parent takes the turn before it starts a child and gives it back when the child
// is gone: the section lives as long as the process that made it. A child has 60 s, so a turn that does not come in
// ten minutes is a run that hangs, and the scenario fails with the exit code NoTurn.
static const DWORD NoTurn = 97, TurnWaitMs = 600000;
struct ScenarioTurn {
    HANDLE mutex;
    bool held;
    explicit ScenarioTurn(HANDLE m) : mutex(m), held(false)
    {
        // WAIT_ABANDONED: the run that had the turn was stopped. The turn is ours.
        const DWORD got = mutex ? WaitForSingleObject(mutex, TurnWaitMs) : WAIT_FAILED;
        held = got == WAIT_OBJECT_0 || got == WAIT_ABANDONED;
    }
    ~ScenarioTurn() { if (held) ReleaseMutex(mutex); }
};

static int RunAll(const std::wstring &out)
{
    const HANDLE turns = CreateMutexW(nullptr, FALSE, L"Local\\bc250-test-router-scenario");
    const std::wstring hex = L"100002a5f";
    const std::vector<Scenario> scenarios = {
        {"policy", nullptr, {}}, {"identity", nullptr, {}},
        {"route-not-client", nullptr, {}}, {"route-client-hosted", nullptr, {}}, {"route-kill-switch", nullptr, {}},
        {"route-kill-switch-wrong-type", nullptr, {}}, {"route-kill-switch-toggle", nullptr, {}},
        {"route-switches-off", nullptr, {}}, {"route-switches-absent", nullptr, {}},
        {"route-latched-on", nullptr, {}}, {"route-latched-closed", nullptr, {}}, {"route-latched-partial", nullptr, {}},
        {"route-latched-wrong-type", nullptr, {}},
        {"route-switches-not-required", nullptr, {}}, {"route-require-wrong-type", nullptr, {}},
        {"route-hosted-fails", nullptr, {}}, {"route-hosted-missing", nullptr, {}}, {"route-hosted-relative", nullptr, {}},
        {"route-default-cpu-path", nullptr, {}}, {"route-other-bitness-paths", nullptr, {}},
        {"route-relocated-cpu", nullptr, {}}, {"route-relocated-gpu", nullptr, {}},
        {"route-package-cpu-override", nullptr, {}}, {"route-package-gpu-override", nullptr, {}},
#ifndef _WIN64
        {"route-wow-default-cpu-beside-router", nullptr, {}},
#endif
        {"route-dwm-name", "dwm\\dwm.exe", {}}, {"route-dwm-name-kill", "dwm\\dwm.exe", {}},
        {"route-dwm-name-fallback", "dwm\\dwm.exe", {}},
        {"umd-identity", nullptr, {}}, {"umd-openadapter10", nullptr, {}},
        {"umd-no-trailer", nullptr, {}}, {"umd-callback-fails", nullptr, {}}, {"umd-bad-version", nullptr, {}},
        {"umd-zero-luid", nullptr, {}}, {"umd-bad-reserved", nullptr, {}},
        {"umd-env-luid-fallback", nullptr, {{L"BC250_D3D_ZINK_LUID", hex}}},
        {"umd-env-luid-match", nullptr, {{L"BC250_D3D_ZINK_LUID", hex}}},
        {"umd-env-luid-mismatch", nullptr, {{L"BC250_D3D_ZINK_LUID", L"100002a60"}}},
        {"umd-env-luid-invalid", nullptr, {{L"BC250_D3D_ZINK_LUID", L"0x100002a5f"}}},
        {"umd-no-icd", nullptr, {}}, {"umd-registry-icd", nullptr, {}}, {"umd-registry-icd-missing", nullptr, {}},
        {"umd-diag-registry", nullptr, {}}, {"umd-diag-default-dir", nullptr, {}},
        {"umd-diag-env", nullptr, {{L"BC250_UMD_DIAG", L"1"}, {L"BC250_UMD_DIAG_DIR", L"<layout>\\diaglogs-env"}}},
        {"stack-hosted", nullptr, {}}, {"stack-hosted-no-identity", nullptr, {}}, {"stack-cpu-real", nullptr, {}},
        // M15.14: the D3D11_1 front. Three pure suites and one scenario per state of DirectFlipFront.
        {"front-tables", nullptr, {}}, {"front-rule", nullptr, {}}, {"front-record", nullptr, {}},
        // BD-296 part (b): the compositor report to the kernel driver, pure.
        {"compositor", nullptr, {}},
        {"front-absent", nullptr, {}}, {"front-zero", nullptr, {}}, {"front-wrong-type", nullptr, {}},
        {"front-on", nullptr, {}}, {"front-d3d10-entry", nullptr, {}}, {"front-cpu-route", nullptr, {}},
        {"front-d3d10-interface", nullptr, {}}, {"front-stack", nullptr, {}}, {"front-answer", nullptr, {}},
        {"front-log", nullptr, {}}, {"front-no-key", "dwm\\dwm.exe", {}},
        // BD-223: the WDDM 1.3 interface of the front. One pure suite and one scenario per state of FrontWddm13
        // that changes the interface; Absent is front-on.
        {"front-tables13", nullptr, {}}, {"front-wddm13", nullptr, {}}, {"front-wddm13-zero", nullptr, {}},
        {"front-wddm13-wrong-type", nullptr, {}}, {"front-wddm13-follow", nullptr, {}},
        // Application policy (AppRouter).
        {"app-absent-key", nullptr, {}}, {"app-mode-absent", nullptr, {}}, {"app-mode-cpu", nullptr, {}},
        {"app-mode-invalid", nullptr, {}}, {"app-mode-wrong-type", nullptr, {}},
        {"app-allowlist-hit", nullptr, {}}, {"app-allowlist-miss", nullptr, {}}, {"app-allowlist-empty", nullptr, {}},
        {"app-deny-wins", nullptr, {}}, {"app-gpu-default", nullptr, {}}, {"app-gpu-default-denied", nullptr, {}},
        {"app-deny-wrong-type", nullptr, {}}, {"app-allow-wrong-type", nullptr, {}},
        {"app-gpu-umd-unset", nullptr, {}}, {"app-gpu-umd-relative", nullptr, {}}, {"app-gpu-umd-wrong-type", nullptr, {}},
        {"app-gpu-fails", nullptr, {}}, {"app-gpu-missing", nullptr, {}}, {"app-gpu-no-export", nullptr, {}},
        {"app-d3d10-entry", nullptr, {}}, {"app-log-dir-fallback", nullptr, {}}, {"app-mode-toggle", nullptr, {}},
        // RenderOnCpu, the per-application graphics setting (app-settings-core.h).
        {"app-render-on-cpu-app", nullptr, {}}, {"app-render-on-cpu-global", nullptr, {}},
        {"app-render-on-cpu-app-off", nullptr, {}},
        {"app-render-on-cpu-env", nullptr, {{L"AMDGPU_WDDM_RENDER_ON_CPU", L"1"}}},
        {"app-render-on-cpu-invalid", nullptr, {}}, {"app-render-on-cpu-deny", nullptr, {}},
        // BD-126: the built-in default Deny list, run as the image it names, and the Allow entry that lifts it.
        {"app-dialog-host-builtin", "pickerhost\\PickerHost.exe", {}},
        {"app-dialog-host-allow", "pickerhost\\PickerHost.exe", {}},
        {"protected-logonui", "logonui\\logonui.exe", {}},
        // The logon images' GPU route: gates, latch and the clean exit.
        {"protected-confirmed", "logonui\\logonui.exe", {}}, {"protected-lockapp", "lockapp\\LockApp.exe", {}},
        {"protected-consent", "consent\\consent.exe", {}}, {"protected-gates", "logonui\\logonui.exe", {}},
        {"protected-latch-dead", "logonui\\logonui.exe", {}}, {"protected-latch-reused", "logonui\\logonui.exe", {}},
        {"protected-latch-set", "logonui\\logonui.exe", {}}, {"protected-latch-reset", "logonui\\logonui.exe", {}},
        {"protected-winlogon", "winlogon\\winlogon.exe", {}}, {"protected-gpu-fails", "logonui\\logonui.exe", {}},
        // The provisional first start of a boot (router-provisional.h).
        {"protected-provisional", "logonui\\logonui.exe", {}}, {"protected-provisional-off", "logonui\\logonui.exe", {}},
        {"protected-provisional-set-off", "logonui\\logonui.exe", {}},
        {"protected-provisional-cleared", "logonui\\logonui.exe", {}},
        {"protected-provisional-confirmed", "logonui\\logonui.exe", {}},
        {"protected-provisional-retry", "logonui\\logonui.exe", {}},
        {"protected-provisional-retry-ok", "logonui\\logonui.exe", {}},
        {"protected-provisional-retry-fail", "logonui\\logonui.exe", {}},
        {"desktop-dwm-unchanged", "dwm\\dwm.exe", {}}, {"desktop-client-unchanged", nullptr, {}},
        {"stack-app-real", nullptr, {}}, {"stack-app-real-noconfig", nullptr, {}}, {"stack-app-real-no-identity", nullptr, {}},
        // DWM-on-DXVK routing: switch states, precedence, 2-tier fallback, observer latch, package resolution, real stack.
        {"dwm-dxvk-absent", "dwm\\dwm.exe", {}}, {"dwm-dxvk-zero", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-zero-mpo", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-wrong-type", "dwm\\dwm.exe", {}}, {"dwm-dxvk-on", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-kill-switch", "dwm\\dwm.exe", {}}, {"dwm-dxvk-switches-off", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-openadapter10", "dwm\\dwm.exe", {}}, {"dwm-dxvk-hosted-client", nullptr, {}},
        {"dwm-dxvk-ignores-approuter", "dwm\\dwm.exe", {}}, {"dwm-dxvk-fallback-to-zink", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-fallback-to-cpu", "dwm\\dwm.exe", {}}, {"dwm-dxvk-no-export", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-create-device-fail", "dwm\\dwm.exe", {}}, {"dwm-dxvk-live-device-guard", "dwm\\dwm.exe", {}},
        {"dwm-dxvk-relocated", "dwm\\dwm.exe", {}},
        {"protected-dwm-dxvk", "logonui\\logonui.exe", {}}, {"stack-dwm-dxvk-real", "dwm\\dwm.exe", {}},
    };
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    int failed = 0;
    FILE *summary = nullptr;
    _wfopen_s(&summary, (out + L"\\summary.txt").c_str(), L"w");
    for (const Scenario &sc : scenarios) {
        std::wstring name(sc.name, sc.name + strlen(sc.name));
        std::wstring exe = sc.exe ? Layout + L"\\" + std::wstring(sc.exe, sc.exe + strlen(sc.exe)) : self;
        std::wstring cmd = L"\"" + exe + L"\" child " + name + L" \"" + Layout + L"\"";
        // Environment: the parent's without any BC250_ or AMDGPU_WDDM_ variable, plus the scenario's.
        std::vector<std::wstring> vars;
        for (wchar_t *e = GetEnvironmentStringsW(), *p = e; *p; p += wcslen(p) + 1)
            if (_wcsnicmp(p, L"BC250_", 6) && _wcsnicmp(p, L"AMDGPU_WDDM_", 12)) vars.push_back(p);
        for (auto &kv : sc.env) {
            std::wstring v = kv.second;
            size_t at = v.find(L"<layout>");
            if (at != std::wstring::npos) v.replace(at, 8, Layout);
            vars.push_back(kv.first + L"=" + v);
        }
        std::wstring block;
        for (auto &v : vars) { block += v; block.push_back(0); }
        block.push_back(0);
        SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
        HANDLE o = CreateFileW((out + L"\\" + name + L".out").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
        HANDLE e = CreateFileW((out + L"\\" + name + L".err").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
        STARTUPINFOW si = {sizeof(si)};
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = o;
        si.hStdError = e;
        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
        cmdline.push_back(0);
        DWORD code = 99;
        {
            const ScenarioTurn turn(turns);
            if (!turn.held) code = NoTurn;
            else if (CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                                    block.data(), nullptr, &si, &pi)) {
                if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) { TerminateProcess(pi.hProcess, 98); WaitForSingleObject(pi.hProcess, 5000); }
                GetExitCodeProcess(pi.hProcess, &code);
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
        }
        CloseHandle(o);
        CloseHandle(e);
        LARGE_INTEGER errSize = {};
        WIN32_FILE_ATTRIBUTE_DATA fa = {};
        if (GetFileAttributesExW((out + L"\\" + name + L".err").c_str(), GetFileExInfoStandard, &fa)) {
            errSize.LowPart = fa.nFileSizeLow; errSize.HighPart = (LONG)fa.nFileSizeHigh;
        }
        // Nothing may reach stderr: with diagnostics off the UMD writes nowhere, with them on only to its log file.
        bool pass = code == 0 && errSize.QuadPart == 0;
        if (pass && !LatchAfterExit(sc.name)) pass = false;
        if (!pass) ++failed;
        printf("%s %s exit=%lu stderr_bytes=%lld\n", pass ? "PASS" : "FAIL", sc.name, code, errSize.QuadPart);
        if (summary) fprintf(summary, "%s %s exit=%lu stderr_bytes=%lld\n", pass ? "PASS" : "FAIL", sc.name, code, errSize.QuadPart);
    }
    printf("%d scenarios, %d failed\n", (int)scenarios.size(), failed);
    if (summary) { fprintf(summary, "%d scenarios, %d failed\n", (int)scenarios.size(), failed); fclose(summary); }
    if (turns) CloseHandle(turns);
    return failed ? 1 : 0;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc == 4 && !wcscmp(argv[1], L"run")) {
        Layout = argv[2];
        return RunAll(argv[3]);
    }
    if (argc == 4 && !wcscmp(argv[1], L"child")) {
        Layout = argv[3];
        std::string s;
        for (const wchar_t *p = argv[2]; *p; ++p) s.push_back(static_cast<char>(*p)); // ASCII scenario names
        Child(s);
        printf("%s %s\n", failures ? "FAIL" : "PASS", s.c_str());
        return failures ? 1 : 0;
    }
    printf("usage: test-router run <layout> <out> | child <scenario> <layout>\n");
    return 2;
}
