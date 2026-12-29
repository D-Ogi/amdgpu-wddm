/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-099: the fallback for the per-application VSync of the D3D11 shell, as vertical-blank waits.
//
// The shell now offers the WDDM 2.2 interface as well, and the WDDM 2.9 interface on a WDDM 2.9 KMD (ddi-negotiation.h,
// ddi-wddm22.h, ddi-wddm26.h). At both the runtime copies the whole DXGIDDICB_PRESENT, the override reaches it, and the
// runtime paces the frame: this pacer then waits for nothing (extra_vblanks gives 0 while
// DeviceOwner::full_present_callback is true). The pacer stays for the two cases that keep the old callback: a process
// that asks for the WDDM 2.0 interface through the experiment switch (ddi-experiment.h), and an FL11 adapter, which
// offers the D3D11.1 interface alone.
//
// Multi-source pacing (Design B): caches every attached desktop output on the device's LUID in a fixed table keyed by
// VidPnSourceId instead of stopping at DISPLAY_DEVICE_PRIMARY_DEVICE. Present passes the presented surface's source id
// (or destination's for Blt-to-primary); an explicit source waits on that exact (hAdapter, source) pair, re-enumerates
// once on miss or error, and fails open unpaced without silently falling back to screen 0. An unknown source falls back
// to the primary output (or outputs_[0]).
#pragma once
#include "runtime-bridge.h"
#include "../d3d12/stdio-log.h"
#include "../../contract/bc250_scanout_caps.h"
#include "../../kmd/surface_resource_private.h"
#define BC250_SCANOUT_SOURCES_ONLY
#include "../../kmd/source_scanout.h"
#undef BC250_SCANOUT_SOURCES_ONLY
#include <d3dkmthk.h>
#include <cstdio>
#include <cstring>

namespace bc250::umd {

static_assert(BC250_VIDPN_SOURCE_UNINITIALIZED==D3DDDI_ID_UNINITIALIZED);

inline constexpr unsigned BC250_VBLANK_PACER_MAX_OUTPUTS=16u;
static_assert(BC250_VBLANK_PACER_MAX_OUTPUTS>=BC250_SCANOUT_SOURCES);
static_assert(BC250_VBLANK_PACER_MAX_OUTPUTS>=BC250_SCANOUT_CAPS_MAX_SOURCES);

// Injectable KMT/GDI seam for host tests; null uses gdi32.dll and user32.dll.
struct VBlankPacerKmt {
    using EnumDisplays=BOOL (WINAPI *)(LPCWSTR,DWORD,PDISPLAY_DEVICEW,DWORD);
    PFND3DKMT_OPENADAPTERFROMGDIDISPLAYNAME open_from_gdi=nullptr;
    PFND3DKMT_CLOSEADAPTER close_adapter=nullptr;
    PFND3DKMT_WAITFORVERTICALBLANKEVENT wait_vblank=nullptr;
    EnumDisplays enum_displays=nullptr;
};

class VBlankPacer {
public:
    VBlankPacer() noexcept=default;
    ~VBlankPacer() { close(); }
    VBlankPacer(const VBlankPacer &)=delete;
    VBlankPacer &operator=(const VBlankPacer &)=delete;

    // The LUID of the adapter that the device runs on, before the first wait.
    void set_luid(UINT64 luid) noexcept {
        AcquireSRWLockExclusive(&lock_);
        luid_=luid;
        if (tried_) dirty_=true;
        ReleaseSRWLockExclusive(&lock_);
    }

    // Installs a test KMT/GDI table (nullptr restores system DLL lookup). Closes any cached handles.
    void set_kmt(const VBlankPacerKmt *kmt) noexcept {
        AcquireSRWLockExclusive(&lock_);
        close_outputs_locked();
        kmt_={};
        kmt_override_=kmt;
        tried_=false;
        dirty_=false;
        overflow_=false;
        ReleaseSRWLockExclusive(&lock_);
    }

