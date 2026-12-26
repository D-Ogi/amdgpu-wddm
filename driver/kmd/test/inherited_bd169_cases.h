/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// BD-169: a start that 0.7.216.63 completed with a validated pipe must still
// complete. 0.7.216.64 sent every inherited timing above 300 MHz down the fixed
// inherited route (modeset.c) and let a connector refusal fail the adapter start
// (pnp.c). Together they publish one source mode instead of fifteen on a board
// whose pipe classifies, and fail the start outright when it does not.
//
// What the start may keep is one pipe: stable, validated, identity, with only
// programmable connector admission missing. An unreadable pipe, a moving pipe,
// an unhandled fetch layout and a refusal whose own cleanup failed are not that,
// and each still fails the start. Equal source and target sizes establish none
// of it, and a mode-list entry is not a contract.
//
// The first group carries the register words GitHub #40's board logged on
// 0.7.216.61 (Acer KG271U on DP, 2560x1440, pitch 10240, MPCC mode 1 with a
// disconnected-looking bottom selector, MPC_OUT0_MUX 0x01440000, OTG1 not
// master, tiling 0x80). Inference, marked as such: the kept log carries no
// totals and no AUTOCAL/DSCL_CONTROL (those two reads are newer than that
// build), so the totals here are the CVT-RB 120 Hz tuple of that active size
// and AUTOCAL is manual, the firmware's ordinary state.
static void Bd169Field40Pipe(void)
{
    pipeRegisters[BC250_REG_DMU_MPCC0_MPCC_BOT_SEL/4]=0x00000000;
    pipeRegisters[BC250_REG_DMU_MPCC0_MPCC_CONTROL/4]=0xFFFF0461;
    pipeRegisters[BC250_REG_DMU_MPC_OUT0_MUX/4]=0x01440000;
    pipeRegisters[BC250_REG_DMU_HUBP0_DCSURF_TILING_CONFIG/4]=0x00000080;
    pipeRegisters[BC250_REG_DMU_OTG1_OTG_CONTROL/4]=0x80000310;
    pipeRegisters[BC250_REG_DMU_HUBP0_DCHUBP_CNTL/4]=0x000E1000;
}

// The programmable connector's own prerequisites, so that the route selector
// under test decides on the inherited tuple and not on a missing EDID, and the
// refusal it will meet is a planning one whose cleanup succeeded.
static void Bd169Programmable(BC250_DEVICE* d)
{
    d->Modeset.Requested=BC250_DISPLAY_MODES_SCALED;d->Modeset.Level=BC250_DISPLAY_MODES_SCALED;
    d->Modeset.EdidValid=TRUE;d->Modeset.DpcdValid=TRUE;d->DcnWriteEnabled=TRUE;
    d->Dxgk.DxgkCbSynchronizeExecution=d;d->Dxgk.DxgkCbQueueDpc=d;d->Dxgk.DxgkCbIndicateChildStatus=d;
    d->Connector.StartPreserved=1;
}

static void Bd169ModeList(BC250_DEVICE* d,ULONG w,ULONG h,ULONG sw,ULONG sh)
{
    d->Modeset.Modes.Count=2;
    d->Modeset.Modes.Modes[0].Width=w;d->Modeset.Modes.Modes[0].Height=h;
    d->Modeset.Modes.Modes[1].Width=sw;d->Modeset.Modes.Modes[1].Height=sh;
}

