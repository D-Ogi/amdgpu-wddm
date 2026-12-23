// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
using System.Reflection;
using System.Runtime.Versioning;

[assembly: AssemblyTitle("Nagi Control App")]
[assembly: AssemblyProduct("Nagi")]
[assembly: AssemblyDescription("Control application of Nagi (amdgpu-wddm), the graphics driver for the ASRock BC-250")]
[assembly: AssemblyVersion("0.7.0.0")]
[assembly: AssemblyFileVersion("0.7.0.0")]
// csc does not add this attribute by itself; without it the runtime treats the exe as an old-framework image and
// SecurityProtocolType.SystemDefault would not mean "the operating system's choice" (review 916 A5). build.ps1 checks
// the built image for the string.
[assembly: TargetFramework(".NETFramework,Version=v4.8", FrameworkDisplayName = ".NET Framework 4.8")]
