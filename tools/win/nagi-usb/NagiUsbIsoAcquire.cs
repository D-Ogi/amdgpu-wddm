// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Compliant Windows 11 ISO acquisition helper for the Nagi USB installer (docs/design/nagi-usb-installer.md).
//
// Strictly user-initiated and compliant:
//   - Never scrapes Microsoft web pages, never runs headless browsers, never bypasses CAPTCHA or anti-bot checks.
//   - Option 1: Pick existing local ISO (handled by UI OpenFileDialog).
//   - Option 2: Open Microsoft's official download page in the user's visible default browser + IsoDownloadsWatcher.
//   - Option 3: ResumableIsoDownloader for a direct Microsoft ISO link copied by the user, with strict HTTPS and
//     DNS label-boundary .microsoft.com allowlist on initial URL AND every redirect hop, P1 expiry check, free-space
//     pre-check, Range/If-Range resume, optional streaming SHA-256 verification (fail closed on mismatch), and atomic rename.
//
// Compiled with C# 5 (/langversion:5) and C# 7.3 (/warnaserror+), pure ASCII, .NET Framework 4.x.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

namespace AmdgpuWddm
{
    public delegate bool IsoUrlValidator(string url, DateTime utcNow, out Uri uri, out string safeFileName, out string refusalCode);

    public sealed class IsoDownloadOptions
    {
        public long MinIsoBytes { get; set; }
        public long MaxIsoBytes { get; set; }
        public long FreeSpaceBufferBytes { get; set; }
        public int MaxRedirects { get; set; }
        public int ConnectTimeoutMs { get; set; }
        public int ReadWriteTimeoutMs { get; set; }
        public IsoUrlValidator UrlValidator { get; set; }
        public Func<string, long> FreeSpaceProvider { get; set; }
        public Func<DateTime> UtcNowProvider { get; set; }

        public IsoDownloadOptions()
        {
            MinIsoBytes = NagiUsbIsoAcquire.DefaultMinIsoBytes;
            MaxIsoBytes = NagiUsbIsoAcquire.DefaultMaxIsoBytes;
            FreeSpaceBufferBytes = NagiUsbIsoAcquire.DefaultFreeSpaceBufferBytes;
            MaxRedirects = NagiUsbIsoAcquire.DefaultMaxRedirects;
            ConnectTimeoutMs = 30000;
            ReadWriteTimeoutMs = 60000;
            UrlValidator = NagiUsbIsoAcquire.ValidateOfficialMicrosoftIsoUrl;
            FreeSpaceProvider = NagiUsbIsoAcquire.GetAvailableFreeSpace;
            UtcNowProvider = () => DateTime.UtcNow;
        }
    }

    public sealed class IsoDownloadProgress
    {
        public long BytesReceived { get; set; }
        public long TotalBytes { get; set; }
        public double Percent { get; set; }
        public double MegabytesPerSecond { get; set; }
        public string Stage { get; set; } // "connecting", "downloading", "verifying"
    }

    public sealed class IsoDownloadResult
    {
        public bool Ok { get; set; }
        public bool Cancelled { get; set; }
        public string RefusalCode { get; set; }
        public string Detail { get; set; }
        public string FinalPath { get; set; }
        public string ComputedSha256 { get; set; }
    }

    public static class NagiUsbIsoAcquire
    {
        public const string MicrosoftDownloadPageUrl = "https://www.microsoft.com/software-download/windows11";
        public const long DefaultMinIsoBytes = 1024L * 1024L * 1024L;          // 1 GiB
        public const long DefaultMaxIsoBytes = 16L * 1024L * 1024L * 1024L;    // 16 GiB
        public const long DefaultFreeSpaceBufferBytes = 512L * 1024L * 1024L;  // 512 MiB
        public const int DefaultMaxRedirects = 5;

        static readonly Guid FolderIdDownloads = new Guid("374DE290-123F-4565-9164-39C4925E467B");
        static readonly DateTime UnixEpochUtc = new DateTime(1970, 1, 1, 0, 0, 0, DateTimeKind.Utc);

        static readonly string[] BrowserTempExtensions =
        {
            ".crdownload", ".part", ".tmp", ".download", ".opdownload", ".aria2"
        };

