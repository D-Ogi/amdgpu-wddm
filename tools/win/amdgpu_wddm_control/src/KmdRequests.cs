// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests of the tuning page as the driver takes them: the operation numbers and the structures. Native.cs sends
// them. This file has no call of a DLL, so the unit tests read the same bytes that go to the driver.
using System.Runtime.InteropServices;

namespace AmdgpuWddmControl
{
    public static partial class Kmd
    {
        // One request on the voltage curve. Mv is null for every operation that carries no curve.
        public struct CurveRequest
        {
            public uint Op, WindowMs;
            public uint[] Mv;
            public uint Serial;                     // KEEP: the trial that the caller shows; 0 names none
            public ulong ExpectedGeneration;
        }

        // BC250_CPU_REQUEST of tools/win/bc250kmd_cli/bc250kmd_cli.c, 56 bytes. Size says which fields the DLL may
        // read, so an older application and a newer DLL refuse each other instead of guessing.
        // WheaEvents, ChecksumErrors and Loaded are what the caller knows and the driver cannot see: this app
        // runs no load of its own, so it leaves all three at 0 and the driver judges no clock stretching.
        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        public struct CpuRequest
        {
            public uint Size, Op, Given, MaxMHz, UvSteps, TempC, TrialMs;
            public uint CoreMask;
            public uint WheaEvents, ChecksumErrors, Loaded;
            // KEEP: the trial that the caller shows; 0 names none. It goes last, in the four bytes of padding that
            // the released layout left before ExpectedGeneration, so no released field moves.
            public uint Serial;
            public ulong ExpectedGeneration;
        }

        // BC250_FAN_REQUEST of tools/win/bc250kmd_cli/bc250kmd_cli.c, 104 bytes. Size says which fields the DLL may read.
        [StructLayout(LayoutKind.Sequential, Pack = 8)]
        public struct FanRequest
        {
            public uint Size, Op, Profile, Points;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 8)] public uint[] CurveC;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 8)] public uint[] CurvePct;
            public uint FixedPct, LeaseMs, Store, Reserved;
            public ulong ExpectedGeneration;
        }

        public const uint FanOpRead = 0, FanOpBoard = 1, FanOpCurve = 2, FanOpFixed = 3, FanOpRenew = 4;

        public const uint CurveOpRead = 0, CurveOpSet = 1, CurveOpKeep = 2, CurveOpCancel = 3, CurveOpReset = 4;
        public const uint CpuOpRead = 0, CpuOpReadback = 1, CpuOpSet = 2, CpuOpKeep = 3, CpuOpCancel = 4,
            CpuOpReset = 5, CpuOpCores = 6, CpuOpSearchBegin = 7, CpuOpSearchStep = 8;

        public static FanRequest NewFanRequest(uint op)
        {
            return new FanRequest
            {
                Size = (uint)Marshal.SizeOf(typeof(FanRequest)), Op = op,
                CurveC = new uint[KmdReply.FanCurveSlots], CurvePct = new uint[KmdReply.FanCurveSlots],
            };
        }
    }
}
