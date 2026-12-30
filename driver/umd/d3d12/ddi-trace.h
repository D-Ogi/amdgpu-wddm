/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include "stdio-log.h"
#include "experiment-class.h"
#pragma comment(lib,"advapi32.lib") // RegGetValueW: the application profile below

namespace native12 {
// Opt-in for one diagnostic process, sampled once. Names and scalar outcomes
// and selected public scalar request/output fields only: no resource contents,
// handles or private pointers.
// AMDGPU_WDDM_DDI_TRACE: 1 is the full trace, two lines per call, on the AMDGPU_WDDM_LOG sink (stdio-log.h:
// nothing unless that switch names one). 2 is failures only, for a process that makes millions of calls:
// nothing on success, one debugger-output line per failed call or reported device error, and silence after the
// budget is spent. BD-167: a lab build's switch (build-umd-d3d12.ps1 -Lab); a release shell has no lookup of the
// name and behaves as with it unset.
inline int ddi_trace_mode() noexcept {
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    static const int mode=[]() noexcept {
        char value[2]{};
        if(GetEnvironmentVariableA("AMDGPU_WDDM_DDI_TRACE",value,sizeof(value))!=1)return 0;
        return value[0]=='1'?1:value[0]=='2'?2:0;
    }();
    return mode;
#else
    return 0;
#endif
}
inline bool ddi_trace_enabled() noexcept {return ddi_trace_mode()==1;}
inline std::atomic<uint64_t> ddi_trace_sequence{};
inline std::atomic<int32_t> ddi_failure_budget{4096};
// A refusal the shell decided, written whether or not any switch is on: to the AMDGPU_WDDM_LOG sink when the
// process named one, and always one line to the debugger channel, as engine-ddi's log_refusal does. The channel
// costs a raised-and-swallowed exception when nothing listens, and a refusal happens once per declined object,
// never per frame; capture-share and any attached debugger record the line. One budget bounds both channels, so
// a process that declines in a loop - which a survivable refusal invites (BD-075) - cannot be slowed by this
// diagnostic without bound. No handles, no pointers and no resource contents: names and scalars only.
inline std::atomic<int32_t> ddi_refusal_budget{4096};
inline void ddi_refusal(_Printf_format_string_ const char* format,...) noexcept {
    if(ddi_refusal_budget.fetch_sub(1,std::memory_order_relaxed)<=0)return;
    char text[600];
    va_list args;
    va_start(args,format);
    std::vsnprintf(text,sizeof(text),format,args);
    va_end(args);
    amdgpu_wddm_log::print("amdgpu_wddm_d3d12: %s\n",text);
    char line[640];
    std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 %s\n",text);
    OutputDebugStringA(line);
}
inline void ddi_failure_note(const char* name,HRESULT outcome) noexcept {
    if(ddi_trace_mode()!=2 || ddi_failure_budget.fetch_sub(1,std::memory_order_relaxed)<=0)return;
    LARGE_INTEGER now{};QueryPerformanceCounter(&now);
    char line[192];
    std::snprintf(line,sizeof(line),"amdgpu_wddm_d3d12 failure name=%s status=%08lx qpc=%lld thread=%lu\n",
        name,static_cast<unsigned long>(outcome),now.QuadPart,GetCurrentThreadId());
    OutputDebugStringA(line);
}
// Failure-chain records share the configured file sink with engine and ICD messages. The trace-mode switch
// must not hide the operation that first failed or the removal callback (BD-180). No success-path timing,
// handles or payloads; a separate bounded counter keeps failure loops from filling a recording.
inline std::atomic<unsigned> ddi_chain_budget{4096};
inline void ddi_chain_failure(const char* site,HRESULT code,unsigned operation=0) noexcept {
    if(!amdgpu_wddm_log::enabled())return;
    unsigned left=ddi_chain_budget.load(std::memory_order_relaxed);
    while(left && !ddi_chain_budget.compare_exchange_weak(left,left-1,std::memory_order_relaxed)){}
    if(!left)return;
    LARGE_INTEGER now{};QueryPerformanceCounter(&now);
    amdgpu_wddm_log::print("d3d12-chain site=%s code=%08lx op=%u pid=%lu thread=%lu qpc=%lld\n",
        site,static_cast<unsigned long>(code),operation,GetCurrentProcessId(),GetCurrentThreadId(),now.QuadPart);
}
// AMDGPU_WDDM_D3D12_EXPERIMENT names deviations from the driver's behaviour, for a measurement that needs
// them: one name or several separated by commas. Empty, "none" or unknown names mean none. Read once per
// process.
//
// Every name that the shell reads has a row in kD3D12Switches below, and the row gives the class of the switch
// (experiment-class.h). A release build honours the Feature and Accepted rows only. It drops a Lab name and a
// name with no row from the list, whichever source named it. The text below marks each Lab switch.
//
// **Every validated behaviour is the driver's default and needs no switch, no profile and no variable.** A
// switch is only ever how an operator turns one OFF again, for a bisect or a rollback without a new binary,
// and every such name ends in "-off". The defaults and their off switches:
//   raytracing-tier-off: the adapter reports D3D12 RaytracingTier NOT_SUPPORTED instead of the tier the
//     engine computed (adapter-caps.cpp, engine-ddi set_raytracing_tier_reporting).
//   recording-bind-off: the command-list recording entry is not published (device-engine.cpp, lever L2).
//   retire-handoff-off: submissions keep the release sequence instead of leaving it to the resource DDIs
//     (device-engine.cpp, lever L3).
//   deferred-replay-off: recording calls make their engine calls in line, with no ring and no worker thread
//     (device-engine.cpp).
//   adaptive-replay-off: disables adaptive short-list inline replay (Fast-Path 1C), routing even short command
//     lists through the deferred replay worker ring from their first op (device-engine.cpp).
//   null-draw-ceiling: drops pure draw and dispatch calls (DrawInstanced, DrawIndexedInstanced, Dispatch,
//     DispatchMesh, ExecuteIndirect) before invoking the engine so lab ceiling runs can measure the zero-engine-
//     draw CPU upper bound. Lab: compiled out completely in release builds.
//   direct-entry-off: the graphics list table keeps the shell's entry for the value-only recording calls
//     instead of engine-ddi's direct entry, which writes their ring entries itself (native-tables.cpp; trial 327:
//     +3.8 % at Witcher 3 LOW). recording-bind-off or deferred-replay-off implies it.
//   release-two-phase-off: engine-ddi waits for one snapshot per release, not two (device-engine.cpp, F1 of
//     the trial 245 report, M15.8). Lab: it turns off a protection against the release of memory in use.
//   import-progress-gate-off: a released import is not held for the device-wide progress of its release
//     (heap-import.cpp, ImportReleasePolicy, F2). Lab, for the same reason.
//   import-quarantine-off: no release delay, no caps (heap-import.cpp, F3). Lab, for the same reason.
//   fence-wait-accept-off: a queue wait on a fence of another device loses the device, the answer of earlier
//     builds (native-queue-ddi.cpp). Lab: the application loses its device.
//   shared-create-retry-off: a shareable allocation does not ask the runtime for the shared form first
//     (heap-import.cpp). Lab: the path without the request is not a product path.
//   import-residency-release-on: an imported heap gives the driver's own residency reference back, the
//     BD-052 change of 00e8e0fc (heap-import.cpp, release_import_residency). The default keeps the hold,
//     because with the release on, internal engine memory was paged out under the GFX CP (3DMark start,
//     tester.36). This arm is for lab trials of the tester.37 rework only. Lab: with the arm on, 3DMark Time
//     Spy faults the GPU and the system stops with 0x116. A release shell thus always keeps the hold.
//   import-residency-hold-on: still accepted, changes nothing (the hold is the default).
//   shader-model-68-off: the adapter reports shader model 6.7 at most, and no 1091 answer (shader-model-limit.h,
//     engine-ddi set_shader_model_ceiling, M840). The setting ShaderModelLimit has replaced this name and the next one,
//     and a program's own value of it wins over them. They stay for the profiles that earlier releases stored.
//   shader-model-67-off: the adapter reports shader model 6.6 at most; it wins over shader-model-68-off.
//   scanout-flip-off: a swap-chain primary is always the composed one, never a scan-out primary
//     (scanout-mode.h, M15.14 increment 3; trial 478).
//   raytracing-tier12-off: the adapter reports RaytracingTier 1.1 and shader model 6.8 at most, and the
//     acceleration structure and state object slots refuse opacity micromaps, SERIALIZE and DESERIALIZE
//     (adapter-caps.cpp, device-engine.cpp, engine-ddi set_raytracing_tier12_reporting and
//     set_raytracing_tier12_commands). Lab: a release shell always reports the tier that the engine has.
//   linear-algebra-tier1: allows an ABI 1.17 engine's Linear Algebra Tier 1.0 capability to be reported to
//     applications (adapter-caps.cpp, engine-ddi set_linear_algebra_reporting). Lab: a release shell always
//     keeps Linear Algebra at Tier 0 until mandatory conformance passes.
//   engine-layout-buffers-off: a committed buffer on a GPU-only heap gets no ENGINE LAYOUT record and no BC2A blob
//     (heap-import.cpp, shared-buffer-record.h; BD-373 step 5), the answer of earlier builds: a D3D12 open of a
//     shared D3D12 buffer is then refused at the record length. The record is the default because the lab probe
//     (tools/win/shared-interop, unit A, 2026-11-13) measured that the runtime keeps the 240 bytes and that a
//     create costs the same with and without it.
//   private-tiled-off: a committed texture inside the shareable envelope (engine-ddi shared_surface_shape: 2D,
//     one mip, a COMPOSED format, a GPU-only heap) is forced to the linear LB7A surface before allocation
//     (BD-217), disabling the 64-bit EnvelopeCreate::Probe default.
//   private-slab-off: disables PrivateCommittedSlabPool in engine-ddi (Wave 9B), forcing every eligible private
//     GPU-only committed resource <= 2 MiB back to a dedicated kernel allocation.
//   shadow-primary-off: disables 64-bit OPTIMAL shadow backing for eligible linear render-target primaries,
//     rendering directly into the linear primary surface instead of copying on Flip/redirected-Flip present.
//
// Three names are still opt-in:
//   present-cached: the swap-chain surface is placed in the Cached aperture (heap-import.cpp). dxgkrnl
//     refuses Cached on a PRIMARY allocation (trial 105), so it needs present-noprimary with it.
//   present-noprimary: the swap-chain buffers are not PRIMARY (heap-import.cpp), which also forfeits the
//     scanout route. Measured gain of the pair under the CPU compositor, none under the GPU one (K115).
//   private-tiled: opts a 32-bit process into EnvelopeCreate::Probe (on 32-bit processes Linear stays the
//     default to preserve BD-210 VA headroom; on 64-bit processes Probe is already the default).
// One more name asks for a diagnostic rather than a deviation:
//   replay-log: with deferred replay on, the replay lines also go to a file of their own (replay-log.h), for a
//     game whose stderr nobody reads. It changes no behaviour; it costs the writes.
// The positive names of the defaults (raytracing-tier, recording-bind, retire-handoff, deferred-replay,
// engine-layout-buffers, the lab name of the trials before the record became the default) are
// still accepted and do nothing, so that an older trial string or profile naming them still resolves.
//
// Where the list comes from:
//   1. AMDGPU_WDDM_D3D12_EXPERIMENT in the process environment, "none" and empty included. When it exists, it is
//      the whole list: a trial sets it so that it never inherits a profile or the machine-wide value. Lab builds
//      only (BD-167): a release shell skips this source.
//   2. the REG_SZ value "Experiment" of HKLM\SOFTWARE\amdgpu-wddm\D3D12\Applications\<image file name>, the
//      application profile (M15.7), for an application-specific workaround shipped by the package.
//   3. the REG_SZ value "Experiment" of HKLM\SOFTWARE\amdgpu-wddm\D3D12, which turns a default off for the
//      whole machine without replacing the binary.
// Without the variable, the list is the profile's list followed by the machine-wide list (combine_experiment), so a
// profile adds to the machine-wide switches and does not replace them. A profile of exactly "none" is the one
// exception: that game runs with no switch, the machine-wide ones included. A value of either source that is
// outside the syntax or too long gives no switch at all, as before. Registry key names compare without case; both
// values take the same syntax.
enum class DdiExperimentSource : unsigned {
    None,               // no variable, no profile for this image and no machine-wide value
    Environment,        // AMDGPU_WDDM_D3D12_EXPERIMENT, "none" and empty included (lab builds only)
    Profile,            // the image's application profile alone
    Machine,            // the machine-wide value under HKLM\SOFTWARE\amdgpu-wddm\D3D12 alone
    Invalid,            // a value outside the syntax or too long: no switch
    ProfileAndMachine,  // the profile's list followed by the machine-wide list
};
struct DdiExperimentValue {
    char text[256]{};
    DdiExperimentSource source{DdiExperimentSource::None};
    // The names that this build did not honour, and their counts (admit_switches).
    char dropped[256]{};
    SwitchAdmission admission{};
};
// Every switch name that this shell reads, with its class. One row on one line: the control application's test
// reads these rows from this file. Add the row before the first read of a new name, because a name with no row
// is dropped.
inline constexpr SwitchRow kD3D12Switches[]={
    {"raytracing-tier-off",SwitchClass::Feature},
    {"raytracing-tier12-off",SwitchClass::Lab},
    {"shader-model-68-off",SwitchClass::Feature},
    {"shader-model-67-off",SwitchClass::Feature},
    {"recording-bind-off",SwitchClass::Feature},
    {"retire-handoff-off",SwitchClass::Feature},
    {"deferred-replay-off",SwitchClass::Feature},
    {"adaptive-replay-off",SwitchClass::Feature},
    {"direct-entry-off",SwitchClass::Feature},
    {"async-pso-off",SwitchClass::Feature},
    {"scanout-flip-off",SwitchClass::Feature},
    {"present-cached",SwitchClass::Feature},
    {"present-noprimary",SwitchClass::Feature},
    {"private-tiled",SwitchClass::Feature},
    {"private-tiled-off",SwitchClass::Feature},
    {"private-slab-off",SwitchClass::Feature},
    {"shadow-primary-off",SwitchClass::Feature},
    {"replay-log",SwitchClass::Feature},
    {"release-two-phase-off",SwitchClass::Lab},
    {"import-progress-gate-off",SwitchClass::Lab},
    {"import-quarantine-off",SwitchClass::Lab},
    {"import-residency-release-on",SwitchClass::Lab},
    {"fence-wait-accept-off",SwitchClass::Lab},
    {"shared-create-retry-off",SwitchClass::Lab},
    {"linear-algebra-tier1",SwitchClass::Lab},
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    {"null-draw-ceiling",SwitchClass::Lab},
    {"shadow-primary",SwitchClass::Lab},
#endif
    {"engine-layout-buffers-off",SwitchClass::Feature},
    {"feature-level-12-2-off",SwitchClass::Feature},
    {"vrs-tier-off",SwitchClass::Feature},
    {"sampler-feedback-off",SwitchClass::Feature},
    {"raytracing-tier",SwitchClass::Accepted},
    {"recording-bind",SwitchClass::Accepted},
    {"retire-handoff",SwitchClass::Accepted},
    {"deferred-replay",SwitchClass::Accepted},
    {"import-residency-hold-on",SwitchClass::Accepted},
    {"engine-layout-buffers",SwitchClass::Accepted},
    {"scanout-flip",SwitchClass::Accepted},
    {"scanout-flip-",SwitchClass::Accepted,true},
};
namespace ddi_detail {
inline bool experiment_syntax(const char* text) noexcept {
    for(const char* p=text;*p;++p)
        if(!((*p>='a' && *p<='z') || (*p>='0' && *p<='9') || *p=='-' || *p==','))return false;
    return true;
}
// The profile key of an image path: the file name after the last separator, under the Applications key.
inline bool application_profile_key(const wchar_t* image,wchar_t* key,size_t capacity) noexcept {
    static constexpr wchar_t prefix[]=L"SOFTWARE\\amdgpu-wddm\\D3D12\\Applications\\";
    const wchar_t* name=image;
    for(const wchar_t* p=image;*p;++p)if(*p==L'\\' || *p==L'/')name=p+1;
    const size_t prefix_length=sizeof(prefix)/sizeof(wchar_t)-1,name_length=std::wcslen(name);
    if(!name_length || prefix_length+name_length+1>capacity)return false;
    std::wmemcpy(key,prefix,prefix_length);
    std::wmemcpy(key+prefix_length,name,name_length+1);
    return true;
}
// The registry view of every HKLM read of the shell. The installer and the control application write
// HKLM\SOFTWARE\amdgpu-wddm in the 64-bit view; the x86 shell of a 32-bit process would otherwise read the empty
// WOW6432Node copy (the x86 router reads the 64-bit view as well). 0 on x64 keeps that image as it was.
inline constexpr DWORD registry_view=sizeof(void*)==4?RRF_SUBKEY_WOW6464KEY:0;
// The "Experiment" value of one key into text, 1 when found, 0 when the key or the value does not exist, -1
// when the value is not a string of the syntax that fits.
inline int registry_experiment(const wchar_t* key,char* text,size_t capacity) noexcept {
    wchar_t value[256]{};DWORD bytes=sizeof(value);
    const LSTATUS status=RegGetValueW(HKEY_LOCAL_MACHINE,key,L"Experiment",RRF_RT_REG_SZ|registry_view,nullptr,value,&bytes);
    if(status==ERROR_FILE_NOT_FOUND)return 0;
    if(status!=ERROR_SUCCESS)return -1;
    size_t i=0;
    for(;value[i];++i){
        if(i+1>=capacity || value[i]>0x7F)return -1;
        text[i]=static_cast<char>(value[i]);
    }
    text[i]=0;
    return 1;
}
// The profile's list for this process into text, with the same three outcomes. An image whose name cannot be
// read has no profile, which leaves the machine-wide value to answer.
inline int application_profile(char* text,size_t capacity) noexcept {
    wchar_t image[MAX_PATH]{};
    const DWORD n=GetModuleFileNameW(nullptr,image,MAX_PATH);
    wchar_t key[96+MAX_PATH]{};
    if(!n || n>=MAX_PATH || !application_profile_key(image,key,sizeof(key)/sizeof(wchar_t)))return 0;
    return registry_experiment(key,text,capacity);
}
inline int machine_experiment(char* text,size_t capacity) noexcept {
    return registry_experiment(L"SOFTWARE\\amdgpu-wddm\\D3D12",text,capacity);
}
// The list of the two registry sources. found is 1 (text holds the value), 0 (no value) or -1 (not a string of the
// syntax that fits). A found value outside the syntax counts as -1. "none" of the machine-wide value adds nothing;
// "none" of the profile ends the list empty. Each value is at most 255 characters; a joined list longer than the
// buffer gives Invalid, never a cut list.
inline DdiExperimentValue combine_experiment(int profile_found,const char* profile,int machine_found,const char* machine) noexcept {
    DdiExperimentValue v{};
    if(profile_found>0 && !experiment_syntax(profile))profile_found=-1;
    if(machine_found>0 && !experiment_syntax(machine))machine_found=-1;
    if(profile_found<0 || machine_found<0){v.source=DdiExperimentSource::Invalid;return v;}
    if(profile_found>0 && !std::strcmp(profile,"none")){v.source=DdiExperimentSource::Profile;return v;}
    const bool machine_adds=machine_found>0 && machine[0] && std::strcmp(machine,"none");
    const size_t pl=profile_found>0?std::strlen(profile):0,ml=machine_adds?std::strlen(machine):0;
    if(pl+ml+(pl && ml?1:0)+1>sizeof(v.text)){v.source=DdiExperimentSource::Invalid;return v;}
    if(pl)std::memcpy(v.text,profile,pl);
    if(pl && ml)v.text[pl]=',';
    if(ml)std::memcpy(v.text+pl+(pl?1:0),machine,ml);
    v.text[pl+ml+(pl && ml?1:0)]=0;
    v.source=profile_found>0 && machine_found>0?DdiExperimentSource::ProfileAndMachine
            :profile_found>0?DdiExperimentSource::Profile
            :machine_found>0?DdiExperimentSource::Machine:DdiExperimentSource::None;
    if(!std::strcmp(v.text,"none"))v.text[0]=0;
    return v;
}
// BD-167: the environment variable is a source in a lab build only (AMDGPU_WDDM_LAB_FLAVOUR, build-umd-d3d12.ps1 -Lab). A
// release shell has no lookup of it, so the name is not in the DLL, and the profile and the machine-wide value,
// which only an administrator writes, are its sources. This is the list as the sources give it, before the classes
// of the names are applied.
inline DdiExperimentValue read_experiment() noexcept {
    DdiExperimentValue v{};
#ifdef AMDGPU_WDDM_LAB_FLAVOUR
    SetLastError(ERROR_SUCCESS);
    const DWORD n=GetEnvironmentVariableA("AMDGPU_WDDM_D3D12_EXPERIMENT",v.text,sizeof(v.text));
    if(n || GetLastError()!=ERROR_ENVVAR_NOT_FOUND){
        v.source=n<sizeof(v.text)?DdiExperimentSource::Environment:DdiExperimentSource::Invalid;
    } else
#endif
    {
        char profile[sizeof(v.text)]{},machine[sizeof(v.text)]{};
        const int profile_found=application_profile(profile,sizeof(profile));
        const int machine_found=machine_experiment(machine,sizeof(machine));
        v=combine_experiment(profile_found,profile,machine_found,machine);
    }
    if(v.source==DdiExperimentSource::Invalid || !experiment_syntax(v.text)){
        v.text[0]=0;v.source=DdiExperimentSource::Invalid;
    }
    if(!std::strcmp(v.text,"none"))v.text[0]=0;
    return v;
}
// The list that this build honours: the list of the sources without the names that the class rule drops.
inline DdiExperimentValue resolve_experiment(bool lab_build=kLabBuild) noexcept {
    DdiExperimentValue v=read_experiment();
    v.admission=admit_switches(v.text,kD3D12Switches,lab_build,v.dropped);
    return v;
}
}
// Read once per process.
inline const DdiExperimentValue& ddi_experiment_value() noexcept {
    static const DdiExperimentValue value=ddi_detail::resolve_experiment();
    return value;
}
// The list as given, for traces: lower-case letters, digits, hyphens and commas only, else empty.
inline const char* ddi_experiment_name() noexcept {return ddi_experiment_value().text;}
// Whether the comma-separated list names the switch exactly.
inline bool ddi_experiment_listed(const char* list,const char* name) noexcept {
    if(!list || !name || !name[0])return false;
    const size_t length=std::strlen(name);
    for(const char* given=list;*given;){
        const char* end=std::strchr(given,',');
        const size_t size=end?static_cast<size_t>(end-given):std::strlen(given);
        if(size==length && !std::memcmp(given,name,length))return true;
        given+=size+(end?1:0);
    }
    return false;
}
inline bool ddi_experiment(const char* name) noexcept {return ddi_experiment_listed(ddi_experiment_name(),name);}
// One line per process for the names that this build did not honour. A switch that does nothing is thus visible
// in the log. The device creation calls this.
inline void ddi_experiment_report() noexcept {
    static std::atomic_flag reported;
    const DdiExperimentValue& value=ddi_experiment_value();
    if(!value.dropped[0] || reported.test_and_set(std::memory_order_relaxed))return;
    amdgpu_wddm_log::print(
        "amdgpu_wddm_d3d12: experiment names not honoured by this build: %s (lab-only %u, unknown %u)\n",
        value.dropped,value.admission.lab,value.admission.unknown);
}
// M15.14 increment 2 spelled the scan-out mode with the geometry it was for, as one token -
// "scanout-flip-1920x1200" - because the kernel driver then admitted a flip at the POST geometry only.
// Increment 3 compares the chain with the source mode the kernel driver publishes (scanout-mode.h), so the
// geometry in the token is no longer compared: the token still parses, and reads as an explicit on, so that a
// lab script written for increment 2 keeps working. Width and height are written on true only.
inline bool ddi_experiment_scanout(const char* list,unsigned* width,unsigned* height) noexcept {
    static const char prefix[]="scanout-flip-";
    const size_t length=sizeof(prefix)-1;
    if(!list || !width || !height)return false;
    for(const char* given=list;*given;){
        const char* end=std::strchr(given,',');
        const size_t size=end?static_cast<size_t>(end-given):std::strlen(given);
        if(size>length && !std::memcmp(given,prefix,length)){
            unsigned value[2]{0,0};unsigned digits[2]{0,0};unsigned part=0;
            size_t i=length;
            for(;i<size;++i){
                const char c=given[i];
                if(c=='x'){if(part)break;++part;continue;}
                if(c<'0' || c>'9')break;
                if(digits[part]>=5)break;                 // 16384 is the widest surface either shell makes
                value[part]=value[part]*10u+unsigned(c-'0');++digits[part];
            }
            if(i==size && part==1 && digits[0] && digits[1] && value[0] && value[1]){
                *width=value[0];*height=value[1];
                return true;
            }
        }
        given+=size+(end?1:0);
    }
    return false;
}
inline bool ddi_experiment_scanout(unsigned* width,unsigned* height) noexcept {
    return ddi_experiment_scanout(ddi_experiment_name(),width,height);
}
// Whether the list turns the named default off, i.e. whether it names "<name>-off". Every default of this
// driver is read this way, so that the behaviour an application gets is the one the lab validated and a
// switch can only ever subtract from it. A name too long for the buffer is no switch, never an accidental off.
inline bool ddi_experiment_off(const char* name) noexcept {
    char text[64];
    const size_t length=name?std::strlen(name):0;
    if(!length || length+5>sizeof(text))return false;
    std::memcpy(text,name,length);
    std::memcpy(text+length,"-off",5);
    return ddi_experiment(text);
}
// A formatted line of the failures-only mode, under the same budget.
inline void ddi_mode2_note(const char* text) noexcept {
    if(ddi_trace_mode()!=2 || ddi_failure_budget.fetch_sub(1,std::memory_order_relaxed)<=0)return;
    OutputDebugStringA(text);
}
inline uint64_t ddi_trace_begin(const char* name) noexcept {
    if(ddi_trace_mode()==2)return 1;
    if(!ddi_trace_enabled())return 0;
    const auto id=ddi_trace_sequence.fetch_add(1,std::memory_order_relaxed)+1;
    LARGE_INTEGER now{};QueryPerformanceCounter(&now);
    amdgpu_wddm_log::print("{\"event\":\"ddi\",\"edge\":\"begin\",\"sequence\":%llu,\"name\":\"%s\",\"qpc\":%lld,\"thread\":%lu}\n",
        static_cast<unsigned long long>(id),name,now.QuadPart,GetCurrentThreadId());
    amdgpu_wddm_log::flush();return id;
}
inline void ddi_trace_end(const char* name,uint64_t id,HRESULT outcome) noexcept {
    if(!id)return;
    if(ddi_trace_mode()==2){if(FAILED(outcome) && outcome!=E_PENDING)ddi_failure_note(name,outcome);return;}
    LARGE_INTEGER now{};QueryPerformanceCounter(&now);
    amdgpu_wddm_log::print("{\"event\":\"ddi\",\"edge\":\"end\",\"sequence\":%llu,\"name\":\"%s\",\"qpc\":%lld,\"thread\":%lu,\"status\":\"%08lx\"}\n",
        static_cast<unsigned long long>(id),name,now.QuadPart,GetCurrentThreadId(),static_cast<unsigned long>(outcome));
    amdgpu_wddm_log::flush();
}
}
