/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "paging_pt_shadow.h"
static PAGING_PT_SHADOW_SLOT slots[4], before[4];
static unsigned checks,failures;
#define CHECK(x) do {checks++;if(!(x)){failures++;printf("FAIL line %u: %s\n",(unsigned)__LINE__,#x);}} while(0)
static void test_copy(void)
{
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 values[512],v;
    PAGING_PT_U64 model[16],snapshot[16];unsigned char known[16],saved[16];
    unsigned i,src,dst,count;
    for(i=0;i<512;i++)values[i]=0x123400000ull+i;
    CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
    CHECK(PagingPtShadowApply(&s,0,0,512,values,1)==PAGING_PT_OK);
    v=0;CHECK(PagingPtShadowApply(&s,0,123,1,&v,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowApply(&s,16384,0,1,values,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowCopy(&s,0,0,16384,0,512)==PAGING_PT_OK);
    for(i=0;i<512;i++)CHECK(PagingPtShadowRead(&s,16384,i,&v)==PAGING_PT_OK && v==(i==123?0:values[i]));
    // Missing source is unknown, never the stale old destination or a known zero.
    CHECK(PagingPtShadowCopy(&s,32768,0,16384,63,3)==PAGING_PT_OK);
    for(i=63;i<66;i++)CHECK(PagingPtShadowRead(&s,16384,i,&v)==PAGING_PT_MISSING && v==0);
    CHECK(PagingPtShadowRead(&s,16384,62,&v)==PAGING_PT_OK && v==values[62]);
    CHECK(PagingPtShadowRead(&s,16384,66,&v)==PAGING_PT_OK && v==values[66]);
    memcpy(before,slots,sizeof(slots));
    CHECK(PagingPtShadowCopy(&s,0,0,32768,0,1)==PAGING_PT_MISSING && s.Used==2);
    CHECK(PagingPtShadowCopy(&s,0,511,16384,0,2)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopy(&s,0,0,16384,511,2)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopy(&s,1,0,16384,0,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopy(&s,0,0,1ull<<48,0,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopy(&s,0,0,16384,0,0)==PAGING_PT_INVALID);
    CHECK(memcmp(before,slots,sizeof(slots))==0);
    // Independent snapshot oracle, both overlap directions, self-copy and
    // disjoint subranges. Base60 crosses the64-bit Known bitmap boundary.
    for(src=0;src<8;src++)for(dst=0;dst<8;dst++)for(count=1;count<=8;count++) {
        CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
        for(i=0;i<16;i++) {
            model[i]=snapshot[i]=(i==5?0:100+i);known[i]=saved[i]=(unsigned char)(i%3!=1);
            if(known[i])CHECK(PagingPtShadowApply(&s,0,60+i,1,model+i,1)==PAGING_PT_OK);
        }
        for(i=0;i<count;i++){model[dst+i]=snapshot[src+i];known[dst+i]=saved[src+i];}
        CHECK(PagingPtShadowCopy(&s,0,60+src,0,60+dst,count)==PAGING_PT_OK);
        for(i=0;i<16;i++) {
            int status=PagingPtShadowRead(&s,0,60+i,&v);
            CHECK(known[i]?(status==PAGING_PT_OK && v==model[i]):(status==PAGING_PT_MISSING && v==0));
        }
    }
}
static void test_fill(void)
{
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 values[512],v;
    unsigned first,count,i;unsigned model[1024];
    for(i=0;i<512;i++)values[i]=0x123456789abcdef0ull+i;
    CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
    for(first=0;first<1024;first++)for(count=1;count<=9 && count<=1024-first;count++) {
        CHECK(PagingPtShadowApply(&s,0x1000,0,512,values,1)==PAGING_PT_OK);
        memcpy(model,values,sizeof(model));
        for(i=first;i<first+count;i++)model[i]=0xA5C31234;
        CHECK(PagingPtShadowFill(&s,0x1000+(PAGING_PT_U64)first*4,count*4,0xA5C31234)==PAGING_PT_OK);
        for(i=first/2;i<=(first+count-1)/2;i++) {
            PAGING_PT_U64 expected=((PAGING_PT_U64)model[i*2+1]<<32)|model[i*2];
            CHECK(PagingPtShadowRead(&s,0x1000,i,&v)==PAGING_PT_OK && v==expected);
        }
        CHECK(memcmp(slots[1].Entries,model,sizeof(model))==0);
    }
    CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
    CHECK(PagingPtShadowApply(&s,0x1000,511,1,values,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowApply(&s,0x2000,0,1,values,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowFill(&s,0x1ffc,8,0xAABBCCDD)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0x1000,511,&v)==PAGING_PT_OK && v==0xAABBCCDD9abcdef0ull);
    CHECK(PagingPtShadowRead(&s,0x2000,0,&v)==PAGING_PT_OK && v==0x12345678AABBCCDDull);
    CHECK(PagingPtShadowFill(&s,0x1000,4,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0x1000,0,&v)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowFill(&s,0x1000,8,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0x1000,0,&v)==PAGING_PT_OK && !v);
    memcpy(before,slots,sizeof(slots));
    CHECK(PagingPtShadowFill(&s,0x1001,8,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowFill(&s,0x1000,0,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowFill(&s,0xfffffffffffcull,8,0)==PAGING_PT_INVALID);
    CHECK(memcmp(before,slots,sizeof(slots))==0);
    CHECK(PagingPtShadowFill(&s,0x3000,4096,0)==PAGING_PT_OK && s.Used==2);
}

static void test_half_knowledge(void)
{
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 v,zero=0;
    unsigned i,order,src,dst,count,j;
    PAGING_PT_U64 model[16],saved[16];unsigned known[16],savedKnown[16];
    for(order=0;order<2;order++)for(i=0;i<512;i++) {
        CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
        CHECK(PagingPtShadowApply(&s,0,511,1,&zero,1)==PAGING_PT_OK);
        CHECK(PagingPtShadowCopy(&s,4096,0,0,i,1)==PAGING_PT_OK);
        CHECK(PagingPtShadowFill(&s,(PAGING_PT_U64)i*8+order*4,4,order?0x11223344:0xAABBCCDD)==PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s,0,i,&v)==PAGING_PT_MISSING && !v);
        CHECK(PagingPtShadowFill(&s,(PAGING_PT_U64)i*8+(1-order)*4,4,order?0xAABBCCDD:0x11223344)==PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s,0,i,&v)==PAGING_PT_OK && v==0x11223344AABBCCDDull);
    }
    // Snapshot oracle covers both overlap directions and bitmap boundaries.
    for(src=0;src<8;src++)for(dst=0;dst<8;dst++)for(count=1;count<=8;count++) {
        CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
        CHECK(PagingPtShadowApply(&s,0,511,1,&zero,1)==PAGING_PT_OK);
        for(i=0;i<16;i++) {
            known[i]=savedKnown[i]=i%4;model[i]=saved[i]=((PAGING_PT_U64)(200+i)<<32)|(100+i);
            if(known[i]&1)CHECK(PagingPtShadowFill(&s,(28+i)*8,4,100+i)==PAGING_PT_OK);
            if(known[i]&2)CHECK(PagingPtShadowFill(&s,(28+i)*8+4,4,200+i)==PAGING_PT_OK);
        }
        for(i=0;i<count;i++){model[dst+i]=saved[src+i];known[dst+i]=savedKnown[src+i];}
        CHECK(PagingPtShadowCopy(&s,0,28+src,0,28+dst,count)==PAGING_PT_OK);
        for(i=0;i<16;i++) {
            int rc=PagingPtShadowRead(&s,0,28+i,&v);
            CHECK(known[i]==3 ? rc==PAGING_PT_OK && v==model[i] : rc==PAGING_PT_MISSING && !v);
            // Complete only missing halves; previously copied known halves must survive.
            for(j=0;j<2;j++)if(!(known[i]&(1u<<j))) {
                CHECK(PagingPtShadowFill(&s,(28+i)*8+j*4,4,0x98765432)==PAGING_PT_OK);
                if(j)model[i]=(model[i]&0xffffffffull)|0x9876543200000000ull;
                else model[i]=(model[i]&0xffffffff00000000ull)|0x98765432;
            }
            CHECK(PagingPtShadowRead(&s,0,28+i,&v)==PAGING_PT_OK && v==model[i]);
        }
    }
}

static void test_byte_copy(void)
{
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 values[512],v,zero=0;
    unsigned char model[128],saved[128],known[128],savedKnown[128];
    unsigned src,dst,count,i,j;
    for(i=0;i<512;i++)values[i]=0x1020304050607080ull+i;
    for(src=0;src<16;src++)for(dst=0;dst<16;dst++)for(count=1;count<=16;count++) {
        CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
        CHECK(PagingPtShadowApply(&s,0x1000,0,512,values,1)==PAGING_PT_OK);
        CHECK(PagingPtShadowApply(&s,0,511,1,&zero,1)==PAGING_PT_OK);
        for(i=0;i<128;i++) {
            model[i]=saved[i]=(unsigned char)(values[i/8]>>((i%8)*8));
            known[i]=savedKnown[i]=(unsigned char)(i%3!=1);
            if(known[i])CHECK(PagingPtShadowCopyBytes(&s,0x1000+i,48+i,1,1)==PAGING_PT_OK);
        }
        for(i=0;i<count;i++){model[dst+i]=saved[src+i];known[dst+i]=savedKnown[src+i];}
        CHECK(PagingPtShadowCopyBytes(&s,48+src,48+dst,count,1)==PAGING_PT_OK);
        for(i=0;i<16;i++) {
            unsigned all=1;PAGING_PT_U64 expected=0;
            for(j=0;j<8;j++){all&=known[i*8+j];expected|=(PAGING_PT_U64)model[i*8+j]<<(j*8);}
            CHECK(all ? PagingPtShadowRead(&s,0,6+i,&v)==PAGING_PT_OK && v==expected :
                        PagingPtShadowRead(&s,0,6+i,&v)==PAGING_PT_MISSING && !v);
            // Complete missing bytes from a known source, exposing retained partial values.
            for(j=0;j<8;j++)if(!known[i*8+j]) {
                CHECK(PagingPtShadowCopyBytes(&s,0x1000,48+i*8+j,1,1)==PAGING_PT_OK);
                model[i*8+j]=0x80;
            }
            expected=0;for(j=0;j<8;j++)expected|=(PAGING_PT_U64)model[i*8+j]<<(j*8);
            CHECK(PagingPtShadowRead(&s,0,6+i,&v)==PAGING_PT_OK && v==expected);
        }
    }
    CHECK(PagingPtShadowCopyBytes(&s,0x2000,128*8,8,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowCopyBytes(&s,0x1003,128*8+3,1,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowCopy(&s,0,128,0,129,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,129,&v)==PAGING_PT_MISSING && !v);
    for(i=0;i<8;i++)if(i!=3)CHECK(PagingPtShadowCopyBytes(&s,0x1000,129*8+i,1,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,129,&v)==PAGING_PT_OK && v==0x8080808050808080ull);
    CHECK(PagingPtShadowCopyBytes(&s,0x1fff,4095,1,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowCopyBytes(&s,0x1000,48,1,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,6,&v)==PAGING_PT_MISSING && !v);
    CHECK(PagingPtShadowCopyBytes(&s,0x1000,48,1,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,6,&v)==PAGING_PT_OK);
    memcpy(before,slots,sizeof(slots));
    CHECK(PagingPtShadowCopyBytes(&s,4095,0,2,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,0,4095,2,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,0,0,0,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,0,0,1,2)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,1ull<<48,0,1,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,0,1ull<<48,1,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s,0,0x2000,1,1)==PAGING_PT_MISSING);
    CHECK(memcmp(before,slots,sizeof(slots))==0);
}

static void test_staged_cycle(void)
{
    static PAGING_PT_SHADOW_SLOT scratch;
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 values[512];
    unsigned offset,shortBand,page,i,bytes;
    for(offset=0;offset<4096;offset+=67)for(shortBand=0;shortBand<2;shortBand++) {
        bytes=4096-offset;if(shortBand && bytes>17)bytes=17;
        CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
        for(page=0;page<3;page++) {
            for(i=0;i<512;i++)values[i]=0x1937597B9DBFD1E3ull^((PAGING_PT_U64)page*0x3141592653589793ull)^i;
            CHECK(PagingPtShadowApply(&s,(PAGING_PT_U64)page*4096,0,512,values,1)==PAGING_PT_OK);
            for(i=page;i<4096;i+=13)CHECK(PagingPtShadowCopyBytes(&s,0,(PAGING_PT_U64)page*4096+i,1,0)==PAGING_PT_OK);
        }
        memcpy(before,slots,sizeof(slots));memset(&scratch,0xCD,sizeof(scratch));
        CHECK(PagingPtShadowSaveBytes(&s,offset,bytes,1,&scratch)==PAGING_PT_OK);
        CHECK(PagingPtShadowCopyBytes(&s,8192+offset,offset,bytes,1)==PAGING_PT_OK);
        CHECK(PagingPtShadowCopyBytes(&s,4096+offset,8192+offset,bytes,1)==PAGING_PT_OK);
        CHECK(PagingPtShadowRestoreBytes(&s,&scratch,4096+offset,bytes)==PAGING_PT_OK);
        CHECK(s.Used==3 && !scratch.Occupied);
        for(page=0;page<3;page++)for(i=0;i<4096;i++) {
            unsigned from=(i>=offset && i-offset<bytes)?(page+2)%3:page;
            unsigned a,b;PAGING_PT_SHADOW_SLOT *actual=NULL,*expected=NULL;
            for(a=0;a<4;a++){if(slots[a].Occupied && slots[a].Physical==(PAGING_PT_U64)page*4096)actual=&slots[a];}
            for(b=0;b<4;b++){if(before[b].Occupied && before[b].Physical==(PAGING_PT_U64)from*4096)expected=&before[b];}
            CHECK(actual && expected &&
                  ((actual->Known[i/64]>>(i%64))&1)==((expected->Known[i/64]>>(i%64))&1) &&
                  (!((expected->Known[i/64]>>(i%64))&1) ||
                   ((actual->Entries[i/8]>>((i%8)*8))&255)==((expected->Entries[i/8]>>((i%8)*8))&255)));
        }
        // A later SAVE of unknown data must not reuse the previous cycle's bytes.
        CHECK(PagingPtShadowSaveBytes(&s,0,17,0,&scratch)==PAGING_PT_OK);
        for(i=0;i<64;i++)CHECK(scratch.Known[i]==0);
        CHECK(PagingPtShadowRestoreBytes(&s,&scratch,0,17)==PAGING_PT_OK);
        for(i=0;i<3;i++){PAGING_PT_U64 value=123;CHECK(PagingPtShadowRead(&s,0,i,&value)==PAGING_PT_MISSING && !value);}
    }
}

static void test_graph_shadow_batches(void)
{
    static PAGING_PT_SHADOW_SLOT tables[16],snapshot[16],scratch;
    PAGING_PT_SHADOW state={0};PAGING_PT_U64 pages[8],values[512];
    unsigned source[8],destination[8],readers[8],writer[8],queue[8],forward[8];
    unsigned char system[8];PAGING_PAGE_MOVE moves[24];
    unsigned mixed,budget,partial,i,j,n,start,next,required,passes;
    for(mixed=0;mixed<2;mixed++)for(budget=3;budget<=16;budget+=13)for(partial=0;partial<2;partial++) {
        unsigned offset=partial?17:0,bytes=partial?379:4096;
        CHECK(PagingPtShadowInit(&state,tables,16)==PAGING_PT_OK);
        for(i=0;i<8;i++) {
            pages[i]=0x100000000ull+(PAGING_PT_U64)i*4096;
            system[i]=(unsigned char)(mixed && (i&1));source[i]=i;destination[i]=(i+1)%8;
            for(j=0;j<512;j++)values[j]=0x123456789abcdef0ull^((PAGING_PT_U64)i*0x1929394959697989ull)^j;
            if(i==7)continue; // A local ordinary page is not a registered table.
            CHECK(PagingPtShadowApply(&state,pages[i],0,512,values,1)==PAGING_PT_OK);
            for(j=i;j<4096;j+=29)CHECK(PagingPtShadowCopyBytes(&state,0,pages[i]+j,1,0)==PAGING_PT_OK);
        }
        memcpy(snapshot,tables,sizeof(tables));
        CHECK(PagingPageGraphPlan(source,destination,8,8,readers,writer,queue,forward,moves,24,budget,&n));
        start=0;passes=0;
        while(start<n) {
            int batch=PagingPermutationBatch(moves,n,start,budget,&next,&required);
            CHECK((batch==PagingPermutationDone || batch==PagingPermutationMore) && next>start);
            if(next<=start)break;
            memset(&scratch,0xCD,sizeof(scratch));
            CHECK(PagingPtShadowApplyPageMoves(&state,&scratch,pages,system,8,moves+start,next-start,offset,bytes)==PAGING_PT_OK);
            start=next;passes++;
        }
        CHECK(start==n && passes==(budget==3?7u:1u) && state.Used==7);
        for(i=0;i<7;i++)for(j=0;j<4096;j++) {
            unsigned from=(!system[i] && j>=offset && j-offset<bytes)?(i+7)%8:i;
            PAGING_PT_SHADOW_SLOT *actual=NULL,*expected=NULL;unsigned k,known;
            for(k=0;k<16;k++) {
                if(tables[k].Occupied && tables[k].Physical==pages[i])actual=tables+k;
                if(snapshot[k].Occupied && snapshot[k].Physical==pages[from])expected=snapshot+k;
            }
            known=expected? (unsigned)((expected->Known[j/64]>>(j%64))&1):0;
            if(from!=i && system[from])known=0;
            CHECK(actual && ((actual->Known[j/64]>>(j%64))&1)==known &&
                  (!known || ((actual->Entries[j/8]>>((j%8)*8))&255)==((expected->Entries[j/8]>>((j%8)*8))&255)));
        }
        // Whole-batch preflight must run before an otherwise valid first copy.
        memcpy(snapshot,tables,sizeof(tables));
        moves[0].source=0;moves[0].destination=1;moves[1].source=8;moves[1].destination=2;
        CHECK(PagingPtShadowApplyPageMoves(&state,&scratch,pages,system,8,moves,2,offset,bytes)==PAGING_PT_INVALID &&
              !memcmp(snapshot,tables,sizeof(tables)));
        moves[0].source=0;moves[0].destination=PAGING_PERMUTATION_SCRATCH;
        CHECK(PagingPtShadowApplyPageMoves(&state,&scratch,pages,system,8,moves,1,offset,bytes)==PAGING_PT_INVALID &&
              !memcmp(snapshot,tables,sizeof(tables)));
    }
}

typedef struct {
    PAGING_PT_U64 phys;
    unsigned char data[4096];
    unsigned char known[4096];
} REF_PAGE;

typedef struct {
    REF_PAGE pages[16];
    unsigned count;
} REF_MODEL;

static PAGING_PT_U64 rng_state = 0x517cc1b727220a95ull;

static PAGING_PT_U64 rng_next(void)
{
    PAGING_PT_U64 x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

static int ref_find(const REF_MODEL* m, PAGING_PT_U64 phys)
{
    unsigned i;
    for (i = 0; i < m->count; i++) {
        if (m->pages[i].phys == phys) return (int)i;
    }
    return -1;
}

static void ref_apply(REF_MODEL* m, PAGING_PT_U64 phys, unsigned first, unsigned count,
    const PAGING_PT_U64* entries, int reg)
{
    int idx = ref_find(m, phys);
    unsigned i, b;
    if (idx < 0) {
        if (!reg) return;
        idx = (int)m->count++;
        m->pages[idx].phys = phys;
        memset(m->pages[idx].data, 0, 4096);
        memset(m->pages[idx].known, 0, 4096);
    }
    for (i = 0; i < count; i++) {
        unsigned off = (first + i) * 8u;
        for (b = 0; b < 8u; b++) {
            m->pages[idx].data[off + b] = (unsigned char)((entries[i] >> (b * 8u)) & 255u);
            m->pages[idx].known[off + b] = 1u;
        }
    }
}

static void ref_fill(REF_MODEL* m, PAGING_PT_U64 phys, PAGING_PT_U64 bytes, unsigned pattern)
{
    PAGING_PT_U64 end = phys + bytes;
    unsigned t, b;
    for (t = 0; t < m->count; t++) {
        PAGING_PT_U64 base = m->pages[t].phys;
        if (base >= end || base + 4096ull <= phys) continue;
        unsigned lo = phys > base ? (unsigned)(phys - base) : 0u;
        PAGING_PT_U64 span = end - base;
        unsigned hi = span > 4096ull ? 4096u : (unsigned)span;
        for (b = lo; b < hi; b++) {
            m->pages[t].data[b] = (unsigned char)((pattern >> ((b & 3u) * 8u)) & 255u);
            m->pages[t].known[b] = 1u;
        }
    }
}

static void ref_copy_bytes(REF_MODEL* m, PAGING_PT_U64 srcAddr, PAGING_PT_U64 dstAddr,
    unsigned bytes, int tracked)
{
    unsigned char tmpData[4096], tmpKnown[4096];
    int sIdx = tracked ? ref_find(m, srcAddr & ~4095ull) : -1;
    int dIdx = ref_find(m, dstAddr & ~4095ull);
    unsigned sOff = (unsigned)(srcAddr & 4095u), dOff = (unsigned)(dstAddr & 4095u), i;
    if (dIdx < 0) return;
    for (i = 0; i < bytes; i++) {
        if (sIdx >= 0 && m->pages[sIdx].known[sOff + i]) {
            tmpData[i] = m->pages[sIdx].data[sOff + i];
            tmpKnown[i] = 1u;
        } else {
            tmpData[i] = 0u;
            tmpKnown[i] = 0u;
        }
    }
    for (i = 0; i < bytes; i++) {
        if (tmpKnown[i]) {
            m->pages[dIdx].data[dOff + i] = tmpData[i];
            m->pages[dIdx].known[dOff + i] = 1u;
        } else {
            m->pages[dIdx].known[dOff + i] = 0u;
        }
    }
}

static void verify_ref_model(const PAGING_PT_SHADOW* s, const REF_MODEL* m)
{
    unsigned t, b, p;
    CHECK(s->Used == m->count);
    for (t = 0; t < m->count; t++) {
        const PAGING_PT_SHADOW_SLOT* slot = PagingPtShadowFindTable(s, m->pages[t].phys);
        CHECK(slot != NULL);
        if (!slot) continue;
        for (b = 0; b < 4096u; b++) {
            unsigned k = (unsigned)((slot->Known[b >> 6] >> (b & 63u)) & 1ull);
            CHECK(k == m->pages[t].known[b]);
            if (k) {
                unsigned v = (unsigned)((slot->Entries[b >> 3] >> ((b & 7u) * 8u)) & 255ull);
                CHECK(v == m->pages[t].data[b]);
            }
        }
        for (p = 0; p < PAGING_PT_ENTRIES; p++) {
            unsigned allKnown = 1u;
            PAGING_PT_U64 expected = 0ull, actual = 0xdeadbeefull;
            for (b = 0; b < 8u; b++) {
                allKnown &= m->pages[t].known[p * 8u + b];
                expected |= (PAGING_PT_U64)m->pages[t].data[p * 8u + b] << (b * 8u);
            }
            int rc = PagingPtShadowReadSlot(slot, p, &actual);
            if (allKnown) {
                CHECK(rc == PAGING_PT_OK && actual == expected);
            } else {
                CHECK(rc == PAGING_PT_MISSING && actual == 0ull);
            }
        }
    }
}

static void test_differential_fuzz(unsigned capacity)
{
    static PAGING_PT_SHADOW_SLOT fuzzSlots[32];
    static REF_MODEL ref;
    PAGING_PT_SHADOW s = {0};
    PAGING_PT_U64 pageAddrs[16];
    PAGING_PT_U64 vals[16];
    unsigned i, step;
    memset(&ref, 0, sizeof(ref));
    CHECK(PagingPtShadowInit(&s, fuzzSlots, capacity) == PAGING_PT_OK);
    // Empty-table fill must be a clean no-op.
    CHECK(PagingPtShadowFill(&s, 0x10000ull, 4096ull, 0xCAFEBABEu) == PAGING_PT_OK && s.Used == 0u);
    for (i = 0; i < 16u; i++) {
        // Mix contiguous pages and hash-colliding strided pages.
        pageAddrs[i] = (i < 8u)
            ? (0x20000ull + (PAGING_PT_U64)i * 4096ull)
            : (0x100000ull + (PAGING_PT_U64)(i - 8u) * (PAGING_PT_U64)capacity * 4096ull);
        vals[0] = 0xA0B0C0D0E0F01020ull ^ ((PAGING_PT_U64)i * 0x101010101010101ull);
        CHECK(PagingPtShadowApply(&s, pageAddrs[i], 0u, 1u, vals, 1) == PAGING_PT_OK);
        ref_apply(&ref, pageAddrs[i], 0u, 1u, vals, 1);
    }
    // Seed 0x5A alternating partial-known byte patterns across pages 0..3.
    for (i = 0; i < 4u; i++) {
        unsigned b;
        PAGING_PT_U64 full[512];
        for (b = 0; b < 512u; b++) full[b] = 0x0102030405060708ull + (PAGING_PT_U64)b * 0x1111111111111111ull + i;
        CHECK(PagingPtShadowApply(&s, pageAddrs[i], 0u, 512u, full, 0) == PAGING_PT_OK);
        ref_apply(&ref, pageAddrs[i], 0u, 512u, full, 0);
        for (b = 0; b < 4096u; b++) {
            if (!((0x5Au >> (b & 7u)) & 1u)) {
                CHECK(PagingPtShadowCopyBytes(&s, 0ull, pageAddrs[i] + b, 1u, 0) == PAGING_PT_OK);
                ref_copy_bytes(&ref, 0ull, pageAddrs[i] + b, 1u, 0);
            }
        }
    }
    verify_ref_model(&s, &ref);

    for (step = 0; step < 600u; step++) {
        unsigned op = (unsigned)(rng_next() % 10u);
        if (op < 3u) {
            // Fill: small aligned, unaligned +4, multi-page direct probe, or huge range scan fallback.
            unsigned pIdx = (unsigned)(rng_next() % 16u);
            unsigned offDw = (unsigned)(rng_next() % 1024u);
            unsigned pat = (unsigned)rng_next();
            PAGING_PT_U64 phys = pageAddrs[pIdx] + (PAGING_PT_U64)offDw * 4ull;
            PAGING_PT_U64 bytes;
            if (op == 0u) {
                bytes = 4096ull;
                phys = pageAddrs[pIdx];
            } else if (op == 1u) {
                bytes = (PAGING_PT_U64)(1u + (unsigned)(rng_next() % 3000u)) * 4ull;
            } else {
                // Force scan fallback (> capacity / 4 pages) half the time.
                unsigned pages = (step & 1u) ? (capacity + 4u) : (1u + (unsigned)(rng_next() % 4u));
                bytes = (PAGING_PT_U64)pages * 4096ull;
                phys = pageAddrs[pIdx] + (PAGING_PT_U64)((rng_next() % 4u) * 4u);
            }
            CHECK(PagingPtShadowFill(&s, phys, bytes, pat) == PAGING_PT_OK);
            ref_fill(&ref, phys, bytes, pat);
        } else if (op < 8u) {
            // CopyBytes: 64B-aligned, 8B-aligned, same-phase unaligned, cross-phase, overlap, untracked.
            unsigned sIdx = (unsigned)(rng_next() % 17u);
            unsigned dIdx = (unsigned)(rng_next() % 16u);
            int tracked = (sIdx < 16u) && ((rng_next() % 5u) != 0u);
            unsigned mode = (unsigned)(rng_next() % 6u);
            unsigned sOff = 0u, dOff = 0u, len = 4096u;
            PAGING_PT_U64 sBase = (sIdx < 16u) ? pageAddrs[sIdx] : 0x9999000ull;
            PAGING_PT_U64 dBase = pageAddrs[dIdx];
            if (mode == 0u) {
                // Full-page 4096B or 64B-aligned block copy (including same-slot overlap).
                unsigned w = 1u + (unsigned)(rng_next() % 64u);
                sOff = (unsigned)(rng_next() % (65u - w)) * 64u;
                dOff = (unsigned)(rng_next() % (65u - w)) * 64u;
                len = w * 64u;
                if (step & 1u) sBase = dBase;
            } else if (mode == 1u) {
                // 8B-aligned copy, including same-slot overlap both directions.
                unsigned q = 1u + (unsigned)(rng_next() % 64u);
                sOff = (unsigned)(rng_next() % (513u - q)) * 8u;
                dOff = (unsigned)(rng_next() % (513u - q)) * 8u;
                len = q * 8u;
                if (step & 1u) sBase = dBase;
            } else if (mode == 2u) {
                // Same-phase unaligned copy (exercises head/mid/tail path).
                unsigned phase = 1u + (unsigned)(rng_next() % 7u);
                len = 16u + (unsigned)(rng_next() % 512u);
                sOff = ((unsigned)(rng_next() % 400u) * 8u) + phase;
                dOff = ((unsigned)(rng_next() % 400u) * 8u) + phase;
                if (step & 1u) {
                    sBase = dBase;
                    sOff = ((unsigned)(rng_next() % 32u) * 8u) + phase;
                    dOff = ((unsigned)(rng_next() % 32u) * 8u) + phase;
                }
            } else if (mode == 3u) {
                // Cross-phase unaligned copy (scalar path) including overlap.
                len = 1u + (unsigned)(rng_next() % 192u);
                sOff = (unsigned)(rng_next() % (4097u - len));
                dOff = (unsigned)(rng_next() % (4097u - len));
                if (step & 1u) sBase = dBase;
            } else if (mode == 4u) {
                // Self-copy no-op check (src == dst, sOff == dOff).
                len = 1u + (unsigned)(rng_next() % 4096u);
                sOff = (unsigned)(rng_next() % (4097u - len));
                dOff = sOff;
                sBase = dBase;
                tracked = 1;
            } else {
                // Untracked clear across arbitrary bit/word boundaries.
                len = 1u + (unsigned)(rng_next() % 4096u);
                dOff = (unsigned)(rng_next() % (4097u - len));
                sOff = 0u;
                tracked = 0;
            }
            CHECK(PagingPtShadowCopyBytes(&s, sBase + sOff, dBase + dOff, len, tracked) == PAGING_PT_OK);
            ref_copy_bytes(&ref, sBase + sOff, dBase + dOff, len, tracked);
        } else if (op == 8u) {
            // PagingPtShadowCopy (PTE-level copy, including overlap and missing source).
            unsigned sIdx = (unsigned)(rng_next() % 17u);
            unsigned dIdx = (unsigned)(rng_next() % 16u);
            unsigned cnt = 1u + (unsigned)(rng_next() % 512u);
            unsigned sFirst = (unsigned)(rng_next() % (513u - cnt));
            unsigned dFirst = (unsigned)(rng_next() % (513u - cnt));
            PAGING_PT_U64 sBase = (sIdx < 16u) ? pageAddrs[sIdx] : 0x8888000ull;
            PAGING_PT_U64 dBase = pageAddrs[dIdx];
            if (step & 1u) sBase = dBase;
            CHECK(PagingPtShadowCopy(&s, sBase, sFirst, dBase, dFirst, cnt) == PAGING_PT_OK);
            ref_copy_bytes(&ref, sBase + (PAGING_PT_U64)sFirst * 8ull,
                dBase + (PAGING_PT_U64)dFirst * 8ull, cnt * 8u, 1);
        } else {
            // Apply fresh PTEs.
            unsigned pIdx = (unsigned)(rng_next() % 16u);
            unsigned cnt = 1u + (unsigned)(rng_next() % 16u);
            unsigned first = (unsigned)(rng_next() % (513u - cnt));
            for (i = 0; i < cnt; i++) vals[i] = rng_next();
            CHECK(PagingPtShadowApply(&s, pageAddrs[pIdx], first, cnt, vals, 0) == PAGING_PT_OK);
            ref_apply(&ref, pageAddrs[pIdx], first, cnt, vals, 0);
        }
        if ((step % 50u) == 49u) verify_ref_model(&s, &ref);
    }
    verify_ref_model(&s, &ref);
}

static void test_boundaries_and_large_tables(void)
{
    static PAGING_PT_SHADOW_SLOT smallSlots[4];
    PAGING_PT_SHADOW s = {0};
    PAGING_PT_U64 v = 0, initVal = 0x1122334455667788ull;
    const unsigned caps[2] = { 4096u, 16384u };
    unsigned c, i;

    // Boundary wraparound and top-of-48-bit-space validation.
    CHECK(PagingPtShadowInit(&s, smallSlots, 4u) == PAGING_PT_OK);
    CHECK(PagingPtShadowApply(&s, 0xfffffffff000ull, 0u, 1u, &initVal, 1) == PAGING_PT_OK);
    CHECK(PagingPtShadowFill(&s, 0xfffffffffffff000ull, 4096ull, 0x12345678u) == PAGING_PT_INVALID);
    CHECK(PagingPtShadowFill(&s, 0xfffffffffffcull, 8ull, 0x12345678u) == PAGING_PT_INVALID);
    CHECK(PagingPtShadowFill(&s, 0xfffffffff000ull, 0ull, 0x12345678u) == PAGING_PT_INVALID);
    CHECK(PagingPtShadowFill(&s, 0xfffffffff000ull, 4096ull, 0xA55A1234u) == PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s, 0xfffffffff000ull, 511u, &v) == PAGING_PT_OK && v == 0xA55A1234A55A1234ull);
    CHECK(PagingPtShadowFill(&s, 0xfffffffffffcull, 4ull, 0xDEADBEEFu) == PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s, 0xfffffffff000ull, 511u, &v) == PAGING_PT_OK && v == 0xDEADBEEFA55A1234ull);
    CHECK(PagingPtShadowCopyBytes(&s, 0xfffffffffffff000ull, 0xfffffffff000ull, 8u, 1) == PAGING_PT_INVALID);
    CHECK(PagingPtShadowCopyBytes(&s, 0xfffffffff000ull, 0xfffffffffffff000ull, 8u, 1) == PAGING_PT_INVALID);

    // Exhaustive ClearSlotKnownBits edge lengths around 64-bit word boundaries.
    for (i = 0; i < 64u; i++) {
        unsigned off = i;
        unsigned lens[6] = { 1u, 2u, 63u, 64u, 65u, 130u };
        unsigned k;
        for (k = 0; k < 6u; k++) {
            unsigned len = lens[k];
            unsigned b;
            CHECK(PagingPtShadowFill(&s, 0xfffffffff000ull, 4096ull, 0x33445566u) == PAGING_PT_OK);
            CHECK(PagingPtShadowCopyBytes(&s, 0ull, 0xfffffffff000ull + off, len, 0) == PAGING_PT_OK);
            for (b = 0; b < 256u; b++) {
                unsigned bit = (unsigned)((smallSlots[3].Known[b >> 6] >> (b & 63u)) & 1ull);
                unsigned exp = (b >= off && b < off + len) ? 0u : 1u;
                CHECK(bit == exp);
            }
        }
    }

    // Large 4096-slot and 16384-slot tables: test direct-probe AND scan-fallback boundaries.
    for (c = 0; c < 2u; c++) {
        unsigned cap = caps[c];
        unsigned active = (cap * 3u) / 4u;
        unsigned threshold = cap / 4u;
        PAGING_PT_SHADOW_SLOT* big = (PAGING_PT_SHADOW_SLOT*)calloc(cap, sizeof(*big));
        PAGING_PT_U64 ptes[512];
        CHECK(big != NULL);
        if (!big) continue;
        for (i = 0; i < 512u; i++) ptes[i] = 0x400000000ull + (PAGING_PT_U64)i;
        CHECK(PagingPtShadowInit(&s, big, cap) == PAGING_PT_OK);
        for (i = 0; i < active; i++) {
            CHECK(PagingPtShadowApply(&s, 0x10000000ull + (PAGING_PT_U64)i * 4096ull, 0u, 512u, ptes, 1) == PAGING_PT_OK);
        }
        // Single-page direct probe fill.
        CHECK(PagingPtShadowFill(&s, 0x10000000ull + 77ull * 4096ull, 4096ull, 0x11112222u) == PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + 77ull * 4096ull, 0u, &v) == PAGING_PT_OK && v == 0x1111222211112222ull);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + 77ull * 4096ull, 511u, &v) == PAGING_PT_OK && v == 0x1111222211112222ull);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + 78ull * 4096ull, 0u, &v) == PAGING_PT_OK && v == ptes[0]);

        // Exact threshold (pageCount == cap / 4 -> direct probe) with +4 leading & -4 trailing edge.
        CHECK(PagingPtShadowFill(&s, 0x10000000ull + 4ull, (PAGING_PT_U64)threshold * 4096ull - 8ull, 0x33334444u) == PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull, 0u, &v) == PAGING_PT_OK &&
              v == ((0x33334444ull << 32) | (ptes[0] & 0xffffffffull)));
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)(threshold - 1u) * 4096ull, 511u, &v) == PAGING_PT_OK &&
              v == ((ptes[511] & 0xffffffff00000000ull) | 0x33334444ull));
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)threshold * 4096ull, 0u, &v) == PAGING_PT_OK &&
              v == ptes[0]);

        // Just above threshold (pageCount == cap / 4 + 1 -> scan fallback).
        CHECK(PagingPtShadowFill(&s, 0x10000000ull + (PAGING_PT_U64)threshold * 4096ull,
            (PAGING_PT_U64)(threshold + 1u) * 4096ull, 0x55556666u) == PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)threshold * 4096ull, 0u, &v) == PAGING_PT_OK &&
              v == 0x5555666655556666ull);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)(threshold * 2u) * 4096ull, 511u, &v) == PAGING_PT_OK &&
              v == 0x5555666655556666ull);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)(threshold * 2u + 1u) * 4096ull, 0u, &v) == PAGING_PT_OK &&
              v == ptes[0]);

        // Full-page CopyBytes on large table.
        CHECK(PagingPtShadowCopyBytes(&s, 0x10000000ull + (PAGING_PT_U64)threshold * 4096ull,
            0x10000000ull + (PAGING_PT_U64)(active - 1u) * 4096ull, 4096u, 1) == PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s, 0x10000000ull + (PAGING_PT_U64)(active - 1u) * 4096ull, 256u, &v) == PAGING_PT_OK &&
              v == 0x5555666655556666ull);
        free(big);
    }
}