// At 1:1, the system may reuse a standard scaling from another mode.
// A custom transform belongs only to a validated inherited pipe.
static void StaticNativeScalingCases(const BC250_DEVICE* start)
{
    static const unsigned scaling[]={
        D3DKMDT_VPPS_UNINITIALIZED,D3DKMDT_VPPS_UNPINNED,D3DKMDT_VPPS_NOTSPECIFIED,
        D3DKMDT_VPPS_IDENTITY,D3DKMDT_VPPS_CENTERED,D3DKMDT_VPPS_STRETCHED,
        D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX,D3DKMDT_VPPS_CUSTOM,253u
    };
    static const struct { ULONG level; BOOLEAN suspended; } modes[]={
        {BC250_DISPLAY_MODES_SCALED,TRUE},{BC250_DISPLAY_MODES_SCALED,FALSE},
        {BC250_DISPLAY_MODES_CENTERED,FALSE},{BC250_DISPLAY_MODES_OFF,FALSE}
    };
    unsigned i,pin,m;
    const D3DKMDT_VIDPN_SOURCE_MODE saved=commitSource;
    commitSource.Format.Graphics.PrimSurfSize.cx=start->Post.Width;
    commitSource.Format.Graphics.PrimSurfSize.cy=start->Post.Height;
    commitSource.Format.Graphics.VisibleRegionSize=commitSource.Format.Graphics.PrimSurfSize;
    commitSource.Format.Graphics.Stride=start->Post.Width*4;
    targetIsPinned=TRUE;
    for(m=0;m<RTL_NUMBER_OF(modes);m++)for(i=0;i<RTL_NUMBER_OF(scaling);i++)for(pin=0;pin<2;pin++) {
        BC250_DEVICE d=*start;
        DXGKARG_ISSUPPORTEDVIDPN support={&d,TRUE};
        DXGKARG_ENUMVIDPNCOFUNCMODALITY cofunc={&d,D3DKMDT_EPT_NOPIVOT,{0,BC250_CHILD_UID}};
        DXGKARG_COMMITVIDPN commit={0};
        const BOOLEAN valid=scaling[i]!=D3DKMDT_VPPS_CUSTOM && scaling[i]!=253u;
        NTSTATUS expected=valid?STATUS_SUCCESS:STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryInterface;
        d.ModeActive=d.SourceVisible=TRUE;
        d.Modeset.Level=d.Modeset.Requested=modes[m].level;
        d.Modeset.Suspended=modes[m].suspended;
        d.Modeset.Scaling=BC250_SCALING_IDENTITY;
        d.Modeset.SourceWidth=(LONG)d.Post.Width;d.Modeset.SourceHeight=(LONG)d.Post.Height;
        d.CommittedSourceWidth=d.Post.Width;d.CommittedSourceHeight=d.Post.Height;
        d.CommittedSourceFormat=D3DDDIFMT_A8R8G8B8;
        commit.hFunctionalVidPn=&d;
        sourceIsPinned=(BOOLEAN)pin;
        sourceAssigned=targetAssigned=updateCalls=commitTransactions=commitPrograms=0;
        memset(&commitPath,0,sizeof(commitPath));
        commitPath.VidPnTargetId=BC250_CHILD_UID;
        commitPath.ContentTransformation.Rotation=D3DKMDT_VPPR_IDENTITY;
        commitPath.ContentTransformation.Scaling=scaling[i];
        CHECK(Bc250IsSupportedVidPn(&d,&support)==STATUS_SUCCESS && support.IsVidPnSupported==valid);
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==expected);
        CHECK(Bc250CommitVidPn(&d,&commit)==expected);
        if(pin && !modes[m].suspended) {
            DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH update={0};
            const NTSTATUS active=valid?STATUS_SUCCESS:STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED;
            update.VidPnPresentPathInfo=commitPath;
            CHECK(Bc250CommitVidPn(&d,&commit)==expected);
            CHECK(Bc250UpdateActiveVidPnPresentPath(&d,&update)==active);
            CHECK(d.Modeset.Scaling==BC250_SCALING_IDENTITY && !d.CommitBlankPending);
            CHECK(DisplaySourceWidth(&d)==d.Post.Width && DisplaySourceHeight(&d)==d.Post.Height);
        }
        CHECK(!pathRefs && !sourceRefs && !targetRefs && !sourceInfoRefs && !targetInfoRefs && !pipeWrites);
        CHECK(!commitTransactions && !commitPrograms && d.ModeActive==(!valid || pin));
        if(!valid)CHECK(!updateCalls && !sourceAssigned && !targetAssigned && !d.Modeset.Commits);
    }
    commitSource=saved;
    sourceIsPinned=TRUE;
}

