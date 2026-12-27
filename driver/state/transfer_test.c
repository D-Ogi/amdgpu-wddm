/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "transfer.h"
static unsigned int checks,failures,fail_call,read_call;
static int empty;
static unsigned int final_record,final_cpu;
static unsigned int write_call,fail_write,releases,phase,put_count,cpu_present,cpu_value;
#define CHECK(x) do {++checks;if(!(x)){++failures;printf("FAIL %u: %s\n",__LINE__,#x);}}while(0)
static unsigned int Fetch(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *value,void *data,unsigned int capacity)
{
    unsigned int off=final_cpu;
    (void)context;(void)source;
    if(++read_call==fail_call) return AMDGPU_STATE_ACCESS;
    if(spec->kind==AMDGPU_STATE_VOLATILE) { CHECK(0);return AMDGPU_STATE_IO; }
    if(final_record && !strcmp(spec->path,"StopRecord") && !strcmp(spec->name,"BootId")) {
        if(capacity<4)return AMDGPU_STATE_BUFFER;
        value->type=4;value->bytes=4;memcpy(data,&final_record,4);return 0;
    }
    if(empty || strcmp(spec->name,"CpuTune")) return AMDGPU_STATE_ABSENT;
    if(capacity<4) return AMDGPU_STATE_BUFFER;
    value->type=4;value->bytes=4;memcpy(data,&off,4);return AMDGPU_STATE_OK;
}
static unsigned int Store(void *context,unsigned int operation,const AMDGPU_TRANSFER_HEADER *header,
    const AMDGPU_STATE_SPEC *spec,const AMDGPU_STATE_VALUE *value,const void *data)
{
    (void)context;(void)header;
    if(operation==AMDGPU_TRANSFER_RELEASE) { releases++;return 0; }
    if(++write_call==fail_write) return AMDGPU_STATE_IO;
    if(operation==AMDGPU_TRANSFER_BEGIN) { CHECK(phase==0);phase=operation; }
    else if(operation==AMDGPU_TRANSFER_PUT) {
        CHECK(phase==AMDGPU_TRANSFER_BEGIN);put_count++;
        CHECK(spec && spec->kind!=AMDGPU_STATE_VOLATILE);
        if(!strcmp(spec->name,"CpuTune")) {
            cpu_present=value->status==0;
            if(cpu_present) memcpy(&cpu_value,data,4);
        }
    } else {
        CHECK(operation==phase+1 || (phase==AMDGPU_TRANSFER_BEGIN && operation==AMDGPU_TRANSFER_FLUSH_DATA));
        phase=operation;
    }
    return 0;
}
static void ResetStore(void)
{ write_call=releases=phase=put_count=cpu_present=cpu_value=0; }
// A second way to write the document. The plan says what each value of the catalog is, Compose writes the file from
// it, and Capture, Check, Find, MergeFinal and Apply must agree with the plan in each byte.
typedef struct plan { unsigned int present,type,bytes,bad;unsigned char data[16]; } PLAN;
static PLAN plan[512];
static unsigned int seed=1,fault_index=~0u,fault_status;
static unsigned int Random(unsigned int n) { seed=seed*1103515245u+12345u;return (seed>>16)%n; }
static void Number(unsigned char *p,unsigned int v)
{ p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);p[2]=(unsigned char)(v>>16);p[3]=(unsigned char)(v>>24); }
static int Kept(unsigned int i) { return AmdgpuStateAt(i)->kind!=AMDGPU_STATE_VOLATILE; }
static unsigned int LastKept(void) { unsigned int i=AmdgpuStateCount();while(!Kept(--i)) {}return i; }
// The checksum of the format: FNV-1a over the document, with zeros in the place of the checksum.
static void Seal(unsigned char *p,unsigned int bytes)
{
    unsigned int i,sum=0x811c9dc5u;
    Number(p+28,0);for(i=0;i<bytes;i++)sum=(sum^p[i])*0x01000193u;Number(p+28,sum);
}
static unsigned int Compose(const AMDGPU_TRANSFER_HEADER *h,unsigned char *p)
{
    unsigned int i,used=sizeof(*h),count=0;
    memcpy(p,h,sizeof(*h));
    for(i=0;i<AmdgpuStateCount();i++)if(Kept(i)) {
        Number(p+used,i);Number(p+used+4,plan[i].present);Number(p+used+8,plan[i].type);Number(p+used+12,plan[i].bytes);
        memcpy(p+used+16,plan[i].data,plan[i].bytes);used+=16+plan[i].bytes;count++;
    }
    Number(p,AMDGPU_TRANSFER_MAGIC);Number(p+4,AMDGPU_TRANSFER_VERSION);Number(p+8,used);Number(p+12,count);
    Seal(p,used);return used;
}
static void Choose(unsigned int i,unsigned int bad)
{
    const AMDGPU_STATE_SPEC *s=AmdgpuStateAt(i);PLAN *q=&plan[i];unsigned int k;
    q->present=1;q->type=s->type;q->bad=bad;for(k=0;k<16;k++)q->data[k]=(unsigned char)Random(256);
    if(s->type==AMDGPU_STATE_DWORD) {
        q->bytes=4;Number(q->data,s->allowed_count?s->allowed[Random(s->allowed_count)]:Random(2)?s->min:s->max);
    } else if(s->type==AMDGPU_STATE_QWORD)q->bytes=8;
    else if(s->type==AMDGPU_STATE_BINARY)q->bytes=1+Random(16);
    else { memset(q->data+1,0,15);q->data[0]=(unsigned char)('A'+Random(26));q->bytes=s->type==AMDGPU_STATE_SZ?4:6; }
    if(bad)q->type=s->type==AMDGPU_STATE_BINARY?AMDGPU_STATE_DWORD:AMDGPU_STATE_BINARY;
}
static void NewPlan(unsigned int bad_in)
{
    unsigned int i;memset(plan,0,sizeof(plan));
    for(i=0;i<AmdgpuStateCount();i++)if(Kept(i) && Random(2))Choose(i,bad_in && !Random(bad_in));
}
// The reader of the plan. The value at fault_index gives fault_status and nothing else, also when that is OK. A value
// that is not there leaves junk in the type and in the length.
static unsigned int PlanFetch(void *context,unsigned int source,const AMDGPU_STATE_SPEC *spec,
    AMDGPU_STATE_VALUE *value,void *data,unsigned int capacity)
{
    unsigned int i=(unsigned int)(spec-AmdgpuStateAt(0));
    CHECK(context==plan && source==AMDGPU_STATE_OVERRIDE && Kept(i));
    if(i==fault_index)return fault_status;
    if(!plan[i].present) { value->type=AMDGPU_STATE_BINARY;value->bytes=~0u;return AMDGPU_STATE_ABSENT; }
    value->type=plan[i].type;value->bytes=plan[i].bytes;
    memcpy(data,plan[i].data,plan[i].bytes<capacity?plan[i].bytes:capacity);return AMDGPU_STATE_OK;
}
typedef struct sink { const unsigned char *document;unsigned int calls,fail_at,release,puts,groups,last; } SINK;
static unsigned int PlanStore(void *context,unsigned int operation,const AMDGPU_TRANSFER_HEADER *header,
    const AMDGPU_STATE_SPEC *spec,const AMDGPU_STATE_VALUE *value,const void *data)
{
    SINK *s=context;unsigned int i;
    CHECK(!memcmp(header,s->document,sizeof(*header)));
    CHECK(s->last==0?operation==AMDGPU_TRANSFER_BEGIN:operation==AMDGPU_TRANSFER_RELEASE || operation==s->last+1 ||
          (operation==AMDGPU_TRANSFER_PUT && s->last==AMDGPU_TRANSFER_PUT));
    CHECK(s->last!=AMDGPU_TRANSFER_RELEASE);s->last=operation;s->calls++;
    if(operation==AMDGPU_TRANSFER_PUT) {
        while(s->puts<AmdgpuStateCount() && !Kept(s->puts))s->puts++;
        i=s->puts++;CHECK(spec==AmdgpuStateAt(i) && value && data);if(spec!=AmdgpuStateAt(i) || !value || !data)return AMDGPU_STATE_IO;
        if(!plan[i].present && header->origin==AMDGPU_TRANSFER_LEGACY && spec->legacy_off)
            CHECK(value->status==0 && value->type==AMDGPU_STATE_DWORD && value->bytes==4 &&
                  value->source==AMDGPU_STATE_OVERRIDE && !memcmp(data,"\0\0\0\0",4));
        else if(!plan[i].present)
            CHECK(value->status==AMDGPU_STATE_ABSENT && !value->type && !value->bytes && value->source==AMDGPU_STATE_NONE);
        else CHECK(value->status==0 && value->type==plan[i].type && value->bytes==plan[i].bytes &&
                  value->source==AMDGPU_STATE_OVERRIDE && !memcmp(data,plan[i].data,value->bytes));
        CHECK(!value->os_error);
    } else CHECK(!spec && !value && !data);
    if(operation==AMDGPU_TRANSFER_RELEASE)return s->release;
    return s->calls==s->fail_at?AMDGPU_STATE_IO:AMDGPU_STATE_OK;
}
static unsigned int Apply(const unsigned char *p,unsigned int bytes,SINK *s,unsigned int fail_at,unsigned int release,unsigned int *failed)
{
    memset(s,0,sizeof(*s));s->document=p;s->fail_at=fail_at;s->release=release;s->groups=*failed=77;
    return AmdgpuTransferApply(p,bytes,PlanStore,s,&s->groups,failed);
}
// The plan decides the result: a wrong setting of a group turns the group off, and any other wrong value stops
// the transfer before its first write.
static void CheckApply(const unsigned char *p,unsigned int bytes,unsigned int count)
{
    SINK s;unsigned int i,failed,result,groups=0,stop=~0u;
    for(i=AmdgpuStateCount();i--;)if(plan[i].bad) {
        const AMDGPU_STATE_SPEC *spec=AmdgpuStateAt(i);
        if(spec->kind==AMDGPU_STATE_SETTING && spec->group!=AMDGPU_STATE_GROUP_NONE)groups|=1u<<spec->group;else stop=i;
    }
    result=Apply(p,bytes,&s,0,0,&failed);
    if(stop!=~0u)CHECK(result==AMDGPU_STATE_TYPE && failed==stop && !s.calls && !s.groups);
    else CHECK(!result && failed==~0u && s.groups==groups && s.calls==count+7 && s.last==AMDGPU_TRANSFER_RELEASE);
}
static void CheckDocuments(AMDGPU_TRANSFER_HEADER h,unsigned char *p,unsigned char *q)
{
    AMDGPU_TRANSFER_HEADER read;AMDGPU_STATE_VALUE v;const void *data;static PLAN before[512];
    unsigned int round,i,k,n,m,bytes,conflict,count=0;
    for(i=0;i<AmdgpuStateCount();i++)count+=Kept(i)!=0;
    for(round=0;round<300;round++) {
        unsigned int wrong=0,at=sizeof(h);
        h.origin=round&1?AMDGPU_TRANSFER_LEGACY:AMDGPU_TRANSFER_CURRENT;h.source_schema=round&1?1:AmdgpuStateSchema();
        h.source_generation[0]=(unsigned char)!(round&1);h.board_kind=round%3;h.board_record[87]=(unsigned char)(round%3==2);
        NewPlan(round%4==0?20:round%4==1?200:0);
        if(round%5==0)Choose(LastKept(),0);
        n=Compose(&h,p);memset(q,0xaa,n+16);bytes=1;
        CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,n,&bytes)==0 && bytes==n && !memcmp(p,q,n) && q[n]==0xaa);
        bytes=1;i=AmdgpuTransferCapture(&h,PlanFetch,plan,q,n-1,&bytes);
        CHECK((i==AMDGPU_STATE_BUFFER || i==AMDGPU_STATE_RANGE) && !bytes && !q[0] && !q[1] && !q[2] && !q[3]);
        CHECK(AmdgpuTransferCheck(p,n,&read)==0 && !memcmp(&read,p,sizeof(read)));
        for(i=0;i<=AmdgpuStateCount();i++) {
            unsigned int want=i==AmdgpuStateCount() || !Kept(i)?AMDGPU_STATE_UNKNOWN:plan[i].present?AMDGPU_STATE_OK:AMDGPU_STATE_ABSENT;
            memset(&v,0xaa,sizeof(v));data=p;
            wrong+=AmdgpuTransferFind(p,n,i,&v,&data)!=want || v.status!=want || v.os_error ||
                v.source!=(want?(unsigned)AMDGPU_STATE_NONE:(unsigned)AMDGPU_STATE_OVERRIDE);
            wrong+=want?v.type || v.bytes || data:v.type!=plan[i].type || v.bytes!=plan[i].bytes || data!=p+at+16;
            if(i<AmdgpuStateCount() && Kept(i))at+=16+plan[i].bytes;
        }
        CHECK(!wrong && at==n);
        CheckApply(p,n,count);
        // The driver has stopped: its records are new, and the settings are the same.
        memcpy(before,plan,sizeof(plan));
        for(i=0;i<AmdgpuStateCount();i++)if(AmdgpuStateAt(i)->kind==AMDGPU_STATE_RECORD) {
            memset(&plan[i],0,sizeof(plan[i]));if(Random(2))Choose(i,0);
        }
        m=Compose(&h,q+AMDGPU_TRANSFER_MAX_BYTES/2);bytes=conflict=1;
        CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,m,&bytes,&conflict)==0 && bytes==m && conflict==~0u &&
              !memcmp(q,q+AMDGPU_TRANSFER_MAX_BYTES/2,m));
        // One setting is not the same any more: it is new, gone, or has another type, length or content.
        do i=Random(AmdgpuStateCount()); while(AmdgpuStateAt(i)->kind!=AMDGPU_STATE_SETTING);
        if(!plan[i].present)Choose(i,0);
        else if((k=round%4)==0)memset(&plan[i],0,sizeof(plan[i]));
        else if(k==1)plan[i].type^=8;
        else if(k==2)plan[i].bytes--;
        else plan[i].data[plan[i].bytes-1]^=1;
        bytes=conflict=1;
        CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES/2,&bytes,&conflict)==AMDGPU_STATE_SCHEMA &&
              !bytes && conflict==i);
        memcpy(plan,before,sizeof(plan));
    }
}
// A room between two pages that nobody can read.
static unsigned char *Room(void)
{
    static unsigned char *room;DWORD old;
    if(!room) {
        room=VirtualAlloc(NULL,4096+AMDGPU_TRANSFER_MAX_BYTES+4096,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
        if(!room || !VirtualProtect(room,4096,PAGE_NOACCESS,&old) ||
           !VirtualProtect(room+4096+AMDGPU_TRANSFER_MAX_BYTES,4096,PAGE_NOACCESS,&old))exit(2);
        room+=4096;
    }
    return room;
}
// The same bytes at the end of the room and at its start: a reader that leaves them stops the test.
static const unsigned char *AtEnd(const void *data,unsigned int bytes)
{ unsigned char *p=Room()+AMDGPU_TRANSFER_MAX_BYTES-bytes;memcpy(p,data,bytes);return p; }
static const unsigned char *AtStart(const void *data,unsigned int bytes)
{ memcpy(Room(),data,bytes);return Room(); }
// A value that is too short for its type is refused before the first byte outside it is read, on either side.
static void CheckShortValues(void)
{
    static const unsigned int types[5]={AMDGPU_STATE_DWORD,AMDGPU_STATE_QWORD,AMDGPU_STATE_SZ,AMDGPU_STATE_MULTI_SZ,AMDGPU_STATE_BINARY};
    static const unsigned char nothing[8]={0};unsigned int t,bytes;AMDGPU_STATE_SPEC s;
    memset(&s,0,sizeof(s));s.max_bytes=8;s.max=~0u;
    for(t=0;t<5;t++)for(bytes=1;bytes<=8;bytes++) {
        // Zeros are a legal number, one empty string, an empty list of strings, and any bytes.
        unsigned int legal=t==0?bytes==4:t==1?bytes==8:t==2?bytes==2:t==3?bytes==4:1;
        unsigned int want=legal?AMDGPU_STATE_OK:AMDGPU_STATE_TYPE;
        s.type=types[t];
        CHECK(AmdgpuStateValidate(&s,s.type,AtEnd(nothing,bytes),bytes)==want);
        CHECK(AmdgpuStateValidate(&s,s.type,AtStart(nothing,bytes),bytes)==want);
    }
}
// Damage with a correct checksum: the structure itself must refuse it.
static void CheckDamage(AMDGPU_TRANSFER_HEADER h,unsigned char *p)
{
    unsigned int i,k,n,at,length,wrong=0;PLAN old;AMDGPU_TRANSFER_HEADER untouched;const AMDGPU_TRANSFER_HEADER start=h;
    static const unsigned int words[7]={0,4,8,12,16,20,24};
    h.origin=AMDGPU_TRANSFER_CURRENT;h.source_schema=AmdgpuStateSchema();h.source_generation[0]=1;
    NewPlan(0);Choose(LastKept(),0);n=Compose(&h,p);CHECK(AmdgpuTransferCheck(p,n,NULL)==0);
    CHECK(AmdgpuTransferCheck(NULL,n,NULL)==AMDGPU_STATE_SCHEMA);
    for(k=0;k<7;k++) { Compose(&h,p);p[words[k]]^=0x40;Seal(p,n);CHECK(AmdgpuTransferCheck(p,n,NULL)==AMDGPU_STATE_SCHEMA); }
    // The caller gets the header of a good document only.
    Compose(&h,p);p[12]^=1;Seal(p,n);untouched=start;
    CHECK(AmdgpuTransferCheck(p,n,&untouched)==AMDGPU_STATE_SCHEMA && !memcmp(&untouched,&start,sizeof(start)));
    for(i=0,at=sizeof(h);i<AmdgpuStateCount();i++)if(Kept(i)) {
        old=plan[i];
        for(k=0;k<7;k++) {
            unsigned int size;
            if(k==1 && !old.present)continue;
            if(k==2) { plan[i].present=1;plan[i].type=4;plan[i].bytes=0; }
            if(k==3) { memset(&plan[i],0,sizeof(old));plan[i].type=4; }
            if(k==4) { memset(&plan[i],0,sizeof(old));plan[i].bytes=4; }
            if(k==5) { if(AmdgpuStateAt(i)->max_bytes>15)continue;Choose(i,0);plan[i].bytes=AmdgpuStateAt(i)->max_bytes+1; }
            size=Compose(&h,p);
            if(k==0)p[at]^=1;
            if(k==1)p[at+4]=2;
            if(k==6)p[at+3]=0x80;
            Seal(p,size);wrong+=AmdgpuTransferCheck(p,size,NULL)!=AMDGPU_STATE_SCHEMA;plan[i]=old;
        }
        at+=16+old.bytes;
    }
    CHECK(!wrong);
    // A document that ends too early, first with the rest of the good one behind it, then with nothing.
    for(length=0;length<n;length++) {
        unsigned int want=AMDGPU_STATE_SCHEMA;
        Compose(&h,p);Number(p+8,length);
        for(i=0,at=sizeof(h);i<AmdgpuStateCount() && at<=length;i++)if(Kept(i)) {
            if(length-at<16) { want=AMDGPU_STATE_INCOMPLETE;break; }
            at+=16+plan[i].bytes;
        }
        Seal(p,length);wrong+=AmdgpuTransferCheck(p,length,NULL)!=want;
        wrong+=AmdgpuTransferCheck(AtEnd(p,length),length,NULL)!=want;
    }
    CHECK(!wrong);
    n=Compose(&h,p);memset(p+n,0,16);Number(p+8,n+16);Seal(p,n+16);CHECK(AmdgpuTransferCheck(p,n+16,NULL)==AMDGPU_STATE_SCHEMA);
    // A length above the limit is refused before the bytes that it promises are read.
    Compose(&h,p);Number(p+8,AMDGPU_TRANSFER_MAX_BYTES+1);
    CHECK(AmdgpuTransferCheck(AtEnd(p,sizeof(h)),AMDGPU_TRANSFER_MAX_BYTES+1,NULL)==AMDGPU_STATE_SCHEMA);
    // A header that is wrong is the answer, also when the document is cut as well.
    h.reserved[0]=1;Compose(&h,p);h.reserved[0]=0;Number(p+8,sizeof(h)+8);Seal(p,sizeof(h)+8);
    CHECK(AmdgpuTransferCheck(p,sizeof(h)+8,NULL)==AMDGPU_STATE_SCHEMA);
    // A first installation holds no value.
    h.origin=AMDGPU_TRANSFER_FRESH;h.source_schema=0;h.source_generation[0]=0;memset(h.source_version,0,32);
    n=Compose(&h,p);CHECK(AmdgpuTransferCheck(p,n,NULL)==AMDGPU_STATE_SCHEMA);
    memset(plan,0,sizeof(plan));n=Compose(&h,p);CHECK(AmdgpuTransferCheck(p,n,NULL)==0);
    // It has no source version. Bytes behind the empty text are not nothing.
    for(k=1;k<32;k++) {
        h.source_version[k]='1';Compose(&h,p);h.source_version[k]=0;
        CHECK(AmdgpuTransferCheck(p,n,NULL)==AMDGPU_STATE_SCHEMA);
    }
}
static int LegalVersion(const char v[32],int may_be_empty)
{
    char text[33];const char *p=text;size_t digits;int part;
    memcpy(text,v,32);text[32]=0;
    if(!text[0]) { for(part=0;part<32;part++)if(v[part])return 0;return may_be_empty; }
    for(part=0;part<4;part++) {
        digits=strspn(p,"0123456789");if(digits<1 || digits>5 || atoi(p)>65535)return 0;
        p+=digits;if(part<3 && *p++!='.')return 0;
    }
    for(;p<text+32;p++)if(*p)return 0;
    return 1;
}
static unsigned int Bind(const AMDGPU_TRANSFER_HEADER *h)
{ static const unsigned char other[16]={9};return AmdgpuTransferBind(h,h->device_hash,h->transaction,other,h->destination_version); }
static void CheckVersions(AMDGPU_TRANSFER_HEADER h)
{
    static const char letter[6]={0,'1','.','/',':','9'};
    static const char *const text[]={"0.0.0.0","65535.65535.65535.65535","65536.0.0.0","0.65536.0.0","0.0.65536.0","0.0.0.65536",
        "99999.0.0.0","00001.0.0.0","000001.0.0.0","0.0.0.000001","1.2.3.4.5","10.20.30.40","59999.6.7.8","1.2.3.4 "," 1.2.3.4","-1.2.3.4",
        "12345.12345.12345.12345","11111111111111111111111111111111","1.1.1.1.1.1.1.1.1.1.1.1.1.1.1.1"};
    unsigned int i,k,n,wrong=0,legal=0;
    for(i=0;i<sizeof(text)/sizeof(text[0]);i++)for(k=0;k<34;k++) {
        size_t length=strlen(text[i]);
        memset(h.destination_version,0,32);memcpy(h.destination_version,text[i],length<32?length:32);
        if(k<32 && k>length)h.destination_version[k]='1';
        wrong+=Bind(&h)!=(LegalVersion(h.destination_version,0)?0u:(unsigned)AMDGPU_STATE_SCHEMA);
    }
    CHECK(!wrong);
    for(i=0;i<6u*6*6*6*6*6*6*6;i++) {
        memset(h.destination_version,0,32);for(k=0,n=i;k<8;k++,n/=6)h.destination_version[k]=letter[n%6];
        k=(unsigned)LegalVersion(h.destination_version,0);legal+=k;wrong+=Bind(&h)!=(k?0u:(unsigned)AMDGPU_STATE_SCHEMA);
    }
    CHECK(!wrong && legal==16+4*32);
}
// The rules of the header, as a table: what each origin has and which boards it can name.
static void CheckHeaders(AMDGPU_TRANSFER_HEADER good)
{
    static const struct { unsigned int schema,generation,boards,no_device; } rule[6]={{0,0,0,0},{0,0,3,1},{1,0,7,0},{2,1,7,0},{2,1,1,0},{0,0,0,0}};
    unsigned int origin,board,schema,bits,end,wrong=0,legal=0;
    CHECK(AmdgpuStateSchema()==2);      // the table has the schemas of the contract
    for(end=0;end<2;end++)for(origin=0;origin<6;origin++)for(board=0;board<4;board++)for(schema=0;schema<4;schema++)for(bits=0;bits<512;bits++) {
        AMDGPU_TRANSFER_HEADER h=good;unsigned int b[9],i;int ok;
        for(i=0;i<9;i++)b[i]=bits>>i&1;
        h.origin=origin;h.board_kind=board;h.source_schema=schema;
        memset(h.transaction,0,16);memset(h.source_generation,0,16);memset(h.device_hash,0,32);memset(h.source_boot,0,16);
        memset(h.board_record,0,88);memset(h.reserved,0,32);if(!b[4])memset(h.source_version,0,32);
        h.transaction[end*15]=(unsigned char)b[0];h.source_boot[end*15]=(unsigned char)b[1];h.device_hash[end*31]=(unsigned char)b[2];
        h.source_generation[end*15]=(unsigned char)b[3];if(!b[5])h.destination_version[1]=0;
        h.board_record[end*87]=(unsigned char)b[6];h.reserved[end*7]=(unsigned char)b[7];if(b[8])h.catalog[end*63]^=1;
        ok=rule[origin].boards>>board&1 && schema==rule[origin].schema && b[3]==rule[origin].generation &&
            b[4]==(origin==AMDGPU_TRANSFER_FRESH?0u:1u) && (b[2] || (rule[origin].no_device && !board)) &&
            b[0] && b[1] && b[5] && (!b[6] || board==AMDGPU_BOARD_LEGACY) && !b[7] && !b[8];
        legal+=(unsigned)ok;wrong+=Bind(&h)!=(ok?0u:(unsigned)AMDGPU_STATE_SCHEMA);
    }
    CHECK(!wrong && legal==2*(3+4+4+1));
}
static void CheckArguments(AMDGPU_TRANSFER_HEADER h,unsigned char *p,unsigned char *q)
{
    unsigned char other[32],token[18];char version[32];unsigned int n,m,i,bytes,conflict,failed,result,wrong=0;SINK s;
    AMDGPU_STATE_VALUE v;const void *data;static const unsigned char want[17]={'W','I','N','B','O','O','T','2',0x5a,0xa5,0xc3,0x81,0,0,0,0,0xaa};
    memset(token,0xaa,sizeof(token));AmdgpuStateBootToken(0x81c3a55au,token);CHECK(!memcmp(token,want,17));
    // Bind compares each byte of what the caller expects.
    h.origin=AMDGPU_TRANSFER_LEGACY;h.source_schema=1;h.source_generation[0]=0;CHECK(Bind(&h)==0);
    CHECK(AmdgpuTransferBind(&h,AtEnd(h.device_hash,32),h.transaction,q,h.destination_version)==0);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,AtEnd(h.transaction,16),q,h.destination_version)==0);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,AtEnd(h.source_boot,16),h.destination_version)==AMDGPU_STATE_INCOMPLETE);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,q,
        (const char*)AtEnd(h.destination_version,(unsigned int)strlen(h.destination_version)+1))==0);
    for(i=0;i<32;i++) {
        memcpy(other,h.device_hash,32);other[i]^=1;
        CHECK(AmdgpuTransferBind(&h,other,h.transaction,q,h.destination_version)==AMDGPU_STATE_SCHEMA);
        if(i>=16)continue;
        memcpy(other,h.transaction,16);other[i]^=1;
        CHECK(AmdgpuTransferBind(&h,h.device_hash,other,q,h.destination_version)==AMDGPU_STATE_SCHEMA);
        memcpy(other,h.source_boot,16);CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,other,h.destination_version)==AMDGPU_STATE_INCOMPLETE);
        other[i]^=1;CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,other,h.destination_version)==0);
    }
    for(i=0;i<=strlen(h.destination_version);i++) {
        memcpy(version,h.destination_version,32);version[i]^=1;
        CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,q,version)==AMDGPU_STATE_SCHEMA);
        // The start of the version is another version, and so is a longer one.
        if(h.destination_version[i]) { version[i]=0;CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,q,version)==AMDGPU_STATE_SCHEMA); }
        else { version[i]='1';version[i+1]=0;CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,q,version)==AMDGPU_STATE_SCHEMA); }
    }
    CHECK(AmdgpuTransferBind(NULL,h.device_hash,h.transaction,q,h.destination_version)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferBind(&h,NULL,h.transaction,q,h.destination_version)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,NULL,q,h.destination_version)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,NULL,h.destination_version)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,q,NULL)==AMDGPU_STATE_INVALID_ARGUMENT);
    // Another origin has no restart to wait for.
    h.origin=AMDGPU_TRANSFER_CURRENT;h.source_schema=AmdgpuStateSchema();h.source_generation[0]=1;
    CHECK(AmdgpuTransferBind(&h,h.device_hash,h.transaction,h.source_boot,h.destination_version)==0);
    // Capture: the limits of the buffer, and lengths that a reader must not give.
    NewPlan(0);n=Compose(&h,p);i=LastKept();
    bytes=1;CHECK(AmdgpuTransferCapture(NULL,PlanFetch,plan,q,n,&bytes)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes);
    bytes=1;CHECK(AmdgpuTransferCapture(&h,NULL,plan,q,n,&bytes)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes);
    bytes=1;CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,NULL,n,&bytes)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes);
    bytes=1;CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,sizeof(h)-1,&bytes)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes);
    bytes=1;CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES+1,&bytes)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes);
    CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,n,NULL)==AMDGPU_STATE_INVALID_ARGUMENT);
    // A header that is wrong stops the capture before it writes into the buffer.
    memset(q,0xaa,n);h.reserved[0]=1;bytes=1;
    CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,n,&bytes)==AMDGPU_STATE_SCHEMA && !bytes);h.reserved[0]=0;
    for(m=0;m<n;m++)wrong+=q[m]!=0xaa;
    CHECK(!wrong);
    // Each room up to the right one, in front of a page that nobody can write: the reader gets just the room that is left.
    for(m=sizeof(h);m<=n;m++) {
        unsigned int k,at=sizeof(h),expected=AMDGPU_STATE_OK,named=~0u;
        for(k=0;k<AmdgpuStateCount() && !expected;k++)if(Kept(k)) {
            if(m-at<16)expected=AMDGPU_STATE_BUFFER;
            else if(plan[k].bytes>m-at-16) { expected=AMDGPU_STATE_RANGE;named=k; }
            else at+=16+plan[k].bytes;
        }
        bytes=1;wrong+=AmdgpuTransferCapture(&h,PlanFetch,plan,(void*)AtEnd(q,m),m,&bytes)!=expected || bytes!=(expected?0:n);
        bytes=conflict=1;wrong+=AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,(void*)AtEnd(q,m),m,&bytes,&conflict)!=expected ||
            bytes!=(expected?0:n) || conflict!=named;
    }
    CHECK(!wrong);
    for(m=0;m<AmdgpuStateCount();m++)if(Kept(m) && AmdgpuStateAt(m)->max_bytes<16) {
        PLAN old=plan[m];Choose(m,0);plan[m].bytes=0;
        CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_RANGE);
        plan[m].bytes=AmdgpuStateAt(m)->max_bytes+1;
        CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_RANGE);plan[m]=old;
    }
    // Find: no answer without a good document.
    memset(&v,0xaa,sizeof(v));data=p;p[n-1]^=1;
    CHECK(AmdgpuTransferFind(p,n,0,&v,&data)==AMDGPU_STATE_SCHEMA && v.status==AMDGPU_STATE_SCHEMA && !v.bytes && !data);p[n-1]^=1;
    CHECK(AmdgpuTransferFind(p,n,0,NULL,&data)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferFind(p,n,0,&v,NULL)==AMDGPU_STATE_INVALID_ARGUMENT);
    // Merge: a reader that fails names its value, and the output is not a document.
    for(m=0;m<AmdgpuStateCount();m++)if(Kept(m)) {
        fault_index=m;fault_status=AMDGPU_STATE_OK;bytes=1;      // it says OK and gives nothing
        CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_RANGE && !bytes);
        fault_status=AMDGPU_STATE_ACCESS;bytes=conflict=1;
        CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes,&conflict)==AMDGPU_STATE_ACCESS && !bytes && conflict==m);
    }
    fault_index=~0u;
    if(!plan[i].present)Choose(i,0);
    n=Compose(&h,p);bytes=conflict=1;
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,n-1,&bytes,&conflict)==AMDGPU_STATE_RANGE && !bytes && conflict==i);
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,n,NULL,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,n,&bytes,NULL)==AMDGPU_STATE_INVALID_ARGUMENT);
    bytes=conflict=1;CHECK(AmdgpuTransferMergeFinal(p,n,NULL,plan,q,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT && !bytes && conflict==~0u);
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,NULL,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT);
    // A wrong call is the answer, also when the document is damaged.
    CHECK(AmdgpuTransferMergeFinal(p,n-1,PlanFetch,plan,NULL,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferMergeFinal(p,n-1,NULL,plan,q,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,p,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT && !AmdgpuTransferCheck(p,n,NULL));
    // A good merge, and then the same document cut short: nothing of the first call answers for the second.
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,n,&bytes,&conflict)==AMDGPU_STATE_OK && bytes==n);
    bytes=conflict=1;CHECK(AmdgpuTransferMergeFinal(p,n-1,PlanFetch,plan,q,n,&bytes,&conflict)==AMDGPU_STATE_SCHEMA && !bytes && conflict==~0u);
    // Apply: each step can fail. The first error is the result, just a value names its index, and the store is released once.
    for(i=0,m=0;i<AmdgpuStateCount();i++)m+=Kept(i)!=0;
    for(i=1;i<=m+6;i++) {
        unsigned int k,left=i>1 && i<=m+1?i-1:0,index=~0u;
        for(k=0;left;k++)if(Kept(k) && !--left)index=k;
        result=Apply(p,n,&s,i,AMDGPU_STATE_ACCESS,&failed);
        CHECK(result==AMDGPU_STATE_IO && failed==index && s.calls==i+1 && s.last==AMDGPU_TRANSFER_RELEASE);
    }
    CHECK(Apply(p,n,&s,0,AMDGPU_STATE_ACCESS,&failed)==AMDGPU_STATE_ACCESS && failed==~0u && s.calls==m+7);
    CHECK(Apply(p,n-1,&s,0,0,&failed)==AMDGPU_STATE_SCHEMA && failed==~0u && !s.groups && !s.calls);
    memset(&s,0,sizeof(s));
    CHECK(AmdgpuTransferApply(p,n,NULL,&s,&s.groups,&failed)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferApply(p,n,PlanStore,&s,NULL,&failed)==AMDGPU_STATE_INVALID_ARGUMENT);
    CHECK(AmdgpuTransferApply(p,n,PlanStore,&s,&s.groups,NULL)==AMDGPU_STATE_INVALID_ARGUMENT && !s.calls);
    h.origin=AMDGPU_TRANSFER_FRESH;h.source_schema=0;h.source_generation[0]=0;memset(h.source_version,0,32);
    memset(plan,0,sizeof(plan));n=Compose(&h,p);
    CHECK(AmdgpuTransferMergeFinal(p,n,PlanFetch,plan,q,n,&bytes,&conflict)==AMDGPU_STATE_INVALID_ARGUMENT);
    // A first installation refuses each value. A length that no reader may give is named first.
    i=LastKept();Choose(i,0);
    CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_SCHEMA && !bytes);
    plan[i].bytes=0;
    CHECK(AmdgpuTransferCapture(&h,PlanFetch,plan,q,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_RANGE && !bytes);
}
int main(void)
{
    AMDGPU_TRANSFER_HEADER h={0},read;
    AMDGPU_STATE_VALUE value;const void *data;
    unsigned char *p=malloc(AMDGPU_TRANSFER_MAX_BYTES),*copy=malloc(AMDGPU_TRANSFER_MAX_BYTES);
    unsigned char boot[16]={2};unsigned int bytes=0,n=0,i,cpu=0,root_reads,groups,failed,write_count;
    CHECK(p && copy);if(!p || !copy) return 1;
    h.origin=AMDGPU_TRANSFER_LEGACY;h.source_schema=1;
    h.transaction[0]=1;h.device_hash[0]=2;h.source_boot[0]=3;
    memcpy(h.catalog,AmdgpuStateCatalogId(),64);
    strcpy_s(h.source_version,32,"0.7.216.101");strcpy_s(h.destination_version,32,"0.7.216.102");
    strcpy_s(h.destination_version,32,"65536.7.216.102");
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==AMDGPU_STATE_SCHEMA);
    memset(h.destination_version,0,32);
    strcpy_s(h.destination_version,32,"0.7.216.102");
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==0);
    root_reads=read_call;
    CHECK(AmdgpuTransferCheck(p,bytes,&read)==0 && read.count==root_reads);
    CHECK(AmdgpuTransferBind(&read,h.device_hash,h.transaction,boot,h.destination_version)==0);
    CHECK(AmdgpuTransferBind(&read,h.device_hash,h.transaction,h.source_boot,h.destination_version)==AMDGPU_STATE_INCOMPLETE);
    CHECK(AmdgpuTransferBind(&read,h.device_hash,boot,boot,h.destination_version)==AMDGPU_STATE_SCHEMA);
    CHECK(AmdgpuTransferBind(&read,h.device_hash,h.transaction,boot,"0.7.216.103")==AMDGPU_STATE_SCHEMA);
    for(i=0;i<AmdgpuStateCount();i++) if(!strcmp(AmdgpuStateAt(i)->name,"CpuTune")) cpu=i;
    CHECK(AmdgpuTransferFind(p,bytes,cpu,&value,&data)==0 && value.bytes==4 && !memcmp(data,"\0\0\0\0",4));
    final_record=73;
    CHECK(AmdgpuTransferMergeFinal(p,bytes,Fetch,NULL,copy,AMDGPU_TRANSFER_MAX_BYTES,&n,&failed)==0);
    for(i=0;i<AmdgpuStateCount();i++) {
        const AMDGPU_STATE_SPEC *spec=AmdgpuStateAt(i);
        if(!strcmp(spec->path,"StopRecord") && !strcmp(spec->name,"BootId")) {
            CHECK(AmdgpuTransferFind(copy,n,i,&value,&data)==0 && value.bytes==4 && !memcmp(data,&final_record,4));
        }
    }
    final_cpu=1;
    CHECK(AmdgpuTransferMergeFinal(p,bytes,Fetch,NULL,copy,AMDGPU_TRANSFER_MAX_BYTES,&n,&failed)==AMDGPU_STATE_SCHEMA && !n && failed==cpu);
    final_cpu=final_record=0;
    // Every persistent field is represented; volatile records are never copied.
    for(i=0;i<AmdgpuStateCount();i++) {
        unsigned int want=AmdgpuStateAt(i)->kind==AMDGPU_STATE_VOLATILE?AMDGPU_STATE_UNKNOWN:
                          i==cpu?AMDGPU_STATE_OK:AMDGPU_STATE_ABSENT;
        CHECK(AmdgpuTransferFind(p,bytes,i,&value,&data)==want);
    }
    for(i=0;i<bytes;i++) {
        p[i]^=1;CHECK(AmdgpuTransferCheck(p,bytes,NULL)!=0);p[i]^=1;
        CHECK(AmdgpuTransferCheck(p,i,NULL)!=0);
    }
    CHECK(AmdgpuTransferCheck(p,bytes+1,NULL)!=0);
    memcpy(copy,p,bytes);
    for(i=1;i<=root_reads;i++) {
        read_call=0;fail_call=i;n=1;
        CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,copy,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_ACCESS && n==0);
        CHECK(AmdgpuTransferCheck(copy,bytes,NULL)!=0);
    }
    fail_call=0;
    for(i=sizeof(h);i<bytes;i++) {
        n=1;CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,copy,i,&n)==AMDGPU_STATE_BUFFER && n==0);
    }
    // Legacy absent CpuTune means off; only fresh install receives factory on.
    empty=1;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&bytes)==0);
    ResetStore();
    CHECK(AmdgpuTransferApply(p,bytes,Store,NULL,&groups,&failed)==0 && releases==1 &&
          phase==AMDGPU_TRANSFER_FLUSH_ACTIVE && cpu_present && cpu_value==0 && put_count==root_reads);
    write_count=write_call;
    for(i=1;i<=write_count;i++) {
        ResetStore();fail_write=i;
        CHECK(AmdgpuTransferApply(p,bytes,Store,NULL,&groups,&failed)==AMDGPU_STATE_IO && releases==1);
        CHECK(write_call==i && phase<AMDGPU_TRANSFER_FLUSH_ACTIVE);
    }
    fail_write=0;empty=0;
    h.origin=AMDGPU_TRANSFER_FRESH;h.source_schema=0;memset(h.source_version,0,32);
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    empty=1;CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==0);
    CHECK(AmdgpuTransferCheck(p,n,NULL)==0);
    ResetStore();CHECK(AmdgpuTransferApply(p,n,Store,NULL,&groups,&failed)==0 && !cpu_present);
    h.board_record[0]=1;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    h.board_record[0]=0;h.origin=AMDGPU_TRANSFER_CURRENT;h.source_schema=2;
    strcpy_s(h.source_version,32,"0.7.216.101");
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    h.source_generation[0]=1;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==0);
    h.origin=AMDGPU_TRANSFER_ARCHIVE;h.board_kind=AMDGPU_BOARD_UNPROVEN;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==0);
    CHECK(AmdgpuTransferCheck(p,n,NULL)==0);
    h.board_kind=AMDGPU_BOARD_FRESH;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    h.board_kind=AMDGPU_BOARD_UNPROVEN;h.source_generation[0]=0;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    h.source_generation[0]=1;
    h.reserved[7]=1;
    CHECK(AmdgpuTransferCapture(&h,Fetch,NULL,p,AMDGPU_TRANSFER_MAX_BYTES,&n)==AMDGPU_STATE_SCHEMA);
    memset(&h,0,sizeof(h));h.origin=AMDGPU_TRANSFER_CURRENT;h.source_schema=AmdgpuStateSchema();
    for(i=0;i<16;i++) { h.transaction[i]=(unsigned char)(i+1);h.source_boot[i]=(unsigned char)(i+101); }
    for(i=0;i<32;i++)h.device_hash[i]=(unsigned char)(i+201);
    h.source_generation[0]=1;memcpy(h.catalog,AmdgpuStateCatalogId(),64);
    strcpy_s(h.source_version,32,"1.2.3.4");strcpy_s(h.destination_version,32,"5.6.7.8");
    CHECK(AmdgpuStateCount()<=512);
    CheckShortValues();CheckVersions(h);CheckHeaders(h);CheckDocuments(h,p,copy);CheckDamage(h,p);CheckArguments(h,p,copy);
    free(copy);free(p);
    printf("%u transfer checks, %u failures\n",checks,failures);return failures?1:0;
}