        [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
        static extern int SHGetKnownFolderPath(ref Guid rfid, uint dwFlags, IntPtr hToken, out IntPtr ppszPath);

        // Resolves the invoking user's real Downloads folder (handles redirected Downloads folders cleanly).
        public static string ResolveKnownDownloadsFolder()
        {
            IntPtr pPath = IntPtr.Zero;
            try
            {
                Guid id = FolderIdDownloads;
                int hr = SHGetKnownFolderPath(ref id, 0u, IntPtr.Zero, out pPath);
                if (hr == 0 && pPath != IntPtr.Zero)
                {
                    string path = Marshal.PtrToStringUni(pPath);
                    if (!string.IsNullOrWhiteSpace(path)) return path;
                }
            }
            catch (Exception) { }
            finally
            {
                if (pPath != IntPtr.Zero) Marshal.FreeCoTaskMem(pPath);
            }
            try
            {
                string profile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
                if (!string.IsNullOrWhiteSpace(profile))
                    return Path.Combine(profile, "Downloads");
            }
            catch (Exception) { }
            return null;
        }

        public static long GetAvailableFreeSpace(string directoryPath)
        {
            string full = Path.GetFullPath(directoryPath);
            string root = Path.GetPathRoot(full);
            var info = new DriveInfo(root);
            return info.AvailableFreeSpace;
        }

        // Strict DNS label-boundary allowlist for official Microsoft ISO delivery hosts.
        // Accepts true subdomains of microsoft.com (e.g. software.download.prss.microsoft.com,
        // software-static.download.prss.microsoft.com, software.download.microsoft.com, download.microsoft.com),
        // rejecting bare microsoft.com, evil-microsoft.com, microsoft.com.attacker.tld, IPs, empty labels, and trailing dots.
        public static bool IsAllowedMicrosoftIsoHost(string host)
        {
            if (string.IsNullOrWhiteSpace(host)) return false;
            string h = host.Trim().ToLowerInvariant();
            if (h.Length > 253) return false;
            if (h[0] == '.' || h[h.Length - 1] == '.') return false;
            const string suffix = ".microsoft.com";
            if (!h.EndsWith(suffix, StringComparison.Ordinal)) return false;
            if (h.Length <= suffix.Length) return false;

            string[] labels = h.Split('.');
            if (labels.Length < 3) return false;
            for (int i = 0; i < labels.Length; i++)
            {
                string lbl = labels[i];
                if (lbl.Length == 0 || lbl.Length > 63) return false;
                if (lbl[0] == '-' || lbl[lbl.Length - 1] == '-') return false;
                for (int j = 0; j < lbl.Length; j++)
                {
                    char c = lbl[j];
                    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                    if (!ok) return false;
                }
            }
            return true;
        }

        // Validates a user-pasted or redirected Microsoft Windows 11 ISO download URL.
        public static bool ValidateOfficialMicrosoftIsoUrl(
            string url,
            DateTime utcNow,
            out Uri uri,
            out string safeFileName,
            out string refusalCode)
        {
            uri = null;
            safeFileName = null;
            refusalCode = null;

            if (string.IsNullOrWhiteSpace(url))
            {
                refusalCode = "url-empty";
                return false;
            }
            string trimmed = url.Trim();
            for (int i = 0; i < trimmed.Length; i++)
            {
                char c = trimmed[i];
                if (c < 0x20 || c == 0x7F)
                {
                    refusalCode = "url-invalid";
                    return false;
                }
            }

            Uri parsed;
            if (!Uri.TryCreate(trimmed, UriKind.Absolute, out parsed) || parsed == null)
            {
                refusalCode = "url-invalid";
                return false;
            }
            if (!string.Equals(parsed.Scheme, Uri.UriSchemeHttps, StringComparison.OrdinalIgnoreCase))
            {
                refusalCode = "url-not-https";
                return false;
            }
            if (!string.IsNullOrEmpty(parsed.UserInfo))
            {
                refusalCode = "url-userinfo";
                return false;
            }
            if (!string.IsNullOrEmpty(parsed.Fragment) || trimmed.IndexOf('#') >= 0)
            {
                refusalCode = "url-fragment";
                return false;
            }
            if (parsed.Port != 443)
            {
                refusalCode = "url-port";
                return false;
            }
            if (parsed.HostNameType != UriHostNameType.Dns || !IsAllowedMicrosoftIsoHost(parsed.Host))
            {
                refusalCode = "url-host-not-allowed";
                return false;
            }

            int qIdx = trimmed.IndexOf('?');
            string rawNoQuery = qIdx >= 0 ? trimmed.Substring(0, qIdx) : trimmed;
            int schemeEnd = rawNoQuery.IndexOf("://", StringComparison.Ordinal);
            int pathStart = schemeEnd >= 0 ? rawNoQuery.IndexOf('/', schemeEnd + 3) : -1;
            string rawPathText = pathStart >= 0 ? rawNoQuery.Substring(pathStart) : "";
            if (rawPathText.IndexOf('\\') >= 0 ||
                rawPathText.IndexOf("%5c", StringComparison.OrdinalIgnoreCase) >= 0 ||
                rawPathText.IndexOf("%2f", StringComparison.OrdinalIgnoreCase) >= 0 ||
                rawPathText.IndexOf("%2e", StringComparison.OrdinalIgnoreCase) >= 0 ||
                rawPathText.IndexOf("/../", StringComparison.Ordinal) >= 0 ||
                rawPathText.IndexOf("/./", StringComparison.Ordinal) >= 0 ||
                rawPathText.EndsWith("/..", StringComparison.Ordinal) ||
                rawPathText.EndsWith("/.", StringComparison.Ordinal))
            {
                refusalCode = "url-not-iso";
                return false;
            }

            string rawPath = parsed.AbsolutePath ?? "";
            if (rawPath.IndexOf('\\') >= 0 ||
                rawPath.IndexOf("%5c", StringComparison.OrdinalIgnoreCase) >= 0 ||
                rawPath.IndexOf("%2f", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                refusalCode = "url-not-iso";
                return false;
            }
            string[] segments = rawPath.Split('/');
            for (int i = 0; i < segments.Length; i++)
            {
                string seg;
                try { seg = Uri.UnescapeDataString(segments[i]); }
                catch (Exception) { refusalCode = "url-invalid"; return false; }
                if (seg == ".." || seg == "." || seg.IndexOf('\\') >= 0 || seg.IndexOf('/') >= 0 || seg.IndexOf('\0') >= 0)
                {
                    refusalCode = "url-not-iso";
                    return false;
                }
            }
            string lastSeg = segments.Length > 0 ? segments[segments.Length - 1] : "";
            string decodedName;
            try { decodedName = Uri.UnescapeDataString(lastSeg); }
            catch (Exception) { refusalCode = "url-invalid"; return false; }

            string sanitized = SanitizeIsoFileName(decodedName);
            if (sanitized == null)
            {
                refusalCode = "url-not-iso";
                return false;
            }

            // Check Microsoft link expiry parameter P1=<unix_epoch_seconds> when present.
            long p1Epoch;
            if (TryReadQueryInt64(parsed.Query, "P1", out p1Epoch))
            {
                long nowEpoch = (long)(utcNow.ToUniversalTime() - UnixEpochUtc).TotalSeconds;
                if (p1Epoch <= nowEpoch)
                {
                    refusalCode = "url-expired";
                    return false;
                }
            }

            uri = parsed;
            safeFileName = sanitized;
            return true;
        }

        public static string SanitizeIsoFileName(string rawName)
        {
            if (string.IsNullOrWhiteSpace(rawName)) return null;
            string name = rawName.Trim();
            if (name.Length <= 4 || name.Length > 180) return null;
            if (!name.EndsWith(".iso", StringComparison.OrdinalIgnoreCase)) return null;
            if (name.IndexOf("..", StringComparison.Ordinal) >= 0) return null;
            if (name.IndexOf(':') >= 0 || name.IndexOf('\\') >= 0 || name.IndexOf('/') >= 0) return null;
            char[] invalid = Path.GetInvalidFileNameChars();
            var sb = new StringBuilder(name.Length);
            for (int i = 0; i < name.Length; i++)
            {
                char c = name[i];
                if (c < 0x20 || c == 0x7F || Array.IndexOf(invalid, c) >= 0) return null;
                bool allowed = (c >= 'A' && c <= 'Z') ||
                               (c >= 'a' && c <= 'z') ||
                               (c >= '0' && c <= '9') ||
                               c == '.' || c == '_' || c == '-' || c == '(' || c == ')' || c == ' ';
                if (!allowed) return null;
                sb.Append(c);
            }
            string clean = sb.ToString().Trim();
            if (clean.Length <= 4 || !clean.EndsWith(".iso", StringComparison.OrdinalIgnoreCase)) return null;
            if (!string.Equals(Path.GetFileName(clean), clean, StringComparison.Ordinal)) return null;
            return clean;
        }

        static bool TryReadQueryInt64(string query, string paramName, out long value)
        {
            value = 0L;
            if (string.IsNullOrEmpty(query)) return false;
            string q = query[0] == '?' ? query.Substring(1) : query;
            string[] pairs = q.Split('&');
            for (int i = 0; i < pairs.Length; i++)
            {
                int eq = pairs[i].IndexOf('=');
                if (eq <= 0) continue;
                string k = pairs[i].Substring(0, eq);
                if (!string.Equals(k, paramName, StringComparison.OrdinalIgnoreCase)) continue;
                string v = pairs[i].Substring(eq + 1);
                if (long.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out value))
                    return true;
            }
            return false;
        }

        // Normalizes user-entered verification checksum: strips whitespace and dashes, validates exactly 64 hex chars.
        public static bool NormalizeSha256Input(string raw, out string hex64)
        {
            hex64 = null;
            if (string.IsNullOrWhiteSpace(raw)) return false;
            var sb = new StringBuilder(64);
            for (int i = 0; i < raw.Length; i++)
            {
                char c = raw[i];
                if (char.IsWhiteSpace(c) || c == '-') continue;
                bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
                if (!isHex) return false;
                sb.Append(char.ToUpperInvariant(c));
                if (sb.Length > 64) return false;
            }
            if (sb.Length != 64) return false;
            hex64 = sb.ToString();
            return true;
        }

        public static bool IsBrowserTempFile(string filePath)
        {
            if (string.IsNullOrEmpty(filePath)) return false;
            if (filePath.EndsWith(".part.meta", StringComparison.OrdinalIgnoreCase)) return true;
            for (int i = 0; i < BrowserTempExtensions.Length; i++)
                if (filePath.EndsWith(BrowserTempExtensions[i], StringComparison.OrdinalIgnoreCase))
                    return true;
            return false;
        }

        public static bool HasBrowserTempSibling(string isoPath)
        {
            if (string.IsNullOrEmpty(isoPath)) return false;
            for (int i = 0; i < BrowserTempExtensions.Length; i++)
            {
                if (File.Exists(isoPath + BrowserTempExtensions[i])) return true;
            }
            string dir = Path.GetDirectoryName(isoPath);
            string stem = Path.GetFileNameWithoutExtension(isoPath);
            if (!string.IsNullOrEmpty(dir) && !string.IsNullOrEmpty(stem))
            {
                for (int i = 0; i < BrowserTempExtensions.Length; i++)
                {
                    if (File.Exists(Path.Combine(dir, stem + BrowserTempExtensions[i]))) return true;
                }
            }
            return false;
        }

        public static bool CanOpenReadableNoWriteLock(string path)
        {
            try
            {
                using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
                {
                    return fs.Length > 0;
                }
            }
            catch (Exception)
            {
                return false;
            }
        }
    }