// The first page is at home. The other three sit behind a cluster that wraps from the last slot.
// Preserve the half entries at both ends, skip the missing page and leave the blockers alone.
static void test_fill_collision_suffix(void)
{
    const unsigned cap = 1031u;
    const PAGING_PT_U64 page = 4096ull;
    const PAGING_PT_U64 first = (cap - 2u) * page;
    const PAGING_PT_U64 cluster = first + (cap + 1u) * page;
    const PAGING_PT_U64 seed = 0x1122334455667788ull;
    PAGING_PT_SHADOW s = {0};
    PAGING_PT_SHADOW_SLOT* storage = (PAGING_PT_SHADOW_SLOT*)calloc(cap, sizeof(*storage));
    const PAGING_PT_SHADOW_SLOT* last;
    PAGING_PT_U64 v;
    unsigned i;
    CHECK(storage != NULL);
    if (!storage) return;
    CHECK(PagingPtShadowInit(&s, storage, cap) == PAGING_PT_OK);
    for (i = 0; i < 511u; ++i)
        CHECK(PagingPtShadowApply(&s, cluster + i * page, 0, 1, &seed, 1) == PAGING_PT_OK);
    for (i = 0; i < 5u; ++i)
        if (i != 2u) CHECK(PagingPtShadowApply(&s, first + i * page, 0, 1, &seed, 1) == PAGING_PT_OK);

    for (i = 0; i < 2u; ++i) {
        PAGING_PT_U64 start = first + i * page;
        CHECK(PagingPtShadowApply(&s, start, 0, 1, &seed, 0) == PAGING_PT_OK);
        CHECK(PagingPtShadowFill(&s, start + 4u, (5u - i) * page - 8u, 0xA1B2C3D4u) == PAGING_PT_OK);
        CHECK(PagingPtShadowRead(&s, start, 0, &v) == PAGING_PT_OK &&
              v == 0xA1B2C3D455667788ull);
        CHECK(PagingPtShadowRead(&s, start, 511, &v) == PAGING_PT_OK && v == 0xA1B2C3D4A1B2C3D4ull);
        CHECK(PagingPtShadowFindTable(&s, first + 2u * page) == NULL && s.Used == 515u);
        if (!i) CHECK(PagingPtShadowRead(&s, first + page, 0, &v) == PAGING_PT_OK && v == 0xA1B2C3D4A1B2C3D4ull);
        CHECK(PagingPtShadowRead(&s, first + 3u * page, 256, &v) == PAGING_PT_OK && v == 0xA1B2C3D4A1B2C3D4ull);
        last = PagingPtShadowFindTable(&s, first + 4u * page);
        CHECK(last && last->Known[63] == 0x0FFFFFFFFFFFFFFFull);
        CHECK(PagingPtShadowRead(&s, first + 4u * page, 511, &v) == PAGING_PT_MISSING && !v);
        CHECK(PagingPtShadowRead(&s, cluster, 0, &v) == PAGING_PT_OK && v == seed);
    }
    free(storage);
}