// The static scaler retains the validated pipe after connector refusal. The DDI
// forwards one input even when the functional VidPN reports a second path.
static void StaticVidPnCases(const BC250_DEVICE* start)
{
    enum { Single, Empty, Clone, ForeignSource, ForeignTarget, Left, Top, Right, Bottom, Rotation,
           Denied, Missing, Identity };
    unsigned route,pin,d3;
    CHECK(!start->Modeset.InheritedFixed && !ConnectorIsEnabled(start));
    commitTarget=start->InheritedSignal;
    memset(&commitSource,0,sizeof(commitSource));
    commitSource.Type=D3DKMDT_RMT_GRAPHICS;
    commitSource.Format.Graphics.PrimSurfSize.cx=1920;
    commitSource.Format.Graphics.PrimSurfSize.cy=1080;
    commitSource.Format.Graphics.VisibleRegionSize=commitSource.Format.Graphics.PrimSurfSize;
    commitSource.Format.Graphics.Stride=1920*4;
    commitSource.Format.Graphics.PixelFormat=D3DDDIFMT_A8R8G8B8;
    targetIsPinned=TRUE;
    for(route=Single;route<=Identity;route++)for(pin=0;pin<2;pin++)for(d3=0;d3<2;d3++) {
        BC250_DEVICE d=*start;
        DXGKARG_ISSUPPORTEDVIDPN support={&d,TRUE};
        DXGKARG_ENUMVIDPNCOFUNCMODALITY cofunc={&d,D3DKMDT_EPT_NOPIVOT,{0,BC250_CHILD_UID}};
        DXGKARG_COMMITVIDPN commit={0};
        NTSTATUS status;
        const BOOLEAN valid=route==Single || route==Empty || (route==Identity && !pin);
        const NTSTATUS refused=route==Denied?STATUS_ACCESS_DENIED:STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryInterface;
        d.ModeActive=d.SourceVisible=TRUE;d.Modeset.Suspended=(BOOLEAN)d3;
        d.CommittedSourceWidth=d.Post.Width;d.CommittedSourceHeight=d.Post.Height;
        d.CommittedSourceFormat=D3DDDIFMT_A8R8G8B8;d.Modeset.Scaling=BC250_SCALING_IDENTITY;
        commit.hFunctionalVidPn=&d;
        commitPaths=route==Empty?0u:route==Clone?2u:1u;
        memset(&commitPath,0,sizeof(commitPath));
        failBoundary=route==Denied?6u:route==Missing?7u:0u;
        commitPath.VisibleFromActiveTLOffset.cx=route==Left;
        commitPath.VisibleFromActiveTLOffset.cy=route==Top;
        commitPath.VisibleFromActiveBROffset.cx=route==Right;
        commitPath.VisibleFromActiveBROffset.cy=route==Bottom;
        commitPath.ContentTransformation.Rotation=route==Rotation?6u:D3DKMDT_VPPR_IDENTITY;
        commitPath.ContentTransformation.Scaling=route==Identity?
            D3DKMDT_VPPS_IDENTITY:D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
        commitPath.VidPnSourceId=route==ForeignSource?1u:0u;
        commitPath.VidPnTargetId=BC250_CHILD_UID+(route==ForeignTarget?1u:0u);
        sourceIsPinned=(BOOLEAN)pin;
        sourceAssigned=targetAssigned=updateCalls=commitTransactions=commitPrograms=0;
        if(commitPaths==1 && route!=Missing && route!=Denied) {
            BC250_DEVICE active=d;
            DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH update={0};
            const NTSTATUS expected=route==ForeignSource || route==ForeignTarget?
                STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY:route>=Left && route<=Rotation?
                STATUS_GRAPHICS_PATH_CONTENT_GEOMETRY_TRANSFORMATION_NOT_SUPPORTED:STATUS_SUCCESS;
            update.VidPnPresentPathInfo=commitPath;
            update.VidPnPresentPathInfo.ContentTransformation.Scaling=D3DKMDT_VPPS_UNPINNED;
            CHECK(Bc250UpdateActiveVidPnPresentPath(&active,&update)==expected);
            CHECK(active.ModeActive && active.SourceVisible && !commitTransactions && !commitPrograms);
            CHECK(active.Rotation==(expected==STATUS_SUCCESS?D3DKMDT_VPPR_IDENTITY:start->Rotation));
        }
        CHECK(Bc250IsSupportedVidPn(&d,&support)==(route==Denied?STATUS_ACCESS_DENIED:STATUS_SUCCESS));
        CHECK(support.IsVidPnSupported==valid);
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==(valid?STATUS_SUCCESS:refused));
        status=Bc250CommitVidPn(&d,&commit);
        CHECK(!pathRefs && !sourceRefs && !targetRefs && !sourceInfoRefs && !targetInfoRefs && !pipeWrites);
        if(!valid) {
            CHECK(status==refused && d.ModeActive && d.SourceVisible);
            CHECK(!sourceAssigned && !targetAssigned && !updateCalls && !d.CommitBlankPending);
            CHECK(!d.Modeset.Commits && !commitTransactions && !commitPrograms);
            CHECK(d.CommittedSourceWidth==d.Post.Width && d.CommittedSourceHeight==d.Post.Height &&
                  d.CommittedSourceFormat==D3DDDIFMT_A8R8G8B8 && d.Rotation==start->Rotation);
            CHECK(DisplaySourceWidth(&d)==d.Post.Width && DisplaySourceHeight(&d)==d.Post.Height &&
                  d.Modeset.Scaling==BC250_SCALING_IDENTITY &&
                  !memcmp(&d.Modeset.Plan,&start->Modeset.Plan,sizeof(d.Modeset.Plan)));
        } else if(route==Empty || !pin) {
            CHECK(status==STATUS_SUCCESS && !d.ModeActive && !d.Modeset.Commits && !commitPrograms);
        } else if(d3) {
            CHECK(status==STATUS_SUCCESS && d.ModeActive && d.CommittedSourceWidth==1920 &&
                  DisplaySourceWidth(&d)==1920 && !commitTransactions && !commitPrograms);
        } else {
            // The programming stub returns this error on the first attempt.
            CHECK(status==STATUS_NOT_SUPPORTED && commitTransactions==1 && commitPrograms==1);
        }
    }
    commitPaths=1;failBoundary=0;commitPath.VidPnTargetId=BC250_CHILD_UID;
    {
        BC250_DEVICE d=*start;
        DXGKARG_ENUMVIDPNCOFUNCMODALITY cofunc={&d,D3DKMDT_EPT_ROTATION,{0,BC250_CHILD_UID}};
        DXGKARG_COMMITVIDPN commit={0};
        d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryInterface;
        d.FullWddm=TRUE;d.ModeActive=TRUE;
        commit.hFunctionalVidPn=&d;
        sourceIsPinned=TRUE;targetIsPinned=FALSE;
        commitPath.ContentTransformation.Scaling=D3DKMDT_VPPS_UNPINNED;
        commitPath.ContentTransformation.Rotation=D3DKMDT_VPPR_UNPINNED;
        commitPath.ContentTransformation.RotationSupport.Identity=1;
        commitPath.ContentTransformation.RotationSupport.Offset0=1;
        sourcePinReads=updateCalls=targetAssigned=0;
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_SUCCESS);
        CHECK(sourcePinReads==1 && updateCalls==1 && targetAssigned==1);
        CHECK(!commitPath.ContentTransformation.ScalingSupport.Identity &&
              commitPath.ContentTransformation.ScalingSupport.AspectRatioCenteredMax);
        CHECK(commitPath.ContentTransformation.RotationSupport.Identity &&
              commitPath.ContentTransformation.RotationSupport.Offset0 &&
              !commitPath.ContentTransformation.RotationSupport.Rotate90 &&
              !commitPath.ContentTransformation.RotationSupport.Rotate180 &&
              !commitPath.ContentTransformation.RotationSupport.Rotate270);
        // A scaling update cannot repair the rotation pivot or submit its
        // invalid offset mask. Refuse before assigning either mode set.
        for(route=0;route<4;route++) {
            commitPath.ContentTransformation.RotationSupport.Offset0=route!=0;
            commitPath.ContentTransformation.RotationSupport.Offset90=route==1;
            commitPath.ContentTransformation.RotationSupport.Offset180=route==2;
            commitPath.ContentTransformation.RotationSupport.Offset270=route==3;
            sourceAssigned=targetAssigned=updateCalls=0;
            CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
            CHECK(!updateCalls && !sourceAssigned && !targetAssigned);
            CHECK(!pathRefs && !sourceRefs && !targetRefs && !sourceInfoRefs && !targetInfoRefs);
        }
        // Without a scaling update no rotation support is sent to the system.
        targetIsPinned=TRUE;updateCalls=0;
        commitPath.ContentTransformation.Scaling=D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_SUCCESS && !updateCalls);
        commitPath.ContentTransformation.Scaling=D3DKMDT_VPPS_UNPINNED;
        commitPath.ContentTransformation.RotationSupport.Offset270=0;
        commitPath.ContentTransformation.RotationSupport.Identity=0;
        commitPath.ContentTransformation.RotationSupport.Rotate90=1;
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_SUCCESS && updateCalls==1);
        CHECK(!commitPath.ContentTransformation.RotationSupport.Identity &&
              commitPath.ContentTransformation.RotationSupport.Rotate90 &&
              !commitPath.ContentTransformation.RotationSupport.Rotate180 &&
              !commitPath.ContentTransformation.RotationSupport.Rotate270);
        d.FullWddm=FALSE;updateCalls=0;
        memset(&commitPath.ContentTransformation.RotationSupport,0,sizeof(commitPath.ContentTransformation.RotationSupport));
        commitPath.ContentTransformation.RotationSupport.Identity=1;
        CHECK(Bc250EnumVidPnCofuncModality(&d,&cofunc)==STATUS_SUCCESS && updateCalls==1);
        CHECK(!commitPath.ContentTransformation.RotationSupport.Offset0);
        failBoundary=1;
        CHECK(Bc250CommitVidPn(&d,&commit)==STATUS_ACCESS_DENIED && d.ModeActive);
        CHECK(!pathRefs && !sourceRefs && !targetRefs && !sourceInfoRefs && !targetInfoRefs && !pipeWrites);
        failBoundary=0;
    }
    StaticNativeScalingCases(start);
}