    // Pure testable folder watcher for browser-downloaded Windows 11 ISOs.
    // Snapshots existing *.iso files on baseline, ignores browser temp files and files < MinIsoBytes,
    // and requires 2 consecutive identical-size polls + no temp sibling + readable without write-lock.
    public sealed class IsoDownloadsWatcher
    {
        sealed class FileStamp
        {
            public long Length;
            public DateTime LastWriteUtc;
            public int StablePolls;
        }

        readonly string _directory;
        readonly long _minIsoBytes;
        readonly Func<string, bool> _canOpenReadable;
        readonly Dictionary<string, FileStamp> _baseline = new Dictionary<string, FileStamp>(StringComparer.OrdinalIgnoreCase);
        readonly Dictionary<string, FileStamp> _observed = new Dictionary<string, FileStamp>(StringComparer.OrdinalIgnoreCase);

        public string DirectoryPath { get { return _directory; } }
        public bool Active { get; private set; }
        public bool HasInProgressDownload { get; private set; }

        public IsoDownloadsWatcher(string directory, long minIsoBytes, Func<string, bool> canOpenReadable)
        {
            _directory = directory;
            _minIsoBytes = minIsoBytes > 0L ? minIsoBytes : NagiUsbIsoAcquire.DefaultMinIsoBytes;
            _canOpenReadable = canOpenReadable ?? NagiUsbIsoAcquire.CanOpenReadableNoWriteLock;
        }

