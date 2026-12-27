/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* A read or a write behind the end of a guarded pool block, or any other processor fault inside a case,
 * is a failure of that case and not a reason to lose the result of the run. The filter below reports it
 * and the handler lets the next case start. An exit code alone cannot name the case that faulted. */
static int RouteFault(const char* name,unsigned long code)
{
 g_checks++;g_failures++;
 printf("    FAIL  %s faulted with exception 0x%08lX\n",name,code);
 return 1; /* EXCEPTION_EXECUTE_HANDLER */
}

// Exercise the new format on every accepted builder range, not just constructors.
static int RouteQueuedVisit(const void* data,unsigned capacity,PAGING_ADDRESS start,
 unsigned bytes,int va,PAGING_PRIVATE_VISITOR visitor,void* context)
{
 unsigned offset=0;
 int valid=PagingPrivateVisit(data,capacity,start,bytes,va,visitor,context);
 if(!valid)return 0;
 while(offset+PAGING_PRIVATE_HEADER_BYTES<=capacity) {
  const unsigned* r=(const unsigned*)((const unsigned char*)data+offset);
  unsigned size,i;const unsigned char* slot;int whole;PAGING_ADDRESS address;
  if(!r[0])break;
  check(r[5]==PAGING_PRIVATE_QUEUED_DIRECT || r[5]==PAGING_PRIVATE_QUEUED_NATIVE ||
        r[5]==PAGING_PRIVATE_QUEUED_DIRECT_WHOLE,"every published record owns queue storage");
  size=PagingPrivateQueuedSize(r[5],r[1]);
  check(size && size<=capacity-offset && !((size_t)r&7),"queued private extent and alignment");
  if(!size || size>capacity-offset)return 0;
  /* A whole-record slot is named by the GPU virtual address of its DMA range, a per-DWORD slot by the
   * command offset alone (paging_private.c Walk). */
  whole=r[5]==PAGING_PRIVATE_QUEUED_DIRECT_WHOLE;
  address=whole?(((PAGING_ADDRESS)r[4]<<32)|r[3])+r[2]:r[2];
  slot=PagingPrivateQueueSlot((void*)r,size,address,r[1],whole);
  check(slot!=NULL,"direct builder output exposes an actual queue slot");
  if(slot)for(i=0;i<PAGING_PRIVATE_JOB_BYTES;i++)check(!slot[i],"new queue ownership is clear");
  offset+=size;
 }
 return valid;
}
#define PagingPrivateVisit RouteQueuedVisit

static void SaveQueuedFixture(const char* name,const void* data,unsigned privateBytes,
 ULONGLONG start,unsigned bytes,unsigned va,unsigned expected)
{
 char folder[512],path[600];size_t required=0;FILE* file=NULL;
 unsigned header[4]={privateBytes,bytes,va,expected};
 if(getenv_s(&required,folder,sizeof(folder),"BC250_QUEUE_FIXTURE_DIR") || !required)return;
 check(sprintf_s(path,sizeof(path),"%s/%s",folder,name)>0,"builder fixture path");
 check(!fopen_s(&file,path,"wb") && file,"builder fixture opened");
 if(!file)return;
 check(fwrite(header,sizeof(header),1,file)==1 && fwrite(&start,sizeof(start),1,file)==1 &&
       fwrite(data,privateBytes,1,file)==1,"actual builder record exported");
 check(!fclose(file),"builder fixture closed");
}

static PAGING_PT_SHADOW_SLOT route_shadow_slots[4];
/* The bits that mark which table pages of the segment hold 64 KiB leaf entries, as a start allocates them. */
static ULONG route_table64k_bits[1];
static void* route_index_buckets[BC250_OBJECT_INDEX_BUCKETS];

/* Put the table storage of the host test at one physical address. A case that builds the VidMm state by
 * hand, instead of starting an adapter, must put the same address in both places: the state the extracted
 * code reads, and the address MmGetPhysicalAddress gives back for a pointer into that storage. */
static void route_storage_at(BC250_VIDMM* vm, ULONGLONG physical, ULONGLONG length)
{
 vm->SegmentPhysical=physical;vm->SegmentLength=length;storage_physical=physical;
}

static void case_kmd_routes(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 BC250_DEVICE dev={{0x200000000ll},0x100000000ull,0x100000,NULL,0,0,0,0};
 BC250_GFX gfx={1,{0,0},&g_adev,0,NULL,0};BC250_PAGING_STREAM st;
 u32 buf[256];u64 out;unsigned written;static u64 scratch[16];
 struct amdgpu_vmhub*hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"actual route window configured");
 memset(&st,0,sizeof(st));st.Device=&dev;st.Gfx=&gfx;st.Root=4096;st.Payload=buf;st.CommandOffset=128;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 translated=0x12345123ull;isSystem=1;
 check(PagingResolve(&st,0,64,&out) && out==(translated|PAGING_SYSTEM_ADDRESS),"actual resolver preserves system physical address and offset");
 check(PagingEmit(&st,buf,256,out,0x100000200ull,64,&written)==0 && written==83,"system to local builds mapped transfer");
 check(buf[8+3]==97 && buf[33+3]==(u32)(gfx.PagingWindow.mc+0x123) && buf[33+5]==0x200,"actual route marker includes prior command offset and uses source window");
 /* The entries of a mapped transfer go to the slots the window reserved for them, and the entry of a
  * mapped page carries that page. The window holds one slot a side, so the unused side stays empty. */
 check(PagingEmit(&st,buf,256,out,0x100000200ull,64,&written)==0 &&
       (((u64)buf[2]<<32)|buf[1])==gfx.PagingWindow.table && buf[3]==3 &&
       ((((u64)buf[5]<<32)|buf[4])&AMDGPU_PTE_ADDR_MASK)==(translated&~4095ull) &&
       (((u64)buf[7]<<32)|buf[6])==0,
       "a mapped transfer writes its entries to the reserved slots of the window");
 check(PagingEmit(&st,buf,256,0x100000200ull,out,64,&written)==0 && buf[33+5]==(u32)(gfx.PagingWindow.mc+4096+0x123),"local to system uses destination window");
 check(PagingEmit(&st,buf,256,out,out,64,&written)==0 && buf[4]!=0 && buf[6]!=0,"system to system maps two separate slots");
 st.Fill=1;st.Pattern=0xABCD1234;out=(0x12345200ull|PAGING_SYSTEM_ADDRESS);
 check(PagingEmit(&st,buf,256,0,out,64,&written)==0 && written==81 && buf[33]==SDMA_PKT_HEADER_OP(SDMA_OP_CONST_FILL) && buf[36]==st.Pattern,"system fill uses mapped transaction and preserves pattern");
 st.Fill=0;isSystem=0;translated=0x200000200ull;
 check(PagingResolve(&st,0,64,&out) && out==0x100000200ull,"local resolver retains physical-to-MC conversion");
 check(PagingEmit(&st,buf,256,out,out+64,64,&written)==0 && written==7,"local/local keeps direct packet path");
 isSystem=1;translated=0x1000000000000000ull;
 check(!PagingResolve(&st,0,64,&out),"unrepresentable system page rejected instead of truncation");
 translated=0x12345000;gfx.PagingWindowReady=0;check(!PagingResolve(&st,0,64,&out),"unavailable aperture rejected");
 /* The reason of a refusal. The builder above the resolver reports it to the OS, so each refusal must
  * name its own cause: a page the walk does not hold, a system page with no aperture to reach it
  * through, and a local page outside the window of the board. */
 st.Unsupported=BC250PagingSupported;translationOk=0;
 check(!PagingResolve(&st,0,64,&out) && st.Unsupported==BC250PagingNoTranslation,
       "a page without a translation is refused as one");
 st.Unsupported=BC250PagingSupported;translationOk=1;
 check(!PagingResolve(&st,0,64,&out) && st.Unsupported==BC250PagingSystemMemory,
       "a system page without an aperture is refused as system memory");
 st.Unsupported=BC250PagingSupported;gfx.PagingWindowReady=1;isSystem=0;translated=0x400000000ull;
 check(!PagingResolve(&st,0,64,&out) && st.Unsupported==BC250PagingNoTranslation,
       "a local page outside the VRAM window is refused as untranslated");
 st.Unsupported=BC250PagingSupported;isSystem=1;translated=0x12345000;gfx.PagingWindowReady=0;
 {
  PAGING_U64 done=0,next;unsigned dw,totalDw=0,passes=0;int result;
  gfx.PagingWindowReady=1;fragmented=1;isSystem=1;st.CommandOffset=0;st.Fill=0;
  do {
   st.Payload=buf;
   result=PagingStreamBuildEndpoints64(&st,PagingResolve,PagingResolve,PagingEmit,0,0x10000,0x30000,5*4096,done,buf,180,&dw,&next);
   check(result==PagingStreamMore || result==PagingStreamDone,"actual mapped page stream publishes valid partial batch");
   check(next>done && next<=5*4096 && dw==83*((next-done)/4096),"mapped multipass preserves data and command coordinates");
   if(dw==166) check(buf[8+3]==1 && buf[83+8+3]==250,"consecutive transactions use distinct command-position marker ranges");
   totalDw+=dw;done=next;passes++;
  }while(result==PagingStreamMore && passes<10);
  check(done==5*4096 && totalDw==5*83 && passes==3,"five scattered page pairs covered exactly in three bounded batches");
  fragmented=0;
 }
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_kmd_flush(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub*hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 BC250_DEVICE dev={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 u32 buf[32];ULONG written;BC250_WDDM_PAGING_UNSUPPORTED unsupported;
 unsigned offset;NTSTATUS status;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 dev.Gfx=&gfx;gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 test_expected_vmid=1;memset(buf,0xCC,sizeof(buf));
 /* EnableVmidPool 0 (gfx={0}): VMID 1 whatever the root, the single-VMID driver's packet exactly. */
 status=GfxPagingBuildFlush(&dev,0x7000ull,buf,0,sizeof(buf),&written,&unsupported);
 check(status==STATUS_SUCCESS && written==15 && unsupported==BC250PagingSupported,"actual KMD flush builds VMID1 packet");
 check(buf[12]==2 && buf[13]==2 && all_pattern(buf+15,17,0xCCCCCCCCu),"actual KMD flush targets app VMID not GART");
 /* A flush ends the life of every cached translation of those VMIDs, so every consumer that compares
  * generations must see a new one. */
 {
  LONG64 before=VidMmReadPteGen(&dev);
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildFlush(&dev,0x7000ull,buf,0,sizeof(buf),&written,&unsupported);
  check(status==STATUS_SUCCESS && written==15 && VidMmReadPteGen(&dev)>before,
        "an accepted flush raises the PTE generation of the adapter");
 }
 for(offset=0;offset<=4096;offset+=4) {
  unsigned cap=PagingStreamCapacity(64,offset,65536,1024,ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildFlush(&dev,0x7000ull,buf,offset,64,&written,&unsupported);
  check(cap>=16 ? status==STATUS_SUCCESS && written==15 : status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && written==0,"flush accounts for earlier DMA commands and outer fence");
  if(cap<16)check(all_pattern(buf,32,0xCCCCCCCCu),"insufficient flush publishes no partial packet");
 }
 written=123;
 memset(buf,0xCC,sizeof(buf));
 status=GfxPagingBuildFlush(&dev,0,buf,0,sizeof(buf),&written,&unsupported);
 check(status==STATUS_SUCCESS && written==15 && buf[12]==2 && buf[13]==2,"gate 0: an unresolved root still flushes VMID 1 alone");
 check(gfx.VmidFlushes==0 && gfx.VmidFlushVmids==0,"gate 0: the pool counters stay untouched");
 gfx.PagingReady=0;written=123;
 check(GfxPagingBuildFlush(&dev,0x7000ull,buf,0,128,&written,&unsupported)==STATUS_DEVICE_NOT_READY && !written && unsupported==BC250PagingNotReady,"not-ready remains explicit helper failure");
 dev.Gfx=NULL;
 check(GfxPagingBuildFlush(&dev,0x7000ull,buf,0,128,&written,&unsupported)==STATUS_DEVICE_NOT_READY && !written,"missing engine refuses flush");
 check(GfxPagingBuildFlush(&dev,0x7000ull,buf,1,128,&written,&unsupported)==STATUS_INVALID_PARAMETER,"unaligned DMA offset rejected");
 dev.Gfx=&gfx;gfx.PagingReady=1;
 /* KMD214, EnableVmidPool 1: the fan-out. Pool {1,3,4}; VMID 3 holds the root, VMID 5 (IB_AT, outside the pool)
  * holds it too, VMID 6 holds another root. Expected: every holder of any root and every member, ascending.
  * The fan-out is one bitmask packet: the request value is composed from each VMID of the mask in turn and the
  * acknowledge waits for all of them. */
 {
  u32 big[128];unsigned k;
  static const unsigned expect[]={1,3,4,5,6};
  const u32 members=(1u<<1)|(1u<<3)|(1u<<4),holders=members|(1u<<5)|(1u<<6);
  memset(&gfx.Vmid,0,sizeof(gfx.Vmid));
  gfx.VmidPoolGate=1;gfx.VmidMembers=members;
  gfx.Vmid.Root[3]=0x7000ull;gfx.Vmid.Root[5]=0x7000ull;gfx.Vmid.Root[6]=0x9000ull;
  test_expected_vmid=TEST_ANY_VMID;test_seen_count=0;memset(big,0xCC,sizeof(big));
  status=GfxPagingBuildFlush(&dev,0x7000ull,big,0,sizeof(big),&written,&unsupported);
  check(status==STATUS_SUCCESS && written==15 && test_seen_count==5,"pool: one FLUSH_TLB packet invalidates five VMIDs");
  for(k=0;k<5 && k<test_seen_count;k++)
   check(test_seen_vmids[k]==expect[k],"pool: the request value is composed from each VMID of the mask, ascending");
  check(big[12]==holders && big[13]==holders,"pool: the packet acknowledges exactly every VMID of the fan-out");
  check(all_pattern(big+15,128-15,0xCCCCCCCCu),"pool: nothing written past the fan-out");
  check(gfx.VmidFlushes==1 && gfx.VmidFlushVmids==5,"pool: the counters count the flush and its VMIDs");
  /* The recycle race the superset closes: the root is on no VMID when built (VMID 3 recycled to 0x9000), and the
   * buffer must still cover every VMID it could be claimed on before SDMA runs it: all members. */
  gfx.Vmid.Root[3]=0x9000ull;gfx.Vmid.Root[5]=0;test_seen_count=0;memset(big,0xCC,sizeof(big));
  status=GfxPagingBuildFlush(&dev,0x7000ull,big,0,sizeof(big),&written,&unsupported);
  check(status==STATUS_SUCCESS && written==15 && test_seen_count==4 && test_seen_vmids[0]==1 && test_seen_vmids[1]==3 &&
        test_seen_vmids[2]==4 && test_seen_vmids[3]==6,"pool: a root held by no VMID still flushes every member and every holder");
  check(big[12]==(members|(1u<<6)) && big[13]==(members|(1u<<6)),"pool: the recycled holder leaves the mask, the members stay");
  /* All or nothing: room for 15 of the 16 dwords the aligned packet reserves. */
  test_seen_count=0;memset(big,0xCC,sizeof(big));
  status=GfxPagingBuildFlush(&dev,0x7000ull,big,0,60,&written,&unsupported);
  check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && written==0 && all_pattern(big,128,0xCCCCCCCCu),"pool: a fan-out that does not fit publishes nothing");
  check(gfx.VmidFlushes==2 && gfx.VmidFlushVmids==9,"pool: an INSUFFICIENT build is not counted");
  /* Nothing held and no member (cannot happen: VMID 1 is always a member) still flushes VMID 1. */
  memset(&gfx.Vmid,0,sizeof(gfx.Vmid));gfx.VmidMembers=0;test_seen_count=0;
  status=GfxPagingBuildFlush(&dev,0,big,0,sizeof(big),&written,&unsupported);
  check(status==STATUS_SUCCESS && written==15 && test_seen_count==1 && test_seen_vmids[0]==1,"pool: an empty set falls back to VMID 1");
  gfx.VmidPoolGate=0;gfx.VmidMembers=0;test_expected_vmid=1;
 }
 check(!flush_lock_depth && !flush_region_depth,"all flush exits balance lifetime lock/region");
 test_expected_vmid=0;memset(hub,0,sizeof(*hub));
}

static void case_kmd_updates(void)
{
 BC250_DEVICE dev={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update={0};DXGK_PTE ptes[512];
 u32 buf[1056];ULONGLONG encoded[512],physical;static u64 scratch[16];
 ULONG written,next;unsigned i;BC250_WDDM_PAGING_UNSUPPORTED unsupported;NTSTATUS rc;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 dev.VramPhysical.QuadPart=0x200000000ll;dev.VramMcBase=0x100000000ull;dev.VramLength=0x1000000;dev.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.SegmentMapping=(unsigned char*)cpu_storage;g_VidMm.Ready=1;g_VidMm.Write=1;
 (void)PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4);route_storage_at(&g_VidMm,0x200000000ull,0x1000000);
 g_VidMm.Pte.units=BC250_PTE_ADDR_PAGES;g_VidMm.Pte.aperture=BC250_PTE_VM;
 g_VidMm.Pte.system_segment=0;g_VidMm.Pte.vram_segment=1;
 g_VidMm.Pte.vram_base=g_VidMm.SegmentPhysical;g_VidMm.Pte.vram_size=g_VidMm.SegmentLength;
 update.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;update.NumPageTableEntries=512;
 update.PageTableAddress.GpuPhysical.SegmentId=1;update.PageTableAddress.GpuPhysical.SegmentOffset=4096;
 update.pPageTableEntries=ptes;
 for(i=0;i<512;i++){ptes[i].Flags=BC250_DXGK_PTE_VALID | (1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);ptes[i].PageAddress=100+i;}
 check(VidMmEncodePageTable(&dev,&update,0,512,&physical,encoded) && physical==0x200001000ull,"actual encoder translates full PTE source and table physical address");
 {
  DXGK_PTE saved=ptes[0];
  ptes[0].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT;ptes[0].PageAddress=0x123;
  check(VidMmEncodePageTable(&dev,&update,0,1,&physical,encoded) && g_VidMm.EncodedCoherent[0][0]==1 &&
        !g_VidMm.EncodedNoncoherent[0][0] && !g_VidMm.EncodedSnoopMismatch[0][0] && (encoded[0]&AMDGPU_PTE_SNOOPED),
        "actual encoder records coherent system leaf with matching snoop");
  ptes[0].Flags=BC250_DXGK_PTE_VALID;
  check(VidMmEncodePageTable(&dev,&update,0,1,&physical,encoded) && g_VidMm.EncodedNoncoherent[0][0]==1 &&
        !g_VidMm.EncodedSnoopMismatch[0][0] && !(encoded[0]&AMDGPU_PTE_SNOOPED),
        "actual encoder records noncoherent system leaf without snoop");
  ptes[0]=saved;
  check(VidMmEncodePageTable(&dev,&update,0,512,&physical,encoded),"restore local update oracle after coherency controls");
 }
 memset(buf,0xCC,sizeof(buf));g_VidMm.GpuCalls=0;
 rc=GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported);
 check(rc==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && next==480 && written==974,"actual builder publishes480entries then requests next buffer");
 check(buf[1]==0x1000 && buf[2]==1 && buf[3]==959,"PTE table destination converted to MC");
 for(i=0;i<480;i++)if(buf[4+2*i]!=(u32)encoded[i] || buf[5+2*i]!=(u32)(encoded[i]>>32))break;
 check(i==480 && !g_VidMm.GpuCalls,"queued first batch preserves values without CPU table write");
 check(buf[967]==1 && all_pattern(buf+974,82,0xCCCCCCCCu),"first update barrier marker and tail bounded");
 rc=GfxPagingBuildUpdate(&dev,&update,buf,0,65536,next,&written,&next,&unsupported);
 check(rc==STATUS_SUCCESS && next==512 && written==78 && buf[1]==0x1F00 && buf[3]==63,"second batch resumes table offset by480entries");
 for(i=0;i<32;i++)if(buf[4+2*i]!=(u32)encoded[480+i] || buf[5+2*i]!=(u32)(encoded[480+i]>>32))break;
 check(i==32,"second batch covers exactly remaining entries");
 /* Every dword of the aligned ring budget that one more entry needs is used, over the whole range of
  * DMA room. A changed constant, a dropped alignment of the budget or a changed cap gives another
  * number of entries here. */
 {
  ULONG slots=VidMmPageTableEntrySlots(&dev,&update);
  unsigned room;
  check(slots==1,"a 4 KiB page table is one hardware entry an entry of the update");
  for(room=0;room<=4200;room+=4) {
   unsigned budget=PagingStreamCapacity(room,0,BC250_GFX_PAGING_BUFFER_BYTES,ring.max_dw,
                   ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
   unsigned expected;
   budget&=~ring.funcs->align_mask;
   expected=budget<14u+2u*slots?0u:(budget-14u)/2u;
   if(expected>480u)expected=480u;
   expected/=slots;
   if(expected>update.NumPageTableEntries)expected=update.NumPageTableEntries;
   memset(buf,0xCC,sizeof(buf));
   rc=GfxPagingBuildUpdate(&dev,&update,buf,0,room,0,&written,&next,&unsupported);
   check(rc==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && next==expected &&
         (expected?written==14u+2u*expected*slots
                  :(!written && all_pattern(buf,1056,0xCCCCCCCCu))),
         "an update batch publishes exactly the entries that its aligned ring budget holds");
  }
  /* The length the builder claims for the table is the whole batch. A VRAM window that ends at the
   * last byte of the batch is enough, and one byte less is not. */
  {
   ULONGLONG saved=dev.VramLength;
   dev.VramLength=0x1000+480*8;
   rc=GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported);
   check(rc==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && next==480,
         "the update builder accepts a VRAM window that ends at the last byte of the batch");
   dev.VramLength=0x1000+480*8-1;
   memset(buf,0xCC,sizeof(buf));
   rc=GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported);
   check(rc==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,1056,0xCCCCCCCCu),
         "the update builder refuses a VRAM window one byte short of the batch");
   dev.VramLength=saved;
  }
  /* The same two rules for a leaf table of 64 KiB pages, where one entry of the update is 16 hardware
   * entries. The slice is counted in entries of the update, so the batch that fits in the budget holds
   * 16 times fewer of them, and the range the builder claims for the table is the hardware entries. */
  {
   DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE large=update;
   ULONGLONG saved=dev.VramLength;ULONG slots64;
   g_VidMm.Pte.system_64k=1;large.Flags.Use64KBPages=1;large.PageTableLevel=0;
   large.StartIndex=0;large.NumPageTableEntries=32;large.pPageTableEntries64KB=NULL;
   slots64=VidMmPageTableEntrySlots(&dev,&large);
   check(slots64==16,"a 64 KiB page table is 16 hardware entries an entry of the update");
   /* One packet holds 480 hardware entries at most, which is 30 of the 32 entries of a full table. The
    * largest rooms of the sweep have space for more than that. */
   for(room=0;room<=4200;room+=4) {
    unsigned budget=PagingStreamCapacity(room,0,BC250_GFX_PAGING_BUFFER_BYTES,ring.max_dw,
                    ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
    unsigned expected;
    budget&=~ring.funcs->align_mask;
    expected=budget<14u+2u*slots64?0u:(budget-14u)/2u;
    if(expected>480u)expected=480u;
    expected/=slots64;
    if(expected>large.NumPageTableEntries)expected=large.NumPageTableEntries;
    memset(buf,0xCC,sizeof(buf));
    rc=GfxPagingBuildUpdate(&dev,&large,buf,0,room,0,&written,&next,&unsupported);
    check(rc==(expected==large.NumPageTableEntries?STATUS_SUCCESS
                                                  :STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) &&
          next==expected &&
          (expected?written==14u+2u*expected*slots64
                   :(!written && all_pattern(buf,1056,0xCCCCCCCCu))),
          "a 64 KiB update batch publishes exactly the entries that its aligned ring budget holds");
   }
   /* The range of the batch is 16 entries of eight bytes an entry of the update. A VRAM window that
    * ends at the last hardware byte of the batch is enough, and one byte less is not. */
   large.NumPageTableEntries=20;
   dev.VramLength=0x1000+20*16*8;
   memset(buf,0xCC,sizeof(buf));
   rc=GfxPagingBuildUpdate(&dev,&large,buf,0,65536,0,&written,&next,&unsupported);
   check(rc==STATUS_SUCCESS && next==20,
         "the update builder accepts a VRAM window that ends at the last hardware byte of a 64 KiB batch");
   dev.VramLength=0x1000+20*16*8-1;
   memset(buf,0xCC,sizeof(buf));
   rc=GfxPagingBuildUpdate(&dev,&large,buf,0,65536,0,&written,&next,&unsupported);
   check(rc==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,1056,0xCCCCCCCCu),
         "the update builder refuses a VRAM window one hardware byte short of a 64 KiB batch");
   dev.VramLength=saved;g_VidMm.Pte.system_64k=0;
  }
 }
 /* A published batch changes what the page tables say, so every consumer that compares generations
  * must see a new one. */
 {
  LONG64 before=VidMmReadPteGen(&dev);
  memset(buf,0xCC,sizeof(buf));
  rc=GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported);
  check(rc==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && written && next==480 &&
        VidMmReadPteGen(&dev)>before,
        "an accepted PTE update raises the PTE generation of the adapter");
 }
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildUpdate(&dev,&update,buf,4048,65536,0,&written,&next,&unsupported)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && !next && all_pattern(buf,1056,0xCCCCCCCCu),"insufficient accumulated ring budget writes nothing");
 update.NumPageTableEntries=2;update.StartIndex=17;update.Flags.Repeat=1;
 check(GfxPagingBuildUpdate(&dev,&update,buf,128,65536,0,&written,&next,&unsupported)==STATUS_SUCCESS && next==2 && buf[1]==0x1088 && buf[4]==buf[6] && buf[5]==buf[7] && buf[11]==97,"Repeat and StartIndex preserved, marker includes command offset");
 update.Flags.Repeat=0;update.StartIndex=0;update.NumPageTableEntries=512;
 ptes[511].Flags=BC250_DXGK_PTE_VALID | (2ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported)==STATUS_INVALID_PARAMETER && !written && all_pattern(buf,1056,0xCCCCCCCCu),"invalid final source entry prevents first batch publication");
 ptes[511].Flags=ptes[0].Flags;
 gfx.PagingCpuBootstrap=1;gfx.PagingReady=0;
 check(GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported)==STATUS_SUCCESS && !written && next==512 && g_VidMm.GpuCalls==1,"pre-RUN bootstrap uses immediate CPU update");
 gfx.PagingCpuBootstrap=0;
 check(GfxPagingBuildUpdate(&dev,&update,buf,0,65536,0,&written,&next,&unsupported)==STATUS_DEVICE_NOT_READY && !written && !next && g_VidMm.GpuCalls==1,"after bootstrap close not-ready cannot fall back to CPU");
 update.StartIndex=1;
 check(!VidMmEncodePageTable(&dev,&update,0,1,&physical,encoded),"encoder rejects table extent overflow");
 update.StartIndex=0;update.PageTableLevel=4;
 check(!VidMmEncodePageTable(&dev,&update,0,1,&physical,encoded),"encoder rejects invalid page-table level");
 check(!flush_lock_depth && !flush_region_depth,"PTE update exits balance lifetime locks");
}

static void case_cpu_updates(void)
{
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE ptes[512];
 BC250_DEVICE dev={0};BC250_GFX gfx={0};u32 output[16];
 ULONGLONG encoded[512],physical;ULONG written,next;BC250_WDDM_PAGING_UNSUPPORTED unsupported;
 unsigned i;long long priorWritten,priorEntries,priorRefused;int maps;ULONGLONG shadowEntry;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;u.PageTableAddress.GpuPhysical.SegmentId=1;
 u.PageTableAddress.GpuPhysical.SegmentOffset=4096;u.NumPageTableEntries=2;u.StartIndex=5;u.pPageTableEntries=ptes;
 for(i=0;i<512;i++){ptes[i].Flags=BC250_DXGK_PTE_VALID | (1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);ptes[i].PageAddress=100+i;}
 memset(cpu_table,0xCC,4096);priorWritten=g_VidMm.Written;
 check(VidMmEncodePageTable(&dev,&u,0,2,&physical,encoded),"CPU control encoded");
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_SUCCESS && cpu_table[5]==encoded[0] && cpu_table[6]==encoded[1] && g_VidMm.Written==priorWritten+2,"actual CPU physical update writes requested entries");
 check(cpu_table[4]==0xCCCCCCCCCCCCCCCCull && cpu_table[7]==0xCCCCCCCCCCCCCCCCull && !cpu_map_live,"CPU update bounds and lifetime preserved");
 memset(cpu_table,0xCC,4096);g_VidMm.SegmentMapping=NULL;priorWritten=g_VidMm.Written;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_DEVICE_NOT_READY && g_VidMm.Written==priorWritten && !cpu_map_live,"missing retained mapping refuses without write");
 dev.Gfx=&gfx;gfx.PagingCpuBootstrap=1;
 check(GfxPagingBuildUpdate(&dev,&u,output,0,sizeof(output),0,&written,&next,&unsupported)==STATUS_DEVICE_NOT_READY && !written && !next,"bootstrap preserves zero progress after missing retained mapping");
 g_VidMm.SegmentMapping=(unsigned char*)cpu_storage;maps=cpu_map_calls;u.NumPageTableEntries=512;u.StartIndex=0;
 ptes[511].Flags=BC250_DXGK_PTE_VALID | (2ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_INVALID_PARAMETER && cpu_map_calls==maps,"late invalid PTE rejected before destination mapping");
 for(i=0;i<512;i++)if(cpu_table[i]!=0xCCCCCCCCCCCCCCCCull)break;
 check(i==512,"late invalid PTE leaves complete destination unchanged");
 ptes[511].Flags=ptes[0].Flags;u.NumPageTableEntries=3;u.StartIndex=9;u.Flags.Repeat=1;
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.PageTableAddress.CpuVirtual=cpu_table;
 cache_attribute_calls=0;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_SUCCESS && cpu_table[9]==encoded[0] && cpu_table[10]==encoded[0] && cpu_table[11]==encoded[0] && cpu_map_calls==maps && !cpu_map_live,"CPU_VIRTUAL Repeat uses provided pointer without map/unmap");
 check(cache_attribute_calls==1 && cache_attribute_physical==g_VidMm.SegmentPhysical+4096,
       "borrowed table cache query uses validated physical identity, not CPU VA or MC address");
 check(PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,9,&shadowEntry)==PAGING_PT_OK && shadowEntry==encoded[0],"CPU_VIRTUAL initialization registers physical identity and encoded entry");
 check(PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,8,&shadowEntry)==PAGING_PT_MISSING,"partial initialization does not invent adjacent PTEs");
 u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;u.PageTableAddress.GpuPhysical.SegmentId=1;u.PageTableAddress.GpuPhysical.SegmentOffset=4096;
 ptes[0].PageAddress=77;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_SUCCESS && PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,9,&shadowEntry)==PAGING_PT_OK && shadowEntry==cpu_table[9],"immediate bootstrap updates known logical table with CPU table");
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.PageTableAddress.CpuVirtual=cpu_table;
 // Fill registration capacity, then ensure a new physical table cannot be partly written.
 { unsigned slot;ULONGLONG value=0;
   for(slot=2;slot<=4;slot++)check(PagingPtShadowApply(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+slot*4096,0,1,&value,1)==PAGING_PT_OK,"fill small host registration capacity");
   u.PageTableAddress.CpuVirtual=cpu_storage+5*512;cpu_storage[5*512+9]=0xCCCCCCCCCCCCCCCCull;
   check(VidMmUpdatePageTable(&dev,&u)==STATUS_INSUFFICIENT_RESOURCES && cpu_storage[5*512+9]==0xCCCCCCCCCCCCCCCCull,"registration full refuses before CPU destination write");
 }
 g_VidMm.Write=0;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_DEVICE_NOT_READY,"closed CPU write gate does not claim success");
 g_VidMm.Write=1;u.Flags.Use64KBPages=1;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_INVALID_PARAMETER,"unsupported CPU large-page mode rejected");
 /* A start that reports 64 KiB pages: one logical entry of the leaf table is then 16 hardware slots, so
  * the table holds 32 entries and not 512. An index at or above them is refused, whatever the page holds. */
 g_VidMm.Pte.system_64k=1;u.StartIndex=32;u.NumPageTableEntries=1;priorWritten=g_VidMm.Written;
 priorEntries=g_VidMm.Entries[0];priorRefused=g_VidMm.Refused;
 check(VidMmUpdatePageTable(&dev,&u)==STATUS_INVALID_PARAMETER && g_VidMm.Written==priorWritten &&
       g_VidMm.Entries[0]==priorEntries && g_VidMm.Refused==priorRefused,
       "a reported 64 KiB leaf table holds 32 entries of 16 slots, and a higher index is refused before any entry is encoded");
 g_VidMm.Pte.system_64k=0;u.Flags.Use64KBPages=0;
 check(VidMmUpdatePageTable(&dev,NULL)==STATUS_INVALID_PARAMETER,"NULL CPU update refused");
 check(!cpu_map_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"failure paths release maps and snapshot/builder locks");
}

// Observations must preserve OS segment/level identity without changing
// the encoding. Both normal GPU updates and borrowed CPU table initialization count.
static void case_pte_observations(void)
{
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE ptes[3];
 BC250_DEVICE dev={0};
 ULONGLONG encoded[3],physical;unsigned level,kind,segment;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 memset(&g_VidMm,0,sizeof(g_VidMm));memset(cpu_storage,0,sizeof(cpu_storage));
 g_VidMm.Ready=1;g_VidMm.Write=1;g_VidMm.SegmentMapping=(unsigned char*)cpu_storage;
 route_storage_at(&g_VidMm,0x200100000ull,sizeof(cpu_storage));
 g_VidMm.Pte.units=BC250_PTE_ADDR_PAGES;g_VidMm.Pte.aperture=BC250_PTE_VM;
 g_VidMm.Pte.system_segment=0;g_VidMm.Pte.vram_segment=1;g_VidMm.Pte.table_segment=3;
 g_VidMm.Pte.vram_base=0x200000000ull;g_VidMm.Pte.vram_size=0x100000;
 g_VidMm.Pte.table_base=g_VidMm.SegmentPhysical;g_VidMm.Pte.table_size=g_VidMm.SegmentLength;
 (void)PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4);
 u.pPageTableEntries=ptes;u.NumPageTableEntries=3;
 for(level=0;level<4;level++)for(kind=0;kind<3;kind++) {
  segment=kind==0?0:(kind==1?1:3);u.PageTableLevel=level;
  ptes[0].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT|((u64)segment<<BC250_DXGK_PTE_SEGMENT_SHIFT);
  ptes[0].PageAddress=kind==0?0x123:0;
  ptes[1]=ptes[0];ptes[1].Flags&=~BC250_DXGK_PTE_CACHECOHERENT;
  /* An ordinary invalid entry: every other field set, and the encoder must ignore all of them. Zero is
   * clear as well, because a Zero entry is not an invalid entry but a terminal zero-resource mapping. */
  ptes[2].Flags=~(BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_ZERO);ptes[2].PageAddress=~0ull;
  u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;u.PageTableAddress.GpuPhysical.SegmentId=3;u.PageTableAddress.GpuPhysical.SegmentOffset=4096;
  check(VidMmEncodePageTable(&dev,&u,0,3,&physical,encoded),"observation GPU encoding accepts local/system leaf/directory controls");
  check(g_VidMm.EncodedCoherent[level][kind]==1 && g_VidMm.EncodedNoncoherent[level][kind]==1 && !g_VidMm.EncodedSnoopMismatch[level][kind],"GPU observation preserves segment and level; invalid entry excluded");
  check((encoded[0]&AMDGPU_PTE_SNOOPED) && !(encoded[1]&AMDGPU_PTE_SNOOPED) && encoded[2]==0,"observations do not change requested snoop policy");
  u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.PageTableAddress.CpuVirtual=cpu_table;
  check(VidMmUpdatePageTable(&dev,&u)==STATUS_SUCCESS,"observation CPU initialization accepts same controls");
  check(g_VidMm.EncodedCoherent[level][kind]==2 && g_VidMm.EncodedNoncoherent[level][kind]==2 && !g_VidMm.EncodedSnoopMismatch[level][kind],"CPU observation includes borrowed local tables by input identity");
 }
 u.PageTableLevel=0;u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;u.PageTableAddress.GpuPhysical.SegmentId=3;u.PageTableAddress.GpuPhysical.SegmentOffset=4096;
 check(VidMmEncodePageTable(&dev,&u,1,1,&physical,encoded) && g_VidMm.EncodedCoherent[0][2]==2 && g_VidMm.EncodedNoncoherent[0][2]==3,"encoding slice counts only selected noncoherent table entry");
 u.Flags.Repeat=1;
 check(VidMmEncodePageTable(&dev,&u,1,2,&physical,encoded) && g_VidMm.EncodedCoherent[0][2]==4,"Repeat counts two selected output entries without indexing beyond source");
 encoded[0]^=AMDGPU_PTE_SNOOPED;VidMmCountEncoding(&g_VidMm,&u,1,2,encoded,VidMmPageTableEntrySlots(&dev,&u));
 check(g_VidMm.EncodedSnoopMismatch[0][2]==1 && !g_VidMm.EncodedSnoopMismatch[0][0] && !g_VidMm.EncodedSnoopMismatch[0][1],"mismatched snoop witness is attributed to local table, not system/application");
}

static void case_retained_mapping(void)
{
 BC250_DEVICE d={0};ULONGLONG pa,base=0x200000000ull;BOOLEAN system;int calls;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(long long)base;d.VramLength=sizeof(cpu_storage);
 cpu_map_fail=0;cpu_write_setting=1;calls=cpu_map_calls;
 /* The adapter owns its VidMm state: the start allocates it first, then the table shadow. Each failure
  * leaves the adapter with no state at all, and takes no mapping. */
 shadow_pool_fail_at=shadow_pool_calls+1;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_INSUFFICIENT_RESOURCES && d.VidMm==NULL && !shadow_pool_live && cpu_map_calls==calls,"adapter state failure before mapping/readiness");
 shadow_pool_fail_at=shadow_pool_calls+2;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_INSUFFICIENT_RESOURCES && d.VidMm==NULL && !shadow_pool_live && cpu_map_calls==calls,"shadow storage failure before mapping/readiness");
 shadow_pool_fail_at=0;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS && d.VidMm->Ready && d.VidMm->Write && cpu_map_live==1 && cpu_map_calls==calls+1,"actual VidMm start acquires one retained segment mapping");
 memset(cpu_storage,0,sizeof(cpu_storage));
 cpu_storage[512]=(base+8192)|7;cpu_storage[1024]=(base+12288)|7;cpu_storage[1536]=(base+16384)|7;
 cpu_storage[2048]=(base+24576)|bc250_pte_vm_flags(1,1,0,0);
 calls=cpu_map_calls;
 check(VidMmTranslateRetained(&d,base+4096,0x123,&pa,&system) && pa==base+24576+0x123 && !system,"actual retained walk resolves local leaf and offset");
 cpu_storage[2048]=0x100000|bc250_pte_vm_flags(1,1,1,1);
 check(VidMmTranslateRetained(&d,base+4096,0x234,&pa,&system) && pa==0x100234 && system,"retained walk resolves system leaf without mapping host data");
 cpu_storage[1024]=0;
 check(!VidMmTranslateRetained(&d,base+4096,0,&pa,&system) && !pa,"retained walk refuses missing directory");
 check(!VidMmTranslateRetained(&d,base+sizeof(cpu_storage),0,&pa,&system),"retained walk bounds root against segment");
 check(cpu_map_calls==calls && cpu_map_live==1,"walk performs no dynamic map/unmap");
 VidMmStop(&d);
 check(d.VidMm==NULL && !cpu_map_live && !shadow_pool_live,"stop drops retained mapping, shadow and adapter state after drain");
 check(!VidMmTranslateRetained(&d,base+4096,0,&pa,&system),"post-stop translation refused");
 cpu_map_fail=1;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_INSUFFICIENT_RESOURCES && d.VidMm==NULL && !shadow_pool_live,"mapping resource failure occurs at start before readiness");
 cpu_map_fail=0;calls=cpu_map_calls;
 check(VidMmStartLayout(&d,4096,sizeof(cpu_storage),1,4096,sizeof(cpu_storage),1)==STATUS_INVALID_PARAMETER && cpu_map_calls==calls,"invalid segment extent rejected before mapping");
 cpu_write_setting=0;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS && !d.VidMm->SegmentMapping && !d.VidMm->Write,"closed write gate retains diagnostic start without mapping");
 VidMmStop(&d);cpu_write_setting=1;
 check(!cpu_map_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"mapping lifecycle balances ownership");
}

/* Construction ordering acceptance, also run by the default routing suite. */
static void case_queued_pte_ordering(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_STREAM stream={0};DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte,ptes[512];
 DXGKARG_BUILDPAGINGBUFFER build={0};
 __declspec(align(8)) u32 commands[1056],priv[PAGING_PRIVATE_BUFFER_BYTES/4],dma[1056];ULONGLONG base=0x200000000ull,pa,entry;BOOLEAN system;
 PAGING_U64 mc=0;ULONG written,next;unsigned i;
 BC250_WDDM_PAGING_UNSUPPORTED unsupported;static u64 scratch[16];
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(long long)base;
 d.VramLength=sizeof(cpu_storage);d.VramMcBase=0x100000000ull;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 cpu_map_fail=0;cpu_write_setting=1;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS,"ordering probe start");
 memset(cpu_storage,0,sizeof(cpu_storage));
 // Actual immediate CPU initialization registers all four pinned table identities.
 pte.Flags=BC250_DXGK_PTE_VALID | (1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<=4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;pte.PageAddress=i==4?6:i+1;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"register initialized paging hierarchy");
 }
 stream.Device=&d;stream.Gfx=&gfx;stream.Root=base+4096;use_retained_walk=1;
 check(PagingResolve(&stream,0,4096,&mc) && mc==d.VramMcBase+24576,"positive control logical resolver sees initialized page6");
 pte.PageAddress=7;u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
 u.PageTableAddress.GpuPhysical.SegmentId=1;u.PageTableAddress.GpuPhysical.SegmentOffset=16384;
 check(GfxPagingBuildUpdate(&d,&u,commands,0,sizeof(commands),0,&written,&next,&unsupported)==STATUS_SUCCESS && next==1 && written==16,"actual GPU update builder stages remap to page7");
 check(PagingResolve(&stream,0,4096,&mc) && mc==d.VramMcBase+24576,"unpublished candidate cannot change construction state");
 memcpy(priv+PAGING_PRIVATE_HEADER_BYTES/4,commands,written*4);
 memset(dma,0xCC,sizeof(dma));
 build.pDmaBuffer=dma;build.pDmaBufferPrivateData=priv;build.DmaSize=sizeof(dma);
 build.DmaBufferPrivateDataSize=PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,written*4)-1;build.UpdatePageTable=u;
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,next)==STATUS_INVALID_PARAMETER,"short private space refuses publication");
 check(build.pDmaBuffer==dma && build.pDmaBufferPrivateData==priv && all_pattern(dma,1056,0xCCCCCCCCu) && PagingResolve(&stream,0,4096,&mc) && mc==d.VramMcBase+24576,"private refusal leaves DMA pointers, bytes and logical state untouched");
 build.DmaBufferPrivateDataSize=sizeof(priv);build.DmaSize=written*4-1;
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,next)==STATUS_INVALID_PARAMETER,"short DMA space refuses publication");
 build.DmaSize=sizeof(dma);build.DmaBufferGpuVirtualAddress=~0ull-16;
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,next)==STATUS_INVALID_PARAMETER && PagingResolve(&stream,0,4096,&mc) && mc==d.VramMcBase+24576,"private address overflow cannot advance logical state");
 build.DmaBufferGpuVirtualAddress=0;
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,2)==STATUS_INVALID_PARAMETER && !priv[0] && PagingResolve(&stream,0,4096,&mc) && mc==d.VramMcBase+24576,"invalid logical batch invalidates candidate without advance");
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,next)==STATUS_SUCCESS,"actual publication helper commits valid batch");
 check(build.pDmaBuffer==dma+written && build.DmaSize==sizeof(dma)-written*4 && build.pDmaBufferPrivateData==(unsigned char*)priv+PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,written*4) && memcmp(dma,commands,written*4)==0,"publication copies exact command bytes and advances both capacities");
 check(PagingResolve(&stream,0,4096,&mc),"logical resolver accepts published update before GPU executes");
 printf("QUEUED_UPDATE: wanted MC=0x%llX, builder resolved MC=0x%llX\n",d.VramMcBase+28672,(unsigned long long)mc);
 check(mc==d.VramMcBase+28672,"REQUIRED: following transfer construction resolves queued page7");
 check(VidMmTranslateRetained(&d,base+4096,0,&pa,&system) && pa==base+24576 && !system,"GPU-visible table remains page6 until GPU executes queued update");
 cpu_storage[2048]=(u64)commands[4]|((u64)commands[5]<<32);
 check(VidMmTranslateRetained(&d,base+4096,0,&pa,&system) && pa==base+28672,"modeled GPU payload application catches up with construction view");
 // Full update must expose only each accepted multipass prefix.
 for(i=0;i<512;i++){ptes[i].Flags=pte.Flags;ptes[i].PageAddress=6+(i&1);}
 u.NumPageTableEntries=512;u.pPageTableEntries=ptes;
 check(GfxPagingBuildUpdate(&d,&u,commands,0,sizeof(commands),0,&written,&next,&unsupported)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && next==480,"stage first480-entry logical batch");
 memcpy(priv+PAGING_PRIVATE_HEADER_BYTES/4,commands,written*4);
 build.pDmaBuffer=dma;build.pDmaBufferPrivateData=priv;build.DmaSize=sizeof(dma);build.DmaBufferPrivateDataSize=sizeof(priv);build.UpdatePageTable=u;
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,0,next)==STATUS_SUCCESS,"publish first multipass prefix");
 check(PagingPtShadowRead(&d.VidMm->Shadow,base+16384,479,&entry)==PAGING_PT_OK && PagingPtShadowRead(&d.VidMm->Shadow,base+16384,480,&entry)==PAGING_PT_MISSING,"first prefix cannot expose not-yet-built suffix");
 check(GfxPagingBuildUpdate(&d,&u,commands,0,sizeof(commands),480,&written,&next,&unsupported)==STATUS_SUCCESS && next==512,"stage remaining32-entry batch");
 memcpy(priv+PAGING_PRIVATE_HEADER_BYTES/4,commands,written*4);
 build.pDmaBuffer=dma;build.pDmaBufferPrivateData=priv;build.DmaSize=sizeof(dma);build.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmPublishPagingRecord(&d,&build,written,TRUE,480,next)==STATUS_SUCCESS,"publish second multipass prefix");
 for(i=0;i<512;i++)check(PagingResolve(&stream,(PAGING_U64)i*4096,4096,&mc) && mc==d.VramMcBase+(6+(i&1))*4096,"logical whole-table multipass translation");
 // An unregistered application page must not consume a pinned paging-table slot.
 u.NumPageTableEntries=1;u.pPageTableEntries=&pte;u.PageTableAddress.GpuPhysical.SegmentOffset=5*4096;
 i=d.VidMm->Shadow.Used;
 check(VidMmCommitPagingUpdate(&d,&u,0,1)==STATUS_SUCCESS && d.VidMm->Shadow.Used==i,"ordinary application PTE updates do not register logical tables");
 check(!VidMmTranslateRetainedPaging(&d,base+5*4096,0,&pa,&system),"unknown logical root never falls back to live VRAM");
 use_retained_walk=0;VidMmStop(&d);
 check(!cpu_map_live && !shadow_pool_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"ordering probe cleans lifetime state");
}

static void case_copy_range_builder(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};static u64 scratch[16];
 DXGK_BUILDPAGINGBUFFER_COPY_RANGE range={0};BC250_WDDM_PAGING_UNSUPPORTED unsupported;
 u32 buf[64];ULONG written;ULONGLONG src,dst;unsigned cap;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.VramLength=0x100000;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 gfx.PagingCopyStaging.size=4096;gfx.PagingCopyStaging.mc=0x100080000ull;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 range.NumPageTableEntries=512;range.SrcPageTableAddress=0x10000;range.DstPageTableAddress=0x20000;
 translated=0x200004000ull;isSystem=0;translationOk=1;fragmented=0;use_retained_walk=0;
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildCopyRange(&d,0x200001000ull,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_SUCCESS && written==34 && src==translated && dst==translated,"actual copy-range builder uses retained staging and reports resolved physical identity");
 check(buf[3]==0x4000 && buf[4]==1 && buf[5]==0x80000 && buf[6]==1 && buf[22]==0x4000,"copy-range builder converts resolved PA to MC, not raw GPU VA");
 check(all_pattern(buf+34,30,0xCCCCCCCCu),"range builder preserves output tail");
 range.NumPageTableEntries=2;range.SrcStartPteIndex=3;range.DstStartPteIndex=7;translation_by_offset=1;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,128,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_SUCCESS && src==translated+24 && dst==translated+56 && buf[1]==15 && buf[3]==0x4018 && buf[22]==0x4038 && buf[10]==97 && buf[27]==98,"copy-range indices and command-offset marker sequence are independent");
 translation_by_offset=0;range.NumPageTableEntries=512;range.SrcStartPteIndex=range.DstStartPteIndex=0;
 for(cap=0;cap<192;cap+=4) {
  memset(buf,0xCC,sizeof(buf));
  check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,cap,&written,&src,&dst,&unsupported)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && !src && !dst && all_pattern(buf,64,0xCCCCCCCCu),"range capacity refusal publishes no commands or identities");
 }
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,3984,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written,"accumulated ring bytes plus outer fence bound copy range");
 range.SrcStartPteIndex=1;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_INVALID_PARAMETER,"source index plus count cannot exceed advertised table");
 /* Both tables marked as 64 KiB: one logical entry is 16 hardware slots, so the table holds 32 entries.
  * The builder bounds the range against those, and the accepted range keeps the 16-slot stride. */
 g_VidMm.Pte.system_64k=1;g_VidMm.SegmentPhysical=translated;g_VidMm.SegmentLength=0x10000;
 g_VidMm.Table64KBits=route_table64k_bits;RtlInitializeBitMap(&g_VidMm.Table64K,route_table64k_bits,16);
 RtlSetBit(&g_VidMm.Table64K,0);
 range.SrcStartPteIndex=32;range.DstStartPteIndex=0;range.NumPageTableEntries=1;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_INVALID_PARAMETER && !written,"a 64 KiB table holds 32 entries, and the index behind them is refused");
 range.NumPageTableEntries=1;range.SrcStartPteIndex=31;range.DstStartPteIndex=31;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_SUCCESS && src==translated+31*16*8 && dst==src,"the last entry of a 64 KiB table copies at its own 16-slot stride");
 g_VidMm.Pte.system_64k=0;g_VidMm.Table64KBits=NULL;
 range.NumPageTableEntries=512;range.SrcStartPteIndex=0;range.DstStartPteIndex=0;
 range.DstPageTableAddress++;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_INVALID_PARAMETER,"copy table GPU VA must have documented64KiB alignment");
 range.DstPageTableAddress--;translationOk=0;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_INVALID_PARAMETER && unsupported==BC250PagingNoTranslation,"missing logical translation refuses range");
 translationOk=1;isSystem=1;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_INVALID_PARAMETER && unsupported==BC250PagingSystemMemory,"current local-only page-table segment requires local copy addresses");
 isSystem=0;gfx.PagingCopyStaging.size=0;
 check(GfxPagingBuildCopyRange(&d,1,&range,buf,0,sizeof(buf),&written,&src,&dst,&unsupported)==STATUS_DEVICE_NOT_READY && unsupported==BC250PagingNotReady,"missing staging resource refuses before output");
 check(!flush_lock_depth && !flush_region_depth,"range builder balances lifetime lock on all exits");
}

static void case_copy_publication(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};static u64 scratch[16];
 DXGK_BUILDPAGINGBUFFER_COPY_RANGE ranges[40];DXGKARG_BUILDPAGINGBUFFER b={0};
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 __declspec(align(8)) u32 dma[1100],priv[PAGING_PRIVATE_BUFFER_BYTES/4];u64 values[41],entry;unsigned i,prior,passes=0;
 const u64 physical=0x200004000ull;
 d.Gfx=&gfx;d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.VramLength=0x100000;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 gfx.PagingCopyStaging.size=4096;gfx.PagingCopyStaging.mc=0x100080000ull;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 translated=physical;isSystem=0;translationOk=1;fragmented=0;use_retained_walk=0;translation_by_offset=1;
 memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.Ready=g_VidMm.Write=1;
 (void)PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4);
 for(i=0;i<41;i++)values[i]=100+i;
 check(PagingPtShadowApply(&g_VidMm.Shadow,physical,0,41,values,1)==PAGING_PT_OK,"copy publication initialized source/destination control");
 memset(ranges,0,sizeof(ranges));
 for(i=0;i<40;i++) {
  ranges[i].NumPageTableEntries=1;ranges[i].SrcPageTableAddress=0x10000;ranges[i].DstPageTableAddress=0x20000;
  ranges[i].SrcStartPteIndex=i;ranges[i].DstStartPteIndex=i+1;
 }
 b.CopyPageTableEntries.NumRanges=40;b.CopyPageTableEntries.pRanges=ranges;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 b.DmaBufferGpuVirtualAddress=~0ull-16;
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildPagingCopies(&d,1,&b)==STATUS_INVALID_PARAMETER && b.MultipassOffset==0 && b.pDmaBuffer==dma && !priv[0],"copy private header refusal preserves progress and invalidates record");
 check(PagingPtShadowRead(&g_VidMm.Shadow,physical,1,&entry)==PAGING_PT_OK && entry==101 && all_pattern(dma,1100,0xCCCCCCCCu),"refused copy leaves logical state and DMA unchanged");
 b.DmaBufferGpuVirtualAddress=0;b.DmaSize=192;
 check(WddmBuildPagingCopies(&d,1,&b)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && b.MultipassOffset==1 && b.DmaSize==56 && b.DmaBufferWriteOffset==0,"short buffer accepts exactly one whole range and preserves input offset");
 check(PagingPtShadowRead(&g_VidMm.Shadow,physical,1,&entry)==PAGING_PT_OK && entry==100 && PagingPtShadowRead(&g_VidMm.Shadow,physical,2,&entry)==PAGING_PT_OK && entry==102,"accepted prefix visible and unaccepted suffix unchanged");
 while(b.MultipassOffset<40 && passes++<5) {
  NTSTATUS status;
  prior=b.MultipassOffset;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  b.DmaBufferWriteOffset=64;
  status=WddmBuildPagingCopies(&d,1,&b);
  check(b.MultipassOffset>prior && b.DmaBufferWriteOffset==64,"copy multipass makes progress and restores caller offset");
  check(status==(b.MultipassOffset==40?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER),"copy list reports insufficient until all ranges accepted");
  check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,(unsigned)(sizeof(dma)-b.DmaSize),0,NULL,NULL),"accepted copy records cover exact contiguous command span");
  for(i=1;i<=40;i++)check(PagingPtShadowRead(&g_VidMm.Shadow,physical,i,&entry)==PAGING_PT_OK && entry==(i<=b.MultipassOffset?100:100+i),"dependent range sees prior accepted logical copy across buffer boundary");
 }
 check(b.MultipassOffset==40 && passes==2,"live ring limit forces list into two further buffers");
 check(VidMmCommitPagingCopy(&d,physical+1,physical+8,1)==STATUS_INVALID_PARAMETER,"unaligned physical copy identity refused");
 check(VidMmCommitPagingCopy(&d,physical+4088,physical+8,2)==STATUS_INVALID_PARAMETER,"logical copy cannot cross table boundary");
 check(VidMmCommitPagingCopy(&d,physical+4096,physical+8,1)==STATUS_SUCCESS && PagingPtShadowRead(&g_VidMm.Shadow,physical,1,&entry)==PAGING_PT_MISSING,"unknown source clears registered destination knowledge");
 check(VidMmCommitPagingCopy(&d,physical,physical+8192,1)==STATUS_SUCCESS && g_VidMm.Shadow.Used==1,"ordinary application destination never registered by copy");
 g_VidMm.Ready=0;
 check(VidMmCommitPagingCopy(&d,physical,physical+8,1)==STATUS_DEVICE_NOT_READY,"post-stop copy commit refuses");
 b.MultipassOffset=0;b.CopyPageTableEntries.NumRanges=1;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildPagingCopies(&d,1,&b)==STATUS_DEVICE_NOT_READY && b.MultipassOffset==0 && b.pDmaBuffer==dma && !priv[0] && b.DmaBufferWriteOffset==64 && all_pattern(dma,1100,0xCCCCCCCCu),"failed logical commit cannot publish DMA or advance copy progress");
 b.CopyPageTableEntries.NumRanges=0;
 check(WddmBuildPagingCopies(&d,0,&b)==STATUS_SUCCESS && b.MultipassOffset==0,"empty range list is a completed no-op");
 b.CopyPageTableEntries.NumRanges=1;b.CopyPageTableEntries.pRanges=NULL;
 check(WddmBuildPagingCopies(&d,1,&b)==STATUS_INVALID_PARAMETER,"nonempty range list requires array");
 b.CopyPageTableEntries.NumRanges=0;b.MultipassOffset=1;
 check(WddmBuildPagingCopies(&d,1,&b)==STATUS_INVALID_PARAMETER,"out-of-list progress refused");
 check(!cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"copy publication exits balance locks");
 translation_by_offset=0;
}

static void case_copy_real_walk(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0};
 DXGK_BUILDPAGINGBUFFER_COPY_RANGE ranges[2]={{0}};DXGKARG_BUILDPAGINGBUFFER b={0};
 static u64 scratch[16];u64 staging[512],pa,expected;BOOLEAN system;
 __declspec(align(8)) u32 dma[256],priv[PAGING_PRIVATE_BUFFER_BYTES/4];unsigned i;const u64 base=0x200000000ull;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(long long)base;
 d.VramLength=sizeof(cpu_storage);d.VramMcBase=0x100000000ull;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 gfx.PagingCopyStaging.size=4096;gfx.PagingCopyStaging.mc=0x100080000ull;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 cpu_map_fail=0;cpu_write_setting=1;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS,"real-copy walker startup");
 memset(cpu_storage,0,sizeof(cpu_storage));
 pte.Flags=BC250_DXGK_PTE_VALID | (1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<=7;i++) {
  u.PageTableLevel=i<4?4-i:0;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;
  pte.PageAddress=i<4?i+1:i==5?7:i==6?5:4;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"real-copy CPU initialization registers table identities");
 }
 u.PageTableAddress.CpuVirtual=cpu_storage+4*512;
 for(i=1;i<=3;i++) {
  u.StartIndex=i*16;pte.PageAddress=i+3;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"real-copy maps64KiB-aligned VAs to distinct tables");
 }
 expected=cpu_storage[7*512];use_retained_walk=1;
 check(VidMmTranslatePaging(&d,base+4096,0x30000,&pa,&system) && pa==base+6*4096 && !system,"positive control source VA initially names physical page6");
 ranges[0].NumPageTableEntries=1;ranges[0].SrcPageTableAddress=0x20000;
 ranges[0].DstPageTableAddress=0x10000;ranges[0].DstStartPteIndex=48;
 ranges[1].NumPageTableEntries=1;ranges[1].SrcPageTableAddress=0x30000;
 ranges[1].DstPageTableAddress=0x20000;ranges[1].DstStartPteIndex=1;
 b.CopyPageTableEntries.NumRanges=2;b.CopyPageTableEntries.pRanges=ranges;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildPagingCopies(&d,base+4096,&b)==STATUS_SUCCESS && b.MultipassOffset==2,"actual list builder accepts two address-dependent copies");
 check(dma[3]==5*4096 && dma[22]==4*4096+48*8,"first command copies remap PTE into actual leaf table");
 check(dma[34+3]==7*4096 && dma[34+22]==5*4096+8,"second command resolves new source physical page7 through actual logical walker");
 check(VidMmTranslatePaging(&d,base+4096,0x30000,&pa,&system) && pa==base+7*4096,"logical hierarchy reflects accepted remap before execution");
 check(PagingPtShadowRead(&d.VidMm->Shadow,base+5*4096,1,&pa)==PAGING_PT_OK && pa==expected,"second accepted copy metadata comes from newly mapped source page");
 check(VidMmTranslateRetained(&d,base+4096,0x30000,&pa,&system) && pa==base+6*4096 && cpu_storage[5*512+1]==0,"live GPU tables unchanged by command construction");
 // Independent data execution model: decode the two COPY_LINEAR addresses per
 // transaction, using staging as a separate host allocation. Not a GPU emulator.
 for(i=0;i<2;i++) {
  const u32*packet=dma+i*34;u64 source=((u64)packet[4]<<32)|packet[3];
  u64 destination=((u64)packet[23]<<32)|packet[22];unsigned bytes=packet[1]+1;
  check(bytes==8 && source>=d.VramMcBase && source-d.VramMcBase<=sizeof(cpu_storage)-bytes && destination>=d.VramMcBase && destination-d.VramMcBase<=sizeof(cpu_storage)-bytes,"interpreted copy addresses within host VRAM model");
  if(bytes==8 && source>=d.VramMcBase && source-d.VramMcBase<=sizeof(cpu_storage)-bytes && destination>=d.VramMcBase && destination-d.VramMcBase<=sizeof(cpu_storage)-bytes) {
   memcpy(staging,(unsigned char*)cpu_storage+(size_t)(source-d.VramMcBase),bytes);
   memcpy((unsigned char*)cpu_storage+(size_t)(destination-d.VramMcBase),staging,bytes);
  }
 }
 check(VidMmTranslateRetained(&d,base+4096,0x30000,&pa,&system) && pa==base+7*4096 && cpu_storage[5*512+1]==expected,"modeled execution makes live tables agree with accepted construction state");
 VidMmStop(&d);use_retained_walk=0;
 check(!cpu_map_live && !shadow_pool_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"real-copy integration balances mapping and locks");
}

static void case_separate_table_extent(void)
{
 BC250_DEVICE d={0};DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0};
 D3DGPU_PHYSICAL_ADDRESS address={0};u64 physical;BOOLEAN system;unsigned i;int calls;
 const u64 base=0x200000000ull,table=base+0x100000;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=d.VramEnabled=d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(long long)base;d.VramLength=0x200000;
 cpu_map_fail=0;cpu_write_setting=1;
 check(VidMmStartLayout(&d,0,0x100000,1,0x100000,sizeof(cpu_storage),3)==STATUS_SUCCESS,"disjoint table layout starts");
 check(last_map_physical==table && last_map_bytes==sizeof(cpu_storage) && d.VidMm->SegmentLength==sizeof(cpu_storage),"retained CPU mapping covers only table storage");
 memset(cpu_storage,0,sizeof(cpu_storage));u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<=4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;
  pte.Flags=BC250_DXGK_PTE_VALID | ((u64)(i<4?3:1)<<BC250_DXGK_PTE_SEGMENT_SHIFT);pte.PageAddress=i<4?i+1:7;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"separate hierarchy CPU initialization");
 }
 check(VidMmTranslateRetainedPaging(&d,table+4096,0,&physical,&system) && physical==base+7*4096 && !system,"logical walker traverses table segment to application leaf");
 check(VidMmTranslateRetained(&d,table+4096,0,&physical,&system) && physical==base+7*4096,"live walker traverses retained table map to application leaf");
 address.SegmentId=1;address.SegmentOffset=4096;
 check(!VidMmRootPhysical(&d,&address,&physical),"application segment cannot be table root");
 address.SegmentId=3;check(VidMmRootPhysical(&d,&address,&physical) && physical==table+4096,"table segment root uses independent origin");
 u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;u.PageTableAddress.GpuPhysical=address;u.PageTableLevel=0;
 {u64 entry;check(VidMmEncodePageTable(&d,&u,0,1,&physical,&entry) && physical==table+4096,"queued table destination uses table origin");}
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.PageTableAddress.CpuVirtual=cpu_storage+4*512;u.StartIndex=16;
 pte.Flags=BC250_DXGK_PTE_VALID | (3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);pte.PageAddress=4;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS && VidMmTranslateRetainedPaging(&d,table+4096,0x10000,&physical,&system) && physical==table+4*4096,"paging leaf can map table storage as data");

 {u64 before=cpu_storage[4*512+16];unsigned used=d.VidMm->Shadow.Used;
  override_cpu_physical=base+4096;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_INVALID_PARAMETER && cpu_storage[4*512+16]==before && d.VidMm->Shadow.Used==used,"CPU borrowed application page refused before write/registration");
  override_cpu_physical=table+sizeof(cpu_storage);
  check(VidMmUpdatePageTable(&d,&u)==STATUS_INVALID_PARAMETER && cpu_storage[4*512+16]==before && d.VidMm->Shadow.Used==used,"CPU borrowed page at table end refused before write/registration");
  override_cpu_physical=table+1;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_INVALID_PARAMETER && cpu_storage[4*512+16]==before,"unaligned physical table identity refused");
  override_cpu_physical=0;
 }
 VidMmStop(&d);check(!cpu_map_live && !shadow_pool_live,"separate table stop releases retained resources");
 calls=cpu_map_calls;
 check(VidMmStartLayout(&d,0,0x100000,1,0x80000,4096,3)==STATUS_INVALID_PARAMETER && cpu_map_calls==calls && !shadow_pool_live,"overlap refused before reservation");
 check(VidMmStartLayout(&d,0,0x100000,1,0x100000,4096,1)==STATUS_INVALID_PARAMETER && cpu_map_calls==calls,"same ID cannot describe distinct ranges");
 check(VidMmStartLayout(&d,0,0x100000,1,0x200000,4096,3)==STATUS_INVALID_PARAMETER && cpu_map_calls==calls,"table extent outside VRAM refused");
 check(!cpu_lock_depth && !flush_lock_depth && !flush_region_depth,"separate table checks balance locks");
}

// Positive paging fixtures must describe an identified, nonempty POST surface
// since M435. Its first64KiB stays outside application/table storage.
static void prepare_layout_post(BC250_DEVICE* Device)
{
 Device->DisplayStart=BC250_DISPLAY_START_INHERITED;
 Device->Post.PhysicAddress.QuadPart=Device->VramPhysical.QuadPart;
 Device->Post.Pitch=4;Device->Post.Height=1;
}

/* A start that the firmware handed no display: no POST buffer and, with no cold scan-out reserve, no
 * firmware range at the bottom of VRAM. The layout then begins at offset 0, which is what the cases that
 * place their own segments by hand need. */
static void prepare_no_post(BC250_DEVICE* Device)
{
 Device->DisplayStart=BC250_DISPLAY_START_NO_POST;Device->ColdScanoutBytes=0;
}

static void case_wddm_memory_layout(void)
{
 BC250_DEVICE d={0};u64 offset,length,tableOffset,tableLength;unsigned gib;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.VramEnabled=1;d.Post.Pitch=7680;d.Post.Height=1200;
 d.DisplayStart=BC250_DISPLAY_START_INHERITED;d.Post.PhysicAddress.QuadPart=d.VramPhysical.QuadPart;
 for(gib=1;gib<=32;gib++) {
  u64 available,budget;
  d.VramLength=(u64)gib<<30;
  check(WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"supported model VRAM yields table layout");
  check(offset>=7680ull*1200 && offset-7680ull*1200<65536,"whole framebuffer excluded with64KiB alignment");
  check(!(offset&65535) && !(length&65535) && !(tableOffset&65535) && !(tableLength&65535),"all advertised segment extents64KiB aligned");
  check(tableOffset==offset+length && tableOffset+tableLength==d.VramLength-BC250_VRAM_TOP_RESERVED,"application/table ranges disjoint and end before reserved tail");
  available=d.VramLength-BC250_VRAM_TOP_RESERVED-offset;
  /* 1/32 of the usable bytes, rounded down to 64 KiB, capped at 64 MiB and never below the 4 MiB floor. */
  budget=(available/32)&~65535ull;
  if(budget>BC250_TABLE_BUDGET_CAP)budget=BC250_TABLE_BUDGET_CAP;
  if(budget<4ull*1024*1024)budget=4ull*1024*1024;
  check(tableLength==budget && length+tableLength==available,"table capacity follows explicit1/32 budget and its cap without hidden overlap");
 }
 d.VramEnabled=0;check(!WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength) && !offset && !length && !tableOffset && !tableLength,"closed gate publishes no layout");
 d.VramEnabled=1;d.VramLength=BC250_VRAM_TOP_RESERVED;check(!WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"no usable bytes refuses layout");
 /* A POST address in neither of the two views vram.c knows: the layout cannot tell where the live
  * scan-out is, so it offers nothing rather than allocate over it. */
 d.VramLength=BC250_VRAM_TOP_RESERVED+16*1024*1024;d.Post.PhysicAddress.QuadPart=0x40000000ll;
 check(!WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"unknown POST refuses allocation over live scanout");
 prepare_layout_post(&d);d.VramLength+=65536;
 check(WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength) && tableLength==4*1024*1024 && length==12*1024*1024,"small layout uses explicit4MiB table minimum");
 d.VramLength=BC250_VRAM_TOP_RESERVED+4*1024*1024+65536;
 check(!WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"table minimum cannot consume application segment entirely");
 /* A POST buffer inside the reserved tail: the range is known but outside the usable bytes, and the
  * layout refuses it before any rounding arithmetic. */
 d.VramLength=8ull<<30;d.Post.PhysicAddress.QuadPart=(long long)(d.VramLength-4096);
 check(!WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"framebuffer above the usable range refuses the layout");
 /* A start that the firmware handed no display and that reserves no cold scan-out: nothing is carved out
  * at the bottom of VRAM, so the application segment begins at offset zero and the two segments still
  * cover every usable byte below the reserved tail. */
 prepare_no_post(&d);
 check(WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength) && offset==0 &&
       tableOffset==length && tableOffset+tableLength==d.VramLength-BC250_VRAM_TOP_RESERVED,
       "a start without a firmware display offers every usable byte from offset zero");
}

static void case_wddm_segment_queries(void)
{
 BC250_DEVICE d={0};DXGKARG_QUERYADAPTERINFO q={0};DXGK_QUERYSEGMENTOUT4 out={0};
 DXGK_QUERYPAGETABLELEVELDESCIN in={0};DXGK_PAGE_TABLE_LEVEL_DESC level;
 enum {stride=sizeof(DXGK_SEGMENTDESCRIPTOR4)+16};u64 storage[(stride*3+7)/8];
 DXGK_SEGMENTDESCRIPTOR4 *app,*aperture,*tables;u64 offset,length,tableOffset,tableLength;unsigned i,j;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.VramEnabled=1;d.VramLength=8ull<<30;d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.Post.Pitch=7680;d.Post.Height=1200;
 d.DisplayStart=BC250_DISPLAY_START_INHERITED;d.Post.PhysicAddress.QuadPart=d.VramPhysical.QuadPart;
 /* The size one start asks the GART capture for, as WddmStart latches it from its setting. */
 d.WddmApertureRequest=PAGING_APERTURE_DEFAULT_BYTES;
 q.OutputDataSize=sizeof(out);q.pOutputData=&out;out.PagingBufferSize=0xABCD;
 check(WddmQuerySegment4(&d,&q)==STATUS_DEVICE_NOT_READY && !d.ApertureOffered && !out.NbSegment,
       "segment query cannot advertise unprepared aperture geometry");
 {
  struct amdgpu_bo bo={0};
  int calls=gart_capture_calls;
  g_adev.gmc.gart_start=0x300000000ull;g_adev.gmc.gart_size=512ull<<20;
  bo.gpu_addr=0x400000000ull;g_adev.gart.bo=&bo;g_adev.gart.table_size=1ull<<20;
  check(GartCaptureAperture(&d,&d.WddmAperture)==STATUS_SUCCESS &&
        d.WddmAperture.mc==0x304002000ull && d.WddmAperture.table==0x400020010ull &&
        gart_capture_calls==calls+1 && !gart_capture_lock && !gart_capture_unlocked,
        "actual capture copies nonzero GART geometry under owner lock without requiring enabled hardware");
  gart_capture_status=STATUS_DEVICE_NOT_READY;
  check(GartCaptureAperture(&d,&d.WddmAperture)==STATUS_DEVICE_NOT_READY && !d.WddmAperture.bytes &&
        !d.WddmAperture.mc && !d.WddmAperture.table && !gart_capture_lock,
        "failed GART setup clears cached aperture and balances lock");
  gart_capture_status=STATUS_SUCCESS;g_adev.gart.bo=NULL;
  check(GartCaptureAperture(&d,&d.WddmAperture)==STATUS_DEVICE_NOT_READY && !d.WddmAperture.bytes &&
        !gart_capture_lock,"missing GART table refuses capture");
  g_adev.gart.bo=&bo;g_adev.gart.table_size=8;
  check(GartCaptureAperture(&d,&d.WddmAperture)==STATUS_DEVICE_NOT_READY && !d.WddmAperture.bytes,
        "short actual GART table cannot advertise OS aperture");
  g_adev.gart.table_size=1ull<<20;
  check(GartCaptureAperture(&d,&d.WddmAperture)==STATUS_SUCCESS,"capture restored for descriptor controls");
  g_adev.gart.bo=NULL;
 }
 check(WddmQuerySegment4(&d,&q)==STATUS_SUCCESS && out.NbSegment==3 && out.PagingBufferSize==0xABCD,"count-only query advertises three segments without touching unrelated fields");
 memset(storage,0xCC,sizeof(storage));out.SegmentDescriptorStride=stride;out.pSegmentDescriptor=storage;
 check(WddmQuerySegment4(&d,&q)==STATUS_SUCCESS && d.ApertureOffered,"second query fills three descriptors");
 app=(DXGK_SEGMENTDESCRIPTOR4*)storage;aperture=(DXGK_SEGMENTDESCRIPTOR4*)((UCHAR*)storage+stride);tables=(DXGK_SEGMENTDESCRIPTOR4*)((UCHAR*)storage+2*stride);
 check(WddmMemoryLayout(&d,&offset,&length,&tableOffset,&tableLength),"query uses valid shared layout");
 check((u64)app->CpuTranslatedAddress.QuadPart==0x200000000ull+offset && (u64)app->BaseAddress.QuadPart==d.VramMcBase+offset && app->Size==length,"application descriptor addresses match shared layout");
 /* What the segment is, not only where: local memory that the CPU can reach by physical address and that
  * the driver scans out of. An aperture flag here would make dxgkrnl treat the carve-out as mapped pages. */
 check(app->Flags.CpuVisible && app->Flags.LocalBudgetGroup && app->Flags.DirectFlip && !app->Flags.Aperture,"application descriptor is local, CPU visible and scanned out");
 check((u64)tables->CpuTranslatedAddress.QuadPart==0x200000000ull+tableOffset && tables->Size==tableLength && !tables->Flags.DirectFlip && !tables->Flags.Aperture && tables->Flags.CpuVisible,"table descriptor owns separate local non-scanout extent");
 check((u64)aperture->BaseAddress.QuadPart==0x304002000ull &&
       aperture->CommitLimit==d.WddmAperture.bytes,
       "advertised OS aperture uses captured nonzero GART base plus reserved offset");
 check(aperture->Flags.Aperture && aperture->Size==PAGING_APERTURE_DEFAULT_BYTES && out.PagingBufferSegmentId==BC250_WDDM_SEGMENT_APERTURE,"OS paging DMA uses prepared aperture ID2");
 for(i=0;i<3;i++)for(j=sizeof(DXGK_SEGMENTDESCRIPTOR4);j<stride;j++)check(((UCHAR*)storage)[i*stride+j]==0xCC,"descriptor stride padding untouched");
 q.pInputData=&in;q.InputDataSize=sizeof(in);q.pOutputData=&level;q.OutputDataSize=sizeof(level);
 for(i=0;i<4;i++){in.LevelIndex=i;check(WddmPageTableLevelDesc(&d,&q)==STATUS_SUCCESS && level.PageTableSegmentId==3 && level.PagingProcessPageTableSegmentId==3 && level.PageTableSizeInBytes==4096,"all hierarchy levels use table segment3");}
 q.pOutputData=&out;q.OutputDataSize=sizeof(out);out.NbSegment=2;
 check(WddmQuerySegment4(&d,&q)==STATUS_INVALID_PARAMETER,"short descriptor count refused");
 out.NbSegment=3;out.SegmentDescriptorStride=sizeof(DXGK_SEGMENTDESCRIPTOR4)-1;
 check(WddmQuerySegment4(&d,&q)==STATUS_INVALID_PARAMETER,"short descriptor stride refused");
 d.VramEnabled=0;out.NbSegment=0;
 check(WddmQuerySegment4(&d,&q)==STATUS_SUCCESS && !out.NbSegment && !d.ApertureOffered,"closed VRAM gate advertises no segments");
}

static void case_probe_physical_copy(void)
{
 BC250_DEVICE d={0};DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0};
 ULONG words[BC250_IB_PROBE_DWORDS];u64 leaf,physical;BOOLEAN system;unsigned i;int maps,copies;
 struct bc250_pte_fields fields;
 const u64 base=0x200000000ull;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=d.VramEnabled=d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(long long)base;d.VramLength=sizeof(cpu_storage);cpu_write_setting=1;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS,"probe initialization");
 memset(cpu_storage,0,sizeof(cpu_storage));d.VidMm->Pte.system_limit=0x1000000;
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<=4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;
  pte.Flags=BC250_DXGK_PTE_VALID | ((u64)(i<4?1:0)<<BC250_DXGK_PTE_SEGMENT_SHIFT);pte.PageAddress=i<4?i+1:0x123;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"probe hierarchy CPU initialized");
 }
 maps=cpu_map_calls;probe_copy_calls=probe_copy_fail=probe_copy_short=0;
 check(VidMmProbeIb(&d,base+4096,16,&leaf,&physical,&system,words) && physical==0x123010 && system && leaf && probe_copy_address==physical && probe_copy_bytes==sizeof(words),"probe copies exact VA offset with OS physical-memory API");
 check(words[0]==0xABC00000u && words[239]==0xABC000EFu && cpu_map_calls==maps,"probe returns payload without extra physical mappings");
 /* The entry the probe hands back is the leaf of the walk, the one that maps this address: it decodes to
  * the same page and the same domain that the probe reports, not to a directory above it. */
 bc250_pte_decode(leaf,BC250_PTE_LEAF,&fields);
 check(fields.valid && fields.system && fields.address==(physical&~4095ull),"probe returns the leaf entry that maps the probed address");
 check(VidMmProbeIb(&d,base+4096,4092,&leaf,&physical,&system,words) && probe_copy_bytes==4 && words[0]==0xABC00000u && words[1]==0,"probe at page end copies only one DWORD");
 probe_copy_short=1;
 check(!VidMmProbeIb(&d,base+4096,0,&leaf,&physical,&system,words) && !leaf && !physical && !system && words[0]==0 && words[239]==0,"short copy clears all partially returned data");
 probe_copy_short=0;probe_copy_fail=1;
 check(!VidMmProbeIb(&d,base+4096,0,&leaf,&physical,&system,words) && words[0]==0 && !physical,"failed OS copy cannot masquerade as valid zero snapshot");
 probe_copy_fail=0;copies=probe_copy_calls;
 check(!VidMmProbeIb(&d,base+4096,1,&leaf,&physical,&system,words) && probe_copy_calls==copies,"unaligned diagnostic address refuses before OS copy");
 VidMmStop(&d);check(!VidMmProbeIb(&d,base+4096,0,&leaf,&physical,&system,words) && probe_copy_calls==copies,"post-stop probe refuses before dereference/copy");
 check(!cpu_map_live && !shadow_pool_live && !flush_lock_depth && !flush_region_depth,"probe and stop release mapping and locks");
}

static void case_mdl_address(void)
{
 struct {MDL mdl;PFN_NUMBER pages[4];} m={{4*4096,0},{0x123,0x789,0x456,0xABC}};
 u64 address;unsigned page;
 for(page=0;page<4;page++) {
  check(GfxPagingMdlAddress(&m.mdl,0,(u64)page*4096,4096,&address) && address==(m.pages[page]<<12),"MDL fragmented page progress uses each PFN");
  check(GfxPagingMdlAddress(&m.mdl,page,4,8,&address) && address==(m.pages[page]<<12)+4,"MDL first-page index distinct from byte offset");
 }
 check(!GfxPagingMdlAddress(&m.mdl,4,0,1,&address) && !address,"MDL first-page outside extent refuses");
 check(!GfxPagingMdlAddress(&m.mdl,0,4095,2,&address),"MDL one-slice resolver refuses page crossing");
 check(!GfxPagingMdlAddress(&m.mdl,1,~0ull,1,&address),"MDL offset addition overflow refuses");
 m.mdl.ByteOffset=13;m.mdl.ByteCount=4096;
 check(!GfxPagingMdlAddress(&m.mdl,0,0,1,&address),"partial MDL first page prefix is not described memory");
 check(GfxPagingMdlAddress(&m.mdl,0,13,4083,&address) && address==(m.pages[0]<<12)+13,"partial MDL first page uses exact described byte interval");
 check(GfxPagingMdlAddress(&m.mdl,1,0,13,&address) && address==(m.pages[1]<<12),"partial MDL last page bounds account for initial byte offset");
 check(!GfxPagingMdlAddress(&m.mdl,1,0,14,&address) && !address,"partial MDL final byte overrun refuses");
 check(!GfxPagingMdlAddress(&m.mdl,1,13,1,&address),"MDL end is exclusive");
 /* A byte offset that starts behind the last described byte, not at it. The byte count alone cannot
  * refuse this one: the described part ends 4 bytes in front of the start, so the remaining length
  * underflows and looks large. */
 check(!GfxPagingMdlAddress(&m.mdl,1,17,1,&address) && !address,
       "MDL start behind the described end refuses");
 m.pages[0]=1ull<<52;
 check(!GfxPagingMdlAddress(&m.mdl,0,13,1,&address) && !address,"MDL overflowing PFN refuses before address use");
 m.mdl.ByteOffset=4096;
 check(!GfxPagingMdlAddress(&m.mdl,0,4096,1,&address),"malformed MDL byte offset refuses");
 m.mdl.ByteOffset=0;m.mdl.ByteCount=0;
 check(!GfxPagingMdlAddress(&m.mdl,0,0,1,&address),"empty MDL refuses");
 check(!GfxPagingMdlAddress(NULL,0,0,1,&address) && !address,"NULL MDL clears output");
 check(!GfxPagingMdlAddress(&m.mdl,0,0,1,NULL),"NULL output refuses");
}

static void case_physical_stream(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub*hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 struct {MDL mdl;PFN_NUMBER pages[4];} src={{4*4096,0},{0x123,0x789,0x456,0xABC}};
 struct {MDL mdl;PFN_NUMBER pages[4];} dst={{4*4096,0},{0xFED,0x987,0x654,0x321}};
 BC250_DEVICE dev={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_ENDPOINT source={&src.mdl,0,3*4096,1},destination={&dst.mdl,0,3*4096,0};
 BC250_PAGING_ENDPOINT local={NULL,0x100000200ull,3*4096,0};
 u32 buf[257];static u64 scratch[16];ULONG written;ULONGLONG next,done=0;
 unsigned i,pass=0;NTSTATUS status;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 dev.Gfx=&gfx;dev.VramMcBase=0x100000000ull;dev.VramLength=0x100000;
 gfx.PagingReady=1;gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"physical stream GART window initialized");
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 do {
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,3*4096,0,buf,128,180*4,done,&written,&next);
  check(status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER,"physical two-MDL stream accepted");
  check(next>done && next<=3*4096 && written==83*((next-done)/4096),"physical stream exact page progress");
  for(i=0;i<written;i+=83) {
   unsigned page=(unsigned)(done/4096)+i/83;
   u64 spte=((u64)buf[i+5]<<32)|buf[i+4],dpte=((u64)buf[i+7]<<32)|buf[i+6];
   check((spte&AMDGPU_PTE_ADDR_MASK)==(src.pages[page+1]<<12),"source MDL uses its own PFNs and FirstPage");
   check((dpte&AMDGPU_PTE_ADDR_MASK)==(dst.pages[page]<<12),"destination same offset selects different MDL PFNs");
   check(buf[i+36]==(u32)gfx.PagingWindow.mc && buf[i+38]==(u32)(gfx.PagingWindow.mc+4096),"physical copy uses distinct source and destination GART slots");
   check(buf[i+11]==1+3*(32+i),"physical markers include prior DMA command offset");
  }
  check(buf[180]==0xCCCCCCCCu,"physical stream respects command capacity canary");
  done=next;pass++;
 }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && pass<4);
 check(done==3*4096 && pass==2,"physical fragmented transfer completed in two buffers");
 status=GfxPagingBuildPhysical(&dev,&source,&local,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_SUCCESS && written==83 && next==64 && buf[38]==(u32)local.Address,"MDL to local keeps already-MC destination");
 status=GfxPagingBuildPhysical(&dev,&local,&destination,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_SUCCESS && written==83 && buf[36]==(u32)local.Address,"local to MDL keeps already-MC source");
 status=GfxPagingBuildPhysical(&dev,&local,&local,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_SUCCESS && written==7 && next==64,"physical local pair uses direct packet path");
 status=GfxPagingBuildPhysical(&dev,NULL,&destination,TRUE,64,0x87654321,buf,0,1024,0,&written,&next);
 check(status==STATUS_SUCCESS && written==81 && buf[36]==0x87654321,"physical MDL fill needs no source and preserves pattern");
 status=GfxPagingBuildPhysical(&dev,NULL,&local,TRUE,64,0x87654321,buf,0,1024,0,&written,&next);
 check(status==STATUS_SUCCESS && written==5 && next==64,"physical local fill uses direct packet path");
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,3*4096,0,buf,0,82*4,4096,&written,&next);
 check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && next==4096,"physical insufficient capacity preserves input progress");
 // A small buffer must not publish a valid prefix of an invalid total extent.
 memset(buf,0xCC,sizeof(buf));
 source.Length=4*4096;destination.Length=4*4096;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,4*4096,0,buf,0,96*4,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,257,0xCCCCCCCCu),"whole MDL range accounts for FirstPage before first packet");
 source.Length=3*4096;destination.Length=3*4096;
 dst.mdl.ByteCount=3*4096-1;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,3*4096,0,buf,0,96*4,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,257,0xCCCCCCCCu),"destination short final MDL byte refuses before first packet");
 dst.mdl.ByteCount=3*4096;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,3*4096,0,buf,0,96*4,0,&written,&next);
 check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && written==83 && next==4096,"exact MDL end permits bounded first batch");
 dst.mdl.ByteCount=4*4096;
 local.Address=dev.VramMcBase+dev.VramLength-4096;
 memset(buf,0xCC,sizeof(buf));
 status=GfxPagingBuildPhysical(&dev,&source,&local,FALSE,8192,0,buf,0,96*4,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,257,0xCCCCCCCCu),"whole local range crossing VRAM end refuses before first packet");
 check(GfxPagingEndpointValid(&dev,&local,4096),"exact local VRAM end is valid");
 check(!GfxPagingEndpointValid(&dev,&local,4097),"local VRAM end plus one byte refuses");
 local.Address=dev.VramMcBase-1;
 check(!GfxPagingEndpointValid(&dev,&local,1),"local address below VRAM base refuses");
 local.Address=~0ull-4095;dev.VramMcBase=local.Address;dev.VramLength=8192;
 check(!GfxPagingEndpointValid(&dev,&local,8192),"local interval arithmetic overflow refuses");
 local.Address=PAGING_SYSTEM_ADDRESS-4096;dev.VramMcBase=local.Address;
 check(!GfxPagingEndpointValid(&dev,&local,8192),"local interval cannot cross system marker bit");
 dev.VramMcBase=0x100000000ull;dev.VramLength=0x100000;local.Address=0x100000200ull;
 src.mdl.ByteOffset=13;source.FirstPage=0;
 check(!GfxPagingEndpointValid(&dev,&source,64),"physical endpoint zero progress cannot cover undescribed MDL prefix");
 source.FirstPage=1;
 check(GfxPagingEndpointValid(&dev,&source,3*4096),"MDL first page skips partial prefix while preserving valid tail");
 src.mdl.ByteOffset=0;
 src.pages[2]=1ull<<40;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,3*4096,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next,"unrepresentable second source PFN rolls back tentative first packet");
 src.pages[2]=0x456;
 destination.Length=63;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next,"endpoint extent preflight refuses overrun");
 destination.Length=3*4096;local.Address=dev.VramMcBase+dev.VramLength-32;
 status=GfxPagingBuildPhysical(&dev,&source,&local,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next,"local endpoint cannot cross device VRAM end");
 gfx.PagingWindowReady=0;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next,"physical system transfer requires reserved GART window");
 gfx.PagingReady=0;
 status=GfxPagingBuildPhysical(&dev,&source,&destination,FALSE,64,0,buf,0,1024,0,&written,&next);
 check(status==STATUS_INVALID_PARAMETER && !written && !next,"physical builder refuses unready engine");
 check(!flush_region_depth && !flush_lock_depth,"physical builder balances lifetime lock on all paths");
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_physical_fill_ddi(void)
{
 BC250_DEVICE dev={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_ENDPOINT endpoint;DXGKARG_BUILDPAGINGBUFFER b={0};
 ULONGLONG app,appLength,table,tableLength,moved,total,done,address;
 ULONG token;unsigned mode,passes;__declspec(align(8)) u32 dma[32],priv[PAGING_PRIVATE_BUFFER_BYTES/4];NTSTATUS status;
 dev.Profile=&g_Bc250DeviceProfiles[0];
 dev.VidMm=&g_VidMm;
 dev.Gfx=&gfx;dev.VramMcBase=0x100000000ull;dev.VramLength=16ull<<30;dev.VramEnabled=1;
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 prepare_layout_post(&dev);
 check(WddmMemoryLayout(&dev,&app,&appLength,&table,&tableLength),"physical fill obtains advertised layout");
 check(WddmLocalPagingEndpoint(&dev,1,dev.VramMcBase+app,28,64,&endpoint) && endpoint.Address==dev.VramMcBase+app+28,"local endpoint adds byte offset without doubling MC base");
 check(!WddmLocalPagingEndpoint(&dev,1,dev.VramMcBase+table,0,64,&endpoint),"application endpoint cannot name table segment");
 check(!WddmLocalPagingEndpoint(&dev,3,dev.VramMcBase+app,0,64,&endpoint),"table endpoint cannot name application segment");
 check(WddmLocalPagingEndpoint(&dev,3,dev.VramMcBase+table,0,tableLength,&endpoint),"table endpoint accepts exact advertised extent");
 check(!WddmLocalPagingEndpoint(&dev,3,dev.VramMcBase+table,0,tableLength+1,&endpoint),"table endpoint refuses reserved tail");
 check(!WddmLocalPagingEndpoint(&dev,2,0,0,64,&endpoint),"aperture endpoint is not reinterpreted as VRAM");
 check(!WddmLocalPagingEndpoint(&dev,1,dev.VramMcBase+app,~0ull,64,&endpoint),"segment byte offset overflow refuses");
 for(mode=0;mode<2;mode++) {
  total=mode ? (1ull<<32)+8192+36 : 3*4096+36;
  token=mode ? 1u<<20 : 0;done=mode ? (1ull<<32)-28 : 0;passes=0;
  address=dev.VramMcBase+app+28;
  do {
   ULONGLONG expected=4096-((address+done)&4095);
   if(expected>total-done)expected=total-done;
   memset(&b,0,sizeof(b));memset(dma,0xCC,sizeof(dma));memset(priv,0xCC,sizeof(priv));
   b.pDmaBuffer=dma;b.DmaSize=16*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
   b.DmaBufferWriteOffset=128;b.DmaBufferGpuVirtualAddress=0x700000000ull;b.MultipassOffset=token;
   b.Fill.FillSize=(SIZE_T)total;b.Fill.FillPattern=0xA5C31234;b.Fill.Destination.SegmentId=1;
   b.Fill.Destination.SegmentAddress.QuadPart=(LONGLONG)address;
   status=WddmBuildPhysicalFill(&dev,&b,&moved);
   check(status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER,"physical Fill DDI adapter accepts batch");
   check(moved==expected && moved>0 && b.MultipassOffset==token+1,"fill token counts page slices including partial first/last");
   check((((u64)dma[2]<<32)|dma[1])==address+done && dma[3]==0xA5C31234 && dma[4]+1==expected,"published fill packet has independent expected address pattern and byte count");
   check(b.DmaSize==16*4-20 && b.pDmaBuffer==dma+5 && b.DmaBufferWriteOffset==128,"fill publication advances remaining DMA without changing input command offset");
   check(all_pattern(dma+5,27,0xCCCCCCCCu),"fill command tail canary intact");
   /* The DMA buffer has a GPU virtual address, so the record is a whole-record slot: it is read at the
    * virtual address of its range, and no part of it can be taken alone. */
   check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),
         b.DmaBufferGpuVirtualAddress+128,20,1,NULL,NULL),"fill private record covers exactly the published command");
   check(!PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),
         b.DmaBufferGpuVirtualAddress+132,16,1,NULL,NULL),"a whole-record slot refuses a partial span");
   if(!mode && !passes)SaveQueuedFixture("direct.bin",priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),
       b.DmaBufferGpuVirtualAddress+128,20,1,dma[0]&255u);
   done+=moved;token=b.MultipassOffset;passes++;
   check((status==STATUS_SUCCESS)==(done==total),"fill completion only after exact final byte");
  }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && passes<8);
  check(done==total && passes==(mode?3u:4u),"unaligned and >4GiB resumed fill finish in expected page slices");
 }
 b.pDmaBuffer=dma;b.DmaSize=16*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 b.MultipassOffset=0;b.Fill.FillSize=64;b.Fill.Destination.SegmentId=3;
 b.Fill.Destination.SegmentAddress.QuadPart=(LONGLONG)(dev.VramMcBase+table+64);
 memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.Ready=1;g_VidMm.Write=1;
 route_storage_at(&g_VidMm,(u64)dev.VramPhysical.QuadPart+table,tableLength);
 check(PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4)==PAGING_PT_OK,"table fill shadow initialized");
 {
  u64 old=0x123456789ABCDEF0ull,read;
  check(PagingPtShadowApply(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,8,1,&old,1)==PAGING_PT_OK,"table fill known entry registered");
  b.DmaBufferPrivateDataSize=PAGING_PRIVATE_HEADER_BYTES;
  check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved &&
        PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,8,&read)==PAGING_PT_OK && read==old,
        "private refusal leaves logical table fill unpublished");
  b.DmaBufferPrivateDataSize=sizeof(priv);
 }

 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_SUCCESS && moved==64 && b.MultipassOffset==1 &&
       (((u64)dma[2]<<32)|dma[1])==dev.VramMcBase+table+64,"physical table-segment fill preserves full MC destination");
 {
  u64 read;
  check(PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,8,&read)==PAGING_PT_OK && read==0xA5C31234A5C31234ull,"accepted table fill updates logical known entry before later builds");
  check(PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,15,&read)==PAGING_PT_OK && read==0xA5C31234A5C31234ull,"full unknown PTE covered by fill becomes known");
 }
 b.pDmaBuffer=dma;b.DmaSize=16*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 b.MultipassOffset=0;b.DmaBufferGpuVirtualAddress=~0ull-8;b.Fill.FillPattern=0x11112222;
 memset(dma,0xCC,sizeof(dma));
 {
  u64 read;
  check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset &&
        PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,8,&read)==PAGING_PT_OK && read==0xA5C31234A5C31234ull &&
        all_pattern(dma,32,0xCCCCCCCCu),"private header address refusal leaves table shadow and DMA untouched");
 }
 b.DmaBufferGpuVirtualAddress=0x700000000ull;g_VidMm.Ready=0;
 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_DEVICE_NOT_READY && !moved && !b.MultipassOffset && !priv[0] &&
       b.pDmaBuffer==dma && all_pattern(dma,32,0xCCCCCCCCu),"shadow commit refusal invalidates private record without DMA or progress publication");
 memset(&g_VidMm,0,sizeof(g_VidMm));
 b.Fill.Destination.SegmentId=1;
 // Refusals must not advance DMA or the external token.
 b.pDmaBuffer=dma;b.DmaSize=16*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 b.MultipassOffset=0;b.Fill.FillSize=8192;b.Fill.Destination.SegmentAddress.QuadPart=(LONGLONG)(dev.VramMcBase+table-4096);
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset && b.pDmaBuffer==dma && all_pattern(dma,32,0xCCCCCCCCu),"whole application fill cannot cross into table segment");
 b.Fill.Destination.SegmentAddress.QuadPart=(LONGLONG)(dev.VramMcBase+app+28);b.Fill.FillSize=64;
 b.DmaBufferPrivateDataSize=PAGING_PRIVATE_HEADER_BYTES;
 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset && b.pDmaBuffer==dma,"private capacity refusal retains fill token and DMA pointer");
 b.DmaBufferPrivateDataSize=sizeof(priv);b.MultipassOffset=2;
 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_INVALID_PARAMETER && !moved,"fill token beyond final slice refuses");
 b.MultipassOffset=0;b.Fill.FillSize=65;
 check(WddmBuildPhysicalFill(&dev,&b,&moved)==STATUS_INVALID_PARAMETER && !moved,"non-DWORD fill refuses rather than truncates");
 
}

static void case_virtual_fill_publication(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 dma[256],priv[PAGING_PRIVATE_BUFFER_BYTES/4];
 u64 app,len,table,tableLen,moved,read,zero=0,physical;BOOLEAN system;
 ULONG written;NTSTATUS status;unsigned pass;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramEnabled=1;d.VramLength=16ull<<30;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;prepare_layout_post(&d);
 check(WddmMemoryLayout(&d,&app,&len,&table,&tableLen),"virtual fill layout positive control");
 memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.Ready=1;g_VidMm.Write=1;
 route_storage_at(&g_VidMm,(u64)d.VramPhysical.QuadPart+table,tableLen);
 check(PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4)==PAGING_PT_OK,"virtual fill logical storage ready");
 check(PagingPtShadowApply(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,0,1,&zero,1)==PAGING_PT_OK,"virtual fill table identity registered");
 translated=g_VidMm.SegmentPhysical;translation_by_offset=1;isSystem=0;translationOk=1;
 b.FillVirtual.FillSizeInBytes=8184;b.FillVirtual.DestinationVirtualAddress=0x40004;
 b.FillVirtual.FillPattern=0x12345678;b.DmaBufferWriteOffset=128;
 for(pass=0;pass<2;pass++) {
  memset(dma,0xCC,sizeof(dma));b.pDmaBuffer=dma;b.DmaSize=64;
  b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  status=WddmBuildVirtualFill(&d,4096,&b,&moved);
  check(status==(pass?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && moved==4092,"virtual fill publishes one partial page per small buffer");
  check(b.MultipassOffset==(pass?2u:1u) && b.DmaBufferWriteOffset==128,"virtual fill preserves slice resume and restores command offset");
  check((((u64)dma[2]<<32)|dma[1])==d.VramMcBase+table+(pass?0:4) && dma[3]==0x12345678 && dma[4]==4091,"virtual fill packet uses captured physical table identity and byte count");
  check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),128,20,0,NULL,NULL),"virtual fill accepted private record covers command");
  check(all_pattern(dma+5,251,0xCCCCCCCCu),"virtual fill leaves command tail untouched");
  check(PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,0,&read)==PAGING_PT_OK &&
    read==(pass?0x1234567812345678ull:0x1234567800000000ull),"virtual fill updates correct half before subsequent construction");
 }
 b.MultipassOffset=0;b.pDmaBuffer=dma;b.DmaSize=128;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildVirtualFill(&d,4096,&b,&moved)==STATUS_SUCCESS && moved==8184 && b.MultipassOffset==2 &&
       b.DmaBufferWriteOffset==128 && b.DmaSize==88,"two virtual page slices share one accumulated DMA buffer");
 check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),128,40,0,NULL,NULL),"two virtual fill records cover contiguous command offsets");
 b.MultipassOffset=0;b.pDmaBuffer=dma;b.DmaSize=64;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 b.FillVirtual.FillSizeInBytes=4;b.FillVirtual.FillPattern=0x99999999;b.DmaBufferGpuVirtualAddress=~0ull-8;
 check(WddmBuildVirtualFill(&d,4096,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset &&
       PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,0,&read)==PAGING_PT_OK && read==0x1234567812345678ull,"virtual fill publication refusal preserves logical contents and progress");
 b.DmaBufferGpuVirtualAddress=0;translationOk=0;
 check(WddmBuildVirtualFill(&d,4096,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset,"virtual fill translation refusal is not empty success");
 translationOk=1;
 check(GfxPagingBuildFillPage(&d,4096,0x40004,4096,0,dma,0,sizeof(dma),&written,&physical,&system)==STATUS_INVALID_PARAMETER && !written,"fill-page builder rejects crossing a VA page");
 translated=(u64)d.VramPhysical.QuadPart+app;
 b.FillVirtual.DestinationVirtualAddress=0x40004;b.FillVirtual.FillSizeInBytes=(1ull<<32)+8192;
 b.MultipassOffset=1u<<20;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);
 b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildVirtualFill(&d,4096,&b,&moved)==STATUS_SUCCESS && moved==8196 &&
       b.MultipassOffset==(1u<<20)+3 && b.pDmaBuffer==dma+15,
       "virtual Fill resumes above4GiB with exact three-slice tail and no length truncation");
 check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),128,60,0,NULL,NULL),
       "wide virtual Fill publishes all tail records with contiguous offsets");

 check(GfxPagingBuildFillPage(&d,4096,0x40004,4,0,dma,0,sizeof(dma),&written,&physical,&system)==STATUS_SUCCESS &&
       written==5 && physical==translated+4 && !system,"fill-page builder returns exact local CPU physical identity");
 {
  static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
  struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];static u64 scratch[16];
  hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
  g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
  gfx.PagingWindowReady=1;
  check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"virtual fill system aperture initialized");
  isSystem=1;translated=0x12345000;
  check(GfxPagingBuildFillPage(&d,4096,0x40004,4,0x11223344,dma,128,sizeof(dma),&written,&physical,&system)==STATUS_SUCCESS &&
        written==81 && physical==0x12345004 && system && dma[36]==0x11223344,"fill-page builder returns exact system identity with GART fill packets");
  memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;isSystem=0;
 }
 translation_by_offset=0;memset(&g_VidMm,0,sizeof(g_VidMm));
}

static void case_virtual_fill_real_walk(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0};
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 dma[64],priv[PAGING_PRIVATE_BUFFER_BYTES/4];
 u64 app,appLen,table,tableLen,base,root,pa,moved,encoded;BOOLEAN system;
 unsigned i;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramLength=16ull<<30;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;prepare_layout_post(&d);
 check(WddmMemoryLayout(&d,&app,&appLen,&table,&tableLen),"fill real-walker advertised split layout");
 cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
 check(VidMmStartLayout(&d,app,appLen,1,table,tableLen,3)==STATUS_SUCCESS,"fill real-walker startup");
 base=(u64)d.VramPhysical.QuadPart+table;root=base+4096;
 memset(cpu_storage,0,sizeof(cpu_storage));
 pte.Flags=BC250_DXGK_PTE_VALID | (3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;pte.PageAddress=i+1;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"fill real-walker directory initialization");
 }
 u.PageTableLevel=0;u.PageTableAddress.CpuVirtual=cpu_storage+4*512;
 u.StartIndex=16;pte.PageAddress=4;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"fill first VA maps its own leaf table");
 u.StartIndex=17;pte.PageAddress=5;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"fill second VA initially maps another page");
 encoded=cpu_storage[4*512+17];use_retained_walk=1;
 check(VidMmTranslatePaging(&d,root,0x10000,&pa,&system) && !system && pa==base+4*4096,"logical first destination positive control");
 check(VidMmTranslatePaging(&d,root,0x11000,&pa,&system) && !system && pa==base+5*4096,"logical second destination positive control");
 check(VidMmTranslateRetained(&d,root,0x11000,&pa,&system) && pa==base+5*4096,"live second destination positive control");
 b.FillVirtual.DestinationVirtualAddress=0x10000;b.FillVirtual.FillSizeInBytes=8192;b.FillVirtual.FillPattern=0;
 b.pDmaBuffer=dma;b.DmaSize=0;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);b.DmaBufferWriteOffset=64;
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildVirtualFill(&d,root,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset,
       "no command capacity prevents self-table fill publication");
 check(VidMmTranslatePaging(&d,root,0x11000,&pa,&system) && pa==base+5*4096 && all_pattern(dma,64,0xCCCCCCCCu),
       "unpublished fill leaves actual logical mapping and DMA untouched");
 b.DmaSize=sizeof(dma);
 status=WddmBuildVirtualFill(&d,root,&b,&moved);
 check(status==STATUS_INVALID_PARAMETER && moved==4096 && b.MultipassOffset==1,
       "accepted self-table fill makes next real translation fail after one-page prefix");
 check(b.pDmaBuffer==dma+5 && b.DmaSize==sizeof(dma)-20 && b.DmaBufferWriteOffset==64,
       "later translation refusal preserves first fill command and restores input offset");
 check((((u64)dma[2]<<32)|dma[1])==d.VramMcBase+table+4*4096 && dma[3]==0 && dma[4]==4095,
       "self-table fill packet retains resolved first physical target");
 check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,20,0,NULL,NULL),
       "accepted self-table fill private record covers prefix exactly");
 check(!VidMmTranslatePaging(&d,root,0x11000,&pa,&system),"actual logical walker sees accepted PTE invalidation");
 check(VidMmTranslateRetained(&d,root,0x11000,&pa,&system) && pa==base+5*4096 && cpu_storage[4*512+17]==encoded,
       "construction leaves live table unchanged before GPU execution");
 // Independent host application of the decoded first command, not GPU execution.
 {
  u64 mc=((u64)dma[2]<<32)|dma[1],offset=mc-d.VramMcBase-table;
  unsigned bytes=dma[4]+1;
  check(offset==4*4096 && bytes==4096,"decoded self-table fill bounds fit host memory model");
  if(offset==4*4096 && bytes==4096)memset((unsigned char*)cpu_storage+(size_t)offset,0,bytes);
 }
 check(!VidMmTranslateRetained(&d,root,0x11000,&pa,&system),"live walker observes invalidation after modeled fill execution");
 use_retained_walk=0;VidMmStop(&d);
 check(!cpu_map_live && !shadow_pool_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,
       "real-walker fill test drains storage and balances locks");
}

static void case_prepare_transfer(void)
{
 BC250_DEVICE d={0};DXGKARG_BUILDPAGINGBUFFER b={0};BC250_PAGING_ENDPOINT source,destination;
 struct {MDL mdl;PFN_NUMBER pages[4];} m={{4*4096,0},{0x123,0x789,0x456,0xABC}};
 struct {MDL mdl;PFN_NUMBER pages[4];} n={{4*4096,0},{0xFED,0x987,0x654,0x321}};
 u64 app,len,table,tableLen,progress,address;unsigned flag;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.VramEnabled=1;d.VramLength=16ull<<30;d.VramMcBase=0x100000000ull;prepare_layout_post(&d);
 check(WddmMemoryLayout(&d,&app,&len,&table,&tableLen),"Transfer preparation shared segment layout");
 b.Transfer.TransferSize=8192;b.Transfer.TransferOffset=28;b.Transfer.MdlOffset=1;
 b.Transfer.Source.SegmentId=0;b.Transfer.Source.pMdl=&m.mdl;
 b.Transfer.Destination.SegmentId=1;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app+64);
 check(WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && !progress && source.Mdl==&m.mdl &&
       !source.Address && source.FirstPage==1 && destination.Address==d.VramMcBase+app+92 && !destination.Mdl,
       "MDL-to-local preparation separates page offset from segment byte offset");
 check(GfxPagingMdlAddress(source.Mdl,source.FirstPage,0,4,&address) && address==m.pages[1]*4096,
       "TransferOffset is not added to prepared MDL address");
 b.MultipassOffset=1;
 for(flag=0;flag<32;flag++) {
  BOOLEAN ok;b.Transfer.Flags.Value=flag;
  ok=WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress);
  check((flag&3)?!ok && !source.Mdl && !source.Length && !destination.Length && !progress:
        ok && progress==4004,"Transfer flags preserve slice resume and refuse swizzle variants");
 }
 b.Transfer.Flags.Value=0x80000000u;
 check(!WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && !source.Length && !destination.Length && !progress,
       "reserved Transfer flag refuses without prepared output");
 b.Transfer.Flags.Value=28;b.Transfer.Destination.SegmentId=0;b.Transfer.Destination.pMdl=&n.mdl;
 b.Transfer.TransferOffset=0xffffffffu;
 check(WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && progress==4096 &&
       source.Mdl==&m.mdl && destination.Mdl==&n.mdl && source.FirstPage==1 && destination.FirstPage==1,
       "two distinct MDLs ignore segment-only offset and repeated start/end flags");
 b.Transfer.Source.SegmentId=1;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app+64);b.Transfer.TransferOffset=28;
 check(WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && source.Address==d.VramMcBase+app+92 &&
       destination.Mdl==&n.mdl && progress==4004,"local-to-MDL applies byte offset only to source");
 b.Transfer.Destination.SegmentId=3;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+table+128);
 check(WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && progress==3940 &&
       destination.Address==d.VramMcBase+table+156,"local pair uses independent page phases and already-MC bases");
 b.Transfer.Destination.SegmentId=2;
 check(!WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress) && !source.Length && !destination.Length,
       "unimplemented aperture endpoint refuses instead of pretending it is VRAM");
 b.Transfer.Destination.SegmentId=0;b.Transfer.Destination.pMdl=&n.mdl;b.Transfer.MdlOffset=3;
 check(!WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress),"MDL whole transfer beyond described tail refuses");
 b.Transfer.MdlOffset=1;b.Transfer.Destination.pMdl=NULL;
 check(!WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress),"NULL system MDL refuses rather than selecting local address zero");
 b.Transfer.Destination.pMdl=&n.mdl;b.MultipassOffset=100;
 check(!WddmPreparePhysicalTransfer(&d,&b,&source,&destination,&progress),"out-of-range Transfer slice token refuses");
 
}

static void case_copy_slice_identity(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];static u64 scratch[16];
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_ENDPOINT src={0},dst={0};BC250_PAGING_COPY_SLICE slice;
 struct {MDL mdl;PFN_NUMBER pages[3];} m={{3*4096,0},{0x123,0x987,0x456}};
 struct {MDL mdl;PFN_NUMBER pages[3];} n={{3*4096,0},{0xABC,0xDEF,0x321}};
 u32 buffer[256];ULONG written;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramMcBase=0x100000000ull;d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=1ull<<20;
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;gfx.PagingWindowReady=1;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"copy slice aperture initialized");
 src.Address=d.VramMcBase+1;src.Length=4096;dst.Address=d.VramMcBase+3;dst.Length=4096;
 status=GfxPagingBuildCopyPageEx(&d,&src,&dst,0,17,FALSE,buffer,128,sizeof(buffer),&written,&slice);
 check(status==STATUS_SUCCESS && written==34 && slice.Bytes==17 && !slice.SourceSystem && !slice.DestinationSystem &&
       slice.SourcePhysical==0x200000001ull && slice.DestinationPhysical==0x200000003ull,"local overlap slice returns identities used by staged packet");
 check(buffer[3]==1 && buffer[5]==0x80000 && buffer[20]==0x80000 && buffer[22]==3 && buffer[10]==97 && buffer[27]==98,
       "copy slice uses reserved stage and command-position markers");
 memset(buffer,0xCC,sizeof(buffer));
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,0,17,FALSE,buffer,128,47*4,&written,&slice)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
       !written && !slice.Bytes && !slice.SourcePhysical && !slice.DestinationPhysical && all_pattern(buffer,256,0xCCCCCCCCu),"short staged slice clears identities and emits nothing");
 gfx.PagingCopyStaging.size=0;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,0,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER && !slice.Bytes,"missing stage refuses overlap");
 dst.Address=d.VramMcBase+8192;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS && written==7 &&
       slice.SourcePhysical==0x200000005ull && slice.DestinationPhysical==0x200002004ull,"disjoint local copy keeps direct path and progress-adjusted identities");
 src.Mdl=&m.mdl;src.FirstPage=1;src.Address=0;src.Length=8192;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS && written==83 &&
       slice.SourceSystem && !slice.DestinationSystem && slice.SourcePhysical==0x987004 && slice.DestinationPhysical==0x200002004ull,
       "MDL source identity reflects FirstPage plus byte progress");
 dst.Mdl=&n.mdl;dst.FirstPage=0;dst.Address=0;dst.Length=8192;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4096,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS && written==83 &&
       slice.SourceSystem && slice.DestinationSystem && slice.SourcePhysical==0x456000 && slice.DestinationPhysical==0xDEF000,
       "two fragmented MDLs return distinct captured PFNs at next page");
 src.Mdl=NULL;src.Address=d.VramMcBase+1;src.Length=8192;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS && written==83 &&
       !slice.SourceSystem && slice.DestinationSystem && slice.SourcePhysical==0x200000005ull && slice.DestinationPhysical==0xABC004,
       "local-to-MDL slice returns direct source and system destination identities");
 src.Mdl=&m.mdl;src.Address=0;
 n.pages[1]=m.pages[2];gfx.PagingCopyStaging.size=4096;memset(buffer,0xCC,sizeof(buffer));
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4096,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS && written==100 && slice.SourcePhysical==slice.DestinationPhysical &&
       slice.SourceSystem && slice.DestinationSystem && buffer[38]==0x80000 && buffer[53]==0x80000,
       "physical system alias stages through private VRAM while GART mappings stay active");
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4095,2,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER && !written,"copy slice cannot cross either page boundary");
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,~0ull,2,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER && !written,"copy slice byte-progress overflow refuses");
 translationOk=1;translation_by_offset=1;translated=0x200000000ull;isSystem=0;fragmented=0;
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50003,17,FALSE,buffer,128,sizeof(buffer),&written,&slice)==STATUS_SUCCESS &&
       written==34 && slice.SourcePhysical==0x200000001ull && slice.DestinationPhysical==0x200000003ull &&
       !slice.SourceSystem && !slice.DestinationSystem && slice.Bytes==17,
       "different virtual pages sharing local physical page use staged captured identities");
 check(buffer[3]==1 && buffer[22]==3,"virtual local alias packet agrees with returned identity");
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50080,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS &&
       written==7 && slice.DestinationPhysical==0x200000080ull && buffer[5]==0x80,
       "virtual disjoint local ranges retain direct copy");
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50080,17,TRUE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_SUCCESS &&
       written==34,"virtual caller can force snapshot for whole-transfer ordering");
 isSystem=1;translated=0x123000;
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50003,17,FALSE,buffer,128,sizeof(buffer),&written,&slice)==STATUS_SUCCESS &&
       written==100 && slice.SourceSystem && slice.DestinationSystem &&
       slice.SourcePhysical==0x123001 && slice.DestinationPhysical==0x123003,
       "virtual system alias captures PFNs while mapped staging preserves source");
 memset(buffer,0xCC,sizeof(buffer));
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50003,17,FALSE,buffer,0,111*4,&written,&slice)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
       !written && !slice.Bytes && !slice.SourcePhysical && all_pattern(buffer,256,0xCCCCCCCCu),
       "virtual mapped staging refusal publishes no identity or payload");
 check(GfxPagingBuildVirtualCopyPage(&d,0,0x40001,0x50003,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER &&
       !written && !slice.Bytes,"virtual copy requires paging root");
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40FFF,0x50003,2,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER &&
       !written && !slice.Bytes,"virtual copy bounds source page");
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50FFF,2,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER &&
       !written && !slice.Bytes,"virtual copy bounds destination page");
 check(GfxPagingBuildVirtualCopyPage(&d,4096,~0ull,0x50003,1,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER &&
       !written && !slice.Bytes,"virtual copy rejects address wrap");
 translationOk=0;
 check(GfxPagingBuildVirtualCopyPage(&d,4096,0x40001,0x50003,17,FALSE,buffer,0,sizeof(buffer),&written,&slice)==STATUS_INVALID_PARAMETER &&
       !written && !slice.Bytes,"virtual unresolved copy cannot report stale identities");
 translationOk=1;translation_by_offset=0;isSystem=0;translated=0;
 check(!flush_lock_depth && !flush_region_depth,"copy slice lifetime lock balanced on success and refusal");
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_transfer_publication(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 dma[256],priv[PAGING_PRIVATE_BUFFER_BYTES/4];static u64 scratch[16];
 static unsigned char memory[32768],expected[32768];
 u64 app,len,table,tableLen,moved,total=0,value=0x123456789ABCDEF0ull,zero=0,read;
 unsigned pass=0,i;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramEnabled=1;d.VramLength=16ull<<30;d.VramMcBase=0x100000000ull;d.VramPhysical.QuadPart=0x200000000ll;
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+24576;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;prepare_layout_post(&d);
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(WddmMemoryLayout(&d,&app,&len,&table,&tableLen),"Transfer publication advertised layout");
 gfx.PagingCopyStaging.mc=d.VramMcBase+app+24576;
 b.Transfer.Source.SegmentId=1;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app+1);
 b.Transfer.Destination.SegmentId=1;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app+4097);
 b.Transfer.TransferSize=8192;b.DmaBufferWriteOffset=64;
 for(i=0;i<sizeof(memory);i++)memory[i]=(unsigned char)(i*13+i/129);
 memcpy(expected,memory,sizeof(memory));memmove(expected+4097,expected+1,8192);
 do {
  b.pDmaBuffer=dma;b.DmaSize=48*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  status=WddmBuildPhysicalTransfer(&d,&b,&moved);
  check(status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER,"physical Transfer accepts staged overlap prefix");
  check(moved==(pass==0?1u:pass==1?4096u:4095u) && b.MultipassOffset==pass+1 && b.DmaBufferWriteOffset==64,
        "physical overlap resumes in reverse slice order with exact progress");
  check(b.pDmaBuffer==dma+34 && dma[3]==app+(pass==0?8192u:pass==1?4096u:1u) &&
        dma[22]==dma[3]+4096 && dma[5]==app+24576 && dma[20]==app+24576,"reverse Transfer stages even individually disjoint slices");
  check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,34*4,0,NULL,NULL),
        "Transfer private record exactly covers accepted command prefix");
  if(dma[3]>=app && dma[3]-app<16384 && dma[22]>=app && dma[22]-app<16384 && dma[1]<4096 && dma[18]<4096) {
   memcpy(memory+(dma[5]-app),memory+(dma[3]-app),dma[1]+1);
   memcpy(memory+(dma[22]-app),memory+(dma[20]-app),dma[18]+1);
  }
  total+=moved;pass++;
 }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && pass<5);
 check(total==8192 && pass==3 && memcmp(memory,expected,16384)==0,"decoded reverse multi-buffer Transfer matches whole-range memmove");
 memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.Ready=1;g_VidMm.Write=1;
 route_storage_at(&g_VidMm,(u64)d.VramPhysical.QuadPart+table,tableLen);
 check(PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4)==PAGING_PT_OK,"Transfer table shadow ready");
 check(PagingPtShadowApply(&g_VidMm.Shadow,g_VidMm.SegmentPhysical,0,1,&value,1)==PAGING_PT_OK,"Transfer source metadata registered");
 check(PagingPtShadowApply(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,0,1,&zero,1)==PAGING_PT_OK,"Transfer destination metadata registered");
 memset(&b,0,sizeof(b));b.Transfer.Source.SegmentId=3;b.Transfer.Destination.SegmentId=3;
 b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+table);
 b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+table+4096);
 b.Transfer.TransferOffset=1;b.Transfer.TransferSize=7;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=PAGING_PRIVATE_HEADER_BYTES;
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset &&
       PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,0,&read)==PAGING_PT_OK && !read,
       "refused Transfer capacity leaves logical destination unchanged");
 b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==7 && b.MultipassOffset==1 &&
       PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,0,&read)==PAGING_PT_OK && read==(value&~255ull),
       "published unaligned table Transfer preserves untouched byte and commits source knowledge");
 b.MultipassOffset=0;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 g_VidMm.Ready=0;memset(dma,0xCC,sizeof(dma));
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_DEVICE_NOT_READY && !moved && !b.MultipassOffset &&
       !priv[0] && b.pDmaBuffer==dma && all_pattern(dma,256,0xCCCCCCCCu),
       "Transfer shadow commit refusal invalidates record without DMA publication");
 g_VidMm.Ready=1;
 {
  static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
  struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
  struct {MDL mdl;PFN_NUMBER pages[3];} mdl={{3*4096,0},{0x123,0x789,0x456}};
  struct {MDL mdl;PFN_NUMBER pages[3];} other={{3*4096,0},{0xABC,0xDEF,0x321}};
  hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
  gfx.PagingWindowReady=1;
  check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"Transfer publication GART window initialized");
  b.Transfer.Source.SegmentId=0;b.Transfer.Source.pMdl=&mdl.mdl;
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==7 &&
        PagingPtShadowRead(&g_VidMm.Shadow,g_VidMm.SegmentPhysical+4096,0,&read)==PAGING_PT_MISSING,
        "MDL-to-table Transfer clears unknown external bytes instead of retaining stale PTE");
  memset(&b,0,sizeof(b));b.Transfer.Source.pMdl=&mdl.mdl;b.Transfer.Destination.SegmentId=1;
  b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app);
  b.Transfer.TransferOffset=28;b.Transfer.TransferSize=8192;pass=0;total=0;
  do {
   b.pDmaBuffer=dma;b.DmaSize=96*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
   status=WddmBuildPhysicalTransfer(&d,&b,&moved);
   check(status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER,"MDL-to-local Transfer publishes mapped slice");
   check(moved==(pass%2?28u:4068u) && b.MultipassOffset==pass+1 && b.pDmaBuffer==dma+83,
         "mixed Transfer uses both endpoint page boundaries and resumes exactly");
   total+=moved;pass++;
  }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && pass<6);
  check(total==8192 && pass==4,"fragmented MDL-to-local transfer covers all bytes in four batches");
  memset(&b,0,sizeof(b));b.Transfer.Source.SegmentId=1;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+app);
  b.Transfer.Destination.pMdl=&mdl.mdl;b.Transfer.TransferOffset=28;b.Transfer.TransferSize=17;
  b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==17 && b.MultipassOffset==1 &&
        dma[36]==(u32)(d.VramMcBase+app+28) && dma[38]==(u32)(gfx.PagingWindow.mc+4096),
        "local-to-MDL Transfer publishes exact local source and mapped destination");
  b.MultipassOffset=0;b.Transfer.Source.SegmentId=0;b.Transfer.Source.pMdl=&other.mdl;
  b.Transfer.TransferSize=8192;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  memset(dma,0xCC,sizeof(dma));
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==8192 && b.MultipassOffset==2,
        "disjoint fragmented MDLs publish complete multi-page transfer");
  other.pages[0]=mdl.pages[1];other.pages[1]=mdl.pages[0];
  b.MultipassOffset=0;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  memset(dma,0xCC,sizeof(dma));
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset && all_pattern(dma,256,0xCCCCCCCCu),
        "swapped physical-page cycle requests a larger buffer without emitting a prefix");
  memset(hub,0,sizeof(*hub));
 }
 memset(&g_VidMm,0,sizeof(g_VidMm));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_virtual_transfer_real_walk(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0},zeros[512]={0};
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 dma[128],priv[PAGING_PRIVATE_BUFFER_BYTES/4];static u64 scratch[16];
 u64 app,appLen,table,tableLen,base,root,pa,moved,encoded;BOOLEAN system;
 unsigned i;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramLength=16ull<<30;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;prepare_layout_post(&d);
 check(WddmMemoryLayout(&d,&app,&appLen,&table,&tableLen),"Transfer real-walker advertised layout");
 cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
 check(VidMmStartLayout(&d,app,appLen,1,table,tableLen,3)==STATUS_SUCCESS,"Transfer real-walker startup");
 base=(u64)d.VramPhysical.QuadPart+table;root=base+4096;
 memset(cpu_storage,0,sizeof(cpu_storage));
 pte.Flags=BC250_DXGK_PTE_VALID | (3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 for(i=1;i<4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;pte.PageAddress=i+1;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer directory initialization");
 }
 u.PageTableLevel=0;u.PageTableAddress.CpuVirtual=cpu_storage+4*512;
 u.StartIndex=16;pte.PageAddress=4;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer first destination maps leaf table");
 u.StartIndex=17;pte.PageAddress=5;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer second destination maps data page");
 u.StartIndex=32;pte.PageAddress=6;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer source maps known zero page");
 u.StartIndex=33;pte.PageAddress=6;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer next source maps known zero page");
 u.StartIndex=48;pte.PageAddress=5;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer multipass first destination");
 u.StartIndex=49;pte.PageAddress=7;
 check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer multipass second destination");
 u.StartIndex=0;u.NumPageTableEntries=512;u.pPageTableEntries=zeros;
 for(i=5;i<=7;i++) {
  u.PageTableAddress.CpuVirtual=cpu_storage+i*512;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"Transfer data page registered with known bytes");
 }
 encoded=cpu_storage[4*512+17];use_retained_walk=1;
 check(VidMmTranslatePaging(&d,root,0x20000,&pa,&system) && !system && pa==base+6*4096,
       "Transfer source actual walker positive control");
 check(VidMmTranslatePaging(&d,root,0x11000,&pa,&system) && !system && pa==base+5*4096,
       "Transfer destination actual walker positive control");
 b.TransferVirtual.SourceVirtualAddress=0x20000;b.TransferVirtual.DestinationVirtualAddress=0x30000;
 b.TransferVirtual.TransferSizeInBytes=8192;b.DmaBufferWriteOffset=64;
 for(i=0;i<2;i++) {
  b.pDmaBuffer=dma;b.DmaSize=16*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  status=WddmBuildVirtualTransfer(&d,root,&b,&moved);
  check(status==(i?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && moved==4096 &&
        b.MultipassOffset==i+1,"virtual Transfer resumes exactly one page per DMA buffer");
  check(b.pDmaBuffer==dma+7 && b.DmaBufferWriteOffset==64 &&
        PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,28,0,NULL,NULL),
        "virtual Transfer private records cover exact published command");
  check((((u64)dma[4]<<32)|dma[3])==d.VramMcBase+table+6*4096 &&
        (((u64)dma[6]<<32)|dma[5])==d.VramMcBase+table+(i?7:5)*4096,
        "virtual Transfer packet follows independent real page translations");
 }
 b.TransferVirtual.DestinationVirtualAddress=0x10000;b.MultipassOffset=0;
 b.pDmaBuffer=dma;b.DmaSize=0;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildVirtualTransfer(&d,root,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset,
       "no capacity prevents virtual self-table copy");
 check(VidMmTranslatePaging(&d,root,0x11000,&pa,&system) && pa==base+5*4096 && all_pattern(dma,128,0xCCCCCCCCu),
       "unpublished copy preserves actual logical mapping and DMA");
 b.DmaSize=sizeof(dma);b.DmaBufferGpuVirtualAddress=~0ull-8;
 check(WddmBuildVirtualTransfer(&d,root,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset &&
       VidMmTranslatePaging(&d,root,0x11000,&pa,&system) && pa==base+5*4096,
       "private-header refusal precedes virtual table commit");
 b.DmaBufferGpuVirtualAddress=0;
 status=WddmBuildVirtualTransfer(&d,root,&b,&moved);
 check(status==STATUS_INVALID_PARAMETER && moved==4096 && b.MultipassOffset==1,
       "accepted virtual self-table copy invalidates next real translation after one prefix");
 check(b.pDmaBuffer==dma+7 && b.DmaSize==sizeof(dma)-28 && b.DmaBufferWriteOffset==64 &&
       PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,28,0,NULL,NULL),
       "later translation refusal preserves published copy and restores input offset");
 check(!VidMmTranslatePaging(&d,root,0x11000,&pa,&system),"logical walker observes accepted copy before next construction");
 check(VidMmTranslateRetained(&d,root,0x11000,&pa,&system) && pa==base+5*4096 && cpu_storage[4*512+17]==encoded,
       "copy construction leaves live table untouched");
 {
  u64 src=(((u64)dma[4]<<32)|dma[3])-d.VramMcBase-table;
  u64 dst=(((u64)dma[6]<<32)|dma[5])-d.VramMcBase-table;
  unsigned bytes=dma[1]+1;
  check(src==6*4096 && dst==4*4096 && bytes==4096,"decoded copy fits independent host data model");
  if(src==6*4096 && dst==4*4096 && bytes==4096)
   memcpy((unsigned char*)cpu_storage+(size_t)dst,(unsigned char*)cpu_storage+(size_t)src,bytes);
 }
 check(!VidMmTranslateRetained(&d,root,0x11000,&pa,&system),"live walker observes copied invalidation after modeled execution");
 use_retained_walk=0;VidMmStop(&d);
 // Resume near the end of a wide request without simulating a4GiB GPU run.
 translated=(u64)d.VramPhysical.QuadPart+app;translation_by_offset=1;translationOk=1;isSystem=0;
 gfx.PagingCopyStaging.mc=d.VramMcBase+app+0x80000;gfx.PagingCopyStaging.size=4096;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 memset(&b,0,sizeof(b));b.TransferVirtual.SourceVirtualAddress=0x20000;
 b.TransferVirtual.DestinationVirtualAddress=0x30000;b.TransferVirtual.TransferSizeInBytes=(1ull<<32)+17;
 b.MultipassOffset=1u<<20;b.DmaBufferWriteOffset=128;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);
 b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildVirtualTransfer(&d,4096,&b,&moved)==STATUS_SUCCESS && moved==17 &&
       b.MultipassOffset==(1u<<20)+1 && b.pDmaBuffer==dma+34,
       "virtual Transfer resumes beyond4GiB with exact staged tail");
 check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),128,136,0,NULL,NULL),
       "wide virtual Transfer tail has valid private coverage");
 translation_by_offset=0;g_adev.sdma.fence_mem.cpu=NULL;
 check(!cpu_map_live && !shadow_pool_live && !cpu_lock_depth && !flush_lock_depth && !flush_region_depth,
       "real-walker Transfer test drains storage and balances locks");
}

static void case_aperture_partition(void)
{
 PAGING_WINDOW window;PAGING_APERTURE aperture,invalid;
 unsigned long long mc,table;unsigned i;
 const unsigned long long start=0x300000000ull,root=0x400000000ull,limit=0x1000000000000ull;
 check(PagingWindowInit(start,512ull<<20,root,1ull<<20,&window),"OS partition temporary window positive control");
 check(PagingApertureInit(start,512ull<<20,root,1ull<<20,PAGING_APERTURE_MIN_BYTES,&aperture),"OS aperture fits existing512MiB GART");
 check(aperture.mc==start+67117056 && aperture.table==root+131088 &&
       aperture.bytes==268435456,"OS aperture independently calculated MC and PTE extent");
 check(aperture.mc>=window.mc+8192 && aperture.table>=window.table+16 &&
       aperture.mc>=start+67108864,"OS partition excludes driver allocations and both temporary slots");
 check(PagingApertureRange(&aperture,0,65536,&mc,&table) &&
       mc==aperture.mc && table==aperture.table,"complete advertised OS range is representable");
 check(PagingApertureRange(&aperture,65535,1,&mc,&table) &&
       mc==start+335548416 && table==root+655368,"last OS page maps final reserved PTE");
 for(i=0;i<65536;i+=997) {
  check(PagingApertureRange(&aperture,i,65536-i,&mc,&table) &&
        mc==start+67117056+(unsigned long long)i*4096 &&
        table==root+131088+(unsigned long long)i*8,
        "OS range coordinates remain independent across aperture");
 }
 check(!PagingApertureRange(&aperture,65535,2,&mc,&table) && !mc && !table,"OS page count cannot overrun final PTE");
 check(!PagingApertureRange(&aperture,65536,1,&mc,&table) && !mc && !table,"OS first page cannot equal exclusive end");
 check(!PagingApertureRange(&aperture,0,0,&mc,&table) && !mc && !table,"empty aperture operation refused");
 check(!PagingApertureRange(&aperture,~0ull,1,&mc,&table) && !mc && !table,"OS page offset wrap refused");
 check(!PagingApertureRange(&aperture,1,~0ull,&mc,&table) && !mc && !table,"OS page count wrap refused");
 check(!PagingApertureRange(&aperture,0,1,&mc,&mc) && !mc,"aliased output locations refused");
 check(!PagingApertureInit(start,335552511,root,1ull<<20,PAGING_APERTURE_MIN_BYTES,&invalid) &&
       !invalid.mc && !invalid.table && !invalid.bytes,"short GART cannot partially advertise OS extent");
 check(!PagingApertureInit(start,512ull<<20,root,655375,PAGING_APERTURE_MIN_BYTES,&invalid) &&
       !invalid.bytes,"short PTE table cannot back entire OS extent");
 check(!PagingApertureInit(start+1,512ull<<20,root,1ull<<20,PAGING_APERTURE_MIN_BYTES,&invalid) && !invalid.bytes,"unaligned GART base refused");
 check(!PagingApertureInit(start,512ull<<20,root+1,1ull<<20,PAGING_APERTURE_MIN_BYTES,&invalid) && !invalid.bytes,"unaligned PTE base refused");
 check(PagingApertureInit(limit-335552512,335552512,limit-655376,655376,PAGING_APERTURE_MIN_BYTES,&invalid) &&
       invalid.mc+invalid.bytes==limit &&
       invalid.table+(invalid.bytes/4096)*8==limit,"48bit exclusive ends accepted exactly");
 check(!PagingApertureInit(limit-335552512+4096,335552512,root,1ull<<20,PAGING_APERTURE_MIN_BYTES,&invalid) &&
       !invalid.bytes,"48bit MC overrun refused");
 check(!PagingApertureInit(start,512ull<<20,limit-655376+8,655376,PAGING_APERTURE_MIN_BYTES,&invalid) &&
       !invalid.bytes,"48bit PTE overrun refused");
 invalid=aperture;invalid.bytes=0;
 check(!PagingApertureRange(&invalid,0,1,&mc,&table) && !mc && !table,"uninitialized OS extent refused");
}

static void case_aperture_ddi(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};struct amdgpu_bo bo={0};
 struct {MDL mdl;PFN_NUMBER pages[520];} m;
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 dma[2048],priv[PAGING_PRIVATE_BUFFER_BYTES/4];static u64 scratch[16];
 static u64 logical[PAGING_APERTURE_MIN_BYTES/4096];
 u64 table,mc,value;unsigned i,pass,count,done;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.gmc.gart_start=0x300000000ull;g_adev.gmc.gart_size=512ull<<20;
 bo.gpu_addr=0x400000000ull;g_adev.gart.bo=&bo;g_adev.gart.table_size=1ull<<20;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x500000000ull;
 check(PagingApertureInit(g_adev.gmc.gart_start,g_adev.gmc.gart_size,bo.gpu_addr,g_adev.gart.table_size,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),
       "aperture DDI uses captured advertised geometry");
 check(PagingApertureStateInit(&g_VidMm.Aperture,&d.WddmAperture,logical,(unsigned)(PAGING_APERTURE_MIN_BYTES/4096)),"logical aperture fixture");
 g_VidMm.Ready=TRUE;g_VidMm.Write=TRUE;b.Operation=DXGK_OPERATION_MAP_APERTURE_SEGMENT;
 // Failed private-header publication must not expose a new planned mapping.
 m.pages[1]=0x12311;
 m.mdl.ByteOffset=7;m.mdl.ByteCount=520*4096-14;
 for(i=0;i<520;i++)m.pages[i]=0x12300+i*17;
 m.pages[0]=~0ull; // skipped MDL page is deliberately unrepresentable
 b.MapApertureSegment.SegmentId=2;b.MapApertureSegment.OffsetInPages=13;
 b.MapApertureSegment.NumberOfPages=12;b.MapApertureSegment.pMdl=&m.mdl;
 b.MapApertureSegment.MdlOffset=1;b.MapApertureSegment.Flags.CacheCoherent=1;b.DmaBufferWriteOffset=64;
 for(pass=0;pass<2;pass++) {
  done=b.MultipassOffset;count=pass?3:9;
  memset(dma,0xCC,sizeof(dma));b.pDmaBuffer=dma;b.DmaSize=48*4;
  b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  status=WddmBuildAperture(&d,&b,FALSE);
  check(status==(pass?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) &&
        b.MultipassOffset==done+count,"map aperture resumes by accepted PTE count");
  check(PagingApertureStateResolve(&g_VidMm.Aperture,d.WddmAperture.mc+(13+done)*4096,4096,&value) && value==m.pages[1+done]*4096,"accepted map publishes actual physical page identity");
  check(PagingApertureRange(&d.WddmAperture,13+done,count,&mc,&table) &&
        (((u64)dma[2]<<32)|dma[1])==table && dma[3]==2*count-1,
        "map packet addresses exact advertised PTE subrange");
  for(i=0;i<count;i++) {
   value=((u64)dma[5+2*i]<<32)|dma[4+2*i];
   check((value&AMDGPU_PTE_ADDR_MASK)==m.pages[1+done+i]*4096 &&
         (value&AMDGPU_PTE_SNOOPED) && (value&AMDGPU_PTE_SYSTEM) && (value&AMDGPU_PTE_VALID),
         "map preserves fragmented MDL PFNs, MdlOffset and coherent flags");
  }
  check(dma[4+2*count+3]==49 && dma[14+2*count+1]==TEST_REQ_ID &&
        dma[14+2*count+12]==1,"map orders fresh marker then GART invalidate");
  check(b.DmaBufferWriteOffset==64 && b.pDmaBuffer==dma+29+2*count &&
        PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),64,(29+2*count)*4,0,NULL,NULL),
        "map publishes matching DMA/private records without changing input command offset");
 }
 b.MapApertureSegment.Flags.CacheCoherent=0;b.MapApertureSegment.NumberOfPages=1;b.MultipassOffset=0;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_SUCCESS && !(dma[4]&AMDGPU_PTE_SNOOPED),
       "noncoherent map clears snoop while retaining explicit PFN");
 b.MapApertureSegment.NumberOfPages=519;b.MultipassOffset=0;
 for(pass=0;pass<3;pass++) {
  b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  count=pass==2?7:256;
  check(WddmBuildAperture(&d,&b,FALSE)==(pass==2?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) &&
        b.MultipassOffset==(pass==2?519:(pass+1)*256) && b.pDmaBuffer==dma+29+2*count,
        "large MDL map uses bounded stack batches and includes partial final MDL page");
 }
 b.MapApertureSegment.NumberOfPages=1;b.MultipassOffset=0;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 memset(dma,0xCC,sizeof(dma));b.DmaBufferGpuVirtualAddress=~0ull-8;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset &&
       b.pDmaBuffer==dma && all_pattern(dma,2048,0xCCCCCCCCu),"aperture header refusal cannot advance mapping progress");
 b.DmaBufferGpuVirtualAddress=0;b.DmaSize=31*4;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !b.MultipassOffset &&
       all_pattern(dma,2048,0xCCCCCCCCu),"aperture insufficient complete reservation writes no DMA");
 b.DmaSize=sizeof(dma);b.MapApertureSegment.Flags.Value=2;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset,"reserved map flag refused");
 b.MapApertureSegment.Flags.Value=0;b.MapApertureSegment.NumberOfPages=520;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset,"map preflights whole MDL page span");
 b.MapApertureSegment.NumberOfPages=1;b.MapApertureSegment.OffsetInPages=65536;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset,"map cannot escape advertised aperture");
 b.MapApertureSegment.OffsetInPages=13;m.pages[1]=~0ull;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset &&
       all_pattern(dma,2048,0xCCCCCCCCu),"unrepresentable PFN cannot become a truncated successful mapping");
 {
  ULONGLONG before=0,after=0;
  b.Operation=DXGK_OPERATION_MAP_APERTURE_SEGMENT;
  b.MapApertureSegment.OffsetInPages=13;b.MapApertureSegment.MdlOffset=1;
  b.MapApertureSegment.NumberOfPages=12;b.MapApertureSegment.pMdl=&m.mdl;
  check(PagingApertureStateResolve(&g_VidMm.Aperture,d.WddmAperture.mc+13*4096,4,&before),"old mapping exists before publication refusal");
  m.pages[1]=0x77777;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);
  b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=0;
  check(WddmPublishPagingRecord(&d,&b,8,FALSE,0,1)==STATUS_INVALID_PARAMETER &&
        PagingApertureStateResolve(&g_VidMm.Aperture,d.WddmAperture.mc+13*4096,4,&after) && before==after,
        "private header refusal leaves aperture mapping unchanged");
  b.DmaBufferPrivateDataSize=sizeof(priv);
 }
 m.pages[1]=0x12311;d.WddmAperture.table+=8;
 check(WddmBuildAperture(&d,&b,FALSE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset,"live geometry mismatch prevents writes to stale PTE range");
 d.WddmAperture.table-=8;
 memset(&b,0,sizeof(b));b.Operation=DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;b.UnmapApertureSegment.SegmentId=2;b.UnmapApertureSegment.OffsetInPages=65534;
 b.UnmapApertureSegment.NumberOfPages=2;b.UnmapApertureSegment.DummyPage.QuadPart=0x98765000;
 b.DmaBufferWriteOffset=128;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);
 b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 { u64 mapped[2]={0x11111000,0x22222000};
   check(PagingApertureStateMap(&g_VidMm.Aperture,65534,2,mapped,~4095ull),"seed actual mapping before unmap"); }
 check(WddmBuildAperture(&d,&b,TRUE)==STATUS_SUCCESS && b.MultipassOffset==2 &&
       b.pDmaBuffer==dma+33 && (dma[4]&AMDGPU_PTE_VALID) && dma[4]==dma[6] && dma[5]==dma[7] &&
       ((((u64)dma[5]<<32)|dma[4])&AMDGPU_PTE_ADDR_MASK)==0x98765000,
       "unmap final aperture pages repeat supplied valid dummy PTE instead of zero");
 check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),128,33*4,0,NULL,NULL),
       "unmap publishes ordered packet with exact private coverage");
 b.MultipassOffset=0;b.UnmapApertureSegment.DummyPage.QuadPart++;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildAperture(&d,&b,TRUE)==STATUS_INVALID_PARAMETER && !b.MultipassOffset,"unaligned dummy physical page refused");
 check(!PagingApertureStateResolve(&g_VidMm.Aperture,d.WddmAperture.mc+65534ull*4096,4,&value),"accepted unmap invalidates logical access despite valid hardware dummy PTE");
 RtlZeroMemory(&g_VidMm.Aperture,sizeof(g_VidMm.Aperture));
 check(!flush_lock_depth && !flush_region_depth,"aperture map/unmap engine lifetime locks balance");
 memset(hub,0,sizeof(*hub));g_adev.gart.bo=NULL;g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_aperture_state_lifetime(void)
{
 BC250_DEVICE d={0};int before=shadow_pool_live;u64 physical;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=d.VramEnabled=d.VramWriteEnabled=1;
 d.VramPhysical.QuadPart=0x200000000ull;d.VramLength=0x200000;
 cpu_map_fail=0;cpu_write_setting=1;
 check(PagingApertureInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"lifetime aperture geometry");
 check(VidMmStartLayout(&d,0,0x100000,1,0x100000,sizeof(cpu_storage),3)==STATUS_SUCCESS,
       "actual VidMm start prepares table and aperture storage");
 /* Three owned allocations: the adapter's own VidMm state, the table shadow and the aperture entries. */
 check(shadow_pool_live==before+3 && d.VidMm->Aperture.count==65536 &&
       !PagingApertureStateResolve(&d.VidMm->Aperture,d.WddmAperture.mc,4,&physical),
       "new aperture storage is owned and initially unmapped");
 VidMmStop(&d);
 check(shadow_pool_live==before && d.VidMm==NULL,
       "actual VidMm stop releases logical storage under its CPU-reader lock");
}

// Decode actual map/copy packets into independent sparse physical backing.
// This checks byte content across DDI resumes, not GPU ordering/cache behavior.
static void case_indirect_multipass_bytes(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 static u64 scratch[16],logical[65536];
 static unsigned char memory[6][4096],expected[6][4096];
 const u64 physical[6]={0x100123000ull,0x300789000ull,0x200456000ull,
                        0x400ABC000ull,0x600DEF000ull,0x500321000ull};
 struct {MDL mdl;PFN_NUMBER pages[3];} source={{12288,0},{0}},destination={{12288,0},{0}};
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
  d.VidMm=&g_VidMm;
 unsigned mode,limit,i,j,pass;__declspec(align(8)) u32 dma[1024],priv[PAGING_PRIVATE_BUFFER_BYTES/4];
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"byte replay temporary window");
 check(PagingApertureInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"byte replay permanent aperture");
 check(PagingApertureStateInit(&g_VidMm.Aperture,&d.WddmAperture,logical,65536),"byte replay logical state");
 g_VidMm.Ready=g_VidMm.Write=TRUE;
 check(PagingApertureStateMap(&g_VidMm.Aperture,0,3,physical,~4095ull) &&
       PagingApertureStateMap(&g_VidMm.Aperture,10,3,physical+3,~4095ull),"byte replay fragmented high physical pages");
 for(i=0;i<3;i++){source.pages[i]=physical[i]>>12;destination.pages[i]=physical[i+3]>>12;}
 for(mode=0;mode<4;mode++)for(limit=0;limit<2;limit++) {
  DXGKARG_BUILDPAGINGBUFFER b={0};u64 moved,total=0;NTSTATUS status;
  unsigned srcStart=(mode&1)?17:0,dstStart=(mode&2)?31:0;
  for(i=0;i<6;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
  memcpy(expected,memory,sizeof(memory));
  for(i=0;i<8192;i++)expected[3+(dstStart+i)/4096][(dstStart+i)%4096]=memory[(srcStart+i)/4096][(srcStart+i)%4096];
  if(mode&1){b.Transfer.Source.SegmentId=2;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.WddmAperture.mc+srcStart);}
  else b.Transfer.Source.pMdl=&source.mdl;
  if(mode&2){b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.WddmAperture.mc+10*4096+dstStart);}
  else b.Transfer.Destination.pMdl=&destination.mdl;
  b.Transfer.TransferSize=8192;b.DmaBufferWriteOffset=128;
  pass=0;
  do {
   u64 srcPhys,dstPhys,srcMc,dstMc;unsigned sp=6,dp=6,so,doff,bytes,prior=b.MultipassOffset;
   b.pDmaBuffer=dma;b.pDmaBufferPrivateData=priv;
   b.DmaSize=limit?sizeof(dma):96*4;
   b.DmaBufferPrivateDataSize=limit?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,96*4):sizeof(priv);
   memset(dma,0xCC,sizeof(dma));memset(priv,0xCC,sizeof(priv));
   status=WddmBuildPhysicalTransfer(&d,&b,&moved);
   check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && moved &&
         b.MultipassOffset==prior+1 && b.DmaBufferWriteOffset==128 && b.pDmaBuffer==dma+83,
         "indirect byte replay accepts exactly one slice with DMA or private capacity limit");
   if(b.pDmaBuffer!=dma+83 || !moved)break;
   check(PagingPrivateVisit(priv,(unsigned)((limit?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,96*4):sizeof(priv))-b.DmaBufferPrivateDataSize),128,83*4,0,NULL,NULL),
         "indirect byte replay accepted private record covers exact command range");
   srcPhys=((u64)dma[4]|((u64)dma[5]<<32))&0x0000FFFFFFFFF000ull;
   dstPhys=((u64)dma[6]|((u64)dma[7]<<32))&0x0000FFFFFFFFF000ull;
   srcMc=(u64)dma[36]|((u64)dma[37]<<32);dstMc=(u64)dma[38]|((u64)dma[39]<<32);
   so=(unsigned)(srcMc-gfx.PagingWindow.mc);doff=(unsigned)(dstMc-gfx.PagingWindow.mc-4096);bytes=dma[34]+1;
   for(i=0;i<6;i++){if(srcPhys==physical[i])sp=i;if(dstPhys==physical[i])dp=i;}
   check(dma[0]==SDMA_PKT_HEADER_OP(SDMA_OP_WRITE) && dma[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) &&
         sp<3 && dp>=3 && dp<6 && so<4096 && doff<4096 && bytes<=4096-so && bytes<=4096-doff && bytes==moved,
         "indirect byte replay decodes high PFNs and bounded copy offsets/count");
   if(sp>=3 || dp<3 || dp>=6 || so>=4096 || doff>=4096 || bytes>4096-so || bytes>4096-doff)break;
   memcpy(memory[dp]+doff,memory[sp]+so,bytes);
   check(all_pattern(dma+83,1024-83,0xCCCCCCCCu),"indirect byte replay leaves unused DMA tail untouched");
   total+=moved;pass++;
  }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && pass<8);
  check(status==STATUS_SUCCESS && total==8192 && pass>=2 && pass<=5 && !memcmp(memory,expected,sizeof(memory)),
        "MDL/aperture multi-buffer copy matches independent byte oracle including untouched boundaries");
 }
 RtlZeroMemory(&g_VidMm.Aperture,sizeof(g_VidMm.Aperture));
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_aperture_transfer(void)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];static u64 scratch[16],logical[65536];
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_ENDPOINT src={0},dst={0};BC250_PAGING_COPY_SLICE slice;
 struct {MDL mdl;PFN_NUMBER pages[2];} m={{8192,0},{0x123,0x987}};
 DXGKARG_BUILDPAGINGBUFFER b={0};u64 pages[2]={0x123000,0x987000},progress,moved;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 __declspec(align(8)) u32 dma[2048],priv[PAGING_PRIVATE_BUFFER_BYTES/4];ULONG written;
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;prepare_layout_post(&d);
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;gfx.PagingWindowReady=1;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=scratch;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"transfer temporary window");
 check(PagingApertureInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"transfer permanent aperture");
 check(PagingApertureStateInit(&g_VidMm.Aperture,&d.WddmAperture,logical,65536),"transfer logical state");
 g_VidMm.Ready=g_VidMm.Write=TRUE;
 check(PagingApertureStateMap(&g_VidMm.Aperture,0,2,pages,~4095ull),"transfer maps fragmented physical pages");
 b.Transfer.Source.SegmentId=2;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;
 b.Transfer.Destination.SegmentId=1;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+0x20000);
 b.Transfer.TransferSize=8192;
 check(WddmPreparePhysicalTransfer(&d,&b,&src,&dst,&progress) && src.Aperture && !src.Mdl && !dst.Aperture,
       "segment2 preflight chooses aperture rather than VRAM base");
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,4096,4096,FALSE,dma,0,sizeof(dma),&written,&slice)==STATUS_SUCCESS &&
       slice.SourceSystem && slice.SourcePhysical==0x987000 && !slice.DestinationSystem,
       "fragmented second aperture page resolves to exact system physical identity");
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==8192 && b.MultipassOffset==2,
       "actual aperture-to-local DDI publishes both page transactions");
 b.MultipassOffset=0;b.Transfer.Source.SegmentId=1;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+0x20000);
 b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==8192 && b.MultipassOffset==2,
       "actual local-to-aperture DDI publishes both page transactions");
 b.MultipassOffset=0;b.Fill.Destination.SegmentId=2;
 b.Fill.Destination.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;b.Fill.FillSize=8192;b.Fill.FillPattern=0xBC250;
 b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmBuildPhysicalFill(&d,&b,&moved)==STATUS_SUCCESS && moved==8192,
       "aperture fill resolves both mapped system pages through same endpoint route");
 {u64 otherPages[2]={0xAAA000,0xBBB000};
  check(PagingApertureStateMap(&g_VidMm.Aperture,10,2,otherPages,~4095ull),"map disjoint aperture destination");
  b.MultipassOffset=0;b.Transfer.Source.SegmentId=2;
  b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;
  b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.WddmAperture.mc+10*4096);
  b.Transfer.TransferSize=8192;
  b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==8192 && b.MultipassOffset==2,
        "disjoint fragmented aperture-to-aperture transfer is admitted");
  m.pages[0]=0xAAA;m.pages[1]=0xBBB;
  b.MultipassOffset=0;b.Transfer.Destination.SegmentId=0;b.Transfer.Destination.pMdl=&m.mdl;
  b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && moved==8192,
        "disjoint fragmented aperture-to-MDL transfer is admitted");
  m.pages[0]=0x123;m.pages[1]=0x987;
 }
 src.Aperture=TRUE;src.Mdl=NULL;src.Address=d.WddmAperture.mc;src.Length=8192;
 dst.Aperture=FALSE;dst.Mdl=&m.mdl;dst.Address=0;dst.FirstPage=0;dst.Length=8192;
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,0,17,FALSE,dma,0,sizeof(dma),&written,&slice)==STATUS_SUCCESS && written==100 &&
       slice.SourceSystem && slice.DestinationSystem && slice.SourcePhysical==slice.DestinationPhysical,
       "aperture/MDL physical alias uses existing VRAM staging transaction");
 pages[0]=0x555000;check(PagingApertureStateMap(&g_VidMm.Aperture,0,1,pages,~4095ull),"publish planned remap");
 check(GfxPagingBuildCopyPageEx(&d,&src,&dst,0,17,FALSE,dma,0,sizeof(dma),&written,&slice)==STATUS_SUCCESS &&
       slice.SourcePhysical==0x555000 && slice.DestinationPhysical==0x123000 && written==83,
       "new planned identity used without reading unexecuted hardware GART");
 check(PagingApertureStateUnmap(&g_VidMm.Aperture,1,1),"remove second page");
 b.Transfer.Source.SegmentId=1;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)(d.VramMcBase+0x20000);
 b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;
 b.MultipassOffset=0;b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
 memset(dma,0xCC,sizeof(dma));
 check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_INVALID_PARAMETER && !moved && !b.MultipassOffset &&
       all_pattern(dma,2048,0xCCCCCCCCu),"whole aperture range checked before publishing a mapped prefix");
 RtlZeroMemory(&g_VidMm.Aperture,sizeof(g_VidMm.Aperture));
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

// Replay actual emitted copy packets against an initial byte snapshot. System
// endpoints come from the emitted PTEs; the direct VRAM endpoint is cycle scratch.
static void case_permutation_packets(unsigned partial)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 static u64 fence[16],logical[65536];
 static unsigned char memory[5][4096],expected[4][4096];
 const u64 physical[4]={0x100123000ull,0x300789000ull,0x200456000ull,0x400ABC000ull};
 const unsigned permutations[5][3]={{1,0,2},{1,2,0},{0,1,2},{1,0,3},{1,0,1}};
 struct {MDL mdl;PFN_NUMBER pages[3];} source={{12288,0},{0}},destination={{12288,0},{0}};
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 BC250_PAGING_ENDPOINT src={0},dst={0};
 unsigned mode,plan,i,j,k,nextPage;__declspec(align(8)) u32 dma[1024],priv[PAGING_PRIVATE_BUFFER_BYTES/4];ULONG written;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=fence;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"permutation temporary window");
 check(PagingApertureInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"permutation aperture");
 check(PagingApertureStateInit(&g_VidMm.Aperture,&d.WddmAperture,logical,65536),"permutation logical state");
 g_VidMm.Ready=g_VidMm.Write=TRUE;
 for(plan=0;plan<5;plan++)for(mode=0;mode<4;mode++) {
  u64 sourcePages[3],destinationPages[3],moved;
  const unsigned partialActions[2][5]={{6,6,0,7,6},{7,8,0,9,9}};
  unsigned start=partial==2?17:0,bytes=partial?8192+17:12288;
  unsigned actions=partial?partialActions[partial-1][plan]:(plan==0 || plan==4)?3:plan==2?0:4;
  if(partial==2 && mode!=3)continue;
  DXGKARG_BUILDPAGINGBUFFER b={0};
  for(i=0;i<3;i++) {
   sourcePages[i]=physical[plan>=3 && i==2?0:i];
   source.pages[i]=sourcePages[i]>>12;
   destinationPages[i]=physical[permutations[plan][i]];
   destination.pages[i]=destinationPages[i]>>12;
  }
  check(PagingApertureStateMap(&g_VidMm.Aperture,0,3,sourcePages,~4095ull) &&
        PagingApertureStateMap(&g_VidMm.Aperture,10,3,destinationPages,~4095ull),"permutation captures source/destination physical identities");
  memset(&src,0,sizeof(src));memset(&dst,0,sizeof(dst));src.Length=dst.Length=bytes;
  if(mode&1){src.Aperture=TRUE;src.Address=d.WddmAperture.mc+start;}else src.Mdl=&source.mdl;
  if(mode&2){dst.Aperture=TRUE;dst.Address=d.WddmAperture.mc+10*4096+start;}else dst.Mdl=&destination.mdl;
  if(actions) {
   memset(dma,0xCC,sizeof(dma));
   /* FreshBytes as the DDI passes it: the queued direct record's own capacity. */
   status=GfxPagingBuildPageGraph(&d,&src,&dst,bytes,dma,128,83*4,
        PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),0,&written,&nextPage);
   check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && all_pattern(dma,1024,0xCCCCCCCCu),
         "whole cycle capacity preflight writes no prefix");
  }
  if(mode&1){b.Transfer.Source.SegmentId=2;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)src.Address;}
  else b.Transfer.Source.pMdl=src.Mdl;
  if(mode&2){b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)dst.Address;}
  else b.Transfer.Destination.pMdl=dst.Mdl;
  b.Transfer.TransferSize=bytes;b.DmaBufferWriteOffset=128;
  if(actions)for(i=0;i<2;i++) {
   b.pDmaBuffer=dma;b.DmaSize=i?sizeof(dma):83*4;
   b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=i?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,83*4):sizeof(priv);
   memset(dma,0xCC,sizeof(dma));memset(priv,0xCC,sizeof(priv));
   status=WddmBuildPhysicalTransfer(&d,&b,&moved);
   check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !moved && !b.MultipassOffset &&
         b.pDmaBuffer==dma && b.pDmaBufferPrivateData==priv && b.DmaBufferWriteOffset==128 &&
         all_pattern(dma,1024,0xCCCCCCCCu),"DDI alias DMA/private shortage publishes no partial cycle or progress");
  }
  for(i=0;i<5;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
  memcpy(expected,memory,sizeof(expected));
  for(i=0;i<bytes;i++) {
   unsigned page=(start+i)/4096,offset=(start+i)%4096;
   expected[permutations[plan][page]][offset]=memory[plan>=3 && page==2?0:page][offset];
  }
  memset(dma,0xCC,sizeof(dma));
  b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  status=WddmBuildPhysicalTransfer(&d,&b,&moved);
  written=(ULONG)(((u32*)b.pDmaBuffer)-dma);
  check(status==STATUS_SUCCESS && written==actions*83 && moved==bytes && b.MultipassOffset==3 &&
        b.DmaBufferWriteOffset==128 && b.DmaSize==sizeof(dma)-written*4 &&
        b.DmaBufferPrivateDataSize==sizeof(priv)-(written?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,written*4):0),
        "DDI complete permutation advances buffers, sizes and terminal token exactly once");
  if(written)check(PagingPrivateVisit(priv,PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,written*4),128,written*4,0,NULL,NULL),
                   "DDI cycle private record covers exact published command range");
  if(status!=STATUS_SUCCESS || written!=actions*83)continue;
  for(k=0;k<actions;k++) {
   u32* packet=dma+k*83;
   u64 sp=((u64)packet[4]|((u64)packet[5]<<32))&0x0000FFFFFFFFF000ull;
   u64 dp=((u64)packet[6]|((u64)packet[7]<<32))&0x0000FFFFFFFFF000ull;
   u64 sm=(u64)packet[36]|((u64)packet[37]<<32),dm=(u64)packet[38]|((u64)packet[39]<<32);
   unsigned si=5,di=5,so=0,doff=0,copyBytes=packet[34]+1;
   if(sm==gfx.PagingCopyStaging.mc)si=4;
   else if(sm>=gfx.PagingWindow.mc && sm-gfx.PagingWindow.mc<4096){so=(unsigned)(sm-gfx.PagingWindow.mc);for(i=0;i<4;i++)if(sp==physical[i])si=i;}
   if(dm==gfx.PagingCopyStaging.mc)di=4;
   else if(dm>=gfx.PagingWindow.mc+4096 && dm-gfx.PagingWindow.mc-4096<4096){doff=(unsigned)(dm-gfx.PagingWindow.mc-4096);for(i=0;i<4;i++)if(dp==physical[i])di=i;}
   check(packet[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && copyBytes<=4096-so && copyBytes<=4096-doff && si<5 && di<5 && si!=di,
         "decode actual SAVE/COPY/RESTORE PTEs and direct scratch address");
   if(si>=5 || di>=5 || si==di || copyBytes>4096-so || copyBytes>4096-doff)break;
   memcpy(memory[di]+doff,memory[si]+so,copyBytes);
  }
  check(k==actions && !memcmp(memory,expected,sizeof(expected)),"emitted cycle preserves initial bytes across MDL/aperture aliases");
  check(all_pattern(dma+written,1024-written,0xCCCCCCCCu),"permutation leaves unused packet storage intact");
  {PVOID afterDma=b.pDmaBuffer,afterPrivate=b.pDmaBufferPrivateData;ULONG left=b.DmaSize,leftPrivate=b.DmaBufferPrivateDataSize;
   check(WddmBuildPhysicalTransfer(&d,&b,&moved)==STATUS_SUCCESS && !moved &&
         b.pDmaBuffer==afterDma && b.pDmaBufferPrivateData==afterPrivate && b.DmaSize==left &&
         b.DmaBufferPrivateDataSize==leftPrivate && b.MultipassOffset==3,
         "completed alias token emits no duplicate cycle and reports no new bytes");}
  if(partial) {
   u32 complete[1024];unsigned copied=0,passes=0;u64 total=0;
   memcpy(complete,dma,sizeof(complete));b.MultipassOffset=0;
   do {
    unsigned words,balance=0;
    b.pDmaBuffer=dma;b.DmaSize=384*4;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
    status=WddmBuildPhysicalTransfer(&d,&b,&moved);
    words=(unsigned)(((u32*)b.pDmaBuffer)-dma);
    check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) &&
          (status==STATUS_SUCCESS || words) && words%83==0 && copied+words<=actions*83 &&
          b.DmaSize==384*4-words*4 && b.DmaBufferWriteOffset==128,
          "partial bands make productive bounded progress across buffers");
    if(words%83 || copied+words>actions*83 || (!words && status!=STATUS_SUCCESS))break;
    for(k=0;k<words;k+=83) {
     u64 from=(u64)dma[k+36]|((u64)dma[k+37]<<32),to=(u64)dma[k+38]|((u64)dma[k+39]<<32);
     check(!memcmp(dma+k+4,complete+copied+k+4,4*sizeof(u32)) &&
           !memcmp(dma+k+33,complete+copied+k+33,7*sizeof(u32)),
           "resumed packet PTEs and byte copies match independently replayed complete plan");
     if(to==gfx.PagingCopyStaging.mc)balance++;
     if(from==gfx.PagingCopyStaging.mc){check(balance==1,"partial-band restore has save in same buffer");balance--;}
    }
    check(balance==0,"partial-band submission retains no scratch value for the next buffer");
    if(words)check(PagingPrivateVisit(priv,PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,words*4),128,words*4,0,NULL,NULL),
                   "partial-band private record covers exact published prefix");
    copied+=words;total+=moved;passes++;
   }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && passes<16);
   check(status==STATUS_SUCCESS && copied==actions*83 && total==bytes && b.MultipassOffset==3,
         "resumed bands reach terminal token with all bytes accounted once");
  }

 }
 check(!flush_lock_depth && !flush_region_depth,"permutation releases engine lifetime ownership");
 RtlZeroMemory(&g_VidMm.Aperture,sizeof(g_VidMm.Aperture));
 memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

// Three disjoint cycles with noncontiguous members and skipped identity pages.
// DMA, private-record and hardware-ring limits independently force resumes.
static void case_permutation_multipass(unsigned longCycle)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 static u64 fence[16],logical[65536];
 static unsigned char memory[9][4096],expected[8][4096];
 const unsigned permutations[2][8]={{0,7,2,5,6,3,4,1},{1,2,3,4,5,6,7,0}};
 const unsigned* permutation=permutations[longCycle];
 const unsigned passes=longCycle?7:3;
 u64 physical[8],destinationPages[8];
 struct {MDL mdl;PFN_NUMBER pages[8];} source={{32768,0},{0}},destination={{32768,0},{0}};
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 unsigned mode,limit,i,j,k,pass;__declspec(align(8)) u32 dma[2048],priv[PAGING_PRIVATE_BUFFER_BYTES/4];
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=fence;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"cycle multipass window");
 check(PagingApertureInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"cycle multipass aperture");
 check(PagingApertureStateInit(&g_VidMm.Aperture,&d.WddmAperture,logical,65536),"cycle multipass logical state");
 g_VidMm.Ready=g_VidMm.Write=TRUE;
 for(i=0;i<8;i++)physical[i]=0x100123000ull+(u64)i*0x100003000ull;
 for(i=0;i<8;i++){source.pages[i]=physical[i]>>12;destinationPages[i]=physical[permutation[i]];destination.pages[i]=destinationPages[i]>>12;}
 check(PagingApertureStateMap(&g_VidMm.Aperture,0,8,physical,~4095ull) &&
       PagingApertureStateMap(&g_VidMm.Aperture,10,8,destinationPages,~4095ull),"cycle multipass physical identities");
 for(mode=0;mode<4;mode++)for(limit=longCycle?2:0;limit<3;limit++) {
  DXGKARG_BUILDPAGINGBUFFER b={0};u64 total=0,moved;NTSTATUS status=STATUS_SUCCESS;
  ring.max_dw=limit==2?512:4096;
  if(mode&1){b.Transfer.Source.SegmentId=2;b.Transfer.Source.SegmentAddress.QuadPart=(LONGLONG)d.WddmAperture.mc;}
  else b.Transfer.Source.pMdl=&source.mdl;
  if(mode&2){b.Transfer.Destination.SegmentId=2;b.Transfer.Destination.SegmentAddress.QuadPart=(LONGLONG)(d.WddmAperture.mc+10*4096);}
  else b.Transfer.Destination.pMdl=&destination.mdl;
  b.Transfer.TransferSize=32768;
  for(i=0;i<9;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
  for(i=0;i<8;i++)memcpy(expected[permutation[i]],memory[i],4096);
  for(pass=0;pass<passes;pass++) {
   ULONG dmaBytes=limit==0?384*4:sizeof(dma);
   ULONG privateBytes=limit==1?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,384*4):sizeof(priv);
   b.pDmaBuffer=dma;b.DmaSize=dmaBytes;b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=privateBytes;
   b.DmaBufferWriteOffset=0;memset(dma,0xCC,sizeof(dma));memset(priv,0xCC,sizeof(priv));
   status=WddmBuildPhysicalTransfer(&d,&b,&moved);
   check(status==(pass+1==passes?STATUS_SUCCESS:STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) &&
         b.MultipassOffset==(pass+1==passes?8:PAGING_PERMUTATION_RESUME|((pass+1)*3)) && moved==(pass+1==passes?32768ull:0) &&
         b.pDmaBuffer==dma+249 && b.DmaSize==dmaBytes-249*4 &&
         b.DmaBufferPrivateDataSize==privateBytes-PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,249*4),
         "each DDI resume publishes exactly one complete cycle and next atomic-group token");
   if(b.pDmaBuffer!=dma+249)break;
   check(PagingPrivateVisit(priv,PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,249*4),0,249*4,0,NULL,NULL),"multipass cycle private record coverage");
   for(k=0;k<3;k++) {
    u32* packet=dma+k*83;
    u64 sp=((u64)packet[4]|((u64)packet[5]<<32))&0x0000FFFFFFFFF000ull;
    u64 dp=((u64)packet[6]|((u64)packet[7]<<32))&0x0000FFFFFFFFF000ull;
    u64 sm=(u64)packet[36]|((u64)packet[37]<<32),dm=(u64)packet[38]|((u64)packet[39]<<32);
    unsigned si=9,di=9;
    if(sm==gfx.PagingCopyStaging.mc)si=8;
    else if(sm==gfx.PagingWindow.mc)for(i=0;i<8;i++)if(sp==physical[i])si=i;
    if(dm==gfx.PagingCopyStaging.mc)di=8;
    else if(dm==gfx.PagingWindow.mc+4096)for(i=0;i<8;i++)if(dp==physical[i])di=i;
    check(packet[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && packet[34]==4095 && si<9 && di<9 && si!=di,
          "multipass actual packets decode bounded page copy");
    if(si>=9 || di>=9 || si==di)break;
    memcpy(memory[di],memory[si],4096);
   }
   total+=moved;
   memset(memory[8],0xED,4096); // An unrelated retired paging job reuses scratch.
  }
  check(pass==passes && status==STATUS_SUCCESS && total==32768 && !memcmp(memory,expected,sizeof(expected)),
        "all multipass alias bytes match initial snapshot despite scratch overwrite between jobs");
 }
 RtlZeroMemory(&g_VidMm.Aperture,sizeof(g_VidMm.Aperture));memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}


/* Actual virtual DDI byte oracle, including a cycle split into independently
 * submitted scratch-complete groups and partial ranges with untouched bytes. */
static void case_virtual_alias_ordering(unsigned walkMode)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];
 static u64 fence[16];
 static unsigned char memory[7][4096],expected[6][4096];
 const u64 physical[6]={0x100123000ull,0x300789000ull,0x200456000ull,
                       0x400abc000ull,0x500def000ull,0x600987000ull};
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
  unsigned scenario,limit,i,j,k;__declspec(align(8)) u32 dma[1024],priv[PAGING_PRIVATE_BUFFER_BYTES/4];
 u64 root=4096,app=0,appLength=0,table=0,tableLength=0;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;prepare_layout_post(&d);
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=fence;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"virtual graph temporary window");
 virtual_graph_map=walkMode==0;use_retained_walk=walkMode!=0;
 if(walkMode) {
  d.FullWddm=d.VramWriteEnabled=1;cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
  prepare_layout_post(&d);
  check(WddmMemoryLayout(&d,&app,&appLength,&table,&tableLength),"virtual graph actual table layout");
  check(VidMmStartLayout(&d,app,appLength,1,table,tableLength,3)==STATUS_SUCCESS,"virtual graph actual table lifetime startup");
  root=(u64)d.VramPhysical.QuadPart+table+4096;
 }

 for(scenario=0;scenario<3;scenario++)for(limit=0;limit<2;limit++) {
  DXGKARG_BUILDPAGINGBUFFER b={0};u64 moved=0,total=0;unsigned passes=0;
  unsigned start=scenario==2?17:0,bytes=scenario==2?8192+17:12288;
  NTSTATUS status;
  ring.max_dw=limit?384:1024;
  for(i=0;i<3;i++){virtual_graph_pages[i]=physical[i];virtual_graph_pages[3+i]=physical[scenario?(i+1)%3:3+i];}
  if(walkMode) {
   DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0},leaves[6];
   memset(cpu_storage,0,sizeof(cpu_storage));
   u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
   pte.Flags=BC250_DXGK_PTE_VALID|(3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
   for(i=1;i<4;i++) {
    u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;pte.PageAddress=i+1;
    check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"virtual graph initializes actual hierarchy directories");
   }
   for(i=0;i<6;i++) {
    leaves[i].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT;
    leaves[i].PageAddress=(walkMode==2?physical[i]:virtual_graph_pages[i])>>12;
   }
   u.PageTableLevel=0;u.PageTableAddress.CpuVirtual=cpu_storage+4*512;u.StartIndex=16;
   u.NumPageTableEntries=6;u.pPageTableEntries=leaves;
   check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"virtual graph initializes actual system leaf PTEs");
   if(walkMode==2) {
    __declspec(align(8)) u32 commands[128],updateDma[128],updatePrivate[PAGING_PRIVATE_BUFFER_BYTES/4];ULONG written=0,next=0;
    BC250_WDDM_PAGING_UNSUPPORTED unsupported;
    DXGKARG_BUILDPAGINGBUFFER update={0};u64 pa;BOOLEAN system;
    for(i=0;i<6;i++)leaves[i].PageAddress=virtual_graph_pages[i]>>12;
    u.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    u.PageTableAddress.GpuPhysical.SegmentId=3;u.PageTableAddress.GpuPhysical.SegmentOffset=4*4096;
    check(GfxPagingBuildUpdate(&d,&u,commands,0,sizeof(commands),0,&written,&next,&unsupported)==STATUS_SUCCESS && next==6,
          "virtual graph builds queued system PTE remap");
    for(i=0;i<6;i++)check(VidMmTranslatePaging(&d,root,(16ull+i)*4096,&pa,&system) && system && pa==physical[i],
                         "unpublished PTE remap leaves logical graph source unchanged");
    memcpy(updatePrivate+PAGING_PRIVATE_HEADER_BYTES/4,commands,written*4);
    update.UpdatePageTable=u;update.pDmaBuffer=updateDma;update.DmaSize=sizeof(updateDma);
    update.pDmaBufferPrivateData=updatePrivate;update.DmaBufferPrivateDataSize=sizeof(updatePrivate);
    check(WddmPublishPagingRecord(&d,&update,written,TRUE,0,next)==STATUS_SUCCESS,
          "virtual graph observes only accepted PTE remap publication");
    for(i=0;i<6;i++)check(VidMmTranslateRetained(&d,root,(16ull+i)*4096,&pa,&system) && system && pa==physical[i],
                         "live table still names pre-update pages until GPU execution");
   }
  }
  for(i=0;i<7;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
  memcpy(expected,memory,sizeof(expected));
  for(i=0;i<bytes;i++) {
   unsigned page=(start+i)/4096,offset=(start+i)%4096;
   expected[scenario?(page+1)%3:3+page][offset]=memory[page][offset];
  }
  for(i=0;i<6;i++) {
   ULONGLONG pa=0;BOOLEAN system=FALSE;
   check(VidMmTranslatePaging(&d,root,(16ull+i)*4096+123,&pa,&system) && system &&
         pa==virtual_graph_pages[i]+123,"virtual graph translation positive control preserves page and offset");
  }
  b.TransferVirtual.SourceVirtualAddress=16*4096+start;b.TransferVirtual.DestinationVirtualAddress=19*4096+start;
  b.TransferVirtual.TransferSizeInBytes=bytes;
  do {
   unsigned words,balance=0,old=b.MultipassOffset;
   b.pDmaBuffer=dma;b.DmaSize=sizeof(dma);b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
   memset(dma,0xCC,sizeof(dma));memset(memory[6],0xCD,sizeof(memory[6]));
   status=WddmBuildVirtualTransfer(&d,root,&b,&moved);words=(unsigned)((u32*)b.pDmaBuffer-dma);
   check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && words && words%83==0 &&
         words<=1024 && b.MultipassOffset!=old && b.DmaSize==sizeof(dma)-words*4,
         "virtual graph emits productive bounded prefix with exact DMA accounting");
   if((status!=STATUS_SUCCESS && status!=STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) || !words || words%83 || words>1024)break;
   check(PagingPrivateVisit(priv,(unsigned)(sizeof(priv)-b.DmaBufferPrivateDataSize),0,words*4,0,NULL,NULL),
         "virtual graph records cover published packets");
   for(k=0;k<words;k+=83) {
    u32* packet=dma+k;
    u64 sp=((u64)packet[4]|((u64)packet[5]<<32))&0x0000FFFFFFFFF000ull;
    u64 dp=((u64)packet[6]|((u64)packet[7]<<32))&0x0000FFFFFFFFF000ull;
    u64 sm=(u64)packet[36]|((u64)packet[37]<<32),dm=(u64)packet[38]|((u64)packet[39]<<32);
    unsigned si=7,di=7,so=0,off=0,n=packet[34]+1;
    if(sm==gfx.PagingCopyStaging.mc){si=6;check(balance==1,"virtual restore follows save in this buffer");balance--;}
    else if(sm>=gfx.PagingWindow.mc && sm-gfx.PagingWindow.mc<4096){so=(unsigned)(sm-gfx.PagingWindow.mc);for(i=0;i<6;i++)if(sp==physical[i])si=i;}
    if(dm==gfx.PagingCopyStaging.mc){di=6;balance++;}
    else if(dm>=gfx.PagingWindow.mc+4096 && dm-gfx.PagingWindow.mc-4096<4096){off=(unsigned)(dm-gfx.PagingWindow.mc-4096);for(i=0;i<6;i++)if(dp==physical[i])di=i;}
    check(packet[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && n<=4096-so && n<=4096-off && si<7 && di<7 && si!=di,
          "virtual graph decodes physical copies and bounded scratch transactions");
    if(si>=7 || di>=7 || si==di || n>4096-so || n>4096-off)break;
    memcpy(memory[di]+off,memory[si]+so,n);
   }
   check(k==words && balance==0,"virtual graph scratch is complete before another job may overwrite it");
   check(all_pattern(dma+words,1024-words,0xCCCCCCCCu),"virtual graph preserves unused DMA storage");
   total+=moved;passes++;
  }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && passes<16);
  check(status==STATUS_SUCCESS && total==bytes && b.MultipassOffset==3 && (!limit || !scenario || passes>1),
        "virtual graph finishes once across bounded submissions");
  check(!memcmp(memory,expected,sizeof(expected)),scenario?
        "virtual cross-page cycle preserves initial source bytes":
        "virtual disjoint positive control preserves initial source bytes");
  {PVOID after=b.pDmaBuffer;ULONG remaining=b.DmaSize;
   check(WddmBuildVirtualTransfer(&d,root,&b,&moved)==STATUS_SUCCESS && !moved && b.pDmaBuffer==after && b.DmaSize==remaining,
         "virtual completed token does not emit duplicate work");}
 }
 if(walkMode){VidMmStop(&d);check(!cpu_map_live && !shadow_pool_live,"virtual graph table lifetime fully released");}
 use_retained_walk=0;virtual_graph_map=0;memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
 check(!flush_lock_depth && !flush_region_depth,"virtual graph releases engine lifetime ownership");
}


static void case_graph_shadow_publication(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update={0};DXGK_PTE entries[512];
 DXGKARG_BUILDPAGINGBUFFER build={0};BC250_PAGING_ENDPOINT src={0},dst={0};
 PAGING_GRAPH_BATCH graph={0};PAGING_PAGE_MOVE moves[9];
 unsigned source[3]={0,1,2},destination[3]={1,2,0},readers[3],writer[3],queue[3],forward[3],n=0;
 unsigned char system[3]={0,0,0};u64 pages[3],base=0x200000000ull;
 static u64 memory[4][512],initial[3][512];
 __declspec(align(8)) u32 commands[128],dma[128],priv[PAGING_PRIVATE_BUFFER_BYTES/4];unsigned i,j,k,used=0;ULONG written;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=d.VramEnabled=d.VramWriteEnabled=1;d.VramPhysical.QuadPart=(LONGLONG)base;
 d.VramMcBase=0x100000000ull;d.VramLength=8ull<<30;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
 check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS,"graph publication reserves actual VidMm state");
 for(i=0;i<3;i++) {
  pages[i]=base+(4ull+i)*4096;
  for(j=0;j<512;j++){entries[j].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT;entries[j].PageAddress=0x100+i*512+j;}
  update.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;update.PageTableLevel=0;
  update.PageTableAddress.CpuVirtual=cpu_storage+(4+i)*512;update.NumPageTableEntries=512;update.pPageTableEntries=entries;
  check(VidMmUpdatePageTable(&d,&update)==STATUS_SUCCESS,"graph publication initializes source table bytes");
  memcpy(initial[i],cpu_storage+(4+i)*512,4096);memcpy(memory[i],initial[i],4096);
 }
 check(PagingPageGraphPlan(source,destination,3,3,readers,writer,queue,forward,moves,9,9,&n) && n==4,
       "graph publication obtains actual cyclic physical plan");
 src.Length=dst.Length=4096;
 for(i=0;i<n;i++) {
  src.Address=moves[i].source==PAGING_PERMUTATION_SCRATCH?gfx.PagingCopyStaging.mc:pages[moves[i].source]-base+d.VramMcBase;
  dst.Address=moves[i].destination==PAGING_PERMUTATION_SCRATCH?gfx.PagingCopyStaging.mc:pages[moves[i].destination]-base+d.VramMcBase;
  status=GfxPagingBuildCopyPageEx(&d,&src,&dst,0,4096,FALSE,commands+used,64+used*4,sizeof(commands)-used*4,&written,
                               &(BC250_PAGING_COPY_SLICE){0});
  check(status==STATUS_SUCCESS && written==7,"graph publication builds actual direct-copy packet per action");
  if(status!=STATUS_SUCCESS || written!=7)break;
  used+=written;
 }
 graph.Pages=pages;graph.SystemPages=system;graph.Identities=3;graph.Moves=moves;graph.Count=n;graph.Bytes=4096;
 memcpy(priv+PAGING_PRIVATE_HEADER_BYTES/4,commands,used*4);memset(dma,0xCC,sizeof(dma));
 build.pDmaBuffer=dma;build.pDmaBufferPrivateData=priv;build.DmaBufferWriteOffset=64;
 for(i=0;i<2;i++) {
  build.DmaSize=i?sizeof(dma):used*4-1;
  build.DmaBufferPrivateDataSize=i?PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,used*4)-1:sizeof(priv);
  check(WddmPublishPagingRecordCore(&d,&build,used,FALSE,0,0,0,0,0,0,0,0,NULL,&graph)==STATUS_INVALID_PARAMETER &&
        build.pDmaBuffer==dma && build.pDmaBufferPrivateData==priv && all_pattern(dma,128,0xCCCCCCCCu),
        "graph publication rejects short capacity before publishing commands");
  for(j=0;j<3;j++)for(k=0;k<512;k++){u64 v=0;check(PagingPtShadowRead(&d.VidMm->Shadow,pages[j],k,&v)==PAGING_PT_OK && v==initial[j][k],
        "capacity refusal leaves complete logical table snapshot unchanged");}
 }
 build.DmaSize=sizeof(dma);build.DmaBufferPrivateDataSize=sizeof(priv);
 check(WddmPublishPagingRecordCore(&d,&build,used,FALSE,0,0,0,0,0,0,0,0,NULL,&graph)==STATUS_SUCCESS &&
       build.pDmaBuffer==dma+used && build.DmaSize==sizeof(dma)-used*4 && !memcmp(dma,commands,used*4),
       "graph publication commits metadata and publishes identical accepted packet bytes");
 check(PagingPrivateVisit(priv,PagingPrivateQueuedSize(PAGING_PRIVATE_QUEUED_DIRECT,used*4),64,used*4,0,NULL,NULL),
       "graph publication private range matches command bytes");
 for(i=0;i<n;i++) {
  u32* cmd=dma+i*7;u64 from=(u64)cmd[3]|((u64)cmd[4]<<32),to=(u64)cmd[5]|((u64)cmd[6]<<32);
  unsigned si=4,di=4;
  if(from==gfx.PagingCopyStaging.mc)si=3;if(to==gfx.PagingCopyStaging.mc)di=3;
  for(j=0;j<3;j++){if(from==pages[j]-base+d.VramMcBase)si=j;if(to==pages[j]-base+d.VramMcBase)di=j;}
  check(cmd[0]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && cmd[1]+1==4096 && si<4 && di<4 && si!=di,
        "graph publication replay decodes actual packet physical endpoints");
  if(si>=4 || di>=4 || si==di)break;
  memcpy(memory[di],memory[si],4096);
 }
 for(i=0;i<3;i++)for(j=0;j<512;j++) {
  u64 v=0;
  check(PagingPtShadowRead(&d.VidMm->Shadow,pages[i],j,&v)==PAGING_PT_OK && v==initial[(i+2)%3][j] && v==memory[i][j],
        "published logical table cycle matches independently replayed GPU bytes");
  check(cpu_storage[(4+i)*512+j]==initial[i][j],"logical publication does not write live table backing");
 }
 VidMmStop(&d);check(!cpu_map_live && !shadow_pool_live && !cpu_lock_depth,"graph publication lifetime and lock fully released");
}


static void case_retained_graph_capture(unsigned owned)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];static u64 fence[16];
 static unsigned char memory[4][4096],expected[3][4096];
 BC250_DEVICE d={0};BC250_WDDM w={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 unsigned kind,partial,i,j,k,offset=owned==2?0:64;u64 root=4096,physical[3];__declspec(align(8)) u32 commands[1024],privateData[PAGING_PRIVATE_BUFFER_BYTES/4];ULONG written;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.Wddm=&w;d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=384;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=fence;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"captured graph window");
 if(owned) {
  d.FullWddm=d.VramWriteEnabled=1;cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
  check(VidMmStartLayout(&d,0,sizeof(cpu_storage),1,0,sizeof(cpu_storage),1)==STATUS_SUCCESS,"owned graph VidMm startup");
 }
 if(owned==2){root=(u64)d.VramPhysical.QuadPart+4096;ring.max_dw=64;}
 for(kind=owned==2?2:0;kind<3;kind++)for(partial=0;partial<2;partial++) {
  LONGLONG reservedBefore=w.CaptureReservedTotal,heapBefore=w.CaptureHeapTotal;
  PAGING_CAPTURE_OWNER owner={0};PAGING_GRAPH_CAPTURE* c=NULL;PAGING_GRAPH_BATCH batch;
  DXGKARG_BUILDPAGINGBUFFER build={0};ULONGLONG moved=0;
  unsigned band=0,action=0,nextBand=0,nextAction=0,passes=0,planCalls=0,bandCount=0;
  unsigned start=partial?17:0,bytes=partial?8192+17:12288;int result;
  physical[0]=kind==2?0x200010000ull:0x100123000ull;physical[1]=0x200020000ull;physical[2]=0x200030000ull;
  virtual_graph_map=1;virtual_graph_local_mask=kind==2?63:kind==1?30:0;
  for(i=0;i<3;i++){virtual_graph_pages[i]=physical[i];virtual_graph_pages[3+i]=physical[(i+1)%3];}
  if(owned==2) {
   DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE entries[512];
   virtual_graph_map=0;use_retained_walk=1;
   u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.pPageTableEntries=entries;
   for(i=1;i<4;i++) {
    entries[0].Flags=BC250_DXGK_PTE_VALID|(1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);entries[0].PageAddress=i+1;
    u.NumPageTableEntries=1;u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;
    check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"owned self-table hierarchy initialization");
   }
   for(i=0;i<3;i++) {
    physical[i]=(u64)d.VramPhysical.QuadPart+(4ull+i)*4096;
    for(j=0;j<512;j++) {
     entries[j].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT;
     entries[j].PageAddress=32+i*512+j;
    }
    if(!i)for(j=0;j<6;j++){entries[16+j].PageAddress=4+(j<3?j:(j-2)%3);entries[16+j].Flags=BC250_DXGK_PTE_VALID|(1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);}
    u.NumPageTableEntries=512;u.PageTableLevel=0;u.StartIndex=0;u.PageTableAddress.CpuVirtual=cpu_storage+(4+i)*512;
    check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"owned self-table leaf initialization");
   }
   for(i=0;i<6;i++) {
    u64 pa=0;BOOLEAN sys=TRUE;
    check(VidMmTranslatePaging(&d,root,(16ull+i)*4096,&pa,&sys) && !sys && pa==physical[i<3?i:(i-2)%3],
          "owned self-table real walk positive control");
   }
  }
  if(owned) {
   build.TransferVirtual.SourceVirtualAddress=16*4096+start;
   build.TransferVirtual.DestinationVirtualAddress=19*4096+start;
   build.TransferVirtual.TransferSizeInBytes=bytes;
   build.TransferVirtual.hAllocation=&d;build.TransferVirtual.AllocationOffsetInBytes=17;
   build.pDmaBuffer=commands;build.pDmaBufferPrivateData=privateData;
   build.DmaBufferPrivateDataSize=sizeof(privateData);build.DmaBufferWriteOffset=offset;
   if(owned==3) {
    check(WddmReserveCaptures(&owner)==STATUS_SUCCESS && owner.StorageBytes==GfxPagingCaptureStorageSize(0,0,1ull<<30),
          "system context reserves full paging window before transfer");
    shadow_pool_fail=1;
    {
     unsigned empty;int calls=shadow_pool_calls;
     memset(commands,0xCC,sizeof(commands));memset(privateData,0xCD,sizeof(privateData));
     for(empty=0;empty<4;empty++) {
      build.DmaSize=empty?sizeof(commands):0;
      build.DmaBufferPrivateDataSize=empty==1?0:empty==2?PAGING_PRIVATE_HEADER_BYTES:sizeof(privateData);
      build.pDmaBufferPrivateData=empty==3?NULL:privateData;
      check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
            !moved && !build.MultipassOffset && !owner.Head && !owner.ActivePlans && !owner.ReservedBytes &&
            !owner.LastId && !owner.HeapCaptures && !owner.ReservedCaptures && shadow_pool_calls==calls,
            "zero DMA/private capacity cannot acquire capture ownership or call pool allocator");
      check(build.pDmaBuffer==commands && build.DmaBufferWriteOffset==offset &&
            build.DmaSize==(empty?sizeof(commands):0) &&
            build.DmaBufferPrivateDataSize==(empty==1?0:empty==2?PAGING_PRIVATE_HEADER_BYTES:sizeof(privateData)) &&
            build.pDmaBufferPrivateData==(empty==3?NULL:privateData) &&
            all_pattern(commands,1024,0xCCCCCCCCu) &&
            all_pattern(privateData,PAGING_PRIVATE_BUFFER_BYTES/4,0xCDCDCDCDu),
            "zero-capacity refusal preserves all progress, pointers, extents and output bytes");
     }
     build.pDmaBufferPrivateData=privateData;build.DmaBufferPrivateDataSize=sizeof(privateData);
    }
   }
   build.DmaSize=1; // Positive room, but too little for a packet: exercise retained plan/resume.
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
         !moved && owner.Head && !owner.Head->Band && !owner.Head->Action,
         "owned insufficient nonempty buffer retains capture without advancing");
   c=(PAGING_GRAPH_CAPTURE*)PagingCaptureFind(&owner,build.MultipassOffset);
  } else
  check(GfxPagingCaptureVirtualGraph(&d,root,16*4096+start,19*4096+start,bytes,PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),&c)==STATUS_SUCCESS && c,
        "capture accepts system, mixed or local virtual cycle");
  if(!c)continue;
  if(!owned) {
   PAGING_GRAPH_CAPTURE* again=NULL;int live=shadow_pool_live;
   SIZE_T needed=GfxPagingCaptureStorageSize(16*4096+start,19*4096+start,bytes);
   check(needed==shadow_pool_last_bytes,"in-place size matches allocated capture");
   check(GfxPagingCaptureStorageSize(0,0,0)==0 &&
         GfxPagingCaptureStorageSize(~0ull,0,1)==0,"capture size rejects empty/overflowing ranges");
   check(GfxPagingCaptureStorageSize(0,0,1ull<<30)==sizeof(*c)+(SIZE_T)262144*84,
         "documented system paging VA bound has exact storage budget");
   check(GfxPagingCaptureVirtualGraphInPlace(&d,root,16*4096+start,19*4096+start,bytes,PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),c,needed-1,&again)==STATUS_INVALID_PARAMETER &&
         !again && c->Owner.Root==root,"short reservation preserves existing storage");
   memset(c,0xA5,needed);shadow_pool_fail=1;
   check(GfxPagingCaptureVirtualGraphInPlace(&d,root,16*4096+start,19*4096+start,bytes,PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),c,needed,&again)==STATUS_SUCCESS &&
         again==c && shadow_pool_live==live && !c->Owner.Token && !c->Owner.Next,
         "poisoned reservation rebuilds without allocating or freeing");
   shadow_pool_fail=0;c->Owner.PoolTag=BC250_GFX_TAG;
  }
  if(owned==3)check((void*)c==owner.Storage && !PagingCaptureStorage(&owner,owner.StorageBytes),
                    "actual DDI retains reservation while allocation is unavailable");
  else check(shadow_pool_last_bytes==sizeof(*c)+(SIZE_T)c->PageCount*84,"capture allocation reuses dead normalization workspace");
  check(c->PageCount==3 && c->Identities==3 && c->Owner.Root==root && c->Owner.Bytes==bytes,
        "capture retains complete operation identity");
  for(i=0;i<3;i++)check(c->Pages[c->SourceIndex[i]]==physical[i] && c->Pages[c->DestinationIndex[i]]==physical[(i+1)%3] &&
       c->SystemPages[c->SourceIndex[i]]==(kind==0 || (kind==1 && i==0)),"capture preserves physical addresses and access domain");
  check((owned || PagingCaptureAttach(&owner,&c->Owner)) && PagingCaptureFind(&owner,c->Owner.Token)==&c->Owner,"context owns captured immutable arrays");
  if(owned) {
   build.DmaSize=sizeof(commands);d.VidMm->Write=0;
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)!=STATUS_SUCCESS &&
         !moved && !c->Owner.Band && !c->Owner.Action && build.pDmaBuffer==commands &&
         build.DmaSize==sizeof(commands) && build.pDmaBufferPrivateData==privateData && build.DmaBufferWriteOffset==offset,
         "refused logical publication preserves owner cursor and DMA progress");
   d.VidMm->Write=1;
  }
  // Every attempted VA lookup now fails. Batches must use captured identities.
  virtual_graph_map=0;translationOk=0;
  for(i=0;i<6;i++)virtual_graph_pages[i]=0xABC000+(u64)i*4096;
  for(i=0;i<4;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
  if(owned==2)for(i=0;i<3;i++)memcpy(memory[i],cpu_storage+(4+i)*512,4096);
  memcpy(expected,memory,sizeof(expected));
  for(i=0;i<bytes;i++)expected[((start+i)/4096+1)%3][(start+i)%4096]=memory[(start+i)/4096][(start+i)%4096];
  check(GfxPagingPlanCapturedGraph(c,0,0,0,&batch,&nextBand,&nextAction)==PagingPermutationNeedCycle &&
        !batch.Count && !nextBand && !nextAction && !c->Owner.Band && !c->Owner.Action,
        "capacity refusal leaves captured progress unchanged");
  memset(commands,0xCC,sizeof(commands));
  check(GfxPagingEmitCapturedGraph(&d,c,0,0,commands,64,0,PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),&written,&batch,&nextBand,&nextAction)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
        !written && !batch.Count && !nextBand && !nextAction && all_pattern(commands,1024,0xCCCCCCCCu),
        "captured emitter refuses empty capacity without bytes or progress");
  planCalls=captured_graph_plan_calls;bandCount=c->BandCount;
  do {
   unsigned balance=0,word=0;
   memset(memory[3],0xCD,sizeof(memory[3]));memset(commands,0xCC,sizeof(commands));
   if(owned) {
    build.pDmaBuffer=commands;build.DmaSize=owned==2?48*4:sizeof(commands);
    build.pDmaBufferPrivateData=privateData;build.DmaBufferPrivateDataSize=sizeof(privateData);
    status=WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved);
    written=((owned==2?48*4:sizeof(commands))-build.DmaSize)/4;
    result=status==STATUS_SUCCESS?PagingPermutationDone:PagingPermutationMore;
    check(PagingPrivateVisit(privateData,(unsigned)(sizeof(privateData)-build.DmaBufferPrivateDataSize),offset,written*4,0,NULL,NULL),
          "owned multi-record publication covers exact DMA bytes");
    check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && written &&
          build.DmaBufferWriteOffset==offset && moved==(status==STATUS_SUCCESS?bytes:0),
          "owned callback publishes bytes with exact completion accounting");
    check((status==STATUS_SUCCESS && !owner.Head && build.MultipassOffset==PAGING_CAPTURE_COMPLETE) ||
          (status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && PagingCaptureFind(&owner,build.MultipassOffset)),
          "owned callback keeps opaque token until final release");
    if(!written || written>1024)break;
   } else {
   status=GfxPagingEmitCapturedGraph(&d,c,band,action,commands,64,sizeof(commands),PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,0),&written,&batch,&nextBand,&nextAction);
   result=nextBand==c->BandCount?PagingPermutationDone:PagingPermutationMore;
   check(status==STATUS_SUCCESS && batch.Count && written && written<=1024 &&
         (nextBand!=band || nextAction!=action) && !c->Owner.Band && !c->Owner.Action,
         "captured packets use changed-VA-independent addresses and propose progress without committing it");
   if(status!=STATUS_SUCCESS || !batch.Count || !written || written>1024)break;
   }
   for(k=0;owned?word<written:k<batch.Count;k++) {
    u32* packet=commands+word;unsigned mapped,words,n,from=4,to=4,fromOffset=0,toOffset=0;
    u64 sm,dm,sp=0,dp=0;unsigned sourceSystem,destinationSystem;
    if(word>=written)break;
    mapped=packet[0]!=SDMA_PKT_HEADER_OP(SDMA_OP_COPY);words=mapped?83:7;
    check(words<=written-word,"captured packet fits emitted range");if(words>written-word)break;
    if(mapped) {
     sp=((u64)packet[4]|((u64)packet[5]<<32))&0x0000FFFFFFFFF000ull;
     dp=((u64)packet[6]|((u64)packet[7]<<32))&0x0000FFFFFFFFF000ull;
     sm=(u64)packet[36]|((u64)packet[37]<<32);dm=(u64)packet[38]|((u64)packet[39]<<32);n=packet[34]+1;
     check(packet[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY),"captured mapped packet includes actual copy");
    } else {sm=(u64)packet[3]|((u64)packet[4]<<32);dm=(u64)packet[5]|((u64)packet[6]<<32);n=packet[1]+1;}
    sourceSystem=sm>=gfx.PagingWindow.mc && sm-gfx.PagingWindow.mc<4096;
    destinationSystem=dm>=gfx.PagingWindow.mc+4096 && dm-gfx.PagingWindow.mc-4096<4096;
    if(sm==gfx.PagingCopyStaging.mc){from=3;check(balance==1,"captured restore has current-batch save");balance--;}
    else {
     u64 pa=sourceSystem?sp+sm-gfx.PagingWindow.mc:sm-d.VramMcBase+(u64)d.VramPhysical.QuadPart;
     fromOffset=(unsigned)(pa&4095);for(i=0;i<3;i++)if((pa&~4095ull)==physical[i])from=i;
    }
    if(dm==gfx.PagingCopyStaging.mc){to=3;balance++;}
    else {
     u64 pa=destinationSystem?dp+dm-gfx.PagingWindow.mc-4096:dm-d.VramMcBase+(u64)d.VramPhysical.QuadPart;
     toOffset=(unsigned)(pa&4095);for(i=0;i<3;i++)if((pa&~4095ull)==physical[i])to=i;
    }
    check(from<4 && to<4 && from!=to && (owned || n==batch.Bytes) && n<=4096-fromOffset && n<=4096-toOffset,
          "captured actual COPY addresses identify bounded original physical bytes");
    if(from>=4 || to>=4 || from==to || n>4096-fromOffset || n>4096-toOffset)break;
    if(!owned)check((batch.Moves[k].source==PAGING_PERMUTATION_SCRATCH || sourceSystem==batch.SystemPages[batch.Moves[k].source]) &&
          (batch.Moves[k].destination==PAGING_PERMUTATION_SCRATCH || destinationSystem==batch.SystemPages[batch.Moves[k].destination]),
          "captured packet access domains match associated metadata descriptor");
    memcpy(memory[to]+toOffset,memory[from]+fromOffset,n);word+=words;
   }
   check((owned || k==batch.Count) && word==written && balance==0,"captured batch accounts for all packet bytes and completes scratch ownership");
   check(all_pattern(commands+written,1024-written,0xCCCCCCCCu),"captured emitter preserves unused DMA storage");
   if(owned==2) {
    for(i=0;i<3;i++)for(j=0;j<512;j++) {
     u64 value=0,expectedValue;memcpy(&expectedValue,memory[i]+j*8,8);
     check(PagingPtShadowRead(&d.VidMm->Shadow,physical[i],j,&value)==PAGING_PT_OK && value==expectedValue,
           "owned self-table logical entries match independent packet replay per callback");
    }
    if(!partial && !passes) {
     u64 pa=0;BOOLEAN sys=TRUE;
     check(!VidMmTranslatePaging(&d,root,16*4096,&pa,&sys) || pa!=physical[0] || sys,
           "owned transfer actually changes its own source translation before resume");
     check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && owner.Head,
           "owned self-table transfer requires resume after translation changed");
    }
   }
   band=nextBand;action=nextAction;passes++;
  }while(result==PagingPermutationMore && passes<16);
  check(captured_graph_plan_calls-planCalls<=bandCount-1,"resumes plan at most once per new byte band, never per DMA buffer");
  check(result==PagingPermutationDone && !memcmp(memory,expected,sizeof(expected)),"captured cycle preserves initial bytes after mapping changes");
  if(owned) {
   void* before=build.pDmaBuffer;
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)==STATUS_SUCCESS &&
         !moved && build.pDmaBuffer==before && !owner.Head,"owned terminal repeat is a no-op");
  } else {
   check(PagingCaptureDetach(&owner,c->Owner.Token)==&c->Owner && !owner.Head,"completed capture relinquishes owner before release");
   ExFreePoolWithTag(c,c->Owner.PoolTag);
  }
  translationOk=1;
  if(owned==3) {
   unsigned token=owner.LastId;int live=shadow_pool_live;
   check(PagingCaptureStorage(&owner,owner.StorageBytes)==owner.Storage,"completion returns reservation to context");
   virtual_graph_map=1;
   for(i=0;i<3;i++){virtual_graph_pages[i]=physical[i];virtual_graph_pages[3+i]=physical[(i+1)%3];}
   build.MultipassOffset=0;build.DmaSize=1;build.pDmaBuffer=commands;
   build.pDmaBufferPrivateData=privateData;build.DmaBufferPrivateDataSize=sizeof(privateData);
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
         owner.Head==(PAGING_CAPTURE*)owner.Storage && owner.LastId==token+1 && shadow_pool_live==live,
         "next operation reuses reservation without allocation and with fresh token");
   check(owner.ReservedCaptures==2 && !owner.HeapCaptures,"reserved witness counts operations rather than callbacks");
   check(owner.ActivePlans==1 && owner.PeakPlans==1 &&
         owner.ReservedBytes==owner.Head->ReservationBytes && owner.PeakReservedBytes==owner.ReservedBytes,
         "sequential reuse retains one-plan occupancy peak");
   shadow_pool_fail=1;token=build.MultipassOffset;build.MultipassOffset=0;
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&build,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER &&
         (void*)owner.Head!=owner.Storage && PagingCaptureFind(&owner,token)==owner.Storage &&
         shadow_pool_live==live && owner.Head->ReservationBytes && !PagingCaptureStorage(&owner,owner.StorageBytes),
         "interleaved operation uses a distinct arena span with pool allocation disabled");
   check(owner.ReservedCaptures==3 && !owner.HeapCaptures,"arena witness counts both pending plans without heap fallback");
   check(w.CaptureReservedTotal==reservedBefore+3 && w.CaptureHeapTotal==heapBefore,
         "adapter totals count plans once across multipass and terminal repeats");
   check(owner.ActivePlans==2 && owner.PeakPlans==2 &&
         owner.ReservedBytes==owner.Head->ReservationBytes+owner.Head->Next->ReservationBytes &&
         owner.PeakReservedBytes==owner.ReservedBytes && w.CaptureContextPeakPlans==2 &&
         w.CaptureContextPeakReservedBytes==(LONGLONG)owner.PeakReservedBytes,
         "interleaved construction records two-plan pressure and adapter maxima");
   WddmReleaseCaptureOwner(&owner);
   check(!owner.ActivePlans && !owner.ReservedBytes && owner.PeakPlans==2 &&
         w.CaptureContextPeakPlans==2 && w.CaptureContextPeakReservedBytes==(LONGLONG)owner.PeakReservedBytes,
         "drain clears occupancy while preserving pressure evidence");
   check(!owner.Head && !owner.Storage && !owner.StorageBytes && shadow_pool_live==live-1,
         "context teardown releases active reserved capture exactly once");
   WddmReleaseCaptureOwner(&owner);
   check(shadow_pool_live==live-1,"second drain is harmless");
   check(w.CaptureReservedTotal==reservedBefore+3 && w.CaptureHeapTotal==heapBefore,
         "adapter capture totals survive owner destruction and repeated drain");
   shadow_pool_fail=0;
  }
 }
 use_retained_walk=0;virtual_graph_map=0;virtual_graph_local_mask=0;memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
 if(owned)VidMmStop(&d);
 check(!shadow_pool_live && !flush_lock_depth && !flush_region_depth,"captured graph storage and engine readers released");
}

static void case_unequal_virtual_alias_mode(unsigned overlap,unsigned captured,unsigned kind,unsigned reverse)
{
 static const struct amdgpu_vmhub_funcs funcs={NULL,test_invalidate_req};
 struct amdgpu_vmhub* hub=&g_adev.vmhub[AMDGPU_GFXHUB(0)];static u64 fence[16];
 static unsigned char memory[7][4096],expected[6][4096],backing[6][4096];
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 unsigned i,j,k,word=0,balance=0,soStart=reverse?1:0,doStart=reverse?0:1;
 unsigned dmaBytes=kind>=2?(overlap==1?48:16)*4:4096;
 unsigned tableCount=kind==4?3:6,tableFirst=kind==4?4:1;
 unsigned destinationIds[3],sourceIds[3]={0,1,2};u64 root=4096,physical[6];__declspec(align(8)) u32 commands[1024],privateData[PAGING_PRIVATE_BUFFER_BYTES/4];ULONG written;NTSTATUS status;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.Gfx=&gfx;d.VramEnabled=1;d.VramMcBase=0x100000000ull;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramLength=8ull<<30;prepare_layout_post(&d);
 gfx.PagingReady=gfx.PagingWindowReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 gfx.PagingCopyStaging.mc=d.VramMcBase+0x80000;gfx.PagingCopyStaging.size=4096;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=captured==2?256:1024;
 hub->vmhub_funcs=&funcs;hub->vm_inv_eng0_req=TEST_REQ_ID;hub->vm_inv_eng0_ack=TEST_ACK_ID;
 g_adev.sdma.fence_mem.cpu=fence;g_adev.sdma.fence_mem.mc=0x300400000ull;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&gfx.PagingWindow),"captured graph window");

 DXGKARG_BUILDPAGINGBUFFER b={0};PAGING_CAPTURE_OWNER owner={0};u64 moved=0,total=0;unsigned pass=0;
 physical[0]=0x100123000ull;physical[1]=0x200020000ull;physical[2]=0x200030000ull;physical[3]=0x400000000ull;physical[4]=0x400001000ull;physical[5]=0x400002000ull;
 for(i=0;i<6;i++)if(kind)physical[i]=(u64)d.VramPhysical.QuadPart+(16ull+i*3)*4096;
 if(kind>=3) {
  u64 app=0,appLength=0,table=0,tableLength=0;
  DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update={0};DXGK_PTE entries[512];
  d.FullWddm=d.VramWriteEnabled=1;cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
  prepare_layout_post(&d);
  check(WddmMemoryLayout(&d,&app,&appLength,&table,&tableLength) &&
        VidMmStartLayout(&d,app,appLength,1,table,tableLength,3)==STATUS_SUCCESS,"linear table fixture uses actual production segment layout");
  for(i=0;i<tableCount;i++) {
   physical[i]=(u64)d.VramPhysical.QuadPart+table+((u64)tableFirst+i)*4096;
   for(j=0;j<512;j++){entries[j].Flags=BC250_DXGK_PTE_VALID|BC250_DXGK_PTE_CACHECOHERENT;entries[j].PageAddress=0x100+i*512+j;}
   update.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;update.PageTableLevel=0;
   update.PageTableAddress.CpuVirtual=cpu_storage+(tableFirst+i)*512;update.NumPageTableEntries=512;update.pPageTableEntries=entries;
   check(VidMmUpdatePageTable(&d,&update)==STATUS_SUCCESS,"linear table fixture initializes actual known PTE bytes");
  }
  if(kind==4) {
   root=(u64)d.VramPhysical.QuadPart+table+4096;
   update.NumPageTableEntries=1;
   entries[0].Flags=BC250_DXGK_PTE_VALID|(3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
   for(i=1;i<4;i++) {
    update.PageTableAddress.CpuVirtual=cpu_storage+i*512;update.PageTableLevel=4-i;entries[0].PageAddress=i+1;
    check(VidMmUpdatePageTable(&d,&update)==STATUS_SUCCESS,"linear self-table initializes actual hierarchy");
   }
   for(i=0;i<6;i++){entries[i].Flags=BC250_DXGK_PTE_VALID|(3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);entries[i].PageAddress=4+i%3;}
   update.PageTableAddress.CpuVirtual=cpu_storage+4*512;update.PageTableLevel=0;update.StartIndex=16;
   update.NumPageTableEntries=6;
   check(VidMmUpdatePageTable(&d,&update)==STATUS_SUCCESS,"linear self-table initializes shared leaf mappings");
  }
 }
 virtual_graph_map=1;virtual_graph_local_mask=0;
 for(i=0;i<3;i++)destinationIds[i]=overlap==0?i+3:overlap==1?i:overlap==2?i+1:i?i-1:3;
 if(overlap==4){sourceIds[0]=0;sourceIds[1]=0;sourceIds[2]=1;destinationIds[0]=2;destinationIds[1]=3;destinationIds[2]=0;}
 for(i=0;i<6;i++){unsigned id=i<3?sourceIds[i]:destinationIds[i-3];virtual_graph_pages[i]=physical[id];if(kind>=2 || (kind==1 && (id&1)))virtual_graph_local_mask|=1u<<i;}
 if(kind==4) {
  virtual_graph_map=0;use_retained_walk=1;
  for(i=0;i<6;i++){u64 pa=0;BOOLEAN system=TRUE;
   check(VidMmTranslatePaging(&d,root,(16ull+i)*4096,&pa,&system) && !system && pa==physical[i%3],
         "linear self-table actual walk positive control");}
 }
 for(i=0;i<7;i++)for(j=0;j<4096;j++)memory[i][j]=(unsigned char)(i*43+j*13+j/127);
 if(kind>=3)for(i=0;i<tableCount;i++)memcpy(memory[i],cpu_storage+(tableFirst+i)*512,4096);
 memcpy(backing,memory,sizeof(backing));
 memcpy(expected,memory,sizeof(expected));
 for(i=0;i<8192;i++)expected[destinationIds[(i+doStart)/4096]][(i+doStart)%4096]=memory[sourceIds[(i+soStart)/4096]][(i+soStart)%4096];
 b.TransferVirtual.SourceVirtualAddress=16*4096+soStart;b.TransferVirtual.DestinationVirtualAddress=19*4096+doStart;
 b.TransferVirtual.TransferSizeInBytes=8192;
 if(captured==1) {
  PAGING_GRAPH_CAPTURE* c=NULL;u64 progress=0,next=0;BC250_PAGING_COPY_SLICE slice;
  check(GfxPagingCaptureVirtualGraph(&d,root,b.TransferVirtual.SourceVirtualAddress,
        b.TransferVirtual.DestinationVirtualAddress,8192,PagingPrivateQueuedDirectCapacityFor(PAGING_PRIVATE_BUFFER_BYTES,b.DmaBufferGpuVirtualAddress),&c)==STATUS_SUCCESS && c && c->Linear && c->Backward,
        "unequal capture proves backward traversal using retained physical identities");
  if(!c)goto Cleanup;
  check(c->SourcePageCount==2 && c->DestinationPageCount==3,"unequal capture preserves distinct endpoint page counts");
  virtual_graph_map=0;translationOk=0;
  while(progress<8192) {
   unsigned from=7,to=7,so,doff;
   check(GfxPagingCapturedLinearSlice(c,progress,&slice,&next) && next>progress && !c->Progress,
         "retained reverse slice proposes bounded progress without modifying owner");
   if(next<=progress)break;
   for(i=0;i<6;i++) {
    if((slice.SourcePhysical&~4095ull)==physical[i])from=i;
    if((slice.DestinationPhysical&~4095ull)==physical[i])to=i;
   }
   so=(unsigned)(slice.SourcePhysical&4095);doff=(unsigned)(slice.DestinationPhysical&4095);
   check(from<6 && to<6 && slice.SourceSystem && slice.DestinationSystem &&
         slice.Bytes<=4096-so && slice.Bytes<=4096-doff,"retained unequal slice selects original physical endpoints");
   if(from>=6 || to>=6)break;
   memcpy(memory[6],memory[from]+so,slice.Bytes);memcpy(memory[to]+doff,memory[6],slice.Bytes);
   progress=next;
  }
  check(progress==8192 && !memcmp(memory,expected,sizeof(expected)),"retained unequal copy preserves initial bytes with translation unavailable");
  ExFreePoolWithTag(c,c->Owner.PoolTag);translationOk=1;goto Cleanup;
 }

 if(kind>=3) {
  b.pDmaBuffer=commands;b.DmaSize=dmaBytes;b.pDmaBufferPrivateData=privateData;b.DmaBufferPrivateDataSize=sizeof(privateData);
  if(kind==4) {
   b.DmaSize=1; // Retain the plan with insufficient nonzero output capacity.
   check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&b,&moved)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && owner.Head,
         "linear self-table captures valid actual mappings before publication gate test");
   b.DmaSize=dmaBytes;
  }
  d.VidMm->Write=0;
  check(WddmBuildCapturedVirtualTransfer(&d,root,&owner,&b,&moved)==STATUS_DEVICE_NOT_READY &&
        owner.Head && !((PAGING_GRAPH_CAPTURE*)owner.Head)->Progress && !moved &&
        b.pDmaBuffer==commands && b.pDmaBufferPrivateData==privateData && b.DmaSize==dmaBytes,
        "linear table publication refusal leaves capture and DMA progress unchanged");
  d.VidMm->Write=1;
 }
 do {
  b.pDmaBuffer=commands;b.DmaSize=dmaBytes;b.pDmaBufferPrivateData=privateData;b.DmaBufferPrivateDataSize=sizeof(privateData);
  status=captured==2?WddmBuildCapturedVirtualTransfer(&d,root,&owner,&b,&moved):WddmBuildVirtualTransfer(&d,root,&b,&moved);total+=moved;
  if(captured==2){virtual_graph_map=0;translationOk=0;}
  written=(dmaBytes-b.DmaSize)/4;word=0;balance=0;
  check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && written,"unequal alias emits progress");
  for(k=0;word<written;k++) {
    u32* packet=commands+word;unsigned mapped,words,n,from=7,to=7,fromOffset=0,toOffset=0;
    u64 sm,dm,sp=0,dp=0;unsigned sourceSystem,destinationSystem,staged=0;
    if(word>=written)break;
    mapped=packet[0]!=SDMA_PKT_HEADER_OP(SDMA_OP_COPY);words=mapped?83:7;
    check(words<=written-word,"captured packet fits emitted range");if(words>written-word)break;
    if(mapped) {
     sp=((u64)packet[4]|((u64)packet[5]<<32))&0x0000FFFFFFFFF000ull;
     dp=((u64)packet[6]|((u64)packet[7]<<32))&0x0000FFFFFFFFF000ull;
     sm=(u64)packet[36]|((u64)packet[37]<<32);dm=(u64)packet[38]|((u64)packet[39]<<32);n=packet[34]+1;
     check(packet[33]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY),"captured mapped packet includes actual copy");
     if(dm==gfx.PagingCopyStaging.mc) {
      staged=1;words=100;
      check(words<=written-word && packet[50]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && packet[51]+1==n &&
            ((u64)packet[53]|((u64)packet[54]<<32))==gfx.PagingCopyStaging.mc,
            "unequal alias staged transaction has matching save and restore");
      if(words>written-word)break;
      dm=(u64)packet[55]|((u64)packet[56]<<32);
     }
    } else {sm=(u64)packet[3]|((u64)packet[4]<<32);dm=(u64)packet[5]|((u64)packet[6]<<32);n=packet[1]+1;}
    if(!mapped && dm==gfx.PagingCopyStaging.mc) {
     staged=1;words=34;
     check(words<=written-word && packet[17]==SDMA_PKT_HEADER_OP(SDMA_OP_COPY) && packet[18]+1==n &&
           ((u64)packet[20]|((u64)packet[21]<<32))==gfx.PagingCopyStaging.mc,
           "local staged unequal copy pairs save and restore within one buffer");
     if(words>written-word)break;
     dm=(u64)packet[22]|((u64)packet[23]<<32);
    }
    sourceSystem=sm>=gfx.PagingWindow.mc && sm-gfx.PagingWindow.mc<4096;
    destinationSystem=dm>=gfx.PagingWindow.mc+4096 && dm-gfx.PagingWindow.mc-4096<4096;
    if(sm==gfx.PagingCopyStaging.mc){from=6;check(balance==1,"captured restore has current-batch save");balance--;}
    else {
     u64 pa=sourceSystem?sp+sm-gfx.PagingWindow.mc:sm-d.VramMcBase+(u64)d.VramPhysical.QuadPart;
     fromOffset=(unsigned)(pa&4095);for(i=0;i<6;i++)if((pa&~4095ull)==physical[i])from=i;
    }
    if(dm==gfx.PagingCopyStaging.mc){to=6;balance++;}
    else {
     u64 pa=destinationSystem?dp+dm-gfx.PagingWindow.mc-4096:dm-d.VramMcBase+(u64)d.VramPhysical.QuadPart;
     toOffset=(unsigned)(pa&4095);for(i=0;i<6;i++)if((pa&~4095ull)==physical[i])to=i;
    }
    check(from<7 && to<7 && (staged || from!=to || fromOffset+n<=toOffset || toOffset+n<=fromOffset) && n<=4096-fromOffset && n<=4096-toOffset,
          "captured actual COPY addresses identify bounded original physical bytes");
    if(from>=7 || to>=7 || (!staged && from==to && fromOffset+n>toOffset && toOffset+n>fromOffset) || n>4096-fromOffset || n>4096-toOffset)break;
    check(sourceSystem==(unsigned)(kind==0 || (kind==1 && !(from&1))) &&
          destinationSystem==(unsigned)(kind==0 || (kind==1 && !(to&1))),"unequal packets preserve captured local/system access domains");
    if(staged){memcpy(memory[6],memory[from]+fromOffset,n);memcpy(memory[to]+toOffset,memory[6],n);}
    else memcpy(memory[to]+toOffset,memory[from]+fromOffset,n);word+=words;

  }
  check(word==written && !balance,"unequal alias consumes complete scratch groups");
  if(captured==2)check(PagingPrivateVisit(privateData,(unsigned)(sizeof(privateData)-b.DmaBufferPrivateDataSize),0,written*4,0,NULL,NULL),
                         "owned unequal transfer publishes exact private DMA coverage");
  if(kind>=3)for(i=0;i<tableCount;i++)for(j=0;j<512;j++) {
   u64 value=0,wanted;memcpy(&wanted,memory[i]+j*8,8);
   check(PagingPtShadowRead(&d.VidMm->Shadow,physical[i],j,&value)==PAGING_PT_OK && value==wanted,
         "linear table logical state matches independent DMA replay after each callback");
   check(!memcmp(cpu_storage+(tableFirst+i)*512+j,backing[i]+j*8,8),"linear table command construction preserves live backing bytes");
  }
  if(kind==4 && reverse && !pass) {
   u64 pa=0;BOOLEAN system=TRUE;
   check(!VidMmTranslatePaging(&d,root,16*4096,&pa,&system) || system || pa!=physical[0],
         "linear first accepted buffer changes its own source mapping");
   check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && owner.Head,
         "linear self-table capture must resume after its address map changes");
  }
  pass++;
 }while(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && pass<16);
 check(status==STATUS_SUCCESS && total==8192,"unequal alias accounts all requested bytes");
 check(!memcmp(memory,expected,sizeof(expected)),"unequal alias matches original byte snapshot across physical page boundary");
 if(captured==2)check(pass>1 && !owner.Head && b.MultipassOffset==PAGING_CAPTURE_COMPLETE,
                     "owned unequal transfer resumes then releases captured metadata");
Cleanup:
 if(kind>=3){VidMmStop(&d);check(!shadow_pool_live && !cpu_map_live,"linear table fixture releases capture and table resources");}
 translationOk=1;use_retained_walk=0;virtual_graph_map=0;virtual_graph_local_mask=0;memset(hub,0,sizeof(*hub));g_adev.sdma.fence_mem.cpu=NULL;
}

static void case_unequal_virtual_alias(unsigned overlap,unsigned captured)
{
 unsigned kind,reverse;
 if(captured!=2){case_unequal_virtual_alias_mode(overlap,captured,0,0);return;}
 for(kind=0;kind<4;kind++)for(reverse=0;reverse<2;reverse++)
  case_unequal_virtual_alias_mode(overlap,captured,kind,reverse);
 if(overlap==1)for(reverse=0;reverse<2;reverse++)case_unequal_virtual_alias_mode(overlap,captured,4,reverse);
}

static void case_monotone_alias_direction(void)
{
 static unsigned char memory[6][4096],initial[6][4096],expected[6][4096],scratch[4096];
 const unsigned offsets[4]={0,1,17,4095},sources[5][3]={{4,0,2},{4,4,2},{4,0,4},{4,4,4},{0,2,2}};
 const unsigned* src=sources[0];
 unsigned dst[3],work[12],a,b,disjoint,i,j,variant,accepted=0;
 for(variant=0;variant<5;variant++)for(disjoint=0;disjoint<218;disjoint++)for(a=0;a<4;a++)for(b=0;b<4;b++) {
  unsigned so=offsets[a],dof=offsets[b],bytes=8192,done=0;
  unsigned sn=(so+bytes+4095)/4096,dn=(dof+bytes+4095)/4096;int backward=0;
  src=sources[variant];
  if(disjoint<2)for(i=0;i<3;i++)dst[i]=disjoint?i*2+1:src[i];
  else {unsigned code=disjoint-2;for(i=0;i<3;i++){dst[i]=code%6;code/=6;}}
  if(!PagingPageAliasDirection(src,sn,dst,dn,6,work,so,dof,&backward)) {
   check(variant || disjoint>=2,"original monotone controls remain accepted");continue;
  }
  accepted++;
  for(i=0;i<6;i++)for(j=0;j<4096;j++)initial[i][j]=(unsigned char)(i*43+j*13+j/127);
  memcpy(memory,initial,sizeof(memory));memcpy(expected,initial,sizeof(expected));
  for(i=0;i<bytes;i++)expected[dst[(dof+i)/4096]][(dof+i)%4096]=initial[src[(so+i)/4096]][(so+i)%4096];
  check(PagingPageAliasDirection(src,sn,dst,dn,6,work,so,dof,&backward),"monotone classifier accepts fragmented physical identities");
  while(done<bytes) {
   unsigned pos=backward?bytes-done:done,n,sp,dp;
   if(backward) {
    unsigned sr=(so+pos-1)%4096+1,dr=(dof+pos-1)%4096+1;
    n=sr<dr?sr:dr;if(n>bytes-done)n=bytes-done;pos-=n;
   } else {
    unsigned sr=4096-(so+pos)%4096,dr=4096-(dof+pos)%4096;
    n=sr<dr?sr:dr;if(n>bytes-done)n=bytes-done;
   }
   sp=so+pos;dp=dof+pos;
   memcpy(scratch,memory[src[sp/4096]]+sp%4096,n);
   memcpy(memory[dst[dp/4096]]+dp%4096,scratch,n);done+=n;
  }
  check(!memcmp(memory,expected,sizeof(memory)),"proven monotone order preserves original bytes for both shift directions");
 }
 check(accepted>32,"classifier exercises additional physical page-position dependencies");
 printf("monotone interval direction: %u accepted full-memory snapshot fixtures\n",accepted);
 src=sources[0];
 {int backward;unsigned shifted[3]={0,2,5},opposite[3]={5,4,0};
  check(PagingPageAliasDirection(src,3,shifted,3,6,work,0,1,&backward) && backward,
        "later source page overwritten by earlier destination requires backward order");
  check(PagingPageAliasDirection(src,3,opposite,3,6,work,0,1,&backward) && !backward,
        "page-position dependency overrides positive byte-offset shift");
 }
 {int backward;unsigned cycle[3]={0,2,4};
  check(!PagingPageAliasDirection(src,3,cycle,3,6,work,0,1,&backward),"cyclic physical mapping remains for general dependency planner");}
}

static void case_context_capture_admission(void)
{
 {
  unsigned long long arena[512]={0};PAGING_CAPTURE_OWNER o={0};
  PAGING_CAPTURE *a,*b,*c,*again;unsigned old;
  unsigned long long span=(sizeof(PAGING_CAPTURE)+1+7)&~7ull;
  o.Storage=arena;o.StorageBytes=span*3;
  a=(PAGING_CAPTURE*)PagingCaptureStorage(&o,sizeof(*a)+1);
  check(a==(void*)arena,"arena begins at prepared storage");
  a->ReservationBytes=span;a->Root=11;check(PagingCaptureAttach(&o,a),"arena first attach");
  b=(PAGING_CAPTURE*)PagingCaptureStorage(&o,sizeof(*b)+1);
  check(b==(void*)((unsigned char*)arena+span),"arena aligns second span");
  b->ReservationBytes=span;check(PagingCaptureAttach(&o,b),"arena second attach");old=b->Token;
  c=(PAGING_CAPTURE*)PagingCaptureStorage(&o,sizeof(*c)+1);
  check(c==(void*)((unsigned char*)arena+span*2),"arena third span skips both pending captures");
  c->ReservationBytes=span;c->Root=33;check(PagingCaptureAttach(&o,c),"arena third attach");
  check(!PagingCaptureStorage(&o,1),"full arena refuses without overwriting a plan");
  check(PagingCaptureDetach(&o,old)==b,"middle completion detaches only its span");
  check(o.ActivePlans==2 && o.PeakPlans==3 && o.ReservedBytes==span*2 && o.PeakReservedBytes==span*3,
        "middle retirement lowers current pressure without erasing peak");
  again=(PAGING_CAPTURE*)PagingCaptureStorage(&o,sizeof(*b)+1);
  check(again==b,"first fit reuses middle hole with unsorted capture list");
  memset(again,0,(size_t)span);again->ReservationBytes=span;
  check(PagingCaptureAttach(&o,again)&&again->Token!=old&&!PagingCaptureFind(&o,old),
        "reused span gets new token and rejects stale resume");
  check(a->Root==11&&c->Root==33,"hole reuse preserves sibling metadata");
  check(o.ActivePlans==3 && o.PeakPlans==3 && o.ReservedBytes==span*3 && o.PeakReservedBytes==span*3,
        "hole reuse restores occupancy without inflating high water");
  check(!PagingCaptureAttach(&o,again) && o.ActivePlans==3 && o.ReservedBytes==span*3,
        "duplicate attach cannot count the same plan twice");
  check(!PagingCaptureStorage(&o,0)&&!PagingCaptureStorage(&o,~0ull),"invalid span cannot wrap into live storage");
  check(PagingCaptureTakeAll(&o)&&PagingCaptureStorage(&o,o.StorageBytes)==arena,
        "drain makes whole arena available without freeing interior pointers");
 }

 BC250_DEVICE d={0};BC250_WDDM w={0};BC250_WDDM_OBJECT* object;unsigned mode;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.Wddm=&w;
 for(mode=0;mode<5;mode++) {
  int live=shadow_pool_live;
  w.Objects.next=w.Objects.prev=&w.Objects;w.ObjectCount=0;w.Stopping=mode==4;
  /* The object index of a started adapter: zeroed bucket heads and the offset of the chain link inside
   * every object, as WddmStart prepares them. Each published object joins the index. */
  memset(route_index_buckets,0,sizeof(route_index_buckets));
  Bc250ObjectIndexInit(&w.ObjectIndex,route_index_buckets,
                       (unsigned long)offsetof(BC250_WDDM_OBJECT,HashNext));
  context_publications=context_reserved_publications=0;shadow_pool_calls=0;
  shadow_pool_fail_at=mode==2?1:mode==3?2:0;
  object=WddmNewContext(&d,mode!=0);
  if(mode<2) {
   check(object && w.ObjectCount==1 && context_publications==1 && !context_lock_depth,
         "context admission publishes exactly one prepared object");
   if(object) {
    check(context_reserved_publications==(mode==1) &&
          !!object->Captures.Storage==(mode==1) && shadow_pool_live==live+1+(mode==1),
          "only system context publishes with an already-owned reservation");
    /* Leave the index as the object release does, so a later admission cannot find a freed object. */
    check(Bc250ObjectIndexRemove(&w.ObjectIndex,object) && !w.ObjectIndex.Count && !w.ObjectIndex.Misses,
          "a published context is in the object index until it is released");
    WddmReleaseCaptureOwner(&object->Captures);ExFreePoolWithTag(object,BC250_WDDM_TAG);
   }
  } else {
   check(!object && !w.ObjectCount && !context_publications && !context_lock_depth,
         "reservation/object/admission refusal publishes no context");
  }
  check(shadow_pool_live==live,"context admission transfers or releases every allocation");
 }
 shadow_pool_fail_at=0;
}

static void case_native_paging_packets(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.VidMm=&g_VidMm;
 __declspec(align(8)) u32 dma[1024],priv[PAGING_PRIVATE_BUFFER_BYTES/4];unsigned fill,offset,variant;
 static const unsigned rooms[]={224,256,1024,4096};
 d.Gfx=&gfx;gfx.PagingReady=1;gfx.PagingDevicePtr=&g_adev;gfx.PagingRing=&ring;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;
 for(fill=0;fill<2;fill++)for(offset=0;offset<64;offset+=4)for(variant=0;variant<4;variant++) {
  u64 source=0x100000008ull,destination=0x200000004ull,total=(1ull<<32)+8188,done=0;
  unsigned token=0,passes=0;
  while(done<total && passes++<2048) {
   PAGING_NATIVE_RESULT b;NTSTATUS status;unsigned used=0;u64 decoded=0;u32* ib;
   memset(dma,0xCD,sizeof(dma));
   status=GfxPagingBuildNative(&d,(BOOLEAN)fill,source,destination,total,0x12345678,dma,
                              0x400000,offset,rooms[variant],token,&b);
   check((status==STATUS_SUCCESS || status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER) && b.Moved,
         "native large operation makes bounded progress");
   if(!b.Moved)break;
   check(b.Bytes<=rooms[variant] && b.Bytes>=136 && !(b.IbDwords&7) &&
         !((0x400000+offset+b.IbOffset)&31) && !((0x400000+offset+b.CsaOffset)&63),
         "native IB/CSA aligned and span pays ring expansion");
   check(all_zero(dma+b.CsaOffset/4,16),"native CSA initialized independently of commands");
   check(all_pattern(dma+b.Bytes/4,1024-b.Bytes/4,0xCDCDCDCD),"native encoder preserves DMA tail");
   /* A span that the ring expansion raises to its minimum ends with bytes the ring reads. They must be
    * zero, not whatever the OS buffer held before this call. */
   check(b.IbOffset+b.IbDwords*4u>=b.Bytes ||
         all_zero(dma+(b.IbOffset+b.IbDwords*4u)/4,(b.Bytes-b.IbOffset-b.IbDwords*4u)/4),
         "native padding up to the minimum span is zero");
   check(PagingPrivateNativeHeader(priv,sizeof(priv),offset,0x400000,b.Bytes,0x9000,
         b.IbOffset,b.IbDwords,b.CsaOffset) &&
         PagingPrivateVisitMixed(priv,sizeof(priv),0x400000+offset,b.Bytes,1,NULL,NULL),
         "encoded native layout passes exact submission parser");
   ib=dma+b.IbOffset/4;
   while(used<b.IbDwords && ib[used]!=ring.funcs->nop) {
    u32* p=ib+used;unsigned count=fill?p[4]+1:p[1]+1;
    u64 dst=fill?((u64)p[2]<<32)|p[1]:((u64)p[6]<<32)|p[5];
    check(p[0]==(u32)(fill?SDMA_PKT_HEADER_OP(SDMA_OP_CONST_FILL):
          SDMA_PKT_HEADER_OP(SDMA_OP_COPY)|SDMA_PKT_HEADER_SUB_OP(SDMA_SUBOP_COPY_LINEAR)),
          "native command opcode agrees with AMD packet header");
    check(count>0 && count<=0x400000 && decoded+count<=b.Moved && dst==destination+done+decoded,
          "decoded destination covers every byte once across multipass");
    if(fill)check(p[3]==0x12345678,"native fill preserves full 32-bit pattern");
    else check((((u64)p[4]<<32)|p[3])==source+done+decoded && p[2]==0,
               "decoded source preserves unequal page offset across multipass");
    decoded+=count;used+=fill?5:7;
   }
   check(decoded==b.Moved && all_pattern(ib+used,b.IbDwords-used,ring.funcs->nop),
         "native IB ends only with NOP padding after all published data");
   done+=b.Moved;token=b.NextToken;
   check((status==STATUS_SUCCESS)==(done==total),"native completion matches full wide byte count");
  }
  check(done==total && passes>1,"native multi-buffer operation exceeds4GiB without truncation");
 }
 {
  PAGING_NATIVE_RESULT b;
  memset(dma,0xCD,sizeof(dma));
  check(GfxPagingBuildNative(&d,TRUE,0,0x20000,4096,1,dma,0x400000,0,191,0,&b)==
        STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !b.Bytes && !b.Moved && all_pattern(dma,1024,0xCDCDCDCD),
        "native too-small span leaves all bytes and progress untouched");
  /* The IB is a stream of dwords: neither a command offset nor a DMA address that is not dword aligned
   * names a command boundary, and the builder refuses both before it writes one byte. */
  check(GfxPagingBuildNative(&d,TRUE,0,0x20000,4096,1,dma,0x400000,2,4096,0,&b)==STATUS_INVALID_PARAMETER &&
        !b.Bytes && !b.Moved && all_pattern(dma,1024,0xCDCDCDCD),
        "native build refuses a command offset that is not dword aligned");
  check(GfxPagingBuildNative(&d,TRUE,0,0x20000,4096,1,dma,0x400002,0,4096,0,&b)==STATUS_INVALID_PARAMETER &&
        !b.Bytes && !b.Moved && all_pattern(dma,1024,0xCDCDCDCD),
        "native build refuses a DMA address that is not dword aligned");
 }
 check(!flush_lock_depth && !flush_region_depth,"native encoder balances lifetime lock");
}

static void case_native_paging_real_mapping(void)
{
 BC250_DEVICE d={0};BC250_GFX gfx={0};struct amdgpu_ring ring={0};
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={0};DXGK_PTE pte={0};
 DXGKARG_BUILDPAGINGBUFFER b={0};__declspec(align(8)) u32 priv[PAGING_PRIVATE_BUFFER_BYTES/4];u32* dma=(u32*)(cpu_storage+5*512);
 u64 app,len,table,tableLen,base,root,moved,pa;BOOLEAN system;unsigned i,variant;
 d.Profile=&g_Bc250DeviceProfiles[0];
 d.FullWddm=1;d.VramEnabled=1;d.VramWriteEnabled=1;d.VramLength=16ull<<30;
 d.VramPhysical.QuadPart=0x200000000ll;d.VramMcBase=0x100000000ull;d.Gfx=&gfx;
 gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
 ring.funcs=bc250_sdma_ring_funcs();ring.max_dw=1024;prepare_layout_post(&d);
 check(WddmMemoryLayout(&d,&app,&len,&table,&tableLen),"native real-walker layout");
 cpu_map_fail=0;cpu_write_setting=1;override_cpu_physical=0;
 check(VidMmStartLayout(&d,app,len,1,table,tableLen,3)==STATUS_SUCCESS,"native real-walker startup");
 base=(u64)d.VramPhysical.QuadPart+table;root=base+4096;memset(cpu_storage,0,sizeof(cpu_storage));
 u.UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;u.NumPageTableEntries=1;u.pPageTableEntries=&pte;
 pte.Flags=BC250_DXGK_PTE_VALID|(3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
 for(i=1;i<4;i++) {
  u.PageTableLevel=4-i;u.PageTableAddress.CpuVirtual=cpu_storage+i*512;pte.PageAddress=i+1;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"native directory initialized");
 }
 u.PageTableLevel=0;u.PageTableAddress.CpuVirtual=cpu_storage+4*512;
 for(i=0;i<3;i++) {
  u.StartIndex=16+i;pte.Flags=BC250_DXGK_PTE_VALID|((i==2?3ull:1ull)<<BC250_DXGK_PTE_SEGMENT_SHIFT);
  pte.PageAddress=i==2?5:i;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"native data and DMA leaves initialized");
 }
 use_retained_walk=1;
 check(VidMmTranslatePagingAccess(&d,root,0x12000,TRUE,&pa,&system) && pa==base+5*4096,
       "real access walker resolves CPU-identical writable DMA page");
 for(variant=0;variant<7;variant++) {
  NTSTATUS status;
  // Restore normal DMA mapping, then vary permissions/identity/operation.
  u.StartIndex=18;pte.Flags=BC250_DXGK_PTE_VALID|(3ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
  if(variant==1)pte.Flags|=BC250_DXGK_PTE_READONLY;
  pte.PageAddress=variant==2?6:5;
  check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"native DMA mapping variant applied");
  memset(&b,0,sizeof(b));memset(priv,0xCD,sizeof(priv));memset(dma,0xCD,4096);
  b.DmaBufferGpuVirtualAddress=0x12000;b.pDmaBuffer=dma;b.DmaSize=4096;
  b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  b.TransferVirtual.SourceVirtualAddress=0x10000;b.TransferVirtual.DestinationVirtualAddress=0x11000;
  b.TransferVirtual.TransferSizeInBytes=4096;
  if(variant==3)b.TransferVirtual.DestinationVirtualAddress=0x10000;
  if(variant==4)b.TransferVirtual.DestinationVirtualAddress=0x12000;
  if(variant==5)b.DmaBufferPrivateDataSize=127;
  if(variant==6){b.FillVirtual.DestinationVirtualAddress=0x11000;b.FillVirtual.FillSizeInBytes=4096;b.FillVirtual.FillPattern=0x12345678;}
  status=WddmBuildNativeVirtual(&d,root,variant==6,&b,&moved);
  if(variant==0 || variant==6) {
   check(status==STATUS_SUCCESS && moved==4096 && b.MultipassOffset==1 && b.DmaSize<4096,
         "real mapped native transfer/fill publishes complete operation");
   check(PagingPrivateVisitMixed(priv,128,0x12000,4096-b.DmaSize,1,NULL,NULL) && priv[5]==PAGING_PRIVATE_QUEUED_NATIVE,
         "real mapped publication owns exact native DMA range");
   check(PagingPrivateQueueSlot(priv,128,0x12000,4096-b.DmaSize,TRUE)!=NULL,"native builder exposes queued ownership slot");
   if(!variant)SaveQueuedFixture("native.bin",priv,128,0x12000,4096-b.DmaSize,1,77);

  } else {
   check(status==(variant==5?STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER:STATUS_NOT_SUPPORTED) &&
         !moved && !b.MultipassOffset && b.pDmaBuffer==dma && b.DmaSize==4096 &&
         b.pDmaBufferPrivateData==priv && all_pattern(priv,32,0xCDCDCDCD),
         "readonly/mismatched DMA, alias/table, short private buffer cannot publish native work");
  }
  if(variant==1)check(VidMmTranslatePagingAccess(&d,root,0x12000,FALSE,&pa,&system) &&
         !VidMmTranslatePagingAccess(&d,root,0x12000,TRUE,&pa,&system),
         "real readonly leaf permits IB reads but refuses CSA writes");
 }
 // DMA page lies in a physical hole of a fragmented system source.
 // Real PTEs distinguish coarse bounds from shared physical backing.
 for(variant=0;variant<4;variant++) {
  NTSTATUS status;
  override_cpu_physical=0;
  for(i=0;i<5;i++) {
   u.StartIndex=i<3?16+i:32+i-3;
   pte.Flags=BC250_DXGK_PTE_VALID|((i<3?0ull:1ull)<<BC250_DXGK_PTE_SEGMENT_SHIFT);
   pte.PageAddress=i==0?0x340:(i==1?((variant&1)?0x350:0x360):(i==2?0x350:i-3));
   check(VidMmUpdatePageTable(&d,&u)==STATUS_SUCCESS,"fragmented native source/DMA exact identity fixture");
  }
  override_cpu_physical=0x350000;
  memset(&b,0,sizeof(b));memset(priv,0xCD,sizeof(priv));memset(dma,0xCD,4096);
  b.DmaBufferGpuVirtualAddress=0x12000;b.pDmaBuffer=dma;b.DmaSize=4096;
  b.pDmaBufferPrivateData=priv;b.DmaBufferPrivateDataSize=sizeof(priv);
  b.TransferVirtual.SourceVirtualAddress=variant<2?0x10000:0x20000;
  b.TransferVirtual.DestinationVirtualAddress=variant<2?0x20000:0x10000;
  b.TransferVirtual.TransferSizeInBytes=8192;
  status=WddmBuildNativeVirtual(&d,root,FALSE,&b,&moved);
  if(!(variant&1))check(status==STATUS_SUCCESS && moved==8192 && b.MultipassOffset==2 &&
      PagingPrivateVisitMixed(priv,128,0x12000,4096-b.DmaSize,1,NULL,NULL),
      "native copy admits independent DMA page in a fragmented physical hole");
  else check(status==STATUS_NOT_SUPPORTED && !moved && !b.MultipassOffset && b.pDmaBuffer==dma &&
      all_pattern(priv,32,0xCDCDCDCD),"native copy rejects DMA truly sharing a data page");
 }
 override_cpu_physical=0;
 use_retained_walk=0;VidMmStop(&d);
 check(!cpu_map_live && !shadow_pool_live && !flush_lock_depth && !flush_region_depth,
       "native real mapping test drains resources");
}

/* ------------------------------------------------------------------------------------------------
 * Refusal rows
 *
 * A refusal chain is a list of clauses joined with "or". A row of the tables below breaks exactly one
 * clause and keeps every other input of the accepted request. A chain that loses the named clause
 * therefore accepts the row, and the row fails. Each table ends with the accepted request itself, so a
 * row that refuses for the wrong reason cannot hide inside the table.
 *
 * The engine state of a row is the same for every builder: a ready engine, a ring, a staging page inside
 * VRAM and a GART window. The MC base, the physical base of VRAM and the staging offset all differ from
 * each other, so an exchanged sign or an exchanged order of the two bases gives another address.
 * ---------------------------------------------------------------------------------------------- */
#define ROUTE_MC_BASE 0x100000000ull
#define ROUTE_PHYSICAL_BASE 0x240000000ull
#define ROUTE_VRAM_BYTES 0x4000000ull
#define ROUTE_STAGING_OFFSET 0x800000ull
static u64 route_row_fence[16];
static const struct amdgpu_vmhub_funcs route_row_hub_funcs={NULL,test_invalidate_req};

static const char* RouteRowName(const char* what,const char* row)
{
 static char text[200];
 if(sprintf_s(text,sizeof(text),"%s refuses %s",what,row)<=0)return "a row name that is too long";
 return text;
}

static const char* RouteRowText(const char* what,const char* row)
{
 static char text[200];
 if(sprintf_s(text,sizeof(text),"%s %s",what,row)<=0)return "a row name that is too long";
 return text;
}

static void RouteReady(BC250_DEVICE* Device,BC250_GFX* Gfx,struct amdgpu_ring* Ring)
{
 memset(Device,0,sizeof(*Device));memset(Gfx,0,sizeof(*Gfx));memset(Ring,0,sizeof(*Ring));
 Device->Profile=&g_Bc250DeviceProfiles[0];Device->VidMm=&g_VidMm;Device->Gfx=Gfx;
 Device->VramMcBase=ROUTE_MC_BASE;Device->VramPhysical.QuadPart=(long long)ROUTE_PHYSICAL_BASE;
 Device->VramLength=ROUTE_VRAM_BYTES;
 Gfx->PagingReady=1;Gfx->PagingWindowReady=1;Gfx->PagingDevicePtr=&g_adev;Gfx->PagingRing=Ring;
 Gfx->PagingCopyStaging.mc=ROUTE_MC_BASE+ROUTE_STAGING_OFFSET;Gfx->PagingCopyStaging.size=4096;
 Ring->funcs=bc250_sdma_ring_funcs();Ring->max_dw=1024;
 g_adev.sdma.fence_mem.cpu=route_row_fence;g_adev.sdma.fence_mem.mc=0x500000000ull;
 g_adev.vmhub[AMDGPU_GFXHUB(0)].vmhub_funcs=&route_row_hub_funcs;
 g_adev.vmhub[AMDGPU_GFXHUB(0)].vm_inv_eng0_req=TEST_REQ_ID;
 g_adev.vmhub[AMDGPU_GFXHUB(0)].vm_inv_eng0_ack=TEST_ACK_ID;
 translated=ROUTE_PHYSICAL_BASE+0x200;isSystem=0;translationOk=1;fragmented=0;
 translation_by_offset=0;use_retained_walk=0;virtual_graph_map=0;
 check(PagingWindowInit(0x300000000ull,512ull<<20,0x400000000ull,1ull<<20,&Gfx->PagingWindow),
       "refusal row GART window configured");
}

/* Break one piece of the engine state a row. Every builder reads all four pieces. */
static const char* const route_engine_rows[]={
 "a device without graphics state","an engine that is not ready",
 "a ring that is not there","a device pointer that is not there"};
static void RouteEngineRow(BC250_DEVICE* Device,BC250_GFX* Gfx,unsigned Row)
{
 switch(Row) {
  case 0:Device->Gfx=NULL;break;
  case 1:Gfx->PagingReady=0;break;
  case 2:Gfx->PagingRing=NULL;break;
  default:Gfx->PagingDevicePtr=NULL;break;
 }
}

static void case_fill_page_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 u32 buf[256];ULONG written;ULONGLONG physical;BOOLEAN system;NTSTATUS status;unsigned row;
 static const char* const rows[]={
  "a zero root","a DMA buffer that is not there","a zero byte count",
  "a slice that leaves its own page","a byte count that is not dword aligned",
  "a virtual address that is not dword aligned","a command offset that is not dword aligned",
  "a virtual address that overflows its own byte count",
  "a command offset behind the paging buffer"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  ULONGLONG root=4096,va=0;ULONG bytes=64,offset=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);
  switch(row) {
   case 0:root=0;break;
   case 1:buffer=NULL;break;
   case 2:bytes=0;break;
   case 3:va=4036;break;
   case 4:bytes=65;break;
   case 5:va=2;break;
   case 6:offset=2;break;
   case 7:va=MAXULONGLONG-63;break;
   default:offset=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildFillPage(&d,root,va,bytes,0x12345678,buffer,offset,1u<<20,
                                &written,&physical,&system);
  check(status==STATUS_INVALID_PARAMETER && !written && !physical && !system &&
        all_pattern(buf,256,0xCCCCCCCCu),RouteRowName("fill page",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
  RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildFillPage(&d,4096,0,64,0x12345678,buf,0,1u<<20,&written,&physical,&system);
  check(status==STATUS_INVALID_PARAMETER && !written && !physical && !system &&
        all_pattern(buf,256,0xCCCCCCCCu),RouteRowName("fill page",route_engine_rows[row]));
 }
 /* The accepted request and the boundaries of the same chain. The reported page is the MC address of the
  * slice moved from the MC base of VRAM to its physical base, and not the other way round. */
 RouteReady(&d,&gfx,&ring);
 check(GfxPagingBuildFillPage(&d,4096,0,64,0x12345678,buf,0,1u<<20,&written,&physical,&system)==
       STATUS_SUCCESS && written && !system && physical==ROUTE_PHYSICAL_BASE+0x200,
       "fill page accepts the request and reports the physical page of a local slice");
 check(GfxPagingBuildFillPage(&d,4096,4032,64,0,buf,0,1u<<20,&written,&physical,&system)==
       STATUS_SUCCESS && written,"fill page accepts a slice that ends at the last byte of its page");
 check(GfxPagingBuildFillPage(&d,4096,0,64,0,buf,BC250_GFX_PAGING_BUFFER_BYTES,1u<<20,
       &written,&physical,&system)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written,
       "fill page takes a command offset at the end of the paging buffer and then has no room");
 isSystem=1;translated=0x55555000ull;

 check(GfxPagingBuildFillPage(&d,4096,0,64,0,buf,0,1u<<20,&written,&physical,&system)==STATUS_SUCCESS &&
       system && physical==0x55555000ull,
       "fill page reports a system page without the physical base of VRAM");
 isSystem=0;
 check(!flush_lock_depth && !flush_region_depth,"fill page rows balance the lifetime lock");
}

static void case_native_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 __declspec(align(8)) u32 dma[1024];PAGING_NATIVE_RESULT built;NTSTATUS status;unsigned row,offset;
 static const char* const rows[]={
  "a device that is not there","a DMA buffer that is not there","a zero DMA address",
  "a DMA address that is not dword aligned","a command offset that is not dword aligned",
  "a DMA address that overflows its own command offset","a token the operation cannot produce"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  BC250_DEVICE* device;ULONGLONG base=0x400000;ULONG command=0,token=0;PVOID buffer=dma;
  RouteReady(&d,&gfx,&ring);device=&d;
  switch(row) {
   case 0:device=NULL;break;
   case 1:buffer=NULL;break;
   case 2:base=0;break;
   case 3:base=0x400002;break;
   case 4:command=2;break;
   case 5:base=MAXULONGLONG-3;command=4;break;
   default:token=2;break;
  }
  memset(dma,0xCD,sizeof(dma));
  status=GfxPagingBuildNative(device,TRUE,0,0x20000,4096,1,buffer,base,command,4096,token,&built);
  check(status==STATUS_INVALID_PARAMETER && !built.Bytes && !built.Moved &&
        built.NextToken==token && all_pattern(dma,1024,0xCDCDCDCDu),
        RouteRowName("the native builder",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
  RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);memset(dma,0xCD,sizeof(dma));
  status=GfxPagingBuildNative(&d,TRUE,0,0x20000,4096,1,dma,0x400000,0,4096,0,&built);
  check(status==STATUS_INVALID_PARAMETER && !built.Bytes && !built.Moved &&
        all_pattern(dma,1024,0xCDCDCDCDu),RouteRowName("the native builder",route_engine_rows[row]));
 }
 /* The span of a native record is at least 192 bytes, and it ends on a 32-byte boundary of the DMA
  * address, so the ring expansion of the root, the TLB flush and the indirect buffer always fits. */
 RouteReady(&d,&gfx,&ring);
 for(offset=0;offset<64;offset+=4) {
  status=GfxPagingBuildNative(&d,TRUE,0,0x20000,4096,1,dma,0x400000,offset,4096,0,&built);
  check(status==STATUS_SUCCESS && built.Bytes>=192 && built.Bytes<224 &&
        !((0x400000+offset+built.Bytes)&31u),
        "the native span is at least 192 bytes and ends on a 32-byte boundary of the DMA address");
 }
 check(!flush_lock_depth && !flush_region_depth,"native rows balance the lifetime lock");
}

static void case_update_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update={0};DXGK_PTE ptes[513];
 u32 buf[1056];ULONG written,next;BC250_WDDM_PAGING_UNSUPPORTED unsupported;NTSTATUS status;
 unsigned row,i;
 static const char* const rows[]={
  "an update that is not there","a zero entry count","an entry count above one page of entries",
  "a start entry at the end of the update","a DMA buffer that is not there",
  "a command offset that is not dword aligned","a command offset behind the paging buffer"};
 static const char* const engine[]={
  "a device without graphics state","an engine that is not ready",
  "a device pointer that is not there"};
 for(i=0;i<513;i++){ptes[i].Flags=BC250_DXGK_PTE_VALID|(1ull<<BC250_DXGK_PTE_SEGMENT_SHIFT);
                    ptes[i].PageAddress=100+i;}
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE* argument=&update;
  ULONG command=0,start=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);
  memset(&g_VidMm,0,sizeof(g_VidMm));g_VidMm.SegmentMapping=(unsigned char*)cpu_storage;
  g_VidMm.Ready=1;g_VidMm.Write=1;
  (void)PagingPtShadowInit(&g_VidMm.Shadow,route_shadow_slots,4);
  route_storage_at(&g_VidMm,ROUTE_PHYSICAL_BASE,ROUTE_VRAM_BYTES);
  g_VidMm.Pte.units=BC250_PTE_ADDR_PAGES;g_VidMm.Pte.aperture=BC250_PTE_VM;
  g_VidMm.Pte.system_segment=0;g_VidMm.Pte.vram_segment=1;
  g_VidMm.Pte.vram_base=g_VidMm.SegmentPhysical;g_VidMm.Pte.vram_size=g_VidMm.SegmentLength;
  update.UpdateMode=DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;update.NumPageTableEntries=512;
  update.PageTableAddress.GpuPhysical.SegmentId=1;
  update.PageTableAddress.GpuPhysical.SegmentOffset=4096;update.pPageTableEntries=ptes;
  switch(row) {
   case 0:argument=NULL;break;
   case 1:update.NumPageTableEntries=0;break;
   case 2:update.NumPageTableEntries=513;break;
   case 3:start=512;break;
   case 4:buffer=NULL;break;
   case 5:command=2;break;
   default:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildUpdate(&d,argument,buffer,command,1u<<20,start,&written,&next,&unsupported);
  check(status==STATUS_INVALID_PARAMETER && !written && next==start &&
        unsupported==BC250PagingSupported && all_pattern(buf,1056,0xCCCCCCCCu),
        RouteRowName("the update builder",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(engine);row++) {
  RouteReady(&d,&gfx,&ring);
  if(row==0)d.Gfx=NULL;else if(row==1)gfx.PagingReady=0;else gfx.PagingDevicePtr=NULL;
  update.NumPageTableEntries=512;memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildUpdate(&d,&update,buf,0,1u<<20,0,&written,&next,&unsupported);
  check(status==STATUS_DEVICE_NOT_READY && !written && !next &&
        unsupported==BC250PagingNotReady && all_pattern(buf,1056,0xCCCCCCCCu),
        RouteRowName("the update builder",engine[row]));
 }
 check(!flush_lock_depth && !flush_region_depth,"update rows balance the lifetime lock");
}

static void case_copy_range_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 DXGK_BUILDPAGINGBUFFER_COPY_RANGE range;BC250_WDDM_PAGING_UNSUPPORTED unsupported;
 u32 buf[64];ULONG written;ULONGLONG source,destination;NTSTATUS status;unsigned row;
 static const char* const rows[]={
  "a range that is not there","a DMA buffer that is not there","a zero root","a zero entry count",
  "a source index at the end of one page of entries","a target index at the end of one page of entries",
  "a source index and count that leave the page of entries",
  "a target index and count that leave the page of entries",
  "a source table that is not 64 KiB aligned","a target table that is not 64 KiB aligned",
  "a source table above the 48-bit address limit","a target table above the 48-bit address limit",
  "a command offset that is not dword aligned","a command offset behind the paging buffer"};
 static const char* const engine[]={
  "a device without graphics state","an engine that is not ready","a ring that is not there",
  "a device pointer that is not there","a staging page below one page"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  const DXGK_BUILDPAGINGBUFFER_COPY_RANGE* argument=&range;
  ULONG command=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);translated=ROUTE_PHYSICAL_BASE+0x4000;
  memset(&range,0,sizeof(range));
  range.NumPageTableEntries=512;range.SrcPageTableAddress=0x10000;range.DstPageTableAddress=0x20000;
  switch(row) {
   case 0:argument=NULL;break;
   case 1:buffer=NULL;break;
   case 2:break;
   case 3:range.NumPageTableEntries=0;break;
   case 4:range.SrcStartPteIndex=512;range.NumPageTableEntries=1;break;
   case 5:range.DstStartPteIndex=512;range.NumPageTableEntries=1;break;
   case 6:range.SrcStartPteIndex=1;break;
   case 7:range.DstStartPteIndex=1;break;
   case 8:range.SrcPageTableAddress=0x18000;break;
   case 9:range.DstPageTableAddress=0x28000;break;
   case 10:range.SrcPageTableAddress=1ull<<48;break;
   case 11:range.DstPageTableAddress=1ull<<48;break;
   case 12:command=2;break;
   default:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildCopyRange(&d,row==2?0:0x240001000ull,argument,buffer,command,sizeof(buf),
                                 &written,&source,&destination,&unsupported);
  check(status==STATUS_INVALID_PARAMETER && !written && !source && !destination &&
        unsupported==BC250PagingSupported && all_pattern(buf,64,0xCCCCCCCCu),
        RouteRowName("the copy range builder",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(engine);row++) {
  RouteReady(&d,&gfx,&ring);translated=ROUTE_PHYSICAL_BASE+0x4000;
  if(row<4)RouteEngineRow(&d,&gfx,row);else gfx.PagingCopyStaging.size=PAGE_SIZE-1;
  memset(&range,0,sizeof(range));
  range.NumPageTableEntries=512;range.SrcPageTableAddress=0x10000;range.DstPageTableAddress=0x20000;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildCopyRange(&d,0x240001000ull,&range,buf,0,sizeof(buf),&written,&source,
                                 &destination,&unsupported);
  check(status==STATUS_DEVICE_NOT_READY && !written && !source && !destination &&
        unsupported==BC250PagingNotReady && all_pattern(buf,64,0xCCCCCCCCu),
        RouteRowName("the copy range builder",engine[row]));
 }
 /* One side in system memory is enough to refuse: the page tables of this driver are local. */
 for(row=0;row<2;row++) {
  RouteReady(&d,&gfx,&ring);translated=ROUTE_PHYSICAL_BASE+0x4000;system_by_64k=1;
  memset(&range,0,sizeof(range));range.NumPageTableEntries=512;
  range.SrcPageTableAddress=row?0x20000:0x10000;range.DstPageTableAddress=row?0x10000:0x20000;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildCopyRange(&d,0x240001000ull,&range,buf,0,sizeof(buf),&written,&source,
                                 &destination,&unsupported);
  system_by_64k=0;
  check(status==STATUS_INVALID_PARAMETER && !written && unsupported==BC250PagingSystemMemory &&
        all_pattern(buf,64,0xCCCCCCCCu),
        RouteRowName("the copy range builder",row?"a target table in system memory"
                                                :"a source table in system memory"));
 }
 /* The accepted request and the boundaries of the same chain. */
 RouteReady(&d,&gfx,&ring);translated=ROUTE_PHYSICAL_BASE+0x4000;
 memset(&range,0,sizeof(range));
 range.NumPageTableEntries=512;range.SrcPageTableAddress=0x10000;range.DstPageTableAddress=0x20000;
 check(GfxPagingBuildCopyRange(&d,0x240001000ull,&range,buf,0,sizeof(buf),&written,&source,
       &destination,&unsupported)==STATUS_SUCCESS && written &&
       source==ROUTE_PHYSICAL_BASE+0x4000 && destination==source,
       "the copy range builder accepts a whole page of entries and reports both table pages");
 range.SrcPageTableAddress=0xffffffff0000ull;range.DstPageTableAddress=range.SrcPageTableAddress;
 check(GfxPagingBuildCopyRange(&d,0x240001000ull,&range,buf,0,sizeof(buf),&written,&source,
       &destination,&unsupported)==STATUS_SUCCESS && written,
       "the copy range builder accepts the last aligned table page below the 48-bit limit");
 range.SrcPageTableAddress=0x10000;range.DstPageTableAddress=0x20000;
 check(GfxPagingBuildCopyRange(&d,0x240001000ull,&range,buf,BC250_GFX_PAGING_BUFFER_BYTES,1u<<20,
       &written,&source,&destination,&unsupported)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written,
       "the copy range builder takes a command offset at the end of the paging buffer and has no room");
 check(!flush_lock_depth && !flush_region_depth,"copy range rows balance the lifetime lock");
}

static void case_flush_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 u32 buf[32];ULONG written;BC250_WDDM_PAGING_UNSUPPORTED unsupported;NTSTATUS status;unsigned row;
 static const char* const rows[]={
  "a DMA buffer that is not there","a command offset that is not dword aligned",
  "a command offset behind the paging buffer"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  ULONG command=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);
  if(row==0)buffer=NULL;else if(row==1)command=2;else command=BC250_GFX_PAGING_BUFFER_BYTES+4;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildFlush(&d,0x7000ull,buffer,command,1u<<20,&written,&unsupported);
  check(status==STATUS_INVALID_PARAMETER && !written && unsupported==BC250PagingSupported &&
        all_pattern(buf,32,0xCCCCCCCCu),RouteRowName("the flush builder",rows[row]));
 }
 RouteReady(&d,&gfx,&ring);test_expected_vmid=1;memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildFlush(&d,0x7000ull,buf,BC250_GFX_PAGING_BUFFER_BYTES,1u<<20,&written,&unsupported)==
       STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && all_pattern(buf,32,0xCCCCCCCCu),
       "the flush builder takes a command offset at the end of the paging buffer and has no room");
 test_expected_vmid=0;
 check(!flush_lock_depth && !flush_region_depth,"flush rows balance the lifetime lock");
}

static void case_physical_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 BC250_PAGING_ENDPOINT source,destination;BC250_PAGING_COPY_SLICE slice;
 u32 buf[256];ULONG written;ULONGLONG next;NTSTATUS status;unsigned row;
 static const char* const rows[]={
  "a DMA buffer that is not there","a destination that is not there",
  "a copy without a source","a zero byte count","a start byte behind the byte count",
  "a destination shorter than the byte count","a source shorter than the byte count",
  "a command offset that is not dword aligned","a command offset behind the paging buffer"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  const BC250_PAGING_ENDPOINT* src=&source;const BC250_PAGING_ENDPOINT* dst=&destination;
  ULONGLONG bytes=64,start=0;ULONG command=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Address=ROUTE_MC_BASE+0x1000;source.Length=4096;
  destination.Address=ROUTE_MC_BASE+0x2000;destination.Length=4096;
  switch(row) {
   case 0:buffer=NULL;break;
   case 1:dst=NULL;break;
   case 2:src=NULL;break;
   case 3:bytes=0;break;
   case 4:start=68;break;
   case 5:destination.Length=32;break;
   case 6:source.Length=32;break;
   case 7:command=2;break;
   default:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildPhysical(&d,src,dst,FALSE,bytes,0,buffer,command,1u<<20,start,&written,&next);
  check(status==STATUS_INVALID_PARAMETER && !written && next==start &&
        all_pattern(buf,256,0xCCCCCCCCu),RouteRowName("the physical builder",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
  RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Address=ROUTE_MC_BASE+0x1000;source.Length=4096;
  destination.Address=ROUTE_MC_BASE+0x2000;destination.Length=4096;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildPhysical(&d,&source,&destination,FALSE,64,0,buf,0,1u<<20,0,&written,&next);
  check(status==STATUS_INVALID_PARAMETER && !written && !next && all_pattern(buf,256,0xCCCCCCCCu),
        RouteRowName("the physical builder",route_engine_rows[row]));
 }
 /* A start byte at the byte count is a finished operation, not a refusal. */
 RouteReady(&d,&gfx,&ring);
 memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
 source.Address=ROUTE_MC_BASE+0x1000;source.Length=4096;
 destination.Address=ROUTE_MC_BASE+0x2000;destination.Length=4096;
 check(GfxPagingBuildPhysical(&d,&source,&destination,FALSE,64,0,buf,0,1u<<20,64,&written,&next)==
       STATUS_SUCCESS && !written && next==64,
       "the physical builder accepts a start byte at the end of the operation and writes nothing");
 check(GfxPagingBuildPhysical(&d,&source,&destination,FALSE,64,0,buf,0,1u<<20,0,&written,&next)==
       STATUS_SUCCESS && written && next==64,
       "the physical builder accepts two local endpoints of one page");

 /* The one-page copy builder. Its own page rule, its overlap rule and its staging rule. */
 {
  static const char* const page[]={
   "a DMA buffer that is not there","a source that is not there","a destination that is not there",
   "a zero byte count","progress that overflows the byte count",
   "a command offset that is not dword aligned","a command offset behind the paging buffer",
   "a source that leaves its own page","a destination that leaves its own page",
   "a source shorter than progress and byte count","a destination shorter than progress and byte count"};
  for(row=0;row<RTL_NUMBER_OF(page);row++) {
   const BC250_PAGING_ENDPOINT* src=&source;const BC250_PAGING_ENDPOINT* dst=&destination;
   ULONGLONG progress=0;ULONG bytes=64,command=0;PVOID buffer=buf;
   RouteReady(&d,&gfx,&ring);
   memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
   source.Address=ROUTE_MC_BASE+0x1000;source.Length=8192;
   destination.Address=ROUTE_MC_BASE+0x3000;destination.Length=8192;
   switch(row) {
    case 0:buffer=NULL;break;
    case 1:src=NULL;break;
    case 2:dst=NULL;break;
    case 3:bytes=0;break;
    case 4:progress=MAXULONGLONG-32;break;
    case 5:command=2;break;
    case 6:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
    case 7:source.Address=ROUTE_MC_BASE+0x1000+4064;break;
    case 8:destination.Address=ROUTE_MC_BASE+0x3000+4064;break;
    case 9:source.Length=32;break;
    default:destination.Length=32;break;
   }
   memset(buf,0xCC,sizeof(buf));
   status=GfxPagingBuildCopyPageEx(&d,src,dst,progress,bytes,FALSE,buffer,command,1u<<20,&written,&slice);
   check(status==STATUS_INVALID_PARAMETER && !written && !slice.Bytes &&
         all_pattern(buf,256,0xCCCCCCCCu),RouteRowName("the one-page copy builder",page[row]));
  }
  for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
   RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);
   memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
   source.Address=ROUTE_MC_BASE+0x1000;source.Length=8192;
   destination.Address=ROUTE_MC_BASE+0x3000;destination.Length=8192;
   memset(buf,0xCC,sizeof(buf));
   status=GfxPagingBuildCopyPageEx(&d,&source,&destination,0,64,FALSE,buf,0,1u<<20,&written,&slice);
   check(status==STATUS_INVALID_PARAMETER && !written && !slice.Bytes &&
         all_pattern(buf,256,0xCCCCCCCCu),
         RouteRowName("the one-page copy builder",route_engine_rows[row]));
  }
  /* Two local pages that overlap, with the higher address as the source. The builder must still copy
   * through the staging page, so the published command count is the one of a staged copy. */
  RouteReady(&d,&gfx,&ring);
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  destination.Address=ROUTE_MC_BASE+0x5000;destination.Length=4096;
  source.Address=ROUTE_MC_BASE+0x5020;source.Length=4096;
  check(GfxPagingBuildCopyPageEx(&d,&source,&destination,0,64,FALSE,buf,0,1u<<20,&written,&slice)==
        STATUS_SUCCESS && written>7 && slice.Bytes==64 &&
        slice.SourcePhysical==ROUTE_PHYSICAL_BASE+0x5020 &&
        slice.DestinationPhysical==ROUTE_PHYSICAL_BASE+0x5000,
        "a local overlap whose source lies above its destination still copies through staging");
  source.Address=ROUTE_MC_BASE+0x5000;destination.Address=ROUTE_MC_BASE+0x5020;
  check(GfxPagingBuildCopyPageEx(&d,&source,&destination,0,64,FALSE,buf,0,1u<<20,&written,&slice)==
        STATUS_SUCCESS && written>7,
        "a local overlap whose destination lies above its source copies through staging as well");
  source.Address=ROUTE_MC_BASE+0x5000;destination.Address=ROUTE_MC_BASE+0x6000;
  check(GfxPagingBuildCopyPageEx(&d,&source,&destination,0,64,FALSE,buf,0,1u<<20,&written,&slice)==
        STATUS_SUCCESS && written==7,
        "two local pages that do not overlap copy directly");
  /* The virtual one-page builder owns the two overflow clauses of its own root path. */
  for(row=0;row<3;row++) {
   RouteReady(&d,&gfx,&ring);memset(buf,0xCC,sizeof(buf));
   status=GfxPagingBuildVirtualCopyPage(&d,row==0?0:4096,row==1?MAXULONGLONG-32:0,
                                        row==2?MAXULONGLONG-32:0,64,FALSE,buf,0,1u<<20,&written,&slice);
   check(status==STATUS_INVALID_PARAMETER && !written && !slice.Bytes &&
         all_pattern(buf,256,0xCCCCCCCCu),
         RouteRowName("the virtual one-page copy builder",
                      row==0?"a zero root":row==1?"a source that overflows its own byte count"
                                                :"a destination that overflows its own byte count"));
  }
 }
 check(!flush_lock_depth && !flush_region_depth,"physical and one-page rows balance the lifetime lock");
}

/* The graph builder of a virtual operation. Its own refusals, and the identities it compares with the
 * staging page: the staging page is named by its MC address, and the comparison needs the physical one. */
static void case_virtual_graph_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 __declspec(align(8)) u32 buf[1024];ULONG written;unsigned nextResume;NTSTATUS status;unsigned row,i;
 static const char* const rows[]={
  "a zero root","a DMA buffer that is not there","a zero byte count",
  "a command offset that is not dword aligned","a command offset behind the paging buffer",
  "a byte count above the page count a graph can hold",
  "a source and a destination with different page offsets",
  "a source that overflows its own byte count","a destination that overflows its own byte count",
  "a GART window that is not ready","a staging page below one page",
  "a staging page below the MC base of VRAM","a staging page that overflows the physical base of VRAM"};
 static const char* const domain[]={
  "a source page in local memory","a destination page in local memory"};
 static const char* const scratch[]={
  "a source page that is the staging page","a destination page that is the staging page"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  ULONGLONG root=4096,source=16*4096,destination=19*4096,bytes=12288;
  ULONG command=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;
  for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                   virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
  switch(row) {
   case 0:root=0;break;
   case 1:buffer=NULL;break;
   case 2:bytes=0;break;
   case 3:command=2;break;
   case 4:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
   case 5:bytes=(ULONGLONG)0x0aaaaaaau*4096;break;
   case 6:destination=19*4096+64;break;
   case 7:source=MAXULONGLONG-32;destination=19*4096+4064;bytes=64;break;
   case 8:destination=MAXULONGLONG-32;source=16*4096+4064;bytes=64;break;
   case 9:gfx.PagingWindowReady=0;break;
   case 10:gfx.PagingCopyStaging.size=PAGE_SIZE-1;break;
   case 11:gfx.PagingCopyStaging.mc=ROUTE_MC_BASE-4096;break;
   default:gfx.PagingCopyStaging.mc=MAXULONGLONG-1023;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildVirtualPageGraph(&d,root,source,destination,bytes,buffer,command,1u<<20,
                                        1u<<20,0,&written,&nextResume);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !written && !nextResume &&
        all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the virtual graph builder",rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
  RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);virtual_graph_map=1;virtual_graph_local_mask=0;
  for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                   virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildVirtualPageGraph(&d,4096,16*4096,19*4096,12288,buf,0,1u<<20,1u<<20,0,
                                        &written,&nextResume);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !written && !nextResume &&
        all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the virtual graph builder",route_engine_rows[row]));
 }
 /* A graph of a virtual operation publishes only pages of system memory. One page of local memory on
  * either side is enough to refuse, and the answer says that the operation is not supported. */
 for(row=0;row<RTL_NUMBER_OF(domain);row++) {
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;
  virtual_graph_local_mask=row?(1u<<3):1u;
  for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                   virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
  virtual_graph_pages[row?3:0]=ROUTE_PHYSICAL_BASE+0x10000;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildVirtualPageGraph(&d,4096,16*4096,19*4096,12288,buf,0,1u<<20,1u<<20,0,
                                        &written,&nextResume);
  virtual_graph_map=0;virtual_graph_local_mask=0;
  check(status==STATUS_NOT_SUPPORTED && !written && !nextResume &&
        all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the virtual graph builder",domain[row]));
 }
 /* The staging page carries the data of a cycle. A page of the graph that is the staging page would
  * lose that data, so the builder refuses it. The comparison moves the MC address of the staging page
  * to the physical base of VRAM; a swapped sign or a swapped order names another page. */
 for(row=0;row<RTL_NUMBER_OF(scratch);row++) {
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;
  for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                   virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
  virtual_graph_pages[row?3:0]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET;
  virtual_graph_pages[row?1:5]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildVirtualPageGraph(&d,4096,16*4096,19*4096,12288,buf,0,1u<<20,1u<<20,0,
                                        &written,&nextResume);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !written && !nextResume &&
        all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the virtual graph builder",scratch[row]));
 }
 /* The accepted graph, with the same pages one page away from the staging page. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;
 for(i=0;i<3;i++){virtual_graph_pages[i]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET+(ULONGLONG)(i+1)*4096;
                  virtual_graph_pages[3+i]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET+
                                           (ULONGLONG)((i+1)%3+1)*4096;}
 memset(buf,0xCC,sizeof(buf));
 status=GfxPagingBuildVirtualPageGraph(&d,4096,16*4096,19*4096,12288,buf,0,1u<<20,1u<<20,0,
                                       &written,&nextResume);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && written && nextResume==3,
       "the virtual graph builder accepts a cycle of three pages beside the staging page");
 check(!flush_lock_depth && !flush_region_depth,"virtual graph rows balance the lifetime lock");
}

/* The aperture builder, and the rule that decides how many PTEs one batch holds. The oracle of the
 * loop below states that rule from the budget of the ring, so a changed constant, a dropped alignment
 * of the budget or a changed cap gives another number of entries. */
static void case_aperture_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;struct amdgpu_bo bo;
 static struct {MDL mdl;PFN_NUMBER pages[520];} m;
 BC250_PAGING_APERTURE_OP op;
 u32 buf[2048];ULONG written,nextPage;NTSTATUS status;unsigned row,i,room;
 static const char* const rows[]={
  "a device that is not there","an operation that is not there","a DMA buffer that is not there",
  "a command offset that is not dword aligned","a command offset behind the paging buffer",
  "a first page and a page count outside the advertised aperture",
  "a start page behind the page count","a map without an MDL",
  "an MDL whose byte offset is a whole page","an MDL without one described byte",
  "an MDL offset at the end of the MDL","a page count that leaves the MDL",
  "an unmap whose dummy page has bits outside the DMA address mask"};
 static const char* const live[]={
  "a GART table that is not there","a GART table at another address",
  "an aperture at another MC address","an aperture of another size"};
 memset(&bo,0,sizeof(bo));bo.gpu_addr=0x400000000ull;
 for(row=0;row<RTL_NUMBER_OF(rows)+1;row++) {
  BC250_PAGING_APERTURE_OP* argument;BC250_DEVICE* device;ULONG command=0,start=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);device=&d;argument=&op;
  g_adev.gmc.gart_start=0x300000000ull;g_adev.gmc.gart_size=512ull<<20;
  memset(&bo,0,sizeof(bo));bo.gpu_addr=0x400000000ull;
  g_adev.gart.bo=&bo;g_adev.gart.table_size=1ull<<20;
  check(PagingApertureInit(g_adev.gmc.gart_start,g_adev.gmc.gart_size,bo.gpu_addr,
        g_adev.gart.table_size,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"aperture row geometry");
  m.mdl.ByteOffset=0;m.mdl.ByteCount=520*4096;
  for(i=0;i<520;i++)m.pages[i]=0x12300+i*17;
  memset(&op,0,sizeof(op));op.Mdl=&m.mdl;op.FirstPage=13;op.PageCount=12;op.MdlOffset=1;
  switch(row) {
   case 0:device=NULL;break;
   case 1:argument=NULL;break;
   case 2:buffer=NULL;break;
   case 3:command=2;break;
   case 4:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
   case 5:op.FirstPage=65536;break;
   case 6:start=13;break;
   case 7:op.Mdl=NULL;break;
   case 8:m.mdl.ByteOffset=4096;break;
   case 9:m.mdl.ByteCount=0;break;
   case 10:op.MdlOffset=520;break;
   case 11:op.PageCount=520;break;
   case 12:op.Unmap=1;op.Mdl=NULL;op.DummyPhysical=1ull<<60;break;
   default:d.Profile=NULL;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildAperture(device,argument,start,buffer,command,sizeof(buf),&written,&nextPage);
  check(status==(row==RTL_NUMBER_OF(rows)?STATUS_NOT_SUPPORTED:STATUS_INVALID_PARAMETER) &&
        !written && nextPage==start && all_pattern(buf,2048,0xCCCCCCCCu),
        RouteRowName("the aperture builder",
                     row==RTL_NUMBER_OF(rows)?"a profile without the memory interface of this board"
                                             :rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(route_engine_rows);row++) {
  RouteReady(&d,&gfx,&ring);RouteEngineRow(&d,&gfx,row);
  check(PagingApertureInit(g_adev.gmc.gart_start,g_adev.gmc.gart_size,bo.gpu_addr,
        g_adev.gart.table_size,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"aperture engine row geometry");
  memset(&op,0,sizeof(op));op.Mdl=&m.mdl;op.FirstPage=13;op.PageCount=12;op.MdlOffset=1;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildAperture(&d,&op,0,buf,0,sizeof(buf),&written,&nextPage);
  check(status==STATUS_DEVICE_NOT_READY && !written && !nextPage &&
        all_pattern(buf,2048,0xCCCCCCCCu),RouteRowName("the aperture builder",route_engine_rows[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(live);row++) {
  RouteReady(&d,&gfx,&ring);
  check(PagingApertureInit(g_adev.gmc.gart_start,g_adev.gmc.gart_size,bo.gpu_addr,
        g_adev.gart.table_size,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"aperture live row geometry");
  if(row==0)g_adev.gart.bo=NULL;
  else if(row==1)d.WddmAperture.table+=8;
  else if(row==2)d.WddmAperture.mc+=4096;
  else d.WddmAperture.bytes+=4096;
  memset(&op,0,sizeof(op));op.Mdl=&m.mdl;op.FirstPage=13;op.PageCount=12;op.MdlOffset=1;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildAperture(&d,&op,0,buf,0,sizeof(buf),&written,&nextPage);
  g_adev.gart.bo=&bo;
  check(status==STATUS_INVALID_PARAMETER && !written && !nextPage &&
        all_pattern(buf,2048,0xCCCCCCCCu),RouteRowName("the aperture builder",live[row]));
 }
 /* A start page at the page count is a finished operation, not a refusal. */
 RouteReady(&d,&gfx,&ring);
 check(PagingApertureInit(g_adev.gmc.gart_start,g_adev.gmc.gart_size,bo.gpu_addr,
       g_adev.gart.table_size,PAGING_APERTURE_MIN_BYTES,&d.WddmAperture),"aperture boundary geometry");
 memset(&op,0,sizeof(op));op.Mdl=&m.mdl;op.FirstPage=13;op.PageCount=12;op.MdlOffset=1;
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildAperture(&d,&op,12,buf,0,sizeof(buf),&written,&nextPage)==STATUS_SUCCESS &&
       !written && nextPage==12 && all_pattern(buf,2048,0xCCCCCCCCu),
       "the aperture builder accepts a start page at the end of the operation and writes nothing");
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildAperture(&d,&op,0,buf,BC250_GFX_PAGING_BUFFER_BYTES,sizeof(buf),
       &written,&nextPage)==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written && !nextPage &&
       all_pattern(buf,2048,0xCCCCCCCCu),
       "the aperture builder reports no room for a command offset at the end of the buffer");
 /* A partial last page of an MDL is still one page of the description. */
 m.mdl.ByteCount=3*4096+1;op.MdlOffset=0;op.PageCount=4;
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildAperture(&d,&op,0,buf,0,sizeof(buf),&written,&nextPage)==STATUS_SUCCESS &&
       written && nextPage==4,
       "the aperture builder counts the partial last page of an MDL as one page");
 m.mdl.ByteCount=520*4096;op.MdlOffset=1;op.PageCount=12;
 /* The host snoop of the entries a batch writes. A map that asks for no coherence clears the flag,
  * because the caller owns those pages. An unmap writes the dummy page of the driver, which keeps the
  * cached-page default of the board whatever the request says. */
 memset(&op,0,sizeof(op));op.Unmap=1;op.DummyPhysical=0x98765000ull;op.FirstPage=13;op.PageCount=2;
 memset(buf,0xCC,sizeof(buf));
 check(GfxPagingBuildAperture(&d,&op,0,buf,0,sizeof(buf),&written,&nextPage)==STATUS_SUCCESS &&
       nextPage==2 && (((u64)buf[5]<<32|buf[4])&AMDGPU_PTE_ADDR_MASK)==0x98765000ull &&
       (buf[4]&(u32)AMDGPU_PTE_SNOOPED),
       "an unmap keeps the cached-page default of the dummy page");
 memset(&op,0,sizeof(op));op.Mdl=&m.mdl;op.FirstPage=13;op.PageCount=12;op.MdlOffset=1;
 /* The number of entries a batch holds, over the whole range of DMA room. */
 op.PageCount=519;
 for(room=0;room<=2300;room+=4) {
  unsigned budget=PagingStreamCapacity(room,0,BC250_GFX_PAGING_BUFFER_BYTES,ring.max_dw,
                  ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
  unsigned expected;
  budget&=~ring.funcs->align_mask;
  expected=budget<32u?0u:(budget-29u)/2u;
  if(expected>256u)expected=256u;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildAperture(&d,&op,0,buf,0,room,&written,&nextPage);
  check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && nextPage==expected &&
        (expected?written>0:(!written && all_pattern(buf,2048,0xCCCCCCCCu))),
        "an aperture batch publishes exactly the entries that its aligned ring budget holds");
 }
 g_adev.gart.bo=NULL;
 check(!flush_lock_depth && !flush_region_depth,"aperture rows balance the lifetime lock");
}

/* The graph builder of a physical operation. Its endpoints are MDLs or aperture ranges, never plain
 * local addresses: a graph of local pages has no permutation to publish. */
static void case_page_graph_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 struct {MDL mdl;PFN_NUMBER pages[4];} first={{4*4096,0},{0x123,0x789,0x456,0xABC}};
 struct {MDL mdl;PFN_NUMBER pages[4];} second={{4*4096,0},{0xFED,0x987,0x654,0x321}};
 BC250_PAGING_ENDPOINT source,destination;
 __declspec(align(8)) u32 buf[1024];ULONG written;unsigned nextResume;NTSTATUS status;unsigned row;
 static const char* const rows[]={
  "a device that is not there","a source that is not there","a destination that is not there",
  "a DMA buffer that is not there","a zero byte count",
  "a command offset that is not dword aligned","a command offset behind the paging buffer",
  "a source that is a plain local address","a destination that is a plain local address",
  "a source shorter than the byte count","a destination shorter than the byte count"};
 for(row=0;row<RTL_NUMBER_OF(rows);row++) {
  const BC250_PAGING_ENDPOINT* src=&source;const BC250_PAGING_ENDPOINT* dst=&destination;
  BC250_DEVICE* device;ULONGLONG bytes=3*4096;ULONG command=0;PVOID buffer=buf;
  RouteReady(&d,&gfx,&ring);device=&d;
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Mdl=&first.mdl;source.Length=3*4096;
  destination.Mdl=&second.mdl;destination.Length=3*4096;
  switch(row) {
   case 0:device=NULL;break;
   case 1:src=NULL;break;
   case 2:dst=NULL;break;
   case 3:buffer=NULL;break;
   case 4:bytes=0;break;
   case 5:command=2;break;
   case 6:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
   case 7:source.Mdl=NULL;source.Address=ROUTE_MC_BASE+0x1000;break;
   case 8:destination.Mdl=NULL;destination.Address=ROUTE_MC_BASE+0x2000;break;
   case 9:source.Length=32;break;
   default:destination.Length=32;break;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildPageGraph(device,src,dst,bytes,buffer,command,1u<<20,1u<<20,0,
                                 &written,&nextResume);
  check(status==STATUS_INVALID_PARAMETER && !written && !nextResume &&
        all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the physical graph builder",rows[row]));
 }
 /* The accepted graph of this fixture: three source pages onto three other pages, so the plan is three
  * actions and no cycle. */
 {
  __declspec(align(8)) static unsigned char cost_storage[4096];
  PAGING_GRAPH_CAPTURE* c=NULL;SIZE_T needed;unsigned required=0,fresh,i;
  RouteReady(&d,&gfx,&ring);
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Mdl=&first.mdl;source.Length=3*4096;
  destination.Mdl=&second.mdl;destination.Length=3*4096;
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingBuildPageGraph(&d,&source,&destination,3*4096,buf,0,sizeof(buf),1u<<20,0,
                                 &written,&nextResume);
  check(status==STATUS_SUCCESS && written && nextResume==3,
        "the physical graph builder accepts three pages onto three other pages");
  /* One action of a graph is one page between a system page and the staging page. Its cost in dwords
   * is what the capture of a graph of the same shape publishes, on the same engine state. */
  virtual_graph_map=1;virtual_graph_local_mask=0;
  for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                   virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
  needed=GfxPagingCaptureStorageSize(16*4096,19*4096,12288);
  check(needed>0 && needed<=sizeof(cost_storage) &&
        GfxPagingCaptureVirtualGraphInPlace(&d,4096,16*4096,19*4096,12288,1u<<20,
                                           cost_storage,needed,&c)==STATUS_SUCCESS &&
        c && c->RequiredDwords,"a capture of the same shape publishes the cost of one action");
  virtual_graph_map=0;
  required=c?c->RequiredDwords:0;
  /* A permutation can need a whole cycle in one submission: the driver never leaves half a cycle in a
   * buffer that another job can see. A fresh buffer that holds fewer than three actions is therefore
   * not a bad request but an operation this route cannot carry out. */
  for(fresh=0;fresh<=4*3*required+64 && required;fresh+=4) {
   unsigned maxBudget=PagingStreamCapacity(fresh,0,BC250_GFX_PAGING_BUFFER_BYTES,ring.max_dw,
                      ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
   memset(buf,0xCC,sizeof(buf));
   status=GfxPagingBuildPageGraph(&d,&source,&destination,3*4096,buf,0,sizeof(buf),fresh,0,
                                  &written,&nextResume);
   check(maxBudget/required>=3u
          ? NT_SUCCESS(status)
          : (status==STATUS_NOT_SUPPORTED && !written && !nextResume &&
             all_pattern(buf,1024,0xCCCCCCCCu)),
         "a physical graph starts only when a fresh buffer holds three actions of one cycle");
  }
 }
 /* The disjointness classifier of two physical ranges. It reads each side through its own identity
  * helper, and both helpers must name the same physical page for the same local MC address: a base
  * that one of them leaves out moves one side away from the other and changes the verdict. */
 {
  BOOLEAN disjoint;
  RouteReady(&d,&gfx,&ring);
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Address=ROUTE_MC_BASE+0x10000;source.Length=3*4096;
  destination.Address=ROUTE_MC_BASE+0x12000;destination.Length=3*4096;
  disjoint=TRUE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,3*4096,&disjoint)==STATUS_SUCCESS && !disjoint,
        "two local ranges that share a page are not disjoint");
  destination.Address=ROUTE_MC_BASE+0x20000;
  disjoint=FALSE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,3*4096,&disjoint)==STATUS_SUCCESS && disjoint,
        "two local ranges that share no page are disjoint");
  /* A caller that gets a refusal must not read an answer of an earlier call out of its variable. */
  disjoint=TRUE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,0,&disjoint)==STATUS_INVALID_PARAMETER &&
        !disjoint,"a refused disjointness check clears the answer of the caller");
  /* The live caller hands this check two MDL ranges. An endpoint that carries an MDL is read through
   * the MDL, so the address field of such an endpoint says nothing. */
  memset(&source,0,sizeof(source));memset(&destination,0,sizeof(destination));
  source.Mdl=&first.mdl;source.Length=3*4096;source.Address=ROUTE_MC_BASE+0x40000;
  destination.Mdl=&second.mdl;destination.Length=3*4096;destination.Address=ROUTE_MC_BASE+0x40000;
  disjoint=FALSE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,3*4096,&disjoint)==STATUS_SUCCESS && disjoint,
        "two MDL ranges on separate pages are disjoint whatever their address fields hold");
  destination.Mdl=&first.mdl;
  disjoint=TRUE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,3*4096,&disjoint)==STATUS_SUCCESS && !disjoint,
        "an MDL range against itself is not disjoint");
  /* The check resolves both sides through the aperture of the route, so it answers only while that
   * aperture is up. */
  gfx.PagingWindowReady=0;disjoint=TRUE;
  check(GfxPagingCheckDisjoint(&d,&source,&destination,3*4096,&disjoint)==STATUS_INVALID_PARAMETER &&
        !disjoint,"the disjointness check refuses while the aperture of the route is down");
  gfx.PagingWindowReady=1;
 }
 check(!flush_lock_depth && !flush_region_depth,"physical graph rows balance the lifetime lock");
}

__declspec(align(8)) static unsigned char route_capture_storage[16384];

static void RouteGraphPages(void)
{
 unsigned i;
 for(i=0;i<3;i++){virtual_graph_pages[i]=0x55550000ull+(ULONGLONG)i*4096;
                  virtual_graph_pages[3+i]=0x55550000ull+(ULONGLONG)((i+1)%3)*4096;}
}

/* The capture promises that the workspace of the planner and the identities that must outlive it are
 * disjoint, and that all of them lie inside the storage the caller handed in. Read that from the
 * pointers the capture published, so a changed offset or a changed workspace size breaks this check. */
static void RouteCaptureLayout(const PAGING_GRAPH_CAPTURE* Capture,SIZE_T Bytes)
{
 const unsigned char* begin=(const unsigned char*)Capture;
 const unsigned char* body=begin+sizeof(*Capture);
 check((const unsigned char*)Capture->Readers==body &&
       Capture->Writer==Capture->Readers+(SIZE_T)Capture->PageCount*2 &&
       Capture->Queue==Capture->Writer+(SIZE_T)Capture->PageCount*2 &&
       Capture->Forward==Capture->Queue+(SIZE_T)Capture->PageCount*2 &&
       (const unsigned char*)Capture->Moves==
        (const unsigned char*)(Capture->Forward+(SIZE_T)Capture->PageCount*2),
       "the planner arrays of a capture follow each other behind its header");
 check(Capture->SourceIndex==(unsigned*)(Capture->Pages+(SIZE_T)Capture->PageCount*2) &&
       Capture->DestinationIndex==Capture->SourceIndex+Capture->PageCount &&
       Capture->SystemPages==(unsigned char*)(Capture->DestinationIndex+Capture->PageCount)+
                             (SIZE_T)Capture->PageCount*2,
       "the retained arrays of a capture follow each other behind its workspace");
 check((const unsigned char*)(Capture->Moves+(SIZE_T)Capture->PageCount*3)<=
        (const unsigned char*)Capture->Pages &&
       (const unsigned char*)Capture->Pages>=body &&
       Capture->SystemPages+Capture->Identities<=begin+Bytes,
       "the planner workspace and the retained identities are disjoint inside the storage");
}

static void case_capture_rows(void)
{
 BC250_DEVICE d;BC250_GFX gfx;struct amdgpu_ring ring;
 PAGING_GRAPH_CAPTURE* c;PAGING_GRAPH_BATCH batch;BC250_PAGING_COPY_SLICE slice;
 __declspec(align(8)) u32 buf[1024];ULONG written;ULONGLONG next;
 unsigned nextBand,nextAction,row;NTSTATUS status;SIZE_T needed;
 const ULONGLONG root=4096,source=16*4096,destination=19*4096,bytes=12288;
 static const char* const allocating[]={
  "a device that is not there","a zero root","a zero byte count"};
 static const char* const inplace[]={
  "a device that is not there","a zero root","a zero byte count",
  "storage that is not there","storage shorter than the size it asked for",
  "storage one byte off an eight-byte boundary","storage two bytes off an eight-byte boundary"};
 static const char* const engine[]={
  "a device without graphics state","an engine that is not ready","a ring that is not there",
  "a device pointer that is not there","a staging page below one page",
  "a staging page below the MC base of VRAM",
  "a staging page that overflows the physical base of VRAM"};
 static const char* const retained[]={
  "a device without graphics state","an engine that is not ready","a ring that is not there",
  "a device pointer that is not there","a staging page below one page",
  "a staging page that is not the one of the capture",
  "an MC base of VRAM that is not the one of the capture",
  "a physical base of VRAM that is not the one of the capture"};

 check(!GfxPagingCaptureStorageSize(0,0,0),"the capture size refuses a zero byte count");
 check(!GfxPagingCaptureStorageSize(MAXULONGLONG,0,1),
       "the capture size refuses a source that overflows its own byte count");
 check(!GfxPagingCaptureStorageSize(0,MAXULONGLONG,1),
       "the capture size refuses a destination that overflows its own byte count");
 check(!GfxPagingCaptureStorageSize(0,0,(ULONGLONG)0x0aaaaaaau*4096),
       "the capture size refuses more pages than one graph can hold");
 check(GfxPagingCaptureStorageSize(0,0,1)>sizeof(PAGING_GRAPH_CAPTURE),
       "the capture size of one byte holds the header and one page of arrays");
 check(GfxPagingCaptureStorageSize(MAXULONGLONG-4096,0,4096)>0,
       "the capture size accepts a source that ends at the top of the address space");
 check(GfxPagingCaptureStorageSize(0,MAXULONGLONG-4096,4096)>0,
       "the capture size accepts a destination that ends at the top of the address space");
 check(GfxPagingCaptureStorageSize(0,0,(ULONGLONG)0x0aaaaaa9u*4096)>0,
       "the capture size accepts the largest graph it can hold");

 for(row=0;row<RTL_NUMBER_OF(allocating);row++) {
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
  status=GfxPagingCaptureVirtualGraph(row==0?NULL:&d,row==1?0:root,source,destination,
                                      row==2?0:bytes,1u<<20,&c);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !c,
        RouteRowName("the allocating capture",allocating[row]));
 }

 needed=GfxPagingCaptureStorageSize(source,destination,bytes);
 check(needed>0 && needed+8<=sizeof(route_capture_storage),
       "the storage of the capture rows holds one capture of three pages");
 for(row=0;row<RTL_NUMBER_OF(inplace);row++) {
  PVOID storage=route_capture_storage;SIZE_T given=needed;
  BC250_DEVICE* device=&d;ULONGLONG rootValue=root,byteCount=bytes;
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
  switch(row) {
   case 0:device=NULL;break;
   case 1:rootValue=0;break;
   case 2:byteCount=0;break;
   case 3:storage=NULL;break;
   case 4:given=needed-1;break;
   case 5:storage=route_capture_storage+1;break;
   default:storage=route_capture_storage+2;break;
  }
  status=GfxPagingCaptureVirtualGraphInPlace(device,rootValue,source,destination,byteCount,1u<<20,
                                             storage,given,&c);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !c,RouteRowName("the in-place capture",inplace[row]));
 }
 for(row=0;row<RTL_NUMBER_OF(engine);row++) {
  RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
  if(row<4)RouteEngineRow(&d,&gfx,row);
  else if(row==4)gfx.PagingCopyStaging.size=PAGE_SIZE-1;
  else if(row==5)gfx.PagingCopyStaging.mc=ROUTE_MC_BASE-4096;
  else gfx.PagingCopyStaging.mc=MAXULONGLONG-1023;
  status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination,bytes,1u<<20,
                                             route_capture_storage,needed,&c);
  virtual_graph_map=0;
  check(status==STATUS_INVALID_PARAMETER && !c,RouteRowName("the in-place capture",engine[row]));
 }

 /* The accepted capture. Its storage is poisoned first, so the clearing it does is visible. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
 memset(route_capture_storage,0xA5,sizeof(route_capture_storage));
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination,bytes,1u<<20,
                                            route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c==(PAGING_GRAPH_CAPTURE*)route_capture_storage &&
       c->PageCount==3 && c->Identities==3 && !c->Linear && c->BandCount &&
       c->ScratchMc==ROUTE_MC_BASE+ROUTE_STAGING_OFFSET && c->VramMcBase==ROUTE_MC_BASE &&
       c->VramPhysical==ROUTE_PHYSICAL_BASE,
       "the in-place capture accepts a cycle of three pages and retains both bases of VRAM");
 if(c) {
  RouteCaptureLayout(c,needed);
  check(route_capture_storage[needed-1]==0,"the in-place capture clears the whole storage it was given");
  check(route_capture_storage[needed]==0xA5,"the in-place capture clears nothing behind its storage");

  /* The planner of a captured graph. A band at the end of the graph is a finished plan, not a refusal. */
  for(row=0;row<3;row++) {
   unsigned band=row==1?c->BandCount+1:row==2?c->BandCount:0;
   unsigned action=row==2?1:0;
   memset(&batch,0xCD,sizeof(batch));nextBand=nextAction=0xEE;
   check(GfxPagingPlanCapturedGraph(row?c:NULL,band,action,16,&batch,&nextBand,&nextAction)==
         PagingPermutationInvalid && !batch.Count && nextBand==band && nextAction==action,
         RouteRowName("the captured graph planner",
                      row==0?"a capture that is not there":row==1?"a band behind the graph"
                                                                :"an action inside the band behind the graph"));
  }
  check(GfxPagingPlanCapturedGraph(c,c->BandCount,0,16,&batch,&nextBand,&nextAction)==
        PagingPermutationDone && !batch.Count,
        "the captured graph planner accepts the band at the end of the graph and reports a finished plan");

  /* The builder of a captured batch. Its own arguments, then the engine state and the two bases of VRAM
   * that the capture holds: each of them alone must stop the batch. */
  for(row=0;row<6;row++) {
   PVOID buffer=buf;ULONG command=0;BC250_DEVICE* device=&d;PAGING_GRAPH_CAPTURE* capture=c;
   unsigned requiredBefore=c->RequiredDwords;
   switch(row) {
    case 0:device=NULL;break;
    case 1:capture=NULL;break;
    case 2:buffer=NULL;break;
    case 3:command=2;break;
    case 4:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
    default:c->RequiredDwords=0;break;
   }
   memset(buf,0xCC,sizeof(buf));memset(&batch,0xCD,sizeof(batch));
   status=GfxPagingEmitCapturedGraph(device,capture,0,0,buffer,command,1u<<20,1u<<20,&written,
                                     &batch,&nextBand,&nextAction);
   c->RequiredDwords=requiredBefore;
   check(status==STATUS_INVALID_PARAMETER && !written && !batch.Count &&
         all_pattern(buf,1024,0xCCCCCCCCu),
         RouteRowName("the captured batch builder",
                      row==0?"a device that is not there":row==1?"a capture that is not there":
                      row==2?"a DMA buffer that is not there":
                      row==3?"a command offset that is not dword aligned":
                      row==4?"a command offset behind the paging buffer"
                            :"a capture without a published packet cost"));
  }
  for(row=0;row<RTL_NUMBER_OF(retained);row++) {
   if(row<4)RouteEngineRow(&d,&gfx,row);
   else if(row==4)gfx.PagingCopyStaging.size=PAGE_SIZE-1;
   else if(row==5)gfx.PagingCopyStaging.mc=c->ScratchMc+4096;
   else if(row==6)d.VramMcBase=c->VramMcBase+4096;
   else d.VramPhysical.QuadPart=(long long)(c->VramPhysical+4096);
   memset(buf,0xCC,sizeof(buf));memset(&batch,0xCD,sizeof(batch));
   status=GfxPagingEmitCapturedGraph(&d,c,0,0,buf,0,1u<<20,1u<<20,&written,&batch,
                                     &nextBand,&nextAction);
   check(status==STATUS_INVALID_PARAMETER && !written && !batch.Count &&
         all_pattern(buf,1024,0xCCCCCCCCu),
         RouteRowName("the captured batch builder",retained[row]));
   d.Gfx=&gfx;gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
   gfx.PagingCopyStaging.mc=c->ScratchMc;gfx.PagingCopyStaging.size=4096;
   d.VramMcBase=c->VramMcBase;d.VramPhysical.QuadPart=(long long)c->VramPhysical;
  }
  memset(buf,0xCC,sizeof(buf));virtual_graph_map=1;
  status=GfxPagingEmitCapturedGraph(&d,c,0,0,buf,0,1u<<20,1u<<20,&written,&batch,
                                    &nextBand,&nextAction);
  virtual_graph_map=0;
  check(status==STATUS_SUCCESS && written && batch.Count,
        "the captured batch builder accepts the retained graph with both bases of VRAM unchanged");
  /* A command offset at the end of the paging buffer is a buffer without room, not a bad argument. */
  memset(buf,0xCC,sizeof(buf));virtual_graph_map=1;
  status=GfxPagingEmitCapturedGraph(&d,c,0,0,buf,BC250_GFX_PAGING_BUFFER_BYTES,1u<<20,1u<<20,
                                    &written,&batch,&nextBand,&nextAction);
  virtual_graph_map=0;
  check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written &&
        all_pattern(buf,1024,0xCCCCCCCCu),
        "the captured batch builder reports no room for a command offset at the end of the buffer");
  /* One whole cycle must fit in a fresh buffer before the first batch starts. */
  for(row=0;row<=64;row+=4) {
   unsigned fresh=PagingStreamCapacity(row,0,BC250_GFX_PAGING_BUFFER_BYTES,ring.max_dw,
                  ring.funcs->align_mask,bc250_sdma_fence_size(&ring,AMDGPU_FENCE_FLAG_INT));
   int enough=c->MaxAtomicMoves<=fresh/c->RequiredDwords;
   memset(buf,0xCC,sizeof(buf));virtual_graph_map=1;
   status=GfxPagingEmitCapturedGraph(&d,c,0,0,buf,0,1u<<20,row,&written,&batch,
                                     &nextBand,&nextAction);
   virtual_graph_map=0;
   check(enough?NT_SUCCESS(status)
               :(status==STATUS_INVALID_PARAMETER && !written &&
                 all_pattern(buf,1024,0xCCCCCCCCu)),
         "the captured batch builder starts only when a fresh buffer holds one whole cycle");
  }
 }

 /* The staging page of the engine decides three ways in the capture: it is at or above the MC base of
  * VRAM, its physical address does not overflow, and no page of the graph is the staging page. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
 gfx.PagingCopyStaging.mc=ROUTE_MC_BASE;
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination,bytes,1u<<20,
                                            route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c && c->ScratchMc==ROUTE_MC_BASE,
       "the in-place capture accepts a staging page at the MC base of VRAM");
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;RouteGraphPages();c=NULL;
 virtual_graph_pages[1]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET;
 virtual_graph_pages[3]=ROUTE_PHYSICAL_BASE+ROUTE_STAGING_OFFSET;
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination,bytes,1u<<20,
                                            route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status!=STATUS_SUCCESS && !c,
       RouteRowName("the in-place capture","a graph page that is the staging page of the engine"));

 /* One physical page has one access and cache domain. A capture that sees the same page once as
  * system memory and once as local memory has no proven alias policy for it, so the operation is not
  * supported. The page below lies inside modelled VRAM, so both views of it can resolve. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;RouteGraphPages();c=NULL;
 virtual_graph_local_mask=1u<<3;
 virtual_graph_pages[0]=ROUTE_PHYSICAL_BASE+0x10000;
 virtual_graph_pages[3]=ROUTE_PHYSICAL_BASE+0x10000;
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination,bytes,1u<<20,
                                            route_capture_storage,needed,&c);
 virtual_graph_map=0;virtual_graph_local_mask=0;
 check(status==STATUS_NOT_SUPPORTED && !c,
       RouteRowName("the in-place capture","one page in both access domains"));

 /* The two sides of a capture can need a different number of pages, because they start at different
  * page offsets. The normalizer is given two lists of the same length, so the shorter side is padded,
  * and the padding aliases the last real page of that side: the page its last slice reads. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;c=NULL;
 for(row=0;row<3;row++)virtual_graph_pages[row]=0x55550000ull+(ULONGLONG)row*4096;
 for(row=0;row<4;row++)virtual_graph_pages[3+row]=0x55560000ull+(ULONGLONG)row*4096;
 needed=GfxPagingCaptureStorageSize(source,destination+64,bytes);
 check(needed>0 && needed+8<=sizeof(route_capture_storage),
       "the storage of the capture rows holds one capture of four pages");
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination+64,bytes,1u<<20,
                                            route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c && c->SourcePageCount==3 && c->DestinationPageCount==4 &&
       c->PageCount==4 && c->SourceIndex[0]!=c->SourceIndex[2] &&
       c->SourceIndex[3]==c->SourceIndex[2],
       "the padding of the shorter side of a capture aliases the last real page of that side");

 /* A linear capture: the two sides have different page offsets, so the capture is a run of slices and
  * not a graph. The slice reader and the linear builder own their own refusals. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;c=NULL;
 for(row=0;row<3;row++){virtual_graph_pages[row]=0x55550000ull+(ULONGLONG)row*4096;
                        virtual_graph_pages[3+row]=0x55560000ull+(ULONGLONG)row*4096;}
 needed=GfxPagingCaptureStorageSize(source,destination+64,bytes-64);
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source,destination+64,bytes-64,1u<<20,
                                           route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c && c->Linear,
       "a capture of two sides with different page offsets is a run of slices");
 if(c) {
  unsigned sourcePages=c->SourcePageCount,destinationPages=c->DestinationPageCount;
  check(GfxPagingCapturedLinearSlice(c,0,&slice,&next) && slice.Bytes && next==slice.Bytes,
        "the slice reader accepts the start of a linear capture");
  memset(&slice,0xCD,sizeof(slice));next=0xEE;
  check(!GfxPagingCapturedLinearSlice(NULL,0,&slice,&next) && !slice.Bytes && !next,
        RouteRowName("the slice reader","a capture that is not there"));
  check(!GfxPagingCapturedLinearSlice(c,c->Owner.Bytes,&slice,&next) && !slice.Bytes,
        RouteRowName("the slice reader","progress at the end of the capture"));
  c->Linear=0;
  check(!GfxPagingCapturedLinearSlice(c,0,&slice,&next) && !slice.Bytes,
        RouteRowName("the slice reader","a capture that is not a run of slices"));
  c->Linear=1;c->SourcePageCount=0;
  check(!GfxPagingCapturedLinearSlice(c,0,&slice,&next) && !slice.Bytes,
        RouteRowName("the slice reader","a slice outside the source pages of the capture"));
  c->SourcePageCount=sourcePages;c->DestinationPageCount=0;
  check(!GfxPagingCapturedLinearSlice(c,0,&slice,&next) && !slice.Bytes,
        RouteRowName("the slice reader","a slice outside the destination pages of the capture"));
  /* Each page of each side is inside the pages the capture holds. One page fewer on either side and
   * the run has a slice that the reader must refuse. The direction of the run decides which one, so
   * walk the whole run instead of naming a position. */
  c->DestinationPageCount=destinationPages;
  {
   ULONGLONG walk;int refused;
   check(sourcePages>1 && destinationPages>1,"the linear rows hold more than one page a side");
   for(walk=0,refused=0;walk<c->Owner.Bytes;walk+=slice.Bytes?slice.Bytes:4096)
    if(!GfxPagingCapturedLinearSlice(c,walk,&slice,&next))refused=1;
   check(!refused,"the slice reader accepts every slice of the run that the capture holds");
   c->SourcePageCount=sourcePages-1;
   for(walk=0,refused=0;walk<c->Owner.Bytes;walk+=slice.Bytes?slice.Bytes:4096)
    if(!GfxPagingCapturedLinearSlice(c,walk,&slice,&next))refused=1;
   check(refused,RouteRowName("the slice reader","a run with one source page fewer"));
   c->SourcePageCount=sourcePages;c->DestinationPageCount=destinationPages-1;
   for(walk=0,refused=0;walk<c->Owner.Bytes;walk+=slice.Bytes?slice.Bytes:4096)
    if(!GfxPagingCapturedLinearSlice(c,walk,&slice,&next))refused=1;
   check(refused,RouteRowName("the slice reader","a run with one destination page fewer"));
   c->DestinationPageCount=destinationPages;
  }
  for(row=0;row<4;row++) {
   PVOID buffer=buf;ULONG command=0;BC250_DEVICE* device=&d;
   switch(row) {
    case 0:device=NULL;break;
    case 1:buffer=NULL;break;
    case 2:command=2;break;
    default:command=BC250_GFX_PAGING_BUFFER_BYTES+4;break;
   }
   memset(buf,0xCC,sizeof(buf));memset(&slice,0xCD,sizeof(slice));
   status=GfxPagingEmitCapturedLinear(device,c,buffer,command,1u<<20,&written,&slice,&next);
   check(status==STATUS_INVALID_PARAMETER && !written && !slice.Bytes &&
         all_pattern(buf,1024,0xCCCCCCCCu),
         RouteRowName("the linear builder",
                      row==0?"a device that is not there":row==1?"a DMA buffer that is not there":
                      row==2?"a command offset that is not dword aligned"
                            :"a command offset behind the paging buffer"));
  }
  for(row=0;row<RTL_NUMBER_OF(retained);row++) {
   if(row<4)RouteEngineRow(&d,&gfx,row);
   else if(row==4)gfx.PagingCopyStaging.size=PAGE_SIZE-1;
   else if(row==5)gfx.PagingCopyStaging.mc=c->ScratchMc+4096;
   else if(row==6)d.VramMcBase=c->VramMcBase+4096;
   else d.VramPhysical.QuadPart=(long long)(c->VramPhysical+4096);
   memset(buf,0xCC,sizeof(buf));memset(&slice,0xCD,sizeof(slice));
   status=GfxPagingEmitCapturedLinear(&d,c,buf,0,1u<<20,&written,&slice,&next);
   check(status==STATUS_INVALID_PARAMETER && !written && !slice.Bytes &&
         all_pattern(buf,1024,0xCCCCCCCCu),RouteRowName("the linear builder",retained[row]));
   d.Gfx=&gfx;gfx.PagingReady=1;gfx.PagingRing=&ring;gfx.PagingDevicePtr=&g_adev;
   gfx.PagingCopyStaging.mc=c->ScratchMc;gfx.PagingCopyStaging.size=4096;
   d.VramMcBase=c->VramMcBase;d.VramPhysical.QuadPart=(long long)c->VramPhysical;
  }
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingEmitCapturedLinear(&d,c,buf,0,1u<<20,&written,&slice,&next);
  check(status==STATUS_SUCCESS && written && slice.Bytes && next==slice.Bytes,
        "the linear builder accepts the retained run with both bases of VRAM unchanged");
  memset(buf,0xCC,sizeof(buf));
  status=GfxPagingEmitCapturedLinear(&d,c,buf,BC250_GFX_PAGING_BUFFER_BYTES,1u<<20,&written,
                                     &slice,&next);
  check(status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && !written &&
        all_pattern(buf,1024,0xCCCCCCCCu),
        "the linear builder reports no room for a command offset at the end of the buffer");
  c->Progress=c->Owner.Bytes;
  memset(buf,0xCC,sizeof(buf));memset(&slice,0xCD,sizeof(slice));
  check(GfxPagingEmitCapturedLinear(&d,c,buf,0,1u<<20,&written,&slice,&next)==
        STATUS_INVALID_PARAMETER && !written && !slice.Bytes && next==c->Owner.Bytes &&
        all_pattern(buf,1024,0xCCCCCCCCu),
        RouteRowName("the linear builder","a run that has no byte left"));
 }
 /* A slice is never longer than the bytes the run still asks for. A run of 100 bytes has one slice of
  * 100 bytes, although the page of each side holds much more room behind it. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;c=NULL;
 virtual_graph_pages[0]=0x55550000ull;virtual_graph_pages[3]=0x55560000ull;
 needed=GfxPagingCaptureStorageSize(source+64,destination,100);
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source+64,destination,100,1u<<20,
                                           route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c && c->Linear && c->Owner.Bytes==100 && !c->Backward,
       "a run of 100 bytes with different page offsets is one forward run of slices");
 if(c) {
  memset(&slice,0xCD,sizeof(slice));next=0xEE;
  check(GfxPagingCapturedLinearSlice(c,0,&slice,&next) && slice.Bytes==100 && next==100,
        "the only slice of a run of 100 bytes is 100 bytes long");
 }
 /* The same rule for a run that the capture walks backwards. There the reader steps the addresses back
  * by the length of the slice, so it must clamp the length to the bytes that are left before it steps,
  * not after. The offsets below make the first backward slice much longer than the whole run. */
 RouteReady(&d,&gfx,&ring);virtual_graph_map=1;virtual_graph_local_mask=0;c=NULL;
 virtual_graph_pages[0]=0x55550000ull;virtual_graph_pages[3]=0x55560000ull;
 needed=GfxPagingCaptureStorageSize(source+2048,destination+3000,100);
 status=GfxPagingCaptureVirtualGraphInPlace(&d,root,source+2048,destination+3000,100,1u<<20,
                                           route_capture_storage,needed,&c);
 virtual_graph_map=0;
 check(status==STATUS_SUCCESS && c && c->Linear && c->Backward,
       "a run of 100 bytes that ends at a higher page offset is one backward run of slices");
 if(c) {
  memset(&slice,0xCD,sizeof(slice));next=0xEE;
  check(GfxPagingCapturedLinearSlice(c,0,&slice,&next) && slice.Bytes==100 && next==100 &&
        slice.SourcePhysical==virtual_graph_pages[0]+2048 &&
        slice.DestinationPhysical==virtual_graph_pages[3]+3000,
        "a backward run of 100 bytes steps back by the bytes it moves");
 }
 check(!flush_lock_depth && !flush_region_depth,"capture rows balance the lifetime lock");
}
/* The endpoint check of the route. Every builder of a physical operation asks it before the first
 * batch can escape, so each boundary of each of its three kinds of endpoint needs one row. The table
 * below is data only: a row names the kind, the geometry and the answer the check must give. */
#define ROUTE_APERTURE_MC 0x300000000ull
#define ROUTE_APERTURE_BYTES (512ull<<20)
static void case_endpoint_rows(void)
{
 BC250_DEVICE d;
 static struct {MDL mdl;PFN_NUMBER pages[8];} m;
 BC250_PAGING_ENDPOINT e;unsigned row,i;
 static const struct {
  const char* name;
  unsigned char aperture,mdl,expected;
  ULONGLONG address,byteOffset,byteCount,firstPage,bytes,length,mcBase,vramLength;
 } table[]={
  {"the first byte of local VRAM",0,0,1,ROUTE_MC_BASE,0,0,0,1,0,0,0},
  {"one byte below local VRAM",0,0,0,ROUTE_MC_BASE-1,0,0,0,1,0,0,0},
  {"the last byte of local VRAM",0,0,1,ROUTE_MC_BASE+ROUTE_VRAM_BYTES-1,0,0,0,1,0,0,0},
  {"the first byte above local VRAM",0,0,0,ROUTE_MC_BASE+ROUTE_VRAM_BYTES,0,0,0,1,0,0,0},
  {"the whole of local VRAM",0,0,1,ROUTE_MC_BASE,0,0,0,ROUTE_VRAM_BYTES,0,0,0},
  {"one byte more than local VRAM",0,0,0,ROUTE_MC_BASE,0,0,0,ROUTE_VRAM_BYTES+1,0,0,0},
  {"a local range that ends one byte below the system marker",0,0,1,
   PAGING_SYSTEM_ADDRESS-0x4000,0,0,0,0x4000,0,PAGING_SYSTEM_ADDRESS-0x4000,0x4001},
  {"a local range that ends at the system marker",0,0,0,
   PAGING_SYSTEM_ADDRESS-0x4000,0,0,0,0x4001,0,PAGING_SYSTEM_ADDRESS-0x4000,0x4001},
  {"a byte count over the length of the endpoint",0,0,0,ROUTE_MC_BASE,0,0,0,4096,2048,0,0},
  {"a zero byte count",0,0,0,ROUTE_MC_BASE,0,0,0,0,4096,0,0},
  {"the first byte of the aperture",1,0,1,ROUTE_APERTURE_MC,0,0,0,1,0,0,0},
  {"one byte below the aperture",1,0,0,ROUTE_APERTURE_MC-1,0,0,0,1,0,0,0},
  {"the last byte of the aperture",1,0,1,ROUTE_APERTURE_MC+ROUTE_APERTURE_BYTES-1,0,0,0,1,0,0,0},
  {"the first byte above the aperture",1,0,0,ROUTE_APERTURE_MC+ROUTE_APERTURE_BYTES,0,0,0,1,0,0,0},
  {"the whole aperture",1,0,1,ROUTE_APERTURE_MC,0,0,0,ROUTE_APERTURE_BYTES,0,0,0},
  {"one byte more than the aperture",1,0,0,ROUTE_APERTURE_MC,0,0,0,ROUTE_APERTURE_BYTES+1,0,0,0},
  {"an aperture range that also carries an MDL",1,1,0,ROUTE_APERTURE_MC,0,4*4096,0,4096,0,0,0},
  {"the whole described part of an MDL",0,1,1,0,0,4*4096,0,4*4096,0,0,0},
  {"a first page at the end of the description of an MDL",0,1,0,0,0,4*4096,4,4096,0,0,0},
  {"a first page behind the description of an MDL",0,1,0,0,13,4096,2,4096,0,0,0},
  {"the last page of an MDL",0,1,1,0,0,4*4096,3,4096,0,0,0},
  {"one byte more than the last page of an MDL",0,1,0,0,0,4*4096,3,4097,0,0,0},
  {"a first page below the byte offset of an MDL",0,1,0,0,2048,4*4096,0,2048,0,0,0},
  {"an MDL whose byte offset is a whole page",0,1,0,0,4096,4096,1,4096,0,0,0},
  {"an MDL without one described byte",0,1,0,0,0,0,0,4096,0,0,0}};
 for(i=0;i<8;i++)m.pages[i]=0x1200+i;
 for(row=0;row<RTL_NUMBER_OF(table);row++) {
  memset(&d,0,sizeof(d));
  d.VramMcBase=table[row].mcBase?table[row].mcBase:ROUTE_MC_BASE;
  d.VramLength=table[row].vramLength?table[row].vramLength:ROUTE_VRAM_BYTES;
  d.WddmAperture.mc=ROUTE_APERTURE_MC;d.WddmAperture.bytes=ROUTE_APERTURE_BYTES;
  m.mdl.ByteOffset=(ULONG)table[row].byteOffset;m.mdl.ByteCount=(ULONG)table[row].byteCount;
  memset(&e,0,sizeof(e));
  e.Address=table[row].address;e.Aperture=table[row].aperture;
  e.Mdl=table[row].mdl?&m.mdl:NULL;e.FirstPage=(ULONG)table[row].firstPage;
  e.Length=table[row].length?table[row].length:(table[row].bytes?table[row].bytes:4096);
  check(GfxPagingEndpointValid(&d,&e,table[row].bytes)==(table[row].expected?TRUE:FALSE),
        RouteRowText(table[row].expected?"the endpoint check accepts":"the endpoint check refuses",
                     table[row].name));
 }
 memset(&d,0,sizeof(d));d.VramMcBase=ROUTE_MC_BASE;d.VramLength=ROUTE_VRAM_BYTES;
 check(!GfxPagingEndpointValid(&d,NULL,4096),
       RouteRowText("the endpoint check refuses","an endpoint that is not there"));
}