static void Bd169Cases(void)
{
    // Equal source and target above the Plan() bound, pipe validated as the
    // identity transform: the firmware applied none, the scaler needs no output
    // programming, and the start holds with its own source mode list.
    static const struct { ULONG w,h,ht,vt,pixel; } above[]={
        {2560,1440,2720,1481,483326400},    // #40's class, 120 Hz (totals inferred)
        {2560,1440,2720,1492,304250000}      // BD-144, 75 Hz; was the 4th BD-155 case
    };
    unsigned i;
    testConnectorEnabled=FALSE;             // the static path has no enabled connector
    for(i=0;i<RTL_NUMBER_OF(above);i++) {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,above[i].w,above[i].h,above[i].ht,above[i].vt,above[i].pixel);
        if(i==0)Bd169Field40Pipe();
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);
        CHECK(signal.PixelRate==above[i].pixel && signal.ActiveSize.cx==above[i].w);
        // The start gate: no transform to preserve, so no fixed single-mode
        // route and no inherited-pipe status in the start's result.
        CHECK(!d.Modeset.InheritedFixed && d.Modeset.InheritedPipeStatus==STATUS_SUCCESS);
        CHECK(d.Modeset.InheritedSupport&BC250_SCALING_BIT(BC250_SCALING_IDENTITY));
        CHECK(pipeWrites==0);
        Bd169Programmable(&d);
        Bd169ModeList(&d,above[i].w,above[i].h,1920,1080);
        // Plan() refuses this output timing, so ConnectorStart refuses: the
        // start continues and the firmware's stream stays on the wire.
        CHECK(!ConnectorNeedsInherited(&d));
        CHECK(ConnectorRefusalKeepsDisplay(&d));
        // And the source mode list survives: scaled modes are the scaler's, not
        // the connector's. 0.7.216.64 answered 0 for every non-native size.
        CHECK(ModesetScalingSupport(&d,above[i].w,above[i].h)!=0);
        CHECK(ModesetScalingSupport(&d,1920,1080)!=0);
        // A refusal that wrote and could not restore it keeps no display, even
        // with this pipe: the hardware state is then unknown.
        d.Connector.StartPreserved=0;
        CHECK(!ConnectorRefusalKeepsDisplay(&d));
        d.Connector.StartPreserved=1;
        CHECK(ConnectorRefusalKeepsDisplay(&d));
        // The D0 of that start verifies the retained output timing, which this
        // driver did not program. Unchanged registers pass.
        CHECK(ModesetValidateInherited(&d)==STATUS_SUCCESS && pipeWrites==0);
        CHECK(DisplayValidateInheritedSignal(&d)==STATUS_SUCCESS);
        if(i==0)StaticVidPnCases(&d);
    }
    // The same board when the pipe classifies as nothing we name: MPCC mode 3
    // (two-layer blending) stands in for any unhandled fetch or ownership
    // layout. The source size is the POST size and the mode list still holds
    // it, and neither admits the pipe: the start fails at the connector gate.
    {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,2560,1440,2720,1481,483326400);
        Bd169Field40Pipe();
        pipeRegisters[BC250_REG_DMU_MPCC0_MPCC_CONTROL/4]=0xFFFF0463;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);
        CHECK(!d.Modeset.InheritedFixed && d.Modeset.InheritedSupport==0);
        CHECK(d.Modeset.InheritedPipeStatus==STATUS_NOT_SUPPORTED && pipeWrites==0);
        CHECK(d.Modeset.InheritedGate==BC250_PIPE_GATE_MPCC_MODE && d.Modeset.InheritedGateWord==0xFFFF0463ul);
        Bd169Programmable(&d);
        Bd169ModeList(&d,2560,1440,1920,1080);
        CHECK(!ConnectorNeedsInherited(&d));
        CHECK(!ConnectorRefusalKeepsDisplay(&d));
        // Nothing to present is a failed start for the same reason: no signal,
        // or a mode list without the POST size.
        d.InheritedSignalValid=FALSE;CHECK(!ConnectorRefusalKeepsDisplay(&d));
        d.InheritedSignalValid=TRUE;Bd169ModeList(&d,1920,1080,1280,720);
        CHECK(!ConnectorRefusalKeepsDisplay(&d));
        d.Modeset.Modes.Count=0;CHECK(!ConnectorRefusalKeepsDisplay(&d));
    }
    // A pipe we cannot read at all, and one that moves between the two reads.
    // The start's first gate still passes, because the POST tuple describes an
    // equal-size source; what neither grants is a pipe the driver may own, so
    // the connector refusal fails the start.
    for(i=0;i<2;i++) {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,2560,1440,2720,1481,483326400);
        Bd169Field40Pipe();
        if(i==0)pipeReadFailure=1;else pipeTear=1;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);
        CHECK(!d.Modeset.InheritedFixed && d.Modeset.InheritedSupport==0);
        CHECK(d.Modeset.InheritedPipeStatus==(i==0?STATUS_ACCESS_DENIED:STATUS_DEVICE_BUSY));
        CHECK(pipeWrites==0);
        // Neither reached the classifier, so each names itself rather than
        // leaving an absent verdict to be read as a gate.
        CHECK(d.Modeset.InheritedGate==(i==0?(ULONG)BC250_PIPE_GATE_READS:(ULONG)BC250_PIPE_GATE_UNSTABLE));
        CHECK(d.Modeset.InheritedGateWord==d.Modeset.InheritedPipe.Valid);
        CHECK(i!=1 || d.Modeset.InheritedGateWord==BC250_INHERITED_PIPE_ALL);
        Bd169Programmable(&d);
        Bd169ModeList(&d,2560,1440,1920,1080);
        CHECK(!ConnectorNeedsInherited(&d) && !ConnectorRefusalKeepsDisplay(&d));
        // The same two failures on a scaled tuple fail the start one gate
        // earlier, in ModesetPrepareInherited (#38).
        {
            BC250_DEVICE s={0};D3DKMDT_VIDEO_SIGNAL_INFO scaled;
            Mode(&s,2560,1440,2720,1492,304250000);
            s.Post.Width=800;s.Post.Height=600;s.Post.Pitch=3328;
            PipeFixture(s.Post.Width,s.Post.Height,2560,1440);
            pipeRegisters[BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_PITCH/4]=s.Post.Pitch/4-1;
            if(i==0)pipeReadFailure=1;else pipeTear=1;
            CHECK(TestFillSignalInfo(&s,&scaled)==(i==0?STATUS_ACCESS_DENIED:STATUS_DEVICE_BUSY));
            CHECK(s.Modeset.InheritedFixed && s.Modeset.InheritedSupport==0 && pipeWrites==0);
        }
    }
    // D0 of the static path: the retained output timing is verified because this
    // driver did not program it, and the boot scaler snapshot is not, because a
    // committed runtime source scale differs from it legitimately.
    for(i=0;i<5;i++) {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        NTSTATUS expected;
        Mode(&d,2560,1440,2720,1481,483326400);
        Bd169Field40Pipe();
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS && !d.Modeset.InheritedFixed);
        Bd169Programmable(&d);
        Bd169ModeList(&d,2560,1440,1920,1080);
        switch(i) {
        case 0: expected=STATUS_SUCCESS; break;                                 // unchanged
        case 1: values[TimingPhase]+=1000000u; expected=STATUS_DEVICE_BUSY; break;   // another clock
        case 2: values[TimingHTotal]+=1; expected=STATUS_DEVICE_BUSY; break;         // another total
        case 3: readFailure=reads+1; expected=STATUS_ACCESS_DENIED; break;           // unreadable
        default:                                                                     // the scaler moved
            // A later source-scale commit leaves the boot snapshot behind. The
            // timing is the question on this path, so D0 still passes.
            pipeRegisters[BC250_REG_DMU_DSCL0_RECOUT_SIZE/4]=1280ul|(720ul<<16);
            expected=STATUS_SUCCESS; break;
        }
        CHECK(ModesetValidateInherited(&d)==expected);
        CHECK(pipeWrites==0);
        // Two gates of that check, both unchanged by BD-169: a connector that
        // programmed its own mode has its own resume, and display-only never
        // measured a timing to verify.
        if(i==1) {
            testConnectorEnabled=TRUE;
            CHECK(ModesetValidateInherited(&d)==STATUS_SUCCESS);
            testConnectorEnabled=FALSE;
            d.FullWddm=0;
            CHECK(ModesetValidateInherited(&d)==STATUS_SUCCESS);
            d.FullWddm=1;
            CHECK(ModesetValidateInherited(&d)==STATUS_DEVICE_BUSY);
        }
    }
    // #38 unchanged: a scaled firmware tuple is the inherited route, its refusal
    // leaves nothing to present, and the start fails there (BD-155). The field
    // record of that board reads support 0x10 (CUSTOM) with status SUCCESS, so
    // it is not a support-0 case; the fixture's layout classifies on its own.
    {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,2560,1440,2720,1492,304250000);
        d.Post.Width=800;d.Post.Height=600;d.Post.Pitch=3328;
        PipeFixture(d.Post.Width,d.Post.Height,2560,1440);
        pipeRegisters[BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_PITCH/4]=d.Post.Pitch/4-1;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);
        CHECK(d.Modeset.InheritedFixed && d.Modeset.InheritedSupport!=0 && pipeWrites==0);
        Bd169Programmable(&d);
        Bd169ModeList(&d,d.Post.Width,d.Post.Height,640,480);
        CHECK(ConnectorNeedsInherited(&d));
        CHECK(!ConnectorRefusalKeepsDisplay(&d));
        CHECK(ConnectorStartInherited(&d)==STATUS_SUCCESS && d.Connector.StartAccepted==1);
        CHECK(d.Modeset.Modes.Count==1 && d.Modeset.Modes.Modes[0].Width==d.Post.Width);
        // Its D0 keeps both halves: the timing and the boot scaler snapshot.
        CHECK(ModesetValidateInherited(&d)==STATUS_SUCCESS && pipeWrites==0);
        pipeRegisters[BC250_REG_DMU_DSCL0_RECOUT_SIZE/4]=1280ul|(720ul<<16);
        CHECK(ModesetValidateInherited(&d)==STATUS_DEVICE_BUSY);
        d.Modeset.InheritedSupport=0;
        CHECK(ConnectorStartInherited(&d)==STATUS_NOT_SUPPORTED && !ConnectorRefusalKeepsDisplay(&d));
        // A scaled tuple the pipe does not describe fails the start itself, in
        // ModesetPrepareInherited, before any connector decision.
        PipeFixture(d.Post.Width,d.Post.Height,2560,1440);
        pipeRegisters[BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_PITCH/4]=d.Post.Pitch/4-1;
        pipeRegisters[BC250_REG_DMU_MPCC0_MPCC_CONTROL/4]=3;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_NOT_SUPPORTED);
        CHECK(d.Modeset.InheritedFixed && d.Modeset.InheritedSupport==0 && pipeWrites==0);
        CHECK(d.Modeset.InheritedGate==BC250_PIPE_GATE_MPCC_MODE && d.Modeset.InheritedGateWord==3ul);
    }
    // Unit A's own native start, below the bound: unchanged by all of this.
    {
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,1920,1080,2200,1125,148500000);
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS && !d.Modeset.InheritedFixed);
        CHECK(d.Modeset.InheritedSupport&BC250_SCALING_BIT(BC250_SCALING_IDENTITY));
        Bd169Programmable(&d);
        Bd169ModeList(&d,1920,1080,1280,720);
        CHECK(!ConnectorNeedsInherited(&d) && ConnectorRefusalKeepsDisplay(&d));
        CHECK(ModesetScalingSupport(&d,1280,720)!=0 && pipeWrites==0);
        CHECK(ModesetValidateInherited(&d)==STATUS_SUCCESS && pipeWrites==0);
    }
    // ---- the check that refused, by number, name and word -----------------------------------------------------
    // A board this classifier cannot place sends us one file: the start record.
    // "Admission refused" is not a reading of it, so the first failing gate and
    // the word that gate read go on the inherited: log line and into the
    // record's Detail, and they are written even when this step continues (an
    // equal-size pipe fails later, in the connector, and that failure's record
    // is the one the tester sends). The gate numbers are a vocabulary: this
    // table is also what keeps them from being renumbered under a field report.
    {
        static const struct { const char* what; unsigned long reg, bits; ULONG gate; } gates[]={
            {"non-linear fetch",BC250_REG_DMU_HUBP0_DCSURF_TILING_CONFIG,
             HUBP0_DCSURF_TILING_CONFIG__SW_MODE_MASK,BC250_PIPE_GATE_TILING},
            {"compressed primary",BC250_REG_DMU_HUBPREQ0_DCSURF_SURFACE_CONTROL,
             HUBPREQ0_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN_MASK,BC250_PIPE_GATE_DCC},
            {"second timing generator",BC250_REG_DMU_OTG1_OTG_CONTROL,
             OTG1_OTG_CONTROL__OTG_MASTER_EN_MASK,BC250_PIPE_GATE_OTG1},
            {"mirrored surface",BC250_REG_DMU_HUBP0_DCSURF_SURFACE_CONFIG,
             HUBP0_DCSURF_SURFACE_CONFIG__H_MIRROR_EN_MASK,BC250_PIPE_GATE_ROTATION},
            {"two-layer blending",BC250_REG_DMU_MPCC0_MPCC_CONTROL,
             MPCC0_MPCC_CONTROL__MPCC_MODE_MASK,BC250_PIPE_GATE_MPCC_MODE}
        };
        unsigned g;
        for(g=0;g<RTL_NUMBER_OF(gates);g++) {
            BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
            wchar_t want[128];char wantLine[128];unsigned long word;unsigned before=failures;
            Mode(&d,2560,1440,2720,1481,483326400);
            Bd169Field40Pipe();
            pipeRegisters[gates[g].reg/4]|=gates[g].bits;
            word=pipeRegisters[gates[g].reg/4];
            detail[0]=0;inheritedLine[0]=0;
            CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);   // equal size: this step continues
            CHECK(d.Modeset.InheritedSupport==0 && d.Modeset.InheritedGate==gates[g].gate);
            CHECK(d.Modeset.InheritedGateWord==word);                // the word that check read, unmasked
            swprintf(want,RTL_NUMBER_OF(want),L"gate %u %hs word %08X",
                (unsigned)gates[g].gate,Bc250InheritedPipeGateText(gates[g].gate),(unsigned)word);
            snprintf(wantLine,sizeof(wantLine),"inherited gate: %u %s word %08X",
                (unsigned)gates[g].gate,Bc250InheritedPipeGateText(gates[g].gate),(unsigned)word);
            CHECK(wcsstr(detail,want)!=NULL);                        // the record a tester sends us
            CHECK(strstr(inheritedLine,wantLine)!=NULL);             // and the kept log line
            Bd169Programmable(&d);
            Bd169ModeList(&d,2560,1440,1920,1080);
            CHECK(!ConnectorRefusalKeepsDisplay(&d));                // none of these keeps the display
            if(failures!=before)printf("  (gate case: %s)\n",gates[g].what);
        }
    }
    {
        // An argument gate: the word is the value the check read, which for the
        // POST pitch is not a register of the pipe.
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;wchar_t want[128];
        Mode(&d,2560,1440,2720,1481,483326400);
        Bd169Field40Pipe();
        d.Post.Pitch+=2;                                             // not a multiple of four
        detail[0]=0;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS);
        CHECK(d.Modeset.InheritedGate==BC250_PIPE_GATE_PITCH_ARG);
        CHECK(d.Modeset.InheritedGateWord==d.Post.Pitch);
        swprintf(want,RTL_NUMBER_OF(want),L"gate %u pitch-arg word %08X",
            (unsigned)BC250_PIPE_GATE_PITCH_ARG,(unsigned)d.Post.Pitch);
        CHECK(wcsstr(detail,want)!=NULL);
    }
    {
        // A pipe that classifies refused nothing, and leaves no reason line
        // behind for the next failure to be read with.
        BC250_DEVICE d={0};D3DKMDT_VIDEO_SIGNAL_INFO signal;
        Mode(&d,2560,1440,2720,1481,483326400);
        Bd169Field40Pipe();
        detail[0]=0;inheritedLine[0]=0;
        CHECK(TestFillSignalInfo(&d,&signal)==STATUS_SUCCESS && d.Modeset.InheritedSupport!=0);
        CHECK(d.Modeset.InheritedGate==BC250_PIPE_GATE_NONE && d.Modeset.InheritedGateWord==0);
        CHECK(detail[0]==0);
        CHECK(strstr(inheritedLine,"inherited gate: 0 none word 00000000")!=NULL);
    }
    // ---- the two cases of the BD-169 review, as supplied ------------------------------------------------------
    // Synthetic registers, not a field or hardware replay. The reviewer's first
    // case needs the static path's disabled connector, which the fixture global
    // carries, so this sets it; the assertions are the reviewer's.
    {
        BC250_DEVICE probe={0}; D3DKMDT_VIDEO_SIGNAL_INFO signal;
        NTSTATUS direct, through, fixedControl;
        Mode(&probe,2560,1440,2720,1481,483326400);
        testConnectorEnabled=FALSE;
        CHECK(TestFillSignalInfo(&probe,&signal)==STATUS_SUCCESS);
        CHECK(!probe.Modeset.InheritedFixed);
        // Same POST geometry and pointer, different running clock after retained D3.
        values[TimingPhase]+=1000000u;
        direct=DisplayValidateInheritedSignal(&probe);
        through=ModesetValidateInherited(&probe);
        probe.Modeset.InheritedFixed=TRUE;
        fixedControl=ModesetValidateInherited(&probe);
        CHECK(direct==STATUS_DEVICE_BUSY && fixedControl==STATUS_DEVICE_BUSY);
        CHECK(through==STATUS_DEVICE_BUSY); // Required retained timing rejection.
    }
    {
        BC250_DEVICE probe={0}; D3DKMDT_VIDEO_SIGNAL_INFO signal;
        ULONG level=0, shapeVerdict;
        Mode(&probe,2560,1440,2720,1481,483326400);
        pipeRegisters[BC250_REG_DMU_HUBP0_DCSURF_TILING_CONFIG/4] |=
            1ul << HUBP0_DCSURF_TILING_CONFIG__SW_MODE__SHIFT;
        CHECK(TestFillSignalInfo(&probe,&signal)==STATUS_SUCCESS);
        CHECK(probe.Modeset.InheritedSupport==0 && probe.Modeset.InheritedPipeStatus==STATUS_NOT_SUPPORTED);
        shapeVerdict=Bc250PipeShapeCheck(&probe.Modeset.InheritedPipe.Shape,2560,1440,&level);
        Bd169Programmable(&probe);
        probe.Modeset.Level=level;
        Bd169ModeList(&probe,2560,1440,1920,1080);
        CHECK(level==BC250_DISPLAY_MODES_SCALED); // Old shape gate does not validate surface layout.
        CHECK(!ConnectorRefusalKeepsDisplay(&probe)); // Required refusal of unhandled fetch layout.
        CHECK(shapeVerdict<BC250_PIPE_VERDICT_COUNT);
    }
}
