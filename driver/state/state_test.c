/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "state.h"

static unsigned int failures,checks,reads;
#define CHECK(x) do{++checks;if(!(x)){++failures;printf("FAIL CHECK %u: %s\n",__LINE__,#x);}}while(0)
typedef struct fixture { unsigned int result[2],type[2],bytes[2],number[2]; } FIXTURE;
static unsigned int Fetch(void *context,unsigned int source,const AMDGPU_STATE_SPEC *s,
    AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{
    FIXTURE *f=context;unsigned int i=source==AMDGPU_STATE_FACTORY;
    (void)s;reads++;
    v->os_error=100+i;v->type=f->type[i];v->bytes=f->bytes[i];
    if(f->result[i]!=AMDGPU_STATE_OK)return f->result[i];
    if(capacity<4)return AMDGPU_STATE_BUFFER;
    memcpy(data,&f->number[i],4);return AMDGPU_STATE_OK;
}
static unsigned int Query(const char *name,unsigned int mode,FIXTURE *f,AMDGPU_STATE_VALUE *v,unsigned int *out)
{ reads=0;return AmdgpuStateQuery(AmdgpuStateFind("",name),mode,Fetch,f,v,out,4); }
// The rules below are tested with descriptors of their own, so each limit is exact and does not follow the catalog.
static AMDGPU_STATE_SPEC Spec(unsigned int type,unsigned int max_bytes)
{
    AMDGPU_STATE_SPEC s;
    memset(&s,0,sizeof(s));s.path="";s.name="Test";s.type=type;s.max_bytes=max_bytes;s.max=~0u;return s;
}
static void Put(unsigned char *p,unsigned int v)
{ p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);p[2]=(unsigned char)(v>>16);p[3]=(unsigned char)(v>>24); }
#define PATTERN 0x81c3a55au
static void CheckNumbers(void)
{
    static const unsigned int listed[3]={5,0x80000009u,77};
    unsigned char p[9]={0};unsigned int i,v,wrong=0;
    AMDGPU_STATE_SPEC s=Spec(AMDGPU_STATE_DWORD,4);
    // The number is little endian: with one legal value, each of its bits decides.
    s.min=s.max=PATTERN;Put(p,PATTERN);CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)==0);
    for(i=0;i<32;i++) { Put(p,PATTERN^(1u<<i));wrong+=AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)!=AMDGPU_STATE_RANGE; }
    CHECK(!wrong);
    s.min=10;s.max=20;
    for(v=0;v<32;v++) { Put(p,v);wrong+=AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)!=(v>=10 && v<=20?0u:(unsigned)AMDGPU_STATE_RANGE); }
    CHECK(!wrong);
    // The list holds two values. The third one lies behind its end.
    s.min=0;s.max=~0u;s.allowed=listed;s.allowed_count=2;
    for(v=0;v<100;v++) { Put(p,v);wrong+=AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)!=(v==5?0u:(unsigned)AMDGPU_STATE_RANGE); }
    Put(p,listed[1]);CHECK(!wrong && AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)==0);
    // The list does not make a number legal that lies outside the limits.
    s.min=6;Put(p,5);CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)==AMDGPU_STATE_RANGE);
    s.min=0;Put(p,listed[1]);CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,4)==0);
    CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,0)==AMDGPU_STATE_RANGE);
    for(i=1;i<=9;i++)
        CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,p,i)==(i==4?0u:i>4?(unsigned)AMDGPU_STATE_RANGE:(unsigned)AMDGPU_STATE_TYPE));
    CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_DWORD,NULL,4)==AMDGPU_STATE_RANGE);
    CHECK(AmdgpuStateValidate(NULL,AMDGPU_STATE_DWORD,p,4)==AMDGPU_STATE_UNKNOWN);
    s=Spec(AMDGPU_STATE_QWORD,8);
    for(i=1;i<=9;i++)
        CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_QWORD,p,i)==(i==8?0u:i>8?(unsigned)AMDGPU_STATE_RANGE:(unsigned)AMDGPU_STATE_TYPE));
    s=Spec(AMDGPU_STATE_BINARY,8);
    for(i=1;i<=9;i++)CHECK(AmdgpuStateValidate(&s,AMDGPU_STATE_BINARY,p,i)==(i<=8?0u:(unsigned)AMDGPU_STATE_RANGE));
    s=Spec(2,8);CHECK(AmdgpuStateValidate(&s,2,p,8)==AMDGPU_STATE_TYPE);
}
// A model that reads the string from its start: one terminator at the end, and each surrogate has its partner.
static int LegalText(unsigned int type,const unsigned int *text,unsigned int n)
{
    unsigned int i,partner=0;
    if(n<(type==AMDGPU_STATE_SZ?1u:2u) || text[n-1] || (type==AMDGPU_STATE_MULTI_SZ && text[n-2]))return 0;
    for(i=0;i<n;i++) {
        unsigned int second=text[i]>=0xdc00 && text[i]<0xe000;
        if(second!=partner)return 0;
        partner=text[i]>=0xd800 && text[i]<0xdc00;
        if(!text[i] && i+1<n && (type==AMDGPU_STATE_SZ || (!text[i+1] && i+2<n)))return 0;
    }
    return !partner;
}
// Each string of up to five units from both sides of the surrogate limits. The bytes in front of the value and
// behind it change, and the answer must not change with them.
static void CheckText(void)
{
    static const unsigned int unit[8]={0,0x41,0xd7ff,0xd800,0xdbff,0xdc00,0xdfff,0xe000};
    static const unsigned int types[2]={AMDGPU_STATE_SZ,AMDGPU_STATE_MULTI_SZ};
    unsigned int t,n,k,i,around;
    for(t=0;t<2;t++)for(n=0;n<=5;n++) {
        unsigned int wrong=0,legal=0;AMDGPU_STATE_SPEC s=Spec(types[t],2*n);
        for(k=0;k<1u<<(3*n);k++) {
            unsigned int text[5]={0},want;
            for(i=0;i<n;i++)text[i]=unit[k>>(3*i)&7];
            want=!n?AMDGPU_STATE_RANGE:LegalText(types[t],text,n)?AMDGPU_STATE_OK:AMDGPU_STATE_TYPE;legal+=!want;
            for(around=0;around<2;around++) {
                unsigned char raw[32];memset(raw,around?0xff:0,sizeof(raw));
                for(i=0;i<n;i++) { raw[8+2*i]=(unsigned char)text[i];raw[9+2*i]=(unsigned char)(text[i]>>8); }
                s.max_bytes=2*n;
                wrong+=AmdgpuStateValidate(&s,types[t],raw+8,2*n)!=want;
                if(!n)continue;
                wrong+=AmdgpuStateValidate(&s,types[t],raw+8,2*n-1)!=AMDGPU_STATE_TYPE;
                s.max_bytes=2*n-1;wrong+=AmdgpuStateValidate(&s,types[t],raw+8,2*n)!=AMDGPU_STATE_RANGE;
            }
        }
        CHECK(!wrong);CHECK(!legal==(n<t+1));
    }
}
typedef struct source { unsigned int result,silent,type,bytes;unsigned char data[8]; } SOURCE;
static unsigned int Read(void *context,unsigned int source,const AMDGPU_STATE_SPEC *s,
    AMDGPU_STATE_VALUE *v,void *data,unsigned int capacity)
{
    const SOURCE *from=(const SOURCE*)context+(source==AMDGPU_STATE_FACTORY);
    (void)s;reads++;
    // A reader starts with an empty value that names the source it is asked for.
    CHECK(v->source==source && !v->type && !v->bytes && !v->os_error);
    if(from->silent)return from->result;
    v->type=from->type;v->bytes=from->bytes;memcpy(data,from->data,from->bytes<capacity?from->bytes:capacity);
    return from->result;
}
// Each query starts with old bytes in the value: no field may keep them, and the status is the result.
static unsigned int Ask(const AMDGPU_STATE_SPEC *s,unsigned int mode,SOURCE *from,AMDGPU_STATE_VALUE *v,
    unsigned char out[8],unsigned int capacity)
{
    unsigned int result;
    memset(v,0xaa,sizeof(*v));memset(out,0xaa,8);reads=0;
    result=AmdgpuStateQuery(s,mode,from?Read:NULL,from,v,out,capacity);
    CHECK(v->status==result && v->os_error==0);
    if(result)CHECK(v->bytes==0 && v->source==AMDGPU_STATE_NONE);
    return result;
}
static void CheckQuery(void)
{
    // The first reader has no value, and what it leaves in the type and in the length does not count.
    SOURCE from[2]={{AMDGPU_STATE_ABSENT,0,AMDGPU_STATE_BINARY,9,{0}},{AMDGPU_STATE_OK,0,4,4,{0}}};
    AMDGPU_STATE_VALUE v;unsigned char out[8],want[4];unsigned int i;
    AMDGPU_STATE_SPEC s=Spec(AMDGPU_STATE_DWORD,4);
    Put(want,PATTERN);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_ABSENT && reads==1);
    // The number that the driver holds as its default comes out byte by byte.
    s.code_present=1;s.code=PATTERN;
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==0 && !memcmp(out,want,4) && reads==1 &&
          v.source==AMDGPU_STATE_CODE && v.type==AMDGPU_STATE_DWORD && v.bytes==4);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,3)==AMDGPU_STATE_BUFFER);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_OVERRIDE,from,&v,out,4)==AMDGPU_STATE_ABSENT);
    s.max=1;CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_RANGE);
    // The default of the package must be the one that the driver was built with, in each bit.
    s.max=~0u;s.factory_present=1;s.factory=PATTERN;memcpy(from[1].data,want,4);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==0 && !memcmp(out,want,4) && reads==2 &&
          v.source==AMDGPU_STATE_FACTORY && v.type==AMDGPU_STATE_DWORD && v.bytes==4);
    for(i=0;i<32;i++) {
        Put(from[1].data,PATTERN^(1u<<i));
        CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_SCHEMA && reads==2);
    }
    from[1].result=AMDGPU_STATE_ACCESS;
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_ACCESS && reads==2);
    from[1].result=AMDGPU_STATE_ABSENT;
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_INCOMPLETE && reads==2);
    // A reader that says OK and gives nothing has no value.
    from[1].result=AMDGPU_STATE_OK;from[1].silent=1;
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_RANGE && reads==2);
    // An own value needs no default.
    from[0].result=AMDGPU_STATE_OK;from[0].type=from[0].bytes=4;Put(from[0].data,7);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==0 && out[0]==7 && !out[1] && reads==1 &&
          v.source==AMDGPU_STATE_OVERRIDE && v.type==AMDGPU_STATE_DWORD && v.bytes==4);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,3)==AMDGPU_STATE_BUFFER);
    from[0].silent=1;CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_RANGE && reads==1);
    from[0].silent=0;
    // A wrong call reads nothing.
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,0)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(Ask(&s,AMDGPU_STATE_READ_RECORD+1,from,&v,out,4)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(Ask(&s,AMDGPU_STATE_QUERY_EFFECTIVE,NULL,&v,out,4)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(Ask(NULL,AMDGPU_STATE_QUERY_EFFECTIVE,from,&v,out,4)==AMDGPU_STATE_UNKNOWN && !reads);
    // A name that is not in the catalog is the answer, whatever else is wrong with the call.
    CHECK(Ask(NULL,AMDGPU_STATE_READ_RECORD+1,NULL,&v,out,0)==AMDGPU_STATE_UNKNOWN && !reads);
    CHECK(AmdgpuStateQuery(&s,AMDGPU_STATE_QUERY_EFFECTIVE,Read,from,&v,NULL,4)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(AmdgpuStateQuery(&s,AMDGPU_STATE_QUERY_EFFECTIVE,Read,from,NULL,out,4)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
}
// Who may write: an administrator an own value, and a value of the driver just the driver.
static void CheckAccess(void)
{
    static const unsigned int access[3]={AMDGPU_STATE_ADMIN,AMDGPU_STATE_DRIVER,AMDGPU_STATE_ADMIN_CLEAR};
    unsigned char p[4]={1,0,0,0};unsigned int i;AMDGPU_STATE_SPEC s=Spec(AMDGPU_STATE_DWORD,4);
    for(i=0;i<12;i++) {
        unsigned int privileged=i&1,driver=i>>1&1,may;
        s.access=access[i>>2];may=privileged && (driver || s.access==AMDGPU_STATE_ADMIN);
        CHECK(AmdgpuStateMayWrite(&s,privileged,driver,AMDGPU_STATE_DWORD,p,4)==(may?0u:(unsigned)AMDGPU_STATE_ACCESS));
        CHECK(AmdgpuStateMayWrite(&s,privileged,driver,AMDGPU_STATE_SZ,p,4)==(unsigned)(may?AMDGPU_STATE_TYPE:AMDGPU_STATE_ACCESS));
    }
    CHECK(AmdgpuStateMayWrite(NULL,1,1,AMDGPU_STATE_DWORD,p,4)==AMDGPU_STATE_UNKNOWN);
}
// Names are found in each letter case. One letter more or less is another name.
static void CheckNames(void)
{
    unsigned int i,k,n;
    for(i=0;i<AmdgpuStateCount();i++) {
        const AMDGPU_STATE_SPEC *s=AmdgpuStateAt(i);char lower[128],upper[128];
        n=(unsigned int)strlen(s->name);CHECK(n && n<126);if(!n || n>=126)return;
        for(k=0;k<=n;k++) {
            char c=s->name[k];
            lower[k]=c>='A' && c<='Z'?(char)(c|32):c;upper[k]=c>='a' && c<='z'?(char)(c&~32):c;
        }
        CHECK(AmdgpuStateFind(s->path,lower)==s && AmdgpuStateFind(s->path,upper)==s);
        lower[n]='~';lower[n+1]=0;CHECK(AmdgpuStateFind(s->path,lower)==0);
        lower[n-1]=0;CHECK(AmdgpuStateFind(s->path,lower)!=s);
    }
}
// The file of the package gives the default of each value of the catalog, and of no other descriptor.
static void CheckPackage(const unsigned char *package,unsigned int bytes)
{
    unsigned int i,k;AMDGPU_STATE_VALUE v;unsigned char out[5],want[4];AMDGPU_STATE_SPEC foreign=*AmdgpuStateAt(0);
    for(i=0;i<AmdgpuStateCount();i++)for(k=3;k<=4;k++) {
        const AMDGPU_STATE_SPEC *s=AmdgpuStateAt(i);
        unsigned int result,expect=!s->factory_present?AMDGPU_STATE_ABSENT:k<4?AMDGPU_STATE_BUFFER:AMDGPU_STATE_OK;
        memset(&v,0xaa,sizeof(v));memset(out,0xaa,5);Put(want,s->factory);
        result=AmdgpuStatePackageRead(package,bytes,s,&v,out,k);
        CHECK(result==expect && v.status==result && v.os_error==0 && out[4]==0xaa);
        if(result)CHECK(!v.bytes && !v.type && v.source==AMDGPU_STATE_NONE);
        else CHECK(v.bytes==4 && v.type==AMDGPU_STATE_DWORD && v.source==AMDGPU_STATE_FACTORY && !memcmp(out,want,4));
    }
    foreign.factory_present=1;
    for(i=0;i<3;i++) {
        memset(&v,0xaa,sizeof(v));memset(out,0xaa,5);
        CHECK(AmdgpuStatePackageRead(package,bytes,i==0?&foreign:i==1?NULL:AmdgpuStateAt(0),&v,i==2?NULL:out,4)==AMDGPU_STATE_INVALID_ARGUMENT);
        CHECK(v.status==AMDGPU_STATE_INVALID_ARGUMENT && !v.type && !v.bytes && v.source==AMDGPU_STATE_NONE && !memcmp(out,"\xaa\xaa\xaa\xaa",4));
    }
    CHECK(AmdgpuStatePackageRead(package,bytes,AmdgpuStateAt(0),NULL,out,4)==AMDGPU_STATE_INVALID_ARGUMENT);
    // A call without a descriptor says so, also when the file is damaged.
    CHECK(AmdgpuStatePackageRead(package,bytes-1,NULL,&v,out,4)==AMDGPU_STATE_INVALID_ARGUMENT);
    v.status=0;CHECK(AmdgpuStatePackageRead(NULL,bytes,AmdgpuStateAt(0),&v,out,4)==AMDGPU_STATE_SCHEMA && v.status==AMDGPU_STATE_SCHEMA);
}
int main(int argc,char **argv)
{
    FIXTURE f={{AMDGPU_STATE_ABSENT,AMDGPU_STATE_OK},{4,4},{4,4},{0,1}};
    AMDGPU_STATE_VALUE v;
    unsigned int out=0,i,n;
    const AMDGPU_STATE_SPEC *s;
    CHECK(AmdgpuStateSchema()==2 && strlen(AmdgpuStateCatalogId())==64 && AmdgpuStateCount()>=177);
    CHECK(AmdgpuStateAt(AmdgpuStateCount())==0);
    CheckNumbers();CheckText();CheckQuery();CheckAccess();CheckNames();
    // BD-143: absence keeps the candidate off; only an explicit 1 enables it. A corrupt value is not absence.
    {
        FIXTURE candidate={{AMDGPU_STATE_ABSENT,AMDGPU_STATE_ABSENT},{4,4},{4,4},{0,0}};
        const AMDGPU_STATE_SPEC *rise=AmdgpuStateFind("","FanRiseConfirm");
        CHECK(rise && rise->group==AMDGPU_STATE_GROUP_FAN && rise->access==AMDGPU_STATE_ADMIN &&
              rise->code_present && rise->code==0 && !rise->factory_present);
        CHECK(Query("FanRiseConfirm",AMDGPU_STATE_QUERY_EFFECTIVE,&candidate,&v,&out)==0 &&
              out==0 && v.source==AMDGPU_STATE_CODE);
        candidate.result[0]=AMDGPU_STATE_OK;candidate.number[0]=1;
        CHECK(Query("FanRiseConfirm",AMDGPU_STATE_QUERY_EFFECTIVE,&candidate,&v,&out)==0 && out==1);
        candidate.number[0]=2;
        CHECK(Query("FanRiseConfirm",AMDGPU_STATE_QUERY_EFFECTIVE,&candidate,&v,&out)==AMDGPU_STATE_RANGE);
        candidate.number[0]=0;
        CHECK(Query("FanRiseConfirm",AMDGPU_STATE_QUERY_EFFECTIVE,&candidate,&v,&out)==0 && out==0);
    }
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==0 && out==1 && reads==2 && v.source==AMDGPU_STATE_FACTORY);
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_OVERRIDE,&f,&v,&out)==AMDGPU_STATE_ABSENT && reads==1 && !v.bytes);
    f.result[0]=AMDGPU_STATE_OK;f.number[0]=0;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==0 && out==0 && reads==1 && v.source==AMDGPU_STATE_OVERRIDE);
    // Every error stays an error; none is a missing override that enables tuning.
    for(i=AMDGPU_STATE_UNKNOWN;i<=AMDGPU_STATE_INVALID_ARGUMENT;i++){
        f.result[0]=i;
        CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==i && reads==1 && !v.bytes && v.os_error==100);
    }
    f.result[0]=AMDGPU_STATE_OK;f.type[0]=1;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_TYPE && reads==1);
    f.type[0]=4;f.bytes[0]=3;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_TYPE && reads==1);
    f.bytes[0]=8;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_BUFFER && reads==1);
    f.bytes[0]=4;f.number[0]=2;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_RANGE && reads==1);
    f.result[0]=AMDGPU_STATE_ABSENT;f.number[1]=0;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_SCHEMA);
    f.result[1]=AMDGPU_STATE_ABSENT;
    CHECK(Query("CpuTune",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_INCOMPLETE);
    CHECK(Query("EnableRingVmFlush",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==0 && out==1 && reads==1 && v.source==AMDGPU_STATE_CODE);
    CHECK(Query("CpuPending",AMDGPU_STATE_READ_RECORD,&f,&v,&out)==AMDGPU_STATE_ABSENT && reads==1 && !v.bytes);
    CHECK(Query("CpuPending",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(Query("CpuTune",AMDGPU_STATE_READ_RECORD,&f,&v,&out)==AMDGPU_STATE_INVALID_ARGUMENT && !reads);
    CHECK(Query("Typo",AMDGPU_STATE_QUERY_EFFECTIVE,&f,&v,&out)==AMDGPU_STATE_UNKNOWN && !reads);
    CHECK(AmdgpuStateFind("..","CpuTune")==0 && AmdgpuStateFind(0,"CpuTune")==0);
    CHECK(AmdgpuStateFind("","cputune")==AmdgpuStateFind("","CpuTune"));
    for(i=0;i<AmdgpuStateCount();i++){
        s=AmdgpuStateAt(i);
        CHECK(AmdgpuStateFind(s->path,s->name)==s);
        CHECK(AmdgpuStateMayWrite(s,0,0,s->type,&out,4)==AMDGPU_STATE_ACCESS);
        if(s->access==AMDGPU_STATE_DRIVER)CHECK(AmdgpuStateMayWrite(s,1,0,s->type,&out,4)==AMDGPU_STATE_ACCESS);
        if(s->kind!=AMDGPU_STATE_SETTING)CHECK(!s->factory_present && !s->code_present);
        if(s->type==AMDGPU_STATE_DWORD){
            out=s->allowed_count?s->allowed[0]:s->min;
            CHECK(AmdgpuStateValidate(s,4,&out,4)==0);
            CHECK(AmdgpuStateValidate(s,4,&out,3)!=0);
            CHECK(AmdgpuStateValidate(s,3,&out,4)==AMDGPU_STATE_TYPE);
            if(s->factory_present){out=s->factory;CHECK(AmdgpuStateValidate(s,4,&out,4)==0);}
            if(s->code_present){out=s->code;CHECK(AmdgpuStateValidate(s,4,&out,4)==0);}
            for(n=0;n<s->allowed_count;n++){out=s->allowed[n];CHECK(AmdgpuStateValidate(s,4,&out,4)==0);}
        }
    }
    {
        unsigned char text[]={65,0,0,0,66,0,0,0};
        unsigned char pair[]={0x00,0xd8,0x00,0xdc,0,0};
        s=AmdgpuStateFind("StartRecord","Step");
        CHECK(AmdgpuStateValidate(s,1,text,4)==0);
        CHECK(AmdgpuStateValidate(s,1,text,3)==AMDGPU_STATE_TYPE);
        CHECK(AmdgpuStateValidate(s,1,text,8)==AMDGPU_STATE_TYPE);
        CHECK(AmdgpuStateValidate(s,1,pair,6)==0);
        CHECK(AmdgpuStateValidate(s,1,pair,4)==AMDGPU_STATE_TYPE);
        pair[3]=0;
        CHECK(AmdgpuStateValidate(s,1,pair,6)==AMDGPU_STATE_TYPE);
        s=AmdgpuStateFind("StartRecord","Log");
        CHECK(AmdgpuStateValidate(s,7,text,8)==AMDGPU_STATE_TYPE);
        text[4]=0;
        CHECK(AmdgpuStateValidate(s,7,text,6)==0);
        text[6]=66;
        CHECK(AmdgpuStateValidate(s,7,text,8)==AMDGPU_STATE_TYPE);
    }
    s=AmdgpuStateFind("HangRecovery\\Waves","Snapshot");CHECK(s && s->private_read);
    s=AmdgpuStateFind("CuModeBoot","Valid");CHECK(s && s->kind==AMDGPU_STATE_VOLATILE);
    s=AmdgpuStateFind("","CpuTune");CHECK(s->legacy_off==1);
    {
        unsigned int bytes=AmdgpuStatePackageBytes();
        unsigned char *package=malloc(bytes+1); FILE *file=NULL;
        CHECK(argc==2 && package!=NULL);
        if(argc==2 && package) (void)fopen_s(&file,argv[1],"rb");
        CHECK(file!=NULL);
        if(file) {
            CHECK(fread(package,1,bytes+1,file)==bytes);fclose(file);
            CHECK(AmdgpuStatePackageCheck(package,bytes)==0);
            CHECK(AmdgpuStatePackageCheck(package,bytes-1)==AMDGPU_STATE_SCHEMA);
            CHECK(AmdgpuStatePackageCheck(package,bytes+1)==AMDGPU_STATE_SCHEMA);
            CHECK(AmdgpuStatePackageRead(package,bytes,s,&v,&out,4)==0 && out==1);
            CheckPackage(package,bytes);
            // Any mutation is a schema mismatch, including spare fields and the
            // defaults of values other than the one the caller asks for.
            for(i=0;i<bytes;i++) {
                package[i]^=1;
                CHECK(AmdgpuStatePackageCheck(package,bytes)==AMDGPU_STATE_SCHEMA);
                CHECK(AmdgpuStatePackageRead(package,bytes,s,&v,&out,4)==AMDGPU_STATE_SCHEMA && v.bytes==0);
                package[i]^=1;
            }
        }
        free(package);
    }
    printf("%u checks, %u failures\n",checks,failures);return failures?1:0;
}
