/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "../blit_plan.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); exit(1); } } while(0)

static unsigned int RunOracle(unsigned int bpp, unsigned int srcPitch, unsigned int dstPitch)
{
    BC250_BLIT_SURFACE src={8,7,srcPitch,(unsigned long long)srcPitch*7u,bpp};
    BC250_BLIT_SURFACE dst={11,9,dstPitch,(unsigned long long)dstPitch*9u,bpp};
    BC250_BLIT_RECT sr={2,1,7,6},dr={4,3,9,8},dirty;
    BC250_BLIT_PLAN p;
    unsigned char source[1024], actual[1024], expected[1024];
    unsigned int i,x,y,row,cases=0;
    int l,t,r,b;
    CHECK(src.Bytes<=sizeof(source) && dst.Bytes<=sizeof(actual));
    for(i=0;i<(unsigned int)src.Bytes;i++) source[i]=(unsigned char)(i*37u+13u);
    /* Independent pixel oracle uses absolute coordinates. Padding and unaffected
     * pixels must stay sentinel-filled. Includes empty/disjoint/overlapping clips. */
    for(l=0;l<=11;l++) for(r=l;r<=11;r++)
    for(t=0;t<=9;t++) for(b=t;b<=9;b++) {
        BC250_BLIT_RESULT result;
        int hasPixels=0;
        dirty.Left=l;dirty.Top=t;dirty.Right=r;dirty.Bottom=b;
        memset(actual,0xcc,(size_t)dst.Bytes);memset(expected,0xcc,(size_t)dst.Bytes);
        result=Bc250PlanBlt(&src,&dst,&sr,&dr,&dirty,&p);
        CHECK(result!=Bc250BltInvalid);
        for(y=0;y<dst.Height;y++) for(x=0;x<dst.Width;x++) {
            if((int)x>=l && (int)x<r && (int)y>=t && (int)y<b &&
               (int)x>=dr.Left && (int)x<dr.Right && (int)y>=dr.Top && (int)y<dr.Bottom) {
                unsigned int sx=x-4u+2u,sy=y-3u+1u;
                memcpy(expected+(size_t)y*dst.Pitch+(size_t)x*bpp,
                       source+(size_t)sy*src.Pitch+(size_t)sx*bpp,bpp);
                hasPixels=1;
            }
        }
        CHECK(result==(hasPixels ? Bc250BltCopy : Bc250BltEmpty));
        if(result==Bc250BltCopy) for(row=0;row<p.Rows;row++)
            memcpy(actual+p.DestinationOffset+(unsigned long long)row*p.DestinationPitch,
                   source+p.SourceOffset+(unsigned long long)row*p.SourcePitch,p.RowBytes);
        else CHECK(!p.Rows && !p.RowBytes && !p.SourceOffset && !p.DestinationOffset);
        CHECK(memcmp(actual,expected,(size_t)dst.Bytes)==0);cases++;
    }
    CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltCopy && p.Rows==5 && p.RowBytes==5u*bpp);
    CHECK(p.SourceOffset==(unsigned long long)src.Pitch+2u*bpp);
    CHECK(p.DestinationOffset==(unsigned long long)3u*dst.Pitch+4u*bpp);
    return cases;
}