    // Closes all cached adapter handles and releases any loaded system DLLs. Safe to call repeatedly.
    void close() noexcept {
        AcquireSRWLockExclusive(&lock_);
        close_outputs_locked();
        kmt_={};
        tried_=false;
        dirty_=false;
        overflow_=false;
        if (gdi_) { FreeLibrary(gdi_); gdi_=nullptr; }
        if (user_) { FreeLibrary(user_); user_=nullptr; }
        ReleaseSRWLockExclusive(&lock_);
    }

    static constexpr D3DDDI_VIDEO_PRESENT_SOURCE_ID select_source(
        D3DDDI_VIDEO_PRESENT_SOURCE_ID preferred,
        D3DDDI_VIDEO_PRESENT_SOURCE_ID fallback) noexcept {
        return preferred!=BC250_VIDPN_SOURCE_UNINITIALIZED ? preferred : fallback;
    }

    // Waits for count vertical blanks of the output matching preferred_source (or primary when unknown).
    // Holds SRWLOCK in shared mode across cache lookup and wait_vblank so concurrent waits on different
    // screens run in parallel while close()/set_kmt()/re-enumeration (exclusive) cannot close an adapter
    // handle or unload gdi32.dll mid-wait.
    bool wait(unsigned count,
              D3DDDI_VIDEO_PRESENT_SOURCE_ID preferred_source=BC250_VIDPN_SOURCE_UNINITIALIZED) noexcept {
        if (!count) return true;
        bool refreshed=false;
        for (int attempt=0;attempt<2;++attempt) {
            AcquireSRWLockShared(&lock_);
            if (tried_ && !dirty_) {
                D3DKMT_HANDLE adapter=0;
                D3DDDI_VIDEO_PRESENT_SOURCE_ID source=BC250_VIDPN_SOURCE_UNINITIALIZED;
                bool ephemeral=false;
                bool miss_needs_refresh=false;
                if (preferred_source==BC250_VIDPN_SOURCE_UNINITIALIZED) {
                    const int idx=primary_index_>=0 ? primary_index_ : (output_count_>0 ? 0 : -1);
                    if (idx>=0) {
                        adapter=outputs_[idx].adapter;
                        source=outputs_[idx].source;
                    }
                } else {
                    const int idx=find_source_locked(preferred_source);
                    if (idx>=0) {
                        adapter=outputs_[idx].adapter;
                        source=outputs_[idx].source;
                    } else if (!refreshed) {
                        miss_needs_refresh=true;
                    } else if (overflow_) {
                        adapter=probe_overflow_source_locked(preferred_source);
                        if (adapter) {
                            source=preferred_source;
                            ephemeral=true;
                        }
                    }
                }
                if (!miss_needs_refresh) {
                    const PFND3DKMT_WAITFORVERTICALBLANKEVENT wait_fn=kmt_.wait_vblank;
                    const PFND3DKMT_CLOSEADAPTER close_fn=kmt_.close_adapter;
                    bool ok=false;
                    bool mark_dirty=false;
                    if (adapter && wait_fn && source!=BC250_VIDPN_SOURCE_UNINITIALIZED) {
                        D3DKMT_WAITFORVERTICALBLANKEVENT event{};
                        event.hAdapter=adapter;
                        event.hDevice=0;
                        event.VidPnSourceId=source;
                        ok=true;
                        for (unsigned i=0;i<count;++i) {
                            const NTSTATUS status=wait_fn(&event);
                            if (status<0) {
                                report("wait failed",status);
                                ok=false;
                                mark_dirty=true;
                                break;
                            }
                        }
                        if (ephemeral && close_fn) close_handle(close_fn,adapter);
                    } else if (preferred_source!=BC250_VIDPN_SOURCE_UNINITIALIZED) {
                        mark_dirty=true;
                    }
                    ReleaseSRWLockShared(&lock_);
                    if (mark_dirty) {
                        AcquireSRWLockExclusive(&lock_);
                        dirty_=true;
                        ReleaseSRWLockExclusive(&lock_);
                    }
                    return ok;
                }
            }
            ReleaseSRWLockShared(&lock_);

            if (refreshed) return false;
            AcquireSRWLockExclusive(&lock_);
            if (!tried_ || dirty_ ||
                (preferred_source!=BC250_VIDPN_SOURCE_UNINITIALIZED && find_source_locked(preferred_source)<0)) {
                tried_=true;
                enumerate_locked();
            }
            refreshed=true;
            ReleaseSRWLockExclusive(&lock_);
        }
        return false;
    }

private:
    struct Output {
        D3DKMT_HANDLE adapter=0;
        D3DDDI_VIDEO_PRESENT_SOURCE_ID source=BC250_VIDPN_SOURCE_UNINITIALIZED;
        bool primary=false;
    };