        public IsoDownloadsWatcher(string directory)
            : this(directory, NagiUsbIsoAcquire.DefaultMinIsoBytes, null)
        {
        }

        public void TakeBaseline()
        {
            _baseline.Clear();
            _observed.Clear();
            HasInProgressDownload = false;
            Active = true;
            if (string.IsNullOrWhiteSpace(_directory) || !Directory.Exists(_directory)) return;
            try
            {
                string[] isos = Directory.GetFiles(_directory, "*.iso", SearchOption.TopDirectoryOnly);
                for (int i = 0; i < isos.Length; i++)
                {
                    try
                    {
                        var fi = new FileInfo(isos[i]);
                        if (!fi.Exists) continue;
                        _baseline[fi.FullName] = new FileStamp { Length = fi.Length, LastWriteUtc = fi.LastWriteTimeUtc };
                    }
                    catch (Exception) { }
                }
            }
            catch (Exception) { }
        }

        public void Stop()
        {
            Active = false;
            HasInProgressDownload = false;
        }

        public bool Poll(out string readyIsoPath)
        {
            readyIsoPath = null;
            HasInProgressDownload = false;
            if (!Active || string.IsNullOrWhiteSpace(_directory) || !Directory.Exists(_directory)) return false;

            string[] allFiles;
            try { allFiles = Directory.GetFiles(_directory, "*", SearchOption.TopDirectoryOnly); }
            catch (Exception) { return false; }

            Array.Sort(allFiles, StringComparer.OrdinalIgnoreCase);
            var seenNow = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            for (int i = 0; i < allFiles.Length; i++)
            {
                string path = allFiles[i];
                if (NagiUsbIsoAcquire.IsBrowserTempFile(path))
                {
                    HasInProgressDownload = true;
                    continue;
                }
                if (!path.EndsWith(".iso", StringComparison.OrdinalIgnoreCase)) continue;

                FileInfo fi;
                try
                {
                    fi = new FileInfo(path);
                    if (!fi.Exists) continue;
                }
                catch (Exception) { continue; }

                FileStamp baseStamp;
                if (_baseline.TryGetValue(fi.FullName, out baseStamp) &&
                    baseStamp.Length == fi.Length &&
                    baseStamp.LastWriteUtc == fi.LastWriteTimeUtc)
                {
                    continue;
                }

                seenNow.Add(fi.FullName);

                if (fi.Length < _minIsoBytes)
                {
                    HasInProgressDownload = true;
                    _observed.Remove(fi.FullName);
                    continue;
                }
                if (NagiUsbIsoAcquire.HasBrowserTempSibling(fi.FullName))
                {
                    HasInProgressDownload = true;
                    _observed.Remove(fi.FullName);
                    continue;
                }

                FileStamp obs;
                if (!_observed.TryGetValue(fi.FullName, out obs))
                {
                    _observed[fi.FullName] = new FileStamp
                    {
                        Length = fi.Length,
                        LastWriteUtc = fi.LastWriteTimeUtc,
                        StablePolls = 1
                    };
                    HasInProgressDownload = true;
                    continue;
                }

                if (obs.Length != fi.Length || obs.LastWriteUtc != fi.LastWriteTimeUtc)
                {
                    obs.Length = fi.Length;
                    obs.LastWriteUtc = fi.LastWriteTimeUtc;
                    obs.StablePolls = 1;
                    HasInProgressDownload = true;
                    continue;
                }

                obs.StablePolls++;
                if (obs.StablePolls >= 2)
                {
                    if (_canOpenReadable(fi.FullName))
                    {
                        readyIsoPath = fi.FullName;
                        Active = false;
                        HasInProgressDownload = false;
                        return true;
                    }
                    HasInProgressDownload = true;
                }
                else
                {
                    HasInProgressDownload = true;
                }
            }

            // Drop observed entries for files that disappeared.
            var stale = new List<string>();
            foreach (var kv in _observed)
                if (!seenNow.Contains(kv.Key)) stale.Add(kv.Key);
            for (int i = 0; i < stale.Count; i++) _observed.Remove(stale[i]);

            return false;
        }
    }

