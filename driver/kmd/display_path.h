/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#ifndef BC250_DISPLAY_PATH_H
#define BC250_DISPLAY_PATH_H

// The types of the commit interface of the display path (docs/archive/design/fp16-scanout.md, "The commit interface of
// the display path"). A DDI adapter reads the arguments of one DDI entry. It gives the functional VidPN and one
// BC250_PATH_INPUT for each path to DisplayPathCommit (display.c), and it gets one BC250_PATH_RESULT for each
// path. The path commit owns the route, the admission, the committed state, the start-health record and the
// audio endpoint.
//
// The path commit reads the modes, the scaling and the rotation of the VidPN itself, inside its transaction.
// An adapter does not decode them. The order of that read is behaviour: the power rule answers before a read,
// the inherited route closes the mode before it, and the connector route looks at its snapshot first.
//
// This file has no device type and no dxgkrnl type, so a host test can compile it.

// The flags of a path. The adapter sets them.
#define BC250_PATH_ACTIVE              0x1u  // the caller wants a picture on the path after the call
#define BC250_PATH_POWER_ONLY          0x2u  // only the power of the path changes; the modes are the committed ones
#define BC250_PATH_PRESERVE_INHERITED  0x4u  // keep the timing and the content of the firmware when the request matches it
#define BC250_PATH_BLANK_UNTIL_PLANE   0x8u  // send black after the commit until the OS flips a plane (no pixel writes)
#define BC250_PATH_WIRE_10BPC          0x10u // 10 bpc RGB wire depth (admitted only when Hdr10 gate is open)
#define BC250_PATH_WIRE_HDR10          0x20u // BT.2020 + ST 2084 PQ HDR10 wire signaling (implies 10 bpc)

// Only the CommitVidPn adapter requests a connectivity check.
#define BC250_PATH_CHECK_MONITOR       0x40u
// CommitVidPn commits the whole functional VidPN topology (not a partial target list).
#define BC250_PATH_WHOLE_TOPOLOGY      0x80u

// Classify a complete topology before choosing a timing. A detach has no
// monitor requirement. The single-target limit applies to both adapters.
typedef enum _BC250_TOPOLOGY_PLAN {
    BC250_TOPOLOGY_DETACH,
    BC250_TOPOLOGY_SINGLE,
    BC250_TOPOLOGY_MISSING,
    BC250_TOPOLOGY_UNSUPPORTED
} BC250_TOPOLOGY_PLAN;

static inline BC250_TOPOLOGY_PLAN Bc250PlanTopology(unsigned long long Paths, int Connected, ULONG Flags)
{
    if (!Paths) return BC250_TOPOLOGY_DETACH;
    if (Paths != 1) return BC250_TOPOLOGY_UNSUPPORTED;
    if (Connected) return BC250_TOPOLOGY_SINGLE;
    return (Flags & BC250_PATH_CHECK_MONITOR) ? BC250_TOPOLOGY_MISSING : BC250_TOPOLOGY_UNSUPPORTED;
}

// A VidPN that has no path for the source is a detach. The path commit finds that in the VidPN.
typedef struct _BC250_PATH_INPUT {
    ULONG SourceId;             // the video present source that the caller names; the board has the source 0
    ULONG TargetId;             // the video present target
    ULONG Flags;                // BC250_PATH_*
    ULONG WireFormat;           // 0: the default of the route, RGB with 8 bits a colour
    ULONG OutputColorSpace;     // 0: SDR
} BC250_PATH_INPUT;

// Normalize the wire decision once, without changing either adapter's input.
static inline BC250_PATH_INPUT Bc250PlanPath(const BC250_PATH_INPUT* Input, unsigned WireBpc, int Hdr10)
{
    BC250_PATH_INPUT plan = *Input;
    if (WireBpc == 10u) plan.Flags |= BC250_PATH_WIRE_10BPC;
    if (Hdr10) plan.Flags |= BC250_PATH_WIRE_HDR10;
    return plan;
}

// The owner of the pipe for the call.
#define BC250_PATH_OWNER_NONE       0u  // the call was refused before a route had it
#define BC250_PATH_OWNER_STATIC     1u  // the firmware's pipe: the fixed pipe, or the scaler of the static route
#define BC250_PATH_OWNER_CONNECTOR  2u  // the connector route: the planner and the link

// The outcome of one path commit (docs/archive/design/fp16-scanout.md, revision 4). The first five have a success
// status; the last four have a failure status. An adapter selects its own answer from the outcome and Picture.
typedef enum _BC250_PATH_OUTCOME {
    BC250_PATH_UNCHANGED,     // a success with no change; the timing and the plan are those of before the call
    BC250_PATH_PLANE_PLAN,    // the plan of the planes changed; the timing on the wire did not
    BC250_PATH_TIMING,        // a new timing is on the wire
    BC250_PATH_OFF,           // the call set the link to off: a detach
    BC250_PATH_INHERITED,     // the answer to BC250_PATH_PRESERVE_INHERITED: the state of the firmware stays
    BC250_PATH_REFUSED,       // the request is refused; the timing and the plan are those of before the call
    BC250_PATH_RECOVERED,     // the change failed, and the previous mode is back
    BC250_PATH_DARK,          // the change failed, and the previous mode is not back
    BC250_PATH_INCOMPLETE     // the change is on the wire, and the committed state is not that of the request
} BC250_PATH_OUTCOME;

// The state of the wire after the call. A success that leaves the link off has BC250_PATH_PICTURE_OFF.
typedef enum _BC250_PATH_PICTURE {
    BC250_PATH_PICTURE_KEPT,      // the timing ran on; the plane has the surface that it had before the call
    BC250_PATH_PICTURE_DRIVER,    // the timing ran on; the plane has the surface of the driver (or a commit blank)
    BC250_PATH_PICTURE_SYNC_LOST, // the timing generator stopped in the call; the plane has the surface of the driver
    BC250_PATH_PICTURE_OFF,       // the link is off
    BC250_PATH_PICTURE_UNKNOWN    // a write failed, and the route cannot say what the wire has
} BC250_PATH_PICTURE;

typedef struct _BC250_PATH_RESULT {
    NTSTATUS Status;
    BC250_PATH_OUTCOME Outcome;
    ULONG Owner;                // BC250_PATH_OWNER_*
    BC250_PATH_PICTURE Picture;
    BOOLEAN PlanesChanged;      // the planes have a new plan: the OS must check its planes again
    BOOLEAN SinkChanged;        // the connector got a new generation in the call: a hot-plug report follows
    ULONG PrimaryPipes;         // the pipes of the primary plane in the committed plan; 1 on DCN 2.0.1
} BC250_PATH_RESULT;

#endif
