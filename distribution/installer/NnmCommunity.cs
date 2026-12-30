using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Text.RegularExpressions;
using System.Threading;
using Row = System.Collections.Generic.IDictionary<string,object>;

namespace NexusSetup
{
    internal sealed class CommunityPreview
    {
        internal int Games, Records, Pending, Received, Invalid, RuleCount, CalibrationCount, ObservationCount, Unassociated;
        internal bool Configured;
        internal string State = "empty";
        internal Row[] Summaries = new Row[0];
    }

    internal sealed class CommunityResponse
    {
        internal int Code, RetryAfter;
        internal string Body = "";
    }

    // The game serializes real observations. The manager deliberately never
    // synthesizes a report from installation state. Both clients manipulate
    // the same immutable batches, OS file lock and receipt journal.
    internal sealed class NnmCommunity
    {
        const int MaxBatch = 256 * 1024, MaxRecords = 16;
        internal const string Endpoint = "https://nr-nexus-community-intake.nr-nexus-community.workers.dev/v1/contributions";
        readonly string root;
        readonly bool offline;
        int? unmatchedFallback;
        internal NnmCommunity(string directory = null, bool offline = false)
        {
            this.offline = offline;
            root = directory == null ? Path.Combine(Environment.GetFolderPath(
                Environment.SpecialFolder.LocalApplicationData), "NR Nexus", "Database", "Contribution") :
                directory.Length < 248 ? Path.GetFullPath(directory) : directory.Replace('/', '\\').TrimEnd('\\');
            LongName(root);
        }

        internal void SynchronizeHistory(NnmDatabase catalog)
        {
            NnmCommunityHistory.Synchronize(root, catalog);
            unmatchedFallback = null;
        }

        static Row Obj(params object[] pairs)
        {
            var row = new Dictionary<string,object>();
            for (int i = 0; i < pairs.Length; i += 2) row.Add((string)pairs[i], pairs[i + 1]);
            return row;
        }

        static object[] Items(Row row, string key) { return NnmDatabase.ArrayOf(row, key); }
        static string Canonical(object value) { return NnmDatabase.Canonical(value).Replace("\\u000a\"", "\\n\"") + "\n"; }
        static string Hash(string text) { return NnmAssets.HashText(text).ToLowerInvariant(); }
        static string RandomId() { return Guid.NewGuid().ToString("N"); }
        static bool Hex(string text, int size) { return text != null && Regex.IsMatch(text, @"\A[0-9a-f]{" + size + @"}\z"); }
        static void Require(bool ok) { NnmDatabase.Require(ok); }

        // Reuse the project's duplicate-key rejecting JSON reader for the
        // local contract. The wrapper only adapts its schema-version check.
        static Row Parse(string json)
        {
            byte[] bytes = NnmDatabase.Utf8.GetBytes("{\"schema_version\":1,\"data\":" + json + "}");
            return NnmDatabase.ParseObject(bytes, bytes.Length).Obj("data");
        }