    // Resumable, fail-closed HTTPS ISO downloader for user-copied official Microsoft download links.
    public sealed class ResumableIsoDownloader
    {
        readonly IsoDownloadOptions _options;

        public ResumableIsoDownloader() : this(new IsoDownloadOptions()) { }

        public ResumableIsoDownloader(IsoDownloadOptions options)
        {
            _options = options ?? new IsoDownloadOptions();
        }

        sealed class PartMeta
        {
            public string ETag;
            public string LastModified;
            public long TotalBytes;
        }

        static PartMeta ReadMeta(string metaPath)
        {
            if (IsReparsePoint(metaPath)) return null;
            if (!File.Exists(metaPath)) return null;
            try
            {
                var meta = new PartMeta();
                string[] lines = File.ReadAllLines(metaPath, Encoding.UTF8);
                for (int i = 0; i < lines.Length; i++)
                {
                    int eq = lines[i].IndexOf('=');
                    if (eq <= 0) continue;
                    string k = lines[i].Substring(0, eq).Trim();
                    string v = lines[i].Substring(eq + 1).Trim();
                    if (k == "ETag") meta.ETag = v;
                    else if (k == "LastModified") meta.LastModified = v;
                    else if (k == "TotalBytes")
                    {
                        long n;
                        if (long.TryParse(v, NumberStyles.Integer, CultureInfo.InvariantCulture, out n)) meta.TotalBytes = n;
                    }
                }
                return meta;
            }
            catch (Exception) { return null; }
        }

        static void WriteMeta(string metaPath, PartMeta meta)
        {
            if (IsReparsePoint(metaPath)) return;
            try
            {
                var sb = new StringBuilder();
                if (!string.IsNullOrEmpty(meta.ETag)) sb.Append("ETag=").AppendLine(meta.ETag);
                if (!string.IsNullOrEmpty(meta.LastModified)) sb.Append("LastModified=").AppendLine(meta.LastModified);
                sb.Append("TotalBytes=").AppendLine(meta.TotalBytes.ToString(CultureInfo.InvariantCulture));
                File.WriteAllText(metaPath, sb.ToString(), new UTF8Encoding(false));
            }
            catch (Exception) { }
        }

        public static bool IsReparsePoint(string path)
        {
            if (string.IsNullOrEmpty(path)) return false;
            try
            {
                FileAttributes attrs = File.GetAttributes(path);
                return (attrs & FileAttributes.ReparsePoint) != 0;
            }
            catch (FileNotFoundException) { return false; }
            catch (DirectoryNotFoundException) { return false; }
            catch (Exception)
            {
                // Fail closed if attributes cannot be read for an existing path.
                return true;
            }
        }

        public static bool TryParseContentRange(string header, out long start, out long end, out long total)
        {
            start = end = total = 0L;
            if (string.IsNullOrWhiteSpace(header)) return false;
            string s = header.Trim();
            if (!s.StartsWith("bytes ", StringComparison.OrdinalIgnoreCase)) return false;
            string rest = s.Substring(6).Trim();
            int slash = rest.IndexOf('/');
            if (slash <= 0 || slash >= rest.Length - 1) return false;
            string rangePart = rest.Substring(0, slash).Trim();
            string totalPart = rest.Substring(slash + 1).Trim();
            int dash = rangePart.IndexOf('-');
            if (dash <= 0 || dash >= rangePart.Length - 1) return false;
            if (!long.TryParse(rangePart.Substring(0, dash), NumberStyles.None, CultureInfo.InvariantCulture, out start)) return false;
            if (!long.TryParse(rangePart.Substring(dash + 1), NumberStyles.None, CultureInfo.InvariantCulture, out end)) return false;
            if (!long.TryParse(totalPart, NumberStyles.None, CultureInfo.InvariantCulture, out total)) return false;
            return end >= start && total > end;
        }

        static void ConfigureTls()
        {
            try
            {
                ServicePointManager.SecurityProtocol = SecurityProtocolType.SystemDefault;
            }
            catch (Exception)
            {
                try { ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072; }
                catch (Exception) { }
            }
        }

        static bool IsRedirectStatus(HttpStatusCode code)
        {
            int n = (int)code;
            return n == 301 || n == 302 || n == 303 || n == 307 || n == 308;
        }

