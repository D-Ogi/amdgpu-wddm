// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whose driver package does the graphics card use now?
//
// The name of the service does not answer that: another program can install its own build of this driver under the same
// name. The name that the INF had before Windows published it as oem<n>.inf and the provider answer it together. The
// rule is the one of tools/release/installer/driver-owner.ps1, and both answer the cases of
// tools/release/test-driver-owner-cases.json.
//
// The window offers no update and no repair while a card uses a foreign package, or while a reading fails: both would
// replace the driver of the other program. A page can be old when a person presses its button, so whatever starts Setup
// reads the answer again right before (HelpGuides.StartRepair, SelfUpdate.Launch). Reads only, no administrator.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

namespace AmdgpuWddmControl
{
    public enum DriverOwnerState { Unknown, Foreign, Ours, None }     // in the order in which one card decides for all of them

    public sealed class DriverOwner
    {
        public DriverOwnerState State;      // Unknown until a reading says something else
        public string Provider = "";        // of a foreign package, as its INF gives it
        public string Detail = "not read";  // for the support report

        // Our packages: the INF name and each provider that it had.
        static readonly Dictionary<string, string[]> OurInfs = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase)
        {
            { "bc250kmd.inf", new[] { "amdgpu-wddm", "BC-250 lab (D-Ogi)" } },
            { "bc250kmd_phoenix.inf", new[] { "Nagi (amdgpu-wddm)" } },
        };

        // The answer for one reading. An empty text is a property that the device does not have.
        public static DriverOwner Decide(string error, string published, string original, string provider, string service)
        {
            published = published ?? ""; original = LeafName(original ?? ""); provider = (provider ?? "").Trim(); service = service ?? "";
            Func<DriverOwnerState, string, DriverOwner> answer = (state, detail) => new DriverOwner { State = state, Provider = Plain(provider), Detail = Plain(detail) };
            if (!string.IsNullOrEmpty(error)) return answer(DriverOwnerState.Unknown, "not read: " + error);
            if (published.Length == 0)
                return service.Length == 0 ? answer(DriverOwnerState.None, "no driver")
                    : answer(DriverOwnerState.Unknown, "service " + service + " without a driver package");
            if (!IsPublishedName(published))
                return string.Equals(service, DriverFamilies.ServiceName, StringComparison.OrdinalIgnoreCase)
                    ? answer(DriverOwnerState.Unknown, "service " + service + " with " + published + ", a package of Windows")
                    : answer(DriverOwnerState.None, "a driver of Windows (" + published + ")");
            if (original.Length == 0 || provider.Length == 0)
                return answer(DriverOwnerState.Unknown, published + " without its " + (provider.Length == 0 ? "provider" : "original name"));
            string[] ours;
            bool own = OurInfs.TryGetValue(original, out ours) && ours.Contains(provider, StringComparer.OrdinalIgnoreCase);
            return answer(own ? DriverOwnerState.Ours : DriverOwnerState.Foreign, original + " from " + provider + " (" + published + ")");
        }

        // The file name of a path. Path.GetFileName throws on a character that a path cannot have.
        static string LeafName(string path) { return path.Split('\\', '/').Last().Trim(); }

        static bool IsPublishedName(string inf) { return Regex.IsMatch(inf, @"\Aoem[0-9]+\.inf\z", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant); }

        // Package ownership and a target for this release are separate questions.
        bool noTarget;

        // Only a supported card with no installed driver permits a first install.
        public static DriverOwner Of(IEnumerable<DriverOwner> cards)
        {
            return cards.OrderBy(c => c.State).FirstOrDefault() ?? new DriverOwner { State = DriverOwnerState.None, noTarget = true, Detail = "no supported graphics card" };
        }

        public bool AllowsChange { get { return !noTarget && (State == DriverOwnerState.Ours || State == DriverOwnerState.None); } }

        // What the window says in place of an update and a repair, or null when it offers both.
        public string Notice
        {
            get
            {
                if (noTarget && State != DriverOwnerState.Unknown)
                {
                    string reason = Strings.T("drv.owner.no-target");
                    return State == DriverOwnerState.Foreign ? reason + " " + Strings.T("drv.owner.provider", Provider) : reason;
                }
                return AllowsChange ? null : State == DriverOwnerState.Foreign ? Strings.T("drv.owner.foreign", Provider) : Strings.T("drv.owner.unknown");
            }
        }

        // What Help says in place of a repair, or null. An installation of ours that stopped in the middle stays
        // repairable: the person agreed to replace the other driver, and the setup window names it again.
        public string RepairNotice(bool installStopped) { return installStopped && !noTarget ? null : Notice; }

        // A text that can come from another program: one line of at most 100 characters, without control characters, line
        // breaks, characters that change the direction of a text, and halves of a character.
        static string Plain(string text)
        {
            var kept = new StringBuilder();
            for (int i = 0; i < text.Length; i++)
            {
                bool pair = char.IsSurrogatePair(text, i);
                var kind = CharUnicodeInfo.GetUnicodeCategory(text, i);
                if (pair || !char.IsSurrogate(text[i]))
                    if (!NotPlain.Contains(kind)) kept.Append(text, i, pair ? 2 : 1);
                if (pair) i++;
            }
            if (kept.Length <= 100) return kept.ToString();
            return kept.ToString(0, char.IsHighSurrogate(kept[96]) ? 96 : 97) + "...";
        }

        static readonly UnicodeCategory[] NotPlain =
            { UnicodeCategory.Control, UnicodeCategory.Format, UnicodeCategory.LineSeparator, UnicodeCategory.ParagraphSeparator };

        // ---- this computer --------------------------------------------------------------------------------------

