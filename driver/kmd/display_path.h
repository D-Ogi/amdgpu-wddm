#ifndef BC250_DISPLAY_PATH_H
#define BC250_DISPLAY_PATH_H

// The types of the commit interface of the display path (docs/design/fp16-scanout.md, "The commit interface of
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
#define BC250_PATH_PRESERVE_INHERITED  0x4u  // keep the timing and the content of the firmware; no route admits it yet

// A VidPN that has no path for the source is a detach. The path commit finds that in the VidPN.
typedef struct _BC250_PATH_INPUT {
    ULONG SourceId;             // the video present source that the caller names; the board has the source 0
    ULONG TargetId;             // the video present target
    ULONG Flags;                // BC250_PATH_*
    ULONG WireFormat;           // 0: the default of the route, RGB with 8 bits a colour
    ULONG OutputColorSpace;     // 0: SDR
} BC250_PATH_INPUT;

// The owner of the pipe for the call.
#define BC250_PATH_OWNER_NONE       0u  // the call was refused before a route had it
#define BC250_PATH_OWNER_STATIC     1u  // the firmware's pipe: the fixed pipe, or the scaler of the static route
#define BC250_PATH_OWNER_CONNECTOR  2u  // the connector route: the planner and the link

typedef struct _BC250_PATH_RESULT {
    NTSTATUS Status;
    ULONG Owner;                // BC250_PATH_OWNER_*
} BC250_PATH_RESULT;

#endif