int main(void)
{
    PAGING_PT_SHADOW s={0};PAGING_PT_U64 values[512],v=123;unsigned i;
    CHECK(PagingPtShadowTableCount(1ull<<30,4)==515);
    CHECK(PagingPtShadowTableCount(1ull<<30,3)==514);
    CHECK(PagingPtShadowTableCount(1ull<<30,2)==513);
    CHECK(PagingPtShadowTableCount((1ull<<30)+1,2)==0);
    CHECK(PagingPtShadowTableCount((1ull<<30)+1,4)==517);
    CHECK(PagingPtShadowTableCount(0,4)==0);
    CHECK(PagingPtShadowTableCount((1ull<<48)+1,4)==0);
    CHECK(PagingPtShadowTableCount(1,0)==0);
    CHECK(PagingPtShadowTableCount(1,5)==0);
    CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK);
    for(i=0;i<512;i++)values[i]=0x123400000ull+i;
    CHECK(PagingPtShadowRead(&s,0,0,&v)==PAGING_PT_MISSING && v==0);
    CHECK(PagingPtShadowApply(&s,0,0,1,values,0)==PAGING_PT_MISSING && !s.Used);
    CHECK(PagingPtShadowApply(&s,0,63,2,values,1)==PAGING_PT_OK && s.Used==1);
    CHECK(PagingPtShadowRead(&s,0,62,&v)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowRead(&s,0,63,&v)==PAGING_PT_OK && v==values[0]);
    CHECK(PagingPtShadowRead(&s,0,64,&v)==PAGING_PT_OK && v==values[1]);
    // Split a full-table update as the current GPU builder splits512 PTEs.
    CHECK(PagingPtShadowApply(&s,0,0,480,values,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,480,&v)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowApply(&s,0,480,32,values+480,0)==PAGING_PT_OK);
    for(i=0;i<512;i++)CHECK(PagingPtShadowRead(&s,0,i,&v)==PAGING_PT_OK && v==values[i]);
    // Explicit invalidation is a known zero, not an absent table entry.
    v=0;CHECK(PagingPtShadowApply(&s,0,64,1,&v,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,64,&v)==PAGING_PT_OK && v==0);
    // All four physical pages hash to one bucket; collisions must retain identity.
    for(i=1;i<4;i++)CHECK(PagingPtShadowApply(&s,(PAGING_PT_U64)i*16384,0,1,values+i,1)==PAGING_PT_OK);
    for(i=1;i<4;i++)CHECK(PagingPtShadowRead(&s,(PAGING_PT_U64)i*16384,0,&v)==PAGING_PT_OK && v==values[i]);
    memcpy(before,slots,sizeof(slots));
    CHECK(PagingPtShadowCanApply(&s,0,0,1,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowCanApply(&s,65536,0,1,1)==PAGING_PT_FULL);
    CHECK(PagingPtShadowCanApply(&s,65536,0,1,0)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowCanApply(&s,0,512,1,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowApply(&s,65536,0,1,values,1)==PAGING_PT_FULL);
    CHECK(PagingPtShadowApply(&s,65536,0,1,values,0)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowApply(&s,0,511,2,values,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowApply(&s,1,0,1,values,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowApply(&s,1ull<<48,0,1,values,1)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowApply(&s,0,0,0,values,0)==PAGING_PT_INVALID);
    CHECK(PagingPtShadowApply(&s,0,0,1,NULL,0)==PAGING_PT_INVALID);
    CHECK(memcmp(before,slots,sizeof(slots))==0 && s.Used==4);
    // Existing tables remain writable even when registration storage is full.
    CHECK(PagingPtShadowApply(&s,0,0,1,values+7,0)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0,0,&v)==PAGING_PT_OK && v==values[7]);
    CHECK(PagingPtShadowInit(&s,slots,4)==PAGING_PT_OK && !s.Used);
    CHECK(PagingPtShadowRead(&s,0,63,&v)==PAGING_PT_MISSING);
    CHECK(PagingPtShadowApply(&s,0xfffffffff000ull,511,1,values,1)==PAGING_PT_OK);
    CHECK(PagingPtShadowRead(&s,0xfffffffff000ull,511,&v)==PAGING_PT_OK && v==values[0]);
    test_copy();
    test_fill();
    test_half_knowledge();
    test_byte_copy();
    test_staged_cycle();
    test_graph_shadow_batches();
    test_differential_fuzz(32u);
    test_differential_fuzz(23u);
    test_boundaries_and_large_tables();
    test_fill_collision_suffix();
    printf("%u checks, %u failures: %s\n",checks,failures,failures?"FAIL":"PASS");
    return failures?1:0;
}
