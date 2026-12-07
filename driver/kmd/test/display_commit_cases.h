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
    d.Dxgk.DxgkCbQueryVidPnInterface=CommitQueryRefused;d.ModeActive=TRUE;d.SourceVisible=TRUE;CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_ACCESS_DENIED && d.ModeActive && d.CommitSeen);
    CHECK(CommitOneSection() && healthVisible && !healthOpen && !audioCalls);

    /* The inherited route. It closes the mode before it reads the VidPN. The first commit of a start has one
     * line with the status and the committed state, after the health section. */
    memset(&d,0,sizeof(d));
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
    d.Modeset.InheritedFixed=TRUE;d.ModeActive=TRUE;c.Flags.PathPowerTransition=1;c.Flags.PathPoweredOff=1;
    CommitSeamsReset();
    CHECK(Bc250CommitVidPn(&d,&c)==STATUS_SUCCESS && d.ModeActive && d.CommitPowerOnly==1 && !powerQueryDepth);
    CHECK(CommitOneSection() && !healthOpen && audioCalls==1 && !audioOn);
    CHECK(!strcmp(lastGuard,
        "display: first inherited commit status 00000000 source 0x0 pitch 0 support 0 active 1 power 1/1"));
}
