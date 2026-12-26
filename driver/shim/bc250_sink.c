/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "bc250_sink.h"
#include "bc250_dp_train.h"
#include "bc250_dp_cec.h"
#include "dpcd_constants.inc"
#include "../kmd/dpaux.h"
#include <string.h>

typedef struct GUARDED_IO {
    BC250_DISP_IO* Raw;
    const BC250_SINK_GUARD* Guard;
    int Cleanup;
} GUARDED_IO;
static long readIo(void* context,unsigned long reg,unsigned long* value)
{
    GUARDED_IO* g=context;
    if(!g->Cleanup && !g->Guard->Current(g->Guard->Context))return BC250_DISP_STATUS_BUSY;
    return g->Raw->Read(g->Raw->Context,reg,value);
}
static long writeIo(void* context,unsigned long reg,unsigned long value)
{
    GUARDED_IO* g=context;
    if(!g->Cleanup && !g->Guard->Current(g->Guard->Context))return BC250_DISP_STATUS_BUSY;
    return g->Raw->Write(g->Raw->Context,reg,value);
}
static void stallIo(void* context,unsigned long us)
{
    GUARDED_IO* g=context;
    g->Raw->Stall(g->Raw->Context,us);
}

long Bc250SinkDiscover(BC250_DISP_IO* raw,const BC250_SINK_GUARD* guard,unsigned long maxDpClock,
    unsigned long maxTmdsClock,unsigned long maxWidth,unsigned long maxHeight,BC250_SINK* r)
{
    BC250_AUX_SESSION aux={0};BC250_DDC_SESSION ddc={0};BC250_DISP_IO io;
    GUARDED_IO g={raw,guard,0};long status,close;unsigned long reason,maxClock;
    if(!r)return BC250_DISP_STATUS_INVALID;
    memset(r,0,sizeof(*r));r->Status=BC250_DISP_STATUS_INVALID;
    if(!raw || !guard || !guard->Current || !raw->Read || !raw->Write || !raw->Stall ||
       !maxDpClock || !maxTmdsClock || !maxWidth || !maxHeight)return r->Status;
    io=*raw;io.Context=&g;io.Read=readIo;io.Write=writeIo;io.Stall=stallIo;
    r->AuxStatus=r->DdcStatus=BC250_DISP_STATUS_NOT_SUPPORTED;
    if(!guard->Current(guard->Context)) {status=BC250_DISP_STATUS_BUSY;goto done;}
    r->Phase=BC250_SINK_PHASE_AUX_OPEN;
    status=Bc250AuxOpenForDetection(&aux,&io);
    if(status>=0) {
        r->Phase=BC250_SINK_PHASE_DPCD;
        status=Bc250AuxDpcdRead(&aux,0,r->Dpcd,sizeof(r->Dpcd));
        if(status>=0) {
            // DPCD success fixes the protocol. An unsupported DP receiver is
            // not reclassified as TMDS just because its mode or EDID fails.
            r->Kind=BC250_SINK_DP;
            // GitHub #45 review: a failed read of the port leaves the class that DPCD 0x005 gives, as Linux does.
            if(Bc250DpDownstreamPortReadable(r->Dpcd))
                r->DownstreamRead=Bc250AuxDpcdRead(&aux,BC250_DP_DOWNSTREAM_PORT_DPCD,r->DownstreamPort,
                    sizeof(r->DownstreamPort))>=0;
            if(!r->DownstreamRead)memset(r->DownstreamPort,0,sizeof(r->DownstreamPort));
            {
                uint32_t converter;
                r->MaxPixelClockKhz=Bc250DpSinkMaxPixelClock(r->Dpcd,r->DownstreamRead?r->DownstreamPort:NULL,
                    &r->DownstreamType,&converter);
                r->DownstreamKhz=converter;
            }
            if(!r->MaxPixelClockKhz) status=BC250_DISP_STATUS_NOT_SUPPORTED;
            else {
                {
                    unsigned extRead=0,feat0Read=0,feat1Read=0,dscRead=0,fecRead=0,pconRead=0;
                    unsigned char feat0=0,feat1=0,dscByte=0,fecByte=0,postFrl=0,txStat=0;
                    const unsigned char *effCaps=r->Dpcd;
                    if(Bc250DpExtCapsPresent(r->Dpcd)) {
                        extRead=Bc250AuxDpcdRead(&aux,BC250_DP_EXT_CAP_DPCD,r->ExtDpcd,sizeof(r->ExtDpcd))>=0;
                        if(extRead && Bc250DpExtCapsValid(r->Dpcd,r->ExtDpcd)) effCaps=r->ExtDpcd;
                        else { extRead=0; memset(r->ExtDpcd,0,sizeof(r->ExtDpcd)); }
                    }
                    if(Bc250DpRevAtLeast13(r->Dpcd,extRead?r->ExtDpcd:NULL)) {
                        feat0Read=Bc250AuxDpcdRead(&aux,BC250_DP_DPRX_FEATURE_DPCD,&feat0,1)>=0;
                        feat1Read=Bc250AuxDpcdRead(&aux,BC250_DP_DPRX_FEATURE_CONT1_DPCD,&feat1,1)>=0;
                    }
                    if(Bc250DpRevAtLeast14(r->Dpcd,extRead?r->ExtDpcd:NULL)) {
                        r->DscDpcdRead=Bc250AuxDpcdRead(&aux,BC250_DP_DSC_SUPPORT_DPCD,r->DscDpcd,sizeof(r->DscDpcd))>=0;
                        if(r->DscDpcdRead) {
                            dscRead=1u;
                            dscByte=r->DscDpcd[0];
                            if(r->DownstreamRead && (dscByte & 0x03u)) {
                                r->DscBranchRead=Bc250AuxDpcdRead(&aux,BC250_DP_DSC_BRANCH_DPCD,r->DscBranchDpcd,sizeof(r->DscBranchDpcd))>=0;
                                if(!r->DscBranchRead)memset(r->DscBranchDpcd,0,sizeof(r->DscBranchDpcd));
                            }
                            (void)Bc250DpDscParseDpcd(r->DscDpcd,r->DscBranchRead?r->DscBranchDpcd:NULL,&r->DscCaps);
                        } else {
                            memset(r->DscDpcd,0,sizeof(r->DscDpcd));
                        }
                        fecRead=Bc250AuxDpcdRead(&aux,BC250_DP_FEC_CAP_DPCD,&fecByte,1)>=0;
                    }
                    if(r->DownstreamRead && Bc250DpPconMaxFrlGbps(effCaps,r->DownstreamPort,r->DownstreamType)>0u) {
                        if(Bc250AuxDpcdRead(&aux,BC250_DP_PCON_POST_FRL_DPCD,&postFrl,1)>=0 &&
                           Bc250AuxDpcdRead(&aux,BC250_DP_PCON_TX_STATUS_DPCD,&txStat,1)>=0)
                            pconRead=1u;
                    }
                    Bc250DpDecodeExtCaps(r->Dpcd,extRead?r->ExtDpcd:NULL,
                        feat0Read,feat0,feat1Read,feat1,
                        dscRead,dscByte,fecRead,fecByte,r->DownstreamRead?r->DownstreamPort:NULL,
                        r->DownstreamType,pconRead,postFrl,txStat,&r->ExtCaps);
                    r->Phase=BC250_SINK_PHASE_AUX_EDID;
                    status=Bc250AuxReadEdid(&aux,r->Edid,sizeof(r->Edid),&r->EdidLength);
                    // Probe optional DPCD 0x3000 CEC tunneling capability AFTER EDID so a NACKing
                    // or slow dongle can never starve EDID or fail sink discovery.
                    if(status>=0 && Bc250DpCecProbeEligible(r->Dpcd,extRead?r->ExtDpcd:NULL)) {
                        unsigned char cecCaps=0u;
                        if(Bc250AuxDpcdRead(&aux,DP_CEC_TUNNELING_CAPABILITY,&cecCaps,1)>=0) {
                            r->CecCaps=cecCaps;
                            r->CecCapsRead=1u;
                        }
                    }
                }
            }
        }
    }
    g.Cleanup=1;close=Bc250AuxClose(&aux);g.Cleanup=0;
    r->AuxStatus=status;
    if(close<0) {r->CleanupStatus=close;status=close;goto done;}
    if(!guard->Current(guard->Context)) {status=BC250_DISP_STATUS_BUSY;goto done;}
    if(r->Kind==BC250_SINK_DP) {if(status<0)goto done;}
    else {
        // A failed AUX packet is insufficient evidence of a passive adapter.
        // Require its positive ID before choosing TMDS or writing a link mode.
        r->Phase=BC250_SINK_PHASE_DDC_OPEN;
        status=bc250_ddc_open(&ddc,&io);
        if(status>=0) {
            r->Phase=BC250_SINK_PHASE_ADAPTER;
            status=bc250_ddc_read_adapter(&ddc,&r->Adapter);
            if(status>=0 && (!r->Adapter.type || !r->Adapter.max_tmds_khz)) status=BC250_DISP_STATUS_NOT_SUPPORTED;
            if(status>=0) {
                r->MaxPixelClockKhz=r->Adapter.max_tmds_khz;
                r->Phase=BC250_SINK_PHASE_DDC_EDID;
                status=bc250_ddc_read_edid(&ddc,r->Edid,sizeof(r->Edid),&r->EdidLength);
            }
        }
        g.Cleanup=1;close=bc250_ddc_close(&ddc);g.Cleanup=0;
        r->DdcStatus=status;
        if(close<0) {r->CleanupStatus=close;status=close;goto done;}
        if(status<0)goto done;
    }
    if(!guard->Current(guard->Context)) {status=BC250_DISP_STATUS_BUSY;goto done;}
    r->Phase=BC250_SINK_PHASE_PARSE;
    reason=Bc250EdidParse(r->Edid,r->EdidLength,&r->Info);
    if(reason!=BC250_EDID_OK && reason!=BC250_EDID_EXTENSION_DROPPED) {
        status=BC250_DISP_STATUS_MISMATCH;goto done;
    }
    if(r->Kind!=BC250_SINK_DP)r->Kind=r->Info.Hdmi?BC250_SINK_HDMI:BC250_SINK_DVI;
    // BD-139: a DP sink is bounded by its own link (Bc250DpSinkMaxPixelClock above) and the DP ceiling, a TMDS sink by
    // its adapter, its HDMI data block and the TMDS ceiling.
    maxClock=r->Kind==BC250_SINK_DP?maxDpClock:maxTmdsClock;
    if(maxClock<r->MaxPixelClockKhz)r->MaxPixelClockKhz=maxClock;
    r->TargetCount=Bc250EdidTargetList(&r->Info,r->MaxPixelClockKhz,maxWidth,maxHeight,r->Targets,BC250_EDID_MAX_MODES);
    if(!r->TargetCount) {status=BC250_DISP_STATUS_NOT_SUPPORTED;goto done;}
    r->Phase=BC250_SINK_PHASE_READY;status=0;
done:
    raw->Reads=io.Reads;raw->Writes=io.Writes;raw->Refusals=io.Refusals;raw->StalledUs=io.StalledUs;
    if(!guard->Current(guard->Context) && !r->CleanupStatus)status=BC250_DISP_STATUS_BUSY;
    r->Status=status;return status;
}