        static string EnsurePathInside(string dir, string fileName)
        {
            string fullDir = Path.GetFullPath(dir).TrimEnd('\\') + "\\";
            string target = Path.GetFullPath(Path.Combine(fullDir, fileName));
            if (!target.StartsWith(fullDir, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("download path escapes destination directory");
            return target;
        }

        public IsoDownloadResult Download(
            string url,
            string destinationDirectory,
            string expectedSha256OrNull,
            Action<IsoDownloadProgress> onProgress,
            CancellationToken cancel)
        {
            var res = new IsoDownloadResult();

            Uri currentUri;
            string safeFileName;
            string refusalCode;
            if (!_options.UrlValidator(url, _options.UtcNowProvider(), out currentUri, out safeFileName, out refusalCode))
            {
                res.RefusalCode = refusalCode ?? "url-invalid";
                res.Detail = "URL failed validation: " + res.RefusalCode;
                return res;
            }

            string normalizedExpectedSha = null;
            if (!string.IsNullOrWhiteSpace(expectedSha256OrNull))
            {
                if (!NagiUsbIsoAcquire.NormalizeSha256Input(expectedSha256OrNull, out normalizedExpectedSha))
                {
                    res.RefusalCode = "checksum-invalid";
                    res.Detail = "verification checksum must be 64 hexadecimal characters";
                    return res;
                }
            }

            if (string.IsNullOrWhiteSpace(destinationDirectory))
            {
                res.RefusalCode = "download-dir-invalid";
                res.Detail = "destination directory is missing";
                return res;
            }
            try { Directory.CreateDirectory(destinationDirectory); }
            catch (Exception ex)
            {
                res.RefusalCode = "download-dir-invalid";
                res.Detail = ex.Message;
                return res;
            }

            string finalPath;
            string partPath;
            string metaPath;
            try
            {
                finalPath = EnsurePathInside(destinationDirectory, safeFileName);
                partPath = EnsurePathInside(destinationDirectory, safeFileName + ".part");
                metaPath = EnsurePathInside(destinationDirectory, safeFileName + ".part.meta");
            }
            catch (Exception ex)
            {
                res.RefusalCode = "url-not-iso";
                res.Detail = ex.Message;
                return res;
            }

            if (IsReparsePoint(partPath) || IsReparsePoint(metaPath) || IsReparsePoint(finalPath))
            {
                res.RefusalCode = "download-dir-invalid";
                res.Detail = "refused reparse point at download target";
                return res;
            }

            ConfigureTls();
            Report(onProgress, 0L, 0L, 0.0, "connecting");

            bool retriedRange = false;
            HttpWebRequest activeReq = null;
            HttpWebResponse response = null;
            long resumeOffset = 0L;
            PartMeta savedMeta = null;

            try
            {
                while (true)
                {
                    resumeOffset = 0L;
                    savedMeta = null;
                    if (File.Exists(partPath))
                    {
                        var fi = new FileInfo(partPath);
                        if (fi.Length > 0L)
                        {
                            PartMeta meta = ReadMeta(metaPath);
                            bool hasValidator = meta != null &&
                                (!string.IsNullOrEmpty(meta.ETag) || !string.IsNullOrEmpty(meta.LastModified));
                            if (hasValidator)
                            {
                                resumeOffset = fi.Length;
                                savedMeta = meta;
                            }
                            else
                            {
                                // Orphaned .part without ETag/Last-Modified: never splice
                                // across a potentially refreshed ISO; restart cleanly at 0.
                                TryDelete(partPath);
                                TryDelete(metaPath);
                            }
                        }
                    }

                    Uri hopUri = currentUri;
                    int hops = 0;
                    activeReq = null;
                    response = null;

                    while (true)
                    {
                        if (cancel.IsCancellationRequested)
                        {
                            res.Cancelled = true;
                            res.RefusalCode = "cancelled";
                            return res;
                        }

                        // Re-validate EVERY hop against the strict Microsoft allowlist and P1 expiry!
                        Uri checkedHop;
                        string ignoredName;
                        string hopRefusal;
                        if (!_options.UrlValidator(hopUri.AbsoluteUri, _options.UtcNowProvider(), out checkedHop, out ignoredName, out hopRefusal))
                        {
                            res.RefusalCode = hopRefusal ?? "url-host-not-allowed";
                            res.Detail = "redirect target refused: " + res.RefusalCode;
                            return res;
                        }

                        var req = (HttpWebRequest)WebRequest.Create(checkedHop);
                        req.Method = "GET";
                        req.AllowAutoRedirect = false;
                        req.Timeout = _options.ConnectTimeoutMs;
                        req.ReadWriteTimeout = _options.ReadWriteTimeoutMs;
                        req.UserAgent = "NagiSetup/1.0";
                        if (resumeOffset > 0L && savedMeta != null &&
                            (!string.IsNullOrEmpty(savedMeta.ETag) || !string.IsNullOrEmpty(savedMeta.LastModified)))
                        {
                            req.AddRange(resumeOffset);
                            if (!string.IsNullOrEmpty(savedMeta.ETag)) req.Headers["If-Range"] = savedMeta.ETag;
                            else req.Headers["If-Range"] = savedMeta.LastModified;
                        }

                        HttpWebResponse resp = null;
                        using (cancel.Register(() => { try { req.Abort(); } catch (Exception) { } }))
                        {
                            try
                            {
                                resp = (HttpWebResponse)req.GetResponse();
                            }
                            catch (WebException wex)
                            {
                                if (cancel.IsCancellationRequested)
                                {
                                    res.Cancelled = true;
                                    res.RefusalCode = "cancelled";
                                    return res;
                                }
                                resp = wex.Response as HttpWebResponse;
                                if (resp == null)
                                {
                                    res.RefusalCode = "network-error";
                                    res.Detail = wex.Message;
                                    return res;
                                }
                            }
                        }

                        if (IsRedirectStatus(resp.StatusCode))
                        {
                            string location = resp.Headers["Location"];
                            resp.Close();
                            if (string.IsNullOrWhiteSpace(location))
                            {
                                res.RefusalCode = "redirect-invalid";
                                res.Detail = "redirect response had no Location header";
                                return res;
                            }
                            if (hops >= _options.MaxRedirects)
                            {
                                res.RefusalCode = "redirect-limit";
                                res.Detail = "too many redirects";
                                return res;
                            }
                            Uri nextUri;
                            if (!Uri.TryCreate(checkedHop, location.Trim(), out nextUri))
                            {
                                res.RefusalCode = "redirect-invalid";
                                res.Detail = "malformed redirect Location";
                                return res;
                            }
                            hopUri = nextUri;
                            hops++;
                            continue;
                        }

                        activeReq = req;
                        response = resp;
                        break;
                    }

                    if (response.StatusCode == HttpStatusCode.RequestedRangeNotSatisfiable && !retriedRange)
                    {
                        response.Close();
                        response = null;
                        retriedRange = true;
                        TryDelete(partPath);
                        TryDelete(metaPath);
                        continue;
                    }
                    break;
                }

                long totalBytes;
                bool appending = false;

                if (response.StatusCode == HttpStatusCode.PartialContent)
                {
                    if (resumeOffset <= 0L)
                    {
                        res.RefusalCode = "range-mismatch";
                        res.Detail = "server returned 206 Partial Content without a range request";
                        return res;
                    }
                    long crStart, crEnd, crTotal;
                    if (!TryParseContentRange(response.Headers["Content-Range"], out crStart, out crEnd, out crTotal) ||
                        crStart != resumeOffset)
                    {
                        res.RefusalCode = "range-mismatch";
                        res.Detail = "server Content-Range did not match requested resume offset";
                        return res;
                    }
                    if (savedMeta != null && savedMeta.TotalBytes > 0L && crTotal != savedMeta.TotalBytes)
                    {
                        res.RefusalCode = "range-mismatch";
                        res.Detail = "remote file size changed since partial download started";
                        return res;
                    }
                    totalBytes = crTotal;
                    appending = true;
                }
                else if (response.StatusCode == HttpStatusCode.OK)
                {
                    resumeOffset = 0L;
                    totalBytes = response.ContentLength;
                    appending = false;
                }
                else
                {
                    res.RefusalCode = "http-error";
                    res.Detail = "HTTP " + ((int)response.StatusCode).ToString(CultureInfo.InvariantCulture);
                    return res;
                }

                if (totalBytes < _options.MinIsoBytes)
                {
                    res.RefusalCode = "size-too-small";
                    res.Detail = "file size is smaller than minimum expected ISO size";
                    return res;
                }
                if (totalBytes > _options.MaxIsoBytes)
                {
                    res.RefusalCode = "size-too-large";
                    res.Detail = "file size exceeds maximum expected ISO size";
                    return res;
                }

                long remainingBytes = totalBytes - resumeOffset;
                if (remainingBytes < 0L) remainingBytes = totalBytes;
                long needFree = remainingBytes + _options.FreeSpaceBufferBytes;
                long availFree;
                try { availFree = _options.FreeSpaceProvider(destinationDirectory); }
                catch (Exception ex)
                {
                    res.RefusalCode = "disk-space-low";
                    res.Detail = ex.Message;
                    return res;
                }
                if (availFree < needFree)
                {
                    res.RefusalCode = "disk-space-low";
                    res.Detail = "insufficient free disk space for ISO download";
                    return res;
                }

                if (IsReparsePoint(partPath) || IsReparsePoint(metaPath) || IsReparsePoint(finalPath))
                {
                    res.RefusalCode = "download-dir-invalid";
                    res.Detail = "refused reparse point at download target";
                    return res;
                }

                string respEtag = response.Headers["ETag"];
                string respLastMod = response.Headers["Last-Modified"];
                WriteMeta(metaPath, new PartMeta
                {
                    ETag = !string.IsNullOrEmpty(respEtag) ? respEtag : (appending && savedMeta != null ? savedMeta.ETag : null),
                    LastModified = !string.IsNullOrEmpty(respLastMod) ? respLastMod : (appending && savedMeta != null ? savedMeta.LastModified : null),
                    TotalBytes = totalBytes
                });

                long received = resumeOffset;
                long sessionBytes = 0L;
                var sw = Stopwatch.StartNew();
                long lastReportMs = -1000L;
                byte[] buffer = new byte[256 * 1024];

                using (Stream netStream = response.GetResponseStream())
                {
                    if (netStream == null)
                    {
                        res.RefusalCode = "network-error";
                        res.Detail = "empty HTTP response stream";
                        return res;
                    }
                    if (cancel.IsCancellationRequested)
                    {
                        res.Cancelled = true;
                        res.RefusalCode = "cancelled";
                        return res;
                    }
                    HttpWebResponse cancelResp = response;
                    HttpWebRequest cancelReq = activeReq;
                    Stream cancelStream = netStream;
                    using (cancel.Register(() =>
                    {
                        try { cancelStream.Close(); } catch (Exception) { }
                        try { cancelResp.Close(); } catch (Exception) { }
                        try { if (cancelReq != null) cancelReq.Abort(); } catch (Exception) { }
                    }))
                    using (var fs = new FileStream(partPath, appending ? FileMode.Append : FileMode.Create, FileAccess.Write, FileShare.None, 256 * 1024))
                    {
                        while (true)
                        {
                            if (cancel.IsCancellationRequested)
                            {
                                res.Cancelled = true;
                                res.RefusalCode = "cancelled";
                                return res;
                            }
                            int read;
                            try { read = netStream.Read(buffer, 0, buffer.Length); }
                            catch (Exception ex)
                            {
                                if (cancel.IsCancellationRequested)
                                {
                                    res.Cancelled = true;
                                    res.RefusalCode = "cancelled";
                                    return res;
                                }
                                res.RefusalCode = "network-error";
                                res.Detail = ex.Message;
                                return res;
                            }
                            if (read <= 0) break;
                            fs.Write(buffer, 0, read);
                            received += read;
                            sessionBytes += read;
                            if (received > totalBytes)
                            {
                                res.RefusalCode = "size-too-large";
                                res.Detail = "response exceeded declared Content-Length";
                                return res;
                            }
                            long elapsedMs = sw.ElapsedMilliseconds;
                            if (elapsedMs - lastReportMs >= 200L || received == totalBytes)
                            {
                                lastReportMs = elapsedMs;
                                double mbps = elapsedMs > 0L ? (sessionBytes / (1024.0 * 1024.0)) / (elapsedMs / 1000.0) : 0.0;
                                Report(onProgress, received, totalBytes, mbps, "downloading");
                            }
                        }
                        fs.Flush();
                    }
                }

                response.Close();
                response = null;

                var finalPartInfo = new FileInfo(partPath);
                if (!finalPartInfo.Exists || finalPartInfo.Length != totalBytes)
                {
                    res.RefusalCode = "download-incomplete";
                    res.Detail = "downloaded file size did not match expected total";
                    return res;
                }

                // Streaming integrity verification over .part before atomic rename.
                Report(onProgress, totalBytes, totalBytes, 0.0, "verifying");
                string actualSha;
                if (!ComputeSha256Streaming(partPath, cancel, out actualSha))
                {
                    if (cancel.IsCancellationRequested)
                    {
                        res.Cancelled = true;
                        res.RefusalCode = "cancelled";
                        return res;
                    }
                    res.RefusalCode = "checksum-failed";
                    res.Detail = "could not hash downloaded file";
                    return res;
                }
                res.ComputedSha256 = actualSha;

                if (normalizedExpectedSha != null &&
                    !string.Equals(actualSha, normalizedExpectedSha, StringComparison.OrdinalIgnoreCase))
                {
                    // Fail CLOSED: delete .part and .part.meta, NEVER rename to .iso!
                    TryDelete(partPath);
                    TryDelete(metaPath);
                    res.RefusalCode = "checksum-mismatch";
                    res.Detail = "downloaded file checksum did not match expected value";
                    return res;
                }

                // Atomic replace/rename .part -> .iso (re-check reparse points right before replace).
                if (IsReparsePoint(partPath) || IsReparsePoint(finalPath))
                {
                    res.RefusalCode = "download-dir-invalid";
                    res.Detail = "refused reparse point at download target";
                    return res;
                }
                if (File.Exists(finalPath)) File.Delete(finalPath);
                File.Move(partPath, finalPath);
                TryDelete(metaPath);

                res.Ok = true;
                res.FinalPath = finalPath;
                return res;
            }
            catch (OperationCanceledException)
            {
                res.Cancelled = true;
                res.RefusalCode = "cancelled";
                return res;
            }
            catch (Exception ex)
            {
                if (cancel.IsCancellationRequested)
                {
                    res.Cancelled = true;
                    res.RefusalCode = "cancelled";
                    return res;
                }
                res.RefusalCode = "network-error";
                res.Detail = ex.Message;
                return res;
            }
            finally
            {
                if (response != null)
                {
                    try { response.Close(); } catch (Exception) { }
                }
            }
        }

        static bool ComputeSha256Streaming(string filePath, CancellationToken cancel, out string hexUpper)
        {
            hexUpper = null;
            try
            {
                byte[] buf = new byte[1024 * 1024];
                using (var fs = new FileStream(filePath, FileMode.Open, FileAccess.Read, FileShare.Read, 1, FileOptions.SequentialScan))
                using (var sha = SHA256.Create())
                {
                    int n;
                    while ((n = fs.Read(buf, 0, buf.Length)) > 0)
                    {
                        if (cancel.IsCancellationRequested) return false;
                        sha.TransformBlock(buf, 0, n, null, 0);
                    }
                    sha.TransformFinalBlock(new byte[0], 0, 0);
                    hexUpper = BitConverter.ToString(sha.Hash).Replace("-", "").ToUpperInvariant();
                    return true;
                }
            }
            catch (Exception)
            {
                return false;
            }
        }

        static void Report(Action<IsoDownloadProgress> onProgress, long received, long total, double mbps, string stage)
        {
            if (onProgress == null) return;
            double pct = total > 0L ? Math.Min(100.0, Math.Max(0.0, (received * 100.0) / total)) : 0.0;
            onProgress(new IsoDownloadProgress
            {
                BytesReceived = received,
                TotalBytes = total,
                Percent = pct,
                MegabytesPerSecond = mbps,
                Stage = stage
            });
        }

        static void TryDelete(string path)
        {
            try
            {
                if (!string.IsNullOrEmpty(path) && !IsReparsePoint(path) && File.Exists(path))
                    File.Delete(path);
            }
            catch (Exception) { }
        }
    }
}
