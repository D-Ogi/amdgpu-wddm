/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
// The commit entry of the DDI, Bc250CommitVidPn: what it tells the start-health record and the audio endpoint, and
// in which order. The cases enter at the DDI function. The stubs are below it: the route functions, the
// start-health section and the audio endpoint. A change of the code between the entry and those seams must keep
// each check of this file.
static NTSTATUS CommitQueryRefused(void* h,unsigned version,const DXGK_VIDPN_INTERFACE** iface)
{(void)h;(void)version;(void)iface;return STATUS_ACCESS_DENIED;}
static void CommitSeamsReset(void)
{
    healthDepth=healthDisplayDepth=audioDepth=powerQueryDepth=connectorCommitDepth=0;
    healthEnters=healthLeaves=healthDisplays=audioCalls=commitSequence=healthDisplayAt=healthLeaveAt=audioAt=0;
    healthVisible=healthOpen=audioOn=FALSE;
}
// One health section around the route work, the display state told inside it, and the section closed at the end.
static int CommitOneSection(void)
{
    return healthEnters==1 && healthLeaves==1 && healthDepth==0 && healthDisplays==1 && healthDisplayDepth==1 &&
        healthDisplayAt<healthLeaveAt;
}
static void DisplayCommitCases(void)
{
    BC250_DEVICE d;
    DXGKARG_COMMITVIDPN c={0};
    memset(&d,0,sizeof(d));
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;
    c.hFunctionalVidPn=&c;

    /* The connector route. The route stub leaves ModeActive as it is, so each case sets the state of the mode. */
    testConnectorEnabled=TRUE;testSinkConnected=TRUE;testLinkActive=TRUE;testConnectorCommitStatus=STATUS_SUCCESS;
    testConnectorCommits=0;
    d.ModeActive=TRUE;d.SourceVisible=TRUE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && testConnectorCommits==1 && connectorCommitDepth==1);
    CHECK(CommitOneSection() && healthVisible && healthOpen && !audioCalls);
    /* The visibility argument is the state of the source, not a constant. */
    d.SourceVisible=FALSE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && CommitOneSection() && !healthVisible && healthOpen);
    /* A mode that is not active closes the display state. */
    d.ModeActive=FALSE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && CommitOneSection() && !healthOpen);
    /* A refused commit of the connector route keeps the display state open while the previous mode is active. */
    d.ModeActive=TRUE;testConnectorCommitStatus=STATUS_DEVICE_BUSY;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_DEVICE_BUSY && CommitOneSection() && healthOpen && !audioCalls);
    testConnectorCommitStatus=STATUS_SUCCESS;

    /* A power-off transition: no route work, the display state closed with the mode still active, and the audio
     * endpoint told "off" after the health section. */
    c.Flags.PathPowerTransition=1;c.Flags.PathPoweredOff=1;testConnectorCommits=0;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && !testConnectorCommits && d.ModeActive && powerQueryDepth==1);
    CHECK(CommitOneSection() && !healthOpen && audioCalls==1 && !audioOn && !audioDepth && audioAt>healthLeaveAt);
    /* A power-on transition with an active link: power only, the display state from the mode, the audio "on". */
    c.Flags.PathPoweredOff=0;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && !testConnectorCommits);
    CHECK(CommitOneSection() && healthOpen && audioCalls==1 && audioOn && !audioDepth && audioAt>healthLeaveAt);
    /* A power-on transition that programs the kept path: the audio follows a good commit only. */
    testLinkActive=FALSE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && testConnectorCommits==1 && connectorCommitDepth==1);
    CHECK(CommitOneSection() && healthOpen && audioCalls==1 && audioOn);
    testConnectorCommitStatus=STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && testConnectorCommits==2 && audioCalls==1 && audioOn);
    testConnectorCommitStatus=STATUS_DEVICE_BUSY;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_DEVICE_BUSY && testConnectorCommits==3 && CommitOneSection() && !audioCalls);
    /* A full commit never tells the audio endpoint. */
    c.Flags.PathPowerTransition=0;testConnectorCommitStatus=STATUS_SUCCESS;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && !audioCalls);
    testConnectorEnabled=FALSE;testSinkConnected=FALSE;testLinkActive=FALSE;

    /* The static route with no fixed pipe. A VidPN that cannot be read is refused before the route closes the
     * mode, and the display state is closed all the same: the connector is not the owner. */
    memset(&d,0,sizeof(d));
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;
    d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryRefused;d.ModeActive=TRUE;d.SourceVisible=TRUE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_ACCESS_DENIED && d.ModeActive && d.CommitSeen);
    CHECK(CommitOneSection() && healthVisible && !healthOpen && !audioCalls);

    /* The inherited route. It closes the mode before it reads the VidPN. The first commit of a start has one
     * line with the status and the committed state, after the health section. */
    memset(&d,0,sizeof(d));
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;
    d.Modeset.InheritedFixed=TRUE;d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryRefused;d.ModeActive=TRUE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_ACCESS_DENIED && !d.ModeActive && d.CommitSeen);
    CHECK(CommitOneSection() && !healthOpen && !audioCalls);
    CHECK(!strcmp(lastGuard,
        "display: first inherited commit status FFFFFFFA source 0x0 pitch 0 support 0 active 0 power 0/0"));
    CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_ACCESS_DENIED && CommitOneSection());
    CHECK(strncmp(lastGuard,"display: first inherited commit",31)!=0);
    /* An empty handle is a commit with no path: it succeeds, and the mode is closed. */
    c.hFunctionalVidPn=NULL;d.ModeActive=TRUE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && !d.ModeActive && CommitOneSection() && !healthOpen);
    /* A power transition of the inherited route is power only, and the first-commit line has the two flags. */
    memset(&d,0,sizeof(d));
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;
    d.Modeset.InheritedFixed=TRUE;d.ModeActive=TRUE;c.Flags.PathPowerTransition=1;c.Flags.PathPoweredOff=1;
    CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && d.ModeActive && d.CommitPowerOnly==1 && !powerQueryDepth);
    CHECK(CommitOneSection() && !healthOpen && audioCalls==1 && !audioOn);
    CHECK(!strcmp(lastGuard,
        "display: first inherited commit status 00000000 source 0x0 pitch 0 support 0 active 1 power 1/1"));
}

