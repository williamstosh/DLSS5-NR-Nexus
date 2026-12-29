using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Reflection;
using System.Text.RegularExpressions;
using System.Threading;

namespace NexusSetup
{
    internal static class NnmDatabaseCache
    {
        const string Source = "https://raw.githubusercontent.com/williamstosh/NR-Nexus-Database/main/dist/scene-feed.json";
        const string Snapshot = "scene-feed.json", Stamp = "scene-feed.etag";
        static readonly Regex ETag = new Regex("\\A(?:W/)?\"[!#-~]{1,254}\"\\z");

        internal static byte[] ReadBounded(Stream stream, int max)
        {
            using (var output = new MemoryStream()) {
                byte[] buffer = new byte[16384];
                int count;
                while ((count = stream.Read(buffer, 0, buffer.Length)) != 0) {
                    NnmDatabase.Require(output.Length + count <= max);
                    output.Write(buffer, 0, count);
                }
                return output.ToArray();
            }
        }

        static byte[] Read(string directory, string name, int max)
        {
            using (var input = File.Open(NnmAssets.Inside(directory, name), FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
                return ReadBounded(input, max);
        }

        static NnmDatabase TryRead(Func<byte[]> read, bool forUpdate = false)
        {
            try { return new NnmDatabase(read(), forUpdate); }
            catch (FileNotFoundException) { }
            catch (DirectoryNotFoundException) { }
            catch (IOException) { if (forUpdate) throw; }
            catch (UnauthorizedAccessException) { if (forUpdate) throw; }
            catch (System.Xml.XmlException) { }
            catch (InvalidDataException) { }
            catch (ArgumentException) { }
            catch (InvalidOperationException) { }
            catch (FormatException) { }
            catch (OverflowException) { }
            return null;
        }

        internal static NnmDatabase Baseline(string offlineAssets)
        {
            using (var resource = Assembly.GetExecutingAssembly().GetManifestResourceStream("NNM.Database")) {
                var embedded = resource == null ? null : TryRead(() => ReadBounded(resource, NnmDatabase.MaxBytes));
                if (embedded != null && offlineAssets == null) return embedded;
                var local = TryRead(() => Read(offlineAssets ?? AppDomain.CurrentDomain.BaseDirectory,
                    "NR-Nexus/Database/" + Snapshot, NnmDatabase.MaxBytes));
                return Choose(embedded, local);
            }
        }

        internal static NnmDatabase Choose(NnmDatabase baseline, NnmDatabase cached)
        {
            if (cached == null || cached.Covers(baseline)) return cached ?? baseline;
            return baseline.Covers(cached) ? baseline : null;
        }

        static NnmDatabase Cached(string root, bool forUpdate = false)
        {
            return TryRead(() => Read(root, Snapshot, NnmDatabase.MaxBytes), forUpdate);
        }

        internal static NnmDatabase Load(string root, NnmDatabase baseline)
        {
            return Choose(baseline, Cached(root));
        }

        static string Prefix(NnmDatabase database)
        {
            return database.Version.ToString(CultureInfo.InvariantCulture) + "\n" + database.Digest + "\n";
        }

        internal static string ReadTag(string root, NnmDatabase cached)
        {
            if (cached == null) return null;
            try {
                string text = NnmDatabase.Utf8.GetString(Read(root, Stamp, 512));
                string prefix = Prefix(cached);
                if (!text.StartsWith(prefix, StringComparison.Ordinal)) return null;
                string value = text.Substring(prefix.Length);
                if (ETag.IsMatch(value)) return value;
            }
            catch (IOException) { }
            catch (InvalidDataException) { }
            catch (UnauthorizedAccessException) { }
            catch (ArgumentException) { }
            return null;
        }

        static FileStream Lock(string root)
        {
            Directory.CreateDirectory(root);
            string path = NnmAssets.Inside(root, "scene-feed.lock");
            var timer = Stopwatch.StartNew();
            while (true) {
                try { return File.Open(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None); }
                catch (IOException) {
                    if (timer.ElapsedMilliseconds >= 1000) throw;
                    Thread.Sleep(25);
                }
            }
        }

        internal static void AtomicWrite(string path, byte[] bytes)
        {
            string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try {
                using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                    output.Write(bytes, 0, bytes.Length);
                    output.Flush(true);
                }
                if (File.Exists(path)) File.Replace(temp, path, null);
                else File.Move(temp, path);
            } finally {
                if (File.Exists(temp)) File.Delete(temp);
            }
        }

        static Tuple<byte[],string> Download(string tag)
        {
            var request = (HttpWebRequest)WebRequest.Create(Source);
            request.AllowAutoRedirect = false;
            request.Timeout = request.ReadWriteTimeout = 8000;
            request.UserAgent = "NR-Nexus-Manager";
            if (tag != null) request.Headers[HttpRequestHeader.IfNoneMatch] = tag;
            try {
                using (var response = (HttpWebResponse)request.GetResponse()) {
                    if (response.StatusCode != HttpStatusCode.OK) return null;
                    NnmDatabase.Require(response.ContentLength <= NnmDatabase.MaxBytes);
                    using (var stream = response.GetResponseStream())
                        return Tuple.Create(ReadBounded(stream, NnmDatabase.MaxBytes), response.Headers[HttpResponseHeader.ETag]);
                }
            } catch (WebException ex) {
                if (ex.Response != null) ex.Response.Dispose();
                return null;
            }
        }

        // A game may publish a newer snapshot while the HTTP request is in
        // flight. Re-read under the same OS file lock before both replacements.
        internal static NnmDatabase Refresh(string root, NnmDatabase baseline,
            Func<string,Tuple<byte[],string>> fetch = null)
        {
            string tag;
            using (Lock(root)) {
                var cached = Cached(root, true);
                tag = cached != null && cached.Covers(baseline) ? ReadTag(root, cached) : null;
            }
            var response = (fetch ?? Download)(tag);
            var next = response == null ? null : TryRead(() => response.Item1);
            if (next == null) return Load(root, baseline);
            using (Lock(root)) {
                var current = Cached(root, true);
                if (!next.Covers(current) || !next.Covers(baseline)) return Choose(baseline, current);
                if (current == null || current.Digest != next.Digest)
                    AtomicWrite(NnmAssets.Inside(root, Snapshot), response.Item1);
                // Never pair a new ETag with old bytes, even after interruption.
                if (ETag.IsMatch(response.Item2 ?? ""))
                    AtomicWrite(NnmAssets.Inside(root, Stamp), NnmDatabase.Utf8.GetBytes(Prefix(next) + response.Item2));
                return next;
            }
        }
    }
}