        // The classic .NET Framework manager may still apply MAX_PATH. Use
        // extended local names for long contribution IO, without global switches.
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        static extern uint GetFileAttributesW(string path);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool CreateDirectoryW(string path, IntPtr security);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        static extern SafeFileHandle CreateFileW(string path, uint access, uint sharing, IntPtr security, uint disposition,
                                                uint flags, IntPtr template);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool MoveFileExW(string existing, string replacement, uint flags);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool DeleteFileW(string path);

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct FindData
        {
            internal uint Attributes, CreatedLow, CreatedHigh, AccessedLow, AccessedHigh, WrittenLow, WrittenHigh;
            internal uint SizeHigh, SizeLow, Reserved0, Reserved1;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] internal string Name;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 14)] internal string Alternate;
        }
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        static extern IntPtr FindFirstFileW(string pattern, out FindData data);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool FindNextFileW(IntPtr find, out FindData data);
        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool FindClose(IntPtr find);

        static string LongName(string path)
        {
            string name = path.Replace('/', '\\');
            Require(name.Length >= 3 && Char.IsLetter(name[0]) && name[1] == ':' && name[2] == '\\');
            foreach (string component in name.Substring(3).Split('\\')) {
                if (String.IsNullOrEmpty(component)) continue;
                Require(component != "." && component != ".." && !component.EndsWith(".") && !component.EndsWith(" ") &&
                    component.IndexOfAny(Path.GetInvalidFileNameChars()) < 0);
            }
            return @"\\?\" + name;
        }

        static string Parent(string path)
        {
            int slash = path.LastIndexOfAny(new[] { '\\', '/' });
            Require(slash >= 2);
            return slash == 2 ? path.Substring(0, 3) : path.Substring(0, slash);
        }

        static bool Exists(string path)
        {
            uint attributes = GetFileAttributesW(LongName(path));
            if (attributes != UInt32.MaxValue) return true;
            int error = Marshal.GetLastWin32Error();
            if (error == 2 || error == 3) return false;
            throw new IOException("Contribution path is unavailable.", error);
        }

        static void EnsureDirectory(string path)
        {
            if (path.Length < 248) {
                Directory.CreateDirectory(path);
                return;
            }
            if (!Exists(path)) {
                EnsureDirectory(Parent(path));
                if (!CreateDirectoryW(LongName(path), IntPtr.Zero) && Marshal.GetLastWin32Error() != 183)
                    throw new IOException("Contribution directory creation failed.", Marshal.GetLastWin32Error());
            }
            uint attributes = GetFileAttributesW(LongName(path));
            Require(attributes != UInt32.MaxValue && (attributes & 16) != 0 && (attributes & 1024) == 0);
        }

        static FileStream OpenLong(string path, uint access, uint sharing, uint disposition, FileAccess streamAccess)
        {
            var handle = CreateFileW(LongName(path), access, sharing, IntPtr.Zero, disposition, 128, IntPtr.Zero);
            if (handle.IsInvalid) {
                int error = Marshal.GetLastWin32Error();
                handle.Dispose();
                throw new IOException("Contribution file open failed.", error);
            }
            return new FileStream(handle, streamAccess);
        }

        static IEnumerable<string> FilesAt(string path)
        {
            if (!Exists(path)) return Enumerable.Empty<string>();
            if (path.Length < 248) return Directory.GetFiles(path, "*.json").OrderBy(s => s, StringComparer.Ordinal);
            FindData data;
            IntPtr handle = FindFirstFileW(LongName(path) + "\\*.json", out data);
            if (handle == new IntPtr(-1)) {
                int error = Marshal.GetLastWin32Error();
                if (error == 2) return Enumerable.Empty<string>();
                throw new IOException("Contribution enumeration failed.", error);
            }
            var files = new List<string>();
            try {
                do {
                    if ((data.Attributes & 16) == 0 && data.Name.EndsWith(".json", StringComparison.OrdinalIgnoreCase))
                        files.Add(Path.Combine(path, data.Name));
                } while (FindNextFileW(handle, out data));
                Require(Marshal.GetLastWin32Error() == 18);
            } finally { FindClose(handle); }
            return files.OrderBy(s => s, StringComparer.Ordinal);
        }

        static Row Read(string path, int limit = Int32.MaxValue)
        {
            if (!Exists(path)) return null;
            using (var input = path.Length < 248 ? File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete) :
                OpenLong(path, 0x80000000u, 5, 3, FileAccess.Read))
                return Parse(NnmDatabase.Utf8.GetString(NnmDatabaseCache.ReadBounded(input, limit)));
        }

        static void Write(string path, Row row)
        {
            var parent = Parent(path);
            EnsureDirectory(parent);
            var bytes = NnmDatabase.Utf8.GetBytes(Canonical(row));
            if (path.Length + 38 < 248) {
                NnmDatabaseCache.AtomicWrite(path, bytes);
                return;
            }
            var staging = Path.Combine(parent, ".community-" + RandomId() + ".tmp");
            bool created = false;
            try {
                using (var output = OpenLong(staging, 0x40000000u, 0, 1, FileAccess.Write)) {
                    created = true;
                    output.Write(bytes, 0, bytes.Length);
                    output.Flush(true);
                }
                if (!MoveFileExW(LongName(staging), LongName(path), 1 | 8))
                    throw new IOException("Contribution publication failed.", Marshal.GetLastWin32Error());
                created = false;
            } finally {
                if (created) DeleteFileW(LongName(staging));
            }
        }

        IDisposable Lock()
        {
            EnsureDirectory(root);
            var start = System.Diagnostics.Stopwatch.StartNew();
            while (true) {
                try {
                    string path = Path.Combine(root, "contribution.lock");
                    return path.Length < 248 ? File.Open(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None) :
                        OpenLong(path, 0xc0000000u, 0, 4, FileAccess.ReadWrite);
                }
                catch (IOException) {
                    if (start.ElapsedMilliseconds > 1000) throw;
                    Thread.Sleep(20);
                }
            }
        }

        string IdFile(string directory, string id)
        {
            Require(Hex(id, 32));
            return Path.Combine(root, directory, id + ".json");
        }

        string BatchFile(string id) { return IdFile("batches", id); }
        string ReceiptFile(string id) { return IdFile("receipts", id); }
        string StateFile { get { return Path.Combine(root, "active.json"); } }
        Row State()
        {
            var value = Read(StateFile) ?? Obj("schema", 1, "generation", "", "status", "empty", "batches", new object[0], "digests", new Dictionary<string,object>());
            Require(Convert.ToInt32(value["schema"]) == 1);
            Items(value, "batches");
            Require(value.Obj("digests") != null);
            return value;
        }

        IEnumerable<string> Files(string directory)
        {
            var path = Path.Combine(root, directory);
            return FilesAt(path);
        }

        static Row Batch(IEnumerable<object> records, string id)
        {
            var rows = records.ToArray();
            var index = rows.Cast<Row>().Select(r => (object)new object[] { r["record_id"], r["digest"] }).ToArray();
            return Obj("intake_schema", 1, "dataset", "scene-feed", "batch_id", id, "digest", Hash(Canonical(index)), "records", rows);
        }

        static bool MatchesReceipt(Row batch, Row receipt)
        {
            try {
                if (batch == null || receipt == null || receipt.Str("status") != "received" || !Hex(receipt.Str("receipt_id"), 32)) return false;
                foreach (var key in new[] { "intake_schema", "dataset", "batch_id", "digest" })
                    if (!Object.Equals(batch[key], receipt[key])) return false;
                var expected = Items(batch, "records").Cast<Row>().ToDictionary(r => r.Str("record_id"), r => r.Str("digest"));
                var rows = Items(receipt, "records").Cast<Row>().ToArray();
                if (rows.Length != expected.Count) return false;
                foreach (var row in rows) {
                    string digest;
                    if (!expected.TryGetValue(row.Str("record_id"), out digest) || digest != row.Str("digest") ||
                        (row.Str("status") != "accepted" && row.Str("status") != "duplicate")) return false;
                    expected.Remove(row.Str("record_id"));
                }
                return expected.Count == 0;
            } catch (Exception) { return false; }
        }

        bool Received(Row batch) { return MatchesReceipt(batch, Read(ReceiptFile(batch.Str("batch_id")), MaxBatch)); }

        HashSet<string> Accepted()
        {
            var accepted = new HashSet<string>(StringComparer.Ordinal);
            foreach (var file in Files("receipts")) {
                try {
                    var receipt = Read(file, MaxBatch);
                    var batch = Read(BatchFile(receipt.Str("batch_id")), MaxBatch);
                    if (MatchesReceipt(batch, receipt))
                        foreach (Row row in Items(receipt, "records"))
                            accepted.Add(row.Str("record_id") + ":" + row.Str("digest"));
                } catch (Exception) { }
            }
            return accepted;
        }

        static readonly Regex PrivateKey = new Regex(
            @"(?:token|secret|password|authorization|username|computername|hostname|serialnumber|machineid|steamid|accountid|deviceid|userid|email|filepath|ipaddress|macaddress|luid|uuid|apikey|sessionid)$",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        static readonly Regex PrivateText = new Regex(
            @"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]|\\|\b[a-z]:/|(?:^|[\s:=])/[^/ ]+/|://|%[a-z_]+%|[^\s@]+@[^\s@]+\.[^\s@]+|" +
            @"\b(?:gh[pousr]_|github_pat_|Bearer\s+|AKIA[A-Z0-9]{16}|7656119\d{10}|S-1-5-\d+-|GPU-[\da-f]{8}-)|" +
            @"\b(?:[a-f0-9]{2}:){5}[a-f0-9]{2}\b|\b[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}\b",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

        static void Public(object value)
        {
            var row = value as Row;
            var items = value as object[];
            if (row != null) {
                foreach (var pair in row) {
                    Require(!PrivateKey.IsMatch(Regex.Replace(pair.Key, "[_.-]", "")));
                    Public(pair.Value);
                }
            } else if (items != null) {
                foreach (var item in items) Public(item);
            } else if (value is string) {
                var s = (string)value;
                Require(s.Length <= 8192 && !PrivateText.IsMatch(s) && NnmFeedback.Redact(s) == s);
                var host = Environment.MachineName;
                Require(String.IsNullOrEmpty(host) || !Regex.IsMatch(s, @"(?<!\w)" + Regex.Escape(host) + @"(?!\w)", RegexOptions.IgnoreCase));
            }
        }

        static void Shape(Row row, string fields)
        {
            Require(row != null && row.Keys.All(fields.Split(' ').Contains));
        }

        static void PublicRule(Row rule)
        {
            Public(rule);
            NnmDatabase.CheckRule(rule);
            Require(Items(rule, "sources").Length == 0 && Items(rule, "history").Length == 0);
            Shape(rule.Obj("match"), "calibrations");
            foreach (Row field in Items(rule, "fields")) {
                var confidence = field.Obj("confidence");
                Require(Convert.ToInt32(confidence["score"]) == 0 && Items(confidence, "evidence_ids").Length == 0);
            }
        }

        static Row Part(Row record)
        {
            Shape(record, "record_id digest payload");
            string payload = record.Str("payload");
            Require(Hex(record.Str("record_id"), 32) && Hash(payload) == record.Str("digest"));
            var part = Parse(payload);
            Public(part);
            Shape(part, "report_id object_digest part_index part_count kind value");
            var data = part.Obj("value");
            switch (part.Str("kind")) {
                case "summary":
                    Shape(data, "report identity observations");
                    var summary = data.Obj("report");
                    Shape(summary, "report_id game_id date game_build nexus_build hardware api route settings resolution hdr results metrics evidence_ids source");
                    if (summary["game_id"] != null) NnmDatabase.CheckReport(summary);
                    Shape(summary.Obj("hardware"), "gpu driver");
                    Shape(summary.Obj("results"), "nr sr fg");
                    foreach (Row result in summary.Obj("results").Values) Shape(result, "status motion depth algorithm path");
                    Shape(summary.Obj("resolution"), "render output");
                    Shape(summary.Obj("settings"), "scene_feed nr_requested sr_requested fg_requested");
                    Shape(summary.Obj("metrics"), "base_fps display_fps latency_ms p99_ms board_power_w");
                    Require(Items(summary, "evidence_ids").Length == 0 && summary.Str("source") == "community");
                    Shape(data.Obj("identity"), "platform app_id executable exe_version store_build source_api source_route source_bits carrier_bits nexus_version reshade_version os_version catalog_revision matched_by");
                    foreach (Row obs in Items(data, "observations")) Shape(obs, "consumer field requested actual source status method");
                    break;
                case "rule":
                    Shape(data, "index rule");
                    var rule = data.Obj("rule");
                    PublicRule(rule);
                    break;
                case "calibrations":
                    Shape(data, "index offset events");
                    foreach (Row evt in Items(data, "events")) Shape(evt, "event_id digest field outcome");
                    break;
                default: throw new InvalidDataException("Unknown contribution fragment.");
            }
            return part;
        }

        static string EventKey(Row rule, Row evidence)
        {
            return Hash(Canonical(new object[] { rule["rule_id"], rule["game_id"], rule["game_build"],
                rule["api"], rule["route"], rule["layout"], evidence["event_id"], evidence["digest"] }));
        }

        bool CompleteSnapshot(string key, out HashSet<string> evidence)
        {
            evidence = new HashSet<string>(StringComparer.Ordinal);
            try {
                Require(Hex(key, 64));
                var manifest = Read(Path.Combine(root, "observations", key + ".json"));
                var parts = Items(manifest, "parts");
                Require(Convert.ToInt32(manifest["schema"]) == 1 && parts.Length > 0);
                var ids = new HashSet<string>(StringComparer.Ordinal);
                var rules = new Dictionary<int,Row>();
                object[] scope = null;
                int index = 0;
                var actual = new HashSet<string>(StringComparer.Ordinal);
                foreach (string id in parts) {
                    Require(ids.Add(id));
                    var record = Read(IdFile("parts", id), MaxBatch);
                    Require(record.Str("record_id") == id);
                    var part = Part(record);
                    var identity = new object[] { part["report_id"], part["object_digest"], part["part_count"] };
                    if (index == 0) scope = identity;
                    Require(NnmDatabase.Same(scope, identity) && Convert.ToInt32(part["part_index"]) == index++ &&
                        Convert.ToInt32(part["part_count"]) == parts.Length);
                    var value = part.Obj("value");
                    if (part.Str("kind") == "rule") rules.Add(Convert.ToInt32(value["index"]), value.Obj("rule"));
                    if (part.Str("kind") == "calibrations")
                        foreach (Row item in Items(value, "events"))
                            actual.Add(EventKey(rules[Convert.ToInt32(value["index"])], item));
                }
                evidence = actual;
                return true;
            } catch (Exception) { return false; }
        }

        Row EventIndex(string path)
        {
            try {
                var current = Read(path);
                if (current != null && Convert.ToInt32(current["schema"]) == 1 && current.Obj("events") != null)
                    return current;
            } catch (Exception) { }
            return Obj("schema", 1, "events", new Dictionary<string,object>());
        }

        // A historical projection uses exclusively original typed learning
        // and game-identity data. Its compatibility statuses remain unknown.
        // This is the exact same immutable manifest / part contract as C++.
        internal bool PersistHistorical(Row logical)
        {
            try {
                logical = Parse(Canonical(logical));
                var original = logical.Obj("report");
                original["report_id"] = original["date"] = null;
                Require(original.Obj("results").Values.Cast<Row>().All(r => r.Str("status") == "unknown") &&
                    Items(logical, "observations").Length == 0);
                var safeRules = new List<object>();
                int omitted = 0;
                foreach (Row rule in Items(logical, "rules")) {
                    try {
                        var match = rule.Obj("match");
                        if (match.ContainsKey("calibrations")) {
                            var safeEvents = new List<object>();
                            foreach (Row item in Items(match, "calibrations")) {
                                try {
                                    Public(item);
                                    Shape(item, "event_id digest field outcome");
                                    safeEvents.Add(item);
                                } catch (Exception) { ++omitted; }
                            }
                            match["calibrations"] = safeEvents.ToArray();
                        }
                        PublicRule(rule);
                        safeRules.Add(rule);
                    } catch (Exception) { ++omitted; }
                }
                logical["rules"] = safeRules.ToArray();
                var semantic = Hash(Canonical(logical));
                var scope = Hash(Canonical(new object[] { original["game_id"], original["game_build"] }));
                var indexPath = Path.Combine(root, "event-index", scope + ".json");
                var required = new HashSet<string>(StringComparer.Ordinal);
                foreach (Row rule in Items(logical, "rules")) {
                    if (!rule.Obj("match").ContainsKey("calibrations")) continue;
                    foreach (Row item in Items(rule.Obj("match"), "calibrations")) required.Add(EventKey(rule, item));
                }
                for (int attempt = 0; attempt < 3; ++attempt) {
                    var prior = EventIndex(indexPath);
                    var updated = Parse(Canonical(prior));
                    var revision = Parse(Canonical(logical));
                    var known = new Dictionary<string,HashSet<string>>(StringComparer.Ordinal);
                    Func<string,bool> preserved = eventKey => {
                        object previous;
                        prior.Obj("events").TryGetValue(eventKey, out previous);
                        if (!(previous is string)) return false;
                        string manifest = (string)previous;
                        HashSet<string> facts;
                        if (!known.TryGetValue(manifest, out facts)) {
                            CompleteSnapshot(manifest, out facts);
                            known.Add(manifest, facts);
                        }
                        return facts.Contains(eventKey);
                    };
                    string key = semantic;
                    for (int recovery = 0; Exists(Path.Combine(root, "observations", key + ".json")); ++recovery) {
                        HashSet<string> current;
                        if (CompleteSnapshot(key, out current) && required.All(e => current.Contains(e) || preserved(e))) return true;
                        key = Hash(semantic + "|recovery|" + recovery.ToString(CultureInfo.InvariantCulture));
                    }
                    foreach (Row rule in Items(revision, "rules")) {
                        var match = rule.Obj("match");
                        if (!match.ContainsKey("calibrations")) continue;
                        var fresh = new List<object>();
                        foreach (Row evt in Items(match, "calibrations")) {
                            var eventKey = EventKey(rule, evt);
                            if (!preserved(eventKey)) {
                                fresh.Add(evt);
                                updated.Obj("events")[eventKey] = key;
                            }
                        }
                        match["calibrations"] = fresh.ToArray();
                    }
                    var report = revision.Obj("report");
                    report["report_id"] = "community-" + RandomId();
                    report["date"] = DateTime.UtcNow.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
                    string digest = Hash(Canonical(revision));
                    var pieces = new List<Row>();
                    pieces.Add(Obj("kind", "summary", "value", Obj("report", report, "identity", revision["identity"], "observations", revision["observations"])));
                    int number = 0;
                    foreach (Row rule in Items(revision, "rules")) {
                        var match = rule.Obj("match");
                        object[] events = new object[0];
                        if (match.ContainsKey("calibrations")) {
                            events = Items(match, "calibrations");
                            match["calibrations"] = new object[0];
                        }
                        pieces.Add(Obj("kind", "rule", "value", Obj("index", number, "rule", rule)));
                        for (int offset = 0; offset < events.Length; offset += 128)
                            pieces.Add(Obj("kind", "calibrations", "value", Obj("index", number, "offset", offset,
                                "events", events.Skip(offset).Take(128).ToArray())));
                        ++number;
                    }
                    var ids = new List<object>();
                    for (int i = 0; i < pieces.Count; ++i) {
                        var part = pieces[i];
                        part["report_id"] = report["report_id"];
                        part["object_digest"] = digest;
                        part["part_index"] = i;
                        part["part_count"] = pieces.Count;
                        string payload = Canonical(part);
                        var id = RandomId();
                        var record = Obj("record_id", id, "digest", Hash(payload), "payload", payload);
                        Part(record);
                        Require(NnmDatabase.Utf8.GetByteCount(Canonical(Batch(new object[] { record }, new string('0', 32)))) <= MaxBatch);
                        Write(IdFile("parts", id), record);
                        ids.Add(id);
                    }
                    var file = Path.Combine(root, "observations", key + ".json");
                    using (Lock()) {
                        if (Exists(file) || !NnmDatabase.Same(EventIndex(indexPath), prior)) continue;
                        Write(file, Obj("schema", 1, "parts", ids.ToArray(), "omitted", omitted));
                        if (!NnmDatabase.Same(updated, prior)) {
                            try { Write(indexPath, updated); } catch (Exception) { }
                        }
                        return true;
                    }
                }
                return false;
            } catch (Exception) { return false; }
        }

        List<string> Available(CommunityPreview preview, HashSet<string> exclude = null)
        {
            var accepted = Accepted();
            var result = new List<string>();
            var summaries = new List<Row>();
            var games = new HashSet<string>(StringComparer.Ordinal);
            if (preview != null) preview.Received = accepted.Count;
            foreach (string file in Files("observations")) {
                try {
                    var snapshot = Read(file);
                    Require(Convert.ToInt32(snapshot["schema"]) == 1);
                    if (preview != null && snapshot.ContainsKey("omitted")) preview.Invalid += Convert.ToInt32(snapshot["omitted"]);
                    Row summary = null;
                    var selected = new List<string>();
                    int rules = 0, calibrations = 0, expectedIndex = 0;
                    object[] logicalScope = null;
                    var parts = Items(snapshot, "parts");
                    var seen = new HashSet<string>(StringComparer.Ordinal);
                    foreach (string partId in parts) {
                        Require(seen.Add(partId));
                        var partPath = IdFile("parts", partId);
                        var record = Read(partPath, MaxBatch);
                        var part = Part(record);
                        Require(record.Str("record_id") == partId);
                        var identity = new object[] { part["report_id"], part["object_digest"], part["part_count"] };
                        if (expectedIndex == 0) logicalScope = identity;
                        Require(NnmDatabase.Same(logicalScope, identity) && Convert.ToInt32(part["part_index"]) == expectedIndex++ &&
                            Convert.ToInt32(part["part_count"]) == parts.Length);
                        if (part.Str("kind") == "summary") summary = part.Obj("value");
                        if (part.Str("kind") == "rule") ++rules;
                        if (part.Str("kind") == "calibrations") calibrations += Items(part.Obj("value"), "events").Length;
                        var id = record.Str("record_id");
                        if (!accepted.Contains(id + ":" + record.Str("digest")) && (exclude == null || !exclude.Contains(id)))
                            selected.Add(partPath);
                    }
                    if (selected.Count != 0) {
                        Require(summary != null);
                        var report = summary.Obj("report");
                        summary["rule_count"] = rules;
                        summary["calibration_count"] = calibrations;
                        summaries.Add(summary);
                        if (preview != null) {
                            preview.RuleCount += rules;
                            preview.CalibrationCount += calibrations;
                            preview.ObservationCount += Items(summary, "observations").Length;
                        }
                        var identity = summary.Obj("identity");
                        games.Add(String.IsNullOrEmpty(report.Str("game_id")) ?
                            Canonical(new object[] { identity.Str("platform"), identity.Str("app_id"), identity.Str("executable") }) : report.Str("game_id"));
                        result.AddRange(selected);
                    }
                } catch (Exception) {
                    if (preview != null) ++preview.Invalid;
                }
            }
            if (preview != null) {
                preview.Games = games.Count;
                preview.Records = result.Count;
                preview.Summaries = summaries.ToArray();
            }
            return result;
        }

        internal CommunityPreview Preview()
        {
            var preview = new CommunityPreview { Configured = !offline && Endpoint.Length != 0 };
            try {
                Row state;
                using (Lock()) state = State();
                {
                    preview.State = state.Str("status");
                    var historical = Read(Path.Combine(root, "history-pending.json"), MaxBatch);
                    if (historical != null && historical.ContainsKey("unassociated")) {
                        preview.Unassociated = Convert.ToInt32(historical["unassociated"]);
                    } else if (unmatchedFallback.HasValue) {
                        preview.Unassociated = unmatchedFallback.Value;
                    } else {
                    int unmatched = 0;
                    var database = Parent(root);
                    var learned = Path.Combine(database, "Learned");
                    if (Exists(learned)) {
                        foreach (var path in FilesAt(learned)) {
                            var key = Path.GetFileNameWithoutExtension(path);
                            if (!Hex(key, 64)) continue;
                            try {
                                var sidecar = Read(Path.Combine(root, "history", key + ".json"), MaxBatch);
                                if (sidecar == null || Convert.ToInt32(sidecar["schema"]) != 1 ||
                                    sidecar.Str("key") != key || String.IsNullOrEmpty(sidecar.Str("game_id"))) {
                                    ++unmatched;
                                    continue;
                                }
                                var tuple = sidecar.Obj("tuple");
                                string executable = tuple.Str("executable");
                                string folded = String.Concat(executable.Select(ch => ch >= 'A' && ch <= 'Z' ? (char)(ch + 'a' - 'A') : ch));
                                var actual = Hash(folded + "|" + tuple.Str("app_id") + "|" + tuple.Str("exe_version"));
                                if (String.IsNullOrEmpty(executable) || actual != key) ++unmatched;
                            } catch (Exception) { ++unmatched; }
                        }
                    }
                                        unmatchedFallback = unmatched;
                    preview.Unassociated = unmatched;
                    }
                    Available(preview);
                    foreach (string id in Items(state, "batches")) {
                        var batch = Read(BatchFile(id), MaxBatch);
                        if (!Received(batch)) preview.Pending += Items(batch, "records").Length;
                    }
                }
            } catch (Exception) { preview.State = "failed"; }
            return preview;
        }

        internal bool Freeze()
        {
            try {
                Row state;
                using (Lock()) state = State();
                {
                    var pending = new List<object>();
                    var digests = new Dictionary<string,object>();
                    var queued = new HashSet<string>(StringComparer.Ordinal);
                    foreach (string id in Items(state, "batches")) {
                        var batch = Read(BatchFile(id), MaxBatch);
                        Require(batch.Str("digest") == state.Obj("digests").Str(id));
                        if (Received(batch)) continue;
                        pending.Add(id);
                        digests.Add(id, batch["digest"]);
                        foreach (Row row in Items(batch, "records")) queued.Add(row.Str("record_id"));
                    }
                    if (state.Str("status") == "active" && pending.Count != 0) return true;
                    var records = new List<object>();
                    Action flush = () => {
                        if (records.Count == 0) return;
                        var id = RandomId();
                        var batch = Batch(records, id);
                        Write(BatchFile(id), batch);
                        digests.Add(id, batch["digest"]);
                        pending.Add(id);
                        records.Clear();
                    };
                    foreach (string path in Available(null, queued)) {
                        Row record = Read(path, MaxBatch);
                        Part(record);
                        records.Add(record);
                        if (records.Count > MaxRecords || NnmDatabase.Utf8.GetByteCount(Canonical(Batch(records, new string('0', 32)))) > MaxBatch) {
                            records.RemoveAt(records.Count - 1);
                            flush();
                            records.Add(record);
                        }
                    }
                    flush();
                    if (pending.Count != 0) {
                        using (Lock()) {
                            var latest = State();
                            if (!NnmDatabase.Same(latest, state)) return latest.Str("status") == "active";
                            Write(StateFile, Obj("schema", 1, "generation", RandomId(), "status", "active", "batches", pending.ToArray(), "digests", digests));
                        }
                    }
                    return true;
                }
            } catch (Exception) { return false; }
        }

        internal bool Retry()
        {
            try {
                using (Lock()) {
                    var state = State();
                    if (Items(state, "batches").Length != 0) {
                        state["status"] = "active";
                        state["generation"] = RandomId();
                        Write(StateFile, state);
                    }
                }
                return true;
            } catch (Exception) { return false; }
        }

        internal bool Cancel()
        {
            try {
                using (Lock()) {
                    var state = State();
                    state["status"] = "cancelled";
                    Write(StateFile, state);
                }
                return true;
            } catch (Exception) { return false; }
        }

        internal static CommunityResponse Post(string endpoint, string body, bool allowLoopback = false)
        {
            Uri url;
            if (!Uri.TryCreate(endpoint, UriKind.Absolute, out url) || url.AbsolutePath != "/v1/contributions" ||
                url.Query.Length != 0 || url.Fragment.Length != 0 || url.UserInfo.Length != 0 ||
                (url.IsLoopback && !allowLoopback) || (url.Scheme != "https" && !(allowLoopback && url.IsLoopback && url.Scheme == "http")))
                return new CommunityResponse();
            byte[] bytes = NnmDatabase.Utf8.GetBytes(body);
            if (bytes.Length > MaxBatch) return new CommunityResponse();
            var request = (HttpWebRequest)WebRequest.Create(url);
            request.Method = "POST";
            request.ContentType = "application/json";
            request.Accept = "application/json";
            request.AllowAutoRedirect = false;
            request.UseDefaultCredentials = false;
            request.Timeout = request.ReadWriteTimeout = 15000;
            request.ContentLength = bytes.Length;
            if (url.IsLoopback) request.Proxy = null;
            HttpWebResponse response = null;
            try {
                using (var output = request.GetRequestStream()) output.Write(bytes, 0, bytes.Length);
                response = (HttpWebResponse)request.GetResponse();
            } catch (WebException exception) { response = exception.Response as HttpWebResponse; }
            if (response == null) return new CommunityResponse();
            using (response) {
                int seconds;
                string retry = response.Headers[HttpResponseHeader.RetryAfter];
                if (!Int32.TryParse(retry, NumberStyles.None, CultureInfo.InvariantCulture, out seconds)) {
                    DateTimeOffset due;
                    if (DateTimeOffset.TryParse(retry, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal, out due))
                        seconds = (int)Math.Min(Int32.MaxValue, Math.Max(0, Math.Ceiling((due - DateTimeOffset.UtcNow).TotalSeconds)));
                }
                using (var input = response.GetResponseStream())
                    return new CommunityResponse { Code = (int)response.StatusCode, RetryAfter = seconds,
                        Body = NnmDatabase.Utf8.GetString(NnmDatabaseCache.ReadBounded(input, MaxBatch)) };
            }
        }

        internal void Run(CancellationToken stop, Func<string,CommunityResponse> send = null)
        {
            if (send == null && (offline || Endpoint.Length == 0)) return;
            Row authorization = null;
            try {
                using (Lock()) authorization = State();
                if (authorization.Str("status") != "active") return;
                foreach (string id in Items(authorization, "batches")) {
                    if (stop.IsCancellationRequested) return;
                    var batch = Read(BatchFile(id), MaxBatch);
                    foreach (Row record in Items(batch, "records")) Part(record);
                    Require(batch.Str("digest") == Batch(Items(batch, "records"), id).Str("digest") &&
                        batch.Str("digest") == authorization.Obj("digests").Str(id));
                    string wire = Canonical(batch);
                    bool complete = false;
                    for (int attempt = 0; attempt < 3; ++attempt) {
                        using (Lock()) {
                            var current = State();
                            if (current.Str("status") != "active" || current.Str("generation") != authorization.Str("generation") ||
                                stop.IsCancellationRequested) return;
                            if (Received(batch)) { complete = true; break; }
                        }
                        var response = send == null ? Post(Endpoint, wire) : send(wire);
                        if (response.Code == 200 || response.Code == 202) {
                            Row receipt = null;
                            try { receipt = Parse(response.Body); } catch (Exception) { }
                            if (MatchesReceipt(batch, receipt)) {
                                using (Lock()) {
                                    if (!Received(batch)) Write(ReceiptFile(id), receipt);
                                }
                                complete = true;
                                break;
                            }
                        }
                        if (attempt == 2 || response.RetryAfter > 60 ||
                            (response.Code != 0 && response.Code != 429 && response.Code < 500)) break;
                        if (stop.WaitHandle.WaitOne(Math.Max(response.RetryAfter, 1 << attempt) * 1000)) return;
                    }
                    if (!complete) {
                        using (Lock()) { if (Received(batch)) continue; }
                        Finish(authorization, "paused");
                        return;
                    }
                }
                Finish(authorization, "received");
            } catch (Exception) {
                try { if (authorization != null) Finish(authorization, "failed"); } catch (Exception) { }
            }
        }

        void Finish(Row authorization, string status)
        {
            using (Lock()) {
                var current = State();
                if (current.Str("status") == "active" && current.Str("generation") == authorization.Str("generation")) {
                    current["status"] = status;
                    Write(StateFile, current);
                }
            }
        }

        internal bool Export(string directory)
        {
            try {
                Require(Path.IsPathRooted(directory));
                using (Lock()) {
                    var state = State();
                    foreach (string id in Items(state, "batches")) {
                        var batch = Read(BatchFile(id), MaxBatch);
                        if (!Received(batch)) {
                            foreach (Row record in Items(batch, "records")) Part(record);
                            Require(batch.Str("digest") == Batch(Items(batch, "records"), id).Str("digest") &&
                                batch.Str("digest") == state.Obj("digests").Str(id));
                            Write(Path.Combine(directory, id + ".json"), batch);
                        }
                    }
                }
                return true;
            } catch (Exception) { return false; }
        }
    }
}