int main(void)
{
    BC250_BLIT_SURFACE src={8,7,40,280,4u};
    BC250_BLIT_SURFACE dst={11,9,48,432,4u};
    BC250_BLIT_SURFACE src8={8,7,72,504,8u};
    BC250_BLIT_SURFACE dst8={11,9,96,864,8u};
    BC250_BLIT_RECT sr={2,1,7,6},dr={4,3,9,8},dirty;
    BC250_BLIT_PLAN p;
    unsigned int cases=0,badBpp;
    static const unsigned int unsupported[]={0u,1u,2u,3u,5u,6u,7u,12u,16u};
    /* 4-byte rows (8-bit RGB and 10-bit A2B10G10R10) and 8-byte rows (A16B16G16R16F). */
    cases+=RunOracle(4u,40u,48u);
    cases+=RunOracle(8u,72u,96u);
    CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltCopy && p.Rows==5 && p.RowBytes==20);
    CHECK(Bc250PlanBlt(&src8,&dst8,&sr,&dr,NULL,&p)==Bc250BltCopy && p.Rows==5 && p.RowBytes==40 &&
          p.SourceOffset==72u+16u && p.DestinationOffset==3u*96u+32u);
    dst.Bytes--;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid && p.Rows==0);dst.Bytes++;
    /* Mismatched pixel widths (4-byte vs 8-byte) are refused. */
    CHECK(Bc250PlanBlt(&src,&dst8,&sr,&dr,NULL,&p)==Bc250BltInvalid);
    CHECK(Bc250PlanBlt(&src8,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid);
    /* Unsupported pixel byte widths are refused. */
    for(badBpp=0;badBpp<sizeof(unsupported)/sizeof(unsupported[0]);badBpp++) {
        BC250_BLIT_SURFACE s={8,7,128,896,unsupported[badBpp]};
        BC250_BLIT_SURFACE d={11,9,192,1728,unsupported[badBpp]};
        CHECK(Bc250PlanBlt(&s,&d,&sr,&dr,NULL,&p)==Bc250BltInvalid);
    }
    /* 8-byte surface pitch must be a multiple of 8 bytes and hold width * 8. */
    src8.Pitch=68u;CHECK(Bc250PlanBlt(&src8,&dst8,&sr,&dr,NULL,&p)==Bc250BltInvalid);src8.Pitch=72u;
    src8.Pitch=56u;CHECK(Bc250PlanBlt(&src8,&dst8,&sr,&dr,NULL,&p)==Bc250BltInvalid);src8.Pitch=72u;
    src8.Width=(~0u/8u)+1u;CHECK(Bc250PlanBlt(&src8,&dst8,&sr,&dr,NULL,&p)==Bc250BltInvalid);src8.Width=8u;
    dr.Right++;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid);dr.Right--;
    dirty=dr;dirty.Left=-1;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,&dirty,&p)==Bc250BltInvalid);
    dirty=dr;dirty.Right=12;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,&dirty,&p)==Bc250BltInvalid);
    sr.Left=INT_MIN;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid);sr.Left=2;
    src.Width=UINT_MAX;CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid);
    CHECK(Bc250PlanBlt(NULL,&dst,&sr,&dr,NULL,&p)==Bc250BltInvalid);
    CHECK(Bc250PlanBlt(&dst,&dst,&dr,&dr,NULL,NULL)==Bc250BltInvalid);
    /* Large byte offsets must not truncate at 32 bits, for 4-byte and 8-byte pixels. */
    src.Width=dst.Width=1;src.Height=dst.Height=INT_MAX;
    src.Pitch=dst.Pitch=0xfffffffcu;
    src.Bytes=dst.Bytes=(unsigned long long)src.Pitch*src.Height;
    sr.Left=dr.Left=0;sr.Right=dr.Right=1;
    sr.Top=dr.Top=INT_MAX-1;sr.Bottom=dr.Bottom=INT_MAX;
    CHECK(Bc250PlanBlt(&src,&dst,&sr,&dr,NULL,&p)==Bc250BltCopy);
    CHECK(p.SourceOffset==(unsigned long long)(INT_MAX-1)*0xfffffffcu && p.Rows==1 && p.RowBytes==4u);
    src8.Width=dst8.Width=1;src8.Height=dst8.Height=INT_MAX;
    src8.Pitch=dst8.Pitch=0xfffffff8u;
    src8.Bytes=dst8.Bytes=(unsigned long long)src8.Pitch*src8.Height;
    CHECK(Bc250PlanBlt(&src8,&dst8,&sr,&dr,NULL,&p)==Bc250BltCopy);
    CHECK(p.SourceOffset==(unsigned long long)(INT_MAX-1)*0xfffffff8u && p.Rows==1 && p.RowBytes==8u);
    printf("PASS %u independent pixel-oracle cases (4-byte and 8-byte), padding, invalid geometry and 64-bit offsets\n",cases);
    return 0;
}