        // Match Setup's single release target. A lab adapter can use the same service.
        // Until Setup can select an adapter, do not offer a change on a mixed system.
        static DriverOwner ForDevices(IEnumerable<string> ids, Func<string, DriverOwner> read)
        {
            var cards = new List<DriverOwner>();
            int targets = 0;
            foreach (string id in ids)
            {
                if (DriverFamilies.MatchesHardwareId(id)) targets++;
                else if (!DriverFamilies.MatchesOwnerOnly(id)) continue;
                cards.Add(read(id));
            }
            var owner = Of(cards);
            if (targets == 1 && cards.Count == 1) return owner;
            return new DriverOwner { State = owner.State, Provider = owner.Provider, noTarget = true,
                Detail = "release targets " + targets + ", cards checked " + cards.Count + ": " + owner.Detail };
        }

        // The answer for the supported cards that are present now. It never throws: a failed reading is Unknown.
        public static DriverOwner ReadHere() { return ReadDevices(DisplayDevices, Read); }

        internal static DriverOwner ReadDevices(Func<IEnumerable<string>> devices, Func<string, DriverOwner> read)
        {
            try { return ForDevices(devices(), read); }
            catch (Exception e) { return new DriverOwner { noTarget = true, Detail = Plain("device list: " + e.Message) }; }
        }

        static DriverOwner Read(string instance)
        {
            string published = "", original = "", provider = "", service = "", error = null;
            try
            {
                uint node;
                Expect(CM_Locate_DevNode(out node, instance, 0), "the device");
                published = Property(node, DriverInfPath);
                provider = Property(node, DriverProvider);
                service = Property(node, Service);
                if (IsPublishedName(published)) original = OriginalName(published);
            }
            catch (Exception e) { error = e.Message; }
            return Decide(error, published, original, provider, service);
        }

        static List<string> DisplayDevices()
        {
            // The list can grow between the two calls. Then the second one asks for more room.
            for (int attempt = 0; attempt < 4; attempt++)
            {
                uint length;
                Expect(CM_Get_Device_ID_List_Size(out length, "{" + DriverFamilies.DisplayClassGuid.Trim('{', '}') + "}", PresentOfClass), "the size of the list of devices");
                var text = new char[length];
                uint result = CM_Get_Device_ID_List("{" + DriverFamilies.DisplayClassGuid.Trim('{', '}') + "}", text, length, PresentOfClass);
                if (result == CrBufferSmall) continue;
                Expect(result, "the list of devices");
                return new string(text).Split(new[] { '\0' }, StringSplitOptions.RemoveEmptyEntries).ToList();
            }
            throw new InvalidOperationException("the list of devices changes too often");
        }

        // A text property of the device. Empty: the device does not have it.
        static string Property(uint node, DevPropKey key)
        {
            var bytes = new byte[2048];
            uint type, size = (uint)bytes.Length;
            uint result = CM_Get_DevNode_Property(node, ref key, out type, bytes, ref size, 0);
            if (result == CrNoSuchValue) return "";
            Expect(result, "device property " + key.pid);
            if (type != DevPropTypeString) throw new InvalidOperationException("device property " + key.pid + " has type " + type);
            return Encoding.Unicode.GetString(bytes, 0, (int)size).TrimEnd('\0');
        }

        // The name that oem<n>.inf had before, from its folder in the driver store.
        static string OriginalName(string published)
        {
            var path = new StringBuilder(1024);
            uint needed;
            if (!SetupGetInfDriverStoreLocation(published, IntPtr.Zero, null, path, (uint)path.Capacity, out needed))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return Path.GetFileName(path.ToString());
        }

        static void Expect(uint result, string what)
        {
            if (result != CrSuccess) throw new InvalidOperationException(what + ": code 0x" + result.ToString("X", CultureInfo.InvariantCulture));
        }

        // cfgmgr32.h, devpkey.h and devpropdef.h of SDK 10.0.26100.
        const uint CrSuccess = 0, CrBufferSmall = 0x1A, CrNoSuchValue = 0x25, DevPropTypeString = 0x12;
        const uint PresentOfClass = 0x100 | 0x200;      // CM_GETIDLIST_FILTER_PRESENT, CM_GETIDLIST_FILTER_CLASS

        static readonly Guid DriverProperties = new Guid(0xa8b865dd, 0x2e3d, 0x4094, 0xad, 0x97, 0xe5, 0x93, 0xa7, 0x0c, 0x75, 0xd6);
        static readonly DevPropKey DriverInfPath = new DevPropKey { fmtid = DriverProperties, pid = 5 };
        static readonly DevPropKey DriverProvider = new DevPropKey { fmtid = DriverProperties, pid = 9 };
        static readonly DevPropKey Service = new DevPropKey { fmtid = new Guid(0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0), pid = 6 };

        [StructLayout(LayoutKind.Sequential)]
        struct DevPropKey { public Guid fmtid; public uint pid; }

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, EntryPoint = "CM_Get_Device_ID_List_SizeW")]
        static extern uint CM_Get_Device_ID_List_Size(out uint length, string filter, uint flags);

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, EntryPoint = "CM_Get_Device_ID_ListW")]
        static extern uint CM_Get_Device_ID_List(string filter, [Out] char[] buffer, uint length, uint flags);

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, EntryPoint = "CM_Locate_DevNodeW")]
        static extern uint CM_Locate_DevNode(out uint node, string instance, uint flags);

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, EntryPoint = "CM_Get_DevNode_PropertyW")]
        static extern uint CM_Get_DevNode_Property(uint node, ref DevPropKey key, out uint type, [Out] byte[] buffer, ref uint size, uint flags);

        [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "SetupGetInfDriverStoreLocationW")]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool SetupGetInfDriverStoreLocation(string inf, IntPtr platform, string locale, StringBuilder path, uint size, out uint needed);
    }
}
