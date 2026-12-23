/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// SPDX-License-Identifier: MIT
// The experiment switches of the D3D11 shell.
//
// Shape and parser are the D3D12 shell's (driver/umd/d3d12/ddi-trace.h): a comma-separated list of lower-case
// names, read once per process. The first source that exists wins:
//   1. AMDGPU_WDDM_D3D11_EXPERIMENT in the process environment, "none" and empty included, in a lab build only
//      (BD-167: AMDGPU_WDDM_LAB_FLAVOUR, build-umd-dxvk.ps1 -Lab; a release shell has no lookup of the name),
//   2. the REG_SZ value "Experiment" of HKLM\SOFTWARE\amdgpu-wddm\D3D11\Applications\<image file name>,
//   3. the REG_SZ value "Experiment" of HKLM\SOFTWARE\amdgpu-wddm\D3D11.
// A value outside the syntax, or one too long, names no switch. Only the variable name and the registry path
// differ from the D3D12 shell, so the syntax check and the registry read come from there.
//
// The names follow the rule of the D3D12 shell: every validated behaviour is the driver's default and needs no
// switch, and a switch is only ever how an operator turns one off again, so every name ends in "-off".
//   wddm22-ddi-off  the shell offers the WDDM 2.0 interface as its newest one and offers neither WDDM 2.2 nor
//                   WDDM 2.9 (BD-099). Then the runtime gives the short Present callback again, and VSync 1 is
//                   paced by vertical-blank waits (vblank-pacer.h).
//   wddm29-ddi-off  the shell offers the WDDM 2.2 interface as its newest one and does not offer WDDM 2.9
//                   (BD-371). Then the runtime gives the WDDM 2.2 device table again, and on a
//                   WDDM 2.9 KMD the HLK test WGF11 D3DWDDM fails again. For a comparison in the field.
//   present-status-off  PresentDXGI returns its own result again, a refused present callback included, in place
//                   of S_OK or device removal (present-contract.h). The runtime then removes the device for any
//                   status but S_OK and device removal (BD-170, BD-253). For a lab comparison only (class Lab).
//   host-identity-off   the hosted ICD knows a device by the runtime's device handle again, in place of the
//                   owner's own address (RuntimeDevice::host_identity, BD-253). For a lab comparison only (class Lab).
//
// Every name has a row in kD3D11Switches, and the row gives the class of the switch
// (../d3d12/experiment-class.h). A release build drops a Lab name and a name with no row from the list.
#pragma once
#include "../d3d12/ddi-trace.h"
namespace bc250::umd {
// Every switch name that this shell reads, with its class. One row on one line.
inline constexpr native12::SwitchRow kD3D11Switches[]={
    {"wddm22-ddi-off",native12::SwitchClass::Feature},
    {"wddm29-ddi-off",native12::SwitchClass::Feature},
    {"present-status-off",native12::SwitchClass::Lab},
    {"host-identity-off",native12::SwitchClass::Lab},
};
namespace experiment_detail {
// The profile key of an image path: the file name after the last separator, under the D3D11 Applications key.
inline bool profile_key(const wchar_t *image,wchar_t *key,size_t capacity) noexcept {
    static constexpr wchar_t prefix[]=L"SOFTWARE\\amdgpu-wddm\\D3D11\\Applications\\";
    const wchar_t *name=image;
    for (const wchar_t *p=image;*p;++p) if (*p==L'\\' || *p==L'/') name=p+1;
    const size_t prefixLength=sizeof(prefix)/sizeof(wchar_t)-1,nameLength=std::wcslen(name);
    if (!nameLength || prefixLength+nameLength+1>capacity) return false;
    std::wmemcpy(key,prefix,prefixLength);
    std::wmemcpy(key+prefixLength,name,nameLength+1);
    return true;
}
inline int image_profile(char *text,size_t capacity) noexcept {
    wchar_t image[MAX_PATH]{};
    const DWORD n=GetModuleFileNameW(nullptr,image,MAX_PATH);
    wchar_t key[96+MAX_PATH]{};
    if (!n || n>=MAX_PATH || !profile_key(image,key,sizeof(key)/sizeof(wchar_t))) return 0;
    return native12::ddi_detail::registry_experiment(key,text,capacity);
}
struct Value {
    char text[256]{};
    // The names that this build did not honour (native12::admit_switches).
    char dropped[256]{};
};
// The list as the sources give it, before the classes of the names are applied.
inline Value read() noexcept {
    Value v{};
    bool valid=true;
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    SetLastError(ERROR_SUCCESS);
    const DWORD n=GetEnvironmentVariableA("AMDGPU_WDDM_D3D11_EXPERIMENT",v.text,sizeof(v.text));
    if (n || GetLastError()!=ERROR_ENVVAR_NOT_FOUND) {
        valid=n<sizeof(v.text);
    } else
#endif
    {
        int found=image_profile(v.text,sizeof(v.text));
        if (!found) found=native12::ddi_detail::registry_experiment(L"SOFTWARE\\amdgpu-wddm\\D3D11",v.text,sizeof(v.text));
        valid=found>=0;
    }
    if (!valid || !native12::ddi_detail::experiment_syntax(v.text)) v.text[0]=0;
    if (!std::strcmp(v.text,"none")) v.text[0]=0;
    return v;
}
// The list that this build honours.
inline Value resolve(bool labBuild=native12::kLabBuild) noexcept {
    Value v=read();
    native12::admit_switches(v.text,kD3D11Switches,labBuild,v.dropped);
    return v;
}
inline const Value &value() noexcept {
    static const Value value=resolve();
    return value;
}
}
// The list that this build honours, for the log: lower-case letters, digits, hyphens and commas only, else empty.
inline const char *d3d11_experiment_name() noexcept { return experiment_detail::value().text; }
// The names of the sources that this build did not honour, for the log. Empty when it honoured each name.
inline const char *d3d11_experiment_dropped() noexcept { return experiment_detail::value().dropped; }
// Whether the list names the switch exactly.
inline bool d3d11_experiment(const char *name) noexcept {
    return native12::ddi_experiment_listed(d3d11_experiment_name(),name);
}
// Whether the list turns the named default off, i.e. whether it names "<name>-off". Every default of this shell
// is read this way, as every default of the D3D12 shell is (native12::ddi_experiment_off), so a switch can only
// ever subtract from the behaviour the lab validated. A name too long for the buffer is no switch, never an
// accidental off.
inline bool d3d11_experiment_off(const char *name) noexcept {
    char text[64];
    const size_t length=name ? std::strlen(name) : 0;
    if (!length || length+5>sizeof(text)) return false;
    std::memcpy(text,name,length);
    std::memcpy(text+length,"-off",5);
    return d3d11_experiment(text);
}
// BD-099: the newest D3D11 DDI interface this process offers. The WDDM 2.2 interface is the one whose Present
// callback carries the whole DXGIDDICB_PRESENT. This switch only permits the offer: ddi-adapter.cpp also
// requires the OS-visible KMD version to be at least WDDM 2.2 (BD-153). It never raises that ceiling.
inline bool wddm2_2_offered() noexcept { return !d3d11_experiment_off("wddm22-ddi"); }
// BD-371: the same for the WDDM 2.9 interface. It also needs the KMD to report WDDM 2.9 or later, and the WDDM 2.2
// offer above (newest_ddi_level in ddi-negotiation.h).
inline bool wddm2_9_offered() noexcept { return !d3d11_experiment_off("wddm29-ddi"); }
}
