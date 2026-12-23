// SPDX-License-Identifier: MIT
#include "instance-policy.h"
#include <dxgi1_4.h>
#include "probe-adapter.h"
#include <cassert>
#include <cstdio>
using namespace native12;
static const LUID expected{0x89abcdefu,static_cast<LONG>(0xfedcba98u)};
static unsigned opens{},queries{},closes{};
static NTSTATUS open_status{},query_status{},close_status{};
static bool null_handle{};
static D3DDDI_QUERYREGISTRY_STATUS answer_status{D3DDDI_QUERYREGISTRY_STATUS_SUCCESS};
static ULONG answer_size{sizeof(DWORD)};
static DWORD answer_value{};
static NTSTATUS APIENTRY open_adapter(D3DKMT_OPENADAPTERFROMLUID* a){
 ++opens;assert(a && !a->hAdapter && a->AdapterLuid.LowPart==expected.LowPart && a->AdapterLuid.HighPart==expected.HighPart);
 if(open_status>=0 && !null_handle)a->hAdapter=0x12345678;return open_status;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO* a){
 ++queries;assert(a && a->hAdapter==0x12345678 && a->Type==KMTQAITYPE_QUERYREGISTRY);
 assert(a->PrivateDriverDataSize==sizeof(D3DDDI_QUERYREGISTRY_INFO) && a->pPrivateDriverData);
 auto info=static_cast<D3DDDI_QUERYREGISTRY_INFO*>(a->pPrivateDriverData);
 assert(info->QueryType==D3DDDI_QUERYREGISTRY_ADAPTERKEY && !info->QueryFlags.Value && info->ValueType==REG_DWORD);
 assert(!std::wcscmp(info->ValueName,L"AmdgpuWddmSparseBinding") && !info->PhysicalAdapterIndex);
 assert(!info->OutputValueSize && !info->OutputQword);
 info->Status=answer_status;info->OutputValueSize=answer_size;info->OutputDword=answer_value;return query_status;
}
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER* a){
 ++closes;assert(a && a->hAdapter==0x12345678);return close_status;
}
namespace {
struct MockAdapter1 final : IDXGIAdapter1 {
 DXGI_ADAPTER_DESC1 desc{};
 HRESULT desc_hr{S_OK};
 ULONG refs{0};
 ULONG total_addrefs{0};
 ULONG total_releases{0};
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** out) override {if(out)*out=nullptr;return E_NOINTERFACE;}
 ULONG STDMETHODCALLTYPE AddRef() override {++total_addrefs;return ++refs;}
 ULONG STDMETHODCALLTYPE Release() override {assert(refs>0);++total_releases;return --refs;}
 HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT*,void*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetParent(REFIID,void** out) override {if(out)*out=nullptr;return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE EnumOutputs(UINT,IDXGIOutput** out) override {if(out)*out=nullptr;return DXGI_ERROR_NOT_FOUND;}
 HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID,LARGE_INTEGER*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* out) override {
  if(!out)return E_INVALIDARG;
  *out=desc;
  return desc_hr;
 }
};
struct MockFactory1 final : IDXGIFactory1 {
 MockAdapter1** adapters{};
 UINT count{};
 UINT fail_index{UINT_MAX};
 HRESULT fail_hr{E_FAIL};
 MockAdapter1* fail_out_adapter{};
 bool null_out_on_ok{};
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** out) override {if(out)*out=nullptr;return E_NOINTERFACE;}
 ULONG STDMETHODCALLTYPE AddRef() override {return 1;}
 ULONG STDMETHODCALLTYPE Release() override {return 1;}
 HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID,UINT,const void*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID,const IUnknown*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID,UINT*,void*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetParent(REFIID,void** out) override {if(out)*out=nullptr;return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE EnumAdapters(UINT,IDXGIAdapter** out) override {if(out)*out=nullptr;return DXGI_ERROR_NOT_FOUND;}
 HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND,UINT) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND*) override {return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown*,DXGI_SWAP_CHAIN_DESC*,IDXGISwapChain** out) override {if(out)*out=nullptr;return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE,IDXGIAdapter** out) override {if(out)*out=nullptr;return E_NOTIMPL;}
 HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT index,IDXGIAdapter1** out) override {
  if(!out)return E_INVALIDARG;
  *out=nullptr;
  if(index==fail_index){
   if(fail_out_adapter){fail_out_adapter->AddRef();*out=fail_out_adapter;}
   return fail_hr;
  }
  if(index>=count){
   if(fail_out_adapter && fail_hr==DXGI_ERROR_NOT_FOUND){fail_out_adapter->AddRef();*out=fail_out_adapter;}
   return DXGI_ERROR_NOT_FOUND;
  }
  if(null_out_on_ok)return S_OK;
  adapters[index]->AddRef();
  *out=adapters[index];
  return S_OK;
 }
 BOOL STDMETHODCALLTYPE IsCurrent() override {return TRUE;}
};
void test_probe_adapter(){
 using namespace native12::probe;
 UINT id=0;
 assert(parse_device_id(L"0x13fe",id) && id==0x13feu);
 assert(parse_device_id(L"0X15BF",id) && id==0x15bfu);
 assert(parse_device_id(L"15bf",id) && id==0x15bfu);
 assert(parse_device_id(L"0x0001",id) && id==0x0001u);
 assert(parse_device_id(L"1",id) && id==0x0001u);
 assert(parse_device_id(L"0xFFFE",id) && id==0xFFFEu);
 assert(parse_device_id(L"fffe",id) && id==0xFFFEu);
 const wchar_t* const bad_ids[]={nullptr,L"",L"0x",L"0",L"0x0000",L"0000",L"0xFFFF",L"ffff",
                                 L"0x10000",L"10000",L"0x15bg",L"-1",L"+1",L" 0x15bf",L"0x15bf ",L"0x00001"};
 for(const wchar_t* bad:bad_ids){
  id=0xBEEFu;
  assert(!parse_device_id(bad,id) && id==0xBEEFu);
 }
 wchar_t prog[]=L"probe.exe",help[]=L"--help",opt[]=L"--device-id",val[]=L"0x15bf",eq[]=L"--device-id=0x13fe",
         bad_opt[]=L"--unknown",bad_val[]=L"0x0000",a1[]=L"C:\\a\\e.dll",a2[]=L"C:\\a\\i.dll",a3[]=L"sparse";
 wchar_t* help_argv[]={prog,help};
 assert(is_help_request(2,help_argv));
 wchar_t* help_extra[]={prog,help,a1};
 assert(!is_help_request(3,help_extra));

 DeviceFilter filter{};const wchar_t* pos[3]{};int n=0;
 wchar_t* plain[]={prog,a1,a2,a3};
 assert(parse_args(4,plain,filter,pos,3,n) && !filter.has_device_id && n==3 && pos[0]==a1 && pos[1]==a2 && pos[2]==a3);
 wchar_t* sep[]={prog,opt,val,a1,a2};
 assert(parse_args(5,sep,filter,pos,3,n) && filter.has_device_id && filter.device_id==0x15bfu && n==2 && pos[0]==a1 && pos[1]==a2);
 wchar_t* eq_after[]={prog,a1,eq,a2};
 assert(parse_args(4,eq_after,filter,pos,3,n) && filter.has_device_id && filter.device_id==0x13feu && n==2 && pos[0]==a1 && pos[1]==a2);
 // Fail-closed mutation check: partial option and positional writes are cleared when a later arg fails.
 wchar_t* partial_fail[]={prog,opt,val,a1,bad_opt};
 assert(!parse_args(5,partial_fail,filter,pos,3,n));
 assert(!filter.has_device_id && filter.device_id==0 && n==0 && pos[0]==nullptr);
 wchar_t* dup[]={prog,opt,val,eq};
 assert(!parse_args(4,dup,filter,pos,3,n) && !filter.has_device_id && filter.device_id==0 && n==0);
 wchar_t* missing_val[]={prog,opt};
 assert(!parse_args(2,missing_val,filter,pos,3,n) && !filter.has_device_id && n==0);
 wchar_t* zero_val[]={prog,opt,bad_val};
 assert(!parse_args(3,zero_val,filter,pos,3,n) && !filter.has_device_id && n==0);
 wchar_t* unk[]={prog,bad_opt};
 assert(!parse_args(2,unk,filter,pos,3,n) && !filter.has_device_id && n==0);
 wchar_t* too_many[]={prog,a1,a2};
 assert(!parse_args(3,too_many,filter,pos,1,n) && !filter.has_device_id && n==0 && pos[0]==nullptr);

 const LUID luid_bc{0x1111u,0},luid_ob{0x2222u,0},luid_phx{0x3333u,0},luid_other{0x4444u,0};
 // Default admitted list matches all 6 Nagi PCI IDs and rejects unadmitted Phoenix (0x15bf).
 for(const UINT admitted:kAdmittedDeviceIds){
  AdapterSelector s{};
  s.consider(0x1414u,admitted,0u,luid_other);
  s.consider(kAmdVendorId,admitted,kSoftwareAdapterFlag,luid_other);
  s.consider(kAmdVendorId,admitted,0u,luid_bc);
  assert(s.matches==1 && s.device_id==admitted && s.luid.LowPart==luid_bc.LowPart);
 }
 {
  AdapterSelector s{};
  s.consider(kAmdVendorId,0x15bfu,0u,luid_phx);
  assert(s.matches==0);
 }
 // Mock IDXGIFactory1 / IDXGIAdapter1 tests for select_dxgi_adapter().
 auto make_adapter=[](UINT vendor,UINT dev,UINT flags,LUID luid,HRESULT dhr=S_OK){
  MockAdapter1 a{};
  a.desc.VendorId=vendor;a.desc.DeviceId=dev;a.desc.Flags=flags;a.desc.AdapterLuid=luid;a.desc_hr=dhr;
  return a;
 };
 const LUID sentinel_luid{0xDEADBEEFu,0x12345678};
 const UINT sentinel_id=0xCAFEu;
 {
  // Null factory fails closed without touching outputs.
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(nullptr,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_luid.HighPart==sentinel_luid.HighPart && out_id==sentinel_id);
 }
 {
  // 0 matches (only Phoenix 0x15bf + WARP): default filter fails closed, outputs untouched, 0 ref leaks.
  MockAdapter1 warp=make_adapter(0x1414u,0x13feu,kSoftwareAdapterFlag,luid_other);
  MockAdapter1 phx=make_adapter(kAmdVendorId,0x15bfu,0u,luid_phx);
  MockAdapter1* list[]={&warp,&phx};
  MockFactory1 factory{};factory.adapters=list;factory.count=2;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id);
  assert(warp.refs==0 && warp.total_addrefs==1 && warp.total_releases==1);
  assert(phx.refs==0 && phx.total_addrefs==1 && phx.total_releases==1);
  // Explicit --device-id 0x15bf selects Phoenix cleanly with balanced refcounts.
  assert(select_dxgi_adapter(&factory,{true,0x15bfu},out_luid,&out_id));
  assert(out_luid.LowPart==luid_phx.LowPart && out_id==0x15bfu);
  assert(warp.refs==0 && phx.refs==0 && phx.total_addrefs==2 && phx.total_releases==2);
 }
 {
  // 1 match (BC-250 alongside Phoenix and software adapter) succeeds under default filter.
  MockAdapter1 sw=make_adapter(kAmdVendorId,0x13feu,kSoftwareAdapterFlag,luid_other);
  MockAdapter1 phx=make_adapter(kAmdVendorId,0x15bfu,0u,luid_phx);
  MockAdapter1 bc=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockAdapter1* list[]={&sw,&phx,&bc};
  MockFactory1 factory{};factory.adapters=list;factory.count=3;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==luid_bc.LowPart && out_id==0x13feu);
  assert(sw.refs==0 && phx.refs==0 && bc.refs==0);
 }
 {
  // >1 admitted matches (BC-250 + Oberon) fail closed by default; explicit --device-id disambiguates.
  MockAdapter1 bc=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockAdapter1 ob=make_adapter(kAmdVendorId,0x13fcu,0u,luid_ob);
  MockAdapter1* list[]={&bc,&ob};
  MockFactory1 factory{};factory.adapters=list;factory.count=2;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id && bc.refs==0 && ob.refs==0);
  assert(select_dxgi_adapter(&factory,{true,0x13fcu},out_luid,&out_id));
  assert(out_luid.LowPart==luid_ob.LowPart && out_id==0x13fcu && bc.refs==0 && ob.refs==0);
 }
 {
  // >1 matches with explicit --device-id also fails closed without touching outputs.
  MockAdapter1 bc1=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockAdapter1 bc2=make_adapter(kAmdVendorId,0x13feu,0u,luid_ob);
  MockAdapter1* list[]={&bc1,&bc2};
  MockFactory1 factory{};factory.adapters=list;factory.count=2;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{true,0x13feu},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id && bc1.refs==0 && bc2.refs==0);
 }
 {
  // EnumAdapters1 error with non-null [out] adapter releases it (0 leaks) and leaves outputs untouched.
  MockAdapter1 stray=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockFactory1 factory{};factory.fail_index=0;factory.fail_hr=E_FAIL;factory.fail_out_adapter=&stray;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id);
  assert(stray.refs==0 && stray.total_addrefs==1 && stray.total_releases==1);
 }
 {
  // EnumAdapters1 DXGI_ERROR_NOT_FOUND with non-null [out] adapter still releases it (0 leaks).
  MockAdapter1 stray=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockFactory1 factory{};factory.count=0;factory.fail_hr=DXGI_ERROR_NOT_FOUND;factory.fail_out_adapter=&stray;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id);
  assert(stray.refs==0 && stray.total_addrefs==1 && stray.total_releases==1);
 }
 {
  // EnumAdapters1 S_OK with null [out] adapter fails closed without touching outputs.
  MockAdapter1 bc=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc);
  MockAdapter1* list[]={&bc};
  MockFactory1 factory{};factory.adapters=list;factory.count=1;factory.null_out_on_ok=true;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id && bc.refs==0);
 }
 {
  // GetDesc1 failure releases the adapter (0 leaks) and leaves outputs untouched.
  MockAdapter1 bad_desc=make_adapter(kAmdVendorId,0x13feu,0u,luid_bc,E_FAIL);
  MockAdapter1* list[]={&bad_desc};
  MockFactory1 factory{};factory.adapters=list;factory.count=1;
  LUID out_luid=sentinel_luid;UINT out_id=sentinel_id;
  assert(!select_dxgi_adapter(&factory,{},out_luid,&out_id));
  assert(out_luid.LowPart==sentinel_luid.LowPart && out_id==sentinel_id);
  assert(bad_desc.refs==0 && bad_desc.total_addrefs==1 && bad_desc.total_releases==1);
 }
}
}
int main(){
 using Source=SparsePolicySource;
 MemoryPolicyKmt kmt{open_adapter,query_adapter,close_adapter};SparsePolicy policy{true};D3DKMT_HANDLE unresolved=99;
 assert(query_sparse_policy(expected,kmt,nullptr,&unresolved)==E_INVALIDARG && !opens && !unresolved);
 assert(query_sparse_policy(expected,kmt,&policy,nullptr)==E_INVALIDARG && !policy.sparse && !opens);
 for(unsigned i=0;i<3;++i){auto bad=kmt;if(i==0)bad.open=nullptr;if(i==1)bad.query=nullptr;if(i==2)bad.close=nullptr;
 policy.sparse=true;assert(query_sparse_policy(expected,bad,&policy,&unresolved)==E_INVALIDARG && !policy.sparse && !opens);}
 const auto resolved=[&](bool sparse,Source source){
  const unsigned before=closes;policy={};policy.sparse=!sparse;
  return query_sparse_policy(expected,kmt,&policy,&unresolved)==S_OK && policy.sparse==sparse && policy.source==source &&
         policy.status==query_status && closes==before+1 && !unresolved;
 };
 // The value as written: 1 on, 0 off. Only that 0 turns it off; anything else keeps the default on and says
 // in the source why, so that the caller logs it.
 answer_value=1;assert(resolved(true,Source::RegistryOn));
 answer_value=0;assert(resolved(false,Source::RegistryOff));
 answer_value=2;assert(resolved(true,Source::Invalid));
 answer_value=0xffffffffu;assert(resolved(true,Source::Invalid));
 answer_value=1;answer_size=8;assert(resolved(true,Source::Invalid));
 answer_size=0;assert(resolved(true,Source::Invalid));answer_size=sizeof(DWORD);
 answer_status=D3DDDI_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW;assert(resolved(true,Source::Invalid));
 answer_status=D3DDDI_QUERYREGISTRY_STATUS_MAX;assert(resolved(true,Source::Invalid));
 // The payload's FAIL does not say that the value is 0: the default stays, whatever the output fields hold.
 answer_status=D3DDDI_QUERYREGISTRY_STATUS_FAIL;answer_value=1;assert(resolved(true,Source::Unreadable));
 answer_value=0;assert(resolved(true,Source::Unreadable));
 answer_status=D3DDDI_QUERYREGISTRY_STATUS_SUCCESS;
 // The system names the value as not found: the default, on. The output fields are not read.
 query_status=static_cast<NTSTATUS>(0xc0000034u);assert(resolved(true,Source::Default));
 // A key that cannot be asked: the default again, and the call itself succeeds. Its fields are not read.
 answer_value=1;
 const auto failure=static_cast<NTSTATUS>(0xc0000001u);
 query_status=failure;assert(resolved(true,Source::Unreadable));
 query_status=0x103;assert(resolved(true,Source::Unreadable));query_status=0;
 // Open and close failures are errors of the call; a failed close hands the handle over.
 const unsigned asked=queries;
 open_status=failure;policy.sparse=true;
 assert(query_sparse_policy(expected,kmt,&policy,&unresolved)==HRESULT_FROM_NT(failure) && !policy.sparse && queries==asked);open_status=0;
 null_handle=true;assert(query_sparse_policy(expected,kmt,&policy,&unresolved)==E_UNEXPECTED && !policy.sparse && queries==asked);null_handle=false;
 unsigned closed=closes;
 open_status=0x103;assert(query_sparse_policy(expected,kmt,&policy,&unresolved)==E_UNEXPECTED && !policy.sparse && queries==asked && closes==closed+1);open_status=0;
 const auto close_failure=static_cast<NTSTATUS>(0xc000000du);
 close_status=close_failure;closed=closes;
 assert(query_sparse_policy(expected,kmt,&policy,&unresolved)==HRESULT_FROM_NT(close_failure) && !policy.sparse &&
        policy.source==Source::Unreadable && unresolved==0x12345678 && closes==closed+1);
 close_status=0x103;
 assert(query_sparse_policy(expected,kmt,&policy,&unresolved)==E_UNEXPECTED && !policy.sparse && unresolved==0x12345678);
 close_status=0;
 assert(resolved(true,Source::RegistryOn));
 test_probe_adapter();
 std::puts("PASS instance policy: value 1 on, only 0 off, named not found, invalid and unreadable all keep the "
           "default on, close failure hands the adapter over, probe --device-id parser and DXGI adapter selection");
}