// The entry of the path commit itself (display_path.h): the bounds of a call, the owner and the status that
// each result gets, and the source that the adapter of the DDI entry names.
static void DisplayPathEntryCases(void)
{
    BC250_DEVICE d;
    BC250_PATH_INPUT good,q[2];
    BC250_PATH_RESULT r[2];
    DXGKARG_COMMITVIDPN c={0};
    static int handle;
    unsigned k;
    memset(&d,0,sizeof(d));memset(&good,0,sizeof(good));
    d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;
    good.TargetId=BC250_CHILD_UID;good.Flags=BC250_PATH_ACTIVE;
    testConnectorEnabled=TRUE;testSinkConnected=TRUE;testLinkActive=TRUE;testConnectorCommitStatus=STATUS_SUCCESS;
    d.ModeActive=TRUE;

    /* A call outside the bounds changes nothing: no health section, no route work and no first-commit mark.
     * Each result has the status of the call and no owner. */
    for(k=0;k<5;k++) {
        ULONG count=1;
        NTSTATUS want=STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        q[0]=q[1]=good;
        switch(k) {
        case 0: count=0;want=STATUS_INVALID_PARAMETER;break;
        case 1: count=2;want=STATUS_INVALID_PARAMETER;break;
        case 2: q[0].TargetId=BC250_CHILD_UID+1;break;
        /* A wire format no display IP row admits, so the refusal holds whatever the row of the build says.
         * The 10 bpc request itself belongs to the wire-format paragraph, which reads the row. */
        case 3: q[0].WireFormat=BC250_WIRE_FMT_UNSUPPORTED;break;
        default: q[0].OutputColorSpace=1;break;
        }
        memset(r,0x5a,sizeof(r));testConnectorCommits=0;CommitSeamsReset();
        CHECK(DisplayPathCommit(&d,&handle,q,count,r)==want);
        CHECK(!healthEnters && !healthDisplays && !audioCalls && !testConnectorCommits && !d.CommitSeen && d.ModeActive);
        CHECK(!count || (r[0].Status==want && r[0].Owner==BC250_PATH_OWNER_NONE));
        CHECK(count!=2 || (r[1].Status==want && r[1].Owner==BC250_PATH_OWNER_NONE));
    }
    /* PRESERVE_INHERITED is admitted and passed to the route. */
    q[0]=good;q[0].Flags|=BC250_PATH_PRESERVE_INHERITED;memset(r,0x5a,sizeof(r));testConnectorCommits=0;
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_SUCCESS && testConnectorCommits==1);
    CHECK(r[0].Owner==BC250_PATH_OWNER_CONNECTOR);

    /* The connector route owns a full commit and a power transition, with a good and with a refused commit. */
    q[0]=good;memset(r,0x5a,sizeof(r));testConnectorCommits=0;
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_SUCCESS && testConnectorCommits==1 && d.CommitSeen);
    CHECK(r[0].Status==STATUS_SUCCESS && r[0].Owner==BC250_PATH_OWNER_CONNECTOR);
    testConnectorCommitStatus=STATUS_DEVICE_BUSY;memset(r,0x5a,sizeof(r));
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_DEVICE_BUSY);
    CHECK(r[0].Status==STATUS_DEVICE_BUSY && r[0].Owner==BC250_PATH_OWNER_CONNECTOR);
    testConnectorCommitStatus=STATUS_SUCCESS;q[0].Flags=BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY;memset(r,0x5a,sizeof(r));
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_SUCCESS && testConnectorCommits==2);
    CHECK(r[0].Status==STATUS_SUCCESS && r[0].Owner==BC250_PATH_OWNER_CONNECTOR);
    /* A power-off is a path with no ACTIVE flag: power only, and the audio endpoint told "off". */
    q[0].Flags=BC250_PATH_POWER_ONLY;d.CommitPowerOnly=0;CommitSeamsReset();
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_SUCCESS && d.CommitPowerOnly==1 && testConnectorCommits==2);
    CHECK(!healthOpen && audioCalls==1 && !audioOn && r[0].Owner==BC250_PATH_OWNER_CONNECTOR);

    /* The adapter of the DDI entry names the source of the call, and the connector route has it in its line. */
    c.hFunctionalVidPn=&c;c.AffectedVidPnSourceId=7;
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS);
    CHECK(!strcmp(lastGuard,"link: CommitVidPn affected-source 7 power-transition 0 powered-off 0"));
    testConnectorEnabled=FALSE;testSinkConnected=FALSE;testLinkActive=FALSE;

    /* The firmware's pipe owns each call when the connector is off: the scaler route, the fixed pipe, and a
     * power transition. */
    memset(&d,0,sizeof(d));d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;q[0]=good;memset(r,0x5a,sizeof(r));
    d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryRefused;
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_ACCESS_DENIED);
    CHECK(r[0].Status==STATUS_ACCESS_DENIED && r[0].Owner==BC250_PATH_OWNER_STATIC);
    CHECK(r[0].Outcome==BC250_PATH_REFUSED && r[0].Picture==BC250_PATH_PICTURE_KEPT);
    d.Modeset.InheritedFixed=TRUE;memset(r,0x5a,sizeof(r));
    CHECK(DisplayPathCommit(&d,NULL,q,1,r)==STATUS_SUCCESS && !d.ModeActive);
    CHECK(r[0].Status==STATUS_SUCCESS && r[0].Owner==BC250_PATH_OWNER_STATIC);
    CHECK(r[0].Outcome==BC250_PATH_UNCHANGED && r[0].Picture==BC250_PATH_PICTURE_KEPT);
    q[0].Flags=BC250_PATH_ACTIVE|BC250_PATH_POWER_ONLY;memset(r,0x5a,sizeof(r));
    d.ModeActive=TRUE;
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_SUCCESS && r[0].Owner==BC250_PATH_OWNER_STATIC);
    CHECK(r[0].Outcome==BC250_PATH_UNCHANGED && r[0].Picture==BC250_PATH_PICTURE_KEPT);
    /* Static POWER_ON when !ModeActive falls through to DisplayInheritedVidPn instead of returning early. */
    d.ModeActive=FALSE;memset(r,0x5a,sizeof(r));
    CHECK(DisplayPathCommit(&d,&handle,q,1,r)==STATUS_ACCESS_DENIED && r[0].Owner==BC250_PATH_OWNER_STATIC);
    /* Real ModesetCommitResult outcomes: fixed pipe UNCHANGED, same shape UNCHANGED, D3 UNCHANGED,
     * failed ProgramLocked DARK/UNKNOWN, unsupported size REFUSED/KEPT. */
    memset(&d,0,sizeof(d));d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;d.Post.Width=1920;d.Post.Height=1080;
    d.Modeset.InheritedFixed=TRUE;d.Modeset.InheritedSupport=BC250_SCALING_BIT(BC250_SCALING_IDENTITY);
    CHECK(ModesetCommitResult(&d,1920,1080,BC250_SCALING_IDENTITY,&r[0])==STATUS_SUCCESS);
    CHECK(r[0].Outcome==BC250_PATH_UNCHANGED && r[0].Picture==BC250_PATH_PICTURE_KEPT && r[0].PrimaryPipes==1);
    memset(&d,0,sizeof(d));d.DisplayBackend=BC250_DISPLAY_BACKEND_DCN_2_01;d.DcnCaps=&Bc250DcnCaps201;d.Post.Width=1920;d.Post.Height=1080;d.Modeset.Level=BC250_DISPLAY_MODES_SCALED;
    d.Modeset.Modes.Count=1;d.Modeset.Modes.Modes[0].Width=1280;d.Modeset.Modes.Modes[0].Height=720;
    d.Modeset.SourceWidth=1920;d.Modeset.SourceHeight=1080;d.Modeset.Scaling=BC250_SCALING_IDENTITY;
    CHECK(ModesetCommitResult(&d,1920,1080,BC250_SCALING_IDENTITY,&r[0])==STATUS_SUCCESS);
    CHECK(r[0].Outcome==BC250_PATH_UNCHANGED && r[0].Picture==BC250_PATH_PICTURE_KEPT && r[0].PrimaryPipes==1);
    d.Modeset.Suspended=TRUE;
    CHECK(ModesetCommitResult(&d,1280,720,BC250_SCALING_ASPECT,&r[0])==STATUS_SUCCESS);
    CHECK(r[0].Outcome==BC250_PATH_UNCHANGED && r[0].Picture==BC250_PATH_PICTURE_KEPT && r[0].PrimaryPipes==1);
    d.Modeset.Suspended=FALSE;
    CHECK(ModesetCommitResult(&d,1920,1080,BC250_SCALING_IDENTITY,&r[0])==STATUS_NOT_SUPPORTED);
    CHECK(r[0].Outcome==BC250_PATH_DARK && r[0].Picture==BC250_PATH_PICTURE_UNKNOWN && !r[0].PrimaryPipes);
    CHECK(ModesetCommitResult(&d,640,480,BC250_SCALING_IDENTITY,&r[0])==STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
    CHECK(r[0].Outcome==BC250_PATH_REFUSED && r[0].Picture==BC250_PATH_PICTURE_KEPT && !r[0].PrimaryPipes);
}