    template<typename T> static T entry(HMODULE module,const char *name) noexcept {
        return reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(module,name)));
    }

    static void close_handle(PFND3DKMT_CLOSEADAPTER close_fn,D3DKMT_HANDLE handle) noexcept {
        if (!handle || !close_fn) return;
        D3DKMT_CLOSEADAPTER close{};
        close.hAdapter=handle;
        close_fn(&close);
    }

    void close_outputs_locked() noexcept {
        for (unsigned i=0;i<output_count_;++i) {
            close_handle(kmt_.close_adapter,outputs_[i].adapter);
            outputs_[i]={};
        }
        output_count_=0;
        primary_index_=-1;
    }

    int find_source_locked(D3DDDI_VIDEO_PRESENT_SOURCE_ID source) const noexcept {
        for (unsigned i=0;i<output_count_;++i)
            if (outputs_[i].source==source) return static_cast<int>(i);
        return -1;
    }

    bool resolve_kmt_locked() noexcept {
        if (kmt_override_) {
            kmt_=*kmt_override_;
            return kmt_.open_from_gdi && kmt_.close_adapter && kmt_.wait_vblank && kmt_.enum_displays;
        }
        if (kmt_.open_from_gdi && kmt_.close_adapter && kmt_.wait_vblank && kmt_.enum_displays) return true;
        if (!gdi_) gdi_=LoadLibraryExW(L"gdi32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!gdi_) { report("gdi32.dll not loaded",0); return false; }
        kmt_.open_from_gdi=entry<PFND3DKMT_OPENADAPTERFROMGDIDISPLAYNAME>(gdi_,"D3DKMTOpenAdapterFromGdiDisplayName");
        kmt_.close_adapter=entry<PFND3DKMT_CLOSEADAPTER>(gdi_,"D3DKMTCloseAdapter");
        kmt_.wait_vblank=entry<PFND3DKMT_WAITFORVERTICALBLANKEVENT>(gdi_,"D3DKMTWaitForVerticalBlankEvent");
        if (!kmt_.open_from_gdi || !kmt_.close_adapter || !kmt_.wait_vblank) {
            report("D3DKMT entries missing",0);
            kmt_={};
            return false;
        }
        // user32 by address, as gdi32: the shell links neither, and a D3D11 application has both loaded.
        if (!user_) user_=LoadLibraryExW(L"user32.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        kmt_.enum_displays=user_ ? entry<VBlankPacerKmt::EnumDisplays>(user_,"EnumDisplayDevicesW") : nullptr;
        if (!kmt_.enum_displays) {
            report("EnumDisplayDevicesW missing",0);
            kmt_={};
            return false;
        }
        return true;
    }

    bool luid_matches(const LUID &candidate) const noexcept {
        if (!luid_) return true;
        UINT64 value=0;
        std::memcpy(&value,&candidate,sizeof(value));
        return value==luid_;
    }

    void enumerate_locked() noexcept {
        close_outputs_locked();
        overflow_=false;
        dirty_=false;
        if (!resolve_kmt_locked()) return;
        for (DWORD i=0;;++i) {
            DISPLAY_DEVICEW display{};
            display.cb=sizeof(display);
            if (!kmt_.enum_displays(nullptr,i,&display,0)) break;
            if (!(display.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
            D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME name{};
            wcsncpy_s(name.DeviceName,display.DeviceName,_TRUNCATE);
            if (kmt_.open_from_gdi(&name)<0) continue;
            if (!luid_matches(name.AdapterLuid)) {
                close_handle(kmt_.close_adapter,name.hAdapter);
                continue;
            }
            const bool is_primary=(display.StateFlags&DISPLAY_DEVICE_PRIMARY_DEVICE)!=0;
            const int existing=find_source_locked(name.VidPnSourceId);
            if (existing>=0) {
                if (is_primary && primary_index_<0) {
                    outputs_[existing].primary=true;
                    primary_index_=existing;
                }
                close_handle(kmt_.close_adapter,name.hAdapter);
                continue;
            }
            if (output_count_<BC250_VBLANK_PACER_MAX_OUTPUTS) {
                outputs_[output_count_]={name.hAdapter,name.VidPnSourceId,is_primary};
                if (is_primary && primary_index_<0) primary_index_=static_cast<int>(output_count_);
                ++output_count_;
            } else {
                // Overflow (> 16 attached outputs on this adapter): always retain DISPLAY_DEVICE_PRIMARY_DEVICE
                // by replacing the last non-primary slot if primary appears after the table fills, and immediately
                // close every unstored handle so zero handles leak.
                overflow_=true;
                if (is_primary && primary_index_<0) {
                    const unsigned slot=BC250_VBLANK_PACER_MAX_OUTPUTS-1u;
                    close_handle(kmt_.close_adapter,outputs_[slot].adapter);
                    outputs_[slot]={name.hAdapter,name.VidPnSourceId,true};
                    primary_index_=static_cast<int>(slot);
                } else {
                    close_handle(kmt_.close_adapter,name.hAdapter);
                }
            }
        }
        if (!logged_init_) {
            logged_init_=true;
            char text[160];
            if (output_count_>0) {
                const unsigned primary_src=primary_index_>=0 ? unsigned(outputs_[primary_index_].source)
                                                             : unsigned(outputs_[0].source);
                std::snprintf(text,sizeof(text),
                    "BC250 BD-099: VSync paced by vertical-blank waits (%u outputs, primary source %u)\n",
                    output_count_,primary_src);
            } else {
                std::snprintf(text,sizeof(text),
                    "BC250 BD-099: no desktop output of this adapter, VSync not paced\n");
            }
            OutputDebugStringA(text);
            amdgpu_wddm_log::print("%s",text);
        }
    }

    // Direct single-shot probe for an explicit source that did not fit in outputs_[] during overflow.
    // Returns an open D3DKMT_HANDLE that the caller must close after waiting, or 0 if not found.
    D3DKMT_HANDLE probe_overflow_source_locked(D3DDDI_VIDEO_PRESENT_SOURCE_ID target) const noexcept {
        if (!kmt_.enum_displays || !kmt_.open_from_gdi || !kmt_.close_adapter) return 0;
        for (DWORD i=0;;++i) {
            DISPLAY_DEVICEW display{};
            display.cb=sizeof(display);
            if (!kmt_.enum_displays(nullptr,i,&display,0)) break;
            if (!(display.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
            D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME name{};
            wcsncpy_s(name.DeviceName,display.DeviceName,_TRUNCATE);
            if (kmt_.open_from_gdi(&name)<0) continue;
            if (luid_matches(name.AdapterLuid) && name.VidPnSourceId==target)
                return name.hAdapter;
            close_handle(kmt_.close_adapter,name.hAdapter);
        }
        return 0;
    }

    static void report(const char *what,NTSTATUS status) noexcept {
        static LONG reports=0;
        if (InterlockedIncrement(&reports)>4) return;
        char text[160];
        std::snprintf(text,sizeof(text),"BC250 BD-099: %s (0x%08lX), VSync not paced\n",what,
            static_cast<unsigned long>(status));
        OutputDebugStringA(text);
        amdgpu_wddm_log::print("%s",text);
    }

    SRWLOCK lock_=SRWLOCK_INIT;
    bool tried_=false;
    bool dirty_=false;
    bool overflow_=false;
    bool logged_init_=false;
    UINT64 luid_=0;
    HMODULE gdi_=nullptr,user_=nullptr;
    const VBlankPacerKmt *kmt_override_=nullptr;
    VBlankPacerKmt kmt_{};
    Output outputs_[BC250_VBLANK_PACER_MAX_OUTPUTS]{};
    unsigned output_count_=0;
    int primary_index_=-1;
};

}
